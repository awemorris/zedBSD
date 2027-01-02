/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's environment: navigator, screen, performance
 * and location, the Image constructor, and the window's other plain
 * properties (devicePixelRatio, the outer size, top and the like) that
 * page scripts read before they do anything else.
 *
 * navigator, screen, performance and location are one object each per
 * window, made from the prototypes of their interfaces.  What never
 * changes (the navigator's names and flags, the screen's depth) is a
 * data property of the prototype, so an own-property test on the object
 * fails as it does in other browsers; what changes (the screen's size,
 * the clock, the location) is an accessor.  The location is read from the
 * host (the page's URL); navigating it (the setters, history) is the
 * prelude's session history, which scrolls with bind_scroll_to_fragment.
 * navigator.sendBeacon is the prelude's (bind/prelude/net.js).
 */

#include "bind/canvas-offscreen.h"
#include "bind/internal.h"
#include "bind/surface.h"
#include "bind/webgpu.h"
#include "base/browser-agent.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "js/builtin.h"
#include "net/net.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The colour depth of the screen, in bits per pixel (the surfaces are 32-bit, with 24 bits of colour). */
#define ENVIRONMENT_COLOR_DEPTH	24

/*
 * A number property of an interface's prototype that does not change for
 * the life of the program.
 */
struct environment_number {
	const char *name;
	double value;
};

/* What a member of Navigator.prototype is (environment_navigator_member). */
#define ENVIRONMENT_NAVIGATOR_TEXT	0	/* a string (the system's name where it has none) */
#define ENVIRONMENT_NAVIGATOR_FLAG	1	/* a Boolean, true where the number is not zero */
#define ENVIRONMENT_NAVIGATOR_NUMBER	2	/* a number */
#define ENVIRONMENT_NAVIGATOR_NULL	3	/* null */
#define ENVIRONMENT_NAVIGATOR_HOST	4	/* what its native getter reports */
#define ENVIRONMENT_NAVIGATOR_METHOD	5	/* its native, a method whose length is the number */
#define ENVIRONMENT_NAVIGATOR_FROZEN	6	/* a frozen array its native getter reports (environment_navigator_frozen) */

/*
 * One member of Navigator.prototype: its name, what it is, and its string,
 * number or native.
 */
struct environment_navigator_member {
	const char *name;
	int kind;
	const char *text;
	double number;
	vm_native native;
};

/*
 * One accessor whose getter reads one part of something (the part is the
 * getter function's data): its name and the part.
 */
struct environment_part {
	const char *name;
	int part;
};

/* One ancestor selected before a beforematch handler can change the DOM. */
struct environment_reveal_entry {
	struct vm_cell *node;
	int details;
	int hidden;
};

/* The kinds of entry a timeline holds; a kind is also a bit of an observer's types. */
enum {
	ENVIRONMENT_ENTRY_MARK,
	ENVIRONMENT_ENTRY_RESOURCE,
	ENVIRONMENT_ENTRY_NAVIGATION,
	ENVIRONMENT_ENTRY_MEASURE,
	ENVIRONMENT_ENTRY_VISIBILITY,
	ENVIRONMENT_ENTRY_PAINT,
	ENVIRONMENT_ENTRY_EVENT,
	ENVIRONMENT_ENTRY_FIRST_INPUT
};

/* The kinds of entry a member reads (environment_mark_of), a bit (1 << ENVIRONMENT_ENTRY_*) each: every kind, and those that tell of a fetch. */
#define ENVIRONMENT_ENTRIES_ALL		(-1)
#define ENVIRONMENT_ENTRIES_FETCHED	((1 << ENVIRONMENT_ENTRY_RESOURCE) | (1 << ENVIRONMENT_ENTRY_NAVIGATION))
#define ENVIRONMENT_ENTRIES_TIMED	((1 << ENVIRONMENT_ENTRY_EVENT) | (1 << ENVIRONMENT_ENTRY_FIRST_INPUT))

/*
 * Event Timing: an entry of an event is told to an observer when it lasted at least the observer's threshold (104 ms unless it asks,
 * never less than 16) and is kept for later observers when it lasted 104 ms (150 entries at most).  Durations are told in steps
 * of 8 ms.  A window holds 256 events that wait for its next rendering update; one of a move over elements whose listeners ran
 * for less than 96 ms waits only when an observer of events is there.
 */
#define ENVIRONMENT_EVENT_THRESHOLD	104.0
#define ENVIRONMENT_EVENT_MINIMUM	16.0
#define ENVIRONMENT_EVENT_BUFFER	150U
#define ENVIRONMENT_EVENT_WAITING	256U
#define ENVIRONMENT_EVENT_HOVER		96.0
#define ENVIRONMENT_EVENT_GRAIN		8.0

/* The default size of the resource timing buffer. */
#define ENVIRONMENT_RESOURCE_LIMIT 250U

/* The moments a resource entry keeps (milliseconds of the window's clock), by index. */
enum {
	ENVIRONMENT_TIME_FETCH_START,
	ENVIRONMENT_TIME_DOMAIN_LOOKUP_START,
	ENVIRONMENT_TIME_DOMAIN_LOOKUP_END,
	ENVIRONMENT_TIME_CONNECT_START,
	ENVIRONMENT_TIME_SECURE_CONNECTION_START,
	ENVIRONMENT_TIME_CONNECT_END,
	ENVIRONMENT_TIME_REQUEST_START,
	ENVIRONMENT_TIME_RESPONSE_START,
	ENVIRONMENT_TIME_RESPONSE_END,
	ENVIRONMENT_RESOURCE_TIMES
};

/*
 * The navigation of a window's document: what the loader knew of its fetch
 * (given is 0 for a document no fetch told of, such as a blank one) and the
 * moments of the document's life, 0 for one that has not come.  It lives in
 * the window's timeline, and the navigation entry reads it.
 */
struct environment_navigation {
	int given;
	char *name;
	const char *type;
	const char *protocol;
	char content_type[128];
	int status;
	int cached;
	double transfer;
	double encoded;
	double decoded;
	double times[ENVIRONMENT_RESOURCE_TIMES];
	double moments[BIND_MOMENT_COUNT];
};

/* Where a legacy timing name's moment is kept (environment_timing_sources): an ENVIRONMENT_TIME_* or a BIND_MOMENT_*, -1 for none. */
struct environment_timing_source {
	int time;
	int moment;
};

/* One state of the document's visibility: when it began, in the window's time, and whether it is hidden. */
struct environment_visibility {
	double start;
	int hidden;
};

/*
 * A trusted event of a counted type that waits for the window's next rendering update to become an entry: its type (the
 * number among the counted ones), its times on the window's clock and the target the document saw.  A pointerdown also
 * waits while held, its serial, is not 0 (its interaction is not known); presented is the time of the update it was
 * shown in, 0 before.
 */
struct environment_event_record {
	int type;
	int cancelable;
	double start;
	double processing_start;
	double processing_end;
	vm_value target;
	uint64_t interaction;
	uint32_t held;
	double presented;
};

/* A performance wrapper owns this managed buffer; its entries retain no native Window pointer. */
struct environment_timeline {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct wb_vector entries;
	/* The anchor of the window the timeline measures. */
	struct vm_object *owner_global;
	struct vm_object *mark_prototype;
	struct vm_object *paint_prototype;
	struct vm_object *list_prototype;
	struct wb_vector observers;
	vm_value dispatch;
	int queued;
	size_t resource_count;
	size_t resource_limit;
	/* The navigation, and its entry's wrapper (undefined until something asks for it). */
	struct environment_navigation navigation;
	vm_value navigation_entry;
	/* The states of the visibility (struct environment_visibility; empty until it changes or is asked for), and how many have their entry. */
	struct wb_vector visibility;
	size_t visibility_made;
	/* The times of first-paint and first-contentful-paint (negative until recorded), and which entries have been created (bit 0 and bit 1). */
	double first_paint;
	double first_contentful_paint;
	unsigned paint_made;
	/* performance.timing and performance.navigation (NULL until a page reads them). */
	struct vm_object *timing_record;
	struct vm_object *navigation_record;
	/* performance.eventCounts (NULL until a page reads it). */
	struct vm_object *event_counts_record;
	/* Event Timing: the events that wait (struct environment_event_record), the entries kept for later observers, and whether the first input has its entry. */
	struct wb_vector event_records;
	struct wb_vector event_buffer;
	int first_input_made;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_timeline, cell) == offsetof(struct vm_native, cell),
	"environment_timeline cell matches struct vm_native");
_Static_assert(offsetof(struct environment_timeline, native_object) == offsetof(struct vm_native, object),
	"environment_timeline native_object matches struct vm_native");
#endif

/* A saved mark independently retains its immutable name, primitive detail and original timestamp. */
struct environment_mark {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct vm_string *name;
	vm_value detail;
	double start;
	double duration;
	/* The timeline whose moments a navigation entry reads (NULL for any other entry). */
	struct environment_timeline *timeline;
	/* An ENVIRONMENT_ENTRY_*; the rest is of a resource or navigation entry only. */
	int kind;
	double times[ENVIRONMENT_RESOURCE_TIMES];
	const char *initiator;
	const char *protocol;
	struct vm_string *content_type;
	double transfer;
	double encoded;
	double decoded;
	int status;
	int cached;
	int blocking;
	/* The times, cancelability and interaction of an event or first-input entry, whose detail is the event's target. */
	double processing_start;
	double processing_end;
	int cancelable;
	uint64_t interaction;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_mark, cell) == offsetof(struct vm_native, cell),
	"environment_mark cell matches struct vm_native");
_Static_assert(offsetof(struct environment_mark, native_object) == offsetof(struct vm_native, object),
	"environment_mark native_object matches struct vm_native");
#endif

/*
 * A genuine observer owns callback and pending mark references through its independently collectible wrapper.
 * incumbent is the realm of the script that made it (NULL for none), the incumbent while its callback runs.
 */
struct environment_performance_observer {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct environment_timeline *timeline;
	struct vm_object *wrapper;
	vm_value callback;
	struct wb_vector records;
	int mode;
	int active;
	int dropped_required;
	/* The kinds of entry it observes, a bit (1 << ENVIRONMENT_ENTRY_*) each. */
	int types;
	/* The shortest duration of an event entry it is told of, in milliseconds. */
	double event_threshold;
	struct vm_realm *incumbent;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_performance_observer, cell) == offsetof(struct vm_native, cell),
	"environment_performance_observer cell matches struct vm_native");
_Static_assert(offsetof(struct environment_performance_observer, native_object) == offsetof(struct vm_native, object),
	"environment_performance_observer native_object matches struct vm_native");
#endif

/* A delivered EntryList owns detached actual mark identities independently of its former observer. */
struct environment_performance_list {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct wb_vector entries;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_performance_list, cell) == offsetof(struct vm_native, cell),
	"environment_performance_list cell matches struct vm_native");
_Static_assert(offsetof(struct environment_performance_list, native_object) == offsetof(struct vm_native, object),
	"environment_performance_list native_object matches struct vm_native");
#endif

/* The boxes a ResizeObserver can watch. */
enum {
	ENVIRONMENT_BOX_CONTENT,
	ENVIRONMENT_BOX_BORDER,
	ENVIRONMENT_BOX_DEVICE_PIXEL
};

/*
 * What a ResizeObserver keeps of one target (parallel to its targets): the box it watches, the inline and block
 * size of that box it last reported (-1 before the first report, so every target is reported once), and whether
 * the gathering of the running rendering update found it to report.
 */
struct environment_resize_observation {
	double inline_size;
	double block_size;
	int box;
	int active;
};

/*
 * An IntersectionObserver or ResizeObserver: its callback, its object, which of the two it is (1 or 2), the targets
 * it watches and the entries that wait for their task (or, for a ResizeObserver, for the callback).  An
 * IntersectionObserver keeps watching, and reports a target when the threshold its share of the root has reached
 * changes (or, for one that tracks visibility, whether the target is seen); a ResizeObserver keeps watching, and
 * reports a target when the size of the box it watches differs from
 * the last one reported.  The window lists it while something waits.
 *
 * It does not keep its targets, except while a rendering update serves it and
 * until each was reported once (its window keeps those): each
 * target keeps it, and a target the collector is about to free leaves it.  A
 * script's reference to its object, or entries that wait to be delivered, keep
 * it as well.
 *
 * A ResizeObserver's also: what it keeps of each target (environment_resize_observation, parallel to targets).
 *
 * An IntersectionObserver's also: what it keeps of each target (environment_intersection_state, parallel to targets),
 * the least time between two looks at a target (delay, milliseconds), whether it tracks visibility, its root (an Element or a Document; VM_VALUE_NULL for the implicit root), the margins of the root and
 * of the scroll containers on the way, and its thresholds (double, ascending).
 *
 * incumbent is the realm of the script that made it (NULL for none), the incumbent while its callback runs.
 */
struct environment_layout_observer {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	vm_value callback;
	struct vm_object *wrapper;
	struct wb_vector targets;
	struct wb_vector records;
	uint64_t sequence;
	int type;
	int listed;
	struct bind_window *window;	/* the window that lists it, which counts its targets (NULL while none does) */
	struct wb_vector previous;
	struct wb_vector observations;
	vm_value root;
	struct bind_margins root_margin;
	struct bind_margins scroll_margin;
	struct wb_vector thresholds;
	double delay;
	int track_visibility;
	struct vm_realm *incumbent;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_layout_observer, cell) == offsetof(struct vm_native, cell),
	"environment_layout_observer cell matches struct vm_native");
_Static_assert(offsetof(struct environment_layout_observer, native_object) == offsetof(struct vm_native, object),
	"environment_layout_observer native_object matches struct vm_native");
#endif

/*
 * What an IntersectionObserver keeps of one target: the threshold index it last reported (-1 before the first),
 * whether it was seen then, and when it was last looked at (or when it began to be watched).
 */
struct environment_intersection_state {
	int level;
	int visible;
	double looked;
};

/* The most targets whose visibility one rendering update looks at; the rest wait for the next. */
#define ENVIRONMENT_VISIBILITY_MOST 1000U

/* What an IntersectionObserverEntry keeps: its numbers, its target and its three rectangles (DOMRects). */
struct environment_intersection_entry {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	double time;
	double ratio;
	int intersecting;
	int visible;
	vm_value target;
	vm_value root_bounds;
	vm_value bounding;
	vm_value intersection;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_intersection_entry, cell) == offsetof(struct vm_native, cell),
	"environment_intersection_entry cell matches struct vm_native");
_Static_assert(offsetof(struct environment_intersection_entry, native_object) == offsetof(struct vm_native, object),
	"environment_intersection_entry native_object matches struct vm_native");
#endif

/* What a ResizeObserverEntry keeps: its target, its content rectangle (a DOMRect) and its three size arrays. */
struct environment_resize_entry {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	vm_value target;
	vm_value content_rect;
	vm_value border_box_size;
	vm_value content_box_size;
	vm_value device_box_size;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_resize_entry, cell) == offsetof(struct vm_native, cell),
	"environment_resize_entry cell matches struct vm_native");
_Static_assert(offsetof(struct environment_resize_entry, native_object) == offsetof(struct vm_native, object),
	"environment_resize_entry native_object matches struct vm_native");
#endif

/* What a ResizeObserverSize keeps: the inline and the block size of a box. */
struct environment_resize_size {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	double inline_size;
	double block_size;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct environment_resize_size, cell) == offsetof(struct vm_native, cell),
	"environment_resize_size cell matches struct vm_native");
_Static_assert(offsetof(struct environment_resize_size, native_object) == offsetof(struct vm_native, object),
	"environment_resize_size native_object matches struct vm_native");
#endif

/* The sizes of an element's boxes a ResizeObserver reports: inline and block of each box, and the content rectangle. */
struct environment_resize_sizes {
	double content[2];
	double border[2];
	double device[2];
	double rect[4];		/* padding-left, padding-top, content width, content height (physical) */
	/* Whether the element is in skipped content (it is not observed then). */
	int skipped;
};

static void environment_source_changed(struct dom_element *element, const struct vm_string *name);
static int environment_blocking_attribute(struct bind_window *window, const struct dom_element *element, const struct vm_string *name);
static int environment_value_changed(const struct dom_element *element, const char *name, const struct vm_string *old_value);
static void environment_layout_observer_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void environment_intersection_entry_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void environment_resize_entry_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int environment_resize_entry_target_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_entry_rect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_entry_border_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_entry_content_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_entry_device_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_size_inline_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_size_block_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_root_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_root_margin_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_scroll_margin_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_thresholds_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_delay_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_track_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_time_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_root_bounds_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_bounding_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_intersection_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_intersecting_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_visible_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_ratio_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_entry_target_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_intersection_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_visibility_notify(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_resize_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_layout_observe(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_layout_unobserve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_layout_disconnect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
#if VM_HEAP_NEW
static void environment_layout_observer_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void environment_layout_observer_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void environment_layout_weak_visit(struct vm_heap *heap, struct vm_cell *cell);
static void environment_layout_weak_clear(struct vm_heap *heap, struct vm_cell *cell);
static void environment_layout_weak_update(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void environment_layout_remove(struct bind_window *window, struct environment_layout_observer *observer, size_t position);
static int environment_layout_take_records(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void environment_performance_observer_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void environment_performance_observer_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void environment_performance_observer_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void environment_performance_list_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void environment_performance_list_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void environment_performance_list_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int environment_performance_observer_construct(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_observe(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_disconnect(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_take_records(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_list_entries(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_list_by_type(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_list_by_name(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static void environment_timeline_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void environment_timeline_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void environment_timeline_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void environment_mark_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int environment_mark_construct(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_mark(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_mark_json(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_paint_json(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_entries(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_by_type(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_by_name(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_clear_marks(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_install_navigator(struct bind_window *window);
static int environment_install_screen(struct bind_window *window);
static int environment_install_location(struct bind_window *window);
static int environment_navigator_agent_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_app_version(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_user_agent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_language(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_languages(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_frozen(struct vm_realm *realm, struct vm_object *prototype, const struct environment_navigator_member *member);
static int environment_navigator_list(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_processors(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_device_memory(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_java_enabled(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_gpu(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_pdf_viewer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_constant(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_navigator_check(struct vm_realm *realm, vm_value this_value);
static int environment_performance_now(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_time_origin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_timing(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_navigation(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_interaction_count(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_event_counts(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_json(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_measure(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_clear_measures(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_clear_resources(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_set_resource_limit(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_location_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * The screen's sizes (the part is 0 for the width and 1 for the height).
 * The table is constant for the life of the program.
 */
static const struct environment_part environment_screen_sizes[] = {
	{ "width", 0 },
	{ "height", 1 },
	{ "availWidth", 0 },
	{ "availHeight", 1 },
	{ NULL, 0 }
};

/*
 * The parts of the location, each a BIND_LOCATION_* the host reads.  The
 * table is constant for the life of the program.
 */
static const struct environment_part environment_location_parts[] = {
	{ "href", BIND_LOCATION_HREF },
	{ "origin", BIND_LOCATION_ORIGIN },
	{ "protocol", BIND_LOCATION_PROTOCOL },
	{ "host", BIND_LOCATION_HOST },
	{ "hostname", BIND_LOCATION_HOSTNAME },
	{ "port", BIND_LOCATION_PORT },
	{ "pathname", BIND_LOCATION_PATHNAME },
	{ "search", BIND_LOCATION_SEARCH },
	{ "hash", BIND_LOCATION_HASH },
	{ NULL, 0 }
};

/*
 * The members of Navigator.prototype, in the order Chrome defines them: each
 * attribute is an enumerable accessor that throws for anything but a
 * navigator, and each operation an enumerable method.  The values that never
 * change: cookies are kept, the network is taken to be there, nothing drives
 * the browser and there are no touch points.  Whether a PDF is shown in a page
 * (pdfViewerEnabled, which the prelude reads to decide whether navigator.plugins
 * and navigator.mimeTypes list the PDF viewer) is what the host says.  The
 * table is constant for the life of the program.
 */
static const struct environment_navigator_member environment_navigator_members[] = {
	{ "vendorSub", ENVIRONMENT_NAVIGATOR_TEXT, "", 0.0, NULL },
	{ "productSub", ENVIRONMENT_NAVIGATOR_TEXT, "20030107", 0.0, NULL },
	{ "vendor", ENVIRONMENT_NAVIGATOR_TEXT, "Google Inc.", 0.0, NULL },
	{ "maxTouchPoints", ENVIRONMENT_NAVIGATOR_NUMBER, NULL, 0.0, NULL },
	{ "doNotTrack", ENVIRONMENT_NAVIGATOR_NULL, NULL, 0.0, NULL },
	{ "hardwareConcurrency", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_processors },
	{ "cookieEnabled", ENVIRONMENT_NAVIGATOR_FLAG, NULL, 1.0, NULL },
	{ "appCodeName", ENVIRONMENT_NAVIGATOR_TEXT, "Mozilla", 0.0, NULL },
	{ "appName", ENVIRONMENT_NAVIGATOR_TEXT, "Netscape", 0.0, NULL },
	{ "appVersion", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_app_version },
	{ "platform", ENVIRONMENT_NAVIGATOR_TEXT, NULL, 0.0, NULL },
	{ "product", ENVIRONMENT_NAVIGATOR_TEXT, "Gecko", 0.0, NULL },
	{ "userAgent", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_user_agent },
	{ "language", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_language },
	{ "languages", ENVIRONMENT_NAVIGATOR_FROZEN, NULL, 0.0, environment_navigator_languages },
	{ "onLine", ENVIRONMENT_NAVIGATOR_FLAG, NULL, 1.0, NULL },
	{ "webdriver", ENVIRONMENT_NAVIGATOR_FLAG, NULL, 0.0, NULL },
	{ "plugins", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_list },
	{ "mimeTypes", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_list },
	{ "pdfViewerEnabled", ENVIRONMENT_NAVIGATOR_HOST, NULL, 0.0, environment_navigator_pdf_viewer },
	{ "javaEnabled", ENVIRONMENT_NAVIGATOR_METHOD, NULL, 0.0, environment_navigator_java_enabled },
	{ NULL, 0, NULL, 0.0, NULL }
};

/*
 * The screen's numbers that never change.  The table is constant for the
 * life of the program.
 */
static const struct environment_number environment_screen_numbers[] = {
	{ "colorDepth", ENVIRONMENT_COLOR_DEPTH },
	{ "pixelDepth", ENVIRONMENT_COLOR_DEPTH },
	{ "availLeft", 0.0 },
	{ "availTop", 0.0 },
	{ NULL, 0.0 }
};

/*
 * The names of the moments of performance.timing, which a measure may name
 * as well.  The table is constant for the life of the program.
 */
static const char *const environment_timing_names[] = {
	"navigationStart", "unloadEventStart", "unloadEventEnd", "redirectStart", "redirectEnd", "fetchStart",
	"domainLookupStart", "domainLookupEnd", "connectStart", "connectEnd", "secureConnectionStart", "requestStart",
	"responseStart", "responseEnd", "domLoading", "domInteractive", "domContentLoadedEventStart",
	"domContentLoadedEventEnd", "domComplete", "loadEventStart", "loadEventEnd", NULL
};

/*
 * Where the moment of each name of environment_timing_names is kept, in the
 * same order: a time of the navigation's fetch or a moment of the document,
 * -1 for none (navigationStart is time 0, the unload and redirect moments
 * never come).  The table is constant for the life of the program.
 */
static const struct environment_timing_source environment_timing_sources[] = {
	{ -1, -1 },
	{ -1, -1 },
	{ -1, -1 },
	{ -1, -1 },
	{ -1, -1 },
	{ ENVIRONMENT_TIME_FETCH_START, -1 },
	{ ENVIRONMENT_TIME_DOMAIN_LOOKUP_START, -1 },
	{ ENVIRONMENT_TIME_DOMAIN_LOOKUP_END, -1 },
	{ ENVIRONMENT_TIME_CONNECT_START, -1 },
	{ ENVIRONMENT_TIME_CONNECT_END, -1 },
	{ ENVIRONMENT_TIME_SECURE_CONNECTION_START, -1 },
	{ ENVIRONMENT_TIME_REQUEST_START, -1 },
	{ ENVIRONMENT_TIME_RESPONSE_START, -1 },
	{ ENVIRONMENT_TIME_RESPONSE_END, -1 },
	{ -1, BIND_MOMENT_DOM_LOADING },
	{ -1, BIND_MOMENT_DOM_INTERACTIVE },
	{ -1, BIND_MOMENT_CONTENT_LOADED_START },
	{ -1, BIND_MOMENT_CONTENT_LOADED_END },
	{ -1, BIND_MOMENT_DOM_COMPLETE },
	{ -1, BIND_MOMENT_LOAD_START },
	{ -1, BIND_MOMENT_LOAD_END }
};

/*
 * The Navigator interface (its members are added to its prototype by
 * environment_install_navigator).
 */
const struct bind_interface bind_navigator_interface = {
	"Navigator", BIND_NO_PARENT, 0, NULL, NULL, NULL, NULL
};

/*
 * The Screen interface (its sizes and depths are added to its prototype
 * by environment_install_screen).
 */
const struct bind_interface bind_screen_interface = {
	"Screen", BIND_EVENT_TARGET, 0, NULL, NULL, NULL, NULL
};

#if VM_HEAP_NEW
/* Observer native bodies retain their actual callback, relevant timeline and pending records until collection. */
static const struct vm_native_class environment_performance_observer_class = {
	{ "performance-observer", environment_performance_observer_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	environment_performance_observer_finalize_native,
	NULL,
	0U
};

/* Delivered snapshots retain and release their own detached native mark vector. */
static const struct vm_native_class environment_performance_list_class = {
	{ "performance-entry-list", environment_performance_list_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	environment_performance_list_finalize_native,
	NULL,
	0U
};
#else
/* Observer payloads retain their actual callback, relevant timeline and pending records until collection. */
static const struct vm_cell_type environment_performance_observer_type = {
	"performance-observer", environment_performance_observer_trace, environment_performance_observer_finalize, VM_CELL_FIXED
};

/* Delivered snapshots retain and release their own detached native mark vector. */
static const struct vm_cell_type environment_performance_list_type = {
	"performance-entry-list", environment_performance_list_trace, environment_performance_list_finalize, VM_CELL_FIXED
};
#endif

/* Only genuine native observer wrappers carry this private operation identity. */
static const struct vm_native_operations environment_performance_observer_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* EntryList identity is independent of mutable JS prototypes and constructor properties. */
static const struct vm_native_operations environment_performance_list_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Only the window's navigator carries this operation identity, which its members' natives check. */
static const struct vm_native_operations environment_navigator_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#if VM_HEAP_NEW
/*
 * Layout observers keep their callback through this native body of their
 * object.  They are never moved: a window's list and watched elements hold
 * their addresses.
 */
static const struct vm_native_class environment_layout_observer_class = {
	{ "layout-observer", environment_layout_observer_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	environment_layout_observer_finalize_native,
	NULL,
	0U
};
#else
/*
 * Layout observers keep their callback through this payload of their object.
 * They are never moved: a window's list and the collection's weak cells hold
 * their addresses.
 */
static const struct vm_cell_type environment_layout_observer_type = {
	"layout-observer", environment_layout_observer_trace, environment_layout_observer_finalize, VM_CELL_PRETENURE
};

/*
 * The weak part of a layout observer, whose targets it does not keep: the
 * heap's calls to keep the observer for its targets and to drop the dead ones.
 * It is constant for the life of the program.
 */
static const struct vm_weak_type environment_layout_weak_part = {
	environment_layout_weak_visit, environment_layout_weak_clear, environment_layout_weak_update
};
#endif

/* Only the object a layout observer's constructor made carries this operation identity. */
static const struct vm_native_operations environment_layout_observer_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#if VM_HEAP_NEW
/* An entry keeps its target and rectangles through this native body of its object. */
static const struct vm_native_class environment_intersection_entry_class = {
	{ "intersection-entry", environment_intersection_entry_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};
#else
/* An entry keeps its target and rectangles through this payload of its object. */
static const struct vm_cell_type environment_intersection_entry_type = {
	"intersection-entry", environment_intersection_entry_trace, NULL, VM_CELL_FIXED
};
#endif

/* Only the object an observer's update made carries this operation identity. */
static const struct vm_native_operations environment_intersection_entry_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* IntersectionObserver reports a target when the threshold its share of the root has reached changes (and once at first); unobserve and disconnect stop it. */
static const struct bind_operation environment_intersection_operations[] = {
	{ "observe", 1, environment_layout_observe },
	{ "unobserve", 1, environment_layout_unobserve },
	{ "disconnect", 0, environment_layout_disconnect },
	{ "takeRecords", 0, environment_layout_take_records },
	{ NULL, 0, NULL }
};

/* The members of an IntersectionObserver that report what it was made with. */
static const struct bind_attribute environment_intersection_attributes[] = {
	{ "root", environment_intersection_root_get, NULL },
	{ "rootMargin", environment_intersection_root_margin_get, NULL },
	{ "scrollMargin", environment_intersection_scroll_margin_get, NULL },
	{ "thresholds", environment_intersection_thresholds_get, NULL },
	{ "delay", environment_intersection_delay_get, NULL },
	{ "trackVisibility", environment_intersection_track_get, NULL },
	{ NULL, NULL, NULL }
};

/* The members of an entry; only an update of an observer makes one. */
static const struct bind_attribute environment_entry_attributes[] = {
	{ "time", environment_entry_time_get, NULL },
	{ "rootBounds", environment_entry_root_bounds_get, NULL },
	{ "boundingClientRect", environment_entry_bounding_get, NULL },
	{ "intersectionRect", environment_entry_intersection_get, NULL },
	{ "isIntersecting", environment_entry_intersecting_get, NULL },
	{ "isVisible", environment_entry_visible_get, NULL },
	{ "intersectionRatio", environment_entry_ratio_get, NULL },
	{ "target", environment_entry_target_get, NULL },
	{ NULL, NULL, NULL }
};

#if VM_HEAP_NEW
/* A ResizeObserverEntry keeps its target, its rectangle and its sizes through this native body of its object. */
static const struct vm_native_class environment_resize_entry_class = {
	{ "resize-entry", environment_resize_entry_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* A ResizeObserverSize holds two numbers and no other value. */
static const struct vm_native_class environment_resize_size_class = {
	{ "resize-size", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};
#else
/* A ResizeObserverEntry keeps its target, its rectangle and its sizes through this payload of its object. */
static const struct vm_cell_type environment_resize_entry_type = {
	"resize-entry", environment_resize_entry_trace, NULL, VM_CELL_FIXED
};

/* A ResizeObserverSize holds two numbers and no other value. */
static const struct vm_cell_type environment_resize_size_type = {
	"resize-size", NULL, NULL, VM_CELL_FIXED | VM_CELL_LEAF
};
#endif

/* Only the object a ResizeObserver's update made carries this operation identity. */
static const struct vm_native_operations environment_resize_entry_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Only the object a ResizeObserver's update made carries this operation identity. */
static const struct vm_native_operations environment_resize_size_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* The members of a ResizeObserverEntry; only an update of an observer makes one. */
static const struct bind_attribute environment_resize_entry_attributes[] = {
	{ "target", environment_resize_entry_target_get, NULL },
	{ "contentRect", environment_resize_entry_rect_get, NULL },
	{ "borderBoxSize", environment_resize_entry_border_get, NULL },
	{ "contentBoxSize", environment_resize_entry_content_get, NULL },
	{ "devicePixelContentBoxSize", environment_resize_entry_device_get, NULL },
	{ NULL, NULL, NULL }
};

/* The members of a ResizeObserverSize. */
static const struct bind_attribute environment_resize_size_attributes[] = {
	{ "inlineSize", environment_resize_size_inline_get, NULL },
	{ "blockSize", environment_resize_size_block_get, NULL },
	{ NULL, NULL, NULL }
};

/* ResizeObserver reports a target in the rendering update after observe and whenever the size of the box it watches changes; it has no takeRecords. */
static const struct bind_operation environment_resize_operations[] = {
	{ "observe", 1, environment_layout_observe },
	{ "unobserve", 1, environment_layout_unobserve },
	{ "disconnect", 0, environment_layout_disconnect },
	{ NULL, 0, NULL }
};

/* Constructing retains a callback; watching starts with observe. */
const struct bind_interface bind_intersection_observer_interface = {
	"IntersectionObserver", BIND_NO_PARENT, 1, environment_intersection_construct, environment_intersection_attributes, environment_intersection_operations, NULL
};

/* An entry is only made by an observer, so the interface has no constructor. */
const struct bind_interface bind_intersection_observer_entry_interface = {
	"IntersectionObserverEntry", BIND_NO_PARENT, 0, NULL, environment_entry_attributes, NULL, NULL
};

/* Constructing retains a callback; watching starts with observe. */
const struct bind_interface bind_resize_observer_interface = {
	"ResizeObserver", BIND_NO_PARENT, 1, environment_resize_construct, NULL, environment_resize_operations, NULL
};

/* An entry is only made by an observer, so the interface has no constructor. */
const struct bind_interface bind_resize_observer_entry_interface = {
	"ResizeObserverEntry", BIND_NO_PARENT, 0, NULL, environment_resize_entry_attributes, NULL, NULL
};

/* A size is only made by an entry, so the interface has no constructor. */
const struct bind_interface bind_resize_observer_size_interface = {
	"ResizeObserverSize", BIND_NO_PARENT, 0, NULL, environment_resize_size_attributes, NULL, NULL
};

/* Real native registrations consume genuine produced marks and dispatch asynchronously. */
static const struct bind_operation environment_performance_observer_operations[] = {
	{ "observe", 0, environment_performance_observe },
	{ "disconnect", 0, environment_performance_disconnect },
	{ "takeRecords", 0, environment_performance_take_records },
	{ NULL, 0, NULL }
};

/* Every query returns a fresh array without exposing the delivered snapshot's native storage. */
static const struct bind_operation environment_performance_list_operations[] = {
	{ "getEntries", 0, environment_performance_list_entries },
	{ "getEntriesByType", 1, environment_performance_list_by_type },
	{ "getEntriesByName", 1, environment_performance_list_by_name },
	{ NULL, 0, NULL }
};

/* Constructing alone retains a callback without registering or manufacturing pending entries. */
const struct bind_interface bind_performance_observer_interface = {
	"PerformanceObserver", BIND_NO_PARENT, 1, environment_performance_observer_construct, NULL, environment_performance_observer_operations, NULL
};

/* Only actual asynchronous delivery can create a genuine EntryList. */
const struct bind_interface bind_performance_observer_entry_list_interface = {
	"PerformanceObserverEntryList", BIND_NO_PARENT, 0, NULL, NULL, environment_performance_list_operations, NULL
};

#if VM_HEAP_NEW
/* The private timeline's native class traces buffered wrappers and releases native vector storage. */
static const struct vm_native_class environment_timeline_class = {
	{ "performance-timeline", environment_timeline_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	environment_timeline_finalize_native,
	NULL,
	0U
};

/* A mark's independently managed native class remains readable after its owner frame retires. */
static const struct vm_native_class environment_mark_class = {
	{ "performance-mark", environment_mark_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};
#else
/* The private timeline's type traces buffered wrappers and releases native vector storage. */
static const struct vm_cell_type environment_timeline_type = {
	"performance-timeline", environment_timeline_trace, environment_timeline_finalize, VM_CELL_FIXED
};

/* A mark's independently managed payload remains readable after its owner frame retires. */
static const struct vm_cell_type environment_mark_type = {
	"performance-mark", environment_mark_trace, NULL, VM_CELL_FIXED
};
#endif

/* Distinct private native-operation identities brand ordinary extensible wrappers without virtual properties. */
static const struct vm_native_operations environment_timeline_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Entry branding cannot be obtained through a mutable JS prototype or constructor property. */
static const struct vm_native_operations environment_mark_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* The brands of performance.timing and performance.navigation, whose state is the timeline of their window. */
static const struct vm_native_operations environment_timing_record_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* performance.navigation's, apart from performance.timing's so that neither passes for the other. */
static const struct vm_native_operations environment_navigation_record_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* performance.eventCounts's brand, whose state is the timeline of its window. */
static const struct vm_native_operations environment_event_counts_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Getter part order is shared only by native installation and the immutable entry reader. */
static const char *const environment_entry_parts[] = {
	"name", "entryType", "startTime", "duration", "detail",
	"paintTime", "presentationTime", "navigationId"
};

/* The members a resource entry adds, in the order toJSON gives them. */
static const char *const environment_resource_parts[] = {
	"initiatorType", "deliveryType", "nextHopProtocol", "renderBlockingStatus", "contentType", "contentEncoding",
	"workerStart", "workerRouterEvaluationStart", "workerCacheLookupStart", "workerMatchedSourceType",
	"workerFinalSourceType", "redirectStart", "redirectEnd", "fetchStart", "domainLookupStart", "domainLookupEnd",
	"connectStart", "secureConnectionStart", "connectEnd", "requestStart", "responseStart",
	"firstInterimResponseStart", "finalResponseHeadersStart", "responseEnd", "transferSize", "encodedBodySize",
	"decodedBodySize", "responseStatus", "serverTiming", NULL
};

/* The indexes of environment_resource_parts. */
enum {
	ENVIRONMENT_PART_INITIATOR_TYPE,
	ENVIRONMENT_PART_DELIVERY_TYPE,
	ENVIRONMENT_PART_NEXT_HOP_PROTOCOL,
	ENVIRONMENT_PART_RENDER_BLOCKING_STATUS,
	ENVIRONMENT_PART_CONTENT_TYPE,
	ENVIRONMENT_PART_CONTENT_ENCODING,
	ENVIRONMENT_PART_WORKER_START,
	ENVIRONMENT_PART_WORKER_ROUTER_EVALUATION_START,
	ENVIRONMENT_PART_WORKER_CACHE_LOOKUP_START,
	ENVIRONMENT_PART_WORKER_MATCHED_SOURCE_TYPE,
	ENVIRONMENT_PART_WORKER_FINAL_SOURCE_TYPE,
	ENVIRONMENT_PART_REDIRECT_START,
	ENVIRONMENT_PART_REDIRECT_END,
	ENVIRONMENT_PART_FETCH_START,
	ENVIRONMENT_PART_DOMAIN_LOOKUP_START,
	ENVIRONMENT_PART_DOMAIN_LOOKUP_END,
	ENVIRONMENT_PART_CONNECT_START,
	ENVIRONMENT_PART_SECURE_CONNECTION_START,
	ENVIRONMENT_PART_CONNECT_END,
	ENVIRONMENT_PART_REQUEST_START,
	ENVIRONMENT_PART_RESPONSE_START,
	ENVIRONMENT_PART_FIRST_INTERIM_RESPONSE_START,
	ENVIRONMENT_PART_FINAL_RESPONSE_HEADERS_START,
	ENVIRONMENT_PART_RESPONSE_END,
	ENVIRONMENT_PART_TRANSFER_SIZE,
	ENVIRONMENT_PART_ENCODED_BODY_SIZE,
	ENVIRONMENT_PART_DECODED_BODY_SIZE,
	ENVIRONMENT_PART_RESPONSE_STATUS,
	ENVIRONMENT_PART_SERVER_TIMING
};

/* The entryType of each kind of entry, by its ENVIRONMENT_ENTRY_*.  The table is constant for the life of the program. */
static const char *const environment_entry_types[] = {
	"mark", "resource", "navigation", "measure", "visibility-state", "paint", "event", "first-input", NULL
};

/* What PerformanceObserver.supportedEntryTypes lists, in its order.  The table is constant for the life of the program. */
static const char *const environment_supported_entry_types[] = {
	"event", "first-input", "mark", "measure", "navigation", "paint", "resource", "visibility-state", NULL
};

/*
 * The types performance.eventCounts counts, in the order it lists them: the
 * events the Event Timing of user input reports.  The table is constant for
 * the life of the program.
 */
static const char *const environment_counted_types[] = {
	"pointerdown", "touchend", "input", "keydown", "mouseleave", "mouseenter", "drop", "beforeinput",
	"pointerenter", "dragend", "pointercancel", "compositionupdate", "mousedown", "dragleave", "dragover",
	"mouseup", "pointerover", "lostpointercapture", "mouseover", "gotpointercapture", "dblclick", "keyup",
	"keypress", "pointerup", "compositionstart", "auxclick", "dragstart", "touchstart", "compositionend",
	"pointerout", "dragenter", "touchcancel", "click", "contextmenu", "mouseout", "pointerleave"
};

/* How many types are counted. */
#define ENVIRONMENT_COUNTED_TYPES	(sizeof(environment_counted_types) / sizeof(environment_counted_types[0]))

/* What a snapshot of performance.eventCounts holds of each type: its name, its count or both. */
enum {
	ENVIRONMENT_COUNT_KEYS,
	ENVIRONMENT_COUNT_VALUES,
	ENVIRONMENT_COUNT_ENTRIES
};

/* The members a navigation entry adds to a resource entry's, in the order toJSON gives them. */
static const char *const environment_navigation_parts[] = {
	"unloadEventStart", "unloadEventEnd", "domInteractive", "domContentLoadedEventStart", "domContentLoadedEventEnd",
	"domComplete", "loadEventStart", "loadEventEnd", "type", "redirectCount", "activationStart",
	"criticalCHRestart", "notRestoredReasons", "confidence", NULL
};

/* The indexes of environment_navigation_parts. */
enum {
	ENVIRONMENT_PART_UNLOAD_EVENT_START,
	ENVIRONMENT_PART_UNLOAD_EVENT_END,
	ENVIRONMENT_PART_DOM_INTERACTIVE,
	ENVIRONMENT_PART_DOM_CONTENT_LOADED_EVENT_START,
	ENVIRONMENT_PART_DOM_CONTENT_LOADED_EVENT_END,
	ENVIRONMENT_PART_DOM_COMPLETE,
	ENVIRONMENT_PART_LOAD_EVENT_START,
	ENVIRONMENT_PART_LOAD_EVENT_END,
	ENVIRONMENT_PART_NAVIGATION_TYPE,
	ENVIRONMENT_PART_REDIRECT_COUNT,
	ENVIRONMENT_PART_ACTIVATION_START,
	ENVIRONMENT_PART_CRITICAL_CH_RESTART,
	ENVIRONMENT_PART_NOT_RESTORED_REASONS,
	ENVIRONMENT_PART_CONFIDENCE
};

/* Entry serialization reports common fields without exposing mark detail or mutable native storage. */
static const struct bind_operation environment_entry_operations[] = {
	{ "toJSON", 0, environment_mark_json },
	{ NULL, 0, NULL }
};

/* PerformanceEntry instances originate from concrete native timeline producers. */
const struct bind_interface bind_performance_entry_interface = {
	"PerformanceEntry", BIND_NO_PARENT, 0, NULL, NULL, environment_entry_operations, NULL
};

/* Paint timing entries serialize their own mixin attributes alongside the base entry fields. */
static const struct bind_operation environment_paint_operations[] = {
	{ "toJSON", 0, environment_paint_json },
	{ NULL, 0, NULL }
};

/* Direct construction makes a genuine mark without adding it to any performance buffer. */
const struct bind_interface bind_performance_mark_interface = {
	"PerformanceMark", BIND_PERFORMANCE_ENTRY, 1, environment_mark_construct, NULL, NULL, NULL
};

/* PerformancePaintTiming instances are created only by the browser's paint timing producer. */
const struct bind_interface bind_performance_paint_timing_interface = {
	"PerformancePaintTiming", BIND_PERFORMANCE_ENTRY, 0, NULL, NULL, environment_paint_operations, NULL
};

/*
 * The attributes of Performance.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute environment_performance_attributes[] = {
	{ "timeOrigin", environment_performance_time_origin, NULL },
	{ "timing", environment_performance_timing, NULL },
	{ "navigation", environment_performance_navigation, NULL },
	{ "eventCounts", environment_performance_event_counts, NULL },
	{ "interactionCount", environment_performance_interaction_count, NULL },
	{ NULL, NULL, NULL }
};

/*
 * Native mark and resource production, selection and clearing share the real timeline.
 * The table is constant for the life of the program.
 */
static const struct bind_operation environment_performance_operations[] = {
	{ "now", 0, environment_performance_now },
	{ "getEntries", 0, environment_performance_entries },
	{ "getEntriesByType", 1, environment_performance_by_type },
	{ "getEntriesByName", 1, environment_performance_by_name },
	{ "mark", 1, environment_performance_mark },
	{ "measure", 1, environment_performance_measure },
	{ "clearMarks", 0, environment_performance_clear_marks },
	{ "clearMeasures", 0, environment_performance_clear_measures },
	{ "clearResourceTimings", 0, environment_performance_clear_resources },
	{ "setResourceTimingBufferSize", 1, environment_performance_set_resource_limit },
	{ "toJSON", 0, environment_performance_json },
	{ NULL, 0, NULL }
};

/*
 * The Performance interface.
 */
const struct bind_interface bind_performance_interface = {
	"Performance", BIND_EVENT_TARGET, 0, NULL, environment_performance_attributes, environment_performance_operations, NULL
};

/*
 * The operations of Location (the parts are accessors added by
 * environment_install_location; the prelude then makes each member the
 * location object's own).  The table is constant for the life of
 * the program.
 */
static const struct bind_operation environment_location_operations[] = {
	{ "toString", 0, environment_location_to_string },
	{ NULL, 0, NULL }
};

/*
 * The Location interface.
 */
const struct bind_interface bind_location_interface = {
	"Location", BIND_NO_PARENT, 0, NULL, NULL, environment_location_operations, NULL
};

/* Helpers not referenced by constant initializers follow the file-scope tables. */
static size_t environment_layout_find(const struct environment_layout_observer *observer, const struct dom_node *node);
static struct dom_node *environment_layout_target_node(const struct environment_layout_observer *observer, size_t index);
static vm_value environment_layout_target_value(const struct environment_layout_observer *observer, size_t index);
static void environment_layout_remove_at(struct bind_window *window, struct environment_layout_observer *observer, size_t position);
#if VM_HEAP_NEW
static void environment_layout_unwatch_all(struct environment_layout_observer *observer);
static void environment_layout_target_lost(struct vm_cell *cell, struct dom_element *element);
#endif
static int environment_performance_observer_of(struct vm_realm *realm, vm_value receiver, struct environment_performance_observer **observer);
static int environment_performance_list_of(struct vm_realm *realm, vm_value receiver, struct environment_performance_list **list);
static int environment_performance_entry_types(struct vm_realm *realm, vm_value sequence, int *types);
static int environment_performance_schedule(struct environment_timeline *timeline);
static int environment_performance_queue_entry(struct vm_heap *heap, struct environment_timeline *timeline, vm_value entry, int kind);
static int environment_event_hover(int type);
static int environment_event_wanted(const struct environment_timeline *timeline, double duration);
static int environment_event_entry(struct bind_window *window, struct environment_timeline *timeline, size_t index, double duration, int kind, vm_value *entry);
static void environment_event_present(struct bind_window *window, struct environment_timeline *timeline, size_t index, double now);
static void environment_event_drop(struct environment_timeline *timeline, size_t index);
static int environment_timeline_insert(struct vm_heap *heap, struct environment_timeline *timeline, vm_value value);
static int environment_resource_value(struct vm_realm *realm, const struct environment_mark *mark, int part, vm_value *value);
static void environment_resource_times(const struct bind_resource_timing *resource, double end, int64_t end_us, double *times);
static double environment_resource_moment(double end, int64_t finished_us, int64_t step_us);
static double environment_resource_after(double moment, double before);
static struct environment_mark *environment_entry_alloc(struct vm_heap *heap, struct vm_string *name, int kind);
static struct vm_object *environment_entry_wrap(struct vm_heap *heap, struct vm_object *prototype, struct environment_mark *mark);
static int environment_entry_kind(const struct vm_string *name);
static double environment_entry_duration(const struct environment_mark *mark);
static int environment_navigation_ensure(struct environment_timeline *timeline);
static int environment_navigation_value(struct vm_realm *realm, const struct environment_mark *mark, int part, vm_value *value);
static int environment_timeline_observed(const struct environment_timeline *timeline, int kind);
static int environment_visibility_keep(struct environment_timeline *timeline, double start, int hidden);
static int environment_visibility_ensure(struct environment_timeline *timeline, vm_value *last);
static int environment_paint_ensure(struct environment_timeline *timeline, vm_value *created, size_t *created_count);
static int environment_interface_prototype(struct bind_window *window, const char *name, struct vm_object **prototype);
static int environment_member_called(const struct vm_realm *realm, const char **interface, const char **member);
static int environment_name_index(const char *const *names, const char *name);
static int environment_entry_rank(int kind);
static double environment_timing_moment(const struct environment_timeline *timeline, size_t index);
static double environment_timing_value(const struct environment_timeline *timeline, size_t index);
static int environment_navigation_number(const struct environment_timeline *timeline);
static int environment_record_make(struct environment_timeline *timeline, const char *name, const struct vm_native_operations *brand, struct vm_object **record);
static int environment_timeline_clear(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, int kind, vm_value *result);
static int environment_detail_clone(struct vm_realm *realm, const struct bind_window *window, vm_value detail, vm_value *result);
static int environment_measure_options(struct vm_realm *realm, vm_value options, vm_value *detail, int *has_duration, double *duration, vm_value *end, vm_value *start);
static int environment_measure_mark(struct vm_realm *realm, vm_value value, vm_value *mark);
static int environment_measure_time(struct vm_realm *realm, const struct environment_timeline *timeline, const struct vm_string *measure, vm_value value, double *time);
static int environment_measure_legacy(struct vm_realm *realm, const struct environment_timeline *timeline, size_t index, double *time);
static int environment_measure_throw(struct vm_realm *realm, const char *exception, const char *before, vm_value name, const char *after);
static const char *environment_entry_type_name(int kind);
static void environment_performance_list_sort(struct wb_vector *buffer);
static int environment_performance_list_create(struct vm_realm *realm, struct environment_timeline *timeline, struct wb_vector *records, vm_value *result);
static int environment_performance_dispatch(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_list_snapshot(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, int mode, vm_value *result);
static int environment_performance_supported_types(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_enumerate(struct vm_realm *realm, struct vm_object *prototype, const struct bind_operation *operation);
static int environment_install_performance_observer(struct bind_window *window, struct environment_timeline *timeline);
static int environment_entries_snapshot(struct vm_realm *realm, const struct wb_vector *buffer, const vm_value *args, unsigned count, int mode, vm_value *result);
static int environment_timeline_of(struct vm_realm *realm, vm_value receiver, struct environment_timeline **timeline);
static int environment_timeline_branded(struct vm_realm *realm, vm_value receiver, const struct vm_native_operations *brand, struct environment_timeline **timeline);
static int environment_event_counts_of(struct vm_realm *realm, vm_value receiver, struct bind_window **window);
static int environment_event_counts_snapshot(struct vm_realm *realm, vm_value receiver, int part, vm_value *result);
static int environment_counted_type_index(const struct vm_text *type);
static uint32_t environment_event_count(const struct bind_window *window, size_t index);
static int environment_mark_of(struct vm_realm *realm, vm_value receiver, int kinds, struct environment_mark **mark);
static vm_value environment_navigation_id(struct vm_realm *realm);
static int environment_entry_json(struct vm_realm *realm, const struct environment_mark *mark, vm_value *result);
static int environment_mark_create(struct vm_realm *realm, const vm_value *args, unsigned count, struct environment_timeline *timeline, int construct, vm_value *result);
static int environment_mark_part(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int environment_performance_snapshot(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, int mode, vm_value *result);
static int environment_install_entry_tag(struct vm_realm *realm, struct vm_object *prototype, const char *name);
static int environment_install_mark_fields(struct bind_window *window);
static int environment_install_performance(struct bind_window *window);
static int environment_install_factory(struct bind_window *window, const char *name, vm_native construct, int interface);
static int environment_install_window(struct bind_window *window);
static int environment_instance(struct bind_window *window, int interface, const char *global, int replaceable, struct vm_object **object);
static int environment_numbers(struct vm_realm *realm, struct vm_object *object, const struct environment_number *table);
static int environment_part_accessor(struct vm_realm *realm, struct vm_object *object, const char *name, vm_native getter, vm_native setter, int part);
static int environment_empty_array(struct vm_realm *realm, vm_value *value);
static int environment_screen_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_name_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_device_pixel_ratio(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_location_part(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_location_ancestors(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_fragment_find(struct bind_window *window, const char *bytes, size_t length, struct dom_node **target);
static int environment_reveal_target(struct bind_window *window, struct dom_node *target);
static struct dom_node *environment_reveal_parent(const struct dom_node *node);
static int environment_scroll_to_element(struct bind_window *window, const struct wb_buffer *fragment, int stay, int *found);
static int environment_scroll_to_text(struct bind_window *window, int stay, int loading, int still, int *shown);
static int environment_hidden_until_found(const struct vm_string *value);
static int environment_open_details(struct vm_realm *realm, struct dom_element *element);
static int environment_image_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_option_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_outer_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_atob(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_btoa(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int environment_base64_value(uint16_t unit);
static int environment_layout_unreported(const struct environment_layout_observer *observer, size_t index);

/*
 * Marks observer state retained by a window rather than by permanent roots.
 */
void
bind_environment_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct environment_layout_observer *observer;
	struct vm_cell **pending;
#if VM_HEAP_NEW
	struct vm_cell *target_cell;
#else
	vm_value *targets;
#endif
	size_t index;
	size_t target;
	int unreported;

	/* Observers with records or transient registrations to settle belong to the window until the checkpoint. */
	bind_mutation_trace(heap, window);

	/* The performance buffer, which resource entries are added to without the performance object. */
	VM_HEAP_VISIT_FIELD(heap, window->performance_timeline);
	VM_HEAP_VISIT_FIELD(heap, window->structured_clone);
	VM_HEAP_VISIT_FIELD(heap, window->stored_clone);

	/* A layout observer with entries waits for their delivery; one that only watches is kept by its targets. */
	pending = window->layout_pending.items;
	for (index = window->layout_pending.count; index > 0; index--) {
		observer = (struct environment_layout_observer *)pending[index - 1U];
		if (observer->records.count != 0) {
			vm_heap_visit(heap, &pending[index - 1U]);
		}
#if !VM_HEAP_NEW
		else {
			/* The cell may not be marked yet: it may be handed over, as its clear runs before the sweep. */
			vm_heap_add_weak(heap, pending[index - 1U], &environment_layout_weak_part);
		}
#endif

		/* A target not reported yet is reported by the next update even when nothing else holds it: observing it promised that. */
#if !VM_HEAP_NEW
		targets = observer->targets.items;
#endif
		for (target = 0; target < observer->targets.count; target++) {
			unreported = environment_layout_unreported(observer, target);
			if (!unreported)
				continue;
#if VM_HEAP_NEW
			target_cell = &environment_layout_target_node(observer, target)->cell;
			vm_heap_visit(heap, &target_cell);
#else
			vm_heap_visit_value(heap, &targets[target]);
#endif
		}
	}

	/* The ones the running update serves keep their targets too: the update counts on each one's place. */
	pending = window->layout_serving.items;
	for (index = 0; index < window->layout_serving.count; index++) {
		observer = (struct environment_layout_observer *)pending[index];
		vm_heap_visit(heap, &pending[index]);
#if VM_HEAP_NEW
		for (target = 0; target < observer->targets.count; target++) {
			target_cell = &environment_layout_target_node(observer, target)->cell;
			vm_heap_visit(heap, &target_cell);
		}
#else
		targets = observer->targets.items;
		for (target = 0; target < observer->targets.count; target++)
			vm_heap_visit_value(heap, &targets[target]);
#endif
	}

	/* The function of the task that delivers the entries, and the pending scroll events. */
	vm_heap_visit(heap, &window->intersection_notify);
	vm_heap_visit(heap, &window->visibility_notify);
	vm_heap_visit(heap, &window->intersection_wake);
	bind_scroll_trace(heap, window);

	/* Succeeded: every pending observer's references are visible. */
	return;
}

/*
 * Disconnects pending observer deliveries without invalidating saved objects.
 */
void
bind_environment_disconnect(
	struct bind_window *window)
{
	struct environment_layout_observer *observer;
	struct vm_cell **pending;
	size_t index;

	/* A detached window hears of no more changes of the cookies. */
	bind_cookie_watch_end(window);

	/* Saved observer objects can still inspect or change their backend later, but nothing waits for delivery. */
	bind_mutation_disconnect(window);

	/* The layout observers lose what they wait for, and no rendering update or task is asked for. */
	pending = window->layout_pending.items;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (struct environment_layout_observer *)pending[index];
#if VM_HEAP_NEW
		environment_layout_unwatch_all(observer);
#endif
		wb_vector_clear(&observer->targets);
		wb_vector_clear(&observer->previous);
		wb_vector_clear(&observer->observations);
		wb_vector_clear(&observer->records);
		observer->listed = 0;
		observer->window = NULL;
	}
	window->intersection_count = 0;
	window->resize_count = 0;
	window->lazy_pending = 0;
	wb_vector_clear(&window->layout_pending);
	wb_vector_clear(&window->layout_serving);
	wb_vector_clear(&window->scroll_pending);
	wb_vector_clear(&window->frame_callbacks);
	window->rendering_requested = 0;
	window->intersection_task_queued = 0;
	window->intersection_wake_queued = 0;
	window->intersection_wake = NULL;

	/* Succeeded: there are no pending records to deliver. */
	return;
}

/*
 * Makes the window's environment: navigator, screen, performance,
 * location, the Image constructor and the window's plain properties.
 */
int
bind_environment_install(
	struct bind_window *window)
{
	int error;

	/* The moment the window was made, until its first time fixes performance.timeOrigin. */
	window->time_origin = bind_epoch_milliseconds();

	/* navigator. */
	error = environment_install_navigator(window);
	if (error != 0)
		return error;

	/* screen. */
	error = environment_install_screen(window);
	if (error != 0)
		return error;

	/* performance. */
	error = environment_install_performance(window);
	if (error != 0)
		return error;

	/* location, which the document reports too. */
	error = environment_install_location(window);
	if (error != 0)
		return error;

	/* Image and Option. */
	error = environment_install_factory(window, "Image", environment_image_construct, BIND_HTML_IMAGE_ELEMENT);
	if (error != 0)
		return error;
	error = environment_install_factory(window, "Option", environment_option_construct, BIND_HTML_OPTION_ELEMENT);
	if (error != 0)
		return error;

	/* The window's own plain properties. */
	error = environment_install_window(window);
	if (error != 0)
		return error;

	/* The pieces written in the page's own language (AbortController, URL, Intl, ...). */
	error = bind_install_prelude(window);
	if (error != 0)
		return error;

	/* Succeeded: the environment is on the global object. */
	return 0;
}

/*
 * Takes up the change of an <img> that waited for the microtask checkpoint, unless its load took it up since.  One in a
 * document with no live window keeps it waiting: it is taken up when the element goes into a document that has one.
 */
static int
image_update_job(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	element = (struct dom_element *)vm_value_as_cell(js_builtin_callee(realm)->data);
	element->image_update_job_queued = 0;
	window = element->node.document->view;
	if (!element->image_update_queued || window == NULL || window->detached || window->host.image == NULL ||
	    bind_template_inert(&element->node))
		return 0;
	return window->host.image(window->host.context, element, 1, NULL);
}

/*
 * Makes an <img> load again once the script that changed its source, loading mode or picture is done (at the next
 * microtask checkpoint), so that what the script set after (loading=lazy, another source) counts; a script that asks
 * for its state before takes the change up at once.
 */
int
bind_image_update_queue(
	struct bind_window *window,
	struct dom_element *element)
{
	struct vm_function *function;
	struct vm_cell *roots[2];
	unsigned registered;
	int status;

	/* One queued microtask serves all the changes until it runs (unless the queue was dropped since). */
	element->image_update_queued = 1;
	dom_node_propagate_flags(&element->node, DOM_NODE_IMAGE_PENDING);
	if (element->image_update_job_queued && element->image_update_generation == vm_jobs_generation(window->realm->heap))
		return 0;
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	registered = 0U;
	status = vm_heap_add_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;
	status = js_builtin_function(window->realm, "image update", 0, image_update_job, NULL, &function);
	if (status != 0)
		goto cleanup;
	roots[1] = &function->object.cell;
	status = vm_heap_add_root(window->realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;
	function->data = vm_value_cell(element);
	status = vm_enqueue_job(window->realm, vm_value_cell(function), VM_VALUE_UNDEFINED);
	if (status == 0) {
		element->image_update_job_queued = 1;
		element->image_update_generation = vm_jobs_generation(window->realm->heap);
	}

cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(window->realm->heap, &roots[registered]);
	}
	return status;
}

/* Tells whether an <img>'s waiting change is left to the microtask queued for it: one is queued, and runs in a live window. */
int
bind_image_update_waits(
	const struct dom_element *element)
{
	const struct bind_window *window;

	window = element->node.document->view;
	return element->image_update_queued && element->image_update_job_queued && window != NULL && !window->detached &&
	    element->image_update_generation == vm_jobs_generation(window->realm->heap);
}

/*
 * Makes the <img> children of a <picture> that follow one of its <source> children choose their picture again (the
 * source's attributes or its going in changed which they take); each loads anew once the script is done, its load or
 * error event to follow.
 * An <img> that went into a <picture> after it loaded chooses again too.  Any other node does nothing.
 */
int
bind_picture_images_restart(
	struct bind_window *window,
	struct dom_node *source)
{
	struct dom_element *element;
	struct dom_node *walk;
	int status;

	/* An image that has loaded and is put under a picture: the picture's sources may choose another. */
	if (window != NULL && window->host.image != NULL && source->parent != NULL &&
	    dom_element_is(source, DOM_NS_HTML, DOM_TAG_IMG) && dom_element_is(source->parent, DOM_NS_HTML, DOM_TAG_PICTURE) &&
	    ((struct dom_element *)source)->image_watched) {
		element = (struct dom_element *)source;
		if (element->image_restart_generation == element->node.document->generation)
			return 0;
		status = bind_image_update_queue(window, element);
		element->image_restart_generation = element->node.document->generation;
		return status;
	}
	if (window == NULL || window->host.image == NULL || source->parent == NULL ||
	    !dom_element_is(source, DOM_NS_HTML, DOM_TAG_SOURCE) || !dom_element_is(source->parent, DOM_NS_HTML, DOM_TAG_PICTURE))
		return 0;
	for (walk = source->next; walk != NULL; walk = walk->next) {
		if (!dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG))
			continue;
		status = bind_image_update_queue(window, (struct dom_element *)walk);
		((struct dom_element *)walk)->image_restart_generation = walk->document->generation;
		if (status != 0)
			return status;
	}
	return 0;
}

/* Drops the submission planned for the document an iframe shows when its src or srcdoc changes. */
static void
environment_source_changed(
	struct dom_element *element,
	const struct vm_string *name)
{
	struct bind_window *child;
	int source;
	int srcdoc;

	/* Only the attributes that say what the frame shows. */
	source = vm_string_equal_ascii(name, "src");
	srcdoc = vm_string_equal_ascii(name, "srcdoc");
	if (!source && !srcdoc)
		return;

	/* A frame that shows no document of this agent has none planned. */
	child = bind_frame_child(&element->node);
	if (child == NULL)
		return;
	child->navigation_serial++;
	child->planned_form = 0;
}

/*
 * Tells whether an attribute of an HTML element may change what holds the
 * rendering back: a link's or a style's own attributes, and, while something
 * is waited for, an id or a name a rel=expect link may name.
 */
static int
environment_blocking_attribute(
	struct bind_window *window,
	const struct dom_element *element,
	const struct vm_string *name)
{
	int matched;
	int blocked;

	/* What a link says it is, and where from. */
	if (element->tag == DOM_TAG_LINK) {
		matched = vm_string_equal_ascii(name, "rel") || vm_string_equal_ascii(name, "href") ||
		    vm_string_equal_ascii(name, "disabled");
		if (matched)
			return 1;
	}

	/* What either says of blocking, and for which media. */
	if (element->tag == DOM_TAG_LINK || element->tag == DOM_TAG_STYLE) {
		matched = vm_string_equal_ascii(name, "media") || vm_string_equal_ascii(name, "blocking");
		if (matched)
			return 1;
	}

	/* A script's mark, which may end its wait. */
	if (element->tag == DOM_TAG_SCRIPT) {
		matched = vm_string_equal_ascii(name, "blocking");
		if (matched)
			return 1;
	}

	/* A name an expect link may wait for. */
	matched = vm_string_equal_ascii(name, "id") || vm_string_equal_ascii(name, "name");
	if (!matched || window->host.render_blocked == NULL)
		return 0;
	blocked = window->host.render_blocked(window->host.context);
	return blocked;
}

/* Tells whether an attribute of an element (of no namespace) is now other than it was (old_value NULL: it was not there). */
static int
environment_value_changed(
	const struct dom_element *element,
	const char *name,
	const struct vm_string *old_value)
{
	const struct vm_string *value;
	int same;

	/* It came or went, or did neither. */
	value = dom_attribute_ascii(element, name);
	if (value == NULL || old_value == NULL)
		return value != old_value;

	/* Its value against the one of before. */
	same = vm_string_equal(old_value, value);
	return !same;
}

/*
 * Queues ordinary attribute snapshots for the native observer registrations
 * of a Document, with or without an active window.
 */
int
bind_environment_attribute_mutation(
	struct dom_document *document,
	struct dom_element *element,
	struct vm_string *name,
	int ns,
	struct vm_string *namespace_uri,
	struct vm_string *old_value)
{
	struct bind_window *window;
	struct bind_window *toggle_window;
	struct vm_cell *roots[4];
	unsigned registered;
	int handler_type;
	int existed;
	int toggled;
	int exclusive;
	int linked;
	int named;
	int reload;
	int source;
	int cross;
	int blocks;
	int status;

	window = document->view;
	if (window != NULL && window->detached)
		window = NULL;
	toggle_window = bind_document_window(document);
	if (toggle_window != NULL && toggle_window->detached)
		toggle_window = NULL;

	/* A new source of an iframe navigates it, which drops a submission planned for the document it shows. */
	if (ns == DOM_NS_NONE && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME)
		environment_source_changed(element, name);

	/* Whether it is an event handler content attribute, decided before anything allocates. */
	handler_type = -1;
	if (ns == DOM_NS_NONE)
		handler_type = bind_handler_attribute_type(element, name);
	existed = old_value != NULL;

	/* Whether an SVG script's file reference, href or xlink:href, is now set (a new value of one counts). */
	linked = 0;
	if ((ns == DOM_NS_NONE || ns == DOM_NS_XLINK) && element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SCRIPT) {
		/* The tag is looked up without case; the script is the one named in lower case. */
		named = vm_string_equal_ascii(name, "href");
		if (named)
			named = vm_string_equal_ascii(element->local_name, "script");
		if (named && dom_element_find_attribute(element, ns, name) != NULL)
			linked = 1;
	}

	/* Whether a details element's open attribute came or went (not a new value of one it had), also decided first. */
	toggled = 0;
	if (toggle_window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS &&
	    vm_string_equal_ascii(name, "open"))
		toggled = existed != (dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL);

	/*
	 * Whether an open details element's group may now have two open: it opened (the others close) or its name
	 * changed (it closes itself), also decided first.
	 */
	exclusive = -1;
	if (ns == DOM_NS_NONE && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS &&
	    dom_attribute_ascii(element, "open") != NULL) {
		if (vm_string_equal_ascii(name, "open") && !existed)
			exclusive = 1;
		else if (vm_string_equal_ascii(name, "name"))
			exclusive = 0;
	}

	/* An image button whose source changed, or a button that became one, loads it as an <img> does. */
	if (window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_INPUT &&
	    dom_input_type(element) == DOM_INPUT_IMAGE &&
	    window->host.image != NULL &&
	    (vm_string_equal_ascii(name, "src") ||
	     (vm_string_equal_ascii(name, "type") && (old_value == NULL || !vm_string_equal(old_value, dom_attribute_ascii(element, "type"))))) &&
	    !bind_template_inert(&element->node)) {
		status = bind_image_update_queue(window, element);
		if (status != 0)
			return status;
	}

	/*
	 * An image whose source or CORS mode changed loads it again, its load or error event to follow, once the script is done.
	 * One of a template's inert contents document does not load.
	 */
	if (window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_IMG &&
	    window->host.image != NULL &&
	    (vm_string_equal_ascii(name, "src") || vm_string_equal_ascii(name, "srcset") || vm_string_equal_ascii(name, "sizes") ||
	     vm_string_equal_ascii(name, "crossorigin") || (vm_string_equal_ascii(name, "loading") && !element->image_watched)) &&
	    !bind_template_inert(&element->node)) {
		status = bind_image_update_queue(window, element);
		if (status != 0)
			return status;
	}

	/* An SVG <image> whose href or CORS mode changed loads it again, its load or error event to follow. */
	if (window != NULL &&
	    element->ns == DOM_NS_SVG &&
	    element->tag == DOM_TAG_IMAGE &&
	    window->host.image != NULL &&
	    ((ns == DOM_NS_NONE && (vm_string_equal_ascii(name, "href") || vm_string_equal_ascii(name, "crossorigin"))) ||
	     (ns == DOM_NS_XLINK && vm_string_equal_ascii(name, "href"))) &&
	    !bind_template_inert(&element->node)) {
		status = bind_image_update_queue(window, element);
		if (status != 0)
			return status;
	}

	/* A source of a picture whose choice changed makes the images after it choose again, a load or error event to follow. */
	if (window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_SOURCE &&
	    window->host.image != NULL &&
	    (vm_string_equal_ascii(name, "srcset") || vm_string_equal_ascii(name, "sizes") || vm_string_equal_ascii(name, "media") ||
	     vm_string_equal_ascii(name, "type") || vm_string_equal_ascii(name, "width") || vm_string_equal_ascii(name, "height")) &&
	    !bind_template_inert(&element->node)) {
		status = bind_picture_images_restart(window, &element->node);
		if (status != 0)
			return status;
	}

	/*
	 * A media element whose source changed loads again (taking the attribute away does not), and so does one whose
	 * crossorigin attribute came, went or got another value: its resource is asked for as the attribute now says.
	 */
	if (window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    (element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO) &&
	    window->host.media != NULL) {
		reload = 0;
		source = vm_string_equal_ascii(name, "src");
		cross = vm_string_equal_ascii(name, "crossorigin");
		if (source)
			reload = dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL;
		else if (cross)
			reload = environment_value_changed(element, "crossorigin", old_value);
		if (reload) {
			status = window->host.media(window->host.context, element, BIND_MEDIA_LOAD, -1.0, NULL);
			if (status != 0)
				return status;
		}
	}

	/* A source given again, the same value too, is one an iframe, object or embed loads from (the javascript: step below takes its own). */
	if (ns == DOM_NS_NONE && element->ns == DOM_NS_HTML && element->child_load_seen) {
		named = dom_embedder_source_named(element, name);
		if (named)
			element->child_set = 1;
	}

	/* The document an iframe's source given now makes takes what this one has now, not what it has once the load starts. */
	if (window != NULL && !window->detached && ns == DOM_NS_NONE && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME) &&
	    (vm_string_equal_ascii(name, "src") || vm_string_equal_ascii(name, "srcdoc")) && dom_is_connected(&element->node)) {
		status = bind_frame_source_note(window, element);
		if (status != 0)
			return status;
	}

	/*
	 * A connected iframe whose src attribute was set without srcdoc notifies
	 * the host so a javascript: URL queues a task without advancing child_epoch
	 * or running script synchronously.  All borrowed snapshots stay rooted in
	 * case queuing allocates (console warning or pending-load policy check).
	 */
	if (window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_IFRAME &&
	    window->host.frame_script != NULL &&
	    vm_string_equal_ascii(name, "src") &&
	    dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL &&
	    dom_attribute_ascii(element, "srcdoc") == NULL &&
	    element->node.document == window->document &&
	    dom_is_connected(&element->node)) {
		roots[0] = &element->node.cell;
		roots[1] = &name->cell;
		roots[2] = namespace_uri != NULL ? &namespace_uri->cell : NULL;
		roots[3] = old_value != NULL ? &old_value->cell : NULL;
		status = 0;
		for (registered = 0; registered < 4U; registered++) {
			status = vm_heap_add_root(document->heap, &roots[registered]);
			if (status != 0)
				break;
		}
		if (status == 0)
			status = window->host.frame_script(window->host.context, (struct dom_element *)roots[0], (struct vm_string *)roots[3]);
		while (registered != 0U) {
			registered--;
			vm_heap_remove_root(document->heap, &roots[registered]);
		}
		element = (struct dom_element *)roots[0];
		name = (struct vm_string *)roots[1];
		namespace_uri = (struct vm_string *)roots[2];
		old_value = (struct vm_string *)roots[3];
		document = element->node.document;
		if (status != 0)
			return status;
	}

	/* The observers registered on the element and on the ancestors that watch its subtree get their records. */
	status = bind_mutation_attribute(document, element, name, ns, namespace_uri, old_value);
	if (status != 0)
		return status;

	/* Form-associated custom elements hear of what the attribute changes for them, after their attribute records. */
	status = bind_mutation_forms_attribute(toggle_window, element, name, ns);
	if (status != 0)
		return status;

	/* A meta element whose pragma changed gives it again. */
	if (window != NULL && ns == DOM_NS_NONE && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_META) &&
	    (vm_string_equal_ascii(name, "http-equiv") || vm_string_equal_ascii(name, "content"))) {
		element->node.flags &= ~(uint32_t)DOM_NODE_META_PENDING;
		status = bind_csp_meta(window, element);
		if (status != 0)
			return status;
	}

	/* A style element whose type attribute changed re-evaluates its style block. */
	if (window != NULL && ns == DOM_NS_NONE && element->tag == DOM_TAG_STYLE &&
	    vm_string_equal_ascii(name, "type")) {
		status = bind_notify_style_parent(&element->node);
		if (status != 0)
			return status;
	}

	/* A connected link in a policy-governed document whose request attributes changed judges its resource anew. */
	if (window != NULL && !window->detached && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK &&
	    document->style_elem_governed && window->host.link_changed != NULL &&
	    dom_is_connected(&element->node) &&
	    (vm_string_equal_ascii(name, "href") ||
	     vm_string_equal_ascii(name, "rel") ||
	     vm_string_equal_ascii(name, "as") ||
	     vm_string_equal_ascii(name, "disabled") ||
	     vm_string_equal_ascii(name, "crossorigin") ||
	     vm_string_equal_ascii(name, "integrity") ||
	     vm_string_equal_ascii(name, "referrerpolicy") ||
	     (vm_string_equal_ascii(name, "title") && element->link_sheet_judge == NULL))) {
		status = window->host.link_changed(window->host.context, element);
		if (status != 0)
			return status;
	}

	/* What an attribute changes of the rendering's blocking elements is judged again. */
	if (window != NULL && !window->detached && ns == DOM_NS_NONE && window->host.blocking_changed != NULL &&
	    element->ns == DOM_NS_HTML && dom_is_connected(&element->node)) {
		blocks = environment_blocking_attribute(window, element, name);
		if (blocks)
			window->host.blocking_changed(window->host.context, element);
	}

	/* A script element whose src is set is prepared, through the insertion hook; one in a document without a window is only marked started, by the window the document is of. */
	if (toggle_window != NULL && ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SCRIPT &&
	    toggle_window->host.node_inserted != NULL &&
	    vm_string_equal_ascii(name, "src") &&
	    dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL) {
		status = toggle_window->host.node_inserted(toggle_window->host.context, &element->node);
		if (status != 0)
			return status;
	}

	/* An SVG script that gains or changes its file reference is prepared the same way. */
	if (toggle_window != NULL && linked && toggle_window->host.node_inserted != NULL) {
		status = toggle_window->host.node_inserted(toggle_window->host.context, &element->node);
		if (status != 0)
			return status;
	}

	/* One in a document whose window is gone is marked started. */
	if (toggle_window == NULL && ns == DOM_NS_NONE &&
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SCRIPT) &&
	    vm_string_equal_ascii(name, "src") && dom_is_connected(&element->node) &&
	    dom_element_find_attribute(element, DOM_NS_NONE, name) != NULL)
		element->node.flags |= DOM_NODE_SCRIPT_STARTED;

	/* So is an SVG one there that gained or changed its file reference. */
	if (toggle_window == NULL && linked && dom_is_connected(&element->node))
		element->node.flags |= DOM_NODE_SCRIPT_STARTED;

	/* An event handler content attribute's change reaches its handler. */
	if (handler_type >= 0) {
		status = bind_handler_attribute_changed(window, element, handler_type, existed);
		if (status != 0)
			return status;
	}

	/* A details element that opened or closed tells of it in a toggle task (one for all the changes before it runs). */
	if (toggled) {
		status = bind_details_queue_toggle(toggle_window, element);
		if (status != 0)
			return status;
	}

	/* At most one details of a name group stays open; the one that closes tells of it in its own toggle task. */
	if (exclusive >= 0) {
		status = dom_details_exclusive(element, exclusive);
		if (status != 0)
			return status;
	}

	/* A shown popover whose popover attribute now says another kind, or is gone, is hidden. */
	if (ns == DOM_NS_NONE && element->popover_open != 0 && vm_string_equal_ascii(name, "popover")) {
		status = bind_popover_changed(element);
		if (status != 0)
			return status;
	}

	/* Succeeded: all matching ordinary attribute registrations own their records. */
	return 0;
}

/*
 * Queues the records of one character data change for the active Document's native observer registrations.
 */
int
bind_environment_character_mutation(
	struct dom_document *document,
	struct dom_node *node,
	struct vm_string *old_value)
{
	int status;

	/* The observers registered on the node and on the ancestors that watch its subtree get their records. */
	status = bind_mutation_character_data(document, node, old_value);
	if (status != 0)
		return status;

	/* Succeeded: all matching registrations own their records. */
	return 0;
}

/*
 * Reads the real-time clock in milliseconds since 1970 (a whole number;
 * 0 when there is no clock).
 */
double
bind_epoch_milliseconds(void)
{
	int64_t now;

	/* The system's clock. */
	now = wb_os_wall_ns();

	/* Succeeded: the whole milliseconds. */
	return (double)(now / 1000000);
}

/*
 * Makes a string of one part of the document's location (a
 * BIND_LOCATION_*), as the host reads it from the page's URL; the empty
 * string when the host has no location.
 */
int
bind_location_part(
	struct bind_window *window,
	int part,
	vm_value *value)
{
	struct wb_buffer text;
	struct vm_string *string;
	int error;

	/* The host writes the part. */
	wb_buffer_init(&text);
	error = 0;
	if (window->owned) {
		error = bind_frame_location(window, part, &text);
	} else if (window->host.location != NULL) {
		error = window->host.location(window->host.context, part, &text);
	}

	/* A failed owned URL or host component cannot publish partial text. */
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* The string, from the UTF-8 text. */
	string = vm_string_from_utf8(window->realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the part's string. */
	*value = vm_value_cell(string);
	return 0;
}

/*
 * Scrolls to what a navigation within the document names: the text of a
 * waiting text directive, or else the element the fragment names, revealing
 * its hidden ancestors.
 *
 * The fragment is UTF-8 text with or without its leading number sign; *found
 * says whether an element has the fragment, or else the decoded fragment, as
 * its id, or an a element as its name, or whether text was scrolled to (or
 * is still looked for).  With stay, a frame's document is scrolled and the
 * documents above it are left where they are.
 */
int
bind_scroll_to_fragment(
	struct bind_window *window,
	const struct wb_buffer *fragment,
	int stay,
	int *found)
{
	int incomplete;
	int shown;
	int pending;
	int error;

	/* A later navigation takes over what the load would have scrolled to again. */
	*found = 0;
	if (window->text_target != NULL)
		window->text_target->seek = 0;

	/* The text a waiting directive names goes first; while it is still looked for, no element is scrolled to. */
	incomplete = strcmp(window->ready_state, "complete");
	error = environment_scroll_to_text(window, stay, incomplete != 0, 0, &shown);
	if (error != 0)
		return error;
	pending = window->text_target != NULL && window->text_target->pending && window->text_target->allowed == BIND_TEXT_SCROLL;
	if (shown || pending) {
		*found = 1;
		return 0;
	}

	/* The element the fragment names. */
	error = environment_scroll_to_element(window, fragment, stay, found);
	if (error != 0)
		return error;

	/* Succeeded: the fragment is scrolled to, if anything is named. */
	return 0;
}

/* Scrolls to the element a fragment names, revealing its hidden ancestors (bind_scroll_to_fragment tells how). */
static int
environment_scroll_to_element(
	struct bind_window *window,
	const struct wb_buffer *fragment,
	int stay,
	int *found)
{
	struct dom_node *target;
	struct vm_cell *target_root;
	struct bind_box box;
	int placed;
	int moved;
	int error;

	*found = 0;

	/* A document that shows a PDF reads its own fragment, as a place in the PDF. */
	if (window->document->pdf_fragment != NULL) {
		placed = window->document->pdf_fragment(window->document, wb_buffer_string(fragment), fragment->length);
		if (placed) {
			*found = 1;
			return 0;
		}
	}

	/* The element the fragment names, which becomes the document's target (none when it names nothing). */
	target = window->document->target;
	error = bind_mark_fragment(window, fragment, found);
	if (error != 0 || !*found)
		return error;
	moved = !stay || window->document->target != target;
	target = window->document->target;

	/* The target stays alive while revealing runs scripts' toggle handlers. */
	target_root = &target->cell;
	error = vm_heap_add_root(window->realm->heap, &target_root);
	if (error != 0)
		return error;

	/* Reveals the target, then scrolls to it when it is still in the document and has a box. */
	error = environment_reveal_target(window, target);
	if (error == 0 && window->host.scroll_reveal != NULL)
		window->host.scroll_reveal(window->host.context, target);
	if (error == 0 &&
	    dom_is_inclusive_ancestor(&window->document->node, target) &&
	    window->host.node_box != NULL &&
	    window->host.node_box(window->host.context, target, &box) &&
	    target->type == DOM_ELEMENT)
		bind_scroll_target_into_view(window, (struct dom_element *)target, stay);

	/* Tab goes on from where the navigation went (a document that scrolls to the same target again as it loads moves nothing). */
	if (error == 0 && moved && target->type == DOM_ELEMENT && window->host.focus != NULL)
		error = window->host.focus(window->host.context, (struct dom_element *)target, BIND_FOCUS_FRAGMENT | BIND_FOCUS_KEEP_SCROLL);
	vm_heap_remove_root(window->realm->heap, &target_root);
	if (error != 0)
		return error;

	/* Succeeded: the target is shown. */
	return 0;
}

/*
 * Makes the element a fragment names (bind_scroll_to_fragment tells how) the document's target, and nothing the target when it
 * names none, without a scroll; *found says whether it names one.
 */
int
bind_mark_fragment(
	struct bind_window *window,
	const struct wb_buffer *fragment,
	int *found)
{
	struct dom_node *target;
	int error;

	/* The element the fragment names. */
	*found = 0;
	error = bind_fragment_target(window, fragment, &target);
	if (error != 0)
		return error;

	/* Another target than the one before changes what :target matches. */
	if (window->document->target != target) {
		window->document->target = target;
		dom_note_change(&window->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
	}
	if (target != NULL)
		*found = 1;

	/* Succeeded: the target is the fragment's. */
	return 0;
}

/*
 * Finds the element a fragment names, with or without its leading number
 * sign: as it is written first, then percent-decoded.  *target is NULL when
 * it names none.
 */
int
bind_fragment_target(
	struct bind_window *window,
	const struct wb_buffer *fragment,
	struct dom_node **target)
{
	struct wb_buffer decoded;
	const char *hash;
	size_t length;
	int error;

	/* Nothing names nothing. */
	*target = NULL;
	if (window->document == NULL || fragment->length == 0U)
		return 0;
	hash = wb_buffer_string(fragment);
	length = fragment->length;
	if (hash[0] == '#') {
		hash++;
		length--;
	}
	if (length == 0U)
		return 0;

	/* As it is written. */
	error = environment_fragment_find(window, hash, length, target);
	if (error != 0 || *target != NULL)
		return error;

	/* Else decoded. */
	wb_buffer_init(&decoded);
	error = net_percent_decode(hash, length, &decoded);
	if (error == 0)
		error = environment_fragment_find(window, (const char *)decoded.data, decoded.length, target);
	wb_buffer_release(&decoded);
	return error;
}

/*
 * Tells how a fragment's bytes name an element: by its id, by the name of an
 * a element, or not at all (*match is a BIND_FRAGMENT_*).
 */
int
bind_fragment_match(
	const struct dom_element *element,
	const char *bytes,
	size_t length,
	int *match)
{
	const struct vm_string *value;
	struct wb_buffer text;
	int same;
	int error;

	/* The id first. */
	*match = BIND_FRAGMENT_NONE;
	value = dom_attribute_ascii(element, "id");
	if (value != NULL) {
		wb_buffer_init(&text);
		error = vm_string_to_utf8(value, &text);
		same = error == 0 && text.length == length && memcmp(text.data, bytes, length) == 0;
		wb_buffer_release(&text);
		if (error != 0)
			return error;
		if (same) {
			*match = BIND_FRAGMENT_ID;
			return 0;
		}
	}

	/* Then an a element's name. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_A)
		return 0;
	value = dom_attribute_ascii(element, "name");
	if (value == NULL)
		return 0;
	wb_buffer_init(&text);
	error = vm_string_to_utf8(value, &text);
	same = error == 0 && text.length == length && memcmp(text.data, bytes, length) == 0;
	wb_buffer_release(&text);
	if (error != 0)
		return error;
	if (same)
		*match = BIND_FRAGMENT_NAME;

	/* Succeeded: *match says how it is named. */
	return 0;
}

/*
 * Scrolls to the fragment of the document's URL, as a document that has just been parsed does: the text its
 * directive names, or else the element it names, which becomes the target, is revealed and scrolled to; an empty
 * fragment or "top" (ASCII case-insensitively, once decoded) that names no element scrolls to the top.  Without
 * `last`, a later call of the load follows: text not yet found is looked for again then, and until then nothing else
 * is scrolled to.  *present says whether the URL has a fragment at all (one without changes nothing).
 */
int
bind_scroll_to_url_fragment(
	struct bind_window *window,
	int last,
	int *present)
{
	struct wb_buffer text;
	struct wb_buffer fragment;
	struct wb_buffer decoded;
	struct net_url url;
	int found;
	int shown;
	int pending;
	int top;
	int error;

	*present = 0;
	if (window->document == NULL || window->detached)
		return 0;

	/* The document's URL, and its fragment. */
	wb_buffer_init(&text);
	error = bind_document_url(window->document, 0, &text);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);
	wb_buffer_release(&text);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;
	if (url.fragment == NULL) {
		/* A URL that lost its fragment since may still have the text its history entry names. */
		net_url_release(&url);
		return environment_scroll_to_text(window, 1, !last, window->load_at_top, &shown);
	}
	*present = 1;
	wb_buffer_init(&fragment);
	error = wb_buffer_append_string(&fragment, url.fragment);
	net_url_release(&url);
	if (error != 0) {
		wb_buffer_release(&fragment);
		return error;
	}

	/* The text a waiting directive names, or the one found at the first call of the load. */
	error = environment_scroll_to_text(window, 1, !last, window->load_at_top, &shown);
	pending = window->text_target != NULL && window->text_target->pending && window->text_target->allowed == BIND_TEXT_SCROLL;
	if (error != 0 || shown || pending) {
		wb_buffer_release(&fragment);
		return error;
	}

	/* A directive leaves an empty fragment behind: it names no place, and going to the top would lay the page out for it. */
	if (fragment.length == 0U && window->text_target != NULL && window->text_target->arrived != NULL) {
		wb_buffer_release(&fragment);
		return 0;
	}

	/* A document that loads at its top has its target and no scroll. */
	found = 0;
	if (window->load_at_top) {
		error = bind_mark_fragment(window, &fragment, &found);
		wb_buffer_release(&fragment);
		return error;
	}

	/* The element it names becomes the target and is scrolled to. */
	error = environment_scroll_to_element(window, &fragment, 1, &found);
	if (error != 0) {
		wb_buffer_release(&fragment);
		return error;
	}

	/* None: an empty fragment or "top" is the top of the document. */
	top = 0;
	if (!found) {
		top = fragment.length == 0U;
		if (!top) {
			wb_buffer_init(&decoded);
			error = net_percent_decode(wb_buffer_string(&fragment), fragment.length, &decoded);
			if (error == 0)
				top = decoded.length == 3U &&
				    (((unsigned char)decoded.data[0] | 0x20U) == 't') &&
				    (((unsigned char)decoded.data[1] | 0x20U) == 'o') &&
				    (((unsigned char)decoded.data[2] | 0x20U) == 'p');
			wb_buffer_release(&decoded);
		}
	}
	wb_buffer_release(&fragment);
	if (error != 0)
		return error;
	if (top && window->host.scroll_to != NULL)
		window->host.scroll_to(window->host.context, 0.0, 0.0);

	/* Succeeded: the fragment is scrolled to. */
	return 0;
}

/* Makes navigator with its members. */
static int
environment_install_navigator(
	struct bind_window *window)
{
	const struct environment_navigator_member *member;
	struct vm_realm *realm;
	vm_value prototype;
	struct vm_object *navigator;
	struct vm_function *function;
	struct vm_property property;
	vm_native getter;
	vm_value constructor;
	vm_value key;
	int deleted;
	int found;
	int shown;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &constructor);
	vm_pin_local(window->realm->heap, &prototype);

	/* The members, in Chrome's order; an attribute's getter finds its member by its index. */
	realm = window->realm;
	prototype = vm_value_cell(window->prototypes[BIND_NAVIGATOR]);
	for (member = environment_navigator_members; member->name != NULL; member++) {
		if (member->kind == ENVIRONMENT_NAVIGATOR_METHOD) {
			error = js_builtin_function(realm, member->name, (unsigned)member->number, member->native, NULL, &function);
			if (error == 0)
				error = js_builtin_value(realm, vm_object_of(prototype), member->name, vm_value_cell(function), JS_BUILTIN_METHOD | VM_PROPERTY_ENUMERABLE);
		} else if (member->kind == ENVIRONMENT_NAVIGATOR_FROZEN) {
			error = environment_navigator_frozen(realm, vm_object_of(prototype), member);
		} else {
			getter = environment_navigator_constant;
			if (member->kind == ENVIRONMENT_NAVIGATOR_HOST)
				getter = member->native;
			error = environment_part_accessor(realm, vm_object_of(prototype), member->name, getter, NULL, (int)(member - environment_navigator_members));
		}
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* WebGPU's GPU and the features of its language, only when BROWSER_WEBGPU asks for them (bind/webgpu.c). */
	shown = bind_webgpu_shown();
	if (shown) {
		error = js_builtin_accessor_flags(realm, vm_object_of(prototype), "gpu", environment_navigator_gpu, NULL, VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
		if (error == 0)
			error = bind_webgpu_install(window);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The constructor follows the members, as in Chrome (the interface was made with it first). */
	key = vm_key_from_ascii(realm->heap, "constructor");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	found = vm_object_get_own(realm->heap, vm_object_of(prototype), key, &property);
	if (found < 0) {
		error = vm_lookup_status(found);
		return vm_pin_return(window->realm->heap, mark, error);
	}
	if (found == 0)
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	constructor = *property.value;
	error = vm_object_delete(realm->heap, vm_object_of(prototype), key, &deleted);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "constructor", constructor, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The window's navigator, which its members know by its identity. */
	error = environment_instance(window, BIND_NAVIGATOR, "navigator", 0, &navigator);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	navigator->native_operations = &environment_navigator_native;

	/* clientInformation is the navigator, under its older name. */
	error = bind_window_global_value(window->realm, "clientInformation", vm_value_cell(navigator), VM_PROPERTY_CONFIGURABLE, 1);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: navigator is on the global object. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes screen with its sizes and depths. */
static int
environment_install_screen(
	struct bind_window *window)
{
	const struct environment_part *size;
	struct vm_realm *realm;
	vm_value prototype;
	struct vm_object *screen;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &prototype);

	/* The depths never change. */
	realm = window->realm;
	prototype = vm_value_cell(window->prototypes[BIND_SCREEN]);
	error = environment_numbers(realm, vm_object_of(prototype), environment_screen_numbers);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The sizes follow the window's viewport, which is the whole screen the page can have. */
	for (size = environment_screen_sizes; size->name != NULL; size++) {
		error = environment_part_accessor(realm, vm_object_of(prototype), size->name, environment_screen_size, NULL, size->part);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The window's screen. */
	error = environment_instance(window, BIND_SCREEN, "screen", 1, &screen);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* It is an event target (its changes of size are not announced). */
	error = bind_event_target_init(realm, screen);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: screen is on the global object. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes performance with a real managed entry buffer. */
static int
environment_install_performance(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_object *performance;
	struct environment_timeline *timeline;
	int error;

	/* Install readonly native entry fields after their interface prototypes exist. */
	realm = window->realm;
	error = environment_install_mark_fields(window);
	if (error != 0)
		return error;

	/* The ordinary global performance property retains this wrapper during initialization. */
	error = environment_instance(window, BIND_PERFORMANCE, "performance", 1, &performance);
	if (error != 0)
		return error;

	/* It is an event target, whose internal slot holds its listeners; the timeline is found through their realm. */
	error = bind_event_target_init(realm, performance);
	if (error != 0)
		return error;

	/* Allocate one empty, independently collectible native timeline per Window. */
#if VM_HEAP_NEW
	timeline = (struct environment_timeline *)vm_native_new(realm->heap, &environment_timeline_class, sizeof(*timeline));
#else
	timeline = vm_heap_alloc(realm->heap, &environment_timeline_type, sizeof(*timeline));
#endif
	if (timeline == NULL)
		return ENOMEM;

	/* Initialize all traced storage before publishing the payload to the rooted wrapper. */
	wb_vector_init(&timeline->entries, sizeof(vm_value));
	timeline->owner_global = realm->anchor;
	timeline->mark_prototype = window->prototypes[BIND_PERFORMANCE_MARK];
	timeline->paint_prototype = window->prototypes[BIND_PERFORMANCE_PAINT_TIMING];
	timeline->list_prototype = window->prototypes[BIND_PERFORMANCE_OBSERVER_ENTRY_LIST];
	wb_vector_init(&timeline->observers, sizeof(vm_value));
	timeline->dispatch = VM_VALUE_UNDEFINED;
	timeline->queued = 0;
	timeline->resource_count = 0U;
	timeline->resource_limit = ENVIRONMENT_RESOURCE_LIMIT;
	memset(&timeline->navigation, 0, sizeof(timeline->navigation));
	timeline->navigation.type = "navigate";
	timeline->navigation.protocol = "";
	timeline->navigation_entry = VM_VALUE_UNDEFINED;
	wb_vector_init(&timeline->visibility, sizeof(struct environment_visibility));
	timeline->visibility_made = 0U;
	timeline->first_paint = -1.0;
	timeline->first_contentful_paint = -1.0;
	timeline->paint_made = 0U;
	timeline->timing_record = NULL;
	timeline->navigation_record = NULL;
	timeline->event_counts_record = NULL;
	wb_vector_init(&timeline->event_records, sizeof(struct environment_event_record));
	wb_vector_init(&timeline->event_buffer, sizeof(vm_value));
	timeline->first_input_made = 0;
	window->performance_timeline = &timeline->cell;
	performance->native_operations = &environment_timeline_native;

	/* Bind real observer construction and delivery to this already owned native timeline. */
	error = environment_install_performance_observer(window, timeline);
	if (error != 0)
		return error;

	/* Succeeded: each Window owns an actual native mark buffer. */
	return 0;
}

/* Makes location, whose parts are read from the host. */
static int
environment_install_location(
	struct bind_window *window)
{
	const struct environment_part *part;
	struct vm_realm *realm;
	vm_value prototype;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &prototype);

	/* Each part is an accessor that asks the host. */
	realm = window->realm;
	prototype = vm_value_cell(window->prototypes[BIND_LOCATION]);
	for (part = environment_location_parts; part->name != NULL; part++) {
		error = environment_part_accessor(realm, vm_object_of(prototype), part->name, environment_location_part, NULL, part->part);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* location.ancestorOrigins, a list the window keeps once made. */
	error = environment_part_accessor(realm, vm_object_of(prototype), "ancestorOrigins", environment_location_ancestors, NULL, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The window's location, which document.location reports as well. */
	error = environment_instance(window, BIND_LOCATION, "location", 0, &window->location);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: location is on the global object. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes a named constructor (Image, Option), whose objects are elements of the interface. */
static int
environment_install_factory(
	struct bind_window *window,
	const char *name,
	vm_native construct,
	int interface)
{
	struct vm_realm *realm;
	vm_value factory;
	vm_value prototype;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &factory);

	/* The constructor, which throws when called without new. */
	realm = window->realm;
	error = js_builtin_function(realm, name, 0, bind_illegal_constructor, construct, &made);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	factory = vm_value_cell(made);

	/* Its prototype is the interface's (which keeps its own constructor). */
	prototype = vm_value_cell(window->prototypes[interface]);
	error = js_builtin_value(realm, vm_object_of(factory), "prototype", prototype, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The global. */
	error = js_builtin_value(realm, realm->global, name, factory, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the constructor is on the global object. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * structuredClone (the clone of the plain data a page keeps): written in the
 * page's own language.  It is a function of a prototype-less table of natives
 * (detach, detached, held, transferKind, transferCopy, transferDetach, brand,
 * platform, readRect, makeRect, readException, readGeometry, makeGeometry,
 * clonePrelude, copyModule, keepStored and refusal) and the realm's captured built-ins.
 * The maker hands the session history's copy to keepStored.  transferKind reports 0
 * for no such object, 1 for an ImageBitmap, 2 for an OffscreenCanvas, 3 for a
 * closed or transferred one, 4 for an OffscreenCanvas with a context, 5 for an
 * ImageBitmap of another origin.
 */
static const char environment_structured_clone[] =
	"(function (native, B) {\n"
	"  'use strict';\n"
	"  var brand = native.brand, indexOf = B.ArrayIndexOf;\n"
	"  var NONE = 0, ARRAY = 1, DATE = 2, REGEXP = 3, BOOLEAN = 4, NUMBER = 5,\n"
	"    STRING = 6, BIGINT = 7, ERROR = 8, BUFFER = 9, TYPED = 10, DATA_VIEW = 11, MAP = 12, SET = 13, PLATFORM = 14, WEBASSEMBLY = 24;\n"
	"  var pre = \"Failed to execute 'structuredClone' on 'Window': \";\n"
	"  function fail(what) { return native.refusal(pre + what + ' could not be cloned.', 'DataCloneError'); }\n"
	"  function own(o, k, v) { B.ObjectDefineProperty(o, k, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); }\n"
	"  // stored is set for a copy the session history keeps: it heads the refusal of a WebAssembly.Module.\n"
	"  function clone(value, options, stored) {\n"
	"    var seen = new B.Map(), list = [], i, t;\n"
	"    function copy(x) {\n"
	"      var r, is, kind, name, i, n, m, keys, C, b, v, p, info;\n"
	"      if (typeof x === 'function') throw fail(B.String(x));\n"
	"      if (typeof x === 'symbol') throw fail('Symbol()');\n"
	"      if (x === null || typeof x !== 'object') return x;\n"
	"      if (B.mapHas(seen, x)) return B.mapGet(seen, x);\n"
	"      is = brand(x);\n"
	"      if (is === ARRAY) {\n"
	"        // The keys are taken before any element is read, so that a getter of one adds no property to the copy.\n"
	"        keys = B.ObjectKeys(x);\n"
	"        // The indices lead the keys and the other names follow the last of them; 4294967295 is such a name.\n"
	"        for (m = keys.length; m > 0; m--) { i = keys[m - 1] >>> 0; if ('' + i === keys[m - 1] && i !== 4294967295) break; }\n"
	"        n = x.length; r = new B.Array(n); B.mapSet(seen, x, r);\n"
	"        for (i = 0; i < n; i++) if (B.hasOwn(x, i)) own(r, i, copy(x[i]));\n"
	"        for (i = m; i < keys.length; i++) { name = keys[i]; if (B.hasOwn(x, name)) own(r, name, copy(x[name])); }\n"
	"        return r;\n"
	"      }\n"
	"      if (is === DATE) { r = new B.Date(B.dateGetTime(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === REGEXP) { r = new B.RegExp(B.reSource(x), B.reFlags(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === BOOLEAN) { r = B.Object(B.boolValue(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === NUMBER) { r = B.Object(B.numValue(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === STRING) { r = B.Object(B.strValue(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === BIGINT) { r = B.Object(B.bigintValue(x)); B.mapSet(seen, x, r); return r; }\n"
	"      if (is === BUFFER) {\n"
	"        if (native.detached(x)) throw native.refusal(pre + 'An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');\n"
	"        v = new B.Uint8Array(x);\n"
	"        if (B.abResizable(x)) { r = new B.ArrayBuffer(B.taLength(v), { __proto__: null, maxByteLength: B.abMaxByteLength(x) }); B.taSet(new B.Uint8Array(r), v); }\n"
	"        else r = B.taBuffer(new B.Uint8Array(v));\n"
	"        B.mapSet(seen, x, r); return r;\n"
	"      }\n"
	"      if (is === DATA_VIEW) {\n"
	"        b = B.dvBuffer(x);\n"
	"        if (native.detached(b)) throw native.refusal(pre + 'An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');\n"
	"        r = new B.DataView(copy(b), B.dvByteOffset(x), B.dvByteLength(x)); B.mapSet(seen, x, r); return r;\n"
	"      }\n"
	"      if (is === TYPED) {\n"
	"        name = B.taTag(x); C = B.VIEWS[name];\n"
	"        if (!C) throw fail('#<' + name + '>');\n"
	"        b = B.taBuffer(x);\n"
	"        if (native.detached(b)) throw native.refusal(pre + 'An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');\n"
	"        if (native.detached(x)) throw fail('#<' + name + '>');\n"
	"        r = new C(copy(b), B.taByteOffset(x), B.taLength(x)); B.mapSet(seen, x, r); return r;\n"
	"      }\n"
	"      if (is === MAP) {\n"
	"        r = new B.Map(); B.mapSet(seen, x, r);\n"
	"        B.mapForEach(x, function (val, key) { B.mapSet(r, copy(key), copy(val)); });\n"
	"        return r;\n"
	"      }\n"
	"      if (is === SET) {\n"
	"        r = new B.Set(); B.mapSet(seen, x, r);\n"
	"        B.setForEach(x, function (val) { B.setAdd(r, copy(val)); });\n"
	"        return r;\n"
	"      }\n"
	"      if (is === ERROR) {\n"
	"        name = B.String(x.name);\n"
	"        C = B.hasOwn(B.ERRORS, name) ? B.ERRORS[name] : B.Error;\n"
	"        r = B.hasOwn(x, 'message') ? new C(B.String(x.message)) : new C();\n"
	"        B.mapSet(seen, x, r);\n"
	"        if (x.stack !== undefined) B.ObjectDefineProperty(r, 'stack', { __proto__: null, value: x.stack, writable: true, configurable: true });\n"
	"        if (B.hasOwn(x, 'cause')) B.ObjectDefineProperty(r, 'cause', { __proto__: null, value: copy(x.cause), writable: true, configurable: true });\n"
	"        return r;\n"
	"      }\n"
	"      if (is === PLATFORM) {\n"
	"        // An ImageBitmap is copied; an OffscreenCanvas only goes where it is transferred.\n"
	"        kind = native.transferKind(x);\n"
	"        if (kind !== 0) {\n"
	"          if (kind === 3) throw native.refusal(pre + 'The object has been detached and could not be cloned.', 'DataCloneError');\n"
	"          if (kind === 5) throw native.refusal(pre + 'The ImageBitmap is not origin-clean and could not be cloned.', 'DataCloneError');\n"
	"          if (kind !== 1 && indexOf(list, x) < 0) throw fail('#<OffscreenCanvas>');\n"
	"          r = native.transferCopy(x); B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        name = native.platform(x);\n"
	"        if (name === 'DOMException') {\n"
	"          v = native.readException(x);\n"
	"          if (v === null) throw fail('#<DOMException>');\n"
	"          r = new B.DOMException(v[0], v[1]); B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        if (name === 'Blob' || name === 'File') {\n"
	"          p = native.clonePrelude(); info = p && p.readBlob ? p.readBlob(x) : null;\n"
	"          if (!info || brand(info.bytes) !== TYPED || B.taTag(info.bytes) !== 'Uint8Array') throw fail('#<' + name + '>');\n"
	"          if (name === 'File') {\n"
	"            n = B.mathTrunc(info.modified);\n"
	"            r = p.makeFile(info.bytes, B.String(info.name), B.String(info.type), B.isFinite(n) ? n + 0 : 0);\n"
	"          } else {\n"
	"            r = p.makeBlob(info.bytes, B.String(info.type));\n"
	"          }\n"
	"          B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        if (name === 'FileList') {\n"
	"          p = native.clonePrelude(); info = p && p.readFileList ? p.readFileList(x) : null;\n"
	"          if (!info) throw fail('#<FileList>');\n"
	"          v = []; for (i = 0; i < info.length; i++) own(v, i, copy(info[i]));\n"
	"          r = p.makeFileList(v); B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        if (name === 'ImageData') {\n"
	"          p = native.clonePrelude(); info = p && p.readImageData ? p.readImageData(x) : null;\n"
	"          if (!info || native.detached(B.taBuffer(info.data)) || B.taLength(info.data) !== info.width * info.height * 4) throw fail('#<ImageData>');\n"
	"          r = p.makeImageData(info.data, info.width, info.height, info.space);\n"
	"          B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        if (name === 'DOMRect' || name === 'DOMRectReadOnly') {\n"
	"          v = native.readRect(x);\n"
	"          if (v === null) throw fail('#<' + name + '>');\n"
	"          r = native.makeRect(name === 'DOMRect', v[0], v[1], v[2], v[3]);\n"
	"          if (r === null) throw fail('#<' + name + '>');\n"
	"          B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        if (name === 'DOMPoint' || name === 'DOMPointReadOnly' || name === 'DOMQuad' || name === 'DOMMatrix' || name === 'DOMMatrixReadOnly') {\n"
	"          v = native.readGeometry(x);\n"
	"          if (v === null) throw fail('#<' + name + '>');\n"
	"          r = native.makeGeometry(name, v);\n"
	"          if (r === null) throw fail('#<' + name + '>');\n"
	"          B.mapSet(seen, x, r); return r;\n"
	"        }\n"
	"        throw fail(name ? name + ' object' : '#<Object>');\n"
	"      }\n"
	"      // A WebAssembly.Module is copied as a new object over the same module; the other objects of WebAssembly hold what\n"
	"      // a copy cannot carry, and are refused rather than copied empty.\n"
	"      if (is === WEBASSEMBLY) {\n"
	"        name = native.platform(x);\n"
	"        if (name !== 'Module') throw fail('#<' + name + '>');\n"
	"        if (stored !== undefined) throw native.refusal(stored + 'A WebAssembly.Module can not be serialized for storage.', 'DataCloneError');\n"
	"        v = native.copyModule(x); B.mapSet(seen, x, v);\n"
	"        return v;\n"
	"      }\n"
	"      if (is !== NONE) throw fail('#<Object>');\n"
	"      r = {}; B.mapSet(seen, x, r);\n"
	"      keys = B.ObjectKeys(x);\n"
	"      // A getter read before may have deleted the property.\n"
	"      for (i = 0; i < keys.length; i++) if (B.hasOwn(x, keys[i])) own(r, keys[i], copy(x[keys[i]]));\n"
	"      return r;\n"
	"    }\n"
	"    if (options !== undefined && options !== null) {\n"
	"      if (typeof options !== 'object' && typeof options !== 'function') throw new B.TypeError(pre + \"The provided value is not of type 'StructuredSerializeOptions'.\");\n"
	"      t = options.transfer;\n"
	"      if (t !== undefined) {\n"
	"        if (t === null || (typeof t !== 'object' && typeof t !== 'function') || typeof t[B.symbolIterator] !== 'function') throw new B.TypeError(pre + \"The provided value cannot be converted to a sequence.\");\n"
	"        list = B.ArrayFrom(t);\n"
	"      }\n"
	"    }\n"
	"    // What may not be transferred is refused before anything is copied, and again before anything is detached: a getter\n"
	"    // the copying runs may close, transfer or give a context to what is listed.\n"
	"    function check() {\n"
	"      var i, item, kind;\n"
	"      for (i = 0; i < list.length; i++) {\n"
	"        item = list[i];\n"
	"        kind = brand(item) === BUFFER ? -1 : native.transferKind(item);\n"
	"        if (kind === 0) throw native.refusal(pre + 'Value at index ' + i + ' does not have a transferable type.', 'DataCloneError');\n"
	"        if (indexOf(list, item) !== i) throw native.refusal(pre + (kind === -1 ? 'ArrayBuffer at index ' + i + ' is a duplicate of an earlier ArrayBuffer.' : 'Value at index ' + i + ' is a duplicate of an earlier one.'), 'DataCloneError');\n"
	"        if (kind === -1 && native.detached(item)) throw native.refusal(pre + 'ArrayBuffer at index ' + i + ' is already detached.', 'DataCloneError');\n"
	"        if (kind === -1 && native.held(item)) throw new B.TypeError(pre + 'ArrayBuffer at index ' + i + ' is not detachable and could not be transferred.');\n"
	"        if (kind === 3) throw native.refusal(pre + 'Value at index ' + i + ' is already detached.', 'DataCloneError');\n"
	"        if (kind === 4) throw native.refusal(pre + 'OffscreenCanvas at index ' + i + ' has a rendering context and cannot be transferred.', 'InvalidStateError');\n"
	"        if (kind === 5) throw native.refusal(pre + 'ImageBitmap at index ' + i + ' is not origin-clean and cannot be transferred.', 'DataCloneError');\n"
	"      }\n"
	"    }\n"
	"    check();\n"
	"    t = copy(value);\n"
	"    check();\n"
	"    for (i = 0; i < list.length; i++) {\n"
	"      if (brand(list[i]) === BUFFER) native.detach(list[i]);\n"
	"      else native.transferDetach(list[i]);\n"
	"    }\n"
	"    return t;\n"
	"  }\n"
	"  // The session history's copy, which the window keeps out of the page's reach.\n"
	"  native.keepStored(function (value, stored) { return clone(value, undefined, stored); });\n"
	"  return { structuredClone(value) {\n"
	"    if (arguments.length === 0) throw new B.TypeError(\"Failed to execute 'structuredClone' on 'Window': 1 argument required, but only 0 present.\");\n"
	"    return clone(value, arguments[1]);\n"
	"  } }.structuredClone;\n"
	"})";

/* detach(buffer): an ArrayBuffer that was transferred keeps no bytes. */
static int
environment_clone_detach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	js_typed_detach(realm->heap, js_argument(args, count, 0));
	return 0;
}

/* detached(buffer): whether an ArrayBuffer was transferred already. */
static int
environment_clone_detached(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 0);
	*result = js_typed_detached(value) || js_typed_view_detached(value) ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* keepStored(copier): the window keeps the copy of a value to be stored, which only the engine's prelude reads. */
static int
environment_clone_keep_stored(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value copier;

	UNUSED_PARAMETER(this_value);

	/* The function is the structured clone's own. */
	copier = js_argument(args, count, 0);
	window = bind_window_of(realm);
	if (window != NULL)
		window->stored_clone = vm_value_as_cell(copier);
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the window keeps it. */
	return 0;
}

/* held(value): whether a value is an ArrayBuffer a script cannot transfer (the buffer of a WebAssembly memory). */
int
bind_clone_buffer_held(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int held;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The mark of the buffer, when the value is one. */
	held = js_typed_buffer_held(js_argument(args, count, 0));
	*result = vm_value_boolean(held);

	/* Succeeded: the answer. */
	return 0;
}

/* transferKind(value): what transferable platform object a value is, as environment_structured_clone's comment numbers them. */
int
bind_clone_transfer_kind(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	struct canvas_offscreen *offscreen;
	vm_value value;
	int kind;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* An ImageBitmap, or an OffscreenCanvas, or neither. */
	value = js_argument(args, count, 0);
	image = bind_image_bitmap_of(value);
	offscreen = bind_canvas_offscreen_of(value);
	kind = 0;
	if (image != NULL) {
		kind = 1;
		if (!image->origin_clean)
			kind = 5;
		if (image->detached)
			kind = 3;
	} else if (offscreen != NULL) {
		kind = 2;
		if (offscreen->context != NULL)
			kind = 4;
		if (offscreen->detached)
			kind = 3;
	}

	/* Succeeded: the kind. */
	*result = vm_value_int32(kind);
	return 0;
}

/* transferCopy(value): the clone of an ImageBitmap (its picture again) or of an OffscreenCanvas (a new one of its size). */
int
bind_clone_transfer_copy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	struct canvas_offscreen *offscreen;
	vm_value value;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The ImageBitmap's picture, which may only be copied when it is of the page's own origin. */
	*result = VM_VALUE_UNDEFINED;
	value = js_argument(args, count, 0);
	image = bind_image_bitmap_of(value);
	if (image != NULL && !image->origin_clean) {
		status = bind_throw_dom(realm, "DataCloneError", "An ImageBitmap that is not origin-clean could not be cloned.");
		return status;
	}
	if (image != NULL) {
		status = bind_image_bitmap_clone(realm, image, result);
		if (status != 0)
			return status;
		return 0;
	}

	/* The OffscreenCanvas's size. */
	offscreen = bind_canvas_offscreen_of(value);
	if (offscreen != NULL) {
		status = bind_canvas_offscreen_clone(realm, offscreen, result);
		if (status != 0)
			return status;
	}

	/* Succeeded: the clone. */
	return 0;
}

/* transferDetach(value): a transferred ImageBitmap has no picture and a transferred OffscreenCanvas no size. */
int
bind_clone_transfer_detach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	struct canvas_offscreen *offscreen;
	vm_value value;

	UNUSED_PARAMETER(this_value);

	/* The one it is. */
	*result = VM_VALUE_UNDEFINED;
	value = js_argument(args, count, 0);
	image = bind_image_bitmap_of(value);
	if (image != NULL)
		bind_image_bitmap_detach(realm->heap, image);
	offscreen = bind_canvas_offscreen_of(value);
	if (offscreen != NULL)
		bind_canvas_offscreen_detach(offscreen);

	/* Succeeded: it is detached. */
	return 0;
}

/* Tells whether a receiver is the window's crypto object (the only object of Crypto). */
static int
environment_is_crypto(
	struct vm_realm *realm,
	vm_value this_value)
{
	struct bind_window *window;

	window = bind_window_of(realm);
	return window != NULL && window->crypto_object != NULL && vm_same_object(this_value, vm_value_cell(window->crypto_object));
}

/* crypto.getRandomValues(typedArray): fills the array with random bytes and returns it. */
int
bind_crypto_get_random_values(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	if (!environment_is_crypto(realm, this_value))
		return bind_throw_illegal(realm);
	status = js_typed_random_fill(js_argument(args, count, 0));
	if (status == EINVAL)
		return vm_throw_type_error(realm, "Failed to execute 'getRandomValues' on 'Crypto': The provided value is not of type '(ArrayBufferView)'.");
	if (status != 0)
		return status;
	*result = js_argument(args, count, 0);
	return 0;
}

/* crypto.randomUUID(): a version 4 UUID. */
int
bind_crypto_random_uuid(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char bytes[16];
	char text[37];
	struct vm_string *string;
	unsigned i;
	unsigned at;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	if (!environment_is_crypto(realm, this_value))
		return bind_throw_illegal(realm);
	error = wb_os_random(bytes, sizeof(bytes));
	if (error != 0)
		return EIO;
	bytes[6] = (unsigned char)((bytes[6] & 0x0fU) | 0x40U);
	bytes[8] = (unsigned char)((bytes[8] & 0x3fU) | 0x80U);
	at = 0;
	for (i = 0; i < 16U; i++) {
		if (i == 4U || i == 6U || i == 8U || i == 10U)
			text[at++] = '-';
		text[at++] = hex[bytes[i] >> 4];
		text[at++] = hex[bytes[i] & 15U];
	}
	string = vm_string_from_utf8(realm->heap, text, at);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/*
 * Defines the global crypto object: an object with no members of its own, which the surface table's Crypto gives its
 * prototype when the window is installed (bind_subtle_install).
 */
static int
environment_install_crypto(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_object *crypto;
	int error;

	realm = window->realm;
	crypto = vm_object_create(realm->heap, realm->object_prototype);
	if (crypto == NULL)
		return ENOMEM;
	crypto->kind = VM_KIND_PLATFORM;
	window->crypto_object = crypto;
	error = bind_window_global_value(realm, "crypto", vm_value_cell(crypto), VM_PROPERTY_CONFIGURABLE, 0);
	return error;
}

/* Defines structuredClone on the global object. */
static int
environment_install_structured_clone(
	struct bind_window *window)
{
	static const struct {
		const char *name;
		unsigned length;
		vm_native native;
	} natives[] = {
		{ "detach", 1, environment_clone_detach },
		{ "detached", 1, environment_clone_detached },
		{ "held", 1, bind_clone_buffer_held },
		{ "transferKind", 1, bind_clone_transfer_kind },
		{ "transferCopy", 1, bind_clone_transfer_copy },
		{ "transferDetach", 1, bind_clone_transfer_detach },
		{ "brand", 1, bind_clone_brand },
		{ "platform", 1, bind_clone_platform },
		{ "readRect", 1, bind_clone_read_rect },
		{ "makeRect", 5, bind_clone_make_rect },
		{ "readException", 1, bind_clone_read_exception },
		{ "readGeometry", 1, bind_clone_read_geometry },
		{ "makeGeometry", 2, bind_clone_make_geometry },
		{ "clonePrelude", 0, bind_clone_prelude_get },
		{ "copyModule", 1, bind_clone_module },
		{ "keepStored", 1, environment_clone_keep_stored },
		{ "refusal", 2, bind_dom_refusal },
	};
	struct vm_realm *realm;
	struct vm_object *table;
	struct vm_function *made;
	vm_value object;
	vm_value helper;
	vm_value maker;
	vm_value arguments[2];
	vm_value function;
	size_t index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &helper);
	vm_pin_local(realm->heap, &maker);
	vm_pin_local(realm->heap, &object);

	/* Captures the realm's built-ins before any page script runs. */
	status = bind_clone_builtins_install(window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_evaluate_static(realm, environment_structured_clone, environment_structured_clone, sizeof(environment_structured_clone) - 1U, 1, &maker);
	if (status != 0) {
		/* A failure to build it leaves the global without it. */
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The natives it uses, in a prototype-less table. */
	table = vm_object_create(realm->heap, NULL);
	if (table == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	object = vm_value_cell(table);
	for (index = 0; index < sizeof(natives) / sizeof(natives[0]); index++) {
		status = js_builtin_function(realm, natives[index].name, natives[index].length, natives[index].native, NULL, &made);
		if (status == 0) {
			helper = vm_value_cell(made);
			status = js_builtin_value(realm, vm_object_of(object), natives[index].name, helper, JS_BUILTIN_METHOD);
		}
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	arguments[0] = object;
	arguments[1] = vm_value_cell(window->clone_builtins);

	/* The function the maker returns. */
	status = vm_call(realm, maker, VM_VALUE_UNDEFINED, arguments, 2U, &function);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The window keeps it for the detail of its marks and measures. */
	window->structured_clone = vm_value_as_cell(function);
	status = js_builtin_value(realm, realm->global, "structuredClone", function, VM_PROPERTY_DEFAULT);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Defines the window's plain properties: the pixel ratio, the outer size
 * and position, and the window's relatives (a page without frames is its
 * own top and parent).
 */
static int
environment_install_window(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value global;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &global);

	/* The device pixels per CSS pixel the document is drawn at (the window makes it replaceable). */
	realm = window->realm;
	global = vm_value_cell(realm->global);
	error = environment_part_accessor(realm, vm_object_of(global), "devicePixelRatio", environment_device_pixel_ratio, NULL, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Binary string conversion used by resource loaders. */
	error = bind_define_operation(realm, vm_object_of(global), "atob", 1, environment_atob);
	if (error == 0)
		error = bind_define_operation(realm, vm_object_of(global), "btoa", 1, environment_btoa);
	if (error == 0)
		error = environment_install_structured_clone(window);
	if (error == 0)
		error = environment_install_crypto(window);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The outer size is the viewport's (the window's frame is not counted). */
	error = environment_part_accessor(realm, vm_object_of(global), "outerWidth", environment_outer_size, NULL, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	error = environment_part_accessor(realm, vm_object_of(global), "outerHeight", environment_outer_size, NULL, 1);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The window's place on the screen is its corner. */
	error = bind_window_global_value(realm, "screenX", vm_value_int32(0), VM_PROPERTY_CONFIGURABLE, 1);
	if (error == 0)
		error = bind_window_global_value(realm, "screenY", vm_value_int32(0), VM_PROPERTY_CONFIGURABLE, 1);
	if (error == 0)
		error = bind_window_global_value(realm, "screenLeft", vm_value_int32(0), VM_PROPERTY_CONFIGURABLE, 1);
	if (error == 0)
		error = bind_window_global_value(realm, "screenTop", vm_value_int32(0), VM_PROPERTY_CONFIGURABLE, 1);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The count of the window's frames (length) is the prelude's: it counts the windows of the document's frames. */

	/* The window's name is an accessor: a frame's is its element's. */
	error = environment_part_accessor(realm, vm_object_of(global), "name", environment_name_get, environment_name_set, 0);

	/* A failed name allocation or definition ends environment installation. */
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the window's properties are defined. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes the window's object of an interface (from its prototype) and puts
 * it on the global object under a name that cannot be replaced.
 */
static int
environment_instance(
	struct bind_window *window,
	int interface,
	const char *global,
	int replaceable,
	struct vm_object **object)
{
	struct vm_realm *realm;
	vm_value instance;
	size_t mark;
	int error;

	/* Keeps the instance in a slot until the global object holds it. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &instance);

	/* The ordinary native instance of the interface. */
	instance = vm_value_cell(vm_object_create(realm->heap, window->prototypes[interface]));
	if (instance == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(instance)->kind = VM_KIND_PLATFORM;

	/* The global's property of the name. */
	error = bind_window_global_value(realm, global, instance, VM_PROPERTY_CONFIGURABLE, replaceable);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the global object holds the instance, which the caller is given where it is now. */
	*object = vm_object_of(instance);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Adds the natives that tell the prelude what navigator.userAgentData is made
 * of (agentData) and what navigator.deviceMemory reports (deviceMemory) to
 * the object the prelude is given.
 */
int
bind_navigator_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* The native, made and put on the prelude's object. */
	error = js_builtin_function(realm, "agentData", 0, environment_navigator_agent_data, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_value(realm, vm_object_of(natives_value), "agentData", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_function(realm, "deviceMemory", 0, environment_navigator_device_memory, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_value(realm, vm_object_of(natives_value), "deviceMemory", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the prelude has the natives. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Defines each number of a table on an object. */
static int
environment_numbers(
	struct vm_realm *realm,
	struct vm_object *object,
	const struct environment_number *table)
{
	vm_value object_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* Each entry, a number that cannot be assigned. */
	for (; table->name != NULL; table++) {
		error = js_builtin_value(realm, vm_object_of(object_value), table->name, vm_value_number(table->value), VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the numbers are defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Defines an accessor whose getter reads one part of something; the optional
 * setter updates that part. The getter finds the part in its function data.
 */
static int
environment_part_accessor(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_native getter,
	vm_native setter,
	int part)
{
	vm_value function;
	struct vm_function *set_function;
	struct vm_accessor *accessor;
	char getter_name[80];
	char setter_name[80];
	vm_value set_value;
	struct vm_function *made;
	vm_value object_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* The getter, named "get NAME", which knows its part. */
	snprintf(getter_name, sizeof(getter_name), "get %s", name);
	error = js_builtin_function(realm, getter_name, 0, getter, NULL, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = vm_value_cell(made);
	vm_function_of(function)->data = vm_value_int32(part);

	/* A second function allocation must retain the first until publication. */
	set_value = VM_VALUE_UNDEFINED;
	if (setter != NULL) {
		snprintf(setter_name, sizeof(setter_name), "set %s", name);
		error = js_builtin_function(realm, setter_name, 1, setter, NULL, &set_function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		set_value = vm_value_cell(set_function);
	}

	/* The accessor, with a setter only when this part changes. */
	accessor = vm_accessor_create(realm->heap, function, set_value);
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_value(realm, vm_object_of(object_value), name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the accessor is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a new empty array (a list with nothing in it). */
static int
environment_empty_array(
	struct vm_realm *realm,
	vm_value *value)
{
	struct vm_object *array;
	int error;

	/* The array of the realm. */
	error = bind_array_create(realm, &array);
	if (error != 0)
		return error;

	/* Succeeded: the array. */
	*value = vm_value_cell(array);
	return 0;
}

/* Throws unless the value is a navigator (Chrome's TypeError for a member of Navigator used on anything else). */
static int
environment_navigator_check(
	struct vm_realm *realm,
	vm_value this_value)
{
	struct vm_object *object;

	/* The window's navigator, of any window, carries the identity. */
	if (vm_value_is_object(this_value)) {
		object = vm_object_of(this_value);
		if (object->native_operations == &environment_navigator_native)
			return 0;
	}

	/* Anything else, the prototype itself included. */
	return bind_throw_illegal(realm);
}

/* Reports a member of navigator that never changes (the getter's data: its index in the members). */
static int
environment_navigator_constant(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct environment_navigator_member *member;
	const char *text;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* The member, by the getter's data. */
	member = &environment_navigator_members[vm_value_as_int32(js_builtin_callee(realm)->data)];
	switch (member->kind) {
	case ENVIRONMENT_NAVIGATOR_TEXT:
		text = member->text;
		if (text == NULL)
			text = wb_os_platform_name();
		return bind_string(realm, text, result);
	case ENVIRONMENT_NAVIGATOR_FLAG:
		*result = member->number != 0.0 ? VM_VALUE_TRUE : VM_VALUE_FALSE;
		return 0;
	case ENVIRONMENT_NAVIGATOR_NUMBER:
		*result = vm_value_number(member->number);
		return 0;
	default:
		*result = VM_VALUE_NULL;
		return 0;
	}
}

/* Reports navigator.userAgent: the User-Agent the host sends. */
static int
environment_navigator_user_agent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *agent;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* A host that names no agent leaves it empty. */
	window = bind_window_of(realm);
	agent = window->host.user_agent;
	if (agent == NULL)
		agent = "";

	/* The string. */
	error = bind_string(realm, agent, result);
	if (error != 0)
		return error;

	/* Succeeded: the agent is reported. */
	return 0;
}

/* Reports navigator.appVersion: the User-Agent after its first slash. */
static int
environment_navigator_app_version(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *agent;
	const char *slash;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* The agent, from after the product's name. */
	window = bind_window_of(realm);
	agent = window->host.user_agent;
	if (agent == NULL)
		agent = "";
	slash = strchr(agent, '/');
	if (slash != NULL)
		agent = slash + 1;

	/* The string. */
	error = bind_string(realm, agent, result);
	if (error != 0)
		return error;

	/* Succeeded: the version is reported. */
	return 0;
}

/*
 * Reports what navigator.userAgentData is made of, in one string the
 * prelude splits at the bars: the major version and the full version of the
 * browser, the processor's family, the width of its words in bits, the
 * operating system's version and its name, the number of brands, and each
 * brand's name, major version and full version.
 */
static int
environment_navigator_agent_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct net_agent_brand brands[NET_AGENT_BRANDS];
	char text[512];
	const char *family;
	const char *bits;
	char version[64];
	size_t length;
	size_t number;
	size_t index;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The processor's family and its word, by the name navigator.platform ends with. */
	net_agent_machine(&family, &bits);

	/* The operating system's version. */
	net_agent_platform_version(version, sizeof(version));

	/* The fields, one string. */
	length = (size_t)snprintf(text, sizeof(text), "%s|%s|%s|%s|%s|%s", WB_AGENT_MAJOR, WB_AGENT_BUILD, family, bits, version, WB_AGENT_PLATFORM);
	number = net_agent_brands(brands);
	length += (size_t)snprintf(text + length, sizeof(text) - length, "|%u", (unsigned)number);
	for (index = 0; index < number && length < sizeof(text); index++)
		length += (size_t)snprintf(text + length, sizeof(text) - length, "|%s|%s|%s", brands[index].name, brands[index].major, brands[index].full);
	error = bind_string(realm, text, result);
	if (error != 0)
		return error;

	/* Succeeded: the data is reported. */
	return 0;
}

/* Reports navigator.language: the user's language. */
static int
environment_navigator_language(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* The language the requests and Intl follow. */
	error = bind_string(realm, net_language(), result);
	if (error != 0)
		return error;

	/* Succeeded: the language is reported. */
	return 0;
}

/* Reports navigator.languages: the frozen array the getter keeps (the same one every time). */
static int
environment_navigator_languages(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* The array was made with the getter. */
	*result = js_builtin_callee(realm)->data;

	/* Succeeded: the languages are reported. */
	return 0;
}

/*
 * Defines an attribute of navigator whose value is a frozen array of the
 * user's languages, made once here: an accessor on the prototype whose
 * getter (member's native) keeps the array in its data.
 */
static int
environment_navigator_frozen(
	struct vm_realm *realm,
	struct vm_object *prototype,
	const struct environment_navigator_member *member)
{
	const char *const *list;
	vm_value array;
	struct vm_function *function;
	struct vm_accessor *accessor;
	struct vm_cell *roots[3];
	char getter_name[80];
	vm_value key;
	vm_value value;
	size_t number;
	size_t index;
	unsigned registered;
	int done;
	vm_value prototype_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &value);

	/* The languages, most preferred first. */
	number = net_languages(&list);
	for (index = 0U; index < 3U; index++)
		roots[index] = NULL;
	registered = 0U;
	for (index = 0U; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* A real array, each language an enumerable own index. */
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[0] = vm_value_as_cell(array);
	for (index = 0U; index < number; index++) {
		status = bind_string(realm, list[index], &value);
		if (status != 0)
			goto cleanup;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), value, VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			goto cleanup;
	}

	/* The length cannot change, and nothing can be added. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_object_define(realm->heap, vm_object_of(array), key, vm_value_int32((int32_t)number), 0U);
	if (status != 0)
		goto cleanup;
	status = vm_object_prevent_extensions(vm_object_of(array), &done);
	if (status != 0)
		goto cleanup;
	if (!done) {
		status = EINVAL;
		goto cleanup;
	}

	/* The getter, which keeps the array. */
	snprintf(getter_name, sizeof(getter_name), "get %s", member->name);
	status = js_builtin_function(realm, getter_name, 0, member->native, NULL, &function);
	if (status != 0)
		goto cleanup;
	roots[1] = &function->object.cell;
	function->data = array;
	vm_heap_barrier(realm->heap, &function->object.cell, vm_object_of(array));
	accessor = vm_accessor_create(realm->heap, vm_value_cell(function), VM_VALUE_UNDEFINED);
	if (accessor == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[2] = &accessor->cell;
	status = js_builtin_value(realm, vm_object_of(prototype_value), member->name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);

cleanup:
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Succeeded or not: the accessor is defined. */
	return status;
}

/*
 * Reports navigator.plugins and navigator.mimeTypes before the prelude runs:
 * none.  The prelude puts its own getters in their places (the members keep
 * Chrome's order), which report the PDF viewer's plugins and types when
 * pdfViewerEnabled says a page can show a PDF, and empty lists when not.
 */
static int
environment_navigator_list(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* An empty list. */
	error = environment_empty_array(realm, result);
	if (error != 0)
		return error;

	/* Succeeded: the list is reported. */
	return 0;
}

/* Reports navigator.hardwareConcurrency: the processors the system has online, 1 when it does not tell. */
static int
environment_navigator_processors(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned processors;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* The number the process may run on, at least 1. */
	if (wb_os_processor_usable(&processors) != 0 || processors == 0U)
		processors = 1U;
	*result = vm_value_number((double)processors);

	/* Succeeded: the number is reported. */
	return 0;
}

/*
 * Reports what navigator.deviceMemory gives (the prelude's native, which
 * reads no this): the machine's memory in GiB, rounded to the nearer power of
 * 2 (the lower one when it is halfway) and held between 0.25 and 32, as
 * Chrome approximates it; 8 when the system does not tell.
 */
static int
environment_navigator_device_memory(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint64_t bytes;
	uint64_t mebibytes;
	uint64_t lower;
	double gibibytes;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The machine's memory in MiB. */
	if (wb_os_physical_memory(&bytes) != 0 || bytes < ((uint64_t)1U << 20)) {
		*result = vm_value_number(8.0);
		return 0;
	}
	mebibytes = bytes >> 20;

	/* The power of 2 at or under it, and the nearer of it and the next. */
	lower = 1U;
	while (lower <= mebibytes / 2U)
		lower <<= 1;
	if (mebibytes - lower > lower * 2U - mebibytes)
		lower <<= 1;
	gibibytes = (double)lower / 1024.0;

	/* Held between the bounds. */
	if (gibibytes < 0.25)
		gibibytes = 0.25;
	if (gibibytes > 32.0)
		gibibytes = 32.0;
	*result = vm_value_number(gibibytes);

	/* Succeeded: the number is reported. */
	return 0;
}

/* Reports navigator.gpu, the window's WebGPU object. */
static int
environment_navigator_gpu(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;
	error = bind_webgpu_navigator(realm, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: the GPU is reported. */
	return 0;
}

/* Reports navigator.javaEnabled(): there is no Java. */
static int
environment_navigator_java_enabled(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* Succeeded: false. */
	*result = VM_VALUE_FALSE;
	return 0;
}

/* Reports navigator.pdfViewerEnabled: whether the host shows a PDF in a viewer. */
static int
environment_navigator_pdf_viewer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int shown;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a navigator has the member. */
	error = environment_navigator_check(realm, this_value);
	if (error != 0)
		return error;

	/* A window whose host does not say, or one that is detached, shows none. */
	window = bind_window_of(realm);
	shown = 0;
	if (window->host.pdf_viewer != NULL)
		shown = window->host.pdf_viewer(window->host.context);

	/* Succeeded: the answer is reported. */
	*result = VM_VALUE_FALSE;
	if (shown != 0)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* Reports the window's name (window.name). */
static int
environment_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A frame's name is its element's; any other window keeps its own. */
	window = bind_window_of(realm);
	name = window->target_name;
	if (window->frame != NULL)
		name = window->frame->frame_name;
	if (name == NULL)
		return bind_string(realm, "", result);

	/* Succeeded: the name is the string held. */
	*result = vm_value_cell(name);
	return 0;
}

/* Sets the window's name (window.name) to a string. */
static int
environment_name_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;
	struct wb_buffer text;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The value is converted to a string first. */
	status = vm_to_string(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;

	/* A frame's name is kept by its element, so it outlives the frame's documents. */
	if (window->frame != NULL) {
		window->frame->frame_name = name;
		dom_node_barrier(&window->frame->node, name);
		window->frame->frame_named = 1;
		return 0;
	}
	window->target_name = name;

	/* The top-level window of a frame of another agent tells its element, which keeps the name for the frame's next documents. */
	if (window->remote_framed && window->host.remote != NULL && window->host.remote->name != NULL) {
		wb_buffer_init(&text);
		status = vm_string_to_utf8(name, &text);
		if (status == 0)
			(void)window->host.remote->name(window->host.remote_context, wb_buffer_string(&text), text.length);
		wb_buffer_release(&text);
		return status;
	}
	return 0;
}

/* Reports one of the screen's sizes (the function's data: 0 for a width, 1 for a height). */
static int
environment_screen_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_function *callee;
	int width;
	int height;
	int part;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Which size. */
	callee = js_builtin_callee(realm);
	part = vm_value_as_int32(callee->data);
	window = bind_window_of(realm);

	/* The screen's size when the host gave it, otherwise the viewport's. */
	width = window->viewport_width;
	height = window->viewport_height;
	if (window->screen_width > 0 && window->screen_height > 0) {
		width = window->screen_width;
		height = window->screen_height;
	}

	/* The height. */
	if (part == 1) {
		*result = vm_value_int32(height);
		return 0;
	}

	/* Succeeded: the width. */
	*result = vm_value_int32(width);
	return 0;
}

/* Reports devicePixelRatio: the device pixels per CSS pixel the document is drawn at. */
static int
environment_device_pixel_ratio(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A frame's document is drawn at the zoom its element's box has now. */
	window = bind_window_of(realm);
	status = bind_frame_viewport(window);
	if (status != 0)
		return status;

	/* Succeeded: the ratio. */
	*result = vm_value_number(window->device_scale);
	return 0;
}

/* Reports performance.now(): the page's clock in milliseconds. */
static int
environment_performance_now(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The time the page gave the window. */
	window = bind_window_of(realm);
	*result = vm_value_number(bind_window_current_time(window));

	/* Succeeded: the time is reported. */
	return 0;
}

/* Reports performance.timeOrigin: the moment of the window's time 0, in milliseconds since 1970. */
static int
environment_performance_time_origin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The moment kept when the window was made. */
	window = bind_window_of(realm);
	*result = vm_value_number(window->time_origin);

	/* Succeeded: the origin is reported. */
	return 0;
}

/* Retains the actual relevant global and buffered marks through managed VM references. */
static void
environment_timeline_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_timeline *timeline;
	struct environment_event_record *record;
	size_t index;

	/* Every buffered wrapper owns its immutable entry state. */
	timeline = (struct environment_timeline *)cell;
	VM_HEAP_TRACE_FIELD(visitor->heap, timeline->owner_global);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->mark_prototype);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->paint_prototype);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->list_prototype);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->timing_record);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->navigation_record);
	VM_HEAP_VISIT_FIELD(visitor->heap, timeline->event_counts_record);
	vm_visit_value(visitor, &timeline->navigation_entry);
	vm_visit_value(visitor, &timeline->dispatch);
	vm_visit_values(visitor, timeline->entries.items, timeline->entries.count);

	/* Active registrations retain their genuine callback-owning observer wrappers. */
	vm_visit_values(visitor, timeline->observers.items, timeline->observers.count);

	/* The events that wait keep their targets, and the kept entries stay for later observers. */
	for (index = 0; index < timeline->event_records.count; index++) {
		record = wb_vector_at(&timeline->event_records, index);
		vm_visit_value(visitor, &record->target);
	}
	vm_visit_values(visitor, timeline->event_buffer.items, timeline->event_buffer.count);

	/* Succeeded: the timeline's relevant realm and current marks remain reachable. */
	return;
}

#if VM_HEAP_NEW
/* Releases the native buffer when its performance timeline becomes unreachable. */
static void
environment_timeline_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct environment_timeline *timeline;

	UNUSED_PARAMETER(heap);

	/* No Window or DOM ownership is borrowed by the buffer. */
	timeline = (struct environment_timeline *)(void *)native;
	wb_vector_release(&timeline->entries);
	wb_vector_release(&timeline->observers);
	wb_vector_release(&timeline->visibility);
	wb_vector_release(&timeline->event_records);
	wb_vector_release(&timeline->event_buffer);
	free(timeline->navigation.name);

	/* Succeeded: no native vector allocation survives the dead timeline. */
	return;
}
#else
/* Releases the native buffer when its performance wrapper becomes unreachable. */
static void
environment_timeline_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_timeline *timeline;

	UNUSED_PARAMETER(heap);

	/* No Window or DOM ownership is borrowed by the buffer. */
	timeline = (struct environment_timeline *)cell;
	wb_vector_release(&timeline->entries);
	wb_vector_release(&timeline->observers);
	wb_vector_release(&timeline->visibility);
	wb_vector_release(&timeline->event_records);
	wb_vector_release(&timeline->event_buffer);
	free(timeline->navigation.name);

	/* Succeeded: no native vector allocation survives the dead timeline. */
	return;
}
#endif

/* Retains the name and primitive detail of a separately saved native mark. */
static void
environment_mark_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_mark *mark;

	/* Saved entries remain readable after clearMarks and frame retirement. */
	mark = (struct environment_mark *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, mark->name);
	vm_visit_value(visitor, &mark->detail);
	VM_HEAP_VISIT_FIELD(visitor->heap, mark->content_type);
	VM_HEAP_VISIT_FIELD(visitor->heap, mark->timeline);

	/* Succeeded: a saved entry retains its immutable primitive payload. */
	return;
}

/* Refuses prototype lookalikes, proxies and unrelated native wrappers. */
static int
environment_timeline_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_timeline **timeline)
{
	int status;

	/* Only performance itself has the methods that read the timeline. */
	status = environment_timeline_branded(realm, receiver, &environment_timeline_native, timeline);

	/* Succeeded: the caller borrows the receiver-owned timeline. */
	return status;
}

/* Obtains the timeline behind an object of a brand (performance, performance.timing or performance.navigation). */
static int
environment_timeline_branded(
	struct vm_realm *realm,
	vm_value receiver,
	const struct vm_native_operations *brand,
	struct environment_timeline **timeline)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* Only a genuine object exposes its private timeline. */
	is_object = vm_value_is_object(receiver);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Native operations provide an unforgeable wrapper brand. */
	object = vm_object_of(receiver);
	if (object->native_operations != brand) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The managed payload must belong to the same native representation. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* performance itself holds its listeners there: its timeline is the one of the window they are of. */
	cell = vm_value_as_cell(object->internal);
	if (brand == &environment_timeline_native)
		cell = bind_window_of(((struct bind_listeners *)cell)->home)->performance_timeline;

	/* A malformed wrapper cannot become a native state pointer. */
#if VM_HEAP_NEW
	if (cell == NULL || cell->type != &environment_timeline_class.cell) {
#else
	if (cell == NULL || cell->type != &environment_timeline_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the caller borrows the receiver-owned timeline. */
	*timeline = (struct environment_timeline *)cell;
	return 0;
}

/* Obtains the immutable native state behind an actual entry of one of the kinds (a bit each). */
static int
environment_mark_of(
	struct vm_realm *realm,
	vm_value receiver,
	int kinds,
	struct environment_mark **mark)
{
	struct vm_object *object;
	struct environment_mark *entry;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* Ordinary objects cannot impersonate entries by changing their prototype. */
	is_object = vm_value_is_object(receiver);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Entry and timeline brands remain distinct even after prototype mutation. */
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_mark_native) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The payload's managed type independently validates its layout. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A foreign managed cell is never interpreted as entry storage. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_mark_class.cell) {
#else
	if (cell->type != &environment_mark_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* An entry of another interface has no such member. */
	entry = (struct environment_mark *)cell;
	if ((kinds & (1 << entry->kind)) == 0) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the receiver keeps the entry alive throughout the call. */
	*mark = entry;
	return 0;
}

/* Converts mark arguments and creates an immutable wrapper without buffering it. */
static int
environment_mark_create(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct environment_timeline *timeline,
	int construct,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;
	struct vm_object *prototype;
	struct vm_object *object;
	struct environment_mark *mark;
	struct vm_cell *roots[5];
	vm_value options;
	vm_value detail;
	vm_value copy;
	vm_value timestamp;
	double start;
	size_t index;
	unsigned registered;
	int present;
	int is_object;
	int is_cell;
	int equal;
	size_t height;
	int status;

	/* Required arguments are distinct from an explicit undefined name. */
	*result = VM_VALUE_UNDEFINED;
	if (count == 0U) {
		status = vm_throw_type_error(realm, "A mark name is required");
		return status;
	}

	/* All slots exist before allocation or user conversion can run the collector. */
	registered = 0U;
	for (index = 0; index < 5U; index++) {
		roots[index] = NULL;
	}

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &copy);
	vm_pin_local(realm->heap, &detail);
	vm_pin_local(realm->heap, &options);
	vm_pin_local(realm->heap, &timestamp);

	/* Preserve intermediate dictionary values across reentrant getters. */
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup releases only slots successfully registered with the heap. */
		registered++;
	}

	/* DOMString conversion precedes the dictionary's member reads. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;

	/* A newly converted name survives option getters and prototype lookup. */
	roots[0] = &name->cell;
	options = VM_VALUE_UNDEFINED;
	if (count > 1U)
		options = args[1];

	/* Null and undefined are empty dictionaries; other primitives are rejected. */
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL) {
		is_object = vm_value_is_object(options);
		if (!is_object) {
			status = vm_throw_type_error(realm, "Mark options must be a dictionary");
			goto cleanup;
		}
	}

	/* WebIDL reads dictionary members in lexical order, including absent values. */
	status = bind_get_option(realm, options, "detail", &present, &detail);
	if (status != 0)
		goto cleanup;

	/* The default detail is null, including an explicitly undefined member. */
	if (!present)
		detail = VM_VALUE_NULL;

	/* A getter-produced primitive cell needs its own root before the next getter. */
	is_cell = vm_value_is_cell(detail);
	if (is_cell)
		roots[1] = vm_value_as_cell(detail);

	/* Read the optional timestamp without keeping a pointer into a mutable buffer. */
	status = bind_get_option(realm, options, "startTime", &present, &timestamp);
	if (status != 0)
		goto cleanup;

	/* Explicit times use finite nonnegative DOMHighResTimeStamp values. */
	window = bind_window_of(realm);
	if (timeline != NULL) {
		/* Borrowed methods use the actual receiver's retained relevant global and clock. */
		window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));
	}

	/* The receiver's managed global keeps a child host alive across conversions. */
	start = bind_window_current_time(window);
	if (present) {
		status = vm_to_number(realm, timestamp, &start);
		if (status != 0)
			goto cleanup;

		/* NaN and infinities cannot become an entry timestamp. */
		if (start != start ||
		    start > DBL_MAX ||
		    start < 0.0) {
			status = vm_throw_type_error(realm, "A mark timestamp must be finite and nonnegative");
			goto cleanup;
		}
	}

	/* Legacy PerformanceTiming member names remain reserved for both creation APIs. */
	for (index = 0; environment_timing_names[index] != NULL; index++) {
		equal = vm_string_equal_ascii(name, environment_timing_names[index]);
		if (equal) {
			status = bind_throw_dom(realm, "SyntaxError", "A legacy timing name cannot name a mark");
			goto cleanup;
		}
	}

	/* The entry keeps a structured clone of the detail, which may run the detail's getters. */
	status = environment_detail_clone(realm, window, detail, &copy);
	if (status != 0)
		goto cleanup;
	detail = copy;
	is_cell = vm_value_is_cell(detail);
	if (is_cell)
		roots[1] = vm_value_as_cell(detail);

	/* Only construction consults new.target; performance.mark uses the relevant realm prototype. */
	prototype = window->prototypes[BIND_PERFORMANCE_MARK];
	if (timeline != NULL)
		prototype = timeline->mark_prototype;

	/* Direct construction resolves the explicit new.target prototype in its own realm. */
	if (construct) {
		status = vm_construct_prototype(realm, realm->new_target, prototype, &prototype);
		if (status != 0)
			goto cleanup;
	}

	/* A custom prototype survives the following state and wrapper allocations. */
	roots[2] = &prototype->cell;
	mark = environment_entry_alloc(realm->heap, name, ENVIRONMENT_ENTRY_MARK);
	if (mark == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Initialize the complete traceable payload before another allocation can occur. */
	mark->detail = detail;
	mark->start = start;
	roots[3] = &mark->cell;

	/* A separately saved wrapper owns its state rather than borrowing a Window pointer. */
	object = environment_entry_wrap(realm->heap, prototype, mark);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The wrapper is rooted until the caller has it. */
	roots[4] = &object->cell;
	*result = vm_value_cell(object);
	status = 0;

cleanup:
	/* Release construction roots in reverse order after publication or failure. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Preserve conversion, allocation or construction failures for the caller. */
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: the caller receives an unbuffered, independently owned native mark. */
	return vm_pin_return(realm->heap, height, 0);
}

/* Constructs a mark without adding it to the Window's performance buffer. */
static int
environment_mark_construct(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(receiver);

	/* Preserve the ordinary new.target protocol through the shared mark builder. */
	status = environment_mark_create(realm, args, count, NULL, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: constructing alone did not publish a buffered entry. */
	return 0;
}

/* Creates a real mark and inserts it stably into its receiver's timeline. */
static int
environment_performance_mark(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	vm_value value;
	int status;

	/* Validate the receiver before invoking user argument conversions. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* Conversion may reenter mark or clearMarks; insertion uses the resulting current buffer. */
	status = environment_mark_create(realm, args, count, timeline, 0, result);
	if (status != 0)
		return status;

	/* Native vector growth cannot invoke script or collect the freshly returned wrapper. */
	value = *result;
	status = environment_timeline_insert(realm->heap, timeline, value);
	if (status != 0)
		return status;

	/* Queue this exact producer entry through the actual relevant timeline's observers. */
	status = environment_performance_queue_entry(realm->heap, timeline, value, ENVIRONMENT_ENTRY_MARK);
	if (status != 0)
		return status;

	/* Succeeded: the returned mark is the actual buffered object. */
	return 0;
}

/* Adds an entry to a timeline's buffer, keeping the order of the timestamps and, among equal ones, of insertion. */
static int
environment_timeline_insert(
	struct vm_heap *heap,
	struct environment_timeline *timeline,
	vm_value value)
{
	struct environment_mark *mark;
	struct environment_mark *previous;
	struct vm_object *object;
	vm_value *entries;
	size_t index;
	int status;

	/* Native vector growth cannot invoke script or collect the entry. */
	status = wb_vector_push(&timeline->entries, &value);
	vm_heap_barrier_value(heap, &timeline->cell, value);
	if (status != 0)
		return status;

	/* Preserve insertion order among equal timestamps without calling a JS comparator. */
	object = vm_object_of(value);
	mark = (struct environment_mark *)vm_value_as_cell(object->internal);
	entries = timeline->entries.items;
	index = timeline->entries.count - 1U;
	while (index > 0U) {
		object = vm_object_of(entries[index - 1U]);
		previous = (struct environment_mark *)vm_value_as_cell(object->internal);

		/* An entry goes after the ones that start before it, and after the ones of its moment that do not rank after it. */
		if (previous->start < mark->start)
			break;
		if (previous->start == mark->start && environment_entry_rank(previous->kind) <= environment_entry_rank(mark->kind))
			break;

		/* Shift only references; entry payloads and their JS identities remain unchanged. */
		entries[index] = entries[index - 1U];
		index--;
	}

	/* Publish the entry after every older timestamp and every equal-time predecessor. */
	entries[index] = value;
	if (mark->kind == ENVIRONMENT_ENTRY_RESOURCE)
		timeline->resource_count++;

	/* Succeeded: the entry is in its place. */
	return 0;
}

/* Reads one immutable entry field using the native getter's private part index. */
static int
environment_mark_part(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	struct vm_function *callee;
	int part;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Shared prototype getters still require a genuine native entry brand. */
	status = environment_mark_of(realm, receiver, ENVIRONMENT_ENTRIES_ALL, &mark);
	if (status != 0)
		return status;

	/* Select the field recorded when this accessor was installed. */
	callee = js_builtin_callee(realm);
	part = vm_value_as_int32(callee->data);

	/* Name and detail preserve their independently traced primitive identities. */
	if (part == 0) {
		*result = vm_value_cell(mark->name);
	} else if (part == 1) {
		status = bind_string(realm, environment_entry_type_name(mark->kind), result);
		if (status != 0)
			return status;
	} else if (part == 2) {
		*result = vm_value_number(mark->start);
	} else if (part == 3) {
		*result = vm_value_number(environment_entry_duration(mark));
	} else if (part == 4) {
		/* The mark's detail getter reads marks only. */
		if (mark->kind != ENVIRONMENT_ENTRY_MARK) {
			status = bind_throw_illegal(realm);
			return status;
		}
		*result = mark->detail;
	} else if (part == 5) {
		/* paintTime reads paint timing entries only. */
		if (mark->kind != ENVIRONMENT_ENTRY_PAINT) {
			status = bind_throw_illegal(realm);
			return status;
		}
		*result = vm_value_number(mark->start);
	} else if (part == 7) {
		*result = environment_navigation_id(realm);
	} else {
		/* presentationTime reads paint timing entries only and stays null without presentation feedback. */
		if (mark->kind != ENVIRONMENT_ENTRY_PAINT) {
			status = bind_throw_illegal(realm);
			return status;
		}
		*result = VM_VALUE_NULL;
	}

	/* Succeeded: the readonly native field is reported. */
	return 0;
}

/* Serializes any entry with every member its kind has as ordinary own data properties. */
static int
environment_mark_json(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* toJSON cannot serialize an ordinary prototype lookalike as an entry. */
	status = environment_mark_of(realm, receiver, ENVIRONMENT_ENTRIES_ALL, &mark);
	if (status != 0)
		return status;

	/* Succeeded when the caller has the dictionary of the entry. */
	status = environment_entry_json(realm, mark, result);
	return status;
}

/* Serializes a paint timing entry with its own brand check. */
static int
environment_paint_json(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Refuses non-paint receivers rather than falling back to the base serializer. */
	status = environment_mark_of(realm, receiver, 1 << ENVIRONMENT_ENTRY_PAINT, &mark);
	if (status != 0)
		return status;

	/* Serializes the common fields and the paint timing mixin attributes. */
	status = environment_entry_json(realm, mark, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller holds the serialized paint entry dictionary. */
	return 0;
}

/* The number the entries of a window's document have in common: another one for each document (0 where there is no window). */
static vm_value
environment_navigation_id(
	struct vm_realm *realm)
{
	const struct bind_window *window;

	/* It means nothing by itself, so the time the document's navigation began picks it. */
	window = bind_window_of(realm);
	if (window == NULL)
		return vm_value_int32(0);
	return vm_value_int32((int32_t)(100 + (uint64_t)window->time_origin % 9900U));
}

/* Makes the dictionary an entry's toJSON returns; the caller keeps the entry alive. */
static int
environment_entry_json(
	struct vm_realm *realm,
	const struct environment_mark *mark,
	vm_value *result)
{
	vm_value object;
	struct vm_cell *roots[2];
	unsigned registered;
	vm_value type;
	vm_value value;
	int part;
	size_t height;
	int status;

	/* Reserve the output root before allocation can collect native temporaries. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0U;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &type);
	vm_pin_local(realm->heap, &value);

	/* The output owns one root and the transient type string owns another. */
	registered++;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;

	/* Cleanup owns both registered slots before the first object allocation. */
	registered++;

	/* The common entry dictionary does not serialize mark detail. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Each fallible property definition sees a rooted, partially constructed dictionary. */
	roots[0] = vm_value_as_cell(object);
	status = js_builtin_value(realm, vm_object_of(object), "name", vm_value_cell(mark->name), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Construct the fixed entry type before immediately publishing its value. */
	status = bind_string(realm, environment_entry_type_name(mark->kind), &type);
	if (status != 0)
		goto cleanup;

	/* A generated string remains rooted while its property key is allocated. */
	roots[1] = vm_value_as_cell(type);

	/* The type string remains owned by this property before the next VM allocation. */
	status = js_builtin_value(realm, vm_object_of(object), "entryType", type, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Explicit times preserve their exact finite numeric value. */
	status = js_builtin_value(realm, vm_object_of(object), "startTime", vm_value_number(mark->start), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* The duration as the getter reports it. */
	value = vm_value_number(environment_entry_duration(mark));
	status = js_builtin_value(realm, vm_object_of(object), "duration", value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* The navigation the document came from. */
	status = js_builtin_value(realm, vm_object_of(object), "navigationId", environment_navigation_id(realm), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* An event or first-input entry also serializes what Event Timing adds to it (not the target). */
	if (mark->kind == ENVIRONMENT_ENTRY_EVENT || mark->kind == ENVIRONMENT_ENTRY_FIRST_INPUT) {
		status = js_builtin_value(realm, vm_object_of(object), "interactionId", vm_value_number((double)mark->interaction), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
		status = js_builtin_value(realm, vm_object_of(object), "processingStart", vm_value_number(mark->processing_start), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
		status = js_builtin_value(realm, vm_object_of(object), "processingEnd", vm_value_number(mark->processing_end), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
		value = mark->cancelable ? VM_VALUE_TRUE : VM_VALUE_FALSE;
		status = js_builtin_value(realm, vm_object_of(object), "cancelable", value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* A paint timing entry also serializes its PaintTimingMixin attributes. */
	if (mark->kind == ENVIRONMENT_ENTRY_PAINT) {
		/* Serializes paintTime with the entry's recorded start time. */
		status = js_builtin_value(realm, vm_object_of(object), "paintTime", vm_value_number(mark->start), VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;

		/* Serializes presentationTime as null without presentation feedback. */
		status = js_builtin_value(realm, vm_object_of(object), "presentationTime", VM_VALUE_NULL, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* A resource or navigation entry also serializes the members its interface adds. */
	if (mark->kind == ENVIRONMENT_ENTRY_RESOURCE || mark->kind == ENVIRONMENT_ENTRY_NAVIGATION) {
		for (part = 0; environment_resource_parts[part] != NULL; part++) {
			status = environment_resource_value(realm, mark, part, &value);
			if (status != 0)
				goto cleanup;

			/* The value stays rooted while its property is defined. */
			roots[1] = NULL;
			if (vm_value_is_cell(value))
				roots[1] = vm_value_as_cell(value);
			status = js_builtin_value(realm, vm_object_of(object), environment_resource_parts[part], value, VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
		}
	}

	/* A navigation entry's own members come after the resource ones. */
	if (mark->kind == ENVIRONMENT_ENTRY_NAVIGATION) {
		for (part = 0; environment_navigation_parts[part] != NULL; part++) {
			status = environment_navigation_value(realm, mark, part, &value);
			if (status != 0)
				goto cleanup;

			/* The value stays rooted while its property is defined. */
			roots[1] = NULL;
			if (vm_value_is_cell(value))
				roots[1] = vm_value_as_cell(value);
			status = js_builtin_value(realm, vm_object_of(object), environment_navigation_parts[part], value, VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
		}
	}

	/* Publish the complete dictionary before releasing its construction root. */
	*result = object;

cleanup:
	/* Release temporary ownership on both partial and complete dictionaries. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Propagate an incomplete serialization without claiming success. */
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: the caller owns a common-entry snapshot. */
	return vm_pin_return(realm->heap, height, 0);
}

/* Selects a snapshot after all filter conversions have finished reentering script. */
static int
environment_entries_snapshot(
	struct vm_realm *realm,
	const struct wb_vector *buffer,
	const vm_value *args,
	unsigned count,
	int mode,
	vm_value *result)
{
	struct environment_mark *mark;
	vm_value object;
	struct vm_object *entry;
	vm_value name;
	vm_value type;
	vm_value *entries;
	vm_value value;
	size_t index;
	uint32_t output;
	int matches;
	size_t height;
	int status;

	/* The calling native method already validated and retains the real source receiver. */
	*result = VM_VALUE_UNDEFINED;

	/* Filtered variants require an argument even when it is explicitly undefined. */
	if (mode != 0 && count == 0U) {
		status = vm_throw_type_error(realm, "An entry filter is required");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &type);

	/* getEntriesByName converts its required name before its optional type. */
	if (mode == 2) {
		status = bind_value_to_string(realm, args[0], &name);
		if (status != 0)
			return vm_pin_return(realm->heap, height, status);
	}

	/* getEntriesByType always converts its first argument, including undefined. */
	if (mode == 1) {
		status = bind_value_to_string(realm, args[0], &type);
		if (status != 0)
			return vm_pin_return(realm->heap, height, status);
	}

	/* An omitted or explicitly undefined optional type leaves name matching unfiltered. */
	if (mode == 2 &&
	    count > 1U &&
	    args[1] != VM_VALUE_UNDEFINED) {
		status = bind_value_to_string(realm, args[1], &type);
		if (status != 0)
			return vm_pin_return(realm->heap, height, status);
	}

	/* A real array remains rooted until the native snapshot is complete. */
	object = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, height, ENOMEM);

	/* No later snapshot step calls script or keeps a pointer across user conversion. */
	entries = buffer->items;
	output = 0U;
	for (index = 0; index < buffer->count; index++) {
		value = entries[index];
		entry = vm_object_of(value);
		mark = (struct environment_mark *)vm_value_as_cell(entry->internal);

		/* A type filter selects the entries of that kind. */
		if (type != VM_VALUE_UNDEFINED) {
			matches = vm_text_equal_ascii(vm_text_of(type), environment_entry_type_name(mark->kind));
			if (!matches)
				continue;
		}

		/* Name matching observes complete converted strings rather than object identity. */
		if (name != VM_VALUE_UNDEFINED) {
			matches = vm_text_equal(vm_text_of(name), vm_text_of_string(mark->name));
			if (!matches)
				continue;
		}

		/* Own data definitions cannot invoke an inherited Array index setter. */
		status = vm_object_define(realm->heap, vm_object_of(object), vm_value_int32((int32_t)output), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, height, status);

		/* Advance the output only after its current element has been published. */
		output++;
	}

	/* Succeeded: the caller owns an independent array of real entry identities. */
	*result = object;
	return vm_pin_return(realm->heap, height, 0);
}

/* Keeps performance methods branded separately from delivered EntryList query methods. */
static int
environment_performance_snapshot(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	int mode,
	vm_value *result)
{
	struct environment_timeline *timeline;
	int status;

	/* Only an actual performance receiver can supply this native timeline. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* The navigation, visibility and paint entries are made when something first reads the buffer. */
	status = environment_navigation_ensure(timeline);
	if (status != 0)
		return status;
	status = environment_visibility_ensure(timeline, NULL);
	if (status != 0)
		return status;
	status = environment_paint_ensure(timeline, NULL, NULL);
	if (status != 0)
		return status;

	/* Common conversion and snapshot logic still observes the latest buffer after reentrant getters. */
	status = environment_entries_snapshot(realm, &timeline->entries, args, count, mode, result);
	if (status != 0)
		return status;

	/* Succeeded: the actual performance buffer supplied a fresh array of genuine entries. */
	return 0;
}

/* Returns all currently recorded entries in stable timestamp order. */
static int
environment_performance_entries(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The unfiltered snapshot requires no arguments. */
	status = environment_performance_snapshot(realm, receiver, args, count, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: all native buffered marks were selected. */
	return 0;
}

/* Returns native entries matching one required type string. */
static int
environment_performance_by_type(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Type selection shares the same real timeline snapshot as getEntries. */
	status = environment_performance_snapshot(realm, receiver, args, count, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the type-filtered snapshot is complete. */
	return 0;
}

/* Returns native entries matching a required name and optional type string. */
static int
environment_performance_by_name(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Name selection preserves conversion order and optional undefined semantics. */
	status = environment_performance_snapshot(realm, receiver, args, count, 2, result);
	if (status != 0)
		return status;

	/* Succeeded: the name-filtered snapshot is complete. */
	return 0;
}

/* Gives the entryType a kind of entry reports. */
static const char *
environment_entry_type_name(
	int kind)
{
	return environment_entry_types[kind];
}

/* Finds the kind of entry an entryType names, or -1 when no producer makes it. */
static int
environment_entry_kind(
	const struct vm_string *name)
{
	int kind;
	int equal;

	/* The names are in the order of the kinds. */
	for (kind = 0; environment_entry_types[kind] != NULL; kind++) {
		equal = vm_string_equal_ascii(name, environment_entry_types[kind]);
		if (equal)
			return kind;
	}

	/* Failed: no entry of that type. */
	return -1;
}

/* Gives the place of a kind among the entries of one moment: the navigation first, then visibility, then paint, then the others. */
static int
environment_entry_rank(
	int kind)
{
	/* The entries the document has of itself go first. */
	if (kind == ENVIRONMENT_ENTRY_NAVIGATION)
		return 0;
	if (kind == ENVIRONMENT_ENTRY_VISIBILITY)
		return 1;
	if (kind == ENVIRONMENT_ENTRY_PAINT)
		return 2;

	/* The entries of scripts and fetches keep their order. */
	return 3;
}

/* Gives an entry's duration: the navigation's ends with its load event, whenever that is. */
static double
environment_entry_duration(
	const struct environment_mark *mark)
{
	/* A navigation entry reads its document's moments as they are now. */
	if (mark->kind == ENVIRONMENT_ENTRY_NAVIGATION)
		return mark->timeline->navigation.moments[BIND_MOMENT_LOAD_END];

	/* Every other entry's duration was set when it was made. */
	return mark->duration;
}

/* Makes an entry's payload of a kind, with no detail, start or timing; the caller keeps the name alive. */
static struct environment_mark *
environment_entry_alloc(
	struct vm_heap *heap,
	struct vm_string *name,
	int kind)
{
	struct environment_mark *mark;
	size_t index;

	/* The managed payload. */
#if VM_HEAP_NEW
	mark = (struct environment_mark *)vm_native_new(heap, &environment_mark_class, sizeof(*mark));
#else
	mark = vm_heap_alloc(heap, &environment_mark_type, sizeof(*mark));
#endif
	if (mark == NULL)
		return NULL;

	/* Every field is complete before another allocation can trace it. */
	mark->name = name;
	mark->detail = VM_VALUE_NULL;
	mark->start = 0.0;
	mark->duration = 0.0;
	mark->timeline = NULL;
	mark->kind = kind;
	for (index = 0; index < (size_t)ENVIRONMENT_RESOURCE_TIMES; index++) {
		mark->times[index] = 0.0;
	}
	mark->initiator = "";
	mark->protocol = "";
	mark->content_type = NULL;
	mark->transfer = 0.0;
	mark->encoded = 0.0;
	mark->decoded = 0.0;
	mark->status = 0;
	mark->cached = 0;
	mark->blocking = 0;
	mark->processing_start = 0.0;
	mark->processing_end = 0.0;
	mark->cancelable = 0;
	mark->interaction = 0U;

	/* Succeeded: the payload waits for its wrapper. */
	return mark;
}

/* Makes the wrapper of an entry's payload; the caller keeps the payload and the prototype alive. */
static struct vm_object *
environment_entry_wrap(
	struct vm_heap *heap,
	struct vm_object *prototype,
	struct environment_mark *mark)
{
	struct vm_object *object;

	/* The wrapper owns its state rather than borrowing a Window pointer. */
	object = vm_object_create(heap, prototype);
	if (object == NULL)
		return NULL;

	/* Native branding remains private while ordinary own-property semantics remain available. */
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(mark);
	object->native_operations = &environment_mark_native;

	/* Succeeded: the entry is whole. */
	return object;
}

/*
 * Takes the entries of a kind out of a timeline's buffer, those of a name only when one is given, and keeps the
 * others in their order.  A taken entry stays whole for whoever holds it.
 */
static void
environment_timeline_remove(
	struct environment_timeline *timeline,
	int kind,
	const struct vm_string *name)
{
	struct environment_mark *mark;
	struct vm_object *object;
	vm_value *entries;
	size_t input;
	size_t output;
	int matches;

	/* Compaction allocates nothing and cannot collect the name. */
	entries = timeline->entries.items;
	output = 0U;
	for (input = 0; input < timeline->entries.count; input++) {
		object = vm_object_of(entries[input]);
		mark = (struct environment_mark *)vm_value_as_cell(object->internal);
		matches = mark->kind == kind;
		if (matches && name != NULL)
			matches = vm_string_equal(name, mark->name);
		if (matches) {
			if (kind == ENVIRONMENT_ENTRY_RESOURCE && timeline->resource_count > 0U)
				timeline->resource_count--;
			continue;
		}

		/* Keep unmatched entries in their existing stable order. */
		entries[output] = entries[input];
		output++;
	}

	/* The collector traces only the compacted live portion of the vector. */
	timeline->entries.count = output;
	return;
}

/* Removes buffered references without invalidating separately saved entries. */
static int
environment_performance_clear_marks(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The marks, or those of a name. */
	status = environment_timeline_clear(realm, receiver, args, count, ENVIRONMENT_ENTRY_MARK, result);
	if (status != 0)
		return status;

	/* Succeeded: they are out of the buffer. */
	return 0;
}

/* Removes the buffered measures as clearMarks removes the marks. */
static int
environment_performance_clear_measures(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The measures, or those of a name. */
	status = environment_timeline_clear(realm, receiver, args, count, ENVIRONMENT_ENTRY_MEASURE, result);
	if (status != 0)
		return status;

	/* Succeeded: they are out of the buffer. */
	return 0;
}

/* Takes the entries of a kind out of the receiver's buffer, all or those of the name in the first argument. */
static int
environment_timeline_clear(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	int kind,
	vm_value *result)
{
	struct environment_timeline *timeline;
	struct vm_string *name;
	int status;

	/* The actual performance receiver is required even with no name. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* An absent or undefined optional argument clears every entry of the kind. */
	if (count == 0U || args[0] == VM_VALUE_UNDEFINED) {
		environment_timeline_remove(timeline, kind, NULL);
		return 0;
	}

	/* Conversion can reenter clear or append; only the resulting current buffer is edited. */
	status = vm_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* Succeeded: matching entries no longer belong to the timeline buffer. */
	environment_timeline_remove(timeline, kind, name);
	return 0;
}

/* Removes the buffered resource entries; the ones scripts hold stay whole. */
static int
environment_performance_clear_resources(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual performance receiver has a buffer. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* Succeeded: the buffer holds no resource entry. */
	environment_timeline_remove(timeline, ENVIRONMENT_ENTRY_RESOURCE, NULL);
	return 0;
}

/* Sets how many resource entries the buffer takes; later entries beyond it are dropped. */
static int
environment_performance_set_resource_limit(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	double number;
	int status;

	/* Only an actual performance receiver has a buffer. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* The size is required. */
	if (count == 0U) {
		status = vm_throw_type_error(realm, "A buffer size is required");
		return status;
	}

	/* An unsigned long: the integer part, modulo 2 to the 32nd power (non-finite numbers are 0). */
	status = vm_to_number(realm, args[0], &number);
	if (status != 0)
		return status;
	if (number != number || number > DBL_MAX || number < -DBL_MAX) {
		number = 0.0;
	} else {
		number = fmod(trunc(number), 4294967296.0);
		if (number < 0.0)
			number += 4294967296.0;
	}

	/* Succeeded: the limit is the converted size. */
	timeline->resource_limit = (size_t)number;
	return 0;
}

/* Defines the standard descriptive tag without replacing genuine native brands. */
static int
environment_install_entry_tag(
	struct vm_realm *realm,
	struct vm_object *prototype,
	const char *name)
{
	struct vm_cell *root;
	vm_value value;
	vm_value key;
	vm_value prototype_value;
	size_t mark;
	int status;

	/* Keep the generated tag string through property-storage allocation. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &value);

	/* A tag describes the real native interface rather than supplying its brand. */
	status = bind_string(realm, name, &value);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &root);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The well-known symbol itself remains owned by the actual realm. */
	root = vm_value_as_cell(value);
	key = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);
	status = vm_object_define(realm->heap, vm_object_of(prototype_value), key, value, VM_PROPERTY_CONFIGURABLE);
	vm_heap_remove_root(realm->heap, &root);

	/* A failed definition leaves interface installation incomplete. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: Object.prototype.toString can report this native interface. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Publishes real readonly entry fields after the native interface prototypes exist. */
static int
environment_install_mark_fields(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value prototype;
	struct vm_property property;
	vm_value key;
	const char *name;
	int part;
	int found;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &prototype);

	/* Part selection stays private to each native getter's function data. */
	realm = window->realm;
	for (part = 0; part < 8; part++) {
		prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_ENTRY]);
		name = environment_entry_parts[part];

		/* Subclass attributes belong to their own interface prototypes. */
		if (part == 4)
			prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_MARK]);
		else if (part == 5 || part == 6)
			prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_PAINT_TIMING]);

		/* Existing accessor construction roots getter and accessor allocations. */
		status = environment_part_accessor(realm, vm_object_of(prototype), name, environment_mark_part, NULL, part);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);

		/* WebIDL attributes are enumerable as well as configurable and readonly. */
		key = vm_key_from_ascii(realm->heap, name);
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(window->realm->heap, mark, ENOMEM);

		/* Read the genuine accessor object without replacing its native getter identity. */
		found = vm_object_get_own(realm->heap, vm_object_of(prototype), key, &property);
		if (found < 0) {
			status = vm_lookup_status(found);
			return vm_pin_return(window->realm->heap, mark, status);
		}

		/* A missing newly installed field indicates incomplete publication. */
		if (found == 0)
			return vm_pin_return(window->realm->heap, mark, EINVAL);

		/* Refining one flag preserves the accessor's getter and absent setter. */
		status = vm_object_define(realm->heap, vm_object_of(prototype), key, *property.value, property.attributes | VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The common entry serializer is also an enumerable WebIDL operation. */
	prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_ENTRY]);
	key = vm_key_from_ascii(realm->heap, "toJSON");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* Preserve the serializer installed from the actual native interface table. */
	found = vm_object_get_own(realm->heap, vm_object_of(prototype), key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* An absent serializer cannot be exposed as a complete native interface. */
	if (found == 0)
		return vm_pin_return(window->realm->heap, mark, EINVAL);

	/* WebIDL methods retain writable and configurable flags while becoming enumerable. */
	status = vm_object_define(realm->heap, vm_object_of(prototype), key, *property.value, property.attributes | VM_PROPERTY_ENUMERABLE);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Tags describe the actual interface prototypes while native invocation still checks private state. */
	status = environment_install_entry_tag(realm, window->prototypes[BIND_PERFORMANCE_ENTRY], "PerformanceEntry");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A concrete mark reports its own tag through the inherited native object protocol. */
	status = environment_install_entry_tag(realm, window->prototypes[BIND_PERFORMANCE_MARK], "PerformanceMark");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: genuine entry prototypes expose their readonly native data. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes the value of one member of a resource entry (an index of environment_resource_parts). */
static int
environment_resource_value(
	struct vm_realm *realm,
	const struct environment_mark *mark,
	int part,
	vm_value *value)
{
	const char *text;
	int status;

	/* Strings, from a fixed text or the entry's own. */
	text = NULL;
	*value = vm_value_int32(0);
	switch (part) {
	case ENVIRONMENT_PART_INITIATOR_TYPE:
		text = mark->initiator;
		break;
	case ENVIRONMENT_PART_NEXT_HOP_PROTOCOL:
		text = mark->protocol;
		break;
	case ENVIRONMENT_PART_DELIVERY_TYPE:
		text = "";
		if (mark->cached)
			text = "cache";
		break;
	case ENVIRONMENT_PART_RENDER_BLOCKING_STATUS:
		text = "non-blocking";
		if (mark->blocking)
			text = "blocking";
		break;
	case ENVIRONMENT_PART_CONTENT_ENCODING:
	case ENVIRONMENT_PART_WORKER_MATCHED_SOURCE_TYPE:
	case ENVIRONMENT_PART_WORKER_FINAL_SOURCE_TYPE:
		text = "";
		break;
	default:
		break;
	}
	if (text != NULL) {
		status = bind_string(realm, text, value);
		return status;
	}

	/* The content type is kept as a string of its own. */
	if (part == ENVIRONMENT_PART_CONTENT_TYPE) {
		if (mark->content_type == NULL) {
			status = bind_string(realm, "", value);
			return status;
		}
		*value = vm_value_cell(mark->content_type);
		return 0;
	}

	/* A list of server timings, which no response gives. */
	if (part == ENVIRONMENT_PART_SERVER_TIMING) {
		status = environment_empty_array(realm, value);
		return status;
	}

	/* Numbers. */
	switch (part) {
	case ENVIRONMENT_PART_FETCH_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_FETCH_START]);
		break;
	case ENVIRONMENT_PART_DOMAIN_LOOKUP_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_DOMAIN_LOOKUP_START]);
		break;
	case ENVIRONMENT_PART_DOMAIN_LOOKUP_END:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_DOMAIN_LOOKUP_END]);
		break;
	case ENVIRONMENT_PART_CONNECT_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_CONNECT_START]);
		break;
	case ENVIRONMENT_PART_CONNECT_END:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_CONNECT_END]);
		break;
	case ENVIRONMENT_PART_SECURE_CONNECTION_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_SECURE_CONNECTION_START]);
		break;
	case ENVIRONMENT_PART_REQUEST_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_REQUEST_START]);
		break;
	case ENVIRONMENT_PART_RESPONSE_START:
	case ENVIRONMENT_PART_FINAL_RESPONSE_HEADERS_START:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_RESPONSE_START]);
		break;
	case ENVIRONMENT_PART_RESPONSE_END:
		*value = vm_value_number(mark->times[ENVIRONMENT_TIME_RESPONSE_END]);
		break;
	case ENVIRONMENT_PART_TRANSFER_SIZE:
		*value = vm_value_number(mark->transfer);
		break;
	case ENVIRONMENT_PART_ENCODED_BODY_SIZE:
		*value = vm_value_number(mark->encoded);
		break;
	case ENVIRONMENT_PART_DECODED_BODY_SIZE:
		*value = vm_value_number(mark->decoded);
		break;
	case ENVIRONMENT_PART_RESPONSE_STATUS:
		*value = vm_value_int32(mark->status);
		break;
	default:
		break;
	}

	/* Succeeded: the redirect, worker and interim moments are 0. */
	return 0;
}

/* Reads one attribute of PerformanceResourceTiming, the one the table made the running getter for. */
int
bind_performance_resource_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	const char *interface;
	const char *member;
	int part;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a resource entry, or a navigation entry, which is one, has the members. */
	status = environment_mark_of(realm, this_value, ENVIRONMENT_ENTRIES_FETCHED, &mark);
	if (status != 0)
		return status;

	/* The member this getter was made for. */
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;
	part = environment_name_index(environment_resource_parts, member);
	if (part < 0)
		return EINVAL;
	status = environment_resource_value(realm, mark, part, result);

	/* Succeeded: the member's value. */
	return status;
}

/* Reads one attribute of PerformanceEventTiming, the one the table made the running getter for. */
int
bind_performance_event_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	const struct dom_node *node;
	const char *interface;
	const char *member;
	int connected;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an event or first-input entry has the members. */
	status = environment_mark_of(realm, this_value, ENVIRONMENT_ENTRIES_TIMED, &mark);
	if (status != 0)
		return status;
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;

	/* The member this getter was made for. */
	if (strcmp(member, "processingStart") == 0) {
		*result = vm_value_number(mark->processing_start);
	} else if (strcmp(member, "processingEnd") == 0) {
		*result = vm_value_number(mark->processing_end);
	} else if (strcmp(member, "cancelable") == 0) {
		*result = mark->cancelable ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	} else if (strcmp(member, "interactionId") == 0) {
		*result = vm_value_number((double)mark->interaction);
	} else if (strcmp(member, "target") == 0) {
		/* The target while it is a node in a document. */
		node = bind_node_of(mark->detail);
		connected = 0;
		if (node != NULL)
			connected = dom_is_connected(node);
		*result = connected ? mark->detail : VM_VALUE_NULL;
	} else {
		return EINVAL;
	}

	/* Succeeded: the member's value. */
	return 0;
}

/* Serializes a resource, navigation or event entry (toJSON of the three interfaces). */
int
bind_performance_entry_json(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	const char *interface;
	const char *member;
	int kinds;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The navigation interface's serializer takes no plain resource entry, and the events' only theirs. */
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;
	kinds = ENVIRONMENT_ENTRIES_FETCHED;
	if (strcmp(interface, "PerformanceNavigationTiming") == 0)
		kinds = 1 << ENVIRONMENT_ENTRY_NAVIGATION;
	if (strcmp(interface, "PerformanceEventTiming") == 0)
		kinds = ENVIRONMENT_ENTRIES_TIMED;
	status = environment_mark_of(realm, this_value, kinds, &mark);
	if (status != 0)
		return status;

	/* Succeeded when the caller has the dictionary of the entry. */
	status = environment_entry_json(realm, mark, result);
	return status;
}

/* Gives the interface and the member of the table the running native was made for. */
static int
environment_member_called(
	const struct vm_realm *realm,
	const char **interface,
	const char **member)
{
	const struct surface_interface *entry;
	const struct surface_member *found;
	uint32_t number;
	uint32_t index;
	int status;

	/* The numbers the function keeps. */
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;

	/* Their rows of the table. */
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	found = bind_surface_entry_member(entry, index);
	if (found == NULL)
		return EINVAL;
	*interface = entry->name;
	*member = found->name;

	/* Succeeded: the names are the table's own. */
	return 0;
}

/* Gives the index of a name in a list that ends with NULL, or -1 when the list does not have it. */
static int
environment_name_index(
	const char *const *names,
	const char *name)
{
	int index;

	/* The lists are short and a member of an entry is read rarely. */
	for (index = 0; names[index] != NULL; index++) {
		if (strcmp(names[index], name) == 0)
			return index;
	}

	/* Failed: no such name. */
	return -1;
}

/* Gives the prototype of an interface of the table, which is made the first time; the window keeps it. */
static int
environment_interface_prototype(
	struct bind_window *window,
	const char *name,
	struct vm_object **prototype)
{
	uint32_t number;
	int status;

	/* The interface's number, then its prototype. */
	status = bind_surface_number(name, &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, prototype);

	/* Succeeded: the prototype is the window's own. */
	return status;
}

/* Gives a moment of a resource: the time of the end less what passed since the step, in the window's clock, to a tenth of a millisecond. */
static double
environment_resource_moment(
	double end,
	int64_t finished_us,
	int64_t step_us)
{
	double moment;

	/* The step happened before the end of the fetch, and not after the end of the window's time. */
	moment = end - (double)(finished_us - step_us) / 1000.0;
	if (moment > end)
		moment = end;
	if (moment < 0.0)
		moment = 0.0;
	return (double)(int64_t)(moment * 10.0) / 10.0;
}

/* Raises a moment to the one before it, so the moments never go back. */
static double
environment_resource_after(
	double moment,
	double before)
{
	if (moment < before)
		return before;
	return moment;
}

/* Adds a resource entry to a window's performance buffer and tells the observers of resources.  Returns 0 or an errno value. */
int
bind_performance_resource(
	struct bind_window *window,
	const struct bind_resource_timing *resource)
{
	struct environment_timeline *timeline;
	struct environment_mark *mark;
	struct vm_realm *realm;
	struct vm_object *object;
	vm_value prototype;
	struct vm_string *name;
	struct vm_string *type;
	struct vm_cell *roots[4];
	unsigned registered;
	double times[ENVIRONMENT_RESOURCE_TIMES];
	double end;
	size_t index;
	struct vm_object *made;
	size_t height;
	int status;

	/* A window that is gone or has no buffer records nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return 0;
	timeline = (struct environment_timeline *)window->performance_timeline;
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &prototype);

	/* The interface of the entry. */
	status = environment_interface_prototype(window, "PerformanceResourceTiming", &made);
	if (status != 0)
		return vm_pin_return(window->realm->heap, height, status);
	prototype = vm_value_cell(made);

	/* The moments, from the end of the fetch (now) back by what the loader measured. */
	end = bind_window_current_time(window);
	environment_resource_times(resource, end, resource->finished_us, times);

	/* Newborn cells stay rooted until the entry is whole. */
	for (index = 0; index < 4U; index++) {
		roots[index] = NULL;
	}
	registered = 0U;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The URL, and the content type when the origin lets the page see it. */
	name = vm_string_fixed_utf8(realm->heap, resource->name, strlen(resource->name));
	if (name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[0] = &name->cell;
	type = NULL;
	if (resource->timing_allowed && resource->content_type != NULL && resource->content_type[0] != '\0') {
		type = vm_string_fixed_latin1(realm->heap, (const unsigned char *)resource->content_type, strlen(resource->content_type));
		if (type == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[1] = &type->cell;
	}

	/* The entry, with the state of a mark that has no detail. */
	mark = environment_entry_alloc(realm->heap, name, ENVIRONMENT_ENTRY_RESOURCE);
	if (mark == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	mark->start = times[ENVIRONMENT_TIME_FETCH_START];
	mark->duration = end - times[ENVIRONMENT_TIME_FETCH_START];
	mark->initiator = resource->initiator;
	mark->content_type = type;
	mark->blocking = resource->render_blocking;
	mark->times[ENVIRONMENT_TIME_FETCH_START] = times[ENVIRONMENT_TIME_FETCH_START];
	mark->times[ENVIRONMENT_TIME_RESPONSE_END] = times[ENVIRONMENT_TIME_RESPONSE_END];
	roots[2] = &mark->cell;

	/* What the origin shows: the other moments, the sizes, the status and whether the cache had it. */
	if (resource->timing_allowed) {
		mark->cached = resource->protocol == 0;
		for (index = 0; index < (size_t)ENVIRONMENT_RESOURCE_TIMES; index++) {
			mark->times[index] = times[index];
		}
		mark->encoded = (double)resource->body_size;
		mark->decoded = (double)resource->body_size;
		if (resource->protocol != 0)
			mark->transfer = mark->encoded + 300.0;
		mark->status = resource->status;
		if (resource->protocol == 1)
			mark->protocol = "http/1.1";
		else if (resource->protocol == 2)
			mark->protocol = "h2";
	}

	/* The wrapper. */
	object = environment_entry_wrap(realm->heap, vm_object_of(prototype), mark);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[3] = &object->cell;

	/* The buffer takes it unless it is full, and the observers of resources are told either way. */
	if (timeline->resource_count < timeline->resource_limit) {
		status = environment_timeline_insert(realm->heap, timeline, vm_value_cell(object));
		if (status != 0)
			goto cleanup;
	}
	status = environment_performance_queue_entry(realm->heap, timeline, vm_value_cell(object), ENVIRONMENT_ENTRY_RESOURCE);

cleanup:
	/* The roots go in reverse order. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Succeeded when the entry is in the buffer. */
	return vm_pin_return(window->realm->heap, height, status);
}

/*
 * Keeps the moment of a step of the window's document (a BIND_MOMENT_*) for
 * its navigation entry.  Only the first time counts, and a moment is never
 * 0, which means that the step has not come.
 */
void
bind_performance_moment(
	struct bind_window *window,
	int moment)
{
	struct environment_timeline *timeline;
	double now;

	/* A window that is gone or has no buffer keeps nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return;
	timeline = (struct environment_timeline *)window->performance_timeline;

	/* Only a known moment that has not come is kept. */
	if (moment < 0 || moment >= BIND_MOMENT_COUNT)
		return;
	if (timeline->navigation.moments[moment] != 0.0)
		return;

	/* The window's time now. */
	now = bind_window_current_time(window);
	if (now < 0.1)
		now = 0.1;
	timeline->navigation.moments[moment] = now;
}

/*
 * Records what the loader knew of the fetch of the window's document, before
 * its first script runs, for its navigation entry.  type is how the document
 * was reached ("navigate", "reload" or "back_forward"; NULL is "navigate").
 * Returns 0 or an errno value.
 */
int
bind_performance_navigation(
	struct bind_window *window,
	const struct bind_resource_timing *resource,
	const char *type)
{
	struct environment_timeline *timeline;
	struct environment_navigation *navigation;
	const char *content_type;
	char *name;
	double end;
	int64_t end_us;
	size_t index;
	int secure;

	/* A window that is gone or has no buffer records nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return 0;
	timeline = (struct environment_timeline *)window->performance_timeline;
	navigation = &timeline->navigation;

	/* The URL the document came from is kept, whatever becomes of its URL later. */
	name = strdup(resource->name);
	if (name == NULL)
		return ENOMEM;

	/* The moments of the fetch, back from the window's time now; a step taken is never 0. */
	end = bind_window_current_time(window);
	end_us = wb_stats_now_us();
	environment_resource_times(resource, end, end_us, navigation->times);
	for (index = 0; index < (size_t)ENVIRONMENT_RESOURCE_TIMES; index++) {
		secure = index == (size_t)ENVIRONMENT_TIME_SECURE_CONNECTION_START;
		if (secure && resource->secured_us == 0)
			continue;
		if (navigation->times[index] < 0.1)
			navigation->times[index] = 0.1;
	}

	/* What the fetch was. */
	free(navigation->name);
	navigation->name = name;
	navigation->type = "navigate";
	if (type != NULL)
		navigation->type = type;
	navigation->protocol = "";
	if (resource->protocol == 1)
		navigation->protocol = "http/1.1";
	else if (resource->protocol == 2)
		navigation->protocol = "h2";
	content_type = "";
	if (resource->content_type != NULL)
		content_type = resource->content_type;
	snprintf(navigation->content_type, sizeof(navigation->content_type), "%s", content_type);
	navigation->status = resource->status;
	navigation->cached = resource->protocol == 0;
	navigation->encoded = (double)resource->body_size;
	navigation->decoded = (double)resource->body_size;
	navigation->transfer = 0.0;
	if (resource->protocol != 0)
		navigation->transfer = navigation->encoded + 300.0;
	navigation->given = 1;

	/* The document is being parsed from now on. */
	bind_performance_moment(window, BIND_MOMENT_DOM_LOADING);

	/* Succeeded: the entry can be made when something asks for it. */
	return 0;
}

/*
 * Ends the window's load event for its navigation entry, and tells the
 * observers of navigations.  Returns 0 or an errno value.
 */
int
bind_performance_loaded(
	struct bind_window *window)
{
	struct environment_timeline *timeline;
	int first;
	int observed;
	int status;

	/* A window that is gone or has no buffer has no one to tell. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return 0;
	timeline = (struct environment_timeline *)window->performance_timeline;

	/* The load event ends once. */
	first = timeline->navigation.moments[BIND_MOMENT_LOAD_END] == 0.0;
	bind_performance_moment(window, BIND_MOMENT_LOAD_END);
	if (!first)
		return 0;

	/* The entry is made only for an observer that waits for it. */
	observed = environment_timeline_observed(timeline, ENVIRONMENT_ENTRY_NAVIGATION);
	if (!observed)
		return 0;
	status = environment_navigation_ensure(timeline);
	if (status != 0)
		return status;
	if (timeline->navigation_entry == VM_VALUE_UNDEFINED)
		return 0;

	/* The observers get the finished entry. */
	status = environment_performance_queue_entry(window->realm->heap, timeline, timeline->navigation_entry, ENVIRONMENT_ENTRY_NAVIGATION);
	if (status != 0)
		return status;

	/* Succeeded: the entry waits in the observers' queues. */
	return 0;
}

/*
 * Records that the visibility of the window's document changed, before the
 * document hears it, and tells the observers of it.  Returns 0 or an errno
 * value.
 */
int
bind_performance_visibility(
	struct bind_window *window,
	int hidden)
{
	struct environment_timeline *timeline;
	vm_value entry;
	int observed;
	size_t mark;
	int status;

	/* A window that is gone or has no buffer records nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return 0;
	timeline = (struct environment_timeline *)window->performance_timeline;

	/* The state the document had from its beginning is the other one, when nothing has asked for it before. */
	if (timeline->visibility.count == 0U) {
		status = environment_visibility_keep(timeline, 0.0, !hidden);
		if (status != 0)
			return status;
	}
	status = environment_visibility_keep(timeline, bind_window_current_time(window), hidden);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &entry);

	/* The entry is made only for an observer that waits for it. */
	observed = environment_timeline_observed(timeline, ENVIRONMENT_ENTRY_VISIBILITY);
	if (!observed)
		return vm_pin_return(window->realm->heap, mark, 0);
	entry = VM_VALUE_UNDEFINED;
	status = environment_visibility_ensure(timeline, &entry);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (entry == VM_VALUE_UNDEFINED)
		return vm_pin_return(window->realm->heap, mark, 0);
	status = environment_performance_queue_entry(window->realm->heap, timeline, entry, ENVIRONMENT_ENTRY_VISIBILITY);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the state is recorded and its observers wait for their task. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Keeps one state of the document's visibility, whose entry is made when something asks for it. */
static int
environment_visibility_keep(
	struct environment_timeline *timeline,
	double start,
	int hidden)
{
	struct environment_visibility state;
	int status;

	/* The states stay in the order of their times. */
	state.start = start;
	state.hidden = hidden;
	status = wb_vector_push(&timeline->visibility, &state);

	/* Succeeded: the state waits for its entry. */
	return status;
}

/*
 * Makes the entries of the visibility's states that have none yet and puts
 * them in the buffer.  *last, when last is not NULL, is the newest entry
 * made by this call, which the buffer keeps; it stays as it was when none
 * was made.
 */
static int
environment_visibility_ensure(
	struct environment_timeline *timeline,
	vm_value *last)
{
	const struct environment_visibility *state;
	struct environment_mark *mark;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value prototype;
	struct vm_object *object;
	struct vm_cell *roots[2];
	vm_value name;
	const char *text;
	unsigned registered;
	size_t index;
	struct vm_object *made;
	size_t height;
	int status;

	/* A window that is gone makes none. */
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;

	/* A document whose visibility never changed has the state it has now from its beginning. */
	if (timeline->visibility.count == 0U) {
		status = environment_visibility_keep(timeline, 0.0, window->hidden);
		if (status != 0)
			return status;
	}
	if (timeline->visibility_made == timeline->visibility.count)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &prototype);

	/* The interface of the entries. */
	status = environment_interface_prototype(window, "VisibilityStateEntry", &made);
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);
	prototype = vm_value_cell(made);

	/* Newborn cells stay rooted until the buffer has the entry. */
	for (index = 0; index < 2U; index++) {
		roots[index] = NULL;
	}
	registered = 0U;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* An entry for each state that has none, from the oldest. */
	while (timeline->visibility_made < timeline->visibility.count) {
		state = wb_vector_at(&timeline->visibility, timeline->visibility_made);
		text = "visible";
		if (state->hidden)
			text = "hidden";
		status = bind_string(realm, text, &name);
		if (status != 0)
			goto cleanup;
		roots[0] = vm_value_as_cell(name);
		mark = environment_entry_alloc(realm->heap, (struct vm_string *)vm_value_as_cell(name), ENVIRONMENT_ENTRY_VISIBILITY);
		if (mark == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		mark->start = state->start;
		roots[1] = &mark->cell;

		/* The wrapper takes the payload's root. */
		object = environment_entry_wrap(realm->heap, vm_object_of(prototype), mark);
		if (object == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[1] = &object->cell;
		status = environment_timeline_insert(realm->heap, timeline, vm_value_cell(object));
		if (status != 0)
			goto cleanup;
		timeline->visibility_made++;
		if (last != NULL)
			*last = vm_value_cell(object);
	}

cleanup:
	/* The roots go in reverse order. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed: a state may still have no entry. */
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: every state has its entry. */
	return vm_pin_return(realm->heap, height, 0);
}

/*
 * Records first-paint and first-contentful-paint for the window's document and
 * notifies observers of paint entries.  Returns 0 or an errno value.
 */
int
bind_performance_paint(
	struct bind_window *window,
	double time)
{
	struct environment_timeline *timeline;
	vm_value created[2];
	size_t created_count;
	size_t index;
	size_t mark;
	int observed;
	int ensure_status;
	int queue_status;

	/* Ignores detached, hidden, already recorded, or uninitialized windows. */
	if (window == NULL ||
	    window->detached ||
	    window->hidden ||
	    window->paint_recorded ||
	    window->performance_timeline == NULL)
		return 0;

	/* Rejects negative, NaN, or infinite paint timestamps. */
	if (!(time >= 0.0) || time > DBL_MAX)
		return 0;

	/* Keeps the first paint moments once per document. */
	timeline = (struct environment_timeline *)window->performance_timeline;
	if (timeline->first_paint >= 0.0 && timeline->first_contentful_paint >= 0.0) {
		window->paint_recorded = 1;
		return 0;
	}

	/* Records first-paint when not yet set. */
	if (timeline->first_paint < 0.0)
		timeline->first_paint = time;

	/* Records first-contentful-paint when not yet set. */
	if (timeline->first_contentful_paint < 0.0)
		timeline->first_contentful_paint = time;
	window->paint_recorded = 1;

	/* Snapshots the document state at FCP so initial LCP timing never rewinds later changes. */
	if (window->document != NULL) {
		window->paint_doc_generation = window->document->generation;
		window->paint_images_generation = window->document->images_generation;
	}
	window->paint_sheets_generation = 0U;
	if (window->host.sheets_generation != NULL)
		window->paint_sheets_generation = window->host.sheets_generation(window->host.context);
	bind_window_scroll(window, &window->paint_scroll_x, &window->paint_scroll_y);
	window->paint_viewport_width = window->viewport_width;
	window->paint_viewport_height = window->viewport_height;

	/* Defers entry object allocation until something queries the buffer or observes paint. */
	observed = environment_timeline_observed(timeline, ENVIRONMENT_ENTRY_PAINT);
	if (!observed)
		return 0;

	/* Keeps newly built entries pinned while queuing them to observers. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &created[0]);
	vm_pin_local(window->realm->heap, &created[1]);
	created_count = 0U;

	/* Builds buffered paint entries for the recorded moments. */
	ensure_status = environment_paint_ensure(timeline, created, &created_count);

	/* Queues every newly created entry even when a later allocation failed. */
	queue_status = 0;
	for (index = 0; index < created_count; index++) {
		queue_status = environment_performance_queue_entry(window->realm->heap, timeline, created[index], ENVIRONMENT_ENTRY_PAINT);
		if (queue_status != 0)
			break;
	}

	/* Reports any allocation or queueing failure after notifying completed entries. */
	if (ensure_status != 0)
		return vm_pin_return(window->realm->heap, mark, ensure_status);
	if (queue_status != 0)
		return vm_pin_return(window->realm->heap, mark, queue_status);

	/* Succeeded: paint timing entries are recorded and queued for observers. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Creates buffered PerformancePaintTiming entries for any recorded paint
 * moments that do not have entries yet.  When created is not NULL, newly made
 * entries are placed in the caller's pinned array and counted in *created_count.
 */
static int
environment_paint_ensure(
	struct environment_timeline *timeline,
	vm_value *created,
	size_t *created_count)
{
	static const char *const names[2] = { "first-paint", "first-contentful-paint" };
	double times[2];
	struct environment_mark *mark;
	struct vm_realm *realm;
	vm_value prototype;
	vm_value name;
	vm_value mark_value;
	vm_value entry;
	struct vm_object *object;
	unsigned bit;
	size_t index;
	size_t height;
	int status;

	/* Initializes the caller's count before any early return. */
	if (created_count != NULL)
		*created_count = 0U;

	/* Returns immediately when no recorded paint moment is missing an entry. */
	times[0] = timeline->first_paint;
	times[1] = timeline->first_contentful_paint;
	if ((times[0] < 0.0 || (timeline->paint_made & 1U) != 0U) &&
	    (times[1] < 0.0 || (timeline->paint_made & 2U) != 0U))
		return 0;

	/* Resolves the timeline's realm and its paint interface prototype. */
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	if (realm == NULL || timeline->paint_prototype == NULL)
		return 0;

	/* Keeps movable and newborn cells pinned across allocations. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &mark_value);
	vm_pin_local(realm->heap, &entry);
	prototype = vm_value_cell(timeline->paint_prototype);

	/* Creates first-paint and first-contentful-paint in order when recorded. */
	status = 0;
	for (index = 0; index < 2U; index++) {
		/* Skips moments not yet recorded or already materialized. */
		bit = 1U << index;
		if (times[index] < 0.0 || (timeline->paint_made & bit) != 0U)
			continue;

		/* Allocates the entry name string. */
		status = bind_string(realm, names[index], &name);
		if (status != 0)
			break;

		/* Allocates the native paint payload before attaching the pinned name. */
		mark = environment_entry_alloc(realm->heap, NULL, ENVIRONMENT_ENTRY_PAINT);
		if (mark == NULL) {
			status = ENOMEM;
			break;
		}
		mark_value = vm_value_cell(mark);
		mark->name = (struct vm_string *)vm_value_as_cell(name);
		vm_heap_barrier(realm->heap, &mark->cell, mark->name);
		mark->start = times[index];

		/* Wraps the payload and inserts it into the timeline buffer. */
		object = environment_entry_wrap(realm->heap, vm_object_of(prototype), mark);
		if (object == NULL) {
			status = ENOMEM;
			break;
		}
		entry = vm_value_cell(object);

		/* Publishes the wrapper into the timeline buffer and marks this moment created. */
		status = environment_timeline_insert(realm->heap, timeline, entry);
		if (status != 0)
			break;
		timeline->paint_made |= bit;

		/* Hands the newly made entry back to callers that notify observers. */
		if (created != NULL && created_count != NULL) {
			created[*created_count] = entry;
			(*created_count)++;
		}
		mark_value = VM_VALUE_UNDEFINED;
		entry = VM_VALUE_UNDEFINED;
	}

	/* Propagates any allocation failure. */
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: every recorded paint moment has its buffered entry. */
	return vm_pin_return(realm->heap, height, 0);
}

/* Fills the moments of a fetch (by ENVIRONMENT_TIME_*) in the window's clock: end is its time at end_us of the loader's clock. */
static void
environment_resource_times(
	const struct bind_resource_timing *resource,
	double end,
	int64_t end_us,
	double *times)
{
	double response_end;
	double fetch;
	double lookup_end;
	double connect_end;
	double secure;
	double sent;
	double first;

	/* The end of the response, which is the end itself when the fetch ended then. */
	response_end = end;
	if (resource->finished_us != end_us)
		response_end = environment_resource_moment(end, end_us, resource->finished_us);

	/* Each step the loader measured, never before the one before it. */
	fetch = response_end;
	if (resource->begun_us != 0)
		fetch = environment_resource_moment(end, end_us, resource->begun_us);
	lookup_end = fetch;
	if (resource->resolved_us != 0)
		lookup_end = environment_resource_after(environment_resource_moment(end, end_us, resource->resolved_us), fetch);
	connect_end = lookup_end;
	secure = 0.0;
	if (resource->connected_us != 0)
		connect_end = environment_resource_after(environment_resource_moment(end, end_us, resource->connected_us), lookup_end);
	if (resource->secured_us != 0) {
		secure = connect_end;
		connect_end = environment_resource_after(environment_resource_moment(end, end_us, resource->secured_us), connect_end);
	}
	sent = connect_end;
	if (resource->sent_us != 0)
		sent = environment_resource_after(environment_resource_moment(end, end_us, resource->sent_us), connect_end);
	first = response_end;
	if (resource->first_byte_us != 0)
		first = environment_resource_after(environment_resource_moment(end, end_us, resource->first_byte_us), sent);
	if (first < sent)
		first = sent;

	/* The moments by their index. */
	times[ENVIRONMENT_TIME_FETCH_START] = fetch;
	times[ENVIRONMENT_TIME_DOMAIN_LOOKUP_START] = fetch;
	times[ENVIRONMENT_TIME_DOMAIN_LOOKUP_END] = lookup_end;
	times[ENVIRONMENT_TIME_CONNECT_START] = lookup_end;
	times[ENVIRONMENT_TIME_SECURE_CONNECTION_START] = secure;
	times[ENVIRONMENT_TIME_CONNECT_END] = connect_end;
	times[ENVIRONMENT_TIME_REQUEST_START] = sent;
	times[ENVIRONMENT_TIME_RESPONSE_START] = first;
	times[ENVIRONMENT_TIME_RESPONSE_END] = response_end;
}

/* Tells whether an observer of the timeline waits for entries of a kind. */
static int
environment_timeline_observed(
	const struct environment_timeline *timeline,
	int kind)
{
	const struct environment_performance_observer *observer;
	const struct vm_object *object;
	const vm_value *items;
	size_t index;

	/* Only the active observers are listed. */
	items = timeline->observers.items;
	for (index = 0; index < timeline->observers.count; index++) {
		object = vm_object_of(items[index]);
		observer = (const struct environment_performance_observer *)vm_value_as_cell(object->internal);
		if ((observer->types & (1 << kind)) != 0)
			return 1;
	}

	/* None waits for it. */
	return 0;
}

/*
 * Makes the navigation entry, the first time something asks for it, and puts
 * it in the buffer.  A page that asks nothing pays nothing for it.
 */
static int
environment_navigation_ensure(
	struct environment_timeline *timeline)
{
	struct environment_navigation *navigation;
	struct environment_mark *mark;
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_object *object;
	vm_value prototype;
	struct vm_string *name;
	struct vm_string *type;
	struct vm_cell *roots[4];
	vm_value location;
	vm_value entry;
	unsigned registered;
	size_t index;
	struct vm_object *made;
	size_t height;
	int status;

	/* The entry is made once. */
	if (timeline->navigation_entry != VM_VALUE_UNDEFINED)
		return 0;

	/* A window that is gone makes none. */
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;
	navigation = &timeline->navigation;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &location);
	vm_pin_local(realm->heap, &prototype);

	/* The interface of the entry. */
	status = environment_interface_prototype(window, "PerformanceNavigationTiming", &made);
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);
	prototype = vm_value_cell(made);

	/* Newborn cells stay rooted until the entry is whole. */
	for (index = 0; index < 4U; index++) {
		roots[index] = NULL;
	}
	registered = 0U;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The URL the fetch told of, or else the document's. */
	if (navigation->given) {
		name = vm_string_fixed_utf8(realm->heap, navigation->name, strlen(navigation->name));
		if (name == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	} else {
		status = bind_location_part(window, BIND_LOCATION_HREF, &location);
		if (status != 0)
			goto cleanup;
		name = vm_string_fix(realm->heap, location);
		if (name == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	}
	roots[0] = &name->cell;

	/* The content type, when the response told one. */
	type = NULL;
	if (navigation->content_type[0] != '\0') {
		type = vm_string_fixed_latin1(realm->heap, (const unsigned char *)navigation->content_type, strlen(navigation->content_type));
		if (type == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[1] = &type->cell;
	}

	/* The entry, which starts at the window's time 0. */
	mark = environment_entry_alloc(realm->heap, name, ENVIRONMENT_ENTRY_NAVIGATION);
	if (mark == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	mark->timeline = timeline;
	mark->initiator = "navigation";
	mark->protocol = navigation->protocol;
	mark->content_type = type;
	mark->transfer = navigation->transfer;
	mark->encoded = navigation->encoded;
	mark->decoded = navigation->decoded;
	mark->status = navigation->status;
	mark->cached = navigation->cached;
	for (index = 0; index < (size_t)ENVIRONMENT_RESOURCE_TIMES; index++) {
		mark->times[index] = navigation->times[index];
		if (!navigation->given && index != (size_t)ENVIRONMENT_TIME_SECURE_CONNECTION_START)
			mark->times[index] = 0.1;
	}
	roots[2] = &mark->cell;

	/* The wrapper. */
	object = environment_entry_wrap(realm->heap, vm_object_of(prototype), mark);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[3] = &object->cell;
	entry = vm_value_cell(object);

	/* The buffer takes it, and the timeline keeps the one entry. */
	status = environment_timeline_insert(realm->heap, timeline, entry);
	if (status != 0)
		goto cleanup;
	timeline->navigation_entry = entry;
	vm_heap_barrier_value(realm->heap, &timeline->cell, entry);

cleanup:
	/* The roots go in reverse order. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed: no entry. */
	if (status != 0)
		return vm_pin_return(realm->heap, height, status);

	/* Succeeded: the entry is in the buffer. */
	return vm_pin_return(realm->heap, height, 0);
}

/* Reads one attribute of PerformanceNavigationTiming, the one the table made the running getter for. */
int
bind_performance_navigation_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	const char *interface;
	const char *member;
	int part;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine navigation entry has the members. */
	status = environment_mark_of(realm, this_value, 1 << ENVIRONMENT_ENTRY_NAVIGATION, &mark);
	if (status != 0)
		return status;

	/* The member this getter was made for. */
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;
	part = environment_name_index(environment_navigation_parts, member);
	if (part < 0)
		return EINVAL;
	status = environment_navigation_value(realm, mark, part, result);

	/* Succeeded: the member's value. */
	return status;
}

/* Gives the value of a navigation entry's member, the document's moments as they are now. */
static int
environment_navigation_value(
	struct vm_realm *realm,
	const struct environment_mark *mark,
	int part,
	vm_value *value)
{
	const struct environment_navigation *navigation;
	int status;

	/* No document is unloaded for it, no redirect is counted, and it is not prerendered. */
	navigation = &mark->timeline->navigation;
	*value = vm_value_int32(0);

	/* The members by their index. */
	switch (part) {
	case ENVIRONMENT_PART_DOM_INTERACTIVE:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_DOM_INTERACTIVE]);
		break;
	case ENVIRONMENT_PART_DOM_CONTENT_LOADED_EVENT_START:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_CONTENT_LOADED_START]);
		break;
	case ENVIRONMENT_PART_DOM_CONTENT_LOADED_EVENT_END:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_CONTENT_LOADED_END]);
		break;
	case ENVIRONMENT_PART_DOM_COMPLETE:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_DOM_COMPLETE]);
		break;
	case ENVIRONMENT_PART_LOAD_EVENT_START:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_LOAD_START]);
		break;
	case ENVIRONMENT_PART_LOAD_EVENT_END:
		*value = vm_value_number(navigation->moments[BIND_MOMENT_LOAD_END]);
		break;
	case ENVIRONMENT_PART_NAVIGATION_TYPE:
		status = bind_string(realm, navigation->type, value);
		return status;
	case ENVIRONMENT_PART_NOT_RESTORED_REASONS:
	case ENVIRONMENT_PART_CONFIDENCE:
		*value = VM_VALUE_NULL;
		break;
	default:
		break;
	}

	/* Succeeded: the member's value. */
	return 0;
}

/* performance.timing: the one PerformanceTiming of the window, made when it is first read. */
static int
environment_performance_timing(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance has the timeline the record reads. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* The record is made once. */
	if (timeline->timing_record == NULL) {
		status = environment_record_make(timeline, "PerformanceTiming", &environment_timing_record_native, &timeline->timing_record);
		if (status != 0)
			return status;
	}
	*result = vm_value_cell(timeline->timing_record);

	/* Succeeded: every read gives the same object. */
	return 0;
}

/* performance.navigation: the one PerformanceNavigation of the window, made when it is first read. */
static int
environment_performance_navigation(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance has the timeline the record reads. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* The record is made once. */
	if (timeline->navigation_record == NULL) {
		status = environment_record_make(timeline, "PerformanceNavigation", &environment_navigation_record_native, &timeline->navigation_record);
		if (status != 0)
			return status;
	}
	*result = vm_value_cell(timeline->navigation_record);

	/* Succeeded: every read gives the same object. */
	return 0;
}

/* performance.interactionCount: how many interactions the window's events had. */
static int
environment_performance_interaction_count(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	struct vm_realm *owner;
	const struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance has the timeline of a window. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;
	owner = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	window = bind_window_of(owner);
	*result = vm_value_number(window == NULL ? 0.0 : (double)bind_interaction_count(window));

	/* Succeeded: the count is reported. */
	return 0;
}

/* performance.eventCounts: the one EventCounts of the window, made when it is first read. */
static int
environment_performance_event_counts(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance has the timeline the object reads. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;

	/* The object is made once. */
	if (timeline->event_counts_record == NULL) {
		status = environment_record_make(timeline, "EventCounts", &environment_event_counts_native, &timeline->event_counts_record);
		if (status != 0)
			return status;
	}
	*result = vm_value_cell(timeline->event_counts_record);

	/* Succeeded: every read gives the same object. */
	return 0;
}

/* performance.toJSON(): the time origin and the two records, which serialize themselves. */
static int
environment_performance_json(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	const struct bind_window *window;
	vm_value object;
	vm_value made;
	vm_value timing;
	vm_value navigation;
	double origin;
	int status;

	/* The receiver, the two records and the dictionary are held to the end. */
	vm_pin_argument(realm->heap, &receiver);
	vm_pin_local(realm->heap, &timing);
	vm_pin_local(realm->heap, &navigation);
	vm_pin_local(realm->heap, &made);

	/* The records, which the timeline of the receiver keeps. */
	status = vm_native_run(realm, environment_performance_timing, receiver, args, count, &timing);
	if (status != 0)
		return status;
	status = vm_native_run(realm, environment_performance_navigation, receiver, args, count, &navigation);
	if (status != 0)
		return status;

	/* The time origin of the receiver's own window. */
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;
	origin = 0.0;
	window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));
	if (window != NULL)
		origin = window->time_origin;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &object);

	/* The dictionary. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return ENOMEM;
	made = object;

	/* The three members, in the order browsers give them. */
	status = js_builtin_value(realm, vm_object_of(object), "timeOrigin", vm_value_number(origin), VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(object), "timing", timing, VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(object), "navigation", navigation, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the dictionary. */
	*result = object;
	return 0;
}

/* Makes an object of an interface that reads a timeline, and keeps it in a field of the timeline. */
static int
environment_record_make(
	struct environment_timeline *timeline,
	const char *name,
	const struct vm_native_operations *brand,
	struct vm_object **record)
{
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_object *prototype;
	struct vm_object *object;
	int status;

	/* The object belongs to the window of the timeline, whichever realm's getter was called; one that is gone has no interfaces. */
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;
	status = environment_interface_prototype(window, name, &prototype);
	if (status != 0)
		return status;

	/* Its state is the timeline, told apart from performance by the brand. */
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(timeline);
	object->native_operations = brand;

	/* Succeeded: the timeline keeps it. */
	*record = object;
	vm_heap_barrier(realm->heap, &timeline->cell, object);
	return 0;
}

/* Reads one attribute of PerformanceTiming, the one the table made the running getter for. */
int
bind_performance_timing_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	const char *interface;
	const char *member;
	int index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance.timing has the moments. */
	status = environment_timeline_branded(realm, this_value, &environment_timing_record_native, &timeline);
	if (status != 0)
		return status;

	/* The moment this getter was made for. */
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;
	index = environment_name_index(environment_timing_names, member);
	if (index < 0)
		return EINVAL;
	*result = vm_value_number(environment_timing_value(timeline, (size_t)index));

	/* Succeeded: the moment as it is now. */
	return 0;
}

/* Serializes performance.timing: a dictionary of its moments as they are now. */
int
bind_performance_timing_json(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	vm_value object;
	struct vm_cell *root;
	vm_value value;
	size_t index;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance.timing has the moments. */
	status = environment_timeline_branded(realm, this_value, &environment_timing_record_native, &timeline);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* The dictionary stays rooted while its properties are defined. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY) {
		vm_heap_remove_root(realm->heap, &root);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	root = vm_value_as_cell(object);

	/* Each moment by its name. */
	for (index = 0; environment_timing_names[index] != NULL && status == 0; index++) {
		value = vm_value_number(environment_timing_value(timeline, index));
		status = js_builtin_value(realm, vm_object_of(object), environment_timing_names[index], value, VM_PROPERTY_DEFAULT);
	}
	*result = object;
	vm_heap_remove_root(realm->heap, &root);

	/* Succeeded when every moment is in the dictionary. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads one attribute of PerformanceNavigation: how the document was reached, or how many redirects led to it. */
int
bind_performance_legacy_navigation_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	const char *interface;
	const char *member;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance.navigation has the members. */
	status = environment_timeline_branded(realm, this_value, &environment_navigation_record_native, &timeline);
	if (status != 0)
		return status;

	/* The member this getter was made for; no redirect is counted. */
	status = environment_member_called(realm, &interface, &member);
	if (status != 0)
		return status;
	*result = vm_value_int32(0);
	if (strcmp(member, "type") == 0)
		*result = vm_value_int32(environment_navigation_number(timeline));

	/* Succeeded: the member's value. */
	return 0;
}

/* Serializes performance.navigation. */
int
bind_performance_legacy_navigation_json(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	vm_value object;
	struct vm_cell *root;
	vm_value type;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine performance.navigation has the members. */
	status = environment_timeline_branded(realm, this_value, &environment_navigation_record_native, &timeline);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* The dictionary stays rooted while its properties are defined. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY) {
		vm_heap_remove_root(realm->heap, &root);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	root = vm_value_as_cell(object);

	/* The two members, as the getters report them. */
	type = vm_value_int32(environment_navigation_number(timeline));
	status = js_builtin_value(realm, vm_object_of(object), "type", type, VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(object), "redirectCount", vm_value_int32(0), VM_PROPERTY_DEFAULT);
	*result = object;
	vm_heap_remove_root(realm->heap, &root);

	/* Succeeded when both members are in the dictionary. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Gives the PerformanceNavigation.TYPE_* number of how the document was reached. */
static int
environment_navigation_number(
	const struct environment_timeline *timeline)
{
	/* The types a navigation entry names. */
	if (strcmp(timeline->navigation.type, "reload") == 0)
		return 1;
	if (strcmp(timeline->navigation.type, "back_forward") == 0)
		return 2;

	/* Any other way is an ordinary navigation. */
	return 0;
}

/*
 * Counts a trusted event the window dispatches, when performance.eventCounts
 * lists its type, and gives the number of its type among the listed ones (-1
 * for any other).  The counts are made at the first one; without memory the
 * event is not counted.
 */
int
bind_performance_count_event(
	struct bind_window *window,
	const struct vm_string *type)
{
	int index;

	/* Only the listed types are counted. */
	index = environment_counted_type_index(vm_text_of_string(type));
	if (index < 0)
		return -1;

	/* The counts are made at the first counted event. */
	if (window->event_counts == NULL) {
		window->event_counts = calloc(ENVIRONMENT_COUNTED_TYPES, sizeof(*window->event_counts));
		if (window->event_counts == NULL)
			return index;
	}
	window->event_counts[index]++;

	/* Succeeded: the event is counted. */
	return index;
}

/*
 * The listeners of a counted event (type: its number) have run: the event waits for the window's next rendering update,
 * which is asked for, to become an entry.  held is a pointerdown's serial while its interaction is not known.  Without
 * memory it makes none.
 */
void
bind_performance_event_dispatched(
	struct bind_window *window,
	int type,
	const struct bind_event *event,
	double processing_start,
	uint64_t interaction,
	uint32_t held)
{
	struct environment_timeline *timeline;
	struct environment_event_record record;
	const struct environment_event_record *held_record;
	struct vm_heap *heap;
	vm_value target;
	size_t index;
	size_t mark;
	int hover;
	int observed;
	int error;

	/* A window that is gone or has no buffer keeps nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return;
	timeline = (struct environment_timeline *)window->performance_timeline;

	/* What the entry will say. */
	record.type = type;
	record.cancelable = event->cancelable;
	record.start = event->time_stamp;
	record.processing_start = processing_start;
	record.processing_end = bind_window_current_time(window);
	record.target = event->target;
	record.interaction = interaction;
	record.held = held;
	record.presented = 0.0;

	/* A quick move over the elements that no observer of events waits for is left out. */
	hover = environment_event_hover(type);
	if (hover && record.processing_end - record.start < ENVIRONMENT_EVENT_HOVER) {
		observed = environment_timeline_observed(timeline, ENVIRONMENT_ENTRY_EVENT);
		if (!observed)
			return;
	}
	/* A full list makes room: the oldest pointerdown still held goes without an interaction. */
	if (timeline->event_records.count >= ENVIRONMENT_EVENT_WAITING) {
		held_record = NULL;
		for (index = 0; index < timeline->event_records.count; index++) {
			held_record = wb_vector_at(&timeline->event_records, index);
			if (held_record->held != 0U)
				break;
		}
		if (index == timeline->event_records.count)
			return;

		/* Its entry may be made here, which may collect: the target is kept in a slot meanwhile. */
		heap = window->realm->heap;
		mark = vm_pin_enter(heap);
		vm_pin_local(heap, &target);
		target = record.target;
		bind_performance_event_released(window, held_record->held, 0U);
		record.target = target;
		vm_pin_leave(heap, mark);
		if (timeline->event_records.count >= ENVIRONMENT_EVENT_WAITING)
			return;
	}

	/* It waits for the rendering update. */
	error = wb_vector_push(&timeline->event_records, &record);
	if (error != 0)
		return;
	vm_heap_barrier_value(window->realm->heap, &timeline->cell, record.target);
	(void)bind_rendering_request(window);
}

/*
 * The interaction of the pointerdown held under a serial is known (0 for none).  One already shown in an update becomes
 * its entry now, with that update's time; otherwise at the next one.
 */
void
bind_performance_event_released(
	struct bind_window *window,
	uint32_t serial,
	uint64_t interaction)
{
	struct environment_timeline *timeline;
	struct environment_event_record *record;
	double presented;
	size_t index;

	/* A window that is gone or has no buffer keeps nothing. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return;
	timeline = (struct environment_timeline *)window->performance_timeline;

	/* The record held under the serial (one that was never kept has none). */
	for (index = 0; index < timeline->event_records.count; index++) {
		record = wb_vector_at(&timeline->event_records, index);
		if (record->held != serial)
			continue;
		record->held = 0U;
		record->interaction = interaction;
		presented = record->presented;
		if (presented != 0.0) {
			environment_event_present(window, timeline, index, presented);
			environment_event_drop(timeline, index);
		} else {
			(void)bind_rendering_request(window);
		}
		return;
	}
}

/* A rendering update of the window ended: the events that waited for it become entries, for those who want them. */
void
bind_performance_event_presented(
	struct bind_window *window)
{
	struct environment_timeline *timeline;
	struct environment_event_record *record;
	struct environment_event_record *records;
	double now;
	size_t index;
	size_t kept;

	/* Nothing waited. */
	if (window == NULL || window->detached || window->performance_timeline == NULL)
		return;
	timeline = (struct environment_timeline *)window->performance_timeline;
	if (timeline->event_records.count == 0U)
		return;

	/*
	 * Every waiting event lasted until now; the vector keeps them (and their targets) while their entries are made.  A
	 * held pointerdown stays, noting the update it was shown in.
	 */
	now = bind_window_current_time(window);
	for (index = 0; index < timeline->event_records.count; index++) {
		record = wb_vector_at(&timeline->event_records, index);
		if (record->held != 0U) {
			if (record->presented == 0.0)
				record->presented = now;
			continue;
		}
		environment_event_present(window, timeline, index, now);
	}

	/* The held ones move to the front of the same vector (their targets stay with the same cell). */
	records = timeline->event_records.items;
	kept = 0U;
	for (index = 0; index < timeline->event_records.count; index++) {
		if (records[index].held == 0U)
			continue;
		records[kept] = records[index];
		kept++;
	}
	timeline->event_records.count = kept;
}

/* Takes a waiting event out of the list, the ones after it moving up (their targets stay with the same cell). */
static void
environment_event_drop(
	struct environment_timeline *timeline,
	size_t index)
{
	struct environment_event_record *records;

	/* The rest moves up one place. */
	records = timeline->event_records.items;
	memmove(&records[index], &records[index + 1U], (timeline->event_records.count - index - 1U) * sizeof(*records));
	timeline->event_records.count--;
}

/* Tells whether a counted type is of a pointer or mouse moving over elements. */
static int
environment_event_hover(
	int type)
{
	static const char *const names[] = {
		"pointerover", "pointerout", "pointerenter", "pointerleave", "mouseover", "mouseout", "mouseenter", "mouseleave", NULL
	};
	int index;

	/* The name of the type among them. */
	index = environment_name_index(names, environment_counted_types[type]);
	return index >= 0;
}

/* Tells whether an entry of a duration is wanted by an observer of events or by the buffer kept for later ones. */
static int
environment_event_wanted(
	const struct environment_timeline *timeline,
	double duration)
{
	const struct environment_performance_observer *observer;
	const struct vm_object *object;
	const vm_value *items;
	size_t index;

	/* The buffer takes a long one while it has room. */
	if (duration >= ENVIRONMENT_EVENT_THRESHOLD && timeline->event_buffer.count < ENVIRONMENT_EVENT_BUFFER)
		return 1;

	/* An observer whose threshold it reaches. */
	items = timeline->observers.items;
	for (index = 0; index < timeline->observers.count; index++) {
		object = vm_object_of(items[index]);
		observer = (const struct environment_performance_observer *)vm_value_as_cell(object->internal);
		if ((observer->types & (1 << ENVIRONMENT_ENTRY_EVENT)) != 0 && duration >= observer->event_threshold)
			return 1;
	}

	/* Failed: nobody wants it. */
	return 0;
}

/* Makes the entry (of a kind: an event or a first input) of a waiting event that lasted a duration. */
static int
environment_event_entry(
	struct bind_window *window,
	struct environment_timeline *timeline,
	size_t index,
	double duration,
	int kind,
	vm_value *entry)
{
	const struct environment_event_record *record;
	struct environment_mark *mark;
	struct vm_heap *heap;
	struct vm_object *made;
	struct vm_object *object;
	struct vm_string *name;
	vm_value prototype;
	vm_value mark_value;
	size_t height;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	height = vm_pin_enter(heap);
	vm_pin_local(heap, &prototype);
	vm_pin_local(heap, &mark_value);

	/* The interface of the entry and the name of the event (an atom stays where it is). */
	status = environment_interface_prototype(window, "PerformanceEventTiming", &made);
	if (status != 0)
		return vm_pin_return(heap, height, status);
	prototype = vm_value_cell(made);
	record = wb_vector_at(&timeline->event_records, index);
	name = vm_atom_from_ascii(heap, environment_counted_types[record->type]);
	if (name == NULL)
		return vm_pin_return(heap, height, ENOMEM);

	/* The payload, then its facts (the record is read again: the allocations may move the target). */
	mark = environment_entry_alloc(heap, name, kind);
	if (mark == NULL)
		return vm_pin_return(heap, height, ENOMEM);
	mark_value = vm_value_cell(mark);
	record = wb_vector_at(&timeline->event_records, index);
	mark->start = record->start;
	mark->duration = duration;
	mark->processing_start = record->processing_start;
	mark->processing_end = record->processing_end;
	mark->cancelable = record->cancelable;
	mark->interaction = record->interaction;
	mark->detail = record->target;
	vm_heap_barrier_value(heap, &mark->cell, mark->detail);

	/* The wrapper. */
	object = environment_entry_wrap(heap, vm_object_of(prototype), (struct environment_mark *)vm_value_as_cell(mark_value));
	if (object == NULL)
		return vm_pin_return(heap, height, ENOMEM);
	*entry = vm_value_cell(object);

	/* Succeeded: the caller keeps the entry before it allocates again. */
	return vm_pin_return(heap, height, 0);
}

/*
 * Makes a waiting event's entries: the event's for the observers that want it and the buffer, and for the window's first
 * keydown or pointerdown with an interaction a first-input entry of the same values.  Without memory an entry is left out.
 */
static void
environment_event_present(
	struct bind_window *window,
	struct environment_timeline *timeline,
	size_t index,
	double now)
{
	const struct environment_event_record *record;
	struct vm_heap *heap;
	const char *type;
	vm_value entry;
	double duration;
	size_t height;
	int wanted;
	int first;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	height = vm_pin_enter(heap);
	vm_pin_local(heap, &entry);

	/* How long it lasted, in steps of 8 ms, and whether it is the window's first input. */
	record = wb_vector_at(&timeline->event_records, index);
	duration = floor((now - record->start) / ENVIRONMENT_EVENT_GRAIN + 0.5) * ENVIRONMENT_EVENT_GRAIN;
	type = environment_counted_types[record->type];
	first = !timeline->first_input_made &&
	    (strcmp(type, "keydown") == 0 || (strcmp(type, "pointerdown") == 0 && record->interaction != 0U));

	/* The event's entry, told to the observers and kept when it is long. */
	wanted = environment_event_wanted(timeline, duration);
	if (wanted) {
		status = environment_event_entry(window, timeline, index, duration, ENVIRONMENT_ENTRY_EVENT, &entry);
		if (status == 0)
			status = environment_performance_queue_entry(heap, timeline, entry, ENVIRONMENT_ENTRY_EVENT);
		if (status == 0 && duration >= ENVIRONMENT_EVENT_THRESHOLD && timeline->event_buffer.count < ENVIRONMENT_EVENT_BUFFER) {
			status = wb_vector_push(&timeline->event_buffer, &entry);
			if (status == 0)
				vm_heap_barrier_value(heap, &timeline->cell, entry);
		}
	}

	/* The first input's, whatever its duration, in the timeline and told to the observers. */
	if (first) {
		timeline->first_input_made = 1;
		status = environment_event_entry(window, timeline, index, duration, ENVIRONMENT_ENTRY_FIRST_INPUT, &entry);
		if (status == 0)
			status = environment_timeline_insert(heap, timeline, entry);
		if (status == 0)
			(void)environment_performance_queue_entry(heap, timeline, entry, ENVIRONMENT_ENTRY_FIRST_INPUT);
	}
	vm_pin_leave(heap, height);
}

/* EventCounts.size: how many types are counted. */
int
bind_event_counts_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine EventCounts has the size. */
	status = environment_event_counts_of(realm, this_value, &window);
	if (status != 0)
		return status;
	*result = vm_value_int32((int32_t)ENVIRONMENT_COUNTED_TYPES);

	/* Succeeded: every listed type has a count. */
	return 0;
}

/* EventCounts.get(type): the count of a listed type, undefined for any other. */
int
bind_event_counts_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value type;
	int index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &type);

	/* Only a genuine EventCounts has counts, and the type is required. */
	status = environment_event_counts_of(realm, this_value, &window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (count == 0U) {
		status = vm_throw_type_error(realm, "Failed to execute 'get' on 'EventCounts': 1 argument required, but only 0 present.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = bind_value_to_string(realm, args[0], &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The conversion may have run script that removed the window's frame, so its window is taken again. */
	status = environment_event_counts_of(realm, this_value, &window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = VM_VALUE_UNDEFINED;
	index = environment_counted_type_index(vm_text_of(type));
	if (index >= 0)
		*result = vm_value_number((double)environment_event_count(window, (size_t)index));

	/* Succeeded: the count is reported. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* EventCounts.has(type): whether the type is listed. */
int
bind_event_counts_has(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *type;
	int index;
	int status;

	/* Only a genuine EventCounts has types, and the type is required. */
	status = environment_event_counts_of(realm, this_value, &window);
	if (status != 0)
		return status;
	if (count == 0U) {
		status = vm_throw_type_error(realm, "Failed to execute 'has' on 'EventCounts': 1 argument required, but only 0 present.");
		return status;
	}
	status = vm_to_string(realm, args[0], &type);
	if (status != 0)
		return status;

	/* Listed or not. */
	*result = VM_VALUE_FALSE;
	index = environment_counted_type_index(vm_text_of_string(type));
	if (index >= 0)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is reported. */
	return 0;
}

/* EventCounts.entries(), also its iterator: the [type, count] pairs. */
int
bind_event_counts_entries(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An iterator over the pairs as they are now. */
	status = environment_event_counts_snapshot(realm, this_value, ENVIRONMENT_COUNT_ENTRIES, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the iterator. */
	return 0;
}

/* EventCounts.keys(): the types. */
int
bind_event_counts_keys(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An iterator over the types. */
	status = environment_event_counts_snapshot(realm, this_value, ENVIRONMENT_COUNT_KEYS, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the iterator. */
	return 0;
}

/* EventCounts.values(): the counts. */
int
bind_event_counts_values(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An iterator over the counts as they are now. */
	status = environment_event_counts_snapshot(realm, this_value, ENVIRONMENT_COUNT_VALUES, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the iterator. */
	return 0;
}

/* EventCounts.forEach(callback, thisArg): calls callback(count, type, eventCounts) for each type. */
int
bind_event_counts_for_each(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_cell *root;
	vm_value callback;
	vm_value this_argument;
	vm_value arguments[3];
	vm_value ignored;
	size_t index;
	int callable;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &this_argument);
	vm_pin_argument(realm->heap, &this_value);

	/* Only a genuine EventCounts has counts, and the callback must be a function. */
	status = environment_event_counts_of(realm, this_value, &window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	callback = js_argument(args, count, 0);
	callable = vm_value_is_callable(callback);
	if (!callable) {
		status = vm_throw_type_error(realm, "Failed to execute 'forEach' on 'EventCounts': parameter 1 is not of type 'Function'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	this_argument = js_argument(args, count, 1);

	/* The name stays rooted while the callback runs. */
	root = NULL;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each type in the list's order, with its count as it is at its turn. */
	for (index = 0U; index < ENVIRONMENT_COUNTED_TYPES; index++) {
		status = bind_string(realm, environment_counted_types[index], &arguments[1]);
		if (status != 0)
			break;
		root = vm_value_as_cell(arguments[1]);

		/* The callback may have removed the window's frame, so its window is taken at each turn. */
		status = environment_event_counts_of(realm, this_value, &window);
		if (status != 0)
			break;
		arguments[0] = vm_value_number((double)environment_event_count(window, index));
		arguments[2] = this_value;
		status = vm_call(realm, callback, this_argument, arguments, 3U, &ignored);
		if (status != 0)
			break;
	}
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the callback saw every type. */
	*result = VM_VALUE_UNDEFINED;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the window whose counts an EventCounts reads (NULL once it is gone); Illegal invocation for any other receiver. */
static int
environment_event_counts_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct bind_window **window)
{
	struct environment_timeline *timeline;
	int status;

	/* Only a genuine EventCounts holds a timeline. */
	status = environment_timeline_branded(realm, receiver, &environment_event_counts_native, &timeline);
	if (status != 0)
		return status;
	*window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));

	/* Succeeded: the caller has the window of the counts. */
	return 0;
}

/* Gives an iterator over the types, the counts or the pairs of both, taken now. */
static int
environment_event_counts_snapshot(
	struct vm_realm *realm,
	vm_value receiver,
	int part,
	vm_value *result)
{
	struct bind_window *window;
	vm_value list;
	vm_value pair;
	struct vm_cell *roots[2];
	vm_value name;
	vm_value number;
	vm_value value;
	size_t registered;
	size_t index;
	size_t mark;
	int status;

	/* Only a genuine EventCounts has counts. */
	status = environment_event_counts_of(realm, receiver, &window);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &pair);
	vm_pin_local(realm->heap, &value);

	/* The list and the pair being built stay rooted. */
	roots[0] = NULL;
	roots[1] = NULL;
	for (registered = 0U; registered < 2U; registered++) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
	}
	list = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (list == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[0] = vm_value_as_cell(list);

	/* One element for each type, in the list's order. */
	for (index = 0U; index < ENVIRONMENT_COUNTED_TYPES; index++) {
		number = vm_value_number((double)environment_event_count(window, index));
		value = number;
		if (part == ENVIRONMENT_COUNT_KEYS) {
			status = bind_string(realm, environment_counted_types[index], &value);
			if (status != 0)
				goto cleanup;
		} else if (part == ENVIRONMENT_COUNT_ENTRIES) {
			pair = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
			if (pair == VM_VALUE_EMPTY) {
				status = ENOMEM;
				goto cleanup;
			}
			roots[1] = vm_value_as_cell(pair);
			status = bind_string(realm, environment_counted_types[index], &name);
			if (status != 0)
				goto cleanup;
			status = vm_object_define(realm->heap, vm_object_of(pair), vm_value_int32(0), name, VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
			status = vm_object_define(realm->heap, vm_object_of(pair), vm_value_int32(1), number, VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
			value = pair;
		}
		status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* The iterator over the list, which holds it. */
	status = js_iterator_create(realm, JS_ITERATOR_ARRAY, list, JS_ITERATE_VALUES, result);

cleanup:
	/* Releases the roots that were registered. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller has the iterator. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the index of a type among the counted ones, or -1; the first letter rules out most without comparing. */
static int
environment_counted_type_index(
	const struct vm_text *type)
{
	uint16_t first;
	size_t index;
	int equal;

	/* No counted type is empty. */
	if (vm_text_length(type) == 0U)
		return -1;

	/* Compares the ones that start as the type does. */
	first = vm_text_at(type, 0);
	for (index = 0U; index < ENVIRONMENT_COUNTED_TYPES; index++) {
		if (first != (unsigned char)environment_counted_types[index][0])
			continue;
		equal = vm_text_equal_ascii(type, environment_counted_types[index]);
		if (equal)
			return (int)index;
	}

	/* Not counted. */
	return -1;
}

/* Gives the count of a counted type in a window, 0 before anything was counted and for a window that is gone. */
static uint32_t
environment_event_count(
	const struct bind_window *window,
	size_t index)
{
	/* The counts are made only when something was counted. */
	if (window == NULL || window->event_counts == NULL)
		return 0U;
	return window->event_counts[index];
}

/* Gives a moment of performance.timing (index of environment_timing_names) in whole milliseconds since 1970, 0 for one that has not come. */
static double
environment_timing_value(
	const struct environment_timeline *timeline,
	size_t index)
{
	const struct bind_window *window;
	double moment;

	/* A window that is gone has no clock. */
	window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));
	if (window == NULL)
		return 0.0;

	/* navigationStart is the window's time 0. */
	if (index == 0U)
		return floor(window->time_origin);

	/* Any other moment, from the window's time. */
	moment = environment_timing_moment(timeline, index);
	if (moment == 0.0)
		return 0.0;
	return floor(window->time_origin + moment);
}

/*
 * performance.measure(name, startOrOptions, endMark): records the time
 * between two moments (marks, legacy timing names or times) as a measure
 * entry, with a clone of the detail its options give.
 */
static int
environment_performance_measure(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	struct environment_mark *mark;
	struct bind_window *window;
	struct vm_object *object;
	struct vm_object *prototype;
	struct vm_string *name;
	struct vm_cell *roots[8];
	vm_value second;
	vm_value third;
	vm_value detail;
	vm_value copy;
	vm_value end_value;
	vm_value start_value;
	vm_value start_mark;
	vm_value end_mark;
	vm_value entry;
	double duration;
	double start;
	double end;
	size_t index;
	unsigned registered;
	int has_duration;
	int given;
	int is_object;
	int status;

	/* The receiver is checked before any argument is converted. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_timeline_of(realm, receiver, &timeline);
	if (status != 0)
		return status;
	if (count == 0U) {
		status = vm_throw_type_error(realm, "Failed to execute 'measure' on 'Performance': 1 argument required, but only 0 present.");
		return status;
	}
	window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &copy);
	vm_pin_local(realm->heap, &detail);
	vm_pin_local(realm->heap, &end_mark);
	vm_pin_local(realm->heap, &end_value);
	vm_pin_local(realm->heap, &start_mark);
	vm_pin_local(realm->heap, &start_value);

	/* Every value read or converted stays rooted while later ones run script. */
	for (index = 0; index < 8U; index++) {
		roots[index] = NULL;
	}
	registered = 0U;
	for (index = 0; index < 8U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The name. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		goto cleanup;
	roots[0] = &name->cell;

	/* The second argument is the options of a dictionary or the name of the start mark. */
	detail = VM_VALUE_UNDEFINED;
	end_value = VM_VALUE_UNDEFINED;
	start_value = VM_VALUE_UNDEFINED;
	start_mark = VM_VALUE_UNDEFINED;
	end_mark = VM_VALUE_UNDEFINED;
	duration = 0.0;
	has_duration = 0;
	second = js_argument(args, count, 1);
	is_object = vm_value_is_object(second);
	if (is_object) {
		status = environment_measure_options(realm, second, &detail, &has_duration, &duration, &end_value, &start_value);
		if (status != 0)
			goto cleanup;
	} else if (second != VM_VALUE_UNDEFINED && second != VM_VALUE_NULL) {
		status = environment_measure_mark(realm, second, &start_mark);
		if (status != 0)
			goto cleanup;
	}

	/* The end mark's name, when given. */
	third = js_argument(args, count, 2);
	if (third != VM_VALUE_UNDEFINED) {
		status = environment_measure_mark(realm, third, &end_mark);
		if (status != 0)
			goto cleanup;
	}

	/* Options that say anything take no end mark, need a start or an end, and not all of start, duration and end. */
	given = 0;
	if (detail != VM_VALUE_UNDEFINED || has_duration || end_value != VM_VALUE_UNDEFINED || start_value != VM_VALUE_UNDEFINED)
		given = 1;
	if (given && end_mark != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, |end_mark| must not be passed.");
		goto cleanup;
	}
	if (given && start_value == VM_VALUE_UNDEFINED && end_value == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, at least one of its 'start' or 'end' properties must be present.");
		goto cleanup;
	}
	if (start_value != VM_VALUE_UNDEFINED && has_duration && end_value != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, it must not have all of its 'start', 'duration', and 'end' properties defined");
		goto cleanup;
	}

	/* The end: the end mark, the end option, the start and the duration, or now. */
	if (end_mark != VM_VALUE_UNDEFINED) {
		status = environment_measure_time(realm, timeline, name, end_mark, &end);
	} else if (end_value != VM_VALUE_UNDEFINED) {
		status = environment_measure_time(realm, timeline, name, end_value, &end);
	} else if (start_value != VM_VALUE_UNDEFINED && has_duration) {
		status = environment_measure_time(realm, timeline, name, start_value, &end);
		if (status == 0)
			end += duration;
	} else {
		end = bind_window_current_time(window);
	}
	if (status != 0)
		goto cleanup;

	/* The start: the start option, the end less the duration, the start mark, or 0. */
	start = 0.0;
	if (start_value != VM_VALUE_UNDEFINED) {
		status = environment_measure_time(realm, timeline, name, start_value, &start);
	} else if (has_duration && end_value != VM_VALUE_UNDEFINED) {
		status = environment_measure_time(realm, timeline, name, end_value, &start);
		start -= duration;
	} else if (start_mark != VM_VALUE_UNDEFINED) {
		status = environment_measure_time(realm, timeline, name, start_mark, &start);
	}
	if (status != 0)
		goto cleanup;

	/* The entry's detail is a structured clone, null when none is given. */
	copy = VM_VALUE_NULL;
	if (detail != VM_VALUE_UNDEFINED) {
		status = environment_detail_clone(realm, window, detail, &copy);
		if (status != 0)
			goto cleanup;
		roots[6] = NULL;
		if (vm_value_is_cell(copy))
			roots[6] = vm_value_as_cell(copy);
	}

	/* The interface of the entry. */
	status = environment_interface_prototype(window, "PerformanceMeasure", &prototype);
	if (status != 0)
		goto cleanup;

	/* The entry. */
	mark = environment_entry_alloc(realm->heap, name, ENVIRONMENT_ENTRY_MEASURE);
	if (mark == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	mark->detail = copy;
	mark->start = start;
	mark->duration = end - start;
	roots[7] = &mark->cell;
	object = environment_entry_wrap(realm->heap, prototype, mark);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[7] = &object->cell;
	entry = vm_value_cell(object);

	/* The buffer takes it, and the observers of measures are told. */
	status = environment_timeline_insert(realm->heap, timeline, entry);
	if (status != 0)
		goto cleanup;
	status = environment_performance_queue_entry(realm->heap, timeline, entry, ENVIRONMENT_ENTRY_MEASURE);
	if (status != 0)
		goto cleanup;
	*result = entry;

cleanup:
	/* The roots go in reverse order. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed: the conversion, the clone or memory. */
	if (status != 0)
		return status;

	/* Succeeded: the measure is recorded. */
	return 0;
}

/*
 * Reads a PerformanceMeasureOptions in the order WebIDL converts it (detail,
 * duration, end, start) into caller-pinned slots.  end and start are a number
 * or the name of a mark; a member that is not given stays undefined.
 */
static int
environment_measure_options(
	struct vm_realm *realm,
	vm_value options,
	vm_value *detail,
	int *has_duration,
	double *duration,
	vm_value *end,
	vm_value *start)
{
	static const char *const moments[2] = { "end", "start" };
	static const char *const non_finite[2] = {
		"Failed to execute 'measure' on 'Performance': Failed to read the 'end' property from 'PerformanceMeasureOptions': The provided double value is non-finite.",
		"Failed to execute 'measure' on 'Performance': Failed to read the 'start' property from 'PerformanceMeasureOptions': The provided double value is non-finite."
	};
	vm_value value;
	vm_value *member;
	double number;
	size_t index;
	int present;
	int is_number;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &options);
	vm_pin_local(realm->heap, &value);

	/* The detail, cloned later. */
	status = bind_get_option(realm, options, "detail", &present, detail);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The duration, a finite number. */
	status = bind_get_option(realm, options, "duration", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = vm_to_number(realm, value, duration);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (*duration != *duration || *duration > DBL_MAX || *duration < -DBL_MAX) {
			status = vm_throw_type_error(realm, "Failed to execute 'measure' on 'Performance': Failed to read the 'duration' property from 'PerformanceMeasureOptions': The provided double value is non-finite.");
			return vm_pin_return(realm->heap, mark, status);
		}
		*has_duration = 1;
	}

	/* The end and the start: a finite number as it is, anything else the name of a mark. */
	for (index = 0; index < 2U; index++) {
		member = end;
		if (index == 1U)
			member = start;
		status = bind_get_option(realm, options, moments[index], &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!present)
			continue;
		is_number = vm_value_is_number(value);
		if (is_number) {
			number = vm_value_as_number(value);
			if (number != number || number > DBL_MAX || number < -DBL_MAX) {
				status = vm_throw_type_error(realm, non_finite[index]);
				return vm_pin_return(realm->heap, mark, status);
			}
			*member = value;
			continue;
		}
		status = environment_measure_mark(realm, value, member);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the options are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts a value to the name of a mark, written into the caller-pinned slot. */
static int
environment_measure_mark(
	struct vm_realm *realm,
	vm_value value,
	vm_value *mark)
{
	struct vm_string *name;
	int status;

	/* The DOMString. */
	status = vm_to_string(realm, value, &name);
	if (status != 0)
		return status;
	*mark = vm_value_cell(name);

	/* Succeeded: the name stands for the moment. */
	return 0;
}

/*
 * Gives the time a measure's end or start names: a time as it is (never
 * negative), a legacy timing name's moment, or the latest start of the
 * buffered marks of the name.
 */
static int
environment_measure_time(
	struct vm_realm *realm,
	const struct environment_timeline *timeline,
	const struct vm_string *measure,
	vm_value value,
	double *time)
{
	const struct environment_mark *mark;
	const struct vm_object *object;
	const struct vm_text *name;
	const vm_value *entries;
	double number;
	size_t index;
	int is_number;
	int equal;
	int status;

	/* A time. */
	is_number = vm_value_is_number(value);
	if (is_number) {
		number = vm_value_as_number(value);
		if (number < 0.0) {
			status = environment_measure_throw(realm, NULL, "'", vm_value_cell(measure), "' cannot have a negative time stamp.");
			return status;
		}
		*time = number;
		return 0;
	}

	/* A legacy timing name. */
	name = vm_text_of(value);
	for (index = 0; environment_timing_names[index] != NULL; index++) {
		equal = vm_text_equal_ascii(name, environment_timing_names[index]);
		if (equal) {
			status = environment_measure_legacy(realm, timeline, index, time);
			return status;
		}
	}

	/* The mark of the name that starts last (the buffer is in the order of the starts). */
	entries = timeline->entries.items;
	for (index = timeline->entries.count; index > 0U; index--) {
		object = vm_object_of(entries[index - 1U]);
		mark = (const struct environment_mark *)vm_value_as_cell(object->internal);
		if (mark->kind != ENVIRONMENT_ENTRY_MARK)
			continue;
		equal = vm_text_equal(name, vm_text_of_string(mark->name));
		if (equal) {
			*time = mark->start;
			return 0;
		}
	}

	/* Failed: no mark of that name. */
	status = environment_measure_throw(realm, "SyntaxError", "The mark '", value, "' does not exist.");
	return status;
}

/* Gives the time of a legacy timing name (index of environment_timing_names) as performance.timing would tell it. */
static int
environment_measure_legacy(
	struct vm_realm *realm,
	const struct environment_timeline *timeline,
	size_t index,
	double *time)
{
	const struct bind_window *window;
	struct wb_buffer message;
	double moment;
	int status;
	int error;

	/* navigationStart is time 0. */
	if (index == 0U) {
		*time = 0.0;
		return 0;
	}

	/* The moment kept for the name. */
	moment = environment_timing_moment(timeline, index);

	/* A moment that has not come cannot be measured from. */
	if (moment == 0.0) {
		wb_buffer_init(&message);
		error = wb_buffer_printf(&message, "Failed to execute 'measure' on 'Performance': '%s' is empty: either the event hasn't happened yet, or it would provide cross-origin timing information.",
		    environment_timing_names[index]);
		if (error != 0) {
			wb_buffer_release(&message);
			return error;
		}
		status = bind_throw_dom(realm, "InvalidAccessError", wb_buffer_string(&message));
		wb_buffer_release(&message);
		return status;
	}

	/* The whole milliseconds from the origin's, as the legacy record counts. */
	window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal));
	*time = floor(window->time_origin + moment) - floor(window->time_origin);

	/* Succeeded: the moment's time. */
	return 0;
}

/* Gives the window's time of a moment of performance.timing (index of environment_timing_names, not navigationStart's), 0 for one that has not come. */
static double
environment_timing_moment(
	const struct environment_timeline *timeline,
	size_t index)
{
	const struct environment_timing_source *source;
	const struct environment_navigation *navigation;
	double moment;

	/* A step of the document. */
	source = &environment_timing_sources[index];
	navigation = &timeline->navigation;
	moment = 0.0;
	if (source->moment >= 0)
		moment = navigation->moments[source->moment];

	/* A step of its fetch. */
	if (source->time >= 0)
		moment = navigation->times[source->time];

	/* A document no fetch told of was there, and parsed, from its beginning. */
	if (!navigation->given) {
		if (source->time >= 0 && source->time != ENVIRONMENT_TIME_SECURE_CONNECTION_START)
			moment = 0.1;
		if (source->moment == BIND_MOMENT_DOM_LOADING)
			moment = 0.1;
	}

	/* Succeeded: a step that came is never 0. */
	return moment;
}

/* Throws measure's exception (a DOMException of the name, NULL for a TypeError) naming a mark or measure between two texts. */
static int
environment_measure_throw(
	struct vm_realm *realm,
	const char *exception,
	const char *before,
	vm_value name,
	const char *after)
{
	struct wb_buffer message;
	int status;
	int error;

	/* The message. */
	wb_buffer_init(&message);
	error = wb_buffer_append_string(&message, "Failed to execute 'measure' on 'Performance': ");
	if (error == 0)
		error = wb_buffer_append_string(&message, before);
	if (error == 0)
		error = vm_text_to_utf8(vm_text_of(name), &message);
	if (error == 0)
		error = wb_buffer_append_string(&message, after);
	if (error != 0) {
		wb_buffer_release(&message);
		return error;
	}

	/* The exception of its kind. */
	if (exception == NULL)
		status = vm_throw_type_error(realm, wb_buffer_string(&message));
	else
		status = bind_throw_dom(realm, exception, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* The throw's status. */
	return status;
}

/*
 * Copies the detail of a mark or measure with the window's own
 * structuredClone, whatever the page put in its place; a primitive other than
 * a symbol is its own copy.
 */
static int
environment_detail_clone(
	struct vm_realm *realm,
	const struct bind_window *window,
	vm_value detail,
	vm_value *result)
{
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	size_t mark;
	int status;

	/* A primitive is its own clone; a symbol has none. */
	*result = detail;
	is_object = vm_value_is_object(detail);
	if (!is_object) {
		is_cell = vm_value_is_cell(detail);
		if (!is_cell)
			return 0;
		cell = vm_value_as_cell(detail);
		if (cell->type != &vm_symbol_type)
			return 0;
		status = bind_throw_dom(realm, "DataCloneError", "Symbol detail cannot be cloned");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &detail);

	/* An object is cloned by the window's structuredClone. */
	if (window->structured_clone == NULL) {
		status = bind_throw_dom(realm, "DataCloneError", "The detail cannot be cloned");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = vm_call(realm, vm_value_cell(window->structured_clone), VM_VALUE_UNDEFINED, &detail, 1U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the clone. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads PerformanceMeasure's detail. */
int
bind_performance_measure_detail(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_mark *mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine measure has it. */
	status = environment_mark_of(realm, this_value, 1 << ENVIRONMENT_ENTRY_MEASURE, &mark);
	if (status != 0)
		return status;
	*result = mark->detail;

	/* Succeeded: the clone the measure was made with. */
	return 0;
}

/* Reports one part of the location (the function's data is a BIND_LOCATION_*). */
static int
environment_location_part(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	int part;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Which part. */
	callee = js_builtin_callee(realm);
	part = vm_value_as_int32(callee->data);

	/* The part's text from the host. */
	error = bind_location_part(bind_window_of(realm), part, result);
	if (error != 0)
		return error;

	/* Succeeded: the part is reported. */
	return 0;
}

/*
 * Reports location.ancestorOrigins: the DOMStringList of the list the window
 * was given, the same object at each read, or an empty one once the window
 * is detached.
 */
static int
environment_location_ancestors(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *lines;
	size_t length;
	vm_value list;
	int gone;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The list made before is the answer while the window is as it was then. */
	window = bind_window_of(realm);
	gone = window->detached;
	if (window->ancestor_strings != NULL && window->ancestor_strings_gone == gone) {
		*result = vm_value_cell(window->ancestor_strings);
		return 0;
	}

	/* A detached window's documents are around nothing any more. */
	lines = (const char *)window->ancestor_list.data;
	length = window->ancestor_list.length;
	if (gone)
		length = 0;

	/* Makes the list, which the window keeps (no call that may collect comes between). */
	error = bind_surface_string_list(realm, lines, length, &list);
	if (error != 0)
		return error;
	window->ancestor_strings = vm_object_of(list);
	window->ancestor_strings_gone = gone;

	/* Succeeded: the list is reported. */
	*result = list;
	return 0;
}

/* Matches the special hidden state without changing the stored spelling. */
static int
environment_hidden_until_found(
	const struct vm_string *value)
{
	static const char keyword[] = "until-found";
	size_t index;
	uint16_t unit;

	if (value == NULL || value->length != sizeof(keyword) - 1U)
		return 0;
	for (index = 0U; index < sizeof(keyword) - 1U; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (uint16_t)keyword[index])
			return 0;
	}
	return 1;
}

/* Adds open to one closed details element while its caller roots the node. */
static int
environment_open_details(
	struct vm_realm *realm,
	struct dom_element *element)
{
	struct vm_cell *root;
	struct vm_string *name;
	struct vm_string *value;
	int error;

	name = vm_atom_from_ascii(realm->heap, "open");
	if (name == NULL)
		return ENOMEM;
	root = &name->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;
	value = vm_string_fixed_latin1(realm->heap, (const unsigned char *)"", 0U);
	if (value == NULL) {
		error = ENOMEM;
	} else {
		error = dom_element_set_attribute(element, name, value);
		if (error == 0)
			error = bind_details_queue_toggle(bind_window_of(realm), element);
	}
	vm_heap_remove_root(realm->heap, &root);
	return error;
}

/*
 * Finds the element a fragment's bytes name: the first element in tree order with them as its id, or else the first
 * a element with them as its name.
 */
static int
environment_fragment_find(
	struct bind_window *window,
	const char *bytes,
	size_t length,
	struct dom_node **target)
{
	struct dom_node *walk;
	struct dom_node *named;
	struct dom_element *element;
	int match;
	int error;

	*target = NULL;
	named = NULL;
	for (walk = bind_following(&window->document->node, &window->document->node);
	     walk != NULL;
	     walk = bind_following(walk, &window->document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;

		/* An id that is the fragment ends the search; the first a element named by it is kept in case no id is. */
		error = bind_fragment_match(element, bytes, length, &match);
		if (error != 0)
			return error;
		if (match == BIND_FRAGMENT_ID) {
			*target = walk;
			return 0;
		}
		if (match == BIND_FRAGMENT_NAME && named == NULL)
			named = walk;
	}

	/* Succeeded: the a element, or none. */
	*target = named;
	return 0;
}

/* Reveals the target's original ancestors from the target outward. */
static int
environment_reveal_target(
	struct bind_window *window,
	struct dom_node *target)
{
	struct environment_reveal_entry *entries;
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *hidden;
	struct vm_string *name;
	size_t count;
	size_t index;
	size_t rooted;
	int error;
	int canceled;
	int connected;

	/* Freeze the ancestor path before any event handler can reparent a node. */
	count = 0U;
	for (walk = target; walk != NULL && walk != &window->document->node; walk = environment_reveal_parent(walk)) {
		if (walk->type == DOM_ELEMENT)
			count++;
	}
	if (count == 0U)
		return 0;
	entries = calloc(count, sizeof(*entries));
	if (entries == NULL)
		return ENOMEM;
	index = 0U;
	for (walk = target; walk != NULL && walk != &window->document->node; walk = environment_reveal_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		entries[index].node = &walk->cell;
		entries[index].details = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS &&
		    dom_attribute_ascii(element, "open") == NULL;
		hidden = dom_attribute_ascii(element, "hidden");
		entries[index].hidden = environment_hidden_until_found(hidden);
		index++;
	}

	/* The snapshot itself holds each node alive during script callbacks. */
	error = 0;
	rooted = 0U;
	for (index = 0U; index < count; index++) {
		error = vm_heap_add_root(window->realm->heap, &entries[index].node);
		if (error != 0)
			break;
		rooted++;
	}
	for (index = 0U; error == 0 && index < count; index++) {
		if (!entries[index].details && !entries[index].hidden)
			continue;
		walk = (struct dom_node *)entries[index].node;
		connected = dom_is_connected(walk);
		if (!connected || walk->document != window->document)
			break;
		element = (struct dom_element *)walk;
		if (entries[index].details && dom_attribute_ascii(element, "open") == NULL) {
			error = environment_open_details(window->realm, element);
			if (error != 0)
				break;
		}
		if (!entries[index].hidden)
			continue;
		if (!environment_hidden_until_found(dom_attribute_ascii(element, "hidden")))
			continue;
		canceled = 0;
		error = bind_fire_event(window, walk, "beforematch", BIND_EVENT_BUBBLES, &canceled);
		if (error != 0)
			break;

		/* Only a removal from the document aborts; a handler that revealed the element itself leaves nothing to remove. */
		connected = dom_is_connected(walk);
		if (!connected || walk->document != window->document)
			break;
		if (!environment_hidden_until_found(dom_attribute_ascii(element, "hidden")))
			continue;
		name = vm_atom_from_ascii(window->realm->heap, "hidden");
		if (name == NULL) {
			error = ENOMEM;
			break;
		}
		error = dom_element_remove_attribute(element, name);
		if (error != 0)
			break;
	}
	for (index = rooted; index != 0U; index--)
		vm_heap_remove_root(window->realm->heap, &entries[index - 1U].node);
	free(entries);
	return error;
}

/* Gives the node above a node for revealing: its parent, or past a shadow tree's root its host. */
static struct dom_node *
environment_reveal_parent(
	const struct dom_node *node)
{
	struct dom_shadow_root *shadow;

	/* The parent in its own tree. */
	if (node->parent != NULL)
		return node->parent;

	/* A shadow tree goes on at its host. */
	shadow = dom_shadow_of(node);
	if (shadow == NULL)
		return NULL;

	/* Succeeded: the host. */
	return &shadow->host->node;
}

/*
 * Puts a waiting text directive to the document and, when its first place is
 * to be scrolled to now (found now, or at the first call of the load), makes
 * the element around the place the target, opens what hides it and scrolls
 * it to the middle, and Tab goes on from there.  With loading, a later call
 * of the load scrolls there again.  With still (a document that loads at its
 * top), the element is the target and nothing is opened or scrolled.  *shown
 * says whether the text was shown so.
 */
static int
environment_scroll_to_text(
	struct bind_window *window,
	int stay,
	int loading,
	int still,
	int *shown)
{
	struct bind_highlight_range range;
	struct dom_node *common;
	struct dom_node *holder;
	struct vm_cell *holder_root;
	int parsed;
	int inside;
	int scroll;
	int found;
	int moved;
	int error;

	/* The directive is put to the document; a parse or a load that goes on looks again later. */
	*shown = 0;
	parsed = strcmp(window->ready_state, "loading") != 0;
	error = bind_text_target_apply(window, parsed && !loading, &scroll);
	if (error != 0)
		return error;
	if (!scroll && window->text_target != NULL)
		scroll = window->text_target->seek;
	if (!scroll)
		return 0;
	found = bind_text_target_range(window, 0U, &range);
	if (!found)
		return 0;

	/* The first element that holds both ends becomes the document's target. */
	inside = 0;
	for (common = range.start; common != NULL; common = environment_reveal_parent(common)) {
		inside = dom_shadow_including_ancestor(common, range.end);
		if (inside && common->type == DOM_ELEMENT)
			break;
	}
	if (common == NULL)
		return 0;
	moved = !stay || window->document->target != common;
	if (window->document->target != common) {
		window->document->target = common;
		dom_note_change(&window->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
	}

	/* A document that loads at its top stays there; a later call of the load leaves the target as it is. */
	if (still) {
		window->text_target->seek = loading;
		*shown = 1;
		return 0;
	}

	/* What hides the text is opened, but not while the parser still adds to it; the listeners may change the document. */
	if (parsed) {
		error = environment_reveal_target(window, range.start);
		if (error != 0)
			return error;
		found = bind_text_target_range(window, 0U, &range);
		if (!found)
			return 0;
	}
	bind_scroll_range_into_view(window, range.start, range.start_offset, range.end, range.end_offset, stay);
	window->text_target->seek = loading;
	*shown = 1;

	/* Tab goes on from the element around the start of the text. */
	for (holder = range.start; holder != NULL && holder->type != DOM_ELEMENT; holder = dom_flat_parent(holder))
		continue;
	if (holder == NULL || !moved || window->host.focus == NULL)
		return 0;
	holder_root = &holder->cell;
	error = vm_heap_add_root(window->realm->heap, &holder_root);
	if (error != 0)
		return error;
	error = window->host.focus(window->host.context, (struct dom_element *)holder, BIND_FOCUS_START | BIND_FOCUS_KEEP_SCROLL);
	vm_heap_remove_root(window->realm->heap, &holder_root);
	if (error != 0)
		return error;

	/* Succeeded: the text is shown. */
	return 0;
}

/* Reports location.toString(): the whole URL. */
static int
environment_location_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The href. */
	error = bind_location_part(bind_window_of(realm), BIND_LOCATION_HREF, result);
	if (error != 0)
		return error;

	/* Succeeded: the URL is reported. */
	return 0;
}

/* Makes new Image(width, height): an img element with the sizes given as its attributes. */
static int
environment_image_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_object *object;
	struct vm_object *prototype;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element, in the HTML namespace of the window's document. */
	window = bind_window_of(realm);
	name = vm_atom_from_ascii(realm->heap, "img");
	if (name == NULL)
		return ENOMEM;
	element = dom_element_create(window->document, DOM_NS_HTML, name, NULL);
	if (element == NULL)
		return ENOMEM;

	/* The width, when given. */
	if (count > 0) {
		status = bind_to_string(realm, args[0], &value);
		if (status != 0)
			return status;
		name = vm_atom_from_ascii(realm->heap, "width");
		if (name == NULL)
			return ENOMEM;
		status = dom_element_set_attribute(element, name, value);
		if (status != 0)
			return status;
	}

	/* The height, when given. */
	if (count > 1) {
		status = bind_to_string(realm, args[1], &value);
		if (status != 0)
			return status;
		name = vm_atom_from_ascii(realm->heap, "height");
		if (name == NULL)
			return ENOMEM;
		status = dom_element_set_attribute(element, name, value);
		if (status != 0)
			return status;
	}

	/* Its object, with new.target's prototype when subclassed. */
	status = bind_wrap(window, &element->node, result);
	if (status != 0)
		return status;
	object = vm_object_of(*result);
	status = vm_construct_prototype(realm, realm->new_target, vm_object_prototype(object), &prototype);
	if (status != 0)
		return status;
	object = vm_object_of(*result);
	vm_object_put_prototype(realm->heap, object, prototype);
	*result = vm_value_cell(&object->cell);

	/* Succeeded: the image element is made. */
	return 0;
}

/*
 * Makes new Option(text, value, defaultSelected, selected): an option element
 * holding the text, with the value attribute when a value is given, the
 * selected attribute when defaultSelected is true, and its selectedness set
 * from selected alone (HTML's Option constructor).
 */
static int
environment_option_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *text_node;
	struct vm_string *text;
	struct vm_string *value;
	struct vm_string *name;
	struct vm_object *object;
	struct vm_object *prototype;
	struct vm_cell *roots[3];
	struct wb_units units;
	vm_value argument;
	int default_selected;
	int selected;
	int registered;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The converted strings and the element survive each later allocation. */
	memset(roots, 0, sizeof(roots));
	for (registered = 0; registered < 3; registered++) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
	}

	/* The arguments, converted in order: an absent or undefined text is empty, an undefined value is not given. */
	text = NULL;
	value = NULL;
	argument = js_argument(args, count, 0);
	if (argument != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, argument, &text);
		if (status != 0)
			goto cleanup;
		roots[0] = &text->cell;
	}
	argument = js_argument(args, count, 1);
	if (argument != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, argument, &value);
		if (status != 0)
			goto cleanup;
		roots[1] = &value->cell;
	}
	default_selected = vm_to_boolean(js_argument(args, count, 2));
	selected = vm_to_boolean(js_argument(args, count, 3));

	/* The element, in the HTML namespace of the window's document. */
	window = bind_window_of(realm);
	status = ENOMEM;
	name = vm_atom_from_ascii(realm->heap, "option");
	if (name == NULL)
		goto cleanup;
	element = dom_element_create(window->document, DOM_NS_HTML, name, NULL);
	if (element == NULL)
		goto cleanup;
	roots[2] = &element->node.cell;

	/* One text node holds a text that is not empty. */
	if (text != NULL) {
		wb_units_init(&units);
		status = vm_string_append_units(text, &units);
		text_node = NULL;
		if (status == 0 && units.length != 0) {
			text_node = dom_text_create(window->document, units.data, units.length);
			if (text_node == NULL)
				status = ENOMEM;
		}
		wb_units_release(&units);
		if (status != 0)
			goto cleanup;
		if (text_node != NULL)
			dom_append_child(&element->node, text_node);
	}

	/* The value attribute, when a value is given. */
	if (value != NULL) {
		status = ENOMEM;
		name = vm_atom_from_ascii(realm->heap, "value");
		if (name == NULL)
			goto cleanup;
		status = dom_element_set_attribute(element, name, value);
		if (status != 0)
			goto cleanup;
	}

	/* The selected attribute, an empty one, when defaultSelected is true. */
	if (default_selected) {
		status = ENOMEM;
		name = vm_atom_from_ascii(realm->heap, "selected");
		if (name == NULL)
			goto cleanup;
		value = vm_atom_from_ascii(realm->heap, "");
		if (value == NULL)
			goto cleanup;
		status = dom_element_set_attribute(element, name, value);
		if (status != 0)
			goto cleanup;
	}

	/* The selectedness follows selected alone, even over defaultSelected, without making it dirty. */
	dom_option_set_selected(element, selected, 0);

	/* Its object, with new.target's prototype when subclassed. */
	status = bind_wrap(window, &element->node, result);
	if (status == 0) {
		object = vm_object_of(*result);
		status = vm_construct_prototype(realm, realm->new_target, vm_object_prototype(object), &prototype);
		if (status == 0) {
			object = vm_object_of(*result);
			vm_object_put_prototype(realm->heap, object, prototype);
			*result = vm_value_cell(&object->cell);
		}
	}

cleanup:
	/* No temporary root outlives the construction. */
	while (registered > 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	return status;
}

/* Decodes a Base64 string into a string whose code units are bytes (atob). */
static int
environment_atob(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *input;
	struct vm_string *decoded;
	struct wb_buffer clean;
	struct wb_buffer bytes;
	uint32_t bits;
	uint16_t unit;
	size_t index;
	int value;
	int held;
	int space;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Converts the argument and removes the ASCII whitespace Base64 permits. */
	status = bind_to_string(realm, js_argument(args, count, 0), &input);
	if (status != 0)
		return status;
	wb_buffer_init(&clean);
	wb_buffer_init(&bytes);
	for (index = 0; index < input->length && status == 0; index++) {
		unit = vm_string_at(input, index);
		space = unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU || unit == 0x20U;
		if (!space && unit <= 0x7fU)
			status = wb_buffer_append_byte(&clean, (unsigned char)unit);
		if (!space && unit > 0x7fU)
			status = EINVAL;
	}

	/* One or two padding characters at a quartet's end are optional. */
	if (status == 0 && clean.length % 4U == 0U && clean.length != 0 && clean.data[clean.length - 1U] == '=') {
		clean.length--;
		if (clean.length != 0 && clean.data[clean.length - 1U] == '=')
			clean.length--;
	}

	/* A lone character after whole groups cannot make a byte. */
	if (status == 0 && clean.length % 4U == 1U)
		status = EINVAL;

	/* Six bits per character make each output byte. */
	bits = 0;
	held = 0;
	for (index = 0; index < clean.length && status == 0; index++) {
		value = environment_base64_value(clean.data[index]);
		if (value < 0) {
			status = EINVAL;
			continue;
		}

		/* The six bits join those held from the preceding character. */
		bits = (bits << 6) | (uint32_t)value;
		held += 6;
		if (held >= 8) {
			held -= 8;
			status = wb_buffer_append_byte(&bytes, (unsigned char)(bits >> held));
		}
	}

	/* Invalid input throws the DOM exception browsers use. */
	if (status == EINVAL) {
		wb_buffer_release(&clean);
		wb_buffer_release(&bytes);
		return bind_throw_dom(realm, "InvalidCharacterError", "The string is not correctly encoded.");
	}

	/* Other failures are allocation failures. */
	if (status != 0) {
		wb_buffer_release(&clean);
		wb_buffer_release(&bytes);
		return status;
	}

	/* A binary string preserves every decoded byte. */
	decoded = vm_string_from_latin1(realm->heap, bytes.data, bytes.length);
	wb_buffer_release(&clean);
	wb_buffer_release(&bytes);
	if (decoded == NULL)
		return ENOMEM;
	*result = vm_value_cell(decoded);
	return 0;
}

/* Encodes a binary string as Base64 (btoa). */
static int
environment_btoa(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	struct vm_string *input;
	struct vm_string *encoded;
	struct wb_buffer text;
	uint32_t group;
	uint16_t units[3];
	uint16_t unit;
	unsigned char third;
	unsigned char fourth;
	size_t length;
	size_t index;
	size_t left;
	size_t take;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Every input code unit must fit one byte. */
	status = bind_to_string(realm, js_argument(args, count, 0), &input);
	if (status != 0)
		return status;
	for (index = 0; index < input->length; index++) {
		unit = vm_string_at(input, index);
		if (unit > 0xffU)
			return bind_throw_dom(realm, "InvalidCharacterError", "The string contains a character outside of the Latin1 range.");
	}

	/* A result longer than a string may be is refused before it is made: four characters for each three, or the rest of them. */
	length = ((size_t)input->length + 2U) / 3U * 4U;
	status = vm_string_room(realm, length, 0);
	if (status != 0)
		return status;

	/* Encodes three bytes into four alphabet characters. */
	wb_buffer_init(&text);
	status = 0;
	for (index = 0; index < input->length && status == 0; index += take) {
		left = input->length - index;
		take = 3U;
		if (left < take)
			take = left;
		units[0] = vm_string_at(input, index);
		units[1] = 0;
		units[2] = 0;
		if (take > 1U)
			units[1] = vm_string_at(input, index + 1U);
		if (take > 2U)
			units[2] = vm_string_at(input, index + 2U);
		group = ((uint32_t)units[0] << 16) | ((uint32_t)units[1] << 8) | units[2];
		third = '=';
		fourth = '=';
		if (take > 1U)
			third = (unsigned char)alphabet[(group >> 6) & 63U];
		if (take > 2U)
			fourth = (unsigned char)alphabet[group & 63U];
		status = wb_buffer_append_byte(&text, (unsigned char)alphabet[(group >> 18) & 63U]);
		if (status == 0)
			status = wb_buffer_append_byte(&text, (unsigned char)alphabet[(group >> 12) & 63U]);
		if (status == 0)
			status = wb_buffer_append_byte(&text, third);
		if (status == 0)
			status = wb_buffer_append_byte(&text, fourth);
	}

	/* An allocation failure stops the encoding. */
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The encoding is ASCII. */
	encoded = vm_string_from_latin1(realm->heap, text.data, text.length);
	wb_buffer_release(&text);
	if (encoded == NULL)
		return ENOMEM;
	*result = vm_value_cell(encoded);
	return 0;
}

/* Drops unfinished script requests' roots after their host requests were cancelled. */
void
bind_environment_release(
	struct bind_window *window)
{
#if VM_HEAP_NEW
	struct environment_layout_observer *observer;
	struct vm_cell **pending;
	size_t index;
#endif

	/* A window that watched the cookies stops watching. */
	bind_cookie_watch_end(window);

	/* Each remaining host request has already been cancelled by the page. */
	bind_requests_release(window);
	bind_sockets_release(window);

	/* The program is told the window's WebAuthn requests are over. */
	bind_webauthn_end(window, 1);

	/* The answers to its writes of the clipboard are nobody's. */
	bind_clipboard_end(window);

	/* The window's list of observers waiting for a checkpoint is C storage; the observers are not read. */
	bind_mutation_release(window);

#if VM_HEAP_NEW
	/* Detaches listed layout observers from this window before it is freed, so later finalizers never touch it. */
	pending = window->layout_pending.items;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (struct environment_layout_observer *)pending[index];
		observer->listed = 0;
		observer->window = NULL;
	}
#endif
	wb_vector_release(&window->layout_pending);
	wb_vector_release(&window->layout_serving);
	wb_vector_release(&window->scroll_pending);
	wb_vector_release(&window->frame_callbacks);
	free(window->event_counts);
}

/*
 * Records one complete child-list mutation with independent lists for each observer.
 * Input arrays are borrowed for this call; native roots retain all detached participants.
 */
int
bind_environment_children_mutation(
	struct bind_window *window,
	struct dom_node *parent,
	struct dom_node *const *added,
	size_t added_count,
	struct dom_node *const *removed,
	size_t removed_count,
	struct dom_node *previous,
	struct dom_node *next)
{
	struct bind_window *forms;
	int status;

	/* The observers registered on the parent and on the ancestors that watch its subtree get their records. */
	status = bind_mutation_children(window, parent, added, added_count, removed, removed_count, previous, next);
	if (status != 0)
		return status;

	/* Form-associated custom elements hear of the change after the elements' own records, a removal before an insertion. */
	forms = bind_document_window(parent->document);
	status = bind_mutation_forms_children(forms, parent, removed, removed_count);
	if (status != 0)
		return status;
	status = bind_mutation_forms_children(forms, parent, added, added_count);
	if (status != 0)
		return status;

	/* Succeeded: every interested observer owns its record. */
	return 0;
}

/* Marks what a layout observer keeps (its callback, its object, the entries that wait) and hands its targets, held weakly, to the heap. */
static void
environment_layout_observer_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_layout_observer *observer;

	/* The callback is run later, so the observer keeps it, and the object it is called on. */
	observer = (struct environment_layout_observer *)cell;
	vm_visit_value(visitor, &observer->callback);
	vm_visit_value(visitor, &observer->root);
	VM_HEAP_VISIT_FIELD(visitor->heap, observer->wrapper);
	if (observer->incumbent != NULL && observer->incumbent->managed)
		vm_visit_fixed(visitor, &observer->incumbent->cell);

	/* The entries wait for the task that delivers them, and keep their targets. */
	vm_visit_values(visitor, observer->records.items, observer->records.count);

#if !VM_HEAP_NEW
	/* The watched targets are settled after the strong marks. */
	vm_heap_add_weak(visitor->heap, cell, &environment_layout_weak_part);
#endif

	/* Succeeded: what the observer keeps is reachable. */
	return;
}

#if VM_HEAP_NEW
/* Tells every watched element that this observer no longer watches it. */
static void
environment_layout_unwatch_all(
	struct environment_layout_observer *observer)
{
	struct dom_node *const *targets;
	size_t index;

	/* Every target in the list is an element that registered this observer. */
	targets = observer->targets.items;
	for (index = 0; index < observer->targets.count; index++)
		dom_element_unwatch_layout((struct dom_element *)targets[index], &observer->cell);

	/* Succeeded: no element still lists this observer. */
	return;
}

/* Drops a watched element that the collector is finalizing from an observer's target list. */
static void
environment_layout_target_lost(
	struct vm_cell *cell,
	struct dom_element *element)
{
	struct environment_layout_observer *observer;
	size_t position;

	/* An observer that was already finalized or disconnected has no targets left. */
	observer = (struct environment_layout_observer *)cell;
	if (observer->targets.count == 0U)
		return;

	/* Removes the dying element without calling dom_element_unwatch_layout on it. */
	position = environment_layout_find(observer, &element->node);
	if (position < observer->targets.count)
		environment_layout_remove_at(observer->window, observer, position);

	/* Succeeded: the dead target is no longer recorded by the observer. */
	return;
}

/* Detaches a dead layout observer from its targets and window before freeing its C storage. */
static void
environment_layout_observer_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct environment_layout_observer *observer;
	struct bind_window *window;
	struct wb_vector *pending;
	struct vm_cell **items;
	size_t index;

	UNUSED_PARAMETER(heap);

	/* Unwatches every target still recorded; safe if a target already finalized and cleared its list. */
	observer = (struct environment_layout_observer *)(void *)native;
	environment_layout_unwatch_all(observer);

	/* Removes this observer from its window's pending list and adjusts the window's active target count. */
	window = observer->window;
	if (observer->listed && window != NULL) {
		pending = &window->layout_pending;
		items = pending->items;
		for (index = 0; index < pending->count; index++) {
			if (items[index] != &observer->cell)
				continue;
			items[index] = items[pending->count - 1U];
			wb_vector_pop(pending);
			break;
		}

		/* Subtracts any targets that had not already left before finalization. */
		if (observer->type == 1) {
			if (window->intersection_count >= observer->targets.count)
				window->intersection_count -= observer->targets.count;
			else
				window->intersection_count = 0U;
		} else {
			if (window->resize_count >= observer->targets.count)
				window->resize_count -= observer->targets.count;
			else
				window->resize_count = 0U;
		}

		/* Clears the window link now that the observer is unlisted. */
		observer->listed = 0;
		observer->window = NULL;
	}

	/* Releases all C vectors; zeroing targets.count stops any later element finalizer from touching them. */
	wb_vector_release(&observer->targets);
	wb_vector_release(&observer->records);
	wb_vector_release(&observer->previous);
	wb_vector_release(&observer->observations);
	wb_vector_release(&observer->thresholds);

	/* Succeeded: the observer is detached and its storage is released. */
	return;
}
#else
/* Frees the C storage of a layout observer. */
static void
environment_layout_observer_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_layout_observer *observer;

	UNUSED_PARAMETER(heap);

	/* No other cell is read. */
	observer = (struct environment_layout_observer *)cell;
	wb_vector_release(&observer->targets);
	wb_vector_release(&observer->records);
	wb_vector_release(&observer->previous);
	wb_vector_release(&observer->observations);
	wb_vector_release(&observer->thresholds);

	/* Succeeded: the observer's storage is released. */
	return;
}

/* Keeps a layout observer while one of its targets lives. */
static void
environment_layout_weak_visit(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_layout_observer *observer;
	vm_value *targets;
	size_t index;

	/* Each target is a key whose value is the observer; the value of an object that was replaced becomes that of the one in use. */
	observer = (struct environment_layout_observer *)cell;
	targets = observer->targets.items;
	for (index = 0; index < observer->targets.count; index++) {
		targets[index] = vm_value_newest(targets[index]);
		vm_heap_mark_ephemeron(heap, vm_value_as_cell(targets[index]), vm_value_cell(observer));
	}

	/* Succeeded: every living target keeps the observer. */
	return;
}

/* Drops the targets the collection is about to free, and takes an observer that goes too off its window's list. */
static void
environment_layout_weak_clear(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_layout_observer *observer;
	struct wb_vector *pending;
	struct vm_cell **items;
	vm_value *targets;
	size_t index;
	int marked;

	/* An observer on no list watches nothing, and has no window. */
	observer = (struct environment_layout_observer *)cell;
	if (!observer->listed)
		return;

	/* The dead targets leave, from the last, so that a removal moves none that is still to be looked at. */
	for (index = observer->targets.count; index > 0; index--) {
		targets = observer->targets.items;
		targets[index - 1U] = vm_value_newest(targets[index - 1U]);
		marked = vm_heap_is_marked(heap, vm_value_as_cell(targets[index - 1U]));
		if (!marked)
			environment_layout_remove(observer->window, observer, index - 1U);
	}

	/* An observer that lives stays on the list, which the next update looks through. */
	marked = vm_heap_is_marked(heap, cell);
	if (marked)
		return;

	/* The list closes over the one that goes (what is served from it is ordered anew). */
	pending = &observer->window->layout_pending;
	items = pending->items;
	for (index = 0; index < pending->count; index++) {
		if (items[index] != cell)
			continue;
		items[index] = items[pending->count - 1U];
		wb_vector_pop(pending);
		break;
	}
	observer->listed = 0;
	observer->window = NULL;

	/* Succeeded: the observer is off the list. */
	return;
}

/* Writes the new places of the targets that the collection moved (an observer is never moved). */
static void
environment_layout_weak_update(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_layout_observer *observer;
	vm_value *targets;
	size_t index;

	/* Each target's slot. */
	observer = (struct environment_layout_observer *)cell;
	targets = observer->targets.items;
	for (index = 0; index < observer->targets.count; index++)
		vm_heap_visit_value(heap, &targets[index]);

	/* Succeeded: the slots name the targets where they are. */
	return;
}
#endif

/* Tells whether the first report of an observer's target at an index is still to come. */
static int
environment_layout_unreported(
	const struct environment_layout_observer *observer,
	size_t index)
{
	const struct environment_intersection_state *states;
	const struct environment_resize_observation *observations;

	/* An IntersectionObserver has reached no threshold index before its first report. */
	if (observer->type == 1) {
		states = observer->previous.items;
		if (states[index].level < 0)
			return 1;
		return 0;
	}

	/* A ResizeObserver has no size before its first report. */
	observations = observer->observations.items;
	if (observations[index].inline_size < 0.0)
		return 1;

	/* The target was reported. */
	return 0;
}

/* Reports the element node of an observer's watched target at an index. */
static struct dom_node *
environment_layout_target_node(
	const struct environment_layout_observer *observer,
	size_t index)
{
#if VM_HEAP_NEW
	struct dom_node *const *targets;

	/* The vector stores fixed node addresses directly. */
	targets = observer->targets.items;
	return targets[index];
#else
	const vm_value *targets;
	struct dom_node *node;

	/* The vector stores each element's wrapper value. */
	targets = observer->targets.items;
	node = bind_node_of(vm_value_newest(targets[index]));
	return node;
#endif
}

/* Reports the current script wrapper of an observer's watched target at an index. */
static vm_value
environment_layout_target_value(
	const struct environment_layout_observer *observer,
	size_t index)
{
#if VM_HEAP_NEW
	struct dom_node *const *targets;
	struct dom_node *node;
	vm_value value;
	int is_cell;

	/* Every observed element already has a wrapper tied to it by observe. */
	targets = observer->targets.items;
	node = targets[index];
	assert(node->native_object != VM_VALUE_EMPTY);
	is_cell = vm_value_is_cell(node->native_object);
	if (!is_cell)
		return VM_VALUE_UNDEFINED;

	/* Follows any replaced wrapper to the current script object. */
	value = vm_value_newest(node->native_object);
	return value;
#else
	const vm_value *targets;

	/* The vector holds each watched element's wrapper directly. */
	targets = observer->targets.items;
	return targets[index];
#endif
}

/* Reports the layout observer a receiver stands for, or throws the error of a receiver that is not one. */
static int
environment_layout_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_layout_observer **observer)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int status;

	/* Only an object that a layout observer's constructor made. */
	if (!vm_value_is_object(receiver)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_layout_observer_native || !vm_value_is_cell(object->internal)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_layout_observer_class.cell) {
#else
	if (cell->type != &environment_layout_observer_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the receiver's observer. */
	*observer = (struct environment_layout_observer *)cell;
	return 0;
}

/* Makes an IntersectionObserver or a ResizeObserver (type 1 or 2) of the interface at index. */
static int
environment_layout_construct(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int type,
	int index,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *wrapper;
	struct vm_cell *roots[3];
	vm_value callback;
	unsigned slot;
	unsigned registered;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &callback);

	/* The one argument is the function that receives the entries. */
	*result = VM_VALUE_UNDEFINED;
	callback = js_argument(args, count, 0);
	if (!vm_value_is_callable(callback)) {
		status = vm_throw_type_error(realm, "The observer callback is not a function.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The callback and the objects made below stay alive across the allocations. */
	memset(roots, 0, sizeof(roots));
	registered = 0;
	status = 0;
	for (slot = 0; slot < 3U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}

	/* The object is an instance of the interface, or of the subclass that was constructed. */
	window = bind_window_of(realm);
	if (status == 0) {
		do {
			roots[0] = vm_value_as_cell(callback);
			status = vm_construct_prototype(realm, realm->new_target, window->prototypes[index], &prototype);
			if (status != 0)
				break;
			roots[1] = &prototype->cell;

			/* The payload that keeps the callback and what waits to be reported. */
#if VM_HEAP_NEW
			observer = (struct environment_layout_observer *)vm_native_new(realm->heap, &environment_layout_observer_class, sizeof(*observer));
#else
			observer = vm_heap_alloc(realm->heap, &environment_layout_observer_type, sizeof(*observer));
#endif
			if (observer == NULL) {
				status = ENOMEM;
				break;
			}
#if VM_HEAP_NEW
			wb_vector_init(&observer->targets, sizeof(struct dom_node *));
#else
			wb_vector_init(&observer->targets, sizeof(vm_value));
#endif
			wb_vector_init(&observer->records, sizeof(vm_value));
			wb_vector_init(&observer->previous, sizeof(struct environment_intersection_state));
			wb_vector_init(&observer->observations, sizeof(struct environment_resize_observation));
			wb_vector_init(&observer->thresholds, sizeof(double));
			observer->root = VM_VALUE_NULL;
			observer->callback = callback;
			observer->incumbent = vm_incumbent_realm(realm->heap);
			observer->type = type;
			observer->sequence = window->layout_sequence;
			window->layout_sequence++;
			roots[2] = &observer->cell;

			/* The object the script holds. */
			wrapper = vm_object_create(realm->heap, prototype);
			if (wrapper == NULL) {
				status = ENOMEM;
				break;
			}
			wrapper->kind = VM_KIND_PLATFORM;
			wrapper->internal = vm_value_cell(observer);
			wrapper->native_operations = &environment_layout_observer_native;
			observer->wrapper = wrapper;
			vm_heap_barrier(realm->heap, &observer->cell, wrapper);
			*result = vm_value_cell(wrapper);
		} while (0);
	}

	/* The temporary roots end whether construction finished or failed. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Report why no observer was made. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the new observer. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a UTF-16 unit is ASCII whitespace (TAB, LF, FF, CR, space). */
static int
environment_margin_space(
	uint16_t unit)
{
	/* The five characters of the standard's whitespace. */
	if (unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU || unit == 0x20U)
		return 1;
	return 0;
}

/*
 * Reads a margin list ("10px", "5% 10px", up to four lengths in px or %): a number and its unit, one to four of them,
 * whitespace between; a plain 0 without a unit is not one.  Returns 0 when it is not valid.
 */
static int
environment_margin_parse(
	const struct vm_string *text,
	struct bind_margins *margins)
{
	double values[4];
	unsigned percents[4];
	char number[64];
	size_t length;
	size_t position;
	size_t start;
	size_t end;
	size_t cursor;
	size_t digits;
	size_t used;
	unsigned tokens;
	uint16_t unit;
	uint16_t next;
	unsigned side;

	/* Each token: a number, then px or %. */
	length = text->length;
	position = 0;
	tokens = 0;
	memset(values, 0, sizeof(values));
	memset(percents, 0, sizeof(percents));
	for (;;) {
		while (position < length && environment_margin_space(vm_string_at(text, position)))
			position++;
		if (position >= length)
			break;
		start = position;
		while (position < length && !environment_margin_space(vm_string_at(text, position)))
			position++;
		end = position;
		if (tokens == 4U)
			return 0;

		/* The number: a sign, digits with a point, an exponent when digits follow it. */
		cursor = start;
		used = 0;
		digits = 0;
		unit = cursor < end ? vm_string_at(text, cursor) : 0;
		if (unit == '+' || unit == '-') {
			number[used++] = (char)unit;
			cursor++;
		}
		while (cursor < end && (unit = vm_string_at(text, cursor)) >= '0' && unit <= '9' && used < sizeof(number) - 1U) {
			number[used++] = (char)unit;
			digits++;
			cursor++;
		}
		if (cursor < end && vm_string_at(text, cursor) == '.' && used < sizeof(number) - 1U) {
			number[used++] = '.';
			cursor++;
			while (cursor < end && (unit = vm_string_at(text, cursor)) >= '0' && unit <= '9' && used < sizeof(number) - 1U) {
				number[used++] = (char)unit;
				digits++;
				cursor++;
			}
		}
		if (digits == 0)
			return 0;
		if (cursor < end && (vm_string_at(text, cursor) == 'e' || vm_string_at(text, cursor) == 'E')) {
			size_t look;

			look = cursor + 1U;
			if (look < end && (vm_string_at(text, look) == '+' || vm_string_at(text, look) == '-'))
				look++;
			if (look < end && vm_string_at(text, look) >= '0' && vm_string_at(text, look) <= '9') {
				while (cursor < look && used < sizeof(number) - 1U)
					number[used++] = (char)vm_string_at(text, cursor++);
				while (cursor < end && (unit = vm_string_at(text, cursor)) >= '0' && unit <= '9' && used < sizeof(number) - 1U) {
					number[used++] = (char)unit;
					cursor++;
				}
			}
		}
		if (cursor < end && used >= sizeof(number) - 1U)
			return 0;
		number[used] = '\0';

		/* The unit: px (any case) or %. */
		if (end - cursor == 1U && vm_string_at(text, cursor) == '%') {
			percents[tokens] = 1U;
		} else if (end - cursor == 2U) {
			unit = vm_string_at(text, cursor);
			next = vm_string_at(text, cursor + 1U);
			if ((unit != 'p' && unit != 'P') || (next != 'x' && next != 'X'))
				return 0;
		} else {
			return 0;
		}
		values[tokens] = number[0] == '-' ? -vm_number_parse(number + 1, used - 1U) : vm_number_parse(number + (number[0] == '+' ? 1 : 0), used - (number[0] == '+' ? 1U : 0U));
		tokens++;
	}

	/* The sides, as margin expands one to four values: all; vertical and horizontal; top, horizontal, bottom; each. */
	memset(margins, 0, sizeof(*margins));
	for (side = 0; side < 4U; side++) {
		cursor = side;
		if (tokens == 0)
			break;
		if (tokens == 1U)
			cursor = 0;
		else if (tokens == 2U)
			cursor = side & 1U;
		else if (tokens == 3U && side == 3U)
			cursor = 1;
		margins->value[side] = values[cursor];
		if (percents[cursor] != 0U)
			margins->percent |= 1U << side;
	}

	/* Succeeded: the margins (zero when none was written). */
	return 1;
}

/* Reads an IntersectionObserver's margin option (rootMargin or scrollMargin) into margins, or throws a SyntaxError. */
static int
environment_margin_option(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	struct bind_margins *margins)
{
	struct vm_string *text;
	char message[160];
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Absent: 0px on every side. */
	memset(margins, 0, sizeof(*margins));
	status = bind_get_option(realm, options, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* The text's lengths. */
	status = vm_to_string(realm, value, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!environment_margin_parse(text, margins)) {
		snprintf(message, sizeof(message),
		    "Failed to construct 'IntersectionObserver': %s must be specified in absolute length units or percent.", name);
		status = bind_throw_dom(realm, "SyntaxError", message);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the margins. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Orders two thresholds. */
static int
environment_threshold_compare(
	const void *left,
	const void *right)
{
	double first;
	double second;

	/* The smaller first. */
	first = *(const double *)left;
	second = *(const double *)right;
	if (first < second)
		return -1;
	if (first > second)
		return 1;
	return 0;
}

/* Reads one threshold value into an observer: a number from 0 to 1. */
static int
environment_threshold_add(
	struct vm_realm *realm,
	struct environment_layout_observer *observer,
	vm_value value)
{
	double number;
	int status;

	/* A finite number from 0 to 1 (-0 is 0). */
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return status;
	if (number != number || number - number != 0.0)
		return vm_throw_type_error(realm, "The threshold is not a finite number.");
	if (number < 0.0 || number > 1.0)
		return vm_throw_range_error(realm, "The threshold is not between 0 and 1.");
	if (number == 0.0)
		number = 0.0;
	status = wb_vector_push(&observer->thresholds, &number);
	if (status != 0)
		return status;

	/* Succeeded: the threshold is kept. */
	return 0;
}

/*
 * Reads the options of an IntersectionObserver (delay, root, rootMargin, scrollMargin, threshold, trackVisibility)
 * into the observer.  Tracking visibility needs a delay of at least 100 milliseconds.
 * The observer is rooted by the caller.
 */
static int
environment_intersection_options(
	struct vm_realm *realm,
	struct environment_layout_observer *observer,
	vm_value options)
{
	struct vm_cell *root;
	struct dom_node *node;
	vm_value value;
	vm_value item;
	uint32_t length;
	uint32_t index;
	double zero;
	int present;
	size_t mark;
	int status;

	/* No options: the defaults. */
	root = NULL;
	length = 0;
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL && !vm_value_is_object(options))
		return vm_throw_type_error(realm, "The options are not an object.");

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);
	vm_pin_argument(realm->heap, &options);
	vm_pin_local(realm->heap, &value);

	/* The delay: a whole number of milliseconds, 0 when absent. */
	status = bind_get_option(realm, options, "delay", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = vm_to_number(realm, value, &zero);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		observer->delay = isfinite(zero) ? trunc(zero) + 0.0 : 0.0;
	}

	/* The root: an Element or a Document; absent or null is the viewport. */
	status = bind_get_option(realm, options, "root", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present && value != VM_VALUE_NULL) {
		node = bind_node_of(value);
		if (node == NULL || (node->type != DOM_ELEMENT && node->type != DOM_DOCUMENT)) {
			status = vm_throw_type_error(realm, "The root is not an Element or a Document.");
			return vm_pin_return(realm->heap, mark, status);
		}
		observer->root = value;
		vm_heap_barrier_value(realm->heap, &observer->cell, value);
	}

	/* The margins. */
	status = environment_margin_option(realm, options, "rootMargin", &observer->root_margin);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = environment_margin_option(realm, options, "scrollMargin", &observer->scroll_margin);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The thresholds: a number, or a sequence of them; the array is kept alive while its elements are read. */
	status = bind_get_option(realm, options, "threshold", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present && vm_value_is_object(value)) {
		root = vm_value_as_cell(value);
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = js_builtin_length(realm, value, &length);
		for (index = 0; status == 0 && index < length; index++) {
			status = vm_get(realm, value, vm_value_int32((int32_t)index), &item);
			if (status == 0)
				status = environment_threshold_add(realm, observer, item);
		}
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	} else if (present) {
		status = environment_threshold_add(realm, observer, value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The thresholds ascend; none is the one 0. */
	if (observer->thresholds.count == 0) {
		zero = 0.0;
		status = wb_vector_push(&observer->thresholds, &zero);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	qsort(observer->thresholds.items, observer->thresholds.count, sizeof(double), environment_threshold_compare);

	/* Whether it looks at what is drawn over its targets, which is not looked at more often than the delay allows. */
	status = bind_get_option(realm, options, "trackVisibility", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		observer->track_visibility = vm_to_boolean(value);
	if (observer->track_visibility && observer->delay < 100.0) {
		status = bind_throw_dom(realm, "NotSupportedError",
		    "Failed to construct 'IntersectionObserver': To enable the 'trackVisibility' option, you must also use a 'delay' option "
		    "with a value of at least 100. Visibility is more expensive to compute than the basic intersection; enabling this option "
		    "may negatively affect your page's performance. Please make sure you *really* need visibility tracking before enabling "
		    "the 'trackVisibility' option.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the options are kept. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the IntersectionObserver a receiver stands for, or throws the error of one that is not. */
static int
environment_intersection_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_layout_observer **observer)
{
	int status;

	/* A layout observer of type 1. */
	status = environment_layout_of(realm, receiver, observer);
	if (status != 0)
		return status;
	if ((*observer)->type != 1)
		return bind_throw_illegal(realm);

	/* Succeeded: the receiver's observer. */
	return 0;
}

/* Reports an observer's root: the element or document, or null for the viewport. */
static int
environment_intersection_root_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver has a root. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	*result = observer->root;

	/* Succeeded: the root. */
	return 0;
}

/* Makes the text of a margin list: four lengths, each in px or %. */
static int
environment_margin_text(
	struct vm_realm *realm,
	const struct bind_margins *margins,
	vm_value *result)
{
	struct wb_buffer text;
	unsigned side;
	int status;

	/* Each side's number and its unit, top first. */
	wb_buffer_init(&text);
	status = 0;
	for (side = 0; status == 0 && side < 4U; side++) {
		if (side != 0)
			status = wb_buffer_append_string(&text, " ");
		if (status == 0)
			status = vm_number_to_text(margins->value[side], 10, &text);
		if (status == 0)
			status = wb_buffer_append_string(&text, (margins->percent & (1U << side)) != 0U ? "%" : "px");
	}
	if (status == 0)
		status = bind_string(realm, wb_buffer_string(&text), result);
	wb_buffer_release(&text);

	/* Succeeded: the text. */
	return status;
}

/* Reports an observer's rootMargin. */
static int
environment_intersection_root_margin_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver has margins. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	status = environment_margin_text(realm, &observer->root_margin, result);
	if (status != 0)
		return status;

	/* Succeeded: the margins' text. */
	return 0;
}

/* Reports an observer's scrollMargin. */
static int
environment_intersection_scroll_margin_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver has margins. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	status = environment_margin_text(realm, &observer->scroll_margin, result);
	if (status != 0)
		return status;

	/* Succeeded: the margins' text. */
	return 0;
}

/* Reports an observer's delay. */
static int
environment_intersection_delay_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver has a delay. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	*result = vm_value_number(observer->delay);

	/* Succeeded: the delay. */
	return 0;
}

/* Reports whether an observer tracks visibility. */
static int
environment_intersection_track_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver tracks visibility. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	*result = vm_value_boolean(observer->track_visibility);

	/* Succeeded: whether it does. */
	return 0;
}

/* Reports an observer's thresholds: a new frozen array each time. */
static int
environment_intersection_thresholds_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	vm_value array;
	struct vm_cell *root;
	const double *thresholds;
	vm_value key;
	size_t index;
	int done;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an IntersectionObserver has thresholds. */
	status = environment_intersection_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The array stays alive while its elements are defined. */
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY)
		return ENOMEM;
	root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	thresholds = observer->thresholds.items;
	for (index = 0; status == 0 && index < observer->thresholds.count; index++)
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), vm_value_number(thresholds[index]), VM_PROPERTY_ENUMERABLE);

	/* Its length cannot change, and nothing is added: it is frozen. */
	if (status == 0) {
		key = vm_key_from_ascii(realm->heap, "length");
		if (key == VM_VALUE_EMPTY)
			status = ENOMEM;
	}
	if (status == 0)
		status = vm_object_define(realm->heap, vm_object_of(array), key, vm_value_int32((int32_t)observer->thresholds.count), 0U);
	if (status == 0)
		status = vm_object_prevent_extensions(vm_object_of(array), &done);
	if (status == 0 && !done)
		status = EINVAL;
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;
	*result = array;

	/* Succeeded: the thresholds. */
	return 0;
}

/* Marks what an entry keeps: its target and its rectangles. */
static void
environment_intersection_entry_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_intersection_entry *entry;

	/* The values are the script's objects. */
	entry = (struct environment_intersection_entry *)cell;
	vm_visit_value(visitor, &entry->target);
	vm_visit_value(visitor, &entry->root_bounds);
	vm_visit_value(visitor, &entry->bounding);
	vm_visit_value(visitor, &entry->intersection);

	/* Succeeded: the entry's graph is reachable. */
	return;
}

/* Reports the entry a receiver stands for, or throws the error of a receiver that is not one. */
static int
environment_entry_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_intersection_entry **entry)
{
	struct vm_object *object;
	struct vm_cell *cell;

	/* Only an object an observer's update made. */
	if (!vm_value_is_object(receiver))
		return bind_throw_illegal(realm);
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_intersection_entry_native || !vm_value_is_cell(object->internal))
		return bind_throw_illegal(realm);
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_intersection_entry_class.cell)
		return bind_throw_illegal(realm);
#else
	if (cell->type != &environment_intersection_entry_type)
		return bind_throw_illegal(realm);
#endif

	/* Succeeded: the receiver's entry. */
	*entry = (struct environment_intersection_entry *)cell;
	return 0;
}

/* Reports the time of an entry. */
static int
environment_entry_time_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has a time. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = vm_value_number(entry->time);

	/* Succeeded: the time. */
	return 0;
}

/* Reports the root's rectangle of an entry. */
static int
environment_entry_root_bounds_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has one. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->root_bounds;

	/* Succeeded: the rectangle. */
	return 0;
}

/* Reports the target's rectangle of an entry. */
static int
environment_entry_bounding_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has one. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->bounding;

	/* Succeeded: the rectangle. */
	return 0;
}

/* Reports the intersection's rectangle of an entry. */
static int
environment_entry_intersection_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has one. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->intersection;

	/* Succeeded: the rectangle. */
	return 0;
}

/* Reports whether an entry's target meets the root (past the first threshold). */
static int
environment_entry_intersecting_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry says. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = vm_value_boolean(entry->intersecting);

	/* Succeeded: whether it does. */
	return 0;
}

/* Reports whether an entry's target was seen (false for an observer that does not track visibility). */
static int
environment_entry_visible_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry says. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = vm_value_boolean(entry->visible);

	/* Succeeded: whether it does. */
	return 0;
}

/* Reports the share of an entry's target that meets the root. */
static int
environment_entry_ratio_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has a ratio. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = vm_value_number(entry->ratio);

	/* Succeeded: the ratio. */
	return 0;
}

/* Reports the target of an entry. */
static int
environment_entry_target_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has a target. */
	status = environment_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->target;

	/* Succeeded: the target. */
	return 0;
}

/*
 * Makes the IntersectionObserverEntry of a target (its rectangles are viewport pixels: x, y, width, height).
 * The entry's object is not kept by anything until the caller stores it.
 */
static int
environment_intersection_entry_make(
	struct bind_window *window,
	vm_value target,
	double ratio,
	int intersecting,
	int visible,
	const double root_rect[4],
	const double target_rect[4],
	const double rect[4],
	vm_value *result)
{
	struct environment_intersection_entry *entry;
	struct vm_object *wrapper;
	struct vm_cell *root;
	vm_value made;
	size_t mark;
	int status;

	/* The state: kept alive while the rectangles and the object are made. */
#if VM_HEAP_NEW
	entry = (struct environment_intersection_entry *)vm_native_new(window->realm->heap, &environment_intersection_entry_class, sizeof(*entry));
#else
	entry = vm_heap_alloc(window->realm->heap, &environment_intersection_entry_type, sizeof(*entry));
#endif
	if (entry == NULL)
		return ENOMEM;
	entry->time = window->now;
	entry->ratio = ratio;
	entry->intersecting = intersecting;
	entry->visible = visible;
	entry->target = target;
	root = &entry->cell;
	status = vm_heap_add_root(window->realm->heap, &root);
	if (status != 0)
		return status;

	/* The three rectangles, each made once (the getters give the same object). */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &made);
	entry->root_bounds = VM_VALUE_NULL;
	if (root_rect != NULL) {
		status = bind_rect_create(window, root_rect[0], root_rect[1], root_rect[2], root_rect[3], &made);
		if (status == 0)
			vm_write(window->realm->heap, entry, &entry->root_bounds, made);
	}
	if (status == 0)
		status = bind_rect_create(window, target_rect[0], target_rect[1], target_rect[2], target_rect[3], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->bounding, made);
	if (status == 0)
		status = bind_rect_create(window, rect[0], rect[1], rect[2], rect[3], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->intersection, made);
	vm_pin_leave(window->realm->heap, mark);

	/* The object of the interface. */
	wrapper = NULL;
	if (status == 0) {
		wrapper = vm_object_create(window->realm->heap, window->prototypes[BIND_INTERSECTION_OBSERVER_ENTRY]);
		if (wrapper == NULL)
			status = ENOMEM;
	}
	vm_heap_remove_root(window->realm->heap, &root);
	if (status != 0)
		return status;
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(entry);
	wrapper->native_operations = &environment_intersection_entry_native;
	*result = vm_value_cell(wrapper);

	/* Succeeded: the entry. */
	return 0;
}

/* Makes an IntersectionObserver. */
static int
environment_intersection_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	struct vm_cell *root;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Type 1 reports intersections. */
	status = environment_layout_construct(realm, args, count, 1, BIND_INTERSECTION_OBSERVER, result);
	if (status != 0)
		return status;

	/* The options, read into the observer (which stays alive meanwhile); a bad one makes no observer. */
	observer = (struct environment_layout_observer *)vm_value_as_cell((vm_object_of(*result))->internal);
	root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = environment_intersection_options(realm, observer, js_argument(args, count, 1));
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0) {
		*result = VM_VALUE_UNDEFINED;
		return status;
	}

	/* Succeeded: the new observer. */
	return 0;
}

/* Makes a ResizeObserver. */
static int
environment_resize_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* Type 2 reports sizes. */
	status = environment_layout_construct(realm, args, count, 2, BIND_RESIZE_OBSERVER, result);
	if (status != 0)
		return status;

	/* Succeeded: the new observer. */
	return 0;
}

/* Finds the position of a node among an observer's targets; the count when it is not one. */
static size_t
environment_layout_find(
	const struct environment_layout_observer *observer,
	const struct dom_node *node)
{
	size_t index;

	/* Compares each watched target's element node with the requested node. */
	for (index = 0; index < observer->targets.count; index++) {
		if (environment_layout_target_node(observer, index) == node)
			break;
	}

	/* Succeeded: where it is, or past the end. */
	return index;
}

/* Gives an observer's target to the observer's window as an element, or throws the error of one that is not. */
static int
environment_layout_element(
	struct vm_realm *realm,
	vm_value target,
	struct dom_node **node)
{
	/* Observers only accept elements. */
	*node = bind_node_of(target);
	if (*node == NULL || (*node)->type != DOM_ELEMENT)
		return vm_throw_type_error(realm, "The observation target is not an Element.");

	/* Succeeded: the element. */
	return 0;
}

/* Puts an observer on the window's list of the observers that wait to report (once). */
static int
environment_layout_list(
	struct bind_window *window,
	struct environment_layout_observer *observer)
{
	struct vm_cell *cell;
	int status;

	/* Listed already. */
	if (observer->listed)
		return 0;

	/* The list keeps an observer with entries reachable; one that only watches is reachable by its targets. */
	cell = &observer->cell;
	status = wb_vector_push(&window->layout_pending, &cell);
	if (status != 0)
		return status;
	observer->listed = 1;
	observer->window = window;

	/* Succeeded: the observer waits on the list. */
	return 0;
}

/* Reads the box a ResizeObserver is asked to watch from the options of observe (content-box when there is none). */
static int
environment_resize_box(
	struct vm_realm *realm,
	vm_value options,
	int *box)
{
	struct vm_string *name;
	vm_value key;
	vm_value value;
	size_t mark;
	int status;

	/* No options, or no box in them, watch the content box. */
	*box = ENVIRONMENT_BOX_CONTENT;
	if (options == VM_VALUE_UNDEFINED || options == VM_VALUE_NULL)
		return 0;
	if (!vm_value_is_object(options))
		return vm_throw_type_error(realm, "The options are not an object.");
	key = vm_key_from_ascii(realm->heap, "box");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	status = vm_get(realm, options, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* One of the three names. */
	status = vm_to_string(realm, value, &name);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;
	if (vm_string_equal_ascii(name, "content-box"))
		*box = ENVIRONMENT_BOX_CONTENT;
	else if (vm_string_equal_ascii(name, "border-box"))
		*box = ENVIRONMENT_BOX_BORDER;
	else if (vm_string_equal_ascii(name, "device-pixel-content-box"))
		*box = ENVIRONMENT_BOX_DEVICE_PIXEL;
	else
		return vm_throw_type_error(realm, "The box is not content-box, border-box or device-pixel-content-box.");

	/* Succeeded: the box. */
	return 0;
}

/* Removes the target at a position from an observer's vectors and adjusts the window's active count. */
static void
environment_layout_remove_at(
	struct bind_window *window,
	struct environment_layout_observer *observer,
	size_t position)
{
	struct environment_resize_observation *observations;
#if VM_HEAP_NEW
	struct dom_node **targets;
#else
	vm_value *targets;
#endif
	struct environment_intersection_state *states;

	/* The target leaves the ones that wait. */
	targets = observer->targets.items;
	memmove(targets + position, targets + position + 1U, (observer->targets.count - position - 1U) * sizeof(*targets));
	observer->targets.count--;

	/* What the observer reported of it goes with it. */
	if (observer->type == 1) {
		states = observer->previous.items;
		memmove(states + position, states + position + 1U, (observer->previous.count - position - 1U) * sizeof(*states));
		observer->previous.count--;
		if (window != NULL && window->intersection_count != 0U)
			window->intersection_count--;
	} else {
		observations = observer->observations.items;
		memmove(observations + position, observations + position + 1U, (observer->observations.count - position - 1U) * sizeof(*observations));
		observer->observations.count--;
		if (window != NULL && window->resize_count != 0U)
			window->resize_count--;
	}

	/* Succeeded: the target is gone. */
	return;
}

/* Takes the target at a position off an observer, with what the observer keeps of it, and off the window's count. */
static void
environment_layout_remove(
	struct bind_window *window,
	struct environment_layout_observer *observer,
	size_t position)
{
#if VM_HEAP_NEW
	struct dom_node *node;

	/* Detaches this observer from the element before dropping it from the observer's list. */
	node = environment_layout_target_node(observer, position);
	dom_element_unwatch_layout((struct dom_element *)node, &observer->cell);
#endif
	environment_layout_remove_at(window, observer, position);

	/* Succeeded: the target is gone. */
	return;
}

/* Starts watching a target: it is reported in the next rendering update, which this asks for. */
static int
environment_layout_observe(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	struct environment_resize_observation observation;
	struct environment_resize_observation *known;
	struct bind_window *window;
	struct dom_node *node;
	vm_value target;
	size_t position;
	int box;
	int status;

	/* Only a layout observer observes. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_layout_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &target);

	/* Only an element is a target, and a ResizeObserver reads the box to watch. */
	target = js_argument(args, count, 0);
	status = environment_layout_element(realm, target, &node);
	if (status != 0)
		return status;
	box = ENVIRONMENT_BOX_CONTENT;
	if (observer->type == 2) {
		status = environment_resize_box(realm, js_argument(args, count, 1), &box);
		if (status != 0)
			return status;
	}

	/* A target the observer has already is kept; a ResizeObserver asked for another box of it watches that one anew. */
	window = observer->listed ? observer->window : bind_window_of(realm);
	if (window->detached)
		return 0;
	position = environment_layout_find(observer, node);
	if (position < observer->targets.count) {
		if (observer->type == 1)
			return 0;
		known = wb_vector_at(&observer->observations, position);
		if (known->box == box)
			return 0;
		environment_layout_remove(window, observer, position);
	}

	/* The target waits on the observer, which waits on the window. */
#if VM_HEAP_NEW
	status = dom_element_watch_layout((struct dom_element *)node, &observer->cell, environment_layout_target_lost);
	if (status != 0)
		return status;
	status = wb_vector_push(&observer->targets, &node);
	if (status != 0) {
		dom_element_unwatch_layout((struct dom_element *)node, &observer->cell);
		return status;
	}
#else
	status = wb_vector_push(&observer->targets, &target);
	if (status != 0)
		return status;
	vm_heap_barrier_value(window->realm->heap, &observer->cell, target);
#endif
	if (observer->type == 1) {
		struct environment_intersection_state first;

		/* An IntersectionObserver remembers what it reported of each target: nothing yet.  A delayed one looks after the delay. */
		first.level = -1;
		first.visible = 0;
		first.looked = window->now;
		status = wb_vector_push(&observer->previous, &first);
		if (status != 0) {
#if VM_HEAP_NEW
			dom_element_unwatch_layout((struct dom_element *)node, &observer->cell);
#endif
			observer->targets.count--;
			return status;
		}
		window->intersection_count++;
	} else {
		/* A ResizeObserver remembers the box and the size it reported: none yet, so the first evaluation reports. */
		observation.inline_size = -1.0;
		observation.block_size = -1.0;
		observation.box = box;
		observation.active = 0;
		status = wb_vector_push(&observer->observations, &observation);
		if (status != 0) {
#if VM_HEAP_NEW
			dom_element_unwatch_layout((struct dom_element *)node, &observer->cell);
#endif
			observer->targets.count--;
			return status;
		}
		window->resize_count++;
	}
	status = environment_layout_list(window, observer);
	if (status != 0) {
		environment_layout_remove(window, observer, observer->targets.count - 1U);
		return status;
	}

	/* The rendering update that is running reaches it itself; otherwise the next one is asked for. */
	if (!window->rendering_active) {
		status = bind_rendering_request(window);
		if (status != 0)
			return status;
	}

	/* Succeeded: the target is reported in a rendering update. */
	return 0;
}

/* Stops watching a target. */
static int
environment_layout_unobserve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	struct bind_window *window;
	struct dom_node *node;
	size_t position;
	int status;

	/* Only a layout observer unobserves, and only an element is a target. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_layout_of(realm, this_value, &observer);
	if (status != 0)
		return status;
	status = environment_layout_element(realm, js_argument(args, count, 0), &node);
	if (status != 0)
		return status;

	/* The target leaves the ones that are watched, and the count of the window that lists the observer. */
	position = environment_layout_find(observer, node);
	window = observer->listed ? observer->window : bind_window_of(realm);
	if (position < observer->targets.count)
		environment_layout_remove(window, observer, position);

	/* Succeeded: the target is not reported. */
	return 0;
}

/* Stops watching every target, and drops the entries that wait for their task. */
static int
environment_layout_disconnect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a layout observer disconnects. */
	*result = VM_VALUE_UNDEFINED;
	status = environment_layout_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Nothing it watched is reported; the window that lists the observer counts its targets. */
	window = observer->listed ? observer->window : bind_window_of(realm);
	if (observer->type == 1) {
		if (window->intersection_count >= observer->targets.count)
			window->intersection_count -= observer->targets.count;
		else
			window->intersection_count = 0;
	} else {
		if (window->resize_count >= observer->targets.count)
			window->resize_count -= observer->targets.count;
		else
			window->resize_count = 0;
	}
#if VM_HEAP_NEW
	environment_layout_unwatch_all(observer);
#endif
	wb_vector_clear(&observer->targets);
	wb_vector_clear(&observer->previous);
	wb_vector_clear(&observer->observations);
	wb_vector_clear(&observer->records);

	/* Succeeded: nothing is watched. */
	return 0;
}

/* Reports the entries not yet delivered, and forgets them. */
static int
environment_layout_take_records(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_layout_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a layout observer has entries. */
	status = environment_layout_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* The entries leave the observer as one array. */
	status = js_builtin_array(realm, observer->records.items, (uint32_t)observer->records.count, result);
	if (status != 0)
		return status;
	wb_vector_clear(&observer->records);

	/* Succeeded: no entries are waiting. */
	return 0;
}

/* Orders the observers of a window by the order they were made in. */
static int
environment_layout_compare(
	const void *left,
	const void *right)
{
	const struct environment_layout_observer *first;
	const struct environment_layout_observer *second;

	/* The older one first. */
	first = *(struct environment_layout_observer *const *)left;
	second = *(struct environment_layout_observer *const *)right;
	if (first->sequence < second->sequence)
		return -1;
	if (first->sequence > second->sequence)
		return 1;
	return 0;
}

/*
 * Lists in the window's serving list, in the order they were made, the observers of a type (1 or 2) that
 * wait with targets (by_records 0) or with entries (by_records 1).
 */
static int
environment_layout_collect(
	struct bind_window *window,
	int type,
	int by_records)
{
	struct environment_layout_observer *observer;
	struct vm_cell **pending;
	size_t waiting;
	size_t index;
	int status;

	/* Each listed observer of the type that has something to report. */
	wb_vector_clear(&window->layout_serving);
	pending = window->layout_pending.items;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (struct environment_layout_observer *)pending[index];
		if (observer->type != type)
			continue;
		waiting = by_records ? observer->records.count : observer->targets.count;
		if (waiting == 0)
			continue;
		status = wb_vector_push(&window->layout_serving, &pending[index]);
		if (status != 0)
			return status;
	}

	/* The older observers are served first (a list that never had one has no storage to sort). */
	if (window->layout_serving.count > 1U)
		qsort(window->layout_serving.items, window->layout_serving.count, sizeof(struct vm_cell *), environment_layout_compare);

	/* Succeeded: the observers to serve. */
	return 0;
}

/* Takes the observers that have nothing left to report off the window's list. */
static void
environment_layout_compact(
	struct bind_window *window)
{
	struct environment_layout_observer *observer;
	struct vm_cell **pending;
	size_t index;
	size_t kept;

	/* An observer with no targets and no entries has nothing to wait for. */
	pending = window->layout_pending.items;
	kept = 0;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (struct environment_layout_observer *)pending[index];
		if (observer->targets.count == 0 && observer->records.count == 0) {
			observer->listed = 0;
			observer->window = NULL;
			continue;
		}
		pending[kept] = pending[index];
		kept++;
	}
	window->layout_pending.count = kept;

	/* Succeeded: the list holds the observers that wait. */
	return;
}

/* Calls an observer's callback with the entries it holds and the observer (its this too), then runs the microtask checkpoint. */
static int
environment_layout_deliver(
	struct vm_cover cover,
	struct bind_window *window,
	struct environment_layout_observer *observer)
{
	struct vm_incumbent_saved saved;
	struct vm_realm *realm;
	struct vm_realm *incumbent;
	struct vm_cell *root;
	vm_value arguments[2];
	vm_value array;
	vm_value callee;
	vm_value kept_incumbent;
	vm_value kept_observer;
	vm_value ignored;
	int kind;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 2U);
	vm_pin_local(window->realm->heap, &array);
	vm_pin_local(window->realm->heap, &callee);
	vm_pin_local(window->realm->heap, &ignored);
	vm_pin_local(window->realm->heap, &kept_incumbent);
	vm_pin_local(window->realm->heap, &kept_observer);

	/* The entries leave the observer as one array. */
	realm = window->realm;
	kind = observer->type;
	vm_keep(&kept_observer, observer);
	status = js_builtin_array(realm, observer->records.items, (uint32_t)observer->records.count, &array);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	wb_vector_clear(&observer->records);
	root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The callback gets the entries and the observer, which is its this; the script that made the observer is the incumbent. */
	arguments[0] = array;
	arguments[1] = vm_value_cell(observer->wrapper);
	callee = observer->callback;
	incumbent = observer->incumbent;
	if (incumbent != NULL && incumbent->managed)
		vm_keep(&kept_incumbent, incumbent);
	if (incumbent != NULL)
		vm_incumbent_enter(realm->heap, incumbent, &saved);
	status = vm_function_call_covered(cover, realm, &callee, &arguments[1], arguments, 2, &ignored);
	if (incumbent != NULL)
		vm_incumbent_leave(realm->heap, &saved);
	vm_heap_remove_root(realm->heap, &root);

	/* What it throws, or an error the engine could not report, is said; running out of memory or a request to end stops. */
	status = bind_callback_status(window, status, kind == 2 ? "a ResizeObserver" : "an IntersectionObserver");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The microtasks the callback queued. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the callback has run. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Counts the ancestors of a node in the flat tree (a shadow root's host is its parent, a slotted node's slot is). */
static size_t
environment_layout_depth(
	const struct dom_node *node)
{
	size_t depth;

	/* One for each parent up to the root. */
	depth = 0;
	for (node = dom_flat_parent(node); node != NULL; node = dom_flat_parent(node))
		depth++;

	/* Succeeded: the depth. */
	return depth;
}

/* Marks what a ResizeObserverEntry keeps: its target, its rectangle and its three size arrays. */
static void
environment_resize_entry_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_resize_entry *entry;

	/* The values are the script's objects. */
	entry = (struct environment_resize_entry *)cell;
	vm_visit_value(visitor, &entry->target);
	vm_visit_value(visitor, &entry->content_rect);
	vm_visit_value(visitor, &entry->border_box_size);
	vm_visit_value(visitor, &entry->content_box_size);
	vm_visit_value(visitor, &entry->device_box_size);

	/* Succeeded: the entry's graph is reachable. */
	return;
}

/* Reports the ResizeObserverEntry a receiver stands for, or throws the error of a receiver that is not one. */
static int
environment_resize_entry_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_resize_entry **entry)
{
	struct vm_object *object;
	struct vm_cell *cell;

	/* Only an object an observer's update made. */
	if (!vm_value_is_object(receiver))
		return bind_throw_illegal(realm);
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_resize_entry_native || !vm_value_is_cell(object->internal))
		return bind_throw_illegal(realm);
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_resize_entry_class.cell)
		return bind_throw_illegal(realm);
#else
	if (cell->type != &environment_resize_entry_type)
		return bind_throw_illegal(realm);
#endif

	/* Succeeded: the receiver's entry. */
	*entry = (struct environment_resize_entry *)cell;
	return 0;
}

/* Reports the target of a ResizeObserverEntry. */
static int
environment_resize_entry_target_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has a target. */
	status = environment_resize_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->target;

	/* Succeeded: the target. */
	return 0;
}

/* Reports the content rectangle of a ResizeObserverEntry. */
static int
environment_resize_entry_rect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has one. */
	status = environment_resize_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->content_rect;

	/* Succeeded: the rectangle. */
	return 0;
}

/* Reports the border box sizes of a ResizeObserverEntry. */
static int
environment_resize_entry_border_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has them. */
	status = environment_resize_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->border_box_size;

	/* Succeeded: the sizes. */
	return 0;
}

/* Reports the content box sizes of a ResizeObserverEntry. */
static int
environment_resize_entry_content_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has them. */
	status = environment_resize_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->content_box_size;

	/* Succeeded: the sizes. */
	return 0;
}

/* Reports the device pixel content box sizes of a ResizeObserverEntry. */
static int
environment_resize_entry_device_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an entry has them. */
	status = environment_resize_entry_of(realm, this_value, &entry);
	if (status != 0)
		return status;
	*result = entry->device_box_size;

	/* Succeeded: the sizes. */
	return 0;
}

/* Reports the ResizeObserverSize a receiver stands for, or throws the error of a receiver that is not one. */
static int
environment_resize_size_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_resize_size **size)
{
	struct vm_object *object;
	struct vm_cell *cell;

	/* Only an object an entry's making made. */
	if (!vm_value_is_object(receiver))
		return bind_throw_illegal(realm);
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_resize_size_native || !vm_value_is_cell(object->internal))
		return bind_throw_illegal(realm);
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_resize_size_class.cell)
		return bind_throw_illegal(realm);
#else
	if (cell->type != &environment_resize_size_type)
		return bind_throw_illegal(realm);
#endif

	/* Succeeded: the receiver's size. */
	*size = (struct environment_resize_size *)cell;
	return 0;
}

/* Reports the inline size of a ResizeObserverSize. */
static int
environment_resize_size_inline_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_size *size;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a size has one. */
	status = environment_resize_size_of(realm, this_value, &size);
	if (status != 0)
		return status;
	*result = vm_value_number(size->inline_size);

	/* Succeeded: the inline size. */
	return 0;
}

/* Reports the block size of a ResizeObserverSize. */
static int
environment_resize_size_block_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_resize_size *size;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a size has one. */
	status = environment_resize_size_of(realm, this_value, &size);
	if (status != 0)
		return status;
	*result = vm_value_number(size->block_size);

	/* Succeeded: the block size. */
	return 0;
}

/*
 * Measures an element for a ResizeObserver: the inline and block size of its content, border and device pixel
 * content boxes, and its content rectangle.  An element with no box (not rendered, not connected, inline) is all 0.
 */
static void
environment_resize_measure(
	struct bind_window *window,
	struct dom_node *node,
	struct environment_resize_sizes *sizes)
{
	struct bind_box box;
	double content_left;
	double content_top;
	double content_width;
	double content_height;
	double left;
	double top;
	double swap;
	size_t index;
	int found;

	/* Nothing is known of an element that has no block box. */
	memset(sizes, 0, sizeof(*sizes));
	memset(&box, 0, sizeof(box));
	found = 0;
	if (window->host.node_box != NULL)
		found = window->host.node_box(window->host.context, node, &box);
	sizes->skipped = box.skipped;
	if (!found || !box.block)
		return;

	/* The content box is what the borders and the padding leave. */
	content_left = box.border_left + box.padding_left;
	content_top = box.border_top + box.padding_top;
	content_width = box.width - content_left - box.border_right - box.padding_right;
	content_height = box.height - content_top - box.border_bottom - box.padding_bottom;
	if (content_width < 0.0)
		content_width = 0.0;
	if (content_height < 0.0)
		content_height = 0.0;
	sizes->rect[0] = box.padding_left;
	sizes->rect[1] = box.padding_top;
	sizes->rect[2] = content_width;
	sizes->rect[3] = content_height;
	sizes->content[0] = content_width;
	sizes->content[1] = content_height;
	sizes->border[0] = box.width;
	sizes->border[1] = box.height;

	/* The device pixel box is the content box with its edges rounded to device pixels, in the document's coordinates. */
	left = (box.x + content_left) * window->device_scale;
	top = (box.y + content_top) * window->device_scale;
	sizes->device[0] = floor(left + content_width * window->device_scale + 0.5) - floor(left + 0.5);
	sizes->device[1] = floor(top + content_height * window->device_scale + 0.5) - floor(top + 0.5);

	/*
	 * A zoomed element reports its rectangle and its content and border boxes in its own pixels, as other browsers
	 * do: they are divided by the zoom it is under.  The device pixel box stays in device pixels.
	 */
	if (box.zoom > 0.0 && box.zoom != 1.0) {
		for (index = 0; index < 4; index++)
			sizes->rect[index] /= box.zoom;
		for (index = 0; index < 2; index++) {
			sizes->content[index] /= box.zoom;
			sizes->border[index] /= box.zoom;
		}
	}

	/* In a vertical writing mode the inline axis is the vertical one. */
	if (box.vertical) {
		swap = sizes->content[0];
		sizes->content[0] = sizes->content[1];
		sizes->content[1] = swap;
		swap = sizes->border[0];
		sizes->border[0] = sizes->border[1];
		sizes->border[1] = swap;
		swap = sizes->device[0];
		sizes->device[0] = sizes->device[1];
		sizes->device[1] = swap;
	}

	/* Succeeded: the sizes. */
	return;
}

/* Gives the inline and block size of the box (ENVIRONMENT_BOX_*) a ResizeObserver watches. */
static void
environment_resize_pair(
	const struct environment_resize_sizes *sizes,
	int box,
	double *inline_size,
	double *block_size)
{
	const double *pair;

	/* The three boxes keep their sizes as pairs. */
	if (box == ENVIRONMENT_BOX_BORDER)
		pair = sizes->border;
	else if (box == ENVIRONMENT_BOX_DEVICE_PIXEL)
		pair = sizes->device;
	else
		pair = sizes->content;
	*inline_size = pair[0];
	*block_size = pair[1];

	/* Succeeded: the pair. */
	return;
}

/* Makes the frozen array of one ResizeObserverSize that an entry's size attributes report. */
static int
environment_resize_size_array(
	struct bind_window *window,
	double inline_size,
	double block_size,
	vm_value *result)
{
	struct environment_resize_size *size;
	vm_value wrapper;
	vm_value array;
	struct vm_cell *roots[2];
	vm_value key;
	unsigned registered;
	unsigned slot;
	int done;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &array);
	array = VM_VALUE_EMPTY;
	vm_pin_local(window->realm->heap, &wrapper);
	wrapper = VM_VALUE_EMPTY;

	/* The size's cell, then its object and the array, are kept alive while the next is made. */
#if VM_HEAP_NEW
	size = (struct environment_resize_size *)vm_native_new(window->realm->heap, &environment_resize_size_class, sizeof(*size));
#else
	size = vm_heap_alloc(window->realm->heap, &environment_resize_size_type, sizeof(*size));
#endif
	if (size == NULL)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	size->inline_size = inline_size;
	size->block_size = block_size;
	roots[0] = &size->cell;
	roots[1] = NULL;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(window->realm->heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}
	if (status == 0) {
		wrapper = vm_value_cell(vm_object_create(window->realm->heap, window->prototypes[BIND_RESIZE_OBSERVER_SIZE]));
		if (wrapper == VM_VALUE_EMPTY) {
			status = ENOMEM;
		} else {
			vm_object_of(wrapper)->kind = VM_KIND_PLATFORM;
			vm_object_of(wrapper)->internal = vm_value_cell(size);
			vm_object_of(wrapper)->native_operations = &environment_resize_size_native;
			roots[0] = vm_value_as_cell(wrapper);

			/* The array has the one size, and cannot change. */
			array = vm_value_cell(vm_array_create(window->realm->heap, window->realm->array_prototype));
			if (array == VM_VALUE_EMPTY) {
				status = ENOMEM;
			} else {
				roots[1] = vm_value_as_cell(array);
				status = vm_object_define(window->realm->heap, vm_object_of(array), vm_value_int32(0), wrapper, VM_PROPERTY_ENUMERABLE);
				if (status == 0) {
					key = vm_key_from_ascii(window->realm->heap, "length");
					if (key == VM_VALUE_EMPTY)
						status = ENOMEM;
				}
				if (status == 0)
					status = vm_object_define(window->realm->heap, vm_object_of(array), key, vm_value_int32(1), 0U);
				if (status == 0)
					status = vm_object_prevent_extensions(vm_object_of(array), &done);
				if (status == 0 && !done)
					status = EINVAL;
				if (status == 0)
					*result = array;
			}
		}
	}
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(window->realm->heap, &roots[registered]);
	}

	/* Succeeded: the array of the size, or the reason there is none. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Makes the ResizeObserverEntry of a target (its rectangle and sizes were measured).  The entry's object is not
 * kept by anything until the caller stores it.
 */
static int
environment_resize_entry_make(
	struct bind_window *window,
	vm_value target,
	const struct environment_resize_sizes *sizes,
	vm_value *result)
{
	struct environment_resize_entry *entry;
	struct vm_object *wrapper;
	struct vm_cell *root;
	vm_value made;
	size_t mark;
	int status;

	/* The state: kept alive while the rectangle, the sizes and the object are made. */
#if VM_HEAP_NEW
	entry = (struct environment_resize_entry *)vm_native_new(window->realm->heap, &environment_resize_entry_class, sizeof(*entry));
#else
	entry = vm_heap_alloc(window->realm->heap, &environment_resize_entry_type, sizeof(*entry));
#endif
	if (entry == NULL)
		return ENOMEM;
	entry->target = target;
	entry->content_rect = VM_VALUE_UNDEFINED;
	entry->border_box_size = VM_VALUE_UNDEFINED;
	entry->content_box_size = VM_VALUE_UNDEFINED;
	entry->device_box_size = VM_VALUE_UNDEFINED;
	root = &entry->cell;
	status = vm_heap_add_root(window->realm->heap, &root);
	if (status != 0)
		return status;

	/* The rectangle and the three arrays, each made once (the attributes give the same object). */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &made);
	status = bind_rect_create(window, sizes->rect[0], sizes->rect[1], sizes->rect[2], sizes->rect[3], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->content_rect, made);
	if (status == 0)
		status = environment_resize_size_array(window, sizes->border[0], sizes->border[1], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->border_box_size, made);
	if (status == 0)
		status = environment_resize_size_array(window, sizes->content[0], sizes->content[1], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->content_box_size, made);
	if (status == 0)
		status = environment_resize_size_array(window, sizes->device[0], sizes->device[1], &made);
	if (status == 0)
		vm_write(window->realm->heap, entry, &entry->device_box_size, made);
	vm_pin_leave(window->realm->heap, mark);

	/* The object of the interface. */
	wrapper = NULL;
	if (status == 0) {
		wrapper = vm_object_create(window->realm->heap, window->prototypes[BIND_RESIZE_OBSERVER_ENTRY]);
		if (wrapper == NULL)
			status = ENOMEM;
	}
	vm_heap_remove_root(window->realm->heap, &root);
	if (status != 0)
		return status;
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(entry);
	wrapper->native_operations = &environment_resize_entry_native;
	*result = vm_value_cell(wrapper);

	/* Succeeded: the entry. */
	return 0;
}

/*
 * Marks, for each ResizeObserver, the targets whose watched box differs from the one last reported and that are
 * deeper than depth (all when not limited); *active: some target is marked; *skipped: one that changed is not
 * deep enough.
 */
static int
environment_resize_gather(
	struct bind_window *window,
	int limited,
	size_t depth,
	int *active,
	int *skipped)
{
	struct environment_layout_observer *observer;
	struct environment_resize_observation *observations;
	struct environment_resize_sizes sizes;
	struct vm_cell **serving;
	struct dom_node *node;
	double inline_size;
	double block_size;
	size_t index;
	size_t target;
	int status;

	/* The observers with targets, in the order they were made. */
	*active = 0;
	*skipped = 0;
	status = environment_layout_collect(window, 2, 0);
	if (status != 0)
		return status;

	/* A target is reported when its watched box has another size than the last report. */
	serving = window->layout_serving.items;
	for (index = 0; index < window->layout_serving.count; index++) {
		observer = (struct environment_layout_observer *)serving[index];
		observations = observer->observations.items;
		for (target = 0; target < observer->targets.count; target++) {
			observations[target].active = 0;
			node = environment_layout_target_node(observer, target);
			environment_resize_measure(window, node, &sizes);

			/* One in skipped content is reported when that content is shown. */
			if (sizes.skipped)
				continue;
			environment_resize_pair(&sizes, observations[target].box, &inline_size, &block_size);
			if (inline_size == observations[target].inline_size && block_size == observations[target].block_size)
				continue;
			if (limited && environment_layout_depth(node) <= depth) {
				*skipped = 1;
				continue;
			}
			observations[target].active = 1;
			*active = 1;
		}
	}

	/* Succeeded: the targets to report are marked. */
	return 0;
}

/*
 * Reports the ResizeObservers' targets: each pass gathers the targets whose size changed and that are deeper than
 * the shallowest one the pass before reported, then each observer's callback gets its own; *skipped: a changed
 * target was left for the next rendering update (and the page is told).
 */
static int
environment_resize_broadcast(
	struct vm_cover cover,
	struct bind_window *window,
	int *skipped)
{
	struct environment_layout_observer *observer;
	struct environment_resize_observation *observations;
	struct environment_resize_sizes sizes;
	struct vm_cell **serving;
	struct dom_node *node;
	vm_value target_value;
	vm_value entry;
	size_t shallowest;
	size_t depth;
	size_t index;
	size_t target;
	size_t level;
	int limited;
	int active;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &entry);

	/* Each pass reports only what is deeper than the shallowest target of the pass before. */
	*skipped = 0;
	limited = 0;
	depth = 0;
	for (;;) {
		status = environment_resize_gather(window, limited, depth, &active, skipped);
		if (status != 0) {
			wb_vector_clear(&window->layout_serving);
			return vm_pin_return(window->realm->heap, mark, status);
		}
		if (!active)
			break;

		/* Each observer gets the entries of its marked targets, measured again as the callbacks go on. */
		shallowest = (size_t)-1;
		for (index = 0; index < window->layout_serving.count; index++) {
			if (window->detached) {
				wb_vector_clear(&window->layout_serving);
				return vm_pin_return(window->realm->heap, mark, 0);
			}
			serving = window->layout_serving.items;
			observer = (struct environment_layout_observer *)serving[index];
			wb_vector_clear(&observer->records);
			for (target = 0; target < observer->targets.count; target++) {
				observations = observer->observations.items;
				if (!observations[target].active)
					continue;
				observations[target].active = 0;
				node = environment_layout_target_node(observer, target);
				environment_resize_measure(window, node, &sizes);
				target_value = environment_layout_target_value(observer, target);
				status = environment_resize_entry_make(window, target_value, &sizes, &entry);
				if (status == 0) {
					status = wb_vector_push(&observer->records, &entry);
					vm_heap_barrier_value(window->realm->heap, &observer->cell, entry);
				}
				if (status != 0) {
					wb_vector_clear(&observer->records);
					wb_vector_clear(&window->layout_serving);
					return vm_pin_return(window->realm->heap, mark, status);
				}
				environment_resize_pair(&sizes, observations[target].box, &observations[target].inline_size, &observations[target].block_size);
				level = environment_layout_depth(node);
				if (level < shallowest)
					shallowest = level;
			}
			if (observer->records.count == 0)
				continue;
			status = environment_layout_deliver(cover, window, observer);
			if (status != 0) {
				wb_vector_clear(&window->layout_serving);
				return vm_pin_return(window->realm->heap, mark, status);
			}
		}
		wb_vector_clear(&window->layout_serving);

		/* The next pass reports only what is deeper than what this one did. */
		if (shallowest != (size_t)-1) {
			depth = shallowest;
			limited = 1;
		}
	}
	wb_vector_clear(&window->layout_serving);

	/* A changed target that was not deep enough waits for the next rendering update, and the page is told. */
	if (*skipped)
		bind_report_message(window, "ResizeObserver loop completed with undelivered notifications.");
	environment_layout_compact(window);

	/* Succeeded: the targets are reported. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Delivers the entries the IntersectionObservers made in the rendering update: a task of its own. */
static int
environment_intersection_notify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct environment_layout_observer *observer;
	struct bind_window *window;
	struct vm_cell **serving;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window whose observers wait; a window that is gone has none. */
	cover = vm_cover_native(realm, environment_intersection_notify);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	window->intersection_task_queued = 0;
	if (window->detached)
		return 0;

	/* Each observer, in the order they were made, takes its entries at its turn. */
	status = environment_layout_collect(window, 1, 1);
	for (index = 0; status == 0 && index < window->layout_serving.count; index++) {
		if (window->detached)
			break;
		serving = window->layout_serving.items;
		observer = (struct environment_layout_observer *)serving[index];
		if (observer->records.count == 0)
			continue;
		status = environment_layout_deliver(cover, window, observer);
	}
	wb_vector_clear(&window->layout_serving);
	if (!window->detached)
		environment_layout_compact(window);

	/* Report why delivery stopped early. */
	if (status != 0)
		return status;

	/* Succeeded: the entries were delivered. */
	return 0;
}

/* Queues the task that delivers the IntersectionObservers' entries (one for all of them) as the next round's. */
static int
environment_intersection_schedule(
	struct bind_window *window)
{
	struct vm_function *notify;
	struct bind_timer task;
	int status;

	/* One task serves every observer. */
	if (window->intersection_task_queued)
		return 0;

	/* The function is made once for the window. */
	if (window->intersection_notify == NULL) {
		status = js_builtin_function(window->realm, "notify", 0, environment_intersection_notify, NULL, &notify);
		if (status != 0)
			return status;
		window->intersection_notify = (struct vm_cell *)notify;
	}

	/* Private identifier zero cannot be canceled by the public positive-id timer API. */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = window->now;
	task.sequence = window->next_sequence;
	task.callback = vm_value_cell(window->intersection_notify);
	task.arguments = VM_VALUE_UNDEFINED;
	status = bind_timer_push(window, &task);
	if (status != 0)
		return status;
	window->next_sequence++;
	window->intersection_task_queued = 1;

	/* Succeeded: the entries are delivered by the next round of the timers. */
	return 0;
}

/* Fires contentvisibilityautostatechange at the element the task was queued for, when its content is not what the last event told. */
static int
environment_visibility_notify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	vm_value target;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The window and the element; one that left the document hears nothing. */
	cover = vm_cover_native(realm, environment_visibility_notify);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	target = js_argument(args, count, 0);
	node = bind_node_of(target);
	if (window == NULL || window->detached || node == NULL || !dom_is_connected(node))
		return 0;

	/* It went back to what the last event told before this task ran. */
	element = (struct dom_element *)node;
	if (element->auto_state == element->auto_told)
		return 0;

	/* Tells the page. */
	element->auto_told = element->auto_state;
	status = bind_fire_visibility_event(cover, window, target, element->auto_state == DOM_AUTO_SKIPPED);
	if (status != 0)
		return status;

	/* Succeeded: the page heard of the element. */
	return 0;
}

/* Queues the task that tells the page whether the content of an element with content-visibility auto is skipped now. */
int
bind_visibility_changed(
	struct bind_window *window,
	struct dom_element *element)
{
	struct vm_function *notify;
	struct bind_timer task;
	vm_value target;
	vm_value arguments;
	size_t mark;
	int status;

	/* Nothing runs in a retired window. */
	if (window->detached)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &target);
	vm_pin_local(window->realm->heap, &arguments);

	/* The function is made once for the window. */
	if (window->visibility_notify == NULL) {
		status = js_builtin_function(window->realm, "notify", 1, environment_visibility_notify, NULL, &notify);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		window->visibility_notify = (struct vm_cell *)notify;
	}

	/* Its argument is the element. */
	status = bind_wrap(window, &element->node, &target);
	if (status == 0)
		status = js_builtin_array(window->realm, &target, 1U, &arguments);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Private identifier zero cannot be canceled by the public positive-id timer API. */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = window->now;
	task.sequence = window->next_sequence;
	task.callback = vm_value_cell(window->visibility_notify);
	task.arguments = arguments;
	status = bind_timer_push(window, &task);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	window->next_sequence++;

	/* Succeeded: the next round of the timers tells the page. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Asks for the rendering update a delayed IntersectionObserver is due in. */
static int
environment_intersection_woken(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window whose observers wait; a window that is gone has none. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;
	window->intersection_wake_queued = 0;
	status = bind_rendering_request(window);
	if (status != 0)
		return status;

	/* Succeeded: the next frame looks again. */
	return 0;
}

/* Sets a task that asks for a rendering update at a time (milliseconds of the window's clock), unless an earlier one waits. */
static int
environment_intersection_wake(
	struct bind_window *window,
	double due)
{
	struct vm_function *woken;
	struct bind_timer task;
	int status;

	if (window->intersection_wake_queued && window->intersection_wake_due <= due)
		return 0;

	/* The function is made once for the window. */
	if (window->intersection_wake == NULL) {
		status = js_builtin_function(window->realm, "wake", 0, environment_intersection_woken, NULL, &woken);
		if (status != 0)
			return status;
		window->intersection_wake = (struct vm_cell *)woken;
	}

	/* Private identifier zero cannot be canceled by the public positive-id timer API. */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = due;
	task.sequence = window->next_sequence;
	task.callback = vm_value_cell(window->intersection_wake);
	task.arguments = VM_VALUE_UNDEFINED;
	status = bind_timer_push(window, &task);
	if (status != 0)
		return status;
	window->next_sequence++;
	window->intersection_wake_queued = 1;
	window->intersection_wake_due = due;

	/* Succeeded: the update is asked for then. */
	return 0;
}

/* Asks for a rendering update when an IntersectionObserver watches something in the window and none runs. */
int
bind_intersection_note(
	struct bind_window *window)
{
	/* Nothing watches, or the update that runs reaches what changed itself. */
	if (window == NULL || window->detached || (window->intersection_count == 0 && window->lazy_pending == 0) || window->rendering_active)
		return 0;
	return bind_rendering_request_prompt(window);
}

/* Asks for a rendering update when an IntersectionObserver or a ResizeObserver watches something in the window and none runs. */
int
bind_layout_observer_note(
	struct bind_window *window)
{
	/* Nothing watches, or the update that runs reaches what changed itself. */
	if (window == NULL || window->detached || window->rendering_active)
		return 0;
	if (window->intersection_count == 0 && window->resize_count == 0 && window->lazy_pending == 0)
		return 0;
	return bind_rendering_request(window);
}

/* Reports the document of a layout observer's root (NULL: the implicit root, or the root has none). */
static struct dom_document *
environment_observer_root_document(
	const struct environment_layout_observer *observer)
{
	struct dom_node *root;

	if (observer->root == VM_VALUE_NULL)
		return NULL;
	root = bind_node_of(observer->root);
	if (root == NULL)
		return NULL;
	return root->type == DOM_DOCUMENT ? (struct dom_document *)root : root->document;
}

/*
 * Asks for a rendering update when an IntersectionObserver of the window that watches something measures against
 * more than the window's own document, and none runs: one with the implicit root (BIND_WATCH_IMPLICIT; the top-level
 * viewport, which its frames' places and scrolls move) or one whose root is in another document (BIND_WATCH_FOREIGN).
 */
int
bind_intersection_frame_note(
	struct bind_window *window,
	unsigned which)
{
	const struct environment_layout_observer *observer;
	struct vm_cell **pending;
	struct dom_document *document;
	size_t index;

	if (window == NULL || window->detached || (window->intersection_count == 0 && window->lazy_pending == 0) || window->rendering_active)
		return 0;

	/* Images that wait to come near the viewport are judged against the top-level viewport too. */
	if (window->lazy_pending != 0 && (which & BIND_WATCH_IMPLICIT) != 0U)
		return bind_rendering_request(window);
	pending = window->layout_pending.items;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (const struct environment_layout_observer *)pending[index];
		if (observer->type != 1 || observer->targets.count == 0)
			continue;
		if (observer->root == VM_VALUE_NULL) {
			if ((which & BIND_WATCH_IMPLICIT) != 0U)
				return bind_rendering_request(window);
			continue;
		}
		document = environment_observer_root_document(observer);
		if ((which & BIND_WATCH_FOREIGN) != 0U && document != NULL && document != window->document)
			return bind_rendering_request(window);
	}
	return 0;
}

/*
 * Reports the generation of what a window's observers measure: its document's, and each other document an
 * IntersectionObserver's root is in (mixed so that two documents' changes do not cancel).
 */
uint32_t
bind_observer_generation(
	struct bind_window *window)
{
	const struct environment_layout_observer *observer;
	struct vm_cell **pending;
	struct dom_document *document;
	uint32_t sum;
	size_t index;

	sum = window->document != NULL ? window->document->generation : 0U;
	pending = window->layout_pending.items;
	for (index = 0; index < window->layout_pending.count; index++) {
		observer = (const struct environment_layout_observer *)pending[index];
		if (observer->type != 1 || observer->targets.count == 0)
			continue;
		document = environment_observer_root_document(observer);
		if (document != NULL && document != window->document)
			sum += document->generation * 2654435761U + 1U;
	}
	return sum;
}

/* Finds the threshold index of a share: the position of the first threshold above it (the count when none is). */
static int
environment_threshold_index(
	const struct environment_layout_observer *observer,
	double ratio)
{
	const double *thresholds;
	size_t index;

	/* The thresholds ascend. */
	thresholds = observer->thresholds.items;
	for (index = 0; index < observer->thresholds.count; index++) {
		if (thresholds[index] > ratio)
			break;
	}

	/* Succeeded: the index. */
	return (int)index;
}

/*
 * Measures one IntersectionObserver's targets that are due and makes an entry for each whose threshold index, or
 * whether it is seen, changed.  A target looked at less than the delay ago waits, and a rendering update is asked
 * for when it is due; budget counts the targets whose visibility may still be looked at in this update.
 */
static int
environment_intersection_measure(
	struct bind_window *window,
	struct environment_layout_observer *observer,
	int *made,
	unsigned *budget)
{
	struct environment_intersection_state *state;
	unsigned char *due;
	double wake;
	int waits;
	int deferred;
	int visible;
	int looks;
	struct bind_intersection *items;
	struct dom_document *document;
	struct dom_node *root_node;
	struct bind_window *top;
	struct bind_margins none;
	int same;
	int root_given;
	int depth;
	vm_value target_value;
	vm_value entry;
	double root_rect[4];
	double area_target;
	double area_meet;
	double ratio;
	size_t count;
	size_t index;
	int level;
	size_t mark;
	int status;

	/* The targets, and the document they are measured in: the window's, or the root's. */
	count = observer->targets.count;
	items = calloc(count, sizeof(*items));
	due = calloc(count != 0 ? count : 1U, sizeof(*due));
	if (items == NULL || due == NULL) {
		free(items);
		free(due);
		return ENOMEM;
	}
	for (index = 0; index < count; index++)
		items[index].target = environment_layout_target_node(observer, index);

	/* The ones due: all without a delay; else those looked at longer ago than it, the earliest of the others kept. */
	wake = 0.0;
	waits = 0;
	deferred = 0;
	looks = 0;
	for (index = 0; index < count; index++) {
		state = wb_vector_at(&observer->previous, index);
		if (observer->delay > 0.0 && window->now - state->looked < observer->delay) {
			if (!waits || state->looked + observer->delay < wake)
				wake = state->looked + observer->delay;
			waits = 1;
			continue;
		}
		if (observer->track_visibility) {
			if (*budget == 0U) {
				deferred = 1;
				continue;
			}
			--*budget;
			items[index].want_visible = 1;
		}
		due[index] = 1U;
		looks = 1;
	}
	document = window->document;
	root_node = NULL;
	if (observer->root != VM_VALUE_NULL) {
		root_node = bind_node_of(observer->root);
		if (root_node != NULL && root_node->type == DOM_DOCUMENT)
			document = (struct dom_document *)root_node;
		else if (root_node != NULL)
			document = root_node->document;
	}

	/* An implicit root in a frame of another origin than the top-level document's: no margins and no rootBounds. */
	same = 1;
	if (root_node == NULL) {
		for (top = window, depth = 0; depth < 64 && bind_window_frame_parent(top) != NULL; depth++)
			top = bind_window_frame_parent(top);
		same = bind_window_reachable(top, window);
	}
	memset(&none, 0, sizeof(none));
	root_given = 1;

	/* The page measures them (a window without it finds none), unless none is due. */
	memset(root_rect, 0, sizeof(root_rect));
	status = 0;
	if (looks && window->host.intersections != NULL && document != NULL)
		status = window->host.intersections(window->host.context, document, root_node, same ? &observer->root_margin : &none,
		    &observer->scroll_margin, root_rect, &root_given, items, count);
	if (status != 0 || window->detached || observer->targets.count != count) {
		free(items);
		free(due);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &entry);

	/* An entry for each target whose share moved past a threshold or whose visibility changed (or the first report). */
	for (index = 0; index < count && status == 0; index++) {
		if (!due[index])
			continue;
		area_target = items[index].target_rect[2] * items[index].target_rect[3];
		area_meet = items[index].rect[2] * items[index].rect[3];
		ratio = 0.0;
		level = 0;
		if (items[index].intersects) {
			ratio = area_target > 0.0 ? area_meet / area_target : 1.0;
			if (ratio > 1.0)
				ratio = 1.0;
			level = environment_threshold_index(observer, ratio);
		}
		visible = observer->track_visibility && items[index].intersects && items[index].visible;
		state = wb_vector_at(&observer->previous, index);
		state->looked = window->now;
		if (state->level == level && state->visible == visible)
			continue;
		target_value = environment_layout_target_value(observer, index);
		status = environment_intersection_entry_make(window, target_value, ratio, level > 0, visible, root_given && same ? root_rect : NULL,
		    items[index].target_rect, items[index].rect, &entry);
		if (status == 0) {
			status = wb_vector_push(&observer->records, &entry);
			vm_heap_barrier_value(window->realm->heap, &observer->cell, entry);
		}

		/* The level is remembered once its entry waits, so a failure leaves the change to be reported again. */
		if (status == 0) {
			state = wb_vector_at(&observer->previous, index);
			state->level = level;
			state->visible = visible;
			*made = 1;
		}
	}
	free(items);
	free(due);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);
	if (status != 0)
		return status;

	/* The targets left for later are looked at in an update of their own: at once, or when the delay is over. */
	if (deferred) {
		status = bind_rendering_request(window);
		if (status != 0)
			return status;
	}
	if (waits) {
		status = environment_intersection_wake(window, wake);
		if (status != 0)
			return status;
	}

	/* Succeeded: the entries wait for their task. */
	return 0;
}

/* Makes the IntersectionObservers' entries of the targets whose share of the root changed, and queues the task that delivers them. */
static int
environment_intersection_update(
	struct bind_window *window)
{
	struct environment_layout_observer *observer;
	struct vm_cell **serving;
	size_t index;
	unsigned budget;
	int made;
	int status;

	/* Each observer's targets are measured, in the order the observers were made in. */
	budget = ENVIRONMENT_VISIBILITY_MOST;
	status = environment_layout_collect(window, 1, 0);
	if (status != 0)
		return status;
	made = 0;
	for (index = 0; index < window->layout_serving.count && status == 0; index++) {
		if (window->detached)
			break;
		serving = window->layout_serving.items;
		observer = (struct environment_layout_observer *)serving[index];
		status = environment_intersection_measure(window, observer, &made, &budget);
	}
	wb_vector_clear(&window->layout_serving);
	if (status != 0)
		return status;
	if (window->detached)
		return 0;

	/* The entries are delivered in a task, which the next round runs. */
	if (made) {
		status = environment_intersection_schedule(window);
		if (status != 0)
			return status;
	}
	environment_layout_compact(window);

	/* Succeeded: the entries wait for their task. */
	return 0;
}

/*
 * The observers' part of a rendering update, after the animation frame callbacks: the ResizeObservers
 * report, then the IntersectionObservers make the entries of the targets that crossed a threshold.  A target
 * that was left (the ResizeObserver depth rule) asks for the next update.
 */
int
bind_environment_rendering(
	struct bind_window *window)
{
	return bind_environment_rendering_covered(VM_COVER_NONE, window);
}

int
bind_environment_rendering_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	int skipped;
	int status;

	/* Nothing waits in a retired window. */
	if (window->detached)
		return 0;

	/* The ResizeObservers, then the IntersectionObservers. */
	status = environment_resize_broadcast(cover, window, &skipped);
	if (status != 0)
		return status;
	if (window->detached)
		return 0;
	status = environment_intersection_update(window);
	if (status != 0)
		return status;
	if (window->detached)
		return 0;

	/* What the observers saw of the document: a later change asks for an evaluation again. */
	if (window->document != NULL)
		window->observer_generation = bind_observer_generation(window);

	/* What a ResizeObserver left is reported in the next update. */
	if (skipped) {
		status = bind_rendering_request(window);
		if (status != 0)
			return status;
	}

	/* Succeeded: the observers have reported. */
	return 0;
}

/* Reports a Base64 alphabet character's six-bit value, or -1. */
static int
environment_base64_value(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return unit - 'A';
	if (unit >= 'a' && unit <= 'z')
		return unit - 'a' + 26;
	if (unit >= '0' && unit <= '9')
		return unit - '0' + 52;
	if (unit == '+')
		return 62;
	if (unit == '/')
		return 63;
	return -1;
}

/* Reports outerWidth or outerHeight (the function's data: 0 for the width, 1 for the height). */
static int
environment_outer_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_function *callee;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's outer size is the viewport's (its frame is not counted). */
	callee = js_builtin_callee(realm);
	window = bind_window_of(realm);
	if (vm_value_as_int32(callee->data) == 1)
		*result = vm_value_int32(window->viewport_height);
	else
		*result = vm_value_int32(window->viewport_width);

	/* Succeeded: the size is reported. */
	return 0;
}

/* Retains a registered observer's callback, real pending records and actual relevant timeline. */
static void
environment_performance_observer_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_performance_observer *observer;

	/* A saved observer owns its callback and relevant global even after a frame retires. */
	observer = (struct environment_performance_observer *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, observer->timeline);
	vm_visit_value(visitor, &observer->callback);
	if (observer->incumbent != NULL && observer->incumbent->managed)
		vm_visit_fixed(visitor, &observer->incumbent->cell);

	/* The callback's receiver is the genuine wrapper, never a reconstructed lookalike. */
	VM_HEAP_VISIT_FIELD(visitor->heap, observer->wrapper);

	/* Pending marks retain their independently managed entry payloads. */
	vm_visit_values(visitor, observer->records.items, observer->records.count);

	/* Succeeded: the observer graph remains owned through real VM references. */
	return;
}

#if VM_HEAP_NEW
/* Releases only native vector storage when an observer's managed state becomes unreachable. */
static void
environment_performance_observer_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct environment_performance_observer *observer;

	UNUSED_PARAMETER(heap);

	/* Finalization never dereferences another possibly finalized owner object. */
	observer = (struct environment_performance_observer *)(void *)native;
	wb_vector_release(&observer->records);

	/* Succeeded: no native pending-record allocation survives the dead observer. */
	return;
}
#else
/* Releases only native vector storage when an observer's managed state becomes unreachable. */
static void
environment_performance_observer_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_performance_observer *observer;

	UNUSED_PARAMETER(heap);

	/* Finalization never dereferences another possibly finalized owner object. */
	observer = (struct environment_performance_observer *)cell;
	wb_vector_release(&observer->records);

	/* Succeeded: no native pending-record allocation survives the dead observer. */
	return;
}
#endif

/* Retains the immutable entry references owned by a delivered native EntryList. */
static void
environment_performance_list_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct environment_performance_list *list;

	/* Saved lists remain readable after callbacks drain or disconnect their source observer. */
	list = (struct environment_performance_list *)cell;
	vm_visit_values(visitor, list->entries.items, list->entries.count);

	/* Succeeded: every actual entry in this independent snapshot remains reachable. */
	return;
}

#if VM_HEAP_NEW
/* Releases an EntryList's detached native vector without consulting its former observer. */
static void
environment_performance_list_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct environment_performance_list *list;

	UNUSED_PARAMETER(heap);

	/* Snapshot ownership ends independently of Window and observer finalization order. */
	list = (struct environment_performance_list *)(void *)native;
	wb_vector_release(&list->entries);

	/* Succeeded: the dead snapshot owns no native storage. */
	return;
}
#else
/* Releases an EntryList's detached native vector without consulting its former observer. */
static void
environment_performance_list_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct environment_performance_list *list;

	UNUSED_PARAMETER(heap);

	/* Snapshot ownership ends independently of Window and observer finalization order. */
	list = (struct environment_performance_list *)cell;
	wb_vector_release(&list->entries);

	/* Succeeded: the dead snapshot owns no native storage. */
	return;
}
#endif

/* Validates the native observer brand before reading any private state. */
static int
environment_performance_observer_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_performance_observer **observer)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A mutable prototype cannot turn an ordinary value into a native observer. */
	is_object = vm_value_is_object(receiver);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The wrapper brand is distinct from entries, timelines and delivered lists. */
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_performance_observer_native) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Only a managed payload can own pending records. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A foreign payload cannot be interpreted using the observer representation. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_performance_observer_class.cell) {
#else
	if (cell->type != &environment_performance_observer_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the receiver owns the actual native observer state. */
	*observer = (struct environment_performance_observer *)cell;
	return 0;
}

/* Requires a genuine delivered EntryList before exposing its independent buffer. */
static int
environment_performance_list_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct environment_performance_list **list)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* EntryList methods never accept an arbitrary array or prototype lookalike. */
	is_object = vm_value_is_object(receiver);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Native operations identify the real list wrapper. */
	object = vm_object_of(receiver);
	if (object->native_operations != &environment_performance_list_native) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The snapshot's storage must be an independently managed cell. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Distinct managed types prevent accidental cross-interpretation of native payloads. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &environment_performance_list_class.cell) {
#else
	if (cell->type != &environment_performance_list_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the caller borrows only this receiver's real snapshot. */
	*list = (struct environment_performance_list *)cell;
	return 0;
}

/* Constructs an observer bound to its constructor's private relevant timeline. */
static int
environment_performance_observer_construct(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	struct environment_timeline *timeline;
	struct environment_performance_observer *observer;
	struct vm_object *prototype;
	struct vm_object *object;
	struct vm_cell *roots[4];
	vm_value callback;
	unsigned index;
	unsigned registered;
	int callable;
	int status;

	UNUSED_PARAMETER(receiver);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callback);

	/* WebIDL callback conversion rejects both missing and non-callable arguments. */
	*result = VM_VALUE_UNDEFINED;
	callback = js_argument(args, count, 0);
	callable = vm_value_is_callable(callback);
	if (!callable) {
		status = vm_throw_type_error(realm, "A callable PerformanceObserver callback is required");
		return status;
	}

	/* A mutable global performance property never supplies the constructor's owner. */
	callee = js_builtin_callee(realm);
	timeline = (struct environment_timeline *)vm_value_as_cell(callee->data);
	registered = 0U;
	for (index = 0; index < 4U; index++) {
		roots[index] = NULL;
	}

	/* Protect the custom prototype, managed payload and wrapper before allocations or getters. */
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Unwind only successfully registered native root slots. */
		registered++;
	}

	/* The callback can be a newborn function passed directly to the constructor. */
	roots[0] = vm_value_as_cell(callback);

	/* Native constructors preserve an explicit subclass new.target prototype. */
	prototype = bind_window_of(realm)->prototypes[BIND_PERFORMANCE_OBSERVER];
	status = vm_construct_prototype(realm, realm->new_target, prototype, &prototype);
	if (status != 0)
		goto cleanup;

	/* The prototype getter may have returned a newborn object. */
	roots[1] = &prototype->cell;
#if VM_HEAP_NEW
	observer = (struct environment_performance_observer *)vm_native_new(realm->heap, &environment_performance_observer_class, sizeof(*observer));
#else
	observer = vm_heap_alloc(realm->heap, &environment_performance_observer_type, sizeof(*observer));
#endif
	if (observer == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Complete the traceable state before constructing another VM object. */
	observer->timeline = timeline;
	observer->callback = callback;
	observer->incumbent = vm_incumbent_realm(realm->heap);
	observer->wrapper = NULL;
	observer->mode = 0;
	observer->active = 0;
	observer->dropped_required = 0;
	observer->types = 0;
	observer->event_threshold = ENVIRONMENT_EVENT_THRESHOLD;
	wb_vector_init(&observer->records, sizeof(vm_value));
	roots[2] = &observer->cell;

	/* Construct a genuine extensible platform wrapper with no public substitute state. */
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The callback receives this exact identity, including when constructed by a subclass. */
	roots[3] = &object->cell;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(observer);
	object->native_operations = &environment_performance_observer_native;
	observer->wrapper = object;
	vm_heap_barrier(realm->heap, &observer->cell, object);
	*result = vm_value_cell(object);
	status = 0;

cleanup:
	/* End temporary ownership only after a complete wrapper is published or construction fails. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed prototype or allocation step cannot masquerade as successful construction. */
	if (status != 0)
		return status;

	/* Succeeded: the observer exists independently of whether observe is ever called. */
	return 0;
}

/* Converts the entire WebIDL sequence while retaining every collectible iterator input. */
static int
environment_performance_entry_types(
	struct vm_realm *realm,
	vm_value sequence,
	int *types)
{
	struct vm_cell *roots[3];
	struct vm_string *name;
	vm_value iterator;
	vm_value value;
	unsigned index;
	unsigned registered;
	int is_object;
	int is_cell;
	int done;
	int kind;
	size_t mark;
	int status;

	/* WebIDL sequences require an object, even though primitive JS strings are iterable. */
	*types = 0;
	is_object = vm_value_is_object(sequence);
	if (!is_object) {
		status = vm_throw_type_error(realm, "entryTypes must be an iterable object");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &value);

	/* A getter may have produced a sequence with no other owning reference. */
	roots[0] = vm_value_as_cell(sequence);
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0U;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup releases only slots that the heap actually registered. */
		registered++;
	}

	/* Use the engine's real iterator protocol rather than treating arrays as the only sequence. */
	status = vm_iter_start(realm, sequence, &iterator);
	if (status != 0)
		goto cleanup;

	/* Iterator state survives next methods and each element's string conversion. */
	roots[1] = vm_value_as_cell(iterator);
	for (;;) {
		status = vm_iter_next(realm, iterator, &value, &done);
		if (status != 0)
			goto cleanup;

		/* Exhaustion ends conversion without invoking an iterator return method. */
		if (done)
			break;

		/* Preserve a newborn element while ToString invokes arbitrary getters or calls. */
		roots[2] = NULL;
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots[2] = vm_value_as_cell(value);

		/* Every element is converted, even after the supported mark type was already found. */
		status = vm_to_string(realm, value, &name);
		if (status != 0) {
			/* WebIDL sequence conversion propagates this abrupt completion without IteratorClose. */
			goto cleanup;
		}

		/* Unsupported types are filtered without being advertised or silently manufactured. */
		kind = environment_entry_kind(name);
		if (kind >= 0)
			*types |= 1 << kind;
	}

	/* Every iterator element and side effect completed successfully. */
	status = 0;

cleanup:
	/* Sequence, iterator and element temporary ownership ends on every path. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A partial conversion cannot register a partially observed type set. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the complete sequence determines whether real marks are supported. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts options, checks the sticky registration mode and registers actual mark production. */
static int
environment_performance_observe(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_performance_observer *observer;
	struct environment_timeline *timeline;
	struct environment_mark *mark;
	struct vm_object *object;
	struct vm_cell *roots[2];
	struct vm_string *type;
	vm_value options;
	vm_value value;
	vm_value *entries;
	unsigned registered;
	unsigned index;
	size_t position;
	int present;
	int types_present;
	int type_present;
	int threshold_present;
	double threshold;
	int finite;
	int is_object;
	int is_cell;
	int buffered;
	int types;
	int added;
	int supported;
	int mode;
	int kind;
	int status;

	/* Receiver validation precedes any user option getters. */
	*result = VM_VALUE_UNDEFINED;
	observer = NULL;
	status = environment_performance_observer_of(realm, receiver, &observer);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &options);
	vm_pin_local(realm->heap, &value);

	/* Null and undefined become empty dictionaries; other primitives are rejected. */
	options = js_argument(args, count, 0);
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL) {
		is_object = vm_value_is_object(options);
		if (!is_object) {
			status = vm_throw_type_error(realm, "Observer options must be a dictionary");
			return status;
		}
	}

	/* Temporary sequence and type getter results survive later dictionary conversions. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0U;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only registered slots belong to the final unwind. */
		registered++;
	}

	/* WebIDL dictionary conversion reads buffered before entryTypes and type. */
	status = bind_get_option(realm, options, "buffered", &present, &value);
	if (status != 0)
		goto cleanup;

	/* Boolean conversion does not call user code. */
	buffered = vm_to_boolean(value);

	/* durationThreshold is converted whatever it is used for, and must be a finite number. */
	status = bind_get_option(realm, options, "durationThreshold", &threshold_present, &value);
	if (status != 0)
		goto cleanup;
	threshold = 0.0;
	if (threshold_present) {
		status = vm_to_number(realm, value, &threshold);
		if (status != 0)
			goto cleanup;
		finite = isfinite(threshold);
		if (!finite) {
			status = vm_throw_type_error(realm, "durationThreshold must be a finite number");
			goto cleanup;
		}
	}
	status = bind_get_option(realm, options, "entryTypes", &types_present, &value);
	if (status != 0)
		goto cleanup;

	/* An iterable object's complete element conversion precedes reading the type member. */
	types = 0;
	if (types_present) {
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots[0] = vm_value_as_cell(value);

		/* Use the native sequence converter, including custom iterators and abrupt completion. */
		status = environment_performance_entry_types(realm, value, &types);
		if (status != 0)
			goto cleanup;
	}

	/* The optional single-type DOMString is converted after the entire sequence. */
	status = bind_get_option(realm, options, "type", &type_present, &value);
	if (status != 0)
		goto cleanup;

	/* Only a real producer can be selected by a single-type registration. */
	added = 0;
	if (type_present) {
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots[1] = vm_value_as_cell(value);

		/* Type getters may return a newborn object whose conversion runs script. */
		status = vm_to_string(realm, value, &type);
		if (status != 0)
			goto cleanup;

		/* No later user conversion borrows the returned string. */
		kind = environment_entry_kind(type);
		if (kind >= 0)
			added = 1 << kind;
	}

	/* One registration cannot combine the multiple and single-type forms. */
	if (types_present && type_present) {
		status = vm_throw_type_error(realm, "entryTypes and type cannot be combined");
		goto cleanup;
	}

	/* A dictionary with neither form does not select an observer registration. */
	if (!types_present && !type_present) {
		status = vm_throw_type_error(realm, "entryTypes or type is required");
		goto cleanup;
	}

	/* The mode persists across disconnect and unsupported-type attempts. */
	mode = 2;
	if (types_present)
		mode = 1;

	/* Reentrant option conversions are complete before checking the current mode. */
	if (observer->mode != 0 && observer->mode != mode) {
		status = bind_throw_dom(realm, "InvalidModificationError", "An observer cannot switch registration mode");
		goto cleanup;
	}

	/* Refresh dropped-entry metadata even when unsupported types abort the new registration. */
	observer->mode = mode;
	observer->dropped_required = 1;
	if (types_present)
		added = types;

	/* An empty supported set leaves an existing registration unchanged. */
	supported = added != 0;
	if (!supported) {
		status = 0;
		goto cleanup;
	}

	/* A list of types replaces what the observer watched; a single type adds to it. */
	if (types_present)
		observer->types = added;
	else
		observer->types |= added;

	/* The newest registration's threshold is the observer's: only the single type form sets one. */
	if ((added & (1 << ENVIRONMENT_ENTRY_EVENT)) != 0) {
		observer->event_threshold = ENVIRONMENT_EVENT_THRESHOLD;
		if (mode == 2 && threshold_present)
			observer->event_threshold = threshold > ENVIRONMENT_EVENT_MINIMUM ? threshold : ENVIRONMENT_EVENT_MINIMUM;
	}

	/* Publish the actual observer identity only after all dictionary and mode checks succeeded. */
	timeline = observer->timeline;
	if (!observer->active) {
		value = vm_value_cell(observer->wrapper);
		status = wb_vector_push(&timeline->observers, &value);
		if (status != 0)
			goto cleanup;
		vm_heap_barrier_value(realm->heap, &timeline->cell, value);

		/* The relevant timeline now retains this active observer and its callback. */
		observer->active = 1;
	}

	/* Fixed-target and Chrome compatibility ignores buffered with entryTypes for every caller. */
	if (mode == 2 && buffered) {
		/* A buffered navigation entry is made now if nothing asked for it before. */
		if ((added & (1 << ENVIRONMENT_ENTRY_NAVIGATION)) != 0) {
			status = environment_navigation_ensure(timeline);
			if (status != 0)
				goto cleanup;
		}

		/* So are the visibility's. */
		if ((added & (1 << ENVIRONMENT_ENTRY_VISIBILITY)) != 0) {
			status = environment_visibility_ensure(timeline, NULL);
			if (status != 0)
				goto cleanup;
		}

		/* And the paint timing entries. */
		if ((added & (1 << ENVIRONMENT_ENTRY_PAINT)) != 0) {
			status = environment_paint_ensure(timeline, NULL, NULL);
			if (status != 0)
				goto cleanup;
		}

		entries = timeline->entries.items;
		for (position = 0; position < timeline->entries.count; position++) {
			object = vm_object_of(entries[position]);
			mark = (struct environment_mark *)vm_value_as_cell(object->internal);
			if ((added & (1 << mark->kind)) == 0)
				continue;
			status = wb_vector_push(&observer->records, &entries[position]);
			if (status != 0)
				goto cleanup;
			vm_heap_barrier_value(realm->heap, &observer->cell, entries[position]);
		}

		/* The event entries kept for later observers, those the observer's threshold lets through. */
		if ((added & (1 << ENVIRONMENT_ENTRY_EVENT)) != 0) {
			for (position = 0; position < timeline->event_buffer.count; position++) {
				entries = timeline->event_buffer.items;
				object = vm_object_of(entries[position]);
				mark = (struct environment_mark *)vm_value_as_cell(object->internal);
				if (mark->duration < observer->event_threshold)
					continue;
				status = wb_vector_push(&observer->records, &entries[position]);
				if (status != 0)
					goto cleanup;
				vm_heap_barrier_value(realm->heap, &observer->cell, entries[position]);
			}
		}

		/* Existing mark records become asynchronous notifications through the same actual task source. */
		status = environment_performance_schedule(timeline);
		if (status != 0)
			goto cleanup;
	}

	/* Registration with no buffered delivery still succeeds without a synchronous callback. */
	status = 0;

cleanup:
	/* Converted dictionary temporaries never become permanent observer state. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Conversion, mode or allocation errors remain visible to the original caller. */
	if (status != 0)
		return status;

	/* Succeeded: only genuine mark registrations and requested replay records were published. */
	return 0;
}

/* Removes a registration and pending records without changing its sticky observation mode. */
static int
environment_performance_disconnect(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_performance_observer *observer;
	struct environment_timeline *timeline;
	struct vm_object *object;
	vm_value *items;
	size_t input;
	size_t output;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Disconnect accepts only an actual native observer receiver. */
	*result = VM_VALUE_UNDEFINED;
	observer = NULL;
	status = environment_performance_observer_of(realm, receiver, &observer);
	if (status != 0)
		return status;

	/* Compact registration order without allocating or calling script. */
	timeline = observer->timeline;
	items = timeline->observers.items;
	output = 0U;
	for (input = 0; input < timeline->observers.count; input++) {
		object = vm_object_of(items[input]);

		/* The exact native wrapper is unregistered rather than a prototype-related value. */
		if (vm_same_object_at(object, observer->wrapper))
			continue;

		/* Other observers retain their existing dispatch order. */
		items[output] = items[input];
		output++;
	}

	/* Pending task dispatch may remain queued, but it no longer retains this registration. */
	timeline->observers.count = output;
	observer->active = 0;
	observer->types = 0;
	wb_vector_clear(&observer->records);

	/* Succeeded: future marks no longer queue records for this observer. */
	return 0;
}

/* Queues one private, uncancellable task in the actual owner's ordinary Window task backend. */
static int
environment_performance_schedule(
	struct environment_timeline *timeline)
{
	struct vm_realm *realm;
	struct bind_window *window;
	struct bind_timer task;
	int status;

	/* The retained real global supplies the owner even when callers borrow another realm's methods. */
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(timeline->owner_global)->internal);
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;

	/* One queued task batches all current interested observers and mark records. */
	if (timeline->queued)
		return 0;

	/* Private identifier zero cannot be canceled by the public positive-id timer API. */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = window->now;
	task.sequence = window->next_sequence;
	task.callback = timeline->dispatch;
	task.arguments = VM_VALUE_UNDEFINED;

	/* The ordinary timer tracer and retirement path retain and cancel the actual callback. */
	status = bind_timer_push(window, &task);
	if (status != 0)
		return status;

	/* Successful publication consumes only the internal task generation, never a public timer id. */
	window->next_sequence++;
	timeline->queued = 1;

	/* Succeeded: delivery waits for the next ordinary Window task round. */
	return 0;
}

/* Appends a real entry to every active observer of its kind before scheduling asynchronous delivery. */
static int
environment_performance_queue_entry(
	struct vm_heap *heap,
	struct environment_timeline *timeline,
	vm_value mark,
	int kind)
{
	struct environment_performance_observer *observer;
	const struct environment_mark *entry;
	struct vm_object *object;
	vm_value *items;
	double duration;
	size_t index;
	int status;

	/* An event entry has a duration the observers choose by. */
	duration = 0.0;
	if (kind == ENVIRONMENT_ENTRY_EVENT) {
		object = vm_object_of(mark);
		entry = (const struct environment_mark *)vm_value_as_cell(object->internal);
		duration = entry->duration;
	}

	/* Registration retains only observers that actually selected the supported mark producer. */
	items = timeline->observers.items;
	for (index = 0; index < timeline->observers.count; index++) {
		object = vm_object_of(items[index]);
		observer = (struct environment_performance_observer *)vm_value_as_cell(object->internal);
		if ((observer->types & (1 << kind)) == 0)
			continue;
		if (kind == ENVIRONMENT_ENTRY_EVENT && duration < observer->event_threshold)
			continue;
		status = wb_vector_push(&observer->records, &mark);
		if (status != 0)
			return status;
		vm_heap_barrier_value(heap, &observer->cell, mark);
	}

	/* The shared flag batches consecutive marks, including marks created before registration. */
	status = environment_performance_schedule(timeline);
	if (status != 0)
		return status;

	/* Succeeded: actual native entry identities wait in their observers' own queues. */
	return 0;
}

/* Sorts a private EntryList snapshot stably without changing the observer's raw takeRecords order. */
static void
environment_performance_list_sort(
	struct wb_vector *buffer)
{
	struct vm_object *object;
	struct environment_mark *mark;
	struct environment_mark *previous;
	vm_value *entries;
	vm_value entry;
	size_t index;
	size_t position;

	/* Only detached, already rooted mark references participate in this allocation-free sort. */
	entries = buffer->items;
	for (index = 1U; index < buffer->count; index++) {
		entry = entries[index];
		object = vm_object_of(entry);
		mark = (struct environment_mark *)vm_value_as_cell(object->internal);
		position = index;

		/* Equal timestamps preserve their original queued order. */
		while (position > 0U) {
			object = vm_object_of(entries[position - 1U]);
			previous = (struct environment_mark *)vm_value_as_cell(object->internal);
			if (previous->start <= mark->start)
				break;

			/* Moving references cannot collect or reconstruct the underlying entry objects. */
			entries[position] = entries[position - 1U];
			position--;
		}

		/* The genuine entry retains its identity at the stable sorted position. */
		entries[position] = entry;
	}

	/* Succeeded: all EntryList query snapshots can reuse chronological native storage. */
	return;
}

/* Detaches a pending queue into a genuine independently owned delivered EntryList. */
static int
environment_performance_list_create(
	struct vm_realm *realm,
	struct environment_timeline *timeline,
	struct wb_vector *records,
	vm_value *result)
{
	struct environment_performance_list *list;
	struct vm_object *object;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int status;

	/* Register empty roots before allocating either the payload or wrapper. */
	*result = VM_VALUE_UNDEFINED;
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0U;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns only acquired registry entries. */
		registered++;
	}

	/* Allocation failure leaves the observer's original queue untouched. */
#if VM_HEAP_NEW
	list = (struct environment_performance_list *)vm_native_new(realm->heap, &environment_performance_list_class, sizeof(*list));
#else
	list = vm_heap_alloc(realm->heap, &environment_performance_list_type, sizeof(*list));
#endif
	if (list == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* An empty initialized payload is safe to trace while its wrapper is allocated. */
	wb_vector_init(&list->entries, sizeof(vm_value));
	roots[0] = &list->cell;
	object = vm_object_create(realm->heap, timeline->list_prototype);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Only the actual wrapper exposes the native EntryList brand and relevant prototype. */
	roots[1] = &object->cell;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(list);
	object->native_operations = &environment_performance_list_native;

	/* Move ownership atomically before a callback can append a new observer batch. */
	list->entries = *records;
	vm_heap_barrier_owner(realm->heap, &list->cell);
	wb_vector_init(records, sizeof(vm_value));
	environment_performance_list_sort(&list->entries);
	*result = vm_value_cell(object);
	status = 0;

cleanup:
	/* Temporary roots end only after complete publication or a non-destructive allocation failure. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Preserve a failed snapshot construction for the ordinary task error path. */
	if (status != 0)
		return status;

	/* Succeeded: later observer mutations cannot alter this delivered EntryList. */
	return 0;
}

/* Delivers a registration-order task snapshot while allowing real callback and microtask reentry. */
static int
environment_performance_dispatch(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_timeline *timeline;
	struct environment_performance_observer *observer;
	struct vm_function *callee;
	struct bind_window *window;
	vm_value notify;
	vm_value options;
	struct vm_cell *roots[3];
	vm_value snapshot;
	vm_value list;
	vm_value wrapper;
	struct vm_realm *incumbent;
	struct vm_incumbent_saved saved;
	vm_value callback_args[3];
	vm_value returned;
	unsigned index;
	unsigned registered;
	uint32_t position;
	size_t slot;
	int status;

	UNUSED_PARAMETER(receiver);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The private callback data retains the exact relevant timeline and Window graph. */
	*result = VM_VALUE_UNDEFINED;
	callee = js_builtin_callee(realm);
	timeline = (struct environment_timeline *)vm_value_as_cell(callee->data);
	window = bind_window_of(realm);

	/* Clear the shared flag before callbacks can schedule a distinct next delivery task. */
	timeline->queued = 0;

	/* Retired contexts deliver no saved observer tasks. */
	if (window == NULL || window->detached)
		return 0;

	/* Snapshot construction and callback dictionaries need explicit temporary roots. */
	registered = 0U;
	for (index = 0; index < 3U; index++) {
		roots[index] = NULL;
	}

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 3U; slot++)
		callback_args[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, callback_args, 3U);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &notify);
	vm_pin_local(realm->heap, &options);
	vm_pin_local(realm->heap, &returned);
	vm_pin_local(realm->heap, &snapshot);
	vm_pin_local(realm->heap, &wrapper);

	/* No collector depends on this native task's conservative C stack. */
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Unwind only root slots acquired by this invocation. */
		registered++;
	}

	/* Later callbacks can reallocate or replace the original registration vector. */
	status = js_builtin_array(realm, timeline->observers.items, (unsigned)timeline->observers.count, &snapshot);
	if (status != 0)
		goto cleanup;

	/* A genuine private array retains every original observer throughout dispatch. */
	roots[0] = vm_value_as_cell(snapshot);
	notify = vm_value_cell(vm_object_of(vm_value_cell(roots[0])));
	for (position = 0U; position < vm_object_of(notify)->length; position++) {
		/* An earlier callback or microtask can retire the actual owning frame. */
		if (window->detached)
			break;

		/* This snapshot contains only genuine wrappers published by native registration. */
		wrapper = vm_object_elements(vm_object_now(vm_object_of(notify)))[position];
		observer = NULL;
		status = environment_performance_observer_of(realm, wrapper, &observer);
		if (status != 0)
			goto cleanup;

		/* Disconnected, drained or already delivered queues require no callback. */
		if (observer->records.count == 0U)
			continue;

		/* Detach only this observer's current records before invoking its callback. */
		status = environment_performance_list_create(realm, timeline, &observer->records, &list);
		if (status != 0)
			goto cleanup;

		/* A callback or one of its microtasks may collect while this exact list remains in use. */
		roots[1] = vm_value_as_cell(list);
		options = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
		if (options == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Only the first delivery after observe reports the real mark-only dropped count of zero. */
		roots[2] = vm_value_as_cell(options);
		if (observer->dropped_required) {
			status = js_builtin_value(realm, vm_object_of(options), "droppedEntriesCount", vm_value_int32(0), VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;

			/* Reentrant observe during the callback can independently request future drop metadata. */
			observer->dropped_required = 0;
		}

		/* The callback receives the actual list, observer identity and ordinary options dictionary. */
		callback_args[0] = list;
		callback_args[1] = wrapper;
		callback_args[2] = options;
		incumbent = observer->incumbent;
		if (incumbent != NULL)
			vm_incumbent_enter(realm->heap, incumbent, &saved);
		status = vm_call(realm, observer->callback, wrapper, callback_args, 3U, &returned);
		if (incumbent != NULL)
			vm_incumbent_leave(realm->heap, &saved);
		status = bind_callback_status(window, status, "a PerformanceObserver");

		/* Running out of memory or a request to end cannot silently discard the remaining native task work. */
		if (status != 0)
			goto cleanup;

		/* WebIDL callback cleanup performs a microtask checkpoint before the next observer. */
		status = bind_checkpoint(window);
		if (status != 0)
			goto cleanup;

		/* Saved JS references retain any list or options that outlive this completed callback. */
		roots[1] = NULL;
		roots[2] = NULL;
	}

	/* Any reentrant mark already scheduled the next ordinary task using the cleared shared flag. */
	status = 0;

cleanup:
	/* Release every temporary even when callback execution or allocation stops dispatch. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Preserve task failures for the existing Window timer reporting path. */
	if (status != 0)
		return status;

	/* Succeeded: registered observers received genuine asynchronous mark snapshots. */
	return 0;
}

/* Returns a copy of the observer's raw queue and drains it without changing entry identities or order. */
static int
environment_performance_take_records(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct environment_performance_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the actual observer may consume its pending records. */
	observer = NULL;
	status = environment_performance_observer_of(realm, receiver, &observer);
	if (status != 0)
		return status;

	/* The common array builder preserves this unsorted native queue's insertion order. */
	status = environment_entries_snapshot(realm, &observer->records, NULL, 0U, 0, result);
	if (status != 0)
		return status;

	/* Clearing native references cannot collect the completed returned array. */
	wb_vector_clear(&observer->records);

	/* Succeeded: drained records no longer produce a later callback by themselves. */
	return 0;
}

/* Validates the native EntryList receiver before sharing the real entry-array query implementation. */
static int
environment_performance_list_snapshot(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	int mode,
	vm_value *result)
{
	struct environment_performance_list *list;
	int status;

	/* EntryList methods cannot accept a performance object or a prototype lookalike. */
	list = NULL;
	status = environment_performance_list_of(realm, receiver, &list);
	if (status != 0)
		return status;

	/* Delivered storage is already stably sorted and independent of its former observer. */
	status = environment_entries_snapshot(realm, &list->entries, args, count, mode, result);
	if (status != 0)
		return status;

	/* Succeeded: the query returns a fresh real array of genuine native entries. */
	return 0;
}

/* Returns all entries in a delivered native snapshot in stable timestamp order. */
static int
environment_performance_list_entries(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The unfiltered list query shares the same native snapshot semantics as performance queries. */
	status = environment_performance_list_snapshot(realm, receiver, args, count, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: every actual entry in this delivered list was selected. */
	return 0;
}

/* Returns delivered native entries matching one required DOMString type. */
static int
environment_performance_list_by_type(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Type conversion and required-argument checks use the common real entry query. */
	status = environment_performance_list_snapshot(realm, receiver, args, count, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the delivered type-filtered snapshot is complete. */
	return 0;
}

/* Returns delivered native entries matching a required name and optional type. */
static int
environment_performance_list_by_name(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Name and optional type conversion retain the existing reentrant-GC guarantees. */
	status = environment_performance_list_snapshot(realm, receiver, args, count, 2, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller receives an independent name-filtered array. */
	return 0;
}

/* Returns the same genuinely frozen supported-type array retained by this relevant realm's native getter. */
static int
environment_performance_supported_types(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;

	UNUSED_PARAMETER(receiver);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native function data cannot be replaced by assigning a JS constructor property. */
	callee = js_builtin_callee(realm);
	*result = callee->data;

	/* Succeeded: only the implemented real mark producer is advertised. */
	return 0;
}

/* Applies the enumerable WebIDL descriptor to methods already installed from native interface tables. */
static int
environment_performance_enumerate(
	struct vm_realm *realm,
	struct vm_object *prototype,
	const struct bind_operation *operation)
{
	struct vm_property property;
	vm_value key;
	int found;
	vm_value prototype_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* Preserve actual native method identities and their writable/configurable flags. */
	for (; operation->name != NULL; operation++) {
		key = vm_key_from_ascii(realm->heap, operation->name);
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);

		/* The just-installed method must exist as an own prototype property. */
		found = vm_object_get_own(realm->heap, vm_object_of(prototype_value), key, &property);
		if (found < 0) {
			status = vm_lookup_status(found);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* Missing native members make interface publication incomplete. */
		if (found == 0)
			return vm_pin_return(realm->heap, mark, EINVAL);

		/* Enumerability is the only refined flag. */
		status = vm_object_define(realm->heap, vm_object_of(prototype_value), key, *property.value, property.attributes | VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: every native operation has its WebIDL prototype descriptor. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Publishes real constructor ownership, a frozen supported array and a private asynchronous dispatcher. */
static int
environment_install_performance_observer(
	struct bind_window *window,
	struct environment_timeline *timeline)
{
	struct vm_realm *realm;
	vm_value prototype;
	vm_value array;
	vm_value constructor;
	struct vm_function *function;
	struct vm_accessor *accessor;
	struct vm_property property;
	struct vm_cell *roots[3];
	vm_value key;
	vm_value value;
	unsigned index;
	unsigned registered;
	unsigned types;
	int found;
	int done;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &array);
	vm_pin_local(window->realm->heap, &constructor);
	vm_pin_local(window->realm->heap, &prototype);
	vm_pin_local(window->realm->heap, &value);

	/* Read the pristine native constructor through its private installed prototype, never a mutable global lookup. */
	realm = window->realm;
	prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_OBSERVER]);
	key = vm_key_from_ascii(realm->heap, "constructor");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* Window interface installation already published this exact real constructor. */
	found = vm_object_get_own(realm->heap, vm_object_of(prototype), key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* An absent native constructor cannot provide a working observer. */
	if (found == 0)
		return vm_pin_return(window->realm->heap, mark, EINVAL);

	/* Constructor-native data binds future instances to their relevant timeline even after global replacement. */
	constructor = vm_value_cell(vm_function_of(*property.value));
	vm_function_of(constructor)->data = vm_value_cell(timeline);
	vm_heap_barrier(realm->heap, vm_value_as_cell(constructor), timeline);
	registered = 0U;
	for (index = 0; index < 3U; index++) {
		roots[index] = NULL;
	}

	/* Array, native getter and accessor construction retain every intermediate VM cell. */
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* The unwind count tracks only roots accepted by the heap. */
		registered++;
	}

	/* A real array contains only entry types backed by an actual native producer and delivery path. */
	array = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (array == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Array ownership precedes allocating its supported-type strings. */
	roots[0] = vm_value_as_cell(array);
	for (types = 0U; environment_supported_entry_types[types] != NULL; types++) {
		status = bind_string(realm, environment_supported_entry_types[types], &value);
		if (status != 0)
			goto cleanup;

		/* Define an immutable enumerable own index without invoking inherited setters. */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)types), value, VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			goto cleanup;
	}

	/* FrozenArray length is also immutable and nonconfigurable. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Preserve the actual array while making its native length readonly. */
	status = vm_object_define(realm->heap, vm_object_of(array), key, vm_value_int32((int32_t)types), 0U);
	if (status != 0)
		goto cleanup;

	/* Prevent all further own-property additions through the ordinary object implementation. */
	status = vm_object_prevent_extensions(vm_object_of(array), &done);
	if (status != 0)
		goto cleanup;

	/* Refusal to freeze a native array is an installation failure, never a fake supported capability. */
	if (!done) {
		status = EINVAL;
		goto cleanup;
	}

	/* The stable readonly getter retains this real array through private function data. */
	status = js_builtin_function(realm, "get supportedEntryTypes", 0, environment_performance_supported_types, NULL, &function);
	if (status != 0)
		goto cleanup;

	/* Getter construction is complete before its accessor allocates. */
	roots[1] = &function->object.cell;
	function->data = array;
	vm_heap_barrier(realm->heap, &function->object.cell, vm_object_of(array));
	accessor = vm_accessor_create(realm->heap, vm_value_cell(function), VM_VALUE_UNDEFINED);
	if (accessor == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* WebIDL static attributes are enumerable/configurable accessors with no setter. */
	roots[2] = &accessor->cell;
	status = js_builtin_value(realm, vm_object_of(constructor), "supportedEntryTypes", vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		goto cleanup;

	/* The private task callback retains its actual timeline without becoming a user-visible timer handler. */
	status = js_builtin_function(realm, "notify performance observers", 0, environment_performance_dispatch, NULL, &function);
	if (status != 0)
		goto cleanup;

	/* Publish callback ownership before any subsequent prototype metadata allocation. */
	function->data = vm_value_cell(timeline);
	vm_heap_barrier(realm->heap, &function->object.cell, timeline);
	timeline->dispatch = vm_value_cell(function);
	vm_heap_barrier(realm->heap, &timeline->cell, function);
	status = environment_performance_enumerate(realm, vm_object_of(prototype), environment_performance_observer_operations);
	if (status != 0)
		goto cleanup;

	/* Native list query methods expose the same standard enumerable operation descriptors. */
	prototype = vm_value_cell(window->prototypes[BIND_PERFORMANCE_OBSERVER_ENTRY_LIST]);
	status = environment_performance_enumerate(realm, vm_object_of(prototype), environment_performance_list_operations);
	if (status != 0)
		goto cleanup;

	/* Standard tags describe real privately branded observer and snapshot instances. */
	status = environment_install_entry_tag(realm, window->prototypes[BIND_PERFORMANCE_OBSERVER], "PerformanceObserver");
	if (status != 0)
		goto cleanup;

	/* A delivered list identifies its actual native interface. */
	status = environment_install_entry_tag(realm, vm_object_of(prototype), "PerformanceObserverEntryList");
	if (status != 0)
		goto cleanup;

cleanup:
	/* Getter and array temporaries are now owned by the real constructor or discarded on failure. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed metadata publication leaves Window initialization incomplete. */
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: real native mark observers replace the unused Prelude fallback. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The timers of the window: setTimeout, setInterval, their clear
 * functions, and requestAnimationFrame as a timer one frame away.
 *
 * The window does not read a clock: the page sets its time and asks it to
 * run what is due, so the headless modes can run a page's timers on a
 * virtual clock and the window on the real one.  A round of the timers
 * runs only the ones made before the round began, so a timer that sets a
 * timer of no delay cannot keep the round going for ever.
 *
 * The queue is a binary heap: a timer comes before the two after it
 * (places 2n + 1 and 2n + 2) by its due time, then by its sequence, so
 * the one to run next is found without a look at those that wait.
 *
 * The tasks of window.scheduler wait in a queue of their own, ordered by
 * priority (scheduler.c); a round takes the first of each queue and runs
 * the one whose turn it is.
 */

#include "bind/internal.h"
#include "bind/canvas-placeholder.h"
#include "bind/webgl.h"
#include "base/stats.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The time between two animation frames, in milliseconds (60 frames a second). */
#define TIMER_FRAME 16.0

/* The shortest period of an interval, in milliseconds. */
#define TIMER_MIN_INTERVAL 1.0

/* The most arguments a timer passes on to its callback. */
#define TIMER_ARGUMENTS_MAX 16U

/* The buckets of the timers' numbers a window begins with (a power of two). */
#define TIMER_BUCKETS_MIN 16U

/* How long a round of timers runs before it ends for a waiting input or frame, in microseconds. */
#define TIMER_ROUND_BUDGET_US 16000

/*
 * How long a round calls cleanup functions of FinalizationRegistry objects, in microseconds.  They come ahead of the
 * timers, so a page of which very many targets died at once has the other calls in the rounds that follow, with its
 * timers, its input and its frames in between.
 */
#define FINALIZATION_ROUND_US 4000

/* The times at which a page that is not seen runs its scripts' timers: multiples of this, in milliseconds. */
#define TIMER_HIDDEN_PERIOD 1000.0

/*
 * A timer of a page's work: of setTimeout or setInterval, or one of the browser's own that runs the page's code after a
 * time the page chose (timer_queue's flags, apart from BIND_TIMER_OWN and BIND_TIMER_REPEAT).
 */
#define TIMER_SCRIPT 0x4U

static uint32_t *timer_bucket(const struct bind_window *window, uint32_t id, int own, int animation);
static uint32_t *timer_link(struct bind_window *window, size_t index);
static void timer_index(struct bind_window *window);
static int timer_before(const struct bind_timer *first, const struct bind_timer *second);
static void timer_move(struct bind_window *window, size_t to, size_t from);
static void timer_place(struct bind_window *window, size_t index, const struct bind_timer *timer);
static void timer_replace(struct bind_window *window, size_t index);
static double timer_effective_due(const struct bind_window *window, const struct bind_timer *timer);
static void timer_first(const struct bind_window *window, size_t index, double until, uint64_t limit, size_t *first);
static void timer_remove(struct bind_window *window, size_t index);
/* The two places a timer takes a string of code, so a document may ask them for TrustedScript. */
static const struct bind_trusted_sink timer_timeout_script = {
	BIND_TRUSTED_SCRIPT, "Failed to execute 'setTimeout' on 'Window'", "Window setTimeout", 0
};
static const struct bind_trusted_sink timer_interval_script = {
	BIND_TRUSTED_SCRIPT, "Failed to execute 'setInterval' on 'Window'", "Window setInterval", 0
};

static int timer_string_allowed(struct bind_window *window, vm_value code, int *allowed);
static int timer_add(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned flags, vm_value *result);
static int timer_queue(struct vm_realm *realm, vm_value callback, vm_value arguments, double delay, unsigned flags, uint32_t *id);
static int timer_clear(struct vm_realm *realm, const vm_value *args, unsigned count, int own, int animation);
static void timer_drop(struct bind_window *window, uint32_t id, int own, int animation);
static int timer_frame_add(struct vm_realm *realm, const vm_value *args, unsigned count, int own, vm_value *result);
static int timer_find_due(const struct bind_window *window, uint64_t limit, size_t *index);
static int timer_task_first(const struct bind_window *window, const struct bind_task *task, int found, size_t index, uint64_t limit, int ran_other);
static int timer_find_frame(const struct bind_window *window, uint64_t limit, size_t *index);
static int timer_run(struct vm_cover cover, struct bind_window *window, const struct bind_timer *timer);
static int timer_run_due(struct vm_cover cover, struct bind_window *window);
static struct bind_window *timer_frame_root(struct bind_window *window);
static void timer_frame_set(struct bind_window *window, struct bind_timer *timer);
static int timer_hook(struct vm_cover cover, struct bind_window *window, struct vm_cell *function, vm_value argument, const char *what);
static int timer_reveal(struct vm_cover cover, struct bind_window *window, struct vm_string *const *types, size_t count, int revealed);
static int timer_run_frame(struct vm_cover cover, struct bind_window *window, uint64_t limit, const struct bind_timer *first);
static int timer_frame_keep(struct bind_window *window, const struct bind_timer *timer);
static int timer_compare_sequence(const void *left, const void *right);

static int timer_waits_frame(const struct bind_window *window, const struct bind_timer *timer);
static int timer_run_children(struct vm_cover cover, struct bind_window *window, int *presented);

/*
 * Reports whether an animation frame of the window waits for a present
 * (1), which the window's next drawing brings, or none does (0).
 */
int
bind_frames_waiting(
	const struct bind_window *window)
{
	const struct bind_timer *timer;
	size_t index;
	int waits;

	/* A window that is not seen draws no frame, so no present is waited for. */
	if (window->background)
		return 0;

	/* Each timer, until one that waits. */
	for (index = 0; index < window->timers.count; index++) {
		timer = wb_vector_at(&window->timers, index);
		waits = timer_waits_frame(window, timer);
		if (waits)
			return 1;
	}

	/* Succeeded: no animation frame waits. */
	return 0;
}

/*
 * Tells whether a FinalizationRegistry whose cleanup function is of the
 * window's realm waits for its calls; a window that is gone has none.
 */
int
bind_finalization_waits(
	const struct bind_window *window)
{
	const struct vm_finalization *waiting;

	/* A retired window, and a worker that closed itself, run nothing more. */
	if (window->detached || window->scope_closed)
		return 0;

	/* The heap has the ones of all its realms. */
	waiting = vm_finalization_first(window->realm);
	if (waiting == NULL)
		return 0;

	/* Succeeded: there is a call to make. */
	return 1;
}

/*
 * Makes the calls that wait in the window's realm, each registry's in a task
 * of its own, for as long as a round has for them.  Returns 0, or an error
 * that stops the page's work (ENOMEM, VM_TERMINATED).
 */
int
bind_finalization_steps(
	struct vm_cover cover,
	struct bind_window *window)
{
	int64_t started;
	int64_t left;
	void *unit;
	int status;
	int waits;

	/* A call may have more of them wait, or the window go. */
	started = wb_stats_now_us();
	for (;;) {
		waits = bind_finalization_waits(window);
		if (!waits)
			break;

		/* What is left of the round. */
		left = started + FINALIZATION_ROUND_US - wb_stats_now_us();
		if (left <= 0)
			break;

		/* The calls of one registry, then their microtasks: a unit of work of its own (a task of the event loop). */
		unit = bind_unit_begin(window, 0);
		status = js_finalization_run_covered(cover, window->realm, left);
		status = bind_callback_status(window, status, "a finalization callback");
		if (status == 0)
			status = bind_checkpoint_covered(cover, window);
		bind_unit_end(unit);
		if (status != 0)
			return status;
	}

	/* Succeeded: the rest, if any, is for the next round. */
	return 0;
}

/*
 * Reports when the next timer is due, of the window and the frames that
 * run on its thread; zero when there is none.
 */
int
bind_next_timer(
	const struct bind_window *window,
	double *due)
{
	const struct bind_timer *timer;
	struct dom_embedder_cursor cursor;
	const struct dom_element *walk;
	const struct bind_window *child;
	double child_due;
	void *child_runner;
	void *own_runner;
	double effective;
	size_t index;
	int found;
	int waits;

	/* The steps that follow a change of the viewport are due at once. */
	found = 0;
	if (bind_viewport_steps_pending(window)) {
		*due = window->now;
		found = 1;
	}

	/* So are the changes of the cookies cookieStore listens for. */
	waits = bind_cookie_steps_pending(window);
	if (waits) {
		*due = window->now;
		found = 1;
	}

	/* A scheduled task that waits runs in the next round, also where the window is not seen. */
	waits = bind_scheduler_waits(window);
	if (waits) {
		*due = window->now;
		found = 1;
	}

	/* The calls for the targets of FinalizationRegistry objects that died do as well. */
	waits = bind_finalization_waits(window);
	if (waits) {
		*due = window->now;
		found = 1;
	}

	/* The user's scrolls settle (their scrollend) at a time of their own. */
	if (bind_scroll_settle_due(window, &child_due)) {
		if (!found || child_due < *due)
			*due = child_due;
		found = 1;
	}

	/*
	 * The earliest due time among the timers (an animation frame that waits for a present has none).  Where the window is
	 * not seen, the times the timers run at are not in the order of the queue, so each timer is looked at.
	 */
	if (!window->background) {
		index = window->timers.count;
		timer_first(window, 0, HUGE_VAL, UINT64_MAX, &index);
		if (index < window->timers.count) {
			timer = wb_vector_at(&window->timers, index);
			if (!found || timer->due < *due) {
				*due = timer->due;
				found = 1;
			}
		}
	} else {
		for (index = 0; index < window->timers.count; index++) {
			timer = wb_vector_at(&window->timers, index);
			waits = timer_waits_frame(window, timer);
			if (waits)
				continue;

			/* One that does not run while the window is not seen has no time. */
			effective = timer_effective_due(window, timer);
			if (effective == HUGE_VAL)
				continue;
			if (!found || effective < *due) {
				*due = effective;
				found = 1;
			}
		}
	}

	/* The timers of the frames in the document count too. */
	if (window->context_depth < 64U) {
		own_runner = bind_window_runner(window);

		for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
			child = bind_frame_child(&walk->node);
			if (child != NULL) {
				/* A frame that runs on another thread keeps its own timers. */
				child_runner = bind_window_runner(child);
				if (child_runner != own_runner)
					child = NULL;
			}
			if (child != NULL && bind_next_timer(child, &child_due)) {
				if (!found || child_due < *due)
					*due = child_due;
				found = 1;
			}
		}
	}

	/* An empty queue supplies no due time to the embedding. */
	if (!found)
		return 0;

	/* Succeeded: the embedding receives the earliest queued due time. */
	return found;
}

/*
 * Runs the timers due in the frames of a window's document, each at the
 * window's time (a frame of a thread of its own runs its timers there),
 * or, with presented, only the rendering updates their presented
 * animation frames start (bind_run_presented_frame), presented telling
 * whether one ran.  The children are listed first and kept alive, since
 * a callback may remove a frame.
 */
static int
timer_run_children(
	struct vm_cover cover,
	struct bind_window *window,
	int *presented)
{
	struct wb_vector children;
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;
	struct vm_cell **slot;
	struct vm_cell *cell;
	void *child_runner;
	void *own_runner;
	size_t index;
	size_t rooted;
	int status;
	int ran;

	/* The frames of the document now. */
	wb_vector_init(&children, sizeof(struct vm_cell *));
	status = 0;
	own_runner = bind_window_runner(window);
	walk = dom_embedder_first(&cursor, window->document);
	while (walk != NULL && status == 0) {
		child = bind_frame_child(&walk->node);
		if (child != NULL) {
			/* A frame that runs on another thread runs its own timers. */
			child_runner = bind_window_runner(child);
			if (child_runner != own_runner)
				child = NULL;
		}
		if (child != NULL) {
			cell = &child->realm->cell;
			status = wb_vector_push(&children, &cell);
		}
		walk = dom_embedder_next(&cursor);
	}

	/* Each is rooted where it stays in the list, which no longer grows. */
	rooted = 0;
	while (status == 0 && rooted < children.count) {
		slot = wb_vector_at(&children, rooted);
		status = vm_heap_add_root(window->realm->heap, slot);
		if (status == 0)
			rooted++;
	}

	/* Each runs what is due at this window's time. */
	for (index = 0; status == 0 && index < children.count; index++) {
		slot = wb_vector_at(&children, index);
		child = ((struct vm_realm *)*slot)->host;
		if (child == NULL || child->detached)
			continue;
		bind_window_set_time(child, window->now);
		ran = 1;
		if (presented == NULL)
			status = bind_run_timers_covered(cover, child);
		else {
			status = bind_run_presented_frame_covered(cover, child, &ran);
			if (ran)
				*presented = 1;
		}

		/* What the frame's callbacks queued for this window (a removed frame's jobs come here) runs now. */
		if (status == 0 && ran)
			status = bind_checkpoint_covered(cover, window);
	}

	/* The roots end in reverse order. */
	while (rooted != 0) {
		rooted--;
		slot = wb_vector_at(&children, rooted);
		vm_heap_remove_root(window->realm->heap, slot);
	}
	wb_vector_release(&children);

	/* Report a failure of the list or of a timer. */
	if (status != 0)
		return status;

	/* Succeeded: the frames' timers have run. */
	return 0;
}

/*
 * Moves the window's time, and the time of the frames nested in its
 * document, to now.  No timer runs and no script is called, so the work
 * that comes before the timers sees the time as it is.
 */
void
bind_window_advance_time(
	struct bind_window *window,
	double now)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;

	/* The window's own time; it only moves forward. */
	bind_window_set_time(window, now);

	/* The frames' documents, to the depth the timers go to. */
	if (window->document == NULL || window->context_depth >= 64U)
		return;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && !child->detached)
			bind_window_advance_time(child, window->now);
	}
}

/*
 * Tells the window, and the frames nested in its document, the size of the
 * screen in CSS pixels (bind_window_set_screen): the window's own is the
 * size given, a frame's is the same screen in the frame's own CSS pixels
 * (a frame laid out at a zoom has pixels of another size,
 * bind_window_inherit_screen).
 */
void
bind_window_set_screen_tree(
	struct bind_window *window,
	int width,
	int height)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;

	/* The window's own. */
	bind_window_set_screen(window, width, height);

	/* The frames' documents, to the depth the timers go to. */
	if (window->document == NULL || window->context_depth >= 64U)
		return;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && !child->detached) {
			bind_window_inherit_screen(child, window);
			bind_window_set_screen_tree(child, child->screen_width, child->screen_height);
		}
	}
}

/*
 * Tells the window, and the frames nested in its document, whether the
 * program's window is fullscreen (bind_window_set_window_fullscreen).
 */
void
bind_window_set_window_fullscreen_tree(
	struct bind_window *window,
	int fullscreen)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;

	/* The window's own. */
	bind_window_set_window_fullscreen(window, fullscreen);

	/* The frames' documents, to the depth the timers go to. */
	if (window->document == NULL || window->context_depth >= 64U)
		return;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && !child->detached)
			bind_window_set_window_fullscreen_tree(child, fullscreen);
	}
}

/*
 * Runs the timers due at the window's time, earliest first, each
 * followed by a microtask checkpoint.  Returns 0, or ENOMEM.
 */
int
bind_run_timers(
	struct bind_window *window)
{
	return bind_run_timers_covered(VM_COVER_NONE, window);
}

int
bind_run_timers_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct vm_cell *owner;
	int status;

	/* Parent-realm callbacks can remove the child's last connected reference. */
	owner = NULL;
	if (window->realm->managed) {
		owner = &window->realm->cell;
		status = vm_heap_add_root(window->realm->heap, &owner);
		if (status != 0)
			return status;
	}

	/* A change of the viewport comes first: the resize event and the media query lists' change events. */
	status = bind_viewport_steps(cover, window);
	if (status != 0) {
		if (owner != NULL)
			vm_heap_remove_root(window->realm->heap, &owner);
		return status;
	}

	/* The changes of the cookies cookieStore listens for. */
	status = bind_cookie_steps(window);
	if (status != 0) {
		if (owner != NULL)
			vm_heap_remove_root(window->realm->heap, &owner);
		return status;
	}

	/* The calls for the targets of FinalizationRegistry objects that died. */
	status = bind_finalization_steps(cover, window);
	if (status != 0) {
		if (owner != NULL)
			vm_heap_remove_root(window->realm->heap, &owner);
		return status;
	}

	/* The user's scrolls that settled have their scrollend in the next rendering update. */
	status = bind_scroll_settle(window);
	if (status != 0) {
		if (owner != NULL)
			vm_heap_remove_root(window->realm->heap, &owner);
		return status;
	}

	/* Keeps the child host alive across every timer callback and checkpoint. */
	status = timer_run_due(cover, window);
	if (status != 0) {
		if (owner != NULL)
			vm_heap_remove_root(window->realm->heap, &owner);
		return status;
	}

	/* The frames' timers come after the window's own, in the order the documents are nested. */
	if (window->context_depth < 64U) {
		status = timer_run_children(cover, window, NULL);
		if (status != 0) {
			if (owner != NULL)
				vm_heap_remove_root(window->realm->heap, &owner);
			return status;
		}
	}

	/* Releases the managed host root after the complete successful round. */
	if (owner != NULL)
		vm_heap_remove_root(window->realm->heap, &owner);

	/* Succeeded: the bounded round has no remaining due callback. */
	return 0;
}

/*
 * Runs the queued securitypolicyviolation event tasks of a window's style
 * elements and style sheets ahead of a sheet's load or error event, so that
 * violation observers see the violation before the element's error event.
 * The violations of other resources (an image the parser met before the script
 * that listens for them) and other timers stay queued for their own turn.
 *
 * Returns 0, or ENOMEM.
 */
int
bind_run_style_violations(
	struct bind_window *window)
{
	struct vm_cell *owner;
	struct bind_timer *queued;
	struct bind_timer timer;
	vm_value hook;
	uint64_t limit;
	void *unit;
	size_t index;
	size_t best;
	int found;
	size_t mark;
	int status;

	/* Detached windows or windows without a violation hook or queued timers have nothing to run. */
	if (window == NULL || window->detached || window->violation_hook == NULL || window->timers.count == 0U)
		return 0;

	/* Keeps a managed child realm alive while callbacks run. */
	owner = NULL;
	if (window->realm->managed) {
		owner = &window->realm->cell;
		status = vm_heap_add_root(window->realm->heap, &owner);
		if (status != 0)
			return status;
	}

	/* Pins the callback and arguments taken off the queue across collection. */
	mark = vm_pin_enter(window->realm->heap);
	timer.callback = VM_VALUE_UNDEFINED;
	timer.arguments = VM_VALUE_UNDEFINED;
	vm_pin_local(window->realm->heap, &timer.arguments);
	vm_pin_local(window->realm->heap, &timer.callback);

	/* Runs only style violation tasks that were queued before this flush, in sequence order. */
	limit = window->next_sequence;
	status = 0;
	for (;;) {
		if (window->detached || window->scope_closed || window->violation_hook == NULL)
			break;
		hook = vm_value_cell(window->violation_hook);
		found = 0;
		best = 0U;
		for (index = 0; index < window->timers.count; index++) {
			queued = wb_vector_at(&window->timers, index);
			if (queued->id != 0U || queued->animation || queued->callback != hook || !queued->style_violation)
				continue;
			if (queued->sequence >= limit)
				continue;
			if (!found || queued->sequence < ((const struct bind_timer *)wb_vector_at(&window->timers, best))->sequence) {
				best = index;
				found = 1;
			}
		}
		if (!found)
			break;

		/* Takes the earliest violation task off the queue and dispatches it in its own unit of work. */
		timer = *(const struct bind_timer *)wb_vector_at(&window->timers, best);
		timer_remove(window, best);
		unit = bind_unit_begin(window, 0);
		status = timer_run(VM_COVER_NONE, window, &timer);
		bind_unit_end(unit);
		if (status != 0)
			break;
	}

	/* Releases the pinned values and managed host root. */
	vm_pin_leave(window->realm->heap, mark);
	if (owner != NULL)
		vm_heap_remove_root(window->realm->heap, &owner);

	/* Propagates a callback or allocation failure. */
	if (status != 0)
		return status;

	/* Succeeded: all queued style violation tasks ran before the caller's event. */
	return 0;
}

/* The bucket of a timer's number: the numbers of a kind come one after the other, so each kind has its own first bucket. */
static uint32_t *
timer_bucket(
	const struct bind_window *window,
	uint32_t id,
	int own,
	int animation)
{
	size_t kind;

	kind = (own ? 2U : 0U) + (animation ? 1U : 0U);
	return &window->timer_buckets[(id + kind * (window->timer_bucket_count / 4U)) & (window->timer_bucket_count - 1U)];
}

/* What names the place of a numbered timer in its bucket: the bucket, or the next of the timer before it. */
static uint32_t *
timer_link(
	struct bind_window *window,
	size_t index)
{
	struct bind_timer *timer;
	uint32_t *link;

	timer = wb_vector_at(&window->timers, index);
	link = timer_bucket(window, timer->id, timer->own, timer->animation);
	while (*link != index + 1U) {
		timer = wb_vector_at(&window->timers, *link - 1U);
		link = &timer->next;
	}
	return link;
}

/* Puts every numbered timer in its bucket again, after the buckets changed (none, with no timers). */
static void
timer_index(
	struct bind_window *window)
{
	struct bind_timer *timer;
	uint32_t *bucket;
	size_t index;

	if (window->timer_bucket_count == 0U)
		return;
	memset(window->timer_buckets, 0, window->timer_bucket_count * sizeof(*window->timer_buckets));
	for (index = 0; index < window->timers.count; index++) {
		timer = wb_vector_at(&window->timers, index);
		if (timer->id == 0U)
			continue;
		bucket = timer_bucket(window, timer->id, timer->own, timer->animation);
		timer->next = *bucket;
		*bucket = (uint32_t)(index + 1U);
	}
}

/* Whether a timer runs before another: the one due earlier, and the older one of those due at the same time. */
static int
timer_before(
	const struct bind_timer *first,
	const struct bind_timer *second)
{
	if (first->due != second->due)
		return first->due < second->due;
	return first->sequence < second->sequence;
}

/* Moves the timer at a place of the queue to another, which no timer has, with what names its place in its bucket. */
static void
timer_move(
	struct bind_window *window,
	size_t to,
	size_t from)
{
	const struct bind_timer *timer;

	timer = wb_vector_at(&window->timers, from);
	if (timer->id != 0U)
		*timer_link(window, from) = (uint32_t)(to + 1U);
	*(struct bind_timer *)wb_vector_at(&window->timers, to) = *timer;
}

/* Puts a timer in the queue, which has the place at index free, in its order, and a numbered one in its bucket; the timers between the two places move. */
static void
timer_place(
	struct bind_window *window,
	size_t index,
	const struct bind_timer *timer)
{
	struct bind_timer *queued;
	uint32_t *bucket;
	size_t next;

	/* Up, past those that run after it. */
	while (index != 0 && timer_before(timer, wb_vector_at(&window->timers, (index - 1U) / 2U))) {
		timer_move(window, index, (index - 1U) / 2U);
		index = (index - 1U) / 2U;
	}

	/* Down, past those that run before it (none when it went up). */
	for (;;) {
		next = 2U * index + 1U;
		if (next >= window->timers.count)
			break;
		if (next + 1U < window->timers.count && timer_before(wb_vector_at(&window->timers, next + 1U), wb_vector_at(&window->timers, next)))
			next++;
		if (!timer_before(wb_vector_at(&window->timers, next), timer))
			break;
		timer_move(window, index, next);
		index = next;
	}

	/* The timer, the first of its bucket. */
	queued = wb_vector_at(&window->timers, index);
	*queued = *timer;
	if (queued->id == 0U)
		return;
	bucket = timer_bucket(window, queued->id, queued->own, queued->animation);
	queued->next = *bucket;
	*bucket = (uint32_t)(index + 1U);
}

/* Puts the timer at a place, whose due time or sequence changed, in its order again. */
static void
timer_replace(
	struct bind_window *window,
	size_t index)
{
	struct bind_timer timer;

	timer = *(const struct bind_timer *)wb_vector_at(&window->timers, index);
	if (timer.id != 0U)
		*timer_link(window, index) = timer.next;
	timer_place(window, index, &timer);
}

/*
 * Reports the time a timer runs at.  It is the time it is due, except in a window that is not seen: there an animation
 * frame does not run (no time: HUGE_VAL), and a timer of a page's script runs at the next multiple of TIMER_HIDDEN_PERIOD
 * unless the page's media plays sound.  The next due time (bind_next_timer) and the running of timers use this same time.
 * It is never before the timer's due time.
 */
static double
timer_effective_due(
	const struct bind_window *window,
	const struct bind_timer *timer)
{
	double periods;
	int sounding;

	/* A window that is seen runs every timer on time. */
	if (!window->background)
		return timer->due;

	/* No frame is drawn: an animation frame waits until the window is seen. */
	if (timer->animation)
		return HUGE_VAL;

	/* The browser's own timers and the engine's own tasks are not slowed. */
	if (!timer->script)
		return timer->due;

	/* Nor are the timers of a page whose media is heard (its player keeps time with them). */
	sounding = 0;
	if (window->host.sounding != NULL)
		sounding = window->host.sounding(window->host.context);
	if (sounding)
		return timer->due;

	/* The next multiple of the period. */
	periods = ceil(timer->due / TIMER_HIDDEN_PERIOD);
	return periods * TIMER_HIDDEN_PERIOD;
}

/*
 * Finds the first timer, in the order they run, of those at a place of the queue and after it (index) that are due by a
 * time (timer_effective_due), made before a limit and wait for no present, when it comes before the one found so far
 * (first; the count of the timers for none).  Only the timers before it, which wait, are too new or are put off, are
 * looked at with it.
 */
static void
timer_first(
	const struct bind_window *window,
	size_t index,
	double until,
	uint64_t limit,
	size_t *first)
{
	const struct bind_timer *timer;
	double effective;

	if (index >= window->timers.count)
		return;
	timer = wb_vector_at(&window->timers, index);
	if (timer->due > until)
		return;
	if (*first < window->timers.count && !timer_before(timer, wb_vector_at(&window->timers, *first)))
		return;

	/* A timer put off past the time is passed over, not the ones after it (which may run). */
	effective = timer_effective_due(window, timer);
	if (timer->sequence < limit && effective <= until && !timer_waits_frame(window, timer)) {
		*first = index;
		return;
	}
	timer_first(window, 2U * index + 1U, until, limit, first);
	timer_first(window, 2U * index + 2U, until, limit, first);
}

/* Adds a timer to the queue and a numbered one to its bucket, the buckets growing with the timers.  Returns 0, or ENOMEM (nothing is added). */
int
bind_timer_push(
	struct bind_window *window,
	const struct bind_timer *timer)
{
	uint32_t *buckets;
	size_t count;
	int status;

	/* The buckets are as many as the timers, or more. */
	if (window->timers.count >= window->timer_bucket_count) {
		count = window->timer_bucket_count != 0U ? window->timer_bucket_count : TIMER_BUCKETS_MIN;
		while (count <= window->timers.count)
			count *= 2U;
		buckets = realloc(window->timer_buckets, count * sizeof(*buckets));
		if (buckets == NULL)
			return ENOMEM;
		window->timer_buckets = buckets;
		window->timer_bucket_count = count;
		timer_index(window);
	}

	/* The last place, from where it goes to its own. */
	status = wb_vector_push(&window->timers, timer);
	if (status != 0)
		return status;

	/* Its callback and arguments may be young: the next copy has to visit them. */
	window->timers_settled = 0;
	timer_place(window, window->timers.count - 1U, timer);
	return 0;
}

/* Takes the timer at a place off the queue and its bucket; the last timer fills the place, and goes from there to its own. */
static void
timer_remove(
	struct bind_window *window,
	size_t index)
{
	const struct bind_timer *timer;
	struct bind_timer last;
	size_t end;

	timer = wb_vector_at(&window->timers, index);
	if (timer->id != 0U)
		*timer_link(window, index) = timer->next;
	end = window->timers.count - 1U;
	last = *(const struct bind_timer *)wb_vector_at(&window->timers, end);
	if (index != end && last.id != 0U)
		*timer_link(window, end) = last.next;
	wb_vector_pop(&window->timers);
	if (index != end)
		timer_place(window, index, &last);
}

/* Drops every timer of a window (none runs any more). */
void
bind_timers_drop(
	struct bind_window *window)
{
	window->timers.count = 0;
	timer_index(window);
}

/*
 * Visits the callbacks and arguments of a window's timers.
 *
 * A page may have a very large number of timers waiting, and the young cells
 * are copied at the end of every callback.  A copy moves young cells alone, and
 * a cell that is not young never becomes so again: once a copy has found that
 * no timer refers to a young cell (timers_settled), the next ones have nothing
 * to do with the queue.  Two things may put a young cell in it after that:
 *
 * - a timer that joins it, which bind_timer_push notes.  It is the only place
 *   that stores a callback or an argument there: the others move whole timers
 *   within the queue or take them off;
 * - a marking of all the cells, which gives a slot that refers to a replaced
 *   object the one in use, and that may be a young one.
 *
 * So any walk but a copy visits every timer, and a marking leaves the queue to
 * be visited by the next copy.
 */
void
bind_timers_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct bind_timer *timer;
	size_t index;
	int copying;
	int checking;
	int young;

	/* Whether the walk is a copy of the young cells, or a check, which changes nothing (the older heap has no copy that leaves anything out). */
	copying = 0;
	checking = 0;
#if VM_HEAP_NEW
	copying = heap_space_of(heap)->visitor->phase == HEAP_PHASE_COPY;
	checking = heap_space_of(heap)->visitor->phase == HEAP_PHASE_CHECK;
#endif

	/* Each timer's callback and arguments. */
	young = 0;
	for (index = 0; index < window->timers.count && !(copying && window->timers_settled); index++) {
		timer = wb_vector_at(&window->timers, index);
#if VM_HEAP_NEW
		/* A copy has nothing to do with one that refers to no young cell (a realm never is one). */
		if (copying && !vm_value_is_young(heap, timer->callback) && !vm_value_is_young(heap, timer->arguments))
			continue;
#endif

		/* The stored timer owns both callback and argument values until removal. */
		vm_heap_visit_value(heap, &timer->callback);
		vm_heap_visit_value(heap, &timer->arguments);
		if (timer->incumbent != NULL && timer->incumbent->managed)
			vm_heap_mark(heap, &timer->incumbent->cell);

#if VM_HEAP_NEW
		/* The copy may have left them young, for the next one to move again. */
		if (vm_value_is_young(heap, timer->callback) || vm_value_is_young(heap, timer->arguments))
			young = 1;
#endif
	}

	/* The copies after this one leave the queue out when it refers to no young cell any more. */
	if (!checking)
		window->timers_settled = copying && !young;

	/* The callbacks of the rendering update that is running. */
	for (index = 0; index < window->frame_callbacks.count; index++) {
		timer = wb_vector_at(&window->frame_callbacks, index);
		vm_heap_visit_value(heap, &timer->callback);
		if (timer->incumbent != NULL && timer->incumbent->managed)
			vm_heap_mark(heap, &timer->incumbent->cell);
	}

	/* Succeeded: every queued timer participates in this collection. */
	return;
}

/*
 * Calls a function (or runs a string as a script) once after a delay and
 * reports the timer's number (setTimeout).
 */
int
bind_set_timeout(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The handler is required. */
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'setTimeout' on 'Window': 1 argument required, but only 0 present.");

	/* A timer that runs once. */
	status = timer_add(realm, args, count, 0U, result);
	if (status != 0)
		return status;

	/* Succeeded: the timer's number is reported. */
	return 0;
}

/*
 * Calls a function (or runs a string as a script) every period and
 * reports the timer's number (setInterval).
 */
int
bind_set_interval(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The handler is required. */
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'setInterval' on 'Window': 1 argument required, but only 0 present.");

	/* A timer that repeats. */
	status = timer_add(realm, args, count, BIND_TIMER_REPEAT, result);
	if (status != 0)
		return status;

	/* Succeeded: the timer's number is reported. */
	return 0;
}

/*
 * Cancels a timer by its number (clearTimeout and clearInterval share the
 * numbers; animation frames have their own); an unknown number is ignored.
 */
int
bind_clear_timer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	return timer_clear(realm, args, count, 0, 0);
}

/*
 * Calls a function once after a delay for the browser's own scripts and
 * reports the timer's number, one of its own that only clearOwnTimer
 * knows (setOwnTimer(f, delay)).
 */
int
bind_set_own_timer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	if (!vm_value_is_callable(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "setOwnTimer: the callback is not a function.");
	return timer_add(realm, args, count, BIND_TIMER_OWN, result);
}

/*
 * Like setOwnTimer, for what is a page's work (an idle callback, the events
 * of an animation or a transition, a signal's time limit): its number is one
 * of the browser's own, and while the window is not seen it is put off as
 * the page's timers are (setOwnPageTimer(f, delay)).
 */
int
bind_set_own_page_timer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	if (!vm_value_is_callable(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "setOwnPageTimer: the callback is not a function.");
	return timer_add(realm, args, count, BIND_TIMER_OWN | TIMER_SCRIPT, result);
}

/* Cancels a timer of the browser's own scripts by its number (clearOwnTimer(id)); an unknown number is ignored. */
int
bind_clear_own_timer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	return timer_clear(realm, args, count, 1, 0);
}

/*
 * Cancels the page's timer (own: 0) or the browser's own one (1), or the page's animation frame
 * (animation: 1), with the number of the first argument.
 */
static int
timer_clear(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int own,
	int animation)
{
	struct bind_window *window;
	uint32_t id;
	int status;

	/*
	 * The number is a WebIDL long: truncated and wrapped modulo 2^32
	 * (ToInt32), NaN and the infinities becoming 0. The identifiers are
	 * compared as the same 32 bits.
	 */
	window = bind_window_of(realm);
	status = vm_to_uint32(realm, js_argument(args, count, 0), &id);
	if (status != 0)
		return status;

	/* Succeeded: no timer has the number. */
	timer_drop(window, id, own, animation);
	return 0;
}

/* Stops a timer of the browser's own scripts by its number; an unknown number is ignored. */
void
bind_timer_stop(
	struct vm_realm *realm,
	uint32_t id)
{
	struct bind_window *window;

	/* The timers of the realm's window. */
	window = bind_window_of(realm);
	timer_drop(window, id, 1, 0);
}

/* Takes away the timer of a number and a kind (timer_clear); an unknown number is ignored. */
static void
timer_drop(
	struct bind_window *window,
	uint32_t id,
	int own,
	int animation)
{
	struct bind_timer *timer;
	uint32_t place;
	size_t index;

	/* No timer has the number 0. */
	if (id == 0)
		return;

	/* A callback of the rendering update that is running is cancelled too (it stays in its place, empty). */
	for (index = 0; animation && index < window->frame_callbacks.count; index++) {
		timer = wb_vector_at(&window->frame_callbacks, index);
		if (timer->id == id && timer->own == own)
			timer->callback = VM_VALUE_EMPTY;
	}

	/* The timer with it goes: the one of the number and the kind among those of its bucket. */
	place = window->timer_bucket_count != 0U ? *timer_bucket(window, id, own, animation) : 0U;
	while (place != 0U) {
		timer = wb_vector_at(&window->timers, place - 1U);
		if (timer->id == id && timer->own == own && timer->animation == animation) {
			timer_remove(window, place - 1U);
			break;
		}
		place = timer->next;
	}
}

/*
 * Calls a function with the time at the next animation frame and reports
 * its number (requestAnimationFrame).
 */
int
bind_request_animation_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	return timer_frame_add(realm, args, count, 0, result);
}

/*
 * Calls a function with the time at the next animation frame for the
 * browser's own scripts and reports its number, one of its own that the
 * page's cancelAnimationFrame does not reach (setOwnAnimationFrame(f)).
 */
int
bind_set_own_animation_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	if (!vm_value_is_callable(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "setOwnAnimationFrame: the callback is not a function.");
	return timer_frame_add(realm, args, count, 1, result);
}

/* Queues an animation frame of the page (own: 0) or of the browser's own scripts (1) and reports its number. */
static int
timer_frame_add(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int own,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_timer timer;
	vm_value callback;
	int callable;
	int status;

	/* The callback must be a function. */
	window = bind_window_of(realm);
	callback = js_argument(args, count, 0);
	callable = vm_value_is_callable(callback);
	if (!callable) {
		status = vm_throw_type_error(realm, "Failed to execute 'requestAnimationFrame': The callback provided as parameter 1 is not a function.");
		if (status != 0)
			return status;

		/* Succeeded: the invalid callback refusal follows the existing throw contract. */
		return 0;
	}

	/* A timer one frame away that passes the time. */
	memset(&timer, 0, sizeof(timer));
	timer.id = own ? window->next_own_animation_id : window->next_animation_id;
	timer.own = own;
	timer.animation = 1;
	timer_frame_set(window, &timer);
	timer.sequence = window->next_sequence;
	timer.callback = callback;
	timer.arguments = VM_VALUE_UNDEFINED;
	timer.incumbent = vm_incumbent_realm(realm->heap);

	/* Registers the completed animation timer before consuming its sequence numbers. */
	status = bind_timer_push(window, &timer);
	if (status != 0)
		return status;

	/* Only successful queue publication advances the next identifiers. */
	if (own)
		window->next_own_animation_id++;
	else
		window->next_animation_id++;
	window->next_sequence++;

	/* Succeeded: the number is reported. */
	*result = vm_value_number((double)timer.id);

	/* Succeeded: the published animation timer has a script-visible identifier. */
	return 0;
}

/* Cancels an animation frame by its number (cancelAnimationFrame); an unknown number is ignored. */
int
bind_cancel_animation_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	return timer_clear(realm, args, count, 0, 1);
}

/*
 * The window of the page whose rendering updates a window's come with: the outermost one of the frames around it (the
 * window itself for one that is no frame's).  The threads of the frames hold the agent in turn, so one reads another's.
 */
static struct bind_window *
timer_frame_root(
	struct bind_window *window)
{
	struct bind_window *root;
	struct bind_window *parent;

	/* Up while there is a frame around. */
	root = window;
	for (parent = bind_window_frame_parent(root); parent != NULL; parent = bind_window_frame_parent(root))
		root = parent;

	/* Succeeded: the window whose updates the window's join. */
	return root;
}

/*
 * Says when an animation frame is due: one frame after the last rendering update, or, where frames are presented, as soon as
 * the next present comes.  A frame asked for when a frame's time has passed with no update (the page was idle) is due at once,
 * as the frame that time missed, so that what began in the task that asked for it (a transition, an animation) starts at the
 * time it began and not a frame later; so is the first frame of a document that has had no update yet, also where frames are
 * presented (the first present follows a frame committed with no update, and what the document's first task began would start
 * only then).  A frame's document is updated with its page's, so the same holds for it, with the later of its own last update
 * and its page's.
 */
static void
timer_frame_set(
	struct bind_window *window,
	struct bind_timer *timer)
{
	struct bind_window *root;
	uint64_t presented;
	double last;
	int counted;
	int once;
	int drawn;

	/* The page's window, whose updates a frame's come with. */
	root = timer_frame_root(window);

	/* The later of the last updates of the window and of the one it shares them with. */
	once = window->rendered_once || root->rendered_once;
	last = window->rendered_at;
	if (root->rendered_once && (!window->rendered_once || root->rendered_at > last))
		last = root->rendered_at;

	/* One frame after the last update, and not before now; now when no update has run. */
	timer->due = last + TIMER_FRAME;
	if (timer->due < window->now || !once)
		timer->due = window->now;

	/*
	 * Where frames are presented, the next present instead: due as soon as it comes.  When the last present came after the
	 * last update (none has run since), that present's update is still to run: now.  A document with no update yet waits for
	 * no present: its first update runs now, before the first present.
	 */
	counted = 0;
	presented = 0;
	if (window->host.frame_count != NULL)
		counted = window->host.frame_count(window->host.context, &presented);
	if (counted) {
		drawn = (window->rendered_known && window->rendered_present >= presented) || (root->rendered_known && root->rendered_present >= presented);
		timer->frame = presented + 1U;
		if (presented >= 1U && !drawn)
			timer->frame = presented;
		if (!once)
			timer->frame = 0U;
		timer->due = window->now;
	}

	/* Succeeded: the frame's due time. */
	return;
}

/*
 * Asks for a rendering update when none is asked for: a frame without a callback is queued the way
 * requestAnimationFrame queues one, so the update comes with the next frame (and its present) even when
 * the page asks for no animation frame.
 */
int
bind_rendering_request(
	struct bind_window *window)
{
	struct bind_timer timer;
	int status;

	/* Asked for already, or nothing runs in a retired window. */
	if (window->rendering_requested || window->detached)
		return 0;

	/* Private identifier zero cannot be canceled by the public positive-id timer API. */
	memset(&timer, 0, sizeof(timer));
	timer.id = 0U;
	timer.animation = 1;
	timer_frame_set(window, &timer);
	timer.sequence = window->next_sequence;
	timer.callback = VM_VALUE_EMPTY;
	timer.arguments = VM_VALUE_UNDEFINED;
	status = bind_timer_push(window, &timer);
	if (status != 0)
		return status;
	window->next_sequence++;
	window->rendering_requested = 1;

	/* Succeeded: the next frame updates the rendering. */
	return 0;
}

/* Holds the document's pagereveal until its view shows it (bind_window_reveal_show). */
void
bind_window_reveal_hold(
	struct bind_window *window)
{
	window->reveal_held = 1;
}

/*
 * The view shows the page (or a frame's document has loaded): the pagereveal
 * that is due fires at the next rendering update, which is asked for when
 * something would hear it; else it has passed.
 */
void
bind_window_reveal_show(
	struct bind_window *window)
{
	int listens;

	window->reveal_held = 0;
	if (!window->reveal_due || window->hidden)
		return;

	/* Nothing hears it: a listener added later gets none.  A view transition carried here is revealed all the same. */
	listens = bind_window_listens(window, "pagereveal") || window->reveal_transition;
	if (!listens) {
		window->reveal_due = 0;
		return;
	}
	(void)bind_rendering_request(window);
}

/* The document becomes visible: a pagereveal that waited for that gets its rendering update. */
void
bind_window_reveal_request(
	struct bind_window *window)
{
	int listens;

	if (!window->reveal_due || window->reveal_held || window->hidden)
		return;
	listens = bind_window_listens(window, "pagereveal") || window->reveal_transition;
	if (listens)
		(void)bind_rendering_request(window);
}

/* The document has a view transition carried to it: its first rendering update runs, and asks the host. */
void
bind_window_reveal_transition(
	struct bind_window *window)
{
	window->reveal_transition = 1;
}

/* The page comes back out of the back/forward cache: its pagereveal is due again. */
void
bind_window_reveal_arm(
	struct bind_window *window)
{
	window->reveal_due = 1;
}

/*
 * Nonzero broken: a shown view transition cannot go on, and the next rendering
 * update has the script side skip it.  0: the transition has ended, so that
 * what was due for it does not skip the one after it.
 */
void
bind_window_view_transition_break(
	struct bind_window *window,
	int broken)
{
	window->transition_break_due = broken;
	if (broken)
		(void)bind_rendering_request(window);
}

/*
 * Asks for a rendering update for a scroll: as bind_rendering_request does, but when no update has run since the
 * last present the update is due at once instead of with the next present, so that what the scroll brought into
 * view (the IntersectionObservers' entries) is not held for a frame.  Still one update for each present.
 */
int
bind_rendering_request_prompt(
	struct bind_window *window)
{
	struct bind_timer *timer;
	uint64_t presented;
	size_t index;
	int counted;
	int status;

	/* Asked for as usual. */
	status = bind_rendering_request(window);
	if (status != 0 || window->detached)
		return status;

	/* A child document's update comes after its parent's (its layout is measured there), with the present. */
	if (bind_window_frame_parent(window) != NULL)
		return 0;

	/* Only where frames are counted, after the first present, and when this present has had no update yet. */
	counted = 0;
	presented = 0;
	if (window->host.frame_count != NULL)
		counted = window->host.frame_count(window->host.context, &presented);
	if (!counted || presented < 1U)
		return 0;
	if (window->rendered_known && window->rendered_present >= presented)
		return 0;

	/*
	 * The update's own frame is due now, and the update takes the animation frame callbacks that wait for the next present
	 * too (also those asked for before it runs), before the observers, as an update does.
	 */
	for (index = 0; index < window->timers.count; index++) {
		timer = wb_vector_at(&window->timers, index);
		if (timer->id != 0U || !timer->animation || timer->callback != VM_VALUE_EMPTY || timer->frame == 0U)
			continue;
		timer->frame = presented;
		timer->due = window->now;
		timer_replace(window, index);
		window->prompted = 1;
		window->prompted_present = presented;
		break;
	}

	/* Succeeded: the update runs in the next round of the timers. */
	return 0;
}

/* Asks the document's Content-Security-Policies whether a string may be made into code by a timer; a report-only policy reports and allows it. */
static int
timer_string_allowed(
	struct bind_window *window,
	vm_value code,
	int *allowed)
{
	struct bind_csp_request request;
	struct wb_units source;
	int status;

	/* The string's text is what the report quotes. */
	wb_units_init(&source);
	status = vm_text_append_units(vm_text_of(code), &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}

	/* The check of a string made into code. */
	*allowed = 1;
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_EVAL;
	request.text = source.data;
	request.text_length = source.length;
	status = bind_csp_check(window, &request, allowed, NULL);
	wb_units_release(&source);

	/* Succeeded or failed: the verdict is in the caller's flag. */
	return status;
}

/* Adds a timer of setTimeout or setInterval from their arguments (handler, delay, arguments...). */
static int
timer_add(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned flags,
	vm_value *result)
{
	const struct bind_trusted_sink *sink;
	struct bind_window *window;
	vm_value callback;
	vm_value arguments;
	vm_value delay_argument;
	vm_value code_value;
	double delay;
	uint32_t id;
	int callable;
	int is_code;
	int allowed;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &arguments);
	vm_pin_local(realm->heap, &callback);

	/* The handler: a function, or a string to run as a script. */
	window = bind_window_of(realm);
	callback = js_argument(args, count, 0);
	callable = vm_value_is_callable(callback);
	if (!callable) {
		/* A document that requires TrustedScript judges the string first; its default policy may run script. */
		sink = &timer_timeout_script;
		if ((flags & BIND_TIMER_REPEAT) != 0U)
			sink = &timer_interval_script;
		status = bind_trusted_apply(realm, window->document, sink, &callback);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		window = bind_window_of(realm);
		if (window == NULL) {
			*result = vm_value_number(0.0);
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* A TrustedScript gives its code as it is; anything else is converted. */
		code_value = VM_VALUE_UNDEFINED;
		is_code = bind_trusted_code(realm, callback, &code_value);
		if (is_code) {
			callback = code_value;
		} else {
			status = vm_value_to_string(realm, callback, &callback);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}

		/* A policy that does not allow 'unsafe-eval' keeps a string from becoming a timer: its number is given, and nothing is queued. */
		status = timer_string_allowed(window, callback, &allowed);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!allowed) {
			*result = vm_value_number((double)window->next_timer_id);
			window->next_timer_id++;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* The delay: a number of milliseconds, zero when it is not one or is negative. */
	delay_argument = js_argument(args, count, 1);
	status = vm_to_number(realm, delay_argument, &delay);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The arguments after the delay, passed on to the function. */
	arguments = VM_VALUE_UNDEFINED;
	if (count > 2U) {
		status = js_builtin_array(realm, args + 2, count - 2U, &arguments);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The timer: a page's (not the browser's own) may be put off while the page is not seen. */
	if ((flags & BIND_TIMER_OWN) == 0U)
		flags |= TIMER_SCRIPT;
	status = timer_queue(realm, callback, arguments, delay, flags, &id);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the number is reported. */
	*result = vm_value_number((double)id);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Starts a timer that calls a function with no arguments.
 *
 * callback is a function, never a string: a string is a script that the
 * page's policy may not allow, and only timer_add asks the policy.  delay is
 * in milliseconds.  flags: BIND_TIMER_OWN, BIND_TIMER_REPEAT.
 *
 * Returns 0, or ENOMEM (no timer is started).
 */
int
bind_timer_start(
	struct vm_realm *realm,
	vm_value callback,
	double delay,
	unsigned flags)
{
	uint32_t id;
	int status;

	/* A string would run without the page's policy being asked. */
	assert(vm_value_is_callable(callback));

	/* The timer. */
	status = timer_queue(realm, callback, VM_VALUE_UNDEFINED, delay, flags, &id);
	if (status != 0)
		return status;

	/* Succeeded: the timer is in the queue. */
	return 0;
}

/*
 * Queues a timer with a callback and the array of its arguments (undefined
 * for none) and gives its number.  Nothing here allocates in the heap, so the
 * two values need no pin.
 */
static int
timer_queue(
	struct vm_realm *realm,
	vm_value callback,
	vm_value arguments,
	double delay,
	unsigned flags,
	uint32_t *id)
{
	struct bind_window *window;
	struct bind_timer timer;
	int status;

	/* Negative and NaN delays use zero. */
	if (!(delay > 0.0))
		delay = 0.0;

	/* Caps a large positive delay at the established signed timer range. */
	if (delay > 2147483647.0)
		delay = 2147483647.0;

	/* The timer. */
	window = bind_window_of(realm);
	memset(&timer, 0, sizeof(timer));
	timer.own = (flags & BIND_TIMER_OWN) != 0U;
	timer.repeat = (flags & BIND_TIMER_REPEAT) != 0U;
	timer.script = (flags & TIMER_SCRIPT) != 0U;
	timer.id = timer.own ? window->next_own_timer_id : window->next_timer_id;
	timer.due = bind_window_current_time(window) + delay;
	if ((flags & BIND_TIMER_FRONT) != 0U)
		timer.due = 0.0;
	timer.interval = delay;

	/* Repeating timers retain the established minimum period. */
	if (timer.interval < TIMER_MIN_INTERVAL)
		timer.interval = TIMER_MIN_INTERVAL;

	/* Completes the queued callback identity and its saved arguments. */
	timer.sequence = window->next_sequence;
	timer.callback = callback;
	timer.arguments = arguments;
	timer.incumbent = vm_incumbent_realm(realm->heap);

	/* Publishes the completed timer before consuming its identifiers. */
	status = bind_timer_push(window, &timer);
	if (status != 0)
		return status;

	/* Only successful queue publication advances the next identifiers. */
	if (timer.own)
		window->next_own_timer_id++;
	else
		window->next_timer_id++;
	window->next_sequence++;
	*id = timer.id;

	/* Succeeded: the published timeout or interval has its original identifier. */
	return 0;
}

/* Runs the finite due-timer round while its public caller retains the host. */
static int
timer_run_due(
	struct vm_cover cover,
	struct bind_window *window)
{
	const struct bind_task *task;
	struct bind_timer *queued;
	struct bind_timer timer;
	uint64_t limit;
	uint64_t sequence;
	uint32_t rank;
	int64_t started;
	void *unit;
	size_t index;
	int found;
	int task_first;
	int ran_other;
	int waits;
	int yield;
	size_t mark;
	int status;

	/* Detached contexts cannot deliver callbacks, including newly queued timers and tasks. */
	if (window->detached) {
		bind_timers_drop(window);
		bind_scheduler_drop(window);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &timer.arguments);
	vm_pin_local(window->realm->heap, &timer.callback);

	/* Only the timers and the user-visible tasks made before this round run in it. */
	limit = window->next_sequence;
	started = wb_stats_now_us();
	ran_other = 0;

	/*
	 * A task ahead of every timer would keep a due rendering update waiting for as long as such tasks are queued, so
	 * that update goes first in the round: a page's frames are drawn between its tasks.
	 */
	found = 0;
	task = bind_scheduler_first(window);
	if (task != NULL && task->rank > BIND_TASK_RANK_VISIBLE)
		found = timer_find_frame(window, limit, &index);
	if (found) {
		timer = *(const struct bind_timer *)wb_vector_at(&window->timers, index);
		timer_remove(window, index);
		ran_other = 1;
		status = timer_run_frame(cover, window, limit, &timer);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The round: the first of the timers and of the scheduled tasks, one unit of work at a time. */
	for (;;) {
		/* A worker that closed itself runs no more tasks. */
		if (window->scope_closed)
			break;

		/* The first due timer of this round's original generation, against the first scheduled task. */
		found = timer_find_due(window, limit, &index);
		task = bind_scheduler_first(window);
		task_first = 0;
		if (task != NULL)
			task_first = timer_task_first(window, task, found, index, limit, ran_other);

		/* The scheduled task, a unit of work of its own (a task of the event loop). */
		if (task_first) {
			rank = task->rank;
			sequence = window->next_sequence;
			unit = bind_unit_begin(window, 0);
			status = bind_scheduler_run_covered(cover, window);
			bind_unit_end(unit);
			if (status != 0)
				return vm_pin_return(window->realm->heap, mark, status);

			/* A background task that queued something (a timer or a task) ends the round, so what it queued comes first. */
			if (rank >= BIND_TASK_RANK_VISIBLE)
				ran_other = 1;
			else if (window->next_sequence != sequence)
				break;
		} else {
			/* Nothing of this round is left. */
			if (!found)
				break;
			ran_other = 1;

			/* An interval stays for its next period (as the newest timer); a timeout goes. */
			queued = wb_vector_at(&window->timers, index);
			timer = *queued;
			if (timer.repeat) {
				queued->due = window->now + timer.interval;
				queued->sequence = window->next_sequence;
				window->next_sequence++;
				timer_replace(window, index);
			} else {
				timer_remove(window, index);
			}

			/* An animation frame starts the rendering update (the timer was taken off the queue as the update's first). */
			if (timer.animation) {
				status = timer_run_frame(cover, window, limit, &timer);
				if (status != 0)
					return vm_pin_return(window->realm->heap, mark, status);
				continue;
			}

			/* The callback, with its checkpoint: a unit of work of its own (a task of the event loop). */
			unit = bind_unit_begin(window, 0);
			status = timer_run(cover, window, &timer);
			bind_unit_end(unit);
			if (status != 0)
				return vm_pin_return(window->realm->heap, mark, status);
		}

		/*
		 * A round that ran long ends here when a task waits, or an input or a frame does: what is left, in its
		 * order, runs in the next round.
		 */
		if (wb_stats_now_us() - started > TIMER_ROUND_BUDGET_US) {
			waits = bind_scheduler_waits(window);
			if (waits)
				break;
			yield = 0;
			if (window->host.yield != NULL)
				yield = window->host.yield(window->host.context);
			if (yield)
				break;
		}
	}

	/* Succeeded: nothing of the round is due. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Whether the first scheduled task of the window runs now, ahead of the
 * first due timer of the round (found, at index), rather than the timer.
 */
static int
timer_task_first(
	const struct bind_window *window,
	const struct bind_task *task,
	int found,
	size_t index,
	uint64_t limit,
	int ran_other)
{
	const struct bind_timer *timer;

	/* A continuation of a user-visible task and a user-blocking task run ahead of every timer, however new. */
	if (task->rank > BIND_TASK_RANK_VISIBLE)
		return 1;

	/* A user-visible task shares the timers' order: made before the round, and before the first due timer. */
	if (task->rank == BIND_TASK_RANK_VISIBLE) {
		if (task->sequence >= limit)
			return 0;
		if (!found)
			return 1;
		timer = wb_vector_at(&window->timers, index);
		if (task->due != timer->due)
			return task->due < timer->due;
		return task->sequence < timer->sequence;
	}

	/* A background task runs only in a round that has nothing else to run. */
	if (found)
		return 0;
	if (ran_other)
		return 0;

	/* Succeeded: nothing else waits, so the background task's turn has come. */
	return 1;
}

/*
 * Finds the oldest due animation frame of the round that waits for no present: the start of a rendering update.
 */
static int
timer_find_frame(
	const struct bind_window *window,
	uint64_t limit,
	size_t *index)
{
	const struct bind_timer *timer;
	const struct bind_timer *best;
	double effective;
	size_t walk;
	int waits;
	int before;

	/* Each animation frame that could run now. */
	best = NULL;
	for (walk = 0; walk < window->timers.count; walk++) {
		timer = wb_vector_at(&window->timers, walk);
		if (!timer->animation || timer->sequence >= limit)
			continue;
		effective = timer_effective_due(window, timer);
		if (effective > window->now)
			continue;
		waits = timer_waits_frame(window, timer);
		if (waits)
			continue;

		/* The one that runs first of those found so far. */
		if (best != NULL) {
			before = timer_before(timer, best);
			if (!before)
				continue;
		}
		best = timer;
		*index = walk;
	}

	/* None is due. */
	if (best == NULL)
		return 0;

	/* Succeeded: an update is due. */
	return 1;
}

/*
 * Runs, ahead of the window's other timers, the rendering update that an
 * animation frame whose present came starts (where frames are presented:
 * bind_host.frame_count), then those of the frames that run on its
 * thread, each at the window's time; ran tells whether one ran.  Returns
 * 0, or an update's error.
 */
int
bind_run_presented_frame(
	struct bind_window *window,
	int *ran)
{
	return bind_run_presented_frame_covered(VM_COVER_NONE, window, ran);
}

int
bind_run_presented_frame_covered(
	struct vm_cover cover,
	struct bind_window *window,
	int *ran)
{
	struct bind_timer *queued;
	struct bind_timer timer;
	const struct bind_timer *best;
	struct vm_cell *owner;
	double effective;
	size_t index;
	size_t found;
	size_t mark;
	int status;

	/* None yet; nothing runs in a retired window. */
	*ran = 0;
	if (window->detached)
		return 0;

	/* Keeps a managed child realm alive across the frame's callbacks. */
	owner = NULL;
	if (window->realm->managed) {
		owner = &window->realm->cell;
		status = vm_heap_add_root(window->realm->heap, &owner);
		if (status != 0)
			return status;
	}

	/* The oldest animation frame whose present came. */
	best = NULL;
	found = 0;
	for (index = 0; index < window->timers.count; index++) {
		queued = wb_vector_at(&window->timers, index);
		effective = timer_effective_due(window, queued);
		if (!queued->animation || queued->frame == 0U || effective > window->now)
			continue;
		if (timer_waits_frame(window, queued))
			continue;
		if (best != NULL && queued->sequence > best->sequence)
			continue;
		best = queued;
		found = index;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &timer.arguments);
	vm_pin_local(window->realm->heap, &timer.callback);

	/* Taken off the queue (an animation frame does not repeat), then the update it starts. */
	status = 0;
	if (best != NULL) {
		queued = wb_vector_at(&window->timers, found);
		timer = *queued;
		timer_remove(window, found);
		*ran = 1;
		status = timer_run_frame(cover, window, window->next_sequence, &timer);
		if (status != 0 || window->detached) {
			vm_pin_leave(window->realm->heap, mark);
			if (owner != NULL)
				vm_heap_remove_root(window->realm->heap, &owner);
			return status;
		}
	}

	/* The frames' updates, which their animation frames' presents (the window's count) made due too. */
	if (window->document != NULL && window->context_depth < 64U)
		status = timer_run_children(cover, window, ran);

	/* Gives the answer back. */
	vm_pin_leave(window->realm->heap, mark);
	if (owner != NULL)
		vm_heap_remove_root(window->realm->heap, &owner);
	return status;
}

/* Orders the callbacks of a rendering update by the order they were made in. */
static int
timer_compare_sequence(
	const void *left,
	const void *right)
{
	const struct bind_timer *first;
	const struct bind_timer *second;

	/* The older one first. */
	first = left;
	second = right;
	if (first->sequence < second->sequence)
		return -1;
	if (first->sequence > second->sequence)
		return 1;
	return 0;
}

/*
 * Runs a rendering update, which an animation frame that is due starts: the scroll steps, the animation frame
 * callbacks made before the round in the order they were made (each followed by a checkpoint; the animations'
 * tick is one of them), then the page's rendering is updated (its styles and layout) and the ResizeObservers
 * report and the IntersectionObservers make their entries.
 */
static int
timer_run_frame(
	struct vm_cover cover,
	struct bind_window *window,
	uint64_t limit,
	const struct bind_timer *first)
{
	struct bind_timer *queued;
	struct bind_timer copy;
	uint64_t steps_from;
	uint64_t steps_to;
	uint64_t presented;
	size_t index;
	void *unit;
	double effective;
	double frame_now;
	int internal;
	int eligible;
	int stopped;
	struct vm_cell *ending;
	int kept_any;
	int moving;
	int waiting;
	int counted;
	int status;
	size_t mark;
	int rest;
	int listens;
	int revealed;
	struct vm_string *types[BIND_TRANSITION_TYPES];
	size_t type_count;
	int behind;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &copy.arguments);
	vm_pin_local(window->realm->heap, &copy.callback);

	/* A frame inside a frame's callbacks runs on its own, without a second update. */
	if (window->rendering_active) {
		if (first->callback == VM_VALUE_EMPTY)
			return vm_pin_return(window->realm->heap, mark, 0);
		copy = *first;
		unit = bind_unit_begin(window, 0);
		status = timer_run(cover, window, &copy);
		bind_unit_end(unit);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Notes the present this update follows: a scroll's update that comes before the next present need not wait for it. */
	counted = 0;
	presented = 0;
	if (window->host.frame_count != NULL)
		counted = window->host.frame_count(window->host.context, &presented);
	if (counted) {
		window->rendered_present = presented;
		window->rendered_known = 1;
	}
	window->rendered_at = window->now;
	window->rendered_once = 1;

	/*
	 * The scroll steps: the scroll and scrollend events that wait, before the animation frame callbacks.  The update
	 * that was asked for is this one (its frame is off the queue), so the request is over before a listener runs and
	 * may ask for the next; a failure puts the first callback (or the update's own request) back for the next update.
	 */
	if (first->id == 0U && first->callback == VM_VALUE_EMPTY)
		window->rendering_requested = 0;
	/* A scroll that moves by itself is brought to this frame's time first (the next frame is asked for below). */
	if (window->host.scroll_motion != NULL) {
		window->scroll_motion_wanted = 0;
		moving = window->host.scroll_motion(window->host.context, window->now);
		if (moving)
			window->scroll_motion_wanted = 1;
	}
	steps_from = window->next_sequence;

	/* The reveal step: the document's first rendering update fires pagereveal, before the scroll steps and the callbacks. */
	if (window->reveal_due && !window->reveal_held && !window->hidden) {
		window->reveal_due = 0;
		window->reveal_transition = 0;
		listens = bind_window_listens(window, "pagereveal");

		/* Whether a view transition carried to a top-level document is revealed with it, which the event then gives. */
		revealed = 0;
		type_count = 0;
		if (window->frame == NULL && window->host.transition_reveal != NULL)
			revealed = window->host.transition_reveal(window->host.context, types, BIND_TRANSITION_TYPES, &type_count);
		if (type_count > BIND_TRANSITION_TYPES)
			type_count = BIND_TRANSITION_TYPES;
		if ((listens || revealed) && window->page_hook != NULL) {
			unit = bind_unit_begin(window, 0);
			status = timer_reveal(cover, window, types, type_count, revealed);
			bind_unit_end(unit);
			if (status != 0) {
				if (!window->detached)
					(void)timer_frame_keep(window, first);
				return vm_pin_return(window->realm->heap, mark, status);
			}
			if (window->detached)
				return vm_pin_return(window->realm->heap, mark, 0);
		}
	}
	steps_to = window->next_sequence;
	if (window->scroll_pending.count != 0) {
		unit = bind_unit_begin(window, 0);
		status = bind_scroll_steps(window);
		bind_unit_end(unit);
		if (status != 0) {
			if (!window->detached)
				(void)timer_frame_keep(window, first);
			return vm_pin_return(window->realm->heap, mark, status);
		}
		if (window->detached)
			return vm_pin_return(window->realm->heap, mark, 0);
		steps_to = window->next_sequence;
	}

	/* The callbacks that are due: the first, and the animation frames of this round the present has brought. */
	wb_vector_clear(&window->frame_callbacks);
	status = wb_vector_push(&window->frame_callbacks, first);
	internal = 0;
	for (index = 0; status == 0 && index < window->timers.count; index++) {
		queued = wb_vector_at(&window->timers, index);
		effective = timer_effective_due(window, queued);
		eligible = queued->animation && ((effective <= window->now && queued->sequence < limit && !timer_waits_frame(window, queued)) ||
		    (queued->id != 0U && queued->sequence >= steps_from && queued->sequence < steps_to));
		if (!eligible)
			continue;
		status = wb_vector_push(&window->frame_callbacks, queued);
		if (queued->id == 0U && queued->callback == VM_VALUE_EMPTY)
			internal = 1;
	}
	if (status != 0) {
		wb_vector_clear(&window->frame_callbacks);
		(void)timer_frame_keep(window, first);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The scroll timelines are sampled where their scrollers are now. */
	if (window->timelines != 0U && window->host.timeline_tick != NULL)
		window->host.timeline_tick(window->host.context, window);

	/* The animations are brought to the frame's time before any callback (update animations). */
	(void)bind_window_animation_tick(window, &rest);

	/*
	 * They leave the queue, and run in the order they were made.  From the last place to the first: one that leaves moves
	 * timers only to its place and before it (looked at next) or, from the places after it, those that stay.
	 */
	index = window->timers.count;
	while (index != 0) {
		if (index > window->timers.count) {
			index--;
			continue;
		}
		queued = wb_vector_at(&window->timers, index - 1U);
		effective = timer_effective_due(window, queued);
		eligible = queued->animation && ((effective <= window->now && queued->sequence < limit && !timer_waits_frame(window, queued)) ||
		    (queued->id != 0U && queued->sequence >= steps_from && queued->sequence < steps_to));
		if (eligible)
			timer_remove(window, index - 1U);
		else
			index--;
	}
	window->prompted = 0;
	qsort(window->frame_callbacks.items, window->frame_callbacks.count, sizeof(struct bind_timer), timer_compare_sequence);

	/* The update that was asked for is this one (unless another one's frame is still queued). */
	if (internal)
		window->rendering_requested = 0;

	/*
	 * With the request of this update spent, the next is asked for when a scroll that moves by itself goes on (also
	 * one a listener of the scroll steps began, which found this update already asked for) and when scroll events
	 * still wait.
	 */
	waiting = bind_scroll_waiting(window);
	if (window->scroll_motion_wanted || waiting)
		(void)bind_rendering_request(window);
	window->rendering_active = 1;

	/* Keep the frame's timestamp at least at the monotonic time scripts have already observed. */
	if (window->frame_callbacks.count != 0U) {
		frame_now = bind_window_current_time(window);
		if (frame_now > window->now)
			window->now = frame_now;
	}

	/* The videos' new pictures, before the animation frame callbacks; a unit of work of its own. */
	status = 0;
	if (window->video_frames && window->video_frame_hook != NULL && !window->detached) {
		window->video_frames = 0;
		unit = bind_unit_begin(window, 0);
		status = timer_hook(cover, window, window->video_frame_hook, vm_value_number(window->now), "a video frame callback");
		bind_unit_end(unit);
	}

	/*
	 * A window behind the device first gives the page the pictures that are done and submits the ones drawn since,
	 * which its callbacks would otherwise draw over; while it stays behind, its callbacks wait for a later update.
	 */
	behind = bind_webgl_behind(window);
	if (status == 0 && behind && !window->detached) {
		unit = bind_unit_begin(window, 0);
		status = bind_webgl_deliver(window);
		bind_unit_end(unit);
		behind = bind_webgl_behind(window);
	}

	/* Out of memory or a task asked to end leaves the animation frame callbacks to the next update. */
	if (status != 0) {
		kept_any = 0;
		for (index = 0; index < window->frame_callbacks.count; index++)
			kept_any |= timer_frame_keep(window, wb_vector_at(&window->frame_callbacks, index));
		window->rendering_active = 0;
		if (!kept_any)
			(void)bind_rendering_request(window);
		wb_vector_clear(&window->frame_callbacks);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Each callback runs as a task of its own; a cancelled one is empty. */
	stopped = 0;
	for (index = 0; index < window->frame_callbacks.count && !window->detached; index++) {
		queued = wb_vector_at(&window->frame_callbacks, index);
		if (queued->callback == VM_VALUE_EMPTY)
			continue;
		copy = *queued;

		/* A window behind the device keeps the page's callbacks (the browser's own run) for a later frame. */
		if (behind && copy.id != 0U && !copy.own) {
			timer_frame_set(window, &copy);
			if (copy.frame == 0U && copy.due <= window->now)
				copy.due = window->now + TIMER_FRAME;
			(void)timer_frame_keep(window, &copy);
			continue;
		}

		unit = bind_unit_begin(window, 0);
		status = timer_run(cover, window, &copy);
		bind_unit_end(unit);
		if (window->detached)
			break;
		if (status != 0) {
			stopped = 1;
			break;
		}
	}

	/* The pictures OffscreenCanvases drew go to their placeholders; a unit of work of its own. */
	if (status == 0 && !window->detached && window->canvas_noted != NULL) {
		unit = bind_unit_begin(window, 0);
		status = bind_canvas_placeholders_deliver(window);
		bind_unit_end(unit);
	}

	/* So do the pictures of the WebGL contexts that drew; a unit of work of its own. */
	if (status == 0 && !window->detached && window->webgl_noted) {
		unit = bind_unit_begin(window, 0);
		status = bind_webgl_deliver(window);
		bind_unit_end(unit);
	}

	/* The page's rendering is updated after the callbacks, so that what they changed is laid out once; a unit of work of its own. */
	if (!window->detached && window->host.rendering != NULL) {
		unit = bind_unit_begin(window, 0);
		window->host.rendering(window->host.context);
		bind_unit_end(unit);
	}

	/* A frame's window tells the events of its transitions and animations as its layout shows them now. */
	if (!window->detached && window->context_depth != 0 && window->host.child_rendering != NULL) {
		unit = bind_unit_begin(window, 0);
		window->host.child_rendering(window->host.context, window);
		bind_unit_end(unit);
	}

	/* Then the observers, in a unit of work of their own. */
	if (status == 0 && !window->detached) {
		unit = bind_unit_begin(window, 0);
		status = bind_environment_rendering_covered(cover, window);
		bind_unit_end(unit);
	}

	/* A view transition that cannot go on (the update split a box it shows) is skipped; a unit of work of its own. */
	if (status == 0 && !window->detached && window->transition_break_due && window->page_hook != NULL) {
		window->transition_break_due = 0;
		unit = bind_unit_begin(window, 0);
		status = timer_hook(cover, window, window->page_hook, vm_value_int32(2), "a view transition");
		bind_unit_end(unit);
	}

	/* A view transition that waits for the end of an update captures what this one shows; a unit of work of its own. */
	if (status == 0 && !window->detached && window->rendering_end != NULL) {
		unit = bind_unit_begin(window, 0);
		ending = window->rendering_end;
		window->rendering_end = NULL;
		status = timer_hook(cover, window, ending, vm_value_number(window->now), "a view transition");
		bind_unit_end(unit);
	}

	/* The update is shown: the events that waited for it become their entries. */
	if (status == 0 && !window->detached)
		bind_performance_event_presented(window);
	window->rendering_active = 0;

	/* A callback that stopped the update leaves the callbacks after it, and the observers, to the next update. */
	if (stopped) {
		kept_any = 0;
		for (index++; index < window->frame_callbacks.count; index++)
			kept_any |= timer_frame_keep(window, wb_vector_at(&window->frame_callbacks, index));
		if (!kept_any)
			(void)bind_rendering_request(window);
	}
	wb_vector_clear(&window->frame_callbacks);

	/* Report a failure of a callback or of the observers. */
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the rendering update is done. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Fires pagereveal through the hook's (1, null, 0, types): types lists a
 * revealed view transition's (else null, and the event has none), which the
 * hook's (4) then activates, the event's microtasks run.  Returns 0, ENOMEM
 * or VM_TERMINATED.
 */
static int
timer_reveal(
	struct vm_cover cover,
	struct bind_window *window,
	struct vm_string *const *types,
	size_t count,
	int revealed)
{
	vm_value arguments[4];
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = vm_value_int32(1);
	arguments[1] = VM_VALUE_NULL;
	arguments[2] = vm_value_int32(0);
	arguments[3] = VM_VALUE_NULL;
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 4U);
	vm_pin_local(window->realm->heap, &returned);
	status = 0;
	if (revealed)
		status = bind_type_list(window, types, count, &arguments[3]);

	/* The event, then the transition's animations. */
	if (status == 0) {
		status = vm_call(window->realm, vm_value_cell(window->page_hook), VM_VALUE_UNDEFINED, arguments, 4, &returned);
		status = bind_callback_status(window, status, "pagereveal");
	}
	if (status == 0)
		status = bind_checkpoint_covered(cover, window);
	if (status == 0 && revealed && !window->detached)
		status = timer_hook(cover, window, window->page_hook, vm_value_int32(4), "a view transition");

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Calls a function of the prelude that waits for a rendering update with one
 * argument (the videos with a new picture call their requestVideoFrameCallback
 * callbacks and a view transition captures the old state with the update's
 * time, pagereveal fires with its operation), then runs the microtasks it
 * queued.  Returns 0, ENOMEM or VM_TERMINATED.
 */
static int
timer_hook(
	struct vm_cover cover,
	struct bind_window *window,
	struct vm_cell *function,
	vm_value argument,
	const char *what)
{
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in a slot what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The call; an exception of the hook is reported like a callback's. */
	status = vm_call(window->realm, vm_value_cell(function), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	status = bind_callback_status(window, status, what);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The microtasks the callbacks queued. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the function and what it queued have run. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Puts an animation frame callback that a failure kept from running back on the queue for the next
 * rendering update, in its place in the order the callbacks were made.  A cancelled one stays out; the
 * update's own (no callback) is asked for again.  Reports 1 when the callback was queued, 0 otherwise (when
 * the queue cannot grow, the callback is lost).
 */
static int
timer_frame_keep(
	struct bind_window *window,
	const struct bind_timer *timer)
{
	int status;

	/* No callback: the update's own is asked for again, a cancelled one is not. */
	if (timer->callback == VM_VALUE_EMPTY) {
		if (timer->id == 0U)
			(void)bind_rendering_request(window);
		return 0;
	}

	/* The callback, due as it was, keeping its sequence. */
	status = bind_timer_push(window, timer);
	if (status != 0)
		return 0;
	return 1;
}

/* Finds the timer to run next: the earliest due by the window's time, made before the limit; zero when none. */
static int
timer_find_due(
	const struct bind_window *window,
	uint64_t limit,
	size_t *index)
{
	/* The earliest due, and the oldest among equals. */
	*index = window->timers.count;
	timer_first(window, 0, window->now, limit, index);

	/* Whether one is due. */
	if (*index == window->timers.count)
		return 0;

	/* Succeeded: a queued timer is due within this finite round. */
	return 1;
}

/* Tells whether a timer is an animation frame that waits still: for a present, or for the rendering of its window to go on. */
static int
timer_waits_frame(
	const struct bind_window *window,
	const struct bind_timer *timer)
{
	uint64_t presented;
	int counted;
	int blocked;

	/* A window whose rendering waits has no animation frame. */
	if (timer->animation && window->frames_suppressed)
		return 1;

	/* Nor has one whose document's render-blocking elements are still waited for. */
	if (timer->animation && window->host.render_blocked != NULL) {
		blocked = window->host.render_blocked(window->host.context);
		if (blocked)
			return 1;
	}

	/* Only an animation frame of presented frames waits. */
	if (timer->frame == 0U || window->host.frame_count == NULL)
		return 0;

	/* It waits until the count reaches its frame. */
	presented = 0;
	counted = window->host.frame_count(window->host.context, &presented);
	if (!counted)
		return 0;
	if (presented >= timer->frame)
		return 0;

	/* The update brought forward takes the callbacks of the next present too. */
	if (window->prompted && window->prompted_present == presented && timer->frame == presented + 1U)
		return 0;

	/* Succeeded: still waiting. */
	return 1;
}

/* Runs one timer's callback (a function with its arguments, or a string as a script), then a checkpoint. */
static int
timer_run(
	struct vm_cover cover,
	struct bind_window *window,
	const struct bind_timer *timer)
{
	struct vm_realm *realm;
	struct vm_realm *incumbent;
	struct vm_object *array;
	struct wb_units source;
	vm_value arguments[TIMER_ARGUMENTS_MAX];
	vm_value callee;
	vm_value this_value;
	vm_value kept_incumbent;
	vm_value kept_realm;
	vm_value returned;
	struct vm_incumbent_saved saved;
	unsigned count;
	int is_string;
	size_t mark;
	size_t slot;
	int status;

	/* A string runs as a script. */
	realm = window->realm;
	is_string = vm_value_is_string(timer->callback);
	if (is_string) {
		/* Copies the actual script callback before running the ordinary script path. */
		wb_units_init(&source);
		status = vm_string_append_units((struct vm_string *)vm_value_as_cell(timer->callback), &source);
		if (status != 0) {
			wb_units_release(&source);
			return status;
		}

		/* Runs only a completely copied source buffer through the production interpreter. */
		status = bind_run_script_covered(cover, window, source.data, source.length, "a timer");
		if (status != 0) {
			wb_units_release(&source);
			return status;
		}

		/* Releases script input after the completed execution no longer borrows it. */
		wb_units_release(&source);

		/* Succeeded: the string timer executed through the existing script path. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < TIMER_ARGUMENTS_MAX; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, TIMER_ARGUMENTS_MAX);
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &this_value);
	vm_pin_local(realm->heap, &kept_incumbent);
	vm_pin_local(realm->heap, &kept_realm);
	vm_pin_local(realm->heap, &returned);

	/* A function gets the time (an animation frame's) or the arguments given with it. */
	count = 0;
	if (timer->animation) {
		arguments[0] = vm_value_number(window->now);
		count = 1;
	} else if (timer->arguments != VM_VALUE_UNDEFINED) {
		/* Copies only the established maximum number of saved callback arguments. */
		array = vm_object_of(timer->arguments);
		for (count = 0; count < array->length && count < TIMER_ARGUMENTS_MAX; count++)
			arguments[count] = vm_object_elements(array)[count];
	}

	/*
	 * The call with the window as this.  An exception or an error the engine
	 * could not report is said and the timer's microtasks still run; running
	 * out of memory or a request to end stops.
	 */
	callee = timer->callback;
	this_value = vm_value_cell(realm->shown);
	if (realm->managed)
		vm_keep(&kept_realm, realm);
	incumbent = timer->incumbent;
	if (incumbent != NULL && incumbent->managed)
		vm_keep(&kept_incumbent, incumbent);
	if (incumbent != NULL)
		vm_incumbent_enter(realm->heap, incumbent, &saved);
	status = vm_function_call_covered(cover, realm, &callee, &this_value, arguments, count, &returned);
	if (incumbent != NULL)
		vm_incumbent_leave(realm->heap, &saved);
	status = bind_callback_status(window, status, timer->animation ? "an animation frame" : "a timer");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The microtasks the callback queued. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the timer has run. */
	return vm_pin_return(realm->heap, mark, 0);
}

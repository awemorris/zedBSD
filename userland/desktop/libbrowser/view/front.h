/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The front of a view of its own threads (BROWSER_THREADING_OWN), shared by
 * view.c and front.c and by nobody else.
 *
 * The view's pages, its loader and everything view.c keeps live on the
 * view's script thread, which front.c starts and which runs view.c as a
 * view of the caller's thread runs it.  The program's thread reaches the
 * view through the front only: each public call of view.c first asks
 * view_front_window, and when it is the program's thread hands the call to
 * front.c, which queues it in the view's mailbox (an input, a command) or
 * answers from the state the script thread published last (a getter).
 * The script thread takes the mailbox in order, each entry a task of the
 * view's agent, and publishes the state, the notifications for the
 * program's callbacks and, when the page changed, a committed frame after
 * each round.  The drawing thread draws the latest committed frame
 * (browser_view_render, _render_pixels) and tells of each present
 * (browser_view_presented), a chance for the page's animation frames.
 * The scroll and the shift past an end the program placed are drawn by
 * the drawing thread before the script thread runs them (front.c, draw).
 */

#ifndef KEILAND_BROWSER_VIEW_FRONT_H
#define KEILAND_BROWSER_VIEW_FRONT_H

#include <browser/browser.h>

#include "paint/paint.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

/* How many of the page's answers to the fingers' going down the published state keeps (the newest replace the oldest). */
#define VIEW_TOUCH_ANSWERS	16U

/* What the page answered for the finger that went down as contact: what its touch-action leaves to the program (BROWSER_TOUCH_*). */
struct view_touch_answer {
	uint32_t contact;
	unsigned actions;
};

/* How many of the view's answers to the program's scroll gestures the published state keeps (the newest replace the oldest). */
#define VIEW_SCROLL_ANSWERS	4U

/* What the view answered for the program's scroll gesture (BROWSER_SCROLL_TARGET_*; a gesture of 0 is empty). */
struct view_scroll_answer {
	uint32_t gesture;
	struct browser_scroll_target target;
};

/* The most bytes of the focused field's value the published state keeps (browser_view_text_context). */
#define VIEW_SNAPSHOT_TEXT_MAX	8192U

struct bind_clipboard_data;
struct bind_window;
struct page;
struct view_front;
struct view_openers;
struct view_stats;
struct net_loader;
struct script_left;

/*
 * The scroller of the page a committed frame lets the drawing move ahead of the page (paint_list.roll): its number (id;
 * 0: the drawing may not), where its scroll is (y), how far the person may move it (low to high), the places the list
 * holds its content for (shown_low to shown_high), and the program's gesture that moves it (gesture; 0: none).  number
 * is the scroller's number also when the drawing may not move it, and told how far of the distances queued under it the
 * page had run by then, which y has in it.  All in the layout's units.
 */
struct view_roll {
	uint64_t id;
	uint64_t number;
	int64_t told;
	layout_unit y;
	layout_unit low;
	layout_unit high;
	layout_unit shown_low;
	layout_unit shown_high;
	uint32_t gesture;
};

/*
 * A committed frame of the page: the scene of its display list (shared by
 * the frames of the same list), the scroll it is drawn at (scroll_y: the
 * view's scroll, layout_scroll, less the shift past an end, overscroll,
 * both of the program's last placement the script thread had run; the
 * boxes that stay with the viewport were placed for layout_scroll), the
 * document's height the scroll was kept inside, the number of the
 * program's last placement the script thread had run (place_done), the
 * view's size it was laid out for and its number (growing, from 1).  input_us is the
 * time (wb_stats_now_us) of the oldest input that waits for a frame to show
 * it, which this frame is the first drawn to show (0 for none), nav the
 * number of the navigation the frame is of, for the view's counters, and
 * page_serial the number of the page it shows (nav grows when a navigation
 * starts, page_serial when the page changes).  Nothing changes it once made; refs counts its
 * holders (the front's latest, a drawing under way, the drawing thread's
 * last) and is changed atomically.
 */
struct view_commit {
	unsigned refs;
	struct paint_scene *scene;
	layout_unit scroll_y;
	layout_unit layout_scroll;	/* the view's scroll when the frame was committed (no shift past an end): what its sticky and fixed boxes were placed for */
	layout_unit overscroll;		/* the program's shift past an end then (scroll_y is layout_scroll less it) */
	layout_unit document_height;	/* the document's height the scroll was kept inside (the page's layout) */
	uint64_t place_done;		/* the number of the program's last placement (a scroll or a shift) the view's thread had run */
	double scale;			/* the device pixels in a CSS pixel the frame was made at */
	double scroll_held;		/* how far the scroll had moved with the content by then (browser_view_scroll_held) */
	unsigned width;
	unsigned height;
	uint64_t serial;
	int64_t input_us;
	int64_t nav;
	uint32_t page_serial;
	int user_fixed;			/* 1 when the page's overflow keeps the person from scrolling it (a placed scroll is not drawn) */
	int scroll_mark;		/* whether the page's place is drawn over it (PAGE_SCROLL_MARK_*; hidden: only at a scroll the program placed since) */
	struct view_roll roll;
};

/*
 * What the program placed last for the drawing (front.c, under the front's
 * lock): the scroll (y, in pixels, as browser_view_scroll_to got it) and its
 * placement's number (y_place, 0 for none), the scale its pixels count (y_scale) and the page's browser_view_scroll_held the program knew then (y_held), the shift past an end (over, in
 * pixels) and its number (over_place, 0 for none); y_place_us is when the scroll was placed (microseconds of
 * wb_stats_now_us).  A placement whose number
 * is above a committed frame's place_done is one the frame does not show yet.
 * roll_id is the number of the scroller the program moved last, roll_sum the
 * distances queued for it since it has that number, and roll_place_us when the
 * last was queued.
 */
struct view_draw {
	uint64_t y_place;
	int64_t y_place_us;
	double y;
	double y_scale;
	double y_held;
	uint64_t over_place;
	double over;
	uint64_t roll_id;
	int64_t roll_sum;
	int64_t roll_place_us;
};

/*
 * Where view_commit_scene left the page: the scroll it is drawn at, the
 * scroll and the shift it is made of, how far the scroll moved with the
 * content, the document's height and the number of the page.
 */
struct view_place {
	layout_unit scroll_y;
	layout_unit layout_scroll;
	double scroll_held;
	layout_unit overscroll;
	layout_unit document_height;
	uint32_t page_serial;
	int user_fixed;			/* 1 when the page's overflow keeps the person from scrolling it */
	int scroll_mark;		/* whether the page's place is drawn over it (PAGE_SCROLL_MARK_*) */
	struct view_roll roll;		/* the page's scroller the drawing may move (its number and what was told are the front's) */
	int roll_moves;			/* 1 when the drawing may move it in this scene */
};

/* What names a scroller the drawing may move: the page, its scroller's turn (page_roll_state; 0: none) and the scale. */
struct view_roll_key {
	uint32_t page_serial;
	uint32_t turn;
	double scale;
};

/*
 * How far the session history reaches from the entry shown: the entries before
 * and after it in the whole history, and those of them that are the shown
 * document's own (own_before and own_after), which a traversal reaches without
 * loading anything.  A page whose scripts were stopped has none of its own, and
 * moves between documents only.  back and forward are the entries one press of
 * the program's Back or Forward moves (negative: back; 0: nowhere), which pass
 * over what no user touched.
 */
struct view_reach {
	uint32_t before;
	uint32_t after;
	uint32_t own_before;
	uint32_t own_after;
	int32_t back;
	int32_t forward;
};

/*
 * The state of a view the script thread publishes for the program's
 * getters: the page's location and title (NULL before the first page; the
 * title is the location when the page has none), the history's step shown
 * and its length, the load's progress, the scroll and how far it moved with
 * the content (scroll_held, CSS pixels), the document's height and
 * how far it scrolls (range_error is the range's error, ENOENT without a
 * page; the scroll, the height and the range are in device pixels at the
 * scale, the device pixels in a CSS pixel the view had then), the view's
 * size, the text input's session and target (has_target
 * with the caret) and what is around the caret (has_context with the
 * value's text, cut to VIEW_SNAPSHOT_TEXT_MAX, the caret's offset in it, the
 * purpose and the hints), the number of the program's last scroll the
 * script thread has run (scroll_done, for browser_view_scroll_pending), the
 * page's answers to the last fingers that went down (touch_answers, a ring
 * whose next place is touch_answer_next; a contact of 0 is empty) and whether
 * the page has an element with a touch-action other than auto, and the
 * state's number.
 */
struct view_snapshot {
	char *url;
	char *title;
	size_t history_index;
	size_t history_count;
	/* Whether the first load was stopped before it showed a page, so that a reload asks for it again. */
	int stopped;
	uint64_t visits;
	/* How far the history reaches from the entry shown. */
	struct view_reach reach;
	/* Whether a reload of the page shown would ask the program to send a POST again. */
	int resubmits;
	int progress;
	double scroll_y;
	double scroll_held;
	double document_height;
	double largest_x;
	double largest_y;
	int range_error;
	unsigned width;
	unsigned height;
	double scale;
	uint64_t text_session;
	int has_target;
	float caret[4];
	int has_context;
	char *context_text;
	size_t cursor;
	int purpose;
	unsigned hints;
	uint64_t scroll_done;
	/* The program's commits the script thread has run (the text input's context is of the state after them). */
	uint64_t commits_done;
	struct view_touch_answer touch_answers[VIEW_TOUCH_ANSWERS];
	unsigned touch_answer_next;
	int touch_actions_used;
	struct view_scroll_answer scroll_answers[VIEW_SCROLL_ANSWERS];
	unsigned scroll_answer_next;
	uint64_t serial;
};

/* The front's side (front.c): the view of its own threads, made and ended. */
int view_front_create(const struct browser_view_options *options, struct browser_view **view);
void view_front_destroy(struct browser_view *view);

/* Whether a call into the view is the program's (1: the front takes it) or the view's own thread's (0). */
int view_front_window(const struct browser_view *view);

/* The program's commands and inputs, queued (front.c). */
int view_front_load(struct browser_view *view, const char *location, int follow);
int view_front_open(struct browser_view *view, const struct browser_open_request *request);
int view_front_go(struct browser_view *view, int steps);
void view_front_stop(struct browser_view *view);
int view_front_resize(struct browser_view *view, unsigned width, unsigned height, double scale);
void view_front_color_scheme(struct browser_view *view, int scheme);
void view_front_visible(struct browser_view *view, int visible);
void view_front_fullscreen(struct browser_view *view, int state);
void view_front_screen(struct browser_view *view, unsigned width, unsigned height);
int view_front_scroll_to(struct browser_view *view, double x, double y);
double view_front_scale_ratio(const struct browser_view *view);
int view_front_overscroll(struct browser_view *view, double dx, double dy);
int view_front_pointer_move(struct browser_view *view, float x, float y, uint32_t modifiers);
int view_front_pointer_button(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers);
int view_front_pointer_leave(struct browser_view *view);
int view_front_cancel_press(struct browser_view *view);
int view_front_drag_offer(struct browser_view *view, const struct browser_drop *drop);
int view_front_drag_over(struct browser_view *view, float x, float y, uint32_t modifiers, unsigned flags);
int view_front_drag_leave(struct browser_view *view);
int view_front_drag_drop(struct browser_view *view, float x, float y, uint32_t modifiers, unsigned flags);
int view_front_drag_end(struct browser_view *view, unsigned action);
int view_front_wheel(struct browser_view *view, float x, float y, float delta_x, float delta_y, uint32_t modifiers, int notify);
int view_front_touch(struct browser_view *view, int kind, uint32_t contact, float x, float y, uint32_t modifiers);
int view_front_touch_tap(struct browser_view *view, uint32_t contact, float x, float y, int button, uint32_t modifiers);
/* A step of the program's scroll gesture: it begins (a touch pad's, in the last), moves its scroller, ends, or ends at a velocity. */
#define FRONT_GESTURE_BEGIN	0
#define FRONT_GESTURE_BY	1
#define FRONT_GESTURE_END	2
#define FRONT_GESTURE_RELEASE	3
#define FRONT_GESTURE_BEGIN_PAD	4
int view_front_scroll_gesture(struct browser_view *view, int step, uint32_t gesture, float x, float y, float dx, float dy);
int view_front_key(struct browser_view *view, const char *key, const char *code, const char *text, int pressed, int repeat, uint32_t modifiers);
int view_front_focus(struct browser_view *view, int focused);
int view_front_text_mode(struct browser_view *view, unsigned mode);
int view_front_focus_field(struct browser_view *view, const char *autocomplete);
int view_front_find(struct browser_view *view, const char *text, unsigned flags);
int view_front_find_end(struct browser_view *view);
int view_front_find_next(struct browser_view *view, int backward);
int view_front_find_select(struct browser_view *view);
int view_front_compose(struct browser_view *view, const char *preedit, int begin, int end);
int view_front_commit_text(struct browser_view *view, int checked, uint64_t session, const char *text, uint32_t delete_before, uint32_t delete_after);
int view_front_request_image(struct browser_view *view, float x, float y);
int view_front_authenticator_answer(struct browser_view *view, uint64_t id, const struct browser_authenticator_result *result);
int view_front_files_answer(struct browser_view *view, uint64_t id, const char *const *paths, size_t count);
int view_front_clipboard_answer(struct browser_view *view, uint64_t id, int error, const struct bind_clipboard_data *data);
int view_front_resubmit_answer(struct browser_view *view, uint64_t id, int again);
void view_resubmit_refuse(struct browser_view *view, uint64_t id);

/* The program's calls that wait for the script thread's answer (front.c): a settle, a dump, the page committed as it is now. */
int view_front_settle(struct browser_view *view, double budget, unsigned flags);
int view_front_dump(struct browser_view *view, enum browser_dump kind, char **text, size_t *length);
int view_front_frame(struct browser_view *view);

/* The task the view's pages run and how long, from any thread; ending it by its number, from the program's (front.c). */
int view_front_script_busy(const struct browser_view *view, uint32_t *task, uint32_t *milliseconds);
int view_front_stop_script(struct browser_view *view, uint32_t task);

/* Whether an input of the person waits for the page, and how long the oldest has waited, from any thread (front.c). */
int view_front_input_waiting(const struct browser_view *view, uint32_t *milliseconds);

/* A unit of work of the view's script thread (a task of its own, in its agent), for the callers that know the view only (front.c). */
void *view_front_unit_begin(struct browser_view *view, int weak);
void view_front_unit_end(void *unit);

/* The program's getters, from the published state (front.c). */
const struct view_snapshot *view_front_snapshot(const struct browser_view *view);

/* Whether a scroll the program placed has not reached the state its getters read (0 on the caller's own thread's view). */
int view_front_scroll_pending(const struct browser_view *view);
int view_front_text_context(const struct browser_view *view, char *text, size_t size, size_t *cursor, int *purpose, unsigned *hints);
void view_front_process(struct browser_view *view);

/* The drawing thread's side (front.c): the latest committed frame, held (NULL before the first), let go, and a present told. */
struct view_commit *view_front_commit(struct browser_view *view);
struct view_commit *view_front_commit_draw(struct browser_view *view, struct view_draw *draw);
void view_commit_release(struct view_commit *commit);
void view_front_presented(struct browser_view *view, uint64_t serial);

/* Where a committed frame's scroller is drawn with what the program placed (front.c). */
layout_unit view_roll_place(const struct view_roll *roll, const struct view_draw *draw);

/* The number of the page's scroller the drawing may move, on the view's script thread (front.c; 0: none). */
uint64_t view_front_roll_number(struct browser_view *view);

/* What names the page's scroller the drawing may move now, and the program's gesture that moves it (view.c). */
void view_roll_now(const struct browser_view *view, struct view_roll_key *key, uint32_t *gesture);

/* The drawing thread's note that it drew a committed frame at a scroll (view.c, once the frame is drawn): a present of it is the one its input waits for. */
void view_front_drawn(struct browser_view *view, const struct view_commit *commit, layout_unit drawn_scroll, int64_t place_us);

/* The drawing thread's note of the picture it starts to draw, a committed frame at a scroll and its scroller scrolled to roll (view.c; NULL when the drawing failed or is drawn again at each drawing). */
void view_front_drawing(struct browser_view *view, const struct view_commit *commit, layout_unit scroll, layout_unit pin, int marked, layout_unit roll);

/* The scroll the drawing thread drew last (front.c), from any thread. */
layout_unit view_front_drawn_scroll(const struct browser_view *view);

/* How many entries wait in the view's mailbox now (front.c), from any thread. */
size_t view_front_queued(const struct browser_view *view);

/* How many works the view's pages lent to its style thread, and how long they waited for them (front.c), from any thread. */
void view_front_lend_counts(const struct browser_view *view, uint64_t *lends, uint64_t *waited_ns);

/* The agent the view's pages run their tasks in, and the threads of their iframes (front.c). */
struct vm_agent *view_front_agent(struct view_front *front);
void view_front_wake_drawing(struct view_front *front);
struct view_frames *view_front_frames(struct view_front *front);

/* The view's side (view.c): the front a view runs under, its loader and its state. */
void view_attach_front(struct browser_view *view, struct view_front *front);
struct view_front *view_front_of(const struct browser_view *view);
/* The instance a view belongs to, and what the window registry hears when a published page disappears. */
struct browser_instance *view_instance_of(const struct browser_view *view);
void view_opener_settle(struct browser_view *view);
/*
 * The registry, for a window that may use it: the top-level one of the page the view shows, or of the one that runs its
 * first scripts.  NULL for any other.
 */
struct view_openers *view_openers_for(struct browser_view *view, const struct bind_window *window);

/*
 * Tells the registry, before a message from window is sent, where the document shown is now, when window is its window: a
 * script that changed the address (pushState) is then seen at the new one by whoever takes the message.
 */
void view_opener_place_sent(struct browser_view *view, const struct bind_window *window);
/* Gives the program an error line of the view's console (the view's script thread). */
void view_report(struct browser_view *view, const char *text);
/* Delivers what the windows of other views queued for the view's window (the view's script thread, its agent held). */
void view_opener_deliver(struct browser_view *view);
/* Tells a view it was made for a page that reaches it by its number: the blank page it begins with gives its place to the next one. */
void view_opened(struct browser_view *view);
/* Asks the program to close the view's window, on the thread that runs the view's scripts (nothing for a program that closes none). */
void view_ask_close(struct browser_view *view);
/* Collects the page's heap while the view waits at most wait_ms (negative: no bound), when its collection is due soon (vm_heap_idle_collect); whether it did. */
int view_idle_collect(struct browser_view *view, int wait_ms);
/* Finalizes the dead cells the last collection of the page's heap left, for about budget_us microseconds (vm_heap_idle_sweep); how many blocks wait still. */
size_t view_idle_sweep(struct browser_view *view, uint64_t budget_us);
struct net_loader *view_loader(const struct browser_view *view);
/* Takes the requests a thread that is over left behind (script_left) onto the view's loader's own client. */
void view_take_left(struct browser_view *view, struct script_left *left);
struct view_stats *view_stats_of(struct browser_view *view);
struct page *view_page_shown(struct browser_view *view);
int view_page_loading(const struct browser_view *view, uint32_t *serial);
void view_front_watched(const struct browser_view *view, int64_t *still_ms, int64_t *play_ms);
void view_close_page(struct browser_view *view);
/* Tells whether a step of the history stays among the shown document's own entries. */
int view_reach_within(const struct view_reach *reach, int steps);
int view_fill_snapshot(struct browser_view *view, struct view_snapshot *snapshot);
void view_fill_answers(const struct browser_view *view, struct view_snapshot *snapshot);
int view_commit_scene(struct browser_view *view, struct paint_scene **scene, struct view_place *place);
int view_empty_scene(const struct browser_view *view, struct paint_scene **scene);
/* Tells whether the page shown keeps its last picture while a view transition of it waits for the new state. */
int view_picture_held(const struct browser_view *view);
/* Whether the page shown holds the view transition of the document shown before it, not revealed yet. */
int view_picture_carried(const struct browser_view *view);
void view_frame_opportunity(struct browser_view *view);
int view_animation_waiting(struct browser_view *view);
int view_hidden(const struct browser_view *view);
/* Answers for a frame of another agent that did not say in time whether it scrolls for the program's scroll gesture (whether an answer was kept since the last time), and bounds the script thread's wait by that time. */
int view_scroll_settle(struct browser_view *view);
void view_scroll_deadline(const struct browser_view *view, int *timeout);
int view_settle_state(struct browser_view *view, double budget, int *done, int *wait);
int view_rendering_checkpoint(struct browser_view *view);
int view_front_yield_wanted(const struct browser_view *view);
int view_front_turn_left(const struct browser_view *view, int64_t elapsed);
/* Runs a scroll the program placed from base (pixels): the page's scroll moves by the difference, from where the page is now (its scripts may have moved it since). */
int view_place_scroll(struct browser_view *view, double y, double base);

#endif

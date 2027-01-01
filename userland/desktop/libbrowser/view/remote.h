/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of other agents of a view of its own threads (remote.c),
 * shared by frames.c, front.c and view.c and by nobody else.
 *
 * An iframe whose document is of another origin than its parent's (both
 * web origins) shows a frame of another agent: a page of its own, in the
 * heap and agent of its origin's frames in the view's page, on their
 * browsing-context thread (browser-script) with their client of the view's
 * loader, which run beside the view's agent.  A document of an opaque
 * origin shares them with no other.  The view's agent reaches it by its number only: messages,
 * navigations and the questions its proxies ask go through the frames'
 * lock, and what it asks of the view's agent (its messages to its parent
 * and top, its navigations, the end of its load) waits in a queue that the
 * thread running its parent's document takes in a task of its own
 * (view_remotes_deliver).  It lays itself out at the size its parent gives
 * it, paints and commits a scene of its own, which the view's drawing
 * finds by its number (view_remotes_scene) where its parent's list has its
 * frame item.
 *
 * The field's state: what the program's text input is told of a frame's
 * focused field (struct view_text_state) comes from the frame's thread
 * after its commit, only when it changed, under the frames' lock: always
 * the latest one, never a queue.  The view reads it as it publishes a state
 * (view_remotes_text), and counts each change of frame or session into the
 * view's text input session, so that the program starts its input method
 * again for a field of another document.  The frame keeps its own session
 * and drops an entry made for another; a script sees none of it.
 *
 * The text entry: an input method's composing, commit or end of composing
 * goes to the frame through its inbox, in order with its keys and presses
 * (view_remotes_send_text), with the session it was made for.  The state
 * answers each (done), so that the value around the caret is not told again
 * until the frame ran what was sent.
 */

#ifndef KEILAND_BROWSER_VIEW_REMOTE_H
#define KEILAND_BROWSER_VIEW_REMOTE_H

#include <browser/browser.h>

#include "paint/paint.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

struct view_remotes;
struct view_workers;
struct browser_view;
struct view_frames;
struct view_locks;
struct page;
struct page_heap;
struct page_pointer;
struct page_remote_response;
struct bind_clipboard_data;
struct dom_element;
struct bind_remote_calls;
struct bind_tape;
struct opener_parcel;

/*
 * What the program's text input is told of a page that has the keys (see
 * browser_view_text_target and browser_view_text_context): whether it takes
 * text (0, 1 or BROWSER_TEXT_TARGET_SECRET), the caret in the page's
 * viewport in layout units when it has a place, the value around it with
 * its offset, its purpose and hints, the session, and the number of the
 * last text entry the frame ran or dropped.  The strings are C's own: a
 * script never sees any of it.
 */
struct view_text_state {
	int target;
	int placed;
	struct layout_rect caret;
	int has_context;
	/* Cut to VIEW_SNAPSHOT_TEXT_MAX, NULL for none. */
	char *text;
	size_t cursor;
	int purpose;
	unsigned hints;
	/* The documents shown before (upper half) and page_compose_session (lower half). */
	uint64_t session;
	uint64_t done;
};

/*
 * The text input's view of a page's focus, for the view's own page and for a
 * frame's (view.c): target, placed and caret of state, the caret in the
 * page's viewport for the scroll it is drawn at; and the value around the
 * caret, cut to size (1 with it, 0 when the focus takes no text).
 */
void view_text_target_of(struct page *page, layout_unit scroll_x, layout_unit scroll_y, struct view_text_state *state);
int view_text_context_of(struct page *page, char *text, size_t size, size_t *cursor, int *purpose, unsigned *hints);

/* Sends the note of a lock request's news to a window's end from the other end of its pair (locks.c); 0, or ENOENT. */
int view_remotes_post_lock(struct view_remotes *remotes, uint64_t move, struct bind_tape *tape);

/* The registry of locks of a view's instance (view.c). */
struct view_locks *view_instance_locks(const struct browser_view *view);

/*
 * Makes the frames of other agents of a view's frames (none yet), and
 * tells them the view (made after them).  Reports 0, ENOMEM.
 */
int view_remotes_create(struct view_frames *frames, struct view_remotes **remotes);
void view_remotes_set_view(struct view_remotes *remotes, struct browser_view *view);

/* Ends whatever frame is left (none should be: the pages went), and lets the record go (on the page's own thread). */
void view_remotes_close_all(struct view_remotes *remotes);
void view_remotes_destroy(struct view_remotes *remotes);

/* How many frames of other agents the view has now (from any thread). */
size_t view_remotes_count(struct view_remotes *remotes);

/* Delivers what the frames ask of the documents a thread runs (runner: frames.c's, NULL for the page's own), the agent held. */
void view_remotes_deliver(struct view_remotes *remotes, void *runner);

/* Runs one parcel of the registry, a message or a navigation as a task of the page, a bridge's message without one. */
void view_remotes_opener(struct view_frames *frames, struct page *page, struct opener_parcel *parcel);

/* Ends the bridges whose page's end closed. */
void view_remotes_bridges_round(struct view_frames *frames);

/* Sends what waits for the view's bridges and ends them: the window goes. */
void view_remotes_bridges_end(struct view_frames *frames);

/* How many bridges to other views' message ports the view has (from any thread). */
size_t view_remotes_bridges_count(struct view_frames *frames);

/* Wakes the frames' threads out of the requests they wait for and asks their tasks to end (the view navigates or ends; any thread). */
void view_remotes_abort(struct view_remotes *remotes);

/* The latest scene of a frame, held, and its scroll (paint_frame_lookup; any thread). */
struct paint_scene *view_remotes_scene(void *context, uint64_t frame, layout_unit *scroll_x, layout_unit *scroll_y);

/*
 * Hands a pointer's or a key's input to a frame (its viewport's place for
 * a pointer), on the page's own thread: type is the DOM's event type
 * ("mousemove", "mousedown", "mouseup", "wheel", "keydown", "keyup"), "leave" when the mouse leaves the frame, "cancel" when a press is given up, or "wheeltold"
 * for a wheel the program has scrolled the page for (the frame hears of it and scrolls nothing).
 * A wheel the frame's page does not stop scrolls the frame, or what is around it when nothing in it can move.
 * A press (mousedown, or a tap's below) that was handed over makes the frame the
 * keys' until it said whether it took the focus (view_remotes_focus, which runs
 * before a press, so that what the frame hears of the focus is in order).
 * Reports 0, ENOENT when the frame has ended, ENOBUFS when it has too much to do yet, or ENOMEM.
 */
int view_remotes_pointer(struct view_remotes *remotes, uint64_t frame, const char *type, const struct page_pointer *pointer);

/*
 * Hands a finger's input to a frame (its viewport's place), on the page's own thread: what is PAGE_TOUCH_DOWN to
 * PAGE_TOUCH_CANCEL for the finger's pointer events, or VIEW_REMOTE_TAP_PRESS and VIEW_REMOTE_TAP_RELEASE for the
 * mouse events of its tap; contact is the finger's number.  Reports what view_remotes_pointer reports.
 */
#define VIEW_REMOTE_TAP_PRESS 4
#define VIEW_REMOTE_TAP_RELEASE 5
int view_remotes_touch(struct view_remotes *remotes, uint64_t frame, int what, uint32_t contact, const struct page_pointer *pointer);

/*
 * The program's scroll gesture (its number) in a frame.  view_remotes_scroll_ask asks a frame, on the page's own thread,
 * which scroller at the pointer's place can move toward its distance: the frame keeps it for the gesture, and says only
 * whether there is one (view_scroll_answered); it reports what view_remotes_pointer reports, and the frame does not answer
 * after an error.  view_remotes_scroll_hold makes the gesture that frame's from then on, with the scroller as the program is
 * given it (target), and view_remotes_scroll_drop lets go of what a frame chose for a gesture, or of the one held (frame 0).
 *
 * The gesture held goes to its frame from any thread, and what the frame does with it is the program's to read: the page's own
 * thread has no part in it, so that nothing of how far the frame scrolls shows in the time its scripts run in.
 * view_remotes_scroll_step moves the scroller by a distance inside its range (moves that wait for the frame's thread add
 * up), or ends the gesture (end), and view_remotes_scroll_target tells the scroller: its place is the sum of the moves, and
 * its range ends there on a side the frame could not move it further to.  Both report whether the gesture is the one held.
 */
int view_remotes_scroll_ask(struct view_remotes *remotes, uint64_t frame, uint32_t gesture, const struct page_pointer *pointer);
void view_remotes_scroll_hold(struct view_remotes *remotes, uint64_t frame, uint32_t gesture, const struct browser_scroll_target *target);
void view_remotes_scroll_drop(struct view_remotes *remotes, uint64_t frame, uint32_t gesture);
int view_remotes_scroll_step(struct view_remotes *remotes, uint32_t gesture, int end, double delta_x, double delta_y);
int view_remotes_scroll_target(struct view_remotes *remotes, uint32_t gesture, struct browser_scroll_target *target);

/* How far the range of a scroller in a frame goes for the program until the gesture came to its end: further than any scroller, as the frame keeps its own range to itself. */
#define VIEW_REMOTE_SCROLL_RANGE 10000000.0

/*
 * Hands a key's input to a frame, on the page's own thread, which does with
 * it what the view does with a key of the page: text is what the key types
 * (NULL or empty for none), and history the view's own action of the key (a
 * VIEW_HISTORY_), which the frame asks the view for when its page left the key
 * alone.  Reports 0, ENOENT when the frame has ended, and ENOBUFS (it has too
 * much to do yet) or ENOMEM when the key is lost: it is not the page's then.
 */
int view_remotes_key(struct view_remotes *remotes, uint64_t frame, const char *type, const char *key, const char *code, const char *text, int repeat, unsigned modifiers, int history);

/* What a text entry does in a frame's focused field. */
#define VIEW_TEXT_COMPOSE	0
#define VIEW_TEXT_COMMIT	1
#define VIEW_TEXT_FINISH	2

/*
 * Hands an input method's text to a frame, on the page's own thread: what (a
 * VIEW_TEXT_), the text (NULL for none), the composing's cursor's byte
 * offsets, the bytes a commit deletes before and after the caret, and the
 * session of the field it was made for (the end of composing is not held to
 * it).  Reports 0, ENOENT when the frame has ended, and ENOBUFS or ENOMEM
 * when the text is lost: it is not the page's then.
 */
int view_remotes_send_text(struct view_remotes *remotes, uint64_t frame, int what, const char *text, int begin, int cursor, uint32_t before, uint32_t after, uint64_t session);

/*
 * The field of the frame that the page's focus is on, as the view's text
 * input is told of it (the page's own thread).  view_remotes_text takes the
 * latest state of the frame that shows the page's focused iframe (none: an
 * empty one) before the view reads it.  view_remotes_shown gives what was
 * taken and its frame's number (0: none); view_remotes_shown_focused tells
 * whether the page's focus is still on that frame's iframe,
 * view_remotes_shown_answered whether the frame ran every text sent to it,
 * and view_remotes_text_changes how many times the frame or its session
 * changed.
 */
void view_remotes_text(struct view_remotes *remotes, struct page *page);
const struct view_text_state *view_remotes_shown(const struct view_remotes *remotes, uint64_t *frame);
int view_remotes_shown_focused(const struct view_remotes *remotes, struct page *page);
int view_remotes_shown_answered(struct view_remotes *remotes);
uint32_t view_remotes_text_changes(const struct view_remotes *remotes);

/*
 * Tells the frames which of them has the keys, on the page's own thread: the
 * one the page's focused iframe shows, while window_focused says the view has
 * its program's focus, with what the keys type in the view's text input
 * (text_mode, page_text_mode).  The ones that got or lost the focus hear of it.
 * Reports the number of the frame a key goes to now (0: the page): the frame
 * a press went into counts until it said whether it took the focus.
 */
uint64_t view_remotes_focus(struct view_remotes *remotes, struct page *page, int window_focused, unsigned text_mode);

/* A press moved the page's focus, on the page's own thread: no frame that a press went into before has the keys for it. */
void view_remotes_page_pressed(struct view_remotes *remotes);

/* Reports, once, when the frame that has the keys was given another agent's document (wb_stats_now_us's clock), 0 when it was not. */
int64_t view_remotes_moved(struct view_remotes *remotes);
uint32_t view_remotes_moves(struct view_remotes *remotes, uint64_t frame);

/*
 * Hands an authenticator's answer to the frame whose window made the request, on the page's own thread.  Reports 0,
 * ENOENT when no frame waits for that request, or ENOMEM.
 */
int view_remotes_authenticator_answer(struct view_remotes *remotes, uint64_t id, const struct browser_authenticator_result *result);

/*
 * Hands a clipboard read's answer to a frame of another agent, on the page's
 * own thread.  Reports 0, ENOENT when the frame has ended, or ENOMEM.
 */
int view_remotes_clipboard_answer(struct view_remotes *remotes, uint64_t frame, uint64_t serial, int answer_error, const struct bind_clipboard_data *data);

/*
 * The view's side of the frames' requests for an authenticator (view.c), for any thread of the view: whether the
 * program has them, a number no other request of the view has, and the program told of a request (or its end).
 */
int view_authenticator_offered(struct browser_view *view);
uint64_t view_authenticator_number(struct browser_view *view);
void view_authenticator_tell(struct browser_view *view, const struct browser_authenticator_request *request);

/* The calls a page gives its iframes of other origins through (frames.c's table holds them). */
int view_remotes_load(void *context, struct page *page, struct dom_element *element, const struct page_remote_response *response);
void view_remotes_close(void *context, struct dom_element *element);
/* Finds again what of each frame of another agent the top-level viewport shows, and tells the frames it changed for. */
void view_remotes_seen(void *context, struct page *page);
/* Finds again whether the parent's drawing lets each frame of another agent show its videos as layers, and tells the frames it changed for. */
void view_remotes_layers(void *context, struct page *page);
/* Has the document a frame of another agent shows go to a fragment of its URL (page_frame_calls' remote_fragment); 0, ENOENT, ENOBUFS or ENOMEM. */
int view_remotes_fragment(void *context, struct dom_element *element, const char *url, int attribute, int replace);
/* A thread that ran windows of the view's agent ends: no frame's list names it, and its queued entries go to the page's thread. */
void view_remotes_runner_gone(struct view_remotes *remotes, void *runner);
uint64_t view_remotes_frame(void *context, const struct dom_element *element, int width, int height, float zoom);

/* Tells the frames the size of the screen in CSS pixels (from the view's script thread). */
void view_remotes_set_screen(struct view_remotes *remotes, int width, int height);
void view_remotes_set_visible(struct view_remotes *remotes, int visible);
void view_remotes_before_unload(void *context, struct dom_element *const *elements, size_t count, uint32_t milliseconds);
const struct bind_remote_calls *view_remotes_parent_calls(void);
extern const struct bind_remote_calls view_remote_parent_calls;

/*
 * The task of the frames that has run longest (1 with its number and how
 * long, 0 when none runs), and the end of a frame's task of a number asked
 * for (0, or ESRCH when no frame runs it), for the question of a page that
 * does not answer (any thread).
 */
int view_remotes_busy(struct view_remotes *remotes, uint32_t *task, uint32_t *milliseconds);
int view_remotes_stop(struct view_remotes *remotes, uint32_t task);

/* Whether a frame has work left by a time on the monotonic clock, for a settle (the view's agent held); a frame found so wakes the page's own thread after its round. */
int view_remotes_working(struct view_remotes *remotes, uint64_t by_ns);

/* The workers of the view (worker.h), which its frames' registry carries the messages of. */
struct view_workers *view_remotes_workers(struct view_remotes *remotes);

/* Counts a present of the view's drawing (its thread): the frames whose animation frames wait for one wake. */
void view_remotes_presented(struct view_remotes *remotes);

/*
 * The actions of the keys that are the view's own, not a page's (the history,
 * reloading and stopping, the page larger, smaller or at its own size, and the
 * program's history and bookmarks):
 * which one a key asks for with the modifiers held
 * (BROWSER_MOD_), and doing it, on the page's own thread (view.c).
 */
#define VIEW_HISTORY_NONE 0
#define VIEW_HISTORY_BACK 1
#define VIEW_HISTORY_FORWARD 2
#define VIEW_HISTORY_RELOAD 3
#define VIEW_HISTORY_STOP 4
#define VIEW_ZOOM_IN 5
#define VIEW_ZOOM_OUT 6
#define VIEW_ZOOM_NONE 7
#define VIEW_FIND_OPEN 8
#define VIEW_FIND_NEXT 9
#define VIEW_FIND_PREVIOUS 10
#define VIEW_LIBRARY_HISTORY 11
#define VIEW_LIBRARY_ADD 12
#define VIEW_LIBRARY_BOOKMARKS 13
#define VIEW_LIBRARY_BAR 14
int view_history_of_key(const char *key, uint32_t modifiers);
void view_history_do(struct browser_view *view, int action);

/*
 * Tells the program, on the page's own thread (view.c), that Tab (backward 1: Shift+Tab) went past an end of a page,
 * which has no focus then; nothing when the page is not the view's page shown, or the program has no focus_left callback.
 */
void view_focus_left(struct browser_view *view, const struct page *page, int backward);

/*
 * Scrolls what is around an iframe whose frame of another agent did not use a wheel or a key, on the page's own thread
 * (view.c): the innermost scroller around it that can move, or the page, by a key's step (a PAGE_SCROLL_) or, for
 * PAGE_SCROLL_NONE, by a wheel's distance in pixels.
 */
void view_scroll_around(struct browser_view *view, struct dom_element *element, int step, double delta_x, double delta_y);
/* The user's press or key went to a frame of another agent: the page shown is touched with it (the page's own thread). */
void view_history_touch(struct browser_view *view);

/* What a frame of another agent answered for the program's scroll gesture, on the page's own thread (view.c): whether something in it moves. */
void view_scroll_answered(struct browser_view *view, uint32_t gesture, int moves);

/* Makes a frame's page on its thread (view.c): the view's fonts, console, loader and instance, the size it is laid out at, its heap's stack to here. */
int view_make_remote_page(struct browser_view *view, const void *stack_base, int width, int height, float zoom, int dark, int screen_width, int screen_height, struct page_heap *shared, struct page **page);

/* Hands forms copied or cut in a frame of another agent to the view's clipboard (view.c), on the page's own thread. */
int view_remote_clipboard_write(struct browser_view *view, struct page *page, const struct bind_clipboard_data *data);
void view_remote_drag_text(struct browser_view *view, struct page *page, const struct bind_clipboard_data *data);

/* Hands a menu asked for in a frame of another agent to the view (view.c), on the page's own thread, with the edits that can be carried out there. */
void view_remote_menu(struct browser_view *view, struct page *page, unsigned edits);

/* Starts a clipboard read on behalf of a frame of another agent (view.c), on the page's own thread. */
int view_remote_clipboard_read(struct browser_view *view, struct page *page, uint64_t frame, uint64_t serial, int wanted, int64_t due_us);

#endif

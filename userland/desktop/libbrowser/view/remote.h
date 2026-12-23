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
 */

#ifndef KEILAND_BROWSER_VIEW_REMOTE_H
#define KEILAND_BROWSER_VIEW_REMOTE_H

#include <browser/browser.h>

#include "paint/paint.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

struct view_remotes;
struct view_frames;
struct page;
struct page_heap;
struct page_pointer;
struct page_remote_response;
struct dom_element;
struct bind_remote_calls;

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

/* Wakes the frames' threads out of the requests they wait for and asks their tasks to end (the view navigates or ends; any thread). */
void view_remotes_abort(struct view_remotes *remotes);

/* The latest scene of a frame, held, and its scroll (paint_frame_lookup; any thread). */
struct paint_scene *view_remotes_scene(void *context, uint64_t frame, layout_unit *scroll_x, layout_unit *scroll_y);

/*
 * Hands a pointer's or a key's input to a frame (its viewport's place for
 * a pointer), on the page's own thread: type is the DOM's event type
 * ("mousemove", "mousedown", "mouseup", "wheel", "keydown", "keyup"), or "leave" when the mouse leaves the frame.
 * Reports 0, or ENOENT when it has ended.
 */
int view_remotes_pointer(struct view_remotes *remotes, uint64_t frame, const char *type, const struct page_pointer *pointer);

/*
 * Hands a finger's input to a frame (its viewport's place), on the page's own thread: what is PAGE_TOUCH_DOWN to
 * PAGE_TOUCH_CANCEL for the finger's pointer events, or VIEW_REMOTE_TAP_PRESS and VIEW_REMOTE_TAP_RELEASE for the
 * mouse events of its tap; contact is the finger's number.  Reports 0, or ENOENT when the frame has ended.
 */
#define VIEW_REMOTE_TAP_PRESS 4
#define VIEW_REMOTE_TAP_RELEASE 5
int view_remotes_touch(struct view_remotes *remotes, uint64_t frame, int what, uint32_t contact, const struct page_pointer *pointer);
int view_remotes_key(struct view_remotes *remotes, uint64_t frame, const char *type, const char *key, const char *code, int repeat, unsigned modifiers);

/*
 * Hands an authenticator's answer to the frame whose window made the request, on the page's own thread.  Reports 0,
 * ENOENT when no frame waits for that request, or ENOMEM.
 */
int view_remotes_authenticator_answer(struct view_remotes *remotes, uint64_t id, const struct browser_authenticator_result *result);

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
/* A thread that ran windows of the view's agent ends: no frame's list names it, and its queued entries go to the page's thread. */
void view_remotes_runner_gone(struct view_remotes *remotes, void *runner);
uint64_t view_remotes_frame(void *context, const struct dom_element *element, int width, int height, float zoom);

/* Tells the frames the size of the screen in CSS pixels (from the view's script thread). */
void view_remotes_set_screen(struct view_remotes *remotes, int width, int height);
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

/* Counts a present of the view's drawing (its thread): the frames whose animation frames wait for one wake. */
void view_remotes_presented(struct view_remotes *remotes);

/* Makes a frame's page on its thread (view.c): the view's fonts, console, loader and instance, the size it is laid out at, its heap's stack to here. */
int view_make_remote_page(struct browser_view *view, const void *stack_base, int width, int height, float zoom, int dark, int screen_width, int screen_height, struct page_heap *shared, struct page **page);

#endif

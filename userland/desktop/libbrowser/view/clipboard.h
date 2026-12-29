/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard of a view (clipboard.c): the keys that copy, cut, paste and
 * select all, what the view asks the program (the clipboard callback of
 * browser.h), the person's paste or cut that waits for the program's answer,
 * during which the person's further input is held so that it reaches the
 * page after the paste or the cut, and the scripts' writes and reads, with
 * the person's answer to whether the page may read.
 */

#ifndef VIEW_CLIPBOARD_H
#define VIEW_CLIPBOARD_H

#include "base/base.h"
#include "bind/bind.h"

#include <browser/browser.h>

#include <stddef.h>
#include <stdint.h>

struct bind_window;
struct page;
struct page_press_mark;

/* The longest text a view puts on the clipboard or takes from it, in bytes. */
#define VIEW_CLIPBOARD_LIMIT	BIND_CLIPBOARD_LIMIT

/* How long the person's input waits for the program's clipboard answer, in microseconds. */
#define CLIPBOARD_WAIT_US	2000000

/* The kinds of input a paste or a cut that waits holds. */
enum view_held_kind {
	VIEW_HELD_KEY,
	VIEW_HELD_BUTTON,
	VIEW_HELD_TAP,
	VIEW_HELD_COMPOSE,
	VIEW_HELD_COMMIT,
	VIEW_HELD_CANCEL
};

/*
 * One input held: its kind, the numbers its call takes, and its strings,
 * which it owns (NULL: none).  made_us is when the program handed it over
 * (wb_stats_now_us's clock).  For the input method's text, session is the
 * page's session it was composed in, or moved says that a press or Tab held
 * before it is to settle that.  mark is the element a press was on (NULL
 * for another input).
 */
struct view_held {
	enum view_held_kind kind;
	int first;
	int second;
	uint32_t modifiers;
	uint32_t before;
	uint32_t after;
	uint32_t contact;
	uint32_t session;
	int moved;
	int64_t made_us;
	float x;
	float y;
	char *text;
	char *code;
	char *typed;
	struct page_press_mark *mark;
};

/* What a script waits for: a write's answer or a read's. */
enum view_clipboard_kind {
	VIEW_CLIPBOARD_WRITE,
	VIEW_CLIPBOARD_READ
};

/*
 * A script's write or read that is not settled: its number, the window whose
 * promise it is, the page of that window (compared only), and when it is
 * given up (0: never).  One of a page that is kept for Back and Forward runs
 * no script until it is shown again: answered then says that the answer
 * came, with error.  A read (all: every form, not the plain text alone)
 * waits its turn until out says that the program was asked, one at a time;
 * asked says that the person was asked too, whether the page may read.
 */
struct view_clipboard_promise {
	uint64_t id;
	struct bind_window *window;
	const struct page *page;
	int64_t due_us;
	int answered;
	int error;
	enum view_clipboard_kind kind;
	int all;
	int asked;
	int out;
};

/*
 * A read of the clipboard a frame of another agent waits for: the request's
 * number, the frame's number, the frame's own paste serial, and when the read
 * is given up on the monotonic microsecond clock.
 */
struct view_clipboard_frame {
	uint64_t id;
	uint64_t frame;
	uint64_t serial;
	int64_t due_us;
};

/*
 * A view's clipboard, on the thread that runs the page.
 *
 * waiting is the number of the person's request the inputs are held for (0:
 * none), a read, or with cutting the write of a cut, whose text is
 * cut_text; page is the page it is for (compared only), last the last
 * number given and writer whose the write under way in the callback is (a
 * PAGE_CLIPBOARD_*).
 *
 * held are the inputs since (struct view_held), from held_next on.  One
 * time, up to due_us, is theirs: what is asked while they are carried out
 * (draining) waits for no longer, and once an answer did not come (lost)
 * nothing among them is asked for again.  crowded says that some were
 * refused for want of room; moves that a press or Tab is among them;
 * session is the input method's session after the last of those was carried
 * out; dropped has the buttons whose press was dropped, and astray says
 * that text goes nowhere until the next press, as the last one was dropped.
 *
 * promises are the writes and reads scripts wait for (struct
 * view_clipboard_promise).  frames are the reads frames of other agents wait
 * for (struct view_clipboard_frame).  read_state is a BIND_CLIPBOARD_STATE_*:
 * whether the person has let the page of origin read_origin read;
 * read_dismissed counts the questions of this page closed with no answer.
 */
struct view_clipboard {
	uint64_t waiting;
	int cutting;
	struct wb_buffer cut_text;
	const struct page *page;
	uint64_t last;
	int writer;
	int64_t due_us;
	int draining;
	int lost;
	struct wb_vector held;
	size_t held_next;
	int crowded;
	int moves;
	uint32_t session;
	uint32_t dropped;
	int astray;
	struct wb_vector promises;
	struct wb_vector frames;
	struct bind_origin read_origin;
	int read_state;
	int read_dismissed;

	/* The page shown is being left (from view_clipboard_abandon until view_clipboard_shown): it asks and reads nothing. */
	int leaving;
};

void view_clipboard_init(struct view_clipboard *clipboard);
void view_clipboard_release(struct view_clipboard *clipboard, struct page *page);
int view_clipboard_command_of(const char *key, const char *code, uint32_t modifiers, int *command);
int view_clipboard_key(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, const char *key, const char *code, int repeat, uint32_t modifiers, int *handled);
int view_clipboard_put(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, int writer, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
void view_clipboard_forget(struct view_clipboard *clipboard, struct browser_view *view, const struct browser_callbacks *callbacks, uint64_t id);
int view_clipboard_read(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, struct bind_window *window, int all, uint64_t *id);
int view_clipboard_read_state(struct view_clipboard *clipboard, struct page *page);
int view_clipboard_frame_read(struct view_clipboard *clipboard, struct browser_view *view, const struct browser_callbacks *callbacks, uint64_t frame, uint64_t serial, int wanted, int64_t due_us);
int view_clipboard_hold(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct view_held *input, int *held);
int view_clipboard_answer(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, uint64_t id, int error, const struct bind_clipboard_data *data);
int view_clipboard_timeout(const struct view_clipboard *clipboard);
void view_clipboard_expire(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks);
void view_clipboard_resume(struct view_clipboard *clipboard, struct page *page);
void view_clipboard_abandon(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks);
void view_clipboard_shown(struct view_clipboard *clipboard);

/* Copies the forms of the engine's types among an answer's items into data, which the caller releases (empty with an error); reports the answer's error, EINVAL for an answer browser.h does not allow, EFBIG for a form over the limit, or ENOMEM. */
int view_clipboard_accept(int error, const struct browser_clipboard_item *items, size_t count, struct bind_clipboard_data *data);

/* A request of the callback, copied for the program's thread, with its items (one allocation, which free lets go). */
struct browser_clipboard_request *view_clipboard_request_copy(const struct browser_clipboard_request *request);

/* What the clipboard asks of its view (view.c): the clipboard, the page shown, when the input that runs was made (0: it did not wait), and the place of the document a point of the view is over, once the page is laid out. */
struct view_clipboard *view_clipboard_of(struct browser_view *view);
const struct browser_callbacks *view_clipboard_callbacks(struct browser_view *view);
struct page *view_clipboard_page(struct browser_view *view);
int64_t view_input_time(const struct browser_view *view);
void view_clipboard_spot(struct browser_view *view, float x, float y, int *page_x, int *page_y);
int view_clipboard_frame_reply(struct browser_view *view, uint64_t frame, uint64_t serial, int error, const struct bind_clipboard_data *data);

#endif

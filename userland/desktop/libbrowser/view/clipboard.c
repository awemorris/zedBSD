/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard of a view (clipboard.h).
 *
 * A copy hands its forms to the program and goes on.  A paste asks the
 * program for the clipboard, and a cut asks it to take the text, and both
 * go on when the answer comes: the page's thread does not wait, and an
 * owner of the clipboard that never answers costs the person that paste
 * only.  What is cut leaves its field only once the program has it.  What
 * the person types and presses meanwhile is held and carried out after, in
 * its order, each as when it was made, so that text typed for one origin's
 * document never reaches another's.  All that is asked while inputs are held
 * shares one wait of CLIPBOARD_WAIT_US.  A page that is no longer shown when
 * the answer comes gets nothing.
 *
 * A script's read asks the person first, through the program, unless the
 * person has answered for this page already: the record of that answer is
 * the view's, in memory only.  An allowed origin is read without a question
 * while the tab shows a page of that origin; a blocked page stays blocked
 * until it is left or reloaded, as does one whose question the person closed
 * three times.  Reads are asked of the program one at a time, in their
 * order; the program's question has no time limit.
 *
 * Nothing here logs what is copied or pasted, nor how long it is.
 */

#include "view/clipboard.h"
#include "base/stats.h"
#include "bind/internal.h"
#include "page/page.h"
#include "view/frames.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The presses that are held at most while a paste or a cut waits. */
#define CLIPBOARD_HELD_MAX	1024U

/* The most concurrent clipboard reads kept for frames of other agents. */
#define CLIPBOARD_FRAMES_MAX	16U

/* How many questions the person closes without an answer before a page is taken to be blocked. */
#define CLIPBOARD_DISMISS_MAX	3

/* The types a paste asks for when a listener of the paste event is there, the one liked most first (the picture of another format is not read). */
static const int clipboard_reads[] = { BIND_CLIPBOARD_HTML, BIND_CLIPBOARD_PNG, BIND_CLIPBOARD_WEB, BIND_CLIPBOARD_PLAIN };

static int clipboard_spent(const struct view_clipboard *clipboard);
static void clipboard_wait(struct view_clipboard *clipboard, struct page *page, uint64_t id, int cutting);
static int clipboard_ask(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, int wanted);
static int clipboard_finish(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, int error, const struct bind_clipboard_data *data);
static int clipboard_settle(struct view_clipboard *clipboard, const struct page *page, size_t index, int error, const struct bind_clipboard_data *data);
static void clipboard_settle_answered(struct view_clipboard *clipboard, const struct page *page);
static void clipboard_remove(struct view_clipboard *clipboard, uint64_t id);
static void clipboard_frame_remove(struct view_clipboard *clipboard, size_t index);
static size_t clipboard_read_items(struct browser_clipboard_item *items, int all);
static void clipboard_read_next(struct view_clipboard *clipboard, struct browser_view *view, const struct browser_callbacks *callbacks);
static int clipboard_read_answer(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, size_t index, int error, const struct bind_clipboard_data *data);
static void clipboard_read_record(struct view_clipboard *clipboard, struct page *page, int error);
static void clipboard_read_leave(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks);
static void clipboard_cancel(struct browser_view *view, const struct browser_callbacks *callbacks, uint64_t id);
static int clipboard_is_down(const struct view_held *input);
static int clipboard_is_press(const struct view_held *input);
static int clipboard_moves(const struct view_held *input);
static int clipboard_pair_held(const struct view_clipboard *clipboard, const struct view_held *input);
static void clipboard_rest(struct view_clipboard *clipboard);
static int clipboard_run(struct view_clipboard *clipboard, struct browser_view *view);
static int clipboard_carry_out(struct view_clipboard *clipboard, struct browser_view *view, struct view_held *input);
static int clipboard_carry(struct browser_view *view, const struct view_held *input);
static int clipboard_copy(const char *text, char **copy);
static void clipboard_held_free(struct view_held *input, struct page *page);

/* Starts a view's clipboard: nothing is asked for, nothing held. */
void
view_clipboard_init(
	struct view_clipboard *clipboard)
{
	memset(clipboard, 0, sizeof(*clipboard));
	wb_buffer_init(&clipboard->cut_text);
	wb_vector_init(&clipboard->held, sizeof(struct view_held));
	wb_vector_init(&clipboard->promises, sizeof(struct view_clipboard_promise));
	wb_vector_init(&clipboard->frames, sizeof(struct view_clipboard_frame));
}

/* Ends a view's clipboard, before the page shown goes: what was held is let go. */
void
view_clipboard_release(
	struct view_clipboard *clipboard,
	struct page *page)
{
	size_t index;

	/* The inputs not carried out. */
	for (index = clipboard->held_next; index < clipboard->held.count; index++)
		clipboard_held_free(wb_vector_at(&clipboard->held, index), page);
	wb_vector_release(&clipboard->held);
	clipboard->held_next = 0;

	/* What was waited for. */
	clipboard->waiting = 0;
	clipboard->page = NULL;
	wb_buffer_release(&clipboard->cut_text);
	wb_vector_release(&clipboard->promises);
	wb_vector_release(&clipboard->frames);
}

/* Does what a key asks of the clipboard; *handled is 0 for a key that asks nothing of it. */
int
view_clipboard_key(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks,
	const char *key,
	const char *code,
	int repeat,
	uint32_t modifiers,
	int *handled)
{
	int command;
	int known;
	int spent;
	int wanted;
	int letter;
	int error;

	/* The command of the key. */
	*handled = 0;
	known = view_clipboard_command_of(key, code, modifiers, &command);
	if (!known)
		return 0;
	*handled = 1;

	/* A key pressed anew, with nothing held, asks again after an answer that never came. */
	if (!repeat && !clipboard->draining)
		clipboard->lost = 0;

	/* A copy, a cut or a select-all is the page's. */
	if (command != BIND_CLIPBOARD_PASTE) {
		error = page_clipboard_command(page, command);
		if (error != 0)
			return error;

		/* Succeeded: the command is carried out, or the page canceled it. */
		return 0;
	}

	/* A key kept down pastes no more once the program did not answer at once, and no paste is asked for past the time there is. */
	if (repeat && (clipboard->draining || clipboard->lost))
		return 0;
	spent = clipboard_spent(clipboard);
	if (spent)
		return 0;

	/* The clipboard is not read for a page where nobody takes a paste. */
	error = page_clipboard_wants_paste(page, &wanted);
	if (error != 0)
		return error;

	/* Nobody takes one. */
	if (wanted == PAGE_CLIPBOARD_WANTS_NOTHING)
		return 0;

	/* Ctrl+Shift+V pastes the plain text alone. */
	letter = page_key_letter(key, code);
	if (letter == 'v' && (modifiers & BROWSER_MOD_SHIFT) != 0U)
		wanted = PAGE_CLIPBOARD_WANTS_TEXT;

	/* The program is asked first; the page hears of the paste when what it holds is here. */
	error = clipboard_ask(clipboard, view, page, callbacks, wanted);
	if (error != 0)
		return error;

	/* Succeeded: the paste is under way, or over. */
	return 0;
}

/*
 * Hands the forms a page copies to the program, for the writer (a
 * PAGE_CLIPBOARD_*): *id is the write's number.  The person's cut goes on
 * when the answer comes (page_clipboard_cut_finish), and so does the promise
 * of a script's write in window (bind_clipboard_written); an error here
 * says that there is nothing to wait for.
 */
int
view_clipboard_put(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks,
	int writer,
	struct bind_window *window,
	const struct bind_clipboard_data *data,
	uint64_t *id)
{
	struct browser_clipboard_request request;
	const struct browser_clipboard_item *plain;
	struct view_clipboard_promise promise;
	int spent;
	int error;

	/* A program without a clipboard. */
	*id = 0;
	if (callbacks->clipboard == NULL)
		return ENOTSUP;

	/* A script's promise is kept until the answer. */
	*id = ++clipboard->last;
	if (writer == PAGE_CLIPBOARD_PROMISE) {
		memset(&promise, 0, sizeof(promise));
		promise.id = *id;
		promise.window = window;
		promise.page = page;
		promise.due_us = wb_stats_now_us() + CLIPBOARD_WAIT_US;
		error = wb_vector_push(&clipboard->promises, &promise);
		if (error != 0)
			return error;
	}

	/* A cut keeps its text, to find it there still when the answer comes; one made past the time there is takes nothing out. */
	if (writer == PAGE_CLIPBOARD_CUT) {
		spent = clipboard_spent(clipboard);
		if (spent || clipboard->waiting != 0) {
			writer = PAGE_CLIPBOARD_PERSON;
			page_clipboard_drop(page);
		} else {
			wb_buffer_clear(&clipboard->cut_text);
			plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
			error = 0;
			if (plain != NULL)
				error = wb_buffer_append(&clipboard->cut_text, plain->data, plain->length);

			/* A cut without its text is not made. */
			if (error != 0)
				return error;
			clipboard_wait(clipboard, page, *id, 1);
		}
	}

	/* The program's callback takes a copy, and may answer from inside; the forms are in the richest first order. */
	memset(&request, 0, sizeof(request));
	request.id = *id;
	request.operation = BROWSER_CLIPBOARD_WRITE;
	request.items = data->items;
	request.item_count = data->count;
	clipboard->writer = writer;
	error = callbacks->clipboard(callbacks->context, view, &request);
	if (error == 0)
		return 0;

	/* What it returns is the answer, to whoever waits for one. */
	if (writer != PAGE_CLIPBOARD_CUT && writer != PAGE_CLIPBOARD_PROMISE)
		return error;
	error = view_clipboard_answer(clipboard, view, page, request.id, error, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the write is answered. */
	return 0;
}

/*
 * Forgets a write or a read whose promise is gone with its window.  A read
 * the program was asked is cancelled, so that its question goes, and the
 * next is asked.
 */
void
view_clipboard_forget(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	const struct browser_callbacks *callbacks,
	uint64_t id)
{
	const struct view_clipboard_promise *promise;
	size_t index;
	int out;

	/* Whether it is a read the program was asked. */
	out = 0;
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->id == id && promise->kind == VIEW_CLIPBOARD_READ && promise->out && !promise->answered)
			out = 1;
	}
	clipboard_remove(clipboard, id);

	/* The program lets it go, and the next one is asked. */
	if (out) {
		clipboard_cancel(view, callbacks, id);
		clipboard_read_next(clipboard, view, callbacks);
	}
}

/*
 * Keeps a script's read for a window of the page shown (all: every form,
 * not the plain text alone), and asks the program for it when its turn
 * comes: *id is its number, and its answer settles the promise
 * (bind_clipboard_read_done).  An error here says that there is nothing to
 * wait for.
 */
int
view_clipboard_read(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks,
	struct bind_window *window,
	int all,
	uint64_t *id)
{
	struct view_clipboard_promise promise;
	int error;

	/* A program without a clipboard. */
	*id = 0;
	if (callbacks->clipboard == NULL)
		return ENOTSUP;

	/* A page being left asks nobody: what it asked now would be answered for the page shown after it. */
	if (clipboard->leaving)
		return EPERM;

	/* The read waits in line. */
	*id = ++clipboard->last;
	memset(&promise, 0, sizeof(promise));
	promise.id = *id;
	promise.window = window;
	promise.page = page;
	promise.kind = VIEW_CLIPBOARD_READ;
	promise.all = all;
	error = wb_vector_push(&clipboard->promises, &promise);
	if (error != 0)
		return error;

	/* The program is asked, when no other read is. */
	clipboard_read_next(clipboard, view, callbacks);

	/* Succeeded: the answer comes, or came. */
	return 0;
}

/* Tells whether the person has let the page shown read the clipboard (a BIND_CLIPBOARD_STATE_*). */
int
view_clipboard_read_state(
	struct view_clipboard *clipboard,
	struct page *page)
{
	const struct bind_origin *origin;
	int same;

	/* A page being left may not read. */
	if (clipboard->leaving)
		return BIND_CLIPBOARD_STATE_DENIED;

	/* An answer for another origin is none for this page. */
	origin = bind_window_origin(page->window);
	same = bind_origin_same(&clipboard->read_origin, origin);
	if (!same) {
		clipboard->read_origin = *origin;
		clipboard->read_state = BIND_CLIPBOARD_STATE_PROMPT;
	}

	/* Succeeded: what the person answered. */
	return clipboard->read_state;
}

/*
 * Asks the program for the clipboard on behalf of a frame of another agent.
 *
 * Tracks the pending request independently of the main page's waiting slot so
 * the main page's input is not held; the frame's own thread orders its inputs.
 */
int
view_clipboard_frame_read(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	const struct browser_callbacks *callbacks,
	uint64_t frame,
	uint64_t serial,
	int wanted,
	int64_t due_us)
{
	struct view_clipboard_frame entry;
	struct browser_clipboard_request request;
	struct browser_clipboard_item items[BIND_CLIPBOARD_TYPES];
	int64_t now_us;
	int64_t limit_us;
	size_t count;
	int all;
	int error;

	/* Refuses a read while the page shown is being left. */
	if (clipboard->leaving) {
		(void)view_clipboard_frame_reply(view, frame, serial, ECANCELED, NULL);
		return 0;
	}

	/* Answers immediately when the program provides no clipboard callback. */
	if (callbacks->clipboard == NULL) {
		(void)view_clipboard_frame_reply(view, frame, serial, ENOTSUP, NULL);
		return 0;
	}

	/* Enforces the upper bound on concurrent frame clipboard reads. */
	if (clipboard->frames.count >= CLIPBOARD_FRAMES_MAX) {
		(void)view_clipboard_frame_reply(view, frame, serial, EAGAIN, NULL);
		return 0;
	}

	/* Uses the frame's shared deadline, bounded to one wait window. */
	now_us = wb_stats_now_us();
	limit_us = now_us + CLIPBOARD_WAIT_US;
	if (due_us <= 0 || due_us > limit_us)
		due_us = limit_us;

	/* Rejects a read whose shared deadline has already elapsed. */
	if (now_us >= due_us) {
		(void)view_clipboard_frame_reply(view, frame, serial, ETIMEDOUT, NULL);
		return 0;
	}

	/* Allocates a request id and records the frame read before invoking the callback. */
	clipboard->last++;
	memset(&entry, 0, sizeof(entry));
	entry.id = clipboard->last;
	entry.frame = frame;
	entry.serial = serial;
	entry.due_us = due_us;
	error = wb_vector_push(&clipboard->frames, &entry);
	if (error != 0) {
		(void)view_clipboard_frame_reply(view, frame, serial, error, NULL);
		return error;
	}

	/* Builds the requested MIME types matching the main page's paste request. */
	all = 0;
	if (wanted == PAGE_CLIPBOARD_WANTS_ALL)
		all = 1;
	count = clipboard_read_items(items, all);
	memset(&request, 0, sizeof(request));
	request.id = entry.id;
	request.operation = BROWSER_CLIPBOARD_READ;
	request.items = items;
	request.item_count = count;
	request.limit = VIEW_CLIPBOARD_LIMIT;

	/* Submits the read to the program; a synchronous error becomes the answer unless already answered. */
	error = callbacks->clipboard(callbacks->context, view, &request);
	if (error == 0)
		return 0;

	/* Delivers the immediate failure through the normal answer path. */
	error = view_clipboard_answer(clipboard, view, view_clipboard_page(view), request.id, error, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the frame read has been answered. */
	return 0;
}

/*
 * Holds an input while a paste or a cut waits for the program, with its own
 * copies of the strings; *held is 0 when none does.  ENOBUFS refuses one
 * that comes after too many, and the release that belongs to it is then
 * dropped too.
 */
int
view_clipboard_hold(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct view_held *input,
	int *held)
{
	struct view_held kept;
	int page_x;
	int page_y;
	int down;
	int press;
	int moves;
	int paired;
	int error;

	/* Nothing waits: the input goes to the page now. */
	*held = 0;
	if (clipboard->waiting == 0)
		return 0;
	*held = 1;

	/* A person does not type this much in the time an answer takes. */
	down = clipboard_is_down(input);
	if (down && clipboard->held.count - clipboard->held_next >= CLIPBOARD_HELD_MAX) {
		clipboard->crowded = 1;
		return ENOBUFS;
	}

	/* The release of what was refused goes the same way (a press given up is carried out whatever was refused). */
	if (!down && clipboard->crowded && input->kind != VIEW_HELD_CANCEL) {
		paired = clipboard_pair_held(clipboard, input);
		if (!paired)
			return 0;
	}

	/* When it was made: when the program handed it over, or now. */
	kept = *input;
	kept.made_us = view_input_time(view);
	if (kept.made_us == 0)
		kept.made_us = wb_stats_now_us();

	/* The session an input method's text is of, unless a press or Tab before it is to say. */
	kept.session = 0;
	if (page != NULL)
		kept.session = page_compose_session(page);
	kept.moved = clipboard->moves;

	/* Its strings, and what a press is on. */
	kept.text = NULL;
	kept.code = NULL;
	kept.typed = NULL;
	kept.mark = NULL;
	error = clipboard_copy(input->text, &kept.text);
	if (error == 0)
		error = clipboard_copy(input->code, &kept.code);
	if (error == 0)
		error = clipboard_copy(input->typed, &kept.typed);
	press = clipboard_is_press(input);
	if (error == 0 && page != NULL && press) {
		view_clipboard_spot(view, input->x, input->y, &page_x, &page_y);
		error = page_press_mark(page, page_x, page_y, &kept.mark);
	}
	if (error == 0)
		error = wb_vector_push(&clipboard->held, &kept);
	if (error != 0) {
		clipboard_held_free(&kept, page);
		return error;
	}

	/* What the input method composes from now on is for where it leaves the focus. */
	moves = clipboard_moves(input);
	if (moves)
		clipboard->moves = 1;

	/* Succeeded: the answer carries it out. */
	return 0;
}

/*
 * Takes the program's answer to a request: a read's forms (NULL: there are
 * none) are pasted, a cut's text leaves its field, then what was held is
 * carried out; or a script's promise is settled.  The answer to a request
 * that is over is dropped.
 *
 * The callbacks of the view are needed to ask for the next script's read.
 */
int
view_clipboard_answer(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	uint64_t id,
	int error,
	const struct bind_clipboard_data *data)
{
	const struct view_clipboard_promise *promise;
	const struct view_clipboard_frame *frame_entry;
	struct view_clipboard_frame answered_frame;
	const struct browser_callbacks *callbacks;
	size_t index;
	int reply_error;

	/* A frame of another agent's read, removed before forwarding the answer. */
	if (id != 0) {
		for (index = 0; index < clipboard->frames.count; index++) {
			frame_entry = wb_vector_at(&clipboard->frames, index);
			if (frame_entry->id != id)
				continue;
			answered_frame = *frame_entry;
			clipboard_frame_remove(clipboard, index);
			reply_error = view_clipboard_frame_reply(view,
								 answered_frame.frame,
								 answered_frame.serial,
								 error,
								 data);
			if (reply_error == ENOMEM)
				return ENOMEM;

			/* Succeeded: the answer was forwarded to the frame, or the frame is gone. */
			return 0;
		}
	}

	/* The person's paste or cut. */
	if (id != 0 && clipboard->waiting == id) {
		error = clipboard_finish(clipboard, view, page, error, data);
		if (error == ENOMEM)
			return ENOMEM;
		return 0;
	}

	/* A script's promise. */
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->id != id)
			continue;
		if (promise->kind == VIEW_CLIPBOARD_READ) {
			callbacks = view_clipboard_callbacks(view);
			error = clipboard_read_answer(clipboard, view, page, callbacks, index, error, data);
		} else {
			error = clipboard_settle(clipboard, page, index, error, NULL);
		}
		if (error == ENOMEM)
			return ENOMEM;
		return 0;
	}

	/* Succeeded: nobody waits for it. */
	return 0;
}

/* How long until an answer is given up, in milliseconds (-1: none is waited for). */
int
view_clipboard_timeout(
	const struct view_clipboard *clipboard)
{
	const struct view_clipboard_promise *promise;
	const struct view_clipboard_frame *frame_entry;
	int64_t due_us;
	int64_t left;
	size_t index;
	int waits;

	/* The person's, the scripts', and the remote frames'. */
	waits = 0;
	due_us = 0;
	if (clipboard->waiting != 0) {
		waits = 1;
		due_us = clipboard->due_us;
	}
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->answered || promise->due_us == 0)
			continue;
		if (!waits || promise->due_us < due_us)
			due_us = promise->due_us;
		waits = 1;
	}
	for (index = 0; index < clipboard->frames.count; index++) {
		frame_entry = wb_vector_at(&clipboard->frames, index);
		if (!waits || frame_entry->due_us < due_us)
			due_us = frame_entry->due_us;
		waits = 1;
	}
	if (!waits)
		return -1;

	/* The time left, rounded up. */
	left = due_us - wb_stats_now_us();
	if (left < 0)
		return 0;
	return (int)(left / 1000) + 1;
}

/* Gives up what the program did not answer in time: a paste of which the page hears nothing, a cut that takes nothing out, a promise that fails. */
void
view_clipboard_expire(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks)
{
	const struct view_clipboard_promise *promise;
	const struct view_clipboard_frame *frame_entry;
	struct view_clipboard_frame expired_frame;
	uint64_t id;
	int64_t now;
	size_t index;
	int cutting;
	int read;

	/* The remote frames' reads whose wait has expired. */
	now = wb_stats_now_us();
	index = 0;
	while (index < clipboard->frames.count) {
		frame_entry = wb_vector_at(&clipboard->frames, index);
		if (now >= frame_entry->due_us) {
			expired_frame = *frame_entry;
			clipboard_frame_remove(clipboard, index);
			clipboard_cancel(view, callbacks, expired_frame.id);
			(void)view_clipboard_frame_reply(view, expired_frame.frame, expired_frame.serial, ETIMEDOUT, NULL);
		} else {
			index++;
		}
	}

	/* The scripts' (one that is settled may ask for another, which has its own time). */
	index = 0;
	while (index < clipboard->promises.count) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (!promise->answered && promise->due_us != 0 && now >= promise->due_us) {
			/* The program lets a read go, and the next one is asked. */
			read = promise->kind == VIEW_CLIPBOARD_READ;
			if (read)
				clipboard_cancel(view, callbacks, promise->id);
			(void)clipboard_settle(clipboard, page, index, ETIMEDOUT, NULL);
			if (read)
				clipboard_read_next(clipboard, view, callbacks);
			index = 0;
		} else {
			index++;
		}
	}

	/* The person's, unless it has time left. */
	if (clipboard->waiting == 0 || now < clipboard->due_us)
		return;
	id = clipboard->waiting;
	cutting = clipboard->cutting;
	clipboard->waiting = 0;
	clipboard->cutting = 0;
	clipboard->lost = 1;
	wb_buffer_clear(&clipboard->cut_text);

	/* The page forgets it, and the program may let a read go. */
	if (page != NULL && page == clipboard->page)
		page_clipboard_drop(page);
	clipboard->page = NULL;
	if (!cutting)
		clipboard_cancel(view, callbacks, id);

	/* What the person did meanwhile. */
	(void)clipboard_run(clipboard, view);
}

/* A page that was kept is shown again: its scripts hear of the answers that came meanwhile. */
void
view_clipboard_resume(
	struct view_clipboard *clipboard,
	struct page *page)
{
	/* Each of the page's answered ones. */
	clipboard_settle_answered(clipboard, page);
}

/*
 * The page shown is about to be left: the paste or the cut that waits was for
 * it, and so was what is held, and it reads no more until another page is
 * shown (view_clipboard_shown).
 */
void
view_clipboard_abandon(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks)
{
	const struct view_clipboard_frame *frame_entry;
	uint64_t id;
	size_t index;
	int cutting;

	/* Cancels and drops any remote frames' reads belonging to the page being left. */
	while (clipboard->frames.count > 0) {
		frame_entry = wb_vector_at(&clipboard->frames, 0);
		id = frame_entry->id;
		clipboard_frame_remove(clipboard, 0);
		clipboard_cancel(view, callbacks, id);
	}

	/* The inputs for the page. */
	for (index = clipboard->held_next; index < clipboard->held.count; index++)
		clipboard_held_free(wb_vector_at(&clipboard->held, index), page);
	clipboard_rest(clipboard);

	/* The scripts' reads, and what the person answered for the page; no more of them until another is shown. */
	clipboard->leaving = 1;
	clipboard_read_leave(clipboard, view, page, callbacks);

	/* Nothing waits. */
	id = clipboard->waiting;
	if (id == 0)
		return;

	/* The page forgets what it asked, and the program may let a read go. */
	cutting = clipboard->cutting;
	clipboard->waiting = 0;
	clipboard->cutting = 0;
	clipboard->page = NULL;
	wb_buffer_clear(&clipboard->cut_text);
	if (page != NULL)
		page_clipboard_drop(page);
	if (!cutting)
		clipboard_cancel(view, callbacks, id);
}

/* Another page is shown: its scripts may read. */
void
view_clipboard_shown(
	struct view_clipboard *clipboard)
{
	clipboard->leaving = 0;
}

/* Copies the forms of the engine's types among an answer's items, and checks the answer (clipboard.h). */
int
view_clipboard_accept(
	int error,
	const struct browser_clipboard_item *items,
	size_t count,
	struct bind_clipboard_data *data)
{
	const struct browser_clipboard_item *found;
	size_t index;
	int added;

	/* An answer with an error has no items, and one that has them says where they are. */
	bind_clipboard_data_init(data);
	if (error < 0)
		return EINVAL;
	if (error != 0 && count != 0)
		return EINVAL;
	if (error != 0)
		return error;
	if (items == NULL && count != 0)
		return EINVAL;

	/* Each item says its type and where its bytes are. */
	for (index = 0; index < count; index++) {
		if (items[index].type == NULL)
			return EINVAL;
		if (items[index].data == NULL && items[index].length != 0)
			return EINVAL;
	}

	/* The first form of each of the engine's types; other types are passed over. */
	for (index = 0; index < count; index++) {
		found = bind_clipboard_data_find(data, items[index].type);
		if (found != NULL)
			continue;

		/* A copy of the form. */
		added = bind_clipboard_data_add(data, items[index].type, items[index].data, items[index].length);
		if (added != 0 && added != EINVAL) {
			/* One that is too long is not cut, and there is nothing to paste without memory for all. */
			bind_clipboard_data_release(data);
			return added;
		}
	}

	/* Succeeded: data has what there is to paste. */
	return 0;
}

/* Copies a request with its items, for the program's thread. */
struct browser_clipboard_request *
view_clipboard_request_copy(
	const struct browser_clipboard_request *request)
{
	struct {
		struct browser_clipboard_request request;
		struct browser_clipboard_item items[BIND_CLIPBOARD_TYPES];
	} *copy;
	const struct browser_clipboard_item *item;
	size_t total;
	size_t count;
	size_t index;
	size_t number;
	char *data;
	int same;

	/* The record, its items and their bytes (each with a NUL after it) in one block. */
	total = 0;
	for (index = 0; index < request->item_count; index++)
		total += request->items[index].length + 1U;

	/* The block. */
	copy = malloc(sizeof(*copy) + total);
	if (copy == NULL)
		return NULL;
	copy->request = *request;
	copy->request.items = NULL;
	copy->request.item_count = 0;

	/* Each item, whose type is the table's own string; the types a read asks for have no bytes. */
	data = (char *)(copy + 1);
	count = 0;
	for (index = 0; index < request->item_count && count < BIND_CLIPBOARD_TYPES; index++) {
		item = &request->items[index];
		for (number = 0; number < BIND_CLIPBOARD_TYPES; number++) {
			same = strcmp(item->type, bind_clipboard_types[number]);
			if (same == 0)
				break;
		}

		/* A type the engine does not carry is not asked. */
		if (number == BIND_CLIPBOARD_TYPES)
			continue;

		/* Its type and, when it has bytes, where they are copied. */
		copy->items[count].type = bind_clipboard_types[number];
		copy->items[count].data = NULL;
		copy->items[count].length = item->length;
		if (item->data != NULL) {
			memcpy(data, item->data, item->length);
			data[item->length] = '\0';
			copy->items[count].data = data;
			data += item->length + 1U;
		}

		/* One more item of the copy. */
		count++;
	}

	/* The items the copy has. */
	if (count != 0) {
		copy->request.items = copy->items;
		copy->request.item_count = count;
	}

	/* The copy, which free lets go. */
	return &copy->request;
}

/*
 * Finds the clipboard's command of a key.
 *
 * Recognizes the dedicated Copy, Cut and Paste keys, Ctrl with C, X, V or A
 * (and Ctrl+Shift+V), and Ctrl+Insert, Shift+Insert and Shift+Delete.
 */
int
view_clipboard_command_of(
	const char *key,
	const char *code,
	uint32_t modifiers,
	int *command)
{
	static const struct {
		const char *name;
		uint32_t modifiers;
		int command;
	} names[] = {
		{ "Copy", 0U, BIND_CLIPBOARD_COPY },
		{ "Cut", 0U, BIND_CLIPBOARD_CUT },
		{ "Paste", 0U, BIND_CLIPBOARD_PASTE },
		{ "Insert", BROWSER_MOD_CTRL, BIND_CLIPBOARD_COPY },
		{ "Insert", BROWSER_MOD_SHIFT, BIND_CLIPBOARD_PASTE },
		{ "Delete", BROWSER_MOD_SHIFT, BIND_CLIPBOARD_CUT }
	};
	uint32_t held;
	size_t index;
	int same;
	int letter;

	/* The keys that say it, alone or with the one modifier they need. */
	held = modifiers & (BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT | BROWSER_MOD_ALT | BROWSER_MOD_META);
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		same = strcmp(key, names[index].name);
		if (same == 0 && (names[index].modifiers == 0U || names[index].modifiers == held)) {
			*command = names[index].command;
			return 1;
		}
	}

	/* A letter with Ctrl alone; only V takes Shift too. */
	letter = page_key_letter(key, code);
	if (letter == 'v' && held == (BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT)) {
		*command = BIND_CLIPBOARD_PASTE;
		return 1;
	}
	if (held != BROWSER_MOD_CTRL)
		return 0;

	/* By the letter. */
	switch (letter) {
	case 'c':
		*command = BIND_CLIPBOARD_COPY;
		return 1;
	case 'x':
		*command = BIND_CLIPBOARD_CUT;
		return 1;
	case 'v':
		*command = BIND_CLIPBOARD_PASTE;
		return 1;
	case 'a':
		*command = BIND_CLIPBOARD_SELECT_ALL;
		return 1;
	default:
		break;
	}

	/* Another key. */
	return 0;
}

/* Tells whether the inputs held have used up the time that is theirs: what one of them asks is not waited for. */
static int
clipboard_spent(
	const struct view_clipboard *clipboard)
{
	int64_t now;

	/* The first request starts the time. */
	if (!clipboard->draining)
		return 0;
	if (clipboard->lost)
		return 1;

	/* What is left of it. */
	now = wb_stats_now_us();
	if (now >= clipboard->due_us)
		return 1;
	return 0;
}

/* The person's input waits for a request from now on; the time is the first one's while inputs held are carried out. */
static void
clipboard_wait(
	struct view_clipboard *clipboard,
	struct page *page,
	uint64_t id,
	int cutting)
{
	clipboard->waiting = id;
	clipboard->cutting = cutting;
	clipboard->page = page;
	if (!clipboard->draining)
		clipboard->due_us = wb_stats_now_us() + CLIPBOARD_WAIT_US;
}

/* Asks the program for the clipboard, for a paste into the page that takes what wanted says (a PAGE_CLIPBOARD_WANTS_*). */
static int
clipboard_ask(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks,
	int wanted)
{
	struct browser_clipboard_request request;
	struct browser_clipboard_item items[BIND_CLIPBOARD_TYPES];
	size_t count;
	int all;
	int error;

	/* The document the paste is for, which the page keeps. */
	error = page_clipboard_expect(page);
	if (error != 0)
		return error;

	/* The read under way from now on: the answer may come from inside the callback. */
	clipboard->last++;
	clipboard_wait(clipboard, page, clipboard->last, 0);
	/* The types it takes, the one it likes most first; the plain text alone without a listener. */
	all = 0;
	if (wanted == PAGE_CLIPBOARD_WANTS_ALL)
		all = 1;
	count = clipboard_read_items(items, all);

	/* The request, of which the program is told once. */
	memset(&request, 0, sizeof(request));
	request.id = clipboard->last;
	request.operation = BROWSER_CLIPBOARD_READ;
	request.items = items;
	request.item_count = count;
	request.limit = VIEW_CLIPBOARD_LIMIT;
	error = ENOTSUP;
	if (callbacks->clipboard != NULL)
		error = callbacks->clipboard(callbacks->context, view, &request);
	if (error == 0)
		return 0;

	/* What it returns is the answer, unless it gave one. */
	error = view_clipboard_answer(clipboard, view, page, request.id, error, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the paste is over, with nothing. */
	return 0;
}

/* Ends the paste or the cut that waits, with the program's answer, then carries out what was held. */
static int
clipboard_finish(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	int error,
	const struct bind_clipboard_data *data)
{
	struct wb_buffer cut;
	const struct bind_clipboard_data *pasted;
	uint64_t frame;
	int cutting;
	int shown;
	int status;
	int run;

	/* It waits no more (what follows may ask again). */
	cutting = clipboard->cutting;
	shown = 0;
	if (page != NULL && page == clipboard->page)
		shown = 1;
	cut = clipboard->cut_text;
	wb_buffer_init(&clipboard->cut_text);
	clipboard->waiting = 0;
	clipboard->cutting = 0;
	clipboard->page = NULL;

	/* What a read brought. */
	pasted = NULL;
	if (!cutting && error == 0 && data != NULL && data->count != 0)
		pasted = data;

	/*
	 * The page that asked, when it is shown still and no frame of another
	 * agent has taken its keys: a cut the program did not take leaves its
	 * field as it is.
	 */
	status = 0;
	frame = view_focus_settle(view);
	if (shown && frame != 0) {
		page_clipboard_drop(page);
	} else if (shown && !cutting) {
		status = page_clipboard_paste(page, pasted);
	} else if (shown && error == 0) {
		status = page_clipboard_cut_finish(page, wb_buffer_string(&cut), cut.length);
	} else if (shown) {
		page_clipboard_drop(page);
	}
	wb_buffer_release(&cut);

	/* What the person did since. */
	run = clipboard_run(clipboard, view);
	if (status != 0)
		return status;
	if (run != 0)
		return run;

	/* Succeeded: the paste or the cut is over. */
	return 0;
}

/* Settles the promise of a script's write or read at an index of the promises, or notes the answer for a page that is not the one shown. */
static int
clipboard_settle(
	struct view_clipboard *clipboard,
	const struct page *page,
	size_t index,
	int error,
	const struct bind_clipboard_data *data)
{
	struct view_clipboard_promise *kept;
	struct view_clipboard_promise promise;
	int status;

	/* A page that is kept hears of it when it is shown again. */
	kept = wb_vector_at(&clipboard->promises, index);
	if (kept->page != page) {
		kept->answered = 1;
		kept->error = error;
		return 0;
	}

	/* It is off the list before the script runs, which may write or read again. */
	promise = *kept;
	clipboard_remove(clipboard, promise.id);
	if (promise.kind == VIEW_CLIPBOARD_READ) {
		status = bind_clipboard_read_done(promise.window, promise.id, error, data);
	} else {
		status = bind_clipboard_written(promise.window, promise.id, error);
	}
	if (status != 0)
		return status;

	/* Succeeded: the script knows. */
	return 0;
}

/* Settles each answered write and read of the page shown (one that is settled may ask for another, so the list is read from the start). */
static void
clipboard_settle_answered(
	struct view_clipboard *clipboard,
	const struct page *page)
{
	const struct view_clipboard_promise *promise;
	size_t index;

	/* Each of the page's answered ones. */
	index = 0;
	while (index < clipboard->promises.count) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->answered && promise->page == page) {
			(void)clipboard_settle(clipboard, page, index, promise->error, NULL);
			index = 0;
		} else {
			index++;
		}
	}
}

/* Takes a promise of a number off the list, keeping the others in their order (the reads are asked in it). */
static void
clipboard_remove(
	struct view_clipboard *clipboard,
	uint64_t id)
{
	struct view_clipboard_promise *promise;
	struct view_clipboard_promise *next;
	size_t index;
	size_t moved;

	/* The one of that number, and those after it move up. */
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->id != id)
			continue;
		for (moved = index + 1U; moved < clipboard->promises.count; moved++) {
			next = wb_vector_at(&clipboard->promises, moved);
			*promise = *next;
			promise = next;
		}
		wb_vector_pop(&clipboard->promises);
		return;
	}
}

/* Removes a frame read at index from the pending frames list, preserving order. */
static void
clipboard_frame_remove(
	struct view_clipboard *clipboard,
	size_t index)
{
	struct view_clipboard_frame *slot;
	struct view_clipboard_frame *next;
	size_t moved;

	/* Shifts later entries down by one slot. */
	slot = wb_vector_at(&clipboard->frames, index);
	for (moved = index + 1U; moved < clipboard->frames.count; moved++) {
		next = wb_vector_at(&clipboard->frames, moved);
		*slot = *next;
		slot = next;
	}

	/* Drops the duplicated trailing slot. */
	wb_vector_pop(&clipboard->frames);
}

/* Writes the types a read asks for, the one liked most first, or with all 0 the plain text alone, and returns how many. */
static size_t
clipboard_read_items(
	struct browser_clipboard_item *items,
	int all)
{
	size_t count;
	size_t index;

	/* The plain text alone, without all. */
	memset(items, 0, sizeof(items[0]) * BIND_CLIPBOARD_TYPES);
	count = 1;
	items[0].type = bind_clipboard_types[BIND_CLIPBOARD_PLAIN];
	if (all) {
		count = sizeof(clipboard_reads) / sizeof(clipboard_reads[0]);
		for (index = 0; index < count; index++)
			items[index].type = bind_clipboard_types[clipboard_reads[index]];
	}

	/* Succeeded: the count of types. */
	return count;
}

/*
 * Asks the program for the oldest waiting read of the page shown, when none
 * is asked: the person first, unless they have answered for this page, and
 * a blocked page is told at once.
 */
static void
clipboard_read_next(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	const struct browser_callbacks *callbacks)
{
	struct view_clipboard_promise *promise;
	struct browser_clipboard_request request;
	struct browser_clipboard_item items[BIND_CLIPBOARD_TYPES];
	struct page *page;
	size_t index;
	size_t found;
	int state;
	int error;

	/* Without a page or a clipboard, or while the page is left, there is nothing to ask. */
	page = view_clipboard_page(view);
	if (page == NULL || callbacks->clipboard == NULL || clipboard->leaving)
		return;

	/* A blocked page's reads are settled here one after another, until one is asked or none waits. */
	for (;;) {
		/* One asked at a time; the oldest waiting of the page shown is next. */
		found = clipboard->promises.count;
		for (index = 0; index < clipboard->promises.count; index++) {
			promise = wb_vector_at(&clipboard->promises, index);
			if (promise->kind != VIEW_CLIPBOARD_READ || promise->answered)
				continue;
			if (promise->out)
				return;
			if (found == clipboard->promises.count && promise->page == page)
				found = index;
		}

		/* None waits. */
		if (found == clipboard->promises.count)
			return;

		/* What the person answered for this page. */
		state = view_clipboard_read_state(clipboard, page);
		if (state != BIND_CLIPBOARD_STATE_DENIED)
			break;
		(void)clipboard_settle(clipboard, page, found, EACCES, NULL);
	}

	/* The request: the person is asked unless they allowed it; a question waits for them with no time limit. */
	promise = wb_vector_at(&clipboard->promises, found);
	promise->out = 1;
	memset(&request, 0, sizeof(request));
	request.id = promise->id;
	request.operation = BROWSER_CLIPBOARD_READ;
	if (state == BIND_CLIPBOARD_STATE_PROMPT) {
		request.operation = BROWSER_CLIPBOARD_ASK_READ;
		promise->asked = 1;
	} else {
		promise->due_us = wb_stats_now_us() + CLIPBOARD_WAIT_US;
	}
	request.item_count = clipboard_read_items(items, promise->all);
	request.items = items;
	request.limit = VIEW_CLIPBOARD_LIMIT;

	/* The program takes it, or what it returns is the answer (a promise pointer is not used after this). */
	error = callbacks->clipboard(callbacks->context, view, &request);
	if (error != 0)
		(void)view_clipboard_answer(clipboard, view, page, request.id, error, NULL);
}

/*
 * Takes the program's answer to a script's read at an index of the promises.
 * The person's answer to a question is recorded, and one that closed it
 * answers the reads that waited for it too; then the next read is asked.
 */
static int
clipboard_read_answer(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks,
	size_t index,
	int error,
	const struct bind_clipboard_data *data)
{
	struct view_clipboard_promise *promise;
	struct view_clipboard_promise *other;
	size_t waiting;
	int dismissed;
	int status;

	/* One that was not asked, or is answered already, has no answer to take. */
	promise = wb_vector_at(&clipboard->promises, index);
	if (!promise->out || promise->answered)
		return 0;

	/* One of another page's than the one shown is over without its answer, and the next is asked. */
	if (promise->page != page) {
		promise->out = 0;
		promise->answered = 1;
		promise->error = ECANCELED;
		clipboard_read_next(clipboard, view, callbacks);
		return 0;
	}

	/* The person's answer to the question. */
	dismissed = 0;
	if (promise->asked) {
		clipboard_read_record(clipboard, page, error);
		if (error == ECANCELED)
			dismissed = 1;
	}

	/* A closed question answers the reads that waited for it, so that no question follows it; marked before any script runs. */
	if (dismissed) {
		for (waiting = 0; waiting < clipboard->promises.count; waiting++) {
			other = wb_vector_at(&clipboard->promises, waiting);
			if (other->kind != VIEW_CLIPBOARD_READ || other->out || other->answered || other->page != page)
				continue;
			other->answered = 1;
			other->error = ECANCELED;
		}
	}

	/* The read's own, then theirs, then the next. */
	status = clipboard_settle(clipboard, page, index, error, data);
	if (dismissed)
		clipboard_settle_answered(clipboard, page);
	clipboard_read_next(clipboard, view, callbacks);
	if (status != 0)
		return status;

	/* Succeeded: the scripts know. */
	return 0;
}

/*
 * Records what the person answered when asked whether the page may read:
 * EACCES blocks, ECANCELED counts a closed question, a read's own results
 * mean that they allowed it, and anything else says nobody was asked.
 */
static void
clipboard_read_record(
	struct view_clipboard *clipboard,
	struct page *page,
	int error)
{
	/* The record is this page's origin's from now on. */
	(void)view_clipboard_read_state(clipboard, page);

	/* By the answer. */
	switch (error) {
	case EACCES:
		clipboard->read_state = BIND_CLIPBOARD_STATE_DENIED;
		break;
	case ECANCELED:
		clipboard->read_dismissed++;
		if (clipboard->read_dismissed >= CLIPBOARD_DISMISS_MAX)
			clipboard->read_state = BIND_CLIPBOARD_STATE_DENIED;
		break;
	case 0:
	case ENOENT:
	case EFBIG:
	case ETIMEDOUT:
		clipboard->read_state = BIND_CLIPBOARD_STATE_GRANTED;
		break;
	default:
		break;
	}
}

/*
 * The page shown is left: the read the program was asked is cancelled, each
 * of the page's reads is answered ECANCELED (its scripts hear it if the page
 * is shown again), and what the person refused of it is forgotten.  An
 * allowance stays only while the tab shows its origin: leaving a page of
 * another drops it.
 */
static void
clipboard_read_leave(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks)
{
	struct view_clipboard_promise *promise;
	const struct bind_origin *origin;
	uint64_t id;
	size_t index;
	int same;

	/* Each read; one asked is cancelled. */
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->kind != VIEW_CLIPBOARD_READ || promise->answered)
			continue;
		id = promise->id;
		promise->answered = 1;
		promise->error = ECANCELED;
		if (promise->out) {
			promise->out = 0;
			clipboard_cancel(view, callbacks, id);
		}
	}

	/* A block and the closed questions are the page's; an allowance goes with its origin. */
	clipboard->read_dismissed = 0;
	if (clipboard->read_state == BIND_CLIPBOARD_STATE_DENIED)
		clipboard->read_state = BIND_CLIPBOARD_STATE_PROMPT;
	if (page == NULL)
		return;
	origin = bind_window_origin(page->window);
	same = bind_origin_same(&clipboard->read_origin, origin);
	if (!same)
		clipboard->read_state = BIND_CLIPBOARD_STATE_PROMPT;
}

/* Tells the program that a read is over without its answer. */
static void
clipboard_cancel(
	struct browser_view *view,
	const struct browser_callbacks *callbacks,
	uint64_t id)
{
	struct browser_clipboard_request request;

	/* A program without a clipboard was asked nothing. */
	if (callbacks->clipboard == NULL)
		return;

	/* The read's number is all it needs. */
	memset(&request, 0, sizeof(request));
	request.id = id;
	request.operation = BROWSER_CLIPBOARD_CANCEL;
	(void)callbacks->clipboard(callbacks->context, view, &request);
}

/* Tells whether an input is anything but the release of a key or a button. */
static int
clipboard_is_down(
	const struct view_held *input)
{
	/* A key's release, and a button's. */
	if (input->kind == VIEW_HELD_KEY && !input->first)
		return 0;
	if (input->kind == VIEW_HELD_BUTTON && !input->second)
		return 0;

	/* A press given up. */
	if (input->kind == VIEW_HELD_CANCEL)
		return 0;

	/* Anything else. */
	return 1;
}

/* Tells whether an input is a press of a button or a tap. */
static int
clipboard_is_press(
	const struct view_held *input)
{
	/* A tap is one call; a button's says which it is. */
	if (input->kind == VIEW_HELD_TAP)
		return 1;
	if (input->kind == VIEW_HELD_BUTTON && input->second)
		return 1;

	/* Another input. */
	return 0;
}

/* Tells whether an input is one the person moves the focus with: a press, a tap or Tab. */
static int
clipboard_moves(
	const struct view_held *input)
{
	int press;
	int same;

	/* A press or a tap. */
	press = clipboard_is_press(input);
	if (press)
		return 1;

	/* Tab going down, among the keys. */
	if (input->kind != VIEW_HELD_KEY || !input->first || input->text == NULL)
		return 0;
	same = strcmp(input->text, "Tab");
	if (same != 0)
		return 0;
	return 1;
}

/* Tells whether the press a release belongs to is held. */
static int
clipboard_pair_held(
	const struct view_clipboard *clipboard,
	const struct view_held *input)
{
	const struct view_held *other;
	size_t index;
	int same;

	/* The last input of the same button or key. */
	for (index = clipboard->held.count; index > clipboard->held_next; index--) {
		other = wb_vector_at(&clipboard->held, index - 1U);
		if (other->kind != input->kind)
			continue;
		if (input->kind == VIEW_HELD_BUTTON) {
			if (other->first == input->first)
				return other->second;
			continue;
		}
		if (other->code == NULL || input->code == NULL)
			continue;
		same = strcmp(other->code, input->code);
		if (same == 0)
			return other->first;
	}

	/* None is. */
	return 0;
}

/* Nothing is held any more: what was noted of the inputs is forgotten, and their room is used again. */
static void
clipboard_rest(
	struct view_clipboard *clipboard)
{
	wb_vector_clear(&clipboard->held);
	clipboard->held_next = 0;
	clipboard->crowded = 0;
	clipboard->moves = 0;
	clipboard->dropped = 0U;
	clipboard->astray = 0;
}

/* Carries out the inputs held, until another request waits. */
static int
clipboard_run(
	struct view_clipboard *clipboard,
	struct browser_view *view)
{
	struct view_held input;
	int error;
	int failed;

	/* The one that carries out already goes on with what is left. */
	if (clipboard->draining)
		return 0;
	clipboard->draining = 1;

	/* Each in its order; one that fails does not keep the others. */
	failed = 0;
	while (clipboard->waiting == 0 && clipboard->held_next < clipboard->held.count) {
		input = *(struct view_held *)wb_vector_at(&clipboard->held, clipboard->held_next);
		clipboard->held_next++;
		error = clipboard_carry_out(clipboard, view, &input);
		if (error != 0 && failed == 0)
			failed = error;
		clipboard_held_free(&input, view_clipboard_page(view));
	}
	clipboard->draining = 0;

	/* All carried out: the next request starts anew. */
	if (clipboard->waiting == 0)
		clipboard_rest(clipboard);
	if (failed != 0)
		return failed;

	/* Succeeded: none is left, or another request waits. */
	return 0;
}

/*
 * Carries out one input that was held, as when it was made.  A press on what
 * is not there any more goes nowhere, nor do its release and the text after
 * it up to the next press; nor does an input method's text of a session
 * that is over.  A key that was meant for another origin's document is
 * dropped by the view's own way (view_set_input_time).
 */
static int
clipboard_carry_out(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct view_held *input)
{
	struct page *page;
	uint32_t button;
	uint32_t session;
	uint32_t current;
	int page_x;
	int page_y;
	int press;
	int same;
	int moves;
	int error;

	/* A press or a tap: what it was on must be there still. */
	page = view_clipboard_page(view);
	press = clipboard_is_press(input);
	button = 0U;
	if (input->kind == VIEW_HELD_BUTTON)
		button = 1U << ((unsigned)input->first & 31U);
	if (press && page != NULL) {
		view_clipboard_spot(view, input->x, input->y, &page_x, &page_y);
		same = page_press_marked(page, input->mark, page_x, page_y);
		page_press_mark_free(page, input->mark);
		input->mark = NULL;
		if (!same) {
			clipboard->dropped |= button;
			clipboard->astray = 1;
			return 0;
		}
		clipboard->dropped &= ~button;
		clipboard->astray = 0;
	}

	/* The release of a press that went nowhere. */
	if (!press && (clipboard->dropped & button) != 0U) {
		clipboard->dropped &= ~button;
		return 0;
	}

	/* A press given up forgets the presses that went nowhere. */
	if (input->kind == VIEW_HELD_CANCEL)
		clipboard->dropped = 0U;

	/* Text after such a press. */
	if (clipboard->astray && input->kind != VIEW_HELD_BUTTON && input->kind != VIEW_HELD_TAP && input->kind != VIEW_HELD_CANCEL)
		return 0;

	/* An input method's text of another session. */
	if (page != NULL && (input->kind == VIEW_HELD_COMPOSE || input->kind == VIEW_HELD_COMMIT)) {
		session = input->session;
		if (input->moved)
			session = clipboard->session;
		current = page_compose_session(page);
		if (current != session)
			return 0;
	}

	/* The program's call, at the time it was made; what it did with the focus is told as it ends. */
	view_set_input_time(view, input->made_us);
	error = clipboard_carry(view, input);
	view_set_input_time(view, 0);
	(void)view_focus_settle(view);

	/* The session the input method's text after a press or Tab is of. */
	moves = clipboard_moves(input);
	page = view_clipboard_page(view);
	if (moves && page != NULL)
		clipboard->session = page_compose_session(page);
	if (error != 0)
		return error;

	/* Succeeded: the input is carried out. */
	return 0;
}

/* Makes the program's call an input stands for. */
static int
clipboard_carry(
	struct browser_view *view,
	const struct view_held *input)
{
	/* By its kind. */
	switch (input->kind) {
	case VIEW_HELD_KEY:
		return browser_view_key(view, input->text, input->code, input->typed, input->first, input->second, input->modifiers);
	case VIEW_HELD_BUTTON:
		return browser_view_pointer_button(view, input->x, input->y, input->first, input->second, input->modifiers);
	case VIEW_HELD_TAP:
		return browser_view_touch_tap(view, input->contact, input->x, input->y, input->first, input->modifiers);
	case VIEW_HELD_COMPOSE:
		return browser_view_compose(view, input->text, input->first, input->second);
	case VIEW_HELD_COMMIT:
		return browser_view_commit_text(view, input->text, input->before, input->after);
	case VIEW_HELD_CANCEL:
		return browser_view_cancel_press(view);
	default:
		break;
	}
	return 0;
}

/* Copies a string (NULL stays NULL). */
static int
clipboard_copy(
	const char *text,
	char **copy)
{
	size_t length;

	/* No string. */
	*copy = NULL;
	if (text == NULL)
		return 0;

	/* Its bytes and its end. */
	length = strlen(text) + 1U;
	*copy = malloc(length);
	if (*copy == NULL)
		return ENOMEM;
	memcpy(*copy, text, length);
	return 0;
}

/* Lets the strings of an input go, and what its press was on in the page shown. */
static void
clipboard_held_free(
	struct view_held *input,
	struct page *page)
{
	page_press_mark_free(page, input->mark);
	input->mark = NULL;
	free(input->text);
	free(input->code);
	free(input->typed);
	input->text = NULL;
	input->code = NULL;
	input->typed = NULL;
}

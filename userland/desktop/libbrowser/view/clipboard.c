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

/* How long the person's input waits for the program, and the presses that are held at most. */
#define CLIPBOARD_WAIT_US	2000000
#define CLIPBOARD_HELD_MAX	1024U

/* The types a paste asks for when a listener of the paste event is there, the one liked most first (the picture of another format is not read). */
static const int clipboard_reads[] = { BIND_CLIPBOARD_HTML, BIND_CLIPBOARD_PNG, BIND_CLIPBOARD_WEB, BIND_CLIPBOARD_PLAIN };

static int clipboard_command_of(const char *key, const char *code, uint32_t modifiers, int *command);
static int clipboard_letter(const char *key, const char *code);
static int clipboard_spent(const struct view_clipboard *clipboard);
static void clipboard_wait(struct view_clipboard *clipboard, struct page *page, uint64_t id, int cutting);
static int clipboard_ask(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, const struct browser_callbacks *callbacks, int wanted);
static int clipboard_finish(struct view_clipboard *clipboard, struct browser_view *view, struct page *page, int error, const struct bind_clipboard_data *data);
static int clipboard_settle(struct view_clipboard *clipboard, const struct page *page, size_t index, int error);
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
	known = clipboard_command_of(key, code, modifiers, &command);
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
	letter = clipboard_letter(key, code);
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

/* Forgets a write whose promise is gone with its window. */
void
view_clipboard_forget(
	struct view_clipboard *clipboard,
	uint64_t id)
{
	struct view_clipboard_promise *promise;
	struct view_clipboard_promise *last;
	size_t index;

	/* The last takes its place, as the order does not matter. */
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->id == id) {
			last = wb_vector_at(&clipboard->promises, clipboard->promises.count - 1U);
			*promise = *last;
			wb_vector_pop(&clipboard->promises);
			return;
		}
	}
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
	size_t index;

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
		error = clipboard_settle(clipboard, page, index, error);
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
	int64_t due_us;
	int64_t left;
	size_t index;
	int waits;

	/* The person's, and the scripts'. */
	waits = 0;
	due_us = 0;
	if (clipboard->waiting != 0) {
		waits = 1;
		due_us = clipboard->due_us;
	}
	for (index = 0; index < clipboard->promises.count; index++) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->answered)
			continue;
		if (!waits || promise->due_us < due_us)
			due_us = promise->due_us;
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
	uint64_t id;
	int64_t now;
	size_t index;
	int cutting;

	/* The scripts' (one that is settled may ask for another, which has its own time). */
	now = wb_stats_now_us();
	index = 0;
	while (index < clipboard->promises.count) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (!promise->answered && now >= promise->due_us) {
			(void)clipboard_settle(clipboard, page, index, ETIMEDOUT);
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
	const struct view_clipboard_promise *promise;
	size_t index;

	/* Each of the page's (one that is settled may ask for another). */
	index = 0;
	while (index < clipboard->promises.count) {
		promise = wb_vector_at(&clipboard->promises, index);
		if (promise->answered && promise->page == page) {
			(void)clipboard_settle(clipboard, page, index, promise->error);
			index = 0;
		} else {
			index++;
		}
	}
}

/* The page shown is about to be left: the paste or the cut that waits was for it, and so was what is held. */
void
view_clipboard_abandon(
	struct view_clipboard *clipboard,
	struct browser_view *view,
	struct page *page,
	const struct browser_callbacks *callbacks)
{
	uint64_t id;
	size_t index;
	int cutting;

	/* The inputs for the page. */
	for (index = clipboard->held_next; index < clipboard->held.count; index++)
		clipboard_held_free(wb_vector_at(&clipboard->held, index), page);
	clipboard_rest(clipboard);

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
 * Finds the clipboard's command of a key: the keys of their own names, Ctrl
 * with C, X, V or A (V with Shift too), and Ctrl+Insert, Shift+Insert and
 * Shift+Delete.
 */
static int
clipboard_command_of(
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
	letter = clipboard_letter(key, code);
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

/* Finds the small Latin letter a key stands for: its own, or for a key of a layout of other letters the one of its place (0: none). */
static int
clipboard_letter(
	const char *key,
	const char *code)
{
	unsigned char first;
	int same;

	/* A Latin letter, small or large. */
	first = (unsigned char)key[0];
	if (first < 0x80U) {
		if (first == '\0' || key[1] != '\0')
			return 0;
		if (first >= 'A' && first <= 'Z')
			return first - 'A' + 'a';
		return first;
	}

	/* The place, KeyA to KeyZ. */
	if (code == NULL)
		return 0;
	same = strncmp(code, "Key", 3);
	if (same != 0)
		return 0;
	if (code[3] < 'A' || code[3] > 'Z' || code[4] != '\0')
		return 0;
	return code[3] - 'A' + 'a';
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
	size_t index;
	int error;

	/* The document the paste is for, which the page keeps. */
	error = page_clipboard_expect(page);
	if (error != 0)
		return error;

	/* The read under way from now on: the answer may come from inside the callback. */
	clipboard->last++;
	clipboard_wait(clipboard, page, clipboard->last, 0);
	/* The types it takes, the one it likes most first; the plain text alone without a listener. */
	memset(items, 0, sizeof(items));
	count = 1;
	items[0].type = bind_clipboard_types[BIND_CLIPBOARD_PLAIN];
	if (wanted == PAGE_CLIPBOARD_WANTS_ALL) {
		count = sizeof(clipboard_reads) / sizeof(clipboard_reads[0]);
		for (index = 0; index < count; index++)
			items[index].type = bind_clipboard_types[clipboard_reads[index]];
	}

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

/* Settles the promise of a script's write at an index of the promises, or notes the answer for a page that is not the one shown. */
static int
clipboard_settle(
	struct view_clipboard *clipboard,
	const struct page *page,
	size_t index,
	int error)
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

	/* It is off the list before the script runs, which may write again. */
	promise = *kept;
	view_clipboard_forget(clipboard, promise.id);
	status = bind_clipboard_written(promise.window, promise.id, error);
	if (status != 0)
		return status;

	/* Succeeded: the script knows. */
	return 0;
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

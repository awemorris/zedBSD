/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's text input (ws090-p013, libkeiui's version 6; WS102's D1): the
 * client's side of text-input-unstable-v3, through which the compositor sends
 * the text an input method composes and commits, and the kana of the
 * on-screen keyboard.  Only the public client header is used; the
 * compositor's and the input method's sides are not this library's.
 *
 * The application asks for text (kl_window_text_input) where it edits
 * text; the text input is enabled while it asks and the text input is on
 * the window's surface (enter), and each change of that, or of the caret's
 * rectangle, is committed.  What arrives before a done is kept and queued
 * at the done, in the protocol's order: the bytes to delete around the
 * caret, the text to commit, then the text being composed.  The widgets'
 * side (KL_VERSION 47, ws090-p022): a window's input given to its widgets
 * and the text input asked for while one of their fields has the keyboard.
 * A secret field (KL_VERSION 125) is asked for with its content type and
 * sends no text, so that nothing composes or learns what is typed in it.
 * An ordinary field's widgets tell the text around the caret, without what
 * is being composed, which the input method reads to take back what it
 * committed (it deletes it only when it finds it there); a text that goes
 * is told as an empty one, since the compositor keeps the last.  After a
 * commit or a deletion the text is told once more when it was carried out,
 * even when it did not change: the input method follows what it gave the
 * field, and learns from that answer when the field did not take it.  A
 * done that answers a state older than the last time the text input came on,
 * or went between an ordinary and a secret field, was made for the field
 * before: that one kept what was composed in it, so all of the done is
 * dropped (on Keiland's own compositor, whose count can be relied on); one
 * that is late within the same field is taken.  A
 * commit longer than one input's text is given as several inputs, all of
 * them or none.  A composed text longer than one input's text is kept whole
 * aside for kl_window_preedit_text, and the input carries its number.
 * What the keys type (input-mode.c, heard by the window) is kept for
 * kl_window_text_mode, DIRECT while the text input is off; a change while it
 * is on queues an empty composed text, so that the program draws again.
 */

#include "window.h"
#include "internal.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void text_enter(void *data, struct zwp_text_input_v3 *input, struct wl_surface *surface);
static void text_leave(void *data, struct zwp_text_input_v3 *input, struct wl_surface *surface);
static void text_preedit(void *data, struct zwp_text_input_v3 *input, const char *text, int32_t begin, int32_t end);
static void text_commit(void *data, struct zwp_text_input_v3 *input, const char *text);
static void text_delete(void *data, struct zwp_text_input_v3 *input, uint32_t before, uint32_t after);
static void text_done(void *data, struct zwp_text_input_v3 *input, uint32_t serial);
static void text_state(struct kl_window *window);
static void text_mode_changed(struct kl_window *window, unsigned before);
static void text_mode_draw(struct kl_window *window);
static void text_copy(char *out, size_t size, const char *text);
static void text_preedit_keep(struct kl_window *window, struct kl_window_event *event);
static size_t text_fit(const char *text, size_t length, size_t size);
static void text_queue_edit(struct kl_window *window);
static size_t text_room(const struct kl_window *window);
static int text_queued(const struct kl_window *window);
static int text_edit_kind(unsigned kind);
static void text_send_context(struct kl_window *window);
static void text_send_enable(struct kl_window *window);
static int text_is_secret(unsigned hint, unsigned purpose);

/* The text input's events. */
static const struct zwp_text_input_v3_listener text_listener = {
	text_enter,
	text_leave,
	text_preedit,
	text_commit,
	text_delete,
	text_done
};

/*
 * Binds the compositor's text input manager (from the registry).
 */
void
keiui_text_input_bind(
	struct kl_window *window,
	struct wl_registry *registry,
	uint32_t name)
{
	/* Version 1 is the only one. */
	window->text_manager = wl_registry_bind(registry, name, &zwp_text_input_manager_v3_interface, 1U);
}

/*
 * Gets the seat's text input, once the globals are bound.
 */
void
keiui_text_input_start(
	struct kl_window *window)
{
	int status;

	/* Without the manager or a seat there is no text input (keys still type). */
	if (window->text_manager == NULL || window->seat == NULL)
		return;

	/* The seat's text input, heard. */
	window->text_input = zwp_text_input_manager_v3_get_text_input(window->text_manager, window->seat);
	if (window->text_input == NULL)
		return;
	status = zwp_text_input_v3_add_listener(window->text_input, &text_listener, window);
	if (status != 0) {
		zwp_text_input_v3_destroy(window->text_input);
		window->text_input = NULL;
	}
}

/*
 * Destroys the text input and its manager.
 */
void
keiui_text_input_close(
	struct kl_window *window)
{
	/* The text input before its manager. */
	if (window->text_input != NULL)
		zwp_text_input_v3_destroy(window->text_input);
	window->text_input = NULL;
	if (window->text_manager != NULL)
		zwp_text_input_manager_v3_destroy(window->text_manager);
	window->text_manager = NULL;
}

/*
 * Asks for the text an input method or the on-screen keyboard sends (1),
 * or no longer (0): where the application edits text, and not elsewhere
 * (a dialog, a chooser).
 */
void
kl_window_text_input(
	struct kl_window *window,
	int enabled)
{
	int held;

	/* On a plain compositor the library's title bar has the text input while its field is edited: the request is kept for after. */
	held = keiui_chrome_held(window);
	if (held) {
		window->text_kept.wanted = enabled != 0;
		return;
	}

	/* The same as before: nothing to say. */
	enabled = enabled != 0;
	if (enabled == window->text_wanted)
		return;

	/* Enabled or disabled while the text input is on the window. */
	window->text_wanted = enabled;
	text_state(window);
}

/*
 * Suppresses automatic soft-keyboard display on tap or text-input activation
 * when suppress is nonzero (no-op on desktop Wayland).
 */
void
kl_window_suppress_keyboard(
	struct kl_window *window,
	int suppress)
{
	(void)window;
	(void)suppress;
}

/*
 * Reports the whole composed text of a preedit input (KL_VERSION 131): the
 * copy kept aside when the input's text was cut, else the input's own text,
 * which is also what is given when the copy is gone.  NULL for another kind
 * of input.
 */
const char *
kl_window_preedit_text(
	const struct kl_window *window,
	const struct kl_window_event *input)
{
	unsigned slot;

	/* A window and one of its composed texts. */
	if (window == NULL || input == NULL)
		return NULL;
	if (input->kind != KL_WINDOW_TEXT_PREEDIT)
		return NULL;

	/* A text that fitted carries no number. */
	if (input->code == 0U)
		return input->text;

	/* The copy of the input's number, when it is still held. */
	slot = input->code % KEIUI_PREEDIT_TEXTS;
	if (window->preedit_texts[slot].number != input->code || window->preedit_texts[slot].text == NULL)
		return input->text;

	/* Reports the whole. */
	return window->preedit_texts[slot].text;
}

/*
 * Reports what the keys type in the window's text input now (KL_VERSION
 * 132): DIRECT while the text input is off (so that no old value is seen
 * after a field is left), and for a window that has none.
 */
unsigned
kl_window_text_mode(
	const struct kl_window *window)
{
	/* No window, or no text input on: the keys type the characters. */
	if (window == NULL || !window->text_enabled)
		return KL_TEXT_MODE_DIRECT;

	/* Reports the value last heard. */
	return window->text_mode;
}

/*
 * Keeps what the compositor says the keys type now in the window's text
 * input (the input mode's callback, window.c).
 */
void
keiui_text_mode_told(
	void *data,
	uint32_t mode)
{
	struct kl_window *window;
	unsigned before;

	/* A value not known is direct input. */
	window = data;
	if (mode > KL_TEXT_MODE_COMPOSE)
		mode = KL_TEXT_MODE_DIRECT;

	/* What was in effect, then the new value. */
	before = kl_window_text_mode(window);
	window->text_mode = mode;
	text_mode_changed(window, before);
}

/*
 * Tells where the caret is (the window's pixels; the compositor hears it in
 * its logical units), so that a candidate list or a keyboard stays out of
 * its way; sent when it changes.
 */
void
kl_window_text_cursor(
	struct kl_window *window,
	int x,
	int y,
	int width,
	int height)
{
	int32_t sent_x;
	int32_t sent_y;
	int32_t sent_width;
	int32_t sent_height;
	int held;

	/* On a plain compositor the library's title bar has the text input while its field is edited: the caret is kept for after. */
	held = keiui_chrome_held(window);
	if (held) {
		window->text_kept.cursor[0] = x;
		window->text_kept.cursor[1] = y;
		window->text_kept.cursor[2] = width;
		window->text_kept.cursor[3] = height;
		return;
	}

	/* The title bar asks for its field's text: the widgets give the caret in the bar, which the bar moves up and tells itself. */
	if (window->text_caret_skip)
		return;

	/* The same as before: nothing to say. */
	if (window->text_cursor[0] == x && window->text_cursor[1] == y && window->text_cursor[2] == width && window->text_cursor[3] == height)
		return;
	window->text_cursor[0] = x;
	window->text_cursor[1] = y;
	window->text_cursor[2] = width;
	window->text_cursor[3] = height;

	/* Sent while enabled, in the compositor's logical units. */
	if (!window->text_enabled || window->text_input == NULL)
		return;
	sent_x = x;
	sent_y = y;
	sent_width = width;
	sent_height = height;
	keiui_window_units_rect(window, &sent_x, &sent_y, &sent_width, &sent_height);
	zwp_text_input_v3_set_cursor_rectangle(window->text_input, sent_x, sent_y, sent_width, sent_height);
	zwp_text_input_v3_commit(window->text_input);
	window->text_commits++;
}

/*
 * Tells what an input method reads around the caret: the field's text (NULL
 * for none; cut around the caret when it is too long; never a secret
 * field's), the caret's and the anchor's byte offsets, the hints and the
 * purpose; sent when it changes, and once after a commit or a deletion the
 * program has taken (the answer to it, the same or not).
 */
void
kl_window_text_context(
	struct kl_window *window,
	const char *text,
	size_t cursor,
	size_t anchor,
	unsigned hint,
	unsigned purpose)
{
	char part[KL_TEXT_SURROUNDING_MAX];
	size_t part_length;
	size_t start;
	int same;
	int secret;
	int was_secret;
	int changed;
	int gone;
	int owed;
	int queued;
	int held;

	/* A secret field's text is not kept or sent, whatever the caller passes. */
	secret = text_is_secret(hint, purpose);
	if (secret)
		text = NULL;

	/* The part of the text around the caret that fits (none without a text). */
	part[0] = '\0';
	part_length = 0;
	start = 0;
	if (text != NULL) {
		start = keiui_text_cut(text, &cursor, part, sizeof(part), &part_length);
	} else {
		cursor = 0;
	}

	/* The offsets in the part (an anchor outside it is at the caret). */
	if (anchor < start || anchor - start > part_length) {
		anchor = cursor;
	} else {
		anchor -= start;
	}

	/* On a plain compositor the library's title bar has the text input while its field is edited: the context is kept for after. */
	held = keiui_chrome_held(window);
	if (held) {
		window->text_kept.context_set = text != NULL;
		memcpy(window->text_kept.surrounding, part, sizeof(part));
		window->text_kept.surrounding_cursor = (uint32_t)cursor;
		window->text_kept.surrounding_anchor = (uint32_t)anchor;
		window->text_kept.hint = hint;
		window->text_kept.purpose = purpose;
		return;
	}

	/* An answer is owed once the program has taken the commit or the deletion. */
	owed = window->text_reply_owed;
	if (owed) {
		queued = text_queued(window);
		if (queued)
			owed = 0;
	}

	/* The same as before and nothing owed: nothing to say. */
	same = strcmp(part, window->text_surrounding);
	if (!owed &&
	    window->text_context_set == (text != NULL) &&
	    same == 0 &&
	    window->text_surrounding_cursor == (uint32_t)cursor &&
	    window->text_surrounding_anchor == (uint32_t)anchor &&
	    window->text_hint == hint &&
	    window->text_purpose == purpose)
		return;

	/* Another kind of content is told by enabling again, as its field is another one. */
	changed = window->text_hint != hint || window->text_purpose != purpose;

	/* Another field, not the same one told in another way, when only one of the two is secret. */
	was_secret = text_is_secret(window->text_hint, window->text_purpose);

	/* Whether a text told before is none now. */
	gone = 0;
	if (window->text_context_set && text == NULL)
		gone = 1;

	/* Kept for each time the text input is enabled. */
	window->text_context_set = text != NULL;
	memcpy(window->text_surrounding, part, sizeof(part));
	window->text_surrounding_cursor = (uint32_t)cursor;
	window->text_surrounding_anchor = (uint32_t)anchor;
	window->text_hint = hint;
	window->text_purpose = purpose;

	/* Sent and committed while enabled. */
	if (!window->text_enabled || window->text_input == NULL)
		return;
	if (changed) {
		text_send_enable(window);
	} else {
		/* The compositor keeps the text told last: an empty one takes its place. */
		if (gone)
			zwp_text_input_v3_set_surrounding_text(window->text_input, "", 0, 0);

		/* The hints and the purpose, with it. */
		text_send_context(window);
	}

	/* Commits the new state, counted. */
	zwp_text_input_v3_commit(window->text_input);
	window->text_commits++;

	/* What is still on its way was made for the field before. */
	if (secret != was_secret)
		window->text_since = window->text_commits;

	/* The answer is given. */
	if (owed)
		window->text_reply_owed = 0;
}

/* The text input came to a surface of the program: the window's is enabled when the application asks. */
static void
text_enter(
	void *data,
	struct zwp_text_input_v3 *input,
	struct wl_surface *surface)
{
	struct kl_window *window;
	int framed;

	/* Only the window's own surface or its title bar (a chooser's window has its own). */
	(void)input;
	window = data;
	framed = keiui_chrome_owns(window, surface);
	if (surface != window->surface && !framed)
		return;
	window->text_entered = 1;
	text_state(window);
}

/*
 * The text input left a surface: the window's is disabled.  A caret drawn for
 * another mode than DIRECT is drawn again (nothing else draws a window that
 * lost the keyboard).
 */
static void
text_leave(
	void *data,
	struct zwp_text_input_v3 *input,
	struct wl_surface *surface)
{
	struct kl_window *window;
	unsigned before;
	unsigned now;
	int framed;

	/* Only the window's own surface or its title bar. */
	(void)input;
	window = data;
	framed = keiui_chrome_owns(window, surface);
	if (surface != window->surface && !framed)
		return;

	/* The mode in effect before the text input leaves. */
	before = kl_window_text_mode(window);
	window->text_entered = 0;
	text_state(window);

	/* The mode in effect became DIRECT: one empty composed text (the compositor has ended any composing). */
	now = kl_window_text_mode(window);
	if (before != KL_TEXT_MODE_DIRECT && now == KL_TEXT_MODE_DIRECT)
		text_mode_draw(window);
}

/* The text being composed, kept for the done. */
static void
text_preedit(
	void *data,
	struct zwp_text_input_v3 *input,
	const char *text,
	int32_t begin,
	int32_t end)
{
	struct kl_window *window;

	/* Kept (none is an empty text). */
	(void)input;
	window = data;
	text_copy(window->text_preedit, sizeof(window->text_preedit), text);
	window->text_preedit_begin = begin;
	window->text_preedit_end = end;
}

/* The text to commit, kept for the done. */
static void
text_commit(
	void *data,
	struct zwp_text_input_v3 *input,
	const char *text)
{
	struct kl_window *window;

	/* Kept. */
	(void)input;
	window = data;
	text_copy(window->text_commit, sizeof(window->text_commit), text);
}

/* The bytes to delete around the caret, kept for the done. */
static void
text_delete(
	void *data,
	struct zwp_text_input_v3 *input,
	uint32_t before,
	uint32_t after)
{
	struct kl_window *window;

	/* Kept. */
	(void)input;
	window = data;
	window->text_before = before;
	window->text_after = after;
}

/* The events before it apply together: queued as the window's inputs, deleting, committing, then composing. */
static void
text_done(
	void *data,
	struct zwp_text_input_v3 *input,
	uint32_t serial)
{
	struct kl_window_event *event;
	struct kl_window *window;
	size_t length;
	int late;

	/*
	 * The serial is the compositor's count of the window's commits: one from
	 * before the text input came on is another field's.  Only Keiland's own
	 * compositor is known to count the commits made after a leave, so another
	 * one's serial, which may stay behind for good, drops nothing.
	 */
	(void)input;
	window = data;
	late = window->input_mode != NULL && (int32_t)(serial - window->text_since) < 0;

	/* The bytes to delete around the caret, then the text to commit. */
	if (!late)
		text_queue_edit(window);

	/*
	 * The text being composed, or an empty one when one shown goes: a done
	 * without a preedit_string says there is none.  None once the text
	 * input is off (a done already on its way then would leave a composed
	 * text that nothing ends).
	 */
	if (!late && window->text_enabled && (window->text_preedit[0] != '\0' || window->text_preedit_shown)) {
		event = keiui_window_push(window, KL_WINDOW_TEXT_PREEDIT);
		if (event != NULL) {
			text_copy(event->text, sizeof(event->text), window->text_preedit);
			event->begin = window->text_preedit_begin;
			event->end = window->text_preedit_end;

			/* One longer than the input's text is kept whole aside. */
			length = strlen(window->text_preedit);
			if (length >= sizeof(event->text))
				text_preedit_keep(window, event);
		}

		/* Whether one shows now. */
		window->text_preedit_shown = window->text_preedit[0] != '\0';
	}

	/* Nothing is kept for the next done. */
	window->text_commit[0] = '\0';
	window->text_preedit[0] = '\0';
	window->text_preedit_begin = 0;
	window->text_preedit_end = 0;
	window->text_before = 0U;
	window->text_after = 0U;
}

/* Enables the text input while the application asks and it is on the window, disables it otherwise; each change is committed. */
static void
text_state(
	struct kl_window *window)
{
	unsigned before;
	int enabled;

	/* Nothing to enable. */
	if (window->text_input == NULL)
		return;

	/* Whether it should be, and whether that changes. */
	enabled = window->text_wanted && window->text_entered;
	if (enabled == window->text_enabled)
		return;

	/* The mode in effect before the change. */
	before = kl_window_text_mode(window);
	window->text_enabled = enabled;

	/* A composed text goes with the text input off, so the next change of the mode is told again. */
	if (!enabled)
		window->text_preedit_shown = 0;

	/* Enabled: what the field is (and its text), and where the caret is. */
	if (enabled) {
		text_send_enable(window);
	} else {
		zwp_text_input_v3_disable(window->text_input);
	}

	/* The new state, counted. */
	zwp_text_input_v3_commit(window->text_input);
	window->text_commits++;

	/* What answers a state before this one was made for the field before. */
	if (enabled)
		window->text_since = window->text_commits;

	/* A mode that was told before the text input came on (or goes with it) counts now. */
	text_mode_changed(window, before);
}

/*
 * Queues an empty composed text when what the keys type has changed from
 * before, so that the program draws its caret again.  Every program takes a
 * composed text and draws; one that composes draws when its composing ends.
 */
static void
text_mode_changed(
	struct kl_window *window,
	unsigned before)
{
	unsigned now;

	/* Nothing changed. */
	now = kl_window_text_mode(window);
	if (now == before)
		return;

	/* Only while the text input is on and nothing is composed. */
	if (!window->text_enabled || window->text_preedit_shown)
		return;

	/* Draws the caret in the new shape. */
	text_mode_draw(window);
}

/* Queues an empty composed text, its cursor hidden: the program draws again. */
static void
text_mode_draw(
	struct kl_window *window)
{
	struct kl_window_event *event;

	/* A composed text of nothing, its cursor hidden; a full queue drops it. */
	event = keiui_window_push(window, KL_WINDOW_TEXT_PREEDIT);
	if (event != NULL) {
		event->begin = -1;
		event->end = -1;
	}
}

/*
 * Queues the deletion and the commit a done carried, a commit longer than
 * one input's text as several inputs cut at characters' starts.  A queue
 * without room for all of them takes none, so that no part of a text is
 * given alone.
 */
static void
text_queue_edit(
	struct kl_window *window)
{
	struct kl_window_event *event;
	size_t length;
	size_t piece;
	size_t at;
	size_t pieces;
	size_t deletes;
	size_t room;

	/* What there is to queue: a deletion, and the commit's pieces. */
	deletes = 0;
	if (window->text_before != 0U || window->text_after != 0U)
		deletes = 1;

	/* The pieces the commit is cut into, none for no text. */
	length = strlen(window->text_commit);
	pieces = 0;
	for (at = 0; at < length; at += piece) {
		piece = text_fit(window->text_commit + at, length - at, KL_WINDOW_TEXT_MAX);
		pieces++;
	}

	/* Nothing to queue. */
	if (deletes == 0U && pieces == 0U)
		return;

	/* The field answers with its text, even one that stays the same. */
	window->text_reply_owed = 1;

	/* Only whole. */
	room = text_room(window);
	if (deletes + pieces > room)
		return;

	/* The bytes to delete around the caret. */
	if (deletes != 0U) {
		event = keiui_window_push(window, KL_WINDOW_TEXT_DELETE);
		if (event != NULL) {
			event->before = window->text_before;
			event->after = window->text_after;
		}
	}

	/* The text, piece after piece. */
	for (at = 0; at < length; at += piece) {
		piece = text_fit(window->text_commit + at, length - at, KL_WINDOW_TEXT_MAX);
		event = keiui_window_push(window, KL_WINDOW_TEXT_COMMIT);
		if (event != NULL) {
			memcpy(event->text, window->text_commit + at, piece);
			event->text[piece] = '\0';
		}
	}
}

/* Counts the inputs a window's queue (its application's, when it has one) still takes. */
static size_t
text_room(
	const struct kl_window *window)
{
	/* A window of an application queues on the application's queue. */
	if (window->app != NULL)
		return KEIUI_APP_EVENTS - window->app->event_count;

	/* A window of its own. */
	return KEIUI_WINDOW_EVENTS - window->event_count;
}

/* Tells whether a commit or a deletion of a window still waits in its queue for the program. */
static int
text_queued(
	const struct kl_window *window)
{
	const struct kl_app_event *queued;
	unsigned index;
	unsigned slot;
	int edit;

	/* A window of an application: its inputs in the application's queue. */
	if (window->app != NULL) {
		for (index = 0; index < window->app->event_count; index++) {
			slot = (window->app->event_first + index) % KEIUI_APP_EVENTS;
			queued = &window->app->events[slot];
			if (queued->kind != KL_APP_WINDOW || queued->window != window)
				continue;

			/* Whether this one changes the text. */
			edit = text_edit_kind(queued->input.kind);
			if (edit)
				return 1;
		}

		/* None waits. */
		return 0;
	}

	/* A window of its own: its own queue. */
	for (index = 0; index < window->event_count; index++) {
		slot = (window->event_first + index) % KEIUI_WINDOW_EVENTS;
		edit = text_edit_kind(window->events[slot].kind);
		if (edit)
			return 1;
	}

	/* None waits. */
	return 0;
}

/* Tells whether an input changes a field's text: a commit or a deletion. */
static int
text_edit_kind(
	unsigned kind)
{
	/* The two the input method sends. */
	if (kind == KL_WINDOW_TEXT_COMMIT || kind == KL_WINDOW_TEXT_DELETE)
		return 1;

	/* Anything else changes no text. */
	return 0;
}

/*
 * Keeps the whole of a long composed text aside and marks its input with the
 * copy's number.  The oldest copy of the same slot is let go.  Without
 * memory the input carries no number, and only its cut text is had.
 */
static void
text_preedit_keep(
	struct kl_window *window,
	struct kl_window_event *event)
{
	char *copy;
	unsigned slot;

	/* The copy. */
	copy = strdup(window->text_preedit);
	if (copy == NULL)
		return;

	/* The next number, never 0, which says there is no copy. */
	window->preedit_number++;
	if (window->preedit_number == 0U)
		window->preedit_number = 1U;

	/* Its slot, in place of the one there before. */
	slot = window->preedit_number % KEIUI_PREEDIT_TEXTS;
	free(window->preedit_texts[slot].text);
	window->preedit_texts[slot].text = copy;
	window->preedit_texts[slot].number = window->preedit_number;
	event->code = window->preedit_number;
}

/* Gives how many bytes of a text fit a room of size bytes with its end, cut at a character's start. */
static size_t
text_fit(
	const char *text,
	size_t length,
	size_t size)
{
	size_t cut;

	/* All of it fits. */
	if (length < size)
		return length;

	/* What fits, back to a character's start (a run of bytes that start none is cut where the room ends). */
	cut = size - 1U;
	while (cut > 0U && ((unsigned char)text[cut] & 0xc0U) == 0x80U)
		cut--;

	/* A run with no start is cut where the room ends. */
	if (cut == 0U)
		cut = size - 1U;

	/* The bytes that fit. */
	return cut;
}

/* Copies a text into a window's buffer of size bytes, cut at a character's start when it is too long (NULL is empty). */
static void
text_copy(
	char *out,
	size_t size,
	const char *text)
{
	size_t length;

	/* None is empty. */
	if (text == NULL) {
		out[0] = '\0';
		return;
	}

	/* What fits, back to a character's start. */
	length = text_fit(text, strlen(text), size);

	/* The bytes, ended. */
	memcpy(out, text, length);
	out[length] = '\0';
}

/*
 * Gives one input of a window to the widgets: the pointer and the main
 * button, the wheel, the keys, the fingers, and the text an input method
 * sends.  Returns 1 when it was the widgets' input, 0 for another kind.
 */
int
kl_ui_window_input(
	struct kl_ui *ui,
	const struct kl_window_event *pixels)
{
	struct kl_window_event units;
	const struct kl_window_event *event;
	struct kl_window *window;
	unsigned scale;
	double factor;
	int mapped;

	/* The input in units: its place and the wheel's distances over the window's scale (the same at 100 %). */
	keiui_ui_mark_window_input(ui);
	event = pixels;
	scale = keiui_ui_scale(ui);
	if (scale != KL_SCALE_BASE) {
		factor = (double)KL_SCALE_BASE / (double)scale;
		units = *pixels;
		units.x = pixels->x * factor;
		units.y = pixels->y * factor;
		units.dx = pixels->dx * factor;
		units.dy = pixels->dy * factor;
		event = &units;
	}

	/* What it is. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		(void)kl_ui_pointer_motion(ui, event->x, event->y);
		break;
	case KL_WINDOW_LEAVE:
		(void)kl_ui_pointer_leave(ui);
		break;
	case KL_WINDOW_BUTTON:
		/* The main button only, where the pointer is. */
		(void)kl_ui_pointer_motion(ui, event->x, event->y);
		if (event->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(ui, event->pressed, event->arrival_us);
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		(void)kl_ui_axis(ui, event);
		break;
	case KL_WINDOW_KEY:
		/* With the compositor's keymap the key carries the text it types, which a text widget takes. */
		mapped = 0;
		window = keiui_ui_window(ui);
		if (window != NULL)
			mapped = keiui_window_keymapped(window);
		if (mapped) {
			(void)keiui_ui_key_mapped(ui, event);
		} else {
			(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);
		}

		break;
	case KL_WINDOW_TOUCH_DOWN:
		(void)kl_ui_touch_down(ui, event->id, event->time_us, event->arrival_us, event->x, event->y);
		break;
	case KL_WINDOW_TOUCH_MOTION:
		(void)kl_ui_touch_motion(ui, event->id, event->time_us, event->arrival_us, event->x, event->y);
		break;
	case KL_WINDOW_TOUCH_UP:
		(void)kl_ui_touch_up(ui, event->id, event->time_us, event->arrival_us);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		(void)kl_ui_touch_cancel(ui, event->arrival_us);
		break;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		(void)kl_ui_text(ui, event);
		break;
	case KL_WINDOW_FOCUS:
		/* The keyboard leaving the window ends the fingers' selection (ws190-p002); the focus is the program's. */
		if (!event->pressed)
			keiui_ui_select_end(ui);
		return 0;
	default:
		/* Not the widgets' input. */
		return 0;
	}

	/* Succeeded: the widgets took it. */
	return 1;
}

/*
 * Gives a window's pointer motion (KL_WINDOW_MOTION) or the pointer's
 * leaving (KL_WINDOW_LEAVE) to the widgets, as kl_ui_window_input does, and
 * reports 1 when the next frame draws differently for it, 0 when it does
 * not (the same widget, or none, under the pointer) or for another kind.
 */
int
keiui_ui_window_pointer(
	struct kl_ui *ui,
	const struct kl_window_event *pixels)
{
	unsigned scale;
	double factor;
	double x;
	double y;
	int changed;

	/* The place in units, over the window's scale (the same at 100 %). */
	keiui_ui_mark_window_input(ui);
	x = pixels->x;
	y = pixels->y;
	scale = keiui_ui_scale(ui);
	if (scale != KL_SCALE_BASE) {
		factor = (double)KL_SCALE_BASE / (double)scale;
		x = pixels->x * factor;
		y = pixels->y * factor;
	}

	/* The motion, or the leaving; any other kind is not this function's. */
	changed = 0;
	if (pixels->kind == KL_WINDOW_MOTION) {
		changed = kl_ui_pointer_motion(ui, x, y);
	} else if (pixels->kind == KL_WINDOW_LEAVE) {
		changed = kl_ui_pointer_leave(ui);
	}

	/* Reports whether the next frame shows it. */
	return changed;
}

/*
 * Asks for a window's text input while the focused widget of the frame
 * shown takes text (a secret field with its content type), and tells where
 * its caret is, after each frame, and an ordinary field's text around it
 * (without what is composed).  It also ties the input to the window, whose
 * clipboard the text widgets' Ctrl+C, Ctrl+X and Ctrl+V use (KL_VERSION 67).
 */
void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	struct kl_rect caret;
	const char *surrounding;
	size_t cursor;
	size_t anchor;
	unsigned scale;
	uint32_t focus_id;
	uint32_t focus_index;
	int right;
	int bottom;
	int focused;
	int wanted;
	int secret;
	int waiting;
	int owed;

	/* The window, for the clipboard, and for the bar of the fingers' selection (ws190-p002). */
	keiui_ui_set_window(ui, window, kl_window_copy, kl_window_paste);
	keiui_ui_set_window_extras(ui, kl_window_can_paste, kl_window_keyboard_inset, kl_window_preedit_text, kl_window_text_mode);

	/* A field that takes text, ordinary or secret. */
	wanted = kl_ui_text_wanted(ui, &caret);
	secret = 0;
	if (!wanted) {
		secret = kl_ui_text_secret(ui, &caret);
		wanted = secret;
	}

	/*
	 * A switch between ordinary fields resets the input method (off, then on
	 * below).  Around a secret field the text input is not turned off, so
	 * that no commit leaves a moment in which the field is taken for an
	 * ordinary one: enabling with the content type replaces it.
	 */
	focus_id = 0U;
	focus_index = 0U;
	focused = wanted && keiui_ui_focused(ui, &focus_id, &focus_index);
	if (focused && window->text_wanted && window->text_focus_valid && !secret && !window->text_ui_secret &&
	    (focus_id != window->text_focus_id || focus_index != window->text_focus_index)) {
		kl_window_text_input(window, 0);
	}

	/* Off before the content type goes back to normal, so that it is never said of the secret field. */
	if (!wanted)
		kl_window_text_input(window, 0);

	/* An ordinary field's text around its caret. */
	surrounding = NULL;
	cursor = 0;
	anchor = 0;
	if (wanted && !secret)
		surrounding = keiui_ui_surrounding(ui, &cursor, &anchor);

	/* A commit or deletion the widgets have not carried out yet is answered after a later frame. */
	waiting = keiui_ui_text_waiting(ui);
	owed = window->text_reply_owed;
	if (waiting)
		window->text_reply_owed = 0;

	/*
	 * The content type and the text, told before the text input is turned
	 * on.  A field's text the widgets told is taken back when no field has
	 * one; what the application told itself is left alone.
	 */
	if (secret) {
		kl_window_text_context(window, NULL, 0, 0, KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PASSWORD);
	} else if (surrounding != NULL) {
		kl_window_text_context(window, surrounding, cursor, anchor, 0U, KL_TEXT_PURPOSE_NORMAL);
	} else if (window->text_ui_secret || window->text_ui_told) {
		kl_window_text_context(window, NULL, 0, 0, 0U, KL_TEXT_PURPOSE_NORMAL);
	}

	/* Remembers what kind of field was told, to take its text back later. */
	window->text_ui_secret = secret;
	window->text_ui_told = 0;
	if (surrounding != NULL)
		window->text_ui_told = 1;

	/* The answer the program still owes waits for a later frame. */
	if (waiting)
		window->text_reply_owed |= owed;

	/* On while a field has the keyboard, off otherwise. */
	kl_window_text_input(window, wanted);
	window->text_focus_valid = focused;
	window->text_focus_id = focus_id;
	window->text_focus_index = focus_index;
	if (!wanted)
		return;

	/* The caret in the window's pixels: its units times the widgets' scale, held whole. */
	scale = keiui_ui_scale(ui);
	if (scale != KL_SCALE_BASE) {
		right = (int)ceil((double)(caret.x + caret.width) * (double)scale / (double)KL_SCALE_BASE);
		bottom = (int)ceil((double)(caret.y + caret.height) * (double)scale / (double)KL_SCALE_BASE);
		caret.x = (int)floor((double)caret.x * (double)scale / (double)KL_SCALE_BASE);
		caret.y = (int)floor((double)caret.y * (double)scale / (double)KL_SCALE_BASE);
		caret.width = right - caret.x;
		caret.height = bottom - caret.y;
	}

	/* Where its caret is, for the candidates and the on-screen keyboard. */
	kl_window_text_cursor(window, caret.x, caret.y, caret.width, caret.height);
}

/* Sends the field's text around the caret (when told) and what the field is, for the next commit. */
static void
text_send_context(
	struct kl_window *window)
{
	/* The text around the caret. */
	if (window->text_context_set)
		zwp_text_input_v3_set_surrounding_text(window->text_input, window->text_surrounding, (int32_t)window->text_surrounding_cursor, (int32_t)window->text_surrounding_anchor);

	/* The hints and the purpose (none and normal until the application tells them). */
	zwp_text_input_v3_set_content_type(window->text_input, window->text_hint, window->text_purpose);
}

/*
 * Enables the text input again or for the first time, with what the field is
 * (and its text) and where the caret is, for the next commit.  Enabling
 * resets the compositor's state, so all of it goes with it.
 */
static void
text_send_enable(
	struct kl_window *window)
{
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;

	/* What the field is, told in the same commit as the enable. */
	zwp_text_input_v3_enable(window->text_input);
	text_send_context(window);

	/* Where the caret is, in the compositor's logical units. */
	x = window->text_cursor[0];
	y = window->text_cursor[1];
	width = window->text_cursor[2];
	height = window->text_cursor[3];
	keiui_window_units_rect(window, &x, &y, &width, &height);
	zwp_text_input_v3_set_cursor_rectangle(window->text_input, x, y, width, height);
}

/* Tells whether a content type is a secret field's: a password, a PIN, hidden or sensitive text. */
static int
text_is_secret(
	unsigned hint,
	unsigned purpose)
{
	/* A password or a PIN. */
	if (purpose == KL_TEXT_PURPOSE_PASSWORD || purpose == KL_TEXT_PURPOSE_PIN)
		return 1;

	/* Text marked hidden or sensitive. */
	if ((hint & (KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE)) != 0U)
		return 1;

	/* An ordinary field. */
	return 0;
}

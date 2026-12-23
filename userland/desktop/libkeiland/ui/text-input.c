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
 */

#include "window.h"
#include "internal.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>

#include <math.h>
#include <string.h>

static void text_enter(void *data, struct zwp_text_input_v3 *input, struct wl_surface *surface);
static void text_leave(void *data, struct zwp_text_input_v3 *input, struct wl_surface *surface);
static void text_preedit(void *data, struct zwp_text_input_v3 *input, const char *text, int32_t begin, int32_t end);
static void text_commit(void *data, struct zwp_text_input_v3 *input, const char *text);
static void text_delete(void *data, struct zwp_text_input_v3 *input, uint32_t before, uint32_t after);
static void text_done(void *data, struct zwp_text_input_v3 *input, uint32_t serial);
static void text_state(struct kl_window *window);
static void text_copy(char *out, const char *text);
static void text_send_context(struct kl_window *window);
static void text_send_enable(struct kl_window *window);
static int text_is_secret(unsigned hint, unsigned purpose);
static size_t text_cut(const char *text, size_t *cursor, char *part, size_t size, size_t *part_length);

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
 * purpose; sent when it changes.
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
	int changed;

	/* A secret field's text is not kept or sent, whatever the caller passes. */
	secret = text_is_secret(hint, purpose);
	if (secret)
		text = NULL;

	/* The part of the text around the caret that fits (none without a text). */
	part[0] = '\0';
	part_length = 0;
	start = 0;
	if (text != NULL) {
		start = text_cut(text, &cursor, part, sizeof(part), &part_length);
	} else {
		cursor = 0;
	}

	/* The offsets in the part (an anchor outside it is at the caret). */
	if (anchor < start || anchor - start > part_length) {
		anchor = cursor;
	} else {
		anchor -= start;
	}

	/* The same as before: nothing to say. */
	same = strcmp(part, window->text_surrounding);
	if (window->text_context_set == (text != NULL) && same == 0 &&
	    window->text_surrounding_cursor == (uint32_t)cursor &&
	    window->text_surrounding_anchor == (uint32_t)anchor &&
	    window->text_hint == hint &&
	    window->text_purpose == purpose)
		return;

	/* Another kind of content is told by enabling again, as its field is another one. */
	changed = window->text_hint != hint || window->text_purpose != purpose;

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
		text_send_context(window);
	}

	zwp_text_input_v3_commit(window->text_input);
	window->text_commits++;
}

/* The text input came to a surface of the program: the window's is enabled when the application asks. */
static void
text_enter(
	void *data,
	struct zwp_text_input_v3 *input,
	struct wl_surface *surface)
{
	struct kl_window *window;

	/* Only the window's own surface (a chooser's window has its own). */
	(void)input;
	window = data;
	if (surface != window->surface)
		return;
	window->text_entered = 1;
	text_state(window);
}

/* The text input left a surface: the window's is disabled. */
static void
text_leave(
	void *data,
	struct zwp_text_input_v3 *input,
	struct wl_surface *surface)
{
	struct kl_window *window;

	/* Only the window's own surface. */
	(void)input;
	window = data;
	if (surface != window->surface)
		return;
	window->text_entered = 0;
	text_state(window);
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
	text_copy(window->text_preedit, text);
	window->text_preedit_begin = begin;
	window->text_preedit_end = end;
	window->text_preedit_set = 1;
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
	text_copy(window->text_commit, text);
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

	/* The serial is the compositor's count of the window's commits; a text for an older state is still taken. */
	(void)input;
	(void)serial;
	window = data;

	/* The bytes to delete around the caret. */
	if (window->text_before != 0U || window->text_after != 0U) {
		event = keiui_window_push(window, KL_WINDOW_TEXT_DELETE);
		if (event != NULL) {
			event->before = window->text_before;
			event->after = window->text_after;
		}
	}

	/* The text to commit. */
	if (window->text_commit[0] != '\0') {
		event = keiui_window_push(window, KL_WINDOW_TEXT_COMMIT);
		if (event != NULL)
			memcpy(event->text, window->text_commit, sizeof(event->text));
	}

	/* The text being composed, when it came or when one shown goes. */
	if (window->text_preedit_set && (window->text_preedit[0] != '\0' || window->text_preedit_shown)) {
		event = keiui_window_push(window, KL_WINDOW_TEXT_PREEDIT);
		if (event != NULL) {
			memcpy(event->text, window->text_preedit, sizeof(event->text));
			event->begin = window->text_preedit_begin;
			event->end = window->text_preedit_end;
		}

		/* Whether one shows now. */
		window->text_preedit_shown = window->text_preedit[0] != '\0';
	}

	/* Nothing is kept for the next done. */
	window->text_commit[0] = '\0';
	window->text_preedit[0] = '\0';
	window->text_preedit_set = 0;
	window->text_before = 0U;
	window->text_after = 0U;
}

/* Enables the text input while the application asks and it is on the window, disables it otherwise; each change is committed. */
static void
text_state(
	struct kl_window *window)
{
	int enabled;

	/* Nothing to enable. */
	if (window->text_input == NULL)
		return;

	/* Whether it should be, and whether that changes. */
	enabled = window->text_wanted && window->text_entered;
	if (enabled == window->text_enabled)
		return;
	window->text_enabled = enabled;

	/* Enabled: what the field is (and its text), and where the caret is. */
	if (enabled) {
		text_send_enable(window);
	} else {
		zwp_text_input_v3_disable(window->text_input);
	}

	/* The new state, counted. */
	zwp_text_input_v3_commit(window->text_input);
	window->text_commits++;
}

/* Copies a text into a window's buffer, cut at a character's start when it is too long (NULL is empty). */
static void
text_copy(
	char *out,
	const char *text)
{
	size_t length;

	/* None is empty. */
	if (text == NULL) {
		out[0] = '\0';
		return;
	}

	/* What fits, back to a character's start. */
	length = strlen(text);
	if (length >= KL_WINDOW_TEXT_MAX) {
		length = KL_WINDOW_TEXT_MAX - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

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
	unsigned scale;
	double factor;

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
		(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);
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
 * its caret is, after each frame.  It
 * also ties the input to the window, whose clipboard the text widgets'
 * Ctrl+C, Ctrl+X and Ctrl+V use (KL_VERSION 67, ws177-p013).
 */
void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	struct kl_rect caret;
	unsigned scale;
	uint32_t focus_id;
	uint32_t focus_index;
	int right;
	int bottom;
	int focused;
	int wanted;
	int secret;

	/* The window, for the clipboard, and for the bar of the fingers' selection (ws190-p002). */
	keiui_ui_set_window(ui, window, kl_window_copy, kl_window_paste);
	keiui_ui_set_window_extras(ui, kl_window_can_paste, kl_window_keyboard_inset);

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

	/* The content type, told before the text input is turned on. */
	if (secret) {
		kl_window_text_context(window, NULL, 0, 0, KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PASSWORD);
	} else if (window->text_ui_secret) {
		kl_window_text_context(window, NULL, 0, 0, 0U, KL_TEXT_PURPOSE_NORMAL);
	}
	window->text_ui_secret = secret;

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

/*
 * Copies the part of a text around its caret that fits a room, cut at
 * characters' starts: from up to half the room before the caret.  The
 * caret becomes its offset in the part.  Returns where the part starts in
 * the text.
 */
static size_t
text_cut(
	const char *text,
	size_t *cursor,
	char *part,
	size_t size,
	size_t *part_length)
{
	size_t length;
	size_t start;
	size_t room;

	/* The whole text, and the caret within it. */
	length = strlen(text);
	room = size - 1U;
	if (*cursor > length)
		*cursor = length;

	/* Too long: the part around the caret, at characters' starts. */
	start = 0;
	if (length > room) {
		if (*cursor > room / 2U)
			start = *cursor - room / 2U;
		if (start + room > length)
			start = length - room;
		while (start < *cursor && ((unsigned char)text[start] & 0xc0U) == 0x80U)
			start++;
		length = start + room;
		while (length > *cursor && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
		length -= start;
	}

	/* The part, and the caret in it. */
	memcpy(part, text + start, length);
	part[length] = '\0';
	*part_length = length;
	*cursor -= start;

	/* Where it starts. */
	return start;
}

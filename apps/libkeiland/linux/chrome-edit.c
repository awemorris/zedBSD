/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Editing a box of the title bar the layer for a plain Wayland compositor of
 * Linux draws (chrome.h): the box is pressed, or the program gives it the
 * keyboard (kl_titlebar_focus_control), and a field of the widgets (kl_field)
 * takes its place, its whole text selected.  Enter and Esc end it, as does a
 * press anywhere else and the window losing the keyboard; the program hears
 * the text as it changes and how it ended.
 *
 * The keys and the input method's text come to the window's queue as always
 * (window.c).  While a box is edited, the ones the field uses are taken as
 * the program takes them out of the queue: keys without Control and Alt
 * (other than the function keys), the field's Control commands, and the
 * text inputs, with the releases of the keys taken.  The others (Ctrl+T,
 * Ctrl+W, F5) stay the program's.
 *
 * The window's text input is lent to the field for the time: the program's
 * requests are kept (window->text_kept, text-input.c) and asked for again at
 * the end.  The field's text may be secret and goes into no line.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <string.h>

/* The widget ids of the fields of the editings, from here up (apart from the bar's other widgets). */
#define CHROME_ID_FIELDS	0x100U

/* Values referenced: evdev's key codes (linux/input-event-codes.h) of A and of the function keys F1 to F10, F11 and F12. */
#define CHROME_KEY_A		30U
#define CHROME_KEY_F1		59U
#define CHROME_KEY_F10		68U
#define CHROME_KEY_F11		87U
#define CHROME_KEY_F12		88U

static const struct chrome_control *edit_control(const struct keiui_chrome *chrome, uint32_t id);
static void edit_leave(struct keiui_chrome *chrome);
static void edit_after(struct keiui_chrome *chrome);
static void edit_text_input(struct keiui_chrome *chrome);
static int edit_take_key(struct keiui_chrome *chrome, const struct kl_window_event *event);
static int edit_taken(const struct keiui_chrome *chrome, uint32_t code);
static void edit_forget(struct keiui_chrome *chrome, int index);
static int edit_takes(uint32_t code, unsigned modifiers);
static int edit_field_uses(uint32_t code, unsigned modifiers);
static int edit_types(const struct keiui_chrome *chrome, const struct kl_window_event *event);
static void edit_give_key(struct keiui_chrome *chrome, const struct kl_window_event *event);
static void edit_erase_selection(struct kl_field *field);

/*
 * Starts editing a box: a field with the box's text, all of it selected, so
 * that what is typed takes its place.  An editing under way, of the same box
 * too, is left first, as on zedBSD's compositor: a program that shows
 * another page's text in the box asks again, and what was typed for the page
 * before does not stay.  A text longer than the field holds is not cut into
 * it: the field starts empty, so that no cut text is sent.
 */
void
keiui_chrome_edit_begin(
	struct keiui_chrome *chrome,
	uint32_t id)
{
	const struct chrome_control *control;
	struct kl_window *window;
	const char *text;
	size_t length;

	/* A box being edited is left first. */
	window = chrome->window;
	if (chrome->editing)
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);

	/* The program may have started another while it heard of that. */
	if (chrome->editing)
		return;

	/* A box that is there. */
	control = edit_control(chrome, id);
	if (control == NULL)
		return;

	/* Its text, or none when it is longer than the field. */
	text = control->text;
	if (text == NULL)
		text = "";
	length = strlen(text);
	if (length >= KL_FIELD_MAX)
		text = "";

	/* The field, all of it selected. */
	memset(&chrome->field, 0, sizeof(chrome->field));
	kl_field_set(&chrome->field, text);
	chrome->field.anchor = 0U;

	/* What the program asks of the text input now, which is given back at the end. */
	window->text_kept.wanted = window->text_wanted;
	memcpy(window->text_kept.cursor, window->text_cursor, sizeof(window->text_cursor));
	window->text_kept.context_set = window->text_context_set;
	memcpy(window->text_kept.surrounding, window->text_surrounding, sizeof(window->text_surrounding));
	window->text_kept.surrounding_cursor = window->text_surrounding_cursor;
	window->text_kept.surrounding_anchor = window->text_surrounding_anchor;
	window->text_kept.hint = window->text_hint;
	window->text_kept.purpose = window->text_purpose;

	/* Off, so that a composing of the program's field ends before the bar's begins. */
	kl_window_text_input(window, 0);

	/* The editing, with widget ids of its own. */
	chrome->editing = 1;
	chrome->edit_id = id;
	chrome->edit_count++;
	chrome->edit_widget = CHROME_ID_FIELDS + chrome->edit_count;
	memset(&chrome->field_text, 0, sizeof(chrome->field_text));
	chrome->edit_closing = 0;
	chrome->edit_focus_lost = 0;

	/* The field has the keyboard, and the window's clipboard. */
	keiui_ui_set_window(chrome->ui, window, kl_window_copy, kl_window_paste);
	kl_ui_set_focus(chrome->ui, chrome->edit_widget, 0U);
	chrome->dirty = 1;
}

/*
 * Ends the editing and tells the program the field's text and how it ended.
 * The box shows the program's text again.
 */
void
keiui_chrome_edit_end(
	struct keiui_chrome *chrome,
	unsigned how)
{
	struct kl_titlebar *titlebar;
	char text[KL_FIELD_MAX];
	uint32_t id;

	/* Nothing being edited. */
	if (!chrome->editing)
		return;

	/* The text typed, kept past the field's end. */
	memcpy(text, chrome->field.text, chrome->field.length);
	text[chrome->field.length] = '\0';
	id = chrome->edit_id;
	titlebar = chrome->titlebar;

	/* The field goes, and the text input is the program's again. */
	edit_leave(chrome);

	/* The program hears of it last, since it may change the controls and the text. */
	if (titlebar != NULL)
		keiui_titlebar_text_done(titlebar, id, text, how);
}

/*
 * Ends the editing without telling the program: its box, its title bar or
 * the window goes.
 */
void
keiui_chrome_edit_drop(
	struct keiui_chrome *chrome)
{
	/* Nothing being edited. */
	if (!chrome->editing)
		return;

	edit_leave(chrome);
}

/*
 * Reports whether a point of the bar, in its logical units, is on the box
 * being edited.
 */
int
keiui_chrome_edit_at(
	const struct keiui_chrome *chrome,
	double x,
	double y)
{
	const struct chrome_control *control;
	const struct kl_rect *place;

	/* A box being edited that the bar shows. */
	if (!chrome->editing)
		return 0;
	control = edit_control(chrome, chrome->edit_id);
	if (control == NULL || !control->shown)
		return 0;

	/* Left or above of it, or past its right or bottom. */
	place = &control->place;
	if (x < place->x || x >= place->x + place->width)
		return 0;
	if (y < place->y || y >= place->y + place->height)
		return 0;

	/* On it. */
	return 1;
}

/*
 * Draws the field of the box being edited into the bar's frame and carries
 * out its input.  A composed text shows in place of the selection, which is
 * kept, so that a composing given up leaves the text as it was.
 */
void
keiui_chrome_edit_field(
	struct keiui_chrome *chrome,
	const struct kl_style *style,
	const struct chrome_control *control)
{
	struct ka_compose_range range;
	struct kl_field view;
	struct kl_field before;
	const char *preedit;
	char typed[KL_FIELD_MAX];
	size_t typed_length;
	unsigned changes;
	int focused;
	int waiting;
	int composing;
	int differ;

	/* What the field holds before its input, to tell whether it changed. */
	typed_length = chrome->field.length;
	memcpy(typed, chrome->field.text, typed_length);
	chrome->edit_drawn = 1;

	/* Whether a composing is to replace the selection: a commit or a deletion waiting replaces it itself. */
	composing = 0;
	focused = kl_ui_has_focus(chrome->ui, chrome->edit_widget, 0U);
	waiting = keiui_ui_text_waiting(chrome->ui);
	if (focused && !waiting && chrome->field.anchor != chrome->field.caret) {
		preedit = keiui_ui_preedit(chrome->ui, chrome->edit_widget, 0U, focused, &range);
		if (preedit != NULL)
			composing = 1;
	}

	/* The field as it is, else a copy of it without the selection for the composed text. */
	if (!composing) {
		changes = kl_field(chrome->ui, style, chrome->edit_widget, &control->place, &chrome->field, control->placeholder);
	} else {
		view = chrome->field;
		edit_erase_selection(&view);
		before = view;
		changes = kl_field(chrome->ui, style, chrome->edit_widget, &control->place, &view, control->placeholder);

		/* An input that changed the copy's text is the field's now. */
		differ = 1;
		if (view.length == before.length)
			differ = memcmp(view.text, before.text, view.length);
		if (differ != 0)
			chrome->field = view;
	}

	/* What it reports, and whether the text is another, for after the frame is out. */
	differ = 1;
	if (chrome->field.length == typed_length)
		differ = memcmp(typed, chrome->field.text, typed_length);
	chrome->edit_changes = changes;
	chrome->edit_typed = 0;
	if (differ != 0)
		chrome->edit_typed = 1;
}

/*
 * Carries out what the frame just committed saw: the field's text input,
 * what the program hears of the field, and a box pressed to be edited.
 */
void
keiui_chrome_edit_drawn(
	struct keiui_chrome *chrome)
{
	uint32_t box;

	/* The box pressed, taken before the field's report changes anything. */
	box = chrome->box_clicked;
	chrome->box_clicked = 0U;

	/* The field being edited. */
	if (chrome->editing)
		edit_after(chrome);

	/* Then the box pressed. */
	if (box != 0U)
		keiui_chrome_edit_begin(chrome, box);
}

/*
 * Ends the editing when the window lost the keyboard and did not get it
 * back, or when the bar is gone.  Called before the bar is drawn.
 */
void
keiui_chrome_edit_update(
	struct keiui_chrome *chrome)
{
	uint32_t top;

	/* Nothing being edited. */
	if (!chrome->editing)
		return;

	/* A compositor that moves the keyboard from the window to the bar gives it back at once. */
	if (chrome->window->keyboard_ours)
		chrome->edit_focus_lost = 0;

	/* A keyboard gone, or a bar gone, leaves the box. */
	top = keiui_chrome_top(chrome->window);
	if (chrome->edit_focus_lost || top == 0U)
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
}

/*
 * Takes an input the program is about to get when it is the field's: 1 when
 * taken, 0 for the program.
 */
int
keiui_chrome_take(
	struct kl_window *window,
	const struct kl_window_event *event)
{
	struct keiui_chrome *chrome;
	int taken;

	/* A window without a bar. */
	chrome = window->chrome;
	if (chrome == NULL)
		return 0;

	/* Each kind the field has to do with. */
	switch (event->kind) {
	case KL_WINDOW_FOCUS:
		/* The program hears it too; a keyboard gone is judged at the next update. */
		if (event->pressed) {
			chrome->edit_focus_lost = 0;
			return 0;
		}

		/* No release of a key taken comes without the keyboard. */
		chrome->taken_count = 0U;
		if (chrome->editing)
			chrome->edit_focus_lost = 1;
		return 0;
	case KL_WINDOW_KEY:
		taken = edit_take_key(chrome, event);
		return taken;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		/* The input method's text is the field's while it is edited (none of it once Enter or Esc waits). */
		if (!chrome->editing)
			return 0;
		if (!chrome->edit_closing) {
			(void)kl_ui_window_input(chrome->ui, event);
			chrome->dirty = 1;
		}
		return 1;
	default:
		break;
	}

	/* The program's. */
	return 0;
}

/*
 * Reports whether the bar's field has the text input, so that the program's
 * requests are kept and not sent.
 */
int
keiui_chrome_held(
	struct kl_window *window)
{
	/* No bar, or no box edited. */
	if (window->chrome == NULL || !window->chrome->editing)
		return 0;

	/* The bar's own requests go out. */
	if (window->chrome->edit_own_text)
		return 0;

	/* The field has it. */
	return 1;
}

/* Finds the box of an ID; NULL when there is none. */
static const struct chrome_control *
edit_control(
	const struct keiui_chrome *chrome,
	uint32_t id)
{
	unsigned index;

	/* Each control of the bar. */
	for (index = 0U; index < chrome->control_count; index++) {
		if (chrome->controls[index].id == id)
			return &chrome->controls[index];
	}

	/* No such control. */
	return NULL;
}

/* Takes the field away and gives the text input back to the program. */
static void
edit_leave(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;
	struct kl_window_event empty;
	const char *text;

	/* A composed text is dropped, not committed into the field that goes. */
	memset(&empty, 0, sizeof(empty));
	empty.kind = KL_WINDOW_TEXT_PREEDIT;
	empty.begin = -1;
	empty.end = -1;
	(void)kl_ui_text(chrome->ui, &empty);
	kl_ui_clear_focus(chrome->ui);

	/* No box is edited: the text input's requests go out again. */
	chrome->editing = 0;
	chrome->edit_closing = 0;
	chrome->edit_focus_lost = 0;
	chrome->dirty = 1;

	/* Off for the field, then the program's caret, text and on or off. */
	window = chrome->window;
	kl_window_text_input(window, 0);
	kl_window_text_cursor(window, window->text_kept.cursor[0], window->text_kept.cursor[1], window->text_kept.cursor[2], window->text_kept.cursor[3]);
	text = NULL;
	if (window->text_kept.context_set)
		text = window->text_kept.surrounding;

	/* A commit taken by the field owes the program no answer. */
	window->text_reply_owed = 0;
	kl_window_text_context(window, text, window->text_kept.surrounding_cursor, window->text_kept.surrounding_anchor, window->text_kept.hint, window->text_kept.purpose);
	kl_window_text_input(window, window->text_kept.wanted);
}

/* Carries out what the drawn field reported: its text input, its new text, and its end. */
static void
edit_after(
	struct keiui_chrome *chrome)
{
	char text[KL_FIELD_MAX];
	unsigned changes;
	unsigned how;
	uint32_t widget;
	int typed;
	int ending;

	/* A box the frame had no room for is left. */
	if (!chrome->edit_drawn) {
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
		return;
	}

	/* The report, and whether the field asks to end. */
	changes = chrome->edit_changes;
	typed = chrome->edit_typed;
	widget = chrome->edit_widget;
	chrome->edit_changes = 0U;
	chrome->edit_typed = 0;
	chrome->edit_closing = 0;
	ending = 0;
	if ((changes & (KL_FIELD_SUBMITTED | KL_FIELD_CANCELLED)) != 0U)
		ending = 1;

	/* A field that stays has the text input, where its caret is. */
	if (!ending)
		edit_text_input(chrome);

	/* The program hears the new text. */
	if (typed && chrome->titlebar != NULL) {
		memcpy(text, chrome->field.text, chrome->field.length);
		text[chrome->field.length] = '\0';
		keiui_titlebar_text_changed(chrome->titlebar, chrome->edit_id, text);
	}

	/* Then the end, unless it took the box away or started another editing meanwhile. */
	if (!ending)
		return;
	if (!chrome->editing || chrome->edit_widget != widget)
		return;

	/* Enter submits, Esc cancels. */
	how = KL_TEXT_CANCELLED;
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		how = KL_TEXT_SUBMITTED;
	keiui_chrome_edit_end(chrome, how);
}

/*
 * Asks for the text input for the field of the frame shown and tells where
 * its caret is in the window's pixels: above the window's surface, at
 * negative y, so that the candidates open under the bar.  The program's
 * notes kept by kl_ui_window_text on the window are set aside meanwhile.
 */
static void
edit_text_input(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;
	struct chrome_field_text program;
	struct kl_rect caret;
	int wanted;
	int x;
	int y;
	int width;
	int height;

	/* The program's notes aside, the field's in their place. */
	window = chrome->window;
	program.valid = window->text_focus_valid;
	program.id = window->text_focus_id;
	program.index = window->text_focus_index;
	program.secret = window->text_ui_secret;
	program.told = window->text_ui_told;
	window->text_focus_valid = chrome->field_text.valid;
	window->text_focus_id = chrome->field_text.id;
	window->text_focus_index = chrome->field_text.index;
	window->text_ui_secret = chrome->field_text.secret;
	window->text_ui_told = chrome->field_text.told;

	/* The field's caret, which the widgets give in the bar's units, moved up into the window's pixels above its surface. */
	x = 0;
	y = 0;
	width = 0;
	height = 0;
	wanted = kl_ui_text_wanted(chrome->ui, &caret);
	if (wanted) {
		x = (int)keiui_window_pixels(window, (double)caret.x);
		y = (int)keiui_window_pixels(window, (double)(caret.y - KEIUI_CHROME_HEIGHT));
		width = (int)keiui_window_pixels(window, (double)caret.width);
		height = (int)keiui_window_pixels(window, (double)caret.height);
	}

	/* A text input that is off comes on with that caret, so it is noted before. */
	if (wanted && !window->text_enabled) {
		window->text_cursor[0] = x;
		window->text_cursor[1] = y;
		window->text_cursor[2] = width;
		window->text_cursor[3] = height;
	}

	/*
	 * On for the field, with the text around its caret.  The widgets' own
	 * caret is not told: told in turn with the moved one, each frame would
	 * change it twice, and the input method answers a change with its
	 * composing again, which draws the next frame.
	 */
	chrome->edit_own_text = 1;
	window->text_caret_skip = 1;
	kl_ui_window_text(chrome->ui, window);
	window->text_caret_skip = 0;

	/* The moved caret, told when it changed. */
	if (wanted && window->text_wanted)
		kl_window_text_cursor(window, x, y, width, height);
	chrome->edit_own_text = 0;

	/* The field's notes kept, the program's back. */
	chrome->field_text.valid = window->text_focus_valid;
	chrome->field_text.id = window->text_focus_id;
	chrome->field_text.index = window->text_focus_index;
	chrome->field_text.secret = window->text_ui_secret;
	chrome->field_text.told = window->text_ui_told;
	window->text_focus_valid = program.valid;
	window->text_focus_id = program.id;
	window->text_focus_index = program.index;
	window->text_ui_secret = program.secret;
	window->text_ui_told = program.told;

	/* The requests go out now. */
	(void)wl_display_flush(window->display);
}

/* Takes a key's press or release when it is the field's; 1 when taken. */
static int
edit_take_key(
	struct keiui_chrome *chrome,
	const struct kl_window_event *event)
{
	int index;
	int takes;

	/* A release is taken when its press was. */
	index = edit_taken(chrome, event->code);
	if (!event->pressed) {
		if (index < 0)
			return 0;
		edit_forget(chrome, index);
		return 1;
	}

	/* A key taken that repeats stays taken, also once the editing ended. */
	if (event->repeated && index >= 0) {
		if (chrome->editing && !chrome->edit_closing) {
			edit_give_key(chrome, event);
			chrome->dirty = 1;
		}
		return 1;
	}

	/* A new press of a key whose release never came is judged afresh. */
	if (index >= 0)
		edit_forget(chrome, index);

	/* Only while a box is edited, and not after Enter or Esc. */
	if (!chrome->editing || chrome->edit_closing)
		return 0;
	takes = edit_takes(event->code, event->modifiers);
	if (!takes)
		return 0;

	/* A first press is remembered for its release. */
	if (!event->repeated && chrome->taken_count < KEIUI_CHROME_TAKEN) {
		chrome->taken[chrome->taken_count] = event->code;
		chrome->taken_count++;
	}

	/* The field's. */
	edit_give_key(chrome, event);
	chrome->dirty = 1;
	return 1;
}

/* Finds a key among the ones taken; -1 when it is not there. */
static int
edit_taken(
	const struct keiui_chrome *chrome,
	uint32_t code)
{
	unsigned index;

	/* Each key taken. */
	for (index = 0U; index < chrome->taken_count; index++) {
		if (chrome->taken[index] == code)
			return (int)index;
	}

	/* Not taken. */
	return -1;
}

/* Forgets a key taken, moving the last one into its place. */
static void
edit_forget(
	struct keiui_chrome *chrome,
	int index)
{
	/* One fewer, the last in the gap. */
	chrome->taken_count--;
	chrome->taken[index] = chrome->taken[chrome->taken_count];
}

/*
 * Reports whether a key pressed while a box is edited is the field's: one
 * without Control and Alt (other than a function key, which stays the
 * program's, as F5 reloads), a field's Control command, or Ctrl+A.
 */
static int
edit_takes(
	uint32_t code,
	unsigned modifiers)
{
	unsigned command;

	/* With Control or Alt, the field's commands only. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT)) != 0U) {
		command = keiui_edit_command(code, modifiers);
		if (command != KEIUI_EDIT_NONE)
			return 1;
		if (code == CHROME_KEY_A && (modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) == KL_MOD_CTRL)
			return 1;
		return 0;
	}

	/* The function keys are the program's. */
	if (code >= CHROME_KEY_F1 && code <= CHROME_KEY_F10)
		return 0;
	if (code == CHROME_KEY_F11 || code == CHROME_KEY_F12)
		return 0;

	/* Any other key. */
	return 1;
}

/*
 * Reports whether the field does something with the key itself: its editing
 * keys and the Control commands.  Tab and the other keys taken do nothing,
 * and are not given to the widgets (Tab would move their keyboard off the
 * field); a key that types is told by edit_types.
 */
static int
edit_field_uses(
	uint32_t code,
	unsigned modifiers)
{
	/* Alt's and Super's keys are not the field's. */
	if ((modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return 0;

	/* The Control keys taken are the field's commands. */
	if ((modifiers & KL_MOD_CTRL) != 0U)
		return 1;

	/* The editing keys. */
	switch (code) {
	case KL_KEY_LEFT:
	case KL_KEY_RIGHT:
	case KL_KEY_HOME:
	case KL_KEY_END:
	case KL_KEY_BACKSPACE:
	case KL_KEY_DELETE:
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
	case KL_KEY_ESC:
		return 1;
	default:
		break;
	}

	/* Nothing to do with it. */
	return 0;
}

/*
 * Reports whether a key types text into the field.  With the compositor's
 * keymap it is the text the keymap gives, which the input carries; a dead
 * key gives none.  Without one it is the US layout's character.
 */
static int
edit_types(
	const struct keiui_chrome *chrome,
	const struct kl_window_event *event)
{
	uint32_t character;
	unsigned char first;
	int mapped;

	/* A command's key types nothing. */
	if ((event->modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return 0;

	/* Without a keymap, the US layout's character. */
	mapped = keiui_window_keymapped(chrome->window);
	if (!mapped) {
		character = kl_key_character(event->code, event->modifiers);
		return character != 0U;
	}

	/* The keymap's text, which for Tab and the like is a control character. */
	first = (unsigned char)event->text[0];
	if (first < 0x20U || first == 0x7fU)
		return 0;

	/* It types. */
	return 1;
}

/* Gives a taken key to the field; after Enter or Esc it takes no more until it has run them. */
static void
edit_give_key(
	struct keiui_chrome *chrome,
	const struct kl_window_event *event)
{
	struct kl_window_event typed;
	int uses;
	int types;
	int mapped;

	/* A key the field does nothing with is only taken. */
	uses = edit_field_uses(event->code, event->modifiers);
	types = 0;
	if (!uses)
		types = edit_types(chrome, event);
	if (!uses && !types)
		return;

	/* The keymap's text goes in as a text, since the field reads a key by the US layout. */
	mapped = keiui_window_keymapped(chrome->window);
	if (types && mapped) {
		typed = *event;
		typed.kind = KL_WINDOW_TEXT_COMMIT;
		typed.before = 0U;
		typed.after = 0U;
		(void)kl_ui_window_input(chrome->ui, &typed);
		return;
	}

	/* For the next frame's field. */
	(void)kl_ui_window_input(chrome->ui, event);

	/* What follows is not added to the text that ends. */
	if (event->code == KL_KEY_ENTER ||
	    event->code == KL_KEY_KPENTER ||
	    event->code == KL_KEY_ESC)
		chrome->edit_closing = 1;
}

/* Erases a field's selection, leaving the caret where it was. */
static void
edit_erase_selection(
	struct kl_field *field)
{
	size_t start;
	size_t end;

	/* The selection's ends in order. */
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/* The bytes after it close up, with the end's 0. */
	memmove(field->text + start, field->text + end, field->length - end + 1U);
	field->length -= end - start;
	field->caret = start;
	field->anchor = start;
}

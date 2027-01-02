/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Editing a box of the title bar the layer for a plain Wayland compositor of
 * Linux draws (chrome.h): the box is pressed, or the program gives it the
 * keyboard (kl_titlebar_focus_control), and the bar's field (chrome-field.c)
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
 * the end.  An open context menu borrows it in the same way (menu-popup.c),
 * and closes before a box is edited.  The field's text may be secret and goes
 * into no line.
 */

#include "apps/libkeiland/linux/chrome-private.h"
#include "apps/libkeiland/linux/menu-popup.h"

#include <stdlib.h>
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

/*
 * Starts editing a box: a field with the box's text, all of it selected, so
 * that what is typed takes its place.  An editing under way, of the same box
 * too, is left first, as on zedBSD's compositor: a program that shows
 * another page's text in the box asks again, and what was typed for the page
 * before does not stay.  The field holds the box's whole text (the bar takes
 * no longer one).
 */
void
keiui_chrome_edit_begin(
	struct keiui_chrome *chrome,
	uint32_t id)
{
	const struct chrome_control *control;
	struct kl_window *window;
	const char *text;

	/* A menu open over the window closes first: it has the text input the field is to borrow. */
	if (chrome->menu_text)
		keiui_menus_finish(chrome->menus);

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

	/* The field, made at the first editing; without memory the box is not edited. */
	if (chrome->field == NULL) {
		chrome->field = calloc(1, sizeof(*chrome->field));
		if (chrome->field == NULL)
			return;
	}

	/* The box's text, all of it selected. */
	text = control->text;
	if (text == NULL)
		text = "";
	keiui_chrome_text_set(&chrome->field->text, text);
	keiui_chrome_text_select_all(&chrome->field->text);
	chrome->field->scroll = 0;
	chrome->field->pressed = 0;

	/* Off, so that a composing of the program's field ends before the bar's begins. */
	keiui_chrome_text_lend(chrome);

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
	char *text;
	uint32_t id;

	/* Nothing being edited. */
	if (!chrome->editing)
		return;

	/* A copy of the text typed: what the program does on hearing it may start another editing. */
	text = strdup(chrome->field->text.text);
	id = chrome->edit_id;
	titlebar = chrome->titlebar;

	/* The field goes, and the text input is the program's again. */
	edit_leave(chrome);

	/* The program hears of it last, since it may change the controls and the text; without the copy, that it was given up. */
	if (titlebar != NULL) {
		if (text != NULL) {
			keiui_titlebar_text_done(titlebar, id, text, how);
		} else {
			keiui_titlebar_text_done(titlebar, id, "", KL_TEXT_CANCELLED);
		}
	}

	free(text);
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
 * out its input.
 */
void
keiui_chrome_edit_field(
	struct keiui_chrome *chrome,
	const struct kl_style *style,
	const struct chrome_control *control)
{
	/* The field's report is carried out once the frame is out. */
	chrome->edit_drawn = 1;
	chrome->edit_changes = keiui_chrome_field(chrome->ui, style, chrome->edit_widget, &control->place, chrome->field, control->placeholder);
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

	/* The press that closed a menu, and its release, are not the program's. */
	if (chrome->menus != NULL) {
		taken = keiui_menus_take(chrome->menus, event);
		if (taken)
			return 1;
	}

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
 * Reports whether the bar's field or an open context menu has the text input,
 * so that the program's requests are kept and not sent.
 */
int
keiui_chrome_held(
	struct kl_window *window)
{
	/* No bar, no one to hold it. */
	if (window->chrome == NULL)
		return 0;

	/* An open menu has it. */
	if (window->chrome->menu_text)
		return 1;

	/* No box edited. */
	if (!window->chrome->editing)
		return 0;

	/* The bar's own requests go out. */
	if (window->chrome->edit_own_text)
		return 0;

	/* The field has it. */
	return 1;
}

/*
 * Keeps what the program asks of the text input now, which is given back by
 * keiui_chrome_text_return, and turns it off.  The caller then says that the
 * text input is held (an editing, or a menu's), so that the program's later
 * requests are kept as well.
 */
void
keiui_chrome_text_lend(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;

	/* The requests as they are. */
	window = chrome->window;
	window->text_kept.wanted = window->text_wanted;
	memcpy(window->text_kept.cursor, window->text_cursor, sizeof(window->text_cursor));
	window->text_kept.context_set = window->text_context_set;
	memcpy(window->text_kept.surrounding, window->text_surrounding, sizeof(window->text_surrounding));
	window->text_kept.surrounding_cursor = window->text_surrounding_cursor;
	window->text_kept.surrounding_anchor = window->text_surrounding_anchor;
	window->text_kept.hint = window->text_hint;
	window->text_kept.purpose = window->text_purpose;

	/* Off. */
	kl_window_text_input(window, 0);
}

/*
 * Gives the program its text input back, as it last asked for it; the caller
 * says first that the text input is held no more.
 */
void
keiui_chrome_text_return(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;
	const char *text;

	/* Off for what held it, then the program's caret, text and on or off. */
	window = chrome->window;
	kl_window_text_input(window, 0);
	kl_window_text_cursor(window, window->text_kept.cursor[0], window->text_kept.cursor[1], window->text_kept.cursor[2], window->text_kept.cursor[3]);
	text = NULL;
	if (window->text_kept.context_set)
		text = window->text_kept.surrounding;

	/* A commit taken by what held it owes the program no answer. */
	window->text_reply_owed = 0;
	kl_window_text_context(window, text, window->text_kept.surrounding_cursor, window->text_kept.surrounding_anchor, window->text_kept.hint, window->text_kept.purpose);
	kl_window_text_input(window, window->text_kept.wanted);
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
	struct kl_window_event empty;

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

	/* The program's again. */
	keiui_chrome_text_return(chrome);
}

/* Carries out what the drawn field reported: its text input, its new text, and its end. */
static void
edit_after(
	struct keiui_chrome *chrome)
{
	char *text;
	unsigned changes;
	unsigned how;
	uint32_t widget;
	int ending;

	/* A box the frame had no room for is left. */
	if (!chrome->edit_drawn) {
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
		return;
	}

	/* The report, and whether the field asks to end. */
	changes = chrome->edit_changes;
	widget = chrome->edit_widget;
	chrome->edit_changes = 0U;
	chrome->edit_closing = 0;
	ending = 0;
	if ((changes & (KL_FIELD_SUBMITTED | KL_FIELD_CANCELLED)) != 0U)
		ending = 1;

	/* A field that stays has the text input, where its caret is. */
	if (!ending)
		edit_text_input(chrome);

	/* The program hears the new text, from a copy, which stays as the program changes the box. */
	if ((changes & KL_FIELD_CHANGED) != 0U && chrome->titlebar != NULL) {
		text = strdup(chrome->field->text.text);
		if (text != NULL)
			keiui_titlebar_text_changed(chrome->titlebar, chrome->edit_id, text);
		free(text);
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

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The title bar's controls (kl_titlebar_*, <keiland/keiland_titlebar.h>) on
 * a plain Wayland compositor of Linux, which draws no controls of its own:
 * they are kept in the window's bar (chrome-private.h), which draws them
 * (chrome.c) and edits a box in place (chrome-edit.c).  Only the window's
 * thread calls these.  The menu and the controls modes are shown; tabs and a
 * sheet are not (ENOTSUP).  Changes are made in transactions, like the
 * compositor's titlebar protocol, and the bar is drawn again after a commit
 * that changed something.  A call for a window that has closed is refused
 * with ENOENT.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * One window's title bar as the program holds it: the bar it belongs to
 * (NULL once the window closed), what hears of its clicks, and whether the
 * open transaction changed anything.
 */
struct kl_titlebar {
	struct keiui_chrome *chrome;
	const struct kl_titlebar_listener *listener;
	void *data;
	int changed;
};

static int titlebar_open(struct kl_titlebar *titlebar, struct keiui_chrome **chrome);
static struct chrome_control *titlebar_control(struct keiui_chrome *chrome, uint32_t id);
static size_t titlebar_cut(const char *text, size_t size);
static int titlebar_copy(char *target, const char *text);

/*
 * Gives a window of this library's its title bar, in menu mode until
 * changed.  Returns NULL with errno set: EINVAL without a toplevel, ENOTSUP
 * for a toplevel that has no bar (another library's, or a compositor that
 * draws its own), EBUSY when it has one already, ENOMEM.
 */
struct kl_titlebar *
kl_titlebar_create(
	struct wl_display *display,
	struct xdg_toplevel *toplevel,
	const struct kl_titlebar_listener *listener,
	void *data)
{
	struct keiui_chrome *chrome;
	struct kl_titlebar *titlebar;

	(void)display;

	/* A toplevel to find the window of. */
	if (toplevel == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Its window's bar. */
	chrome = keiui_chrome_find(toplevel);
	if (chrome == NULL) {
		errno = ENOTSUP;
		return NULL;
	}

	/* One title bar for a window. */
	if (chrome->titlebar != NULL) {
		errno = EBUSY;
		return NULL;
	}

	/* The record. */
	titlebar = calloc(1, sizeof(*titlebar));
	if (titlebar == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* It belongs to the bar, which has no controls yet. */
	titlebar->chrome = chrome;
	titlebar->listener = listener;
	titlebar->data = data;
	chrome->titlebar = titlebar;

	/* Succeeded: the program holds the window's title bar. */
	return titlebar;
}

/*
 * Takes the controls away, so that the bar shows its title again (or, under
 * a compositor's frame, goes), and gives the record back.
 */
void
kl_titlebar_destroy(
	struct kl_titlebar *titlebar)
{
	struct keiui_chrome *chrome;

	/* Nothing to give back. */
	if (titlebar == NULL)
		return;

	/* The bar of a window still open loses its controls. */
	chrome = titlebar->chrome;
	if (chrome != NULL) {
		keiui_chrome_controls_clear(chrome);
		chrome->titlebar = NULL;
		chrome->updating = 0;
		chrome->dirty = 1;
	}

	/* The record goes. */
	free(titlebar);
}

/*
 * Starts a transaction; the bar is not drawn until it ends.
 */
int
kl_titlebar_begin(
	struct kl_titlebar *titlebar)
{
	struct keiui_chrome *chrome;
	int error;

	/* The bar of a window still open. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;

	/* One at a time. */
	if (chrome->updating)
		return EBUSY;

	chrome->updating = 1;
	titlebar->changed = 0;

	/* Succeeded: changes may follow. */
	return 0;
}

/*
 * Ends a transaction; the bar is drawn again at the next wait for events
 * when the transaction changed anything.
 */
int
kl_titlebar_commit(
	struct kl_titlebar *titlebar)
{
	struct keiui_chrome *chrome;
	int error;

	/* The bar of a window still open. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;

	/* Only an open transaction ends. */
	if (!chrome->updating)
		return EINVAL;

	/* A change is drawn; the same things again are not. */
	chrome->updating = 0;
	if (titlebar->changed)
		chrome->dirty = 1;
	titlebar->changed = 0;

	/* Succeeded: the changes are shown together. */
	return 0;
}

/*
 * Chooses the presentation: the menu (the title) or the controls.
 */
int
kl_titlebar_set_mode(
	struct kl_titlebar *titlebar,
	unsigned mode)
{
	struct keiui_chrome *chrome;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;

	/* One of the modes, inside a transaction. */
	if (!chrome->updating || mode > KL_TITLEBAR_SHEET)
		return EINVAL;

	/* Tabs and a sheet are not shown. */
	if (mode == KL_TITLEBAR_TABS || mode == KL_TITLEBAR_SHEET)
		return ENOTSUP;

	/* The mode the bar already has changes nothing. */
	if (mode != chrome->controls_mode) {
		chrome->controls_mode = mode;
		titlebar->changed = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Adds a control at the end, enabled and not checked.  A label too long is
 * cut before a character.
 */
int
kl_titlebar_add_control(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned role,
	unsigned priority,
	unsigned group,
	const char *label)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	int error;

	(void)group;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;

	/* A transaction, an ID, a label, a known role and priority. */
	if (!chrome->updating || id == 0U || label == NULL)
		return EINVAL;
	if (role == 0U || role > KL_CONTROL_MENU || priority > KL_PRIORITY_SECONDARY)
		return EINVAL;

	/* A new ID. */
	control = titlebar_control(chrome, id);
	if (control != NULL)
		return EEXIST;

	/* Room for it. */
	if (chrome->control_count == KEIUI_CHROME_CONTROLS)
		return E2BIG;

	/* The new control, empty of text. */
	control = &chrome->controls[chrome->control_count];
	memset(control, 0, sizeof(*control));
	control->id = id;
	control->role = role;
	control->priority = priority;
	control->enabled = 1;
	(void)titlebar_copy(control->label, label);
	chrome->control_count++;
	titlebar->changed = 1;

	/* Succeeded: the control is the bar's. */
	return 0;
}

/*
 * Removes a control.
 */
int
kl_titlebar_remove_control(
	struct kl_titlebar *titlebar,
	uint32_t id)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	size_t index;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating)
		return EINVAL;

	/* A control that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;

	/* An editing of it ends without a word: the box goes. */
	if (chrome->editing && chrome->edit_id == id)
		keiui_chrome_edit_drop(chrome);

	/* Its text goes, and the ones after it close up. */
	free(control->text);
	index = (size_t)(control - chrome->controls);
	memmove(control, control + 1, (chrome->control_count - index - 1U) * sizeof(*control));
	chrome->control_count--;
	titlebar->changed = 1;

	/* Succeeded: the control is gone. */
	return 0;
}

/*
 * Sets a control's label.
 */
int
kl_titlebar_set_control_label(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *label)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	int changed;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating || label == NULL)
		return EINVAL;

	/* A control that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;

	/* The same label changes nothing. */
	changed = titlebar_copy(control->label, label);
	if (changed)
		titlebar->changed = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Sets whether a control works now and whether it is checked (any nonzero
 * is yes).
 */
int
kl_titlebar_set_control_state(
	struct kl_titlebar *titlebar,
	uint32_t id,
	int enabled,
	int checked)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating)
		return EINVAL;

	/* A control that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;

	/* Both words as 0 or 1. */
	if (enabled != 0)
		enabled = 1;
	if (checked != 0)
		checked = 1;

	/* The same state changes nothing. */
	if (control->enabled != enabled || control->checked != checked) {
		control->enabled = enabled;
		control->checked = checked;
		titlebar->changed = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Sets a breadcrumb's look (KL_BREADCRUMB_BOXED, with a box's load
 * KL_BREADCRUMB_PROGRESS) or a progress control's share done.
 */
int
kl_titlebar_set_control_value(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned value)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating)
		return EINVAL;

	/* A control that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;

	/* A breadcrumb's box and load, else a progress control's share. */
	if (control->role == KL_CONTROL_BREADCRUMB) {
		if ((value & ~(KL_BREADCRUMB_BOXED | KL_BREADCRUMB_PROGRESS_MASK)) != 0U ||
		    (value & KL_BREADCRUMB_PROGRESS_MASK) > KL_BREADCRUMB_PROGRESS(1000U))
			return EINVAL;
	} else if (control->role != KL_CONTROL_PROGRESS || value > KL_PROGRESS_UNKNOWN) {
		return EINVAL;
	}

	/* The same value changes nothing. */
	if (control->value != value) {
		control->value = value;
		titlebar->changed = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Sets a search's or a breadcrumb's text and what it shows when empty (NULL
 * is empty).  E2BIG for a text longer than KEIUI_CHROME_TEXT_MOST bytes; a
 * placeholder too long is cut before a character.
 */
int
kl_titlebar_set_control_text(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *text,
	const char *placeholder)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	const char *shown;
	char *copy;
	size_t length;
	int differ;
	int changed;
	int error;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating)
		return EINVAL;

	/* A search or a breadcrumb that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;
	if (control->role != KL_CONTROL_SEARCH && control->role != KL_CONTROL_BREADCRUMB)
		return EINVAL;

	/* No text is an empty one. */
	if (text == NULL)
		text = "";
	if (placeholder == NULL)
		placeholder = "";

	/* A text too long for the bar. */
	length = strlen(text);
	if (length > KEIUI_CHROME_TEXT_MOST)
		return E2BIG;

	/* A new text takes the old one's place. */
	shown = control->text;
	if (shown == NULL)
		shown = "";
	differ = strcmp(shown, text);
	if (differ != 0) {
		copy = strdup(text);
		if (copy == NULL)
			return ENOMEM;

		/* The bar's own copy. */
		free(control->text);
		control->text = copy;
		titlebar->changed = 1;
	}

	/* So does a new placeholder. */
	changed = titlebar_copy(control->placeholder, placeholder);
	if (changed)
		titlebar->changed = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Takes a breadcrumb's parts; the box shows its text, not the parts.
 */
int
kl_titlebar_set_breadcrumb(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *const *segments,
	size_t count)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	int error;

	(void)segments;
	(void)count;

	/* The bar of a window still open, inside a transaction. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;
	if (!chrome->updating)
		return EINVAL;

	/* A breadcrumb that is there. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;
	if (control->role != KL_CONTROL_BREADCRUMB)
		return EINVAL;

	/* Succeeded: nothing of them is shown. */
	return 0;
}

/*
 * Gives a box the keyboard: its editing starts with its whole text selected,
 * or selects it all again.  ENOTSUP while no bar shows the controls (full
 * screen, or the menu mode).
 */
int
kl_titlebar_focus_control(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned mode)
{
	struct keiui_chrome *chrome;
	struct chrome_control *control;
	uint32_t top;
	int error;

	/* The bar of a window still open. */
	error = titlebar_open(titlebar, &chrome);
	if (error != 0)
		return error;

	/* A box that is there, and a known way of taking the keyboard. */
	control = titlebar_control(chrome, id);
	if (control == NULL)
		return ENOENT;
	if (control->role != KL_CONTROL_SEARCH && control->role != KL_CONTROL_BREADCRUMB)
		return EINVAL;
	if (mode > KL_FOCUS_EDIT)
		return EINVAL;

	/* A box the window shows. */
	top = keiui_chrome_top(chrome->window);
	if (top == 0U || chrome->controls_mode != KL_TITLEBAR_CONTROLS)
		return ENOTSUP;

	/* Succeeded: the field takes the keyboard. */
	keiui_chrome_edit_begin(chrome, id);
	return 0;
}

/*
 * Lets a title bar's calls fail from now on: its window's bar is gone.
 */
void
keiui_titlebar_forget(
	struct kl_titlebar *titlebar)
{
	titlebar->chrome = NULL;
}

/*
 * Tells the program's listener that a control was clicked.
 */
void
keiui_titlebar_activate(
	struct kl_titlebar *titlebar,
	uint32_t id,
	struct wl_seat *seat,
	uint32_t serial)
{
	/* A program that hears of no click. */
	if (titlebar->listener == NULL || titlebar->listener->control_activated == NULL)
		return;

	titlebar->listener->control_activated(titlebar->data, titlebar, id, 0U, seat, serial);
}

/*
 * Tells the program's listener that the text of the box being edited
 * changed.
 */
void
keiui_titlebar_text_changed(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *text)
{
	/* A program that hears of no text. */
	if (titlebar->listener == NULL || titlebar->listener->text_changed == NULL)
		return;

	titlebar->listener->text_changed(titlebar->data, titlebar, id, text);
}

/*
 * Tells the program's listener that the editing of a box ended, with its
 * text and how (KL_TEXT_*).
 */
void
keiui_titlebar_text_done(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *text,
	unsigned how)
{
	/* A program that hears of no end. */
	if (titlebar->listener == NULL || titlebar->listener->text_done == NULL)
		return;

	titlebar->listener->text_done(titlebar->data, titlebar, id, text, how);
}

/* Finds the bar of a title bar whose window is still open; 0 or an errno value. */
static int
titlebar_open(
	struct kl_titlebar *titlebar,
	struct keiui_chrome **chrome)
{
	/* A title bar at all. */
	if (titlebar == NULL)
		return EINVAL;

	/* Its window may have closed first. */
	if (titlebar->chrome == NULL)
		return ENOENT;

	/* Succeeded: the window's bar. */
	*chrome = titlebar->chrome;
	return 0;
}

/* Finds the control of an ID; NULL when there is none. */
static struct chrome_control *
titlebar_control(
	struct keiui_chrome *chrome,
	uint32_t id)
{
	unsigned index;

	/* Each one of the bar. */
	for (index = 0U; index < chrome->control_count; index++) {
		if (chrome->controls[index].id == id)
			return &chrome->controls[index];
	}

	/* No such control. */
	return NULL;
}

/* Reports how many bytes of a text fit a buffer of a size with its end, without cutting a UTF-8 character. */
static size_t
titlebar_cut(
	const char *text,
	size_t size)
{
	size_t length;

	/* A text that fits is whole. */
	length = strlen(text);
	if (length < size)
		return length;

	/* Cut before a character, not inside one. */
	length = size - 1U;
	while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
		length--;

	/* The bytes kept. */
	return length;
}

/* Copies a label or placeholder into its buffer, cut when too long; 1 when it changed. */
static int
titlebar_copy(
	char *target,
	const char *text)
{
	size_t length;
	int differ;

	/* The part of the text that fits. */
	length = titlebar_cut(text, KEIUI_CHROME_LABEL);

	/* The same as kept. */
	differ = strncmp(target, text, length);
	if (differ == 0 && target[length] == '\0')
		return 0;

	memcpy(target, text, length);
	target[length] = '\0';

	/* It changed. */
	return 1;
}

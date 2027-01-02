/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The picker of a select shown as a menu list (a drop-down): a list of its
 * options the engine draws over the page, below the select or above it.
 *
 * page->picker.owner is the select it is open for.  Its rows (the options and
 * optgroup labels that are shown) are kept in a table, which is made when the
 * picker opens and again when the document has changed, so that a key or a
 * pointer does not compute the style of every option.  page_paint places the
 * picker against the select's box of the last layout and copies the rows that
 * show, which page_paint_work then draws over everything else.
 *
 * While it is open the keys are the picker's and the page hears none of them:
 * the arrows, Home, End and Page Up and Down and typing move the highlight,
 * Enter and Tab choose it, Alt with Up or Down chooses it too, and Escape
 * closes.  The value changes only when a row is chosen (or when the picker is
 * closed after the keys moved the highlight), with input and change.
 *
 * A press of the main button on a select opens it (the default action of
 * mousedown), and dragging to a row and letting go chooses it.  While it is
 * open the pointer is the picker's too: it takes every press and its release,
 * with the moves and the wheel, and a press or a wheel outside it closes it.
 * Releasing a row, or a finger's tap on one, chooses it; the select then gets
 * pointerup, mouseup and click.
 *
 * A list with more rows than it shows (a select's or a datalist's) also
 * scrolls by the pixel under a finger or a touch pad's fingers: the program's
 * scroll gesture that begins over it is the list's (page_picker_scroll_range
 * and page_picker_scroll_by), so that nothing else moves until it ends.
 *
 * The calendar of a date or time input (page/calendar.c) is the other kind of
 * picker: it is placed, framed, closed by a press outside and given the keys,
 * the pointer and the finger the same way, and what is in it is its own.
 *
 * The suggestions of an input's datalist (page/suggest.c) are the third kind.
 * The focus stays in the field, so only a few keys are the list's, the field
 * takes its presses, and a press outside closes the list and goes to the page.
 */

#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How a picker's row is chosen: with a click that follows, without one, or with the release of a button first. */
#define PICKER_ACCEPT_CLICK	0
#define PICKER_ACCEPT_QUIET	1
#define PICKER_ACCEPT_MOUSE	2

/* The room before an option in an optgroup, after the text's start, and to the right of the widest row (CSS pixels). */
#define PICKER_NESTED		20
#define PICKER_END_ROOM		8

/* The scroll thumb's width and the frame's thickness (CSS pixels). */
#define PICKER_THUMB		4
#define PICKER_BORDER		1

/* How far from a field's right edge its suggestions' indicator is pressed (CSS pixels). */
#define PICKER_INDICATOR	20

/* The weight of an optgroup's label. */
#define PICKER_GROUP_WEIGHT	700

static int picker_sync(struct page *page);
static int picker_close_calendar(struct page *page);
static void picker_position(struct page *page, struct layout_tree *tree, const struct layout_box *box, const struct layout_rect *rect,
    layout_unit width, layout_unit height, int upward);
static int picker_rows_build(struct page *page);
static int picker_rows_add(struct page *page, struct dom_element *element, int group, int nested);
static long picker_index(const struct page *page, const struct dom_element *element);
static struct dom_element *picker_row_at(const struct page *page, int x, int y);
static struct dom_element *picker_choosable_from(const struct page *page, long from, long step);
static struct dom_element *picker_move(const struct page *page, long rows);
static void picker_fix(struct page *page);
static void picker_highlight(struct page *page, struct dom_element *option);
static struct dom_element *picker_typed(struct page *page, const char *text);
static void picker_reveal(struct page *page);
static int picker_accept(struct page *page, struct dom_element *option, int how);
static int picker_measure(struct page *page, struct layout_tree *tree, const struct css_style *style);
static int picker_view_rows(struct page *page, const struct css_style *style);
static int picker_label(const struct page_picker_row *row, struct wb_units *label);
static void picker_drop(struct page *page);
static void picker_tell(struct page *page, int open);
static int picker_suggest_outside(struct page *page, const struct page_pointer *pointer);

/*
 * Tells whether a picker is open.
 */
int
page_picker_shown(
	const struct page *page)
{
	return page->picker.owner != NULL;
}

/*
 * Opens the picker of a select, closing another's first (a date or time input
 * gets its calendar, a file input asks the program for files).  Nothing opens
 * for what is not a menu list select in the document, a disabled one, or one
 * with no row to show.  Returns 0 or an error number.
 */
int
page_picker_open(
	struct page *page,
	struct dom_element *select)
{
	struct dom_element *chosen;
	long index;
	int type;
	int error;

	/* An input's picker is its calendar, the list of its suggestions, or the program's file chooser. */
	if (select != NULL && dom_element_is(&select->node, DOM_NS_HTML, DOM_TAG_INPUT)) {
		type = dom_input_type(select);
		if (type == DOM_INPUT_FILE)
			return page_file_open(page, select);
		error = page_calendar_open(page, select);
		if (error != 0)
			return error;
		picker_tell(page, 1);
		return page_suggest_click(page, select);
	}

	/* It is open already, or another is (which is closed first). */
	if (page->picker.owner == select)
		return 0;
	if (page->picker.owner != NULL) {
		error = page_picker_close(page, 0);
		if (error != 0)
			return error;
	}

	/* Only a menu list select the person may use opens one. */
	if (select == NULL || !dom_element_is(&select->node, DOM_NS_HTML, DOM_TAG_SELECT))
		return 0;
	if (!dom_is_connected(&select->node) || dom_select_list_rows(select) != 0)
		return 0;
	if (bind_element_disabled(select))
		return 0;

	/* Its rows; with none there is nothing to show. */
	page->picker.owner = select;
	page->picker.kind = PAGE_PICKER_SELECT;
	error = picker_rows_build(page);
	if (error != 0 || page->picker.row_count == 0U) {
		page_picker_clear(page);
		return 0;
	}

	/* The highlight starts at the chosen option, or at the first a person can choose. */
	chosen = dom_select_chosen(select);
	index = chosen == NULL ? -1 : picker_index(page, chosen);
	if (index < 0 || !page->picker.rows[index].choosable)
		chosen = picker_choosable_from(page, 0, 1);
	page->picker.highlight = chosen;
	page->picker.pending = chosen;

	/* The next page_paint places it (the layout may be old in a script). */
	page->select_typed_length = 0;
	page->focus_generation++;
	picker_tell(page, 1);

	/* Succeeded: the picker is open. */
	return 0;
}

/*
 * Closes the picker.  With commit, the option the keys chose becomes the
 * select's value, with input and change (no click); a calendar's value is the
 * input's already, and change follows when it is another one than when it
 * opened.  Returns 0 or an error number.
 */
int
page_picker_close(
	struct page *page,
	int commit)
{
	struct dom_element *select;
	struct dom_element *pending;
	struct dom_element *chosen;
	int error;
	int choose;

	/* A list of suggestions is forgotten, open or not yet. */
	page->suggest_for = NULL;
	page->suggest_built = 0;

	/* Nothing is open. */
	select = page->picker.owner;
	if (select == NULL)
		return 0;
	if (page->picker.kind == PAGE_PICKER_SUGGEST) {
		page_picker_clear(page);
		page->focus_generation++;
		return 0;
	}
	if (page->picker.kind == PAGE_PICKER_CALENDAR)
		return picker_close_calendar(page);
	pending = page->picker.pending;

	/* The select and the choice stay while the picker is cleared and the page hears of the change. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&select);
	if (error != 0) {
		page_picker_clear(page);
		return error;
	}
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&pending);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&select);
		page_picker_clear(page);
		return error;
	}
	page_picker_clear(page);
	page->focus_generation++;

	/* The keys' choice is taken only while it is still an option of this select a person can choose. */
	choose = commit && pending != NULL && dom_is_connected(&select->node);
	if (choose)
		choose = dom_option_select(&pending->node) == &select->node && page_option_choosable(page, &pending->node);
	if (choose) {
		chosen = dom_select_chosen(select);
		if (chosen != pending) {
			dom_select_remember(select);
			(void)dom_select_choose(select, pending, NULL, DOM_SELECT_ONLY);
			if (dom_select_changed_since(select))
				error = page_select_changed(page, select);
		}
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&pending);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&select);
	return error;
}

/*
 * Takes a key while the picker is open: the page hears nothing of it (*taken
 * says so).  A picker whose select can no longer have one closes instead, and
 * the key is the page's.  Returns 0 or an error number.
 */
int
page_picker_key(
	struct page *page,
	const char *key,
	const char *text,
	unsigned modifiers,
	int pressed,
	int *taken)
{
	struct dom_element *target;
	long step;
	int open;
	int plain_alt;
	int vertical;

	/* A list of suggestions takes only its own keys. */
	open = picker_sync(page);
	if (open && page->picker.kind == PAGE_PICKER_SUGGEST)
		return page_suggest_key(page, key, modifiers, pressed, taken);

	/* The key is for the picker as it is now; a release says nothing to it. */
	*taken = open;
	if (!open || !pressed)
		return 0;
	if (page->picker.kind == PAGE_PICKER_CALENDAR)
		return page_calendar_key(page, key, modifiers);

	/* Alt with Up or Down chooses the highlighted row; any other key with Ctrl, Alt or Meta is dropped. */
	vertical = strcmp(key, "ArrowDown") == 0 || strcmp(key, "ArrowUp") == 0;
	plain_alt = (modifiers & BIND_MOD_ALT) != 0U && (modifiers & (BIND_MOD_CTRL | BIND_MOD_META)) == 0U;
	if (plain_alt && vertical)
		return picker_accept(page, page->picker.highlight, PICKER_ACCEPT_QUIET);
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Enter and Tab choose the highlighted row; Escape closes, keeping the keys' choice. */
	if (strcmp(key, "Enter") == 0 || strcmp(key, "Tab") == 0)
		return picker_accept(page, page->picker.highlight, PICKER_ACCEPT_CLICK);
	if (strcmp(key, "Escape") == 0)
		return page_picker_close(page, 1);

	/* Page Up and Page Down go a screenful less a row. */
	step = page->picker.placed ? page->picker.shown - 1 : PAGE_PICKER_SHOWN_MAX - 1;
	if (step < 1)
		step = 1;

	/* The row the key takes the highlight to. */
	target = NULL;
	if (strcmp(key, "ArrowDown") == 0) {
		target = picker_move(page, 1);
	} else if (strcmp(key, "ArrowUp") == 0) {
		target = picker_move(page, -1);
	} else if (strcmp(key, "Home") == 0) {
		target = picker_choosable_from(page, 0, 1);
	} else if (strcmp(key, "End") == 0) {
		target = picker_choosable_from(page, (long)page->picker.row_count - 1, -1);
	} else if (strcmp(key, "PageDown") == 0) {
		target = picker_move(page, step);
	} else if (strcmp(key, "PageUp") == 0) {
		target = picker_move(page, -step);
	} else if (strcmp(key, " ") == 0) {
		/* Space is a character of the text typed while one is being typed, and nothing otherwise. */
		if (page->select_typed_length == 0U || page->now - page->select_typed_at > 1000.0)
			return 0;
		target = picker_typed(page, text);
	} else {
		target = picker_typed(page, text);
	}
	if (target != NULL)
		picker_highlight(page, target);

	/* Succeeded: the key is the picker's. */
	return 0;
}

/*
 * Tells whether the picker takes the pointer: it is open, or a press or a
 * finger it took is not over.
 */
int
page_picker_busy(
	const struct page *page)
{
	return page->picker.owner != NULL || page->picker_press >= 0 || page->picker_touch != 0U;
}

/*
 * Tells whether a point (in the page's document, in pixels) is in the open
 * picker.
 */
int
page_picker_hit(
	const struct page *page,
	int x,
	int y)
{
	const struct page_picker *picker;
	layout_unit at_x;
	layout_unit at_y;

	picker = &page->picker;
	if (picker->owner == NULL || !picker->placed)
		return 0;
	at_x = (layout_unit)x * LAYOUT_UNIT;
	at_y = (layout_unit)y * LAYOUT_UNIT;
	return at_x >= picker->x && at_x < picker->x + picker->width && at_y >= picker->y && at_y < picker->y + picker->height;
}

/*
 * Takes a press or a release of a button (or of a tap's finger) for the
 * picker: *taken says the page hears nothing of it.  Returns 0 or an error
 * number.
 */
int
page_picker_button(
	struct page *page,
	const struct page_pointer *pointer,
	int pressed,
	int *taken)
{
	struct dom_element *row;
	uint32_t contact;
	int own;
	int inside;
	int open;

	*taken = 0;
	contact = pointer->contact;
	own = contact != 0U && contact == page->picker_touch;

	/* A press closes an open picker or is inside it; with none open, the press (unless a finger it took) is the page's. */
	if (pressed) {
		if (page->picker.owner == NULL && !own) {
			page->picker_press = -1;
			return 0;
		}
		open = picker_sync(page);
		if (!open && !own)
			return 0;
		if (open && page->picker.kind == PAGE_PICKER_SUGGEST) {
			inside = page_picker_hit(page, pointer->x, pointer->y);
			if (!inside) {
				page->picker_press = -1;
				return picker_suggest_outside(page, pointer);
			}
			page_suggest_highlight(page, page_suggest_row_at(page, pointer->x, pointer->y));
		} else if (open) {
			inside = page_picker_hit(page, pointer->x, pointer->y);
			if (inside && page->picker.kind == PAGE_PICKER_CALENDAR) {
				page_calendar_press(page, pointer);
			} else if (inside) {
				row = picker_row_at(page, pointer->x, pointer->y);
				if (row != NULL && row != page->picker.highlight) {
					page->picker.highlight = row;
					page->focus_generation++;
				}
			} else {
				*taken = 1;
				if (contact == 0U)
					page->picker_press = pointer->button;
				return page_picker_close(page, 1);
			}
		}
		if (contact == 0U)
			page->picker_press = pointer->button;
		*taken = 1;
		return 0;
	}

	/* The release of a press the picker took: on a row it chooses it. */
	if ((contact == 0U && page->picker_press == pointer->button) || own) {
		page->picker_press = -1;
		if (own)
			page->picker_touch = 0;
		*taken = 1;
		open = picker_sync(page);
		if (!open)
			return 0;
		if (page->picker.kind == PAGE_PICKER_CALENDAR)
			return page_calendar_release(page, pointer);
		if (page->picker.kind == PAGE_PICKER_SUGGEST) {
			if (pointer->button != BROWSER_BUTTON_PRIMARY)
				return 0;
			return page_suggest_accept(page, page_suggest_row_at(page, pointer->x, pointer->y));
		}
		row = picker_row_at(page, pointer->x, pointer->y);
		if (row == NULL)
			return 0;
		return picker_accept(page, row, PICKER_ACCEPT_MOUSE);
	}

	/* The release of the press that opened it: on a row it chooses it, elsewhere the page hears it. */
	if (contact == 0U && page->picker.owner != NULL && page->picker.press_held && pointer->button == BROWSER_BUTTON_PRIMARY) {
		open = picker_sync(page);
		page->picker.press_held = 0;
		if (!open)
			return 0;
		row = picker_row_at(page, pointer->x, pointer->y);
		if (row == NULL)
			return 0;
		*taken = 1;
		return picker_accept(page, row, PICKER_ACCEPT_MOUSE);
	}

	/* Succeeded: it is the page's. */
	return 0;
}

/*
 * Takes a move of the pointer while the picker is open: the row under it is
 * highlighted (the keys' choice stays), and the page hears nothing.
 */
int
page_picker_move(
	struct page *page,
	const struct page_pointer *pointer,
	int *taken)
{
	struct dom_element *row;
	int open;

	*taken = 0;
	open = picker_sync(page);
	if (!open)
		return 0;

	/* A list of suggestions has the pointer only over it; elsewhere the page does. */
	if (page->picker.kind == PAGE_PICKER_SUGGEST) {
		*taken = page_picker_hit(page, pointer->x, pointer->y);
		if (*taken)
			page_suggest_highlight(page, page_suggest_row_at(page, pointer->x, pointer->y));
		return 0;
	}
	*taken = 1;
	if (page->picker.kind == PAGE_PICKER_CALENDAR) {
		page_calendar_hover(page, pointer);
		return 0;
	}
	row = picker_row_at(page, pointer->x, pointer->y);
	if (row != NULL && row != page->picker.highlight) {
		page->picker.highlight = row;
		page->focus_generation++;
	}
	return 0;
}

/*
 * Takes a turn of the wheel while the picker is open: over it, the list
 * scrolls by whole rows (what is left of a row is kept); elsewhere, the picker
 * closes and the page does not scroll.
 */
int
page_picker_wheel(
	struct page *page,
	const struct page_pointer *pointer,
	int *taken)
{
	struct page_picker *picker;
	double row;
	long rows;
	long first;
	long last;
	int between;
	int inside;
	int open;

	*taken = 0;
	open = picker_sync(page);
	if (!open)
		return 0;
	*taken = 1;
	inside = page_picker_hit(page, pointer->x, pointer->y);
	if (!inside)
		return page_picker_close(page, 1);
	if (page->picker.kind == PAGE_PICKER_CALENDAR)
		return page_calendar_wheel(page, pointer);

	/* The distance, in rows; the rest is kept for the next turn. */
	picker = &page->picker;
	row = (double)layout_to_px(picker->row);
	if (row <= 0.0)
		return 0;
	picker->wheel_rest += pointer->delta_y;
	rows = (long)(picker->wheel_rest / row);
	picker->wheel_rest -= (double)rows * row;

	/* A list between rows is put on a row's boundary first: going up, the row at its top is that step. */
	between = rows != 0 && picker->offset > 0;
	first = picker->first + rows;
	if (between && rows < 0)
		first++;
	last = picker->total - picker->shown;
	if (first > last) {
		first = last;
		picker->wheel_rest = 0.0;
	}
	if (first < 0) {
		first = 0;
		picker->wheel_rest = 0.0;
	}
	if (first != picker->first || between) {
		picker->first = first;
		picker->offset = 0;
		page->focus_generation++;
	}
	return 0;
}

/*
 * Tells whether the list under a place (in the page's document, in pixels)
 * scrolls, a select's or a datalist's with more rows than it shows, and if it
 * does gives *state where it is scrolled, how far it goes and its size.
 */
int
page_picker_scroll_range(
	struct page *page,
	const struct page_pointer *pointer,
	struct page_scroll_state *state)
{
	const struct page_picker *picker;
	layout_unit position;
	layout_unit end;
	int inside;
	int open;

	memset(state, 0, sizeof(*state));
	open = picker_sync(page);
	if (!open)
		return 0;

	/* A calendar turns by months, and a list whose rows all show does not move. */
	picker = &page->picker;
	if (picker->kind == PAGE_PICKER_CALENDAR || !picker->placed || picker->row <= 0 || picker->total <= picker->shown)
		return 0;
	inside = page_picker_hit(page, pointer->x, pointer->y);
	if (!inside)
		return 0;

	/* It goes down and up only. */
	position = (layout_unit)picker->first * picker->row + picker->offset;
	end = (layout_unit)(picker->total - picker->shown) * picker->row;
	state->zoom = 1.0;
	state->y = (double)layout_to_px(position);
	state->high_y = (double)layout_to_px(end);
	state->width = (double)layout_to_px(picker->width);
	state->height = (double)layout_to_px(picker->height);

	/* Succeeded: the list scrolls. */
	return 1;
}

/*
 * Moves the open list by a finger's distance in pixels (positive scrolls
 * down), within its ends.  A distance too short to show is kept for the next.
 * Reports whether the list took the distance: 0 at an end it goes against, or
 * with no list that scrolls.
 */
int
page_picker_scroll_by(
	struct page *page,
	double delta_y)
{
	struct page_picker *picker;
	long long position;
	long long target;
	long long end;
	double distance;
	layout_unit move;
	int open;

	/* The list as it is now, which may have closed or lost rows since the gesture began. */
	open = picker_sync(page);
	if (!open)
		return 0;
	picker = &page->picker;
	if (picker->kind == PAGE_PICKER_CALENDAR || !picker->placed || picker->row <= 0 || picker->total <= picker->shown)
		return 0;

	/* At an end, a move that goes past it goes nowhere. */
	position = (long long)picker->first * picker->row + picker->offset;
	end = (long long)(picker->total - picker->shown) * picker->row;
	if ((delta_y > 0.0 && position >= end) || (delta_y < 0.0 && position <= 0)) {
		picker->gesture_rest = 0.0;
		return 0;
	}

	/* Takes the whole layout units of the distance and keeps the rest, so that a slow finger moves it too. */
	distance = delta_y + picker->gesture_rest;
	move = layout_from_px((float)distance);
	picker->gesture_rest = distance - (double)layout_to_px(move);
	target = position + move;
	if (target < 0) {
		target = 0;
		picker->gesture_rest = 0.0;
	}
	if (target > end) {
		target = end;
		picker->gesture_rest = 0.0;
	}

	/* The first row shown and how much of it is above the list. */
	if (target != position) {
		picker->first = (long)(target / picker->row);
		picker->offset = (layout_unit)(target % picker->row);
		page->focus_generation++;
	}

	/* Succeeded: the list took the distance. */
	return 1;
}

/*
 * Takes a finger (PAGE_TOUCH_*) for the picker: while it is open, a finger
 * that goes down is the picker's (outside it, the picker closes), and so are
 * its later events and the tap after it.
 */
int
page_picker_touch(
	struct page *page,
	int kind,
	uint32_t contact,
	const struct page_pointer *pointer,
	int *taken)
{
	int inside;
	int open;

	*taken = 0;

	/* A finger down with no picker is not one it takes. */
	if (kind == PAGE_TOUCH_DOWN) {
		if (page->picker.owner == NULL) {
			page->picker_touch = 0;
			return 0;
		}
		open = picker_sync(page);
		if (!open) {
			page->picker_touch = 0;
			return 0;
		}
		inside = page_picker_hit(page, pointer->x, pointer->y);
		if (!inside && page->picker.kind == PAGE_PICKER_SUGGEST) {
			page->picker_touch = 0;
			return picker_suggest_outside(page, pointer);
		}
		page->picker_touch = contact;
		*taken = 1;
		if (!inside)
			return page_picker_close(page, 1);
		if (page->picker.kind == PAGE_PICKER_CALENDAR)
			return page_calendar_touch(page, kind, pointer);
		return 0;
	}

	/* The rest of the finger it took (the tap after the up is taken by page_picker_button). */
	if (contact == page->picker_touch && contact != 0U) {
		*taken = 1;
		if (kind == PAGE_TOUCH_CANCEL)
			page->picker_touch = 0;
		if (page->picker.owner != NULL && page->picker.kind == PAGE_PICKER_CALENDAR)
			return page_calendar_touch(page, kind, pointer);
	}
	return 0;
}

/*
 * Scrolls an open list by the least that shows a row whole: a first row partly
 * above the list, or one below the rows that fit, is moved into it.
 */
void
page_picker_reveal_row(
	struct page_picker *picker,
	long index)
{
	/* A row at or above the top goes to the top, whole. */
	if (index < picker->first || (index == picker->first && picker->offset > 0)) {
		picker->first = index;
		picker->offset = 0;
	}

	/* A row below the whole ones goes to the bottom, with the list on a row's boundary. */
	if (index >= picker->first + picker->shown) {
		picker->first = index - picker->shown + 1;
		picker->offset = 0;
	}
}

/*
 * The default action of mousedown on a select shown as a menu list: the
 * picker opens, and the press held goes on to it (a drag chooses a row).
 */
int
page_picker_press_default(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;
	struct dom_element *select;
	int error;

	if (pointer->button != BROWSER_BUTTON_PRIMARY)
		return 0;

	/* The select the press is on (an option or a group of one stands for it), or a date input. */
	node = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (node != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_INPUT))
		return page_calendar_press_default(page, pointer, (struct dom_element *)node);
	if (node != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTION))
		node = dom_option_select(node);
	else if (node != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTGROUP))
		node = node->parent;
	if (node == NULL || !dom_element_is(node, DOM_NS_HTML, DOM_TAG_SELECT))
		return 0;
	select = (struct dom_element *)node;
	error = page_picker_open(page, select);
	if (error != 0)
		return error;

	/* A tap's press is not held: its release comes at once. */
	if (page->picker.owner == select)
		page->picker.press_held = pointer->contact == 0U;
	return 0;
}

/*
 * Places the open picker against its select or input, on the page's thread,
 * before the page is painted: it closes when its element can no longer have
 * it, or has left the part of the page the view shows.
 */
void
page_picker_place(
	struct page *page)
{
	struct page_picker *picker;
	struct dom_element *select;
	const struct layout_box *box;
	const struct css_style *style;
	struct layout_tree *tree;
	struct layout_rect rect;
	layout_unit left;
	layout_unit top;
	layout_unit row;
	layout_unit border;
	layout_unit view_x;
	layout_unit view_y;
	layout_unit view_width;
	layout_unit view_height;
	layout_unit below;
	layout_unit above;
	layout_unit need;
	layout_unit height;
	layout_unit width;
	float zoom;
	long rows;
	long total;
	long shown;
	int calendar;
	int monospace;
	int found;
	int open;
	int upward;
	int error;

	/* A list of suggestions that is wanted opens or changes with what the field and the document hold now. */
	if (page->suggest_for != NULL)
		(void)page_suggest_sync(page);

	/* Only an open picker is placed, and only while its element still has one (a calendar's change waits for the blur then). */
	picker = &page->picker;
	calendar = picker->owner != NULL && picker->kind == PAGE_PICKER_CALENDAR;
	if (calendar) {
		open = page_calendar_ready(page);
		if (!open)
			page_picker_clear(page);
	} else {
		open = picker_sync(page);
	}
	if (!open)
		return;
	picker_tell(page, 1);
	select = picker->owner;
	found = page_frame_tree(page, select->node.document, &tree, &left, &top);
	box = found ? layout_box_of(tree, &select->node) : NULL;
	if (box == NULL || box->style == NULL || !layout_node_bounds(tree, &select->node, &rect)) {
		picker_drop(page);
		return;
	}
	style = box->style;

	/* A view of another size closes it. */
	if (picker->placed && (page->viewport_width != picker->viewport_width || page->viewport_height != picker->viewport_height)) {
		picker_drop(page);
		return;
	}

	/* The element's box and the part of the page the view shows, in the page's document. */
	rect.x += left;
	rect.y += top;
	view_x = layout_place_from_px((float)page->scroll_x);
	view_y = layout_place_from_px((float)page->scroll_y);
	view_width = (layout_unit)page->viewport_width * LAYOUT_UNIT;
	view_height = (layout_unit)page->viewport_height * LAYOUT_UNIT;

	/* An element wholly out of the view has no picker. */
	if (rect.x + rect.width <= view_x || rect.x >= view_x + view_width ||
	    rect.y + rect.height <= view_y || rect.y >= view_y + view_height) {
		picker_drop(page);
		return;
	}
	zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;
	border = layout_from_px((float)PICKER_BORDER * zoom);
	below = view_y + view_height - (rect.y + rect.height);
	if (below < 0)
		below = 0;
	above = rect.y - view_y;
	if (above < 0)
		above = 0;

	/* A calendar keeps its size (its days are squeezed into a small view), below the input or where there is more room. */
	if (calendar) {
		error = page_calendar_layout(page, tree, style, zoom, view_height, &width, &height);
		if (error != 0) {
			page_picker_clear(page);
			return;
		}
		picker->zoom = zoom;
		picker->plain = picker->calendar->font;
		picker->border = border;
		upward = below < height && above > below;
		picker->placed = 1;
		picker_position(page, tree, box, &rect, width, height, upward);
		return;
	}

	/* A list of suggestions, sized by its own rows. */
	if (picker->kind == PAGE_PICKER_SUGGEST) {
		error = page_suggest_layout(page, tree, style, zoom, view_width, below, above, rect.width, &width, &height, &upward);
		if (error != 0) {
			picker_drop(page);
			return;
		}
		picker_position(page, tree, box, &rect, width, height, upward);
		page_suggest_view(page);
		return;
	}

	/* A select's rows: up to 20, below the select, or above it where there is more room. */
	error = layout_control_list_row(tree, style, &row);
	if (error != 0 || row <= 0) {
		page_picker_clear(page);
		return;
	}
	total = (long)picker->row_count;
	rows = total < PAGE_PICKER_SHOWN_MAX ? total : PAGE_PICKER_SHOWN_MAX;
	need = (layout_unit)rows * row + 2 * border;
	upward = 0;
	height = need;
	if (below < need) {
		if (above > below) {
			upward = 1;
			if (above < need)
				height = above;
		} else {
			height = below;
		}
	}
	shown = (long)((height - 2 * border) / row);
	if (shown < 1)
		shown = 1;
	height = (layout_unit)shown * row + 2 * border;

	/* The fonts, and the width: the select's, or the widest row's with the thumb and a little room. */
	monospace = 0;
	if (style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	layout_control_font(tree, style, &picker->plain);
	text_select_font(tree->text, monospace, style->font_size, PICKER_GROUP_WEIGHT, &picker->bold);
	layout_font_language(style, &picker->bold);
	picker->bold.letter = picker->plain.letter;
	picker->zoom = zoom;
	if (!picker->widest_known || picker->widest_size != style->font_size * zoom) {
		error = picker_measure(page, tree, style);
		if (error != 0)
			picker->widest = 0;
	}
	picker->thumb = shown < total ? layout_from_px((float)PICKER_THUMB * zoom) : 0;
	width = picker->widest + layout_from_px((float)PICKER_END_ROOM * zoom) + picker->thumb + 2 * border;
	if (width < rect.width)
		width = rect.width;

	/* The first row shown: at first the least that shows the highlight, later within the list. */
	picker->shown = shown;
	picker->total = total;
	if (!picker->placed) {
		picker->first = 0;
		picker->placed = 1;
		picker_reveal(page);
	}
	if (picker->first > total - shown)
		picker->first = total - shown;
	if (picker->first < 0)
		picker->first = 0;
	picker->row = row;
	picker->border = border;
	if (picker->first >= total - shown || picker->offset >= row)
		picker->offset = 0;
	picker_position(page, tree, box, &rect, width, height, upward);

	/* The rows that show, for the painting; without them it cannot be drawn. */
	error = picker_view_rows(page, style);
	if (error != 0)
		page_picker_clear(page);
}

/*
 * Adds the open picker to the page's display list, over everything painted so
 * far.  It only reads the page (the painting is lent to another thread).
 */
int
page_picker_paint(
	struct page *page)
{
	const struct page_picker *picker;
	struct paint_picker drawing;
	size_t first;
	int error;

	/* Only a picker page_paint placed is drawn. */
	picker = &page->picker;
	if (picker->owner == NULL || !picker->placed)
		return 0;
	memset(&drawing, 0, sizeof(drawing));
	drawing.x = picker->x;
	drawing.y = picker->y;
	drawing.width = picker->width;
	drawing.height = picker->height;
	drawing.row = picker->row;
	drawing.border = picker->border;
	drawing.thumb = picker->thumb;
	drawing.zoom = picker->zoom;
	drawing.plain = picker->plain;
	drawing.bold = picker->bold;
	drawing.rtl = picker->rtl;
	drawing.rows = picker->view;
	drawing.count = picker->view_count;
	drawing.first = picker->first;
	drawing.total = picker->total;
	drawing.offset = picker->offset;
	drawing.shown = picker->shown;

	/* The items, pinned with the element's box. */
	first = page->paint.items.count;
	if (picker->kind == PAGE_PICKER_CALENDAR)
		error = paint_add_calendar_picker(&page->paint, page->layout.text, &drawing, picker->calendar->cells, picker->calendar->count);
	else
		error = paint_add_select_picker(&page->paint, page->layout.text, &drawing);
	if (error != 0)
		return error;
	paint_pin_items(&page->paint, first, picker->pin);

	/* Succeeded: the picker is in the list. */
	return 0;
}

/*
 * Frees what a picker keeps, without telling the page of anything (the page
 * is going away).
 */
void
page_picker_release(
	struct page *page)
{
	page->picker.owner = NULL;
	page_picker_clear(page);
	page_suggest_release(page);
}

/*
 * Brings the open picker up to date before it is read: closes it when its
 * select can no longer have one, makes the rows again when the document has
 * changed, and moves a highlight that is gone.  Returns whether it is open.
 */
static int
picker_sync(
	struct page *page)
{
	struct dom_element *select;
	struct dom_document *document;
	int error;

	select = page->picker.owner;
	if (select == NULL)
		return 0;

	/* A list of suggestions follows its field. */
	if (page->picker.kind == PAGE_PICKER_SUGGEST)
		return page_suggest_sync(page);

	/* A calendar closes when its input can no longer have it. */
	if (page->picker.kind == PAGE_PICKER_CALENDAR) {
		error = page_calendar_ready(page);
		if (!error) {
			(void)page_picker_close(page, 0);
			return 0;
		}
		return 1;
	}

	/* A select out of the document, made a list box, or disabled has none. */
	if (!dom_is_connected(&select->node) || dom_select_list_rows(select) != 0 || bind_element_disabled(select)) {
		(void)page_picker_close(page, 0);
		return 0;
	}

	/* A changed document may have changed the rows. */
	document = select->node.document;
	if (!page->picker.rows_made ||
	    page->picker.rows_document != document ||
	    page->picker.rows_generation != document->generation) {
		error = picker_rows_build(page);
		if (error != 0 || page->picker.row_count == 0U) {
			(void)page_picker_close(page, 0);
			return 0;
		}
	}
	picker_fix(page);
	return 1;
}

/* Closes a picker whose element cannot be shown with it now: a list of suggestions is forgotten too. */
static void
picker_drop(
	struct page *page)
{
	if (page->picker.kind == PAGE_PICKER_SUGGEST) {
		page_suggest_dismiss(page);
		return;
	}
	page_picker_clear(page);
}

/*
 * A press or a finger outside an open list of suggestions: on its field the
 * page has it and the list stays; elsewhere the list closes and the page has
 * it too.  Returns 0.
 */
static int
picker_suggest_outside(
	struct page *page,
	const struct page_pointer *pointer)
{
	const struct layout_rect *anchor;
	layout_unit at_x;
	layout_unit at_y;
	int on_field;

	anchor = &page->picker.anchor;
	at_x = (layout_unit)pointer->x * LAYOUT_UNIT;
	at_y = (layout_unit)pointer->y * LAYOUT_UNIT;
	on_field = page->picker.placed && at_x >= anchor->x && at_x < anchor->x + anchor->width &&
	    at_y >= anchor->y && at_y < anchor->y + anchor->height;
	if (!on_field) {
		page_suggest_dismiss(page);
		return 0;
	}

	/* The indicator closes the open list; the click that follows does not open it again. */
	if (at_x >= anchor->x + anchor->width - layout_from_px((float)PICKER_INDICATOR * page->picker.zoom) &&
	    dom_input_suggests(page->picker.owner)) {
		page_suggest_dismiss(page);
		page->suggest_toggled = 1;
	}
	return 0;
}

/* Makes the table of the select's shown rows (options and optgroup labels), as many as a picker keeps. */
static int
picker_rows_build(
	struct page *page)
{
	struct page_picker *picker;
	struct dom_element *select;
	struct dom_node *node;
	const struct dom_node *hidden;
	int nested;
	int group;
	int shown;
	int truncated;
	int error;

	picker = &page->picker;
	select = picker->owner;
	picker->row_count = 0;
	picker->rows_made = 0;
	picker->widest_known = 0;

	/* Each row in order; a hidden optgroup's options are left out with it. */
	hidden = NULL;
	truncated = 0;
	for (node = dom_select_row_next(&select->node, NULL, &nested); node != NULL;
	    node = dom_select_row_next(&select->node, node, &nested)) {
		if (nested && node->parent == hidden)
			continue;
		group = dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTGROUP);
		shown = page_option_shown(page, node);
		if (!shown) {
			if (group)
				hidden = node;
			continue;
		}
		if (picker->row_count >= PAGE_PICKER_ROWS_MAX) {
			truncated = 1;
			break;
		}
		error = picker_rows_add(page, (struct dom_element *)node, group, nested);
		if (error != 0)
			return error;
	}
	if (truncated && page->window != NULL)
		bind_console(page->window, BIND_CONSOLE_WARN, "A select has more options than its menu shows; the rest are left out.");

	/* The document the table was made from. */
	picker->rows_document = select->node.document;
	picker->rows_generation = select->node.document->generation;
	picker->rows_made = 1;
	return 0;
}

/* Puts one row at the end of the table. */
static int
picker_rows_add(
	struct page *page,
	struct dom_element *element,
	int group,
	int nested)
{
	struct page_picker *picker;
	struct page_picker_row *rows;
	struct page_picker_row *row;
	size_t room;

	/* Room for one more. */
	picker = &page->picker;
	if (picker->row_count == picker->row_room) {
		room = picker->row_room == 0U ? 16U : picker->row_room * 2U;
		rows = realloc(picker->rows, room * sizeof(*rows));
		if (rows == NULL)
			return ENOMEM;
		picker->rows = rows;
		picker->row_room = room;
	}

	/* The row. */
	row = &picker->rows[picker->row_count++];
	row->element = element;
	row->group = group;
	row->nested = nested;
	row->disabled = !group && dom_element_disabled(element);
	row->choosable = !group && !row->disabled;
	return 0;
}

/* Finds a row's number by its element; -1 when the table has none. */
static long
picker_index(
	const struct page *page,
	const struct dom_element *element)
{
	size_t index;

	for (index = 0; index < page->picker.row_count; index++) {
		if (page->picker.rows[index].element == element)
			return (long)index;
	}
	return -1;
}

/* Finds the option under a point (the page's document, in pixels) in the open picker; NULL where there is none that can be chosen. */
static struct dom_element *
picker_row_at(
	const struct page *page,
	int x,
	int y)
{
	const struct page_picker *picker;
	layout_unit at_x;
	layout_unit at_y;
	long index;
	long end;

	picker = &page->picker;
	if (picker->owner == NULL || !picker->placed || picker->row <= 0)
		return NULL;
	at_x = (layout_unit)x * LAYOUT_UNIT;
	at_y = (layout_unit)y * LAYOUT_UNIT;
	if (at_x < picker->x + picker->border || at_x >= picker->x + picker->width - picker->border - picker->thumb)
		return NULL;
	if (at_y < picker->y + picker->border || at_y >= picker->y + picker->height - picker->border)
		return NULL;
	index = picker->first + (long)((at_y - picker->y - picker->border + picker->offset) / picker->row);
	end = picker->first + picker->shown;
	if (picker->offset > 0)
		end++;
	if (index >= end || index >= (long)picker->row_count || !picker->rows[index].choosable)
		return NULL;
	return picker->rows[index].element;
}

/* Finds the first option a person can choose from a row on, going by step (1 or -1); NULL when there is none. */
static struct dom_element *
picker_choosable_from(
	const struct page *page,
	long from,
	long step)
{
	long index;

	for (index = from; index >= 0 && index < (long)page->picker.row_count; index += step) {
		if (page->picker.rows[index].choosable)
			return page->picker.rows[index].element;
	}
	return NULL;
}

/*
 * Finds where the highlight goes by a number of rows (negative: up): that many
 * rows away within the list, then the first option a person can choose on the
 * same way, else back the other way.  A step of one stops at the ends.
 */
static struct dom_element *
picker_move(
	const struct page *page,
	long rows)
{
	struct dom_element *target;
	long at;
	long to;
	long way;

	way = rows < 0 ? -1 : 1;
	at = page->picker.highlight == NULL ? -1 : picker_index(page, page->picker.highlight);
	if (at < 0)
		return picker_choosable_from(page, way > 0 ? 0 : (long)page->picker.row_count - 1, way);

	/* One row is the next option that can be chosen. */
	if (rows == 1 || rows == -1)
		return picker_choosable_from(page, at + way, way);

	/* Farther: the row that far, held within the list. */
	to = at + rows;
	if (to < 0)
		to = 0;
	if (to >= (long)page->picker.row_count)
		to = (long)page->picker.row_count - 1;
	target = picker_choosable_from(page, to, way);
	if (target == NULL)
		target = picker_choosable_from(page, to, -way);
	return target;
}

/* Gives back a highlight and a choice that are still options a person can choose: the chosen one, else the first. */
static void
picker_fix(
	struct page *page)
{
	struct page_picker *picker;
	struct dom_element *chosen;
	long index;

	picker = &page->picker;
	chosen = dom_select_chosen(picker->owner);
	index = chosen == NULL ? -1 : picker_index(page, chosen);
	if (index < 0 || !picker->rows[index].choosable)
		chosen = picker_choosable_from(page, 0, 1);
	index = picker->highlight == NULL ? -1 : picker_index(page, picker->highlight);
	if (index < 0 || !picker->rows[index].choosable)
		picker->highlight = chosen;
	index = picker->pending == NULL ? -1 : picker_index(page, picker->pending);
	if (index < 0 || !picker->rows[index].choosable)
		picker->pending = chosen;
}

/* Moves the keys' highlight and choice to an option, and shows it. */
static void
picker_highlight(
	struct page *page,
	struct dom_element *option)
{
	page->picker.highlight = option;
	page->picker.pending = option;
	picker_reveal(page);
	page->focus_generation++;
}

/*
 * Finds the option the typed character takes the highlight to, over the rows:
 * from the highlighted one (or after it, when the character is typed again),
 * round to the ones before.
 */
static struct dom_element *
picker_typed(
	struct page *page,
	const char *text)
{
	const struct page_picker_row *row;
	size_t length;
	size_t index;
	long at;
	long start;
	long count;
	long number;
	int repeated;
	int typed;
	int begins;

	typed = page_select_typed(page, text, &length, &repeated);
	if (!typed)
		return NULL;

	/* Where the search starts among the rows. */
	count = (long)page->picker.row_count;
	at = page->picker.highlight == NULL ? -1 : picker_index(page, page->picker.highlight);
	start = at < 0 ? 0 : at;
	if (repeated && at >= 0)
		start = at + 1;

	/* Each row once, from there round. */
	for (number = 0; number < count; number++) {
		index = (size_t)((start + number) % count);
		row = &page->picker.rows[index];
		if (!row->choosable)
			continue;
		begins = page_select_label_begins(row->element, page->select_typed, length);
		if (begins)
			return row->element;
	}
	return NULL;
}

/* Scrolls the list by the least that shows the highlighted row. */
static void
picker_reveal(
	struct page *page)
{
	struct page_picker *picker;
	long index;

	picker = &page->picker;
	if (!picker->placed || picker->highlight == NULL)
		return;
	index = picker_index(page, picker->highlight);
	if (index < 0)
		return;
	page_picker_reveal_row(picker, index);
}

/*
 * Chooses an option of the open picker (NULL or one that cannot be chosen
 * changes nothing): closes, gives the select the value with input and change,
 * and then, unless quiet, clicks the select.
 */
static int
picker_accept(
	struct page *page,
	struct dom_element *option,
	int how)
{
	struct dom_element *select;
	struct bind_mouse mouse;
	struct page_pointer release;
	struct layout_tree *tree;
	struct layout_rect anchor;
	layout_unit left;
	layout_unit top;
	int found;
	int x;
	int y;
	int canceled;
	int error;
	int choose;

	select = page->picker.owner;

	/* Where the select is now, for the click: the picker may not have been placed yet. */
	memset(&anchor, 0, sizeof(anchor));
	found = page_frame_tree(page, select->node.document, &tree, &left, &top);
	if (found && layout_node_bounds(tree, &select->node, &anchor)) {
		anchor.x += left;
		anchor.y += top;
	}
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&select);
	if (error != 0)
		return error;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&option);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&select);
		return error;
	}
	error = page_picker_close(page, 0);

	/* The value changes only to an option that can still be chosen, and only when it differs. */
	choose = error == 0 && option != NULL && dom_option_select(&option->node) == &select->node &&
	    page_option_choosable(page, &option->node) && dom_select_chosen(select) != option;
	if (choose) {
		dom_select_remember(select);
		(void)dom_select_choose(select, option, NULL, DOM_SELECT_ONLY);
		if (dom_select_changed_since(select))
			error = page_select_changed(page, select);
	}

	/*
	 * A choice made with a button or a tap releases it over the select (at
	 * its center, so that the select is what is hit).
	 */
	if (error == 0 && how == PICKER_ACCEPT_MOUSE && dom_is_connected(&select->node)) {
		memset(&release, 0, sizeof(release));
		release.x = (int)((anchor.x + anchor.width / 2) / LAYOUT_UNIT);
		release.y = (int)((anchor.y + anchor.height / 2) / LAYOUT_UNIT);
		release.client_x = release.x - (int)page->scroll_x;
		release.client_y = release.y - (int)page->scroll_y;
		release.button = BROWSER_BUTTON_PRIMARY;
		release.clicks = 1;
		error = page_pointer_mouse(page, PAGE_POINTER_RELEASE, &release, &canceled);
	}

	/* The click on the select, at its top left corner, whether or not the value changed. */
	if (error == 0 && how != PICKER_ACCEPT_QUIET && dom_is_connected(&select->node)) {
		x = (int)(anchor.x / LAYOUT_UNIT);
		y = (int)(anchor.y / LAYOUT_UNIT);
		memset(&mouse, 0, sizeof(mouse));
		mouse.page_x = (double)x;
		mouse.page_y = (double)y;
		mouse.client_x = (double)x - page->scroll_x;
		mouse.client_y = (double)y - page->scroll_y;
		page_input_frame_point(page, &select->node, x, y, &mouse);
		mouse.button = -1;
		error = bind_fire_pointer_event(page_input_window(page, &select->node), &select->node, "click",
		    BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, NULL, NULL, &canceled);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&option);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&select);
	return error;
}

/* Measures the widest row's label, with the room before it. */
static int
picker_measure(
	struct page *page,
	struct layout_tree *tree,
	const struct css_style *style)
{
	struct page_picker *picker;
	const struct page_picker_row *row;
	struct wb_units label;
	struct layout_shown shown;
	layout_unit width;
	layout_unit indent;
	size_t index;
	int error;

	picker = &page->picker;
	picker->widest = 0;
	wb_units_init(&label);
	layout_shown_init(&shown);
	error = 0;
	for (index = 0; index < picker->row_count && error == 0; index++) {
		row = &picker->rows[index];
		error = picker_label(row, &label);
		if (error == 0)
			error = layout_shown_transform(style->text_transform, label.data, label.length, &shown);
		if (error == 0)
			error = layout_units_width(tree->text, row->group ? &picker->bold : &picker->plain, shown.text.data, shown.text.length, &width);
		if (error != 0)
			break;
		indent = layout_from_px((float)(row->nested ? PICKER_NESTED : LAYOUT_LIST_START) * picker->zoom);
		width += indent;
		if (width > picker->widest)
			picker->widest = width;
	}
	layout_shown_release(&shown);
	wb_units_release(&label);
	if (error != 0)
		return error;

	/* Succeeded: the width holds until the rows or the size change. */
	picker->widest_known = 1;
	picker->widest_size = style->font_size * picker->zoom;
	return 0;
}

/* Copies the rows that show, with the text each draws, for the painting. */
static int
picker_view_rows(
	struct page *page,
	const struct css_style *style)
{
	struct page_picker *picker;
	const struct page_picker_row *row;
	struct paint_picker_row *view;
	struct wb_units label;
	long number;
	long count;
	int error;

	/* A list between rows shows a part of one more. */
	picker = &page->picker;
	count = picker->shown;
	if (picker->offset > 0)
		count++;
	picker->view_count = 0;
	wb_units_init(&label);
	error = 0;
	for (number = 0; number < count && picker->first + number < picker->total && number < PAGE_PICKER_VIEW_MAX; number++) {
		row = &picker->rows[picker->first + number];
		error = picker_label(row, &label);
		if (error == 0)
			error = layout_shown_transform(style->text_transform, label.data, label.length, &picker->view_text[number]);
		if (error != 0)
			break;
		view = &picker->view[number];
		memset(view, 0, sizeof(*view));
		view->text = picker->view_text[number].text.data;
		view->length = picker->view_text[number].text.length;
		view->indent = layout_from_px((float)(row->nested ? PICKER_NESTED : LAYOUT_LIST_START) * picker->zoom);
		view->bold = row->group;
		view->disabled = row->disabled;
		view->active = row->element == picker->highlight;
		picker->view_count = number + 1;
	}
	wb_units_release(&label);
	return error;
}

/* Reads the label of a row: an option's, or an optgroup's. */
static int
picker_label(
	const struct page_picker_row *row,
	struct wb_units *label)
{
	if (row->group)
		return dom_optgroup_label(row->element, label);
	return dom_option_text(row->element, label);
}

/*
 * Tells the styles that the element of the picker shows it or not any more (:open).  A list of suggestions is no picker of its
 * field's to them.
 */
static void
picker_tell(
	struct page *page,
	int open)
{
	struct dom_element *element;

	/* Nothing is open, a list of suggestions is, or it was told before. */
	element = page->picker.owner;
	if (element == NULL || page->picker.kind == PAGE_PICKER_SUGGEST || element->picker_open == open)
		return;

	/* Only styles read it, so no box is made again for it. */
	element->picker_open = open;
	element->picker_told = 1;
	dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);
	element->picker_told = 0;
}

/* Closes the picker's state and frees what it keeps, without telling the page anything. */
void
page_picker_clear(
	struct page *page)
{
	struct page_picker *picker;
	size_t index;

	picker_tell(page, 0);
	page->picker_gesture = 0U;
	picker = &page->picker;
	free(picker->rows);
	for (index = 0; index < PAGE_PICKER_VIEW_MAX; index++)
		layout_shown_release(&picker->view_text[index]);
	page_calendar_free(picker->calendar);
	page_suggest_free(picker->suggest);
	memset(picker, 0, sizeof(*picker));
}

/*
 * Closes a calendar: change follows when the input's value is another than
 * the one it opened with, unless the input left the document.
 */
static int
picker_close_calendar(
	struct page *page)
{
	struct dom_element *element;
	int connected;
	int error;

	element = page->picker.owner;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0) {
		page_picker_clear(page);
		return error;
	}
	page_picker_clear(page);
	page->focus_generation++;
	connected = dom_is_connected(&element->node);
	if (connected)
		error = page_edit_commit(page, element);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	return error;
}

/*
 * Puts the picker of a width and height below its element (above it with
 * upward), within the view, pinned with a fixed element, and remembers where
 * the element was.
 */
static void
picker_position(
	struct page *page,
	struct layout_tree *tree,
	const struct layout_box *box,
	const struct layout_rect *rect,
	layout_unit width,
	layout_unit height,
	int upward)
{
	struct page_picker *picker;
	layout_unit view_x;
	layout_unit view_y;
	layout_unit view_width;
	layout_unit view_height;
	layout_unit x;
	layout_unit y;

	picker = &page->picker;
	view_x = layout_place_from_px((float)page->scroll_x);
	view_y = layout_place_from_px((float)page->scroll_y);
	view_width = (layout_unit)page->viewport_width * LAYOUT_UNIT;
	view_height = (layout_unit)page->viewport_height * LAYOUT_UNIT;

	/* Its top, kept within the view, and its left. */
	y = upward ? rect->y - height : rect->y + rect->height;
	if (y > view_y + view_height - height)
		y = view_y + view_height - height;
	if (y < view_y)
		y = view_y;
	x = rect->x;
	if (x + width > view_x + view_width)
		x = view_x + view_width - width;
	if (x < view_x)
		x = view_x;

	/* A fixed header's element keeps its picker with it as the page scrolls. */
	picker->pin = 0;
	if (tree == &page->layout)
		picker->pin = layout_pin_tree_of(tree, box);

	/* The place. */
	picker->anchor = *rect;
	picker->viewport_width = page->viewport_width;
	picker->viewport_height = page->viewport_height;
	picker->x = x;
	picker->y = y;
	picker->width = width;
	picker->height = height;
	picker->rtl = box->style->direction == CSS_DIRECTION_RTL;
}

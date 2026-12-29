/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fields of a date or time input as a person uses them: the keys type,
 * step and empty the current field and move between the fields, Tab goes from
 * field to field before it leaves the input, and a press chooses the field it
 * falls on.  The fields themselves are kept with the control (dom/datetime.c).
 *
 * The value follows the fields after every change of them: once they name a
 * date it is the input's value, and until then the value is empty.  The page
 * hears input and then change each time the value becomes another one.
 *
 * The calendar (calendar.c) writes the value with page_datetime_set, which
 * fires input alone; the keys that open it and Tab to its indicator, which is
 * a stop after the last field, are here too.
 */

#include "page/page.h"

#include <errno.h>
#include <string.h>

static struct dom_datetime *datetime_of_input(struct dom_element *element);
static int datetime_done(struct page *page, struct dom_element *element, const struct dom_datetime *datetime, const struct dom_datetime_field *before);
static int datetime_commit(struct page *page, struct dom_element *element);
static int datetime_tell(struct page *page, struct dom_element *element);
static int datetime_point(struct page *page, struct dom_element *element, const struct page_pointer *pointer, struct layout_datetime *edit,
    layout_unit *x, int *found);
static int datetime_has_indicator(struct page *page, struct dom_element *element);

/* What a key does to the fields. */
#define DATETIME_KEY_MOVE 1
#define DATETIME_KEY_STEP 2
#define DATETIME_KEY_CLEAR 3
#define DATETIME_KEY_DIGIT 4
#define DATETIME_KEY_LETTER 5
#define DATETIME_KEY_TAKE 6
#define DATETIME_KEY_ENTER 7

/*
 * Carries out a key for a date or time input with the focus.  *handled says
 * the input took it: the page then neither scrolls nor moves a caret with it.
 * Enter is left to the implicit submission, after the number being typed is
 * ended; Tab is page_datetime_tab's.
 */
int
page_datetime_key(
	struct page *page,
	const char *key,
	const char *text,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *element;
	struct dom_datetime *datetime;
	struct dom_datetime_field before[DOM_DATETIME_FIELD_MAX];
	const struct vm_string *read_only;
	uint32_t code_point;
	size_t length;
	size_t used;
	int disabled;
	int opening;
	int action;
	int argument;

	/* Only a date or time input that is not disabled takes its keys. */
	*handled = 0;
	element = page_focused_element(page);
	datetime = datetime_of_input(element);
	if (datetime == NULL || key == NULL)
		return 0;
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* Keys with Control or Meta are commands. */
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_META)) != 0U)
		return 0;

	/* The keys that open the calendar (Enter too on the indicator) are taken, so they do not scroll the page; of those with Alt only Alt+Down is one. */
	opening = 0;
	if (strcmp(key, "F4") == 0 || strcmp(key, " ") == 0 || (datetime->current == datetime->count && strcmp(key, "Enter") == 0))
		opening = 1;
	if ((modifiers & BIND_MOD_ALT) != 0U) {
		if (strcmp(key, "ArrowDown") != 0)
			return 0;
		opening = 1;
	}

	/* The character typed, when the key types one. */
	code_point = 0;
	if (text != NULL && text[0] != '\0') {
		length = strlen(text);
		used = wb_utf8_decode((const unsigned char *)text, length, &code_point);
		if (used != length || code_point < 0x20U || code_point == 0x7fU)
			code_point = 0;
	}

	/* What the key does. */
	action = 0;
	argument = 0;
	if (opening) {
		action = DATETIME_KEY_TAKE;
	} else if (strcmp(key, "Enter") == 0) {
		action = DATETIME_KEY_ENTER;
	} else if (strcmp(key, "ArrowLeft") == 0) {
		action = DATETIME_KEY_MOVE;
		argument = -1;
	} else if (strcmp(key, "ArrowRight") == 0) {
		action = DATETIME_KEY_MOVE;
		argument = 1;
	} else if (strcmp(key, "ArrowUp") == 0) {
		action = DATETIME_KEY_STEP;
		argument = 1;
	} else if (strcmp(key, "ArrowDown") == 0) {
		action = DATETIME_KEY_STEP;
	} else if (strcmp(key, "Backspace") == 0 || strcmp(key, "Delete") == 0) {
		action = DATETIME_KEY_CLEAR;
	} else if (strcmp(key, "Home") == 0 || strcmp(key, "End") == 0 || strcmp(key, "PageUp") == 0 || strcmp(key, "PageDown") == 0) {
		action = DATETIME_KEY_TAKE;
	} else if (code_point >= '0' && code_point <= '9') {
		action = DATETIME_KEY_DIGIT;
		argument = (int)(code_point - '0');
	} else if (code_point >= 0xff10U && code_point <= 0xff19U) {
		action = DATETIME_KEY_DIGIT;
		argument = (int)(code_point - 0xff10U);
	} else if ((code_point >= 'a' && code_point <= 'z') || (code_point >= 'A' && code_point <= 'Z')) {
		action = DATETIME_KEY_LETTER;
		argument = (int)code_point;
	} else if (code_point != 0) {
		action = DATETIME_KEY_TAKE;
	}
	if (action == 0)
		return 0;

	/* A read-only input only moves between its fields. */
	read_only = dom_attribute_ascii(element, "readonly");
	if (read_only != NULL && action != DATETIME_KEY_MOVE)
		return 0;

	/* The calendar opens, and the fields stay as they are. */
	if (opening) {
		*handled = 1;
		return page_calendar_open(page, element);
	}

	/* The keys go to the first field when none is current; an arrow from the indicator goes to an end of the fields. */
	memcpy(before, datetime->fields, sizeof(before));
	if (datetime->current < 0 || (datetime->current >= datetime->count && action != DATETIME_KEY_MOVE)) {
		datetime->current = -1;
		(void)dom_datetime_move(datetime, 1);
	}

	/* Carries it out. */
	switch (action) {
	case DATETIME_KEY_MOVE:
		(void)dom_datetime_move(datetime, argument);
		break;
	case DATETIME_KEY_STEP:
		dom_datetime_step(datetime, argument);
		break;
	case DATETIME_KEY_CLEAR:
		dom_datetime_clear(datetime);
		break;
	case DATETIME_KEY_DIGIT:
		dom_datetime_digit(datetime, argument);
		break;
	case DATETIME_KEY_LETTER:
		dom_datetime_letter(datetime, argument);
		break;
	case DATETIME_KEY_ENTER:
		dom_datetime_finish(datetime);
		break;
	default:
		break;
	}

	/* Enter goes on to the implicit submission. */
	if (action != DATETIME_KEY_ENTER)
		*handled = 1;

	/* Succeeded: the fields and the value follow the key. */
	return datetime_done(page, element, datetime, before);
}

/*
 * Moves Tab (backward for Shift+Tab) among the fields of the date input with
 * the focus.  *moved says the focus stayed in the input; at its last field it
 * is left to the page's order.
 */
int
page_datetime_tab(
	struct page *page,
	int backward,
	int *moved)
{
	struct dom_element *element;
	struct dom_datetime *datetime;
	struct dom_datetime_field before[DOM_DATETIME_FIELD_MAX];

	/* Only a date input with a current field or the indicator. */
	*moved = 0;
	element = page_focused_element(page);
	datetime = datetime_of_input(element);
	if (datetime == NULL || datetime->current < 0 || datetime->current > datetime->count)
		return 0;

	/* Back from the indicator to the last field; forward from it, out. */
	memcpy(before, datetime->fields, sizeof(before));
	if (datetime->current == datetime->count) {
		if (!backward)
			return 0;
		datetime->current = -1;
		*moved = dom_datetime_move(datetime, -1);
		return datetime_done(page, element, datetime, before);
	}

	/* The next field, if there is one (after the last, the indicator); the number typed is ended either way. */
	*moved = dom_datetime_move(datetime, backward ? -1 : 1);
	if (!*moved && !backward && datetime_has_indicator(page, element)) {
		datetime->current = datetime->count;
		*moved = 1;
	}

	/* Succeeded: the value follows. */
	return datetime_done(page, element, datetime, before);
}

/* Makes the first field of a date input that got the focus current; for a backward Tab, the indicator, or the last field without one. */
void
page_datetime_enter(
	struct page *page,
	struct dom_element *element,
	int backward)
{
	struct dom_datetime *datetime;

	datetime = datetime_of_input(element);
	if (datetime == NULL)
		return;
	datetime->current = -1;
	datetime->typed = 0;
	datetime->letter_count = 0;
	(void)dom_datetime_move(datetime, backward ? -1 : 1);
	if (backward && datetime_has_indicator(page, element))
		datetime->current = datetime->count;
	page->focus_generation++;
}

/* Ends the typing into a date input the focus leaves; no field of it is current then. */
int
page_datetime_leave(
	struct page *page,
	struct dom_element *element)
{
	struct dom_datetime *datetime;
	struct dom_datetime_field before[DOM_DATETIME_FIELD_MAX];

	/* An input whose fields were never made has nothing typed. */
	if (element == NULL || element->control == NULL || element->control->datetime == NULL)
		return 0;
	datetime = datetime_of_input(element);
	if (datetime == NULL)
		return 0;

	memcpy(before, datetime->fields, sizeof(before));
	dom_datetime_finish(datetime);
	datetime->current = -1;

	/* Succeeded: the value follows. */
	return datetime_done(page, element, datetime, before);
}

/* Ends the number being typed into a date input, which keeps its current field (the view lost its program's focus). */
int
page_datetime_finish(
	struct page *page,
	struct dom_element *element)
{
	struct dom_datetime *datetime;
	struct dom_datetime_field before[DOM_DATETIME_FIELD_MAX];

	/* An input whose fields were never made has nothing typed. */
	if (element == NULL || element->control == NULL || element->control->datetime == NULL)
		return 0;
	datetime = datetime_of_input(element);
	if (datetime == NULL)
		return 0;

	memcpy(before, datetime->fields, sizeof(before));
	dom_datetime_finish(datetime);

	/* Succeeded: the value follows. */
	return datetime_done(page, element, datetime, before);
}

/*
 * Takes a press on a date or time input, which the focus already is on: the
 * field under it becomes current; a press on a separator or beside the fields
 * keeps the current one.  *taken says the element is such an input.
 */
int
page_datetime_press(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer,
	int *taken)
{
	struct dom_datetime *datetime;
	struct dom_datetime_field before[DOM_DATETIME_FIELD_MAX];
	struct layout_datetime edit;
	const struct layout_datetime_part *part;
	layout_unit x;
	int disabled;
	int found;
	int field;
	int index;
	int error;

	/* Only a date or time input takes it. */
	*taken = 0;
	datetime = datetime_of_input(element);
	if (datetime == NULL)
		return 0;
	*taken = 1;
	disabled = dom_element_disabled(element);
	if (disabled)
		return 0;

	/* The point from the content box's corner, as the page is laid out now. */
	error = datetime_point(page, element, pointer, &edit, &x, &found);
	if (error != 0 || !found)
		return error;

	/* The field the point is over, among those the box shows. */
	field = -1;
	for (index = 0; index < edit.count; index++) {
		part = &edit.parts[index];
		if (part->field >= 0 && x >= part->x && x < part->x + part->width && x < edit.clip_width)
			field = part->field;
	}

	/* Makes it current, ending what was typed into another. */
	memcpy(before, datetime->fields, sizeof(before));
	if (field >= 0 && field != datetime->current) {
		dom_datetime_finish(datetime);
		datetime->current = field;
	} else if (datetime->current < 0) {
		(void)dom_datetime_move(datetime, 1);
	}

	/* Succeeded: the value follows. */
	return datetime_done(page, element, datetime, before);
}

/*
 * Gives the input a value the calendar chose, and fires input when it is
 * another one (change waits for page_edit_commit).  An empty value empties
 * the fields too.  Returns 0 or an error number.
 */
int
page_datetime_set(
	struct page *page,
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	struct wb_units current;
	int canceled;
	int same;
	int error;

	/* The element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	wb_units_init(&current);
	error = dom_control_value(element, &current);
	same = 0;
	if (error == 0 && current.length == length)
		same = length == 0U || memcmp(current.data, units, length * sizeof(uint16_t)) == 0;
	wb_units_release(&current);
	if (error == 0 && !same)
		error = dom_control_set_value(element, units, length);

	/* The fields take the value's numbers, or lose a part typed for none. */
	if (error == 0 && (!same || length == 0U)) {
		dom_datetime_read(element);
		page->focus_generation++;
		dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);
	}
	if (error == 0 && !same) {
		/* No undo of an earlier edit reaches past a value chosen. */
		element->control->text_serial++;
		error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input",
		    BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	return error;
}

/*
 * Tells whether a point is on the indicator of a date input that can open its
 * calendar (on the whole box when the indicator is positioned out of the flow).
 */
int
page_datetime_indicator(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer,
	int *on)
{
	struct layout_datetime edit;
	layout_unit x;
	int found;
	int error;

	*on = 0;
	if (datetime_of_input(element) == NULL || dom_element_disabled(element) || dom_attribute_ascii(element, "readonly") != NULL)
		return 0;
	error = datetime_point(page, element, pointer, &edit, &x, &found);
	if (error != 0 || !found || edit.icon_size <= 0)
		return error;

	/* The indicator's square and the room around it. */
	if (edit.icon_whole)
		*on = 1;
	else
		*on = x >= edit.icon_x - edit.icon_pad && x < edit.icon_x + edit.icon_size + edit.icon_pad;

	return 0;
}

/*
 * Lays out what a date input's box holds, as the page is laid out now, and
 * gives a point's distance from the content box's left; *found says the input
 * has a box with its fields.
 */
static int
datetime_point(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer,
	struct layout_datetime *edit,
	layout_unit *at,
	int *found)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;
	int placed;
	int error;

	*found = 0;
	(void)page_layout_current(page);
	x = (layout_unit)pointer->x * LAYOUT_UNIT;
	y = (layout_unit)pointer->y * LAYOUT_UNIT;
	placed = page_frame_tree_at(page, element->node.document, x, y, &tree, &left, &top);
	if (!placed)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL || box->style == NULL)
		return 0;
	placed = page_box_content_origin(tree, box, &element->node, &content_x, &content_y);
	if (!placed)
		return 0;
	x -= left;
	y -= top;
	placed = layout_point_into(box, &x, &y);
	if (!placed)
		return 0;
	error = layout_control_datetime(tree, tree->text, box, edit);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the point is measured from the content box. */
	*at = x - content_x;
	*found = 1;
	return 0;
}

/* Tells whether a date input shows an indicator, which is then a Tab stop. */
static int
datetime_has_indicator(
	struct page *page,
	struct dom_element *element)
{
	struct layout_datetime edit;
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int found;
	int error;

	if (dom_element_disabled(element) || dom_attribute_ascii(element, "readonly") != NULL)
		return 0;
	(void)page_layout_current(page);
	found = page_frame_tree(page, element->node.document, &tree, &left, &top);
	box = found ? layout_box_of(tree, &element->node) : NULL;
	if (box == NULL || box->style == NULL)
		return 0;
	error = layout_control_datetime(tree, tree->text, box, &edit);

	/* Succeeded: says whether the indicator is there (one positioned out of the flow too). */
	return error == 0 && edit.icon_size > 0;
}

/* Gives the fields of an element that is a date or time input, or NULL. */
static struct dom_datetime *
datetime_of_input(
	struct dom_element *element)
{
	int type;

	if (element == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return NULL;
	type = dom_input_type(element);
	if (type < DOM_INPUT_DATE || type > DOM_INPUT_DATETIME_LOCAL)
		return NULL;

	return dom_datetime_of(element);
}

/* Paints the fields again after a change of them and, when a number changed, makes the value follow. */
static int
datetime_done(
	struct page *page,
	struct dom_element *element,
	const struct dom_datetime *datetime,
	const struct dom_datetime_field *before)
{
	int changed;
	int index;
	int error;

	page->focus_generation++;
	changed = 0;
	for (index = 0; index < datetime->count; index++) {
		if (datetime->fields[index].has != before[index].has || datetime->fields[index].value != before[index].value)
			changed = 1;
	}
	if (!changed)
		return 0;
	error = datetime_commit(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the value is that of the fields. */
	return 0;
}

/*
 * Gives the input the value its fields make now and tells the page of another
 * one; while the value stays the same (empty before and after) only the
 * styles that read its validity hear of the change.
 */
static int
datetime_commit(
	struct page *page,
	struct dom_element *element)
{
	struct wb_units next;
	struct wb_units current;
	int same;
	int error;

	/* The element is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* The value the fields make and the one the input has. */
	wb_units_init(&next);
	wb_units_init(&current);
	error = dom_datetime_value(element, &next);
	if (error == 0)
		error = dom_control_value(element, &current);
	same = 0;
	if (error == 0 && next.length == current.length) {
		same = 1;
		if (next.length != 0 && memcmp(next.data, current.data, next.length * sizeof(uint16_t)) != 0)
			same = 0;
	}
	if (error == 0 && !same)
		error = dom_control_set_value(element, next.data, next.length);
	wb_units_release(&next);
	wb_units_release(&current);

	/* The page hears of another value; a change of the fields alone can still change the validity. */
	if (error == 0) {
		if (same)
			dom_note_change(&element->node, DOM_CHANGE_VALIDITY, NULL, NULL);
		else
			error = datetime_tell(page, element);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the value. */
	return 0;
}

/* Fires input, and then change while the element is still a date input in its document. */
static int
datetime_tell(
	struct page *page,
	struct dom_element *element)
{
	int canceled;
	int connected;
	int type;
	int error;

	/* No undo of an earlier edit reaches past a value typed into fields. */
	element->control->text_serial++;
	error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (error != 0)
		return error;

	/* The listeners may have taken the element away or given it another type. */
	connected = dom_is_connected(&element->node);
	type = dom_input_type(element);
	if (!connected || type < DOM_INPUT_DATE || type > DOM_INPUT_DATETIME_LOCAL)
		return 0;
	error = page_edit_commit(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the new value. */
	return 0;
}

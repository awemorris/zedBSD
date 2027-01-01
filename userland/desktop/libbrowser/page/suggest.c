/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The suggestions of an input's datalist, shown by the picker (page/picker.c)
 * below the field or above it.
 *
 * page->suggest_for is the input whose suggestions are wanted: a text field
 * the person typed into, clicked or pressed an arrow in, a color input or a
 * date input they opened.  Its rows are copies of the options whose value or
 * label holds what the field holds (a date or a color input shows all of them),
 * of the values the input would take.  A color input with no such option shows
 * the engine's own colors.  They are made again when the value or
 * the document changes, so options a script adds after the typing show too;
 * with no row the picker is closed, and the input stays the one wanted until
 * the person leaves it or closes the list.
 *
 * The focus stays in the field.  While the list is open the arrows, Page Up
 * and Down, Escape and Enter on a highlighted row are its keys, and the page
 * hears every other one as it is.  A row chosen gives the field the value with
 * input and change.
 */

#include "page/page.h"

#include "base/unicode.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most options of a datalist that are looked at, and the longest value one is given (UTF-16 units). */
#define SUGGEST_OPTIONS_MAX	100000U
#define SUGGEST_VALUE_MAX	65536U

/* A row's room above and below its text, the gap before its label, the swatch of a colour and the room after it (CSS pixels). */
#define SUGGEST_ROW_ROOM	8
#define SUGGEST_LABEL_GAP	16
#define SUGGEST_SWATCH_WIDTH	16
#define SUGGEST_SWATCH_ROOM	6

/* The room after the widest row, the scroll thumb's width and the frame's thickness (CSS pixels), as a select's picker has them. */
#define SUGGEST_END_ROOM	8
#define SUGGEST_THUMB		4
#define SUGGEST_BORDER		1

/* The validity flags a candidate value may not have. */
#define SUGGEST_UNFIT	(DOM_VALIDITY_TYPE_MISMATCH | DOM_VALIDITY_PATTERN_MISMATCH | DOM_VALIDITY_TOO_LONG | DOM_VALIDITY_RANGE_UNDERFLOW | \
    DOM_VALIDITY_RANGE_OVERFLOW | DOM_VALIDITY_STEP_MISMATCH | DOM_VALIDITY_BAD_INPUT)

/* The colors a color input offers when its page gives none: the grays, then ten hues, each light, full and dark. */
static const char *const suggest_palette[] = {
	"#000000", "#333333", "#666666", "#999999", "#cccccc", "#ffffff",
	"#ff9999", "#ff0000", "#990000",
	"#ffcc99", "#ff8000", "#994d00",
	"#ffff99", "#ffff00", "#999900",
	"#99ff99", "#00ff00", "#009900",
	"#99ffff", "#00ffff", "#009999",
	"#99ccff", "#0080ff", "#004d99",
	"#9999ff", "#0000ff", "#000099",
	"#cc99ff", "#8000ff", "#4d0099",
	"#ff99ff", "#ff00ff", "#990099",
	"#ff99cc", "#ff0080", "#99004d"
};

static int suggest_wanted(struct page *page, const struct dom_element *element);
static int suggest_dated(const struct dom_element *element);
static int suggest_filter_of(struct dom_element *element, struct wb_units *out);
static int suggest_build(struct dom_element *element, const struct wb_units *filter, struct page_suggest *suggest);
static int suggest_add_palette(struct dom_element *element, struct page_suggest *suggest);
static int suggest_add(struct page_suggest *suggest, const struct wb_units *value, const struct wb_units *label, int type);
static int suggest_fits(struct dom_element *element, int type, const struct wb_units *value, int *fits);
static int suggest_color_held(struct dom_element *element, struct wb_units *out);
static int suggest_colour(const struct wb_units *value, uint32_t *colour);
static int suggest_fold(const struct wb_units *text, struct wb_units *out);
static int suggest_contains(const struct wb_units *text, const struct wb_units *part, int *found);
static int suggest_same(const struct wb_units *first, const struct wb_units *second);
static long suggest_index(const struct page_suggest *suggest, const struct wb_units *value);
static struct dom_node *suggest_following(struct dom_node *node, const struct dom_node *root);
static void suggest_hide(struct page *page);
static void suggest_reveal(struct page *page);
static size_t suggest_shown_length(const struct wb_units *units);

/*
 * The person's edit of a text field: it wants its suggestions from now on.
 * Nothing for another element, or one without a datalist (a color input needs
 * none).
 */
void
page_suggest_edited(
	struct page *page,
	struct dom_element *element)
{
	int wanted;

	/* A field that has a list and the focus, or a color input. */
	wanted = suggest_wanted(page, element);
	if (!wanted)
		return;

	/* The rows of what it holds now. */
	page->suggest_for = element;
	page->suggest_built = 0;
	(void)page_suggest_sync(page);
}

/*
 * A click on an input: a text field with a datalist or a color input wants
 * its suggestions (a date input opens them with its indicator, as its
 * calendar).  Returns 0 or an error number.
 */
int
page_suggest_click(
	struct page *page,
	struct dom_element *element)
{
	int dated;

	/* The click that follows a press of the indicator that closed the list. */
	if (page->suggest_toggled) {
		page->suggest_toggled = 0;
		return 0;
	}

	/* A date input opens them with its calendar's indicator instead. */
	dated = suggest_dated(element);
	if (dated)
		return 0;
	page_suggest_edited(page, element);
	return 0;
}

/*
 * ArrowUp or ArrowDown at a focused input with a datalist and no open list:
 * the list opens, and *handled says the key is the list's (with no row to
 * show the key does what it does).  Returns 0 or an error number.
 */
int
page_suggest_arrow(
	struct page *page,
	struct dom_element *element,
	int *handled)
{
	struct dom_element *list;
	int dated;
	int open;

	/* A date input's arrows step its fields; an input without a datalist leaves them to the page. */
	*handled = 0;
	dated = suggest_dated(element);
	if (element == NULL || dated || page->picker.owner != NULL)
		return 0;
	list = dom_input_datalist(element);
	if (list == NULL)
		return 0;
	page_suggest_edited(page, element);
	open = page->picker.owner == element && page->picker.kind == PAGE_PICKER_SUGGEST;
	*handled = open;

	/* Succeeded: the list is open, or there is none to open. */
	return 0;
}

/*
 * A date or time input's calendar is to open: its suggestions come first when
 * it has any.  Returns whether they are open.
 */
int
page_suggest_date(
	struct page *page,
	struct dom_element *element)
{
	int dated;

	dated = suggest_dated(element);
	if (!dated)
		return 0;
	page_suggest_edited(page, element);
	return page->picker.owner == element && page->picker.kind == PAGE_PICKER_SUGGEST;
}

/*
 * Brings the list up to date before it is read or painted: forgets the input
 * that can no longer have it, hides it while an input method composes, and
 * makes the rows again when the value or the document has changed.  Returns
 * whether the list is open.
 */
int
page_suggest_sync(
	struct page *page)
{
	struct dom_element *element;
	struct dom_document *document;
	struct page_suggest *suggest;
	struct page_suggest *old;
	struct wb_units filter;
	long active;
	int wanted;
	int same;
	int open;
	int error;

	/* Nothing wants one. */
	element = page->suggest_for;
	if (element == NULL)
		return 0;

	/* Another picker took its place. */
	open = page->picker.owner != NULL;
	if (open && page->picker.kind != PAGE_PICKER_SUGGEST) {
		page->suggest_for = NULL;
		return 0;
	}

	/* The input that can no longer have a list is forgotten. */
	wanted = suggest_wanted(page, element);
	if (!wanted) {
		page_suggest_dismiss(page);
		return 0;
	}

	/* An input method's text is its own while it composes. */
	if (element->control != NULL && element->control->composing) {
		suggest_hide(page);
		page->suggest_built = 0;
		return 0;
	}

	/* What the rows are of now; nothing changed leaves them as they are. */
	wb_units_init(&filter);
	error = suggest_filter_of(element, &filter);
	if (error != 0) {
		wb_units_release(&filter);
		page_suggest_dismiss(page);
		return 0;
	}
	document = element->node.document;
	same = suggest_same(&filter, &page->suggest_filter);
	if (page->suggest_built && same && page->suggest_generation == document->generation) {
		wb_units_release(&filter);
		return page->picker.owner == element;
	}

	/* The new rows; the highlight stays on its value. */
	suggest = calloc(1, sizeof(*suggest));
	if (suggest == NULL) {
		wb_units_release(&filter);
		page_suggest_dismiss(page);
		return 0;
	}
	suggest->active = -1;
	error = suggest_build(element, &filter, suggest);
	if (error != 0) {
		page_suggest_free(suggest);
		wb_units_release(&filter);
		page_suggest_dismiss(page);
		return 0;
	}
	old = page->picker.suggest;
	if (old != NULL && old->active >= 0) {
		active = suggest_index(suggest, &old->rows[old->active].value);
		suggest->active = active;
	}
	wb_units_release(&page->suggest_filter);
	page->suggest_filter = filter;
	page->suggest_generation = document->generation;
	page->suggest_built = 1;

	/* With no row nothing is shown. */
	if (suggest->count == 0U) {
		page_suggest_free(suggest);
		suggest_hide(page);
		return 0;
	}

	/* The picker takes them. */
	page_suggest_free(page->picker.suggest);
	page->picker.suggest = suggest;
	page->picker.owner = element;
	page->picker.kind = PAGE_PICKER_SUGGEST;
	page->picker.widest_known = 0;
	page->focus_generation++;

	/* Succeeded: the list is open. */
	return 1;
}

/*
 * Forgets the input wanted when it is the element that loses the focus.  A
 * color input may be wanted without the focus (a label or a script opened its
 * list); whichever element loses it, that list goes.
 */
void
page_suggest_forget(
	struct page *page,
	const struct dom_element *element)
{
	int type;

	/* Nothing is wanted, or no element had the focus. */
	if (page->suggest_for == NULL || element == NULL)
		return;

	/* Another element's blur leaves a text field's list. */
	type = dom_input_type(page->suggest_for);
	if (page->suggest_for == element || type == DOM_INPUT_COLOR)
		page_suggest_dismiss(page);
}

/* Closes the list and forgets the input it was for. */
void
page_suggest_dismiss(
	struct page *page)
{
	if (page->picker.owner != NULL && page->picker.kind == PAGE_PICKER_SUGGEST)
		suggest_hide(page);
	page->suggest_for = NULL;
	page->suggest_built = 0;
}

/* Releases a list's rows (NULL: none). */
void
page_suggest_free(
	struct page_suggest *suggest)
{
	size_t index;

	if (suggest == NULL)
		return;
	for (index = 0; index < suggest->count; index++) {
		wb_units_release(&suggest->rows[index].value);
		wb_units_release(&suggest->rows[index].label);
	}
	free(suggest->rows);
	free(suggest);
}

/* Releases what the page keeps of the suggestions (the page is going away). */
void
page_suggest_release(
	struct page *page)
{
	wb_units_release(&page->suggest_filter);
	page->suggest_for = NULL;
}

/*
 * Takes a key while the list is open: the arrows and Page Up and Down move the
 * highlight, Escape closes, Enter chooses the highlighted row, and Tab chooses
 * it and then goes to the page as usual.  Every other key, and any with a
 * modifier, is the field's (*taken 0).  Returns 0 or an error number.
 */
int
page_suggest_key(
	struct page *page,
	const char *key,
	unsigned modifiers,
	int pressed,
	int *taken)
{
	struct page_suggest *suggest;
	long count;
	long active;
	long step;
	int moving;

	*taken = 0;
	suggest = page->picker.suggest;
	moving = strcmp(key, "ArrowDown") == 0 || strcmp(key, "ArrowUp") == 0 || strcmp(key, "PageDown") == 0 || strcmp(key, "PageUp") == 0;

	/* The release of a key the list took goes no further. */
	if (!pressed) {
		*taken = moving;
		return 0;
	}

	/* Shift+Tab leaves the field as Tab does; any other modifier is the field's key. */
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;
	if ((modifiers & BIND_MOD_SHIFT) != 0U && strcmp(key, "Tab") != 0)
		return 0;

	/* Enter and Tab choose a highlighted row. */
	if (strcmp(key, "Enter") == 0) {
		if (suggest->active < 0)
			return 0;
		*taken = 1;
		return page_suggest_accept(page, suggest->active);
	}
	if (strcmp(key, "Tab") == 0) {
		if (suggest->active < 0)
			return 0;
		return page_suggest_accept(page, suggest->active);
	}

	/* Escape only closes. */
	if (strcmp(key, "Escape") == 0) {
		*taken = 1;
		page_suggest_dismiss(page);
		return 0;
	}
	if (!moving)
		return 0;

	/* The highlight: round at the ends by one, held at them by a screenful. */
	*taken = 1;
	count = (long)suggest->count;
	active = suggest->active;
	step = page->picker.placed ? page->picker.shown : PAGE_SUGGEST_SHOWN_MAX;
	if (step < 1)
		step = 1;
	if (strcmp(key, "ArrowDown") == 0) {
		active = active < 0 ? 0 : (active + 1) % count;
	} else if (strcmp(key, "ArrowUp") == 0) {
		active = active < 0 ? count - 1 : (active + count - 1) % count;
	} else if (strcmp(key, "PageDown") == 0) {
		active = active < 0 ? step - 1 : active + step;
	} else {
		active = active < 0 ? count - step : active - step;
	}
	if (active >= count)
		active = count - 1;
	if (active < 0)
		active = 0;
	suggest->active = active;
	suggest_reveal(page);
	page->focus_generation++;

	/* Succeeded: the key was the list's. */
	return 0;
}

/* Finds the row under a point (the page's document, in pixels) of the open list; -1 when there is none. */
long
page_suggest_row_at(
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
		return -1;
	at_x = (layout_unit)x * LAYOUT_UNIT;
	at_y = (layout_unit)y * LAYOUT_UNIT;
	if (at_x < picker->x + picker->border || at_x >= picker->x + picker->width - picker->border - picker->thumb)
		return -1;
	if (at_y < picker->y + picker->border || at_y >= picker->y + picker->height - picker->border)
		return -1;
	index = picker->first + (long)((at_y - picker->y - picker->border + picker->offset) / picker->row);
	end = picker->first + picker->shown;
	if (picker->offset > 0)
		end++;
	if (index >= end || index >= (long)picker->suggest->count)
		return -1;
	return index;
}

/* Highlights the row under the pointer (-1: leaves it as it is). */
void
page_suggest_highlight(
	struct page *page,
	long row)
{
	struct page_suggest *suggest;

	suggest = page->picker.suggest;
	if (row < 0 || suggest == NULL || suggest->active == row)
		return;
	suggest->active = row;
	page->focus_generation++;
}

/*
 * Chooses a row of the open list: closes, gives the field the value (an email
 * list keeps the addresses before the one typed), and tells the page input and
 * change; a color input that has the color already hears nothing.  The row that
 * opens the calendar opens it.  Returns 0 or an error number.
 */
int
page_suggest_accept(
	struct page *page,
	long row)
{
	struct page_suggest *suggest;
	struct dom_element *element;
	struct wb_units chosen;
	struct wb_units current;
	struct wb_units before;
	struct vm_string *multiple;
	size_t keep;
	int type;
	int other;
	int same;
	int canceled;
	int connected;
	int error;

	/* Only a row of the open list. */
	suggest = page->picker.suggest;
	element = page->picker.owner;
	if (element == NULL || suggest == NULL || row < 0 || row >= (long)suggest->count)
		return 0;

	/* The row's value, copied: the list goes first. */
	other = suggest->rows[row].other;
	wb_units_init(&chosen);
	error = wb_units_append(&chosen, suggest->rows[row].value.data, suggest->rows[row].value.length);
	if (error != 0) {
		wb_units_release(&chosen);
		return error;
	}
	page_suggest_dismiss(page);

	/* The element stays while the page hears of the change. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0) {
		wb_units_release(&chosen);
		return error;
	}

	/* The calendar, for the row that opens it. */
	if (other) {
		error = page_calendar_show(page, element);
		vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
		wb_units_release(&chosen);
		return error;
	}

	/* An email list keeps what is before the address typed, and the space after the last comma. */
	type = dom_input_type(element);
	multiple = dom_attribute_ascii(element, "multiple");
	if (type == DOM_INPUT_EMAIL && multiple != NULL) {
		wb_units_init(&current);
		error = dom_control_value(element, &current);
		keep = current.length;
		while (error == 0 && keep > 0U && current.data[keep - 1U] != ',')
			keep--;
		while (error == 0 && keep > 0U && keep < current.length && (current.data[keep] == ' ' || current.data[keep] == '\t'))
			keep++;
		wb_units_init(&before);
		if (error == 0 && keep > 0U)
			error = wb_units_append(&before, current.data, keep);
		if (error == 0 && chosen.length != 0U)
			error = wb_units_append(&before, chosen.data, chosen.length);
		wb_units_release(&current);
		wb_units_release(&chosen);
		chosen = before;
	}

	/* A color as the input writes it; the one it has already is no change. */
	if (error == 0 && type == DOM_INPUT_COLOR) {
		wb_units_init(&current);
		error = bind_input_sanitize(element, &chosen);
		if (error == 0)
			error = suggest_color_held(element, &current);
		same = suggest_same(&current, &chosen);
		wb_units_release(&current);
		if (error != 0 || same) {
			vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
			wb_units_release(&chosen);
			return error;
		}
	}

	/* The value, as one edit of the person's. */
	if (error == 0) {
		if (type >= DOM_INPUT_DATE && type <= DOM_INPUT_DATETIME_LOCAL) {
			error = dom_control_set_value(element, chosen.data, chosen.length);
			if (error == 0)
				dom_datetime_read(element);
		} else if (type == DOM_INPUT_COLOR) {
			error = dom_control_set_value(element, chosen.data, chosen.length);
		} else {
			error = page_control_replace_value(page, element, chosen.data, chosen.length);
		}
	}
	wb_units_release(&chosen);

	/* change is the choice's own, so the blur tells none again. */
	wb_units_init(&before);
	(void)dom_control_take_edit(element, &before);
	wb_units_release(&before);

	/* The page: input, then change when the element is still there. */
	if (error == 0) {
		dom_control_set_user_validity(element, 1);
		page->focus_generation++;
		error = bind_fire_event(page_input_window(page, &element->node), &element->node, "input",
		    BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	}
	connected = error == 0 && dom_is_connected(&element->node);
	if (connected)
		error = bind_fire_event(page_input_window(page, &element->node), &element->node, "change", BIND_EVENT_BUBBLES, &canceled);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the field has the value. */
	return 0;
}

/*
 * Sizes the open list for its field: a row's height from the field's font,
 * up to 10 rows below the field or above it where there is more room, and a
 * width of the field's or of the widest row's.  The first row shown stays
 * within the list.  Returns 0 or an error number.
 */
int
page_suggest_layout(
	struct page *page,
	struct layout_tree *tree,
	const struct css_style *style,
	float zoom,
	layout_unit view_width,
	layout_unit below,
	layout_unit above,
	layout_unit field,
	layout_unit *width,
	layout_unit *height,
	int *upward)
{
	struct page_picker *picker;
	struct page_suggest *suggest;
	struct page_suggest_row *entry;
	struct text_metrics metrics;
	layout_unit row;
	layout_unit need;
	layout_unit tall;
	layout_unit wide;
	layout_unit border;
	long total;
	long rows;
	long shown;
	size_t index;
	int error;

	picker = &page->picker;
	suggest = picker->suggest;
	layout_control_font(tree, style, &picker->plain);
	error = text_font_metrics(tree->text, &picker->plain, &metrics);
	if (error != 0)
		return error;
	row = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT + layout_from_px((float)SUGGEST_ROW_ROOM * zoom);
	if (row <= 0)
		return EINVAL;

	/* The rows that show: up to ten, where there is room for them. */
	border = layout_from_px((float)SUGGEST_BORDER * zoom);
	total = (long)suggest->count;
	rows = total < PAGE_SUGGEST_SHOWN_MAX ? total : PAGE_SUGGEST_SHOWN_MAX;
	need = (layout_unit)rows * row + 2 * border;
	*upward = 0;
	tall = need;
	if (below < need) {
		if (above > below) {
			*upward = 1;
			if (above < need)
				tall = above;
		} else {
			tall = below;
		}
	}
	shown = (long)((tall - 2 * border) / row);
	if (shown < 1)
		shown = 1;
	tall = (layout_unit)shown * row + 2 * border;

	/* The widest row: its value, its swatch and its label. */
	if (!picker->widest_known || picker->widest_size != style->font_size * zoom) {
		picker->widest = 0;
		for (index = 0; index < suggest->count; index++) {
			entry = &suggest->rows[index];
			error = layout_units_width(tree->text, &picker->plain, entry->value.data, suggest_shown_length(&entry->value),
			    &entry->value_width);
			if (error != 0)
				return error;
			entry->label_width = 0;
			if (entry->label.length != 0U) {
				error = layout_units_width(tree->text, &picker->plain, entry->label.data, suggest_shown_length(&entry->label),
				    &entry->label_width);
				if (error != 0)
					return error;
			}
			wide = entry->value_width + layout_from_px((float)LAYOUT_LIST_START * zoom);
			if (entry->has_swatch)
				wide += layout_from_px((float)(SUGGEST_SWATCH_WIDTH + SUGGEST_SWATCH_ROOM) * zoom);
			if (entry->label_width > 0)
				wide += entry->label_width + layout_from_px((float)SUGGEST_LABEL_GAP * zoom);
			if (wide > picker->widest)
				picker->widest = wide;
		}
		picker->widest_known = 1;
		picker->widest_size = style->font_size * zoom;
	}
	picker->thumb = shown < total ? layout_from_px((float)SUGGEST_THUMB * zoom) : 0;
	wide = picker->widest + layout_from_px((float)SUGGEST_END_ROOM * zoom) + picker->thumb + 2 * border;
	if (wide < field)
		wide = field;
	if (wide > view_width)
		wide = view_width;

	/* The first row shown: at first the least that shows the highlight, later within the list. */
	picker->zoom = zoom;
	picker->row = row;
	picker->border = border;
	picker->shown = shown;
	picker->total = total;
	picker->bold = picker->plain;
	if (!picker->placed) {
		picker->first = 0;
		picker->placed = 1;
		suggest_reveal(page);
	}
	if (picker->first > total - shown)
		picker->first = total - shown;
	if (picker->first < 0)
		picker->first = 0;
	if (picker->first >= total - shown || picker->offset >= row)
		picker->offset = 0;
	*width = wide;
	*height = tall;
	return 0;
}

/* Copies the rows that show, as the painting draws them: the value, the label at the right and a colour's swatch. */
void
page_suggest_view(
	struct page *page)
{
	struct page_picker *picker;
	const struct page_suggest *suggest;
	const struct page_suggest_row *entry;
	struct paint_picker_row *view;
	long number;
	long index;
	long count;

	/* A list between rows shows a part of one more. */
	picker = &page->picker;
	suggest = picker->suggest;
	count = picker->shown;
	if (picker->offset > 0)
		count++;
	picker->view_count = 0;
	for (number = 0; number < count && picker->first + number < picker->total && number < PAGE_PICKER_VIEW_MAX; number++) {
		index = picker->first + number;
		entry = &suggest->rows[index];
		view = &picker->view[number];
		memset(view, 0, sizeof(*view));
		view->text = entry->value.data;
		view->length = suggest_shown_length(&entry->value);
		view->text_width = entry->value_width;
		view->indent = layout_from_px((float)LAYOUT_LIST_START * picker->zoom);
		if (entry->label.length != 0U) {
			view->aside = entry->label.data;
			view->aside_length = suggest_shown_length(&entry->label);
			view->aside_width = entry->label_width;
		}
		if (entry->has_swatch) {
			view->has_swatch = 1;
			view->swatch = entry->swatch;
			view->indent += layout_from_px((float)(SUGGEST_SWATCH_WIDTH + SUGGEST_SWATCH_ROOM) * picker->zoom);
		}
		view->active = suggest->active == index;
		picker->view_count = number + 1;
	}
}

/*
 * Tells whether an element is an input that may show its suggestions now:
 * connected, focused, usable and with a datalist.  A color input needs no
 * datalist and no focus, and readonly does not apply to it.
 */
static int
suggest_wanted(
	struct page *page,
	const struct dom_element *element)
{
	struct dom_element *list;
	struct dom_element *focused;
	struct vm_string *readonly;
	int type;
	int connected;
	int disabled;

	if (element == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	if (type == DOM_INPUT_RANGE)
		return 0;
	list = dom_input_datalist(element);
	readonly = dom_attribute_ascii(element, "readonly");
	if (type != DOM_INPUT_COLOR && (list == NULL || readonly != NULL))
		return 0;
	connected = dom_is_connected(&element->node);
	disabled = dom_element_disabled(element);
	if (!connected || disabled)
		return 0;
	if (type == DOM_INPUT_COLOR)
		return 1;
	focused = page_focused_element(page);
	return focused == element;
}

/* Tells whether an element is a date or time input. */
static int
suggest_dated(
	const struct dom_element *element)
{
	int type;

	if (element == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	return type >= DOM_INPUT_DATE && type <= DOM_INPUT_DATETIME_LOCAL;
}

/*
 * Writes what the rows are to hold: a text field's value (an email list's
 * last address, trimmed), folded; nothing for a date or a color input, which
 * show every option.
 */
static int
suggest_filter_of(
	struct dom_element *element,
	struct wb_units *out)
{
	struct wb_units value;
	struct wb_units part;
	struct vm_string *multiple;
	size_t start;
	size_t end;
	int type;
	int error;

	type = dom_input_type(element);
	if (type == DOM_INPUT_COLOR || (type >= DOM_INPUT_DATE && type <= DOM_INPUT_DATETIME_LOCAL))
		return 0;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		return error;
	}

	/* The part of it the list is narrowed by. */
	start = 0;
	end = value.length;
	multiple = dom_attribute_ascii(element, "multiple");
	if (type == DOM_INPUT_EMAIL && multiple != NULL) {
		start = end;
		while (start > 0U && value.data[start - 1U] != ',')
			start--;
		while (start < end && (value.data[start] == ' ' || value.data[start] == '\t'))
			start++;
		while (end > start && (value.data[end - 1U] == ' ' || value.data[end - 1U] == '\t'))
			end--;
	}
	wb_units_init(&part);
	if (end > start)
		error = wb_units_append(&part, value.data + start, end - start);
	if (error == 0)
		error = suggest_fold(&part, out);
	wb_units_release(&part);
	wb_units_release(&value);
	return error;
}

/* Makes the rows of an input's datalist that hold the filter (empty: every one); a color input with none gets the engine's colors. */
static int
suggest_build(
	struct dom_element *element,
	const struct wb_units *filter,
	struct page_suggest *suggest)
{
	struct dom_element *list;
	struct dom_element *option;
	struct dom_node *node;
	struct dom_node *root;
	struct wb_units value;
	struct wb_units label;
	struct wb_units folded;
	struct dom_datetime *datetime;
	struct dom_datetime_words words;
	unsigned seen;
	int type;
	int dated;
	int fits;
	int found;
	int same;
	int error;

	list = dom_input_datalist(element);
	type = dom_input_type(element);
	wb_units_init(&value);
	wb_units_init(&label);
	wb_units_init(&folded);
	seen = 0U;
	error = 0;

	/* Each option of the datalist, when there is one. */
	root = NULL;
	node = NULL;
	if (list != NULL) {
		root = &list->node;
		node = root->first_child;
	}
	for (; node != NULL && error == 0; node = suggest_following(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		option = (struct dom_element *)node;
		if (option->ns != DOM_NS_HTML || option->tag != DOM_TAG_OPTION)
			continue;
		if (++seen > SUGGEST_OPTIONS_MAX || suggest->count >= PAGE_SUGGEST_ROWS_MAX)
			break;
		if (dom_attribute_ascii(option, "disabled") != NULL)
			continue;

		/* A value the input would take. */
		error = dom_option_value(option, &value);
		if (error != 0 || value.length == 0U || value.length > SUGGEST_VALUE_MAX)
			continue;
		error = dom_option_text(option, &label);
		if (error != 0)
			continue;
		same = suggest_same(&label, &value);
		if (same)
			wb_units_clear(&label);

		/* The filter is in the value or in the label. */
		if (filter->length != 0U) {
			error = suggest_fold(&value, &folded);
			if (error == 0)
				error = suggest_contains(&folded, filter, &found);
			if (error == 0 && !found && label.length != 0U) {
				error = suggest_fold(&label, &folded);
				if (error == 0)
					error = suggest_contains(&folded, filter, &found);
			}
			if (error != 0 || !found)
				continue;
		}
		error = suggest_fits(element, type, &value, &fits);
		if (error != 0 || !fits)
			continue;
		error = suggest_add(suggest, &value, &label, type);
	}

	/* A color input with no color of its page's offers the engine's. */
	if (error == 0 && type == DOM_INPUT_COLOR && suggest->count == 0U)
		error = suggest_add_palette(element, suggest);

	/* A date input keeps a way to its calendar, after its values. */
	dated = type >= DOM_INPUT_DATE && type <= DOM_INPUT_DATETIME_LOCAL;
	if (error == 0 && dated && suggest->count != 0U) {
		/* Its word, in the language of the input's fields. */
		datetime = dom_datetime_of(element);
		dom_datetime_words(datetime != NULL ? datetime->language : 0UL, &words);
		wb_units_clear(&value);
		wb_units_clear(&label);
		error = wb_utf8_to_units((const unsigned char *)words.other, strlen(words.other), &value);
		if (error == 0)
			error = suggest_add(suggest, &value, &label, DOM_INPUT_TEXT);
		if (error == 0)
			suggest->rows[suggest->count - 1U].other = 1;
	}
	wb_units_release(&value);
	wb_units_release(&label);
	wb_units_release(&folded);
	return error;
}

/* Puts the engine's own colors in an empty list, the one the input has now highlighted. */
static int
suggest_add_palette(
	struct dom_element *element,
	struct page_suggest *suggest)
{
	struct wb_units value;
	struct wb_units label;
	const char *color;
	size_t index;
	int error;

	wb_units_init(&value);
	wb_units_init(&label);

	/* Each color, as a row without a label. */
	error = 0;
	for (index = 0; index < sizeof(suggest_palette) / sizeof(suggest_palette[0]) && error == 0; index++) {
		color = suggest_palette[index];
		wb_units_clear(&value);
		error = wb_utf8_to_units((const unsigned char *)color, strlen(color), &value);
		if (error == 0)
			error = suggest_add(suggest, &value, &label, DOM_INPUT_COLOR);
	}

	/* The input's own color, when it is one of them. */
	wb_units_clear(&value);
	if (error == 0)
		error = suggest_color_held(element, &value);
	if (error == 0)
		suggest->active = suggest_index(suggest, &value);

	wb_units_release(&value);
	wb_units_release(&label);
	return error;
}

/* Puts one row at the end of the list. */
static int
suggest_add(
	struct page_suggest *suggest,
	const struct wb_units *value,
	const struct wb_units *label,
	int type)
{
	struct page_suggest_row *rows;
	struct page_suggest_row *row;
	size_t room;
	int error;

	/* Room for one more. */
	if (suggest->count == suggest->room) {
		room = suggest->room == 0U ? 16U : suggest->room * 2U;
		rows = realloc(suggest->rows, room * sizeof(*rows));
		if (rows == NULL)
			return ENOMEM;
		suggest->rows = rows;
		suggest->room = room;
	}

	/* The copies. */
	row = &suggest->rows[suggest->count];
	memset(row, 0, sizeof(*row));
	wb_units_init(&row->value);
	wb_units_init(&row->label);
	error = wb_units_append(&row->value, value->data, value->length);
	if (error == 0 && label->length != 0U)
		error = wb_units_append(&row->label, label->data, label->length);
	if (error != 0) {
		wb_units_release(&row->value);
		wb_units_release(&row->label);
		return error;
	}
	if (type == DOM_INPUT_COLOR)
		row->has_swatch = suggest_colour(value, &row->swatch);
	suggest->count++;
	return 0;
}

/*
 * Tells whether a candidate is a value the input would take: a text field
 * takes any, the others one that stays as it is when sanitized and that the
 * constraints of the input allow.
 */
static int
suggest_fits(
	struct dom_element *element,
	int type,
	const struct wb_units *value,
	int *fits)
{
	struct wb_units copy;
	unsigned flags;
	unsigned unknown;
	size_t index;
	uint16_t first;
	uint16_t second;
	int same;
	int error;

	*fits = 1;
	if (type != DOM_INPUT_URL && type != DOM_INPUT_EMAIL && type != DOM_INPUT_NUMBER && type != DOM_INPUT_COLOR &&
	    !(type >= DOM_INPUT_DATE && type <= DOM_INPUT_DATETIME_LOCAL))
		return 0;

	/* The sanitized value is the one given (a colour in either case). */
	*fits = 0;
	wb_units_init(&copy);
	error = wb_units_append(&copy, value->data, value->length);
	if (error == 0)
		error = bind_input_sanitize(element, &copy);
	same = error == 0 && copy.length == value->length;
	for (index = 0; same && index < copy.length; index++) {
		first = copy.data[index];
		second = value->data[index];
		if (type == DOM_INPUT_COLOR && first >= 'A' && first <= 'Z')
			first = (uint16_t)(first - 'A' + 'a');
		if (type == DOM_INPUT_COLOR && second >= 'A' && second <= 'Z')
			second = (uint16_t)(second - 'A' + 'a');
		same = first == second;
	}
	wb_units_release(&copy);
	if (error != 0 || !same)
		return error;

	/* And it passes the constraints. */
	error = dom_control_value_validity(element, value, &flags, &unknown);
	if (error != 0 || (flags & SUGGEST_UNFIT) != 0U)
		return error;
	if (unknown != 0U) {
		error = bind_control_check_value(element, value, &unknown);
		if (error != 0 || (unknown & SUGGEST_UNFIT) != 0U)
			return error;
	}
	*fits = 1;
	return 0;
}

/* Writes the color a color input holds into cleared storage, as the page reads it (black when it has no value). */
static int
suggest_color_held(
	struct dom_element *element,
	struct wb_units *out)
{
	int error;

	error = dom_control_value(element, out);
	if (error != 0)
		return error;
	return bind_input_sanitize(element, out);
}

/* Reads "#rrggbb" as an opaque colour; 0 for another text. */
static int
suggest_colour(
	const struct wb_units *value,
	uint32_t *colour)
{
	uint32_t read;
	uint16_t unit;
	size_t index;

	if (value->length != 7U || value->data[0] != '#')
		return 0;
	read = 0U;
	for (index = 1; index < value->length; index++) {
		unit = value->data[index];
		if (unit >= '0' && unit <= '9')
			read = read * 16U + (uint32_t)(unit - '0');
		else if (unit >= 'a' && unit <= 'f')
			read = read * 16U + (uint32_t)(unit - 'a' + 10);
		else if (unit >= 'A' && unit <= 'F')
			read = read * 16U + (uint32_t)(unit - 'A' + 10);
		else
			return 0;
	}
	*colour = 0xff000000U | read;
	return 1;
}

/* Writes a text's lower case into cleared storage, for comparing without regard to case. */
static int
suggest_fold(
	const struct wb_units *text,
	struct wb_units *out)
{
	uint32_t mapped[WB_CASE_MAX];
	uint32_t code;
	uint16_t units[2];
	unsigned count;
	unsigned index;
	size_t at;
	size_t length;
	int error;

	wb_units_clear(out);
	for (at = 0; at < text->length; at++) {
		/* The code point, of a pair or of one unit. */
		code = text->data[at];
		if (code >= 0xd800U && code <= 0xdbffU && at + 1U < text->length &&
		    text->data[at + 1U] >= 0xdc00U && text->data[at + 1U] <= 0xdfffU) {
			code = 0x10000U + ((code - 0xd800U) << 10) + (text->data[at + 1U] - 0xdc00U);
			at++;
		}

		/* Its lower case, written as units again. */
		count = wb_case_map(code, 0, mapped);
		for (index = 0; index < count; index++) {
			code = mapped[index];
			length = 1U;
			units[0] = (uint16_t)code;
			if (code > 0xffffU) {
				units[0] = (uint16_t)(0xd800U + ((code - 0x10000U) >> 10));
				units[1] = (uint16_t)(0xdc00U + ((code - 0x10000U) & 0x3ffU));
				length = 2U;
			}
			error = wb_units_append(out, units, length);
			if (error != 0)
				return error;
		}
	}
	return 0;
}

/* Tells whether a text holds a part anywhere, in time of the two lengths (Knuth, Morris and Pratt). */
static int
suggest_contains(
	const struct wb_units *text,
	const struct wb_units *part,
	int *found)
{
	size_t *back;
	size_t matched;
	size_t index;

	*found = part->length == 0U;
	if (*found || part->length > text->length)
		return 0;
	back = malloc(part->length * sizeof(*back));
	if (back == NULL)
		return ENOMEM;

	/* How much of the part still stands after a mismatch. */
	back[0] = 0;
	matched = 0;
	for (index = 1; index < part->length; index++) {
		while (matched > 0U && part->data[index] != part->data[matched])
			matched = back[matched - 1U];
		if (part->data[index] == part->data[matched])
			matched++;
		back[index] = matched;
	}

	/* The text, once. */
	matched = 0;
	for (index = 0; index < text->length && !*found; index++) {
		while (matched > 0U && text->data[index] != part->data[matched])
			matched = back[matched - 1U];
		if (text->data[index] == part->data[matched])
			matched++;
		*found = matched == part->length;
	}
	free(back);
	return 0;
}

/* Tells whether two texts are the same units. */
static int
suggest_same(
	const struct wb_units *first,
	const struct wb_units *second)
{
	if (first->length != second->length)
		return 0;
	return first->length == 0U || memcmp(first->data, second->data, first->length * sizeof(first->data[0])) == 0;
}

/* Finds the row of a value; -1 when there is none. */
static long
suggest_index(
	const struct page_suggest *suggest,
	const struct wb_units *value)
{
	size_t index;
	int same;

	for (index = 0; index < suggest->count; index++) {
		same = suggest_same(&suggest->rows[index].value, value);
		if (same)
			return (long)index;
	}
	return -1;
}

/* The next node in tree order within a root's subtree. */
static struct dom_node *
suggest_following(
	struct dom_node *node,
	const struct dom_node *root)
{
	if (node->first_child != NULL)
		return node->first_child;
	while (node != root && node->next == NULL)
		node = node->parent;
	return node == root ? NULL : node->next;
}

/* Closes the list's picker, keeping the input wanted. */
static void
suggest_hide(
	struct page *page)
{
	if (page->picker.owner == NULL || page->picker.kind != PAGE_PICKER_SUGGEST)
		return;
	page_picker_clear(page);
	page->focus_generation++;
}

/* Scrolls the list by the least that shows the highlighted row. */
static void
suggest_reveal(
	struct page *page)
{
	struct page_picker *picker;
	long index;

	picker = &page->picker;
	if (!picker->placed || picker->suggest == NULL || picker->suggest->active < 0)
		return;
	index = picker->suggest->active;
	page_picker_reveal_row(picker, index);
}

/* The units of a text that are drawn: the first PAGE_SUGGEST_TEXT_MAX, without half a pair at the end. */
static size_t
suggest_shown_length(
	const struct wb_units *units)
{
	size_t length;

	length = units->length;
	if (length <= PAGE_SUGGEST_TEXT_MAX)
		return length;
	length = PAGE_SUGGEST_TEXT_MAX;
	if (units->data[length - 1U] >= 0xd800U && units->data[length - 1U] <= 0xdbffU)
		length--;
	return length;
}

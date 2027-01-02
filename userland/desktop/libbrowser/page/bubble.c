/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bubble that tells why a form's control is invalid: a small card with
 * the control's validation message, drawn over the page below the control
 * (above it when there is no room below).
 *
 * The form checks open it on the control that took the focus.  page_paint
 * places it against the control's box of the last layout and wraps the
 * message, and page_paint_work draws it over everything else.  It closes
 * when the control's value or checkedness changes, when the focus leaves
 * the control, on Escape, when the control moves in the view (a scroll), and
 * after a few seconds.  A scroll that follows its opening at once is the one
 * that brings the control into view and keeps it open.
 */

#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How long the bubble stays, at least, and how much longer for each character of its message (milliseconds). */
#define BUBBLE_STAY_MS		5000.0
#define BUBBLE_UNIT_MS		50.0

/* How long after it opens a move of the control is taken as the scroll that reveals it (milliseconds). */
#define BUBBLE_SETTLE_MS	700.0

/* The text's size, the room around it, the icon, the gap after it, the arrow and the widest the text runs (CSS pixels). */
#define BUBBLE_FONT		13
#define BUBBLE_PAD		8
#define BUBBLE_ICON		16
#define BUBBLE_GAP		8
#define BUBBLE_ARROW		6
#define BUBBLE_TEXT_ROOM	300

/* The narrowest the text's room gets, however narrow the view. */
#define BUBBLE_ROOM_MIN		40

static int bubble_wrap(struct page *page, const struct layout_tree *tree, const struct css_style *style, layout_unit room, layout_unit *widest);
static int bubble_changed(const struct page_bubble *bubble);
static const struct wb_units *bubble_control_value(const struct dom_element *element);

/*
 * Tells whether a bubble is open.
 */
int
page_bubble_shown(
	const struct page *page)
{
	return page->bubble.owner != NULL;
}

/*
 * Opens the bubble on a control with a message (bind_host.validation_message;
 * the context is the page), closing another's.  Nothing opens for a control
 * the focus did not reach, or for an empty message.  Returns 0 or an error
 * number.
 */
int
page_bubble_open(
	void *context,
	struct dom_element *element,
	const uint16_t *units,
	size_t length)
{
	struct page *page;
	struct page_bubble *bubble;
	const struct wb_units *value;
	double stay;
	int error;

	/* Only the focused control of the page's documents gets one. */
	page = page_of_document(context, element->node.document);
	page_bubble_close(page);
	if (length == 0U || !dom_is_connected(&element->node) || page_focused_element(page) != element)
		return 0;
	if (length > PAGE_BUBBLE_UNITS)
		length = PAGE_BUBBLE_UNITS;

	/* The message, and the control's state that a change of closes it. */
	bubble = &page->bubble;
	error = wb_units_append(&bubble->text, units, length);
	if (error != 0)
		return error;
	value = bubble_control_value(element);
	if (value != NULL)
		error = wb_units_append(&bubble->value, value->data, value->length);
	if (error != 0)
		return error;
	bubble->checked = dom_control_checked(element);
	bubble->chosen = NULL;
	if (dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SELECT))
		bubble->chosen = dom_select_chosen(element);

	/* The time it stays. */
	stay = (double)length * BUBBLE_UNIT_MS;
	if (stay < BUBBLE_STAY_MS)
		stay = BUBBLE_STAY_MS;
	bubble->owner = element;
	bubble->opened = page->now;
	bubble->due = page->now + stay;
	bubble->placed = 0;

	/* Succeeded: the next page_paint places and draws it. */
	page->focus_generation++;
	return 0;
}

/*
 * Closes the bubble, if one is open.
 */
void
page_bubble_close(
	struct page *page)
{
	struct page_bubble *bubble;

	/* The list it was painted into is made again without it. */
	bubble = &page->bubble;
	if (bubble->owner != NULL)
		page->focus_generation++;
	bubble->owner = NULL;
	bubble->due = 0.0;
	bubble->placed = 0;
	bubble->line_count = 0;
	wb_units_clear(&bubble->text);
	wb_units_clear(&bubble->value);
}

/*
 * Takes a key while the bubble is open: Escape closes it and the page hears
 * nothing of that press.
 */
void
page_bubble_key(
	struct page *page,
	const char *key,
	int pressed,
	int *taken)
{
	int escape;

	*taken = 0;
	if (page->bubble.owner == NULL || !pressed)
		return;
	escape = strcmp(key, "Escape") == 0;
	if (!escape)
		return;
	page_bubble_close(page);
	*taken = 1;
}

/*
 * Places the open bubble against its control, on the page's thread, before
 * the page is painted: it closes when the control changed, lost the focus or
 * moved in the view.
 */
void
page_bubble_place(
	struct page *page)
{
	struct page_bubble *bubble;
	struct dom_element *element;
	struct layout_tree *tree;
	const struct layout_box *box;
	struct text_metrics metrics;
	struct layout_rect rect;
	layout_unit left;
	layout_unit top;
	layout_unit view_x;
	layout_unit view_y;
	layout_unit view_width;
	layout_unit view_height;
	layout_unit at_x;
	layout_unit at_y;
	layout_unit pad;
	layout_unit icon;
	layout_unit gap;
	layout_unit arrow;
	layout_unit room;
	layout_unit widest;
	layout_unit body;
	layout_unit x;
	layout_unit y;
	float zoom;
	int found;
	int error;

	/* Only an open bubble whose control still has the focus and the state it had. */
	bubble = &page->bubble;
	element = bubble->owner;
	if (element == NULL)
		return;
	if (!dom_is_connected(&element->node) || page_focused_element(page) != element || bubble_changed(bubble)) {
		page_bubble_close(page);
		return;
	}

	/* The control's box in the page's document. */
	found = page_frame_tree(page, element->node.document, &tree, &left, &top);
	box = found ? layout_box_of(tree, &element->node) : NULL;
	if (box == NULL || box->style == NULL || !layout_node_bounds(tree, &element->node, &rect)) {
		page_bubble_close(page);
		return;
	}
	rect.x += left;
	rect.y += top;
	view_x = layout_place_from_px((float)page->scroll_x);
	view_y = layout_place_from_px((float)page->scroll_y);
	view_width = (layout_unit)page->viewport_width * LAYOUT_UNIT;
	view_height = (layout_unit)page->viewport_height * LAYOUT_UNIT;

	/* A control that moved in the view since it was placed was scrolled away. */
	at_x = rect.x - view_x;
	at_y = rect.y - view_y;
	if (bubble->placed && (at_x != bubble->anchor_x || at_y != bubble->anchor_y) && page->now > bubble->opened + BUBBLE_SETTLE_MS) {
		page_bubble_close(page);
		return;
	}
	bubble->anchor_x = at_x;
	bubble->anchor_y = at_y;

	/* The font, and the message wrapped in the room the view leaves. */
	zoom = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;
	pad = layout_from_px((float)BUBBLE_PAD * zoom);
	icon = layout_from_px((float)BUBBLE_ICON * zoom);
	gap = layout_from_px((float)BUBBLE_GAP * zoom);
	arrow = layout_from_px((float)BUBBLE_ARROW * zoom);
	text_select_font(tree->text, 0, (float)BUBBLE_FONT * zoom, 400, &bubble->font);
	room = layout_from_px((float)BUBBLE_TEXT_ROOM * zoom);
	if (room > view_width - 2 * pad - icon - gap)
		room = view_width - 2 * pad - icon - gap;
	if (room < layout_from_px((float)BUBBLE_ROOM_MIN * zoom))
		room = layout_from_px((float)BUBBLE_ROOM_MIN * zoom);
	error = text_font_metrics(tree->text, &bubble->font, &metrics);
	if (error == 0)
		error = bubble_wrap(page, tree, box->style, room, &widest);
	if (error != 0) {
		page_bubble_close(page);
		return;
	}

	/* The card: as tall as its lines or its icon, below the control, or above it where only that fits. */
	bubble->row = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT + layout_from_px(2.0f * zoom);
	body = (layout_unit)bubble->line_count * bubble->row;
	if (body < icon)
		body = icon;
	bubble->height = body + 2 * pad;
	bubble->width = pad + icon + gap + widest + pad;
	bubble->above = 0;
	y = rect.y + rect.height + arrow;
	if (y + bubble->height > view_y + view_height && rect.y - arrow - bubble->height >= view_y) {
		bubble->above = 1;
		y = rect.y - arrow - bubble->height;
	}
	x = rect.x;
	if (x + bubble->width > view_x + view_width)
		x = view_x + view_width - bubble->width;
	if (x < view_x)
		x = view_x;
	bubble->x = x;
	bubble->y = y;
	bubble->pad = pad;
	bubble->icon = icon;
	bubble->gap = gap;
	bubble->arrow = arrow;
	bubble->zoom = zoom;

	/* The arrow points at the control's start, within the card. */
	bubble->arrow_x = rect.x + layout_from_px(16.0f * zoom);
	if (rect.width < layout_from_px(32.0f * zoom))
		bubble->arrow_x = rect.x + rect.width / 2;
	if (bubble->arrow_x > x + bubble->width - 2 * arrow)
		bubble->arrow_x = x + bubble->width - 2 * arrow;
	if (bubble->arrow_x < x + 2 * arrow)
		bubble->arrow_x = x + 2 * arrow;

	/* A fixed header's control keeps its bubble with it. */
	bubble->pin = 0;
	if (tree == &page->layout)
		bubble->pin = layout_pin_tree_of(tree, box);
	bubble->placed = 1;
}

/*
 * Adds the placed bubble to the page's display list, over everything painted
 * so far.  It only reads the page (the painting is lent to another thread).
 */
int
page_bubble_paint(
	struct page *page)
{
	const struct page_bubble *bubble;
	struct paint_bubble drawing;
	size_t first;
	int error;

	/* Only a bubble page_paint placed is drawn. */
	bubble = &page->bubble;
	if (bubble->owner == NULL || !bubble->placed)
		return 0;
	memset(&drawing, 0, sizeof(drawing));
	drawing.x = bubble->x;
	drawing.y = bubble->y;
	drawing.width = bubble->width;
	drawing.height = bubble->height;
	drawing.row = bubble->row;
	drawing.pad = bubble->pad;
	drawing.icon = bubble->icon;
	drawing.gap = bubble->gap;
	drawing.arrow = bubble->arrow;
	drawing.arrow_x = bubble->arrow_x;
	drawing.above = bubble->above;
	drawing.zoom = bubble->zoom;
	drawing.font = bubble->font;
	drawing.units = bubble->text.data;
	drawing.length = bubble->text.length;
	drawing.lines = bubble->lines;
	drawing.count = bubble->line_count;

	/* The items, pinned with the control's box. */
	first = page->paint.items.count;
	error = paint_add_validation_bubble(&page->paint, page->layout.text, &drawing);
	if (error != 0)
		return error;
	paint_pin_items(&page->paint, first, bubble->pin);

	/* Succeeded: the bubble is in the list. */
	return 0;
}

/* Frees what a bubble keeps, without telling the page of anything (the page is going away). */
void
page_bubble_release(
	struct page *page)
{
	wb_units_release(&page->bubble.text);
	wb_units_release(&page->bubble.value);
	page->bubble.owner = NULL;
}

/* Wraps the message into the bubble's lines (the last one kept ends the text), and finds the widest one's width. */
static int
bubble_wrap(
	struct page *page,
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit room,
	layout_unit *widest)
{
	struct page_bubble *bubble;
	struct layout_text_lines lines;
	struct layout_text_line line;
	layout_unit width;
	size_t end;
	int found;
	int error;

	/* The walk of a textarea's lines, wrapping anywhere a word does not fit, in the bubble's own font. */
	bubble = &page->bubble;
	layout_text_lines_begin(&lines, tree, style, room, bubble->text.data, bubble->text.length);
	lines.font = bubble->font;
	lines.wrap = 1;
	lines.anywhere = 1;
	lines.break_all = 0;

	/* Each line and its width, trailing spaces aside. */
	*widest = 0;
	bubble->line_count = 0;
	while (bubble->line_count < PAGE_BUBBLE_LINES) {
		error = layout_text_lines_next(&lines, &line, &found);
		if (error != 0)
			return error;
		if (!found)
			break;
		end = line.end;
		while (end > line.start && bubble->text.data[end - 1U] == ' ')
			end--;
		error = layout_units_width(tree->text, &bubble->font, bubble->text.data + line.start, end - line.start, &width);
		if (error != 0)
			return error;
		if (width > *widest)
			*widest = width;
		line.end = end;
		bubble->lines[bubble->line_count] = line;
		bubble->line_count++;
	}

	/* Succeeded: the lines are kept. */
	return 0;
}

/* Tells whether the control's value, checkedness or chosen option is no longer the one the bubble was opened for. */
static int
bubble_changed(
	const struct page_bubble *bubble)
{
	const struct wb_units *value;
	size_t length;

	if (dom_control_checked(bubble->owner) != bubble->checked)
		return 1;
	if (dom_element_is(&bubble->owner->node, DOM_NS_HTML, DOM_TAG_SELECT) && dom_select_chosen(bubble->owner) != bubble->chosen)
		return 1;
	value = bubble_control_value(bubble->owner);
	length = value == NULL ? 0U : value->length;
	if (length != bubble->value.length)
		return 1;
	if (length != 0U && memcmp(value->data, bubble->value.data, length * sizeof(value->data[0])) != 0)
		return 1;
	return 0;
}

/* The text a control holds as the user typed it (NULL when it keeps none yet). */
static const struct wb_units *
bubble_control_value(
	const struct dom_element *element)
{
	if (element->control == NULL)
		return NULL;
	return &element->control->value;
}

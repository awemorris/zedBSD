/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The resize grip at a corner of a box that can be resized (the CSS
 * property resize, which a textarea has by default): a press of the main
 * button on it keeps the focus and the selection as they are, and the drag
 * after it writes the element's width and height to its style, in CSS
 * pixels, until the button is let go.  The box's own minimum and maximum
 * sizes then apply as to any style.  Where the grip is, and what it changes,
 * is layout_grip's answer (layout/control.c).
 */

#include "page/page.h"

#include "bind/bind.h"
#include "dom/dom.h"
#include "layout/layout.h"

#include <stdio.h>

/* The smallest width or height a drag gives, in CSS pixels, as in Chromium. */
#define GRIP_SMALLEST	15.0

/* The room for a length written in pixels. */
#define GRIP_LENGTH_SIZE	32

static int grip_box(struct page *page, struct dom_element *element, const struct layout_box **out_box, const struct layout_tree **out_tree);
static int grip_holds(struct page *page, struct dom_element *element, const struct page_pointer *pointer);
static void grip_measure(const struct layout_box *box, double *width, double *height);
static int grip_write(struct bind_window *window, struct dom_element *element, const char *name, double length);

/*
 * Takes the main button's press when it lands on the grip of an element that
 * can be resized: the element under the point, or the nearest one around it,
 * whose grip holds the point.  *taken says that the press is the grip's.
 * Returns 0.
 */
int
page_grip_press(
	struct page *page,
	const struct page_pointer *pointer,
	int *taken)
{
	const struct layout_box *box;
	const struct layout_tree *tree;
	struct dom_node *node;
	struct dom_element *host;
	struct dom_element *element;
	int held;
	int laid;

	/* No grip is held until one is found. */
	*taken = 0;
	page->grip_pressed = NULL;

	/* The boxes as they are now; a page that cannot be laid out has no grip. */
	laid = page_layout_current(page);
	if (!laid)
		return 0;

	/* The element under the point and its ancestors, over shadow roots to their hosts, until one has its grip there. */
	node = page_input_element_at(page, pointer->x, pointer->y, 1);
	held = 0;
	element = NULL;
	while (node != NULL && !held) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			held = grip_holds(page, element, pointer);
		}
		host = dom_shadow_host(node);
		if (host != NULL)
			node = &host->node;
		else
			node = node->parent;
	}
	if (!held)
		return 0;

	/* The size at the press, in the form the style takes it, and the place of the press. */
	held = grip_box(page, element, &box, &tree);
	if (!held)
		return 0;
	grip_measure(box, &page->grip_width, &page->grip_height);
	page->grip_x = pointer->x;
	page->grip_y = pointer->y;
	page->grip_pressed = element;

	/* Succeeded: the press is the grip's. */
	*taken = 1;
	return 0;
}

/*
 * Moves a held grip: the size at the press plus the way the pointer went,
 * written to the style in the sides the grip changes.  *taken says that the
 * move is the grip's.  The grip is let go when the button is up, or when the
 * element or its grip is gone.  Returns 0 or an error.
 */
int
page_grip_drag(
	struct page *page,
	const struct page_pointer *pointer,
	int *taken)
{
	const struct layout_box *box;
	const struct layout_tree *tree;
	struct dom_element *element;
	struct bind_window *window;
	layout_unit x;
	layout_unit y;
	layout_unit size;
	double zoom;
	double across;
	double width;
	double height;
	int axes;
	int found;
	int laid;
	int error;

	/* No grip is held, or the button is up. */
	*taken = 0;
	element = page->grip_pressed;
	if (element == NULL)
		return 0;
	if ((pointer->buttons & 1U) == 0U) {
		page_grip_release(page);
		return 0;
	}

	/* The element and its grip as they are now; a script may have taken either away. */
	laid = page_layout_current(page);
	found = 0;
	if (laid)
		found = grip_box(page, element, &box, &tree);
	axes = 0;
	if (found)
		axes = layout_grip(box, &x, &y, &size);
	if (axes == 0) {
		page_grip_release(page);
		return 0;
	}

	/* The size at the press plus the way gone, in CSS pixels; with the grip on the left, a way to the left widens. */
	zoom = (double)box->style->zoom_eff;
	across = (double)(pointer->x - page->grip_x) / zoom;
	if (box->style->direction == CSS_DIRECTION_RTL)
		across = -across;
	width = page->grip_width + across;
	if (width < GRIP_SMALLEST)
		width = GRIP_SMALLEST;
	height = page->grip_height + (double)(pointer->y - page->grip_y) / zoom;
	if (height < GRIP_SMALLEST)
		height = GRIP_SMALLEST;

	/* Writes the sides the grip changes. */
	*taken = 1;
	window = page_input_window(page, &element->node);
	if ((axes & LAYOUT_GRIP_WIDTH) != 0) {
		error = grip_write(window, element, "width", width);
		if (error != 0)
			return error;
	}
	if ((axes & LAYOUT_GRIP_HEIGHT) != 0) {
		error = grip_write(window, element, "height", height);
		if (error != 0)
			return error;
	}

	/* The observers of the style change hear of it. */
	error = bind_checkpoint(window);
	if (error != 0)
		return error;

	/* Succeeded: the box has its new size. */
	return 0;
}

/* Lets go of a held grip: the sizes it wrote stay. */
void
page_grip_release(
	struct page *page)
{
	page->grip_pressed = NULL;
}

/* Finds an element's box in the layout of its document; reports 0 when it is out of the document or has none. */
static int
grip_box(
	struct page *page,
	struct dom_element *element,
	const struct layout_box **out_box,
	const struct layout_tree **out_tree)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int connected;
	int found;

	/* Only a node in a document that is shown has boxes. */
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	found = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!found)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* Succeeded: the box and the layout it is in. */
	*out_box = box;
	*out_tree = tree;
	return 1;
}

/* Tells whether a point of the page is on the grip of an element's box. */
static int
grip_holds(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;
	layout_unit grip_x;
	layout_unit grip_y;
	layout_unit size;
	int axes;
	int found;
	int placed;

	/* The box in the layout of its document, and the point in that document. */
	x = (layout_unit)pointer->x * LAYOUT_UNIT;
	y = (layout_unit)pointer->y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, element->node.document, x, y, &tree, &left, &top);
	if (!found)
		return 0;
	box = layout_box_of(tree, &element->node);

	/* A hidden box (visibility hidden or collapse) has no grip to take. */
	if (box == NULL || box->style->visibility != 0)
		return 0;
	axes = layout_grip(box, &grip_x, &grip_y, &size);
	if (axes == 0)
		return 0;

	/* The point where the box is laid out, against the grip's square from the box's border box. */
	x -= left;
	y -= top;
	placed = page_box_content_origin(tree, box, &element->node, &content_x, &content_y);
	if (!placed)
		return 0;
	placed = layout_point_into(box, &x, &y);
	if (!placed)
		return 0;
	x -= content_x - box->border[CSS_LEFT] - box->padding[CSS_LEFT];
	y -= content_y - box->border[CSS_TOP] - box->padding[CSS_TOP];
	if (x < grip_x || x >= grip_x + size || y < grip_y || y >= grip_y + size)
		return 0;

	/* Succeeded: the point is on the grip. */
	return 1;
}

/* Measures a box's width and height as its style gives them, by box-sizing, in CSS pixels at its zoom. */
static void
grip_measure(
	const struct layout_box *box,
	double *width,
	double *height)
{
	layout_unit across;
	layout_unit down;
	double zoom;

	/* The content box, or the border box. */
	across = box->width;
	down = box->height;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		across += box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		down += box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	}

	/* The layout's pixels are the CSS pixels times the zoom. */
	zoom = (double)box->style->zoom_eff;
	*width = (double)layout_to_px(across) / zoom;
	*height = (double)layout_to_px(down) / zoom;
}

/* Writes one side of an element's size to its style, in pixels. */
static int
grip_write(
	struct bind_window *window,
	struct dom_element *element,
	const char *name,
	double length)
{
	char text[GRIP_LENGTH_SIZE];
	int error;

	/* The length as CSS takes it. */
	snprintf(text, sizeof(text), "%.10gpx", length);
	error = bind_element_style_put(window, element, name, text);
	if (error != 0)
		return error;

	/* Succeeded: the style has it. */
	return 0;
}

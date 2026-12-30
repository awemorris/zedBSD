/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The motion of the page's marquees.  Every rendering update brings each marquee of the page's document to where it is
 * at the frame's time: how far its content is from its place is the element's scroll, which the layout takes past both
 * ends for a marquee.  The way follows from the attributes and the sizes as they are now, so a marquee that is resized
 * goes on from where its time puts it.
 * https://html.spec.whatwg.org/multipage/obsolete.html#the-marquee-element
 */

#include "page/page.h"

#include "layout/layout.h"
#include "css/css.h"

#include <math.h>

/* The way of a step (CSS pixels) and its time (milliseconds) unless the attributes say so; a shorter time than the least counts only with truespeed. */
#define MARQUEE_AMOUNT		6.0
#define MARQUEE_DELAY		85.0
#define MARQUEE_DELAY_LEAST	60.0

/* The largest number an attribute gives. */
#define MARQUEE_NUMBER_MOST	1000000000L

static void marquee_step(struct page *page, struct dom_element *element, double now, int *moving);
static double marquee_place(const struct dom_element *element, double elapsed, double room, double content, int backward, int *moving);
static double marquee_number(const struct dom_element *element, const char *name, double otherwise);
static int marquee_word(const struct dom_element *element, const char *name, const char *word);

/*
 * Brings what moves by itself, the scroll under way and the marquees of the
 * page's document, to a time (bind_host.scroll_motion); returns whether any
 * of it goes on.
 */
int
page_motion_step(
	void *context,
	double now)
{
	struct page *page;
	struct dom_node *node;
	int moving;
	int found;

	/* The scroll under way; most documents never had a marquee. */
	page = context;
	moving = page_scroll_motion_step(page, now);
	if (!page->document->marquee_seen)
		return moving;

	/* Each one in the document's tree and in the shadow trees of it. */
	(void)page_layout_current(page);
	for (node = &page->document->node; node != NULL; node = dom_shadow_following(node, &page->document->node)) {
		found = dom_element_is(node, DOM_NS_HTML, DOM_TAG_MARQUEE);
		if (found)
			marquee_step(page, (struct dom_element *)node, now, &moving);
	}

	/* Reports whether the next frame has something to move. */
	return moving;
}

/* Moves one marquee's content to its place at a time; moving is set when it has a way left to go. */
static void
marquee_step(
	struct page *page,
	struct dom_element *element,
	double now,
	int *moving)
{
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit right;
	layout_unit bottom;
	double zoom;
	double place;
	double x;
	double y;
	int upright;
	int backward;

	/* One that is not drawn waits, and starts when it is. */
	box = page_first_box(page, &element->node);
	if (box == NULL || box->kind != LAYOUT_BLOCK)
		return;

	/* Its time starts with its first step; one stopped stays where it is. */
	if (element->marquee_state == DOM_MARQUEE_WAITING) {
		element->marquee_state = DOM_MARQUEE_RUNNING;
		element->marquee_time = now;
	}
	if (element->marquee_state == DOM_MARQUEE_STOPPED)
		return;

	/* The axis and the way along it. */
	backward = marquee_word(element, "direction", "down");
	upright = backward || marquee_word(element, "direction", "up");
	if (!upright)
		backward = marquee_word(element, "direction", "right");

	/* The room it moves in and its content, in CSS pixels. */
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	left = INT32_MAX;
	top = INT32_MAX;
	right = INT32_MIN;
	bottom = INT32_MIN;
	layout_scroll_flow(box, &left, &top, &right, &bottom);
	if (left > right || top > bottom)
		return;
	x = 0.0;
	y = 0.0;
	if (upright) {
		place = marquee_place(element, now - element->marquee_time, (double)layout_to_px(box->height) / zoom,
		    (double)layout_to_px(bottom - top) / zoom, backward, moving);
		y = -place;
	} else {
		place = marquee_place(element, now - element->marquee_time, (double)layout_to_px(box->width) / zoom,
		    (double)layout_to_px(right - left) / zoom, backward, moving);
		x = -place;
	}

	/* Where it is already needs no new layout. */
	if (x == element->scroll_x && y == element->scroll_y)
		return;
	element->scroll_x = x;
	element->scroll_y = y;
	dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
}

/*
 * Finds how far from its place a marquee's content is after a time (milliseconds), in a room and with a content of the
 * sizes given (backward: to the right or down); moving is set unless it has come to its end.
 */
static double
marquee_place(
	const struct dom_element *element,
	double elapsed,
	double room,
	double content,
	int backward,
	int *moving)
{
	double from;
	double to;
	double amount;
	double delay;
	double loops;
	double rounds;
	double part;
	double swap;
	int alternate;
	int slide;
	int exact;

	/* The way: through the room; to the near end only; or between the two ends of the room, or of a longer content. */
	alternate = marquee_word(element, "behavior", "alternate");
	slide = marquee_word(element, "behavior", "slide");
	from = room;
	to = -content;
	if (slide)
		to = 0.0;
	if (alternate) {
		from = content < room ? room - content : 0.0;
		to = content < room ? 0.0 : room - content;
	}
	if (backward && slide) {
		from = -content;
		to = room - content;
	} else if (backward) {
		swap = from;
		from = to;
		to = swap;
	}

	/* The speed: a way every so many milliseconds; one that has none stays in its place. */
	amount = marquee_number(element, "scrollamount", MARQUEE_AMOUNT);
	delay = marquee_number(element, "scrolldelay", MARQUEE_DELAY);
	exact = dom_attribute_ascii(element, "truespeed") != NULL;
	if (!exact && delay < MARQUEE_DELAY_LEAST)
		delay = MARQUEE_DELAY;
	if (amount == 0.0 || from == to)
		return 0.0;

	/* The rounds behind it; a slide has one unless loop says so, and the last round ends at its end. */
	rounds = 0.0;
	if (delay > 0.0)
		rounds = elapsed * amount / (delay * fabs(to - from));
	loops = marquee_number(element, "loop", slide ? 1.0 : 0.0);
	if (loops > 0.0 && rounds >= loops) {
		if (alternate && fmod(loops, 2.0) == 0.0)
			return from;
		return to;
	}
	*moving = 1;

	/* Where the round has come to; every other one of an alternate marquee goes back. */
	part = rounds - floor(rounds);
	if (alternate && fmod(floor(rounds), 2.0) == 1.0)
		part = 1.0 - part;

	/* Succeeded: the distance from its place. */
	return from + (to - from) * part;
}

/* Reads an attribute's number, or what it is otherwise: without the attribute, without a digit, or negative. */
static double
marquee_number(
	const struct dom_element *element,
	const char *name,
	double otherwise)
{
	const struct vm_string *text;
	size_t index;
	uint16_t unit;
	long number;
	int digits;

	/* The digits after the leading spaces and a plus sign. */
	text = dom_attribute_ascii(element, name);
	if (text == NULL)
		return otherwise;
	number = 0;
	digits = 0;
	for (index = 0; index < text->length; index++) {
		unit = vm_string_at(text, index);
		if (!digits && (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r' || unit == '+'))
			continue;
		if (unit < '0' || unit > '9')
			break;
		digits = 1;
		if (number < MARQUEE_NUMBER_MOST)
			number = number * 10 + (unit - '0');
	}
	if (!digits)
		return otherwise;

	/* Succeeded: the number. */
	return (double)number;
}

/* Tells whether an attribute is a word, in any case. */
static int
marquee_word(
	const struct dom_element *element,
	const char *name,
	const char *word)
{
	const struct vm_string *text;
	size_t index;
	uint16_t unit;

	/* Each letter, in lower case. */
	text = dom_attribute_ascii(element, name);
	if (text == NULL)
		return 0;
	for (index = 0; index < text->length; index++) {
		unit = vm_string_at(text, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (word[index] == '\0' || unit != (uint16_t)word[index])
			return 0;
	}

	/* Succeeded: the word has no more letters either. */
	return word[index] == '\0';
}

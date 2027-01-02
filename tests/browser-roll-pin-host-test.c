/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the drawing moves the content of one scroller of a page by its
 * pins as painting the page again would draw it (layout/roll.c).  Each case is
 * painted with the scroller scrolled to y0 and the page to d0, drawn with the
 * scroller at y1 and the page at d1, and compared pixel for pixel with the
 * page laid out and painted again at y1 and d1.
 *
 *   browser-roll-pin-host-test <font.ttf>
 *
 * Run from the repository's root by tests/browser-roll-pin-host-test.sh.
 * Prints one line per case and a summary; the last line is PASS or FAIL.
 */

#include "base/base.h"
#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "paint/paint.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_WIDTH	800
#define TEST_HEIGHT	600

/* The room of a page's source. */
#define TEST_SOURCE	65536

/* The fewest pixels the old picture is to differ by, so that a case that moves nothing does not pass. */
#define TEST_MOVED_PIXELS	1000U

/* The fewest items the content of the scroller is to have. */
#define TEST_ROLL_ITEMS		5U

/* What the content of a case's scroller is made of. */
enum roll_shape {
	SHAPE_PLAIN,
	SHAPE_STICKY_SECTIONS,
	SHAPE_STICKY_BOTTOM,
	SHAPE_ROUND,
	SHAPE_ROUND_IN,
	SHAPE_INNER,
	SHAPE_FIXED_IN,
	SHAPE_ESCAPE,
	SHAPE_FRAME_FIXED,
	SHAPE_FRAME_STICKY,
	SHAPE_LAYERS,
	SHAPE_LINES,
	SHAPE_REVERSE,
	SHAPE_NESTED,
	/* A sticky box that is a child of the scroller itself, in a scroller low enough for its limits to be reached. */
	SHAPE_DIRECT_TOP,
	SHAPE_DIRECT_BOTTOM,
	/* Sticky sections after a box whose height is changed between two layouts. */
	SHAPE_GROWN,
	/* A top and a bottom sticky box among the rows, children of the scroller itself. */
	SHAPE_OWN
};

/* What a case is checked by: its pictures, a count of differing pixels that is only told, or the refusal flags. */
enum roll_check {
	CHECK_PICTURES,
	CHECK_COUNT,
	CHECK_NESTED
};

/* One case: the scroller's place at painting (y0) and at drawing (y1), and the page's (d0, d1), in CSS pixels. */
struct roll_case {
	const char *name;
	enum roll_shape shape;
	double y0;
	double y1;
	double d0;
	double d1;
	enum roll_check check;
};

static const struct roll_case roll_cases[] = {
	{ "plain 0-40", SHAPE_PLAIN, 0.0, 40.0, 0.0, 0.0, CHECK_PICTURES },
	{ "plain 100-300", SHAPE_PLAIN, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "plain 300-120", SHAPE_PLAIN, 300.0, 120.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-top 100-300", SHAPE_STICKY_SECTIONS, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-top 300-120", SHAPE_STICKY_SECTIONS, 300.0, 120.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-end 300-500", SHAPE_STICKY_SECTIONS, 300.0, 500.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-bottom 100-300", SHAPE_STICKY_BOTTOM, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-bottom 2000-1800", SHAPE_STICKY_BOTTOM, 2000.0, 1800.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-direct 200-420", SHAPE_DIRECT_TOP, 200.0, 420.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-bottom-direct 2000-1800", SHAPE_DIRECT_BOTTOM, 2000.0, 1800.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-own 0-150", SHAPE_OWN, 0.0, 150.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-own 100-300", SHAPE_OWN, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "sticky-own 2000-1800", SHAPE_OWN, 2000.0, 1800.0, 0.0, 0.0, CHECK_PICTURES },
	{ "round", SHAPE_ROUND, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "round-in", SHAPE_ROUND_IN, 0.0, 150.0, 0.0, 0.0, CHECK_PICTURES },
	{ "inner", SHAPE_INNER, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "fixed-in", SHAPE_FIXED_IN, 0.0, 150.0, 0.0, 0.0, CHECK_PICTURES },
	{ "escape", SHAPE_ESCAPE, 0.0, 150.0, 0.0, 0.0, CHECK_PICTURES },
	{ "frame-fixed", SHAPE_FRAME_FIXED, 100.0, 300.0, 0.0, 120.0, CHECK_PICTURES },
	{ "frame-sticky", SHAPE_FRAME_STICKY, 100.0, 300.0, 0.0, 300.0, CHECK_PICTURES },
	{ "layers", SHAPE_LAYERS, 100.0, 300.0, 0.0, 0.0, CHECK_PICTURES },
	{ "lines", SHAPE_LINES, 0.0, 200.0, 0.0, 0.0, CHECK_PICTURES },
	{ "reverse", SHAPE_REVERSE, 0.0, -200.0, 0.0, 0.0, CHECK_PICTURES },
	{ "half", SHAPE_PLAIN, 10.5, 110.5, 0.0, 0.0, CHECK_PICTURES },
	{ "frac", SHAPE_PLAIN, 10.0, 110.3, 0.0, 0.0, CHECK_COUNT },
	{ "nested", SHAPE_NESTED, 0.0, 100.0, 0.0, 0.0, CHECK_NESTED }
};

/* A page's source being written. */
struct roll_source {
	char text[TEST_SOURCE];
	size_t length;
};

/* The font the pages are laid out with. */
static const char *roll_font;

static void source_add(struct roll_source *source, const char *format, ...);
static void source_row(struct roll_source *source, int index, const char *style, const char *inside);
static void source_content(struct roll_source *source, enum roll_shape shape);
static void source_page(struct roll_source *source, enum roll_shape shape);
static int page_make(const struct roll_source *source, struct page **out);
static int page_scrolled(struct page *page, enum roll_shape shape, double y, double d);
static int page_roll(struct page *page, int rolled, unsigned flags);
static int list_draw(struct page *page, const struct paint_list *list, double scroll, const double *roll, struct paint_bitmap *bitmap);
static size_t pictures_differ(const struct paint_bitmap *first, const struct paint_bitmap *second);
static size_t list_roll_items(const struct paint_list *list);
static int case_run(const struct roll_case *test);
static int case_refusal(void);
static int page_restyle(struct page *page, const char *style);
static int page_repaint_head(struct page *page, const struct paint_list *list);
static int case_regions(void);

/* Adds formatted text to a page's source. */
static void
source_add(
	struct roll_source *source,
	const char *format,
	...)
{
	va_list arguments;
	int written;

	va_start(arguments, format);
	written = vsnprintf(source->text + source->length, sizeof(source->text) - source->length, format, arguments);
	va_end(arguments);
	if (written < 0 || (size_t)written >= sizeof(source->text) - source->length) {
		fprintf(stderr, "FAIL: the page's source does not fit\n");
		exit(1);
	}
	source->length += (size_t)written;
}

/* Adds one row of 40 px in a color of its own, with more style and content. */
static void
source_row(
	struct roll_source *source,
	int index,
	const char *style,
	const char *inside)
{
	source_add(source, "<div style=\"height:40px;flex:none;background:#%02x%02x%02x;%s\">row %d%s</div>",
	    40 + (index * 53) % 200, 40 + (index * 97) % 200, 40 + (index * 31) % 200, style, index, inside);
}

/* Adds the content of the scroller of a case. */
static void
source_content(
	struct roll_source *source,
	enum roll_shape shape)
{
	int index;
	int inner;
	int sections;

	/* Lines of text only, with no box around them. */
	if (shape == SHAPE_LINES) {
		for (index = 0; index < 60; index++)
			source_add(source, "line %d of the text the scroller holds itself<br>", index);
		return;
	}

	/* A sticky box that holds another one before the rows. */
	if (shape == SHAPE_NESTED)
		source_add(source, "<div style=\"position:sticky;top:0;height:100px;background:#333\">"
		    "<div style=\"position:sticky;top:5px;height:20px;background:#f00\"></div></div>");

	/* A box that sticks to the scroller's top, a child of the scroller itself. */
	if (shape == SHAPE_DIRECT_TOP)
		source_add(source, "<div style=\"position:sticky;top:0;height:30px;background:#000;color:#fff\">head</div>");

	/* A box above everything whose height may be changed. */
	if (shape == SHAPE_GROWN)
		source_add(source, "<div id=\"grow\" style=\"height:10px\"></div>");

	/* The rows, one to a place, with what the case puts among them. */
	sections = shape == SHAPE_STICKY_SECTIONS || shape == SHAPE_GROWN;
	for (index = 0; index < 60; index++) {
		if (sections && index % 10 == 0) {
			if (index != 0)
				source_add(source, "</section>");
			source_add(source, "<section><div id=\"head%d\" style=\"position:sticky;top:0;height:30px;background:#000;color:#fff\">head %d</div>",
			    index / 10, index / 10);
		}
		if (shape == SHAPE_OWN && index == 2)
			source_add(source, "<div style=\"position:sticky;top:0;height:30px;background:#000;color:#fff\">own top</div>");
		if (shape == SHAPE_OWN && index == 52)
			source_add(source, "<div style=\"position:sticky;bottom:0;height:30px;background:#840;color:#fff\">own bottom</div>");
		if (shape == SHAPE_LAYERS && index == 9)
			source_add(source, "<div style=\"opacity:.5\">");
		if (shape == SHAPE_LAYERS && index == 13)
			source_add(source, "</div>");

		if (shape == SHAPE_ROUND_IN && index == 5) {
			source_add(source, "<div style=\"overflow:hidden;border-radius:12px\">");
			source_row(source, index, "", "");
			source_add(source, "</div>");
		} else if (shape == SHAPE_INNER && index == 6) {
			source_add(source, "<div id=\"i\" style=\"height:150px;overflow:auto;background:#cfc\">"
			    "<div style=\"position:sticky;top:0;height:20px;background:#060;color:#fff\">inner head</div>");
			for (inner = 0; inner < 20; inner++)
				source_row(source, inner + 100, "", "");
			source_add(source, "</div>");
		} else if (shape == SHAPE_FIXED_IN && index == 3) {
			source_row(source, index, "", "<div style=\"position:fixed;left:600px;top:10px;width:100px;height:30px;background:#f80\">fixed</div>");
		} else if (shape == SHAPE_ESCAPE && index == 3) {
			source_row(source, index, "", "<div style=\"position:absolute;left:500px;top:20px;width:100px;height:30px;background:#f80\">escape</div>");
		} else if (shape == SHAPE_LAYERS && index >= 4 && index <= 8) {
			source_row(source, index, "position:relative;z-index:1", "");
		} else {
			source_row(source, index, "", "");
		}
	}
	if (sections)
		source_add(source, "</section>");

	/* A box that stays at the bottom of the scroller. */
	if (shape == SHAPE_STICKY_BOTTOM || shape == SHAPE_DIRECT_BOTTOM)
		source_add(source, "<div style=\"position:sticky;bottom:10px;height:50px;background:#840;color:#fff\">bottom</div>");
}

/* Writes the whole source of a case's page. */
static void
source_page(
	struct roll_source *source,
	enum roll_shape shape)
{
	const char *position;
	const char *extra;
	int height;

	source->length = 0;
	source->text[0] = '\0';
	source_add(source, "<!DOCTYPE html><style>body{margin:0;font:16px/20px sans-serif}section{margin:0}</style><body>");

	/* What stands around the scroller. */
	if (shape == SHAPE_ESCAPE)
		source_add(source, "<div style=\"position:relative;margin:40px 0 0 50px;width:700px;height:320px\">");
	if (shape == SHAPE_FRAME_FIXED)
		source_add(source, "<div style=\"position:fixed;left:0;top:20px;width:500px;height:400px;background:#ddd\">");
	if (shape == SHAPE_FRAME_STICKY)
		source_add(source, "<div style=\"height:100px;background:#abc\"></div>"
		    "<div style=\"position:sticky;top:10px;width:500px;height:400px;background:#ddd\">");

	/* The scroller itself. */
	position = shape == SHAPE_ESCAPE ? "" : "position:absolute;left:50px;top:40px;";
	extra = "";
	if (shape == SHAPE_ROUND)
		extra = "border-radius:20px;box-shadow:0 0 12px #000;";
	if (shape == SHAPE_REVERSE)
		extra = "display:flex;flex-direction:column-reverse;";
	/* The scroll stays where it is while content above grows, so that only the sticky boxes' places change. */
	if (shape == SHAPE_GROWN)
		extra = "overflow-anchor:none;";
	height = 300;
	if (shape == SHAPE_DIRECT_TOP || shape == SHAPE_DIRECT_BOTTOM)
		height = 200;
	source_add(source, "<div id=\"s\" style=\"%swidth:400px;height:%dpx;overflow:auto;border:4px solid #333;background:#eef;%s\">", position, height, extra);
	source_content(source, shape);
	source_add(source, "</div>");

	/* What closes around it, and the rest of a document that scrolls. */
	if (shape == SHAPE_ESCAPE || shape == SHAPE_FRAME_FIXED || shape == SHAPE_FRAME_STICKY)
		source_add(source, "</div>");
	if (shape == SHAPE_FRAME_FIXED || shape == SHAPE_FRAME_STICKY)
		source_add(source, "<div style=\"height:3000px\"></div>");
}

/* Makes a page of a source, laid out once; returns 0 or the error. */
static int
page_make(
	const struct roll_source *source,
	struct page **out)
{
	struct text_font_paths paths;
	struct page *page;
	int error;

	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0)
		return error;
	memset(&paths, 0, sizeof(paths));
	paths.sans = roll_font;
	paths.mono = roll_font;
	paths.fallback = roll_font;
	error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)source->text, source->length);
	if (error == 0)
		error = page_layout(page, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0) {
		page_destroy(page);
		return error;
	}
	*out = page;
	return 0;
}

/* Scrolls the scroller (and an inner one) and the page, and lays the page out. */
static int
page_scrolled(
	struct page *page,
	enum roll_shape shape,
	double y,
	double d)
{
	struct dom_element *element;
	int error;

	if (shape == SHAPE_INNER) {
		error = dom_document_first_id(page->document, "i", &element);
		if (error != 0 || element == NULL)
			return -1;
		element->scroll_y = 60.0;
		dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	}
	error = dom_document_first_id(page->document, "s", &element);
	if (error != 0 || element == NULL)
		return -1;
	element->scroll_y = y;
	page->scroll_y = d;
	dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	return page_layout(page, TEST_WIDTH, TEST_HEIGHT);
}

/* Makes the scroller the one the drawing may move (or none), with the reasons it may not. */
static int
page_roll(
	struct page *page,
	int rolled,
	unsigned flags)
{
	struct dom_element *element;
	const struct layout_box *box;
	int error;

	box = NULL;
	if (rolled) {
		error = dom_document_first_id(page->document, "s", &element);
		if (error != 0 || element == NULL)
			return -1;
		box = layout_box_of(&page->layout, &element->node);
		if (box == NULL)
			return -1;
	}
	return layout_roll_apply(&page->layout, box, flags);
}

/* Draws a list with the CPU at a scroll of the page, with the scroller at *roll when roll is not NULL. */
static int
list_draw(
	struct page *page,
	const struct paint_list *list,
	double scroll,
	const double *roll,
	struct paint_bitmap *bitmap)
{
	struct paint_scroll at;

	memset(&at, 0, sizeof(at));
	at.scroll_y = layout_place_from_px((float)scroll);
	at.pin_scroll = at.scroll_y;
	at.pins = list->pins;
	at.pin_count = list->pin_count;
	if (roll != NULL) {
		at.roll_y = layout_place_from_px((float)*roll);
		at.roll_set = 1;
	}
	return paint_software_at(list, &page->text, &at, bitmap, NULL);
}

/* Counts the pixels two pictures differ by. */
static size_t
pictures_differ(
	const struct paint_bitmap *first,
	const struct paint_bitmap *second)
{
	size_t index;
	size_t count;
	size_t differ;

	count = (size_t)first->width * (size_t)first->height;
	differ = 0;
	for (index = 0; index < count; index++) {
		if (first->pixels[index] != second->pixels[index])
			differ++;
	}
	return differ;
}

/* Counts the items of a list that the content's pin holds. */
static size_t
list_roll_items(
	const struct paint_list *list)
{
	const struct paint_item *item;
	size_t index;
	size_t count;

	count = 0;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (list->roll != 0U && item->pin == list->roll)
			count++;
	}
	return count;
}

/* Runs one case; returns 0 when it passes. */
static int
case_run(
	const struct roll_case *test)
{
	static struct roll_source source;
	struct page *page;
	struct paint_list plain;
	struct paint_list rolled;
	struct paint_list again;
	struct paint_bitmap reference;
	struct paint_bitmap unrolled;
	struct paint_bitmap moved;
	struct paint_bitmap stale;
	struct paint_bitmap repainted;
	size_t items;
	size_t differ;
	size_t change;
	unsigned flags;
	int failed;
	int error;

	source_page(&source, test->shape);
	page = NULL;
	error = page_make(&source, &page);
	if (error != 0) {
		printf("%s: FAIL: the page is not made: %d\n", test->name, error);
		return 1;
	}
	error = paint_bitmap_create(&reference, TEST_WIDTH, TEST_HEIGHT);
	if (error == 0)
		error = paint_bitmap_create(&unrolled, TEST_WIDTH, TEST_HEIGHT);
	if (error == 0)
		error = paint_bitmap_create(&moved, TEST_WIDTH, TEST_HEIGHT);
	if (error == 0)
		error = paint_bitmap_create(&stale, TEST_WIDTH, TEST_HEIGHT);
	if (error == 0)
		error = paint_bitmap_create(&repainted, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0) {
		printf("%s: FAIL: no bitmap\n", test->name);
		page_destroy(page);
		return 1;
	}

	/* Painted at y0 without a roll: what the list of the roll is to draw when nothing moved it. */
	error = page_scrolled(page, test->shape, test->y0, test->d0);
	if (error == 0)
		error = page_roll(page, 0, 0);
	if (error == 0)
		error = paint_build(&plain, &page->layout);
	if (error == 0) {
		error = list_draw(page, &plain, test->d0, NULL, &reference);
		paint_release(&plain);
	}

	/* The same layout with the scroller rolled. */
	if (error == 0)
		error = page_roll(page, 1, 0);
	if (error == 0)
		error = paint_build(&rolled, &page->layout);
	if (error != 0) {
		printf("%s: FAIL: the list is not made: %d\n", test->name, error);
		page_destroy(page);
		return 1;
	}
	flags = page->layout.roll_flags;
	items = list_roll_items(&rolled);
	error = list_draw(page, &rolled, test->d0, NULL, &unrolled);
	if (error == 0)
		error = list_draw(page, &rolled, test->d1, &test->y1, &moved);
	if (error == 0)
		error = list_draw(page, &rolled, test->d1, NULL, &stale);
	paint_release(&rolled);

	/* Painted again at y1. */
	if (error == 0)
		error = page_scrolled(page, test->shape, test->y1, test->d1);
	if (error == 0)
		error = page_roll(page, 0, 0);
	if (error == 0)
		error = paint_build(&again, &page->layout);
	if (error == 0) {
		error = list_draw(page, &again, test->d1, NULL, &repainted);
		paint_release(&again);
	}
	if (error != 0) {
		printf("%s: FAIL: not drawn: %d\n", test->name, error);
		page_destroy(page);
		return 1;
	}

	/* What the case is checked by. */
	failed = 0;
	differ = pictures_differ(&moved, &repainted);
	change = pictures_differ(&stale, &repainted);
	if (test->check == CHECK_NESTED) {
		if ((flags & LAYOUT_ROLL_NESTED) == 0U) {
			printf("%s: FAIL: the flags are 0x%x\n", test->name, flags);
			failed = 1;
		}
	} else {
		if (flags != 0U) {
			printf("%s: FAIL: the flags are 0x%x\n", test->name, flags);
			failed = 1;
		}
		if (pictures_differ(&unrolled, &reference) != 0) {
			printf("%s: FAIL: the list of the roll draws otherwise where it was painted\n", test->name);
			failed = 1;
		}
		if (change < TEST_MOVED_PIXELS) {
			printf("%s: FAIL: only %zu pixels differ without moving\n", test->name, change);
			failed = 1;
		}
		if (items < TEST_ROLL_ITEMS) {
			printf("%s: FAIL: only %zu items are the content's\n", test->name, items);
			failed = 1;
		}
		if (test->check == CHECK_COUNT) {
			printf("%s: %zu pixels differ (not checked)\n", test->name, differ);
		} else if (differ != 0) {
			printf("%s: FAIL: %zu pixels differ from painting again\n", test->name, differ);
			failed = 1;
		}
	}
	if (!failed)
		printf("%s: ok\n", test->name);

	paint_bitmap_release(&reference);
	paint_bitmap_release(&unrolled);
	paint_bitmap_release(&moved);
	paint_bitmap_release(&stale);
	paint_bitmap_release(&repainted);
	page_destroy(page);
	return failed;
}

/* A refused scroller leaves the list without a roll and tells why. */
static int
case_refusal(void)
{
	static struct roll_source source;
	struct page *page;
	struct paint_list list;
	int failed;
	int error;

	source_page(&source, SHAPE_PLAIN);
	page = NULL;
	error = page_make(&source, &page);
	if (error == 0)
		error = page_scrolled(page, SHAPE_PLAIN, 100.0, 0.0);
	if (error == 0)
		error = page_roll(page, 1, LAYOUT_ROLL_NESTED);
	if (error == 0)
		error = paint_build(&list, &page->layout);
	if (error != 0) {
		printf("refused: FAIL: %d\n", error);
		if (page != NULL)
			page_destroy(page);
		return 1;
	}
	failed = 0;
	if (list.roll != 0U || list.roll_flags != LAYOUT_ROLL_NESTED) {
		printf("refused: FAIL: roll %u flags 0x%x\n", list.roll, list.roll_flags);
		failed = 1;
	}
	if (!failed)
		printf("refused: ok\n");
	paint_release(&list);
	page_destroy(page);
	return failed;
}

/* Gives the box above the sections a style and lays the page out again, with the scroller rolled. */
static int
page_restyle(
	struct page *page,
	const char *style)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	int error;

	error = dom_document_first_id(page->document, "grow", &element);
	if (error != 0 || element == NULL)
		return -1;

	/* Atoms stay while the heap does not collect, which nothing here lets it do. */
	name = vm_atom_from_ascii(page->heap, "style");
	value = vm_atom_from_ascii(page->heap, style);
	if (name == NULL || value == NULL)
		return -1;
	error = dom_element_set_attribute(element, name, value);
	if (error != 0)
		return error;
	error = page_layout(page, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return error;
	return page_roll(page, 1, 0);
}

/* Paints again the run of the second section's head into a region of a list; returns what paint_regions_make says. */
static int
page_repaint_head(
	struct page *page,
	const struct paint_list *list)
{
	struct dom_element *element;
	const struct layout_box *box;
	struct paint_region **region;
	struct wb_vector regions;
	size_t index;
	int error;

	error = dom_document_first_id(page->document, "head1", &element);
	if (error != 0 || element == NULL)
		return -1;
	box = layout_box_of(&page->layout, &element->node);
	if (box == NULL)
		return -1;
	wb_vector_init(&regions, sizeof(struct paint_region *));
	error = paint_regions_make(list, &page->layout, &box, 1U, &regions);
	if (error == 0 && regions.count == 0)
		error = -1;
	for (index = 0; index < regions.count; index++) {
		region = wb_vector_at(&regions, index);
		paint_region_release(*region);
	}
	wb_vector_release(&regions);
	return error;
}

/*
 * A run is painted again into a list with a roll while the roll's pins are as
 * the list has them, and the whole list is painted when a sticky box of the
 * scroller moved in the content.
 */
static int
case_regions(void)
{
	static struct roll_source source;
	struct page *page;
	struct paint_list list;
	int same;
	int moved;
	int error;

	source_page(&source, SHAPE_GROWN);
	page = NULL;
	error = page_make(&source, &page);
	if (error == 0)
		error = page_scrolled(page, SHAPE_GROWN, 100.0, 0.0);
	if (error == 0)
		error = page_roll(page, 1, 0);
	if (error == 0)
		error = paint_build(&list, &page->layout);
	if (error != 0) {
		printf("regions: FAIL: %d\n", error);
		if (page != NULL)
			page_destroy(page);
		return 1;
	}

	/* A change that moves nothing is painted apart. */
	same = page_restyle(page, "height:10px;background:#f00");
	if (same == 0)
		same = page_repaint_head(page, &list);

	/* A box above that grows moves the sticky boxes in the content. */
	moved = page_restyle(page, "height:50px;background:#f00");
	if (moved == 0)
		moved = page_repaint_head(page, &list);

	paint_release(&list);
	page_destroy(page);
	if (same != 0 || moved != EAGAIN) {
		printf("regions: FAIL: unmoved %d moved %d\n", same, moved);
		return 1;
	}
	printf("regions: ok\n");
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	size_t index;
	size_t count;
	unsigned failures;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <font.ttf>\n", argv[0]);
		return 1;
	}
	roll_font = argv[1];
	failures = 0;
	count = sizeof(roll_cases) / sizeof(roll_cases[0]);
	for (index = 0; index < count; index++)
		failures += (unsigned)case_run(&roll_cases[index]);
	failures += (unsigned)case_refusal();
	failures += (unsigned)case_regions();

	printf("browser-roll-pin-host-test: %zu cases, %u failed\n", count + 2U, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

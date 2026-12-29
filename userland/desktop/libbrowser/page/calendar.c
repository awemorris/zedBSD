/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calendar of a date or time input: the screen a picker (page/picker.c)
 * shows below the input, and what the keys, the pointer, a finger and the
 * wheel do in it.
 *
 * It shows the days of a month (date, date and time, week), the months of a
 * year (month, and the way to another month), some years (the way to another
 * year), and the columns of a time.  Which days can be chosen follows min,
 * max and step, worked out once for the month shown.  Moving the highlight
 * with the keys writes the value, with input; choosing writes it and closes,
 * and change follows when the value is another one than the one it opened
 * with; Escape puts that one back.  Looking through the months with the
 * pointer changes only what is shown.
 *
 * The painting (paint/list.c) draws the cells the last page_paint made here,
 * and a press is matched against the same cells.
 */

#include "page/page.h"
#include "base/os-time.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A day in milliseconds, and the first and last days a date input holds (0001-01-01 and 275760-09-13). */
#define CALENDAR_DAY_MS		86400000.0
#define CALENDAR_FIRST_DAY	(-719162.0)
#define CALENDAR_LAST_DAY	100000000.0

/* The first and last years, and the last month of the last, counted as year * 12 + month - 1. */
#define CALENDAR_YEAR_FIRST	1
#define CALENDAR_YEAR_LAST	275760
#define CALENDAR_MONTH_FIRST	(CALENDAR_YEAR_FIRST * 12L)
#define CALENDAR_MONTH_LAST	(CALENDAR_YEAR_LAST * 12L + 8L)

/* How far the keys look for a day, a month or a year that can be chosen. */
#define CALENDAR_SEARCH		400

/* The years one screen of years holds. */
#define CALENDAR_YEARS_SHOWN	24

/* Turns of the wheel closer together than this (ms) are one turn. */
#define CALENDAR_WHEEL_MS	200.0

/* A finger moved this far is no longer a press; across this far it turns the month (pixels). */
#define CALENDAR_TOUCH_SLOP	10.0
#define CALENDAR_SWIPE		40.0

/* The sizes (CSS pixels): the frame, the room inside it, a day's cell and its least height, and the other rows. */
#define CALENDAR_BORDER		1
#define CALENDAR_PAD		8
#define CALENDAR_CELL		36
#define CALENDAR_CELL_HEIGHT	32
#define CALENDAR_CELL_LEAST	24
#define CALENDAR_HEADING	36
#define CALENDAR_WEEKDAYS	24
#define CALENDAR_BOTTOM		36
#define CALENDAR_ARROW		32
#define CALENDAR_WEEK_COLUMN	28
#define CALENDAR_BUTTON		100
#define CALENDAR_STEPPER	24
#define CALENDAR_DIGITS		28
#define CALENDAR_COLUMN		44
#define CALENDAR_COLUMN_GAP	4
#define CALENDAR_FONT		13

static int calendar_type_of(struct dom_element *element);
static struct page_calendar *calendar_current(const struct page *page);
static int calendar_still(const struct page *page, unsigned long serial);
static void calendar_clock(struct page_calendar *calendar);
static double calendar_monday(double day);
static double calendar_unit_day(int type, double day);
static double calendar_month_day(long year, long month);
static long calendar_month_index(long year, long month);
static void calendar_civil_month(double day, long *year, long *month);
static int calendar_day_fits(const struct dom_element *element, int type, double day);
static void calendar_ends(const struct dom_element *element, int type, double *low, double *high);
static double calendar_end_day(int type, double number, int last);
static int calendar_month_fits(const struct dom_element *element, int type, long year, long month);
static int calendar_year_fits(const struct dom_element *element, int type, long year);
static int calendar_search(const struct dom_element *element, int type, double day, double unit, double *found);
static void calendar_load(struct page_calendar *calendar, const struct dom_element *element);
static void calendar_start(struct page_calendar *calendar, const struct dom_element *element);
static void calendar_refresh(struct page *page);
static double calendar_number(const struct page_calendar *calendar);
static int calendar_write(struct page *page);
static void calendar_go(struct page_calendar *calendar, double day);
static void calendar_show_days(struct page_calendar *calendar, const struct dom_element *element);
static int calendar_accept(struct page *page);
static int calendar_cancel(struct page *page);
static int calendar_clear(struct page *page);
static int calendar_today(struct page *page);
static int calendar_turn(struct page *page, long delta, int by_keys);
static int calendar_move(struct page *page, const char *key);
static int calendar_move_days(struct page *page, const char *key);
static int calendar_move_months(struct page *page, const char *key);
static void calendar_move_years(struct page *page, const char *key);
static void calendar_sample(const struct page_calendar *calendar, struct dom_element *element, struct dom_datetime *sample);
static int calendar_step(struct page *page, int part, int direction);
static int calendar_has_part(const struct page_calendar *calendar, struct dom_element *element, int part);
static void calendar_tab(struct page *page, int backward);
static int calendar_activate(struct page *page, const struct page_calendar_hit *hit, int by_keys);
static struct page_calendar_hit calendar_hit_at(const struct page *page, const struct page_pointer *pointer);
static int calendar_same_hit(const struct page_calendar_hit *first, const struct page_calendar_hit *second);
static void calendar_add(struct page_calendar *calendar, struct text_system *text, layout_unit x, layout_unit y, layout_unit width,
    layout_unit height, const struct page_calendar_hit *hit, const char *label, unsigned flags);
static void calendar_add_days(struct page_calendar *calendar, struct text_system *text, layout_unit x, layout_unit y, layout_unit cell,
    layout_unit height, float zoom);
static void calendar_add_months(struct page_calendar *calendar, struct text_system *text, const struct dom_element *element,
    layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static void calendar_add_years(struct page_calendar *calendar, struct text_system *text, const struct dom_element *element,
    layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static void calendar_add_time(struct page_calendar *calendar, struct text_system *text, struct dom_element *element,
    layout_unit x, layout_unit y, layout_unit width, float zoom);
static size_t calendar_units(const char *utf8, uint16_t *units, size_t limit);

/*
 * Opens the calendar of a date or time input, closing another picker first.
 * Nothing opens for another element, or a disabled or read-only one.  The
 * value stays as it is until a key or a press chooses.  Returns 0 or an error
 * number.
 */
int
page_calendar_open(
	struct page *page,
	struct dom_element *element)
{
	/* A date input with suggestions shows those first; their last row opens the calendar. */
	if (element != NULL && page_suggest_date(page, element))
		return 0;
	return page_calendar_show(page, element);
}

/*
 * Opens the calendar of a date or time input, whatever suggestions it has.
 * Returns 0 or an error number.
 */
int
page_calendar_show(
	struct page *page,
	struct dom_element *element)
{
	struct page_calendar *calendar;
	struct dom_datetime *datetime;
	struct dom_datetime_words words;
	int type;
	int connected;
	int error;

	/* It is open already. */
	if (element != NULL && page->picker.owner == element && page->picker.kind == PAGE_PICKER_CALENDAR)
		return 0;

	/* Another picker closes first, whose listeners may change the input. */
	if (page->picker.owner != NULL) {
		if (element != NULL) {
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
			if (error != 0)
				return error;
		}
		error = page_picker_close(page, 0);
		if (element != NULL)
			vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
		if (error != 0 || page->picker.owner != NULL)
			return error;
	}

	/* Only a date or time input a person may use has one. */
	if (element == NULL)
		return 0;
	type = calendar_type_of(element);
	connected = dom_is_connected(&element->node);
	if (type == 0 || !connected)
		return 0;
	if (dom_element_disabled(element) || dom_attribute_ascii(element, "readonly") != NULL)
		return 0;
	datetime = dom_datetime_of(element);
	if (datetime == NULL)
		return 0;

	/* The state; without memory nothing opens. */
	calendar = calloc(1, sizeof(*calendar));
	if (calendar == NULL)
		return 0;
	calendar->type = type;
	calendar->language = datetime->language;
	dom_datetime_words(calendar->language, &words);
	calendar->week_start = type == DOM_INPUT_WEEK ? 1 : words.week_start;
	calendar->wheel_at = -1.0e18;
	wb_units_init(&calendar->opened);
	error = dom_control_value(element, &calendar->opened);
	if (error != 0) {
		page_calendar_free(calendar);
		return 0;
	}
	calendar_clock(calendar);
	calendar_load(calendar, element);

	/* The view and the part the keys start in. */
	calendar->view = PAGE_CALENDAR_DAYS;
	calendar->part = PAGE_CALENDAR_GRID;
	if (type == DOM_INPUT_MONTH)
		calendar->view = PAGE_CALENDAR_MONTHS;
	if (type == DOM_INPUT_TIME) {
		calendar->view = PAGE_CALENDAR_TIMES;
		calendar->part = PAGE_CALENDAR_HOUR;
	}

	/* The next page_paint places it. */
	page->picker.owner = element;
	page->picker.kind = PAGE_PICKER_CALENDAR;
	page->picker.calendar = calendar;
	page->calendar_serial++;
	page->focus_generation++;

	/* Succeeded: the calendar is open. */
	return 0;
}

/* Makes the grid of the month shown: its first day, from the week's start, and which of its days can be chosen. */
void
page_calendar_fill(
	struct page_calendar *calendar,
	const struct dom_element *element)
{
	double first;
	double day;
	long back;
	int index;

	/* The week that holds the first of the month starts the grid. */
	first = calendar_month_day(calendar->year, calendar->month);
	back = (dom_date_weekday(first) - calendar->week_start + 7) % 7;
	calendar->first = first - (double)back;

	/* Each day of the six weeks. */
	for (index = 0; index < PAGE_CALENDAR_GRID_DAYS; index++) {
		day = calendar->first + (double)index;
		calendar->choosable[index] = (unsigned char)calendar_day_fits(element, calendar->type, day);
	}
	calendar->filled = 1;
	calendar->filled_year = calendar->year;
	calendar->filled_month = calendar->month;
}

/* Frees a calendar's state. */
void
page_calendar_free(
	struct page_calendar *calendar)
{
	if (calendar == NULL)
		return;
	wb_units_release(&calendar->opened);
	free(calendar);
}

/* Tells whether the open calendar's input can still have it. */
int
page_calendar_ready(
	const struct page *page)
{
	struct dom_element *element;
	const struct page_calendar *calendar;
	int type;
	int connected;

	element = page->picker.owner;
	calendar = calendar_current(page);
	if (element == NULL || calendar == NULL)
		return 0;

	/* Still in the document, of the same type, and one a person may change. */
	connected = dom_is_connected(&element->node);
	type = calendar_type_of(element);
	if (!connected || type != calendar->type)
		return 0;
	if (dom_element_disabled(element) || dom_attribute_ascii(element, "readonly") != NULL)
		return 0;

	/* Succeeded: it stays open. */
	return 1;
}

/*
 * Makes the cells of the open calendar, sized to the room it has (the days
 * are squeezed to fit), and gives its size.  The cells are placed from its
 * corner.
 */
int
page_calendar_layout(
	struct page *page,
	struct layout_tree *tree,
	const struct css_style *style,
	float zoom,
	layout_unit room,
	layout_unit *width,
	layout_unit *height)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	struct dom_datetime_words words;
	struct page_calendar_hit nothing;
	struct page_calendar_hit hit;
	layout_unit pad;
	layout_unit border;
	layout_unit cell;
	layout_unit grid;
	layout_unit grid_width;
	layout_unit column;
	layout_unit left;
	layout_unit top;
	layout_unit fixed;
	layout_unit time;
	layout_unit bottom;
	char title[64];
	long start;
	unsigned flags;
	int days;
	int clocked;
	int index;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return EINVAL;
	element = page->picker.owner;
	calendar_refresh(page);
	dom_datetime_words(calendar->language, &words);

	/* The system's font, whatever the input's is. */
	text_select_font(tree->text, 0, (float)CALENDAR_FONT * zoom, 400, &calendar->font);
	layout_font_language(style, &calendar->font);

	/* The rows that keep their height, and the height a day has in the room that is left. */
	border = layout_from_px((float)CALENDAR_BORDER * zoom);
	pad = layout_from_px((float)CALENDAR_PAD * zoom);
	column = 0;
	if (calendar->type == DOM_INPUT_WEEK)
		column = layout_from_px((float)CALENDAR_WEEK_COLUMN * zoom);
	grid_width = 7 * layout_from_px((float)CALENDAR_CELL * zoom) + column;
	clocked = calendar->type == DOM_INPUT_TIME || calendar->type == DOM_INPUT_DATETIME_LOCAL;
	time = 0;
	if (clocked)
		time = layout_from_px((float)(2 * CALENDAR_STEPPER + CALENDAR_DIGITS) * zoom);
	bottom = layout_from_px((float)CALENDAR_BOTTOM * zoom);
	days = calendar->type != DOM_INPUT_TIME;
	fixed = 2 * border + 2 * pad + time + bottom;
	cell = 0;
	grid = 0;
	if (days) {
		fixed += layout_from_px((float)(CALENDAR_HEADING + CALENDAR_WEEKDAYS) * zoom);
		cell = layout_from_px((float)CALENDAR_CELL_HEIGHT * zoom);
		if (fixed + 6 * cell > room)
			cell = (room - fixed) / 6;
		if (cell < layout_from_px((float)CALENDAR_CELL_LEAST * zoom))
			cell = layout_from_px((float)CALENDAR_CELL_LEAST * zoom);
		grid = layout_from_px((float)CALENDAR_WEEKDAYS * zoom) + 6 * cell;
	}

	calendar->count = 0;
	nothing.part = PAGE_CALENDAR_NOTHING;
	nothing.index = 0;
	nothing.direction = 0;
	left = border + pad;
	top = border + pad;

	/* The title row: the previous, the month or years, and the next. */
	if (days) {
		start = (calendar->year - 1) / CALENDAR_YEARS_SHOWN * CALENDAR_YEARS_SHOWN + 1;
		if (calendar->view == PAGE_CALENDAR_DAYS)
			dom_datetime_month_title(calendar->language, calendar->year, (int)calendar->month, title, sizeof(title));
		else if (calendar->view == PAGE_CALENDAR_MONTHS)
			snprintf(title, sizeof(title), "%ld", calendar->year);
		else
			snprintf(title, sizeof(title), "%ld \xe2\x80\x93 %ld", start, start + CALENDAR_YEARS_SHOWN - 1);
		hit = nothing;
		hit.part = PAGE_CALENDAR_PREVIOUS;
		calendar_add(calendar, tree->text, left, top, layout_from_px((float)CALENDAR_ARROW * zoom),
		    layout_from_px((float)CALENDAR_HEADING * zoom), &hit, "\xe2\x80\xb9", 0U);
		hit.part = PAGE_CALENDAR_HEADING;
		calendar_add(calendar, tree->text, left + layout_from_px((float)CALENDAR_ARROW * zoom), top,
		    grid_width - 2 * layout_from_px((float)CALENDAR_ARROW * zoom), layout_from_px((float)CALENDAR_HEADING * zoom), &hit, title, 0U);
		hit.part = PAGE_CALENDAR_NEXT;
		calendar_add(calendar, tree->text, left + grid_width - layout_from_px((float)CALENDAR_ARROW * zoom), top,
		    layout_from_px((float)CALENDAR_ARROW * zoom), layout_from_px((float)CALENDAR_HEADING * zoom), &hit, "\xe2\x80\xba", 0U);
		top += layout_from_px((float)CALENDAR_HEADING * zoom);
	}

	/* The grid: days under their weekdays, or months or years in their place. */
	if (days && calendar->view == PAGE_CALENDAR_DAYS) {
		for (index = 0; index < 7; index++) {
			calendar_add(calendar, tree->text, left + column + (layout_unit)index * layout_from_px((float)CALENDAR_CELL * zoom), top,
			    layout_from_px((float)CALENDAR_CELL * zoom), layout_from_px((float)CALENDAR_WEEKDAYS * zoom), &nothing,
			    words.weekdays[(calendar->week_start + index) % 7], PAINT_CALENDAR_DIM);
		}
		calendar_add_days(calendar, tree->text, left, top + layout_from_px((float)CALENDAR_WEEKDAYS * zoom),
		    layout_from_px((float)CALENDAR_CELL * zoom), cell, zoom);
	} else if (days && calendar->view == PAGE_CALENDAR_MONTHS) {
		calendar_add_months(calendar, tree->text, element, left, top, grid_width / 4, grid / 3);
	} else if (days) {
		calendar_add_years(calendar, tree->text, element, left, top, grid_width / 4, grid / 6);
	}
	if (days)
		top += grid;

	/* The time's columns. */
	if (clocked)
		calendar_add_time(calendar, tree->text, element, left, top, grid_width, zoom);
	top += time;

	/* Clear, and today (or now). */
	hit = nothing;
	hit.part = PAGE_CALENDAR_CLEAR;
	calendar_add(calendar, tree->text, left, top, layout_from_px((float)CALENDAR_BUTTON * zoom), bottom, &hit, words.clear, 0U);
	hit.part = PAGE_CALENDAR_TODAY;
	flags = 0U;
	if (calendar->type != DOM_INPUT_TIME && !calendar_day_fits(element, calendar->type, calendar_unit_day(calendar->type, calendar->today))) {
		flags = PAINT_CALENDAR_DISABLED;
		hit.part = PAGE_CALENDAR_NOTHING;
	}
	calendar_add(calendar, tree->text, left + grid_width - layout_from_px((float)CALENDAR_BUTTON * zoom), top,
	    layout_from_px((float)CALENDAR_BUTTON * zoom), bottom, &hit, calendar->type == DOM_INPUT_TIME ? words.now : words.today, flags);
	top += bottom;

	*width = grid_width + 2 * pad + 2 * border;
	*height = top + pad + border;

	/* Succeeded: the cells are made. */
	return 0;
}

/*
 * Takes a key while the calendar is open.  The arrows move the highlight (and
 * the value), Enter and Space choose, Escape puts the old value back, and Tab
 * goes round the parts.  Returns 0 or an error number.
 */
int
page_calendar_key(
	struct page *page,
	const char *key,
	unsigned modifiers)
{
	struct page_calendar *calendar;
	struct page_calendar_hit hit;

	/* Keys with Control, Alt or Meta do nothing. */
	calendar = calendar_current(page);
	if (calendar == NULL || (modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;
	calendar_refresh(page);

	if (strcmp(key, "Escape") == 0)
		return calendar_cancel(page);
	if (strcmp(key, "Tab") == 0) {
		calendar_tab(page, (modifiers & BIND_MOD_SHIFT) != 0U);
		return 0;
	}
	if (strcmp(key, "Enter") == 0 || strcmp(key, " ") == 0) {
		hit.part = calendar->part;
		hit.index = 0;
		hit.direction = 0;
		return calendar_activate(page, &hit, 1);
	}

	/* The arrows and the page keys belong to the part the keys are in. */
	return calendar_move(page, key);
}

/* Takes a press of the main button, or of a tap, inside the calendar: the cell under it is held. */
void
page_calendar_press(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_calendar *calendar;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return;
	calendar->press = calendar_hit_at(page, pointer);
	page->focus_generation++;
}

/* Takes the release of that press: on the same cell it does what the cell does.  Returns 0 or an error number. */
int
page_calendar_release(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_calendar *calendar;
	struct page_calendar_hit hit;
	struct page_calendar_hit press;
	int same;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return 0;
	press = calendar->press;
	calendar->press.part = PAGE_CALENDAR_NOTHING;
	page->focus_generation++;
	hit = calendar_hit_at(page, pointer);
	same = calendar_same_hit(&hit, &press);
	if (press.part == PAGE_CALENDAR_NOTHING || !same)
		return 0;

	/* Succeeded: the cell acts. */
	return calendar_activate(page, &hit, 0);
}

/* Shows the cell under a moving pointer (the value does not change). */
void
page_calendar_hover(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_calendar *calendar;
	struct page_calendar_hit hit;
	int same;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return;
	hit = calendar_hit_at(page, pointer);
	same = calendar_same_hit(&hit, &calendar->hover);
	if (same)
		return;
	calendar->hover = hit;
	page->focus_generation++;
}

/*
 * Takes a turn of the wheel over the calendar: over a time column it steps
 * it, elsewhere it turns one month (year, or screen of years) for a run of
 * turns.  Returns 0 or an error number.
 */
int
page_calendar_wheel(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_calendar *calendar;
	struct page_calendar_hit hit;
	double delta;
	double since;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return 0;
	delta = pointer->delta_y;
	if (delta == 0.0)
		delta = pointer->delta_x;
	if (delta == 0.0)
		return 0;
	calendar_refresh(page);
	hit = calendar_hit_at(page, pointer);
	if (hit.part >= PAGE_CALENDAR_HOUR && hit.part <= PAGE_CALENDAR_MERIDIEM) {
		calendar->part = hit.part;
		return calendar_step(page, hit.part, delta > 0.0 ? 1 : -1);
	}

	/* The turns of a run (and its coasting) after the first are dropped. */
	since = page->now - calendar->wheel_at;
	calendar->wheel_at = page->now;
	if (since < CALENDAR_WHEEL_MS)
		return 0;
	return calendar_turn(page, delta > 0.0 ? 1 : -1, 0);
}

/*
 * Takes the finger the picker took: down holds the cell under it, a move of
 * more than a little lets it go, and a finger let go after moving across turns
 * the month.  Returns 0 or an error number.
 */
int
page_calendar_touch(
	struct page *page,
	int kind,
	const struct page_pointer *pointer)
{
	struct page_calendar *calendar;
	double across;
	double down;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return 0;
	if (kind == PAGE_TOUCH_DOWN) {
		calendar->touch_x = (double)pointer->x;
		calendar->touch_y = (double)pointer->y;
		page_calendar_press(page, pointer);
		return 0;
	}
	across = (double)pointer->x - calendar->touch_x;
	down = (double)pointer->y - calendar->touch_y;
	if (kind == PAGE_TOUCH_CANCEL || kind == PAGE_TOUCH_UP || fabs(across) > CALENDAR_TOUCH_SLOP || fabs(down) > CALENDAR_TOUCH_SLOP) {
		calendar->press.part = PAGE_CALENDAR_NOTHING;
		page->focus_generation++;
	}
	if (kind != PAGE_TOUCH_UP || calendar->type == DOM_INPUT_TIME)
		return 0;
	if (fabs(across) < CALENDAR_SWIPE || fabs(across) <= fabs(down))
		return 0;

	/* Across: the next month to the left, the one before to the right. */
	calendar_refresh(page);
	return calendar_turn(page, across < 0.0 ? 1 : -1, 0);
}

/*
 * The default action of mousedown on a date or time input: a finger's tap
 * anywhere in it, or a mouse's press on its indicator, opens the calendar.
 * Returns 0 or an error number.
 */
int
page_calendar_press_default(
	struct page *page,
	const struct page_pointer *pointer,
	struct dom_element *element)
{
	int indicator;
	int error;

	if (calendar_type_of(element) == 0)
		return 0;
	if (pointer->contact == 0U) {
		error = page_datetime_indicator(page, element, pointer, &indicator);
		if (error != 0 || !indicator)
			return error;
	}

	/* Succeeded: it opens. */
	return page_calendar_open(page, element);
}

/* Gives the type of a date or time input, or 0 for another element. */
static int
calendar_type_of(
	struct dom_element *element)
{
	int type;

	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	if (type < DOM_INPUT_DATE || type > DOM_INPUT_DATETIME_LOCAL)
		return 0;

	return type;
}

/* Gives the open calendar, or NULL. */
static struct page_calendar *
calendar_current(
	const struct page *page)
{
	if (page->picker.owner == NULL || page->picker.kind != PAGE_PICKER_CALENDAR)
		return NULL;
	return page->picker.calendar;
}

/* Tells whether the calendar of a serial is still the open one (the page's listeners may have closed it). */
static int
calendar_still(
	const struct page *page,
	unsigned long serial)
{
	const struct page_calendar *calendar;

	calendar = calendar_current(page);
	return calendar != NULL && page->calendar_serial == serial;
}

/* Reads today and the time now, in local time (UTC when the offset cannot be told). */
static void
calendar_clock(
	struct page_calendar *calendar)
{
	int64_t seconds;
	int64_t rest;
	long offset;
	int error;

	seconds = wb_os_wall_ns() / INT64_C(1000000000);
	error = wb_os_local_offset(seconds, &offset);
	if (error != 0)
		offset = 0;
	seconds += offset;
	rest = ((seconds % 86400) + 86400) % 86400;
	calendar->today = (double)((seconds - rest) / 86400);
	calendar->now = (long)(rest / 60) * 60000;
}

/* Gives the Monday of a day's week. */
static double
calendar_monday(
	double day)
{
	return day - (double)((dom_date_weekday(day) + 6) % 7);
}

/* Gives the day that stands for the one a type chooses: a week's Monday, a month's first, else the day. */
static double
calendar_unit_day(
	int type,
	double day)
{
	long year;
	long month;

	if (type == DOM_INPUT_WEEK)
		return calendar_monday(day);
	if (type == DOM_INPUT_MONTH) {
		calendar_civil_month(day, &year, &month);
		return calendar_month_day(year, month);
	}

	return day;
}

/* Gives the first day of a month. */
static double
calendar_month_day(
	long year,
	long month)
{
	return dom_date_days(year, month, 1);
}

/* Counts a month as year * 12 + month - 1. */
static long
calendar_month_index(
	long year,
	long month)
{
	return year * 12L + month - 1L;
}

/* Gives the year and month of a day. */
static void
calendar_civil_month(
	double day,
	long *year,
	long *month)
{
	long of_month;

	dom_date_civil(day, year, month, &of_month);
}

/* Tells whether a day (a week's: its week) can be chosen. */
static int
calendar_day_fits(
	const struct dom_element *element,
	int type,
	double day)
{
	long year;
	long month;
	double monday;

	if (day < CALENDAR_FIRST_DAY || day > CALENDAR_LAST_DAY)
		return 0;
	switch (type) {
	case DOM_INPUT_DATE:
		return dom_input_number_fits(element, day * CALENDAR_DAY_MS);
	case DOM_INPUT_DATETIME_LOCAL:
		return dom_input_span_fits(element, day * CALENDAR_DAY_MS, day * CALENDAR_DAY_MS + CALENDAR_DAY_MS - 1.0);
	case DOM_INPUT_WEEK:
		monday = calendar_monday(day);
		if (monday < CALENDAR_FIRST_DAY)
			return 0;
		return dom_input_number_fits(element, monday * CALENDAR_DAY_MS);
	case DOM_INPUT_MONTH:
		calendar_civil_month(day, &year, &month);
		return dom_input_number_fits(element, (double)calendar_month_index(year - 1970L, month));
	default:
		break;
	}

	/* A time has no days to refuse. */
	return 1;
}

/* Gives the first and last days min and max leave, within what a date holds. */
static void
calendar_ends(
	const struct dom_element *element,
	int type,
	double *low,
	double *high)
{
	double number;
	int error;

	*low = CALENDAR_FIRST_DAY;
	*high = CALENDAR_LAST_DAY;
	if (type == DOM_INPUT_TIME)
		return;
	error = dom_input_attribute_number(element, type, "min", &number);
	if (error == 0)
		*low = fmax(*low, calendar_end_day(type, number, 0));
	error = dom_input_attribute_number(element, type, "max", &number);
	if (error == 0)
		*high = fmin(*high, calendar_end_day(type, number, 1));
}

/* Gives the first (or last) day of a number of a type's min or max. */
static double
calendar_end_day(
	int type,
	double number,
	int last)
{
	double years;
	long year;
	long month;
	double day;

	if (type == DOM_INPUT_MONTH) {
		years = floor(number / 12.0);
		year = 1970L + (long)years;
		month = (long)(number - years * 12.0) + 1L;
		day = calendar_month_day(year, month);
		if (last)
			day += (double)(dom_date_month_days(year, month) - 1L);
		return day;
	}
	day = floor(number / CALENDAR_DAY_MS);
	if (type == DOM_INPUT_WEEK && last)
		day += 6.0;

	return day;
}

/* Tells whether a month of the lists can be chosen: one of a month input by its value, else one that holds a day within the ends. */
static int
calendar_month_fits(
	const struct dom_element *element,
	int type,
	long year,
	long month)
{
	double low;
	double high;
	double from;
	double to;

	if (calendar_month_index(year, month) < CALENDAR_MONTH_FIRST || calendar_month_index(year, month) > CALENDAR_MONTH_LAST)
		return 0;
	from = calendar_month_day(year, month);
	if (type == DOM_INPUT_MONTH)
		return calendar_day_fits(element, type, from);
	to = from + (double)(dom_date_month_days(year, month) - 1L);
	calendar_ends(element, type, &low, &high);

	/* Succeeded: says whether the month and the ends share a day. */
	return fmax(from, low) <= fmin(to, high);
}

/* Tells whether a year of the lists holds a day within the ends. */
static int
calendar_year_fits(
	const struct dom_element *element,
	int type,
	long year)
{
	double low;
	double high;

	if (year < CALENDAR_YEAR_FIRST || year > CALENDAR_YEAR_LAST)
		return 0;
	calendar_ends(element, type, &low, &high);

	/* Succeeded: says whether the year and the ends share a day. */
	return fmax(dom_date_days(year, 1, 1), low) <= fmin(dom_date_days(year, 12, 31), high);
}

/*
 * Finds the first day that can be chosen from a day on, going by unit days
 * (a week: 7), looking at CALENDAR_SEARCH of them.
 */
static int
calendar_search(
	const struct dom_element *element,
	int type,
	double day,
	double unit,
	double *found)
{
	int tries;
	int fits;

	for (tries = 0; tries < CALENDAR_SEARCH; tries++) {
		if (day < CALENDAR_FIRST_DAY || day > CALENDAR_LAST_DAY)
			return 0;
		fits = calendar_day_fits(element, type, day);
		if (fits) {
			*found = day;
			return 1;
		}
		day += unit;
	}

	return 0;
}

/* Takes the highlight and the month shown from the value, or from today when there is none. */
static void
calendar_load(
	struct page_calendar *calendar,
	const struct dom_element *element)
{
	double number;
	int error;

	error = EINVAL;
	if (calendar->opened.length != 0U)
		error = dom_input_number(calendar->type, calendar->opened.data, calendar->opened.length, &number);
	if (error != 0) {
		calendar->time = calendar->now;
		calendar_start(calendar, element);
		return;
	}

	/* The value's day and time. */
	calendar->has_day = 1;
	calendar->time = calendar->now;
	switch (calendar->type) {
	case DOM_INPUT_DATETIME_LOCAL:
		calendar->day = floor(number / CALENDAR_DAY_MS);
		calendar->time = (long)(number - calendar->day * CALENDAR_DAY_MS);
		break;
	case DOM_INPUT_MONTH:
		calendar->day = calendar_end_day(DOM_INPUT_MONTH, number, 0);
		break;
	case DOM_INPUT_TIME:
		calendar->day = calendar->today;
		calendar->time = (long)number;
		break;
	default:
		calendar->day = floor(number / CALENDAR_DAY_MS);
		break;
	}
	calendar_civil_month(calendar->day, &calendar->year, &calendar->month);
}

/*
 * Shows today's month, or the nearest month within min and max, and
 * highlights today, else the choosable day nearest it.
 */
static void
calendar_start(
	struct page_calendar *calendar,
	const struct dom_element *element)
{
	double low;
	double high;
	double day;
	double unit;
	double later;
	double earlier;
	long year;
	long month;
	long index;
	int step;
	int found;

	calendar_ends(element, calendar->type, &low, &high);
	day = calendar->today;
	if (day > high)
		day = high;
	if (day < low)
		day = low;
	day = calendar_unit_day(calendar->type, day);
	calendar->day = day;
	calendar->has_day = 0;
	calendar_civil_month(day, &calendar->year, &calendar->month);
	if (calendar->type == DOM_INPUT_TIME) {
		calendar->has_day = 1;
		return;
	}

	/* The nearest one, later or earlier, by days, weeks or months. */
	unit = calendar->type == DOM_INPUT_WEEK ? 7.0 : 1.0;
	for (step = 0; step < CALENDAR_SEARCH; step++) {
		later = day + unit * (double)step;
		earlier = day - unit * (double)step;
		if (calendar->type == DOM_INPUT_MONTH) {
			calendar_civil_month(day, &year, &month);
			index = calendar_month_index(year, month);
			later = calendar_month_day((index + step) / 12, (index + step) % 12 + 1);
			earlier = calendar_month_day((index - step) / 12, (index - step) % 12 + 1);
		}
		found = calendar_day_fits(element, calendar->type, later);
		if (!found) {
			later = earlier;
			found = calendar_day_fits(element, calendar->type, later);
		}
		if (found) {
			calendar->day = later;
			calendar->has_day = 1;
			calendar_civil_month(later, &calendar->year, &calendar->month);
			return;
		}
	}
}

/* Makes the grid again when the month shown or the document has changed. */
static void
calendar_refresh(
	struct page *page)
{
	struct page_calendar *calendar;
	struct dom_element *element;

	calendar = calendar_current(page);
	if (calendar == NULL || calendar->type == DOM_INPUT_TIME)
		return;
	element = page->picker.owner;
	if (calendar->filled && calendar->filled_year == calendar->year && calendar->filled_month == calendar->month &&
	    calendar->filled_generation == element->node.document->generation)
		return;
	page_calendar_fill(calendar, element);
	calendar->filled_generation = element->node.document->generation;
}

/* Gives the number of the highlight as the input's type counts it. */
static double
calendar_number(
	const struct page_calendar *calendar)
{
	long year;
	long month;

	switch (calendar->type) {
	case DOM_INPUT_DATETIME_LOCAL:
		return calendar->day * CALENDAR_DAY_MS + (double)calendar->time;
	case DOM_INPUT_MONTH:
		calendar_civil_month(calendar->day, &year, &month);
		return (double)calendar_month_index(year - 1970L, month);
	case DOM_INPUT_TIME:
		return (double)calendar->time;
	default:
		break;
	}

	return calendar->day * CALENDAR_DAY_MS;
}

/* Writes the highlight into the input, with input, when it can be chosen.  Returns 0 or an error number. */
static int
calendar_write(
	struct page *page)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	struct wb_units text;
	int fits;
	int error;

	calendar = calendar_current(page);
	if (calendar == NULL || !calendar->has_day)
		return 0;
	element = page->picker.owner;
	fits = calendar_day_fits(element, calendar->type, calendar->day);
	if (!fits)
		return 0;

	/* The number's text, then the value and its input. */
	wb_units_init(&text);
	error = dom_input_number_text(calendar->type, calendar_number(calendar), &text);
	if (error == 0 && text.length != 0U) {
		calendar->moved = 1;
		error = page_datetime_set(page, element, text.data, text.length);
	}
	wb_units_release(&text);
	return error;
}

/* Highlights a day, showing its month (a week that is partly in the month shown keeps it). */
static void
calendar_go(
	struct page_calendar *calendar,
	double day)
{
	long year;
	long month;
	long last_year;
	long last_month;

	calendar->day = day;
	calendar->has_day = 1;
	if (calendar->type == DOM_INPUT_WEEK) {
		calendar_civil_month(day, &year, &month);
		calendar_civil_month(day + 6.0, &last_year, &last_month);
		if ((year == calendar->year && month == calendar->month) || (last_year == calendar->year && last_month == calendar->month))
			return;
		day += 3.0;
	}
	calendar_civil_month(day, &calendar->year, &calendar->month);
}

/* Shows the days of the month the month list chose, highlighting the same day of it. */
static void
calendar_show_days(
	struct page_calendar *calendar,
	const struct dom_element *element)
{
	double day;
	double found;
	long year;
	long month;
	long of_month;
	long length;
	double unit;
	int has;

	/* The same day of the month (the month's last when it is shorter). */
	of_month = 1;
	if (calendar->has_day)
		dom_date_civil(calendar->day, &year, &month, &of_month);
	length = dom_date_month_days(calendar->year, calendar->month);
	if (of_month > length)
		of_month = length;
	day = calendar_unit_day(calendar->type, dom_date_days(calendar->year, calendar->month, of_month));
	unit = calendar->type == DOM_INPUT_WEEK ? 7.0 : 1.0;
	has = calendar_search(element, calendar->type, day, unit, &found);
	if (!has)
		has = calendar_search(element, calendar->type, day, -unit, &found);
	calendar->view = PAGE_CALENDAR_DAYS;
	calendar->has_day = has;
	if (has)
		calendar->day = found;
}

/* Chooses the highlight and closes; change follows when the value is another than the one it opened with. */
static int
calendar_accept(
	struct page *page)
{
	struct dom_element *element;
	unsigned long serial;
	int error;

	element = page->picker.owner;
	serial = page->calendar_serial;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = calendar_write(page);
	if (error == 0 && calendar_still(page, serial)) {
		dom_control_set_user_validity(element, 1);
		error = page_picker_close(page, 0);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	return error;
}

/* Puts the value it opened with back (input when it moved) and closes; no change follows. */
static int
calendar_cancel(
	struct page *page)
{
	struct page_calendar *calendar;
	struct wb_units opened;
	unsigned long serial;
	int error;

	calendar = calendar_current(page);
	serial = page->calendar_serial;
	error = 0;
	if (calendar->moved) {
		/* A copy, which the listeners of input cannot take away. */
		wb_units_init(&opened);
		error = wb_units_append(&opened, calendar->opened.data, calendar->opened.length);
		if (error == 0)
			error = page_datetime_set(page, page->picker.owner, opened.data, opened.length);
		wb_units_release(&opened);
	}
	if (error == 0 && calendar_still(page, serial))
		error = page_picker_close(page, 0);
	return error;
}

/* Empties the value and closes; input and change follow when it had one. */
static int
calendar_clear(
	struct page *page)
{
	struct dom_element *element;
	unsigned long serial;
	int error;

	element = page->picker.owner;
	serial = page->calendar_serial;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	dom_control_set_user_validity(element, 1);
	error = page_datetime_set(page, element, NULL, 0);
	if (error == 0 && calendar_still(page, serial))
		error = page_picker_close(page, 0);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	return error;
}

/* Chooses today (a week, a month, the time now) and closes. */
static int
calendar_today(
	struct page *page)
{
	struct page_calendar *calendar;
	int fits;

	calendar = calendar_current(page);
	if (calendar->type == DOM_INPUT_TIME) {
		calendar->time = calendar->now;
		calendar->has_day = 1;
		return calendar_accept(page);
	}

	/* A day and time keeps the time of a value; a new one takes the time now. */
	fits = calendar_day_fits(page->picker.owner, calendar->type, calendar_unit_day(calendar->type, calendar->today));
	if (!fits)
		return 0;
	calendar_go(calendar, calendar_unit_day(calendar->type, calendar->today));
	return calendar_accept(page);
}

/*
 * Turns the month (the year in the month list, the screen in the year list)
 * by delta.  A turn by the keys moves a value that is there with it; one by
 * the pointer only looks.
 */
static int
calendar_turn(
	struct page *page,
	long delta,
	int by_keys)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	struct wb_units value;
	double day;
	double found;
	long index;
	long year;
	long month;
	long of_month;
	long length;
	double unit;
	int has_value;
	int has;
	int error;

	calendar = calendar_current(page);
	element = page->picker.owner;
	if (calendar->view == PAGE_CALENDAR_TIMES)
		return 0;

	/* The next month, year or screen of years, within the calendar's ends. */
	if (calendar->view == PAGE_CALENDAR_YEARS) {
		year = calendar->year + delta * CALENDAR_YEARS_SHOWN;
		if (year < CALENDAR_YEAR_FIRST || year > CALENDAR_YEAR_LAST)
			return 0;
		calendar->year = year;
		page->focus_generation++;
		return 0;
	}
	index = calendar_month_index(calendar->year, calendar->month) + (calendar->view == PAGE_CALENDAR_MONTHS ? delta * 12 : delta);
	if (index < CALENDAR_MONTH_FIRST || index > CALENDAR_MONTH_LAST)
		return 0;
	calendar->year = index / 12;
	calendar->month = index % 12 + 1;
	page->focus_generation++;
	if (!by_keys || (calendar->view == PAGE_CALENDAR_MONTHS && calendar->type != DOM_INPUT_MONTH))
		return 0;

	/* A value moves with it: the same day of the new month. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	has_value = value.length != 0U;
	wb_units_release(&value);
	if (error != 0 || !has_value || !calendar->has_day)
		return error;
	of_month = 1;
	dom_date_civil(calendar->day, &year, &month, &of_month);
	if (calendar->view == PAGE_CALENDAR_MONTHS)
		calendar->month = month;
	length = dom_date_month_days(calendar->year, calendar->month);
	if (of_month > length)
		of_month = length;
	day = calendar_unit_day(calendar->type, dom_date_days(calendar->year, calendar->month, of_month));
	unit = calendar->type == DOM_INPUT_WEEK ? 7.0 : 1.0;
	has = calendar_search(element, calendar->type, day, delta < 0 ? -unit : unit, &found);
	if (!has)
		return 0;
	calendar_go(calendar, found);

	/* Succeeded: the value follows the month. */
	return calendar_write(page);
}

/* Moves by an arrow or a page key, in the part the keys are in. */
static int
calendar_move(
	struct page *page,
	const char *key)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	int part;
	int direction;
	int has;

	calendar = calendar_current(page);
	element = page->picker.owner;

	/* A time column: up and down step it (the list runs downwards), left and right go to the next column. */
	part = calendar->part;
	if (part >= PAGE_CALENDAR_HOUR && part <= PAGE_CALENDAR_MERIDIEM) {
		if (strcmp(key, "ArrowDown") == 0)
			return calendar_step(page, part, 1);
		if (strcmp(key, "ArrowUp") == 0)
			return calendar_step(page, part, -1);
		direction = 0;
		if (strcmp(key, "ArrowRight") == 0)
			direction = 1;
		if (strcmp(key, "ArrowLeft") == 0)
			direction = -1;
		for (part += direction; direction != 0 && part >= PAGE_CALENDAR_HOUR && part <= PAGE_CALENDAR_MERIDIEM; part += direction) {
			has = calendar_has_part(calendar, element, part);
			if (has) {
				calendar->part = part;
				page->focus_generation++;
				break;
			}
		}
		return 0;
	}

	/* A button takes no arrows. */
	if (part != PAGE_CALENDAR_GRID)
		return 0;
	switch (calendar->view) {
	case PAGE_CALENDAR_DAYS:
		return calendar_move_days(page, key);
	case PAGE_CALENDAR_MONTHS:
		return calendar_move_months(page, key);
	case PAGE_CALENDAR_YEARS:
		calendar_move_years(page, key);
		return 0;
	default:
		break;
	}

	return 0;
}

/* Moves the highlight among the days: by a day or a week, to the month's ends, or a month on. */
static int
calendar_move_days(
	struct page *page,
	const char *key)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	double day;
	double found;
	double unit;
	double step;
	long year;
	long month;
	long of_month;
	long length;
	long index;
	long turn;
	int has;

	calendar = calendar_current(page);
	element = page->picker.owner;
	unit = calendar->type == DOM_INPUT_WEEK ? 7.0 : 1.0;
	day = calendar->has_day ? calendar->day : calendar_unit_day(calendar->type, calendar_month_day(calendar->year, calendar->month));

	/* The target, and which way to look for a day that can be chosen. */
	step = unit;
	turn = 0;
	if (strcmp(key, "ArrowRight") == 0) {
		day += unit;
	} else if (strcmp(key, "ArrowLeft") == 0) {
		day -= unit;
		step = -unit;
	} else if (strcmp(key, "ArrowDown") == 0) {
		day += 7.0;
	} else if (strcmp(key, "ArrowUp") == 0) {
		day -= 7.0;
		step = -unit;
	} else if (strcmp(key, "Home") == 0) {
		day = calendar_unit_day(calendar->type, calendar_month_day(calendar->year, calendar->month));
	} else if (strcmp(key, "End") == 0) {
		length = dom_date_month_days(calendar->year, calendar->month);
		day = calendar_unit_day(calendar->type, dom_date_days(calendar->year, calendar->month, length));
		step = -unit;
	} else if (strcmp(key, "PageDown") == 0) {
		turn = 1;
	} else if (strcmp(key, "PageUp") == 0) {
		turn = -1;
		step = -unit;
	} else {
		return 0;
	}

	/* A month on keeps the day of the month (its last when it is shorter). */
	if (turn != 0) {
		dom_date_civil(day, &year, &month, &of_month);
		index = calendar_month_index(year, month) + turn;
		if (index < CALENDAR_MONTH_FIRST || index > CALENDAR_MONTH_LAST)
			return 0;
		year = index / 12;
		month = index % 12 + 1;
		length = dom_date_month_days(year, month);
		if (of_month > length)
			of_month = length;
		day = calendar_unit_day(calendar->type, dom_date_days(year, month, of_month));
	}

	has = calendar_search(element, calendar->type, day, step, &found);
	if (!has)
		return 0;
	calendar_go(calendar, found);
	page->focus_generation++;

	/* Succeeded: the value follows. */
	return calendar_write(page);
}

/* Moves among the months: by one or a row of four, to the year's ends, or a year on; a month input's value follows. */
static int
calendar_move_months(
	struct page *page,
	const char *key)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	long year;
	long month;
	long index;
	long step;
	int tries;
	int fits;

	calendar = calendar_current(page);
	element = page->picker.owner;
	year = calendar->year;
	month = calendar->month;
	if (calendar->type == DOM_INPUT_MONTH && calendar->has_day)
		calendar_civil_month(calendar->day, &year, &month);
	index = calendar_month_index(year, month);
	step = 1;
	if (strcmp(key, "ArrowRight") == 0) {
		index += 1;
	} else if (strcmp(key, "ArrowLeft") == 0) {
		index -= 1;
		step = -1;
	} else if (strcmp(key, "ArrowDown") == 0) {
		index += 4;
	} else if (strcmp(key, "ArrowUp") == 0) {
		index -= 4;
		step = -1;
	} else if (strcmp(key, "Home") == 0) {
		index = calendar_month_index(year, 1);
	} else if (strcmp(key, "End") == 0) {
		index = calendar_month_index(year, 12);
		step = -1;
	} else if (strcmp(key, "PageDown") == 0) {
		index += 12;
	} else if (strcmp(key, "PageUp") == 0) {
		index -= 12;
		step = -1;
	} else {
		return 0;
	}

	/* The first month that can be chosen, going on. */
	fits = 0;
	for (tries = 0; tries < CALENDAR_SEARCH; tries++, index += step) {
		if (index < CALENDAR_MONTH_FIRST || index > CALENDAR_MONTH_LAST)
			return 0;
		fits = calendar_month_fits(element, calendar->type, index / 12, index % 12 + 1);
		if (fits)
			break;
	}
	if (!fits)
		return 0;
	calendar->year = index / 12;
	calendar->month = index % 12 + 1;
	page->focus_generation++;
	if (calendar->type != DOM_INPUT_MONTH)
		return 0;
	calendar->day = calendar_month_day(calendar->year, calendar->month);
	calendar->has_day = 1;

	/* Succeeded: the value follows. */
	return calendar_write(page);
}

/* Moves among the years: by one or a row of four, to the screen's ends, or a screen on. */
static void
calendar_move_years(
	struct page *page,
	const char *key)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	long year;
	long start;
	long step;
	int tries;
	int fits;

	calendar = calendar_current(page);
	element = page->picker.owner;
	year = calendar->year;
	start = (year - 1) / CALENDAR_YEARS_SHOWN * CALENDAR_YEARS_SHOWN + 1;
	step = 1;
	if (strcmp(key, "ArrowRight") == 0) {
		year += 1;
	} else if (strcmp(key, "ArrowLeft") == 0) {
		year -= 1;
		step = -1;
	} else if (strcmp(key, "ArrowDown") == 0) {
		year += 4;
	} else if (strcmp(key, "ArrowUp") == 0) {
		year -= 4;
		step = -1;
	} else if (strcmp(key, "Home") == 0) {
		year = start;
	} else if (strcmp(key, "End") == 0) {
		year = start + CALENDAR_YEARS_SHOWN - 1;
		step = -1;
	} else if (strcmp(key, "PageDown") == 0) {
		year += CALENDAR_YEARS_SHOWN;
	} else if (strcmp(key, "PageUp") == 0) {
		year -= CALENDAR_YEARS_SHOWN;
		step = -1;
	} else {
		return;
	}
	for (tries = 0; tries < CALENDAR_SEARCH; tries++, year += step) {
		if (year < CALENDAR_YEAR_FIRST || year > CALENDAR_YEAR_LAST)
			return;
		fits = calendar_year_fits(element, calendar->type, year);
		if (fits) {
			calendar->year = year;
			page->focus_generation++;
			return;
		}
	}
}

/*
 * Makes the time fields of the highlighted time, as a time input of the
 * calendar's language has them, with the input's minute step.
 */
static void
calendar_sample(
	const struct page_calendar *calendar,
	struct dom_element *element,
	struct dom_datetime *sample)
{
	const struct dom_datetime *datetime;
	struct wb_units text;
	unsigned parts;
	int second;
	int error;

	datetime = dom_datetime_of(element);
	parts = 0U;
	if (datetime != NULL && dom_datetime_find(datetime, DOM_DATETIME_SECOND) >= 0)
		parts = DOM_DATETIME_WITH_SECONDS;
	dom_datetime_build(sample, DOM_INPUT_TIME, calendar->language, parts);
	if (datetime != NULL)
		sample->minute_step = datetime->minute_step;
	wb_units_init(&text);
	error = dom_input_number_text(DOM_INPUT_TIME, (double)calendar->time, &text);
	if (error == 0)
		dom_datetime_load(sample, text.data, text.length);
	wb_units_release(&text);

	/* A time of whole minutes writes no seconds; its second field is 0. */
	second = dom_datetime_find(sample, DOM_DATETIME_SECOND);
	if (second >= 0 && !sample->fields[second].has) {
		sample->fields[second].has = 1;
		sample->fields[second].value = 0;
	}
}

/* Steps one column of the time, and writes the value.  Returns 0 or an error number. */
static int
calendar_step(
	struct page *page,
	int part,
	int direction)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	struct dom_datetime sample;
	char text[32];
	uint16_t units[32];
	size_t length;
	size_t index;
	double number;
	long fraction;
	int kind;
	int made;
	int error;

	calendar = calendar_current(page);
	element = page->picker.owner;
	kind = DOM_DATETIME_HOUR;
	if (part == PAGE_CALENDAR_MINUTE)
		kind = DOM_DATETIME_MINUTE;
	if (part == PAGE_CALENDAR_SECOND)
		kind = DOM_DATETIME_SECOND;
	if (part == PAGE_CALENDAR_MERIDIEM)
		kind = DOM_DATETIME_MERIDIEM;
	calendar_sample(calendar, element, &sample);
	sample.current = dom_datetime_find(&sample, kind);
	if (sample.current < 0)
		return 0;
	dom_datetime_step(&sample, direction > 0);
	made = dom_datetime_text(&sample, text, sizeof(text));
	if (!made)
		return 0;
	length = strlen(text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	error = dom_input_number(DOM_INPUT_TIME, units, length, &number);
	if (error != 0)
		return 0;

	/* A value's fraction of a second stays. */
	fraction = calendar->time % 1000;
	calendar->time = (long)number - (long)number % 1000 + fraction;
	page->focus_generation++;
	if (calendar->type == DOM_INPUT_DATETIME_LOCAL && !calendar->has_day)
		return 0;
	calendar->has_day = 1;

	/* Succeeded: the value follows. */
	return calendar_write(page);
}

/* Tells whether the open calendar has a part. */
static int
calendar_has_part(
	const struct page_calendar *calendar,
	struct dom_element *element,
	int part)
{
	const struct dom_datetime *datetime;
	int clocked;

	clocked = calendar->type == DOM_INPUT_TIME || calendar->type == DOM_INPUT_DATETIME_LOCAL;
	switch (part) {
	case PAGE_CALENDAR_HOUR:
	case PAGE_CALENDAR_MINUTE:
		return clocked;
	case PAGE_CALENDAR_SECOND:
	case PAGE_CALENDAR_MERIDIEM:
		datetime = dom_datetime_of(element);
		if (!clocked || datetime == NULL)
			return 0;
		return dom_datetime_find(datetime, part == PAGE_CALENDAR_SECOND ? DOM_DATETIME_SECOND : DOM_DATETIME_MERIDIEM) >= 0;
	case PAGE_CALENDAR_CLEAR:
	case PAGE_CALENDAR_TODAY:
		return 1;
	case PAGE_CALENDAR_GRID:
	case PAGE_CALENDAR_HEADING:
	case PAGE_CALENDAR_PREVIOUS:
	case PAGE_CALENDAR_NEXT:
		return calendar->type != DOM_INPUT_TIME;
	default:
		break;
	}

	return 0;
}

/* Goes to the next part (the one before for Shift+Tab): the grid, the time's columns, clear, today, the title and the arrows. */
static void
calendar_tab(
	struct page *page,
	int backward)
{
	static const int order[] = {
		PAGE_CALENDAR_GRID, PAGE_CALENDAR_HOUR, PAGE_CALENDAR_MINUTE, PAGE_CALENDAR_SECOND, PAGE_CALENDAR_MERIDIEM,
		PAGE_CALENDAR_CLEAR, PAGE_CALENDAR_TODAY, PAGE_CALENDAR_HEADING, PAGE_CALENDAR_PREVIOUS, PAGE_CALENDAR_NEXT
	};
	struct page_calendar *calendar;
	int count;
	int place;
	int index;
	int has;

	calendar = calendar_current(page);
	count = (int)(sizeof(order) / sizeof(order[0]));
	place = 0;
	for (index = 0; index < count; index++) {
		if (order[index] == calendar->part)
			place = index;
	}
	for (index = 0; index < count; index++) {
		place = (place + (backward ? count - 1 : 1)) % count;
		has = calendar_has_part(calendar, page->picker.owner, order[place]);
		if (has)
			break;
	}
	calendar->part = order[place];
	page->focus_generation++;
}

/* Does what a cell (or Enter on the part the keys are in) does.  Returns 0 or an error number. */
static int
calendar_activate(
	struct page *page,
	const struct page_calendar_hit *hit,
	int by_keys)
{
	struct page_calendar *calendar;
	struct dom_element *element;
	double day;
	long start;
	int error;

	calendar = calendar_current(page);
	if (calendar == NULL)
		return 0;
	calendar_refresh(page);
	element = page->picker.owner;
	page->focus_generation++;
	switch (hit->part) {
	case PAGE_CALENDAR_GRID:
		if (calendar->view == PAGE_CALENDAR_YEARS) {
			if (!by_keys) {
				start = (calendar->year - 1) / CALENDAR_YEARS_SHOWN * CALENDAR_YEARS_SHOWN + 1;
				calendar->year = start + hit->index;
			}
			calendar->view = PAGE_CALENDAR_MONTHS;
			return 0;
		}
		if (calendar->view == PAGE_CALENDAR_MONTHS) {
			if (!by_keys)
				calendar->month = hit->index + 1;
			if (calendar->type != DOM_INPUT_MONTH) {
				calendar_show_days(calendar, element);
				return 0;
			}
			if (!by_keys) {
				calendar->day = calendar_month_day(calendar->year, calendar->month);
				calendar->has_day = 1;
			}
			return calendar_accept(page);
		}
		if (by_keys)
			return calendar_accept(page);
		day = calendar_unit_day(calendar->type, calendar->first + (double)hit->index);
		calendar_go(calendar, day);
		calendar->part = PAGE_CALENDAR_GRID;
		if (calendar->type != DOM_INPUT_DATETIME_LOCAL)
			return calendar_accept(page);

		/* A day and time goes on to the time. */
		error = calendar_write(page);
		calendar = calendar_current(page);
		if (calendar != NULL)
			calendar->part = PAGE_CALENDAR_HOUR;
		return error;
	case PAGE_CALENDAR_HOUR:
	case PAGE_CALENDAR_MINUTE:
	case PAGE_CALENDAR_SECOND:
	case PAGE_CALENDAR_MERIDIEM:
		calendar->part = hit->part;
		if (hit->direction != 0)
			return calendar_step(page, hit->part, hit->direction);
		if (by_keys)
			return calendar_accept(page);
		return 0;
	case PAGE_CALENDAR_CLEAR:
		return calendar_clear(page);
	case PAGE_CALENDAR_TODAY:
		return calendar_today(page);
	case PAGE_CALENDAR_HEADING:
		if (calendar->view != PAGE_CALENDAR_YEARS) {
			calendar->view = PAGE_CALENDAR_YEARS;
			if (by_keys)
				calendar->part = PAGE_CALENDAR_GRID;
		}
		return 0;
	case PAGE_CALENDAR_PREVIOUS:
		return calendar_turn(page, -1, by_keys);
	case PAGE_CALENDAR_NEXT:
		return calendar_turn(page, 1, by_keys);
	default:
		break;
	}

	return 0;
}

/* Finds the cell under a point of the page (part NOTHING: none). */
static struct page_calendar_hit
calendar_hit_at(
	const struct page *page,
	const struct page_pointer *pointer)
{
	const struct page_calendar *calendar;
	const struct paint_calendar_cell *cell;
	struct page_calendar_hit nothing;
	layout_unit x;
	layout_unit y;
	size_t index;

	nothing.part = PAGE_CALENDAR_NOTHING;
	nothing.index = 0;
	nothing.direction = 0;
	calendar = calendar_current(page);
	if (calendar == NULL || !page->picker.placed)
		return nothing;
	x = (layout_unit)pointer->x * LAYOUT_UNIT - page->picker.x;
	y = (layout_unit)pointer->y * LAYOUT_UNIT - page->picker.y;
	for (index = 0; index < calendar->count; index++) {
		cell = &calendar->cells[index];
		if (calendar->hits[index].part != PAGE_CALENDAR_NOTHING &&
		    x >= cell->x && x < cell->x + cell->width && y >= cell->y && y < cell->y + cell->height)
			return calendar->hits[index];
	}

	return nothing;
}

/* Tells whether two hits name the same thing. */
static int
calendar_same_hit(
	const struct page_calendar_hit *first,
	const struct page_calendar_hit *second)
{
	return first->part == second->part && first->index == second->index && first->direction == second->direction;
}

/* Adds one cell, its text in its middle, with how the pointer and the keys show on it. */
static void
calendar_add(
	struct page_calendar *calendar,
	struct text_system *text,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	const struct page_calendar_hit *hit,
	const char *label,
	unsigned flags)
{
	struct paint_calendar_cell *cell;
	layout_unit wide;
	int error;

	if (calendar->count >= PAGE_CALENDAR_CELLS)
		return;
	cell = &calendar->cells[calendar->count];
	memset(cell, 0, sizeof(*cell));
	cell->x = x;
	cell->y = y;
	cell->width = width;
	cell->height = height;
	cell->length = calendar_units(label, cell->text, PAINT_CALENDAR_UNITS);
	wide = 0;
	error = layout_units_width(text, &calendar->font, cell->text, cell->length, &wide);
	if (error != 0)
		wide = 0;
	cell->text_x = (width - wide) / 2;
	if (cell->text_x < 0)
		cell->text_x = 0;

	/* The pointer's ground on what it may press, and the keys' frame on the button or column they are on. */
	if (hit->part != PAGE_CALENDAR_NOTHING) {
		if (calendar_same_hit(hit, &calendar->hover) || calendar_same_hit(hit, &calendar->press))
			flags |= PAINT_CALENDAR_HOVER;
		if (hit->part == calendar->part && hit->part != PAGE_CALENDAR_GRID && hit->direction == 0)
			flags |= PAINT_CALENDAR_FOCUS;
	}
	cell->flags = flags;
	calendar->hits[calendar->count] = *hit;
	calendar->count++;
}

/* Adds the six weeks of days, with the week numbers beside them for a week input. */
static void
calendar_add_days(
	struct page_calendar *calendar,
	struct text_system *text,
	layout_unit x,
	layout_unit y,
	layout_unit cell,
	layout_unit height,
	float zoom)
{
	struct page_calendar_hit hit;
	layout_unit column;
	char label[16];
	double day;
	double monday;
	long year;
	long month;
	long of_month;
	long week;
	unsigned flags;
	int active;
	int row;
	int place;
	int index;

	column = 0;
	if (calendar->type == DOM_INPUT_WEEK)
		column = layout_from_px((float)CALENDAR_WEEK_COLUMN * zoom);
	for (row = 0; row < 6; row++) {
		/* The number of the week the row's Monday starts. */
		if (column != 0) {
			monday = calendar->first + (double)(row * 7);
			label[0] = '\0';
			hit.part = PAGE_CALENDAR_NOTHING;
			hit.index = row * 7;
			hit.direction = 0;
			if (monday >= CALENDAR_FIRST_DAY && monday <= CALENDAR_LAST_DAY) {
				dom_date_civil(monday + 3.0, &year, &month, &of_month);
				week = (long)((monday + 3.0 - dom_date_days(year, 1, 1)) / 7.0) + 1;
				snprintf(label, sizeof(label), "%ld", week);
				if (calendar->choosable[row * 7])
					hit.part = PAGE_CALENDAR_GRID;
			}
			calendar_add(calendar, text, x, y + (layout_unit)row * height, column, height, &hit, label, PAINT_CALENDAR_DIM);
		}
		for (place = 0; place < 7; place++) {
			index = row * 7 + place;
			day = calendar->first + (double)index;
			label[0] = '\0';
			flags = 0U;
			hit.part = PAGE_CALENDAR_NOTHING;
			hit.index = index;
			hit.direction = 0;
			if (day >= CALENDAR_FIRST_DAY && day <= CALENDAR_LAST_DAY) {
				dom_date_civil(day, &year, &month, &of_month);
				snprintf(label, sizeof(label), "%ld", of_month);
				if (month != calendar->month)
					flags |= PAINT_CALENDAR_DIM;
				if (day == calendar->today)
					flags |= PAINT_CALENDAR_TODAY;
				active = calendar->has_day && day == calendar->day;
				if (calendar->has_day && calendar->type == DOM_INPUT_WEEK)
					active = calendar_monday(day) == calendar->day;
				if (active)
					flags |= PAINT_CALENDAR_ACTIVE;
			}
			if (calendar->choosable[index])
				hit.part = PAGE_CALENDAR_GRID;
			else
				flags |= PAINT_CALENDAR_DISABLED;
			calendar_add(calendar, text, x + column + (layout_unit)place * cell, y + (layout_unit)row * height, cell, height, &hit,
			    label, flags);
		}
	}
}

/* Adds the twelve months of the year shown, four to a row. */
static void
calendar_add_months(
	struct page_calendar *calendar,
	struct text_system *text,
	const struct dom_element *element,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct dom_datetime_words words;
	struct page_calendar_hit hit;
	long year;
	long month;
	long chosen_year;
	long chosen_month;
	unsigned flags;
	int fits;
	int index;

	dom_datetime_words(calendar->language, &words);
	chosen_year = calendar->year;
	chosen_month = calendar->month;
	if (calendar->type == DOM_INPUT_MONTH && calendar->has_day)
		calendar_civil_month(calendar->day, &chosen_year, &chosen_month);
	year = calendar->year;
	for (index = 0; index < 12; index++) {
		month = index + 1;
		hit.part = PAGE_CALENDAR_GRID;
		hit.index = index;
		hit.direction = 0;
		flags = 0U;
		fits = calendar_month_fits(element, calendar->type, year, month);
		if (!fits) {
			hit.part = PAGE_CALENDAR_NOTHING;
			flags |= PAINT_CALENDAR_DISABLED;
		}
		if (year == chosen_year && month == chosen_month && (calendar->type != DOM_INPUT_MONTH || calendar->has_day))
			flags |= PAINT_CALENDAR_ACTIVE;
		calendar_add(calendar, text, x + (layout_unit)(index % 4) * width, y + (layout_unit)(index / 4) * height, width, height,
		    &hit, words.months[index], flags);
	}
}

/* Adds a screen of years, four to a row. */
static void
calendar_add_years(
	struct page_calendar *calendar,
	struct text_system *text,
	const struct dom_element *element,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct page_calendar_hit hit;
	char label[16];
	long start;
	long year;
	unsigned flags;
	int fits;
	int index;

	start = (calendar->year - 1) / CALENDAR_YEARS_SHOWN * CALENDAR_YEARS_SHOWN + 1;
	for (index = 0; index < CALENDAR_YEARS_SHOWN; index++) {
		year = start + index;
		hit.part = PAGE_CALENDAR_GRID;
		hit.index = index;
		hit.direction = 0;
		flags = 0U;
		snprintf(label, sizeof(label), "%ld", year);
		fits = calendar_year_fits(element, calendar->type, year);
		if (!fits) {
			hit.part = PAGE_CALENDAR_NOTHING;
			flags |= PAINT_CALENDAR_DISABLED;
		}
		if (year == calendar->year)
			flags |= PAINT_CALENDAR_ACTIVE;
		calendar_add(calendar, text, x + (layout_unit)(index % 4) * width, y + (layout_unit)(index / 4) * height, width, height,
		    &hit, label, flags);
	}
}

/* Adds the columns of the time: each its number between the buttons that step it. */
static void
calendar_add_time(
	struct page_calendar *calendar,
	struct text_system *text,
	struct dom_element *element,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	float zoom)
{
	struct dom_datetime sample;
	struct page_calendar_hit hit;
	layout_unit column;
	layout_unit gap;
	layout_unit left;
	layout_unit stepper;
	layout_unit digits;
	char shown[32];
	int parts[4];
	int kind;
	int count;
	int field;
	int index;
	int part;
	int has;

	/* The columns there are. */
	count = 0;
	for (part = PAGE_CALENDAR_HOUR; part <= PAGE_CALENDAR_MERIDIEM; part++) {
		has = calendar_has_part(calendar, element, part);
		if (has)
			parts[count++] = part;
	}
	calendar_sample(calendar, element, &sample);
	column = layout_from_px((float)CALENDAR_COLUMN * zoom);
	gap = layout_from_px((float)CALENDAR_COLUMN_GAP * zoom);
	stepper = layout_from_px((float)CALENDAR_STEPPER * zoom);
	digits = layout_from_px((float)CALENDAR_DIGITS * zoom);
	left = x + (width - (layout_unit)count * column - (layout_unit)(count - 1) * gap) / 2;
	for (index = 0; index < count; index++) {
		part = parts[index];
		kind = DOM_DATETIME_HOUR;
		if (part == PAGE_CALENDAR_MINUTE)
			kind = DOM_DATETIME_MINUTE;
		if (part == PAGE_CALENDAR_SECOND)
			kind = DOM_DATETIME_SECOND;
		if (part == PAGE_CALENDAR_MERIDIEM)
			kind = DOM_DATETIME_MERIDIEM;
		shown[0] = '\0';
		field = dom_datetime_find(&sample, kind);
		if (field >= 0)
			dom_datetime_field_text(&sample, field, shown, sizeof(shown));
		hit.part = part;
		hit.index = 0;
		hit.direction = -1;
		calendar_add(calendar, text, left, y, column, stepper, &hit, "\xe2\x96\xb2", 0U);
		hit.direction = 0;
		calendar_add(calendar, text, left, y + stepper, column, digits, &hit, shown, 0U);
		hit.direction = 1;
		calendar_add(calendar, text, left, y + stepper + digits, column, stepper, &hit, "\xe2\x96\xbc", 0U);
		left += column + gap;
	}
}

/* Writes a short UTF-8 text (all of it in the basic plane) as UTF-16 units. */
static size_t
calendar_units(
	const char *utf8,
	uint16_t *units,
	size_t limit)
{
	const unsigned char *bytes;
	uint32_t code_point;
	size_t left;
	size_t used;
	size_t count;

	bytes = (const unsigned char *)utf8;
	left = strlen(utf8);
	count = 0;
	while (left > 0 && count < limit) {
		used = wb_utf8_decode(bytes, left, &code_point);
		if (used == 0)
			break;
		units[count] = (uint16_t)code_point;
		count++;
		bytes += used;
		left -= used;
	}

	return count;
}

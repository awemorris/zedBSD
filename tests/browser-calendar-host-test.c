/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the month a date input's calendar shows: the day its grid
 * starts on, which days can be chosen under min, max and step, and the titles
 * of the months.  The expected values are worked out by hand from the
 * Gregorian calendar.
 */

#include "dom/dom.h"
#include "page/page.h"

#include <stdio.h>
#include <string.h>

/* Checks run and failed. */
static unsigned checks;
static unsigned failures;

static void expect(const char *label, const char *actual, const char *expected);
static void fill(struct page *page, const char *id, struct page_calendar *calendar, long year, long month, int week_start);
static const char *first_day(const struct page_calendar *calendar);
static const char *choosable(const struct page_calendar *calendar);

/* Compares a text with what it should be. */
static void
expect(
	const char *label,
	const char *actual,
	const char *expected)
{
	int order;

	checks++;
	order = strcmp(actual, expected);
	if (order == 0)
		return;
	failures++;
	printf("FAIL %s: got \"%s\", want \"%s\"\n", label, actual, expected);
}

/* Fills a month's grid for the input of an id. */
static void
fill(
	struct page *page,
	const char *id,
	struct page_calendar *calendar,
	long year,
	long month,
	int week_start)
{
	struct dom_element *element;
	int error;

	memset(calendar, 0, sizeof(*calendar));
	element = NULL;
	error = dom_document_first_id(page->document, id, &element);
	if (error != 0 || element == NULL) {
		failures++;
		printf("FAIL no element %s\n", id);
		return;
	}
	calendar->type = dom_input_type(element);
	calendar->week_start = week_start;
	calendar->year = year;
	calendar->month = month;
	page_calendar_fill(calendar, element);
}

/* Writes the date the grid starts on. */
static const char *
first_day(
	const struct page_calendar *calendar)
{
	static char text[32];
	long year;
	long month;
	long day;

	dom_date_civil(calendar->first, &year, &month, &day);
	snprintf(text, sizeof(text), "%ld-%02ld-%02ld", year, month, day);
	return text;
}

/* Writes the indices of the days that can be chosen, as ranges. */
static const char *
choosable(
	const struct page_calendar *calendar)
{
	static char text[256];
	size_t at;
	int index;
	int start;

	at = 0;
	text[0] = '\0';
	start = -1;
	for (index = 0; index <= PAGE_CALENDAR_GRID_DAYS; index++) {
		if (index < PAGE_CALENDAR_GRID_DAYS && calendar->choosable[index]) {
			if (start < 0)
				start = index;
			continue;
		}
		if (start < 0)
			continue;
		if (start == index - 1)
			at += (size_t)snprintf(text + at, sizeof(text) - at, "%d ", start);
		else
			at += (size_t)snprintf(text + at, sizeof(text) - at, "%d-%d ", start, index - 1);
		start = -1;
	}

	return text;
}

int
main(void)
{
	static const char html[] = "<!DOCTYPE html><body>"
	    "<input id=a type=date>"
	    "<input id=r type=date min=2026-05-10 max=2026-05-20>"
	    "<input id=x type=date min=2026-05-20 max=2026-05-10>"
	    "<input id=s type=date step=7 value=2026-05-07>"
	    "<input id=w type=week min=2026-W20>"
	    "<input id=d type=datetime-local min=2026-05-10T12:00 max=2026-05-12T00:00>"
	    "<input id=m type=month step=2 value=2026-01></body>";
	static struct page_calendar calendar;
	struct dom_element *element;
	struct page *page;
	char title[64];
	int error;

	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)html, sizeof(html) - 1U);
	if (error != 0) {
		printf("FAIL page: %d\n", error);
		printf("browser-calendar-host-test: FAIL\n");
		return 1;
	}

	/* December 2026 begins on a Tuesday. */
	fill(page, "a", &calendar, 2026, 12, 0);
	expect("December, Sunday start", first_day(&calendar), "2026-11-29");
	expect("December, all choosable", choosable(&calendar), "0-41 ");
	fill(page, "a", &calendar, 2026, 12, 1);
	expect("December, Monday start", first_day(&calendar), "2026-11-30");

	/* February 2024 (leap) begins on a Thursday. */
	fill(page, "a", &calendar, 2024, 2, 0);
	expect("leap February", first_day(&calendar), "2024-01-28");

	/* The first month of year 1 begins on a Monday: the Sunday before it is not a date. */
	fill(page, "a", &calendar, 1, 1, 0);
	expect("year 1", choosable(&calendar), "1-41 ");
	fill(page, "a", &calendar, 1, 1, 1);
	expect("year 1, Monday start", choosable(&calendar), "0-41 ");

	/* The last date is Saturday 13 September 275760; 1 September is a Monday. */
	fill(page, "a", &calendar, 275760, 9, 0);
	expect("the last month", first_day(&calendar), "275760-08-31");
	expect("the last days", choosable(&calendar), "0-13 ");

	/* min and max; 1 May 2026 is a Friday. */
	fill(page, "r", &calendar, 2026, 5, 0);
	expect("min and max", choosable(&calendar), "14-24 ");
	fill(page, "x", &calendar, 2026, 5, 0);
	expect("min past max", choosable(&calendar), "");

	/* A step of 7 days from the value: the Thursdays. */
	fill(page, "s", &calendar, 2026, 5, 0);
	expect("step 7", choosable(&calendar), "4 11 18 25 32 39 ");

	/* A week input's rows are ISO weeks; W20 of 2026 starts on 11 May. */
	fill(page, "w", &calendar, 2026, 5, 1);
	expect("week min", choosable(&calendar), "14-41 ");

	/* A day of a date and time can be chosen when any time of it is within. */
	fill(page, "d", &calendar, 2026, 5, 0);
	expect("datetime-local ends", choosable(&calendar), "14-16 ");

	/* A month input steps in months. */
	element = NULL;
	(void)dom_document_first_id(page->document, "m", &element);
	if (element != NULL) {
		/* Months since January 1970: May 2026 is 676, June 677. */
		expect("month step May", dom_input_number_fits(element, 676.0) ? "yes" : "no", "yes");
		expect("month step June", dom_input_number_fits(element, 677.0) ? "yes" : "no", "no");
	}

	/* The titles. */
	dom_datetime_month_title(dom_datetime_language("en-US"), 2026, 12, title, sizeof(title));
	expect("English title", title, "December 2026");
	dom_datetime_month_title(dom_datetime_language("ja-JP"), 2026, 12, title, sizeof(title));
	expect("Japanese title", title, "2026\xe5\xb9\xb4" "12\xe6\x9c\x88");
	dom_datetime_month_title(dom_datetime_language("es-ES"), 275760, 9, title, sizeof(title));
	expect("Spanish title", title, "septiembre de 275760");

	page_destroy(page);
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("browser-calendar-host-test: FAIL\n");
		return 1;
	}
	printf("browser-calendar-host-test: PASS\n");
	return 0;
}

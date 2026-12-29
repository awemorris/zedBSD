/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the fields of date and time inputs: what the keys make of
 * them, the value they give, what each of the six languages shows, and how
 * they follow an element's value and attributes.  The expected values are
 * worked out by hand from the rules of the input types.
 */

#include "dom/dom.h"
#include "page/page.h"

#include <stdio.h>
#include <string.h>

/* The bytes a shown field, a box's text and a value take. */
#define TEXT_MAX	256

/* Checks run and failed. */
static unsigned checks;
static unsigned failures;

static void expect(const char *label, const char *actual, const char *expected);
static void make(struct dom_datetime *datetime, int type, const char *language, unsigned parts);
static void load(struct dom_datetime *datetime, const char *value);
static void keys(struct dom_datetime *datetime, const char *line);
static const char *shown(const struct dom_datetime *datetime);
static const char *value(const struct dom_datetime *datetime);
static void languages(void);
static void typing(void);
static void arrows(void);
static void elements(struct page *page);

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

/* Makes empty fields of a type in a language, the first one current, in 2026. */
static void
make(
	struct dom_datetime *datetime,
	int type,
	const char *language,
	unsigned parts)
{
	dom_datetime_build(datetime, type, dom_datetime_language(language), parts);
	datetime->this_year = 2026;
	(void)dom_datetime_move(datetime, 1);
}

/* Loads a value into the fields, keeping the first one current. */
static void
load(
	struct dom_datetime *datetime,
	const char *text)
{
	uint16_t units[TEXT_MAX];
	size_t length;
	size_t index;

	length = strlen(text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	dom_datetime_load(datetime, units, length);
}

/*
 * Presses the keys of a line, one word each: a digit, Tab (the next field),
 * Left, Right, Up, Down, Delete, or one letter.
 */
static void
keys(
	struct dom_datetime *datetime,
	const char *line)
{
	char word[16];
	size_t at;
	size_t length;
	int same;

	at = 0;
	while (line[at] != '\0') {
		/* The next word. */
		while (line[at] == ' ')
			at++;
		length = 0;
		while (line[at] != '\0' && line[at] != ' ' && length + 1U < sizeof(word))
			word[length++] = line[at++];
		word[length] = '\0';
		if (length == 0)
			break;

		/* The key it names. */
		if (length == 1 && word[0] >= '0' && word[0] <= '9') {
			dom_datetime_digit(datetime, word[0] - '0');
			continue;
		}
		if (length == 1) {
			dom_datetime_letter(datetime, word[0]);
			continue;
		}
		same = strcmp(word, "Tab") == 0 || strcmp(word, "Right") == 0;
		if (same) {
			(void)dom_datetime_move(datetime, 1);
			continue;
		}
		if (strcmp(word, "Left") == 0)
			(void)dom_datetime_move(datetime, -1);
		else if (strcmp(word, "Up") == 0)
			dom_datetime_step(datetime, 1);
		else if (strcmp(word, "Down") == 0)
			dom_datetime_step(datetime, 0);
		else if (strcmp(word, "Delete") == 0)
			dom_datetime_clear(datetime);
	}
}

/* Gives the text a box of the fields shows. */
static const char *
shown(
	const struct dom_datetime *datetime)
{
	static char text[TEXT_MAX];
	struct dom_datetime_piece pieces[DOM_DATETIME_PIECE_MAX];
	char field[64];
	int count;
	int index;

	text[0] = '\0';
	count = dom_datetime_pieces(datetime, pieces, DOM_DATETIME_PIECE_MAX);
	for (index = 0; index < count; index++) {
		if (pieces[index].field < 0) {
			strncat(text, pieces[index].literal, sizeof(text) - strlen(text) - 1U);
			continue;
		}
		dom_datetime_field_text(datetime, pieces[index].field, field, sizeof(field));
		strncat(text, field, sizeof(text) - strlen(text) - 1U);
	}
	return text;
}

/* Gives the value the fields make, empty when they name no date. */
static const char *
value(
	const struct dom_datetime *datetime)
{
	static char text[TEXT_MAX];
	uint16_t units[TEXT_MAX];
	double number;
	size_t length;
	size_t index;
	int made;
	int error;

	made = dom_datetime_text(datetime, text, sizeof(text));
	if (!made)
		return "";
	length = strlen(text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	error = dom_input_number(datetime->type, units, length, &number);
	if (error != 0)
		return "";
	return text;
}

/* What the six languages show, empty and filled. */
static void
languages(void)
{
	struct dom_datetime d;

	make(&d, DOM_INPUT_DATE, "en-US", 0);
	expect("en date empty", shown(&d), "mm/dd/yyyy");
	load(&d, "2026-12-05");
	expect("en date", shown(&d), "12/05/2026");
	make(&d, DOM_INPUT_DATE, "ja-JP", 0);
	expect("ja date empty", shown(&d), "\xe5\xb9\xb4/\xe6\x9c\x88/\xe6\x97\xa5");
	load(&d, "2026-12-05");
	expect("ja date", shown(&d), "2026/12/05");
	make(&d, DOM_INPUT_DATE, "zh-CN", 0);
	load(&d, "2026-12-05");
	expect("zh date", shown(&d), "2026/12/05");
	make(&d, DOM_INPUT_DATE, "de-DE", 0);
	expect("de date empty", shown(&d), "TT.MM.JJJJ");
	load(&d, "2026-12-05");
	expect("de date", shown(&d), "05.12.2026");
	make(&d, DOM_INPUT_DATE, "es-ES", 0);
	expect("es date empty", shown(&d), "dd/mm/aaaa");
	make(&d, DOM_INPUT_DATE, "fr-FR", 0);
	expect("fr date empty", shown(&d), "jj/mm/aaaa");
	make(&d, DOM_INPUT_DATE, "it-IT", 0);
	expect("other language reads as en", shown(&d), "mm/dd/yyyy");

	make(&d, DOM_INPUT_MONTH, "en-US", 0);
	expect("en month empty", shown(&d), "--------- ----");
	load(&d, "2026-12");
	expect("en month", shown(&d), "December 2026");
	make(&d, DOM_INPUT_MONTH, "ja-JP", 0);
	load(&d, "2026-12");
	expect("ja month", shown(&d), "2026\xe5\xb9\xb4" "12\xe6\x9c\x88");
	make(&d, DOM_INPUT_MONTH, "es-ES", 0);
	load(&d, "2026-12");
	expect("es month", shown(&d), "diciembre de 2026");

	make(&d, DOM_INPUT_WEEK, "en-US", 0);
	expect("en week empty", shown(&d), "Week --, ----");
	load(&d, "2026-W49");
	expect("en week", shown(&d), "Week 49, 2026");
	make(&d, DOM_INPUT_WEEK, "ja-JP", 0);
	load(&d, "2026-W49");
	expect("ja week", shown(&d), "2026\xe5\xb9\xb4\xe7\xac\xac" "49\xe9\x80\xb1");
	make(&d, DOM_INPUT_WEEK, "zh-CN", 0);
	load(&d, "2026-W49");
	expect("zh week", shown(&d), "2026\xe5\xb9\xb4\xe7\xac\xac" "49\xe5\x91\xa8");
	make(&d, DOM_INPUT_WEEK, "de-DE", 0);
	load(&d, "2026-W49");
	expect("de week", shown(&d), "Woche 49, 2026");
	make(&d, DOM_INPUT_WEEK, "fr-FR", 0);
	load(&d, "2026-W49");
	expect("fr week", shown(&d), "Semaine 49, 2026");

	make(&d, DOM_INPUT_TIME, "en-US", 0);
	expect("en time empty", shown(&d), "--:--\xe2\x80\xaf--");
	load(&d, "14:05");
	expect("en time", shown(&d), "02:05\xe2\x80\xafPM");
	load(&d, "00:30");
	expect("en midnight", shown(&d), "12:30\xe2\x80\xaf" "AM");
	make(&d, DOM_INPUT_TIME, "ja-JP", 0);
	load(&d, "14:05");
	expect("ja time", shown(&d), "14:05");
	make(&d, DOM_INPUT_TIME, "de-DE", DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS);
	expect("de time ms empty", shown(&d), "--:--:--.---");
	load(&d, "14:05:09.5");
	expect("de time ms", shown(&d), "14:05:09.500");

	make(&d, DOM_INPUT_DATETIME_LOCAL, "en-US", 0);
	load(&d, "2026-12-05T14:05");
	expect("en datetime", shown(&d), "12/05/2026, 02:05\xe2\x80\xafPM");
	make(&d, DOM_INPUT_DATETIME_LOCAL, "ja-JP", 0);
	load(&d, "2026-12-05T14:05");
	expect("ja datetime", shown(&d), "2026/12/05 14:05");
}

/* Digits, letters and the moves between fields. */
static void
typing(void)
{
	static const char *const steps[] = { "", "", "", "", "0002-12-05", "0020-12-05", "0202-12-05", "2026-12-05" };
	static const char *const digits[] = { "1", "2", "0", "5", "2", "0", "2", "6" };
	struct dom_datetime d;
	size_t index;

	/* Each year digit makes a value of its own once the month and day are in. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	for (index = 0; index < 8U; index++) {
		keys(&d, digits[index]);
		expect("typing 12052026", value(&d), steps[index]);
	}
	expect("typed box", shown(&d), "12/05/2026");

	/* A max in four digits: a year in the last field rolls on. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	d.year_digits = 4;
	keys(&d, "1 1 1 1 2 0 2 6 7");
	expect("year rolls", value(&d), "0267-11-11");

	/* A day past its month's end: shown, no value. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "2 3 1");
	expect("31 February", shown(&d), "02/31/yyyy");
	keys(&d, "2 0 2 6");
	expect("31 February value", value(&d), "");

	/* 00 counts as empty until a field is left, then takes the least. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "0");
	expect("0 shown", shown(&d), "00/dd/yyyy");
	keys(&d, "Tab 0 Tab");
	expect("0 Tab 0 Tab", shown(&d), "01/01/yyyy");
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "0 0");
	expect("00 month", shown(&d), "01/dd/yyyy");

	/* Numbers past the largest, and the digits that move on at once. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "1 3 3 2");
	expect("13 and 32 clamp", shown(&d), "12/31/yyyy");
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "2 4");
	expect("2 and 4 move on", shown(&d), "02/04/yyyy");

	/* 12 hours: 17 is 5 in the afternoon. */
	make(&d, DOM_INPUT_TIME, "en-US", 0);
	keys(&d, "1 7 2");
	expect("172 shown", shown(&d), "05:02\xe2\x80\xafPM");
	expect("172 value", value(&d), "17:02");
	make(&d, DOM_INPUT_TIME, "en-US", 0);
	load(&d, "14:05");
	keys(&d, "Delete");
	expect("hour deleted", value(&d), "");
	keys(&d, "3");
	expect("hour 3 keeps PM", value(&d), "15:05");
	make(&d, DOM_INPUT_TIME, "en-US", 0);
	keys(&d, "0 0");
	expect("00 hour is 12", shown(&d), "12:--\xe2\x80\xaf--");
	make(&d, DOM_INPUT_TIME, "en-US", 0);
	keys(&d, "Tab Tab 2 1");
	expect("meridiem 2 then 1", shown(&d), "--:--\xe2\x80\xaf" "AM");
	keys(&d, "p");
	expect("p is PM", shown(&d), "--:--\xe2\x80\xafPM");
	keys(&d, "a");
	expect("a is AM", shown(&d), "--:--\xe2\x80\xaf" "AM");

	/* A four digit year moves on to the hour. */
	make(&d, DOM_INPUT_DATETIME_LOCAL, "en-US", 0);
	d.year_digits = 4;
	keys(&d, "Right Right 2 0 2 6 1");
	expect("year then hour", shown(&d), "mm/dd/2026, 01:--\xe2\x80\xaf--");
	make(&d, DOM_INPUT_DATETIME_LOCAL, "en-US", 0);
	keys(&d, "Right Right 2 0 2 6 1");
	expect("six digit year keeps typing", shown(&d), "mm/dd/20261, --:--\xe2\x80\xaf--");
	make(&d, DOM_INPUT_DATE, "ja-JP", 0);
	keys(&d, "3 0 0 0 0 1");
	expect("year past the latest moves on", shown(&d), "30000/01/\xe6\x97\xa5");

	/* Month names by their letters, and digits. */
	make(&d, DOM_INPUT_MONTH, "en-US", 0);
	keys(&d, "d Right 2 0 2 6");
	expect("d is December", value(&d), "2026-12");
	make(&d, DOM_INPUT_MONTH, "en-US", 0);
	keys(&d, "j");
	expect("j is January", shown(&d), "January ----");
	keys(&d, "Right Left m a");
	expect("ma is March", shown(&d), "March ----");
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "j");
	expect("letters only name months", shown(&d), "mm/dd/yyyy");

	/* Weeks wait for a second digit; 53 only in a long year. */
	make(&d, DOM_INPUT_WEEK, "en-US", 0);
	keys(&d, "5 3 2 0 2 6");
	expect("2026-W53", value(&d), "2026-W53");
	make(&d, DOM_INPUT_WEEK, "en-US", 0);
	keys(&d, "5 3 2 0 2 5");
	expect("no week 53 in 2025", value(&d), "");

	/* The ends of the box. */
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "Left 3");
	expect("left stays at the first", shown(&d), "03/dd/yyyy");
}

/* The arrows: their wrapping, empty fields, the minute step and the limits. */
static void
arrows(void)
{
	struct dom_datetime d;

	make(&d, DOM_INPUT_DATE, "en-US", 0);
	keys(&d, "Up Tab Down Tab Up");
	expect("empty fields", shown(&d), "01/31/2026");
	load(&d, "2026-12-31");
	keys(&d, "Left Left Up Tab Up");
	expect("month and day wrap", shown(&d), "01/01/2026");
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	load(&d, "275760-01-01");
	keys(&d, "Tab Tab Up");
	expect("year wraps", shown(&d), "01/01/0001");
	make(&d, DOM_INPUT_DATE, "en-US", 0);
	load(&d, "2024-02-29");
	keys(&d, "Right Right Up");
	expect("year up leaves no date", value(&d), "");
	keys(&d, "Down");
	expect("year down restores it", value(&d), "2024-02-29");

	make(&d, DOM_INPUT_TIME, "en-US", 0);
	keys(&d, "Up Tab Down Tab Down");
	expect("empty time", shown(&d), "01:59\xe2\x80\xafPM");
	load(&d, "11:59");
	keys(&d, "Left Left Up");
	expect("11 AM up is 12 PM", value(&d), "12:59");
	load(&d, "23:00");
	keys(&d, "Up");
	expect("11 PM up is 12 AM", value(&d), "00:00");
	keys(&d, "Tab Down");
	expect("minute wraps", value(&d), "00:59");
	make(&d, DOM_INPUT_TIME, "ja-JP", 0);
	keys(&d, "Down Tab Up");
	expect("24 hours empty", value(&d), "23:00");

	make(&d, DOM_INPUT_TIME, "en-US", 0);
	d.minute_step = 15;
	load(&d, "10:00");
	keys(&d, "Right Up");
	expect("step up", value(&d), "10:15");
	keys(&d, "Up");
	expect("step up again", value(&d), "10:30");
	keys(&d, "7");
	expect("a typed minute", value(&d), "10:07");
	keys(&d, "Left Down");
	expect("step down to the grid", value(&d), "10:00");

	/* The months of a min and a max in one year. */
	make(&d, DOM_INPUT_MONTH, "en-US", 0);
	d.year_fixed = 2026;
	d.month_low = 3;
	d.month_high = 5;
	keys(&d, "Down");
	expect("month down to max", shown(&d), "May ----");
	keys(&d, "Up");
	expect("month round the span", shown(&d), "March ----");
	keys(&d, "Tab Up");
	expect("the one year", value(&d), "2026-03");
}

/* The fields of real inputs: their value, their attributes and their bad input. */
static void
elements(
	struct page *page)
{
	struct dom_element *element;
	struct dom_datetime *d;
	struct wb_units units;
	struct vm_string *name;
	struct vm_string *text;
	char actual[TEXT_MAX];
	size_t index;
	int error;
	int partial;

	wb_units_init(&units);
	error = dom_document_first_id(page->document, "a", &element);
	if (error != 0 || element == NULL) {
		failures++;
		printf("FAIL no element a\n");
		return;
	}
	d = dom_datetime_of(element);
	if (d == NULL) {
		failures++;
		printf("FAIL no fields\n");
		return;
	}
	expect("element box", shown(d), "02/29/2024");
	partial = dom_datetime_partial(element);
	expect("full is not partial", partial ? "1" : "0", "0");
	error = dom_datetime_value(element, &units);
	for (index = 0; index < units.length && index + 1U < sizeof(actual); index++)
		actual[index] = (char)units.data[index];
	actual[index] = '\0';
	expect("element value", error == 0 ? actual : "error", "2024-02-29");
	(void)dom_datetime_move(d, 1);
	(void)dom_datetime_move(d, 1);
	dom_datetime_clear(d);
	partial = dom_datetime_partial(element);
	expect("one empty field is partial", partial ? "1" : "0", "1");
	error = dom_datetime_value(element, &units);
	expect("partial value", error == 0 && units.length == 0 ? "" : "text", "");

	/* A script's value fills the fields again; an empty one empties them. */
	error = dom_input_set_value(element, NULL, 0);
	dom_datetime_read(element);
	expect("cleared", shown(d), "mm/dd/yyyy");
	partial = dom_datetime_partial(element);
	expect("empty is not partial", partial ? "1" : "0", "0");

	/* A type change remakes the fields. */
	name = vm_atom_from_ascii(page->heap, "type");
	text = vm_atom_from_ascii(page->heap, "time");
	if (name != NULL && text != NULL)
		error = dom_element_set_attribute(element, name, text);
	d = dom_datetime_of(element);
	expect("retyped", d != NULL ? shown(d) : "none", "--:--\xe2\x80\xaf--");

	/* A step of seconds adds their field. */
	name = vm_atom_from_ascii(page->heap, "step");
	text = vm_atom_from_ascii(page->heap, "1");
	if (name != NULL && text != NULL)
		error = dom_element_set_attribute(element, name, text);
	d = dom_datetime_of(element);
	expect("seconds by step", d != NULL ? shown(d) : "none", "--:--:--\xe2\x80\xaf--");

	/* A value with seconds shows them, a min and max of one year fix it. */
	error = dom_document_first_id(page->document, "b", &element);
	d = element != NULL ? dom_datetime_of(element) : NULL;
	expect("seconds by value", d != NULL ? shown(d) : "none", "02:05:30\xe2\x80\xafPM");
	error = dom_document_first_id(page->document, "c", &element);
	d = element != NULL ? dom_datetime_of(element) : NULL;
	if (d != NULL) {
		snprintf(actual, sizeof(actual), "%d %d %d %d", d->year_digits, d->year_fixed, d->month_low, d->month_high);
		expect("limits", actual, "4 2026 3 5");
	}
	error = dom_document_first_id(page->document, "t", &element);
	d = element != NULL ? dom_datetime_of(element) : NULL;
	expect("text has no fields", d == NULL ? "none" : "fields", "none");
	wb_units_release(&units);
}

int
main(void)
{
	static const char html[] = "<!DOCTYPE html><body>"
	    "<input id=a type=date value=2024-02-29>"
	    "<input id=b type=time value=14:05:30>"
	    "<input id=c type=date min=2026-03-01 max=2026-05-31>"
	    "<input id=t type=text></body>";
	struct page *page;
	int error;

	languages();
	typing();
	arrows();

	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)html, sizeof(html) - 1U);
	if (error != 0) {
		printf("FAIL page: %d\n", error);
		failures++;
	} else {
		elements(page);
	}
	if (page != NULL)
		page_destroy(page);

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("browser-datetime-model-host-test: FAIL\n");
		return 1;
	}
	printf("browser-datetime-model-host-test: PASS\n");
	return 0;
}

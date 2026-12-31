/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the history's list (see library-rows.h).  The visits are put
 * newest first, taken a day at a time, and a page already shown that day (by
 * its URL) is left out.  A day is a local day, from midnight to midnight.
 */

#include "shell/library-rows.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A day, in ms, when the system cannot say where the local days are. */
#define ROWS_DAY_MS		(24LL * 60LL * 60LL * 1000LL)

/* The smallest table of the pages shown. */
#define ROWS_TABLE_LEAST	16U

/* One visit, as the screen orders them: its moment and its place in the list. */
struct rows_entry {
	int64_t when_ms;
	size_t visit;
};

/* One page shown on a day: the visit shown (plus one; 0 is an empty slot) and the day's number. */
struct rows_shown {
	size_t visit;
	size_t day;
};

static int rows_newer(const void *first, const void *second);
static size_t rows_table_size(size_t count);
static int rows_add_page(struct rows_shown *table, size_t size, const struct history_list *list, size_t visit, size_t day);
static uint64_t rows_hash(const char *url, size_t day);
static int rows_blank(char byte);
static char rows_lower(char byte);
static int rows_has_word(const char *text, const char *word, size_t length);

/*
 * Builds the rows of a list.
 */
int
library_rows_build(
	struct library_rows *rows,
	const struct history_list *list,
	const char *words)
{
	struct rows_entry *entries;
	struct rows_shown *table;
	struct library_row *built;
	struct library_row *row;
	const struct history_visit *visit;
	int64_t from;
	int64_t to;
	size_t size;
	size_t count;
	size_t heading;
	size_t day;
	size_t i;
	int matched;
	int added;

	/* An empty list has no rows. */
	if (list->count == 0U) {
		library_rows_release(rows);
		return 0;
	}

	/* No words match every visit. */
	if (words == NULL)
		words = "";

	/* The order of the screen, the table of the pages shown and room for every row. */
	size = rows_table_size(list->count);
	entries = malloc(list->count * sizeof(*entries));
	table = calloc(size, sizeof(*table));
	built = calloc(list->count * 2U, sizeof(*built));
	if (entries == NULL || table == NULL || built == NULL) {
		free(entries);
		free(table);
		free(built);
		return ENOMEM;
	}

	/* Keeps each visit's moment and place. */
	for (i = 0U; i < list->count; i++) {
		entries[i].when_ms = list->visits[i].when_ms;
		entries[i].visit = i;
	}

	/* Puts the newest first. */
	qsort(entries, list->count, sizeof(*entries), rows_newer);

	/* A day at a time, newest first. */
	count = 0U;
	heading = 0U;
	day = 0U;
	from = 0;
	to = 0;
	for (i = 0U; i < list->count; i++) {
		/* A visit before the day's first moment begins another day. */
		if (day == 0U || entries[i].when_ms < from) {
			library_day(entries[i].when_ms, &from, &to);
			day++;
			heading = 0U;
		}

		/* Only what the words search for. */
		visit = &list->visits[entries[i].visit];
		matched = library_words_match(words, visit->title, visit->url);
		if (!matched)
			continue;

		/* A page is shown once a day, by its newest visit. */
		added = rows_add_page(table, size, list, entries[i].visit, day);
		if (!added)
			continue;

		/* The day's heading comes before its first page. */
		if (heading == 0U) {
			row = &built[count];
			row->heading = 1;
			row->from_ms = from;
			row->to_ms = to;
			row->visit = entries[i].visit;
			count++;
			heading = count;
		}

		/* A row for the visit, under its day's heading. */
		row = &built[count];
		row->from_ms = from;
		row->to_ms = to;
		row->visit = entries[i].visit;
		count++;
		built[heading - 1U].count++;
	}

	/* The sorting and the table are done with. */
	free(entries);
	free(table);

	/* Succeeded: the new rows take the place of the old. */
	free(rows->rows);
	rows->rows = built;
	rows->count = count;
	return 0;
}

/*
 * Frees the rows.
 */
void
library_rows_release(
	struct library_rows *rows)
{
	free(rows->rows);
	rows->rows = NULL;
	rows->count = 0U;
}

/*
 * Tells whether every word is in the title or the URL.
 */
int
library_words_match(
	const char *words,
	const char *title,
	const char *url)
{
	const char *word;
	const char *end;
	size_t length;
	int blank;
	int found;

	/* No words search for everything. */
	if (words == NULL)
		return 1;

	/* Takes the words one by one; each must be somewhere. */
	word = words;
	while (*word != '\0') {
		blank = rows_blank(*word);
		if (blank) {
			word++;
			continue;
		}

		/* Takes one word. */
		end = word;
		while (*end != '\0') {
			blank = rows_blank(*end);
			if (blank)
				break;

			/* Passes the word's byte. */
			end++;
		}

		/* The word's length, and whether the title or the URL holds it. */
		length = (size_t)(end - word);
		found = rows_has_word(title, word, length);
		if (!found)
			found = rows_has_word(url, word, length);

		/* A word neither holds refuses the visit. */
		if (!found)
			return 0;

		/* Goes on after the word. */
		word = end;
	}

	/* Succeeded: every word is there. */
	return 1;
}

/*
 * The local day a moment is in.
 */
void
library_day(
	int64_t when_ms,
	int64_t *from_ms,
	int64_t *to_ms)
{
	struct tm *local;
	struct tm day;
	struct tm next;
	time_t moment;
	time_t first;
	time_t after;

	/* A day of 24 hours when the system cannot say otherwise. */
	*from_ms = when_ms - when_ms % ROWS_DAY_MS;
	*to_ms = *from_ms + ROWS_DAY_MS;

	/* The local calendar's date of the moment; only the window's thread asks. */
	moment = (time_t)(when_ms / 1000);
	if ((int64_t)moment != when_ms / 1000)
		return;

	/* Finds the day of the moment in local time. */
	local = localtime(&moment);
	if (local == NULL)
		return;

	/* Midnight of that day, and midnight of the next; the system says which hour either is. */
	day = *local;
	day.tm_hour = 0;
	day.tm_min = 0;
	day.tm_sec = 0;
	day.tm_isdst = -1;
	next = day;
	next.tm_mday++;
	first = mktime(&day);
	after = mktime(&next);
	if (first == (time_t)-1 || after == (time_t)-1)
		return;

	/* Succeeded: the day, never later than the moment itself. */
	*from_ms = (int64_t)first * 1000;
	if (*from_ms > when_ms)
		*from_ms = when_ms;

	/* The next day's start ends this one. */
	*to_ms = (int64_t)after * 1000;
}

/* Orders visits newest first; of one moment, the one later in the list first. */
static int
rows_newer(
	const void *first,
	const void *second)
{
	const struct rows_entry *a;
	const struct rows_entry *b;

	/* The two visits. */
	a = first;
	b = second;
	if (a->when_ms > b->when_ms)
		return -1;

	/* The later moment sorts first. */
	if (a->when_ms < b->when_ms)
		return 1;

	/* Of one moment, the later visit sorts first. */
	if (a->visit > b->visit)
		return -1;

	/* Of one moment, the earlier visit sorts after. */
	if (a->visit < b->visit)
		return 1;

	/* Both are the same. */
	return 0;
}

/* A power of two at least twice the visits, for the table of the pages shown. */
static size_t
rows_table_size(
	size_t count)
{
	size_t size;

	/* A table twice the count at least, a power of two. */
	size = ROWS_TABLE_LEAST;
	while (size < count * 2U)
		size *= 2U;

	/* Succeeded: the table's size. */
	return size;
}

/* Puts a page into the table of a day: 1 when it was not there, 0 when it was. */
static int
rows_add_page(
	struct rows_shown *table,
	size_t size,
	const struct history_list *list,
	size_t visit,
	size_t day)
{
	const char *url;
	uint64_t hash;
	size_t slot;
	int same;

	/* The URL's place in the table of this day. */
	url = list->visits[visit].url;
	hash = rows_hash(url, day);
	slot = (size_t)hash & (size - 1U);

	/* Looks on from the slot until an empty one; the table is never more than half full. */
	while (table[slot].visit != 0U) {
		if (table[slot].day == day) {
			same = strcmp(list->visits[table[slot].visit - 1U].url, url);
			if (same == 0)
				return 0;
		}

		/* Looks at the next slot. */
		slot = (slot + 1U) & (size - 1U);
	}

	/* Keeps the visit in the free slot. */
	table[slot].visit = visit + 1U;
	table[slot].day = day;

	/* Succeeded: the page is new to the day. */
	return 1;
}

/* A hash of a URL and a day (FNV-1a). */
static uint64_t
rows_hash(
	const char *url,
	size_t day)
{
	uint64_t hash;
	size_t i;

	/* Mixes the day in first. */
	hash = 14695981039346656037ULL ^ (uint64_t)day;
	hash *= 1099511628211ULL;
	for (i = 0U; url[i] != '\0'; i++) {
		hash ^= (uint64_t)(unsigned char)url[i];
		hash *= 1099511628211ULL;
	}

	/* Succeeded: the hash. */
	return hash;
}

/* Tells whether a byte separates words. */
static int
rows_blank(
	char byte)
{
	if (byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' || byte == '\f' || byte == '\v')
		return 1;

	/* Any other byte is not a blank. */
	return 0;
}

/* Lowers an ASCII letter; other bytes are as they are. */
static char
rows_lower(
	char byte)
{
	if (byte >= 'A' && byte <= 'Z')
		return (char)(byte - 'A' + 'a');

	/* Any other byte stays as it is. */
	return byte;
}

/* Tells whether the word of length bytes is in the text, ASCII in either case. */
static int
rows_has_word(
	const char *text,
	const char *word,
	size_t length)
{
	size_t start;
	size_t i;
	char first;
	char second;

	/* Tries each place of the text. */
	for (start = 0U; text[start] != '\0'; start++) {
		for (i = 0U; i < length; i++) {
			first = rows_lower(text[start + i]);
			second = rows_lower(word[i]);
			if (first != second || first == '\0')
				break;
		}

		/* The whole word was found. */
		if (i == length)
			return 1;
	}

	/* Not found. */
	return 0;
}

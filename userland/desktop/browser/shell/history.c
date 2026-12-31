/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form of the browser's history (see history.h).  A line holds one visit
 * with its fields between tabs; a URL holds no control byte or space and a
 * title holds no control byte, so a line cannot be taken apart wrongly.
 */

#include "shell/history.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The start of a history file's header. */
#define HISTORY_MAGIC		"keiland-history "

/* The length of the start of the header. */
#define HISTORY_MAGIC_LENGTH	16U

/* How far back from the end a later title looks for its visit. */
#define HISTORY_RETITLE_BACK	256U

/* The room of visits a list begins with. */
#define HISTORY_ROOM_FIRST	256U

/* The room a moment's digits need, with their end. */
#define HISTORY_NUMBER_ROOM	24U

/* The fields of a line. */
#define HISTORY_FIELDS		4U

static char history_lower(char byte);
static int history_scheme_is(const char *url, const char *scheme);
static int history_url_fits(const char *url, size_t length);
static int history_path_url(const char *path, char **kept);
static const char *history_authority(const char *url);
static int history_number(const char *start, const char *end, uint64_t most, uint64_t *value);
static char *history_copy(const char *start, size_t length);
static int history_add(struct history_list *list, int64_t when_ms, const char *url, size_t url_length, const char *title, size_t title_length);
static int history_retitle(struct history_list *list, int64_t when_ms, const char *url, size_t url_length, const char *title, size_t title_length);
static int history_parse_line(struct history_list *list, const char *line, size_t length);
static char *history_title_copy(const char *title, size_t length);
static size_t history_line_room(const struct history_visit *visit);
static void history_visit_release(struct history_visit *visit);
static int history_time_order(const void *first, const void *second);

/*
 * Gives the URL a visit is kept under.
 */
int
history_url_keep(
	const char *url,
	char **kept)
{
	const char *authority;
	const char *end;
	const char *at;
	const char *scan;
	char *copy;
	size_t length;
	size_t head;
	size_t skip;
	int web;
	int file;
	int fits;
	int error;

	/* Refuses no URL at all. */
	if (url == NULL || url[0] == '\0')
		return ENOTSUP;

	/* A page of this computer is named by its path, which is kept as the file: URL it is opened by. */
	if (url[0] == '/') {
		error = history_path_url(url, kept);
		return error;
	}

	/* Takes only the schemes a page is visited by. */
	web = history_scheme_is(url, "http:");
	if (!web)
		web = history_scheme_is(url, "https:");

	/* A file's URL is taken too. */
	file = history_scheme_is(url, "file:");
	if (!web && !file)
		return ENOTSUP;

	/* Refuses a URL too long or holding a byte that would break a line. */
	length = strlen(url);
	fits = history_url_fits(url, length);
	if (!fits)
		return ENOTSUP;

	/* Finds what of the authority names the user: all up to its last '@'. */
	head = 0U;
	skip = 0U;
	authority = history_authority(url);
	if (web && authority != NULL) {
		end = authority + strcspn(authority, "/?#");
		at = NULL;
		for (scan = authority; scan < end; scan++) {
			if (*scan == '@')
				at = scan;
		}

		/* A name before the '@' is left out of what is kept. */
		if (at != NULL) {
			head = (size_t)(authority - url);
			skip = (size_t)(at + 1 - authority);
		}
	}

	/* Copies the URL without the user's name and password. */
	copy = malloc(length - skip + 1U);
	if (copy == NULL)
		return ENOMEM;

	/* The scheme and what follows the user's name. */
	memcpy(copy, url, head);
	memcpy(copy + head, url + head + skip, length - head - skip + 1U);

	/* Succeeded: the URL to keep. */
	*kept = copy;
	return 0;
}

/*
 * Writes a title as a line holds it.
 */
void
history_title_clean(
	const char *title,
	char *out,
	size_t size)
{
	size_t length;
	size_t limit;
	size_t i;
	unsigned char byte;

	/* An output with no room takes nothing. */
	if (size == 0U)
		return;

	/* Nothing is the empty title. */
	out[0] = '\0';
	if (title == NULL)
		return;

	/* The longest that fits, both in the output and in a title. */
	limit = HISTORY_TITLE_MAX - 1U;
	if (limit > size - 1U)
		limit = size - 1U;

	/* Cuts a long title where a character begins. */
	length = strlen(title);
	if (length > limit) {
		length = limit;
		while (length > 0U && ((unsigned char)title[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* Copies it with the control bytes as spaces. */
	for (i = 0U; i < length; i++) {
		byte = (unsigned char)title[i];
		if (byte < 0x20U || byte == 0x7fU)
			byte = ' ';

		/* Takes the byte, a control byte as a space. */
		out[i] = (char)byte;
	}

	/* Ends the title. */
	out[length] = '\0';
}

/*
 * Builds the line of one visit or of its later title.
 */
int
history_line(
	char kind,
	int64_t when_ms,
	const char *url,
	const char *title,
	char **line,
	size_t *length)
{
	char cleaned[HISTORY_TITLE_MAX];
	char number[HISTORY_NUMBER_ROOM];
	char *kept;
	char *text;
	size_t url_length;
	size_t title_length;
	size_t number_length;
	size_t total;
	int written;
	int error;

	/* Only the two kinds of line, and only a moment from 1970 on. */
	if (kind != 'V' && kind != 'T')
		return EINVAL;

	/* Refuses a moment before 1970. */
	if (when_ms < 0)
		return EINVAL;

	/* The URL as it is kept, and the title as a line holds it. */
	kept = NULL;
	error = history_url_keep(url, &kept);
	if (error != 0)
		return error;

	/* Writes the title as a line holds it. */
	history_title_clean(title, cleaned, sizeof(cleaned));

	/* The room of the kind, the three tabs, the fields and the newline. */
	written = snprintf(number, sizeof(number), "%lld", (long long)when_ms);
	number_length = (size_t)written;
	url_length = strlen(kept);
	title_length = strlen(cleaned);
	total = 1U + 1U + number_length + 1U + url_length + 1U + title_length + 1U;
	text = malloc(total + 1U);
	if (text == NULL) {
		free(kept);
		return ENOMEM;
	}

	/* Writes the line. */
	snprintf(text, total + 1U, "%c\t%s\t%s\t%s\n", kind, number, kept, cleaned);
	free(kept);

	/* Succeeded: the line is the caller's. */
	*line = text;
	*length = total;
	return 0;
}

/*
 * Writes the header's line of a list.
 */
int
history_header(
	const struct history_list *list,
	char *out,
	size_t size)
{
	int written;

	/* The version, the generation and when it was last pruned. */
	written = snprintf(out, size, HISTORY_MAGIC "%u %llu %lld\n", HISTORY_VERSION, (unsigned long long)list->generation, (long long)list->pruned_ms);
	if (written < 0 || (size_t)written >= size)
		return EOVERFLOW;

	/* Succeeded: the header fits. */
	return 0;
}

/*
 * Reads the header of a file's bytes.
 */
int
history_read_header(
	const char *data,
	size_t length,
	uint64_t *generation,
	int64_t *pruned_ms,
	size_t *used)
{
	const char *newline;
	const char *start;
	const char *space;
	size_t within;
	uint64_t version;
	uint64_t made;
	uint64_t pruned;
	int number;
	int same;

	/* What a file that is no history gives: no header, so nothing of it is read. */
	*generation = 0U;
	*pruned_ms = 0;
	*used = 0U;

	/* The name the file begins with. */
	if (length < HISTORY_MAGIC_LENGTH)
		return 0;

	/* Compares the name. */
	same = memcmp(data, HISTORY_MAGIC, HISTORY_MAGIC_LENGTH);
	if (same != 0)
		return 0;

	/* Another version is neither read nor written over. */
	within = length;
	if (within > HISTORY_HEADER_MAX)
		within = HISTORY_HEADER_MAX;

	/* The version follows the name. */
	start = data + HISTORY_MAGIC_LENGTH;
	space = start;
	while (space < data + within && *space != ' ' && *space != '\n')
		space++;

	/* Takes only the version this program writes. */
	number = history_number(start, space, UINT64_MAX, &version);
	if (!number || version != HISTORY_VERSION)
		return ENOTSUP;

	/* A header cut off before its end is no history. */
	newline = memchr(data, '\n', within);
	if (newline == NULL)
		return 0;

	/* The lines begin after the header. */
	*used = (size_t)(newline + 1 - data);

	/* The generation; a header with numbers that cannot be read keeps its lines. */
	if (space >= newline)
		return 0;

	/* Finds the end of the generation. */
	start = space + 1;
	space = start;
	while (space < newline && *space != ' ')
		space++;

	/* A generation that cannot be read is left zero. */
	number = history_number(start, space, UINT64_MAX, &made);
	if (!number)
		return 0;

	/* The file's generation. */
	*generation = made;

	/* When it was last pruned. */
	if (space >= newline)
		return 0;

	/* The moment of the last pruning. */
	start = space + 1;
	number = history_number(start, newline, INT64_MAX, &pruned);
	if (number)
		*pruned_ms = (int64_t)pruned;

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads a file's bytes into a list.
 */
int
history_parse(
	struct history_list *list,
	const char *data,
	size_t length)
{
	const char *line;
	const char *newline;
	size_t used;
	size_t line_length;
	int error;

	/* The header says whether and from where the lines are read. */
	error = history_read_header(data, length, &list->generation, &list->pruned_ms, &used);
	if (error != 0)
		return error;

	/* A header with no lines has nothing more to read. */
	if (used == 0U)
		return 0;

	/* Reads the lines one by one; one with no end is not read. */
	line = data + used;
	while (line < data + length) {
		newline = memchr(line, '\n', (size_t)(data + length - line));
		if (newline == NULL) {
			list->skipped++;
			break;
		}

		/* Takes one line. */
		line_length = (size_t)(newline - line);
		error = history_parse_line(list, line, line_length);
		if (error != 0)
			return error;

		/* Goes on to the next line. */
		line = newline + 1;
	}

	/* Succeeded: the file is read. */
	return 0;
}

/*
 * Writes a list as a whole file's bytes.
 */
int
history_text(
	const struct history_list *list,
	char **text,
	size_t *length)
{
	char header[HISTORY_HEADER_MAX];
	char *out;
	size_t total;
	size_t used;
	size_t i;
	int written;
	int error;

	/* The header comes first. */
	error = history_header(list, header, sizeof(header));
	if (error != 0)
		return error;

	/* Counts the whole length before asking for the room once. */
	total = strlen(header);
	for (i = 0U; i < list->count; i++)
		total += history_line_room(&list->visits[i]);

	/* Holds all the lines at once. */
	out = malloc(total + 1U);
	if (out == NULL)
		return ENOMEM;

	/* Writes the header and then a line per visit, with its latest title. */
	used = strlen(header);
	memcpy(out, header, used);
	for (i = 0U; i < list->count; i++) {
		written = snprintf(out + used, total + 1U - used, "V\t%lld\t%s\t%s\n", (long long)list->visits[i].when_ms, list->visits[i].url, list->visits[i].title);
		used += (size_t)written;
	}

	/* Ends the bytes. */
	out[used] = '\0';

	/* Succeeded: the bytes are the caller's. */
	*text = out;
	*length = used;
	return 0;
}

/*
 * Gives the host of a URL.
 */
size_t
history_host(
	const char *url,
	const char **host)
{
	const char *authority;
	const char *end;
	const char *scan;
	const char *close;
	int web;

	/* No host until one is found. */
	*host = url;

	/* Only a page of the web has a host. */
	web = history_scheme_is(url, "http:");
	if (!web)
		web = history_scheme_is(url, "https:");

	/* A file of this computer has no host. */
	if (!web)
		return 0U;

	/* Finds the authority. */
	authority = history_authority(url);
	if (authority == NULL)
		return 0U;

	/* The authority ends where the path, the query or the fragment begins. */
	end = authority + strcspn(authority, "/?#");

	/* The user's name and password are not part of the host. */
	for (scan = authority; scan < end; scan++) {
		if (*scan == '@')
			authority = scan + 1;
	}

	/* An IPv6 address is within brackets. */
	if (authority < end && *authority == '[') {
		close = memchr(authority, ']', (size_t)(end - authority));
		if (close == NULL)
			return 0U;

		/* An IPv6 address is the host without its brackets. */
		*host = authority + 1;
		return (size_t)(close - authority - 1);
	}

	/* A name or an address ends at its port. */
	scan = authority;
	while (scan < end && *scan != ':')
		scan++;

	/* Succeeded: the host within the URL. */
	*host = authority;
	return (size_t)(scan - authority);
}

/*
 * Tells whether a visit matches every part of what is erased.
 */
int
history_matches(
	const struct history_erase *erase,
	const struct history_visit *visit)
{
	const char *host;
	size_t length;
	size_t wanted;
	size_t i;
	char first;
	char second;
	int same;

	/* The moment: from is taken and to is not. */
	if (visit->when_ms < erase->from_ms)
		return 0;

	/* A visit at or after the end of the span stays. */
	if (visit->when_ms >= erase->to_ms)
		return 0;

	/* The page is exactly the URL. */
	if (erase->url != NULL) {
		same = strcmp(visit->url, erase->url);
		if (same != 0)
			return 0;
	}

	/* The host, in either case of ASCII. */
	if (erase->host != NULL) {
		length = history_host(visit->url, &host);
		wanted = strlen(erase->host);
		if (length == 0U || length != wanted)
			return 0;

		/* Compares the two hosts, letter case apart. */
		for (i = 0U; i < length; i++) {
			first = history_lower(host[i]);
			second = history_lower(erase->host[i]);
			if (first != second)
				return 0;
		}
	}

	/* Succeeded: every part given matches. */
	return 1;
}

/*
 * Takes out the matching visits.
 */
size_t
history_remove(
	struct history_list *list,
	const struct history_erase *erase)
{
	size_t kept;
	size_t removed;
	size_t i;
	int matches;

	/* Moves the ones that stay over the ones that go. */
	kept = 0U;
	for (i = 0U; i < list->count; i++) {
		matches = history_matches(erase, &list->visits[i]);
		if (matches) {
			history_visit_release(&list->visits[i]);
			continue;
		}

		/* Keeps the visit in its new place. */
		list->visits[kept] = list->visits[i];
		kept++;
	}

	/* Counts what went. */
	removed = list->count - kept;
	list->count = kept;

	/* Succeeded: how many went. */
	return removed;
}

/*
 * Takes out the visits that are too old and the oldest beyond the most kept.
 */
size_t
history_prune(
	struct history_list *list,
	int64_t now_ms)
{
	struct history_erase erase;
	int64_t *moments;
	int64_t boundary;
	size_t removed;
	size_t excess;
	size_t older;
	size_t kept;
	size_t i;
	int go;

	/* The ones kept too long go first; a clock at or before 1970 says no age. */
	removed = 0U;
	if (now_ms > 0) {
		erase.from_ms = INT64_MIN;
		erase.to_ms = now_ms - HISTORY_KEPT_MS;
		erase.url = NULL;
		erase.host = NULL;
		removed = history_remove(list, &erase);
	}

	/* Nothing more when the rest is few enough. */
	if (list->count <= HISTORY_KEPT_VISITS)
		return removed;

	/* Finds the moment at the boundary of the oldest beyond the most kept. */
	moments = malloc(list->count * sizeof(*moments));
	if (moments == NULL)
		return removed;

	/* Takes every visit's moment. */
	for (i = 0U; i < list->count; i++)
		moments[i] = list->visits[i].when_ms;

	/* Sorts them, the oldest first, and finds the moment of the oldest visit to keep. */
	qsort(moments, list->count, sizeof(*moments), history_time_order);
	excess = list->count - HISTORY_KEPT_VISITS;
	boundary = moments[excess];
	free(moments);

	/* All older than the boundary go; of those of its moment, the first. */
	older = 0U;
	for (i = 0U; i < list->count; i++) {
		if (list->visits[i].when_ms < boundary)
			older++;
	}

	/* What the moment itself still has to lose. */
	excess -= older;
	kept = 0U;
	for (i = 0U; i < list->count; i++) {
		go = 0;
		if (list->visits[i].when_ms < boundary) {
			go = 1;
		} else if (list->visits[i].when_ms == boundary && excess > 0U) {
			go = 1;
			excess--;
		}

		/* Removes the visit. */
		if (go) {
			history_visit_release(&list->visits[i]);
			removed++;
			continue;
		}

		/* Keeps the visit in its new place. */
		list->visits[kept] = list->visits[i];
		kept++;
	}

	/* What is left. */
	list->count = kept;

	/* Succeeded: how many went. */
	return removed;
}

/*
 * Frees what a list holds.
 */
void
history_release(
	struct history_list *list)
{
	size_t i;

	/* Frees each visit's texts, then the visits. */
	for (i = 0U; i < list->count; i++)
		history_visit_release(&list->visits[i]);

	/* Frees the array and empties the list. */
	free(list->visits);
	memset(list, 0, sizeof(*list));
}

/* Lowers an ASCII letter; other bytes are as they are. */
static char
history_lower(
	char byte)
{
	/* Only the capitals of ASCII change. */
	if (byte >= 'A' && byte <= 'Z')
		return (char)(byte - 'A' + 'a');

	/* Any other byte stays as it is. */
	return byte;
}

/* Tells whether a URL begins with a scheme and its colon, in either case. */
static int
history_scheme_is(
	const char *url,
	const char *scheme)
{
	size_t i;
	char first;

	/* Compares byte by byte; the URL's end differs from the scheme's bytes. */
	for (i = 0U; scheme[i] != '\0'; i++) {
		first = history_lower(url[i]);
		if (first != scheme[i])
			return 0;
	}

	/* Succeeded: the URL begins with it. */
	return 1;
}

/* Tells whether a URL is short enough and holds no space or control byte. */
static int
history_url_fits(
	const char *url,
	size_t length)
{
	size_t i;
	unsigned char byte;

	/* Refuses a URL longer than a line takes. */
	if (length == 0U || length > HISTORY_URL_MAX)
		return 0;

	/* Refuses a byte that would break a line. */
	for (i = 0U; i < length; i++) {
		byte = (unsigned char)url[i];
		if (byte <= 0x20U || byte == 0x7fU)
			return 0;
	}

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Writes an absolute path as a file: URL, percent-encoding the bytes a URL's
 * path does not hold as they are.  Returns ENOTSUP for a URL too long, ENOMEM.
 */
static int
history_path_url(
	const char *path,
	char **kept)
{
	static const char digits[] = "0123456789ABCDEF";
	const char *special;
	char *url;
	size_t length;
	size_t used;
	size_t index;
	unsigned char byte;
	int fits;

	/* Room for the scheme and every byte encoded. */
	length = strlen(path);
	if (length > HISTORY_URL_MAX)
		return ENOTSUP;

	/* The URL itself. */
	url = malloc(sizeof("file://") + 3U * length);
	if (url == NULL)
		return ENOMEM;

	/* The scheme with an empty host, then the path. */
	memcpy(url, "file://", 7U);
	used = 7U;
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)path[index];
		special = strchr(" \"#%<>?^`{}", byte);
		if (byte < 0x20U || byte > 0x7eU || special != NULL) {
			url[used] = '%';
			url[used + 1U] = digits[byte >> 4];
			url[used + 2U] = digits[byte & 0x0fU];
			used += 3U;
		} else {
			url[used] = (char)byte;
			used++;
		}
	}

	/* Ends the string. */
	url[used] = '\0';

	/* The encoded URL must still fit a line. */
	fits = history_url_fits(url, used);
	if (!fits) {
		free(url);
		return ENOTSUP;
	}

	/* Succeeded: the file: URL. */
	*kept = url;
	return 0;
}

/* Where the authority of a URL begins: after the "//" that follows its scheme, or NULL. */
static const char *
history_authority(
	const char *url)
{
	const char *colon;
	int same;

	/* The scheme ends at the first colon. */
	colon = strchr(url, ':');
	if (colon == NULL)
		return NULL;

	/* Only a "//" right after it starts an authority. */
	same = strncmp(colon + 1, "//", 2U);
	if (same != 0)
		return NULL;

	/* Succeeded: the authority. */
	return colon + 3;
}

/* Reads the digits from start to end as a number of at most most. */
static int
history_number(
	const char *start,
	const char *end,
	uint64_t most,
	uint64_t *value)
{
	const char *scan;
	uint64_t total;
	uint64_t digit;

	/* No digits are no number. */
	if (start >= end)
		return 0;

	/* Takes every byte as a digit, without going past the most. */
	total = 0U;
	for (scan = start; scan < end; scan++) {
		if (*scan < '0' || *scan > '9')
			return 0;

		/* Refuses a number above the most. */
		digit = (uint64_t)(*scan - '0');
		if (total > (most - digit) / 10U)
			return 0;

		/* Takes the digit in. */
		total = total * 10U + digit;
	}

	/* Succeeded: the number. */
	*value = total;
	return 1;
}

/* Copies length bytes and ends them. */
static char *
history_copy(
	const char *start,
	size_t length)
{
	char *copy;

	/* The bytes and their end. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;

	/* Ends the copy. */
	memcpy(copy, start, length);
	copy[length] = '\0';

	/* Succeeded: the copy is the caller's. */
	return copy;
}

/* Copies a title of a file, made clean the way a line holds it. */
static char *
history_title_copy(
	const char *title,
	size_t length)
{
	char cleaned[HISTORY_TITLE_MAX];
	char *copy;
	char *result;
	size_t cleaned_length;

	/* The title as its own string. */
	copy = history_copy(title, length);
	if (copy == NULL)
		return NULL;

	/* Cleans it as a line holds it. */
	history_title_clean(copy, cleaned, sizeof(cleaned));
	free(copy);

	/* Keeps the cleaned title. */
	cleaned_length = strlen(cleaned);
	result = history_copy(cleaned, cleaned_length);

	/* Succeeded: the caller's copy, or NULL without memory. */
	return result;
}

/* Adds a visit at the end of a list. */
static int
history_add(
	struct history_list *list,
	int64_t when_ms,
	const char *url,
	size_t url_length,
	const char *title,
	size_t title_length)
{
	struct history_visit *grown;
	struct history_visit *visit;
	char *url_copy;
	char *title_copy;
	size_t room;

	/* Makes room for twice as many when the list is full. */
	if (list->count == list->room) {
		room = list->room * 2U;
		if (room == 0U)
			room = HISTORY_ROOM_FIRST;

		/* Takes a longer array. */
		grown = realloc(list->visits, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The list's array from here on. */
		list->visits = grown;
		list->room = room;
	}

	/* The texts of the visit. */
	url_copy = history_copy(url, url_length);
	if (url_copy == NULL)
		return ENOMEM;

	/* Copies the title as a line holds it. */
	title_copy = history_title_copy(title, title_length);
	if (title_copy == NULL) {
		free(url_copy);
		return ENOMEM;
	}

	/* Takes the next slot. */
	visit = &list->visits[list->count];
	visit->when_ms = when_ms;
	visit->url = url_copy;
	visit->title = title_copy;
	list->count++;

	/* Succeeded: the visit is in the list. */
	return 0;
}

/* Replaces the title of a late visit with the same moment and URL, if any. */
static int
history_retitle(
	struct history_list *list,
	int64_t when_ms,
	const char *url,
	size_t url_length,
	const char *title,
	size_t title_length)
{
	struct history_visit *visit;
	char *title_copy;
	size_t first;
	size_t i;
	size_t length;
	int same;

	/* Looks from the end, only so far back. */
	first = 0U;
	if (list->count > HISTORY_RETITLE_BACK)
		first = list->count - HISTORY_RETITLE_BACK;

	/* Looks from the newest visit back for the one of that moment and URL. */
	for (i = list->count; i > first; i--) {
		visit = &list->visits[i - 1U];
		if (visit->when_ms != when_ms)
			continue;

		/* Takes a URL of the same length. */
		length = strlen(visit->url);
		if (length != url_length)
			continue;

		/* Takes a URL of the same bytes. */
		same = memcmp(visit->url, url, length);
		if (same != 0)
			continue;

		/* Puts the new title in the old one's place. */
		title_copy = history_title_copy(title, title_length);
		if (title_copy == NULL)
			return ENOMEM;

		/* Frees the old title. */
		free(visit->title);
		visit->title = title_copy;
		break;
	}

	/* Succeeded: a title of no visit is dropped. */
	return 0;
}

/* Reads one line, without its newline, into a list; a line that cannot be read is counted. */
static int
history_parse_line(
	struct history_list *list,
	const char *line,
	size_t length)
{
	const char *field[HISTORY_FIELDS];
	size_t size[HISTORY_FIELDS];
	const char *start;
	const char *tab;
	const char *end;
	uint64_t when;
	size_t fields;
	int number;
	int fits;
	int error;

	/* Cuts the line at its tabs; the last field takes the rest. */
	end = line + length;
	start = line;
	fields = 0U;
	while (fields < HISTORY_FIELDS - 1U) {
		tab = memchr(start, '\t', (size_t)(end - start));
		if (tab == NULL)
			break;

		/* Takes the field and goes past its tab. */
		field[fields] = start;
		size[fields] = (size_t)(tab - start);
		fields++;
		start = tab + 1;
	}

	/* The last field ends with the line. */
	field[fields] = start;
	size[fields] = (size_t)(end - start);
	fields++;

	/* A line with too few fields or of another kind is not read. */
	if (fields != HISTORY_FIELDS || size[0] != 1U || (field[0][0] != 'V' && field[0][0] != 'T')) {
		list->skipped++;
		return 0;
	}

	/* The moment is a number, and the URL fits. */
	number = history_number(field[1], field[1] + size[1], INT64_MAX, &when);
	fits = history_url_fits(field[2], size[2]);
	if (!number || !fits) {
		list->skipped++;
		return 0;
	}

	/* A visit is added; a later title goes to its visit. */
	if (field[0][0] == 'V')
		error = history_add(list, (int64_t)when, field[2], size[2], field[3], size[3]);
	else
		error = history_retitle(list, (int64_t)when, field[2], size[2], field[3], size[3]);

	/* Reports that there was no memory. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* The room a visit's line needs, without its end. */
static size_t
history_line_room(
	const struct history_visit *visit)
{
	char number[HISTORY_NUMBER_ROOM];
	size_t url_length;
	size_t title_length;
	int written;

	/* The kind, the three tabs, the newline and the fields. */
	written = snprintf(number, sizeof(number), "%lld", (long long)visit->when_ms);
	url_length = strlen(visit->url);
	title_length = strlen(visit->title);

	/* Succeeded: the most bytes the visit's line takes. */
	return 5U + (size_t)written + url_length + title_length;
}

/* Frees one visit's texts. */
static void
history_visit_release(
	struct history_visit *visit)
{
	free(visit->url);
	free(visit->title);
}

/* Orders two moments for qsort. */
static int
history_time_order(
	const void *first,
	const void *second)
{
	const int64_t *a;
	const int64_t *b;

	/* The two moments. */
	a = first;
	b = second;
	if (*a < *b)
		return -1;

	/* The later moment sorts after. */
	if (*a > *b)
		return 1;

	/* Equal moments. */
	return 0;
}

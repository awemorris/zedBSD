/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A document's outline (its bookmarks) as a flat list of rows: each row's
 * title as UTF-8, how deep it is, and the page and the place on it that it
 * goes to.  A file is not trusted: the tree is walked without recursion, a
 * row seen once is not walked again, and the rows, the depth and the work are
 * bounded.
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The most rows, the deepest a row is, the most items walked, and the longest title in bytes of UTF-8. */
#define OUTLINE_ROWS_MAX	10000U
#define OUTLINE_DEPTH_MAX	32U
#define OUTLINE_STEPS_MAX	200000UL
#define OUTLINE_TITLE_MAX	1024U

/* What stands for a character that cannot be read. */
#define OUTLINE_REPLACEMENT	0xfffdUL

/* The number and generation of an object walked. */
struct outline_reference {
	unsigned long number;
	unsigned long generation;
};

/* The outline while it is read. */
struct outline_state {
	struct pdf_document *document;
	struct pdf_document_outline *outline;
	size_t capacity;

	/* The objects walked, in order of their numbers. */
	struct outline_reference *walked;
	size_t walked_count;
	size_t walked_capacity;

	unsigned long steps;		/* the items walked */
	unsigned long search;		/* the work of looking the destinations up */
};

/* A title while it is written. */
struct outline_title {
	char text[OUTLINE_TITLE_MAX + 1U];
	size_t length;
	int spaced;			/* 1: the last character written was a control's space */
	int full;			/* 1: the next character did not fit */
};

static int outline_walk(struct outline_state *state);
static int outline_item(struct outline_state *state, struct pdf_object *value, struct pdf_object **item);
static int outline_visit(struct outline_state *state, const struct pdf_object *reference, int *walked);
static int outline_row(struct outline_state *state, struct pdf_object *item, unsigned depth);
static int outline_destination(struct outline_state *state, struct pdf_object *item, size_t *page, double *top);
static int outline_read_title(struct outline_state *state, struct pdf_object *item, struct outline_title *title);
static void outline_utf16(struct outline_title *title, const unsigned char *bytes, size_t length);
static void outline_utf8(struct outline_title *title, const unsigned char *bytes, size_t length);
static size_t outline_utf8_character(const unsigned char *bytes, size_t length, unsigned long *character);
static void outline_document_encoding(struct outline_title *title, const unsigned char *bytes, size_t length);
static void outline_add(struct outline_title *title, unsigned long character);
static void outline_finish(struct outline_title *title);

/* The characters of PDFDocEncoding from 0x18 to 0x1f (ISO 32000, Annex D). */
static const uint16_t outline_low[8] = {
	0x02d8, 0x02c7, 0x02c6, 0x02d9, 0x02dd, 0x02db, 0x02da, 0x02dc
};

/* The characters of PDFDocEncoding from 0x80 to 0xa0; 0x9f has none. */
static const uint16_t outline_high[33] = {
	0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044,
	0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018,
	0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x0141, 0x0152, 0x0160,
	0x0178, 0x017d, 0x0131, 0x0142, 0x0153, 0x0161, 0x017e, 0xfffd,
	0x20ac
};

/*
 * Reads a document's outline.
 *
 * A document without an outline, or with a broken one, has as many rows as
 * could be read, which may be none.  The call fails only for a missing
 * argument (EINVAL) and for memory (ENOMEM).
 */
int
pdf_document_outline_open(
	struct pdf_document *document,
	struct pdf_document_outline **outline)
{
	struct outline_state state;
	int error;

	/* Refuses a missing document or place for the answer. */
	if (outline == NULL)
		return EINVAL;
	*outline = NULL;
	if (document == NULL)
		return EINVAL;

	/* Starts an empty list, and walks the tree into it. */
	memset(&state, 0, sizeof(state));
	state.document = document;
	state.outline = calloc(1, sizeof(*state.outline));
	if (state.outline == NULL)
		return ENOMEM;
	error = outline_walk(&state);
	free(state.walked);
	if (error != 0) {
		pdf_document_outline_close(state.outline);
		return error;
	}

	/* Succeeded: outline lists the rows. */
	*outline = state.outline;
	return 0;
}

/*
 * Frees a document's outline.
 *
 * outline may be NULL.
 */
void
pdf_document_outline_close(
	struct pdf_document_outline *outline)
{
	size_t at;

	/* Nothing to free. */
	if (outline == NULL)
		return;

	/* Frees each row's title, then the list. */
	for (at = 0; at < outline->count; at++)
		free((char *)outline->rows[at].title);
	free(outline->rows);
	free(outline);
}

/*
 * Reports what a document asks to be shown beside its pages: its outline,
 * its pages' thumbnails, or nothing.
 *
 * A missing document, a missing or broken PageMode, one that is not a name
 * and one of another name all ask for nothing (PDF_PAGE_MODE_NONE).
 */
unsigned
pdf_document_page_mode(
	struct pdf_document *document)
{
	struct pdf_object *trailer;
	struct pdf_object *catalog;
	struct pdf_object *mode;
	int same;
	int error;

	/* Without a document there is nothing to ask for. */
	if (document == NULL)
		return PDF_PAGE_MODE_NONE;

	/* The catalog, read when the document was opened. */
	pdf_reader_roots(document, &trailer, &catalog);
	if (catalog == NULL)
		return PDF_PAGE_MODE_NONE;

	/* Its PageMode, through a reference; anything but a name asks for nothing. */
	mode = NULL;
	error = pdf_reader_resolve_key(document, catalog, "PageMode", &mode);
	if (error != 0 || mode == NULL || mode->type != PDF_OBJECT_NAME)
		return PDF_PAGE_MODE_NONE;

	/* The outline. */
	if (mode->length == 11U) {
		same = memcmp(mode->bytes, "UseOutlines", 11U);
		if (same == 0)
			return PDF_PAGE_MODE_OUTLINE;
	}

	/* The thumbnails. */
	if (mode->length == 9U) {
		same = memcmp(mode->bytes, "UseThumbs", 9U);
		if (same == 0)
			return PDF_PAGE_MODE_THUMBNAILS;
	}

	/* Any other name, none included, asks for nothing. */
	return PDF_PAGE_MODE_NONE;
}

/* Walks the tree: a row, its children, then its next sibling. */
static int
outline_walk(
	struct outline_state *state)
{
	struct pdf_object *next[OUTLINE_DEPTH_MAX];
	struct pdf_object *trailer;
	struct pdf_object *catalog;
	struct pdf_object *root;
	struct pdf_object *value;
	struct pdf_object *item;
	struct pdf_object *child;
	unsigned depth;
	int error;

	/* The root of the tree; a document without one has no rows. */
	pdf_reader_roots(state->document, &trailer, &catalog);
	value = pdf_object_get(catalog, "Outlines");
	if (value == NULL)
		return 0;
	error = outline_item(state, value, &root);
	if (error != 0)
		return error;
	if (root == NULL)
		return 0;

	/* The item read next at each depth, from the root's first child. */
	next[0] = pdf_object_get(root, "First");
	depth = 1U;
	while (depth > 0U && state->outline->count < OUTLINE_ROWS_MAX && state->steps < OUTLINE_STEPS_MAX) {
		value = next[depth - 1U];
		next[depth - 1U] = NULL;
		if (value == NULL) {
			depth--;
			continue;
		}

		/* An item that cannot be read, or walked before, ends its branch. */
		state->steps++;
		error = outline_item(state, value, &item);
		if (error != 0)
			return error;
		if (item == NULL)
			continue;
		error = outline_row(state, item, depth - 1U);
		if (error != 0)
			return error;

		/* Its next sibling waits while its children are walked. */
		next[depth - 1U] = pdf_object_get(item, "Next");
		child = pdf_object_get(item, "First");
		if (child != NULL && depth < OUTLINE_DEPTH_MAX) {
			next[depth] = child;
			depth++;
		}
	}

	/* Succeeded: the rows are listed. */
	return 0;
}

/* Finds an item's dictionary, NULL for one walked before or not a dictionary. */
static int
outline_item(
	struct outline_state *state,
	struct pdf_object *value,
	struct pdf_object **item)
{
	struct pdf_object *found;
	int walked;
	int error;

	/* An object is walked once, whichever way it is reached. */
	*item = NULL;
	if (value->type == PDF_OBJECT_REFERENCE) {
		error = outline_visit(state, value, &walked);
		if (error != 0)
			return error;
		if (walked)
			return 0;
	}

	/* A broken one is passed over; only memory running out ends the walk. */
	error = pdf_reader_resolve(state->document, value, &found);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || found->type != PDF_OBJECT_DICTIONARY)
		return 0;

	/* Succeeded: item is the dictionary. */
	*item = found;
	return 0;
}

/* Says whether an object was walked, and notes it when it was not. */
static int
outline_visit(
	struct outline_state *state,
	const struct pdf_object *reference,
	int *walked)
{
	struct outline_reference *grown;
	struct outline_reference *entry;
	size_t low;
	size_t high;
	size_t middle;
	size_t capacity;

	/* Looks it up among those walked. */
	*walked = 0;
	low = 0;
	high = state->walked_count;
	while (low < high) {
		middle = low + (high - low) / 2;
		entry = &state->walked[middle];
		if (entry->number == reference->number && entry->generation == reference->generation) {
			*walked = 1;
			return 0;
		}

		if (entry->number < reference->number ||
		    (entry->number == reference->number && entry->generation < reference->generation)) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}

	/* Makes room by doubling. */
	if (state->walked_count == state->walked_capacity) {
		capacity = 64;
		if (state->walked_capacity > 0)
			capacity = state->walked_capacity * 2;
		grown = realloc(state->walked, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		state->walked = grown;
		state->walked_capacity = capacity;
	}

	/* Puts it in its place. */
	memmove(&state->walked[low + 1], &state->walked[low], (state->walked_count - low) * sizeof(state->walked[0]));
	state->walked[low].number = reference->number;
	state->walked[low].generation = reference->generation;
	state->walked_count++;

	/* Succeeded: it is noted. */
	return 0;
}

/* Adds the row of one item. */
static int
outline_row(
	struct outline_state *state,
	struct pdf_object *item,
	unsigned depth)
{
	struct outline_title title;
	struct pdf_outline_row *row;
	struct pdf_outline_row *grown;
	struct pdf_object *count;
	size_t capacity;
	size_t page;
	double top;
	char *text;
	int error;

	/* Its title and where it goes. */
	error = outline_read_title(state, item, &title);
	if (error != 0)
		return error;
	error = outline_destination(state, item, &page, &top);
	if (error != 0)
		return error;

	/* A count below 0 asks for the children to be shown closed. */
	error = pdf_reader_resolve_key(state->document, item, "Count", &count);
	if (error == ENOMEM)
		return ENOMEM;

	/* Makes room by doubling. */
	if (state->outline->count == state->capacity) {
		capacity = 16;
		if (state->capacity > 0)
			capacity = state->capacity * 2;
		grown = realloc(state->outline->rows, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		state->outline->rows = grown;
		state->capacity = capacity;
	}

	/* Fills in the row. */
	text = malloc(title.length + 1U);
	if (text == NULL)
		return ENOMEM;
	memcpy(text, title.text, title.length + 1U);
	row = &state->outline->rows[state->outline->count];
	memset(row, 0, sizeof(*row));
	row->title = text;
	row->page = page;
	row->top = top;
	row->depth = depth;
	if (error == 0 && count->type == PDF_OBJECT_INTEGER && count->integer < 0)
		row->flags = PDF_OUTLINE_CLOSED;
	state->outline->count++;

	/* Succeeded: the row is listed. */
	return 0;
}

/* Reads where an item goes: its destination, else its go-to action's; PDF_OUTLINE_NO_PAGE for neither. */
static int
outline_destination(
	struct outline_state *state,
	struct pdf_object *item,
	size_t *page,
	double *top)
{
	struct pdf_object *destination;
	struct pdf_object *action;
	struct pdf_object *type;
	int matches;
	int error;

	/* Nothing until a page is found. */
	*page = PDF_OUTLINE_NO_PAGE;
	*top = -1.0;

	/* A destination of the item's own takes the place of an action. */
	destination = pdf_object_get(item, "Dest");
	if (destination == NULL) {
		error = pdf_reader_resolve_key(state->document, item, "A", &action);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0 || action->type != PDF_OBJECT_DICTIONARY)
			return 0;
		error = pdf_reader_resolve_key(state->document, action, "S", &type);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0)
			return 0;
		matches = pdf_object_is_name(type, "GoTo");
		if (!matches)
			return 0;
		destination = pdf_object_get(action, "D");
		if (destination == NULL)
			return 0;
	}

	/* One that goes to no page of the document leaves the row without. */
	error = pdf_links_destination(state->document, destination, &state->search, page, top);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		*page = PDF_OUTLINE_NO_PAGE;
		*top = -1.0;
	}

	/* Succeeded: page and top say where the row goes. */
	return 0;
}

/* Reads an item's title as UTF-8 without control characters, the spaces around it off. */
static int
outline_read_title(
	struct outline_state *state,
	struct pdf_object *item,
	struct outline_title *title)
{
	struct pdf_object *string;
	const unsigned char *bytes;
	size_t length;
	int error;

	/* An item without a title has an empty one. */
	memset(title, 0, sizeof(*title));
	error = pdf_reader_resolve_key(state->document, item, "Title", &string);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || string->type != PDF_OBJECT_STRING)
		return 0;

	/* The mark at the start says the encoding; without one it is PDFDocEncoding. */
	bytes = string->bytes;
	length = string->length;
	if (length >= 2 && bytes[0] == 0xfeU && bytes[1] == 0xffU)
		outline_utf16(title, bytes + 2, length - 2);
	else if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU)
		outline_utf8(title, bytes + 3, length - 3);
	else
		outline_document_encoding(title, bytes, length);
	outline_finish(title);

	/* Succeeded: the title is read. */
	return 0;
}

/* Adds a title written in UTF-16BE, leaving out its language escapes. */
static void
outline_utf16(
	struct outline_title *title,
	const unsigned char *bytes,
	size_t length)
{
	unsigned long unit;
	unsigned long low;
	size_t at;
	int escaped;

	/* Each pair of bytes; a language is named between two escape units. */
	escaped = 0;
	for (at = 0; at + 1 < length && !title->full; at += 2) {
		unit = (unsigned long)bytes[at] << 8 | bytes[at + 1];
		if (unit == 0x001bUL) {
			escaped = !escaped;
			continue;
		}

		if (escaped)
			continue;

		/* A surrogate pair is one character; one alone is unreadable. */
		if (unit >= 0xd800UL && unit <= 0xdbffUL && at + 3 < length) {
			low = (unsigned long)bytes[at + 2] << 8 | bytes[at + 3];
			if (low >= 0xdc00UL && low <= 0xdfffUL) {
				unit = 0x10000UL + ((unit - 0xd800UL) << 10) + (low - 0xdc00UL);
				at += 2;
			}
		}

		if (unit >= 0xd800UL && unit <= 0xdfffUL)
			unit = OUTLINE_REPLACEMENT;
		outline_add(title, unit);
	}
}

/* Adds a title written in UTF-8, each byte that does not read as one replaced. */
static void
outline_utf8(
	struct outline_title *title,
	const unsigned char *bytes,
	size_t length)
{
	unsigned long character;
	size_t at;
	size_t used;

	/* One character after another. */
	at = 0;
	while (at < length && !title->full) {
		used = outline_utf8_character(bytes + at, length - at, &character);
		outline_add(title, character);
		at += used;
	}
}

/* Reads the UTF-8 character at bytes; a broken one is the replacement, one byte long. */
static size_t
outline_utf8_character(
	const unsigned char *bytes,
	size_t length,
	unsigned long *character)
{
	unsigned long value;
	unsigned long least;
	size_t size;
	size_t at;

	/* The first byte says how long it is. */
	*character = OUTLINE_REPLACEMENT;
	if (bytes[0] < 0x80U) {
		*character = bytes[0];
		return 1;
	}

	if ((bytes[0] & 0xe0U) == 0xc0U) {
		size = 2;
		least = 0x80UL;
		value = bytes[0] & 0x1fU;
	} else if ((bytes[0] & 0xf0U) == 0xe0U) {
		size = 3;
		least = 0x800UL;
		value = bytes[0] & 0x0fU;
	} else if ((bytes[0] & 0xf8U) == 0xf0U) {
		size = 4;
		least = 0x10000UL;
		value = bytes[0] & 0x07U;
	} else {
		return 1;
	}

	/* The rest are continuation bytes. */
	if (size > length)
		return 1;
	for (at = 1; at < size; at++) {
		if ((bytes[at] & 0xc0U) != 0x80U)
			return 1;
		value = value << 6 | (bytes[at] & 0x3fU);
	}

	/* Too long a form, a surrogate and past the last character are broken. */
	if (value < least || value > 0x10ffffUL || (value >= 0xd800UL && value <= 0xdfffUL))
		return 1;

	/* Succeeded: the character. */
	*character = value;
	return size;
}

/* Adds a title written in PDFDocEncoding. */
static void
outline_document_encoding(
	struct outline_title *title,
	const unsigned char *bytes,
	size_t length)
{
	unsigned long character;
	size_t at;

	/* Each byte; the codes that have no character are unreadable. */
	for (at = 0; at < length && !title->full; at++) {
		character = bytes[at];
		if (character >= 0x18UL && character <= 0x1fUL)
			character = outline_low[character - 0x18UL];
		else if (character >= 0x80UL && character <= 0xa0UL)
			character = outline_high[character - 0x80UL];
		else if (character == 0x7fUL || character == 0xadUL)
			character = OUTLINE_REPLACEMENT;
		outline_add(title, character);
	}
}

/* Adds one character as UTF-8; a run of controls and line ends is one space, and none starts the title. */
static void
outline_add(
	struct outline_title *title,
	unsigned long character)
{
	char bytes[4];
	size_t size;
	int control;

	/* A control, or a line or paragraph separator. */
	control = character < 0x20UL || (character >= 0x7fUL && character <= 0x9fUL) || character == 0x2028UL || character == 0x2029UL;
	if (control) {
		if (title->spaced)
			return;
		character = 0x20UL;
	}

	if (character == 0x20UL && title->length == 0)
		return;

	/* The bytes of the character. */
	if (character < 0x80UL) {
		bytes[0] = (char)character;
		size = 1;
	} else if (character < 0x800UL) {
		bytes[0] = (char)(0xc0UL | character >> 6);
		bytes[1] = (char)(0x80UL | (character & 0x3fUL));
		size = 2;
	} else if (character < 0x10000UL) {
		bytes[0] = (char)(0xe0UL | character >> 12);
		bytes[1] = (char)(0x80UL | (character >> 6 & 0x3fUL));
		bytes[2] = (char)(0x80UL | (character & 0x3fUL));
		size = 3;
	} else {
		bytes[0] = (char)(0xf0UL | character >> 18);
		bytes[1] = (char)(0x80UL | (character >> 12 & 0x3fUL));
		bytes[2] = (char)(0x80UL | (character >> 6 & 0x3fUL));
		bytes[3] = (char)(0x80UL | (character & 0x3fUL));
		size = 4;
	}

	/* A title is cut between two characters. */
	if (size > OUTLINE_TITLE_MAX - title->length) {
		title->full = 1;
		return;
	}

	memcpy(title->text + title->length, bytes, size);
	title->length += size;
	title->spaced = control;
}

/* Takes off the spaces at the end and ends the string. */
static void
outline_finish(
	struct outline_title *title)
{
	/* No space ends a title. */
	while (title->length > 0 && title->text[title->length - 1] == ' ')
		title->length--;
	title->text[title->length] = '\0';
}

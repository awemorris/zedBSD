/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text directives of a URL's fragment directive (page/text-directive.h,
 * Text Fragments, https://wicg.github.io/scroll-to-text-fragment/).
 *
 * The document's text is collected from the flat tree with each element's
 * style, with no layout: what display: none and the like leave out is
 * skipped and the text goes on, and a block parts it (a unit of 0, which no
 * words cross, though the terms of one directive may stand on both sides).
 * The text and the terms are folded as find in the page folds them
 * (page/find-text.h), each term is matched once over the whole text, and the
 * places are tried in order by the standard's rules for a directive's
 * prefix, start, end and suffix and the bounds of words around them.
 *
 * Words are those of UAX #29 (text/segment.h), but a run of ideographs or of
 * hiragana, which the segments join for want of a dictionary, parts between
 * any two of its characters, so that a term of part of such a sentence is
 * found.
 */

#include "page/text-directive.h"

#include "bind/internal.h"
#include "css/css.h"
#include "net/net.h"
#include "page/find-text.h"
#include "text/segment.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most units of a document's text that are looked through. */
#define DIRECTIVE_TEXT_MAX	4000000U

/* A part of the collected text: a text node's data, copied from a unit on. */
struct directive_part {
	struct dom_node *node;
	uint32_t at;
	uint32_t count;
};

/* An element the walk is inside: what its children take from it. */
struct directive_level {
	int visible;
	int block;
	int container;
};

/* What the collecting of one document's text holds. */
struct directive_gather {
	struct bind_window *window;
	struct wb_units text;
	struct wb_vector parts;		/* struct directive_part, by at */
	struct wb_vector levels;	/* struct directive_level */
	struct css_style *style;
};

/* The bounds of the words of one block of the text, from its first unit to after its last. */
struct directive_words {
	uint32_t from;
	uint32_t to;
	struct wb_vector at;		/* uint32_t, rising */
	int made;
};

/* One search: the text, its keys, the places of the directive's terms, and the block's words. */
struct directive_search {
	const struct wb_units *text;
	const struct find_keys *keys;
	struct wb_vector prefix;	/* struct find_place, as are the next three */
	struct wb_vector start;
	struct wb_vector end;
	struct wb_vector suffix;
	struct directive_words words;
	int error;
};

static int directive_parse_one(const char *item, size_t length, struct wb_vector *directives);
static int directive_term(const char *text, size_t length, struct wb_units *units);
static void directive_free(struct text_directive *directive);
static int directive_keys(const struct wb_units *text, struct find_keys *keys);
static int directive_places(const struct find_keys *keys, const struct wb_units *term, struct wb_vector *places);
static int directive_search(struct directive_search *search, const struct text_directive *directive, struct text_directive_span *span);
static int directive_end(struct directive_search *search, const struct text_directive *directive, uint32_t from, struct text_directive_span *span);
static int directive_suffix(struct directive_search *search, uint32_t after);
static size_t directive_first(const struct wb_vector *places, uint32_t from);
static uint32_t directive_next_text(const struct find_keys *keys, uint32_t after);
static int directive_bounded(struct directive_search *search, uint32_t at, uint32_t unit);
static int directive_words_make(struct directive_search *search, uint32_t unit);
static int directive_unspaced(uint16_t unit);
static int directive_follows(uint16_t unit);
static int directive_collect(struct directive_gather *gather);
static int directive_enter(struct directive_gather *gather, struct dom_node *node, int *descend);
static int directive_enter_element(struct directive_gather *gather, struct dom_element *element, int *descend);
static int directive_leave(struct directive_gather *gather);
static int directive_skipped(const struct dom_element *element);
static int directive_append_text(struct directive_gather *gather, struct dom_node *node);
static int directive_append_unit(struct directive_gather *gather, uint16_t unit);
static struct dom_node *directive_first_child(const struct dom_node *node);
static struct dom_node *directive_next_sibling(const struct dom_node *node);
static size_t directive_part_at(const struct wb_vector *parts, uint32_t unit);
static int directive_place(const struct directive_gather *gather, const struct text_directive_span *span, struct text_directive_place *place);

/*
 * Reads the text directives of a fragment directive's value (the text after
 * ":~:"), appending each valid one to `directives` (struct text_directive);
 * the other items and the invalid directives are left out.  The vector is
 * released with text_directives_release().  Returns 0 or ENOMEM.
 */
int
text_directives_parse(
	const char *value,
	struct wb_vector *directives)
{
	const char *item;
	const char *next;
	size_t length;
	int text;
	int error;

	/* One item at a time, parted by ampersands. */
	for (item = value; item != NULL; item = next) {
		length = 0;
		while (item[length] != '\0' && item[length] != '&')
			length++;
		next = item[length] == '&' ? item + length + 1U : NULL;

		/* Only text directives are known. */
		if (length < 5U)
			continue;
		text = memcmp(item, "text=", 5U);
		if (text != 0)
			continue;
		error = directive_parse_one(item + 5, length - 5U, directives);
		if (error != 0)
			return error;
	}

	/* Succeeded: the directives are read. */
	return 0;
}

/* Frees the directives of a parse and leaves the vector empty. */
void
text_directives_release(
	struct wb_vector *directives)
{
	struct text_directive *directive;
	size_t index;

	/* The terms of each, then the vector. */
	for (index = 0; index < directives->count; index++) {
		directive = wb_vector_at(directives, index);
		directive_free(directive);
	}
	wb_vector_release(directives);
}

/*
 * Looks for each directive in a collected text (a unit of 0 where it is
 * parted) and appends to `spans` (struct text_directive_span) where each one
 * that is found stands, in the directives' order.  Returns 0 or ENOMEM.
 */
int
text_directives_match(
	const struct wb_units *text,
	const struct wb_vector *directives,
	struct wb_vector *spans)
{
	struct directive_search search;
	struct text_directive_span span;
	const struct text_directive *directive;
	struct find_keys keys;
	size_t index;
	int found;
	int error;

	/* The text is folded into keys once, for every directive. */
	memset(&keys, 0, sizeof(keys));
	error = directive_keys(text, &keys);

	/* Each directive's terms are matched, and their places tried in order. */
	memset(&search, 0, sizeof(search));
	search.text = text;
	search.keys = &keys;
	wb_vector_init(&search.words.at, sizeof(uint32_t));
	for (index = 0; error == 0 && index < directives->count; index++) {
		directive = wb_vector_at(directives, index);
		wb_vector_init(&search.prefix, sizeof(struct find_place));
		wb_vector_init(&search.start, sizeof(struct find_place));
		wb_vector_init(&search.end, sizeof(struct find_place));
		wb_vector_init(&search.suffix, sizeof(struct find_place));
		error = directive_places(&keys, &directive->prefix, &search.prefix);
		if (error == 0)
			error = directive_places(&keys, &directive->start, &search.start);
		if (error == 0)
			error = directive_places(&keys, &directive->end, &search.end);
		if (error == 0)
			error = directive_places(&keys, &directive->suffix, &search.suffix);
		if (error == 0) {
			found = directive_search(&search, directive, &span);
			error = search.error;
			if (error == 0 && found)
				error = wb_vector_push(spans, &span);
		}
		wb_vector_release(&search.prefix);
		wb_vector_release(&search.start);
		wb_vector_release(&search.end);
		wb_vector_release(&search.suffix);
	}
	wb_vector_release(&search.words.at);
	find_keys_release(&keys);

	/* Succeeded or not: what was found is in the spans. */
	return error;
}

/*
 * Looks for each directive in the text of a window's document and appends to
 * `places` (struct text_directive_place) where each one found stands, in the
 * directives' order.  Runs no script.  Returns 0 or ENOMEM.
 */
int
text_directives_find(
	struct bind_window *window,
	const struct wb_vector *directives,
	struct wb_vector *places)
{
	struct directive_gather gather;
	struct wb_vector spans;
	struct text_directive_place place;
	size_t index;
	int found;
	int error;

	/* Nothing to look for, or nowhere. */
	if (directives->count == 0 || window->document == NULL)
		return 0;

	/* The document's text. */
	memset(&gather, 0, sizeof(gather));
	gather.window = window;
	wb_units_init(&gather.text);
	wb_vector_init(&gather.parts, sizeof(struct directive_part));
	wb_vector_init(&gather.levels, sizeof(struct directive_level));
	wb_vector_init(&spans, sizeof(struct text_directive_span));
	error = directive_collect(&gather);

	/* The directives in it, and the text nodes of where each stands. */
	if (error == 0)
		error = text_directives_match(&gather.text, directives, &spans);
	for (index = 0; error == 0 && index < spans.count; index++) {
		found = directive_place(&gather, wb_vector_at(&spans, index), &place);
		if (found)
			error = wb_vector_push(places, &place);
	}
	wb_vector_release(&spans);
	wb_vector_release(&gather.levels);
	wb_vector_release(&gather.parts);
	wb_units_release(&gather.text);

	/* Succeeded or not: what was found is in the places. */
	return error;
}

/* Reads one directive's terms after "text=" and appends it, unless it is invalid. */
static int
directive_parse_one(
	const char *item,
	size_t length,
	struct wb_vector *directives)
{
	struct text_directive directive;
	const char *terms[5];
	size_t sizes[5];
	const char *comma;
	const char *hyphen;
	size_t count;
	size_t first;
	size_t last;
	size_t index;
	int error;

	/* Up to four terms parted by commas, none of them empty. */
	count = 0;
	while (count < 5U) {
		comma = memchr(item, ',', length);
		terms[count] = item;
		sizes[count] = comma != NULL ? (size_t)(comma - item) : length;
		if (sizes[count] == 0)
			return 0;
		count++;
		if (comma == NULL)
			break;
		length -= (size_t)(comma + 1 - item);
		item = comma + 1;
	}
	if (count > 4U)
		return 0;

	/* A first term that ends with a hyphen is the prefix, a last one that begins with one the suffix. */
	memset(&directive, 0, sizeof(directive));
	wb_units_init(&directive.prefix);
	wb_units_init(&directive.start);
	wb_units_init(&directive.end);
	wb_units_init(&directive.suffix);
	first = 0;
	last = count;
	error = 0;
	if (terms[0][sizes[0] - 1U] == '-') {
		error = directive_term(terms[0], sizes[0] - 1U, &directive.prefix);
		first = 1;
	}
	if (error == 0 && last > first && terms[last - 1U][0] == '-') {
		error = directive_term(terms[last - 1U] + 1, sizes[last - 1U] - 1U, &directive.suffix);
		last--;
	}

	/* What is left is the start, and the end when there are two; no term holds a hyphen of its own. */
	if (error == 0 && (last == first || last - first > 2U))
		error = EINVAL;
	for (index = first; error == 0 && index < last; index++) {
		hyphen = memchr(terms[index], '-', sizes[index]);
		if (hyphen != NULL)
			error = EINVAL;
	}
	if (error == 0)
		error = directive_term(terms[first], sizes[first], &directive.start);
	if (error == 0 && last - first == 2U)
		error = directive_term(terms[first + 1U], sizes[first + 1U], &directive.end);
	if (error == 0)
		error = wb_vector_push(directives, &directive);

	/* An invalid directive is left out. */
	if (error != 0) {
		directive_free(&directive);
		if (error == EINVAL)
			return 0;
		return error;
	}

	/* Succeeded: the directive is kept. */
	return 0;
}

/* Decodes one term into UTF-16: EINVAL for one that is empty or holds a hyphen as it is written. */
static int
directive_term(
	const char *text,
	size_t length,
	struct wb_units *units)
{
	struct wb_buffer decoded;
	const char *hyphen;
	int error;

	/* A hyphen of the text itself has to be percent-encoded. */
	if (length == 0U)
		return EINVAL;
	hyphen = memchr(text, '-', length);
	if (hyphen != NULL)
		return EINVAL;

	/* The percent escapes, then the bytes as UTF-8. */
	wb_buffer_init(&decoded);
	error = net_percent_decode(text, length, &decoded);
	if (error == 0)
		error = wb_utf8_to_units(decoded.data, decoded.length, units);
	wb_buffer_release(&decoded);
	if (error != 0)
		return error;

	/* A term that decodes to nothing is none. */
	if (units->length == 0U)
		return EINVAL;

	/* Succeeded: the term is there. */
	return 0;
}

/* Frees the terms of one directive. */
static void
directive_free(
	struct text_directive *directive)
{
	/* The four terms. */
	wb_units_release(&directive->prefix);
	wb_units_release(&directive->start);
	wb_units_release(&directive->end);
	wb_units_release(&directive->suffix);
}

/* Folds a whole text into keys. */
static int
directive_keys(
	const struct wb_units *text,
	struct find_keys *keys)
{
	struct find_folding folding;
	int done;
	int error;

	/* The text is folded as find in the page folds it, cases and accents alike. */
	find_text_begin(&folding, text->data, (uint32_t)text->length, 0U);
	done = 0;
	while (!done) {
		error = find_text_fold(&folding, keys, UINT32_MAX, &done);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is folded. */
	return 0;
}

/* Finds every place a term stands at in the keys, those that overlap too; no term, no places. */
static int
directive_places(
	const struct find_keys *keys,
	const struct wb_units *term,
	struct wb_vector *places)
{
	struct find_words words;
	struct find_matching matching;
	int error;

	/* A term that is not given. */
	if (term->length == 0U)
		return 0;

	/* The term's keys, matched over the whole text. */
	error = find_words_make(&words, term->data, (uint32_t)term->length, 0U);
	if (error != 0)
		return error;
	memset(&matching, 0, sizeof(matching));
	matching.overlapping = 1;
	error = find_text_match(&matching, keys, &words, keys->count, places);
	find_words_release(&words);
	if (error != 0)
		return error;

	/* Succeeded: the places are in order. */
	return 0;
}

/*
 * Tries the places of a directive's terms in order: the start (after its
 * prefix), then its end and suffix.  Returns 1 with the span, or 0 when there
 * is none (search->error says when memory ran out).
 */
static int
directive_search(
	struct directive_search *search,
	const struct text_directive *directive,
	struct text_directive_span *span)
{
	const struct find_place *place;
	const struct find_place *start;
	uint32_t from;
	uint32_t next;
	uint32_t to;
	size_t index;
	int bounded;
	int suffixed;
	int found;

	from = 0;
	start = NULL;
	while (search->error == 0) {
		/* The next place of the prefix, at a word's beginning, and the start right after it. */
		if (directive->prefix.length != 0U) {
			index = directive_first(&search->prefix, from);
			bounded = 0;
			for (; index < search->prefix.count && !bounded && search->error == 0; index++) {
				place = wb_vector_at(&search->prefix, index);
				bounded = directive_bounded(search, place->from, place->from);
			}
			if (!bounded)
				return 0;
			from = place->from + 1U;
			next = directive_next_text(search->keys, place->to);
			index = directive_first(&search->start, next);
			if (index >= search->start.count)
				continue;
			start = wb_vector_at(&search->start, index);
			if (start->from != next)
				continue;
		} else {
			/* Or the next place of the start, at a word's beginning. */
			index = directive_first(&search->start, from);
			bounded = 0;
			for (; index < search->start.count && !bounded && search->error == 0; index++) {
				start = wb_vector_at(&search->start, index);
				bounded = directive_bounded(search, start->from, start->from);
			}
			if (!bounded)
				return 0;
			from = start->from + 1U;
		}

		/* The start ends at a word's end when an end follows, or nothing does. */
		to = start->to;
		if (directive->end.length != 0U || directive->suffix.length == 0U) {
			bounded = directive_bounded(search, to, to - 1U);
			if (!bounded)
				continue;
		}
		span->from = start->from;
		span->to = to;

		/* An end after it, if the directive has one: when none fits, no later start will. */
		if (directive->end.length != 0U) {
			found = directive_end(search, directive, to, span);
			return found;
		}

		/* Or the suffix right after the start. */
		if (directive->suffix.length != 0U) {
			suffixed = directive_suffix(search, to);
			if (!suffixed)
				continue;
		}

		/* Succeeded: the start's place is the span. */
		return 1;
	}

	/* Memory ran out. */
	return 0;
}

/* Finds the first end after `from` that fits (and the suffix after it, when there is one) and ends the span there. */
static int
directive_end(
	struct directive_search *search,
	const struct text_directive *directive,
	uint32_t from,
	struct text_directive_span *span)
{
	const struct find_place *end;
	size_t index;
	int bounded;
	int suffixed;

	/* Each end after the start in turn. */
	for (index = directive_first(&search->end, from); index < search->end.count && search->error == 0; index++) {
		end = wb_vector_at(&search->end, index);
		bounded = directive_bounded(search, end->from, end->from);
		if (!bounded)
			continue;

		/* Without a suffix the end has to end a word; with one, the suffix has to follow it. */
		if (directive->suffix.length == 0U) {
			bounded = directive_bounded(search, end->to, end->to - 1U);
			if (!bounded)
				continue;
		} else {
			suffixed = directive_suffix(search, end->to);
			if (!suffixed)
				continue;
		}

		/* Succeeded: the span goes on to this end. */
		span->to = end->to;
		return 1;
	}

	/* No end fits. */
	return 0;
}

/* Tells whether the suffix stands at the next text after a unit, and ends a word there. */
static int
directive_suffix(
	struct directive_search *search,
	uint32_t after)
{
	const struct find_place *suffix;
	uint32_t next;
	size_t index;
	int bounded;

	/* The suffix at the next character that is not white space. */
	next = directive_next_text(search->keys, after);
	index = directive_first(&search->suffix, next);
	if (index >= search->suffix.count)
		return 0;
	suffix = wb_vector_at(&search->suffix, index);
	if (suffix->from != next)
		return 0;

	/* It has to end a word. */
	bounded = directive_bounded(search, suffix->to, suffix->to - 1U);
	return bounded;
}

/* Gives the first place (of a rising list) that begins at or after a unit; the count when none does. */
static size_t
directive_first(
	const struct wb_vector *places,
	uint32_t from)
{
	const struct find_place *place;
	size_t low;
	size_t high;
	size_t middle;

	/* The places are matched in order, all of one length. */
	low = 0;
	high = places->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		place = wb_vector_at(places, middle);
		if (place->from < from)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Succeeded: its number. */
	return low;
}

/* Gives the unit of the first key at or after a unit that is neither white space nor a parting; UINT32_MAX at the end. */
static uint32_t
directive_next_text(
	const struct find_keys *keys,
	uint32_t after)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The keys come in the order of their units. */
	low = 0;
	high = keys->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (keys->from[middle] < after)
			low = middle + 1U;
		else
			high = middle;
	}
	while (low < keys->count && (keys->keys[low] == ' ' || keys->keys[low] == 0))
		low++;
	if (low >= keys->count)
		return UINT32_MAX;

	/* Succeeded: where the next text is. */
	return keys->from[low];
}

/* Tells whether a word begins or ends at a unit, in the block of the unit `unit` (one of the word's). */
static int
directive_bounded(
	struct directive_search *search,
	uint32_t at,
	uint32_t unit)
{
	const uint32_t *bounds;
	const uint16_t *units;
	size_t low;
	size_t high;
	size_t middle;
	int follows;
	int before;
	int after;
	int error;

	/* The words of the block the unit is in; its ends bound words. */
	error = directive_words_make(search, unit);
	if (error != 0) {
		search->error = error;
		return 0;
	}
	if (at <= search->words.from || at >= search->words.to)
		return 1;

	/* No word parts before a mark that repeats or changes the character before it. */
	units = search->text->data;
	follows = directive_follows(units[at]);
	if (follows)
		return 0;

	/* Ideographs, and hiragana, written without spaces, part between any two of them. */
	before = directive_unspaced(units[at - 1U]);
	after = directive_unspaced(units[at]);
	if (before != 0 && before == after)
		return 1;

	/* Otherwise a bound of the word segments. */
	bounds = search->words.at.items;
	low = 0;
	high = search->words.at.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (bounds[middle] < at)
			low = middle + 1U;
		else
			high = middle;
	}
	if (low < search->words.at.count && bounds[low] == at)
		return 1;

	/* Inside a word. */
	return 0;
}

/* Divides the block a unit is in into words, unless the block divided last holds it. */
static int
directive_words_make(
	struct directive_search *search,
	uint32_t unit)
{
	struct directive_words *words;
	const uint16_t *text;
	uint32_t from;
	uint32_t to;
	uint32_t at;
	size_t end;
	int word_like;
	int error;

	/* The block divided last. */
	words = &search->words;
	if (words->made && unit >= words->from && unit < words->to)
		return 0;

	/* The block around the unit, between the units of 0 that part the text. */
	text = search->text->data;
	for (from = unit; from > 0 && text[from - 1U] != 0; from--)
		continue;
	for (to = unit; to < search->text->length && text[to] != 0; to++)
		continue;

	/* Its words' ends. */
	words->made = 0;
	words->at.count = 0;
	end = 0;
	while (from + end < to) {
		end = text_segment_end(text + from, to - from, end, TEXT_SEGMENT_WORD, &word_like);
		at = from + (uint32_t)end;
		error = wb_vector_push(&words->at, &at);
		if (error != 0)
			return error;
	}
	words->from = from;
	words->to = to;
	words->made = 1;

	/* Succeeded: the block's words are known. */
	return 0;
}

/* Gives the script of a unit that the word segments join without spaces: 1 ideographs, 2 hiragana, else 0. */
static int
directive_unspaced(
	uint16_t unit)
{
	/* The unified ideographs, their extension A and the compatibility ones. */
	if ((unit >= 0x3400 && unit <= 0x9fff) || (unit >= 0xf900 && unit <= 0xfaff))
		return 1;

	/* Hiragana. */
	if (unit >= 0x3041 && unit <= 0x309f)
		return 2;

	/* Anything else is divided as words are. */
	return 0;
}

/* Tells whether a unit goes with the character before it: an iteration mark or a combining mark. */
static int
directive_follows(
	uint16_t unit)
{
	/* The iteration marks of ideographs and hiragana. */
	if (unit == 0x3005 || unit == 0x303b || unit == 0x309d || unit == 0x309e)
		return 1;

	/* The combining marks of kana and of Latin, Greek and Cyrillic letters. */
	if (unit == 0x3099 || unit == 0x309a || (unit >= 0x0300 && unit <= 0x036f))
		return 1;

	/* Anything else may begin a word. */
	return 0;
}

/* Collects the text of the window's document, walking its flat tree. */
static int
directive_collect(
	struct directive_gather *gather)
{
	struct dom_node *root;
	struct dom_node *walk;
	struct dom_node *next;
	struct dom_node *child;
	int descend;
	int error;

	/* The root element. */
	for (root = gather->window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;
	if (root == NULL)
		return 0;
	gather->style = malloc(sizeof(*gather->style));
	if (gather->style == NULL)
		return ENOMEM;

	/* Depth first, going back up through the flat parents: the page says how deep the tree is. */
	walk = root;
	error = 0;
	while (error == 0 && gather->text.length < DIRECTIVE_TEXT_MAX) {
		error = directive_enter(gather, walk, &descend);
		if (error != 0)
			break;
		if (descend) {
			child = directive_first_child(walk);
			if (child != NULL) {
				walk = child;
				continue;
			}
			error = directive_leave(gather);
		}

		/* The next node: a sibling of this one, or of the nearest ancestor that has one. */
		next = NULL;
		while (error == 0 && walk != root) {
			next = directive_next_sibling(walk);
			if (next != NULL)
				break;
			walk = dom_flat_parent(walk);
			error = directive_leave(gather);
		}
		if (next == NULL)
			break;
		walk = next;
	}
	free(gather->style);
	gather->style = NULL;

	/* Succeeded or not: the text is collected this far. */
	return error;
}

/* Takes a node into the text; *descend says whether its children are walked (and a level was entered for them). */
static int
directive_enter(
	struct directive_gather *gather,
	struct dom_node *node,
	int *descend)
{
	const struct directive_level *level;
	int error;

	/* Text stands when its parent is visible. */
	*descend = 0;
	if (node->type == DOM_TEXT) {
		if (gather->levels.count != 0U) {
			level = wb_vector_at(&gather->levels, gather->levels.count - 1U);
			if (!level->visible)
				return 0;
		}
		error = directive_append_text(gather, node);
		return error;
	}

	/* Elements may be skipped, part the text and hold more; anything else holds no text. */
	if (node->type != DOM_ELEMENT)
		return 0;
	error = directive_enter_element(gather, (struct dom_element *)node, descend);
	return error;
}

/* Judges an element by its style, parts the text before a block and enters its level. */
static int
directive_enter_element(
	struct directive_gather *gather,
	struct dom_element *element,
	int *descend)
{
	const struct directive_level *above;
	struct directive_level level;
	int display;
	int visible;
	int container;
	int skipped;
	int br;
	int error;

	/* What the element above gives. */
	visible = 1;
	container = 0;
	if (gather->levels.count != 0U) {
		above = wb_vector_at(&gather->levels, gather->levels.count - 1U);
		visible = above->visible;
		container = above->container;
	}

	/* The element's style; one the engine keeps none of is taken as inline. */
	display = CSS_DISPLAY_INLINE;
	error = bind_element_style(gather->window, element, gather->style);
	if (error == 0) {
		display = gather->style->display;
		visible = gather->style->visibility == 0;
	} else if (error != ENOENT) {
		return error;
	}

	/* What is not rendered as text is skipped and the text goes on; a br counts as one space. */
	if (display == CSS_DISPLAY_NONE)
		return 0;
	br = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BR);
	if (br) {
		error = directive_append_unit(gather, ' ');
		return error;
	}
	skipped = directive_skipped(element);
	if (skipped)
		return 0;

	/* A block parts the text, as do the children of a flex or grid box; a box of no box passes that on. */
	level.visible = visible;
	level.block = display == CSS_DISPLAY_BLOCK || display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_LIST_ITEM;
	if (container && display != CSS_DISPLAY_CONTENTS)
		level.block = 1;
	level.container = display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_GRID ||
	    display == CSS_DISPLAY_INLINE_GRID;
	if (display == CSS_DISPLAY_CONTENTS)
		level.container = container;
	if (level.block) {
		error = directive_append_unit(gather, 0);
		if (error != 0)
			return error;
	}
	error = wb_vector_push(&gather->levels, &level);
	if (error != 0)
		return error;

	/* Succeeded: its children come next. */
	*descend = 1;
	return 0;
}

/* Leaves the innermost level, parting the text after a block. */
static int
directive_leave(
	struct directive_gather *gather)
{
	const struct directive_level *level;
	int block;
	int error;

	/* The level entered last. */
	level = wb_vector_at(&gather->levels, gather->levels.count - 1U);
	block = level->block;
	wb_vector_pop(&gather->levels);
	if (!block)
		return 0;
	error = directive_append_unit(gather, 0);
	return error;
}

/* Tells whether an element's content is left out of the text (void elements, replaced and control content). */
static int
directive_skipped(
	const struct dom_element *element)
{
	const struct vm_string *multiple;
	int empty;

	/* A void element holds nothing. */
	empty = dom_element_is_void(element);
	if (empty)
		return 1;
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* Replaced content, scripts and styles, and a form control's value. */
	if (element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_METER ||
	    element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_PROGRESS || element->tag == DOM_TAG_STYLE ||
	    element->tag == DOM_TAG_SCRIPT || element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO ||
	    element->tag == DOM_TAG_TEXTAREA)
		return 1;

	/* A drop-down list shows one option, not its text as part of the page. */
	if (element->tag == DOM_TAG_SELECT) {
		multiple = dom_attribute_ascii(element, "multiple");
		return multiple == NULL;
	}

	/* Anything else is looked through. */
	return 0;
}

/* Copies a text node's data into the text, as far as the cap allows. */
static int
directive_append_text(
	struct directive_gather *gather,
	struct dom_node *node)
{
	const struct dom_character_data *data;
	struct directive_part part;
	size_t length;
	int error;

	/* The node's units, up to the cap. */
	data = (const struct dom_character_data *)node;
	length = data->data.length;
	if (gather->text.length + length > DIRECTIVE_TEXT_MAX)
		length = DIRECTIVE_TEXT_MAX - gather->text.length;
	if (length == 0U)
		return 0;

	/* The part that says where they came from. */
	part.node = node;
	part.at = (uint32_t)gather->text.length;
	part.count = (uint32_t)length;
	error = wb_vector_push(&gather->parts, &part);
	if (error == 0)
		error = wb_units_append(&gather->text, data->data.data, length);
	if (error != 0)
		return error;

	/* Succeeded: the node's text is in. */
	return 0;
}

/* Adds a unit no node holds: a br's space, or the parting of the text (not twice in a row). */
static int
directive_append_unit(
	struct directive_gather *gather,
	uint16_t unit)
{
	int error;

	/* One parting is enough, and none before the first text. */
	if (unit == 0 && (gather->text.length == 0U || gather->text.data[gather->text.length - 1U] == 0))
		return 0;
	error = wb_units_append(&gather->text, &unit, 1U);
	if (error != 0)
		return error;

	/* Succeeded: the unit is in. */
	return 0;
}

/* Gives a node's first child in the flat tree: its shadow tree's, a slot's assigned nodes, or its own. */
static struct dom_node *
directive_first_child(
	const struct dom_node *node)
{
	const struct dom_element *element;
	struct dom_node *assigned;

	/* A host shows its shadow tree. */
	if (node->type != DOM_ELEMENT)
		return node->first_child;
	element = (const struct dom_element *)node;
	if (element->shadow_root != NULL)
		return element->shadow_root->first_child;

	/* A slot shows what is assigned to it, or else its own content. */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SLOT) {
		assigned = dom_slot_next_assigned(element, NULL);
		if (assigned != NULL)
			return assigned;
	}

	/* Succeeded: its own children. */
	return node->first_child;
}

/* Gives the node after a node among its flat parent's children. */
static struct dom_node *
directive_next_sibling(
	const struct dom_node *node)
{
	const struct dom_node *parent;
	struct dom_node *next;
	int slot;

	/* A node assigned to a slot is followed by the next one assigned there. */
	parent = dom_flat_parent(node);
	if (parent != NULL && parent != node->parent) {
		slot = dom_element_is(parent, DOM_NS_HTML, DOM_TAG_SLOT);
		if (slot) {
			next = dom_slot_next_assigned((const struct dom_element *)parent, node);
			return next;
		}
	}

	/* Succeeded: its sibling. */
	return node->next;
}

/* Finds the last part that begins at or before a unit (the count when none does). */
static size_t
directive_part_at(
	const struct wb_vector *parts,
	uint32_t unit)
{
	const struct directive_part *part;
	size_t low;
	size_t high;
	size_t middle;

	/* The parts come in the order of the units. */
	low = 0;
	high = parts->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		part = wb_vector_at(parts, middle);
		if (part->at <= unit)
			low = middle + 1U;
		else
			high = middle;
	}
	if (low == 0U)
		return parts->count;

	/* Succeeded: the part before the first one past the unit. */
	return low - 1U;
}

/* Gives the nodes and offsets of a span; 0 when no node holds any of it. */
static int
directive_place(
	const struct directive_gather *gather,
	const struct text_directive_span *span,
	struct text_directive_place *place)
{
	const struct directive_part *part;
	uint32_t from;
	uint32_t to;
	size_t index;

	/* The first unit of the span a node holds (a br's space has none). */
	part = NULL;
	for (from = span->from; from < span->to; from++) {
		index = directive_part_at(&gather->parts, from);
		if (index >= gather->parts.count)
			continue;
		part = wb_vector_at(&gather->parts, index);
		if (from < part->at + part->count)
			break;
	}
	if (from >= span->to)
		return 0;
	place->start = part->node;
	place->start_offset = from - part->at;

	/* And the last one; the first is held, so the walk back ends there at the latest. */
	to = span->to;
	for (;;) {
		index = directive_part_at(&gather->parts, to - 1U);
		part = wb_vector_at(&gather->parts, index);
		if (to - 1U < part->at + part->count)
			break;
		to--;
	}
	place->end = part->node;
	place->end_offset = to - part->at;

	/* Succeeded: the span's place. */
	return 1;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Conversion for the Japanese engine: joins the dictionaries and the
 * optional table of words, and computes the word left of a segment.
 *
 * The table's lattice and the working buffers are allocated once when the
 * engine opens so that converting allocates nothing.  Every split and
 * candidate list goes through the dictionaries alone; the table gives only
 * the word left of a segment.
 */

#include "ja.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Full-width digits, matching the table's number class. */
#define CONVERT_FULL_ZERO	0xff10U
#define CONVERT_FULL_NINE	0xff19U

/*
 * The lattice of an open table and the scratch arrays reused across
 * conversions.
 *
 * One instance lives on struct ja_core from ja_core_open until
 * ja_core_close, which frees it before closing the table it points into.
 */
struct ja_convert {
	struct ja_lattice *lattice;
	struct ja_span dict_spans[JA_UNITS_MAX];
	struct ja_span table_spans[JA_UNITS_MAX];
	struct ja_text part;
	struct ja_segment work;
};

static bool convert_code_is_mark(uint32_t code);
static bool convert_code_is_digit(uint32_t code);
static uint32_t convert_code_lexeme(uint32_t code);
static uint32_t convert_last_code(const char *text, size_t length);

/*
 * Allocates the conversion state and builds the lattice for an open table.
 *
 * Returns 0 with *convert set, or an errno value with *convert NULL.
 */
int
ja_convert_open(
	struct ja_convert **convert,
	const struct ja_model *model)
{
	struct ja_convert *state;
	int error;

	/* Leaves the caller's pointer NULL until everything succeeds. */
	*convert = NULL;

	/* Allocates the conversion state and its scratch buffers once. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Builds the table's lattice over the open model. */
	error = ja_lattice_create(&state->lattice, model);
	if (error != 0) {
		free(state);
		return error;
	}

	/* Succeeded: the conversion state owns the lattice. */
	*convert = state;
	return 0;
}

/*
 * Frees a conversion state and its lattice; a NULL state does nothing.
 */
void
ja_convert_free(
	struct ja_convert *convert)
{
	/* Nothing to release when no conversion state was opened. */
	if (convert == NULL)
		return;

	/* Releases the lattice before the structure that held it. */
	ja_lattice_free(convert->lattice);
	free(convert);
}

/*
 * Zeroes the conversion state's scratch buffers so text from one field does
 * not remain across a change in learning mode.
 */
void
ja_convert_clear_scratch(
	struct ja_convert *convert)
{
	/* Nothing to clear when no conversion state is open. */
	if (convert == NULL)
		return;

	/* Clears the sub-range text and working segment buffers. */
	memset(&convert->part, 0, sizeof(convert->part));
	memset(&convert->work, 0, sizeof(convert->work));
}

/*
 * Splits a reading from start to its end into spans.
 *
 * Returns the number of spans written into spans, up to max.
 */
size_t
ja_convert_split(
	struct ja_core *core,
	const struct ja_text *text,
	size_t start,
	const struct ja_left *left,
	struct ja_span *spans,
	size_t max)
{
	size_t count;
	size_t i;

	UNUSED_PARAMETER(left);

	/* Splits through the dictionaries alone and marks every span accordingly. */
	count = ja_segment_split(&core->lexicon, text, start, spans, max);
	for (i = 0; i < count; i++) {
		spans[i].first_lexeme = 0;
		spans[i].last_lexeme = 0;
		spans[i].source = JA_SPAN_DICTIONARY;
	}

	/* Succeeded: the spans produced for the range. */
	return count;
}

/*
 * Fills a segment with its candidates over segment->start to segment->end.
 */
void
ja_convert_candidates(
	struct ja_core *core,
	const struct ja_text *text,
	enum ja_span_source source,
	const struct ja_left *left,
	uint32_t right,
	size_t limit,
	struct ja_segment *segment)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(left);
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(limit);

	/* Lists candidates through the dictionaries alone. */
	ja_segment_candidates(&core->lexicon, text, segment);
}

/*
 * Decides the source of a fixed span whose boundaries were not produced by
 * ja_convert_split (resizing, undo, single-character edits, or forms).
 */
enum ja_span_source
ja_convert_span_source(
	struct ja_core *core,
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	UNUSED_PARAMETER(core);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(start);
	UNUSED_PARAMETER(end);

	/* Until the table is wired into conversion, every span uses the dictionary path. */
	return JA_SPAN_DICTIONARY;
}

/*
 * Appends a candidate to a segment and, when a table of words is open and
 * the candidate was newly added, describes its words through the lattice.
 *
 * When text is NULL and a table is open, the composition's text is built in
 * the conversion scratch buffer first.  Returns whether the segment holds
 * the candidate afterwards.
 */
bool
ja_convert_add_candidate(
	struct ja_core *core,
	const struct ja_text *text,
	struct ja_segment *segment,
	const char *candidate,
	size_t length)
{
	const struct ja_text *source_text;
	size_t before;
	bool added;

	/* Appends the candidate through the segment helper, preserving existing entries. */
	before = segment->candidate_count;
	added = ja_segment_add_candidate(segment, candidate, length);
	if (!added)
		return false;

	/* Describes a newly added candidate when a table of words is open. */
	if (segment->candidate_count > before && core->convert != NULL) {
		source_text = text;
		if (source_text == NULL) {
			ja_text_build(&core->convert->part, core->units, core->unit_count);
			source_text = &core->convert->part;
		}

		ja_lattice_describe(core->convert->lattice, source_text, segment, before);
	}

	/* Succeeded: the segment contains the candidate with up-to-date word metadata. */
	return true;
}

/*
 * Builds the word left of the segment at index into left, using buffer
 * (IME_CANDIDATE_MAX bytes) when the left segment's reading must be encoded.
 *
 * Gives the start of a sentence (lexeme 0 and NULL surface) when there is no
 * prior word, when the prior segment ended in a sentence-ending mark, or
 * when a reading does not fit in buffer.
 */
void
ja_convert_left(
	const struct ja_core *core,
	size_t index,
	struct ja_left *left,
	char *buffer)
{
	const struct ja_segment *segment;
	const struct ja_candidate_words *words;
	const char *candidate;
	char encoded[8];
	size_t length;
	size_t used;
	size_t i;
	uint32_t last_code;
	uint32_t lexeme;
	bool is_mark;

	/* Defaults to the start of a sentence until a prior word is found. */
	left->lexeme = 0;
	left->surface = NULL;

	/* At the first segment, takes the word kept from an earlier partial commit. */
	if (index == 0U) {
		/* Supplies the kept word only when one is present and non-empty. */
		if (core->left.present &&
		    core->left.lexeme != 0U &&
		    core->left.surface[0] != '\0') {
			left->lexeme = core->left.lexeme;
			left->surface = core->left.surface;
		}

		/* Succeeded: gave the word left of the first segment, or the start of a sentence. */
		return;
	}

	/* Without segments there is no segment before index. */
	if (core->segments == NULL)
		return;

	/* A segment showing its reading, or with no candidates, classifies from its last character. */
	segment = &core->segments[index - 1U];
	if (segment->reading || segment->candidate_count == 0U) {
		/* An empty segment or one ending in a sentence-ending mark starts a new sentence. */
		if (segment->start >= segment->end)
			return;

		last_code = core->units[segment->end - 1U].code;
		lexeme = convert_code_lexeme(last_code);
		if (lexeme == 0U)
			return;

		/* Without a caller buffer the reading cannot be encoded. */
		if (buffer == NULL)
			return;

		/* Encodes the reading into buffer; a reading too long falls back to the start of a sentence. */
		length = 0;
		for (i = segment->start; i < segment->end; i++) {
			used = ja_utf8_encode(core->units[i].code, encoded);
			if (length + used >= IME_CANDIDATE_MAX)
				return;

			memcpy(buffer + length, encoded, used);
			length += used;
		}

		/* An empty reading carries no writing. */
		if (length == 0U)
			return;

		/* Succeeded: exposes the encoded reading with the number or unknown word class. */
		buffer[length] = '\0';
		left->lexeme = lexeme;
		left->surface = buffer;
		return;
	}

	/* Guards against a selection outside the candidate list. */
	if (segment->selected >= segment->candidate_count)
		return;

	/* A segment whose last word ended the sentence leaves the start of a sentence. */
	words = &segment->words[segment->selected];
	if (words->last_lexeme == 0U)
		return;

	/* A segment whose reading ended in a sentence-ending mark starts a new sentence even without a table. */
	if (segment->start < segment->end) {
		is_mark = convert_code_is_mark(core->units[segment->end - 1U].code);
		if (is_mark)
			return;
	}

	/* Extracts the last word's writing from the chosen candidate. */
	candidate = segment->candidates[segment->selected];
	length = strlen(candidate);
	if ((size_t)words->last_start >= length)
		return;

	/* A candidate whose own writing ends in a sentence-ending mark starts a new sentence. */
	last_code = convert_last_code(candidate, length);
	is_mark = convert_code_is_mark(last_code);
	if (is_mark)
		return;

	/* Succeeded: exposes the last word of the previous segment's chosen candidate. */
	left->lexeme = words->last_lexeme;
	left->surface = candidate + words->last_start;
}

/*
 * Copies the word left of the next segment from a standalone segment's first
 * candidate into buffer (IME_CANDIDATE_MAX bytes), for keyboard conversion
 * where one working segment is reused across spans.
 */
void
ja_convert_segment_left(
	const struct ja_text *text,
	const struct ja_segment *segment,
	struct ja_left *left,
	char *buffer)
{
	const struct ja_candidate_words *words;
	const char *candidate;
	const char *reading;
	size_t length;
	size_t tail_length;
	uint32_t last_code;
	uint32_t lexeme;
	bool is_mark;

	/* Defaults to the start of a sentence until a usable word is copied. */
	left->lexeme = 0;
	left->surface = NULL;
	if (buffer == NULL)
		return;

	/* Without candidates, falls back to the segment's reading classified by its last character. */
	if (segment->candidate_count == 0U) {
		if (segment->start >= segment->end || segment->end > text->unit_count)
			return;

		reading = text->bytes + text->offsets[segment->start];
		length = text->offsets[segment->end] - text->offsets[segment->start];
		if (length == 0U || length >= IME_CANDIDATE_MAX)
			return;

		last_code = convert_last_code(reading, length);
		lexeme = convert_code_lexeme(last_code);
		if (lexeme == 0U)
			return;

		memcpy(buffer, reading, length);
		buffer[length] = '\0';
		left->lexeme = lexeme;
		left->surface = buffer;
		return;
	}

	/* A candidate whose last word ended the sentence leaves the start of a sentence. */
	words = &segment->words[0];
	if (words->last_lexeme == 0U)
		return;

	/* Copies the last word's writing into the caller's buffer so the segment can be reused. */
	candidate = segment->candidates[0];
	length = strlen(candidate);
	if ((size_t)words->last_start >= length)
		return;

	last_code = convert_last_code(candidate, length);
	is_mark = convert_code_is_mark(last_code);
	if (is_mark)
		return;

	tail_length = length - (size_t)words->last_start;
	if (tail_length == 0U || tail_length >= IME_CANDIDATE_MAX)
		return;

	/* Succeeded: exposes the copied last word of candidate 0. */
	memcpy(buffer, candidate + words->last_start, tail_length);
	buffer[tail_length] = '\0';
	left->lexeme = words->last_lexeme;
	left->surface = buffer;
}

/*
 * Gives the fixed table word number for committed raw text based on its last
 * character: 0 for a sentence-ending mark, JA_MODEL_WORD_NUMBER for a digit,
 * or JA_MODEL_WORD_UNKNOWN otherwise.
 */
uint32_t
ja_convert_text_lexeme(
	const char *text,
	size_t length)
{
	uint32_t last_code;
	uint32_t lexeme;

	/* Empty text carries no word. */
	if (text == NULL || length == 0U)
		return 0U;

	/* Classifies by the last code point in the committed text. */
	last_code = convert_last_code(text, length);
	lexeme = convert_code_lexeme(last_code);

	/* Succeeded: the word number for the committed text. */
	return lexeme;
}

/*
 * Tells whether a code point is a sentence-ending mark in the table's lattice.
 */
static bool
convert_code_is_mark(
	uint32_t code)
{
	/* Matches the lattice's sentence-ending marks: 、 。 ， ． ！ ？ ! ? */
	switch (code) {
	case 0x3001U:
	case 0x3002U:
	case 0xff0cU:
	case 0xff0eU:
	case 0xff01U:
	case 0xff1fU:
	case '!':
	case '?':
		return true;
	default:
		break;
	}

	/* Not a sentence-ending mark. */
	return false;
}

/*
 * Tells whether a code point is an ASCII or full-width digit.
 */
static bool
convert_code_is_digit(
	uint32_t code)
{
	/* Narrow ASCII digits. */
	if (code >= '0' && code <= '9')
		return true;

	/* Full-width digits. */
	if (code >= CONVERT_FULL_ZERO && code <= CONVERT_FULL_NINE)
		return true;

	/* Not a digit. */
	return false;
}

/*
 * Maps the trailing character of raw text to its fixed table word number.
 */
static uint32_t
convert_code_lexeme(
	uint32_t code)
{
	bool is_mark;
	bool is_digit;

	/* A sentence-ending mark resets context to the start of a sentence. */
	is_mark = convert_code_is_mark(code);
	if (is_mark)
		return 0U;

	/* A digit uses the table's fixed number word. */
	is_digit = convert_code_is_digit(code);
	if (is_digit)
		return JA_MODEL_WORD_NUMBER;

	/* Any other character stands as an unknown word. */
	return JA_MODEL_WORD_UNKNOWN;
}

/*
 * Decodes the last UTF-8 code point in a byte range.
 */
static uint32_t
convert_last_code(
	const char *text,
	size_t length)
{
	size_t position;
	size_t used;
	uint32_t code;

	/* Walks forward through the UTF-8 characters to keep the final code point. */
	code = 0;
	position = 0;
	while (position < length) {
		used = ja_utf8_decode(text + position, length - position, &code);
		if (used == 0U)
			break;

		position += used;
	}

	/* Succeeded: the final code point, or 0 for an empty string. */
	return code;
}

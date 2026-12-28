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
 * engine opens so that converting allocates nothing.  Until the table is
 * wired into splitting and candidate listing, every split and candidate list
 * goes through the dictionaries alone.
 */

#include "ja.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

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
 * Builds the word left of the segment at index into left, using buffer
 * (IME_CANDIDATE_MAX bytes) when the left segment's reading must be encoded.
 *
 * Gives the start of a sentence (lexeme 0 and NULL surface) when there is no
 * prior word, when the prior segment ended a sentence, or when a reading
 * does not fit in buffer.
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

	/* A segment showing its reading, or with no candidates, stands as an unknown word of its reading. */
	segment = &core->segments[index - 1U];
	if (segment->reading || segment->candidate_count == 0U) {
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

		/* Succeeded: exposes the encoded reading as an unknown word. */
		buffer[length] = '\0';
		left->lexeme = JA_MODEL_WORD_UNKNOWN;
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

	/* Extracts the last word's writing from the chosen candidate. */
	candidate = segment->candidates[segment->selected];
	length = strlen(candidate);
	if ((size_t)words->last_start >= length)
		return;

	/* Succeeded: exposes the last word of the previous segment's chosen candidate. */
	left->lexeme = words->last_lexeme;
	left->surface = candidate + words->last_start;
}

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
 * When a table of words is open, splitting runs both the dictionary
 * segmenter (without the user dictionary) and the table's lattice, then
 * chooses per aligned range between them so that everyday words stay with
 * the dictionary while other text uses the table, unless the table splits a
 * range of everyday words much more cheaply, or reads the の after one as the
 * end of a name (中野です, not 中のです).  Any other clause typed on
 * its own uses the table when the table also reads it as one clause that
 * begins with a word it knows, because the dictionary does not order its
 * words by how often they are used; otherwise it stays with the dictionary.
 *
 * Candidate listing merges the lattice's candidates, the dictionary's
 * candidates, the existing user dictionary's choices, and the hiragana,
 * katakana, and half-width fallback forms, describing every non-lattice
 * candidate through the lattice.  Without an open table, every split and
 * candidate list goes through the dictionaries alone.
 *
 * For an everyday word the dictionary's first candidate goes before the
 * table's, unless the word before a particle decided the table's candidate,
 * or the table writes its own much more cheaply than the dictionary's: by
 * less when the words around it are known, except for a conjugated word
 * (行こう) against a word that is not one.  A word no dictionary has, written
 * over as many kana of the reading, gives way as it would alone.  A writing
 * that keeps the honorific お or ご in kana holds against one that reads it
 * into another word, and so does a whole phrase of the dictionary (道が混む).
 * A helping verb after て is written in kana (食べてみる, 置いておく).
 *
 * The table's lattice and the working buffers are allocated once when the
 * engine opens so that converting allocates nothing.
 */

#include "ja.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Printable ASCII and full-width ASCII ranges used to classify literal symbols. */

/* The three tail fallback forms kept at the end of a candidate list: hiragana, katakana, half-width. */
#define CONVERT_TAILS_MAX	3U

/*
 * How much cheaper the table's best writing of everyday words may be before
 * it is taken (256 is one nat): of words typed alone or that the dictionary
 * writes in kana, and of words with others around them.
 */
#ifndef CONVERT_EVERYDAY_MARGIN
#define CONVERT_EVERYDAY_MARGIN	2048
#endif
#ifndef CONVERT_CONTEXT_MARGIN
#define CONVERT_CONTEXT_MARGIN	896
#endif

/*
 * How much cheaper the table's split of a range must be before the split of
 * the dictionary's everyday words gives way to it (256 is one nat).
 */
#define CONVERT_SPLIT_MARGIN	1536

/*
 * The same margin for a writing that keeps the honorific お or ご in kana
 * where the table's writing does not; a writing the table does not list
 * never gives way.
 */
#define CONVERT_HONORIFIC_MARGIN	4096

/* The same margin for a whole phrase of the dictionary (道が混む), whose words settle each other. */
#define CONVERT_PHRASE_MARGIN	4096

/*
 * How many candidates the table lists at most (ja_lattice_candidates());
 * LATTICE_CANDIDATES of ja-lattice.c must keep the same value.
 */
#define CONVERT_LISTED_MAX	12U

/*
 * A verb or an adjective that helps the て form before it: its stem, and the
 * letter and the conjugation its endings follow.
 */
struct convert_helper {
	const char *stem;
	char letter;
	enum ja_conjugation conjugation;
};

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
 * The helping verbs and adjectives that are written in kana after a て form.
 * The table is read only; 来る has endings of its own (ja-inflect.c) and is
 * not listed.
 */
static const struct convert_helper convert_helpers[] = {
	{ "い", 'r', JA_CONJUGATION_ICHIDAN },
	{ "い", 'k', JA_CONJUGATION_GODAN },
	{ "お", 'k', JA_CONJUGATION_GODAN },
	{ "お", 'r', JA_CONJUGATION_GODAN },
	{ "あ", 'r', JA_CONJUGATION_GODAN },
	{ "や", 'r', JA_CONJUGATION_GODAN },
	{ "み", 'r', JA_CONJUGATION_ICHIDAN },
	{ "みせ", 'r', JA_CONJUGATION_ICHIDAN },
	{ "あげ", 'r', JA_CONJUGATION_ICHIDAN },
	{ "くれ", 'r', JA_CONJUGATION_ICHIDAN },
	{ "くださ", 'r', JA_CONJUGATION_GODAN },
	{ "しま", 'w', JA_CONJUGATION_GODAN },
	{ "もら", 'w', JA_CONJUGATION_GODAN },
	{ "いただ", 'k', JA_CONJUGATION_GODAN },
	{ "ほし", 'i', JA_CONJUGATION_ADJECTIVE },
	{ "ほし", 'k', JA_CONJUGATION_ADJECTIVE }
};

static bool convert_code_is_symbol(uint32_t code);
static uint32_t convert_code_lexeme(uint32_t code);
static uint32_t convert_unit_code(const struct ja_text *text, size_t unit);
static bool convert_unit_is_mark(const struct ja_text *text, size_t unit);
static uint32_t convert_last_code(const char *text, size_t length);
static bool convert_has_unique_choice(const struct ja_span *dict_spans, size_t o_from, size_t o_to, const struct ja_span *table_spans, size_t n_from, size_t n_to);
static const struct ja_user_entry *convert_recall(const struct ja_core *core, const struct ja_text *text, size_t start, size_t end, const char *clause, bool resized);
static const struct ja_user_entry *convert_recall_alone(const struct ja_core *core, const struct ja_text *text, size_t start, size_t end);
static size_t convert_build_alone(const struct ja_user_entry *alone, const struct ja_text *text, size_t rest_start, size_t end, char *out, size_t out_size, size_t *rest_length);
static bool convert_alone_fits(const struct ja_convert *convert, const struct ja_lexicon *dict_lexicon, const struct ja_text *text, const struct ja_segment *segment, size_t content_units, uint32_t attached_class, const char *alone_text, size_t alone_length, size_t rest_length);
static size_t convert_recall_end(const struct ja_core *core, const struct ja_text *text, const struct ja_convert_walk *walk, const char *clause);
static uint32_t convert_span_right(const struct ja_span *spans, size_t count, size_t index);
static bool convert_is_kana_copy(const struct ja_text *text, size_t start, size_t end, const char *candidate, size_t length);
static bool convert_across_wins(const struct ja_text *text, const struct ja_segment *segment, const char *dictionary);
static size_t convert_build_katakana(const struct ja_text *text, size_t start, size_t end, char *out, size_t size);
static size_t convert_build_half(const struct ja_text *text, size_t start, size_t end, char *out, size_t size);
static size_t convert_collect_tails(const struct ja_text *text, size_t start, size_t end, char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX], size_t lengths[CONVERT_TAILS_MAX]);
static bool convert_matches_tail(const char *candidate, size_t length, char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX], const size_t lengths[CONVERT_TAILS_MAX], size_t tail_count);
static size_t convert_find_candidate(const struct ja_segment *segment, const char *candidate, size_t length);
static void convert_move_candidate(struct ja_segment *segment, size_t from, size_t to);
static void convert_place_candidate(const struct ja_lattice *lattice, const struct ja_text *text, struct ja_segment *segment, const char *candidate, size_t length, size_t target_pos);
static void convert_append_body(const struct ja_lattice *lattice, const struct ja_text *text, struct ja_segment *segment, const char *candidate, size_t length, char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX], const size_t tail_lengths[CONVERT_TAILS_MAX], size_t tail_count);
static bool convert_after_te(const struct ja_model *model, const struct ja_text *text, size_t start, const struct ja_left *left);
static bool convert_is_helper(const struct ja_text *text, size_t start, size_t end);
static void convert_reading_first(const struct ja_text *text, struct ja_segment *listed);
static void convert_weigh_splits(struct ja_convert *convert, const struct ja_text *text, const struct ja_left *left, const struct ja_user *chosen, size_t dict_count, size_t table_count);
static bool convert_split_cost(struct ja_convert *convert, const struct ja_text *text, const struct ja_left *left, uint32_t right, const struct ja_user *chosen, const struct ja_span *spans, size_t count, int32_t *cost);
static size_t convert_own_kana(const struct ja_text *text, const struct ja_segment *segment, const char *writing);
static size_t convert_ending(const struct ja_text *text, const struct ja_segment *segment, const char *writing);
static bool convert_is_conjugated(const struct ja_text *text, size_t start, size_t end);
static bool convert_is_honorific(const char *writing);
static bool convert_is_phrase(const char *writing);
static bool convert_table_cheaper(const struct ja_segment *listed, const char *writing, int32_t margin, bool absent);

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
 * Zeroes the conversion state's scratch buffers and its lattice working
 * memory so text from one field does not remain after conversion or across
 * a change in learning mode.
 */
void
ja_convert_clear_scratch(
	struct ja_convert *convert)
{
	/* Nothing to clear when no conversion state is open. */
	if (convert == NULL)
		return;

	/* Clears the lattice working memory and all scratch buffers. */
	ja_lattice_clear(convert->lattice);
	memset(convert->dict_spans, 0, sizeof(convert->dict_spans));
	memset(convert->table_spans, 0, sizeof(convert->table_spans));
	memset(&convert->part, 0, sizeof(convert->part));
	memset(&convert->work, 0, sizeof(convert->work));
}

/*
 * Splits a reading from start to its end into spans.
 *
 * Without an open table, delegates directly to ja_segment_split.  With an
 * open table, splits with both the dictionaries (without the user
 * dictionary) and the lattice, weighs the two splits of the ranges of
 * everyday words, then merges each aligned range through
 * ja_convert_choose_spans.  Returns the number of spans written, up to max.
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
	struct ja_convert *convert;
	struct ja_lexicon dict_lexicon;
	const struct ja_user *chosen;
	size_t dict_count;
	size_t table_count;
	size_t count;
	size_t i;
	bool split_ok;
	bool truncated;

	/* Nothing to split when the range is empty or no output room was given. */
	if (max == 0U || start >= text->unit_count)
		return 0U;

	/* Without an open table, splits through the dictionaries alone. */
	convert = core->convert;
	if (convert == NULL) {
		count = ja_segment_split(&core->lexicon, text, start, spans, max);

		/* Clears table-specific metadata on each dictionary span. */
		for (i = 0; i < count; i++) {
			spans[i].first_lexeme = 0;
			spans[i].last_lexeme = 0;
			spans[i].source = JA_SPAN_DICTIONARY;
			spans[i].user_choice = false;
		}

		/* Succeeded: dictionary-only spans. */
		return count;
	}

	/* Produces the dictionary split without the user dictionary. */
	dict_lexicon = core->lexicon;
	dict_lexicon.user = NULL;
	dict_count = ja_segment_split(&dict_lexicon, text, start, convert->dict_spans, JA_UNITS_MAX);

	/* Uses the table-mode learning dictionary when it is open. */
	chosen = NULL;
	if (core->chosen_words.slots != NULL)
		chosen = &core->chosen_words;

	/* Produces the table split from start to the end of the reading. */
	table_count = 0;
	split_ok = ja_lattice_split(convert->lattice,
				    text,
				    start,
				    text->unit_count,
				    left,
				    chosen,
				    convert->table_spans,
				    &table_count);
	if (!split_ok || table_count == 0U) {
		truncated = false;
		count = dict_count;
		if (count > max) {
			count = max;
			truncated = true;
		}

		/* Copies the dictionary spans as a fallback. */
		for (i = 0; i < count; i++) {
			spans[i] = convert->dict_spans[i];
			spans[i].first_lexeme = 0;
			spans[i].last_lexeme = 0;
			spans[i].source = JA_SPAN_DICTIONARY;
			spans[i].user_choice = false;
		}

		/* Extends the last fallback span to the end of the reading and drops everyday when truncated. */
		if (count != 0U) {
			spans[count - 1U].end = text->unit_count;
			if (truncated)
				spans[count - 1U].everyday = false;
		}

		/* Succeeded: fell back to dictionary spans when the lattice produced none. */
		return count;
	}

	/* Everyday words split where the table reads much cheaper ones are not taken as everyday. */
	convert_weigh_splits(convert, text, left, chosen, dict_count, table_count);

	/* Chooses per aligned range between the dictionary split and the table split. */
	count = ja_convert_choose_spans(text,
					start,
					left,
					convert->dict_spans,
					dict_count,
					convert->table_spans,
					table_count,
					spans,
					max);

	/* Succeeded: merged spans covering start through text->unit_count. */
	return count;
}

/*
 * Merges a dictionary split and a table split over [start, text->unit_count)
 * by selecting, for each smallest aligned range, between the two splits.
 *
 * A table range containing a user_choice span whose exact boundary is absent
 * from the dictionary split stays with the table; otherwise a range whose
 * dictionary spans are all everyday stays with the dictionary.  A single
 * dictionary span spanning an entire piece between sentence-ending marks or
 * edges also stays with the dictionary, unless the table reads the piece as
 * one span that begins with a word it knows.  Every other range stays with
 * the table.  Spans made solely of sentence-ending marks always receive
 * JA_SPAN_DICTIONARY.  A dictionary span keeps the number of the table's word
 * that begins where it does, for the span before it.  Returns the number of
 * spans written, up to max.
 */
size_t
ja_convert_choose_spans(
	const struct ja_text *text,
	size_t start,
	const struct ja_left *left,
	const struct ja_span *dict_spans,
	size_t dict_count,
	const struct ja_span *table_spans,
	size_t table_count,
	struct ja_span *spans,
	size_t max)
{
	struct ja_span chosen;
	size_t out_count;
	size_t oi;
	size_t ni;
	size_t o_from;
	size_t o_to;
	size_t n_from;
	size_t n_to;
	size_t o_end;
	size_t n_end;
	size_t range_start;
	size_t range_end;
	size_t i;
	size_t j;
	bool range_marks;
	bool span_marks;
	bool has_mark;
	bool unique_choice;
	bool all_everyday;
	bool whole_piece;
	bool at_start;
	bool at_end;
	bool use_dict;
	bool truncated;

	/* Guards against empty inputs or zero output capacity. */
	if (max == 0U || dict_count == 0U || table_count == 0U)
		return 0U;

	/* Walks both splits together from left to right, aligning at each shared boundary. */
	out_count = 0;
	oi = 0;
	ni = 0;
	truncated = false;
	while (oi < dict_count && ni < table_count) {
		o_from = oi;
		n_from = ni;
		o_end = dict_spans[oi].end;
		oi++;
		n_end = table_spans[ni].end;
		ni++;

		/* Advances whichever split ends earlier until both boundaries match. */
		while (o_end != n_end) {
			if (o_end < n_end) {
				if (oi >= dict_count)
					break;
				o_end = dict_spans[oi].end;
				oi++;
			} else {
				if (ni >= table_count)
					break;
				n_end = table_spans[ni].end;
				ni++;
			}
		}

		o_to = oi;
		n_to = ni;
		range_start = dict_spans[o_from].start;
		range_end = o_end;

		/* A span made solely of sentence-ending marks stays on the dictionary path. */
		range_marks = ja_convert_range_all_marks(text, range_start, range_end);
		if (o_to - o_from == 1U && n_to - n_from == 1U && range_marks) {
			/* Stops when the caller's span array has no room left. */
			if (out_count >= max) {
				truncated = true;
				break;
			}

			/* Emits the mark span on the dictionary path with no table word numbers. */
			chosen = dict_spans[o_from];
			chosen.first_lexeme = 0;
			chosen.last_lexeme = 0;
			chosen.source = JA_SPAN_DICTIONARY;
			chosen.user_choice = false;
			spans[out_count] = chosen;
			out_count++;
			continue;
		}

		/* Checks whether a user-chosen table span introduces a boundary absent from the dictionary. */
		unique_choice = convert_has_unique_choice(dict_spans, o_from, o_to, table_spans, n_from, n_to);

		/* Checks whether every dictionary span in the aligned range is everyday. */
		all_everyday = true;
		for (i = o_from; i < o_to; i++) {
			if (!dict_spans[i].everyday) {
				all_everyday = false;
				break;
			}
		}

		/* Checks whether one dictionary span covers an unbroken piece between sentence boundaries. */
		whole_piece = false;
		if (o_to - o_from == 1U) {
			has_mark = ja_convert_range_has_mark(text, range_start, range_end);

			/* A range containing a sentence-ending mark is not one unbroken piece. */
			if (!has_mark) {
				/* Checks whether the range begins at a sentence boundary. */
				at_start = false;
				if (range_start == start) {
					if (left == NULL || left->surface == NULL)
						at_start = true;
				} else {
					at_start = convert_unit_is_mark(text, range_start - 1U);
				}

				/* Checks whether the range ends at a sentence boundary. */
				at_end = false;
				if (range_end == text->unit_count) {
					at_end = true;
				} else {
					at_end = convert_unit_is_mark(text, range_end);
				}

				/* Both edges sit at sentence boundaries with no internal mark. */
				if (at_start && at_end)
					whole_piece = true;
			}
		}

		/* A piece the table reads as one clause that begins with a word it knows takes the table's order of words. */
		if (n_to - n_from == 1U && table_spans[n_from].first_lexeme != JA_MODEL_WORD_UNKNOWN)
			whole_piece = false;

		/* Keeps the dictionary split for everyday ranges and standalone pieces unless a user boundary overrides it. */
		use_dict = false;
		if (!unique_choice && (all_everyday || whole_piece))
			use_dict = true;

		/* Copies the chosen side's spans into the output with their source tags. */
		if (use_dict) {
			j = n_from;
			for (i = o_from; i < o_to; i++) {
				if (out_count >= max) {
					truncated = true;
					break;
				}

				/* Finds the table's span that begins here, if one does. */
				while (j + 1U < n_to && table_spans[j].start < dict_spans[i].start)
					j++;

				chosen = dict_spans[i];
				chosen.first_lexeme = 0;
				if (table_spans[j].start == chosen.start && table_spans[j].first_lexeme != JA_MODEL_WORD_UNKNOWN)
					chosen.first_lexeme = table_spans[j].first_lexeme;
				chosen.last_lexeme = 0;
				chosen.user_choice = false;
				span_marks = ja_convert_range_all_marks(text, chosen.start, chosen.end);
				if (span_marks) {
					chosen.first_lexeme = 0;
					chosen.source = JA_SPAN_DICTIONARY;
				} else {
					chosen.source = JA_SPAN_EVERYDAY;
				}

				spans[out_count] = chosen;
				out_count++;
			}
		} else {
			for (j = n_from; j < n_to; j++) {
				if (out_count >= max) {
					truncated = true;
					break;
				}

				chosen = table_spans[j];
				chosen.everyday = false;
				span_marks = ja_convert_range_all_marks(text, chosen.start, chosen.end);
				if (span_marks) {
					chosen.first_lexeme = 0;
					chosen.last_lexeme = 0;
					chosen.source = JA_SPAN_DICTIONARY;
				} else {
					chosen.source = JA_SPAN_TABLE;
				}

				spans[out_count] = chosen;
				out_count++;
			}
		}

		/* Stops scanning once the caller's span array is full. */
		if (truncated)
			break;
	}

	/* Extends the last span to the end of the text and updates fields invalidated by truncation. */
	if (truncated && out_count != 0U) {
		spans[out_count - 1U].end = text->unit_count;
		spans[out_count - 1U].first_lexeme = 0;
		spans[out_count - 1U].last_lexeme = 0;
		spans[out_count - 1U].everyday = false;
		spans[out_count - 1U].user_choice = false;
		span_marks = ja_convert_range_all_marks(text, spans[out_count - 1U].start, spans[out_count - 1U].end);
		if (span_marks) {
			spans[out_count - 1U].source = JA_SPAN_DICTIONARY;
		} else {
			spans[out_count - 1U].source = JA_SPAN_TABLE;
		}
	}

	/* Succeeded: the chosen spans in reading order. */
	return out_count;
}

/*
 * Fills a segment with its candidates over segment->start to segment->end.
 *
 * Without an open table, delegates directly to ja_segment_candidates.  With
 * an open table, merges lattice candidates, dictionary candidates, existing
 * user-dictionary choices, and the hiragana, katakana, and half-width forms,
 * reserving the final slots for the fallback forms and describing every
 * non-lattice candidate through the lattice.  When limit is 1, stops as soon
 * as candidate 0 and its words are settled so multi-segment keyboard
 * conversions skip unused trailing candidates.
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
	struct ja_convert *convert;
	struct ja_lexicon dict_lexicon;
	struct ja_segment *work;
	const struct ja_user *chosen;
	const struct ja_user_entry *learned;
	const struct ja_user_entry *recalled;
	const struct ja_user_entry *recalled_resized;
	const struct ja_user_entry *alone;
	const char *clause;
	const char *recalled_text;
	const char *span_bytes;
	const char *candidate;
	char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX];
	char half[IME_CANDIDATE_MAX];
	char flipped[IME_CANDIDATE_MAX];
	char alone_text[IME_CANDIDATE_MAX];
	struct ja_candidate_words flipped_words;
	size_t tail_lengths[CONVERT_TAILS_MAX];
	size_t tail_count;
	size_t recalled_length;
	size_t alone_length;
	size_t alone_rest_length;
	size_t alone_content_units;
	size_t span_length;
	size_t half_length;
	size_t candidate_length;
	size_t flipped_length;
	size_t first_length;
	size_t target_pos;
	size_t found;
	size_t before;
	size_t kept;
	size_t listed_limit;
	size_t ending;
	size_t table_ending;
	size_t i;
	uint32_t alone_attached_class;
	int32_t margin;
	bool absent;
	bool conjugated;
	bool honorific;
	bool table_honorific;
	bool phrase;
	bool cheaper;
	size_t own_kana;
	size_t table_kana;
	size_t table_in_dictionary;
	bool promote_dict;
	bool across_wins;
	bool dictionary_listed;
	bool after_te;
	bool helping;
	bool alone_fits;
	bool kana_copy;
	bool is_tail;
	bool same;
	bool added;

	/* Resets the segment's candidate list and selection state. */
	segment->candidate_count = 0;
	segment->selected = 0;
	segment->presses = 0;

	/* Guards against an empty or out-of-range span. */
	if (segment->start >= segment->end || segment->end > text->unit_count)
		return;

	/* Without an open table, lists candidates through the dictionaries alone. */
	convert = core->convert;
	if (convert == NULL) {
		ja_segment_candidates(&core->lexicon, text, segment);
		return;
	}

	/* Uses the table-mode learning dictionary when it is open. */
	chosen = NULL;
	if (core->chosen_words.slots != NULL)
		chosen = &core->chosen_words;

	/* Mark-only spans stay on the dictionary candidate order, with the newest learned mark first. */
	if (source == JA_SPAN_DICTIONARY) {
		ja_segment_candidates(&core->lexicon, text, segment);
		half_length = convert_build_half(text, segment->start, segment->end, half, sizeof(half));
		if (half_length != 0U)
			(void)ja_segment_add_candidate(segment, half, half_length);

		/* Puts the newest choice from the table's learning dictionary first for mark-only spans. */
		if (chosen != NULL) {
			span_bytes = text->bytes + text->offsets[segment->start];
			span_length = text->offsets[segment->end] - text->offsets[segment->start];
			learned = ja_user_find(chosen, span_bytes, span_length);
			if (learned != NULL && learned->candidate_count != 0U) {
				candidate = learned->candidates[0];
				candidate_length = strlen(candidate);
				if (candidate_length != 0U && candidate_length < IME_CANDIDATE_MAX) {
					found = convert_find_candidate(segment, candidate, candidate_length);
					if (found < segment->candidate_count) {
						if (found > 0U)
							convert_move_candidate(segment, found, 0U);
					} else {
						if (segment->candidate_count >= IME_CANDIDATES_MAX)
							segment->candidate_count = IME_CANDIDATES_MAX - 1U;
						before = segment->candidate_count;
						added = ja_segment_add_candidate(segment, candidate, candidate_length);
						if (added && segment->candidate_count > before && before > 0U)
							convert_move_candidate(segment, before, 0U);
					}
				}
			}
		}

		/* Keeps only the first candidate when the caller asked for one. */
		if (limit == 1U && segment->candidate_count > 1U)
			segment->candidate_count = 1U;

		/* Describes every listed candidate so marks carry sentence-end word metadata. */
		for (i = 0; i < segment->candidate_count; i++)
			ja_lattice_describe(convert->lattice, text, segment, i);

		return;
	}

	/* Looks up both clause-key forms before calling the lattice and keeps the newer choice. */
	clause = NULL;
	if (left != NULL && left->surface != NULL)
		clause = left->clause;

	recalled = convert_recall(core, text, segment->start, segment->end, clause, false);
	recalled_resized = convert_recall(core, text, segment->start, segment->end, clause, true);
	if (recalled_resized != NULL && (recalled == NULL || recalled_resized->stamp > recalled->stamp))
		recalled = recalled_resized;

	recalled_text = NULL;
	recalled_length = 0;
	if (recalled != NULL && recalled->candidate_count != 0U) {
		recalled_text = recalled->candidates[0];
		recalled_length = strlen(recalled_text);
		if (recalled_length == 0U || recalled_length >= IME_CANDIDATE_MAX) {
			recalled_text = NULL;
			recalled_length = 0;
		}
	}

	/*
	 * Lists the lattice's candidates up to limit (which may be zero).  An
	 * everyday span lists them all, to price the dictionary's writing.
	 */
	listed_limit = limit;
	if (source == JA_SPAN_EVERYDAY)
		listed_limit = IME_CANDIDATES_MAX;
	ja_lattice_candidates(convert->lattice,
			      text,
			      segment->start,
			      segment->end,
			      left,
			      right,
			      chosen,
			      listed_limit,
			      segment);

	/* The dictionary's candidates are listed without the user dictionary into scratch, once. */
	dict_lexicon = core->lexicon;
	dict_lexicon.user = NULL;
	work = &convert->work;
	work->start = segment->start;
	work->end = segment->end;
	dictionary_listed = false;

	/*
	 * A helping verb after て is written in kana, and any other everyday span
	 * the table writes much more cheaply is read as the table's.
	 */
	if (source == JA_SPAN_EVERYDAY &&
	    segment->candidate_count != 0U &&
	    !segment->words[0].user_choice) {
		ja_segment_candidates(&dict_lexicon, text, work);
		dictionary_listed = true;

		/* Tells a helping verb: one of its forms, after a て form. */
		helping = false;
		after_te = convert_after_te(&core->model, text, segment->start, left);
		if (after_te)
			helping = convert_is_helper(text, segment->start, segment->end);

		if (helping) {
			/* The reading leads the dictionary's candidates and so the list. */
			convert_reading_first(text, work);
		} else if (work->candidate_count != 0U) {
			/* The words around it decide sooner than its own cost, but not against a word written in kana. */
			margin = CONVERT_CONTEXT_MARGIN;
			absent = false;
			candidate = work->candidates[0];
			candidate_length = strlen(candidate);
			kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);

			/* A word alone, or one the dictionary writes in kana, keeps the whole margin. */
			if (kana_copy ||
			    (right == 0U &&
			     (left == NULL || left->surface == NULL))) {
				margin = CONVERT_EVERYDAY_MARGIN;
			} else {
				/* Counts the kana the dictionary's and the table's first writings end with. */
				ending = convert_ending(text, segment, candidate);
				table_ending = convert_ending(text, segment, segment->candidates[0]);

				/*
				 * A writing missing from the table's list is priced only when it ends with
				 * okurigana and the table's does not.
				 */
				if (ending != 0U && table_ending == 0U)
					absent = true;

				/* A conjugated word gives way to a word that is not one no sooner than it does alone. */
				conjugated = convert_is_conjugated(text, segment->end - ending, segment->end);
				if (conjugated && table_ending == 0U)
					margin = CONVERT_EVERYDAY_MARGIN;

				/* A word no dictionary has, over as many kana, is no likelier than it is alone. */
				own_kana = convert_own_kana(text, segment, candidate);
				table_kana = convert_own_kana(text, segment, segment->candidates[0]);
				table_in_dictionary = convert_find_candidate(work, segment->candidates[0], strlen(segment->candidates[0]));
				if (!conjugated && own_kana == table_kana && table_in_dictionary >= work->candidate_count)
					margin = CONVERT_EVERYDAY_MARGIN;

				/* An honorific the dictionary keeps in kana, which the table reads into another word. */
				honorific = convert_is_honorific(candidate);
				table_honorific = convert_is_honorific(segment->candidates[0]);
				if (honorific && !table_honorific) {
					margin = CONVERT_HONORIFIC_MARGIN;
					absent = false;
				}
			}

			/* A phrase of the dictionary, alone or not, whose words settle each other. */
			phrase = convert_is_phrase(candidate);
			if (phrase) {
				margin = CONVERT_PHRASE_MARGIN;
				absent = false;
			}

			/* Takes the table's writing when the dictionary's is that much dearer. */
			cheaper = convert_table_cheaper(segment, candidate, margin, absent);
			if (cheaper)
				source = JA_SPAN_TABLE;
		}
	}

	/* Drops what was listed only for the price; a limit of zero lists one. */
	if (listed_limit != limit) {
		kept = limit;
		if (kept == 0U)
			kept = 1U;
		if (segment->candidate_count > kept)
			segment->candidate_count = kept;
	}

	/*
	 * At the start of a sentence, a standalone choice for the content part
	 * carries over before attached words unless a newer clause key overrides it.
	 */
	alone_length = 0;
	alone_rest_length = 0;
	alone_content_units = 0;
	alone_attached_class = 0;
	if (clause == NULL && segment->candidate_count != 0U) {
		alone_content_units = segment->words[0].content_units;
		alone_attached_class = segment->words[0].attached_class;

		/* Looks up a standalone choice only when attached words follow the content part. */
		if (alone_content_units != 0U && segment->start + alone_content_units < segment->end) {
			alone = convert_recall_alone(core, text, segment->start, segment->start + alone_content_units);

			/* Drops the standalone choice when a whole-segment clause choice is newer. */
			if (alone != NULL && (recalled_length == 0U || alone->stamp >= recalled->stamp)) {
				alone_length = convert_build_alone(alone,
								   text,
								   segment->start + alone_content_units,
								   segment->end,
								   alone_text,
								   sizeof(alone_text),
								   &alone_rest_length);
			}
		}
	}

	/* Stops early when only candidate 0 is needed and nothing later can displace it. */
	if (limit == 1U &&
	    recalled_length == 0U &&
	    alone_length == 0U &&
	    segment->candidate_count != 0U &&
	    ((source == JA_SPAN_TABLE && segment->words[0].content_known) ||
	     (source == JA_SPAN_EVERYDAY && segment->words[0].user_choice)))
		return;

	/* Keeps the lattice's second candidate when it writes the first's unknown word in the other kana. */
	flipped_length = 0;
	if (segment->candidate_count > 1U &&
	    !segment->words[0].content_known &&
	    !segment->words[1].content_known) {
		candidate = segment->candidates[1];
		candidate_length = strlen(candidate);
		kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);
		if (kana_copy) {
			memcpy(flipped, candidate, candidate_length + 1U);
			flipped_words = segment->words[1];
			flipped_length = candidate_length;
		}
	}

	/* Lists the dictionary's candidates unless the price already listed them. */
	if (!dictionary_listed)
		ja_segment_candidates(&dict_lexicon, text, work);

	/*
	 * Decides whether the dictionary's first candidate belongs at the front.
	 * An everyday word of the dictionary goes first unless the table's
	 * candidate 0 was decided by the word before a particle.
	 */
	promote_dict = false;
	if (work->candidate_count != 0U) {
		if (source == JA_SPAN_EVERYDAY &&
		    (segment->candidate_count == 0U || !segment->words[0].user_choice)) {
			across_wins = convert_across_wins(text, segment, work->candidates[0]);
			promote_dict = !across_wins;
		} else if (segment->candidate_count == 0U || !segment->words[0].content_known) {
			candidate = work->candidates[0];
			candidate_length = strlen(candidate);
			kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);
			if (!kana_copy)
				promote_dict = true;
		}
	}

	/* Places the chosen dictionary candidate at index 0 after describing it at the back. */
	if (promote_dict) {
		candidate = work->candidates[0];
		candidate_length = strlen(candidate);
		convert_place_candidate(convert->lattice, text, segment, candidate, candidate_length, 0U);
	}

	/* Checks whether a standalone choice fits in place of candidate 0. */
	alone_fits = false;
	if (alone_length != 0U && segment->candidate_count != 0U) {
		alone_fits = convert_alone_fits(convert,
						&dict_lexicon,
						text,
						segment,
						alone_content_units,
						alone_attached_class,
						alone_text,
						alone_length,
						alone_rest_length);
	}

	/* Places a fitting standalone choice, or else a recalled clause-key choice, at index 0. */
	if (alone_fits) {
		convert_place_candidate(convert->lattice, text, segment, alone_text, alone_length, 0U);
	} else if (recalled_length != 0U) {
		convert_place_candidate(convert->lattice, text, segment, recalled_text, recalled_length, 0U);
	}

	/* Stops early when only candidate 0 is needed and index 0 is already settled. */
	if (limit == 1U && segment->candidate_count != 0U) {
		segment->candidate_count = 1U;
		return;
	}

	/*
	 * Takes the lattice's unknown-word kana forms out from behind candidate 0:
	 * the kept other form and the tails come back after the dictionary and user
	 * entries, and the remaining mixtures of the two kana are not offered.
	 */
	if (segment->candidate_count > 1U) {
		/* Compacts the kept lattice entries after candidate 0. */
		kept = 1U;
		for (i = 1U; i < segment->candidate_count; i++) {
			candidate = segment->candidates[i];
			candidate_length = strlen(candidate);
			kana_copy = false;
			if (!segment->words[i].content_known)
				kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);
			if (kana_copy)
				continue;

			/* Moves the entry down when an earlier fallback was skipped. */
			if (kept != i) {
				memcpy(segment->candidates[kept], segment->candidates[i], sizeof(segment->candidates[kept]));
				segment->words[kept] = segment->words[i];
			}

			kept++;
		}

		segment->candidate_count = kept;
	}

	/* Looks up the span's reading in the existing user dictionary by key. */
	span_bytes = text->bytes + text->offsets[segment->start];
	span_length = text->offsets[segment->end] - text->offsets[segment->start];
	learned = NULL;
	if (core->lexicon.user != NULL)
		learned = ja_user_find(core->lexicon.user, span_bytes, span_length);

	/* Places the newest differing entry from the existing user dictionary second (or first if empty). */
	if (learned != NULL) {
		for (i = 0; i < learned->candidate_count; i++) {
			candidate = learned->candidates[i];
			candidate_length = strlen(candidate);
			if (candidate_length == 0U || candidate_length >= IME_CANDIDATE_MAX)
				continue;

			if (segment->candidate_count != 0U) {
				first_length = strlen(segment->candidates[0]);
				same = ja_bytes_equal(segment->candidates[0], first_length, candidate, candidate_length);
				if (same)
					continue;
			}

			target_pos = 0U;
			if (segment->candidate_count != 0U)
				target_pos = 1U;

			convert_place_candidate(convert->lattice, text, segment, candidate, candidate_length, target_pos);
			break;
		}
	}

	/* Stops early when only candidate 0 is needed and the user dictionary supplied it. */
	if (limit == 1U && segment->candidate_count != 0U) {
		segment->candidate_count = 1U;
		return;
	}

	/* Collects the distinct fallback forms (hiragana, katakana, half-width) whose slots stay reserved. */
	tail_count = convert_collect_tails(text, segment->start, segment->end, tails, tail_lengths);

	/* Appends the dictionary's non-kana candidates while leaving room for missing tail forms. */
	for (i = 0; i < work->candidate_count; i++) {
		candidate = work->candidates[i];
		candidate_length = strlen(candidate);
		is_tail = convert_matches_tail(candidate, candidate_length, tails, tail_lengths, tail_count);
		if (is_tail)
			continue;

		kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);
		if (kana_copy)
			continue;

		convert_append_body(convert->lattice,
				    text,
				    segment,
				    candidate,
				    candidate_length,
				    tails,
				    tail_lengths,
				    tail_count);
	}

	/* Appends the remaining choices from the existing user dictionary while leaving room for tail forms. */
	if (learned != NULL) {
		for (i = 0; i < learned->candidate_count; i++) {
			candidate = learned->candidates[i];
			candidate_length = strlen(candidate);
			convert_append_body(convert->lattice,
					    text,
					    segment,
					    candidate,
					    candidate_length,
					    tails,
					    tail_lengths,
					    tail_count);
		}
	}

	/* Places the reading-as-typed (hiragana) fallback ahead of partial-katakana forms when collected. */
	if (tail_count != 0U) {
		same = ja_bytes_equal(tails[0], tail_lengths[0], span_bytes, span_length);
		if (same) {
			before = segment->candidate_count;
			added = ja_segment_add_candidate(segment, tails[0], tail_lengths[0]);
			if (added && segment->candidate_count > before)
				ja_lattice_describe(convert->lattice, text, segment, before);
		}
	}

	/* Appends the kept other form of an unknown word (katakana with its hiragana ending) with its own words. */
	if (flipped_length != 0U) {
		is_tail = convert_matches_tail(flipped, flipped_length, tails, tail_lengths, tail_count);
		if (!is_tail) {
			before = segment->candidate_count;
			convert_append_body(convert->lattice,
					    text,
					    segment,
					    flipped,
					    flipped_length,
					    tails,
					    tail_lengths,
					    tail_count);
			if (segment->candidate_count > before)
				segment->words[before] = flipped_words;
		}
	}

	/* Appends deferred stem-katakana forms with particles while preserving slots for the final tails. */
	for (i = 0; i < work->candidate_count; i++) {
		candidate = work->candidates[i];
		candidate_length = strlen(candidate);
		is_tail = convert_matches_tail(candidate, candidate_length, tails, tail_lengths, tail_count);
		if (is_tail)
			continue;

		kana_copy = convert_is_kana_copy(text, segment->start, segment->end, candidate, candidate_length);
		if (!kana_copy)
			continue;

		convert_append_body(convert->lattice,
				    text,
				    segment,
				    candidate,
				    candidate_length,
				    tails,
				    tail_lengths,
				    tail_count);
	}

	/* Appends the hiragana, katakana, and half-width fallback forms in the reserved final slots. */
	for (i = 0; i < tail_count; i++) {
		before = segment->candidate_count;
		added = ja_segment_add_candidate(segment, tails[i], tail_lengths[i]);
		if (added && segment->candidate_count > before)
			ja_lattice_describe(convert->lattice, text, segment, before);
	}

	/* Keeps only candidate 0 when the caller asked for a single candidate after a zero-lattice fallback. */
	if (limit == 1U && segment->candidate_count > 1U)
		segment->candidate_count = 1U;
}

/*
 * Decides the source of a fixed span whose boundaries were not produced by
 * ja_convert_split (resizing, undo, single-character edits, or forms).
 *
 * Splits the isolated span through the dictionary segmenter (without the
 * user dictionary): a single everyday span becomes JA_SPAN_EVERYDAY, a
 * mark-only span or missing table becomes JA_SPAN_DICTIONARY, and everything
 * else becomes JA_SPAN_TABLE.
 */
enum ja_span_source
ja_convert_span_source(
	struct ja_core *core,
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	struct ja_convert *convert;
	struct ja_text *part;
	struct ja_lexicon dict_lexicon;
	size_t base;
	size_t count;
	size_t i;
	bool all_marks;

	/* Without an open table or for an invalid range, stays on the dictionary path. */
	convert = core->convert;
	if (convert == NULL || start >= end || end > text->unit_count)
		return JA_SPAN_DICTIONARY;

	/* A span made solely of sentence-ending marks uses the dictionary path. */
	all_marks = ja_convert_range_all_marks(text, start, end);
	if (all_marks)
		return JA_SPAN_DICTIONARY;

	/* Builds a text view of the isolated span in scratch memory. */
	part = &convert->part;
	base = text->offsets[start];
	part->length = text->offsets[end] - base;
	memmove(part->bytes, text->bytes + base, part->length);
	part->bytes[part->length] = '\0';
	part->unit_count = end - start;

	/* Translates each unit's byte offset and kana flag into the isolated span. */
	for (i = 0; i < part->unit_count; i++) {
		part->offsets[i] = text->offsets[start + i] - base;
		part->kana[i] = text->kana[start + i];
	}

	part->offsets[part->unit_count] = part->length;

	/* Splits the isolated span without the user dictionary to test whether it is one everyday word. */
	dict_lexicon = core->lexicon;
	dict_lexicon.user = NULL;
	count = ja_segment_split(&dict_lexicon, part, 0U, convert->dict_spans, JA_UNITS_MAX);
	if (count == 1U && convert->dict_spans[0].everyday)
		return JA_SPAN_EVERYDAY;

	/* Otherwise uses the table's candidate priority. */
	return JA_SPAN_TABLE;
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

		/* Drops scratch text immediately in a secret field. */
		if (!core->learning)
			ja_convert_clear_scratch(core->convert);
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
	left->before = 0;
	left->surface = NULL;
	left->clause = NULL;

	/* At the first segment, takes the word kept from an earlier partial commit. */
	if (index == 0U) {
		/* Supplies the kept word only when one is present and non-empty. */
		if (core->left.present &&
		    core->left.lexeme != 0U &&
		    core->left.surface[0] != '\0') {
			left->lexeme = core->left.lexeme;
			left->before = core->left.before;
			left->surface = core->left.surface;
			if (core->left.clause[0] != '\0')
				left->clause = core->left.clause;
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

		/* Succeeded: exposes the encoded reading with its fixed table word class. */
		buffer[length] = '\0';
		left->lexeme = lexeme;
		left->surface = buffer;
		left->clause = buffer;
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
		is_mark = ja_lattice_is_mark(core->units[segment->end - 1U].code);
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
	is_mark = ja_lattice_is_mark(last_code);
	if (is_mark)
		return;

	/* Succeeded: exposes the last word and full clause of the previous segment's chosen candidate. */
	left->lexeme = words->last_lexeme;
	left->before = words->before_lexeme;
	left->surface = candidate + words->last_start;
	left->clause = candidate;
}

/*
 * Copies the word and clause left of the next segment from a standalone
 * segment's first candidate into buffer (IME_CANDIDATE_MAX bytes), for
 * keyboard conversion where one working segment is reused across spans.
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
	uint32_t last_code;
	uint32_t lexeme;
	bool is_mark;

	/* Defaults to the start of a sentence until a usable word is copied. */
	left->lexeme = 0;
	left->before = 0;
	left->surface = NULL;
	left->clause = NULL;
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
		left->clause = buffer;
		return;
	}

	/* A candidate whose last word ended the sentence leaves the start of a sentence. */
	words = &segment->words[0];
	if (words->last_lexeme == 0U)
		return;

	/* Copies the whole candidate into the caller's buffer so surface and clause both stay valid. */
	candidate = segment->candidates[0];
	length = strlen(candidate);
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return;

	if ((size_t)words->last_start >= length)
		return;

	last_code = convert_last_code(candidate, length);
	is_mark = ja_lattice_is_mark(last_code);
	if (is_mark)
		return;

	/* Succeeded: exposes the copied candidate as clause and its tail as the last word. */
	memcpy(buffer, candidate, length);
	buffer[length] = '\0';
	left->lexeme = words->last_lexeme;
	left->before = words->before_lexeme;
	left->surface = buffer + words->last_start;
	left->clause = buffer;
}

/*
 * Gives the fixed table word number for committed raw text based on its last
 * character: 0 for a sentence-ending mark, JA_MODEL_WORD_NUMBER for a digit,
 * JA_MODEL_WORD_SYMBOL for a non-mark symbol or ASCII letter, or
 * JA_MODEL_WORD_UNKNOWN otherwise.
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
 * Tells whether every unit in [start, end) is a sentence-ending mark in the
 * table's lattice.
 */
bool
ja_convert_range_all_marks(
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	size_t unit;
	bool is_mark;

	/* An empty range or one past the composition has no marks. */
	if (start >= end || end > text->unit_count)
		return false;

	/* Checks each unit in the range. */
	for (unit = start; unit < end; unit++) {
		is_mark = convert_unit_is_mark(text, unit);
		if (!is_mark)
			return false;
	}

	/* Succeeded: every unit in the range is a sentence-ending mark. */
	return true;
}

/*
 * Tells whether any unit in [start, end) is a sentence-ending mark in the
 * table's lattice.
 */
bool
ja_convert_range_has_mark(
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	size_t unit;
	bool is_mark;

	/* Checks each unit in the range for a sentence-ending mark. */
	for (unit = start; unit < end; unit++) {
		is_mark = convert_unit_is_mark(text, unit);
		if (is_mark)
			return true;
	}

	/* No unit in the range is a sentence-ending mark. */
	return false;
}

/*
 * Writes the trailing bytes appended after a segment's reading in a clause key
 * into tail (JA_CLAUSE_TAIL_MAX bytes, NUL terminated).
 *
 * A resized segment carries a TAB followed by up to JA_CLAUSE_FOLLOW_UNITS
 * characters from end, stopping at the end of the text or a sentence-ending
 * mark.  An unresized standalone segment at the start of a sentence carries a
 * single TAB; every other segment carries an empty tail.
 */
void
ja_convert_clause_tail(
	const struct ja_text *text,
	const char *clause,
	size_t end,
	bool resized,
	char *tail)
{
	const char *unit_bytes;
	size_t unit;
	size_t limit;
	size_t unit_length;
	size_t used;
	bool at_end;

	/* Starts with an empty tail. */
	tail[0] = '\0';

	/* A resized segment records a TAB and up to two following reading characters before a mark or end. */
	if (resized) {
		tail[0] = '\t';
		used = 1U;
		limit = end + JA_CLAUSE_FOLLOW_UNITS;
		if (limit > text->unit_count)
			limit = text->unit_count;

		/* Copies each following character until a sentence-ending mark or the limit. */
		for (unit = end; unit < limit; unit++) {
			at_end = convert_unit_is_mark(text, unit);
			if (at_end)
				break;

			unit_bytes = text->bytes + text->offsets[unit];
			unit_length = text->offsets[unit + 1U] - text->offsets[unit];
			if (used + unit_length >= JA_CLAUSE_TAIL_MAX)
				break;

			memcpy(tail + used, unit_bytes, unit_length);
			used += unit_length;
		}

		tail[used] = '\0';
		return;
	}

	/* An unresized segment after another clause needs no standalone marker. */
	if (clause != NULL)
		return;

	/* At the start of a sentence, marks a single-segment piece ending at input end or a mark. */
	at_end = true;
	if (end < text->unit_count)
		at_end = convert_unit_is_mark(text, end);

	if (at_end) {
		tail[0] = '\t';
		tail[1] = '\0';
	}
}

/*
 * Builds a clause key into key (IME_CANDIDATE_MAX bytes) and stores its byte
 * length in *length.
 *
 * A NULL clause stands for the start of a sentence ("^").  Returns false when
 * the reading is empty, clause or reading contains a TAB, or the assembled key
 * does not fit in IME_CANDIDATE_MAX bytes including the terminating NUL.
 */
bool
ja_convert_clause_key(
	const char *clause,
	const char *reading,
	size_t reading_length,
	bool resized,
	const char *tail,
	char *key,
	size_t *length)
{
	const char *left_text;
	const char *tab;
	size_t left_length;
	size_t tab_count;
	size_t tail_length;
	size_t total;
	size_t offset;

	/* Rejects an empty reading or one containing a tab separator. */
	if (reading == NULL || reading_length == 0U)
		return false;

	tab = memchr(reading, '\t', reading_length);
	if (tab != NULL)
		return false;

	/* Uses "^" at the start of a sentence, and rejects an empty or tab-bearing clause string. */
	if (clause == NULL) {
		left_text = "^";
		left_length = 1U;
	} else {
		left_text = clause;
		left_length = strlen(left_text);
		if (left_length == 0U)
			return false;

		tab = memchr(left_text, '\t', left_length);
		if (tab != NULL)
			return false;
	}

	/* Measures the separator tabs and optional tail and verifies the whole key fits. */
	tab_count = 2U;
	if (resized)
		tab_count = 3U;

	tail_length = 0U;
	if (tail != NULL)
		tail_length = strlen(tail);

	if (left_length >= IME_CANDIDATE_MAX ||
	    reading_length >= IME_CANDIDATE_MAX ||
	    tail_length >= IME_CANDIDATE_MAX)
		return false;

	total = left_length + tab_count + reading_length + tail_length;
	if (total >= IME_CANDIDATE_MAX)
		return false;

	/* Writes the left clause, separator tabs, reading, and tail into key. */
	offset = 0U;
	memcpy(key + offset, left_text, left_length);
	offset += left_length;
	memset(key + offset, '\t', tab_count);
	offset += tab_count;
	memcpy(key + offset, reading, reading_length);
	offset += reading_length;
	if (tail_length != 0U) {
		memcpy(key + offset, tail, tail_length);
		offset += tail_length;
	}

	key[offset] = '\0';
	if (length != NULL)
		*length = offset;

	/* Succeeded: key holds the assembled clause key. */
	return true;
}

/*
 * Initializes a conversion walk beginning at unit start with the full
 * re-splitting budget.
 */
void
ja_convert_walk_begin(
	struct ja_convert_walk *walk,
	size_t start)
{
	/* Starts with no buffered spans and the full re-splitting character budget. */
	walk->count = 0U;
	walk->next = 0U;
	walk->start = start;
	walk->budget = JA_UNITS_MAX;
}

/*
 * Advances a conversion walk by one segment, writing the next span and its
 * right-side word number into span and right.
 *
 * Splits the remaining reading when needed, checks whether a learned clause
 * key overrides the current segment's end, and invalidates the buffered tail
 * so the next call re-splits from the new boundary when a resized key lands
 * outside the current split's boundaries.  Returns false when no units remain.
 */
bool
ja_convert_walk_next(
	struct ja_core *core,
	const struct ja_text *text,
	struct ja_convert_walk *walk,
	const struct ja_left *left,
	size_t max,
	struct ja_span *span,
	uint32_t *right)
{
	const char *clause;
	size_t split_max;
	size_t recalled_end;
	size_t remaining;
	size_t i;
	bool found_boundary;

	/* Stops when the walk reached the end of the text or no segments may be added. */
	if (max == 0U || walk->start >= text->unit_count)
		return false;

	/* Splits the remaining text when no buffered spans are left. */
	if (walk->next >= walk->count) {
		split_max = max;
		if (split_max > JA_UNITS_MAX)
			split_max = JA_UNITS_MAX;

		walk->count = ja_convert_split(core, text, walk->start, left, walk->spans, split_max);
		walk->next = 0U;
		if (walk->count == 0U)
			return false;
	}

	/* Resolves the preceding clause string and looks for a learned boundary from walk->start. */
	clause = NULL;
	if (left != NULL && left->surface != NULL)
		clause = left->clause;

	recalled_end = convert_recall_end(core, text, walk, clause);

	/* Keeps the buffered span and its right-side word when no recalled key changes its end. */
	if (recalled_end == 0U || recalled_end == walk->spans[walk->next].end) {
		*span = walk->spans[walk->next];
		*right = convert_span_right(walk->spans, walk->count, walk->next);
		walk->next++;
		walk->start = span->end;

		/* Succeeded: returned the next span from the current split. */
		return true;
	}

	/* Builds a span ending at the recalled boundary with its own source and right-side word. */
	memset(span, 0, sizeof(*span));
	span->start = walk->start;
	span->end = recalled_end;
	span->source = (uint8_t)ja_convert_span_source(core, text, walk->start, recalled_end);
	if (recalled_end >= text->unit_count) {
		*right = 0U;
	} else {
		*right = UINT32_MAX;
	}

	/* Reuses the remaining buffered spans when recalled_end aligns with an existing boundary. */
	found_boundary = false;
	for (i = walk->next; i < walk->count; i++) {
		if (walk->spans[i].end == recalled_end) {
			walk->next = i + 1U;
			found_boundary = true;
			break;
		}
	}

	/* Otherwise spends budget for the remaining units and clears the buffer to re-split next. */
	if (!found_boundary) {
		remaining = text->unit_count - recalled_end;
		if (remaining <= walk->budget) {
			walk->budget -= remaining;
		} else {
			walk->budget = 0U;
		}
		walk->count = 0U;
		walk->next = 0U;
	}

	walk->start = recalled_end;

	/* Succeeded: returned the recalled span. */
	return true;
}

/*
 * Tells whether a non-mark, non-digit code point is a symbol or a letter of
 * another script rather than Japanese kana or kanji.
 */
static bool
convert_code_is_symbol(
	uint32_t code)
{
	/* Bytes that are no character stand as an unknown word. */
	if (code == 0U)
		return false;

	/* The middle dot stands among the katakana but is a symbol. */
	if (code == 0x30fbU)
		return true;

	/* Iteration and closing marks that stand for kanji. */
	if (code >= 0x3005U && code <= 0x3007U)
		return false;

	/* Hiragana and katakana with their extensions. */
	if (code >= 0x3041U && code <= 0x30ffU)
		return false;
	if (code >= 0x31f0U && code <= 0x31ffU)
		return false;
	if (code >= 0xff66U && code <= 0xff9fU)
		return false;

	/* Kanji with their extensions and compatibility forms. */
	if (code >= 0x3400U && code <= 0x9fffU)
		return false;
	if (code >= 0xf900U && code <= 0xfaffU)
		return false;
	if (code >= 0x20000U && code <= 0x3ffffU)
		return false;

	/* Everything else is a symbol to the table. */
	return true;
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
	bool is_symbol;

	/* A sentence-ending mark resets context to the start of a sentence. */
	is_mark = ja_lattice_is_mark(code);
	if (is_mark)
		return 0U;

	/* A digit uses the table's fixed number word. */
	is_digit = ja_lattice_is_digit(code);
	if (is_digit)
		return JA_MODEL_WORD_NUMBER;

	/* A literal symbol or Latin letter uses the table's fixed symbol word. */
	is_symbol = convert_code_is_symbol(code);
	if (is_symbol)
		return JA_MODEL_WORD_SYMBOL;

	/* Any other character (kana, kanji) stands as an unknown word. */
	return JA_MODEL_WORD_UNKNOWN;
}

/*
 * Decodes the code point of one unit in a ja_text.
 */
static uint32_t
convert_unit_code(
	const struct ja_text *text,
	size_t unit)
{
	uint32_t code;

	/* Decodes the UTF-8 character at unit. */
	code = 0;
	(void)ja_utf8_decode(text->bytes + text->offsets[unit],
			     text->offsets[unit + 1U] - text->offsets[unit],
			     &code);

	/* Succeeded: the decoded code point. */
	return code;
}

/*
 * Tells whether one unit in a ja_text is a sentence-ending mark.
 */
static bool
convert_unit_is_mark(
	const struct ja_text *text,
	size_t unit)
{
	uint32_t code;
	bool is_mark;

	/* Decodes the unit and tests it against the sentence-ending marks. */
	code = convert_unit_code(text, unit);
	is_mark = ja_lattice_is_mark(code);
	if (is_mark)
		return true;

	/* Not a sentence-ending mark. */
	return false;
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

/*
 * Tells whether an aligned table range has a user_choice span whose exact
 * [start, end) does not appear among the dictionary spans of the same range.
 */
static bool
convert_has_unique_choice(
	const struct ja_span *dict_spans,
	size_t o_from,
	size_t o_to,
	const struct ja_span *table_spans,
	size_t n_from,
	size_t n_to)
{
	size_t i;
	size_t j;
	bool matched;

	/* Checks each table span marked with user_choice against the dictionary spans. */
	for (j = n_from; j < n_to; j++) {
		if (!table_spans[j].user_choice)
			continue;

		matched = false;
		for (i = o_from; i < o_to; i++) {
			if (dict_spans[i].start == table_spans[j].start &&
			    dict_spans[i].end == table_spans[j].end) {
				matched = true;
				break;
			}
		}

		if (!matched)
			return true;
	}

	/* No table user_choice span introduced a boundary absent from the dictionary split. */
	return false;
}

/*
 * Looks up one clause key form for [start, end) after clause in chosen_words.
 */
static const struct ja_user_entry *
convert_recall(
	const struct ja_core *core,
	const struct ja_text *text,
	size_t start,
	size_t end,
	const char *clause,
	bool resized)
{
	const struct ja_user_entry *entry;
	const char *reading;
	char tail[JA_CLAUSE_TAIL_MAX];
	char key[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t key_length;
	bool has_mark;
	bool built;

	/* Requires an open table and a non-empty learning dictionary. */
	if (core->convert == NULL || core->chosen_words.slots == NULL || core->chosen_words.entry_count == 0U)
		return NULL;

	/* Guards against an empty or out-of-range span. */
	if (start >= end || end > text->unit_count)
		return NULL;

	/* Clause keys never span a sentence-ending mark. */
	has_mark = ja_convert_range_has_mark(text, start, end);
	if (has_mark)
		return NULL;

	/* Builds the tail and full clause key for this span. */
	ja_convert_clause_tail(text, clause, end, resized, tail);
	reading = text->bytes + text->offsets[start];
	reading_length = text->offsets[end] - text->offsets[start];
	built = ja_convert_clause_key(clause, reading, reading_length, resized, tail, key, &key_length);
	if (!built)
		return NULL;

	/* Looks up the assembled key in the learning dictionary. */
	entry = ja_user_find(&core->chosen_words, key, key_length);
	if (entry == NULL || entry->candidate_count == 0U)
		return NULL;

	/* Succeeded: found a recalled clause entry. */
	return entry;
}

/*
 * Looks up a choice learned as a standalone single segment for [start, end),
 * returning NULL when none exists or a newer reading-only choice replaced it.
 */
static const struct ja_user_entry *
convert_recall_alone(
	const struct ja_core *core,
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	const struct ja_user_entry *plain_entry;
	const struct ja_user_entry *resized_entry;
	const struct ja_user_entry *best;
	const struct ja_user_entry *reading_entry;
	const char *reading;
	const char *best_value;
	const char *newer_value;
	char key[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t key_length;
	size_t best_length;
	size_t newer_length;
	bool has_mark;
	bool built;
	bool same;

	/* Requires an open table and at least one entry in chosen_words. */
	if (core->convert == NULL || core->chosen_words.slots == NULL || core->chosen_words.entry_count == 0U)
		return NULL;

	/* Guards against an empty or out-of-range span. */
	if (start >= end || end > text->unit_count)
		return NULL;

	/* Standalone clause keys never span a sentence-ending mark. */
	has_mark = ja_convert_range_has_mark(text, start, end);
	if (has_mark)
		return NULL;

	/* Looks up the unresized standalone key. */
	reading = text->bytes + text->offsets[start];
	reading_length = text->offsets[end] - text->offsets[start];
	plain_entry = NULL;
	built = ja_convert_clause_key(NULL, reading, reading_length, false, "\t", key, &key_length);
	if (built) {
		plain_entry = ja_user_find(&core->chosen_words, key, key_length);
		if (plain_entry != NULL && plain_entry->candidate_count == 0U)
			plain_entry = NULL;
	}

	/* Looks up the resized standalone key. */
	resized_entry = NULL;
	built = ja_convert_clause_key(NULL, reading, reading_length, true, "\t", key, &key_length);
	if (built) {
		resized_entry = ja_user_find(&core->chosen_words, key, key_length);
		if (resized_entry != NULL && resized_entry->candidate_count == 0U)
			resized_entry = NULL;
	}

	/* Keeps the newer of the two standalone forms. */
	best = plain_entry;
	if (resized_entry != NULL && (best == NULL || resized_entry->stamp > best->stamp))
		best = resized_entry;

	if (best == NULL)
		return NULL;

	/* Drops the standalone choice when the reading was later changed to another word. */
	reading_entry = ja_user_find(&core->chosen_words, reading, reading_length);
	if (reading_entry != NULL &&
	    reading_entry->candidate_count != 0U &&
	    reading_entry->stamp > best->stamp) {
		best_value = best->candidates[0];
		best_length = strlen(best_value);
		newer_value = reading_entry->candidates[0];
		newer_length = strlen(newer_value);
		same = ja_bytes_equal(newer_value, newer_length, best_value, best_length);
		if (!same)
			return NULL;
	}

	/* Succeeded: found an active standalone choice for the content reading. */
	return best;
}

/*
 * Appends the remaining reading [rest_start, end) to the newest value of a
 * standalone choice into out (out_size bytes, NUL terminated), storing the
 * appended reading's byte length in *rest_length.  Returns the total byte
 * length, or 0 when the value is empty or the result does not fit.
 */
static size_t
convert_build_alone(
	const struct ja_user_entry *alone,
	const struct ja_text *text,
	size_t rest_start,
	size_t end,
	char *out,
	size_t out_size,
	size_t *rest_length)
{
	const char *value;
	const char *rest;
	size_t value_length;
	size_t tail_length;
	size_t total;

	/* Clears the trailing length until the combined candidate fits. */
	*rest_length = 0;

	/* Refuses an empty entry, an invalid tail range, or zero output room. */
	if (alone == NULL ||
	    alone->candidate_count == 0U ||
	    rest_start >= end ||
	    end > text->unit_count ||
	    out_size == 0U)
		return 0U;

	/* Measures the standalone choice and rejects an empty or oversized value. */
	value = alone->candidates[0];
	value_length = strlen(value);
	if (value_length == 0U || value_length >= out_size)
		return 0U;

	/* Measures the remaining reading and checks that both parts plus NUL fit. */
	rest = text->bytes + text->offsets[rest_start];
	tail_length = text->offsets[end] - text->offsets[rest_start];
	if (tail_length == 0U || tail_length >= out_size - value_length)
		return 0U;

	/* Copies the standalone choice followed by the remaining reading. */
	total = value_length + tail_length;
	memcpy(out, value, value_length);
	memcpy(out + value_length, rest, tail_length);
	out[total] = '\0';
	*rest_length = tail_length;

	/* Succeeded: out holds the combined candidate. */
	return total;
}

/*
 * Tells whether a standalone choice plus its trailing reading may replace
 * candidate 0 of segment: candidate 0 must end in the same trailing bytes,
 * must not be listed under the whole segment's reading in the system or
 * supplement dictionaries, and the standalone value must connect to
 * attached_class within the lattice's cost margin.
 */
static bool
convert_alone_fits(
	const struct ja_convert *convert,
	const struct ja_lexicon *dict_lexicon,
	const struct ja_text *text,
	const struct ja_segment *segment,
	size_t content_units,
	uint32_t attached_class,
	const char *alone_text,
	size_t alone_length,
	size_t rest_length)
{
	const struct ja_dict_entry *entry;
	const char *first;
	const char *reading;
	const char *candidate;
	size_t first_length;
	size_t reading_length;
	size_t candidate_length;
	size_t position;
	size_t i;
	bool same;
	bool more;
	bool replaces;

	/* Requires a candidate 0 to compare against and non-empty content and tail parts. */
	if (segment->candidate_count == 0U ||
	    content_units == 0U ||
	    segment->start + content_units >= segment->end ||
	    rest_length == 0U ||
	    alone_length <= rest_length)
		return false;

	/* Candidate 0 must be longer than the trailing reading and end with the same bytes. */
	first = segment->candidates[0];
	first_length = strlen(first);
	if (first_length <= rest_length)
		return false;

	same = ja_bytes_equal(first + first_length - rest_length,
			      rest_length,
			      alone_text + alone_length - rest_length,
			      rest_length);
	if (!same)
		return false;

	/* Rejects when any non-user dictionary lists candidate 0 under the whole segment's reading. */
	reading = text->bytes + text->offsets[segment->start];
	reading_length = text->offsets[segment->end] - text->offsets[segment->start];
	for (i = 0; i < dict_lexicon->dict_count; i++) {
		if (dict_lexicon->dicts[i] == NULL)
			continue;

		entry = ja_dict_find(dict_lexicon->dicts[i], reading, reading_length);
		if (entry == NULL)
			continue;

		/* Scans every candidate of the dictionary headword for a match with candidate 0. */
		position = 0;
		for (;;) {
			more = ja_dict_next_candidate(entry, &position, &candidate, &candidate_length);
			if (!more)
				break;

			same = ja_bytes_equal(candidate, candidate_length, first, first_length);
			if (same)
				return false;
		}
	}

	/* Checks that the standalone value connects to the first attached word within the cost margin. */
	replaces = ja_lattice_replaces(convert->lattice,
				       text,
				       segment->start,
				       segment->start + content_units,
				       attached_class,
				       first,
				       first_length - rest_length,
				       alone_text,
				       alone_length - rest_length);
	if (!replaces)
		return false;

	/* Succeeded: the standalone choice may take candidate 0's place. */
	return true;
}

/*
 * Finds the end unit of the newest learned clause key starting at walk->start,
 * returning 0 when none applies.
 */
static size_t
convert_recall_end(
	const struct ja_core *core,
	const struct ja_text *text,
	const struct ja_convert_walk *walk,
	const char *clause)
{
	const struct ja_user_entry *plain_entry;
	const struct ja_user_entry *resized_entry;
	const struct ja_user_entry *best_entry;
	const char *reading;
	char tail[JA_CLAUSE_TAIL_MAX];
	char key[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t key_length;
	size_t span_index;
	size_t end;
	size_t best_end;
	uint64_t best_stamp;
	bool is_mark;
	bool fits;
	bool on_boundary;
	bool can_resized;

	/* Requires an open table and at least one entry in chosen_words. */
	if (core->convert == NULL || core->chosen_words.slots == NULL || core->chosen_words.entry_count == 0U)
		return 0U;

	/* Scans candidate end positions one character at a time from walk->start. */
	span_index = walk->next;
	best_end = 0U;
	best_stamp = 0U;
	for (end = walk->start + 1U; end <= text->unit_count; end++) {
		/* Stops as soon as a sentence-ending mark enters the span. */
		is_mark = convert_unit_is_mark(text, end - 1U);
		if (is_mark)
			break;

		/* Stops when even the shorter unresized key can no longer fit. */
		ja_convert_clause_tail(text, clause, end, false, tail);
		reading = text->bytes + text->offsets[walk->start];
		reading_length = text->offsets[end] - text->offsets[walk->start];
		fits = ja_convert_clause_key(clause, reading, reading_length, false, tail, key, &key_length);
		if (!fits)
			break;

		/* Advances the span cursor to test whether end sits on a current split boundary. */
		while (span_index < walk->count && walk->spans[span_index].end < end)
			span_index++;

		on_boundary = false;
		if (span_index < walk->count && walk->spans[span_index].end == end)
			on_boundary = true;

		/* Looks up the unresized form only on existing boundaries. */
		plain_entry = NULL;
		if (on_boundary)
			plain_entry = ja_user_find(&core->chosen_words, key, key_length);

		/* Looks up the resized form on boundaries or while re-splitting budget suffices. */
		can_resized = false;
		if (on_boundary || text->unit_count - end <= walk->budget)
			can_resized = true;

		resized_entry = NULL;
		if (can_resized)
			resized_entry = convert_recall(core, text, walk->start, end, clause, true);

		/* Picks the newer of the two forms as this end position's candidate. */
		best_entry = plain_entry;
		if (resized_entry != NULL && (best_entry == NULL || resized_entry->stamp > best_entry->stamp))
			best_entry = resized_entry;

		/* Keeps the end position whose representative entry has the newest stamp. */
		if (best_entry != NULL && (best_end == 0U || best_entry->stamp > best_stamp)) {
			best_end = end;
			best_stamp = best_entry->stamp;
		}
	}

	/* Succeeded: reports the newest recalled end, or 0 when none matched. */
	return best_end;
}

/*
 * Gives the right-side word number for span index in a split of count spans.
 */
static uint32_t
convert_span_right(
	const struct ja_span *spans,
	size_t count,
	size_t index)
{
	/* The last span closes the sentence. */
	if (index + 1U >= count)
		return 0U;

	/* The next span's first word, when the table knows it. */
	if (spans[index + 1U].first_lexeme != 0U)
		return spans[index + 1U].first_lexeme;

	/* Otherwise leaves the right-side word undecided. */
	return UINT32_MAX;
}

/*
 * Tells whether candidate 0, decided by the word before a particle, stays
 * ahead of the dictionary's writing: not when that writing is the reading
 * copied in kana or begins as candidate 0 does up to the word so decided.
 */
static bool
convert_across_wins(
	const struct ja_text *text,
	const struct ja_segment *segment,
	const char *dictionary)
{
	size_t across;
	size_t length;
	bool kana_copy;
	int differs;

	/* Nothing to keep, or nothing decided by the word before a particle. */
	if (segment->candidate_count == 0U)
		return false;

	across = segment->words[0].across_bytes;
	if (across == 0U)
		return false;

	/* A word written in kana stays written so. */
	length = strlen(dictionary);
	kana_copy = convert_is_kana_copy(text, segment->start, segment->end, dictionary, length);
	if (kana_copy)
		return false;

	/* A shorter writing cannot begin as candidate 0 does up to there. */
	if (length < across)
		return true;

	differs = memcmp(dictionary, segment->candidates[0], across);
	if (differs == 0)
		return false;

	/* Succeeded: the dictionary's word differs where the word before decided. */
	return true;
}

/*
 * Tells whether a candidate is just the span's reading copied in hiragana or
 * katakana (character for character).
 */
static bool
convert_is_kana_copy(
	const struct ja_text *text,
	size_t start,
	size_t end,
	const char *candidate,
	size_t length)
{
	size_t position;
	size_t used;
	size_t unit;
	uint32_t reading_code;
	uint32_t katakana_code;
	uint32_t candidate_code;

	/* Compares each unit of the span against the corresponding character in candidate. */
	position = 0;
	for (unit = start; unit < end; unit++) {
		if (position >= length)
			return false;

		reading_code = convert_unit_code(text, unit);
		katakana_code = ja_to_katakana(reading_code);
		candidate_code = 0;
		used = ja_utf8_decode(candidate + position, length - position, &candidate_code);
		if (used == 0U)
			return false;

		if (candidate_code != reading_code && candidate_code != katakana_code)
			return false;

		position += used;
	}

	/* Matches only when no extra bytes follow the last unit. */
	if (position != length)
		return false;

	/* Every character matches the reading as-is or in katakana. */
	return true;
}

/*
 * Writes a span in katakana into out; returns the byte length, or 0 if it
 * does not fit.
 */
static size_t
convert_build_katakana(
	const struct ja_text *text,
	size_t start,
	size_t end,
	char *out,
	size_t size)
{
	char encoded[8];
	size_t length;
	size_t unit;
	size_t used;
	uint32_t code;
	uint32_t katakana;

	/* Converts each unit of the span to katakana. */
	length = 0;
	for (unit = start; unit < end; unit++) {
		code = convert_unit_code(text, unit);
		katakana = ja_to_katakana(code);
		used = ja_utf8_encode(katakana, encoded);
		if (length + used >= size)
			return 0U;

		memcpy(out + length, encoded, used);
		length += used;
	}

	/* Terminates and reports the written length. */
	out[length] = '\0';
	return length;
}

/*
 * Writes a span with full-width ASCII marks converted to half width into out;
 * returns the byte length, or 0 if it does not fit.
 */
static size_t
convert_build_half(
	const struct ja_text *text,
	size_t start,
	size_t end,
	char *out,
	size_t size)
{
	char encoded[8];
	size_t length;
	size_t unit;
	size_t used;
	uint32_t code;
	uint32_t half;

	/* Converts each full-width ASCII mark in the span to its half-width code point. */
	length = 0;
	for (unit = start; unit < end; unit++) {
		code = convert_unit_code(text, unit);
		half = ja_engine_half_mark(code);
		used = ja_utf8_encode(half, encoded);
		if (length + used >= size)
			return 0U;

		memcpy(out + length, encoded, used);
		length += used;
	}

	/* Terminates and reports the written length. */
	out[length] = '\0';
	return length;
}

/*
 * Collects the distinct tail fallback forms (hiragana, katakana, half-width)
 * that fit a candidate slot, returning how many were collected (0 to 3).
 */
static size_t
convert_collect_tails(
	const struct ja_text *text,
	size_t start,
	size_t end,
	char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX],
	size_t lengths[CONVERT_TAILS_MAX])
{
	const char *reading;
	char buffer[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t length;
	size_t count;
	bool duplicate;

	count = 0;

	/* First tail form: the reading as typed (hiragana). */
	reading = text->bytes + text->offsets[start];
	reading_length = text->offsets[end] - text->offsets[start];
	if (reading_length != 0U && reading_length < IME_CANDIDATE_MAX) {
		memcpy(tails[count], reading, reading_length);
		tails[count][reading_length] = '\0';
		lengths[count] = reading_length;
		count++;
	}

	/* Second tail form: the reading in katakana, when distinct from earlier tails. */
	length = convert_build_katakana(text, start, end, buffer, sizeof(buffer));
	if (length != 0U) {
		duplicate = convert_matches_tail(buffer, length, tails, lengths, count);
		if (!duplicate && count < CONVERT_TAILS_MAX) {
			memcpy(tails[count], buffer, length + 1U);
			lengths[count] = length;
			count++;
		}
	}

	/* Third tail form: the reading with full-width marks in half width, when distinct. */
	length = convert_build_half(text, start, end, buffer, sizeof(buffer));
	if (length != 0U) {
		duplicate = convert_matches_tail(buffer, length, tails, lengths, count);
		if (!duplicate && count < CONVERT_TAILS_MAX) {
			memcpy(tails[count], buffer, length + 1U);
			lengths[count] = length;
			count++;
		}
	}

	/* Succeeded: the number of distinct tail forms. */
	return count;
}

/*
 * Tells whether a candidate matches one of the collected tail forms.
 */
static bool
convert_matches_tail(
	const char *candidate,
	size_t length,
	char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX],
	const size_t lengths[CONVERT_TAILS_MAX],
	size_t tail_count)
{
	size_t i;
	bool same;

	/* Checks each collected tail form. */
	for (i = 0; i < tail_count; i++) {
		same = ja_bytes_equal(tails[i], lengths[i], candidate, length);
		if (same)
			return true;
	}

	/* Does not match any tail form. */
	return false;
}

/*
 * Finds a candidate in a segment by its bytes; returns segment->candidate_count
 * when not found.
 */
static size_t
convert_find_candidate(
	const struct ja_segment *segment,
	const char *candidate,
	size_t length)
{
	size_t existing_length;
	size_t i;
	bool same;

	/* Searches the segment's current candidates linearly. */
	for (i = 0; i < segment->candidate_count; i++) {
		existing_length = strlen(segment->candidates[i]);
		same = ja_bytes_equal(segment->candidates[i], existing_length, candidate, length);
		if (same)
			return i;
	}

	/* Not present in the segment. */
	return segment->candidate_count;
}

/*
 * Moves the candidate and its words from index from down to index to,
 * shifting the entries between them up by one.
 */
static void
convert_move_candidate(
	struct ja_segment *segment,
	size_t from,
	size_t to)
{
	char saved_text[IME_CANDIDATE_MAX];
	struct ja_candidate_words saved_words;
	size_t i;

	/* Nothing to move unless from lies strictly after to inside the list. */
	if (from <= to || from >= segment->candidate_count)
		return;

	/* Saves the moving entry and shifts the preceding entries forward together. */
	memcpy(saved_text, segment->candidates[from], sizeof(saved_text));
	saved_words = segment->words[from];
	for (i = from; i > to; i--) {
		memcpy(segment->candidates[i], segment->candidates[i - 1U], sizeof(segment->candidates[i]));
		segment->words[i] = segment->words[i - 1U];
	}

	/* Writes the saved candidate and its words into to. */
	memcpy(segment->candidates[to], saved_text, sizeof(segment->candidates[to]));
	segment->words[to] = saved_words;
}

/*
 * Places a candidate at target_pos: moves an existing entry with its words,
 * or appends at the back, describes it while candidate 0 stays in place,
 * then moves it to target_pos.
 */
static void
convert_place_candidate(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	struct ja_segment *segment,
	const char *candidate,
	size_t length,
	size_t target_pos)
{
	size_t found;
	size_t before;
	bool added;

	/* Rejects empty or oversized candidates. */
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return;

	/* Moves an existing candidate together with its words without re-describing. */
	found = convert_find_candidate(segment, candidate, length);
	if (found < segment->candidate_count) {
		if (found > target_pos)
			convert_move_candidate(segment, found, target_pos);
		return;
	}

	/* Appends at the back (freeing the last slot when full), describes, then shifts into target_pos. */
	if (segment->candidate_count >= IME_CANDIDATES_MAX && target_pos < IME_CANDIDATES_MAX)
		segment->candidate_count = IME_CANDIDATES_MAX - 1U;

	before = segment->candidate_count;
	added = ja_segment_add_candidate(segment, candidate, length);
	if (!added || segment->candidate_count <= before)
		return;

	ja_lattice_describe(lattice, text, segment, before);
	if (before > target_pos)
		convert_move_candidate(segment, before, target_pos);
}

/*
 * Appends a non-tail candidate and describes it, leaving enough slots free
 * at the end of the segment for every tail form not yet listed.
 */
static void
convert_append_body(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	struct ja_segment *segment,
	const char *candidate,
	size_t length,
	char tails[CONVERT_TAILS_MAX][IME_CANDIDATE_MAX],
	const size_t tail_lengths[CONVERT_TAILS_MAX],
	size_t tail_count)
{
	size_t found;
	size_t missing;
	size_t before;
	size_t i;
	bool same;
	bool added;

	/* Rejects empty, oversized, or duplicate candidates. */
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return;

	found = convert_find_candidate(segment, candidate, length);
	if (found < segment->candidate_count)
		return;

	/* Counts how many tail forms still need slots after this candidate is added. */
	missing = 0;
	for (i = 0; i < tail_count; i++) {
		same = ja_bytes_equal(tails[i], tail_lengths[i], candidate, length);
		if (same)
			continue;

		found = convert_find_candidate(segment, tails[i], tail_lengths[i]);
		if (found >= segment->candidate_count)
			missing++;
	}

	/* Leaves the final slots free for any tail forms still missing. */
	if (segment->candidate_count + 1U + missing > IME_CANDIDATES_MAX)
		return;

	/* Appends the candidate and describes its words through the lattice. */
	before = segment->candidate_count;
	added = ja_segment_add_candidate(segment, candidate, length);
	if (added && segment->candidate_count > before)
		ja_lattice_describe(lattice, text, segment, before);
}

/*
 * Compares the two splits of each smallest aligned range whose dictionary
 * spans are all everyday but cut otherwise than the table's, and drops the
 * everyday flag of those spans when the table's split is cheaper by more
 * than CONVERT_SPLIT_MARGIN, so that ja_convert_choose_spans() takes the
 * table's (似合って, not に会って).  The flag also goes where the table reads
 * a name that ends with 野.  Uses the scratch segment.
 */
static void
convert_weigh_splits(
	struct ja_convert *convert,
	const struct ja_text *text,
	const struct ja_left *left,
	const struct ja_user *chosen,
	size_t dict_count,
	size_t table_count)
{
	struct ja_span *dict;
	const struct ja_span *table;
	const struct ja_left *before;
	struct ja_left previous;
	char buffer[IME_CANDIDATE_MAX];
	size_t dict_from;
	size_t table_from;
	size_t dict_to;
	size_t table_to;
	size_t i;
	uint32_t right;
	int32_t dict_cost;
	int32_t table_cost;
	bool everyday;
	bool marks;
	bool name_no;
	bool priced;

	/* Walks both splits together, one aligned range at a time. */
	dict = convert->dict_spans;
	table = convert->table_spans;
	dict_to = 0;
	table_to = 0;
	while (dict_to < dict_count && table_to < table_count) {
		/* Takes one span of each split, then more of the one that ends first until both end together. */
		dict_from = dict_to;
		table_from = table_to;
		dict_to++;
		table_to++;
		while (dict[dict_to - 1U].end != table[table_to - 1U].end) {
			/* A split with nothing left leaves the rest as it is. */
			if (dict[dict_to - 1U].end < table[table_to - 1U].end) {
				if (dict_to >= dict_count)
					return;

				dict_to++;
			} else {
				if (table_to >= table_count)
					return;

				table_to++;
			}
		}

		/*
		 * The の the dictionary reads as the particle after an everyday word
		 * (中の) the table reads as the end of a name (中野): only the table
		 * knows which of the two the words around it take.
		 */
		name_no = false;
		for (i = table_from; i < table_to; i++) {
			if (table[i].name_no)
				name_no = true;
		}

		/* A longer word of the dictionary (母の日) keeps its の. */
		if (name_no && dict_to - dict_from >= table_to - table_from) {
			for (i = dict_from; i < dict_to; i++)
				dict[i].everyday = false;
			continue;
		}

		/* The same single span is no other split. */
		if (dict_to - dict_from == 1U && table_to - table_from == 1U)
			continue;

		/* Only everyday words are taken before the table's. */
		everyday = true;
		for (i = dict_from; i < dict_to; i++) {
			if (!dict[i].everyday)
				everyday = false;
		}

		if (!everyday)
			continue;

		/* A range with a mark in it has no price. */
		marks = ja_convert_range_has_mark(text, dict[dict_from].start, dict[dict_to - 1U].end);
		if (marks)
			continue;

		/* The word before the range: the caller's, or the last word of the table's span there. */
		before = NULL;
		if (table_from == 0U) {
			before = left;
		} else {
			/* A mark before the range leaves it at the start of a sentence. */
			marks = ja_convert_range_all_marks(text, table[table_from - 1U].start, table[table_from - 1U].end);
			if (!marks) {
				/* Writes the table's span before and takes its last word. */
				convert->work.start = table[table_from - 1U].start;
				convert->work.end = table[table_from - 1U].end;
				ja_lattice_candidates(convert->lattice, text, convert->work.start, convert->work.end,
						      NULL, UINT32_MAX, chosen, 1U, &convert->work);
				ja_convert_segment_left(text, &convert->work, &previous, buffer);
				before = &previous;
			}
		}

		/* The word after it: the table's, undecided when it has no number, or the end of the sentence. */
		right = 0;
		if (table_to < table_count) {
			right = table[table_to].first_lexeme;
			if (right == JA_MODEL_WORD_UNKNOWN)
				right = UINT32_MAX;
		}

		/* Prices the dictionary's split between the words around the range. */
		priced = convert_split_cost(convert, text, before, right, chosen, dict + dict_from, dict_to - dict_from, &dict_cost);
		if (!priced)
			continue;

		/* Prices the table's split between the same words. */
		priced = convert_split_cost(convert, text, before, right, chosen, table + table_from, table_to - table_from, &table_cost);
		if (!priced)
			continue;

		/* A much cheaper split of the table leaves the range to it. */
		if (dict_cost - table_cost > CONVERT_SPLIT_MARGIN) {
			for (i = dict_from; i < dict_to; i++)
				dict[i].everyday = false;
		}
	}
}

/*
 * Adds up the table's cheapest writing of each span of a split, each priced
 * after the one before it, between the words left and right of the split.
 * Returns false when the table has no writing for a span.  The sum is of at
 * most JA_UNITS_MAX clauses and fits.
 */
static bool
convert_split_cost(
	struct ja_convert *convert,
	const struct ja_text *text,
	const struct ja_left *left,
	uint32_t right,
	const struct ja_user *chosen,
	const struct ja_span *spans,
	size_t count,
	int32_t *cost)
{
	struct ja_left previous;
	const struct ja_left *before;
	char buffer[IME_CANDIDATE_MAX];
	size_t i;
	uint32_t after;

	/* Prices each span; only the last has a word decided after it. */
	*cost = 0;
	before = left;
	for (i = 0; i < count; i++) {
		/* The word after the split is known to its last span alone. */
		after = UINT32_MAX;
		if (i + 1U == count)
			after = right;

		/* Writes the span the table's cheapest way. */
		convert->work.start = spans[i].start;
		convert->work.end = spans[i].end;
		ja_lattice_candidates(convert->lattice, text, spans[i].start, spans[i].end,
				      before, after, chosen, 1U, &convert->work);
		if (convert->work.candidate_count == 0U)
			return false;

		*cost += convert->work.words[0].cost;

		/* Its last word is before the next span; the candidate is copied before the segment is used again. */
		ja_convert_segment_left(text, &convert->work, &previous, buffer);
		before = &previous;
	}

	/* Succeeded: the whole split has a price. */
	return true;
}

/*
 * Counts the characters of the reading that a writing ends with as typed, a
 * particle among them: the kana after its last kanji (2 of 行こう, 1 of 版は),
 * or the whole of a writing all in hiragana.
 */
static size_t
convert_own_kana(
	const struct ja_text *text,
	const struct ja_segment *segment,
	const char *writing)
{
	size_t position;
	size_t unit;
	size_t used;
	uint32_t code;
	uint32_t reading_code;

	/* Walks back while the writing has the reading's own kana, each of three bytes. */
	position = strlen(writing);
	unit = segment->end;
	while (unit > segment->start && position >= 3U) {
		/* Reads the writing's last character and the reading's unit beside it. */
		code = 0;
		used = ja_utf8_decode(writing + position - 3U, 3U, &code);
		reading_code = convert_unit_code(text, unit - 1U);

		/* A kanji or another character ends the kana. */
		if (used != 3U || code != reading_code)
			break;

		position -= 3U;
		unit--;
	}

	/* Succeeded: the characters walked over. */
	return segment->end - unit;
}

/*
 * Counts the okurigana a writing ends with: its kana after its last kanji
 * as typed (2 of 行こう), where a particle alone after the kanji is not
 * counted (版は has 0) and a writing all in hiragana counts whole.
 */
static size_t
convert_ending(
	const struct ja_text *text,
	const struct ja_segment *segment,
	const char *writing)
{
	size_t kana;
	size_t unit;
	bool particle;

	/* A particle after the kanji is no part of the word; each kana is three bytes. */
	kana = convert_own_kana(text, segment, writing);
	unit = segment->end - kana;
	if (kana != 0U && strlen(writing) != kana * 3U) {
		particle = ja_is_particle(text, unit, segment->end);
		if (particle)
			return 0;
	}

	return kana;
}

/*
 * Tells whether the kana after a word's last kanji show that it is
 * conjugated: た (来た), or more than one kana before any particle (行こう).
 * One other kana may as well end a noun (話し) or a plain form that shares
 * its reading with a noun (焼く, 役).
 */
static bool
convert_is_conjugated(
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	uint32_t code;
	bool particle;

	/* No kana follow the kanji. */
	if (start >= end)
		return false;

	/* Reads the first of those kana: た writes the past. */
	code = convert_unit_code(text, start);
	if (code == 0x305fU)
		return true;

	/* One kana alone. */
	if (start + 1U == end)
		return false;

	/* One kana and a particle after it. */
	particle = ja_is_particle(text, start + 1U, end);
	if (particle)
		return false;

	/* Succeeded: two kana or more before any particle. */
	return true;
}

/*
 * Tells whether a writing begins with the honorific お or ご written in kana.
 */
static bool
convert_is_honorific(
	const char *writing)
{
	int differs_o;
	int differs_go;

	differs_o = strncmp(writing, "お", strlen("お"));
	differs_go = strncmp(writing, "ご", strlen("ご"));
	if (differs_o != 0 && differs_go != 0)
		return false;

	/* Succeeded: it begins with one. */
	return true;
}

/*
 * Tells whether a writing is a phrase: を, が or に with a character other
 * than hiragana on both sides of it (道が混む, 肩が凝る).
 */
static bool
convert_is_phrase(
	const char *writing)
{
	size_t length;
	size_t position;
	size_t used;
	uint32_t code;
	bool hiragana;
	bool word_before;
	bool particle_before;

	/* Walks the characters, each beside the one before it. */
	length = strlen(writing);
	word_before = false;
	particle_before = false;
	for (position = 0; position < length; position += used) {
		code = 0;
		used = ja_utf8_decode(writing + position, length - position, &code);
		if (used == 0U)
			return false;

		/* A word follows a particle that follows a word. */
		hiragana = ja_is_hiragana(code);
		if (particle_before && !hiragana)
			return true;

		/* を, が and に join the words of a phrase. */
		particle_before = false;
		if (word_before && (code == 0x3092U || code == 0x304cU || code == 0x306bU))
			particle_before = true;

		word_before = !hiragana;
	}

	/* No particle has a word on both sides. */
	return false;
}

/*
 * Whether the table writes a range so much more cheaply than the dictionary's
 * writing of it that the table's writing is taken: by more than margin.
 * listed holds the table's candidates of the range.  A writing the table has
 * no word for is kept; one missing from a full list is judged by the last on
 * the list when absent is set, else kept.
 */
static bool
convert_table_cheaper(
	const struct ja_segment *listed,
	const char *writing,
	int32_t margin,
	bool absent)
{
	const struct ja_candidate_words *last;
	size_t i;
	int differs;

	/* The dictionary's writing among the table's, with a word the table knows. */
	for (i = 0; i < listed->candidate_count; i++) {
		differs = strcmp(listed->candidates[i], writing);
		if (differs != 0)
			continue;
		if (!listed->words[i].content_known)
			return false;
		if (listed->words[i].cost - listed->words[0].cost > margin)
			return true;
		return false;
	}

	/* The writing costs more than the last of a full list, so it is dearer still. */
	if (absent && listed->candidate_count >= CONVERT_LISTED_MAX) {
		last = &listed->words[listed->candidate_count - 1U];
		if (last->cost - listed->words[0].cost > margin)
			return true;
	}

	/* The table gives no price for it. */
	return false;
}

/*
 * Whether the word left of a range is the て or で of a て form (行って,
 * 読んで), not the particle で nor a word that only ends so (初めて).
 */
static bool
convert_after_te(
	const struct ja_model *model,
	const struct ja_text *text,
	size_t start,
	const struct ja_left *left)
{
	size_t end;
	uint32_t place;
	int differs;
	bool particle;
	bool matched;

	/* Nothing is before the start of a sentence. */
	if (left == NULL || left->surface == NULL)
		return false;

	/* The て is a word of its own. */
	differs = strcmp(left->surface, "て");
	if (differs == 0)
		return true;

	/* The voiced one shares its writing with the particle, which the table lists as one. */
	differs = strcmp(left->surface, "で");
	if (differs == 0 && left->lexeme > JA_MODEL_WORD_SYMBOL) {
		particle = ja_model_particle(model, left->lexeme, &place);
		if (particle)
			return false;

		/* Succeeded: a で the table does not keep as a particle. */
		return true;
	}

	/* なって may be read as な and the particle って. */
	differs = strcmp(left->surface, "って");
	if (differs == 0 && start >= 3U) {
		matched = ja_text_match(text, start - 3U, "なって", &end);
		if (matched)
			return true;
	}

	/* Another word. */
	return false;
}

/*
 * Whether a range reads as a form of a helping verb with the particles after
 * it (みます, おいたので, くれた).
 */
static bool
convert_is_helper(
	const struct ja_text *text,
	size_t start,
	size_t end)
{
	bool ends[JA_UNITS_MAX + 1U];
	bool tails[JA_UNITS_MAX + 1U];
	size_t stem_end;
	size_t i;
	bool matched;

	/* Marks where the forms of 来る can end. */
	memset(ends, 0, sizeof(ends));
	ja_inflect_kuru_ends(text, start, ends);

	/* Adds where the forms of each listed verb can end. */
	for (i = 0; i < sizeof(convert_helpers) / sizeof(convert_helpers[0]); i++) {
		matched = ja_text_match(text, start, convert_helpers[i].stem, &stem_end);
		if (matched)
			ja_inflect_conjugated_ends(text, stem_end, convert_helpers[i].letter, convert_helpers[i].conjugation, ends);
	}

	/* One of the forms must reach the end, with particles or without. */
	for (i = start + 1U; i <= end; i++) {
		if (!ends[i])
			continue;

		/* Marks where the particles after this form can end. */
		memset(tails, 0, sizeof(tails));
		ja_particle_ends(text, i, tails);
		if (tails[end])
			return true;
	}

	/* No helping verb. */
	return false;
}

/*
 * Puts the reading as typed before a segment's other candidates.  A reading
 * too long to be a candidate leaves the list as it is.
 */
static void
convert_reading_first(
	const struct ja_text *text,
	struct ja_segment *listed)
{
	const char *reading;
	size_t length;
	size_t found;
	bool added;

	/* Looks for the reading among the candidates. */
	reading = text->bytes + text->offsets[listed->start];
	length = text->offsets[listed->end] - text->offsets[listed->start];
	found = convert_find_candidate(listed, reading, length);

	/* Adds it at the end; it takes the last place of a full list that lacks it. */
	if (found >= listed->candidate_count) {
		if (listed->candidate_count >= IME_CANDIDATES_MAX)
			listed->candidate_count = IME_CANDIDATES_MAX - 1U;

		added = ja_segment_add_candidate(listed, reading, length);
		if (!added)
			return;

		found = listed->candidate_count - 1U;
	}

	/* The others keep their order. */
	convert_move_candidate(listed, found, 0U);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion through the table of words (ja-model.c): the lattice of the
 * words a reading can be made of, the cheapest way through it, that way cut
 * into clauses, the texts a clause can be written as, and what the last word
 * of each such text is.
 *
 * The lattice is built over tokens: a kana (hiragana or ー) is one token and
 * words of up to 16 of them are looked up; a run of digits, and a run of
 * other characters that are no kana, are each one token and one word.  The
 * marks that end a sentence are no words; a split converts each piece between
 * them as a sentence of its own.
 *
 * At every position the cheapest LEFT words that end there are kept, with the
 * cheapest word of each kind of class that is not among them, and each word
 * keeps its cheapest word before it.  Following a word costs what their two
 * classes cost and what the right word costs by itself, or the cost the table
 * keeps for the two words when that is lower; a word adds the cost of its
 * reading.  A word the table does not know has 1 to 8 kana and is written in
 * katakana when its reading looks katakana, else as read.
 *
 * A particle listed by the table also keeps other ways to it whose words
 * before differ, at most LATTICE_SECONDS at a position: the cheapest of them,
 * and each other one the table has costs across the particle for.  Following
 * a particle costs what the table keeps for the word before it and the
 * particle, when that is lower than what following the particle alone costs.
 *
 * The user's choices are kept by a reading.  The newest three of a key take
 * cost off the words written so; a chosen writing that no word of the reading
 * has joins the lattice as a common noun (or as a number or a symbol).
 *
 * A clause's reading, and one run of digits or of other characters, is at
 * most LATTICE_CLAUSE_BYTES bytes, so that a candidate written as read always
 * fits: a longer run is cut into several words, and a word that would take a
 * clause past it starts the next.  A way whose text is already longer than a
 * candidate can be is not followed further.
 *
 * The order of equal costs is fixed: words ending at a position are in the
 * order of (cost, word number, start), the word before is the first of the
 * cheapest in that order, and the candidates come in the order (cost, order of
 * being queued).  The Python decoder that checks the table has the same
 * rules, so both give the same clauses and the same candidates.
 *
 * All the working memory is taken when the lattice is made.  A damaged table
 * cannot make a conversion long: a node gives at most
 * LATTICE_NODE_PAIRS_MAX words, and the candidate search takes at most
 * LATTICE_POPS entries off its queue.  No function calls itself.
 */

#include "ja.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The positions of the longest piece: one more than its tokens. */
#define LATTICE_POSITIONS	(JA_UNITS_MAX + 1U)

/* The cheapest words kept at a position, and the most words added for kinds not among them. */
#define LATTICE_LEFT		40U
#define LATTICE_KINDS		8U

/* The most other ways to particles kept at a position, after the other words; also the most of one particle. */
#define LATTICE_SECONDS		8U
#define LATTICE_KEPT		(LATTICE_LEFT + LATTICE_KINDS + LATTICE_SECONDS)

/* The kinds of class (the table's eight, and one more for the word the table does not know). */
#define LATTICE_KIND_UNKNOWN	8U
#define LATTICE_KIND_COUNT	9U

/* The kinds that make a word join the clause before it, or after it, and the kind left out of what is learned at the end. */
#define LATTICE_KIND_PREFIX	2U
#define LATTICE_KIND_SUFFIX	3U
#define LATTICE_KIND_ATTACHED	4U
#define LATTICE_KIND_COUNTER	6U

/* The most words one node of the trie is read for. */
#define LATTICE_NODE_PAIRS_MAX	256U

/* The longest reading a word or a choice of the user is looked up with, and the longest word the table does not know, in characters. */
#define LATTICE_WORD_UNITS_MAX	JA_HEADWORD_MAX
#define LATTICE_UNKNOWN_KANA_MAX	8U

/* What a word the table does not know costs: a base, and a part for each kana (half of it for a reading that looks katakana). */
#define LATTICE_UNKNOWN_BASE	(10 * 256)
#define LATTICE_UNKNOWN_EACH	(6 * 256)

/*
 * The words of one start position handled at once.  One reading gives at most
 * LATTICE_NODE_PAIRS_MAX words of the table, one other word and the user's own
 * words (JA_USER_CANDIDATES_MAX), which all fit.
 */
#define LATTICE_BATCH		768U
#define LATTICE_GROUP_MAX	(LATTICE_NODE_PAIRS_MAX + 1U + JA_USER_CANDIDATES_MAX)

/* The positions ahead of a start position that words can end at, plus one. */
#define LATTICE_RING		(LATTICE_WORD_UNITS_MAX + 1U)

/*
 * The candidates of a clause, the longest queue of partial ways, and the most
 * entries taken off it.  CONVERT_LISTED_MAX of ja-convert.c must keep the
 * same value as LATTICE_CANDIDATES.
 */
#define LATTICE_CANDIDATES	12U
#define LATTICE_QUEUE		512U
#define LATTICE_POPS		4096U

/* Nouns that are this many characters or fewer together make one clause. */
#define LATTICE_NOUN_CHARS	4U

/* The longest reading of a clause, and of a run of digits or of other characters, in bytes. */
#define LATTICE_CLAUSE_BYTES	(IME_CANDIDATE_MAX - 1U)

/* The control characters after ASCII's: DEL and the C1 controls. */
#define LATTICE_DELETE		0x7fU
#define LATTICE_C1_LAST		0x9fU

/*
 * What the user's choices take off a word's cost: all of it for the newest
 * choice, half for the second, and a quarter for the third.  Older choices
 * take nothing off.
 */
#define LATTICE_USER_READING	(2 * 256)
#define LATTICE_USER_RANKS	3U

/* The most extra connection cost a standalone choice may pay over the candidate it replaces (3 bits). */
#define LATTICE_REPLACE_MARGIN	(3U * 256U)

/* The index that stands for "no entry". */
#define LATTICE_NONE		0xffffU

/* The digits that are not ASCII. */
#define LATTICE_FULL_ZERO	0xff10U
#define LATTICE_FULL_NINE	0xff19U

/* The kana the lattice reads: the hiragana and the long-vowel mark; ゔ marks a katakana word. */
#define LATTICE_KANA_FIRST	0x3041U
#define LATTICE_KANA_LAST	0x3096U
#define LATTICE_LONG_MARK	0x30fcU
#define LATTICE_KANA_VU		0x3094U

/* The kana の, and the kanji that names of families and places write it with. */
#define LATTICE_KANA_NO		0x306eU
#define LATTICE_NAME_NO		"野"

/*
 * What one character of a composition is to the lattice.  A run of characters
 * of one of the middle two kinds is one token; a mark is no token at all.
 */
enum lattice_type {
	LATTICE_KANA,
	LATTICE_DIGITS,
	LATTICE_OTHER,
	LATTICE_MARK
};

/*
 * One word that ends at a position, with the cheapest way to it.
 *
 * The entries of a position are written once, when the position is reached,
 * and then only read, until the next call overwrites them.
 */
struct lattice_entry {
	int32_t cost;
	uint32_t lexeme;

	/* The writing when form is JA_MODEL_TEXT; else it comes from the reading of the tokens. */
	const char *surface;
	uint16_t surface_length;

	/* The index of the word before; LATTICE_NONE for the word the piece starts from. */
	uint16_t back;

	uint16_t word_class;
	uint16_t reading_cost;

	/* The tokens the word begins and ends at. */
	uint8_t start;
	uint8_t end;

	uint8_t form;
	uint8_t kind;

	/* A common noun of the user's own, which has no number of its own and no pairs in the table. */
	uint8_t extra;

	/* A word added from the user's choices that no word of the table or literal had. */
	uint8_t user_word;
};

/*
 * One word found starting at the position being handled, until the cheapest
 * word before it is known.  discount holds the cost reduction from the
 * reading-only user choices for this word.
 */
struct lattice_word {
	struct lattice_entry entry;
	uint32_t word_cost;
	int32_t discount;
};

/*
 * One partial way on the queue of the candidate search: the word it starts
 * with, the link to the words right of it and their cost.
 */
struct lattice_item {
	int32_t cost;

	/* The cost of what is right of the word next to this one, without the step from this word to it. */
	int32_t rest;

	uint32_t order;
	uint16_t entry;
	uint16_t link;
};

/*
 * One word of a partial way that was taken off the queue, kept so that the
 * ways that go on from it can give their text.
 */
struct lattice_link {
	uint16_t entry;
	uint16_t next;

	/* The bytes of this word's writing and of those right of it. */
	uint16_t bytes;
};

/*
 * The lattice: the table it reads and all its working memory.
 *
 * The fields from text to the tokens describe the piece being converted and
 * are good for one call only.
 */
struct ja_lattice {
	const struct ja_model *model;

	/* The highest cost of a common noun, which a word of the user's own costs; found when first needed. */
	uint32_t noun_cost;
	bool noun_cost_found;

	/* The composition and the user's choices of the call; chosen is NULL when there are none. */
	const struct ja_text *text;
	const struct ja_user *chosen;

	/* The tokens of the piece: where each begins (and the end), its kind, and the code of a kana. */
	size_t token_count;
	uint16_t token_unit[LATTICE_POSITIONS];
	uint8_t token_type[JA_UNITS_MAX];
	uint32_t token_code[JA_UNITS_MAX];

	/* The words kept at each position (LATTICE_KEPT slots each) and how many. */
	struct lattice_entry entries[LATTICE_POSITIONS * LATTICE_KEPT];
	uint8_t entry_count[LATTICE_POSITIONS];

	/* The number of the word before the one left of the range; 0 when there is none. */
	uint32_t before;

	/* For each kept word, the table's row of costs after it for the word before it; 0 for none. */
	uint32_t across_row[LATTICE_POSITIONS * LATTICE_KEPT];

	/* For the positions not yet reached, the cheapest word of each kind, and which kinds have one. */
	struct lattice_entry kind_best[LATTICE_RING][LATTICE_KIND_COUNT];
	uint16_t kind_present[LATTICE_RING];

	/* For the positions not yet reached, the second ways to particles, the cheapest first, and how many. */
	struct lattice_entry seconds[LATTICE_RING][LATTICE_SECONDS];
	uint8_t second_count[LATTICE_RING];

	/* The words starting at one position, and their order by word number. */
	struct lattice_word words[LATTICE_BATCH];
	uint16_t word_order[LATTICE_BATCH];
	size_t word_count;

	/* The queue of the candidate search, the cheapest last, and the words taken off it. */
	struct lattice_item queue[LATTICE_QUEUE];
	size_t queue_count;
	struct lattice_link links[LATTICE_POPS];

	/* The words of the cheapest way, last first. */
	uint16_t path[JA_UNITS_MAX];

	/* Cached reading-only user lookups from lattice_forward, reused by search and user_choice. */
	const struct ja_user_entry *reading_cache[JA_UNITS_MAX][LATTICE_WORD_UNITS_MAX];
};

static uint32_t lattice_unit_code(const struct ja_text *text, size_t unit);
static enum lattice_type lattice_type_of(uint32_t code);
static uint32_t lattice_noun_cost(const struct ja_model *model);
static void lattice_tokens(struct ja_lattice *lattice, size_t start, size_t end);
static void lattice_forward(struct ja_lattice *lattice, const struct ja_left *left);
static void lattice_root(struct ja_lattice *lattice, const struct ja_left *left);
static void lattice_words(struct ja_lattice *lattice, size_t position);
static void lattice_literal_word(struct ja_lattice *lattice, size_t position);
static void lattice_table_words(struct ja_lattice *lattice, size_t position, size_t end, uint32_t node);
static void lattice_unknown_word(struct ja_lattice *lattice, size_t position, size_t end);
static void lattice_user_words(struct ja_lattice *lattice, size_t position, size_t end, size_t group);
static void lattice_user_extra(struct ja_lattice *lattice, size_t position, size_t end, size_t group, const struct ja_user_entry *choices);
static void lattice_extra_word(struct ja_lattice *lattice, size_t position, size_t end, const char *surface, size_t length);
static void lattice_user_discount(struct ja_lattice *lattice, size_t group, const struct ja_user_entry *reading_choices);
static bool lattice_entry_surface(const struct ja_lattice *lattice, const struct lattice_entry *entry, char *buffer, size_t size, const char **surface, size_t *length);
static struct lattice_word *lattice_new_word(struct ja_lattice *lattice, size_t position, size_t end);
static void lattice_join(struct ja_lattice *lattice, size_t position);
static void lattice_join_classes(struct ja_lattice *lattice, size_t position);
static void lattice_join_pairs(struct ja_lattice *lattice, size_t position);
static void lattice_join_row(struct ja_lattice *lattice, uint16_t left, uint32_t first, uint32_t end, bool across);
static void lattice_merge_row(struct ja_lattice *lattice, uint16_t left, uint32_t first, uint32_t end, bool across);
static void lattice_search_row(struct ja_lattice *lattice, uint16_t left, uint32_t first, uint32_t end, bool across);
static bool lattice_follower(const struct ja_lattice *lattice, bool across, uint32_t index, uint32_t *right, uint32_t *cost);
static uint32_t lattice_before_lexeme(const struct ja_lattice *lattice, const struct lattice_entry *entry);
static bool lattice_across(const struct ja_lattice *lattice, uint32_t row, uint32_t right, uint32_t *cost);
static int32_t lattice_step(const struct ja_lattice *lattice, uint16_t left, const struct lattice_entry *right);
static int32_t lattice_step_right(const struct ja_lattice *lattice, uint16_t index, uint16_t link, uint32_t right, bool across);
static void lattice_mark_right(const struct ja_lattice *lattice, uint16_t link, uint32_t right, struct ja_candidate_words *words);
static void lattice_second(struct ja_lattice *lattice, size_t position, const struct lattice_word *word);
static void lattice_keep_second(struct ja_lattice *lattice, const struct lattice_entry *entry);
static void lattice_offer(struct lattice_word *word, int32_t cost, uint16_t left);
static void lattice_sort_words(struct ja_lattice *lattice);
static void lattice_keep(struct ja_lattice *lattice, const struct lattice_entry *entry);
static void lattice_settle(struct ja_lattice *lattice, size_t position);
static bool lattice_before(const struct lattice_entry *left, const struct lattice_entry *right);
static int32_t lattice_connect(const struct ja_lattice *lattice, const struct lattice_entry *left, const struct lattice_entry *right);
static int32_t lattice_connect_word(const struct ja_lattice *lattice, const struct lattice_entry *left, uint32_t right);
static const struct ja_user_entry *lattice_reading_choices(const struct ja_lattice *lattice, const struct lattice_entry *word);
static int32_t lattice_rank(const struct ja_user_entry *choices, const char *surface, size_t length, int32_t full);
static bool lattice_is_user_choice(const struct ja_lattice *lattice, const struct lattice_entry *entry);
static const char *lattice_reading(const struct ja_lattice *lattice, size_t start, size_t end, size_t *length);
static size_t lattice_units(const struct ja_lattice *lattice, size_t start, size_t end);
static bool lattice_append(const struct ja_lattice *lattice, const struct lattice_entry *entry, bool flip, char *out, size_t size, size_t *length);
static bool lattice_katakana(const char *reading, size_t reading_length, char *out, size_t size, size_t *length);
static size_t lattice_chars(const struct ja_lattice *lattice, const struct lattice_entry *entry);
static bool lattice_usable(const char *surface, size_t length);
static size_t lattice_clauses(struct ja_lattice *lattice, struct ja_span *spans, size_t count);
static bool lattice_is_name_no(const struct ja_lattice *lattice, const struct lattice_entry *entry);
static size_t lattice_best_path(struct ja_lattice *lattice);
static void lattice_push(struct ja_lattice *lattice, int32_t cost, int32_t rest, uint32_t order, uint16_t entry, uint16_t link);
static void lattice_search(struct ja_lattice *lattice, uint32_t right, size_t limit, struct ja_segment *segment);
static size_t lattice_word_bytes(const struct ja_lattice *lattice, const struct lattice_entry *entry);
static bool lattice_text(const struct ja_lattice *lattice, uint16_t link, bool flip, char *out, struct ja_candidate_words *words);
static void lattice_list(struct ja_segment *segment, const char *text, const struct ja_candidate_words *words);
static void lattice_place_flipped(struct ja_segment *segment, const char *flipped, size_t limit);
static bool lattice_pair_writing(const struct ja_model_word *word, const char *reading, size_t reading_length, char *buffer, size_t size, const char **writing, size_t *length);
static uint32_t lattice_attached_cost(const struct ja_lattice *lattice, const struct ja_text *text, size_t start, size_t end, uint32_t attached_class, const char *surface, size_t surface_length);
static bool lattice_find_word(const struct ja_lattice *lattice, const struct ja_text *text, size_t start, size_t end, const char *candidate, size_t candidate_length, uint32_t *lexeme);

/*
 * Makes a lattice that converts with a table of words.
 *
 * The table must stay open as long as the lattice is used.  Returns 0,
 * EINVAL without a table, or ENOMEM.
 */
int
ja_lattice_create(
	struct ja_lattice **lattice,
	const struct ja_model *model)
{
	struct ja_lattice *made;

	/* The caller's pointer stays NULL until the lattice is complete. */
	*lattice = NULL;

	/* A lattice needs a table to read. */
	if (model == NULL)
		return EINVAL;

	/* Takes all the working memory at once. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The table; the cost of a word of the user's own is found when one is first added. */
	made->model = model;

	/* Succeeded: the lattice is ready. */
	*lattice = made;
	return 0;
}

/*
 * Frees a lattice; NULL is allowed.
 */
void
ja_lattice_free(
	struct ja_lattice *lattice)
{
	/* The one allocation holds everything. */
	free(lattice);
}

/*
 * Zeroes all working memory of a lattice while keeping its open table
 * reference and cached noun cost, so text from one field does not remain.
 */
void
ja_lattice_clear(
	struct ja_lattice *lattice)
{
	const struct ja_model *model;
	uint32_t noun_cost;
	bool noun_cost_found;

	/* Nothing to clear without a lattice. */
	if (lattice == NULL)
		return;

	/* Preserves the table reference and cached noun cost while wiping all working fields. */
	model = lattice->model;
	noun_cost = lattice->noun_cost;
	noun_cost_found = lattice->noun_cost_found;
	memset(lattice, 0, sizeof(*lattice));
	lattice->model = model;
	lattice->noun_cost = noun_cost;
	lattice->noun_cost_found = noun_cost_found;
}

/*
 * Splits a range of a composition into clauses along the cheapest way
 * through the lattice.
 *
 * left is the word before the range; NULL, or a NULL writing, is the start of
 * a sentence.  The range is closed as the end of a sentence.  The marks that
 * end a sentence make clauses of their own, and the piece after them starts a
 * new sentence.  spans has room for one clause per character of the range.
 * chosen holds the user's choices and may be NULL.
 *
 * Returns false, with *count 0, for a range that is empty or outside the
 * composition.
 */
bool
ja_lattice_split(
	struct ja_lattice *lattice,
	const struct ja_text *text,
	size_t start,
	size_t end,
	const struct ja_left *left,
	const struct ja_user *chosen,
	struct ja_span *spans,
	size_t *count)
{
	const struct ja_left *before;
	size_t piece;
	size_t stop;
	uint32_t code;
	enum lattice_type type;
	bool mark;
	bool next_mark;

	/* Nothing to split outside the composition. */
	*count = 0;
	if (start >= end || end > text->unit_count || end > JA_UNITS_MAX)
		return false;

	/* The text and the choices of this call. */
	lattice->text = text;
	lattice->chosen = NULL;
	if (chosen != NULL && chosen->entry_count > 0U)
		lattice->chosen = chosen;

	/* Takes each run of marks and each piece between them in turn. */
	before = left;
	piece = start;
	while (piece < end) {
		code = lattice_unit_code(text, piece);
		type = lattice_type_of(code);
		mark = false;
		if (type == LATTICE_MARK)
			mark = true;

		/* The run goes on while the units are marks, or are not. */
		stop = piece + 1U;
		while (stop < end) {
			code = lattice_unit_code(text, stop);
			type = lattice_type_of(code);
			next_mark = false;
			if (type == LATTICE_MARK)
				next_mark = true;
			if (next_mark != mark)
				break;
			stop++;
		}

		if (mark) {
			/* The marks stand for themselves, and the next piece begins a sentence. */
			memset(&spans[*count], 0, sizeof(spans[*count]));
			spans[*count].start = piece;
			spans[*count].end = stop;
			(*count)++;
			before = NULL;
		} else {
			/* Builds the lattice of the piece and cuts its cheapest way into clauses. */
			lattice_tokens(lattice, piece, stop);
			lattice_forward(lattice, before);
			*count = lattice_clauses(lattice, spans, *count);
		}

		piece = stop;
	}

	/* The composition and the choices are the caller's: they are not kept. */
	lattice->text = NULL;
	lattice->chosen = NULL;

	/* Succeeded: the clauses are in reading order. */
	return true;
}

/*
 * Lists the texts a range of a composition can be written as, the cheapest
 * first, between the word left of it and the word right of it, at most limit
 * of them (1 to 12; 0 is taken as 1 and more than 12 as 12).  The first is
 * the same whatever the limit.
 *
 * left is NULL, or has a NULL writing, at the start of a sentence; right is
 * the first word of the clause after the range (0 for the end of a sentence),
 * or UINT32_MAX when it is not decided, which adds no cost.  When the first
 * candidate has a word the table does not know, the second is that candidate
 * with those words in the other of hiragana and katakana, unless the limit is
 * 1.  Writes the candidates, their words and their number only.  A range that
 * has a mark in it, or is outside the composition, has no candidates here.
 * chosen may be NULL.
 */
void
ja_lattice_candidates(
	struct ja_lattice *lattice,
	const struct ja_text *text,
	size_t start,
	size_t end,
	const struct ja_left *left,
	uint32_t right,
	const struct ja_user *chosen,
	size_t limit,
	struct ja_segment *segment)
{
	size_t unit;
	uint32_t code;
	enum lattice_type type;

	/* Nothing listed yet. */
	segment->candidate_count = 0;

	/* Nothing to write outside the composition. */
	if (start >= end || end > text->unit_count || end > JA_UNITS_MAX)
		return;

	/* A range with a mark is no words; the other conversion lists it. */
	for (unit = start; unit < end; unit++) {
		code = lattice_unit_code(text, unit);
		type = lattice_type_of(code);
		if (type == LATTICE_MARK)
			return;
	}

	/* The limit is at least one and at most a clause's twelve. */
	if (limit == 0U)
		limit = 1U;
	if (limit > LATTICE_CANDIDATES)
		limit = LATTICE_CANDIDATES;

	/* The text and the choices of this call. */
	lattice->text = text;
	lattice->chosen = NULL;
	if (chosen != NULL && chosen->entry_count > 0U)
		lattice->chosen = chosen;

	/* Builds the lattice of the range and walks its cheapest ways backwards. */
	lattice_tokens(lattice, start, end);
	lattice_forward(lattice, left);
	lattice_search(lattice, right, limit, segment);

	/* The composition and the choices are the caller's: they are not kept. */
	lattice->text = NULL;
	lattice->chosen = NULL;
}

/*
 * Records the words of a candidate of a segment that did not come from the
 * lattice (a dictionary's, one learned before, or one written in another
 * form).
 *
 * In order: a range that ends with a mark ends a sentence; a word of the
 * table with the whole range as its reading and this writing is that word; a
 * candidate that ends in the same attached words as candidate 0 and is longer
 * than them takes its cut from candidate 0; otherwise it is one unknown word
 * (a number for digits, a symbol for other characters that are no kana).
 * Candidate 0 and its words must be in place for an index above 0.
 */
void
ja_lattice_describe(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	struct ja_segment *segment,
	size_t index)
{
	struct ja_candidate_words *words;
	const struct ja_candidate_words *first;
	const char *candidate;
	const char *zero;
	size_t length;
	size_t zero_length;
	size_t attached;
	size_t unit;
	uint32_t code;
	uint32_t lexeme;
	enum lattice_type type;
	enum lattice_type unit_type;
	bool same_type;
	bool found;
	int differs;

	/* Only a candidate of the segment, over a range inside the composition. */
	if (index >= segment->candidate_count || segment->start >= segment->end || segment->end > text->unit_count)
		return;

	/* The record of one unknown word that is the whole candidate. */
	candidate = segment->candidates[index];
	length = strlen(candidate);
	words = &segment->words[index];
	memset(words, 0, sizeof(*words));
	words->last_lexeme = JA_MODEL_WORD_UNKNOWN;
	words->content_bytes = (uint8_t)length;
	words->content_units = (uint8_t)(segment->end - segment->start);

	/* A range that ends with a mark ends the sentence. */
	code = lattice_unit_code(text, segment->end - 1U);
	type = lattice_type_of(code);
	if (type == LATTICE_MARK) {
		words->last_lexeme = 0;
		words->content_known = true;
		return;
	}

	/* A word of the table written so. */
	found = lattice_find_word(lattice, text, segment->start, segment->end, candidate, length, &lexeme);
	if (found) {
		words->last_lexeme = lexeme;
		words->content_known = true;
		return;
	}

	/* The attached words candidate 0 ends with, when this one ends with them too. */
	if (index > 0U) {
		first = &segment->words[0];
		zero = segment->candidates[0];
		zero_length = strlen(zero);
		attached = 0;
		if (first->content_bytes <= first->last_start && first->last_start < zero_length)
			attached = zero_length - first->content_bytes;

		/* A record that does not fit candidate 0 has no attached words to share. */
		if (attached > 0U && length > attached) {
			differs = memcmp(candidate + length - attached, zero + first->content_bytes, attached);
			if (differs == 0) {
				words->last_lexeme = first->last_lexeme;
				words->last_start = (uint8_t)(length - (zero_length - first->last_start));
				words->content_bytes = (uint8_t)(length - attached);
				words->content_units = first->content_units;

				/* The word before the last is candidate 0's, unless that is the one word before its attached one. */
				words->before_lexeme = first->before_lexeme;
				if (first->last_start == first->content_bytes) {
					words->before_lexeme = 0;

					/* It is this candidate's part before the attached word, when the table has it so. */
					found = lattice_find_word(lattice, text, segment->start, segment->start + first->content_units, candidate, length - attached, &lexeme);
					if (found)
						words->before_lexeme = lexeme;
				}

				return;
			}
		}
	}

	/* A range of digits, or of characters that are no kana, digits or marks, is a number or a symbol. */
	code = lattice_unit_code(text, segment->start);
	type = lattice_type_of(code);
	same_type = true;
	for (unit = segment->start + 1U; unit < segment->end; unit++) {
		code = lattice_unit_code(text, unit);
		unit_type = lattice_type_of(code);
		if (unit_type != type)
			same_type = false;
	}

	if (same_type && type == LATTICE_DIGITS) {
		words->last_lexeme = JA_MODEL_WORD_NUMBER;
		words->content_known = true;
	} else if (same_type && type == LATTICE_OTHER) {
		words->last_lexeme = JA_MODEL_WORD_SYMBOL;
		words->content_known = true;
	}
}

/*
 * Tells whether value can stand where held stands before an attached word:
 * both are written for the reading of [start, end), and value may cost at
 * most LATTICE_REPLACE_MARGIN more than held to be followed by attached_class.
 */
bool
ja_lattice_replaces(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	size_t start,
	size_t end,
	uint32_t attached_class,
	const char *held,
	size_t held_length,
	const char *value,
	size_t value_length)
{
	uint32_t held_cost;
	uint32_t value_cost;

	/* Refuses missing inputs, an invalid range, or no following attached class. */
	if (lattice == NULL ||
	    text == NULL ||
	    attached_class == 0U ||
	    start >= end ||
	    end > text->unit_count ||
	    held == NULL ||
	    held_length == 0U ||
	    value == NULL ||
	    value_length == 0U)
		return false;

	/* Finds each writing's lowest connection cost to the first attached word's class. */
	held_cost = lattice_attached_cost(lattice, text, start, end, attached_class, held, held_length);
	value_cost = lattice_attached_cost(lattice, text, start, end, attached_class, value, value_length);

	/* Rejects a replacement whose connection cost exceeds the margin over held. */
	if (value_cost > held_cost + LATTICE_REPLACE_MARGIN)
		return false;

	/* Succeeded: value fits before attached_class within the cost margin. */
	return true;
}

/*
 * Tells whether a code point is one of the sentence-ending marks in the
 * table's lattice.
 */
bool
ja_lattice_is_mark(
	uint32_t code)
{
	/* The marks that end a sentence: 、 。 ， ． ！ ？ ! ? */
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
 * Tells whether a code point is an ASCII or full-width digit in the
 * table's lattice.
 */
bool
ja_lattice_is_digit(
	uint32_t code)
{
	/* Narrow ASCII digits. */
	if (code >= '0' && code <= '9')
		return true;

	/* Full-width digits. */
	if (code >= LATTICE_FULL_ZERO && code <= LATTICE_FULL_NINE)
		return true;

	/* Not a digit. */
	return false;
}

/*
 * Gives the code point of a unit of a composition.
 */
static uint32_t
lattice_unit_code(
	const struct ja_text *text,
	size_t unit)
{
	uint32_t code;

	/* Decodes the unit's character. */
	code = 0;
	(void)ja_utf8_decode(text->bytes + text->offsets[unit], text->offsets[unit + 1U] - text->offsets[unit], &code);

	/* The character. */
	return code;
}

/*
 * Tells what a character is to the lattice.
 */
static enum lattice_type
lattice_type_of(
	uint32_t code)
{
	bool is_digit;
	bool is_mark;

	/* The kana words are made of. */
	if (code >= LATTICE_KANA_FIRST && code <= LATTICE_KANA_LAST)
		return LATTICE_KANA;
	if (code == LATTICE_LONG_MARK)
		return LATTICE_KANA;

	/* The digits, narrow and full width. */
	is_digit = ja_lattice_is_digit(code);
	if (is_digit)
		return LATTICE_DIGITS;

	/* The marks that end a sentence. */
	is_mark = ja_lattice_is_mark(code);
	if (is_mark)
		return LATTICE_MARK;

	/* Any other character. */
	return LATTICE_OTHER;
}

/*
 * Gives the highest cost among the common nouns of a table: what a word the
 * user chose and the table does not have costs.
 */
static uint32_t
lattice_noun_cost(
	const struct ja_model *model)
{
	uint32_t count;
	uint32_t lexeme;
	uint32_t word_class;
	uint32_t cost;
	uint32_t highest;

	/* Looks at every word of the table. */
	highest = 0;
	count = ja_model_lexeme_count(model);
	for (lexeme = 0; lexeme < count; lexeme++) {
		word_class = ja_model_lexeme_class(model, lexeme);
		if (word_class != JA_MODEL_CLASS_NOUN)
			continue;

		cost = ja_model_lexeme_cost(model, lexeme);
		if (cost > highest)
			highest = cost;
	}

	/* 0 when the table has no common noun. */
	return highest;
}

/*
 * Makes the tokens of a piece of the composition that has no marks: one for
 * each kana, and one for each run of digits and each run of other characters.
 * A run longer than a clause can be is cut before the character that would
 * take it past that.
 */
static void
lattice_tokens(
	struct ja_lattice *lattice,
	size_t start,
	size_t end)
{
	size_t unit;
	size_t count;
	size_t first;
	size_t bytes;
	uint32_t code;
	enum lattice_type type;
	enum lattice_type next_type;

	/* Takes the units one token at a time. */
	count = 0;
	unit = start;
	while (unit < end) {
		code = lattice_unit_code(lattice->text, unit);
		type = lattice_type_of(code);
		lattice->token_unit[count] = (uint16_t)unit;
		lattice->token_type[count] = (uint8_t)type;
		lattice->token_code[count] = code;
		first = lattice->text->offsets[unit];
		unit++;

		/* Digits and other characters go on while the kind is the same and the run fits a clause. */
		while (type != LATTICE_KANA && unit < end) {
			code = lattice_unit_code(lattice->text, unit);
			next_type = lattice_type_of(code);
			if (next_type != type)
				break;
			bytes = lattice->text->offsets[unit + 1U] - first;
			if (bytes > LATTICE_CLAUSE_BYTES)
				break;
			unit++;
		}

		count++;
	}

	/* The end of the last token. */
	lattice->token_unit[count] = (uint16_t)end;
	lattice->token_count = count;
}

/*
 * Finds the words kept at every position of the piece, after the word left.
 */
static void
lattice_forward(
	struct ja_lattice *lattice,
	const struct ja_left *left)
{
	size_t position;
	size_t count;

	/* Empties the positions and the words waiting for them. */
	count = lattice->token_count;
	memset(lattice->entry_count, 0, sizeof(lattice->entry_count));
	memset(lattice->kind_present, 0, sizeof(lattice->kind_present));
	memset(lattice->second_count, 0, sizeof(lattice->second_count));
	lattice->word_count = 0;

	/* The piece starts from the word before it. */
	lattice_root(lattice, left);

	/* Each position, once all the words ending there are known, gives the words that start there. */
	for (position = 0; position < count; position++) {
		if (position > 0U)
			lattice_settle(lattice, position);

		if (lattice->entry_count[position] != 0U)
			lattice_words(lattice, position);
	}

	/* The words that end with the piece. */
	lattice_settle(lattice, count);
}

/*
 * Puts the word before the piece at position 0.
 */
static void
lattice_root(
	struct ja_lattice *lattice,
	const struct ja_left *left)
{
	struct lattice_entry *root;
	const char *surface;
	uint32_t lexeme;
	uint32_t word_class;

	/* The start of a sentence is word 0, with nothing before it. */
	lexeme = 0;
	surface = "^";
	lattice->before = 0;
	if (left != NULL && left->surface != NULL) {
		lexeme = left->lexeme;
		surface = left->surface;
		lattice->before = left->before;
	}

	/* The root is the only word at position 0 and has no word before it. */
	root = &lattice->entries[0];
	memset(root, 0, sizeof(*root));
	word_class = ja_model_lexeme_class(lattice->model, lexeme);
	root->lexeme = lexeme;
	root->word_class = (uint16_t)word_class;
	root->surface = surface;
	root->surface_length = (uint16_t)strlen(surface);
	root->form = JA_MODEL_TEXT;
	root->back = LATTICE_NONE;
	lattice->entry_count[0] = 1;

	/* The row of costs after it, for the word before it. */
	lattice->across_row[0] = ja_model_across_key(lattice->model, lattice->before, lexeme);
}

/*
 * Gathers every word starting at a position and puts each after its cheapest
 * word before.
 *
 * The words of the table and the unknown words cover kana only; the user's
 * choices may cover any characters, but no part of a run of digits or of other
 * characters.
 */
static void
lattice_words(
	struct ja_lattice *lattice,
	size_t position)
{
	size_t end;
	size_t units;
	size_t group;
	uint32_t node;
	bool kana_run;
	bool alive;

	/* Walks the trie one kana at a time while the units are kana. */
	node = 0;
	alive = true;
	kana_run = false;
	if (lattice->token_type[position] == LATTICE_KANA)
		kana_run = true;

	/* Takes each end the words from here can reach, the shortest first. */
	for (end = position + 1U; end <= lattice->token_count; end++) {
		/* A word longer than a choice or a word of the table is only the one token. */
		units = lattice_units(lattice, position, end);
		if (end > position + 1U && units > LATTICE_WORD_UNITS_MAX)
			break;

		if (lattice->token_type[end - 1U] != LATTICE_KANA)
			kana_run = false;

		/* Past the kana and without choices, no word is longer. */
		if (end > position + 1U && !kana_run && lattice->chosen == NULL)
			break;

		/* Makes room for every word one reading can give. */
		if (lattice->word_count > LATTICE_BATCH - LATTICE_GROUP_MAX)
			lattice_join(lattice, position);

		group = lattice->word_count;
		if (kana_run) {
			if (alive)
				alive = ja_model_step(lattice->model, &node, lattice->token_code[end - 1U]);
			if (alive)
				lattice_table_words(lattice, position, end, node);
			if (end - position <= LATTICE_UNKNOWN_KANA_MAX)
				lattice_unknown_word(lattice, position, end);
		} else if (end == position + 1U) {
			/* A run of digits or other characters is one word of its own. */
			lattice_literal_word(lattice, position);
		}

		if (lattice->chosen != NULL && units <= LATTICE_WORD_UNITS_MAX)
			lattice_user_words(lattice, position, end, group);
	}

	/* The rest of the words of this position. */
	lattice_join(lattice, position);
}

/*
 * Adds the word of a run of digits (a number) or of other characters (a
 * symbol).
 */
static void
lattice_literal_word(
	struct ja_lattice *lattice,
	size_t position)
{
	struct lattice_word *word;
	uint32_t lexeme;
	uint32_t word_class;
	uint32_t kind;

	/* The table's numbers for a number and a symbol are fixed. */
	lexeme = JA_MODEL_WORD_SYMBOL;
	if (lattice->token_type[position] == LATTICE_DIGITS)
		lexeme = JA_MODEL_WORD_NUMBER;

	word = lattice_new_word(lattice, position, position + 1U);
	word_class = ja_model_lexeme_class(lattice->model, lexeme);
	kind = ja_model_class_kind(lattice->model, word_class);
	word->word_cost = ja_model_lexeme_cost(lattice->model, lexeme);
	word->entry.lexeme = lexeme;
	word->entry.word_class = (uint16_t)word_class;
	word->entry.kind = (uint8_t)kind;
	word->entry.form = JA_MODEL_READING;
}

/*
 * Adds the words of the table that have the reading from a position to an
 * end, whose trie node is node, leaving out writings that cannot be shown.
 */
static void
lattice_table_words(
	struct ja_lattice *lattice,
	size_t position,
	size_t end,
	uint32_t node)
{
	struct ja_model_word found;
	struct lattice_word *word;
	uint32_t first;
	uint32_t last;
	uint32_t pair;
	uint32_t kind;
	bool good;
	bool usable;

	/* The node's words, the cheapest first, at most the limit. */
	ja_model_pairs(lattice->model, node, &first, &last);
	if (last - first > LATTICE_NODE_PAIRS_MAX)
		last = first + LATTICE_NODE_PAIRS_MAX;

	/* Adds each pair that gives a word which can be written. */
	for (pair = first; pair < last; pair++) {
		good = ja_model_word(lattice->model, pair, &found);
		if (!good)
			continue;

		/* A writing too long for a candidate, or not text, is no word here. */
		if (found.form == JA_MODEL_TEXT) {
			usable = lattice_usable(found.surface, found.surface_length);
			if (!usable)
				continue;
		}

		word = lattice_new_word(lattice, position, end);
		word->word_cost = ja_model_lexeme_cost(lattice->model, found.lexeme);
		word->entry.lexeme = found.lexeme;
		word->entry.word_class = (uint16_t)found.word_class;
		word->entry.reading_cost = (uint16_t)found.reading_cost;
		word->entry.form = (uint8_t)found.form;
		word->entry.surface = found.surface;
		word->entry.surface_length = (uint16_t)found.surface_length;
		kind = ja_model_class_kind(lattice->model, found.word_class);
		if (found.lexeme == JA_MODEL_WORD_UNKNOWN)
			kind = LATTICE_KIND_UNKNOWN;
		word->entry.kind = (uint8_t)kind;
	}
}

/*
 * Adds the word the table does not know for the reading from a position to an
 * end: in katakana when the reading looks katakana (ー, ゔ or a small
 * vowel), at half the cost for each kana, else as read.
 */
static void
lattice_unknown_word(
	struct ja_lattice *lattice,
	size_t position,
	size_t end)
{
	struct lattice_word *word;
	size_t at;
	uint32_t code;
	uint32_t word_class;
	int32_t each;
	bool katakana;
	bool mark;

	/* Looks for a kana that marks a word taken from another language. */
	katakana = false;
	for (at = position; at < end; at++) {
		code = lattice->token_code[at];
		if (code == LATTICE_KANA_VU)
			katakana = true;

		mark = ja_is_loanword_mark(code);
		if (mark)
			katakana = true;
	}

	/* A katakana word costs half as much for each kana. */
	each = LATTICE_UNKNOWN_EACH;
	if (katakana)
		each = LATTICE_UNKNOWN_EACH / 2;

	word = lattice_new_word(lattice, position, end);
	word_class = ja_model_lexeme_class(lattice->model, JA_MODEL_WORD_UNKNOWN);
	word->word_cost = ja_model_lexeme_cost(lattice->model, JA_MODEL_WORD_UNKNOWN);
	word->entry.lexeme = JA_MODEL_WORD_UNKNOWN;
	word->entry.word_class = (uint16_t)word_class;
	word->entry.kind = LATTICE_KIND_UNKNOWN;
	word->entry.reading_cost = (uint16_t)(LATTICE_UNKNOWN_BASE + each * (int32_t)(end - position));
	word->entry.form = JA_MODEL_READING;
	if (katakana)
		word->entry.form = JA_MODEL_KATAKANA;
}

/*
 * Applies the user's reading-only choices to the words of one reading, which
 * are the words of the batch from group: adds the chosen writings the words
 * do not have, and records each word's reading discount.
 */
static void
lattice_user_words(
	struct ja_lattice *lattice,
	size_t position,
	size_t end,
	size_t group)
{
	const struct ja_user_entry *reading_choices;
	const char *reading;
	size_t length;

	/* The choices keyed with the reading alone; cached for candidate search and user_choice checks. */
	reading = lattice_reading(lattice, position, end, &length);
	reading_choices = ja_user_find(lattice->chosen, reading, length);
	if (position < JA_UNITS_MAX && end > position && end - position <= LATTICE_WORD_UNITS_MAX)
		lattice->reading_cache[position][end - position - 1U] = reading_choices;
	if (reading_choices == NULL)
		return;

	/* The chosen writings no word has join the words, and matching words get their discount. */
	lattice_user_extra(lattice, position, end, group, reading_choices);
	lattice_user_discount(lattice, group, reading_choices);
}

/*
 * Adds the writings of one key's choices that no word of the reading has.
 */
static void
lattice_user_extra(
	struct ja_lattice *lattice,
	size_t position,
	size_t end,
	size_t group,
	const struct ja_user_entry *choices)
{
	const struct lattice_entry *entry;
	const char *surface;
	const char *reading;
	const char *written;
	char kata[IME_CANDIDATE_MAX];
	size_t surface_length;
	size_t reading_length;
	size_t kata_length;
	size_t written_length;
	size_t i;
	size_t at;
	bool usable;
	bool kata_ready;
	bool kata_fits;
	bool same;
	bool present;

	/* A key without choices adds nothing. */
	if (choices == NULL)
		return;

	/* Precomputes the span's reading once; katakana is rendered lazily if needed. */
	reading = lattice_reading(lattice, position, end, &reading_length);
	kata_ready = false;
	kata_fits = false;
	kata_length = 0;

	/* Takes each chosen writing of the key. */
	for (i = 0; i < choices->candidate_count; i++) {
		surface = choices->candidates[i];
		surface_length = strlen(surface);
		if (surface_length == 0U || surface_length >= IME_CANDIDATE_MAX)
			continue;

		/* Looks for a word of the table, or one already added, written so. */
		present = false;
		for (at = group; at < lattice->word_count && !present; at++) {
			entry = &lattice->words[at].entry;
			if (entry->kind == LATTICE_KIND_UNKNOWN)
				continue;

			/* Compares without copying for stored text and reading-form words. */
			if (entry->form == JA_MODEL_TEXT) {
				written = entry->surface;
				written_length = entry->surface_length;
			} else if (entry->form == JA_MODEL_READING) {
				written = reading;
				written_length = reading_length;
			} else {
				if (!kata_ready) {
					kata_ready = true;
					kata_length = 0;
					kata_fits = lattice_katakana(reading, reading_length, kata, sizeof(kata), &kata_length);
				}
				if (!kata_fits)
					continue;
				written = kata;
				written_length = kata_length;
			}

			if (written_length >= IME_CANDIDATE_MAX || written_length != surface_length)
				continue;

			same = ja_bytes_equal(written, written_length, surface, surface_length);
			if (same)
				present = true;
		}

		if (!present) {
			usable = lattice_usable(surface, surface_length);
			if (usable)
				lattice_extra_word(lattice, position, end, surface, surface_length);
		}
	}
}

/*
 * Adds a writing the user chose as a word: a number for a run of digits, a
 * symbol for a run of other characters, else a common noun as costly as the
 * rarest one, which has no number of its own.
 */
static void
lattice_extra_word(
	struct ja_lattice *lattice,
	size_t position,
	size_t end,
	const char *surface,
	size_t length)
{
	struct lattice_word *word;
	uint32_t lexeme;
	uint32_t word_class;
	uint32_t kind;
	enum lattice_type type;

	word = lattice_new_word(lattice, position, end);
	word->entry.surface = surface;
	word->entry.surface_length = (uint16_t)length;
	word->entry.form = JA_MODEL_TEXT;
	word->entry.user_word = 1;

	/* Only a single token of digits or of other characters is a number or a symbol. */
	type = (enum lattice_type)lattice->token_type[position];
	if (end == position + 1U && type != LATTICE_KANA) {
		lexeme = JA_MODEL_WORD_SYMBOL;
		if (type == LATTICE_DIGITS)
			lexeme = JA_MODEL_WORD_NUMBER;

		word_class = ja_model_lexeme_class(lattice->model, lexeme);
		word->word_cost = ja_model_lexeme_cost(lattice->model, lexeme);
		word->entry.lexeme = lexeme;
	} else {
		/* The table is only read for the cost when a word of the user's own is first added. */
		if (!lattice->noun_cost_found) {
			lattice->noun_cost = lattice_noun_cost(lattice->model);
			lattice->noun_cost_found = true;
		}

		word_class = JA_MODEL_CLASS_NOUN;
		word->word_cost = lattice->noun_cost;
		word->entry.lexeme = JA_MODEL_WORD_UNKNOWN;
		word->entry.extra = 1;
	}

	kind = ja_model_class_kind(lattice->model, word_class);
	word->entry.word_class = (uint16_t)word_class;
	word->entry.kind = (uint8_t)kind;
}

/*
 * Records each word's discount from the reading-only choices for one reading.
 */
static void
lattice_user_discount(
	struct ja_lattice *lattice,
	size_t group,
	const struct ja_user_entry *reading_choices)
{
	struct lattice_word *word;
	const char *surface;
	char buffer[IME_CANDIDATE_MAX];
	size_t surface_length;
	size_t at;
	bool fits;

	/* Looks at each word of this reading. */
	for (at = group; at < lattice->word_count; at++) {
		word = &lattice->words[at];

		/* A word the table does not know is not one of the user's. */
		if (word->entry.kind == LATTICE_KIND_UNKNOWN)
			continue;

		/* Resolves the word's surface and stores its reading-only discount. */
		fits = lattice_entry_surface(lattice, &word->entry, buffer, sizeof(buffer), &surface, &surface_length);
		if (!fits)
			continue;

		word->discount = lattice_rank(reading_choices, surface, surface_length, LATTICE_USER_READING);
	}
}

/*
 * Exposes a kept word's writing without copying when stored as text or as
 * its reading, falling back to buffer (size bytes) for katakana forms.
 */
static bool
lattice_entry_surface(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry,
	char *buffer,
	size_t size,
	const char **surface,
	size_t *length)
{
	const char *reading;
	size_t reading_length;
	size_t written_length;
	bool fits;

	/* Stored text needs no copy. */
	if (entry->form == JA_MODEL_TEXT) {
		if ((size_t)entry->surface_length >= size)
			return false;
		*surface = entry->surface;
		*length = (size_t)entry->surface_length;
		return true;
	}

	/* Reading-form words point directly into the composition bytes. */
	reading = lattice_reading(lattice, entry->start, entry->end, &reading_length);
	if (entry->form == JA_MODEL_READING) {
		if (reading_length >= size)
			return false;
		*surface = reading;
		*length = reading_length;
		return true;
	}

	/* Katakana forms are rendered into the caller's buffer. */
	written_length = 0;
	fits = lattice_katakana(reading, reading_length, buffer, size, &written_length);
	if (!fits)
		return false;

	*surface = buffer;
	*length = written_length;
	return true;
}

/*
 * Gives an empty word of the batch, for a word from a position to an end.
 */
static struct lattice_word *
lattice_new_word(
	struct ja_lattice *lattice,
	size_t position,
	size_t end)
{
	struct lattice_word *word;

	/* The batch has room for the words of a reading (made sure by the caller). */
	word = &lattice->words[lattice->word_count];
	lattice->word_count++;

	memset(word, 0, sizeof(*word));
	word->entry.start = (uint8_t)position;
	word->entry.end = (uint8_t)end;
	word->entry.cost = INT32_MAX;
	word->entry.back = LATTICE_NONE;

	/* The new word. */
	return word;
}

/*
 * Puts each word of the batch after its cheapest word kept at its start, and
 * keeps the word at its end.  Empties the batch.
 */
static void
lattice_join(
	struct ja_lattice *lattice,
	size_t position)
{
	struct lattice_word *word;
	size_t at;

	/* Nothing gathered. */
	if (lattice->word_count == 0U)
		return;

	/* Looks at the classes of the words before, then at the pairs the table keeps. */
	lattice_join_classes(lattice, position);
	lattice_sort_words(lattice);
	lattice_join_pairs(lattice, position);

	/* Each word now has its cost up to itself; a particle may keep a second way to it. */
	for (at = 0; at < lattice->word_count; at++) {
		word = &lattice->words[at];
		lattice_second(lattice, position, word);
		word->entry.cost += (int32_t)word->entry.reading_cost;
		lattice_keep(lattice, &word->entry);
	}

	lattice->word_count = 0;
}

/*
 * Offers each word of the batch the cheapest word before of each class, by
 * the costs of the classes.
 */
static void
lattice_join_classes(
	struct ja_lattice *lattice,
	size_t position)
{
	const struct lattice_entry *left;
	struct lattice_word *word;
	uint16_t firsts[LATTICE_KEPT];
	size_t class_count;
	size_t i;
	size_t j;
	size_t at;
	uint32_t connect;
	int32_t cost;
	bool seen;

	/* The cheapest of each class, the first of them when costs are equal: the words added after the cheapest may be cheaper. */
	class_count = 0;
	for (i = 0; i < lattice->entry_count[position]; i++) {
		left = &lattice->entries[position * LATTICE_KEPT + i];
		seen = false;

		/* Looks for the class among those already taken. */
		for (j = 0; j < class_count && !seen; j++) {
			if (lattice->entries[firsts[j]].word_class == left->word_class) {
				seen = true;
				if (left->cost < lattice->entries[firsts[j]].cost)
					firsts[j] = (uint16_t)(position * LATTICE_KEPT + i);
			}
		}

		if (!seen) {
			firsts[class_count] = (uint16_t)(position * LATTICE_KEPT + i);
			class_count++;
		}
	}

	/* Each word takes the cheapest of those. */
	for (at = 0; at < lattice->word_count; at++) {
		word = &lattice->words[at];

		/* Offers the word the cheapest word before of each class. */
		for (j = 0; j < class_count; j++) {
			left = &lattice->entries[firsts[j]];
			connect = ja_model_connect_class(lattice->model, left->word_class, word->entry.word_class);
			cost = left->cost + (int32_t)connect + (int32_t)word->word_cost - word->discount;
			lattice_offer(word, cost, firsts[j]);
		}
	}
}

/*
 * Offers each word of the batch the pairs the table keeps with the words
 * before, and the costs it keeps across a particle before.
 */
static void
lattice_join_pairs(
	struct ja_lattice *lattice,
	size_t position)
{
	const struct lattice_entry *left;
	uint16_t index;
	uint32_t first;
	uint32_t end;
	size_t i;

	/* Offers the followers of each word kept before. */
	for (i = 0; i < lattice->entry_count[position]; i++) {
		index = (uint16_t)(position * LATTICE_KEPT + i);
		left = &lattice->entries[index];

		/* A common noun of the user's own has no pairs in the table. */
		if (left->extra)
			continue;

		ja_model_row(lattice->model, left->lexeme, &first, &end);
		lattice_join_row(lattice, index, first, end, false);

		/* The followers of the word before it and this particle. */
		ja_model_across_row(lattice->model, lattice->across_row[index], &first, &end);
		lattice_join_row(lattice, index, first, end, true);
	}
}

/*
 * Offers each word of the batch one row of followers of a word before, either
 * of its pairs or across the particle it is.
 */
static void
lattice_join_row(
	struct ja_lattice *lattice,
	uint16_t left,
	uint32_t first,
	uint32_t end,
	bool across)
{
	/* An empty row offers nothing. */
	if (first == end)
		return;

	/* A short row is read along with the words; a long one is searched for each word. */
	if (end - first <= 4U * lattice->word_count) {
		lattice_merge_row(lattice, left, first, end, across);
	} else {
		lattice_search_row(lattice, left, first, end, across);
	}
}

/*
 * Matches a row of followers, in the order of their numbers, against the
 * words in the order of theirs.
 */
static void
lattice_merge_row(
	struct ja_lattice *lattice,
	uint16_t left,
	uint32_t first,
	uint32_t end,
	bool across)
{
	struct lattice_word *word;
	uint32_t at;
	uint32_t right;
	uint32_t pair_cost;
	size_t next;
	size_t same;
	int32_t cost;
	bool good;

	/* Walks the followers and the words together. */
	next = 0;
	for (at = first; at < end; at++) {
		good = lattice_follower(lattice, across, at, &right, &pair_cost);
		if (!good)
			continue;

		/* Skips the words numbered below the follower. */
		while (next < lattice->word_count && lattice->words[lattice->word_order[next]].entry.lexeme < right)
			next++;

		/* Every word with the follower's number can follow at the pair's cost. */
		cost = lattice->entries[left].cost + (int32_t)pair_cost;
		for (same = next; same < lattice->word_count; same++) {
			word = &lattice->words[lattice->word_order[same]];
			if (word->entry.lexeme != right)
				break;

			if (!word->entry.extra)
				lattice_offer(word, cost - word->discount, left);
		}
	}
}

/*
 * Searches a row of followers for each word of the batch.
 */
static void
lattice_search_row(
	struct ja_lattice *lattice,
	uint16_t left,
	uint32_t first,
	uint32_t end,
	bool across)
{
	struct lattice_word *word;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t right;
	uint32_t pair_cost;
	size_t at;
	int32_t cost;
	bool good;

	/* Looks for each word among the followers. */
	for (at = 0; at < lattice->word_count; at++) {
		word = &lattice->words[at];
		if (word->entry.extra)
			continue;

		/* Finds the first follower not numbered below the word. */
		low = first;
		high = end;
		while (low < high) {
			middle = low + (high - low) / 2U;
			good = lattice_follower(lattice, across, middle, &right, &pair_cost);
			if (!good)
				break;

			if (right < word->entry.lexeme) {
				low = middle + 1U;
			} else {
				high = middle;
			}
		}

		if (low >= end)
			continue;

		good = lattice_follower(lattice, across, low, &right, &pair_cost);
		if (!good || right != word->entry.lexeme)
			continue;

		cost = lattice->entries[left].cost + (int32_t)pair_cost - word->discount;
		lattice_offer(word, cost, left);
	}
}

/* Reads one follower of a row, either of pairs or across a particle. */
static bool
lattice_follower(
	const struct ja_lattice *lattice,
	bool across,
	uint32_t index,
	uint32_t *right,
	uint32_t *cost)
{
	bool good;

	/* The two kinds of rows are read the same way from their own tables. */
	if (across) {
		good = ja_model_across_follower(lattice->model, index, right, cost);
	} else {
		good = ja_model_follower(lattice->model, index, right, cost);
	}

	/* Reports whether the follower was read. */
	return good;
}

/* The number of the word before a kept word; 0 when it is one of the user's own. */
static uint32_t
lattice_before_lexeme(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	const struct lattice_entry *previous;

	/* The word the piece starts from has the one before the range. */
	if (entry->back == LATTICE_NONE)
		return lattice->before;

	previous = &lattice->entries[entry->back];
	if (previous->extra)
		return 0;

	/* Succeeded: the number of the word before. */
	return previous->lexeme;
}

/* Looks a word's number up in a row of costs across a particle. */
static bool
lattice_across(
	const struct ja_lattice *lattice,
	uint32_t row,
	uint32_t right,
	uint32_t *cost)
{
	uint32_t first;
	uint32_t end;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t found;
	bool good;

	/* The followers of a row are in the order of their numbers. */
	ja_model_across_row(lattice->model, row, &first, &end);
	low = first;
	high = end;
	while (low < high) {
		middle = low + (high - low) / 2U;
		good = ja_model_across_follower(lattice->model, middle, &found, cost);
		if (!good)
			return false;

		if (found < right) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	if (low >= end)
		return false;

	good = ja_model_across_follower(lattice->model, low, &found, cost);
	if (!good || found != right)
		return false;

	/* Succeeded: the cost the table keeps across the particle. */
	return true;
}

/*
 * Gives what it costs for a word to follow a kept word: the pair's or the
 * classes' cost, or the one across the particle the kept word is when that
 * is lower.
 */
static int32_t
lattice_step(
	const struct ja_lattice *lattice,
	uint16_t left,
	const struct lattice_entry *right)
{
	uint32_t across;
	int32_t cost;
	bool found;

	cost = lattice_connect(lattice, &lattice->entries[left], right);

	/* A common noun of the user's own has no costs across. */
	if (right->extra)
		return cost;

	found = lattice_across(lattice, lattice->across_row[left], right->lexeme, &across);
	if (found && (int32_t)across < cost)
		cost = (int32_t)across;

	/* The lower of the two. */
	return cost;
}

/*
 * Gives what it costs from a word to the one next to it on the right: the
 * word the link starts with, or with no link the word after the range (none
 * when it is not decided).  across takes the lower cost across the particle
 * the word is, when the table keeps one.
 */
static int32_t
lattice_step_right(
	const struct ja_lattice *lattice,
	uint16_t index,
	uint16_t link,
	uint32_t right,
	bool across)
{
	const struct lattice_entry *next;
	uint32_t own;
	int32_t cost;
	bool found;

	/* A word of the way to the right. */
	if (link != LATTICE_NONE) {
		next = &lattice->entries[lattice->links[link].entry];
		if (across)
			return lattice_step(lattice, index, next);

		return lattice_connect(lattice, &lattice->entries[index], next);
	}

	/* The word after the range, when it is decided. */
	if (right == UINT32_MAX)
		return 0;

	cost = lattice_connect_word(lattice, &lattice->entries[index], right);
	if (across) {
		found = lattice_across(lattice, lattice->across_row[index], right, &own);
		if (found && (int32_t)own < cost)
			cost = (int32_t)own;
	}

	/* The step to the word after the range. */
	return cost;
}

/*
 * Tells the word before a particle by the word after the range: when the
 * range is one word and a listed particle, and the costs across the particle
 * make that word cheaper, the candidate is decided up to the particle (箸を
 * before 持つ).
 */
static void
lattice_mark_right(
	const struct ja_lattice *lattice,
	uint16_t link,
	uint32_t right,
	struct ja_candidate_words *words)
{
	uint16_t last;
	int32_t plain;
	int32_t own;

	/* The word after the range must be known. */
	if (right == 0U || right == UINT32_MAX)
		return;

	/* The range is two words. */
	last = lattice->links[link].next;
	if (last == LATTICE_NONE || lattice->links[last].next != LATTICE_NONE)
		return;

	/* The first word is not attached, and the second one comes after it. */
	if (words->content_bytes != words->last_start)
		return;

	/* The step to the word after the range, as it is and across the particle. */
	plain = lattice_step_right(lattice, lattice->links[last].entry, LATTICE_NONE, right, false);
	own = lattice_step_right(lattice, lattice->links[last].entry, LATTICE_NONE, right, true);
	if (own < plain)
		words->across_bytes = words->content_bytes;
}

/*
 * Keeps other ways to a listed particle whose words before differ from the
 * one on the way it took: the cheapest of them, and each other one the table
 * has costs across the particle for, up to LATTICE_SECONDS.  The word still
 * has its cost without its reading.
 */
static void
lattice_second(
	struct ja_lattice *lattice,
	size_t position,
	const struct lattice_word *word)
{
	const struct lattice_entry *left;
	struct lattice_entry second;
	uint32_t used[LATTICE_SECONDS + 1U];
	uint32_t key;
	size_t used_count;
	uint16_t index;
	uint16_t best;
	int32_t cheapest;
	int32_t cost;
	size_t i;
	size_t j;
	bool particle;

	/* Only a particle whose costs across the table lists. */
	if (word->entry.extra)
		return;

	particle = ja_model_particle(lattice->model, word->entry.lexeme, NULL);
	if (!particle)
		return;

	/* The word before on the way the particle took is not kept again. */
	used[0] = lattice->entries[word->entry.back].lexeme;
	used_count = 1;

	/* Every other word before, the cheapest first. */
	while (used_count <= LATTICE_SECONDS) {
		best = LATTICE_NONE;
		cheapest = 0;
		for (i = 0; i < lattice->entry_count[position]; i++) {
			index = (uint16_t)(position * LATTICE_KEPT + i);
			left = &lattice->entries[index];

			/* A word before is kept once. */
			for (j = 0; j < used_count; j++) {
				if (used[j] == left->lexeme)
					break;
			}
			if (j < used_count)
				continue;

			/* After the first other word, only one that the costs across tell apart. */
			if (used_count > 1U) {
				/* A zero key means the table has no costs across the particle for the word. */
				key = ja_model_across_key(lattice->model, left->lexeme, word->entry.lexeme);
				if (key == 0U)
					continue;
			}

			/* Keeps the cheapest of the words left. */
			cost = left->cost + lattice_step(lattice, index, &word->entry);
			if (best == LATTICE_NONE || cost < cheapest) {
				best = index;
				cheapest = cost;
			}
		}

		/* Stops when no other word before is left. */
		if (best == LATTICE_NONE)
			break;

		/* Keeps the way through this word, and does not take the word again. */
		used[used_count] = lattice->entries[best].lexeme;
		used_count++;
		second = word->entry;
		second.back = best;
		second.cost = cheapest + (int32_t)second.reading_cost - word->discount;
		lattice_keep_second(lattice, &second);
	}
}

/*
 * Keeps a second way at its end position, among the cheapest LATTICE_SECONDS
 * of them.
 */
static void
lattice_keep_second(
	struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	struct lattice_entry *kept;
	size_t slot;
	size_t count;
	size_t at;
	bool before;

	slot = entry->end % LATTICE_RING;
	kept = lattice->seconds[slot];
	count = lattice->second_count[slot];
	at = count;
	while (at > 0U) {
		before = lattice_before(entry, &kept[at - 1U]);
		if (!before)
			break;
		at--;
	}

	/* Too costly for a full set. */
	if (at >= LATTICE_SECONDS)
		return;

	/* The last one falls off a full set. */
	if (count == LATTICE_SECONDS)
		count--;

	memmove(&kept[at + 1U], &kept[at], (count - at) * sizeof(kept[0]));
	kept[at] = *entry;
	lattice->second_count[slot] = (uint8_t)(count + 1U);
}

/*
 * Takes a word before for a word when it is cheaper than the one it has, or
 * as cheap and earlier in the kept order.
 */
static void
lattice_offer(
	struct lattice_word *word,
	int32_t cost,
	uint16_t left)
{
	/* A later word of the same cost does not replace an earlier one. */
	if (cost > word->entry.cost)
		return;
	if (cost == word->entry.cost && left >= word->entry.back)
		return;

	word->entry.cost = cost;
	word->entry.back = left;
}

/*
 * Orders the batch's words by their numbers (Shell sort: no memory is taken
 * during a conversion).
 */
static void
lattice_sort_words(
	struct ja_lattice *lattice)
{
	size_t count;
	size_t gap;
	size_t at;
	size_t back;
	uint16_t moving;
	uint32_t number;

	/* Starts from the order the words were found in. */
	count = lattice->word_count;
	for (at = 0; at < count; at++)
		lattice->word_order[at] = (uint16_t)at;

	/* Sorts by the word numbers in narrowing steps. */
	for (gap = count / 2U; gap > 0U; gap /= 2U) {
		for (at = gap; at < count; at++) {
			moving = lattice->word_order[at];
			number = lattice->words[moving].entry.lexeme;
			back = at;

			/* Moves the words with higher numbers one step up. */
			while (back >= gap && lattice->words[lattice->word_order[back - gap]].entry.lexeme > number) {
				lattice->word_order[back] = lattice->word_order[back - gap];
				back -= gap;
			}

			lattice->word_order[back] = moving;
		}
	}
}

/*
 * Keeps a word at its end position when it is among the cheapest, and as the
 * cheapest of its kind.
 */
static void
lattice_keep(
	struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	struct lattice_entry *kept;
	size_t position;
	size_t slot;
	size_t count;
	size_t at;
	unsigned int bit;
	bool before;

	/* The cheapest of each kind, so that it can be added later. */
	position = entry->end;
	slot = position % LATTICE_RING;
	bit = 1U << entry->kind;
	before = true;
	if ((lattice->kind_present[slot] & bit) != 0U)
		before = lattice_before(entry, &lattice->kind_best[slot][entry->kind]);

	if (before) {
		lattice->kind_best[slot][entry->kind] = *entry;
		lattice->kind_present[slot] = (uint16_t)(lattice->kind_present[slot] | bit);
	}

	/* The cheapest words, in order. */
	kept = &lattice->entries[position * LATTICE_KEPT];
	count = lattice->entry_count[position];
	at = count;
	while (at > 0U) {
		before = lattice_before(entry, &kept[at - 1U]);
		if (!before)
			break;
		at--;
	}

	/* Too costly for a full position. */
	if (at >= LATTICE_LEFT)
		return;

	/* The last one falls off a full position. */
	if (count == LATTICE_LEFT)
		count--;

	memmove(&kept[at + 1U], &kept[at], (count - at) * sizeof(kept[0]));
	kept[at] = *entry;
	lattice->entry_count[position] = (uint8_t)(count + 1U);
}

/*
 * Adds to a position that has its cheapest words the cheapest word of each
 * kind not among them, at most LATTICE_KINDS, in cost order.
 */
static void
lattice_settle(
	struct ja_lattice *lattice,
	size_t position)
{
	struct lattice_entry *kept;
	const struct lattice_entry *best;
	const struct lattice_entry *candidate;
	size_t slot;
	size_t count;
	size_t added;
	size_t kind;
	size_t i;
	uint32_t before_lexeme;
	unsigned int present;
	bool before;

	slot = position % LATTICE_RING;
	kept = &lattice->entries[position * LATTICE_KEPT];
	count = lattice->entry_count[position];

	/* The kinds already among the cheapest. */
	present = 0;
	for (i = 0; i < count; i++)
		present |= 1U << kept[i].kind;

	/* Takes the cheapest of the other kinds, one at a time. */
	for (added = 0; added < LATTICE_KINDS; added++) {
		best = NULL;

		/* Looks at the cheapest word of each kind that is still missing. */
		for (kind = 0; kind < LATTICE_KIND_COUNT; kind++) {
			if ((lattice->kind_present[slot] & (1U << kind)) == 0U)
				continue;
			if ((present & (1U << kind)) != 0U)
				continue;

			candidate = &lattice->kind_best[slot][kind];
			if (best == NULL) {
				best = candidate;
				continue;
			}

			before = lattice_before(candidate, best);
			if (before)
				best = candidate;
		}

		if (best == NULL)
			break;

		kept[count] = *best;
		present |= 1U << best->kind;
		count++;
	}

	/* The second ways to particles come after them, in their order. */
	for (i = 0; i < lattice->second_count[slot]; i++) {
		kept[count] = lattice->seconds[slot][i];
		count++;
	}

	/* The row of costs after each word, which only an attached word can have. */
	for (i = 0; i < count; i++) {
		lattice->across_row[position * LATTICE_KEPT + i] = 0;
		if (kept[i].kind != LATTICE_KIND_ATTACHED)
			continue;

		before_lexeme = lattice_before_lexeme(lattice, &kept[i]);
		lattice->across_row[position * LATTICE_KEPT + i] = ja_model_across_key(lattice->model, before_lexeme, kept[i].lexeme);
	}

	/* The slot is free for a position further on. */
	lattice->entry_count[position] = (uint8_t)count;
	lattice->kind_present[slot] = 0;
	lattice->second_count[slot] = 0;
}

/*
 * Tells whether a word comes before another: cheaper, or as cheap with a
 * lower number, or both equal and starting earlier.
 */
static bool
lattice_before(
	const struct lattice_entry *left,
	const struct lattice_entry *right)
{
	/* The cost decides first. */
	if (left->cost < right->cost)
		return true;
	if (left->cost > right->cost)
		return false;

	/* Then the word's number. */
	if (left->lexeme < right->lexeme)
		return true;
	if (left->lexeme > right->lexeme)
		return false;

	/* Then where it starts. */
	if (left->start < right->start)
		return true;

	/* Not before. */
	return false;
}

/*
 * Gives what it costs for a kept word to follow another, without the right
 * word's reading.
 */
static int32_t
lattice_connect(
	const struct ja_lattice *lattice,
	const struct lattice_entry *left,
	const struct lattice_entry *right)
{
	uint32_t cost;
	uint32_t connect;
	uint32_t word_cost;

	/* Two words the table has a number for are priced by it. */
	if (!left->extra && !right->extra) {
		cost = ja_model_connect(lattice->model, left->lexeme, right->lexeme);
		return (int32_t)cost;
	}

	/* A common noun of the user's own has its class's costs only, and no pairs. */
	connect = ja_model_connect_class(lattice->model, left->word_class, right->word_class);
	if (right->extra) {
		word_cost = lattice->noun_cost;
	} else {
		word_cost = ja_model_lexeme_cost(lattice->model, right->lexeme);
	}

	/* The classes and the right word. */
	return (int32_t)(connect + word_cost);
}

/*
 * Gives what it costs for a word of the table, by its number, to follow a
 * kept word.
 */
static int32_t
lattice_connect_word(
	const struct ja_lattice *lattice,
	const struct lattice_entry *left,
	uint32_t right)
{
	uint32_t cost;
	uint32_t connect;
	uint32_t right_class;
	uint32_t word_cost;

	/* The table prices a pair of its own words. */
	if (!left->extra) {
		cost = ja_model_connect(lattice->model, left->lexeme, right);
		return (int32_t)cost;
	}

	/* After a common noun of the user's own only the classes count. */
	right_class = ja_model_lexeme_class(lattice->model, right);
	connect = ja_model_connect_class(lattice->model, left->word_class, right_class);
	word_cost = ja_model_lexeme_cost(lattice->model, right);

	/* The classes and the right word. */
	return (int32_t)(connect + word_cost);
}

/*
 * Gives the choices kept under a word's reading; NULL when there are none,
 * for a word the user cannot have chosen.
 */
static const struct ja_user_entry *
lattice_reading_choices(
	const struct ja_lattice *lattice,
	const struct lattice_entry *word)
{
	size_t units;

	/* Without choices, or for a word the table does not know, nothing. */
	if (lattice->chosen == NULL || word->kind == LATTICE_KIND_UNKNOWN)
		return NULL;

	units = lattice_units(lattice, word->start, word->end);
	if (units > LATTICE_WORD_UNITS_MAX)
		return NULL;

	/* Guards the cache indices against malformed spans. */
	if ((size_t)word->start >= JA_UNITS_MAX ||
	    word->end <= word->start ||
	    (size_t)(word->end - word->start) > LATTICE_WORD_UNITS_MAX)
		return NULL;

	/* Reuses the reading lookup recorded by lattice_forward. */
	return lattice->reading_cache[word->start][word->end - word->start - 1U];
}

/*
 * Gives what one key's choices take off for a writing: all of it for the
 * newest choice, half for the next, a quarter for the third, nothing for
 * older ones.
 */
static int32_t
lattice_rank(
	const struct ja_user_entry *choices,
	const char *surface,
	size_t length,
	int32_t full)
{
	size_t i;
	size_t candidate_length;
	bool same;

	/* A key without choices. */
	if (choices == NULL)
		return 0;

	/* Looks for the writing among the newest choices. */
	for (i = 0; i < choices->candidate_count && i < LATTICE_USER_RANKS; i++) {
		candidate_length = strlen(choices->candidates[i]);
		same = ja_bytes_equal(choices->candidates[i], candidate_length, surface, length);
		if (same)
			return full >> i;
	}

	/* The writing was not among the newest choices. */
	return 0;
}

/*
 * Tells whether a kept word matches the newest user choice for its reading
 * when it is a user-only word absent from the table.
 */
static bool
lattice_is_user_choice(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	const struct ja_user_entry *reading_choices;
	const char *written;
	char buffer[IME_CANDIDATE_MAX];
	size_t written_length;
	size_t choice_length;
	bool fits;
	bool same;

	/* Only a user-only word absent from the table carries a lattice user_choice mark. */
	if (lattice->chosen == NULL || entry->user_word == 0U || entry->kind == LATTICE_KIND_UNKNOWN)
		return false;

	/* Looks up the cached reading-only choices for this span. */
	reading_choices = lattice_reading_choices(lattice, entry);
	if (reading_choices == NULL || reading_choices->candidate_count == 0U)
		return false;

	/* Resolves the word's surface for comparison with the newest reading-only choice. */
	fits = lattice_entry_surface(lattice, entry, buffer, sizeof(buffer), &written, &written_length);
	if (!fits)
		return false;

	choice_length = strlen(reading_choices->candidates[0]);
	same = ja_bytes_equal(reading_choices->candidates[0], choice_length, written, written_length);
	if (same)
		return true;

	/* The newest reading-only choice did not match. */
	return false;
}

/*
 * Gives the reading of the tokens from start to end as the composition has
 * it.
 */
static const char *
lattice_reading(
	const struct ja_lattice *lattice,
	size_t start,
	size_t end,
	size_t *length)
{
	size_t first;
	size_t last;

	/* The tokens' units lie together in the composition's bytes. */
	first = lattice->text->offsets[lattice->token_unit[start]];
	last = lattice->text->offsets[lattice->token_unit[end]];
	*length = last - first;

	/* Where the reading begins. */
	return lattice->text->bytes + first;
}

/*
 * Gives how many characters the tokens from start to end have.
 */
static size_t
lattice_units(
	const struct ja_lattice *lattice,
	size_t start,
	size_t end)
{
	/* One unit is one character. */
	return (size_t)lattice->token_unit[end] - (size_t)lattice->token_unit[start];
}

/*
 * Appends a word's writing to a text of size bytes, *length of which are
 * used; flip gives the other of hiragana and katakana for a word the table
 * does not know.
 *
 * Returns false, leaving *length as it was, when the writing does not fit with
 * room for the end of the string.
 */
static bool
lattice_append(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry,
	bool flip,
	char *out,
	size_t size,
	size_t *length)
{
	enum ja_model_surface form;
	const char *reading;
	size_t reading_length;
	bool fits;

	/* A written word is copied as it is. */
	form = (enum ja_model_surface)entry->form;
	if (form == JA_MODEL_TEXT) {
		if (*length + entry->surface_length >= size)
			return false;

		memcpy(out + *length, entry->surface, entry->surface_length);
		*length += entry->surface_length;
		return true;
	}

	/* A word the table does not know swaps between hiragana and katakana when asked. */
	if (flip && entry->lexeme == JA_MODEL_WORD_UNKNOWN && !entry->extra) {
		if (form == JA_MODEL_READING) {
			form = JA_MODEL_KATAKANA;
		} else {
			form = JA_MODEL_READING;
		}
	}

	/* The reading as it is. */
	reading = lattice_reading(lattice, entry->start, entry->end, &reading_length);
	if (form == JA_MODEL_READING) {
		if (*length + reading_length >= size)
			return false;

		memcpy(out + *length, reading, reading_length);
		*length += reading_length;
		return true;
	}

	/* The reading in katakana. */
	fits = lattice_katakana(reading, reading_length, out, size, length);
	if (!fits)
		return false;

	/* Succeeded: the writing is appended. */
	return true;
}

/*
 * Appends a reading in katakana to a text of size bytes, *length of which are
 * used; returns false, leaving *length as it was, when it does not fit with
 * room for the end of the string.
 */
static bool
lattice_katakana(
	const char *reading,
	size_t reading_length,
	char *out,
	size_t size,
	size_t *length)
{
	size_t position;
	size_t used;
	size_t total;
	uint32_t code;
	uint32_t katakana;
	char encoded[4];

	total = *length;

	/* Writes each character of the reading in katakana. */
	position = 0;
	while (position < reading_length) {
		code = 0;
		used = ja_utf8_decode(reading + position, reading_length - position, &code);
		position += used;
		katakana = ja_to_katakana(code);
		used = ja_utf8_encode(katakana, encoded);
		if (total + used >= size)
			return false;

		memcpy(out + total, encoded, used);
		total += used;
	}

	*length = total;
	return true;
}

/*
 * Gives how many characters a word's writing has.
 */
static size_t
lattice_chars(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	size_t count;
	size_t i;

	/* A word written from its reading has one character for each of the reading's. */
	if (entry->form != JA_MODEL_TEXT) {
		count = lattice_units(lattice, entry->start, entry->end);
		return count;
	}

	/* Every byte that is not a continuation begins a character. */
	count = 0;
	for (i = 0; i < entry->surface_length; i++) {
		if (((unsigned char)entry->surface[i] & 0xc0U) != 0x80U)
			count++;
	}

	/* The characters of the writing. */
	return count;
}

/*
 * Tells whether a writing can be a candidate: not too long for one, and
 * well-formed UTF-8 with no NUL and no control character, as a candidate is
 * committed to a program that may take one as a command.
 */
static bool
lattice_usable(
	const char *surface,
	size_t length)
{
	static const uint32_t shortest[5] = { 0, 0, 0x80U, 0x800U, 0x10000U };
	size_t position;
	size_t used;
	uint32_t code;
	unsigned char lead;

	/* A candidate keeps a byte for the end of its string. */
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return false;

	position = 0;

	/* Checks each character. */
	while (position < length) {
		lead = (unsigned char)surface[position];
		if (lead == 0U)
			return false;

		/* A byte read alone that is not ASCII is a malformed one. */
		code = 0;
		used = ja_utf8_decode(surface + position, length - position, &code);
		if (used == 1U && lead >= 0x80U)
			return false;

		/* A character written longer than it needs, a surrogate or one past the end of Unicode. */
		if (used >= 2U && code < shortest[used])
			return false;
		if (code >= 0xd800U && code <= 0xdfffU)
			return false;
		if (code > 0x10ffffU)
			return false;

		/* A control character. */
		if (code < 0x20U)
			return false;
		if (code >= LATTICE_DELETE && code <= LATTICE_C1_LAST)
			return false;

		position += used;
	}

	/* Every character is good. */
	return true;
}

/*
 * Cuts the cheapest way of the piece into clauses, appending them to spans,
 * and gives the new number of spans.
 *
 * A suffix, a dependent word or a counter joins the clause before it; the
 * word after a prefix joins it; and nouns of LATTICE_NOUN_CHARS characters or
 * fewer together stay one.  A word that would take the clause's reading past
 * LATTICE_CLAUSE_BYTES starts a new clause all the same.
 */
static size_t
lattice_clauses(
	struct ja_lattice *lattice,
	struct ja_span *spans,
	size_t count)
{
	const struct lattice_entry *entry;
	const struct lattice_entry *first;
	const struct lattice_entry *last;
	size_t words;
	size_t at;
	size_t chars;
	size_t more;
	size_t length;
	uint32_t kind;
	uint32_t previous_kind;
	bool noun;
	bool all_noun;
	bool join;
	bool user_choice;
	bool word_choice;
	bool name_no;

	words = lattice_best_path(lattice);
	if (words == 0U)
		return count;

	/* The path is stored last word first. */
	first = &lattice->entries[lattice->path[words - 1U]];
	last = first;
	chars = lattice_chars(lattice, first);
	all_noun = ja_model_class_is_noun(lattice->model, first->word_class);
	previous_kind = ja_model_class_kind(lattice->model, first->word_class);
	user_choice = lattice_is_user_choice(lattice, first);
	name_no = false;

	/* Takes each further word, from the left, into the clause or a new one. */
	for (at = words - 1U; at > 0U; at--) {
		entry = &lattice->entries[lattice->path[at - 1U]];
		kind = ja_model_class_kind(lattice->model, entry->word_class);
		noun = ja_model_class_is_noun(lattice->model, entry->word_class);
		more = lattice_chars(lattice, entry);
		word_choice = lattice_is_user_choice(lattice, entry);

		join = false;
		if (kind == LATTICE_KIND_SUFFIX || kind == LATTICE_KIND_ATTACHED || kind == LATTICE_KIND_COUNTER) {
			join = true;
		} else if (previous_kind == LATTICE_KIND_PREFIX) {
			join = true;
		} else if (noun && all_noun && chars + more <= LATTICE_NOUN_CHARS) {
			join = true;
		}

		/* The clause's reading with the word must still fit a candidate written as read. */
		if (join) {
			(void)lattice_reading(lattice, first->start, entry->end, &length);
			if (length > LATTICE_CLAUSE_BYTES)
				join = false;
		}

		if (join) {
			chars += more;
			if (!noun)
				all_noun = false;
			if (word_choice)
				user_choice = true;

			/* A name begins the clause, and a word that belongs to it follows. */
			if (last == first && (kind == LATTICE_KIND_SUFFIX || kind == LATTICE_KIND_ATTACHED))
				name_no = lattice_is_name_no(lattice, last);
		} else {
			/* The clause is complete. */
			memset(&spans[count], 0, sizeof(spans[count]));
			spans[count].start = lattice->token_unit[first->start];
			spans[count].end = lattice->token_unit[last->end];
			spans[count].first_lexeme = first->lexeme;
			spans[count].last_lexeme = last->lexeme;
			spans[count].user_choice = user_choice;
			spans[count].name_no = name_no;
			count++;
			first = entry;
			chars = more;
			all_noun = noun;
			user_choice = word_choice;
			name_no = false;
		}

		last = entry;
		previous_kind = kind;
	}

	/* The last clause. */
	memset(&spans[count], 0, sizeof(spans[count]));
	spans[count].start = lattice->token_unit[first->start];
	spans[count].end = lattice->token_unit[last->end];
	spans[count].first_lexeme = first->lexeme;
	spans[count].last_lexeme = last->lexeme;
	spans[count].user_choice = user_choice;
	spans[count].name_no = name_no;
	count++;

	/* The clauses so far. */
	return count;
}

/*
 * Tells whether a word is, or ends, a name that writes the kana の as 野:
 * 中野 read なかの, or the ending of 岡野 as a word of its own.
 */
static bool
lattice_is_name_no(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	size_t length;
	int differs;

	/* Only a word with a writing of its own, whose reading ends with the kana. */
	length = strlen(LATTICE_NAME_NO);
	if (entry->form != JA_MODEL_TEXT || entry->surface_length < length)
		return false;

	if (lattice->token_code[entry->end - 1U] != LATTICE_KANA_NO)
		return false;

	/* The field 野 by itself is no name. */
	if (entry->end - entry->start == 1U && entry->kind != LATTICE_KIND_SUFFIX)
		return false;

	differs = memcmp(entry->surface + entry->surface_length - length, LATTICE_NAME_NO, length);
	if (differs != 0)
		return false;

	/* Succeeded: the last character is 野. */
	return true;
}

/*
 * Writes into the path the words of the cheapest way to the end of the piece,
 * the last first, closed by the end of a sentence; gives how many.
 */
static size_t
lattice_best_path(
	struct ja_lattice *lattice)
{
	const struct lattice_entry *entry;
	size_t position;
	size_t words;
	size_t i;
	uint16_t index;
	uint16_t best;
	int32_t cost;
	int32_t cheapest;

	/* The first of the cheapest words at the end, the end of a sentence after it. */
	position = lattice->token_count;
	best = LATTICE_NONE;
	cheapest = 0;
	for (i = 0; i < lattice->entry_count[position]; i++) {
		index = (uint16_t)(position * LATTICE_KEPT + i);
		entry = &lattice->entries[index];
		cost = entry->cost + lattice_connect_word(lattice, entry, 0);
		if (best == LATTICE_NONE || cost < cheapest) {
			best = index;
			cheapest = cost;
		}
	}

	if (best == LATTICE_NONE)
		return 0;

	/* Walks back to the word the piece started from. */
	words = 0;
	index = best;
	while (lattice->entries[index].back != LATTICE_NONE) {
		lattice->path[words] = index;
		words++;
		index = lattice->entries[index].back;
	}

	/* The words of the way. */
	return words;
}

/*
 * Puts a partial way on the queue, which keeps the cheapest last and drops the
 * costliest when it is full.  A later way of the same cost comes off after an
 * earlier one.
 */
static void
lattice_push(
	struct ja_lattice *lattice,
	int32_t cost,
	int32_t rest,
	uint32_t order,
	uint16_t entry,
	uint16_t link)
{
	struct lattice_item *queue;
	size_t low;
	size_t high;
	size_t middle;

	/* A full queue keeps only what is cheaper than its costliest. */
	queue = lattice->queue;
	if (lattice->queue_count == LATTICE_QUEUE) {
		if (cost >= queue[0].cost)
			return;

		memmove(&queue[0], &queue[1], (LATTICE_QUEUE - 1U) * sizeof(queue[0]));
		lattice->queue_count--;
	}

	/* The new way goes before every way not costlier than it. */
	low = 0;
	high = lattice->queue_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (queue[middle].cost > cost) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	memmove(&queue[low + 1U], &queue[low], (lattice->queue_count - low) * sizeof(queue[0]));
	queue[low].cost = cost;
	queue[low].rest = rest;
	queue[low].order = order;
	queue[low].entry = entry;
	queue[low].link = link;
	lattice->queue_count++;
}

/*
 * Walks the ways of the range from its end, the cheapest first, and lists the
 * first different texts, at most limit of them.
 *
 * A way whose text is already longer than a candidate can be is not followed:
 * going on to the left only makes it longer.
 */
static void
lattice_search(
	struct ja_lattice *lattice,
	uint32_t right,
	size_t limit,
	struct ja_segment *segment)
{
	const struct lattice_entry *entry;
	const struct lattice_entry *previous;
	const struct ja_user_entry *reading_choices;
	const char *entry_surface;
	struct ja_candidate_words words;
	struct lattice_item item;
	char text[IME_CANDIDATE_MAX];
	char flipped[IME_CANDIDATE_MAX];
	char entry_buffer[IME_CANDIDATE_MAX];
	size_t entry_length;
	size_t position;
	size_t pops;
	size_t bytes;
	size_t i;
	uint32_t order;
	uint16_t index;
	uint16_t link;
	int32_t rest;
	int32_t cost;
	int32_t plain;
	int32_t own;
	int32_t discount;
	uint32_t lexeme;
	bool fits;
	bool surface_fits;
	bool first;
	bool have_flipped;

	/* Every word at the end starts a way, with the word after the range. */
	lattice->queue_count = 0;
	order = 0;
	position = lattice->token_count;
	for (i = 0; i < lattice->entry_count[position]; i++) {
		index = (uint16_t)(position * LATTICE_KEPT + i);
		entry = &lattice->entries[index];
		cost = entry->cost + lattice_step_right(lattice, index, LATTICE_NONE, right, true);

		lattice_push(lattice, cost, 0, order, index, LATTICE_NONE);
		order++;
	}

	/* Takes the cheapest way off the queue and extends it to the left. */
	pops = 0;
	have_flipped = false;
	while (lattice->queue_count > 0U && segment->candidate_count < limit && pops < LATTICE_POPS) {
		lattice->queue_count--;
		item = lattice->queue[lattice->queue_count];
		pops++;
		entry = &lattice->entries[item.entry];

		/* A way that has reached the word before the range is a text. */
		if (entry->back == LATTICE_NONE) {
			fits = lattice_text(lattice, item.link, false, text, &words);
			if (!fits)
				continue;

			/* A noun the word after the range decides is marked as such. */
			lattice_mark_right(lattice, item.link, right, &words);

			first = false;
			if (segment->candidate_count == 0U)
				first = true;
			words.cost = item.cost;
			lattice_list(segment, text, &words);

			/* The first text's other form is kept for the second place. */
			if (first && limit > 1U)
				have_flipped = lattice_text(lattice, item.link, true, flipped, &words);

			continue;
		}

		/* The text with this word must still fit a candidate. */
		bytes = lattice_word_bytes(lattice, entry);
		if (item.link != LATTICE_NONE)
			bytes += lattice->links[item.link].bytes;
		if (bytes >= IME_CANDIDATE_MAX)
			continue;

		/* The word is kept so that the ways that go on from it can be written. */
		link = (uint16_t)(pops - 1U);
		lattice->links[link].entry = item.entry;
		lattice->links[link].next = item.link;
		lattice->links[link].bytes = (uint16_t)bytes;

		/* Computes the reading-only user discount once per pop. */
		discount = 0;
		reading_choices = lattice_reading_choices(lattice, entry);
		if (reading_choices != NULL) {
			surface_fits = lattice_entry_surface(lattice, entry, entry_buffer, sizeof(entry_buffer), &entry_surface, &entry_length);
			if (surface_fits)
				discount = lattice_rank(reading_choices, entry_surface, entry_length, LATTICE_USER_READING);
		}

		/*
		 * The step from this word to the one right of it, both as it is and
		 * with the costs across the particle it is for its own word before.
		 */
		plain = lattice_step_right(lattice, item.entry, item.link, right, false);
		own = lattice_step_right(lattice, item.entry, item.link, right, true);
		lexeme = lattice_before_lexeme(lattice, entry);

		/* Puts each word before this one on the queue with the way so far. */
		position = entry->start;
		for (i = 0; i < lattice->entry_count[position]; i++) {
			index = (uint16_t)(position * LATTICE_KEPT + i);
			previous = &lattice->entries[index];
			rest = item.rest + (int32_t)entry->reading_cost - discount;

			/* The row of costs is this word's only after its own word before. */
			if (previous->lexeme == lexeme) {
				rest += own;
			} else {
				rest += plain;
			}

			cost = previous->cost + rest + lattice_step(lattice, index, entry);
			lattice_push(lattice, cost, rest, order, index, link);
			order++;
		}
	}

	/* The word the table does not know, in its other form, comes second. */
	if (have_flipped)
		lattice_place_flipped(segment, flipped, limit);
}

/*
 * Gives how many bytes a word's writing has; hiragana and katakana have the
 * same number.
 */
static size_t
lattice_word_bytes(
	const struct ja_lattice *lattice,
	const struct lattice_entry *entry)
{
	size_t length;

	/* A written word has its writing's, the others the reading's. */
	if (entry->form == JA_MODEL_TEXT)
		return entry->surface_length;

	(void)lattice_reading(lattice, entry->start, entry->end, &length);

	/* The bytes of the reading. */
	return length;
}

/*
 * Writes the text of a way from its link into out (IME_CANDIDATE_MAX bytes)
 * and records its words; flip swaps the words the table does not know.
 *
 * Returns false when the text is too long for a candidate.
 */
static bool
lattice_text(
	const struct ja_lattice *lattice,
	uint16_t link,
	bool flip,
	char *out,
	struct ja_candidate_words *words)
{
	const struct lattice_entry *entry;
	const struct lattice_entry *previous;
	size_t length;
	size_t word_start;
	size_t content_bytes;
	size_t content_units;
	uint32_t kind;
	uint16_t attached_class;
	uint16_t previous_index;
	uint16_t at;
	int32_t plain;
	int32_t step;
	bool fits;
	bool content;
	bool known;
	bool content_known;
	bool chosen_any;
	bool content_chosen;
	bool word_choice;

	/* The links run from the leftmost word to the rightmost, after the root word. */
	memset(words, 0, sizeof(*words));
	length = 0;
	word_start = 0;
	content_bytes = 0;
	content_units = 0;
	attached_class = 0;
	content = false;
	known = false;
	content_known = false;
	chosen_any = false;
	content_chosen = false;
	words->last_lexeme = 0;
	previous = &lattice->entries[0];
	previous_index = 0;
	at = link;
	while (at != LATTICE_NONE) {
		entry = &lattice->entries[lattice->links[at].entry];
		word_start = length;
		fits = lattice_append(lattice, entry, flip, out, IME_CANDIDATE_MAX, &length);
		if (!fits)
			return false;

		/* Words of the table, numbers, symbols and the user's own words are known ones. */
		if (entry->kind != LATTICE_KIND_UNKNOWN)
			known = true;

		/* Notes whether this word matches the newest reading-only choice when user-only. */
		word_choice = lattice_is_user_choice(lattice, entry);
		if (word_choice)
			chosen_any = true;

		/* What it costs after the word before, as it is and with the costs across a particle. */
		plain = lattice_connect(lattice, previous, entry);
		step = lattice_step(lattice, previous_index, entry);

		/* The content runs to the last word that is not attached; record the first attached word after it. */
		kind = ja_model_class_kind(lattice->model, entry->word_class);
		if (kind != LATTICE_KIND_ATTACHED) {
			content = true;
			content_bytes = length;
			content_units = lattice_units(lattice, 0, entry->end);
			attached_class = 0;
			content_known = known;
			content_chosen = chosen_any;

			/* A word the costs across made cheaper marks how far the candidate is decided by them. */
			if (step < plain)
				words->across_bytes = (uint8_t)length;
		} else if (content && attached_class == 0U) {
			attached_class = entry->word_class;
		}

		words->last_lexeme = entry->lexeme;

		/* The word before it; one of the user's own has no number of the table. */
		words->before_lexeme = 0;
		if (!previous->extra)
			words->before_lexeme = previous->lexeme;
		previous = entry;
		previous_index = lattice->links[at].entry;

		at = lattice->links[at].next;
	}

	out[length] = '\0';

	/* A text of attached words only is content as a whole. */
	if (!content) {
		content_bytes = length;
		content_units = lattice_units(lattice, 0, lattice->token_count);
		content_known = true;
		content_chosen = chosen_any;
	}

	words->last_start = (uint8_t)word_start;
	words->content_bytes = (uint8_t)content_bytes;
	words->content_units = (uint8_t)content_units;
	words->attached_class = attached_class;
	words->content_known = content_known;
	words->user_choice = content_chosen;

	/* Succeeded: the text of the way and its words. */
	return true;
}

/*
 * Lists a candidate and its words unless the segment has its text.
 */
static void
lattice_list(
	struct ja_segment *segment,
	const char *text,
	const struct ja_candidate_words *words)
{
	size_t i;
	int differs;

	/* An empty text is no candidate. */
	if (text[0] == '\0')
		return;

	/* Looks for the same text among the candidates. */
	for (i = 0; i < segment->candidate_count; i++) {
		differs = strcmp(segment->candidates[i], text);
		if (differs == 0)
			return;
	}

	strcpy(segment->candidates[segment->candidate_count], text);
	segment->words[segment->candidate_count] = *words;
	segment->candidate_count++;
}

/*
 * Puts the first candidate's other form second, moving it there when it is
 * listed later (with the words that listing has, else the first's); the list
 * keeps at most limit candidates, which is at least 2.
 */
static void
lattice_place_flipped(
	struct ja_segment *segment,
	const char *flipped,
	size_t limit)
{
	struct ja_candidate_words words;
	size_t count;
	size_t i;
	size_t kept;
	int differs;

	/* Nothing to move when the other form is the first candidate. */
	count = segment->candidate_count;
	if (count == 0U)
		return;

	differs = strcmp(segment->candidates[0], flipped);
	if (differs == 0)
		return;

	/* Takes out a later copy of the other form, keeping its words. */
	words = segment->words[0];
	kept = 1;
	for (i = 1; i < count; i++) {
		differs = strcmp(segment->candidates[i], flipped);
		if (differs == 0) {
			words = segment->words[i];
			continue;
		}

		if (kept != i) {
			memmove(segment->candidates[kept], segment->candidates[i], IME_CANDIDATE_MAX);
			segment->words[kept] = segment->words[i];
		}

		kept++;
	}

	/* Makes room at the second place; the last falls off a full list. */
	if (kept >= limit)
		kept = limit - 1U;

	/* Moves the later candidates down by one. */
	for (i = kept; i > 1U; i--) {
		memmove(segment->candidates[i], segment->candidates[i - 1U], IME_CANDIDATE_MAX);
		segment->words[i] = segment->words[i - 1U];
	}

	strcpy(segment->candidates[1], flipped);
	segment->words[1] = words;
	segment->candidate_count = kept + 1U;
}

/*
 * Resolves a table word's written form for its reading, rendering katakana into
 * buffer (size bytes) when needed; returns false when the katakana form does
 * not fit.
 */
static bool
lattice_pair_writing(
	const struct ja_model_word *word,
	const char *reading,
	size_t reading_length,
	char *buffer,
	size_t size,
	const char **writing,
	size_t *length)
{
	size_t written_length;
	bool fits;

	/* Stored text points directly into the table. */
	if (word->form == JA_MODEL_TEXT) {
		*writing = word->surface;
		*length = word->surface_length;
		return true;
	}

	/* A reading-form word is written as the reading itself. */
	if (word->form == JA_MODEL_READING) {
		*writing = reading;
		*length = reading_length;
		return true;
	}

	/* A katakana-form word is converted from the reading into buffer. */
	written_length = 0;
	fits = lattice_katakana(reading, reading_length, buffer, size, &written_length);
	if (!fits)
		return false;

	/* Succeeded: buffer holds the katakana writing. */
	*writing = buffer;
	*length = written_length;
	return true;
}

/*
 * Finds the lowest class connection cost to attached_class among the table
 * words for [start, end) whose writing matches surface, or the common noun
 * class's connection cost when no matching word exists in the table.
 */
static uint32_t
lattice_attached_cost(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	size_t start,
	size_t end,
	uint32_t attached_class,
	const char *surface,
	size_t surface_length)
{
	struct ja_model_word found;
	const char *reading;
	const char *writing;
	char katakana[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t writing_length;
	size_t unit;
	uint32_t node;
	uint32_t code;
	uint32_t first;
	uint32_t last;
	uint32_t pair;
	uint32_t cost;
	uint32_t best;
	bool moved;
	bool good;
	bool fits;
	bool same;
	bool matched;

	/* Walks the trie with the reading's kana; an unseen reading falls back to common noun. */
	node = 0;
	for (unit = start; unit < end; unit++) {
		code = lattice_unit_code(text, unit);
		moved = ja_model_step(lattice->model, &node, code);
		if (!moved) {
			best = ja_model_connect_class(lattice->model, JA_MODEL_CLASS_NOUN, attached_class);
			return best;
		}
	}

	reading = text->bytes + text->offsets[start];
	reading_length = text->offsets[end] - text->offsets[start];

	/* Limits the pairs inspected at one node as the lattice builder does. */
	ja_model_pairs(lattice->model, node, &first, &last);
	if (last - first > LATTICE_NODE_PAIRS_MAX)
		last = first + LATTICE_NODE_PAIRS_MAX;

	/* Takes the lowest connection cost among every matching table word. */
	matched = false;
	best = 0;
	for (pair = first; pair < last; pair++) {
		good = ja_model_word(lattice->model, pair, &found);
		if (!good)
			continue;

		fits = lattice_pair_writing(&found,
					    reading,
					    reading_length,
					    katakana,
					    sizeof(katakana),
					    &writing,
					    &writing_length);
		if (!fits)
			continue;

		same = ja_bytes_equal(writing, writing_length, surface, surface_length);
		if (!same)
			continue;

		cost = ja_model_connect_class(lattice->model, found.word_class, attached_class);
		if (!matched || cost < best) {
			best = cost;
			matched = true;
		}
	}

	/* Falls back to common noun when no word of the table carries this writing. */
	if (!matched) {
		best = ja_model_connect_class(lattice->model, JA_MODEL_CLASS_NOUN, attached_class);
		return best;
	}

	/* Succeeded: lowest class connection cost among matching table words. */
	return best;
}

/*
 * Finds the first word of the table, in its node's order, whose reading is the
 * whole range and whose writing is the candidate's first candidate_length bytes.
 */
static bool
lattice_find_word(
	const struct ja_lattice *lattice,
	const struct ja_text *text,
	size_t start,
	size_t end,
	const char *candidate,
	size_t candidate_length,
	uint32_t *lexeme)
{
	struct ja_model_word found;
	const char *reading;
	const char *writing;
	char katakana[IME_CANDIDATE_MAX];
	size_t reading_length;
	size_t writing_length;
	size_t unit;
	uint32_t node;
	uint32_t code;
	uint32_t first;
	uint32_t last;
	uint32_t pair;
	bool moved;
	bool good;
	bool fits;
	bool same;

	/* Walks the trie with the range's kana; a unit that is no kana has no child. */
	node = 0;
	for (unit = start; unit < end; unit++) {
		code = lattice_unit_code(text, unit);
		moved = ja_model_step(lattice->model, &node, code);
		if (!moved)
			return false;
	}

	reading = text->bytes + text->offsets[start];
	reading_length = text->offsets[end] - text->offsets[start];

	/* Compares each word of the node, as it would be written, with the candidate. */
	ja_model_pairs(lattice->model, node, &first, &last);
	if (last - first > LATTICE_NODE_PAIRS_MAX)
		last = first + LATTICE_NODE_PAIRS_MAX;

	/* Compares each pair's writing with the candidate. */
	for (pair = first; pair < last; pair++) {
		good = ja_model_word(lattice->model, pair, &found);
		if (!good)
			continue;

		fits = lattice_pair_writing(&found,
					    reading,
					    reading_length,
					    katakana,
					    sizeof(katakana),
					    &writing,
					    &writing_length);
		if (!fits)
			continue;

		same = ja_bytes_equal(writing, writing_length, candidate, candidate_length);
		if (same) {
			*lexeme = found.lexeme;
			return true;
		}
	}

	/* No word of the table is written so. */
	return false;
}

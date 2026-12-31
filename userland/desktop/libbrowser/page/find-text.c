/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The comparing of characters for find in a page (page/find-text.h).
 *
 * A text is folded into keys, each with the units of the text it came from:
 * letters are made small, accents left out, wide and narrow forms and the two
 * kana made one (find-fold-table.c and the rules below), each run of white
 * space is one key (none at the ends of a block, and none between two
 * Japanese or Chinese characters that only a line break parts), and what
 * cannot be seen is left out.  A unit of 0 parts the text and stays a key of
 * 0, so that no place crosses it.  The keys of the words are matched over
 * the keys of the text with the Knuth-Morris-Pratt table, a few at a time.
 */

#include "page/find-text.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many keys the first room for them holds. */
#define FIND_KEYS_FIRST		256U

/* The combining voiced and semi-voiced marks of kana. */
#define FIND_VOICED		0x3099U
#define FIND_SEMI_VOICED	0x309aU

/* The half width katakana U+FF61 to U+FF9F as their full width forms (the voiced marks as the combining ones). */
static const uint16_t find_half_kana[63] = {
	0x3002, 0x300c, 0x300d, 0x3001, 0x30fb, 0x30f2, 0x30a1, 0x30a3, 0x30a5, 0x30a7, 0x30a9, 0x30e3, 0x30e5, 0x30e7, 0x30c3, 0x30fc,
	0x30a2, 0x30a4, 0x30a6, 0x30a8, 0x30aa, 0x30ab, 0x30ad, 0x30af, 0x30b1, 0x30b3, 0x30b5, 0x30b7, 0x30b9, 0x30bb, 0x30bd, 0x30bf,
	0x30c1, 0x30c4, 0x30c6, 0x30c8, 0x30ca, 0x30cb, 0x30cc, 0x30cd, 0x30ce, 0x30cf, 0x30d2, 0x30d5, 0x30d8, 0x30db, 0x30de, 0x30df,
	0x30e0, 0x30e1, 0x30e2, 0x30e4, 0x30e6, 0x30e8, 0x30e9, 0x30ea, 0x30eb, 0x30ec, 0x30ed, 0x30ef, 0x30f3, 0x3099, 0x309a
};

static int find_is_space(uint16_t unit);
static int find_space_kept(const struct find_folding *folding);
static int find_is_unseen(uint16_t unit);
static int find_is_mark(uint16_t unit);
static int find_is_wide(uint16_t unit);
static uint16_t find_voiced(uint16_t key, uint16_t mark);
static int find_key_add(struct find_keys *keys, uint16_t key, uint32_t from, uint32_t to);
static int find_space_add(struct find_folding *folding, struct find_keys *keys, uint16_t next);
static int find_unit_add(const struct find_folding *folding, struct find_keys *keys, uint16_t unit, uint32_t at);
static const struct find_fold *find_fold_of(uint16_t unit);

/*
 * Frees the keys of a text and leaves them empty.
 */
void
find_keys_release(
	struct find_keys *keys)
{
	/* The three arrays grow together. */
	free(keys->keys);
	free(keys->from);
	free(keys->to);
	memset(keys, 0, sizeof(*keys));
}

/*
 * Starts the folding of a text, which has to stay as it is until the folding
 * is done.
 */
void
find_text_begin(
	struct find_folding *folding,
	const uint16_t *text,
	uint32_t length,
	unsigned flags)
{
	/* Nothing is folded yet and no white space waits. */
	memset(folding, 0, sizeof(*folding));
	folding->text = text;
	folding->length = length;
	folding->flags = flags;
}

/*
 * Folds at most `units` more units of the text into keys.  *done becomes 1
 * when the whole text is folded.
 */
int
find_text_fold(
	struct find_folding *folding,
	struct find_keys *keys,
	uint32_t units,
	int *done)
{
	uint32_t taken;
	uint32_t at;
	uint16_t unit;
	int space;
	int unseen;
	int mark;
	int typed;
	int kept;
	int error;

	/* One unit of the text at a time. */
	*done = 0;
	typed = 0;
	if ((folding->flags & FIND_TEXT_AS_TYPED) != 0U)
		typed = 1;
	for (taken = 0; taken < units && folding->at < folding->length; taken++) {
		at = folding->at;
		unit = folding->text[at];

		/* A part of the text drops the waiting white space and stays a key of its own. */
		if (unit == 0) {
			/* A no-break space before the parting is there all the same. */
			kept = find_space_kept(folding);
			if (kept) {
				error = find_key_add(keys, ' ', folding->space_from, folding->space_to);
				if (error != 0)
					return error;
			}

			/* The parting itself. */
			folding->space = 0;
			error = find_key_add(keys, 0, at, at + 1U);
			if (error != 0)
				return error;
			folding->at++;
			continue;
		}

		/* White space waits for what follows it. */
		space = find_is_space(unit);
		if (space) {
			if (!folding->space) {
				folding->space = 1;
				folding->space_from = at;
				folding->space_line = 0;
				folding->space_hard = 0;
			}
			folding->space_to = at + 1U;
			if (unit == '\n')
				folding->space_line = 1;
			if (unit == 0xa0 || unit == 0x202f)
				folding->space_hard = 1;
			folding->at++;
			continue;
		}

		/* What cannot be seen is not there. */
		unseen = find_is_unseen(unit);
		if (unseen) {
			folding->at++;
			continue;
		}

		/* An accent belongs to the letter before it, unless the words are compared as typed. */
		mark = find_is_mark(unit);
		if (mark && !typed) {
			if (!folding->space && keys->count > 0 && keys->keys[keys->count - 1U] != 0)
				keys->to[keys->count - 1U] = at + 1U;
			folding->at++;
			continue;
		}

		/* The waiting white space comes first. */
		error = find_space_add(folding, keys, unit);
		if (error != 0)
			return error;

		/* The keys of the character. */
		error = find_unit_add(folding, keys, unit, at);
		if (error != 0)
			return error;
		folding->at++;
	}

	/* The text is not done yet. */
	if (folding->at < folding->length)
		return 0;

	/* The words keep the white space at their end, and a text its no-break space. */
	kept = find_space_kept(folding);
	if (kept || (folding->words && folding->space)) {
		error = find_key_add(keys, ' ', folding->space_from, folding->space_to);
		if (error != 0)
			return error;
		folding->space = 0;
	}

	/* Succeeded: the whole text is folded. */
	*done = 1;
	return 0;
}

/*
 * Makes the words to look for: their keys and the table of how a match goes
 * on after a miss.  The words are released with find_words_release().
 */
int
find_words_make(
	struct find_words *words,
	const uint16_t *text,
	uint32_t length,
	unsigned flags)
{
	struct find_folding folding;
	size_t i;
	uint32_t met;
	int done;
	int error;

	/* The words are folded as a text of their own, with the white space at their ends. */
	memset(words, 0, sizeof(*words));
	find_text_begin(&folding, text, length, flags);
	folding.words = 1;
	done = 0;
	while (!done) {
		error = find_text_fold(&folding, &words->keys, UINT32_MAX, &done);
		if (error != 0) {
			find_words_release(words);
			return error;
		}
	}

	/* Words with no keys find nothing and need no table. */
	if (words->keys.count == 0)
		return 0;

	/* The table of how many of the first keys are met again after a miss. */
	words->back = malloc(words->keys.count * sizeof(*words->back));
	if (words->back == NULL) {
		find_words_release(words);
		return ENOMEM;
	}
	words->back[0] = 0;
	met = 0;
	for (i = 1; i < words->keys.count; i++) {
		while (met > 0 && words->keys.keys[i] != words->keys.keys[met])
			met = words->back[met - 1U];
		if (words->keys.keys[i] == words->keys.keys[met])
			met++;
		words->back[i] = met;
	}

	/* Succeeded: the words are ready to be matched. */
	return 0;
}

/*
 * Frees the words and leaves them empty.
 */
void
find_words_release(
	struct find_words *words)
{
	/* The keys and the table. */
	find_keys_release(&words->keys);
	free(words->back);
	words->back = NULL;
}

/*
 * Matches the words over at most `steps` more keys of a text and appends each
 * place found (struct find_place) to `places`.  The search is over when
 * matching->at reaches keys->count or matching->capped is set.
 */
int
find_text_match(
	struct find_matching *matching,
	const struct find_keys *keys,
	const struct find_words *words,
	size_t steps,
	struct wb_vector *places)
{
	struct find_place place;
	size_t taken;
	size_t count;
	uint16_t key;
	int error;

	/* Words with no keys are found nowhere. */
	count = words->keys.count;
	if (count == 0) {
		matching->at = keys->count;
		return 0;
	}

	/* One key of the text at a time, without ever going back over it. */
	for (taken = 0; taken < steps && matching->at < keys->count && !matching->capped; taken++) {
		key = keys->keys[matching->at];
		while (matching->met > 0 && key != words->keys.keys[matching->met])
			matching->met = words->back[matching->met - 1U];
		if (key == words->keys.keys[matching->met])
			matching->met++;

		/* The whole words are met: a place, unless the cap is reached. */
		if (matching->met == count) {
			if (places->count >= FIND_TEXT_PLACES_MAX) {
				matching->capped = 1;
				break;
			}
			place.from = keys->from[matching->at + 1U - count];
			place.to = keys->to[matching->at];
			error = wb_vector_push(places, &place);
			if (error != 0)
				return error;

			/* The next place does not overlap this one, unless places that do are wanted. */
			matching->met = 0;
			if (matching->overlapping)
				matching->met = words->back[count - 1U];
		}
		matching->at++;
	}

	/* Succeeded: the keys are matched this far. */
	return 0;
}

/* Tells whether the waiting white space stays at the end of a block: it holds a no-break space and the folding keeps those. */
static int
find_space_kept(
	const struct find_folding *folding)
{
	/* White space waits, a part of it cannot be broken, and that is asked for. */
	if (folding->space && folding->space_hard && (folding->flags & FIND_TEXT_HARD_SPACES) != 0U)
		return 1;

	/* Any other white space is given up there. */
	return 0;
}

/* Tells whether a unit is white space. */
static int
find_is_space(
	uint16_t unit)
{
	/* The white space of a page's text, and the full width space. */
	if (unit == 0x09 || unit == 0x0a || unit == 0x0c || unit == 0x0d || unit == 0x20)
		return 1;
	if (unit == 0xa0 || unit == 0x1680 || (unit >= 0x2000 && unit <= 0x200a))
		return 1;
	if (unit == 0x2028 || unit == 0x2029 || unit == 0x202f || unit == 0x205f || unit == 0x3000)
		return 1;

	/* Anything else is a character. */
	return 0;
}

/* Tells whether a unit cannot be seen: it takes no room and says nothing. */
static int
find_is_unseen(
	uint16_t unit)
{
	/* The soft hyphen, the zero width and direction marks, the selectors of variants and the byte order mark. */
	if (unit == 0xad || (unit >= 0x200b && unit <= 0x200f) || (unit >= 0x202a && unit <= 0x202e))
		return 1;
	if ((unit >= 0x2060 && unit <= 0x2069) || (unit >= 0xfe00 && unit <= 0xfe0f) || unit == 0xfeff)
		return 1;

	/* Anything else is there. */
	return 0;
}

/* Tells whether a unit is an accent or another mark over or under a letter. */
static int
find_is_mark(
	uint16_t unit)
{
	/* The combining marks of Latin, Greek and Cyrillic letters. */
	if ((unit >= 0x0300 && unit <= 0x036f) || (unit >= 0x1ab0 && unit <= 0x1aff) || (unit >= 0x1dc0 && unit <= 0x1dff))
		return 1;

	/* Anything else is not one. */
	return 0;
}

/* Tells whether a line break next to a unit is not seen as a space: Japanese, Chinese and full width characters. */
static int
find_is_wide(
	uint16_t unit)
{
	/* The scripts written without spaces between words. */
	if ((unit >= 0x2e80 && unit <= 0xa4cf) || (unit >= 0xf900 && unit <= 0xfaff) || (unit >= 0xff00 && unit <= 0xffee))
		return 1;

	/* Anything else keeps its space. */
	return 0;
}

/* Gives the kana that a key and a combining mark make together, or 0 when they make none. */
static uint16_t
find_voiced(
	uint16_t key,
	uint16_t mark)
{
	/* The semi-voiced mark goes with the h row only. */
	if (mark == FIND_SEMI_VOICED) {
		if (key == 0x306f || key == 0x3072 || key == 0x3075 || key == 0x3078 || key == 0x307b)
			return (uint16_t)(key + 2U);
		return 0;
	}

	/* The voiced mark: the kana next to their voiced forms. */
	if (mark != FIND_VOICED)
		return 0;
	if (key >= 0x304b && key <= 0x3061 && (key & 1U) != 0)
		return (uint16_t)(key + 1U);
	if (key == 0x3064 || key == 0x3066 || key == 0x3068 || key == 0x306f || key == 0x3072)
		return (uint16_t)(key + 1U);
	if (key == 0x3075 || key == 0x3078 || key == 0x307b || key == 0x309d)
		return (uint16_t)(key + 1U);

	/* The voiced u and the voiced wa row, which are apart. */
	if (key == 0x3046)
		return 0x3094;
	if (key >= 0x308f && key <= 0x3092)
		return (uint16_t)(0x30f7U + (key - 0x308fU));

	/* No voiced form. */
	return 0;
}

/* Appends one key with the units it came from, growing the room for keys. */
static int
find_key_add(
	struct find_keys *keys,
	uint16_t key,
	uint32_t from,
	uint32_t to)
{
	uint16_t *grown_keys;
	uint32_t *grown;
	size_t capacity;

	/* Grows the three arrays in turn; each grown one is kept at once, so that a failure leaves all of them to release. */
	if (keys->count == keys->capacity) {
		capacity = keys->capacity * 2U;
		if (capacity == 0)
			capacity = FIND_KEYS_FIRST;
		grown_keys = realloc(keys->keys, capacity * sizeof(*grown_keys));
		if (grown_keys == NULL)
			return ENOMEM;
		keys->keys = grown_keys;
		grown = realloc(keys->from, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		keys->from = grown;
		grown = realloc(keys->to, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		keys->to = grown;
		keys->capacity = capacity;
	}

	/* The key goes after the last. */
	keys->keys[keys->count] = key;
	keys->from[keys->count] = from;
	keys->to[keys->count] = to;
	keys->count++;

	/* Succeeded: the key is the last one. */
	return 0;
}

/* Appends the one key of the waiting white space before a character, unless it is not seen there. */
static int
find_space_add(
	struct find_folding *folding,
	struct find_keys *keys,
	uint16_t next)
{
	int before_wide;
	int after_wide;
	int kept;
	int error;

	/* Nothing waits. */
	if (!folding->space)
		return 0;
	kept = find_space_kept(folding);
	folding->space = 0;

	/* A text's white space at the start of a block is not there, a no-break space apart; the words' counts. */
	if (!folding->words && !kept && (keys->count == 0 || keys->keys[keys->count - 1U] == 0))
		return 0;

	/* A line break between two characters written without spaces is not seen. */
	if (folding->space_line && keys->count > 0) {
		before_wide = find_is_wide(folding->text[folding->space_from - 1U]);
		after_wide = find_is_wide(next);
		if (before_wide && after_wide)
			return 0;
	}

	/* One space stands for the whole run. */
	error = find_key_add(keys, ' ', folding->space_from, folding->space_to);
	if (error != 0)
		return error;

	/* Succeeded: the space is a key. */
	return 0;
}

/* Appends the keys of one character of the text at `at`. */
static int
find_unit_add(
	const struct find_folding *folding,
	struct find_keys *keys,
	uint16_t unit,
	uint32_t at)
{
	const struct find_fold *fold;
	const uint16_t *chars;
	uint16_t plain[1];
	uint16_t key;
	uint16_t voiced;
	size_t count;
	size_t i;
	int typed;
	int error;

	/* The characters the unit stands for: itself, the full width kana, or those of the folding table. */
	typed = 0;
	if ((folding->flags & FIND_TEXT_AS_TYPED) != 0U)
		typed = 1;
	plain[0] = unit;
	chars = plain;
	count = 1;
	if (!typed && unit >= 0xff61 && unit <= 0xff9f) {
		chars = &find_half_kana[unit - 0xff61];
	} else if (!typed) {
		fold = find_fold_of(unit);
		if (fold != NULL) {
			chars = fold->to;
			count = 1;
			while (count < 4U && fold->to[count] != 0)
				count++;
		}
	}

	/* Each of them as a key. */
	for (i = 0; i < count; i++) {
		key = chars[i];

		/* Katakana are taken for hiragana, and a voiced mark goes into the kana before it. */
		if (!typed) {
			if ((key >= 0x30a1 && key <= 0x30f6) || key == 0x30fd || key == 0x30fe)
				key = (uint16_t)(key - 0x60U);
			if ((key == FIND_VOICED || key == FIND_SEMI_VOICED) && keys->count > 0) {
				voiced = find_voiced(keys->keys[keys->count - 1U], key);
				if (voiced != 0) {
					keys->keys[keys->count - 1U] = voiced;
					keys->to[keys->count - 1U] = at + 1U;
					continue;
				}
			}
		}
		error = find_key_add(keys, key, at, at + 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the character's keys are added. */
	return 0;
}

/* Finds the row of the folding table for a unit, or NULL when it stands for itself. */
static const struct find_fold *
find_fold_of(
	uint16_t unit)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The table is in order of what it folds. */
	low = 0;
	high = find_fold_table_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (find_fold_table[middle].from == unit)
			return &find_fold_table[middle];
		if (find_fold_table[middle].from < unit) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Not in the table. */
	return NULL;
}

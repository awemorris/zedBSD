/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lists of combining characters that terminal's cells carry
 * (marks.h).
 *
 * A list is its previous list's number and one more character, so a list
 * of four takes four entries and lists that start alike share them.  The
 * table is filled as characters arrive and never emptied; when it is full
 * of entries it doubles, up to TERMINAL_MARKS_SETS of them.  It is only
 * touched by the run loop that writes the grid and draws it, so it needs
 * no lock.
 */

#include "marks.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The entries the table is first made with. */
#define MARKS_FIRST		256U

/* The kana's combining voicing and semi-voicing marks. */
#define MARKS_VOICED		0x3099U
#define MARKS_SEMI_VOICED	0x309aU

/* The Hangul leading consonants, vowels and trailing consonants that make syllables. */
#define MARKS_HANGUL_LEADING_FIRST	0x1100U
#define MARKS_HANGUL_LEADING_LAST	0x1112U
#define MARKS_HANGUL_VOWEL_FIRST	0x1161U
#define MARKS_HANGUL_VOWEL_LAST		0x1175U
#define MARKS_HANGUL_TRAILING_BASE	0x11a7U
#define MARKS_HANGUL_TRAILING_FIRST	0x11a8U
#define MARKS_HANGUL_TRAILING_LAST	0x11c2U

/* The Hangul syllables, the vowels per consonant and the syllables per vowel (the last with no trailing consonant first). */
#define MARKS_SYLLABLE_FIRST	0xac00U
#define MARKS_SYLLABLE_LAST	0xd7a3U
#define MARKS_VOWELS		21U
#define MARKS_TRAILINGS		28U

/*
 * One list of characters: the list without its last character, how many
 * characters it holds and the last one.
 */
struct marks_set {
	uint16_t previous;
	uint16_t length;
	uint32_t codepoint;
};

/*
 * The lists made so far, by number, in an array of marks_capacity entries
 * (NULL until the first list); number 0 is the empty list, which is all
 * zero, and numbers 1 to marks_used are lists.  An entry is written once
 * and kept for the process's life.
 */
static struct marks_set *marks_sets;
static unsigned marks_capacity;

/* How many lists have been made (not counting the empty one). */
static unsigned marks_used;

/*
 * Where each list is found by its previous list and last character: an
 * open-addressing table of list numbers, 0 for an empty place, with twice
 * marks_capacity places so that a probe always ends.
 */
static uint16_t *marks_table;

static unsigned marks_find(unsigned previous, uint32_t mark);
static int marks_grow(void);
static uint32_t marks_voiced(uint32_t base);
static uint32_t marks_semi_voiced(uint32_t base);
static uint32_t marks_hangul(uint32_t base, uint32_t mark);

/*
 * Returns the number of the list that is marks with mark added, making it
 * if the table has not got it.  A list of TERMINAL_MARKS_MAX characters, a
 * full table, no memory for a larger one and a number that names no list
 * keep marks as it is.
 */
unsigned
terminal_marks_add(
	unsigned marks,
	uint32_t mark)
{
	unsigned length;
	unsigned place;
	unsigned number;
	int grown;

	/* A number that names no list is left as it is. */
	if (marks > marks_used)
		return marks;

	/* A list that already holds the most characters takes no more (the empty list holds none, made or not). */
	length = 0U;
	if (marks != 0U)
		length = marks_sets[marks].length;
	if (length >= TERMINAL_MARKS_MAX)
		return marks;

	/* The list made before for this pair. */
	place = 0U;
	if (marks_capacity != 0U) {
		place = marks_find(marks, mark);
		if (marks_table[place] != 0U)
			return marks_table[place];
	}

	/* A full table keeps the list as it was. */
	if (marks_used + 1U >= TERMINAL_MARKS_SETS)
		return marks;

	/* An array with no entry left grows first, which moves every place. */
	if (marks_used + 1U >= marks_capacity) {
		grown = marks_grow();
		if (!grown)
			return marks;
		place = marks_find(marks, mark);
	}

	/* Records the new list and where it is found. */
	number = marks_used + 1U;
	marks_sets[number].previous = (uint16_t)marks;
	marks_sets[number].length = (uint16_t)(length + 1U);
	marks_sets[number].codepoint = mark;
	marks_table[place] = (uint16_t)number;
	marks_used = number;

	/* Succeeded: the new list's number. */
	return number;
}

/*
 * Writes a list's characters, in the order they were added, into
 * codepoints (room for TERMINAL_MARKS_MAX) and returns how many there are.
 */
unsigned
terminal_marks_read(
	unsigned marks,
	uint32_t *codepoints)
{
	unsigned length;
	unsigned index;
	unsigned number;

	/* The empty list and a number that names no list have none. */
	if (marks == 0U || marks > marks_used)
		return 0U;

	/* Walks back from the last character, filling from the end. */
	length = marks_sets[marks].length;
	number = marks;
	for (index = length; index > 0U; index--) {
		codepoints[index - 1U] = marks_sets[number].codepoint;
		number = marks_sets[number].previous;
	}

	/* Succeeded: the list's characters. */
	return length;
}

/*
 * Returns the one character a base and a combining character make, or 0
 * for a pair that is not composed: the kana with their voicing marks, and
 * the Hangul letters into syllables.
 */
uint32_t
terminal_marks_pair(
	uint32_t base,
	uint32_t mark)
{
	uint32_t composed;

	/* A voicing mark over a kana. */
	if (mark == MARKS_VOICED) {
		composed = marks_voiced(base);
		return composed;
	}

	/* A semi-voicing mark over a kana. */
	if (mark == MARKS_SEMI_VOICED) {
		composed = marks_semi_voiced(base);
		return composed;
	}

	/* A Hangul letter after a letter or a syllable. */
	composed = marks_hangul(base, mark);

	/* Succeeded: the syllable, or 0. */
	return composed;
}

/*
 * Returns the place of the table that holds the list of previous with mark
 * added, or the empty place where it would go.  The table is there.
 */
static unsigned
marks_find(
	unsigned previous,
	uint32_t mark)
{
	const struct marks_set *set;
	unsigned places;
	unsigned place;

	/* Probes from the pair's hash, until the list or an empty place. */
	places = marks_capacity * 2U;
	place = (unsigned)(((uint32_t)(mark * 2654435761U) + (uint32_t)previous * 40503U) % places);
	while (marks_table[place] != 0U) {
		/* The list made before for this pair. */
		set = &marks_sets[marks_table[place]];
		if (set->previous == previous && set->codepoint == mark)
			break;

		/* Another list's place: the probe goes on to the next one. */
		place = (place + 1U) % places;
	}

	/* Succeeded: the list's place, or the empty one. */
	return place;
}

/*
 * Makes the array of lists and its table twice as large, or the first ones,
 * keeping every list's number.  Returns 0 and changes nothing when there is
 * no memory for them.
 */
static int
marks_grow(void)
{
	struct marks_set *sets;
	uint16_t *table;
	unsigned capacity;
	unsigned number;
	unsigned place;

	/* The new sizes: the first ones, else twice what there is. */
	capacity = marks_capacity * 2U;
	if (capacity == 0U)
		capacity = MARKS_FIRST;

	/* The new array and table, empty. */
	sets = calloc((size_t)capacity, sizeof(sets[0]));
	if (sets == NULL)
		return 0;
	table = calloc((size_t)capacity * 2U, sizeof(table[0]));
	if (table == NULL) {
		free(sets);
		return 0;
	}

	/* The lists so far go into the new array, in place of the old one. */
	if (marks_capacity != 0U)
		memcpy(sets, marks_sets, (size_t)marks_capacity * sizeof(sets[0]));
	free(marks_sets);
	free(marks_table);
	marks_sets = sets;
	marks_table = table;
	marks_capacity = capacity;

	/* Each list is found again in the new table. */
	for (number = 1U; number <= marks_used; number++) {
		place = marks_find(marks_sets[number].previous, marks_sets[number].codepoint);
		marks_table[place] = (uint16_t)number;
	}

	/* Succeeded: the table has room. */
	return 1;
}

/* Returns a kana with its voicing mark, or 0 when it has no voiced form. */
static uint32_t
marks_voiced(
	uint32_t base)
{
	/* The hiragana ka to chi rows: each plain letter is just before its voiced one. */
	if (base >= 0x304bU && base <= 0x3061U && (base & 1U) != 0U)
		return base + 1U;

	/* The hiragana tsu, te and to. */
	if (base == 0x3064U || base == 0x3066U || base == 0x3068U)
		return base + 1U;

	/* The hiragana ha row, three letters each. */
	if (base >= 0x306fU && base <= 0x307bU && (base - 0x306fU) % 3U == 0U)
		return base + 1U;

	/* The hiragana u and the iteration mark. */
	if (base == 0x3046U)
		return 0x3094U;
	if (base == 0x309dU)
		return 0x309eU;

	/* The katakana ka to chi rows. */
	if (base >= 0x30abU && base <= 0x30c1U && (base & 1U) != 0U)
		return base + 1U;

	/* The katakana tsu, te and to. */
	if (base == 0x30c4U || base == 0x30c6U || base == 0x30c8U)
		return base + 1U;

	/* The katakana ha row. */
	if (base >= 0x30cfU && base <= 0x30dbU && (base - 0x30cfU) % 3U == 0U)
		return base + 1U;

	/* The katakana u, the wa row and the iteration mark. */
	if (base == 0x30a6U)
		return 0x30f4U;
	if (base >= 0x30efU && base <= 0x30f2U)
		return base + 8U;
	if (base == 0x30fdU)
		return 0x30feU;

	/* Any other character has no voiced form. */
	return 0U;
}

/* Returns a kana with its semi-voicing mark, or 0: only the two ha rows have one. */
static uint32_t
marks_semi_voiced(
	uint32_t base)
{
	/* The hiragana ha row. */
	if (base >= 0x306fU && base <= 0x307bU && (base - 0x306fU) % 3U == 0U)
		return base + 2U;

	/* The katakana ha row. */
	if (base >= 0x30cfU && base <= 0x30dbU && (base - 0x30cfU) % 3U == 0U)
		return base + 2U;

	/* Any other character has no semi-voiced form. */
	return 0U;
}

/* Returns the Hangul syllable a letter or a syllable makes with the next letter, or 0. */
static uint32_t
marks_hangul(
	uint32_t base,
	uint32_t mark)
{
	uint32_t leading;
	uint32_t vowel;

	/* A leading consonant and a vowel make a syllable without a trailing consonant. */
	if (base >= MARKS_HANGUL_LEADING_FIRST &&
	    base <= MARKS_HANGUL_LEADING_LAST &&
	    mark >= MARKS_HANGUL_VOWEL_FIRST &&
	    mark <= MARKS_HANGUL_VOWEL_LAST) {
		leading = base - MARKS_HANGUL_LEADING_FIRST;
		vowel = mark - MARKS_HANGUL_VOWEL_FIRST;
		return MARKS_SYLLABLE_FIRST + (leading * MARKS_VOWELS + vowel) * MARKS_TRAILINGS;
	}

	/* Such a syllable and a trailing consonant make the syllable with it. */
	if (base >= MARKS_SYLLABLE_FIRST &&
	    base <= MARKS_SYLLABLE_LAST &&
	    (base - MARKS_SYLLABLE_FIRST) % MARKS_TRAILINGS == 0U &&
	    mark >= MARKS_HANGUL_TRAILING_FIRST &&
	    mark <= MARKS_HANGUL_TRAILING_LAST)
		return base + (mark - MARKS_HANGUL_TRAILING_BASE);

	/* Any other pair makes no syllable. */
	return 0U;
}

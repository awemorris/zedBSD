/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared pieces of the regular expression matcher.
 */

#include "src/libc/regex/rx-base.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/* The number of positions one word of a set holds. */
#define BITS_PER_WORD ((size_t)(CHAR_BIT * sizeof(unsigned long)))

/* A word with every position set. */
#define ALL_ONES (~0UL)

/* Forward declarations of the static functions. */
static size_t words_of(size_t count);
static unsigned long word_mask(size_t word_index, size_t low, size_t high);
static size_t highest_bit_of(unsigned long word);
static size_t lowest_bit_of(unsigned long word);
static int bits_scan(const struct zed_rx_bits *left, const struct zed_rx_bits *right, size_t low, size_t high, int from_high, size_t *index);
static int fits_wint(zed_rx_code code);

/*
 * Makes an empty set of count positions.
 *
 * A set of no positions owns no memory.  When memory runs out the set is left
 * empty, so freeing it is safe.
 */
int
__zed_rx_bits_init(struct zed_rx_bits *bits, size_t count)
{
	size_t words;

	/* Starts from an empty set that owns nothing. */
	bits->count = 0;
	bits->word = NULL;

	/* A set of no positions needs no words. */
	if (count == 0)
		return REG_OK;

	/* Counts the words that hold count positions. */
	words = words_of(count);

	/* Allocates the words, all clear. */
	bits->word = (unsigned long *)calloc(words, sizeof(unsigned long));
	if (bits->word == NULL)
		return REG_ESPACE;

	/* Records how many positions the set holds. */
	bits->count = count;

	/* Succeeded: the set is empty and ready. */
	return REG_OK;
}

/*
 * Frees the words of a set.
 */
void
__zed_rx_bits_free(struct zed_rx_bits *bits)
{
	/* Gives the words back; a set that owns none is allowed. */
	free(bits->word);

	/* Leaves the set empty so that a second free does nothing. */
	bits->word = NULL;
	bits->count = 0;
}

/*
 * Removes every position of a set.
 */
void
__zed_rx_bits_clear(struct zed_rx_bits *bits)
{
	/* A set of no positions has no words to clear. */
	if (bits->count == 0)
		return;

	/* Clears every word. */
	memset(bits->word, 0, words_of(bits->count) * sizeof(unsigned long));
}

/*
 * Adds a position to a set.
 */
void
__zed_rx_bits_set(struct zed_rx_bits *bits, size_t index)
{
	/* Sets the bit of the position in the word that holds it. */
	bits->word[index / BITS_PER_WORD] |= 1UL << (index % BITS_PER_WORD);
}

/*
 * Tells whether a position is in a set.
 */
int
__zed_rx_bits_test(const struct zed_rx_bits *bits, size_t index)
{
	unsigned long word;

	/* A position outside the set is not in it. */
	if (index >= bits->count)
		return 0;

	/* Reads the word that holds the position. */
	word = bits->word[index / BITS_PER_WORD];

	/* Answers from the bit of the position. */
	if ((word & (1UL << (index % BITS_PER_WORD))) != 0)
		return 1;

	/* The position is not in the set. */
	return 0;
}

/*
 * Keeps in a set only the positions that another set also holds.
 */
void
__zed_rx_bits_and(struct zed_rx_bits *out, const struct zed_rx_bits *other)
{
	size_t words;
	size_t i;

	/* A set of no positions has no words. */
	if (out->count == 0)
		return;

	/* Counts the words of the sets, which have equal counts. */
	words = words_of(out->count);

	/* Intersects the sets one word at a time. */
	for (i = 0; i < words; i++)
		out->word[i] &= other->word[i];
}

/*
 * Makes a set hold the positions of another set.
 */
void
__zed_rx_bits_copy(struct zed_rx_bits *out, const struct zed_rx_bits *in)
{
	/* A set of no positions has no words. */
	if (out->count == 0)
		return;

	/* Copies the words of the sets, which have equal counts. */
	memcpy(out->word, in->word, words_of(out->count) * sizeof(unsigned long));
}

/*
 * Removes the positions low .. high from a set.
 *
 * Only the words that hold those positions are touched, so the cost follows
 * the length of the range and not the size of the set.
 */
void
__zed_rx_bits_clear_range(struct zed_rx_bits *bits, size_t low, size_t high)
{
	size_t first_word;
	size_t last_word;
	size_t i;

	/* An empty set, or a range past its end, has nothing to remove. */
	if (bits->count == 0 || low > high || low >= bits->count)
		return;

	/* Keeps the range inside the set. */
	if (high >= bits->count)
		high = bits->count - 1;

	/* Finds the first and the last word of the range. */
	first_word = low / BITS_PER_WORD;
	last_word = high / BITS_PER_WORD;

	/* Clears the positions of the range in each word it touches. */
	for (i = first_word; i <= last_word; i++)
		bits->word[i] &= ~word_mask(i, low, high);
}

/*
 * Finds the highest position in low .. high that two sets both hold.
 */
int
__zed_rx_bits_highest_both(const struct zed_rx_bits *left,
		const struct zed_rx_bits *right, size_t low, size_t high,
		size_t *index)
{
	int found;

	/* Searches downward from high in the intersection of the sets. */
	found = bits_scan(left, right, low, high, 1, index);
	if (found == 0)
		return 0;

	/* Succeeded: the position is stored. */
	return 1;
}

/*
 * Finds the lowest position in low .. high that two sets both hold.
 */
int
__zed_rx_bits_lowest_both(const struct zed_rx_bits *left,
		const struct zed_rx_bits *right, size_t low, size_t high,
		size_t *index)
{
	int found;

	/* Searches upward from low in the intersection of the sets. */
	found = bits_scan(left, right, low, high, 0, index);
	if (found == 0)
		return 0;

	/* Succeeded: the position is stored. */
	return 1;
}

/*
 * Finds the highest position in low .. high that a set holds.
 */
int
__zed_rx_bits_highest(const struct zed_rx_bits *bits, size_t low, size_t high,
		size_t *index)
{
	int found;

	/* Searches downward from high in the set alone. */
	found = bits_scan(bits, NULL, low, high, 1, index);
	if (found == 0)
		return 0;

	/* Succeeded: the position is stored. */
	return 1;
}

/*
 * Finds the lowest position in low .. high that a set holds.
 */
int
__zed_rx_bits_lowest(const struct zed_rx_bits *bits, size_t low, size_t high,
		size_t *index)
{
	int found;

	/* Searches upward from low in the set alone. */
	found = bits_scan(bits, NULL, low, high, 0, index);
	if (found == 0)
		return 0;

	/* Succeeded: the position is stored. */
	return 1;
}

/*
 * Gives the lower case form of a character.
 */
zed_rx_code
__zed_rx_fold_lower(zed_rx_code code)
{
	wint_t folded;
	int fits;

	/* A code that is no character, or that wint_t cannot hold, has no case. */
	fits = fits_wint(code);
	if (fits == 0)
		return code;

	/* Asks the locale for the lower case form. */
	folded = towlower((wint_t)code);

	/* Succeeded: the lower case form. */
	return (zed_rx_code)folded;
}

/*
 * Gives the upper case form of a character.
 */
zed_rx_code
__zed_rx_fold_upper(zed_rx_code code)
{
	wint_t folded;
	int fits;

	/* A code that is no character, or that wint_t cannot hold, has no case. */
	fits = fits_wint(code);
	if (fits == 0)
		return code;

	/* Asks the locale for the upper case form. */
	folded = towupper((wint_t)code);

	/* Succeeded: the upper case form. */
	return (zed_rx_code)folded;
}

/*
 * Tells whether two characters are the same, ignoring case when asked.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (REG_ICASE: the case of a
 * letter does not matter in the match).
 */
int
__zed_rx_same(zed_rx_code left, zed_rx_code right, int icase)
{
	zed_rx_code left_folded;
	zed_rx_code right_folded;

	/* Equal characters are the same, with or without case. */
	if (left == right)
		return 1;

	/* Without REG_ICASE only equal characters are the same. */
	if (icase == 0)
		return 0;

	/* Compares the lower case forms. */
	left_folded = __zed_rx_fold_lower(left);
	right_folded = __zed_rx_fold_lower(right);
	if (left_folded == right_folded)
		return 1;

	/* Compares the upper case forms, for letters whose lower case forms differ. */
	left_folded = __zed_rx_fold_upper(left);
	right_folded = __zed_rx_fold_upper(right);
	if (left_folded == right_folded)
		return 1;

	/* The characters differ even when the case is ignored. */
	return 0;
}

/*
 * Tells whether a character belongs to a word.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3 (a word is letters, digits and
 * the underscore; the locale decides what a letter and a digit are).
 */
int
__zed_rx_is_word(zed_rx_code code)
{
	int fits;
	int alnum;

	/* The underscore belongs to a word in every locale. */
	if (code == (zed_rx_code)'_')
		return 1;

	/* A code that is no character, or that wint_t cannot hold, is no letter or digit. */
	fits = fits_wint(code);
	if (fits == 0)
		return 0;

	/* Asks the locale whether the character is a letter or a digit. */
	alnum = iswalnum((wint_t)code);
	if (alnum != 0)
		return 1;

	/* The character does not belong to a word. */
	return 0;
}

/*
 * Reads one character from a subject or a pattern.
 *
 * Procedure referenced: POSIX.1-2024 XSH mbrtowc (the conversion of a byte
 * sequence to a wide character from a conversion state the caller holds, and
 * the error for a sequence that begins no character or is cut short).
 */
size_t
__zed_rx_decode(const char *bytes, size_t available, zed_rx_code *code)
{
	mbstate_t state;
	wchar_t wide;
	size_t length;
	unsigned char first;

	/*
	 * An ASCII byte is its own character, so that the common case calls no
	 * conversion function.  This relies on every character set of this
	 * library having an ASCII byte that begins a character as a character of
	 * one byte.  A NUL byte is the code 0.
	 */
	first = (unsigned char)bytes[0];
	if (first < 0x80) {
		*code = (zed_rx_code)first;
		return 1;
	}

	/* Converts the bytes with a state of its own, which threads do not share. */
	memset(&state, 0, sizeof(state));
	wide = 0;
	length = mbrtowc(&wide, bytes, available, &state);

	/* A byte that begins no character, or a character cut short, becomes a code of its own. */
	if (length == (size_t)-1 ||
	    length == (size_t)-2 ||
	    length == 0 ||
	    length > available) {
		*code = ZED_RX_CODE_BAD | (zed_rx_code)first;
		return 1;
	}

	/* Stores the character as an unsigned code, whatever the width of wchar_t. */
	*code = (zed_rx_code)(unsigned long)wide;

	/* Succeeded: reports how many bytes the character took. */
	return length;
}

/*
 * Counts the words that hold count positions.
 */
static size_t
words_of(size_t count)
{
	size_t words;

	/* Divides without adding before the division, so a huge count cannot overflow. */
	words = count / BITS_PER_WORD;
	if (count % BITS_PER_WORD != 0)
		words++;

	/* Succeeded: the number of words. */
	return words;
}

/*
 * Gives the positions of low .. high that lie in one word, as a mask.
 */
static unsigned long
word_mask(size_t word_index, size_t low, size_t high)
{
	unsigned long mask;
	size_t last_bit;

	/* Starts with every position of the word. */
	mask = ALL_ONES;

	/* Drops the positions below low in the word that holds low. */
	if (word_index == low / BITS_PER_WORD)
		mask &= ALL_ONES << (low % BITS_PER_WORD);

	/* Drops the positions above high in the word that holds high. */
	if (word_index == high / BITS_PER_WORD) {
		last_bit = high % BITS_PER_WORD;
		if (last_bit + 1 < BITS_PER_WORD)
			mask &= (1UL << (last_bit + 1)) - 1UL;
	}

	/* Succeeded: the mask of the range in this word. */
	return mask;
}

/*
 * Finds the highest set bit of a word that is not 0.
 */
static size_t
highest_bit_of(unsigned long word)
{
	size_t bit;
	size_t step;

	/* Narrows the bit by halving the span until one bit is left. */
	bit = 0;
	step = BITS_PER_WORD / 2;
	while (step != 0) {
		if ((word >> step) != 0) {
			word >>= step;
			bit += step;
		}
		step /= 2;
	}

	/* Succeeded: the number of the highest set bit. */
	return bit;
}

/*
 * Finds the lowest set bit of a word that is not 0.
 */
static size_t
lowest_bit_of(unsigned long word)
{
	size_t bit;
	size_t step;

	/* Narrows the bit by halving the span until one bit is left. */
	bit = 0;
	step = BITS_PER_WORD / 2;
	while (step != 0) {
		if ((word & ((1UL << step) - 1UL)) == 0) {
			word >>= step;
			bit += step;
		}
		step /= 2;
	}

	/* Succeeded: the number of the lowest set bit. */
	return bit;
}

/*
 * Finds the highest or the lowest position in low .. high that is in one set,
 * or in both of two sets when right is not NULL.
 *
 * Words that hold nothing of the range are not read, and a word without a
 * wanted bit is passed over in one step.
 */
static int
bits_scan(const struct zed_rx_bits *left, const struct zed_rx_bits *right,
		size_t low, size_t high, int from_high, size_t *index)
{
	size_t first_word;
	size_t last_word;
	size_t i;
	unsigned long value;

	/* An empty set, or an empty range, holds nothing. */
	if (left->count == 0 || low > high || low >= left->count)
		return 0;

	/* Keeps the range inside the set. */
	if (high >= left->count)
		high = left->count - 1;

	/* Finds the first and the last word of the range. */
	first_word = low / BITS_PER_WORD;
	last_word = high / BITS_PER_WORD;

	/* Looks for the highest position, from the last word down. */
	if (from_high != 0) {
		for (i = last_word + 1; i > first_word; i--) {
			value = left->word[i - 1];
			if (right != NULL)
				value &= right->word[i - 1];
			value &= word_mask(i - 1, low, high);
			if (value != 0) {
				*index = (i - 1) * BITS_PER_WORD + highest_bit_of(value);
				return 1;
			}
		}

		/* Nothing of the range is in the set. */
		return 0;
	}

	/* Looks for the lowest position, from the first word up. */
	for (i = first_word; i <= last_word; i++) {
		value = left->word[i];
		if (right != NULL)
			value &= right->word[i];
		value &= word_mask(i, low, high);
		if (value != 0) {
			*index = i * BITS_PER_WORD + lowest_bit_of(value);
			return 1;
		}
	}

	/* Nothing of the range is in the set. */
	return 0;
}

/*
 * Tells whether a code is a character that wint_t holds unchanged.
 */
static int
fits_wint(zed_rx_code code)
{
	wint_t narrowed;

	/* A code above the largest character is a marker, not a character. */
	if (code > ZED_RX_CHAR_MAX)
		return 0;

	/* A code that changes on its way through wint_t does not fit (a 16 bit wint_t). */
	narrowed = (wint_t)code;
	if ((zed_rx_code)narrowed != code)
		return 0;

	/* The code is a character that wint_t holds. */
	return 1;
}

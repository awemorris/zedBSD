/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a bracket expression that match one character.
 */

#include "src/libc/regex/rx-set.h"

#include <stdint.h>
#include <stdlib.h>
#include <wchar.h>

/* The number of ranges or classes a set has room for before it first grows. */
#define SET_ROOM_FIRST 8U

/* Forward declarations of the static functions. */
static int range_compare(const void *left, const void *right);
static int set_holds(const struct zed_rx_set *set, zed_rx_code code);
static int ranges_hold(const struct zed_rx_set *set, zed_rx_code code);
static int classes_hold(const struct zed_rx_set *set, zed_rx_code code);

/*
 * Makes an empty set with the given flags.
 */
void
__zed_rx_set_init(struct zed_rx_set *set, unsigned flags)
{
	/* Starts with no ranges and no room for any. */
	set->range = NULL;
	set->range_count = 0;
	set->range_room = 0;

	/* Starts with no classes and no room for any. */
	set->klass = NULL;
	set->class_count = 0;
	set->class_room = 0;

	/* Records how the set matches. */
	set->flags = flags;
}

/*
 * Adds a range of codes to a set.
 *
 * The array of ranges doubles when it is full, so many additions cost a
 * number of copies that follows their count.
 */
int
__zed_rx_set_add_range(struct zed_rx_set *set, zed_rx_code low,
		zed_rx_code high)
{
	struct zed_rx_range *grown;
	size_t room;

	/* Makes room for one more range when the array is full. */
	if (set->range_count == set->range_room) {
		room = SET_ROOM_FIRST;
		if (set->range_room != 0) {
			if (set->range_room > SIZE_MAX / 2 / sizeof(struct zed_rx_range))
				return REG_ESPACE;
			room = set->range_room * 2;
		}

		grown = (struct zed_rx_range *)realloc(set->range, room * sizeof(struct zed_rx_range));
		if (grown == NULL)
			return REG_ESPACE;

		set->range = grown;
		set->range_room = room;
	}

	/* Stores the range after the others. */
	set->range[set->range_count].low = low;
	set->range[set->range_count].high = high;
	set->range_count++;

	/* Succeeded: the range is in the set. */
	return REG_OK;
}

/*
 * Adds a character class to a set.
 */
int
__zed_rx_set_add_class(struct zed_rx_set *set, wctype_t klass)
{
	wctype_t *grown;
	size_t room;

	/* Makes room for one more class when the array is full. */
	if (set->class_count == set->class_room) {
		room = SET_ROOM_FIRST;
		if (set->class_room != 0) {
			if (set->class_room > SIZE_MAX / 2 / sizeof(wctype_t))
				return REG_ESPACE;
			room = set->class_room * 2;
		}

		grown = (wctype_t *)realloc(set->klass, room * sizeof(wctype_t));
		if (grown == NULL)
			return REG_ESPACE;

		set->klass = grown;
		set->class_room = room;
	}

	/* Stores the class after the others. */
	set->klass[set->class_count] = klass;
	set->class_count++;

	/* Succeeded: the class is in the set. */
	return REG_OK;
}

/*
 * Sorts the ranges of a set and merges the ones that overlap or touch.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (a bracket expression matches
 * one character that is in the union of its ranges and classes).
 */
void
__zed_rx_set_finish(struct zed_rx_set *set)
{
	size_t kept;
	size_t i;

	/* A set of at most one range is already sorted and merged. */
	if (set->range_count < 2)
		return;

	/* Orders the ranges by their low end. */
	qsort(set->range, set->range_count, sizeof(struct zed_rx_range), range_compare);

	/*
	 * Folds each range into the last one kept when it overlaps it or begins
	 * right after its end.  A range whose low end is not above the kept end
	 * is checked first, so the end plus one is only formed when it cannot
	 * overflow.
	 */
	kept = 0;
	for (i = 1; i < set->range_count; i++) {
		if (set->range[i].low <= set->range[kept].high ||
		    set->range[i].low - set->range[kept].high == 1U) {
			if (set->range[i].high > set->range[kept].high)
				set->range[kept].high = set->range[i].high;
		} else {
			kept++;
			set->range[kept] = set->range[i];
		}
	}

	/* Forgets the ranges that were folded into others. */
	set->range_count = kept + 1;
}

/*
 * Tells whether a character matches a set.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 and XSH regcomp (a non-matching
 * list with REG_NEWLINE does not match a newline; REG_ICASE compares without
 * regard to case).
 */
int
__zed_rx_set_has(const struct zed_rx_set *set, zed_rx_code code)
{
	zed_rx_code other;
	int found;

	/* A marker, or a code above the largest character, matches nothing, even a negated set. */
	if (code > ZED_RX_CHAR_MAX)
		return 0;

	/* A newline never matches when the set is told to refuse it. */
	if ((set->flags & ZED_RX_SET_NO_NEWLINE) != 0 && code == (zed_rx_code)'\n')
		return 0;

	/* Looks for the character itself. */
	found = set_holds(set, code);

	/* Looks for its lower case and upper case forms when case is ignored. */
	if (found == 0 && (set->flags & ZED_RX_SET_ICASE) != 0) {
		other = __zed_rx_fold_lower(code);
		if (other != code)
			found = set_holds(set, other);
		if (found == 0) {
			other = __zed_rx_fold_upper(code);
			if (other != code)
				found = set_holds(set, other);
		}
	}

	/* A negated set matches what the ranges and classes do not. */
	if ((set->flags & ZED_RX_SET_NEGATED) != 0) {
		if (found != 0)
			return 0;
		return 1;
	}

	/* Succeeded: reports whether the ranges or classes held the character. */
	return found;
}

/*
 * Frees the ranges and classes of a set.
 */
void
__zed_rx_set_free(struct zed_rx_set *set)
{
	/* Gives the arrays back. */
	free(set->range);
	free(set->klass);

	/* Leaves the set empty so that a second free does nothing. */
	set->range = NULL;
	set->range_count = 0;
	set->range_room = 0;
	set->klass = NULL;
	set->class_count = 0;
	set->class_room = 0;
}

/*
 * Orders two ranges by their low end, for qsort.
 */
static int
range_compare(const void *left, const void *right)
{
	const struct zed_rx_range *first;
	const struct zed_rx_range *second;

	/* Reads the two ranges. */
	first = (const struct zed_rx_range *)left;
	second = (const struct zed_rx_range *)right;

	/* Compares without subtracting, which overflows for the large codes. */
	if (first->low < second->low)
		return -1;
	if (first->low > second->low)
		return 1;

	/* Equal low ends keep no particular order. */
	return 0;
}

/*
 * Tells whether the ranges or the classes of a set hold a code.
 */
static int
set_holds(const struct zed_rx_set *set, zed_rx_code code)
{
	int found;

	/* Looks in the ranges. */
	found = ranges_hold(set, code);
	if (found != 0)
		return 1;

	/* Looks in the classes. */
	found = classes_hold(set, code);
	if (found != 0)
		return 1;

	/* Neither holds the code. */
	return 0;
}

/*
 * Tells whether a range of a finished set holds a code, by halving the search.
 */
static int
ranges_hold(const struct zed_rx_set *set, zed_rx_code code)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Narrows the ranges that may hold the code until none are left. */
	low = 0;
	high = set->range_count;
	while (low < high) {
		middle = low + (high - low) / 2;
		if (code < set->range[middle].low) {
			high = middle;
		} else if (code > set->range[middle].high) {
			low = middle + 1;
		} else {
			return 1;
		}
	}

	/* No range holds the code. */
	return 0;
}

/*
 * Tells whether a class of a set holds a code.
 */
static int
classes_hold(const struct zed_rx_set *set, zed_rx_code code)
{
	size_t i;
	wint_t narrowed;
	int member;

	/* A code that wint_t cannot hold is in no class. */
	narrowed = (wint_t)code;
	if ((zed_rx_code)narrowed != code)
		return 0;

	/* Asks the locale about each class in turn. */
	for (i = 0; i < set->class_count; i++) {
		member = iswctype(narrowed, set->klass[i]);
		if (member != 0)
			return 1;
	}

	/* No class holds the code. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Unicode normalization forms of UAX #15.  A text is decomposed code
 * point by code point (canonically for NFC and NFD, compatibly for NFKC and
 * NFKD), the combining marks are put in the order of their canonical
 * combining classes, and for NFC and NFKC the pairs that compose are put
 * back together.  The Hangul syllables are computed from their index; the
 * other decompositions come from the generated tables.
 */

#include "base/unicode-normalize.h"

#include <errno.h>
#include <stdlib.h>

/* An element of the list: the code point in the low 21 bits and its combining class in the top 8. */
#define NORMAL_POINT_MASK	0x001FFFFFU
#define NORMAL_CLASS_SHIFT	24U

/* A run of marks longer than this is sorted by counting, a shorter one by insertion. */
#define NORMAL_INSERTION_MAX	32U

/* The number of combining classes. */
#define NORMAL_CLASSES		256U

/* The capacity a list starts with. */
#define NORMAL_CAPACITY_MIN	64U

/* The Hangul syllables and the letters (jamo) they are made of. */
#define NORMAL_S_BASE		0xAC00U
#define NORMAL_L_BASE		0x1100U
#define NORMAL_V_BASE		0x1161U
#define NORMAL_T_BASE		0x11A7U
#define NORMAL_L_COUNT		19U
#define NORMAL_V_COUNT		21U
#define NORMAL_T_COUNT		28U
#define NORMAL_N_COUNT		(NORMAL_V_COUNT * NORMAL_T_COUNT)
#define NORMAL_S_COUNT		(NORMAL_L_COUNT * NORMAL_N_COUNT)

/* No starter has been seen yet. */
#define NORMAL_NO_STARTER	((size_t)-1)

/*
 * The code points of a text while it is normalized, in order.  It belongs to
 * one call of wb_normalize.
 */
struct normal_list {
	uint32_t *items;
	size_t length;
	size_t capacity;
};

static int normal_append(struct normal_list *list, uint32_t code_point);
static int normal_decompose(struct normal_list *list, uint32_t code_point, int compatibility);
static const struct wb_normal_entry *normal_find_entry(uint32_t code_point, int compatibility);
static int normal_reorder(struct normal_list *list);
static void normal_sort_by_insertion(uint32_t *items, size_t count);
static int normal_sort_by_counting(uint32_t *items, size_t count);
static void normal_compose(struct normal_list *list);
static int normal_compose_pair(uint32_t first, uint32_t second, uint32_t *composed);

/*
 * Appends the normalization of a text to a list of units.
 *
 * Returns 0 or ENOMEM.
 */
int
wb_normalize(
	const uint16_t *units,
	size_t length,
	enum wb_normal_form form,
	struct wb_units *out)
{
	struct normal_list list;
	uint32_t code_point;
	size_t offset;
	size_t used;
	size_t index;
	int compatibility;
	int composes;
	int status;

	/* The compatibility forms decompose more, the composed forms put pairs back. */
	compatibility = 0;
	if (form == WB_NFKC || form == WB_NFKD)
		compatibility = 1;
	composes = 0;
	if (form == WB_NFC || form == WB_NFKC)
		composes = 1;

	/* Decomposes each code point (a lone surrogate is itself). */
	list.items = NULL;
	list.length = 0;
	list.capacity = 0;
	status = 0;
	for (offset = 0; status == 0 && offset < length; offset += used) {
		used = wb_utf16_decode(units + offset, length - offset, &code_point);
		status = normal_decompose(&list, code_point, compatibility);
	}

	/* Puts the marks in the canonical order. */
	if (status == 0)
		status = normal_reorder(&list);

	/* Composes the pairs for the composed forms. */
	if (status == 0 && composes)
		normal_compose(&list);

	/* Writes the code points as units. */
	for (index = 0; status == 0 && index < list.length; index++)
		status = wb_units_append_code_point(out, list.items[index] & NORMAL_POINT_MASK);

	/* The list is done with. */
	free(list.items);
	if (status != 0)
		return status;

	/* Succeeded: the normalized text is at the end of out. */
	return 0;
}

/*
 * Tells whether a text is surely in a form already, from its characters'
 * values alone.
 *
 * Returns 1 when it is, 0 when it has to be looked at.
 */
int
wb_normal_quick(
	const uint16_t *units,
	size_t length,
	enum wb_normal_form form)
{
	uint16_t limit;
	size_t index;

	/* Below these values no character changes in the form. */
	limit = 0xA0U;
	if (form == WB_NFC)
		limit = 0x300U;
	if (form == WB_NFD)
		limit = 0xC0U;

	/* Any character at or above the limit needs a look. */
	for (index = 0; index < length; index++) {
		if (units[index] >= limit)
			return 0;
	}

	/* Every character is below it. */
	return 1;
}

/*
 * Reports the canonical combining class of a code point.
 *
 * Returns 0 for a starter.
 */
unsigned
wb_combining_class(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* No mark is below the first combining diacritics. */
	if (code_point < 0x300U)
		return 0;

	/* Searches the ranges of the table. */
	low = 0;
	high = wb_normal_classes_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < wb_normal_classes[middle].first) {
			high = middle;
		} else if (code_point > wb_normal_classes[middle].last) {
			low = middle + 1U;
		} else {
			return wb_normal_classes[middle].value;
		}
	}

	/* In no range: a starter. */
	return 0;
}

/* Appends a code point to the list with its combining class. */
static int
normal_append(
	struct normal_list *list,
	uint32_t code_point)
{
	uint32_t *items;
	size_t capacity;
	unsigned combining;

	/* Grows the storage when it is full, never past what a size can count. */
	if (list->length == list->capacity) {
		capacity = NORMAL_CAPACITY_MIN;
		if (list->capacity != 0) {
			if (list->capacity > (SIZE_MAX / sizeof(*items)) / 2U)
				return ENOMEM;
			capacity = list->capacity * 2U;
		}
		items = realloc(list->items, capacity * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		list->items = items;
		list->capacity = capacity;
	}

	/* The class rides with the code point so that reordering does not look it up again. */
	combining = wb_combining_class(code_point);
	list->items[list->length] = code_point | ((uint32_t)combining << NORMAL_CLASS_SHIFT);
	list->length++;

	/* Succeeded: the code point is at the end. */
	return 0;
}

/* Appends the full decomposition of a code point (the code point itself when it has none). */
static int
normal_decompose(
	struct normal_list *list,
	uint32_t code_point,
	int compatibility)
{
	const struct wb_normal_entry *entry;
	uint32_t syllable;
	uint32_t trailing;
	unsigned index;
	int status;

	/* A Hangul syllable is computed: a leading letter, a vowel and maybe a trailing letter. */
	if (code_point >= NORMAL_S_BASE && code_point < NORMAL_S_BASE + NORMAL_S_COUNT) {
		syllable = code_point - NORMAL_S_BASE;
		status = normal_append(list, NORMAL_L_BASE + syllable / NORMAL_N_COUNT);
		if (status != 0)
			return status;
		status = normal_append(list, NORMAL_V_BASE + (syllable % NORMAL_N_COUNT) / NORMAL_T_COUNT);
		if (status != 0)
			return status;
		trailing = syllable % NORMAL_T_COUNT;
		if (trailing == 0)
			return 0;
		status = normal_append(list, NORMAL_T_BASE + trailing);
		return status;
	}

	/* A code point with no decomposition is itself. */
	entry = normal_find_entry(code_point, compatibility);
	if (entry == NULL) {
		status = normal_append(list, code_point);
		return status;
	}

	/* The parts of the decomposition, which are already applied to the end. */
	for (index = 0; index < entry->count; index++) {
		status = normal_append(list, wb_normal_points[entry->offset + index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the parts are at the end. */
	return 0;
}

/* Finds the row of a code point's decomposition for a canonical or compatibility form, or NULL. */
static const struct wb_normal_entry *
normal_find_entry(
	uint32_t code_point,
	int compatibility)
{
	const struct wb_normal_entry *entry;
	size_t low;
	size_t high;
	size_t middle;

	/* Nothing below the first letter with an accent or a compatibility sign decomposes. */
	if (code_point < 0xA0U)
		return NULL;

	/* Searches for the first row of the code point. */
	low = 0;
	high = wb_normal_entries_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (wb_normal_entries[middle].code_point < code_point) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* No row. */
	if (low == wb_normal_entries_count || wb_normal_entries[low].code_point != code_point)
		return NULL;

	/* The canonical row comes first; a compatibility form prefers the compatibility row after it. */
	entry = &wb_normal_entries[low];
	if (compatibility) {
		if (low + 1U < wb_normal_entries_count && wb_normal_entries[low + 1U].code_point == code_point)
			entry = &wb_normal_entries[low + 1U];
		return entry;
	}

	/* A canonical form does not use a compatibility row. */
	if (entry->compatibility != 0)
		return NULL;

	/* Succeeded: the canonical row. */
	return entry;
}

/* Sorts each run of marks by combining class, keeping the order of equal classes. */
static int
normal_reorder(
	struct normal_list *list)
{
	size_t start;
	size_t end;
	int status;

	/* Each run of elements whose class is not 0. */
	start = 0;
	while (start < list->length) {
		if ((list->items[start] >> NORMAL_CLASS_SHIFT) == 0U) {
			start++;
			continue;
		}

		/* The run ends at the next starter. */
		for (end = start + 1U; end < list->length; end++) {
			if ((list->items[end] >> NORMAL_CLASS_SHIFT) == 0U)
				break;
		}

		/* A short run by insertion, a long one by counting (so that marks alone do not take quadratic time). */
		if (end - start <= NORMAL_INSERTION_MAX) {
			normal_sort_by_insertion(list->items + start, end - start);
		} else {
			status = normal_sort_by_counting(list->items + start, end - start);
			if (status != 0)
				return status;
		}

		/* Goes on after the run. */
		start = end;
	}

	/* Succeeded: every run is in order. */
	return 0;
}

/* Sorts a short run by class, keeping the order of equal classes. */
static void
normal_sort_by_insertion(
	uint32_t *items,
	size_t count)
{
	uint32_t item;
	size_t index;
	size_t position;

	/* Moves each element back past those of a higher class. */
	for (index = 1; index < count; index++) {
		item = items[index];
		for (position = index; position > 0; position--) {
			if ((items[position - 1U] >> NORMAL_CLASS_SHIFT) <= (item >> NORMAL_CLASS_SHIFT))
				break;
			items[position] = items[position - 1U];
		}
		items[position] = item;
	}
}

/* Sorts a long run by class with a count of each class, keeping the order of equal classes. */
static int
normal_sort_by_counting(
	uint32_t *items,
	size_t count)
{
	size_t places[NORMAL_CLASSES];
	uint32_t *copy;
	size_t total;
	size_t seen;
	size_t index;
	unsigned value;

	/* A copy to read from while the run is written (count is within the list, so the size does not overflow). */
	copy = malloc(count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;

	/* How many of each class there are. */
	for (value = 0; value < NORMAL_CLASSES; value++)
		places[value] = 0;
	for (index = 0; index < count; index++) {
		copy[index] = items[index];
		places[items[index] >> NORMAL_CLASS_SHIFT]++;
	}

	/* Where each class begins. */
	total = 0;
	for (value = 0; value < NORMAL_CLASSES; value++) {
		seen = places[value];
		places[value] = total;
		total += seen;
	}

	/* Writes the elements at their places, in the order they were in. */
	for (index = 0; index < count; index++) {
		value = copy[index] >> NORMAL_CLASS_SHIFT;
		items[places[value]] = copy[index];
		places[value]++;
	}

	/* Succeeded: the run is in order. */
	free(copy);
	return 0;
}

/* Puts the pairs that compose back together, where no mark between blocks them. */
static void
normal_compose(
	struct normal_list *list)
{
	uint32_t item;
	uint32_t composed;
	size_t starter;
	size_t kept;
	size_t index;
	unsigned combining;
	unsigned last;
	int reaches;
	int found;

	/* Keeps the elements that are not composed away at the front of the list. */
	starter = NORMAL_NO_STARTER;
	last = 0;
	kept = 0;
	for (index = 0; index < list->length; index++) {
		item = list->items[index];
		combining = item >> NORMAL_CLASS_SHIFT;

		/*
		 * The character reaches the last starter when nothing kept lies
		 * between them, or only marks of a lower class do.
		 */
		reaches = 0;
		if (starter != NORMAL_NO_STARTER) {
			if (last < combining)
				reaches = 1;
			if (last == 0 && kept == starter + 1U)
				reaches = 1;
		}

		/* A pair that composes takes the starter's place and drops the character. */
		if (reaches) {
			found = normal_compose_pair(list->items[starter] & NORMAL_POINT_MASK, item & NORMAL_POINT_MASK, &composed);
			if (found) {
				list->items[starter] = composed;
				continue;
			}
		}

		/* The character is kept: a starter begins afresh, a mark may block. */
		if (combining == 0) {
			starter = kept;
			last = 0;
		} else {
			last = combining;
		}
		list->items[kept] = item;
		kept++;
	}

	/* What was composed away is gone. */
	list->length = kept;
}

/* Finds the character a pair composes to (its class is 0); reports whether there is one. */
static int
normal_compose_pair(
	uint32_t first,
	uint32_t second,
	uint32_t *composed)
{
	const struct wb_normal_pair *pair;
	uint32_t index;
	size_t low;
	size_t high;
	size_t middle;

	/* A leading and a vowel letter make a syllable without a trailing letter. */
	if (first >= NORMAL_L_BASE && first < NORMAL_L_BASE + NORMAL_L_COUNT &&
	    second >= NORMAL_V_BASE && second < NORMAL_V_BASE + NORMAL_V_COUNT) {
		*composed = NORMAL_S_BASE + ((first - NORMAL_L_BASE) * NORMAL_V_COUNT + (second - NORMAL_V_BASE)) * NORMAL_T_COUNT;
		return 1;
	}

	/* Such a syllable and a trailing letter make the whole syllable. */
	if (first >= NORMAL_S_BASE && first < NORMAL_S_BASE + NORMAL_S_COUNT &&
	    second > NORMAL_T_BASE && second < NORMAL_T_BASE + NORMAL_T_COUNT) {
		index = first - NORMAL_S_BASE;
		if (index % NORMAL_T_COUNT == 0) {
			*composed = first + (second - NORMAL_T_BASE);
			return 1;
		}
	}

	/* Any other pair from the table, sorted by the first and then the second. */
	low = 0;
	high = wb_normal_pairs_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		pair = &wb_normal_pairs[middle];
		if (pair->first < first || (pair->first == first && pair->second < second)) {
			low = middle + 1U;
		} else if (pair->first == first && pair->second == second) {
			*composed = pair->composed;
			return 1;
		} else {
			high = middle;
		}
	}

	/* No composition. */
	return 0;
}

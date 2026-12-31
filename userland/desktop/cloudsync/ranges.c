/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sorted disjoint range list for 64 KiB local file units (ranges.h).
 *
 * Intervals are half-open [first, last) and kept strictly ordered and
 * non-touching.  Serialization caps persisted intervals to the 256 longest
 * runs without ever bridging gaps between kept runs.
 */

#include "userland/desktop/cloudsync/ranges.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "userland/desktop/mediastorage/json.h"

#define RANGES_STORE_MAX 256U

/*
 * Candidate interval index and length used to select the 256 longest runs.
 */
struct range_pick {
	uint32_t index;
	uint64_t span;
};

static int ranges_parse_u64(const struct mj_value *node, uint64_t *out);
static struct mj_value *ranges_make_u64(uint64_t number);
static int ranges_compare_span_desc(const void *a, const void *b);
static int ranges_compare_index_asc(const void *a, const void *b);

/*
 * Adds a half-open unit interval [first, last), merging any touching or
 * overlapping entries.
 */
int
cl_ranges_add(
	struct cl_ranges *ranges,
	uint64_t first,
	uint64_t last)
{
	uint32_t lo;
	uint32_t hi;
	uint32_t move_count;
	void *grown;

	/* Rejects missing range state and ignores empty or inverted intervals. */
	if (ranges == NULL)
		return EINVAL;
	if (first >= last)
		return 0;

	/* Finds the first existing interval that reaches or passes first. */
	lo = 0U;
	while (lo < ranges->count && ranges->list[lo].last < first)
		lo++;

	/* Finds the end of existing intervals that touch or overlap [first, last]. */
	hi = lo;
	while (hi < ranges->count && ranges->list[hi].first <= last)
		hi++;

	/* Merges all touching or overlapping intervals in place when any exist. */
	if (lo < hi) {
		if (ranges->list[lo].first < first)
			first = ranges->list[lo].first;
		if (ranges->list[hi - 1U].last > last)
			last = ranges->list[hi - 1U].last;
		ranges->list[lo].first = first;
		ranges->list[lo].last = last;
		if (hi > lo + 1U) {
			move_count = ranges->count - hi;
			if (move_count > 0U) {
				memmove(&ranges->list[lo + 1U],
					&ranges->list[hi],
					(size_t)move_count * sizeof(ranges->list[0]));
			}
			ranges->count -= hi - lo - 1U;
		}
		return 0;
	}

	/* Guards against range array count overflow before growing storage. */
	if (ranges->count == UINT32_MAX)
		return ENOMEM;
	grown = realloc(ranges->list, ((size_t)ranges->count + 1U) * sizeof(ranges->list[0]));
	if (grown == NULL)
		return ENOMEM;
	ranges->list = grown;

	/* Opens a slot at lo and inserts the disjoint interval. */
	move_count = ranges->count - lo;
	if (move_count > 0U) {
		memmove(&ranges->list[lo + 1U],
			&ranges->list[lo],
			(size_t)move_count * sizeof(ranges->list[0]));
	}
	ranges->list[lo].first = first;
	ranges->list[lo].last = last;
	ranges->count++;

	/* Succeeded: the interval list remains sorted and non-touching. */
	return 0;
}

/*
 * Finds the first missing interval within [from, units) and stores it in
 * *first and *last.
 */
int
cl_ranges_missing(
	const struct cl_ranges *ranges,
	uint64_t from,
	uint64_t units,
	uint64_t *first,
	uint64_t *last)
{
	uint64_t cursor;
	uint32_t index;

	/* Rejects invalid output arguments. */
	if (ranges == NULL || first == NULL || last == NULL)
		return EINVAL;

	/* Reports no missing range when the search starts at or past the end. */
	if (from >= units)
		return ENOENT;

	/* Advances cursor across covered units until the first gap appears. */
	cursor = from;
	for (index = 0U; index < ranges->count; index++) {
		if (ranges->list[index].last <= cursor)
			continue;
		if (ranges->list[index].first > cursor) {
			*first = cursor;
			if (ranges->list[index].first < units)
				*last = ranges->list[index].first;
			else
				*last = units;
			return 0;
		}
		cursor = ranges->list[index].last;
		if (cursor >= units)
			return ENOENT;
	}

	/* Reports the trailing uncovered span up to units. */
	*first = cursor;
	*last = units;
	return 0;
}

/*
 * Counts the total number of units covered by all stored intervals.
 */
uint64_t
cl_ranges_units(
	const struct cl_ranges *ranges)
{
	uint64_t total;
	uint32_t index;

	/* Sums each disjoint interval length. */
	if (ranges == NULL)
		return 0ULL;
	total = 0ULL;
	for (index = 0U; index < ranges->count; index++)
		total += ranges->list[index].last - ranges->list[index].first;

	/* Succeeded: returns the covered unit count. */
	return total;
}

/*
 * Serializes ranges as JSON null when whole is set, or an array of the 256
 * longest [first, last] pairs in ascending order.
 */
int
cl_ranges_store(
	const struct cl_ranges *ranges,
	struct mj_value **json)
{
	struct mj_value *root;
	struct mj_value *pair;
	struct mj_value *num_first;
	struct mj_value *num_last;
	struct range_pick *picks;
	uint32_t emit_count;
	uint32_t index;
	uint32_t pick_index;

	/* Rejects missing input or output pointers. */
	if (ranges == NULL || json == NULL)
		return EINVAL;
	*json = NULL;

	/* Encodes a hash-verified whole file as JSON null. */
	if (ranges->whole != 0U) {
		root = mj_new(MJ_LITERAL);
		if (root == NULL)
			return ENOMEM;
		root->text = strdup("null");
		if (root->text == NULL) {
			mj_free(root);
			return ENOMEM;
		}
		*json = root;
		return 0;
	}

	/* Allocates the outer JSON array of [first, last] pairs. */
	root = mj_new(MJ_ARRAY);
	if (root == NULL)
		return ENOMEM;

	/* Selects the 256 longest ranges without bridging any gaps when over limit. */
	picks = NULL;
	emit_count = ranges->count;
	if (ranges->count > RANGES_STORE_MAX) {
		picks = malloc((size_t)ranges->count * sizeof(*picks));
		if (picks == NULL) {
			mj_free(root);
			return ENOMEM;
		}
		for (index = 0U; index < ranges->count; index++) {
			picks[index].index = index;
			picks[index].span = ranges->list[index].last - ranges->list[index].first;
		}
		qsort(picks, (size_t)ranges->count, sizeof(*picks), ranges_compare_span_desc);
		emit_count = RANGES_STORE_MAX;
		qsort(picks, (size_t)emit_count, sizeof(*picks), ranges_compare_index_asc);
	}

	/* Emits each kept interval as a two-element JSON array in ascending order. */
	for (index = 0U; index < emit_count; index++) {
		pick_index = index;
		if (picks != NULL)
			pick_index = picks[index].index;
		pair = mj_new(MJ_ARRAY);
		if (pair == NULL) {
			free(picks);
			mj_free(root);
			return ENOMEM;
		}
		num_first = ranges_make_u64(ranges->list[pick_index].first);
		if (num_first == NULL) {
			mj_free(pair);
			free(picks);
			mj_free(root);
			return ENOMEM;
		}
		mj_append(pair, num_first);
		num_last = ranges_make_u64(ranges->list[pick_index].last);
		if (num_last == NULL) {
			mj_free(pair);
			free(picks);
			mj_free(root);
			return ENOMEM;
		}
		mj_append(pair, num_last);
		mj_append(root, pair);
	}

	/* Releases temporary selection array and publishes the JSON value. */
	free(picks);
	*json = root;
	return 0;
}

/*
 * Reads a persisted range array or whole-file null literal back into ranges,
 * rejecting out-of-order, overlapping, inverted, or out-of-bounds intervals.
 */
int
cl_ranges_read(
	struct mj_value *json,
	uint64_t units,
	struct cl_ranges *ranges)
{
	struct cl_ranges parsed;
	struct mj_value *entry;
	struct mj_value *c0;
	struct mj_value *c1;
	uint64_t first;
	uint64_t last;
	uint64_t prev_last;
	int error;
	int same;

	/* Rejects null arguments and prepares an empty parsed state. */
	if (ranges == NULL)
		return EINVAL;
	memset(&parsed, 0, sizeof(parsed));
	if (json == NULL)
		return EINVAL;

	/* Accepts JSON null as a complete file spanning all units. */
	if (json->type == MJ_LITERAL && json->text != NULL) {
		same = strcmp(json->text, "null");
		if (same == 0) {
			parsed.whole = 1U;
			if (units > 0ULL) {
				error = cl_ranges_add(&parsed, 0ULL, units);
				if (error != 0) {
					cl_ranges_clear(&parsed);
					return error;
				}
			}
			cl_ranges_clear(ranges);
			*ranges = parsed;
			return 0;
		}
		return EINVAL;
	}

	/* Rejects any non-array JSON representation when whole is not set. */
	if (json->type != MJ_ARRAY)
		return EINVAL;

	/* Validates each [first, last] pair in strictly increasing order. */
	prev_last = 0ULL;
	for (entry = json->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_ARRAY || entry->child == NULL || entry->child->next == NULL || entry->child->next->next != NULL) {
			cl_ranges_clear(&parsed);
			return EINVAL;
		}
		c0 = entry->child;
		c1 = c0->next;
		error = ranges_parse_u64(c0, &first);
		if (error != 0) {
			cl_ranges_clear(&parsed);
			return EINVAL;
		}
		error = ranges_parse_u64(c1, &last);
		if (error != 0) {
			cl_ranges_clear(&parsed);
			return EINVAL;
		}
		if (first >= last || last > units || first < prev_last) {
			cl_ranges_clear(&parsed);
			return EINVAL;
		}
		error = cl_ranges_add(&parsed, first, last);
		if (error != 0) {
			cl_ranges_clear(&parsed);
			return error;
		}
		prev_last = last;
	}

	/* Replaces the caller's range list atomically after full validation. */
	cl_ranges_clear(ranges);
	*ranges = parsed;
	return 0;
}

/*
 * Frees the heap storage owned by ranges and resets all fields to zero.
 */
void
cl_ranges_clear(
	struct cl_ranges *ranges)
{
	/* Allows clearing NULL safely. */
	if (ranges == NULL)
		return;
	free(ranges->list);
	ranges->list = NULL;
	ranges->count = 0U;
	ranges->whole = 0U;
}

/* Parses a non-negative base-10 integer from a JSON number node. */
static int
ranges_parse_u64(
	const struct mj_value *node,
	uint64_t *out)
{
	const char *cursor;
	uint64_t value;
	unsigned digit;

	/* Rejects non-number JSON nodes and empty text. */
	if (node == NULL || node->type != MJ_NUMBER || node->text == NULL || node->text[0] == '\0')
		return EINVAL;

	/* Decodes decimal digits while checking for uint64_t overflow. */
	value = 0ULL;
	for (cursor = node->text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		digit = (unsigned)(*cursor - '0');
		if (value > (UINT64_MAX - (uint64_t)digit) / 10ULL)
			return EINVAL;
		value = value * 10ULL + (uint64_t)digit;
	}

	/* Succeeded: returns the parsed unsigned integer. */
	*out = value;
	return 0;
}

/* Allocates a JSON number node formatted from an unsigned 64-bit integer. */
static struct mj_value *
ranges_make_u64(
	uint64_t number)
{
	struct mj_value *node;
	char buf[32];

	/* Allocates the scalar JSON node first. */
	node = mj_new(MJ_NUMBER);
	if (node == NULL)
		return NULL;
	snprintf(buf, sizeof(buf), "%llu", (unsigned long long)number);
	node->text = strdup(buf);
	if (node->text == NULL) {
		mj_free(node);
		return NULL;
	}

	/* Succeeded: caller owns the JSON number node. */
	return node;
}

/* Sorts candidate range picks by span descending, breaking ties by earlier index. */
static int
ranges_compare_span_desc(
	const void *a,
	const void *b)
{
	const struct range_pick *left;
	const struct range_pick *right;

	left = (const struct range_pick *)a;
	right = (const struct range_pick *)b;
	if (left->span > right->span)
		return -1;
	if (left->span < right->span)
		return 1;
	if (left->index < right->index)
		return -1;
	if (left->index > right->index)
		return 1;
	return 0;
}

/* Restores original ascending interval order among selected picks. */
static int
ranges_compare_index_asc(
	const void *a,
	const void *b)
{
	const struct range_pick *left;
	const struct range_pick *right;

	left = (const struct range_pick *)a;
	right = (const struct range_pick *)b;
	if (left->index < right->index)
		return -1;
	if (left->index > right->index)
		return 1;
	return 0;
}

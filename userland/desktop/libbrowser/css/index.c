/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rule index of a style sheet (ws074-p068): every selector of the
 * sheet filed under the most telling simple selector of its rightmost
 * compound (an id, else a class, else a type, else an attribute's name,
 * else :root), so that an element is matched only against the selectors
 * that could match it.  A sheet of a
 * megabyte has tens of thousands of selectors; an element with an id, a
 * few classes and a tag reaches a few dozen of them.
 *
 * The keys are atoms of the heap, compared by address.  The index lives
 * in the sheet's arena and is built once, when the sheet is parsed.
 */

#include "css/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of key a selector is filed under, in the order the build sorts them. */
enum index_kind {
	INDEX_KIND_ID,
	INDEX_KIND_CLASS,
	INDEX_KIND_TAG,
	INDEX_KIND_ATTRIBUTE,
	INDEX_KIND_ROOT,
	INDEX_KIND_UNIVERSAL,
	INDEX_KIND_NONE
};

/*
 * One selector on its way into the index: the kind and key it is filed
 * under and the rule and selector it names.
 */
struct index_item {
	int kind;
	struct vm_string *key;
	uint32_t rule;
	uint32_t selector;
};

static const struct css_selector *index_only_argument(const struct css_simple *simple);
static int index_kind_of(const struct css_selector *selector, struct vm_string **key);
static struct vm_string *index_own_attribute(const struct css_selector *selector);
static void index_ancestors_add(const struct css_selector *selector, int above, uint32_t *hashes, size_t *found);
static void index_ancestors(const struct css_selector *selector, uint32_t *hashes);
static int index_item_compare(const void *left, const void *right);
static int index_table_make(struct wb_arena *arena, struct css_index_table *table, size_t keys);
static void index_table_insert(struct css_index_table *table, struct vm_string *key, uint32_t start, uint32_t count);
static size_t index_slot(const struct css_index_table *table, const struct vm_string *key);
static size_t index_count_keys(const struct index_item *items, size_t count, int kind);
static void index_features_selector(const struct css_selector *selector, unsigned *features);
static unsigned index_features(const struct css_sheet *sheet);
static int index_has_build(struct css_sheet *sheet);
static int index_has_selector(struct css_sheet *sheet, struct wb_vector *list, const struct css_selector *selector, int special, int subject, const struct css_compound *outer, unsigned *features);
static int index_has_make(struct css_sheet *sheet, struct wb_vector *list, const struct css_compound *anchor, const struct css_compound *outer, const struct css_simple *has, int alone, int subject, unsigned *features);
static int index_has_arguments(const struct css_selector *selector, int in_pseudo, unsigned *flags, struct wb_vector *names);
static int index_has_name(struct wb_vector *names, int kind, struct vm_string *name);
static void index_positions_build(struct css_sheet *sheet);
static int index_pseudo_reads_state(int pseudo);
static int index_test_compare(const void *left, const void *right);
static size_t index_test_names(const struct css_name_test *tests, size_t start, size_t end);
static int index_positions_selector(struct wb_vector *list, struct wb_vector *tests, const struct css_selector *selector, unsigned outer, const struct css_compound *outer_compound, struct vm_string *subject);
static unsigned index_user_names(const struct css_selector *selector, int in_has, unsigned *has_states, unsigned *nth_states);
static uint64_t index_nth_reads(const struct css_selector *selector, int inside);
static void index_user_build(struct css_sheet *sheet);
static struct vm_string *index_compound_key(const struct css_compound *compound);
static struct vm_string *index_subject_key(const struct css_selector *selector);

/*
 * Builds the rule index of a parsed sheet in its arena.
 */
int
css_index_build(
	struct css_sheet *sheet)
{
	struct css_rule_index *index;
	struct index_item *items;
	struct index_item item;
	struct vm_string *own;
	struct wb_vector list;
	const struct css_rule *rule;
	size_t rule_number;
	size_t selector_number;
	size_t start;
	size_t position;
	size_t id_keys;
	size_t class_keys;
	size_t tag_keys;
	size_t attribute_keys;
	int error;

	/* What the selectors look at, once for the sheet (an engine adds it up for the sheets it has). */
	sheet->features = index_features(sheet);

	/* The states of the user's doings the selectors name (index_has_build leaves a sheet without :has() early). */
	index_user_build(sheet);

	/* The :has() that can be traced, which adds to the features when one cannot be. */
	error = index_has_build(sheet);
	if (error != 0)
		return error;

	/* The positions of its classes, ids, attributes and the pseudo-classes that read them (without the memory for them, such a change restyles the whole subtree). */
	index_positions_build(sheet);

	/* Files every selector of every rule under its key. */
	index = &sheet->index;
	memset(index, 0, sizeof(*index));
	wb_vector_init(&list, sizeof(struct index_item));
	for (rule_number = 0; rule_number < sheet->rule_count; rule_number++) {
		rule = &sheet->rules[rule_number];
		for (selector_number = 0; selector_number < rule->selector_count; selector_number++) {
			item.kind = index_kind_of(&rule->selectors[selector_number], &item.key);
			item.rule = (uint32_t)rule_number;
			item.selector = (uint32_t)selector_number;

			/* An attribute of the page's own tells more than a type: few of the elements of a type have it. */
			if (item.kind == INDEX_KIND_TAG) {
				own = index_own_attribute(&rule->selectors[selector_number]);
				if (own != NULL) {
					item.kind = INDEX_KIND_ATTRIBUTE;
					item.key = own;
				}
			}

			/* A selector that can never match is left out. */
			if (item.kind == INDEX_KIND_NONE)
				continue;

			/* Keeps the item. */
			error = wb_vector_push(&list, &item);
			if (error != 0) {
				wb_vector_release(&list);
				return ENOMEM;
			}
		}
	}

	/* An empty sheet has an empty index. */
	if (list.count == 0) {
		wb_vector_release(&list);
		return 0;
	}

	/* Groups the items by kind and key, each group in rule order. */
	items = list.items;
	qsort(items, list.count, sizeof(*items), index_item_compare);

	/* The entries, in the grouped order. */
	index->entries = wb_arena_alloc(&sheet->arena, list.count * sizeof(struct css_index_entry));
	if (index->entries == NULL) {
		wb_vector_release(&list);
		return ENOMEM;
	}

	/* Copies the rule and selector of each item, with the names its ancestors must have. */
	for (position = 0; position < list.count; position++) {
		index->entries[position].rule = items[position].rule;
		index->entries[position].selector = items[position].selector;
		index_ancestors(&sheet->rules[items[position].rule].selectors[items[position].selector], index->entries[position].ancestors);
	}

	/* The index holds every item. */
	index->entry_count = list.count;

	/* Counts the distinct keys of each kind. */
	id_keys = index_count_keys(items, list.count, INDEX_KIND_ID);
	class_keys = index_count_keys(items, list.count, INDEX_KIND_CLASS);
	tag_keys = index_count_keys(items, list.count, INDEX_KIND_TAG);
	attribute_keys = index_count_keys(items, list.count, INDEX_KIND_ATTRIBUTE);

	/* The four tables, sized for their keys. */
	error = index_table_make(&sheet->arena, &index->ids, id_keys);
	if (error == 0)
		error = index_table_make(&sheet->arena, &index->classes, class_keys);
	if (error == 0)
		error = index_table_make(&sheet->arena, &index->tags, tag_keys);
	if (error == 0)
		error = index_table_make(&sheet->arena, &index->attributes, attribute_keys);
	if (error != 0) {
		wb_vector_release(&list);
		return error;
	}

	/* Files each group of entries under its key; those of the root and the universal ones are one run each. */
	start = 0;
	while (start < list.count) {
		position = start;
		while (position < list.count &&
		    items[position].kind == items[start].kind &&
		    items[position].key == items[start].key)
			position++;

		/* The group's kind picks the table it goes into. */
		switch (items[start].kind) {
		case INDEX_KIND_ID:
			index_table_insert(&index->ids, items[start].key, (uint32_t)start, (uint32_t)(position - start));
			break;
		case INDEX_KIND_CLASS:
			index_table_insert(&index->classes, items[start].key, (uint32_t)start, (uint32_t)(position - start));
			break;
		case INDEX_KIND_TAG:
			index_table_insert(&index->tags, items[start].key, (uint32_t)start, (uint32_t)(position - start));
			break;
		case INDEX_KIND_ATTRIBUTE:
			index_table_insert(&index->attributes, items[start].key, (uint32_t)start, (uint32_t)(position - start));
			break;
		case INDEX_KIND_ROOT:
			index->root_start = (uint32_t)start;
			index->root_count = (uint32_t)(position - start);
			break;
		default:
			index->universal_start = (uint32_t)start;
			index->universal_count = (uint32_t)(position - start);
			break;
		}

		/* On to the next group. */
		start = position;
	}

	/* The items are no longer needed. */
	wb_vector_release(&list);

	/* Succeeded: the sheet's selectors are indexed. */
	return 0;
}

/*
 * Finds the run of entries filed under a key in one of the index's
 * tables; NULL when no selector is filed under it.
 */
const struct css_index_bucket *
css_index_find(
	const struct css_index_table *table,
	const struct vm_string *key)
{
	const struct css_index_bucket *bucket;
	size_t slot;

	/* A table without slots holds nothing, and neither does a missing key. */
	if (table->capacity == 0)
		return NULL;
	if (key == NULL)
		return NULL;

	/* The slot the key probes to: the key's own, or the empty one where probing stopped. */
	slot = index_slot(table, key);
	bucket = &table->slots[slot];
	if (bucket->key == NULL)
		return NULL;

	/* Succeeded: the key's run of entries. */
	return bucket;
}

/*
 * Hashes a name (an atom) for the cascade's ancestor filter: 28 bits, two
 * counters of 14 bits each, and the top bit set so that no hash is 0.
 */
uint32_t
css_index_name_hash(
	const struct vm_string *name)
{
	uint64_t bits;

	/* The atom's address stands for the name. */
	bits = ((uint64_t)(uintptr_t)name >> 4) * 0x9e3779b97f4a7c15ULL;
	return (uint32_t)(bits >> 36) | 0x80000000U;
}

/*
 * Hashes the name of an attribute (an atom) with its value for the cascade's
 * ancestor filter, as css_index_name_hash; the value's ASCII case is left out,
 * which some selectors do not look at.  Reports 0 for a value longer than
 * CSS_INDEX_VALUE_MAX.
 */
uint32_t
css_index_value_hash(
	const struct vm_string *name,
	const struct vm_string *value)
{
	uint64_t bits;
	size_t index;
	uint16_t unit;

	/* A long value is not told apart. */
	if (value->length > CSS_INDEX_VALUE_MAX)
		return 0U;

	/* The name's address, then each character. */
	bits = ((uint64_t)(uintptr_t)name >> 4) + 1U;
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		bits = (bits ^ unit) * 0x100000001b3ULL;
	}
	bits = (bits ^ (bits >> 29)) * 0x9e3779b97f4a7c15ULL;
	return (uint32_t)(bits >> 36) | 0x80000000U;
}

/*
 * Tells the state of the user's doings (DOM_USER_*) a pseudo-class asks of an element.
 *
 * Reports 0 for a pseudo-class that asks none.
 */
unsigned
css_index_user_state(
	int pseudo)
{
	/* The pseudo-classes of what the user is doing with an element. */
	switch (pseudo) {
	case CSS_PSEUDO_HOVER:
		return DOM_USER_HOVER;
	case CSS_PSEUDO_ACTIVE:
		return DOM_USER_ACTIVE;
	case CSS_PSEUDO_FOCUS:
		return DOM_USER_FOCUS;
	case CSS_PSEUDO_FOCUS_VISIBLE:
		return DOM_USER_FOCUS_VISIBLE;
	case CSS_PSEUDO_FOCUS_WITHIN:
		return DOM_USER_FOCUS_WITHIN;
	default:
		break;
	}

	/* Any other asks none. */
	return 0U;
}

/*
 * Tells the states of the user's doings (DOM_USER_*) a script's selector
 * list asks, in the arguments of its pseudo-classes too.
 */
unsigned
css_query_user_states(
	const struct css_query *query)
{
	unsigned states;
	unsigned in_has;
	unsigned in_nth;
	size_t index;

	/* Each selector of the list (where the states are named does not matter here). */
	states = 0U;
	in_has = 0U;
	in_nth = 0U;
	for (index = 0; index < query->count; index++)
		states |= index_user_names(&query->selectors[index], 0, &in_has, &in_nth);

	/* Succeeded: the states the list asks. */
	return states;
}

/*
 * Finds the ids, classes, types and attributes a selector asks of the element's
 * ancestors (index_ancestors_add), nearest first, up to
 * CSS_INDEX_ANCESTORS.  A selector that can reach other elements
 * (::part(), ::slotted(), :host, a view transition pseudo-element) gets
 * none; the other pseudo-elements (::first-line, ::first-letter,
 * ::details-content) belong to the element the cascade is styling, and
 * their ancestors are that element's.
 */
static void
index_ancestors(
	const struct css_selector *selector,
	uint32_t *hashes)
{
	size_t count;

	/* None, until one is found. */
	memset(hashes, 0, CSS_INDEX_ANCESTORS * sizeof(*hashes));
	count = 0;
	index_ancestors_add(selector, 0, hashes, &count);
}

/*
 * Adds the names a selector asks of the ancestors of the element the
 * cascade is styling: those of each compound joined to the compound on its
 * right by a descendant or child combinator.  Such a compound matches an
 * ancestor of the element (a sibling the combinators on its right reach has
 * the element's parent).  The one argument of an :is() is matched against
 * the same element as its compound.  above says that the selector's last
 * compound is matched against an ancestor as well.
 */
static void
index_ancestors_add(
	const struct css_selector *selector,
	int above,
	uint32_t *hashes,
	size_t *found)
{
	const struct css_compound *compound;
	const struct css_selector *argument;
	const struct css_simple *simple;
	size_t position;
	size_t at;
	int kind;

	/* None, unless every compound is about the element and its ancestors. */
	for (at = 0; at < selector->count; at++) {
		compound = &selector->compounds[at];
		if (compound->pseudo_element >= CSS_PSEUDO_ELEMENT_VT_ROOT && compound->pseudo_element <= CSS_PSEUDO_ELEMENT_VT_NEW)
			return;
		for (position = 0; position < compound->count; position++) {
			simple = &compound->simples[position];
			if (simple->kind == CSS_SIMPLE_PART || simple->kind == CSS_SIMPLE_SLOTTED)
				return;
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS &&
			    (simple->pseudo == CSS_PSEUDO_HOST || simple->pseudo == CSS_PSEUDO_HOST_FN || simple->pseudo == CSS_PSEUDO_HOST_CONTEXT))
				return;
		}
	}

	/* The compounds from the last; the ancestors of a sibling are those of the element beside it. */
	for (at = selector->count; at-- > 0 && *found < CSS_INDEX_ANCESTORS;) {
		compound = &selector->compounds[at];
		for (position = 0; position < compound->count && *found < CSS_INDEX_ANCESTORS; position++) {
			simple = &compound->simples[position];

			/* A name asked of an ancestor. */
			kind = simple->kind;
			if (above && (kind == CSS_SIMPLE_ID || kind == CSS_SIMPLE_CLASS || kind == CSS_SIMPLE_TYPE || kind == CSS_SIMPLE_ATTRIBUTE) &&
			    simple->name != NULL) {
				hashes[*found] = 0U;
				if (kind == CSS_SIMPLE_ATTRIBUTE && simple->match == CSS_MATCH_EQUAL)
					hashes[*found] = css_index_value_hash(simple->name, simple->value);
				if (hashes[*found] == 0U)
					hashes[*found] = css_index_name_hash(simple->name);
				(*found)++;
			}

			/* What the one argument of an :is() asks of it and of its ancestors. */
			argument = index_only_argument(simple);
			if (argument != NULL)
				index_ancestors_add(argument, above, hashes, found);
		}

		/* The compound to the left of a descendant or child combinator is about an ancestor, and the one to the left of a + or ~ about a sibling of this one's element. */
		above = compound->combinator == CSS_COMBINATOR_DESCENDANT || compound->combinator == CSS_COMBINATOR_CHILD;
	}
}

/*
 * Finds the name of the first attribute a selector's rightmost compound
 * asks for itself that a page made up (data-*) or that tells a part of a
 * control (aria-*).
 *
 * Returns NULL when it asks for none.
 */
static struct vm_string *
index_own_attribute(
	const struct css_selector *selector)
{
	static const char *const prefixes[] = { "data-", "aria-" };
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t position;
	size_t length;
	size_t which;
	size_t index;

	/* Each attribute of the last compound, by how its name begins. */
	compound = &selector->compounds[selector->count - 1U];
	for (position = 0; position < compound->count; position++) {
		simple = &compound->simples[position];
		if (simple->kind != CSS_SIMPLE_ATTRIBUTE || simple->name == NULL)
			continue;
		for (which = 0; which < sizeof(prefixes) / sizeof(prefixes[0]); which++) {
			length = strlen(prefixes[which]);
			if (simple->name->length <= length)
				continue;
			for (index = 0; index < length; index++) {
				if (vm_string_at(simple->name, index) != (uint16_t)prefixes[which][index])
					break;
			}
			if (index == length)
				return simple->name;
		}
	}

	/* None. */
	return NULL;
}

/*
 * Picks the kind and key a selector is filed under from its rightmost
 * compound: its id, else its first class, else its type, else the name of
 * its first attribute, else :root.  The one argument of an :is() is asked
 * of the same element, so its key serves as well.  A compound of other
 * simple selectors is universal, and one with a pseudo-element never
 * matches an element.
 */
static int
index_kind_of(
	const struct css_selector *selector,
	struct vm_string **key)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	const struct css_selector *argument;
	struct vm_string *inner_key;
	struct vm_string *keys[INDEX_KIND_NONE];
	int found[INDEX_KIND_NONE];
	size_t position;
	int kind;

	/* A selector without compounds matches nothing. */
	*key = NULL;
	if (selector->count == 0)
		return INDEX_KIND_NONE;

	/* A pseudo-element that makes no box never matches (::before and ::after are filed as their compound says). */
	compound = &selector->compounds[selector->count - 1U];
	if (compound->pseudo_element == CSS_PSEUDO_ELEMENT_OTHER)
		return INDEX_KIND_NONE;

	/* The subject of ::part() and ::slotted() is not the element the other simple selectors name. */
	for (position = 0; position < compound->count; position++) {
		if (compound->simples[position].kind == CSS_SIMPLE_PART || compound->simples[position].kind == CSS_SIMPLE_SLOTTED)
			return INDEX_KIND_UNIVERSAL;
	}

	/* The first key of each kind that a simple selector of the rightmost compound gives. */
	memset(found, 0, sizeof(found));
	memset(keys, 0, sizeof(keys));
	for (position = 0; position < compound->count; position++) {
		simple = &compound->simples[position];
		kind = INDEX_KIND_UNIVERSAL;
		inner_key = simple->name;
		switch (simple->kind) {
		case CSS_SIMPLE_ID:
			kind = INDEX_KIND_ID;
			break;
		case CSS_SIMPLE_CLASS:
			kind = INDEX_KIND_CLASS;
			break;
		case CSS_SIMPLE_TYPE:
			kind = INDEX_KIND_TAG;
			break;
		case CSS_SIMPLE_ATTRIBUTE:
			kind = INDEX_KIND_ATTRIBUTE;
			break;
		case CSS_SIMPLE_NEVER:
			/* A pseudo-element's compound never matches an element. */
			return INDEX_KIND_NONE;
		case CSS_SIMPLE_PSEUDO_CLASS:
			/* :root, and what the one argument of an :is() is filed under. */
			argument = index_only_argument(simple);
			if (simple->pseudo == CSS_PSEUDO_ROOT)
				kind = INDEX_KIND_ROOT;
			if (argument != NULL)
				kind = index_kind_of(argument, &inner_key);
			break;
		default:
			break;
		}

		/* An argument that matches nothing is left to the matching. */
		if (kind == INDEX_KIND_NONE || found[kind])
			continue;
		found[kind] = 1;
		keys[kind] = inner_key;
	}

	/* The most telling kind. */
	for (kind = INDEX_KIND_ID; kind < INDEX_KIND_UNIVERSAL; kind++) {
		if (found[kind]) {
			if (kind != INDEX_KIND_ROOT)
				*key = keys[kind];
			return kind;
		}
	}

	/* Any element may match. */
	return INDEX_KIND_UNIVERSAL;
}

/* Gives the one argument of an :is() (:where() and a nested & too), which the element itself must match; NULL for anything else. */
static const struct css_selector *
index_only_argument(
	const struct css_simple *simple)
{
	/* An :is() with several arguments asks nothing that holds for all of them. */
	if (simple->kind != CSS_SIMPLE_PSEUDO_CLASS || simple->pseudo != CSS_PSEUDO_IS)
		return NULL;
	if (simple->argument_count != 1U)
		return NULL;

	/* Succeeded: the argument. */
	return &simple->arguments[0];
}

/* Orders two items by kind, key, rule and selector. */
static int
index_item_compare(
	const void *left,
	const void *right)
{
	const struct index_item *a;
	const struct index_item *b;
	uintptr_t a_key;
	uintptr_t b_key;

	/* Compares field by field: a smaller kind, key address, rule or selector comes first. */
	a = left;
	b = right;
	a_key = (uintptr_t)a->key;
	b_key = (uintptr_t)b->key;
	if (a->kind < b->kind)
		return -1;
	if (a->kind > b->kind)
		return 1;
	if (a_key < b_key)
		return -1;
	if (a_key > b_key)
		return 1;
	if (a->rule < b->rule)
		return -1;
	if (a->rule > b->rule)
		return 1;
	if (a->selector < b->selector)
		return -1;
	if (a->selector > b->selector)
		return 1;

	/* The same selector. */
	return 0;
}

/* Allocates a table with room for keys at most half full. */
static int
index_table_make(
	struct wb_arena *arena,
	struct css_index_table *table,
	size_t keys)
{
	size_t capacity;

	/* No key needs no slots. */
	table->slots = NULL;
	table->capacity = 0;
	if (keys == 0)
		return 0;

	/* The smallest power of two at least twice the keys. */
	capacity = 8;
	while (capacity < keys * 2U)
		capacity *= 2U;

	/* The empty slots. */
	table->slots = wb_arena_zalloc(arena, capacity * sizeof(struct css_index_bucket));
	if (table->slots == NULL)
		return ENOMEM;

	/* Succeeded: the table is empty. */
	table->capacity = capacity;
	return 0;
}

/* Files a run of entries under a key (the table has room: it was sized for its keys). */
static void
index_table_insert(
	struct css_index_table *table,
	struct vm_string *key,
	uint32_t start,
	uint32_t count)
{
	struct css_index_bucket *bucket;
	size_t slot;

	/* The key's empty slot. */
	slot = index_slot(table, key);
	bucket = &table->slots[slot];

	/* The run. */
	bucket->key = key;
	bucket->start = start;
	bucket->count = count;
}

/* Probes a table for a key: its slot, or the empty slot where the key would go. */
static size_t
index_slot(
	const struct css_index_table *table,
	const struct vm_string *key)
{
	uint64_t hash;
	size_t mask;
	size_t slot;

	/* The atom's address, mixed, picks the first slot; probing goes on linearly. */
	hash = (uint64_t)(uintptr_t)key;
	hash = (hash >> 4) * 0x9e3779b97f4a7c15ULL;
	mask = table->capacity - 1U;
	slot = (size_t)(hash >> 32) & mask;
	while (table->slots[slot].key != NULL && table->slots[slot].key != key)
		slot = (slot + 1U) & mask;

	/* Reports the slot. */
	return slot;
}

/* Counts the distinct keys of one kind among the sorted items. */
static size_t
index_count_keys(
	const struct index_item *items,
	size_t count,
	int kind)
{
	size_t keys;
	size_t position;

	/* Each item of the kind whose key differs from the one before starts a key. */
	keys = 0;
	for (position = 0; position < count; position++) {
		if (items[position].kind != kind)
			continue;
		if (position > 0 && items[position - 1U].kind == kind && items[position - 1U].key == items[position].key)
			continue;
		keys++;
	}

	/* Reports the number of keys. */
	return keys;
}

/* Adds to the features what a selector (and the selectors it holds) looks at. */
static void
index_features_selector(
	const struct css_selector *selector,
	unsigned *features)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t index;
	size_t at;
	size_t argument;

	/* Each compound, with the combinator that joins it to the one before. */
	for (index = 0; index < selector->count; index++) {
		compound = &selector->compounds[index];
		if (compound->combinator == CSS_COMBINATOR_NEXT || compound->combinator == CSS_COMBINATOR_SUBSEQUENT)
			*features |= CASCADE_FEATURE_SIBLING;

		/* Each simple selector of it. */
		for (at = 0; at < compound->count; at++) {
			simple = &compound->simples[at];
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS) {
				switch (simple->pseudo) {
				case CSS_PSEUDO_HAS:
					*features |= CASCADE_FEATURE_HAS;
					break;
				case CSS_PSEUDO_NTH_CHILD:
				case CSS_PSEUDO_NTH_LAST_CHILD:
				case CSS_PSEUDO_NTH_OF_TYPE:
				case CSS_PSEUDO_NTH_LAST_OF_TYPE:
					/* An "of S" counts the siblings that match S, before and after the element. */
					if (simple->argument_count != 0)
						*features |= CASCADE_FEATURE_NTH_OF;
					if (simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD || simple->pseudo == CSS_PSEUDO_NTH_LAST_OF_TYPE)
						*features |= CASCADE_FEATURE_NTH_LAST;
					*features |= CASCADE_FEATURE_STRUCTURE;
					break;
				case CSS_PSEUDO_FIRST_CHILD:
				case CSS_PSEUDO_LAST_CHILD:
				case CSS_PSEUDO_ONLY_CHILD:
				case CSS_PSEUDO_FIRST_OF_TYPE:
				case CSS_PSEUDO_LAST_OF_TYPE:
				case CSS_PSEUDO_ONLY_OF_TYPE:
				case CSS_PSEUDO_EMPTY:
					/* The number of children, and whether there are any, decide it. */
					*features |= CASCADE_FEATURE_STRUCTURE;
					break;
				case CSS_PSEUDO_DIR:
					*features |= CASCADE_FEATURE_DIR;
					break;
				case CSS_PSEUDO_DEFAULT:
				case CSS_PSEUDO_INDETERMINATE:
					*features |= CASCADE_FEATURE_FORM;
					break;
				case CSS_PSEUDO_VALID:
				case CSS_PSEUDO_INVALID:
					*features |= CASCADE_FEATURE_FORM | CASCADE_FEATURE_VALIDITY;
					break;
				case CSS_PSEUDO_USER_VALID:
				case CSS_PSEUDO_USER_INVALID:
					/* A change that can make a control valid or invalid is told of. */
					*features |= CASCADE_FEATURE_VALIDITY;
					break;
				default:
					break;
				}
			}

			/* The selectors it holds (:is, :not, :has, :nth-child(of S), ::slotted). */
			for (argument = 0; argument < simple->argument_count; argument++)
				index_features_selector(&simple->arguments[argument], features);
		}
	}
}

/* Tells what the selectors of a sheet (and the @scope roots and limits of its rules) look at. */
static unsigned
index_features(
	const struct css_sheet *sheet)
{
	const struct css_rule *rule;
	const struct css_scope *scope;
	unsigned features;
	size_t index;
	size_t at;

	/* Every selector of every rule. */
	features = 0U;
	for (index = 0; index < sheet->rule_count; index++) {
		rule = &sheet->rules[index];
		if (rule->starting)
			features |= CASCADE_FEATURE_STARTING;
		for (at = 0; at < rule->selector_count; at++)
			index_features_selector(&rule->selectors[at], &features);
		for (scope = rule->scope; scope != NULL; scope = scope->parent) {
			for (at = 0; at < scope->root_count; at++)
				index_features_selector(&scope->roots[at], &features);
			for (at = 0; at < scope->limit_count; at++)
				index_features_selector(&scope->limits[at], &features);
		}
	}

	/* Succeeded: what the sheet's selectors look at. */
	return features;
}

/* Finds the :has() of a sheet's selectors that can be traced to their anchors (css_has_entry); the ones that cannot mark the sheet's features. */
static int
index_has_build(
	struct css_sheet *sheet)
{
	const struct css_rule *rule;
	const struct css_scope *scope;
	struct wb_vector list;
	size_t index;
	size_t at;
	int error;

	/* None until found. */
	sheet->has_entries = NULL;
	sheet->has_entry_count = 0;
	if ((sheet->features & CASCADE_FEATURE_HAS) == 0U)
		return 0;

	/* The selectors of every rule; an @scope's roots and limits are looked at in the scope, which a :has() there cannot be traced in. */
	wb_vector_init(&list, sizeof(struct css_has_entry));

	/* Walks the selectors of every rule. */
	for (index = 0; index < sheet->rule_count; index++) {
		rule = &sheet->rules[index];

		/* Walks the selectors of one rule. */
		for (at = 0; at < rule->selector_count; at++) {
			error = index_has_selector(sheet, &list, &rule->selectors[at], 0, 1, NULL, &sheet->features);
			if (error != 0) {
				wb_vector_release(&list);
				return error;
			}
		}

		/* Walks the @scope rules the rule is in. */
		for (scope = rule->scope; scope != NULL; scope = scope->parent) {
			/* Walks the roots of the scope. */
			for (at = 0; at < scope->root_count; at++) {
				error = index_has_selector(sheet, &list, &scope->roots[at], 1, 0, NULL, &sheet->features);
				if (error != 0) {
					wb_vector_release(&list);
					return error;
				}
			}

			/* Walks the limits of the scope. */
			for (at = 0; at < scope->limit_count; at++) {
				error = index_has_selector(sheet, &list, &scope->limits[at], 1, 0, NULL, &sheet->features);
				if (error != 0) {
					wb_vector_release(&list);
					return error;
				}
			}
		}
	}

	/* The entries go into the sheet's arena. */
	if (list.count != 0) {
		sheet->has_entries = wb_arena_alloc(&sheet->arena, list.count * sizeof(struct css_has_entry));
		if (sheet->has_entries == NULL) {
			wb_vector_release(&list);
			return ENOMEM;
		}
		memcpy(sheet->has_entries, list.items, list.count * sizeof(struct css_has_entry));
		sheet->has_entry_count = list.count;
	}
	wb_vector_release(&list);
	return 0;
}

/*
 * Walks a selector for the :has() in it.  special says the selector is
 * one a :has() cannot be traced in (1: an @scope's root, the argument of
 * :host(), ::slotted() or :nth-child(of S), another :has()), or the argument
 * of an :is() or :not() (2: traced, but what follows its compound in the
 * selector around it is not known here).  outer is then the compound the
 * :is() or :not() is written in, which the element a :has() in the last
 * compound of the argument is asked of matches as well (NULL when not known).
 * subject says that the selector's last compound is matched against the
 * element the rule styles.
 */
static int
index_has_selector(
	struct css_sheet *sheet,
	struct wb_vector *list,
	const struct css_selector *selector,
	int special,
	int subject,
	const struct css_compound *outer,
	unsigned *features)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t index;
	size_t at;
	size_t argument;
	int inner;
	int alone;
	int styled;
	int error;

	/* Walks the compounds of the selector. */
	for (index = 0; index < selector->count; index++) {
		compound = &selector->compounds[index];

		/* Whether the compound is matched against the element the rule styles; a ::part(), a ::slotted() and the pseudo-elements of a view transition style others. */
		styled = subject && index + 1U == selector->count;
		if (compound->pseudo_element >= CSS_PSEUDO_ELEMENT_VT_ROOT && compound->pseudo_element <= CSS_PSEUDO_ELEMENT_VT_NEW)
			styled = 0;
		for (at = 0; at < compound->count; at++) {
			if (compound->simples[at].kind == CSS_SIMPLE_PART || compound->simples[at].kind == CSS_SIMPLE_SLOTTED)
				styled = 0;
		}

		/* Walks the simple selectors of the compound. */
		for (at = 0; at < compound->count; at++) {
			simple = &compound->simples[at];
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS && simple->pseudo == CSS_PSEUDO_HAS) {
				/* Its own entry, unless it is somewhere it cannot be traced. */
				if (special == 1) {
					*features |= CASCADE_FEATURE_HAS_NESTED;
				} else {
					/* Whether a + or ~ follows the compound (in an :is() or :not() it may). */
					alone = special == 0;
					if (index + 1U < selector->count && (selector->compounds[index + 1U].combinator == CSS_COMBINATOR_NEXT ||
					    selector->compounds[index + 1U].combinator == CSS_COMBINATOR_SUBSEQUENT))
						alone = 0;
					error = index_has_make(sheet, list, compound, special == 2 && index + 1U == selector->count ? outer : NULL, simple, alone, styled, features);
					if (error != 0)
						return error;
				}

				/* Any :has() among its arguments cannot be traced. */
				for (argument = 0; argument < simple->argument_count; argument++) {
					error = index_has_selector(sheet, list, &simple->arguments[argument], 1, 0, NULL, features);
					if (error != 0)
						return error;
				}
				continue;
			}

			/* :is() and :not() ask of the element they are on (or, in a selector of theirs, of one it relates to): the :has() in them has the compound it is written in as its anchor. */
			inner = special == 0 ? 2 : special;
			if (simple->kind != CSS_SIMPLE_PSEUDO_CLASS || (simple->pseudo != CSS_PSEUDO_IS && simple->pseudo != CSS_PSEUDO_NOT))
				inner = 1;

			/* Walks the selectors it holds. */
			for (argument = 0; argument < simple->argument_count; argument++) {
				error = index_has_selector(sheet, list, &simple->arguments[argument], inner, styled && inner == 2, inner == 2 ? compound : NULL, features);
				if (error != 0)
					return error;
			}
		}
	}
	return 0;
}

/*
 * Makes the entry of one :has() in the compound anchor, or marks the features when it cannot be traced.  outer is the
 * compound around the :is() or :not() the anchor is the last compound of, which the anchor's element matches too (NULL
 * for none).  alone says that no + or ~ follows the anchor's compound in its selector, and subject that the anchor is the
 * element the rule styles.
 */
static int
index_has_make(
	struct css_sheet *sheet,
	struct wb_vector *list,
	const struct css_compound *anchor,
	const struct css_compound *outer,
	const struct css_simple *has,
	int alone,
	int subject,
	unsigned *features)
{
	struct css_has_entry entry;
	struct css_has_name *names;
	struct wb_vector found;
	const struct css_selector *selector;
	unsigned flags;
	unsigned depth;
	unsigned counted;
	size_t index;
	size_t at;
	int all_child;
	int one_child;
	int all_sibling;
	int child_lead;
	int error;

	/* What each argument looks at, and how deep the chains of child combinators reach. */
	flags = 0U;
	depth = 0U;
	all_child = 1;
	all_sibling = has->argument_count != 0;
	child_lead = has->argument_count != 0;
	wb_vector_init(&found, sizeof(struct css_has_name));

	/* Reads what each argument looks at, and how deep its chain of child combinators reaches. */
	for (index = 0; index < has->argument_count; index++) {
		selector = &has->arguments[index];
		one_child = selector->count != 0;

		/* How the argument begins: with + or ~ (the anchor is a sibling of what follows), and whether with > (its parent). */
		if (selector->count == 0 || selector->compounds[0].combinator != CSS_COMBINATOR_CHILD)
			child_lead = 0;
		if (selector->count != 0 && (selector->compounds[0].combinator == CSS_COMBINATOR_NEXT ||
		    selector->compounds[0].combinator == CSS_COMBINATOR_SUBSEQUENT))
			flags |= CSS_HAS_SIBLING_LEAD;

		/* Looks for a combinator that is not a child, and for one that does not join siblings. */
		if (selector->count == 0)
			all_sibling = 0;
		for (at = 0; at < selector->count; at++) {
			if (selector->compounds[at].combinator != CSS_COMBINATOR_CHILD)
				one_child = 0;
			if (selector->compounds[at].combinator != CSS_COMBINATOR_NEXT && selector->compounds[at].combinator != CSS_COMBINATOR_SUBSEQUENT)
				all_sibling = 0;
		}
		if (!one_child)
			all_child = 0;
		else if (selector->count > depth)
			depth = (unsigned)selector->count;
		error = index_has_arguments(selector, 0, &flags, &found);
		if (error != 0) {
			wb_vector_release(&found);
			return error;
		}
	}

	/* One that cannot be traced makes every change a change of it. */
	if ((flags & CSS_HAS_NESTED) != 0U) {
		*features |= CASCADE_FEATURE_HAS_NESTED;
		wb_vector_release(&found);
		return 0;
	}

	/* What decides a :dir() is anywhere below the element it is asked of, so the way to the anchor has no known length. */
	if ((flags & CSS_HAS_DIR) != 0U) {
		all_sibling = 0;
		all_child = 0;
		child_lead = 0;
	}

	/* Where the anchor stands from what changes, and whether its following siblings depend on it. */
	if (all_sibling)
		flags |= CSS_HAS_SIBLINGS_ONLY;
	if (alone)
		flags |= CSS_HAS_ANCHOR_ALONE;
	if (subject)
		flags |= CSS_HAS_SUBJECT;
	if (child_lead && (flags & CSS_HAS_SIBLING) == 0U)
		flags |= CSS_HAS_CHILD_LEAD;

	/* The states of the user's doings the arguments name. */
	entry.user_states = 0U;
	counted = 0U;
	for (index = 0; index < has->argument_count; index++)
		(void)index_user_names(&has->arguments[index], 1, &entry.user_states, &counted);

	/* The entry, its names in the arena. */
	entry.anchor = anchor;
	entry.outer = outer;
	entry.has = has;
	entry.flags = flags;
	entry.child_depth = all_child ? depth : 0U;
	entry.names = NULL;
	entry.name_count = found.count;
	if (found.count != 0) {
		names = wb_arena_alloc(&sheet->arena, found.count * sizeof(*names));
		if (names == NULL) {
			wb_vector_release(&found);
			return ENOMEM;
		}
		memcpy(names, found.items, found.count * sizeof(*names));
		entry.names = names;
	}
	wb_vector_release(&found);
	error = wb_vector_push(list, &entry);
	if (error != 0)
		return ENOMEM;
	return 0;
}

/* Adds to the flags and names what one relative selector of a :has() (or a selector in one, with in_pseudo nonzero) looks at. */
static int
index_has_arguments(
	const struct css_selector *selector,
	int in_pseudo,
	unsigned *flags,
	struct wb_vector *names)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	size_t index;
	size_t at;
	size_t argument;
	int named;
	int error;

	/*
	 * A complex selector inside :is(), :where(), :not() or :nth-child(of) within :has() can match ancestors
	 * or earlier siblings of the :has() anchor itself, requiring downward (and forward-sibling) invalidation.
	 */
	if (in_pseudo && selector->count > 1U) {
		*flags |= CSS_HAS_OUTER;
		for (index = 1U; index < selector->count; index++) {
			if (selector->compounds[index].combinator == CSS_COMBINATOR_NEXT ||
			    selector->compounds[index].combinator == CSS_COMBINATOR_SUBSEQUENT)
				*flags |= CSS_HAS_OUTER_SIBLING;
		}
	}

	/* Walks the compounds of the relative selector. */
	for (index = 0; index < selector->count; index++) {
		compound = &selector->compounds[index];
		if (compound->combinator == CSS_COMBINATOR_NEXT || compound->combinator == CSS_COMBINATOR_SUBSEQUENT)
			*flags |= CSS_HAS_SIBLING;

		/* A compound that names nothing can be any element. */
		named = 0;

		/* Walks the simple selectors of the compound. */
		for (at = 0; at < compound->count; at++) {
			simple = &compound->simples[at];

			/* Reads the simple selector by its kind. */
			switch (simple->kind) {
			case CSS_SIMPLE_TYPE:
				error = index_has_name(names, CSS_HAS_TAG, simple->name);
				named = 1;
				break;
			case CSS_SIMPLE_CLASS:
				error = index_has_name(names, CSS_HAS_CLASS, simple->name);
				named = 1;
				break;
			case CSS_SIMPLE_ID:
				error = index_has_name(names, CSS_HAS_ID, simple->name);
				named = 1;
				break;
			case CSS_SIMPLE_ATTRIBUTE:
				error = index_has_name(names, CSS_HAS_ATTRIBUTE, simple->name);
				named = 1;
				break;
			case CSS_SIMPLE_PSEUDO_CLASS:
				error = 0;

				/* Reads the pseudo-class by its name. */
				switch (simple->pseudo) {
				case CSS_PSEUDO_NEVER:
					break;
				case CSS_PSEUDO_NOT:
				case CSS_PSEUDO_IS:
					/* The selectors in it name what it looks at. */
					for (argument = 0; argument < simple->argument_count && error == 0; argument++)
						error = index_has_arguments(&simple->arguments[argument], 1, flags, names);
					break;
				case CSS_PSEUDO_FIRST_CHILD:
				case CSS_PSEUDO_LAST_CHILD:
				case CSS_PSEUDO_ONLY_CHILD:
				case CSS_PSEUDO_NTH_CHILD:
				case CSS_PSEUDO_NTH_LAST_CHILD:
				case CSS_PSEUDO_NTH_OF_TYPE:
				case CSS_PSEUDO_NTH_LAST_OF_TYPE:
				case CSS_PSEUDO_FIRST_OF_TYPE:
				case CSS_PSEUDO_LAST_OF_TYPE:
				case CSS_PSEUDO_ONLY_OF_TYPE:
					/* The place among the siblings, which one added or taken away changes. */
					*flags |= CSS_HAS_STRUCT;

					/* An "of S" counts the siblings that match S, by what S looks at. */
					if (simple->argument_count != 0)
						*flags |= CSS_HAS_COUNTED;
					for (argument = 0; argument < simple->argument_count && error == 0; argument++)
						error = index_has_arguments(&simple->arguments[argument], 1, flags, names);
					break;
				case CSS_PSEUDO_EMPTY:
					*flags |= CSS_HAS_TEXT | CSS_HAS_STRUCT;
					break;
				case CSS_PSEUDO_LINK:
				case CSS_PSEUDO_VISITED:
				case CSS_PSEUDO_ANY_LINK:
				case CSS_PSEUDO_DISABLED:
				case CSS_PSEUDO_ENABLED:
				case CSS_PSEUDO_CHECKED:
				case CSS_PSEUDO_PLACEHOLDER_SHOWN:
				case CSS_PSEUDO_REQUIRED:
				case CSS_PSEUDO_OPTIONAL:
				case CSS_PSEUDO_READ_WRITE:
				case CSS_PSEUDO_READ_ONLY:
				case CSS_PSEUDO_DEFINED:
				case CSS_PSEUDO_STATE:
				case CSS_PSEUDO_LANG:
				case CSS_PSEUDO_POPOVER_OPEN:
				case CSS_PSEUDO_MODAL:
				case CSS_PSEUDO_FULLSCREEN:
				case CSS_PSEUDO_FULLSCREEN_ANCESTOR:
				case CSS_PSEUDO_OPEN:
				case CSS_PSEUDO_VALID:
				case CSS_PSEUDO_INVALID:
				case CSS_PSEUDO_IN_RANGE:
				case CSS_PSEUDO_OUT_OF_RANGE:
				case CSS_PSEUDO_USER_VALID:
				case CSS_PSEUDO_USER_INVALID:
					/* Attributes and states of the element (and its ancestors) decide them. */
					*flags |= CSS_HAS_ANYATTR | CSS_HAS_STATE;
					break;
				case CSS_PSEUDO_DEFAULT:
				case CSS_PSEUDO_INDETERMINATE:
					/* Those of the element and of the other controls of its form or its group. */
					*flags |= CSS_HAS_ANYATTR | CSS_HAS_STATE | CSS_HAS_PEERS;
					break;
				case CSS_PSEUDO_DIR:
					/* The dir of the element or of one above it, and under an auto one the text and the values of controls. */
					*flags |= CSS_HAS_DIR;
					break;
				case CSS_PSEUDO_HOVER:
				case CSS_PSEUDO_ACTIVE:
				case CSS_PSEUDO_FOCUS:
				case CSS_PSEUDO_FOCUS_VISIBLE:
				case CSS_PSEUDO_FOCUS_WITHIN:
					/* The states of the user's doings are told of apart, by the entry's user_states. */
					break;
				default:
					/* :has() and what looks at the document or a tree's host cannot be traced. */
					*flags |= CSS_HAS_NESTED;
					break;
				}
				break;
			case CSS_SIMPLE_UNIVERSAL:
			case CSS_SIMPLE_PSEUDO_ELEMENT:
			case CSS_SIMPLE_NEVER:
				error = 0;
				break;
			default:
				/* ::part() and ::slotted(). */
				*flags |= CSS_HAS_NESTED;
				error = 0;
				break;
			}
			if (error != 0)
				return error;
		}
		if (!named)
			*flags |= CSS_HAS_ANYELEM;
	}
	return 0;
}

/* Adds a name to a list of them unless it is there. */
static int
index_has_name(
	struct wb_vector *names,
	int kind,
	struct vm_string *name)
{
	const struct css_has_name *old;
	struct css_has_name item;
	size_t index;
	int error;

	if (name == NULL)
		return 0;

	/* Looks for the name in the list. */
	for (index = 0; index < names->count; index++) {
		old = wb_vector_at(names, index);
		if (old->kind == kind && (old->name == name || vm_string_equal(old->name, name)))
			return 0;
	}
	item.kind = kind;
	item.name = name;
	error = wb_vector_push(names, &item);
	if (error != 0)
		return ENOMEM;
	return 0;
}

/* One name a selector mentions on its way into the positions: its kind and key, the key of its selector's subject (css_name_use), where it stands, and the compound it is in (and the one around the :is() or :not() it is the last compound of). */
struct index_position_item {
	int kind;
	struct vm_string *key;
	struct vm_string *subject;
	unsigned position;
	const struct css_compound *compound;
	const struct css_compound *outer;
};

/* Combines the position of a compound inside an argument with the position of the compound the argument is written in. */
static unsigned
index_position_combine(
	unsigned outer,
	unsigned inner)
{
	if (inner == CSS_POSITION_SELF)
		return outer;
	if ((outer & CSS_POSITION_WIDE) != 0U)
		return outer | inner;
	return inner;
}

/* Adds one name with its position to the list. */
static int
index_positions_add(
	struct wb_vector *list,
	int kind,
	struct vm_string *key,
	unsigned position,
	const struct css_compound *compound,
	const struct css_compound *outer,
	struct vm_string *subject)
{
	struct index_position_item item;

	if (key == NULL)
		return 0;
	item.kind = kind;
	item.key = key;
	item.subject = subject;
	item.position = position;
	item.compound = compound;
	item.outer = outer;
	return wb_vector_push(list, &item) != 0 ? ENOMEM : 0;
}

/*
 * Lists the classes, ids and attributes a selector names, with their positions (outer: the position of the compound it is an
 * argument of, outer_compound that compound when this selector's last compound is matched against the same element) and the key
 * of the subject of the rule's selector it is written in (NULL: any element).
 */
static int
index_positions_selector(
	struct wb_vector *list,
	struct wb_vector *tests,
	const struct css_selector *selector,
	unsigned outer,
	const struct css_compound *outer_compound,
	struct vm_string *subject)
{
	const struct css_compound *compound;
	const struct css_compound *around;
	const struct css_compound *holder;
	const struct css_simple *simple;
	struct css_name_test test;
	unsigned position;
	unsigned inner;
	unsigned state;
	size_t index;
	size_t at;
	size_t argument;
	int error;
	int last;
	int sibling;
	int part;
	int slotted;

	/* Lists the names of each compound of the selector. */
	for (index = 0; index < selector->count; index++) {
		/*
		 * Where the compound stands as the element it is matched against relates to the one styled: the last compound
		 * is that element (with the compound around it when it is an argument of :is() or :not()), one before a sibling
		 * combinator a sibling before it, any other an ancestor.
		 */
		compound = &selector->compounds[index];
		around = NULL;
		last = index + 1U == selector->count;
		sibling = 0;
		if (!last && selector->compounds[index + 1U].combinator == CSS_COMBINATOR_NEXT)
			sibling = 1;
		else if (!last && selector->compounds[index + 1U].combinator == CSS_COMBINATOR_SUBSEQUENT)
			sibling = 1;
		if (last) {
			inner = CSS_POSITION_SELF;
			around = outer_compound;
		} else if (sibling) {
			inner = CSS_POSITION_SIBLINGS;
		} else {
			inner = CSS_POSITION_SUBTREE;
		}
		position = index_position_combine(outer, inner);

		/* A ::slotted() reaches elements of another tree (wide), and a ::part() the ones below the host. */
		for (at = 0; at < compound->count; at++) {
			/* A ::slotted() styles the nodes a slot was given, not the element. */
			if (compound->simples[at].kind == CSS_SIMPLE_SLOTTED)
				position |= CSS_POSITION_WIDE;

			/* A ::part() styles an element of the shadow tree below the one it matches. */
			if (compound->simples[at].kind == CSS_SIMPLE_PART && position == CSS_POSITION_SELF)
				position = CSS_POSITION_SUBTREE;
		}

		/* Lists each class and id of the compound, and each attribute selector on class or id, then the names of its arguments. */
		part = 0;
		slotted = 0;
		for (at = 0; at < compound->count; at++) {
			/* Tells the simple selector apart by what it names. */
			simple = &compound->simples[at];
			error = 0;
			switch (simple->kind) {
			case CSS_SIMPLE_CLASS:
				error = index_positions_add(list, INDEX_KIND_CLASS, simple->name, position, compound, around, subject);
				break;
			case CSS_SIMPLE_ID:
				error = index_positions_add(list, INDEX_KIND_ID, simple->name, position, compound, around, subject);
				break;
			case CSS_SIMPLE_ATTRIBUTE:
				/* What it is on: class, id, or another attribute by its name. */
				if (simple->name == NULL)
					break;
				test.kind = CSS_NAME_TEST_OTHER;
				if (vm_string_equal_ascii(simple->name, "class"))
					test.kind = CSS_NAME_TEST_CLASS;
				else if (vm_string_equal_ascii(simple->name, "id"))
					test.kind = CSS_NAME_TEST_ID;

				/* Lists it with its position. */
				test.simple = simple;
				test.subject = subject;
				test.position = position;
				test.compound = NULL;
				test.outer = NULL;
				test.key = NULL;
				error = wb_vector_push(tests, &test) != 0 ? ENOMEM : 0;
				break;
			case CSS_SIMPLE_PART:
				/* What follows the ::part() in the compound is asked of the part element. */
				part = 1;
				break;
			case CSS_SIMPLE_SLOTTED:
				/* What follows the ::slotted() in the compound is asked of the slotted element. */
				slotted = 1;
				break;
			case CSS_SIMPLE_PSEUDO_CLASS:
				/* Only one that reads the element's attributes or states is listed. */
				if (!index_pseudo_reads_state(simple->pseudo))
					break;

				/* Lists it with its position. */
				test.kind = CSS_NAME_TEST_STATE;
				test.simple = simple;
				test.subject = subject;
				test.position = position;
				test.compound = NULL;
				test.outer = NULL;
				test.key = NULL;

				/* One of the user's doings also says what the element that changed must be able to match. */
				state = css_index_user_state(simple->pseudo);
				if (state != 0U) {
					test.kind = CSS_NAME_TEST_USER;
					if (part || slotted) {
						/* A state after ::part() or ::slotted() is that element's own. */
						test.position = CSS_POSITION_SELF;
					} else {
						test.compound = compound;
						test.outer = around;
						test.key = index_compound_key(compound);
						if (test.key == NULL && around != NULL)
							test.key = index_compound_key(around);
					}
				}
				error = wb_vector_push(tests, &test) != 0 ? ENOMEM : 0;
				break;
			default:
				break;
			}
			if (error != 0)
				return error;

			/* A :has() is traced apart (its arguments are another element's). */
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS && simple->pseudo == CSS_PSEUDO_HAS)
				continue;

			/*
			 * Lists the names of each argument: one of :host-context() at an ancestor of the host, one of :is() or :not()
			 * at the compound's own position (its last compound matched against the same element), and any other at the
			 * compound's position.  One after a ::part() in the compound is matched against the part element, at its own position.
			 * One after a ::slotted() is matched against the slotted element, which the compound around it is not about.
			 */
			for (argument = 0; argument < simple->argument_count; argument++) {
				holder = compound;
				if (slotted)
					holder = NULL;
				if (part)
					error = index_positions_selector(list, tests, &simple->arguments[argument], CSS_POSITION_SELF, NULL, subject);
				else if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS && simple->pseudo == CSS_PSEUDO_HOST_CONTEXT)
					error = index_positions_selector(list, tests, &simple->arguments[argument], index_position_combine(position, CSS_POSITION_SUBTREE), NULL, subject);
				else if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS && simple->pseudo == CSS_PSEUDO_IS)
					error = index_positions_selector(list, tests, &simple->arguments[argument], position, holder, subject);
				else if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS && simple->pseudo == CSS_PSEUDO_NOT)
					error = index_positions_selector(list, tests, &simple->arguments[argument], position, holder, subject);
				else
					error = index_positions_selector(list, tests, &simple->arguments[argument], position, NULL, subject);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: every name is listed. */
	return 0;
}

/* Tells whether a pseudo-class's answer depends on the attributes or the states of the element (or of its ancestors). */
static int
index_pseudo_reads_state(
	int pseudo)
{
	switch (pseudo) {
	case CSS_PSEUDO_LINK:
	case CSS_PSEUDO_VISITED:
	case CSS_PSEUDO_ANY_LINK:
	case CSS_PSEUDO_DISABLED:
	case CSS_PSEUDO_ENABLED:
	case CSS_PSEUDO_CHECKED:
	case CSS_PSEUDO_PLACEHOLDER_SHOWN:
	case CSS_PSEUDO_REQUIRED:
	case CSS_PSEUDO_OPTIONAL:
	case CSS_PSEUDO_READ_WRITE:
	case CSS_PSEUDO_READ_ONLY:
	case CSS_PSEUDO_DEFINED:
	case CSS_PSEUDO_STATE:
	case CSS_PSEUDO_LANG:
	case CSS_PSEUDO_DIR:
	case CSS_PSEUDO_TARGET:
	case CSS_PSEUDO_POPOVER_OPEN:
	case CSS_PSEUDO_MODAL:
	case CSS_PSEUDO_FULLSCREEN:
	case CSS_PSEUDO_FULLSCREEN_ANCESTOR:
	case CSS_PSEUDO_OPEN:
	case CSS_PSEUDO_DEFAULT:
	case CSS_PSEUDO_INDETERMINATE:
	case CSS_PSEUDO_VALID:
	case CSS_PSEUDO_INVALID:
	case CSS_PSEUDO_IN_RANGE:
	case CSS_PSEUDO_OUT_OF_RANGE:
	case CSS_PSEUDO_USER_VALID:
	case CSS_PSEUDO_USER_INVALID:
	case CSS_PSEUDO_HOVER:
	case CSS_PSEUDO_ACTIVE:
	case CSS_PSEUDO_FOCUS:
	case CSS_PSEUDO_FOCUS_VISIBLE:
	case CSS_PSEUDO_FOCUS_WITHIN:
		return 1;
	default:
		return 0;
	}
}

/* Orders two tests by kind, then the attribute selectors on other attributes by name and those of the user's doings by key. */
static int
index_test_compare(
	const void *left,
	const void *right)
{
	const struct css_name_test *a;
	const struct css_name_test *b;

	a = left;
	b = right;
	if (a->kind != b->kind)
		return a->kind < b->kind ? -1 : 1;

	/* The user's doings go by the address of their keys, the ones without a key first. */
	if (a->kind == CSS_NAME_TEST_USER) {
		if (a->key == b->key)
			return 0;
		return (uintptr_t)a->key < (uintptr_t)b->key ? -1 : 1;
	}

	/* The other attribute selectors go by the address of their attribute's name. */
	if (a->kind != CSS_NAME_TEST_OTHER || a->simple->name == b->simple->name)
		return 0;
	return (uintptr_t)a->simple->name < (uintptr_t)b->simple->name ? -1 : 1;
}

/* Counts the distinct names of the sorted attribute selectors on other attributes from start to end. */
static size_t
index_test_names(
	const struct css_name_test *tests,
	size_t start,
	size_t end)
{
	size_t names;
	size_t at;

	names = 0;
	for (at = start; at < end; at++) {
		if (at > start && tests[at - 1U].simple->name == tests[at].simple->name)
			continue;
		names++;
	}
	return names;
}

/* Orders two position items by kind, key, position, compound and subject. */
static int
index_position_compare(
	const void *left,
	const void *right)
{
	const struct index_position_item *a;
	const struct index_position_item *b;

	a = left;
	b = right;
	if (a->kind != b->kind)
		return a->kind < b->kind ? -1 : 1;
	if (a->key != b->key)
		return (uintptr_t)a->key < (uintptr_t)b->key ? -1 : 1;
	if (a->position != b->position)
		return a->position < b->position ? -1 : 1;
	if (a->compound != b->compound)
		return (uintptr_t)a->compound < (uintptr_t)b->compound ? -1 : 1;
	if (a->outer != b->outer)
		return (uintptr_t)a->outer < (uintptr_t)b->outer ? -1 : 1;
	if (a->subject != b->subject)
		return (uintptr_t)a->subject < (uintptr_t)b->subject ? -1 : 1;
	return 0;
}

/* Counts the distinct keys of one kind among sorted position items. */
static size_t
index_position_keys(
	const struct index_position_item *items,
	size_t count,
	int kind)
{
	size_t keys;
	size_t position;

	keys = 0;
	for (position = 0; position < count; position++) {
		if (items[position].kind != kind)
			continue;
		if (position > 0 && items[position - 1U].kind == kind && items[position - 1U].key == items[position].key)
			continue;
		keys++;
	}
	return keys;
}

/*
 * Builds the tables of the positions of the names, attribute selectors and pseudo-classes that read attributes or states a
 * sheet's selectors (and @scope roots and limits) have.  Without the memory for them the sheet has none (not valid): a change
 * of an attribute is then told without them.
 */
static void
index_positions_build(
	struct css_sheet *sheet)
{
	struct css_name_positions *positions;
	const struct css_rule *rule;
	const struct css_scope *scope;
	struct index_position_item *items;
	struct wb_vector list;
	struct wb_vector tests;
	struct wb_vector uses;
	struct css_name_use use;
	struct css_index_table *table;
	struct vm_string *subject;
	size_t index;
	size_t at;
	size_t start;
	size_t position;
	size_t first;
	size_t conditional;
	unsigned self;
	unsigned wide;
	int kind;
	int error;

	/* Starts with no tables (not valid) and empty lists. */
	positions = &sheet->positions;
	memset(positions, 0, sizeof(*positions));
	wb_vector_init(&list, sizeof(struct index_position_item));
	wb_vector_init(&tests, sizeof(struct css_name_test));
	wb_vector_init(&uses, sizeof(struct css_name_use));

	/* Lists the names of each rule's selectors, and of its @scope roots and limits (which stand above the element styled). */
	error = 0;
	for (index = 0; index < sheet->rule_count && error == 0; index++) {
		/*
		 * The rule's own selectors, each with the key it is filed under when that is an id, a class or a type, and one filed
		 * under no name with what its last compound asks of the element (NULL when nothing is known).
		 */
		rule = &sheet->rules[index];
		for (at = 0; at < rule->selector_count && error == 0; at++) {
			kind = index_kind_of(&rule->selectors[at], &subject);
			if (kind == INDEX_KIND_ATTRIBUTE || kind == INDEX_KIND_ROOT || kind == INDEX_KIND_UNIVERSAL)
				subject = index_subject_key(&rule->selectors[at]);
			error = index_positions_selector(&list, &tests, &rule->selectors[at], CSS_POSITION_SELF, NULL, subject);
		}

		/* The roots and limits of each @scope it is in, the innermost first (what they reach is not filed under a key of theirs). */
		for (scope = rule->scope; scope != NULL && error == 0; scope = scope->parent) {
			for (at = 0; at < scope->root_count && error == 0; at++)
				error = index_positions_selector(&list, &tests, &scope->roots[at], CSS_POSITION_SUBTREE, NULL, NULL);
			for (at = 0; at < scope->limit_count && error == 0; at++)
				error = index_positions_selector(&list, &tests, &scope->limits[at], CSS_POSITION_SUBTREE, NULL, NULL);
		}
	}

	/* Sorts the names so that each key's uses are one run. */
	items = list.items;
	if (error == 0 && list.count != 0)
		qsort(items, list.count, sizeof(*items), index_position_compare);

	/* Makes the tables of ids and classes, one bucket for each key. */
	if (error == 0)
		error = index_table_make(&sheet->arena, &positions->ids, index_position_keys(items, list.count, INDEX_KIND_ID));
	if (error == 0)
		error = index_table_make(&sheet->arena, &positions->classes, index_position_keys(items, list.count, INDEX_KIND_CLASS));

	/* Each key's uses: one for every position that needs no test (the element's own, or too many to test), then the compounds to test. */
	start = 0;
	while (error == 0 && start < list.count) {
		/* Sorts the key's run into the positions that need no test and the count of those that do. */
		self = 0U;
		wide = 0U;
		conditional = 0;
		for (position = start; position < list.count; position++) {
			/* The run ends at another kind or key. */
			if (items[position].kind != items[start].kind)
				break;
			if (items[position].key != items[start].key)
				break;

			/* The element's own position and a wide one need no test; any other does. */
			if (items[position].position == CSS_POSITION_SELF)
				self = CSS_POSITION_SELF;
			else if ((items[position].position & CSS_POSITION_WIDE) != 0U)
				wide |= items[position].position;
			else
				conditional++;
		}

		/* Too many to test one by one: they all count without a test. */
		first = uses.count;
		if (conditional > CSS_NAME_USES_MAX) {
			for (at = start; at < position; at++)
				wide |= items[at].position;
			conditional = 0;
		}

		/* One use for the positions that need no test. */
		if ((self | wide) != 0U) {
			use.compound = NULL;
			use.outer = NULL;
			use.subject = NULL;
			use.position = self | wide;
			error = wb_vector_push(&uses, &use) != 0 ? ENOMEM : 0;
		}

		/* One use for each distinct compound to test at another position. */
		for (at = start; error == 0 && conditional != 0 && at < position; at++) {
			/* The element's own position and a wide one are counted already. */
			if (items[at].position == CSS_POSITION_SELF)
				continue;
			if ((items[at].position & CSS_POSITION_WIDE) != 0U)
				continue;

			/* One the same as the one before it is there already. */
			if (at > start && index_position_compare(&items[at - 1U], &items[at]) == 0)
				continue;

			/* Adds the use. */
			use.compound = items[at].compound;
			use.outer = items[at].outer;
			use.subject = items[at].subject;
			use.position = items[at].position;
			error = wb_vector_push(&uses, &use) != 0 ? ENOMEM : 0;
		}

		/* Files the run of uses under the key, and goes on to the next key. */
		table = items[start].kind == INDEX_KIND_ID ? &positions->ids : &positions->classes;
		if (error == 0)
			index_table_insert(table, items[start].key, (uint32_t)first, (uint32_t)(uses.count - first));
		start = position;
	}

	/* Copies the uses into the sheet's arena. */
	if (error == 0 && uses.count != 0) {
		positions->uses = wb_arena_alloc(&sheet->arena, uses.count * sizeof(struct css_name_use));
		if (positions->uses == NULL)
			error = ENOMEM;
		else
			memcpy(positions->uses, uses.items, uses.count * sizeof(struct css_name_use));
	}

	/* Copies the tests into the sheet's arena, in the order of their kinds and the other attributes' names. */
	if (error == 0 && tests.count != 0) {
		positions->tests = wb_arena_alloc(&sheet->arena, tests.count * sizeof(struct css_name_test));
		if (positions->tests == NULL)
			error = ENOMEM;
		else
			memcpy(positions->tests, tests.items, tests.count * sizeof(struct css_name_test));
		positions->test_count = tests.count;
	}
	if (error == 0 && tests.count != 0)
		qsort(positions->tests, tests.count, sizeof(struct css_name_test), index_test_compare);

	/* Where the attribute selectors on other attributes, the pseudo-classes and those of the user's doings begin. */
	if (error == 0) {
		at = 0;
		while (at < positions->test_count && positions->tests[at].kind < CSS_NAME_TEST_OTHER)
			at++;
		positions->other_start = at;
		while (at < positions->test_count && positions->tests[at].kind == CSS_NAME_TEST_OTHER)
			at++;
		positions->state_start = at;
		while (at < positions->test_count && positions->tests[at].kind == CSS_NAME_TEST_STATE)
			at++;
		positions->user_start = at;
		while (at < positions->test_count && positions->tests[at].key == NULL)
			at++;
		positions->user_keyless = at - positions->user_start;
		error = index_table_make(&sheet->arena, &positions->attributes,
		    index_test_names(positions->tests, positions->other_start, positions->state_start));
	}

	/* A table for the keys of the user's doings, sized for the tests that have one (at least as many as the keys). */
	if (error == 0)
		error = index_table_make(&sheet->arena, &positions->users, positions->test_count - positions->user_start - positions->user_keyless);

	/* Files each other attribute's run of selectors under its name. */
	start = positions->other_start;
	while (error == 0 && start < positions->state_start) {
		at = start + 1U;
		while (at < positions->state_start && positions->tests[at].simple->name == positions->tests[start].simple->name)
			at++;
		index_table_insert(&positions->attributes, positions->tests[start].simple->name, (uint32_t)start, (uint32_t)(at - start));
		start = at;
	}

	/* Files each key's run of the user's doings under it. */
	start = positions->user_start + positions->user_keyless;
	while (error == 0 && start < positions->test_count) {
		at = start + 1U;
		while (at < positions->test_count && positions->tests[at].key == positions->tests[start].key)
			at++;
		index_table_insert(&positions->users, positions->tests[start].key, (uint32_t)start, (uint32_t)(at - start));
		start = at;
	}

	/* Frees the lists. */
	wb_vector_release(&list);
	wb_vector_release(&tests);
	wb_vector_release(&uses);

	/* Leaves none of what was made without the memory for the rest (what the arena gave stays with the sheet). */
	if (error != 0) {
		memset(positions, 0, sizeof(*positions));
		return;
	}

	/* Succeeded: the tables can be read. */
	positions->valid = 1;
}

/*
 * The DOM_USER_* bits a selector names, in its arguments too; those named inside a :has() (in_has nonzero: the selector is inside
 * one) are added to *has_states as well, and those named in the selector of an :nth-child(of S) or :nth-last-child(of S) to
 * *nth_states.
 */
static unsigned
index_user_names(
	const struct css_selector *selector,
	int in_has,
	unsigned *has_states,
	unsigned *nth_states)
{
	const struct css_compound *compound;
	const struct css_simple *simple;
	unsigned states;
	unsigned state;
	unsigned part;
	size_t index;
	size_t at;
	size_t argument;
	int inside;

	/* Each simple selector of each compound. */
	states = 0U;
	for (index = 0; index < selector->count; index++) {
		compound = &selector->compounds[index];
		for (at = 0; at < compound->count; at++) {
			simple = &compound->simples[at];

			/* The state the simple selector asks, and whether its arguments are inside a :has(). */
			inside = in_has;
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS) {
				state = css_index_user_state(simple->pseudo);
				states |= state;
				if (in_has)
					*has_states |= state;
				if (simple->pseudo == CSS_PSEUDO_HAS)
					inside = 1;
			}

			/* The states its arguments name. */
			part = 0U;
			for (argument = 0; argument < simple->argument_count; argument++)
				part |= index_user_names(&simple->arguments[argument], inside, has_states, nth_states);
			states |= part;

			/* Those in the S of an :nth-child(of S) move the places of siblings. */
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS &&
			    (simple->pseudo == CSS_PSEUDO_NTH_CHILD || simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD))
				*nth_states |= part;
		}
	}

	/* Succeeded: the states the selector names. */
	return states;
}

/*
 * The two bits that stand for an attribute's name (an atom) among what the
 * S of an :nth-child(of S) reads, above CASCADE_NTH_*.
 *
 * They are made from the characters of the name, so that they are the same
 * in every run; other names may share them.
 */
uint64_t
css_index_nth_name(
	const struct vm_string *name)
{
	uint64_t hash;
	size_t index;
	unsigned first;
	unsigned second;

	/* Mixes each character of the name (the atom has the case the selectors ask by). */
	hash = 0xcbf29ce484222325ULL;
	for (index = 0; index < name->length; index++)
		hash = (hash ^ vm_string_at(name, index)) * 0x100000001b3ULL;

	/* Two places among the 61, which differ. */
	first = (unsigned)(hash % 61U);
	second = (unsigned)((hash >> 32) % 60U);
	if (second >= first)
		second++;

	/* Succeeded: both bits of the name. */
	return ((uint64_t)1 << (3U + first)) | ((uint64_t)1 << (3U + second));
}

/* What the S of each :nth-child(of S) in a selector reads (css_sheet.nth_reads); inside tells that the selector is in one. */
static uint64_t
index_nth_reads(
	const struct css_selector *selector,
	int inside)
{
	const struct css_simple *simple;
	uint64_t reads;
	size_t index;
	size_t at;
	size_t argument;
	int counted;

	/* Each simple selector of each compound. */
	reads = 0U;
	for (index = 0; index < selector->count; index++) {
		for (at = 0; at < selector->compounds[index].count; at++) {
			simple = &selector->compounds[index].simples[at];
			counted = inside;
			if (simple->kind == CSS_SIMPLE_PSEUDO_CLASS &&
			    (simple->pseudo == CSS_PSEUDO_NTH_CHILD || simple->pseudo == CSS_PSEUDO_NTH_LAST_CHILD))
				counted = 1;

			/* What it reads itself: a type does not change, and :is() and :not() read what their arguments do. */
			if (inside && simple->kind == CSS_SIMPLE_ATTRIBUTE)
				reads |= css_index_nth_name(simple->name);
			else if (inside && simple->kind == CSS_SIMPLE_CLASS)
				reads |= CASCADE_NTH_CLASS;
			else if (inside && simple->kind == CSS_SIMPLE_ID)
				reads |= CASCADE_NTH_ID;
			else if (inside && simple->kind != CSS_SIMPLE_TYPE && simple->kind != CSS_SIMPLE_UNIVERSAL &&
			    (simple->kind != CSS_SIMPLE_PSEUDO_CLASS || (simple->pseudo != CSS_PSEUDO_IS && simple->pseudo != CSS_PSEUDO_NOT)))
				reads |= CASCADE_NTH_OTHER;

			/* What its arguments read. */
			for (argument = 0; argument < simple->argument_count; argument++)
				reads |= index_nth_reads(&simple->arguments[argument], counted);
		}
	}
	return reads;
}

/* Finds the states of the user's doings the sheet's rules, and the roots and limits of the @scope around them, name. */
static void
index_user_build(
	struct css_sheet *sheet)
{
	const struct css_rule *rule;
	const struct css_scope *scope;
	size_t index;
	size_t at;

	/* None until found. */
	sheet->user_states = 0U;
	sheet->has_user_states = 0U;
	sheet->nth_user_states = 0U;
	sheet->nth_reads = 0U;

	/* The selectors of every rule, and those of each @scope it is in. */
	for (index = 0; index < sheet->rule_count; index++) {
		rule = &sheet->rules[index];
		for (at = 0; at < rule->selector_count; at++) {
			sheet->user_states |= index_user_names(&rule->selectors[at], 0, &sheet->has_user_states, &sheet->nth_user_states);
			sheet->nth_reads |= index_nth_reads(&rule->selectors[at], 0);
		}

		/* The roots and limits of the scopes, the innermost first. */
		for (scope = rule->scope; scope != NULL; scope = scope->parent) {
			for (at = 0; at < scope->root_count; at++) {
				sheet->user_states |= index_user_names(&scope->roots[at], 0, &sheet->has_user_states, &sheet->nth_user_states);
				sheet->nth_reads |= index_nth_reads(&scope->roots[at], 0);
			}
			for (at = 0; at < scope->limit_count; at++) {
				sheet->user_states |= index_user_names(&scope->limits[at], 0, &sheet->has_user_states, &sheet->nth_user_states);
				sheet->nth_reads |= index_nth_reads(&scope->limits[at], 0);
			}
		}
	}
}

/*
 * A class, id or type (an atom) an element must have for a compound to match it: the first class or id the compound names, else
 * one found in the last compound of the one argument of an :is() (or :where(), or a nested &) in it, else its type.  NULL when
 * none is known.
 */
static struct vm_string *
index_compound_key(
	const struct css_compound *compound)
{
	const struct css_simple *simple;
	const struct css_selector *argument;
	struct vm_string *key;
	struct vm_string *type_name;
	size_t at;

	/* A class or an id, the first one named. */
	for (at = 0; at < compound->count; at++) {
		simple = &compound->simples[at];
		if (simple->kind == CSS_SIMPLE_CLASS || simple->kind == CSS_SIMPLE_ID)
			return simple->name;
	}

	/* What the one argument of an :is() asks of the element, which its last compound is matched against. */
	for (at = 0; at < compound->count; at++) {
		/* Only an :is() with one argument says what the element must have. */
		simple = &compound->simples[at];

		/* What follows a ::part() or ::slotted() is asked of another element. */
		if (simple->kind == CSS_SIMPLE_PART || simple->kind == CSS_SIMPLE_SLOTTED)
			break;
		if (simple->kind != CSS_SIMPLE_PSEUDO_CLASS || simple->pseudo != CSS_PSEUDO_IS)
			continue;
		if (simple->argument_count != 1U)
			continue;
		argument = &simple->arguments[0];
		if (argument->count == 0)
			continue;

		/* The key of the argument's last compound. */
		key = index_compound_key(&argument->compounds[argument->count - 1U]);
		if (key != NULL)
			return key;
	}

	/* The type, when the compound names one. */
	type_name = NULL;
	for (at = 0; at < compound->count; at++) {
		if (compound->simples[at].kind == CSS_SIMPLE_TYPE)
			type_name = compound->simples[at].name;
	}

	/* Succeeded: the type, or NULL. */
	return type_name;
}

/*
 * What the subject of a selector the rule index files under no id, class or type must have (NULL: any element): as index_compound_key of its
 * last compound, and nothing for ::part() and ::slotted(), whose subject is not the element the other simple selectors name.
 */
static struct vm_string *
index_subject_key(
	const struct css_selector *selector)
{
	const struct css_compound *compound;
	struct vm_string *key;
	size_t at;

	/* A selector without compounds has no subject. */
	if (selector->count == 0)
		return NULL;

	/* Leaves ::part() and ::slotted() to reach any element. */
	compound = &selector->compounds[selector->count - 1U];
	for (at = 0; at < compound->count; at++) {
		if (compound->simples[at].kind == CSS_SIMPLE_PART || compound->simples[at].kind == CSS_SIMPLE_SLOTTED)
			return NULL;
	}

	/* Succeeded: what the last compound asks of the element. */
	key = index_compound_key(compound);
	return key;
}

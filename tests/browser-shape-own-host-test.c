/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layouts of one object alone (own layouts, vm/shape.c) against a plain
 * table of the slots kept here: a property added, one deleted in the middle
 * and at the end, a deleted key added again, other attributes, and a long mix
 * of all of them from a fixed seed, each followed by what the layout finds,
 * lists and counts; a layout an inline cache knows changing in a new cell;
 * no memory leaving a layout as it was; the keys a layout alone holds
 * outliving a collection; and the bytes the heap counts for the layouts going
 * back once they are dead.  It is linked against the Linux host libbrowser
 * objects, with the allocations of the C library wrapped so that one can be
 * made to fail.
 */

#include "vm/vm.h"
#include "vm/internal.h"
#include "base/stats.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The most keys a run has, and the most slots its layout comes to (every random step could add one). */
#define TEST_KEYS		2400U
#define TEST_SLOTS		32768U

/* The steps of the random mix, and how often the whole layout is compared during it. */
#define TEST_STEPS		20000U
#define TEST_LOOK_EVERY		2000U

/* The seed of the random mix. */
#define TEST_SEED		0x2545F491U

/* Every so many keys is an array index instead of an atom. */
#define TEST_INDEX_EVERY	7U

/* The attributes a property may have here (none of them is the mark of a deleted one). */
#define TEST_ATTRIBUTES		(VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE)

/* What the layout is to say: the key and attributes of each slot, whether it holds, and the slot of each key (-1 for none). */
struct test_model {
	uint32_t key_of[TEST_SLOTS];
	uint32_t attributes[TEST_SLOTS];
	unsigned char holds[TEST_SLOTS];
	int32_t slot_of[TEST_KEYS];
	uint32_t count;
	uint32_t live;
};

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *block, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *block, size_t size);

static void test_check(int condition, const char *what);
static void test_roots(struct vm_visitor *visitor, void *context);
static void test_collect(void);
static uint32_t test_random(void);
static void test_make_keys(uint32_t count, const char *prefix);
static void model_clear(void);
static void model_add(uint32_t key, uint32_t attributes);
static void model_delete(uint32_t key);
static void model_look(const char *what);
static void model_look_key(uint32_t key, const char *what);
static void test_add(uint32_t key, uint32_t attributes, const char *what);
static void test_delete(uint32_t key, const char *what);
static void test_change(uint32_t key, uint32_t attributes, const char *what);
static void test_make(uint32_t count);
static void test_run(uint32_t keys);
static void test_remembered(uint32_t key);
static void test_refused(void);
static void test_held(void);

static struct vm_heap *test_heap;
static unsigned test_checks;
static unsigned test_failures;

/* The keys, kept by the root function while test_keys_kept is set. */
static vm_value test_keys[TEST_KEYS];
static uint32_t test_key_count;
static int test_keys_kept;

/* The layout under test, kept by the root function, and what it is to say. */
static struct vm_shape *test_shape;
static struct test_model test_model;

/* Lists vm_shape_keys writes, and the lists a layout is made from. */
static vm_value test_listed_keys[TEST_SLOTS];
static uint32_t test_listed_slots[TEST_SLOTS];
static uint32_t test_listed_attributes[TEST_SLOTS];
static vm_value test_made_keys[TEST_KEYS];
static uint32_t test_made_attributes[TEST_KEYS];

/* The state of the random numbers. */
static uint32_t test_random_state;

/* When not 0, the allocation of this number from now fails (1 for the next); the failed ones are counted. */
static unsigned test_fail_at;
static unsigned test_failed_allocations;

/* Runs every case and reports whether all held. */
int
main(void)
{
	int64_t before;
	int64_t after;
	int status;

	/* A line at a time, so that what was said stays if the program ends early. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The heap alone (no realm), which keeps what the roots name. */
	status = vm_heap_create(&test_heap, 0);
	if (status != 0)
		return 2;
	status = vm_root_add(test_heap, test_roots, NULL, 0U);
	if (status != 0)
		return 2;

	/* What the shapes take before any own layout. */
	test_collect();
	before = wb_stats_get(WB_STAT_JS_SHAPE_BYTES);

	/* The same cases for a layout of 200 keys and one of 1500. */
	test_run(200U);
	test_run(1500U);
	test_refused();
	test_held();

	/* With every layout dropped, the heap counts what it did before. */
	test_shape = NULL;
	test_collect();
	test_collect();
	after = wb_stats_get(WB_STAT_JS_SHAPE_BYTES);
	test_check(after == before, "the bytes of the shapes go back once the layouts are dead");
	if (after != before)
		printf("shape bytes %lld before, %lld after\n", (long long)before, (long long)after);

	/* The heap ends, and the counts say what happened. */
	vm_root_remove(test_heap, test_roots, NULL);
	vm_heap_destroy(test_heap);
	printf("%u checks, %u failed\n", test_checks, test_failures);

	/* A failed check fails the program. */
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Fails an allocation that was asked to fail, and otherwise allocates. */
void *
__wrap_malloc(
	size_t size)
{
	void *block;

	/* The one counted down to. */
	if (test_fail_at != 0U) {
		test_fail_at--;
		if (test_fail_at == 0U) {
			test_failed_allocations++;
			return NULL;
		}
	}

	/* The C library's. */
	block = __real_malloc(size);
	return block;
}

/* As __wrap_malloc, for calloc. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *block;

	/* The one counted down to. */
	if (test_fail_at != 0U) {
		test_fail_at--;
		if (test_fail_at == 0U) {
			test_failed_allocations++;
			return NULL;
		}
	}

	/* The C library's. */
	block = __real_calloc(count, size);
	return block;
}

/* As __wrap_malloc, for realloc. */
void *
__wrap_realloc(
	void *block,
	size_t size)
{
	void *larger;

	/* The one counted down to. */
	if (test_fail_at != 0U) {
		test_fail_at--;
		if (test_fail_at == 0U) {
			test_failed_allocations++;
			return NULL;
		}
	}

	/* The C library's. */
	larger = __real_realloc(block, size);
	return larger;
}

/* Counts a check, and says which one did not hold (the first twenty). */
static void
test_check(
	int condition,
	const char *what)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	if (test_failures <= 20U)
		printf("FAIL: %s\n", what);
}

/* Hands the collector the layout under test and, while they are kept, the keys. */
static void
test_roots(
	struct vm_visitor *visitor,
	void *context)
{
	uint32_t index;

	UNUSED_PARAMETER(context);

	/* The layout, which never moves. */
	if (test_shape != NULL)
		vm_visit_fixed(visitor, test_shape);

	/* The keys. */
	if (!test_keys_kept)
		return;
	for (index = 0; index < test_key_count; index++)
		vm_visit_value(visitor, &test_keys[index]);
}

/* Collects every dead cell, the fixed ones (shapes) too. */
static void
test_collect(void)
{
	struct vm_cover cover;

	/* A task of its own, with nothing running under it. */
	cover = vm_cover_task_begin(test_heap);
	vm_heap_collect_covered(test_heap, cover);
	vm_cover_task_end(test_heap, cover);
}

/* The next of the random numbers (a 32-bit xorshift). */
static uint32_t
test_random(void)
{
	uint32_t state;

	state = test_random_state;
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	test_random_state = state;

	/* The new state is the number. */
	return state;
}

/* Makes the keys of a run: atoms of a prefix and a number, and an array index now and then. */
static void
test_make_keys(
	uint32_t count,
	const char *prefix)
{
	struct vm_string *atom;
	char name[32];
	uint32_t index;

	/* The keys are kept from the first, for making one may collect. */
	test_key_count = 0;
	test_keys_kept = 1;
	for (index = 0; index < count; index++) {
		if (index % TEST_INDEX_EVERY == TEST_INDEX_EVERY - 1U) {
			test_keys[index] = vm_value_int32((int32_t)(100000U + index));
		} else {
			snprintf(name, sizeof(name), "%s%u", prefix, index);
			atom = vm_atom_from_ascii(test_heap, name);
			if (atom == NULL) {
				printf("no memory for a key\n");
				exit(2);
			}
			test_keys[index] = vm_value_cell(atom);
		}
		test_key_count = index + 1U;
	}
}

/* Empties the model. */
static void
model_clear(void)
{
	uint32_t index;

	/* No slot and no key. */
	test_model.count = 0;
	test_model.live = 0;
	for (index = 0; index < TEST_KEYS; index++)
		test_model.slot_of[index] = -1;
}

/* Notes a key the model did not have in a new slot. */
static void
model_add(
	uint32_t key,
	uint32_t attributes)
{
	uint32_t slot;

	slot = test_model.count;
	if (slot >= TEST_SLOTS) {
		printf("too many slots\n");
		exit(2);
	}
	test_model.key_of[slot] = key;
	test_model.attributes[slot] = attributes;
	test_model.holds[slot] = 1;
	test_model.slot_of[key] = (int32_t)slot;
	test_model.count++;
	test_model.live++;
}

/* Notes that a key the model has is deleted; its slot stays, holding nothing. */
static void
model_delete(
	uint32_t key)
{
	test_model.holds[test_model.slot_of[key]] = 0;
	test_model.slot_of[key] = -1;
	test_model.live--;
}

/* Compares what the layout finds of one key with the model. */
static void
model_look_key(
	uint32_t key,
	const char *what)
{
	uint32_t slot;
	uint32_t attributes;
	int32_t wanted;
	int found;

	wanted = test_model.slot_of[key];
	slot = 0;
	attributes = 0;
	found = vm_shape_find(test_shape, test_keys[key], &slot, &attributes);
	if (wanted < 0) {
		test_check(!found, what);
		return;
	}
	test_check(found && slot == (uint32_t)wanted && attributes == test_model.attributes[wanted], what);
}

/* Compares everything the layout says with the model. */
static void
model_look(
	const char *what)
{
	struct vm_shape *next;
	uint32_t index;
	uint32_t slot;
	uint32_t listed;
	uint32_t count;
	int is_own;
	int agree;

	/* The counts. */
	is_own = vm_shape_is_own(test_shape);
	test_check(is_own, what);
	count = vm_shape_slot_count(test_shape);
	test_check(count == test_model.count, what);
	count = vm_shape_count(test_shape);
	test_check(count == test_model.live, what);

	/* Every key, those it has and those it has not. */
	for (index = 0; index < test_key_count; index++)
		model_look_key(index, what);

	/* The list, in the order of the slots. */
	vm_shape_keys(test_shape, test_listed_keys, test_listed_slots, test_listed_attributes);
	listed = 0;
	agree = 1;
	for (slot = 0; slot < test_model.count; slot++) {
		if (!test_model.holds[slot])
			continue;
		if (test_listed_keys[listed] != test_keys[test_model.key_of[slot]])
			agree = 0;
		if (test_listed_slots[listed] != slot)
			agree = 0;
		if (test_listed_attributes[listed] != test_model.attributes[slot])
			agree = 0;
		listed++;
	}
	test_check(agree && listed == test_model.live, what);

	/* It is on no transition. */
	next = vm_shape_next(test_shape, test_keys[0], VM_PROPERTY_DEFAULT);
	test_check(next == NULL, what);
}

/* Adds a key to a layout no cache knows: it takes it where it is. */
static void
test_add(
	uint32_t key,
	uint32_t attributes,
	const char *what)
{
	struct vm_shape *added;

	added = vm_shape_add(test_heap, test_shape, test_keys[key], attributes);
	test_check(added == test_shape, what);
	if (added != NULL)
		test_shape = added;
	model_add(key, attributes);
}

/* Deletes a key from a layout no cache knows. */
static void
test_delete(
	uint32_t key,
	const char *what)
{
	struct vm_shape *deleted;

	deleted = vm_shape_delete(test_heap, test_shape, test_keys[key]);
	test_check(deleted == test_shape, what);
	if (deleted != NULL)
		test_shape = deleted;
	model_delete(key);
}

/* Gives a key of a layout no cache knows other attributes. */
static void
test_change(
	uint32_t key,
	uint32_t attributes,
	const char *what)
{
	struct vm_shape *changed;

	changed = vm_shape_set_attributes(test_heap, test_shape, test_keys[key], attributes);
	test_check(changed == test_shape, what);
	if (changed != NULL)
		test_shape = changed;
	test_model.attributes[test_model.slot_of[key]] = attributes;
}

/* Makes a layout of its own of the first count keys, and the model of it. */
static void
test_make(
	uint32_t count)
{
	struct vm_shape *root;
	uint32_t index;

	/* The lists, which the layout copies. */
	model_clear();
	for (index = 0; index < count; index++) {
		test_made_keys[index] = test_keys[index];
		test_made_attributes[index] = index & TEST_ATTRIBUTES;
		model_add(index, test_made_attributes[index]);
	}

	/* The layout, of an ordinary object. */
	root = vm_shape_root(test_heap, VM_SLOT_BASE(struct vm_object));
	test_shape = vm_shape_own_make(test_heap, root, test_made_keys, test_made_attributes, count);
	if (test_shape == NULL) {
		printf("no memory for a layout\n");
		exit(2);
	}
	memset(test_made_keys, 0, sizeof(test_made_keys));
}

/* The cases of a layout of about keys keys, and of half as many again that it may take. */
static void
test_run(
	uint32_t keys)
{
	uint32_t universe;
	uint32_t half;
	uint32_t index;
	uint32_t key;
	uint32_t choice;
	uint32_t slot_base;
	uint32_t root_base;

	universe = keys + keys / 2U;
	test_make_keys(universe, "k");

	/* Half made at once, the other half added one at a time. */
	half = keys / 2U;
	test_make(half);
	model_look("made");
	slot_base = vm_shape_slot_base(test_shape);
	root_base = VM_SLOT_BASE(struct vm_object);
	test_check(slot_base == root_base, "the slots begin where the object's do");
	for (index = half; index < keys; index++)
		test_add(index, VM_PROPERTY_DEFAULT, "added where it is");
	model_look("grown");

	/* One deleted in the middle, then the last one: the count of slots stays. */
	test_delete(half, "a middle key deleted");
	model_look("middle deleted");
	test_delete(keys - 1U, "the last key deleted");
	model_look("last deleted");
	test_check(vm_shape_slot_count(test_shape) == keys, "deleting keeps the slots");

	/* The deleted keys take new slots. */
	test_add(half, TEST_ATTRIBUTES, "a deleted key added again");
	test_add(keys - 1U, 0U, "the last key added again");
	model_look("added again");
	test_check(vm_shape_slot_count(test_shape) == keys + 2U, "a key added again takes a new slot");

	/* Other attributes, at the same slot. */
	test_change(0U, 0U, "attributes of the first key");
	test_change(half, VM_PROPERTY_ENUMERABLE, "attributes of a key added again");
	test_change(keys / 3U, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE, "attributes of a middle key");
	model_look("attributes");

	/* A long mix: a key the layout lacks is added, one it has is deleted or changed. */
	test_random_state = TEST_SEED + keys;
	for (index = 0; index < TEST_STEPS; index++) {
		key = test_random() % universe;
		choice = test_random();
		if (test_model.slot_of[key] < 0) {
			test_add(key, choice & TEST_ATTRIBUTES, "mixed add");
		} else if ((choice & 0x100U) != 0U) {
			test_delete(key, "mixed delete");
		} else {
			test_change(key, choice & TEST_ATTRIBUTES, "mixed change");
		}
		model_look_key(key, "mixed step");
		if (index % TEST_LOOK_EVERY == 0U)
			model_look("mixed");
	}
	model_look("mixed end");

	/* The layout and its keys outlive a collection. */
	test_collect();
	model_look("after a collection");

	/* One a cache knows changes in a new cell. */
	for (index = 0; index < universe; index++) {
		if (test_model.slot_of[index] < 0)
			break;
	}
	test_check(index < universe, "a key the layout lacks is left");
	if (index < universe)
		test_remembered(index);
}

/* A remembered layout moves to a new cell on each kind of change, and changes where it is again until remembered again. */
static void
test_remembered(
	uint32_t key)
{
	struct vm_shape *old;
	struct vm_shape *changed;
	uint32_t slot;
	uint32_t attributes;
	uint32_t count;
	uint32_t old_count;
	int found;
	int is_own;

	/* Adding. */
	old = test_shape;
	old_count = vm_shape_slot_count(old);
	vm_shape_remember(test_shape);
	changed = vm_shape_add(test_heap, test_shape, test_keys[key], VM_PROPERTY_DEFAULT);
	test_check(changed != NULL && changed != old, "a remembered layout adds in a new cell");
	if (changed == NULL)
		return;
	test_shape = changed;
	model_add(key, VM_PROPERTY_DEFAULT);
	count = vm_shape_slot_count(old);
	test_check(count == old_count, "the old cell keeps its count of slots");
	is_own = vm_shape_is_own(old);
	test_check(!is_own, "the old cell has no lists left");
	found = vm_shape_find(old, test_keys[key], &slot, &attributes);
	test_check(!found, "only the new cell has the key");
	model_look("added to a remembered layout");

	/* The new cell is not remembered: it changes where it is. */
	test_change(key, 0U, "the new cell changes where it is");

	/* Other attributes. */
	old = test_shape;
	vm_shape_remember(test_shape);
	changed = vm_shape_set_attributes(test_heap, test_shape, test_keys[key], VM_PROPERTY_WRITABLE);
	test_check(changed != NULL && changed != old, "a remembered layout changes attributes in a new cell");
	if (changed == NULL)
		return;
	test_shape = changed;
	test_model.attributes[test_model.slot_of[key]] = VM_PROPERTY_WRITABLE;
	model_look("attributes of a remembered layout");

	/* Deleting. */
	old = test_shape;
	old_count = vm_shape_slot_count(old);
	vm_shape_remember(test_shape);
	changed = vm_shape_delete(test_heap, test_shape, test_keys[key]);
	test_check(changed != NULL && changed != old, "a remembered layout deletes in a new cell");
	if (changed == NULL)
		return;
	test_shape = changed;
	model_delete(key);
	count = vm_shape_slot_count(old);
	test_check(count == old_count, "the old cell of a deletion keeps its count of slots");
	model_look("deleted from a remembered layout");

	/* The old cells die, the one in use stays. */
	test_collect();
	model_look("after the old cells died");
}

/* No memory at any allocation leaves the layout as it was, or makes none. */
static void
test_refused(void)
{
	struct vm_shape *root;
	struct vm_shape *made;
	struct vm_shape *added;
	struct vm_shape *old;
	uint32_t attempt;
	uint32_t index;

	test_make_keys(40U, "r");
	test_shape = NULL;
	root = vm_shape_root(test_heap, VM_SLOT_BASE(struct vm_object));
	for (index = 0; index < 20U; index++) {
		test_made_keys[index] = test_keys[index];
		test_made_attributes[index] = VM_PROPERTY_DEFAULT;
	}

	/* Making one: the structure, the two lists, the table and its entries, each of which may fail. */
	test_failed_allocations = 0;
	made = NULL;
	for (attempt = 1; attempt <= 16U && made == NULL; attempt++) {
		test_fail_at = attempt;
		made = vm_shape_own_make(test_heap, root, test_made_keys, test_made_attributes, 20U);
		test_fail_at = 0;
	}
	test_check(made != NULL, "a layout is made once memory is there");
	test_check(test_failed_allocations == 5U, "five allocations of a layout can fail");

	/* Eight keys fill the lists and half of sixteen entries: a ninth grows both lists and the table. */
	test_make(8U);
	old = test_shape;
	test_failed_allocations = 0;
	added = NULL;
	for (attempt = 1; attempt <= 16U && added == NULL; attempt++) {
		test_fail_at = attempt;
		added = vm_shape_add(test_heap, test_shape, test_keys[8], VM_PROPERTY_DEFAULT);
		test_fail_at = 0;
		if (added == NULL)
			model_look("no memory leaves the layout as it was");
	}
	test_check(added == old, "the ninth key is added once memory is there");
	test_check(test_failed_allocations == 3U, "three allocations of a growth can fail");
	model_add(8U, VM_PROPERTY_DEFAULT);
	model_look("added after no memory");
}

/* The keys only the layout holds, those of its deleted slots too, outlive a collection. */
static void
test_held(void)
{
	struct vm_string *atom;
	char name[32];
	uint32_t index;
	uint32_t slot;
	uint32_t attributes;
	int found;

	/* Atoms the layout takes, some deleted, and then held by nothing but the layout. */
	test_make_keys(64U, "h");
	test_make(64U);
	for (index = 0; index < 64U; index += 4U)
		test_delete(index, "held: delete");
	test_keys_kept = 0;
	test_collect();

	/* The same names give the same atoms, which the layout finds where they were. */
	for (index = 0; index < 64U; index++) {
		if (index % TEST_INDEX_EVERY == TEST_INDEX_EVERY - 1U)
			continue;
		snprintf(name, sizeof(name), "h%u", index);
		atom = vm_atom_from_ascii(test_heap, name);
		if (atom == NULL) {
			printf("no memory for a key\n");
			exit(2);
		}
		slot = 0;
		attributes = 0;
		found = vm_shape_find(test_shape, vm_value_cell(atom), &slot, &attributes);
		if (index % 4U == 0U) {
			test_check(!found, "held: a deleted key is not found");
		} else {
			test_check(found && slot == index, "held: a key is where it was");
		}
	}

	/* The table grows over the keys of the deleted slots, which are still there to read. */
	test_keys_kept = 1;
	test_make_keys(64U, "h");
	for (index = 64U; index < 256U; index++) {
		snprintf(name, sizeof(name), "more%u", index);
		atom = vm_atom_from_ascii(test_heap, name);
		if (atom == NULL) {
			printf("no memory for a key\n");
			exit(2);
		}
		test_keys[index] = vm_value_cell(atom);
		test_key_count = index + 1U;
		test_add(index, VM_PROPERTY_DEFAULT, "held: add after the collection");
	}
	model_look("held: grown");
}

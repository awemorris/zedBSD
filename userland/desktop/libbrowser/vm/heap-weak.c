/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The references of the heap of vm/cell.h that do not keep a cell alive: the
 * ephemerons of the tables, and the weak slots of C code.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * An ephemeron holds its value only while its table and its key are reached
 * by other ways, and that may be the value of another one.  So a collection
 * first does all else, and links the tables it comes to.  Then it looks at the
 * ephemerons again and again: the value of a key that has been reached is
 * reached too, with all it refers to, which may be further keys and further
 * tables.  It ends with a look that finds nothing new, and what has no reached
 * key by then is dead.
 *
 * Ephemerons that hold one another in a row, in the worst order, take one look
 * for each of them.  A collection therefore looks at all of them twice at most,
 * which is enough as a rule, and then lists those that still wait under the
 * address of their key.  One look is enough when it leaves none that waits and
 * leads to no further table.  From the list on, a cell that is reached has what
 * waits for it moved to the ephemerons whose value is next
 * (heap_index_reached), and every one is looked at once.  Without memory for
 * the list the looks go on.
 *
 * All of this is the same for a copy and for a marking, but for what it is
 * that tells whether a cell has been reached (weak_find), and for what visits
 * the cells (weak_drain).  A copy asks heap_copy_find, which also tells where
 * the cell is now.  A marking asks for the mark of the object in use.  In both
 * a key may be a stale object, and what waits is then listed under the object
 * in use, for that one is moved or marked.  After a marking the stale ones are
 * freed, so that every slot here is given the one in use.
 *
 * A table that is not young is remembered while a key or a value of it is.
 * The weak slots have their own list instead, whose first part has those that
 * refer to young cells, so that a copy looks at no other.  A slot is moved to
 * the other part and taken off by changing places, which takes no memory; each
 * slot says where it is.  One that died stays in the list with the empty value
 * until its owner takes it off, which the finalize of a body may do at the end
 * of any collection.
 *
 * Nothing here calls itself, and nothing here can fail but vm_weak_add.
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"

#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* How often a collection looks at all the ephemerons before it lists those that wait. */
#define WEAK_ROUNDS		2U

/* The ephemerons the first list has room for; one that is full is replaced by one of twice the size. */
#define WEAK_INDEX_FIRST	((size_t)1024U)

/* The chains of a list: this many for each ephemeron it has room for. */
#define WEAK_INDEX_HEADS	((size_t)2U)

/* What a collection knows of an ephemeron. */
enum weak_state {
	/* The value is reached, or no cell, or the place is free. */
	WEAK_DONE,
	/* The key is reached and the value is not. */
	WEAK_READY,
	/* Neither is. */
	WEAK_WAITS
};

/* An ephemeron whose key was not reached when it was listed. */
struct weak_wait {
	/* The object in use, or another cell; NULL when it has been reached.  In a copy it is where the cell was before. */
	struct vm_cell *key;
	/* The cell the slot of the value is in. */
	struct vm_cell *table;
	vm_value *value;
	/* The number of the next one of the chain, or of those whose key was reached, from 1; 0 ends it. */
	uint32_t next;
	uint32_t reserved;
};

/*
 * The ephemerons that wait, by the address of their key.
 *
 * It is one allocation: this record, capacity places, and the heads of the
 * chains, the number of which is a power of two.
 */
struct heap_index {
	/* The first of the linked tables that have been looked at for it; those before that one were reached since. */
	struct vm_cell *tables;
	struct weak_wait *waits;
	uint32_t *heads;
	/* The first of those whose key was reached and whose value was not visited since. */
	uint32_t ready;
	uint32_t reserved;
	size_t count;
	size_t capacity;
	size_t head_count;
};

/* The places of a list are as aligned as the memory of the C library. */
_Static_assert(sizeof(struct heap_index) % 8U == 0U, "the places follow the record");

/* Forward declarations. */
static void weak_bring(struct vm_visitor *visitor);
static int weak_round(struct vm_visitor *visitor);
static int weak_round_table(struct vm_visitor *visitor, struct vm_cell *table, int *waits);
static void weak_drain(struct vm_visitor *visitor);
static enum weak_state weak_state_of(const struct heap_space *space, const vm_value *entry, struct vm_cell **key);
static int weak_find(const struct heap_space *space, vm_value value, vm_value *now);
static int weak_index_run(struct vm_visitor *visitor);
static int weak_index_table(struct vm_visitor *visitor, struct vm_cell *table);
static int weak_index_add(struct heap_space *space, struct vm_cell *key, struct vm_cell *table, vm_value *value);
static int weak_index_grow(struct heap_space *space);
static size_t weak_index_head(const struct heap_index *index, const struct vm_cell *key);
static void weak_index_release(struct heap_space *space);
static void weak_settle_tables(struct heap_space *space);
static void weak_settle_table(struct heap_space *space, struct vm_cell *table);
static void weak_remember(struct heap_space *space, struct vm_cell *table);
static void weak_place(struct heap_space *space, struct vm_weak *weak, size_t index);
static void weak_swap(struct heap_space *space, size_t first, size_t second);

/*
 * Follows a value weakly: weak->value is the value from here on, that of the
 * cell wherever it moves to, until the cell dies.
 *
 * weak is all zero, or was taken off before.  It never collects.  Returns 0,
 * or ENOMEM: weak is all zero then.
 */
int
vm_weak_add(
	struct vm_heap *heap,
	struct vm_weak *weak,
	vm_value value)
{
	struct heap_space *space;
	int forbidden;
	int is_cell;
	int owned;
	int young;
	int fail;
	int error;

	/* One that is in the list already would stay there when it is taken off once. */
	assert(weak->place == 0U);

	/* A copy frees an owned body, and would not empty the slot. */
	is_cell = vm_value_is_cell(value);
	if (is_cell) {
		owned = vm_cell_is_owned(vm_value_as_cell(value));
		assert(!owned);
		(void)owned;
	}

	/* No collection finds the list longer than it was, and no thread that only borrows the engine's data changes it. */
	space = heap_space_of(heap);
	assert(!space->collecting);
	forbidden = heap_is_forbidden();
	assert(!forbidden);
	(void)forbidden;

	/* A test may have the call itself fail, whether the list has a place or not. */
	weak->value = VM_VALUE_EMPTY;
	fail = heap_fail_now(space);
	error = ENOMEM;
	if (!fail)
		error = heap_list_need(space, &space->weaks, 1U);

	/* A collection may free some memory at its next place. */
	if (error != 0) {
		heap_short_raise(space);
		return ENOMEM;
	}

	/* The last place is the slot's. */
	weak->value = value;
	weak_place(space, weak, space->weaks.count);
	space->weaks.count++;

	/* The copies look for it when its cell may move. */
	young = vm_value_is_young(heap, value);
	if (young) {
		weak_swap(space, weak->place - 1U, space->weak_young);
		space->weak_young++;
	}

	/* Succeeded: the collections correct it. */
	return 0;
}

/*
 * Ends the following of a value.  weak is all zero afterwards; one that was
 * never added, or not since it was taken off, is passed over.
 */
void
vm_weak_remove(
	struct vm_heap *heap,
	struct vm_weak *weak)
{
	struct heap_space *space;
	size_t index;
	int forbidden;

	/* It is in no list. */
	if (weak->place == 0U)
		return;

	/* The list is that of all threads. */
	forbidden = heap_is_forbidden();
	assert(!forbidden);
	(void)forbidden;

	/* A slot that was copied or moved by its owner is not the one the list has. */
	space = heap_space_of(heap);
	index = weak->place - 1U;
	assert(index < space->weaks.count);
	assert(space->weaks.items[index] == weak);

	/* The last one of the first part takes its place there, so that the hole is in the other part. */
	if (index < space->weak_young) {
		space->weak_young--;
		weak_swap(space, index, space->weak_young);
		index = space->weak_young;
	}

	/* And the last of all fills that. */
	space->weaks.count--;
	weak_swap(space, index, space->weaks.count);

	/* The owner may add it again, or free it. */
	weak->value = VM_VALUE_EMPTY;
	weak->place = 0;
}

/*
 * Links a table with ephemerons that the collection has reached, for a look at
 * them when all else is done.  A collection comes with each table once.
 */
void
heap_weak_reached(
	struct heap_space *space,
	struct vm_cell *table)
{
	struct vm_weak_table *head;

	/* The tables reached last come first, which is how those that were not looked at yet are told. */
	head = (struct vm_weak_table *)(void *)table;
	head->next_weak = space->weak_tables;
	space->weak_tables = table;
}

/*
 * Copies what the ephemerons of the reached tables hold, when the copy has
 * come to the end of all else, and corrects or empties each of them and the
 * weak slots.  No table is linked afterwards, and there is no list of those
 * that waited.
 */
void
heap_weak_copied(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct vm_weak *weak;
	size_t index;
	int young;

	/* A marking begins after the copy, and has settled its own before the next; so its list is never there with this one. */
	space = heap_space_of(visitor->heap);
	assert(space->index == NULL);
	weak_bring(visitor);

	/* The list has the places the cells were moved from. */
	weak_index_release(space);

	/* The keys that are still where they were are dead. */
	weak_settle_tables(space);

	/* So are the cells of the weak slots; one that was tenured is looked at by the markings alone from here on, and so is a dead one. */
	index = 0;
	while (index < space->weak_young) {
		weak = space->weaks.items[index];
		(void)weak_find(space, weak->value, &weak->value);
		young = vm_value_is_young(visitor->heap, weak->value);
		if (young) {
			index++;
		} else {
			space->weak_young--;
			weak_swap(space, index, space->weak_young);
		}
	}
}

/*
 * Marks what the ephemerons of the reached tables hold, when everything that
 * was marked so far has been visited; nothing is left to visit afterwards.
 *
 * It may be called again when more has been marked: the tables stay linked,
 * and so does the list of the ephemerons that wait, if there is one.
 */
void
heap_weak_marked(
	struct vm_visitor *visitor)
{
	struct heap_space *space;

	/* What was marked since the last time has been visited, but for the values that waited for it. */
	space = heap_space_of(visitor->heap);
	assert(space->stack.count == 0U && !space->stack_overflowed);
	(void)space;
	weak_bring(visitor);
}

/*
 * Takes what waits for a key, which has just been reached, out of its chain:
 * the values are visited later (weak_drain).  It is called once for each cell
 * that is reached while there is a list, with the address the cell had before
 * when a copy has moved it.
 *
 * It visits nothing itself, for its callers are in the midst of a visit.
 */
void
heap_index_reached(
	struct heap_space *space,
	const struct vm_cell *key)
{
	struct heap_index *index;
	struct weak_wait *wait;
	uint32_t *link;
	uint32_t number;

	/* The chain has other keys, too, which stay in it. */
	index = space->index;
	link = &index->heads[weak_index_head(index, key)];
	while (*link != 0U) {
		number = *link;
		wait = &index->waits[number - 1U];
		if (wait->key != key) {
			link = &wait->next;
			continue;
		}

		/* It is the first of the others from here on. */
		*link = wait->next;
		wait->key = NULL;
		wait->next = index->ready;
		index->ready = number;
	}
}

/*
 * Ends the ephemerons and the weak slots of what a marking has not reached,
 * and gives the slots of the others the objects in use.  It is called when no
 * cell is marked any more and none is freed yet; no table is linked
 * afterwards, and the list of those that waited is gone.
 *
 * It marks nothing.
 */
void
heap_weak_settle(
	struct heap_space *space)
{
	struct vm_weak *weak;
	size_t index;
	int young;

	/* The list has addresses of cells that are about to be freed. */
	weak_index_release(space);

	/* The tables; a dead one is not linked, and goes with all it has. */
	weak_settle_tables(space);

	/* The weak slots; which of them refer to young cells is asked anew, for the object in use may be young where the stale one was not. */
	space->weak_young = 0;
	for (index = 0; index < space->weaks.count; index++) {
		weak = space->weaks.items[index];
		(void)weak_find(space, weak->value, &weak->value);
		young = vm_value_is_young((struct vm_heap *)(void *)space, weak->value);
		if (young) {
			weak_swap(space, index, space->weak_young);
			space->weak_young++;
		}
	}
}

/* Visits the values whose key is reached, with all they lead to, until every ephemeron of the reached tables was looked at with what is reached in the end. */
static void
weak_bring(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	unsigned round;
	int any;
	int error;

	/* Most are done after a look or two. */
	space = heap_space_of(visitor->heap);
	if (space->index == NULL) {
		for (round = 0; round < WEAK_ROUNDS; round++) {
			any = weak_round(visitor);
			if (!any)
				return;
		}

		/* The rest wait in a list from here on. */
		(void)weak_index_grow(space);
	}

	/* What has waited there comes with its key; the tables that were reached since are still to be looked at. */
	if (space->index != NULL) {
		error = weak_index_run(visitor);
		if (error == 0)
			return;
	}

	/* Without memory for that only looks at all of them are left; each but the last reaches a cell, so that this ends. */
	do {
		any = weak_round(visitor);
	} while (any);
}

/* Looks at all the ephemerons once, and visits the values whose key has been reached, with all they lead to; tells whether another look may find more. */
static int
weak_round(
	struct vm_visitor *visitor)
{
	const struct vm_weak_table *head;
	struct heap_space *space;
	struct vm_cell *first;
	struct vm_cell *table;
	int found;
	int waits;
	int any;

	/* The tables that are reached meanwhile are linked before these, and are the next round's. */
	space = heap_space_of(visitor->heap);
	first = space->weak_tables;
	waits = 0;
	any = 0;
	for (table = first; table != NULL; table = head->next_weak) {
		found = weak_round_table(visitor, table, &waits);
		if (found)
			any = 1;

		/* The link stays as it is until the ephemerons are settled. */
		head = (const struct vm_weak_table *)(const void *)table;
	}

	/* When there was none every ephemeron was looked at with what is reached in the end. */
	if (!any)
		return 0;

	/* What it led to matters to those that were seen to wait, and to the tables that nobody has looked at yet. */
	return waits || space->weak_tables != first;
}

/* Does so for one table, and tells whether it had one whose key has been reached; waits is set when it had one that waits for its key. */
static int
weak_round_table(
	struct vm_visitor *visitor,
	struct vm_cell *table,
	int *waits)
{
	struct heap_space *space;
	struct vm_weak_span span;
	struct vm_cell *key;
	vm_value *entry;
	enum weak_state state;
	size_t index;
	int any;

	/* The table was moved before it was linked, and is not moved again. */
	space = heap_space_of(visitor->heap);
	table->type->weak->span(table, &span);
	any = 0;
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		state = weak_state_of(space, entry, &key);
		if (state == WEAK_WAITS)
			*waits = 1;

		/* It is as before, unless its key has been reached now. */
		if (state != WEAK_READY)
			continue;

		/* The visit of all that this leads to has another owner in the visitor each time. */
		visitor->owner = table;
		vm_visit_value(visitor, &entry[1]);
		weak_drain(visitor);
		any = 1;
	}

	/* Whether a value was reached by its key. */
	return any;
}

/* Visits what has been reached and not visited yet, and the values that waited for it, until nothing is left. */
static void
weak_drain(
	struct vm_visitor *visitor)
{
	struct heap_index *index;
	struct weak_wait *wait;

	/* The cells first, each of which may be a key. */
	index = heap_space_of(visitor->heap)->index;
	for (;;) {
		if (visitor->phase == HEAP_PHASE_COPY) {
			(void)heap_copy_drain(visitor);
		} else {
			heap_mark_drain(visitor);
		}

		/* Nothing waited for them. */
		if (index == NULL || index->ready == 0U)
			return;

		/* The visit of a value may make further ones ready, but visits no other cell yet. */
		while (index->ready != 0U) {
			wait = &index->waits[index->ready - 1U];
			index->ready = wait->next;

			/* The slot is the table's, which is remembered when a marking stores a young object in it for a stale one; the settling of the table does so once more. */
			visitor->owner = wait->table;
			vm_visit_value(visitor, wait->value);
		}
	}
}

/* Tells what is to be done about an ephemeron; key is the cell it waits for with WEAK_WAITS. */
static enum weak_state
weak_state_of(
	const struct heap_space *space,
	const vm_value *entry,
	struct vm_cell **key)
{
	vm_value now;
	int found;

	/* A place without a key is free. */
	if (entry[0] == VM_VALUE_EMPTY)
		return WEAK_DONE;

	/* The value was reached, by whatever way, or is nothing to visit; the slot is corrected in the end. */
	found = weak_find(space, entry[1], &now);
	if (found)
		return WEAK_DONE;

	/* The key was reached, or never dies. */
	found = weak_find(space, entry[0], &now);
	if (found)
		return WEAK_READY;

	/* It may be reached later, and the object in use is what is moved or marked then; nothing on the way to that has been moved, or the key would be found. */
	*key = vm_value_as_cell(vm_cell_newest(entry[0]));
	return WEAK_WAITS;
}

/*
 * Tells whether the cell a value refers to has been reached by the collection
 * that runs, and stores in now the value that refers to it from here on; now
 * is VM_VALUE_EMPTY when it was not reached.  A value that refers to no cell
 * counts as reached.
 */
static int
weak_find(
	const struct heap_space *space,
	vm_value value,
	vm_value *now)
{
	int is_cell;
	int found;

	/* While a copy runs it is the one to know, and the other collection is not running. */
	if (space->to_next != NULL) {
		found = heap_copy_find(space, value, now);
		return found;
	}

	/* What is no cell stays. */
	*now = vm_cell_newest(value);
	is_cell = vm_value_is_cell(*now);
	if (!is_cell)
		return 1;

	/* So does a cell that was marked; the mark is that of the object in use, as for every slot. */
	found = heap_is_marked(space, vm_value_as_cell(*now));
	if (found)
		return 1;

	/* Nothing that was visited so far refers to it. */
	*now = VM_VALUE_EMPTY;
	return 0;
}

/*
 * Lists the ephemerons of the tables that were not looked at for the list yet,
 * and visits what is reached by them, until no table is left.
 *
 * Returns 0, or ENOMEM: there is no list then, and nothing left to visit, but
 * ephemerons may wait whose key has been reached.
 */
static int
weak_index_run(
	struct vm_visitor *visitor)
{
	const struct vm_weak_table *head;
	struct heap_space *space;
	struct vm_cell *first;
	struct vm_cell *table;
	int error;

	/* What waited for the cells that were reached since the last time comes first. */
	space = heap_space_of(visitor->heap);
	weak_drain(visitor);

	/* The tables reached since are linked before the others. */
	while (space->weak_tables != space->index->tables) {
		first = space->weak_tables;
		for (table = first; table != space->index->tables; table = head->next_weak) {
			error = weak_index_table(visitor, table);
			if (error != 0) {
				weak_index_release(space);
				weak_drain(visitor);
				return error;
			}

			/* None is linked while no cell is visited. */
			head = (const struct vm_weak_table *)(const void *)table;
		}

		/* The visits may come to further tables. */
		space->index->tables = first;
		weak_drain(visitor);
	}

	/* Succeeded: whatever is reached from here on brings what waits for it along. */
	return 0;
}

/* Lists the ephemerons of a table that wait for their key, and has the values of the others reached, which are visited later: 0, or ENOMEM. */
static int
weak_index_table(
	struct vm_visitor *visitor,
	struct vm_cell *table)
{
	struct heap_space *space;
	struct vm_weak_span span;
	struct vm_cell *key;
	vm_value *entry;
	enum weak_state state;
	size_t index;
	int error;

	/* Whether a key was reached is asked when it is listed, and one that is reached after that has it taken off the list again: none is missed between the two. */
	space = heap_space_of(visitor->heap);
	table->type->weak->span(table, &span);
	visitor->owner = table;
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		state = weak_state_of(space, entry, &key);
		if (state == WEAK_READY) {
			vm_visit_value(visitor, &entry[1]);
		} else if (state == WEAK_WAITS) {
			error = weak_index_add(space, key, table, &entry[1]);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: none of the table's is forgotten. */
	return 0;
}

/* Lists an ephemeron under its key: 0, or ENOMEM. */
static int
weak_index_add(
	struct heap_space *space,
	struct vm_cell *key,
	struct vm_cell *table,
	vm_value *value)
{
	struct heap_index *index;
	struct weak_wait *wait;
	size_t head;
	int error;

	/* A full list is replaced. */
	if (space->index->count == space->index->capacity) {
		error = weak_index_grow(space);
		if (error != 0)
			return error;
	}

	/* The next place. */
	index = space->index;
	wait = &index->waits[index->count];
	wait->key = key;
	wait->table = table;
	wait->value = value;
	wait->reserved = 0;
	index->count++;

	/* It is the first of its chain, by its number from 1. */
	head = weak_index_head(index, key);
	wait->next = index->heads[head];
	index->heads[head] = (uint32_t)index->count;
	return 0;
}

/*
 * Makes the list, or replaces it by one of twice the size: 0, or ENOMEM, and
 * then it is as it was.
 */
static int
weak_index_grow(
	struct heap_space *space)
{
	const struct heap_index *old;
	struct heap_index *made;
	struct weak_wait *wait;
	size_t capacity;
	size_t place;
	size_t number;
	size_t head;

	/* The first one, or twice what there is. */
	old = space->index;
	capacity = WEAK_INDEX_FIRST;
	if (old != NULL)
		capacity = old->capacity * 2U;

	/* Refuses a number that the links cannot say, and a size that would wrap. */
	place = sizeof(*wait) + WEAK_INDEX_HEADS * sizeof(*made->heads);
	if (capacity > UINT32_MAX / 2U || capacity > (SIZE_MAX - sizeof(*made)) / place)
		return ENOMEM;

	/* The record, the places and the heads are one allocation. */
	made = heap_memory_take(space, sizeof(*made) + capacity * place);
	if (made == NULL)
		return ENOMEM;

	/* Nothing is listed. */
	made->tables = NULL;
	made->ready = 0;
	made->reserved = 0;
	made->waits = (struct weak_wait *)(void *)(made + 1);
	made->heads = (uint32_t *)(void *)(made->waits + capacity);
	made->count = 0;
	made->capacity = capacity;
	made->head_count = capacity * WEAK_INDEX_HEADS;
	memset(made->heads, 0, made->head_count * sizeof(*made->heads));

	/* What the old one has, in chains of the new number of heads, but for those whose key was reached: these are linked by their numbers alone, which stay. */
	if (old != NULL) {
		made->tables = old->tables;
		made->ready = old->ready;
		made->count = old->count;
		memcpy(made->waits, old->waits, old->count * sizeof(*made->waits));
		for (number = 1U; number <= made->count; number++) {
			wait = &made->waits[number - 1U];
			if (wait->key == NULL)
				continue;

			/* The first of its chain. */
			head = weak_index_head(made, wait->key);
			wait->next = made->heads[head];
			made->heads[head] = (uint32_t)number;
		}
	}

	/* Succeeded: the new one takes the place of the old. */
	weak_index_release(space);
	space->index = made;
	return 0;
}

/* Chooses the chain for a key by its address, whose low bits are all alike. */
static size_t
weak_index_head(
	const struct heap_index *index,
	const struct vm_cell *key)
{
	uint64_t bits;

	/* Every bit of the address changes the low ones. */
	bits = (uint64_t)(uintptr_t)key;
	bits ^= bits >> 33;
	bits *= 0xff51afd7ed558ccdULL;
	bits ^= bits >> 33;

	/* The number of the heads is a power of two. */
	return (size_t)bits & (index->head_count - 1U);
}

/* Frees the list, if there is one. */
static void
weak_index_release(
	struct heap_space *space)
{
	/* The cells that are reached without one are not looked for in it. */
	free(space->index);
	space->index = NULL;
}

/* Corrects the ephemerons of all the reached tables, and takes out those whose key was not reached; no table is linked afterwards. */
static void
weak_settle_tables(
	struct heap_space *space)
{
	const struct vm_weak_table *head;
	struct vm_cell *table;

	/* Nothing is visited any more, so that none is added. */
	for (table = space->weak_tables; table != NULL; table = head->next_weak) {
		weak_settle_table(space, table);
		head = (const struct vm_weak_table *)(const void *)table;
	}

	/* The next collection links its own. */
	space->weak_tables = NULL;
}

/* Does so for one table. */
static void
weak_settle_table(
	struct heap_space *space,
	struct vm_cell *table)
{
	const struct vm_weak_table_type *weak;
	struct vm_weak_span span;
	vm_value *entry;
	size_t index;
	size_t died;
	int young;
	int lives;
	int remembered;

	/* A free place has nothing to correct. */
	weak = table->type->weak;
	weak->span(table, &span);
	died = 0;
	remembered = 0;
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		if (entry[0] == VM_VALUE_EMPTY)
			continue;

		/* A dead key takes its value along. */
		lives = weak_find(space, entry[0], &entry[0]);
		if (!lives) {
			entry[1] = VM_VALUE_EMPTY;
			died++;
			continue;
		}

		/* The value was reached for its key. */
		lives = weak_find(space, entry[1], &entry[1]);
		assert(lives);

		/* The next copy has to come to the table for either of the two; the object in use may be young where the stale one was not. */
		young = vm_value_is_young((struct vm_heap *)(void *)space, entry[0]);
		if (!young)
			young = vm_value_is_young((struct vm_heap *)(void *)space, entry[1]);

		/* Either is enough. */
		if (young)
			remembered = 1;
	}

	/* It is found by the set, unless it is young itself. */
	if (remembered)
		weak_remember(space, table);

	/* The table counts what it has. */
	if (died != 0U)
		weak->weed(table, died);
}

/* Has the next copy come to a table that refers to a young cell; one that is young is visited when it is reached. */
static void
weak_remember(
	struct heap_space *space,
	struct vm_cell *table)
{
	int young;

	/* The set has no young cell. */
	young = vm_cell_is_young((struct vm_heap *)(void *)space, table);
	if (!young)
		heap_remember_cell(space, table);
}

/* Puts a weak slot in a place of the list, which the slot says from there on. */
static void
weak_place(
	struct heap_space *space,
	struct vm_weak *weak,
	size_t index)
{
	/* The slot counts from 1, for one that is in no place says 0. */
	space->weaks.items[index] = weak;
	weak->place = index + 1U;
}

/* Has the weak slots of two places change them. */
static void
weak_swap(
	struct heap_space *space,
	size_t first,
	size_t second)
{
	struct vm_weak *weak;

	/* The two may be the same. */
	weak = space->weaks.items[first];
	weak_place(space, space->weaks.items[second], first);
	weak_place(space, weak, second);
}

#endif

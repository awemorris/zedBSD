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
 * for each of them.  A marking therefore looks at all of them twice, which is
 * enough as a rule, and then lists those that still wait under the address of
 * their key.  From there on each cell that is visited brings the values that
 * wait for it along (heap_index_fire), and every ephemeron is looked at once.
 * Without memory for the list the looks go on.  A copy has no such list: the
 * few cells that are young bound how much waits there, and it changes the
 * direction of its looks each time.
 *
 * A copy asks where a young cell is now, or whether it is dead, by
 * heap_copy_find alone.  A marking asks for the mark of the object in use, for
 * a key may be the value of a stale one; and since the stale ones are freed
 * after it, every slot here is given the one in use.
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

#include "vm/heap-space.h"

#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* How often a marking looks at all the ephemerons before it lists those that wait. */
#define WEAK_ROUNDS		2U

/* The ephemerons the first list has room for; one that is full is replaced by one of twice the size. */
#define WEAK_INDEX_FIRST	((size_t)1024U)

/* The chains of a list: this many for each ephemeron it has room for. */
#define WEAK_INDEX_HEADS	((size_t)2U)

/* What a marking knows of an ephemeron. */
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
	/* The object in use, or another cell. */
	struct vm_cell *key;
	/* The cell the slot of the value is in. */
	struct vm_cell *table;
	vm_value *value;
	/* The number of the next one of the chain, from 1; 0 ends it. */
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
	size_t count;
	size_t capacity;
	size_t head_count;
};

/* The places of a list are as aligned as the memory of the C library. */
_Static_assert(sizeof(struct heap_index) % 8U == 0U, "the places follow the record");

/* Forward declarations. */
static void weak_copy_table(struct vm_visitor *visitor, struct vm_cell *table, int backward);
static void weak_copy_settle(struct heap_space *space, struct vm_cell *table);
static int weak_mark_round(struct vm_visitor *visitor);
static int weak_mark_table(struct vm_visitor *visitor, struct vm_cell *table);
static enum weak_state weak_state_of(const struct heap_space *space, const vm_value *entry, struct vm_cell **key);
static int weak_index_run(struct vm_visitor *visitor);
static int weak_index_table(struct vm_visitor *visitor, struct vm_cell *table);
static int weak_index_add(struct heap_space *space, struct vm_cell *key, struct vm_cell *table, vm_value *value);
static int weak_index_grow(struct heap_space *space);
static size_t weak_index_head(const struct heap_index *index, const struct vm_cell *key);
static void weak_index_release(struct heap_space *space);
static void weak_settle_table(struct heap_space *space, struct vm_cell *table);
static int weak_settle_value(const struct heap_space *space, vm_value *slot);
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
	int young;
	int fail;
	int error;

	/* One that is in the list already would stay there when it is taken off once. */
	assert(weak->place == 0U);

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

	/* It is in no list. */
	if (weak->place == 0U)
		return;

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
 * weak slots.  No table is linked afterwards.
 */
void
heap_weak_copied(
	struct vm_visitor *visitor)
{
	struct heap_space *space;
	struct vm_weak_table *head;
	struct vm_weak *weak;
	struct vm_cell *table;
	uint64_t before;
	size_t index;
	int backward;
	int young;

	/* Looks at all of them until nothing was moved meanwhile; what a look moves is a key of another ephemeron, or refers to one, for all the copy can tell. */
	space = heap_space_of(visitor->heap);
	backward = 0;
	do {
		before = space->counts.copied_bytes + space->counts.promoted_bytes;
		for (table = space->weak_tables; table != NULL; table = head->next_weak) {
			weak_copy_table(visitor, table, backward);
			head = (struct vm_weak_table *)(void *)table;
		}

		/* Keys that come in the wrong order for this look come in the right one for the next. */
		backward = !backward;
	} while (space->counts.copied_bytes + space->counts.promoted_bytes != before);

	/* The keys that are still where they were are dead. */
	for (table = space->weak_tables; table != NULL; table = head->next_weak) {
		weak_copy_settle(space, table);
		head = (struct vm_weak_table *)(void *)table;
	}

	/* The next collection links its own. */
	space->weak_tables = NULL;

	/* So are the cells of the weak slots; one that was tenured is looked at by the markings alone from here on, and so is a dead one. */
	index = 0;
	while (index < space->weak_young) {
		weak = space->weaks.items[index];
		(void)heap_copy_find(space, weak->value, &weak->value);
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
	unsigned round;
	int marked;
	int error;

	/* Most are done after a look or two. */
	space = heap_space_of(visitor->heap);
	assert(space->stack.count == 0U && !space->stack_overflowed);
	if (space->index == NULL) {
		for (round = 0; round < WEAK_ROUNDS; round++) {
			marked = weak_mark_round(visitor);
			if (!marked)
				return;
		}

		/* The rest wait in a list from here on. */
		(void)weak_index_grow(space);
	}

	/* What has waited there was marked with its key; the tables that were reached since are still to be looked at. */
	if (space->index != NULL) {
		error = weak_index_run(visitor);
		if (error == 0)
			return;
	}

	/* Without memory for that only looks at all of them are left; each but the last marks a cell, so that this ends. */
	do {
		marked = weak_mark_round(visitor);
	} while (marked);
}

/*
 * Marks the values that wait for a key, which has just been reached and is not
 * visited yet.  It is called once for each cell while there is a list, and
 * nothing is added to the list meanwhile.
 *
 * The visitor's owner is another one afterwards.
 */
void
heap_index_fire(
	struct vm_visitor *visitor,
	struct vm_cell *key)
{
	const struct heap_index *index;
	const struct weak_wait *wait;
	uint32_t number;

	/* The chain has other keys, too. */
	index = heap_space_of(visitor->heap)->index;
	number = index->heads[weak_index_head(index, key)];
	while (number != 0U) {
		wait = &index->waits[number - 1U];
		number = wait->next;
		if (wait->key != key)
			continue;

		/* The slot is the table's, which is remembered when the slot gets a young object for a stale one. */
		visitor->owner = wait->table;
		vm_visit_value(visitor, wait->value);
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
	struct vm_weak_table *head;
	struct vm_weak *weak;
	struct vm_cell *table;
	size_t index;
	int young;

	/* It has addresses of cells that are about to be freed. */
	weak_index_release(space);

	/* The tables; a dead one is not linked, and goes with all it has. */
	for (table = space->weak_tables; table != NULL; table = head->next_weak) {
		weak_settle_table(space, table);
		head = (struct vm_weak_table *)(void *)table;
	}

	/* The next collection links its own. */
	space->weak_tables = NULL;

	/* The weak slots; which of them refer to young cells is asked anew, for the object in use may be young where the stale one was not. */
	space->weak_young = 0;
	for (index = 0; index < space->weaks.count; index++) {
		weak = space->weaks.items[index];
		(void)weak_settle_value(space, &weak->value);
		young = vm_value_is_young((struct vm_heap *)(void *)space, weak->value);
		if (young) {
			weak_swap(space, index, space->weak_young);
			space->weak_young++;
		}
	}
}

/* Copies the values of a table whose keys have been reached, each with all it leads to before the next is looked at. */
static void
weak_copy_table(
	struct vm_visitor *visitor,
	struct vm_cell *table,
	int backward)
{
	struct heap_space *space;
	struct vm_weak_span span;
	vm_value *entry;
	vm_value now;
	size_t index;
	size_t each;
	int young;
	int found;

	/* Nothing in the table moves while its ephemerons are looked at. */
	space = heap_space_of(visitor->heap);
	table->type->weak->span(table, &span);
	for (index = 0; index < span.count; index++) {
		each = index;
		if (backward)
			each = span.count - 1U - index;

		/* A value that is not young is not moved, whatever becomes of its key. */
		entry = &span.first[each * span.stride];
		young = vm_value_is_young(visitor->heap, entry[1]);
		if (!young)
			continue;

		/* A place without a key is free. */
		if (entry[0] == VM_VALUE_EMPTY)
			continue;

		/* The key may still be reached later. */
		found = heap_copy_find(space, entry[0], &now);
		if (!found)
			continue;

		/* The table has the slot, whoever was visited since the last one. */
		visitor->owner = table;
		vm_visit_value(visitor, &entry[1]);
		(void)heap_copy_drain(visitor);
	}
}

/* Corrects the ephemerons of a table at the end of a copy, and takes out those whose key was left behind. */
static void
weak_copy_settle(
	struct heap_space *space,
	struct vm_cell *table)
{
	const struct vm_weak_table_type *weak;
	struct vm_weak_span span;
	vm_value *entry;
	size_t index;
	size_t died;
	int young;
	int found;
	int remembered;

	/* Every value with a key that was reached has been corrected. */
	weak = table->type->weak;
	weak->span(table, &span);
	died = 0;
	remembered = 0;
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		if (entry[0] == VM_VALUE_EMPTY)
			continue;

		/* A dead key takes its value along. */
		found = heap_copy_find(space, entry[0], &entry[0]);
		if (!found) {
			entry[1] = VM_VALUE_EMPTY;
			died++;
			continue;
		}

		/* The next copy has to come to the table for either of the two. */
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

/* Looks at all the ephemerons once, and marks the values whose key has been reached, with all they lead to; tells whether there was one. */
static int
weak_mark_round(
	struct vm_visitor *visitor)
{
	const struct vm_weak_table *head;
	struct vm_cell *table;
	int marked;
	int any;

	/* The tables that are reached meanwhile are linked before these, and are the next round's. */
	any = 0;
	for (table = heap_space_of(visitor->heap)->weak_tables; table != NULL; table = head->next_weak) {
		marked = weak_mark_table(visitor, table);
		if (marked)
			any = 1;

		/* The link stays as it is until the marks are settled. */
		head = (const struct vm_weak_table *)(const void *)table;
	}

	/* When none was marked every ephemeron was looked at with what is reached in the end. */
	return any;
}

/* Does so for one table. */
static int
weak_mark_table(
	struct vm_visitor *visitor,
	struct vm_cell *table)
{
	struct heap_space *space;
	struct vm_weak_span span;
	struct vm_cell *key;
	vm_value *entry;
	enum weak_state state;
	size_t index;
	int any;

	/* Nothing moves in a marking. */
	space = heap_space_of(visitor->heap);
	table->type->weak->span(table, &span);
	any = 0;
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		state = weak_state_of(space, entry, &key);
		if (state != WEAK_READY)
			continue;

		/* The visit of all that this leads to has another owner in the visitor each time. */
		visitor->owner = table;
		vm_visit_value(visitor, &entry[1]);
		heap_mark_drain(visitor);
		any = 1;
	}

	/* Whether a cell was marked. */
	return any;
}

/* Tells what is to be done about an ephemeron in a marking; key is the cell it waits for with WEAK_WAITS. */
static enum weak_state
weak_state_of(
	const struct heap_space *space,
	const vm_value *entry,
	struct vm_cell **key)
{
	const struct vm_cell *value;
	int is_cell;
	int marked;

	/* A place without a key is free. */
	if (entry[0] == VM_VALUE_EMPTY)
		return WEAK_DONE;

	/* The value is nothing to mark. */
	is_cell = vm_value_is_cell(entry[1]);
	if (!is_cell)
		return WEAK_DONE;

	/* Or it was reached; the mark is that of the object in use, as for every slot. */
	value = vm_value_as_cell(vm_cell_newest(entry[1]));
	marked = heap_is_marked(space, value);
	if (marked)
		return WEAK_DONE;

	/* A key that is no cell never dies. */
	is_cell = vm_value_is_cell(entry[0]);
	if (!is_cell)
		return WEAK_READY;

	/* The key is reached when the object in use is. */
	*key = vm_value_as_cell(vm_cell_newest(entry[0]));
	marked = heap_is_marked(space, *key);
	if (marked)
		return WEAK_READY;

	/* It may be reached later. */
	return WEAK_WAITS;
}

/*
 * Lists the ephemerons of the tables that were not looked at for the list yet,
 * and visits what is marked for them, until no table is left.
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

	/* The tables reached since are linked before the others. */
	space = heap_space_of(visitor->heap);
	while (space->weak_tables != space->index->tables) {
		first = space->weak_tables;
		for (table = first; table != space->index->tables; table = head->next_weak) {
			error = weak_index_table(visitor, table);
			if (error != 0) {
				weak_index_release(space);
				heap_mark_drain(visitor);
				return error;
			}

			/* None is linked while nothing is visited. */
			head = (const struct vm_weak_table *)(const void *)table;
		}

		/* All that wait are listed before the first cell is visited that one of them may wait for. */
		space->index->tables = first;
		heap_mark_drain(visitor);
	}

	/* Succeeded: whatever is reached from here on brings what waits for it along. */
	return 0;
}

/* Lists the ephemerons of a table that wait for their key, and marks the values of the others, which are visited later: 0, or ENOMEM. */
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

	/* A key that was marked but is not visited yet counts as reached here, and has nothing listed that it would have to bring along. */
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
	made->waits = (struct weak_wait *)(void *)(made + 1);
	made->heads = (uint32_t *)(void *)(made->waits + capacity);
	made->count = 0;
	made->capacity = capacity;
	made->head_count = capacity * WEAK_INDEX_HEADS;
	memset(made->heads, 0, made->head_count * sizeof(*made->heads));

	/* What the old one has, in chains of the new number of heads. */
	if (old != NULL) {
		made->tables = old->tables;
		made->count = old->count;
		memcpy(made->waits, old->waits, old->count * sizeof(*made->waits));
		for (number = 1U; number <= made->count; number++) {
			wait = &made->waits[number - 1U];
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
	/* A marking that finds none marks the cells without slots as visited at once (vm/heap-old.c). */
	free(space->index);
	space->index = NULL;
}

/* Gives the ephemerons of a table the objects in use after a marking, and takes out those whose key was not reached. */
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
		lives = weak_settle_value(space, &entry[0]);
		if (!lives) {
			entry[1] = VM_VALUE_EMPTY;
			died++;
			continue;
		}

		/* The value was marked for its key. */
		lives = weak_settle_value(space, &entry[1]);
		assert(lives);

		/* The object in use may be young where the stale one was not. */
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

/* Gives a slot the object in use, or the empty value when a marking has not reached that; tells whether it has. */
static int
weak_settle_value(
	const struct heap_space *space,
	vm_value *slot)
{
	int is_cell;
	int marked;

	/* What is no cell stays. */
	*slot = vm_cell_newest(*slot);
	is_cell = vm_value_is_cell(*slot);
	if (!is_cell)
		return 1;

	/* So does a cell that was reached. */
	marked = heap_is_marked(space, vm_value_as_cell(*slot));
	if (marked)
		return 1;

	/* Its cell is about to be freed. */
	*slot = VM_VALUE_EMPTY;
	return 0;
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

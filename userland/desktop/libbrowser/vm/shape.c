/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shapes (hidden classes): the tree of property layouts objects share.
 *
 * A shape is the shape before it plus one step: a property's key and
 * attributes, whose value takes the slot numbered by the count of steps
 * before it, or a mark that says a key is deleted.  Objects made the
 * same way walk the same path from a root shape of the heap (the one of
 * their structure, vm_shape_root) and share every shape on it; the
 * transitions from a shape to the shapes made from it are kept so the path
 * is found again.
 * A shape holds the path before it, and an object holds its shape; a
 * transition does not hold the shape it leads to.  So a layout that no object
 * has any more is freed by the next collection that may free fixed cells,
 * which takes the transitions to it away and has the inline caches forget it
 * (vm_shapes_prune).  The older heap never frees a shape of the tree, which its
 * transitions hold; no own layout (below), on no transition, is made there.
 * Keys are values: an atom, a symbol, or an int32 index.
 *
 * Deleting a key from an object of many slots adds a mark rather than
 * making the path again.  The path then has a dead step for the key (and
 * the mark), so the count of slots (the steps) and the count of
 * properties (the living keys) differ; a key added again after a mark
 * takes a new slot, which leaves the old step dead as well.  A shape of the
 * tree is never changed: a mark is one more shape.
 *
 * An own layout is the layout of one object alone.  It has no parent and no
 * transitions: it keeps the key and the attributes of each slot in lists of
 * its own, with a key table always, and a property added, deleted or given
 * other attributes changes it where it is, so that a change takes no longer
 * for an object of many properties.  An inline cache knows a layout by its
 * address and takes it to stay as it was; so a change of an own layout that a
 * cache knows (vm_shape_remember) moves the lists to a new cell, which the
 * object takes, and leaves the old cell for the cache to miss.
 *
 * Finding a key walks the path back to the root, which is slow for an
 * object of many properties.  A shape of at least SHAPE_TABLE_MIN
 * properties is given a hash table of its path's keys the first time a
 * key is looked up in it.  The table is shared with the shapes before it
 * on the path: an entry whose slot is below a shape's count is that
 * shape's own step, and one at or past it is a later one.  A shape
 * made from the table's last shape takes the table on, one entry longer,
 * so an object that grows a property at a time keeps a single table.
 *
 * Finding a transition goes through a shape's few transitions one by one.
 * A shape with room for SHAPE_TRANSITION_TABLE_MIN of them also has a hash
 * table of their places, in the same allocation after the transitions
 * themselves.  The transitions stay in the order they were made, and the
 * table holds no pointers, only places among them.
 */

#define VM_SLOT_API 1

#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The fewest transitions there is room for: most shapes lead to one other, so the first asks for no more. */
#define SHAPE_TRANSITIONS_MIN	1U

/* The room for transitions (a power of two) from which they are found through a hash table: a ninth one asks for it. */
#define SHAPE_TRANSITION_TABLE_MIN	16U

/* The entries of a transition table for each transition there is room for (a power of two, so that the table is at most half full). */
#define SHAPE_TRANSITION_TABLE_RATIO	2U

/* The fewest properties a shape has before its keys are found through a hash table. */
#define SHAPE_TABLE_MIN		8U

/* The fewest entries of a key table (a power of two, at least twice the keys it holds). */
#define SHAPE_TABLE_ENTRIES_MIN	16U

/* The attributes of a mark, a step that says its key is deleted (no property's attributes use this bit). */
#define SHAPE_DELETED		0x80000000U

/* The fewest slots the lists of a layout of one object alone have room for. */
#define SHAPE_OWN_SLOTS_MIN	8U

/*
 * One entry of a key table: a key on the path, its slot (its place on the
 * path) and its attributes.  An entry whose key is VM_VALUE_EMPTY is free.
 */
struct vm_shape_entry {
	vm_value key;
	uint32_t slot;
	uint32_t attributes;
};

/*
 * A hash table of the keys on the path to its last shape, last.
 *
 * Every shape whose table it is lies on that path, so an entry whose slot
 * is below the shape's count is a step of the shape: a property, or a mark
 * that says the key is deleted.  references counts those shapes; the last
 * one to go frees the table.  duplicates is set when a key is on the path
 * twice (each entry holds the last one), which every mark does, and a
 * shape before the last one then walks its path for a key whose entry is
 * past it.  mask is the entry count less one.  told is the bytes of the table the
 * heap was told of: a lookup makes a table without having the heap, which is
 * told of it when the table takes a key, or at its next marking of every cell.
 *
 * last is NULL once the last shape has been freed.  The entries of its steps
 * stay, at or past the count of every shape that is left, and the table takes
 * no further key: nothing reads what such a key refers to again.
 *
 * The table of an own layout is that layout's alone: last is the layout,
 * references is one, every key it was ever given has an entry (which holds
 * its latest slot, and SHAPE_DELETED when that slot holds nothing), and
 * duplicates is not set.
 */
struct vm_shape_table {
	struct vm_shape *last;
	uint32_t references;
	uint32_t used;
	uint32_t mask;
	uint32_t duplicates;
	size_t told;
	struct vm_shape_entry *entries;
};

/*
 * One transition: the key and attributes added, and the shape they lead to.
 */
struct vm_shape_transition {
	vm_value key;
	uint32_t attributes;
	struct vm_shape *shape;
};

/*
 * The lists of a layout of one object alone: the key and the attributes of
 * each slot (SHAPE_DELETED for a slot that holds nothing).  The layout owns
 * them, and a new cell takes them over when an inline cache knows the one that
 * had them.  capacity is the slots they have room for.
 */
struct vm_shape_own {
	vm_value *keys;
	uint32_t *attributes;
	uint32_t capacity;
};

/*
 * A shape.
 *
 * parent is NULL for the root, whose key is VM_VALUE_EMPTY.  count is the
 * number of steps on the path to this shape, which is the number of slots
 * it lays out (this step's slot plus one).  live is the number of
 * properties the shape has, which is below count when the path has marks.
 * The transitions are malloc'd and freed with the shape, and each is taken
 * away when the shape it leads to is about to be freed.
 * transition_mask is the entry count less one of the hash table that
 * follows the transition_capacity transitions, or 0 when there is none
 * (few transitions, or no memory for it) and they are gone through; an
 * entry is a transition's index plus one, or 0 when it is free.
 * The head's slot_base is where the slots of the shape's objects begin
 * (VM_SLOT_BASE), the same in every shape of one tree.
 * table is the key table the shape shares, or NULL until a lookup makes
 * one (and always NULL below SHAPE_TABLE_MIN properties).
 * told is the bytes of the transitions' allocation the heap was told of, and
 * in an own layout those of its lists.
 * own is NULL but in an own layout, whose parent is NULL, whose key is
 * VM_VALUE_EMPTY and which has no transitions.
 */
struct vm_shape {
	/* The cell and slot_base, which the inline functions of vm/internal.h read too. */
	struct vm_shape_head head;
	struct vm_shape *parent;
	vm_value key;
	uint32_t attributes;
	uint32_t live;
	uint32_t count;
	uint32_t transition_count;
	uint32_t transition_capacity;
	uint32_t transition_mask;
	struct vm_shape_transition *transitions;
	struct vm_shape_table *table;
	size_t told;
	struct vm_shape_own *own;
};

static struct vm_shape *shape_transition_find(const struct vm_shape *shape, vm_value key, uint32_t attributes);
static int shape_transition_grow(struct vm_heap *heap, struct vm_shape *shape);
static int shape_transition_resize(struct vm_heap *heap, struct vm_shape *shape, uint32_t capacity);
static void shape_transition_index(struct vm_shape *shape);
static void shape_transition_release(struct vm_heap *heap, struct vm_shape *shape);
static void shape_transition_put(struct vm_shape *shape, uint32_t index);
static uint32_t *shape_transition_entry(const struct vm_shape *shape, vm_value key, uint32_t attributes);
static size_t shape_transition_bytes(uint32_t capacity, uint32_t entries);
static int shape_walk(const struct vm_shape *shape, vm_value key, uint32_t *slot, uint32_t *attributes);
static uint32_t shape_hash(vm_value key);
static struct vm_shape_entry *shape_table_entry(const struct vm_shape_table *table, vm_value key);
static int shape_table_put(struct vm_shape_table *table, vm_value key, uint32_t slot, uint32_t attributes);
static int shape_table_reserve(struct vm_shape_table *table, uint32_t keys);
static struct vm_shape_table *shape_table_alloc(uint32_t keys);
static int shape_own_find(const struct vm_shape *shape, vm_value key, uint32_t *slot, uint32_t *attributes);
static void shape_own_keys(const struct vm_shape *shape, vm_value *keys, uint32_t *slots, uint32_t *attributes);
static struct vm_shape *shape_own_add(struct vm_heap *heap, struct vm_shape *shape, vm_value key, uint32_t attributes);
static struct vm_shape *shape_own_change(struct vm_heap *heap, struct vm_shape *shape, vm_value key, uint32_t attributes);
static struct vm_shape *own_writable(struct vm_heap *heap, struct vm_shape *shape);
static int shape_own_room(struct vm_heap *heap, struct vm_shape *shape);
static void shape_own_tell(struct vm_heap *heap, struct vm_shape *shape);
static void shape_own_release(struct vm_heap *heap, struct vm_shape *shape);
static struct vm_shape_table *shape_table_make(struct vm_shape *shape);
static void shape_table_extend(struct vm_heap *heap, struct vm_shape *shape, struct vm_shape *added);
static void shape_table_tell(struct vm_heap *heap, struct vm_shape_table *table);
#if VM_HEAP_NEW
static void shape_prune_cell(struct heap_space *space, struct vm_cell *cell, void *context);
static void shape_forget_cell(struct heap_space *space, struct vm_cell *cell, void *context);
static uint32_t shape_transition_drop(struct heap_space *space, struct vm_shape *shape);
#endif
static void shape_root_visit(struct vm_visitor *visitor, void *context);
static void shape_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void shape_finalize(struct vm_heap *heap, struct vm_cell *cell);

/* The cell type of shapes: they hold their parent and their key, and in the older heap the shapes made from them. */
static const struct vm_cell_type shape_type = {
	"shape", shape_trace, shape_finalize, VM_CELL_LAZY_SWEEP | VM_CELL_PRETENURE
};

/*
 * The shape of every stale object (struct vm_object): it names no property,
 * no object in use has it, and it is of no heap.  So a cached shape is never
 * a stale object's.  Nobody writes it.
 */
struct vm_shape vm_shape_stale = {
	.head = { .cell = { .type = &shape_type } }
};

/*
 * Tells whether a cell is a shape.
 */
int
vm_cell_is_shape(
	const struct vm_cell *cell)
{
	/* By its type. */
	return cell->type == &shape_type;
}

/*
 * Makes a new heap's root shapes (no properties): one for each place where
 * the slots of its objects begin.
 */
int
vm_shape_roots_create(
	struct vm_heap *heap)
{
	/* The structures an object's cell begins with. */
	static const uint32_t bases[] = {
		VM_SLOT_BASE(struct vm_object),
		VM_SLOT_BASE(struct vm_proxy),
		VM_SLOT_BASE(struct vm_promise),
		VM_SLOT_BASE(struct vm_function)
	};
	struct vm_shape *root;
	unsigned index;
	unsigned place;
	int error;

	/* The heap has a place for the root of the largest of them. */
	_Static_assert(VM_SLOT_BASE(struct vm_function) / sizeof(vm_value) < VM_SHAPE_ROOTS, "a structure's slots begin where the heap has no place for a root shape");
	_Static_assert(sizeof(struct vm_promise) <= sizeof(struct vm_function) && sizeof(struct vm_proxy) <= sizeof(struct vm_function), "the function is the largest structure");

	/* The heap keeps them as roots, with the other shapes that C code has the address of. */
	error = vm_root_add(heap, shape_root_visit, heap, VM_ROOT_FIXED_ONLY);
	if (error != 0)
		return error;

	/* Each root: no parent, no key, no properties.  Two structures of one size share it. */
	for (index = 0; index < sizeof(bases) / sizeof(bases[0]); index++) {
		place = bases[index] / (unsigned)sizeof(vm_value);
		if (heap->root_shapes[place] != NULL)
			continue;
		root = vm_heap_alloc(heap, &shape_type, sizeof(*root));
		if (root == NULL)
			return ENOMEM;
		root->key = VM_VALUE_EMPTY;
		root->head.slot_base = bases[index];
		heap->root_shapes[place] = root;
	}

	/* Succeeded: every object finds its root made. */
	return 0;
}

/*
 * Reports the root shape (no properties) of the objects whose slots begin at
 * a place (VM_SLOT_BASE).
 */
struct vm_shape *
vm_shape_root(
	struct vm_heap *heap,
	uint32_t slot_base)
{
	struct vm_shape *root;

	/* It was made with the heap. */
	assert(slot_base / sizeof(vm_value) < VM_SHAPE_ROOTS);
	root = heap->root_shapes[slot_base / sizeof(vm_value)];
	assert(root != NULL);
	return root;
}

/*
 * Reports the root of the tree a shape is in, from which the path of another
 * shape for the same object starts.
 */
struct vm_shape *
vm_shape_root_of(
	struct vm_heap *heap,
	const struct vm_shape *shape)
{
	struct vm_shape *root;

	/* The one of the objects whose slots begin at the same place. */
	root = vm_shape_root(heap, shape->head.slot_base);
	return root;
}

/*
 * Reports the shape of a shape plus a property, following the transition
 * made before or making it; NULL when out of memory.  The attributes
 * SHAPE_DELETED (only from vm_shape_delete) make a mark.
 *
 * A property's attributes add a key only to a shape that lacks it (a mark is
 * of a key the shape has), so that a transition by a key and a property's
 * attributes says as well that the shape it starts at lacks the key.
 *
 * An own layout takes the property in itself: what is returned is then the
 * very shape given, or a new cell with its lists (own_writable).
 */
struct vm_shape *
vm_shape_add(
	struct vm_heap *heap,
	struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	struct vm_shape *added;
	uint32_t index;
	int error;

	/* A layout of one object alone takes the property in itself. */
	if (shape->own != NULL) {
		added = shape_own_add(heap, shape, key, attributes);
		return added;
	}

	/* The shape made before, when there is one. */
	added = shape_transition_find(shape, key, attributes);
	if (added != NULL)
		return added;

	/* The new shape.  Its parent stays whatever this collects, for an allocation frees no fixed cell. */
	added = vm_heap_alloc(heap, &shape_type, sizeof(*added));
	if (added == NULL)
		return NULL;
	added->parent = shape;
	added->key = key;
	added->attributes = attributes;
	added->count = shape->count + 1U;
	added->head.slot_base = shape->head.slot_base;

	/* A mark takes one property away; any other step adds one. */
	if (attributes == SHAPE_DELETED) {
		added->live = shape->live - 1U;
	} else {
		added->live = shape->live + 1U;
	}

	/* Room for the transition. */
	if (shape->transition_count == shape->transition_capacity) {
		error = shape_transition_grow(heap, shape);
		if (error != 0)
			return NULL;
	}

	/* Records the transition, and its place in the hash table when the shape has one. */
	index = shape->transition_count;
	shape->transitions[index].key = key;
	shape->transitions[index].attributes = attributes;
	shape->transitions[index].shape = added;
	shape->transition_count++;
	if (shape->transition_mask != 0U)
		shape_transition_put(shape, index);

	/* The parent refers to the new shape. */
	vm_heap_barrier_owner(heap, &shape->head.cell);

	/* The new shape takes on the key table its parent ends. */
	shape_table_extend(heap, shape, added);

	/* Succeeded: the new shape. */
	return added;
}

/*
 * Reports the shape of a shape without a key it has: the path before it when
 * the last step is that key's own, and otherwise a mark that says the key is
 * gone.  An own layout marks the key's slot instead, and what is returned is
 * then the very shape given, or a new cell with its lists.  The caller
 * ensures the shape has the key; NULL when out of memory.
 */
struct vm_shape *
vm_shape_delete(
	struct vm_heap *heap,
	struct vm_shape *shape,
	vm_value key)
{
	struct vm_shape *marked;

	/* A layout of one object alone marks the key's slot, and keeps the count of its slots. */
	if (shape->own != NULL) {
		marked = shape_own_change(heap, shape, key, SHAPE_DELETED);
		return marked;
	}

	/* The last step is the key's own: the path before it lays out the same slots without it. */
	if (shape->key == key)
		return shape->parent;

	/* Otherwise one step more says the key is gone. */
	marked = vm_shape_add(heap, shape, key, SHAPE_DELETED);
	if (marked == NULL)
		return NULL;

	/* Succeeded: the shape without the key. */
	return marked;
}

/*
 * Finds a key's slot and attributes in a shape; zero when the shape does
 * not have the key.
 *
 * A shape of many properties is given a key table the first time; without
 * memory for one the path is walked.
 */
int
vm_shape_find(
	struct vm_shape *shape,
	vm_value key,
	uint32_t *slot,
	uint32_t *attributes)
{
	struct vm_shape_entry *entry;
	struct vm_shape_table *table;
	int found;

	/* A layout of one object alone answers from its table, which has every key it was ever given. */
	if (shape != NULL && shape->own != NULL) {
		found = shape_own_find(shape, key, slot, attributes);
		return found;
	}

	/*
	 * A shape without a table, one step past a shape that has one, answers from
	 * its own step or else from that table.  A table of its own would hold the
	 * whole path, and deleting the last key and adding another makes such a
	 * shape every time.
	 */
	if (shape != NULL &&
	    shape->table == NULL &&
	    shape->parent != NULL &&
	    shape->parent->table != NULL) {
		/* Its own step answers for its key (a mark there says the key is gone). */
		if (shape->key == key) {
			found = shape_walk(shape, key, slot, attributes);
			return found;
		}
		shape = shape->parent;
	}

	/* A shape of few properties walks its path. */
	if (shape == NULL || shape->count < SHAPE_TABLE_MIN) {
		found = shape_walk(shape, key, slot, attributes);
		return found;
	}

	/* The shape's key table, made the first time. */
	table = shape->table;
	if (table == NULL) {
		table = shape_table_make(shape);
		if (table == NULL) {
			found = shape_walk(shape, key, slot, attributes);
			return found;
		}
		shape->table = table;
	}

	/* A key not on the table's path is not on the shape's either. */
	entry = shape_table_entry(table, key);
	if (entry->key != key)
		return 0;

	/* An entry within the shape's count is its own step: a mark there says the key is deleted. */
	if (entry->slot < shape->count) {
		if (entry->attributes == SHAPE_DELETED)
			return 0;
		*slot = entry->slot;
		*attributes = entry->attributes;
		return 1;
	}

	/* A later property: an earlier one of the same key may be the shape's when the path has the key twice. */
	if (table->duplicates) {
		found = shape_walk(shape, key, slot, attributes);
		return found;
	}

	/* Not among the shape's properties. */
	return 0;
}

/*
 * Reports the shape made before from a shape by adding a key with attributes,
 * or NULL when none was made.  It makes nothing and never collects.
 */
struct vm_shape *
vm_shape_next(
	const struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	struct vm_shape *next;

	/* Follows the transition, when there is one. */
	next = shape_transition_find(shape, key, attributes);

	/* Succeeded: the shape one property longer, or none. */
	return next;
}

/*
 * Reports how many properties a shape has.
 */
uint32_t
vm_shape_count(
	const struct vm_shape *shape)
{
	/* The living keys counted on the shape. */
	return shape->live;
}

/*
 * Reports how many slots a shape lays out: the steps of its path, marks and
 * dead steps included.
 */
uint32_t
vm_shape_slot_count(
	const struct vm_shape *shape)
{
	/* The steps counted on the shape. */
	return shape->count;
}

/*
 * Writes a shape's keys, slots and attributes in the order they were
 * added (each array as long as the shape's count of properties).  A slot is
 * the property's own, which need not be its place in the arrays.
 */
int
vm_shape_keys(
	const struct vm_shape *shape,
	vm_value *keys,
	uint32_t *slots,
	uint32_t *attributes)
{
	struct vm_shape *last;
	const struct vm_shape *step;
	uint32_t index;
	uint32_t slot;
	uint32_t found_attributes;
	int marked;
	int found;

	/* A layout of one object alone lists its slots in order. */
	if (shape->own != NULL) {
		shape_own_keys(shape, keys, slots, attributes);
		return 0;
	}

	/* A path with marks has dead steps.  Looking a key up only makes the key table, which is why the constness may go. */
	last = (struct vm_shape *)shape;
	marked = 0;
	if (shape->live != shape->count)
		marked = 1;

	/* From the last step to the first, each property at its own place. */
	index = shape->live;
	for (step = shape; step->parent != NULL; step = step->parent) {
		/* A mark is no property. */
		if (step->attributes == SHAPE_DELETED)
			continue;

		/* A step whose key was deleted, or added again later, holds nothing now. */
		if (marked) {
			found = vm_shape_find(last, step->key, &slot, &found_attributes);
			if (!found)
				continue;
			if (slot != step->count - 1U)
				continue;
		}

		/* The property. */
		index--;
		keys[index] = step->key;
		slots[index] = step->count - 1U;
		attributes[index] = step->attributes;
	}
	assert(index == 0U);

	/* Succeeded: the arrays are filled. */
	return 0;
}

/*
 * Makes a layout of one object alone, whose slot i has the key keys[i] and the
 * attributes attributes[i]; the lists are copied, and each key is given once.
 * from says where the slots of the object begin.  NULL without memory.  The
 * caller keeps the keys alive (a shape the object still has does), for making
 * the cell may collect.
 */
struct vm_shape *
vm_shape_own_make(
	struct vm_heap *heap,
	const struct vm_shape *from,
	const vm_value *keys,
	const uint32_t *attributes,
	uint32_t count)
{
	struct vm_shape_table *table;
	struct vm_shape_own *own;
	struct vm_shape *shape;
	uint32_t slot_base;
	uint32_t capacity;
	uint32_t index;
	int error;

	/* Room for the slots given, and for some to come; the sizes of it must not overflow. */
	if (count > UINT32_MAX / 2U / sizeof(*keys))
		return NULL;
	capacity = count;
	if (capacity < SHAPE_OWN_SLOTS_MIN)
		capacity = SHAPE_OWN_SLOTS_MIN;

	/* The lists and the key table come first, so that the cell is made when nothing else is left to fail. */
	own = calloc(1U, sizeof(*own));
	if (own == NULL)
		return NULL;
	table = NULL;
	shape = NULL;
	own->capacity = capacity;
	own->keys = malloc((size_t)capacity * sizeof(*own->keys));
	if (own->keys == NULL)
		goto cleanup;
	own->attributes = malloc((size_t)capacity * sizeof(*own->attributes));
	if (own->attributes == NULL)
		goto cleanup;
	table = shape_table_alloc(count);
	if (table == NULL)
		goto cleanup;

	/* Each slot's key and attributes, in the lists and in the table. */
	for (index = 0; index < count; index++) {
		assert(attributes[index] != SHAPE_DELETED);
		own->keys[index] = keys[index];
		own->attributes[index] = attributes[index];
		error = shape_table_put(table, keys[index], index, attributes[index]);
		if (error != 0)
			goto cleanup;
	}

	/* The cell.  A collection it makes frees no fixed cell; where the slots begin is read before it. */
	slot_base = from->head.slot_base;
	shape = vm_heap_alloc(heap, &shape_type, sizeof(*shape));
	if (shape == NULL)
		goto cleanup;
	shape->key = VM_VALUE_EMPTY;
	shape->head.slot_base = slot_base;
	shape->count = count;
	shape->live = count;
	shape->own = own;
	shape->table = table;
	table->last = shape;

	/* The heap counts the lists and the table. */
	shape_own_tell(heap, shape);
	shape_table_tell(heap, table);

cleanup:
	/* Without a cell nothing else knows what was made. */
	if (shape == NULL) {
		/* The table is the last to have been made. */
		if (table != NULL) {
			free(table->entries);
			free(table);
		}
		free(own->keys);
		free(own->attributes);
		free(own);
		return NULL;
	}

	/* Succeeded: the layout has every slot. */
	return shape;
}

/*
 * Gives a key that an own layout has other attributes.  The slot stays; what
 * is returned is the very shape given, or a new cell with its lists, which
 * the object takes; NULL without memory, and the shape is as it was.
 */
struct vm_shape *
vm_shape_set_attributes(
	struct vm_heap *heap,
	struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	struct vm_shape *changed;

	/* Only an own layout changes where it is, and only a property has attributes. */
	assert(shape->own != NULL);
	assert(attributes != SHAPE_DELETED);

	/* The key's slot takes them. */
	changed = shape_own_change(heap, shape, key, attributes);
	if (changed == NULL)
		return NULL;

	/* Succeeded: the layout with the new attributes. */
	return changed;
}

/*
 * Reports whether a shape is an own layout.
 */
int
vm_shape_is_own(
	const struct vm_shape *shape)
{
	/* Only an own layout has lists of its own. */
	if (shape->own == NULL)
		return 0;

	/* Succeeded: the layout is one object's. */
	return 1;
}

/* Finds the shape a transition of a key and attributes leads to; NULL when the shape has no such transition. */
static struct vm_shape *
shape_transition_find(
	const struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	const uint32_t *entry;
	uint32_t index;

	/* Many transitions: the hash table has the place of the one, or a free entry. */
	if (shape->transition_mask != 0U) {
		entry = shape_transition_entry(shape, key, attributes);
		if (*entry == 0U)
			return NULL;
		return shape->transitions[*entry - 1U].shape;
	}

	/* Few transitions: each in the order they were made. */
	for (index = 0; index < shape->transition_count; index++) {
		if (shape->transitions[index].key != key)
			continue;
		if (shape->transitions[index].attributes != attributes)
			continue;
		return shape->transitions[index].shape;
	}

	/* None was made. */
	return NULL;
}

/*
 * Gives a shape room for more transitions, and from SHAPE_TRANSITION_TABLE_MIN
 * of them a hash table after them.  Without memory for the table they are
 * kept without one (the next growth tries again); ENOMEM leaves the shape as
 * it was.
 */
static int
shape_transition_grow(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	uint32_t capacity;
	int error;

	/* Twice the room; the sizes of it must not overflow. */
	capacity = SHAPE_TRANSITIONS_MIN;
	if (shape->transition_capacity != 0U) {
		if (shape->transition_capacity > UINT32_MAX / 4U / sizeof(struct vm_shape_transition))
			return ENOMEM;
		capacity = shape->transition_capacity * 2U;
	}

	/* The transitions move there. */
	error = shape_transition_resize(heap, shape, capacity);
	if (error != 0)
		return error;

	/* Succeeded: there is room for a transition. */
	return 0;
}

/*
 * Gives a shape room for capacity transitions, which are at least those it
 * has, with a hash table when they are enough for one.  ENOMEM leaves the
 * shape as it was.
 */
static int
shape_transition_resize(
	struct vm_heap *heap,
	struct vm_shape *shape,
	uint32_t capacity)
{
	struct vm_shape_transition *transitions;
	size_t bytes;
	uint32_t entries;

	/* From enough room on, the transitions and their hash table in one allocation. */
	entries = 0;
	transitions = NULL;
	if (capacity >= SHAPE_TRANSITION_TABLE_MIN) {
		entries = capacity * SHAPE_TRANSITION_TABLE_RATIO;
		bytes = shape_transition_bytes(capacity, entries);
		transitions = realloc(shape->transitions, bytes);
	}

	/* The transitions alone, when they are few or there is no memory for the table. */
	if (transitions == NULL) {
		entries = 0;
		transitions = realloc(shape->transitions, capacity * sizeof(*transitions));
		if (transitions == NULL)
			return ENOMEM;
	}

	/* The heap counts the new allocation in place of the one before. */
	bytes = shape_transition_bytes(capacity, entries);
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &shape->told, bytes);

	/* The shape has the new room, with or without a table. */
	shape->transitions = transitions;
	shape->transition_capacity = capacity;
	shape->transition_mask = 0;
	if (entries == 0U)
		return 0;

	/* The table starts free and takes every transition's place anew. */
	shape->transition_mask = entries - 1U;
	shape_transition_index(shape);

	/* Succeeded: the transitions are found through the table. */
	return 0;
}

/* Makes a shape's hash table of transitions anew from the transitions it has. */
static void
shape_transition_index(
	struct vm_shape *shape)
{
	size_t entries;
	uint32_t index;

	/* Every entry free, and then each transition's place. */
	entries = (size_t)shape->transition_mask + 1U;
	memset(shape->transitions + shape->transition_capacity, 0, entries * sizeof(uint32_t));
	for (index = 0; index < shape->transition_count; index++)
		shape_transition_put(shape, index);
}

/* Frees a shape's transitions and their hash table, whose bytes were counted. */
static void
shape_transition_release(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	/* The heap counts the allocation no more. */
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &shape->told, 0U);

	/* The shape has none, as when it was made. */
	free(shape->transitions);
	shape->transitions = NULL;
	shape->transition_mask = 0;
	shape->transition_count = 0;
	shape->transition_capacity = 0;
}

/* Puts a transition's place in the shape's hash table (the key and attributes are not in it yet, and it has a free entry). */
static void
shape_transition_put(
	struct vm_shape *shape,
	uint32_t index)
{
	uint32_t *entry;

	/* The free entry where the transition is looked for. */
	entry = shape_transition_entry(shape, shape->transitions[index].key, shape->transitions[index].attributes);
	assert(*entry == 0U);
	*entry = index + 1U;
}

/* Finds the entry of a key and attributes in a shape's hash table of transitions, or the free entry where it would go. */
static uint32_t *
shape_transition_entry(
	const struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	const struct vm_shape_transition *transition;
	uint32_t *entries;
	uint32_t place;

	/* The table follows the room for the transitions. */
	entries = (uint32_t *)(void *)(shape->transitions + shape->transition_capacity);

	/* Probes from the hash of the key and attributes until they or a free entry (the table is never full). */
	place = (shape_hash(key) + attributes) & shape->transition_mask;
	while (entries[place] != 0U) {
		transition = &shape->transitions[entries[place] - 1U];
		if (transition->key == key && transition->attributes == attributes)
			break;
		place = (place + 1U) & shape->transition_mask;
	}

	/* The entry, theirs or free. */
	return &entries[place];
}

/* Reports the bytes of the allocation of a shape's transitions with the entries of their hash table (0 for none). */
static size_t
shape_transition_bytes(
	uint32_t capacity,
	uint32_t entries)
{
	size_t bytes;

	/* The transitions, then the entries of the table. */
	bytes = (size_t)capacity * sizeof(struct vm_shape_transition);
	bytes += (size_t)entries * sizeof(uint32_t);

	/* The two together. */
	return bytes;
}

/* Finds a key by walking a shape's path from its last property to its first; zero when it is not there. */
static int
shape_walk(
	const struct vm_shape *shape,
	vm_value key,
	uint32_t *slot,
	uint32_t *attributes)
{
	/* Walks from the last property added to the first. */
	while (shape != NULL && shape->parent != NULL) {
		/* The key's own step, the last one for it: a mark says it is deleted. */
		if (shape->key == key) {
			if (shape->attributes == SHAPE_DELETED)
				return 0;
			*slot = shape->count - 1U;
			*attributes = shape->attributes;
			return 1;
		}

		/* The property before it. */
		shape = shape->parent;
	}

	/* Not among the shape's properties. */
	return 0;
}

/*
 * Mixes a key into a hash.  An atom gives the hash of its characters (which it
 * keeps once computed), so that how long a property takes to find does not
 * depend on where the atoms were allocated; symbols differ in their cell
 * addresses, indices in their values.
 */
static uint32_t
shape_hash(
	vm_value key)
{
	struct vm_cell *cell;
	struct vm_string *string;
	uint64_t mixed;
	uint32_t hash;
	int is_cell;

	/* An atom's characters' hash, with the high bits folded into the low ones that pick the entry. */
	is_cell = vm_value_is_cell(key);
	if (is_cell) {
		cell = vm_value_as_cell(key);
		if (cell->type == &vm_string_type) {
			string = (struct vm_string *)cell;
			if ((string->flags & VM_STRING_HASHED) != 0U)
				return string->hash ^ (string->hash >> 16);
			hash = vm_string_hash(string);
			return hash ^ (hash >> 16);
		}
	}

	/* A 64-bit finalizer spreads aligned addresses over the low bits. */
	mixed = key;
	mixed ^= mixed >> 33;
	mixed *= 0xff51afd7ed558ccdULL;
	mixed ^= mixed >> 33;
	mixed *= 0xc4ceb9fe1a85ec53ULL;
	mixed ^= mixed >> 33;

	/* The low bits pick the entry. */
	return (uint32_t)mixed;
}

/* Finds a key's entry in a key table, or the free entry where it would go. */
static struct vm_shape_entry *
shape_table_entry(
	const struct vm_shape_table *table,
	vm_value key)
{
	struct vm_shape_entry *entry;
	uint32_t index;

	/* Probes from the key's hash until the key or a free entry (the table is never full). */
	index = shape_hash(key) & table->mask;
	for (;;) {
		entry = &table->entries[index];
		if (entry->key == key || entry->key == VM_VALUE_EMPTY)
			return entry;
		index = (index + 1U) & table->mask;
	}
}

/*
 * Puts a key in a key table, growing the table to keep it at most half
 * full; a key already there takes the new slot and marks the table's path
 * as having the key twice.  ENOMEM leaves the table as it was.
 */
static int
shape_table_put(
	struct vm_shape_table *table,
	vm_value key,
	uint32_t slot,
	uint32_t attributes)
{
	struct vm_shape_entry *entry;
	int error;

	/* A key already on the path: the entry holds the last one. */
	entry = shape_table_entry(table, key);
	if (entry->key == key) {
		entry->slot = slot;
		entry->attributes = attributes;
		table->duplicates = 1;
		return 0;
	}

	/* Room for one key more. */
	error = shape_table_reserve(table, table->used + 1U);
	if (error != 0)
		return error;

	/* The new key, at the place the table (which may have grown) has for it. */
	entry = shape_table_entry(table, key);
	entry->key = key;
	entry->slot = slot;
	entry->attributes = attributes;
	table->used++;

	/* Succeeded: the key is in the table. */
	return 0;
}

/* Makes a key table large enough to hold keys at most half full; ENOMEM leaves the table as it was. */
static int
shape_table_reserve(
	struct vm_shape_table *table,
	uint32_t keys)
{
	struct vm_shape_entry *entries;
	struct vm_shape_entry *old_entries;
	struct vm_shape_entry *entry;
	uint32_t old_count;
	uint32_t count;
	uint32_t index;

	/* Twice the entries, as often as it takes. */
	old_count = table->mask + 1U;
	count = old_count;
	while (keys > count / 2U) {
		if (count > UINT32_MAX / 2U / sizeof(*entries))
			return ENOMEM;
		count *= 2U;
	}

	/* The table is large enough already. */
	if (count == old_count)
		return 0;

	/* The larger entries, all free. */
	entries = calloc(count, sizeof(*entries));
	if (entries == NULL)
		return ENOMEM;

	/* Moves each key to its place in the larger table. */
	old_entries = table->entries;
	table->entries = entries;
	table->mask = count - 1U;
	for (index = 0; index < old_count; index++) {
		if (old_entries[index].key == VM_VALUE_EMPTY)
			continue;
		entry = shape_table_entry(table, old_entries[index].key);
		*entry = old_entries[index];
	}
	free(old_entries);

	/* Succeeded: there is room for the keys. */
	return 0;
}

/* Makes a key table with room for keys at most half full, no key in it and no last shape yet, held by one shape; NULL without memory. */
static struct vm_shape_table *
shape_table_alloc(
	uint32_t keys)
{
	struct vm_shape_table *table;
	uint32_t count;

	/* At least twice as many entries as keys. */
	count = SHAPE_TABLE_ENTRIES_MIN;
	while (keys > count / 2U) {
		if (count > UINT32_MAX / 4U / sizeof(*table->entries))
			return NULL;
		count *= 2U;
	}

	/* The table and its entries. */
	table = calloc(1, sizeof(*table));
	if (table == NULL)
		return NULL;
	table->entries = calloc(count, sizeof(*table->entries));
	if (table->entries == NULL) {
		free(table);
		return NULL;
	}
	table->mask = count - 1U;
	table->references = 1;

	/* Succeeded: the table is empty. */
	return table;
}

/* Makes the key table of a shape's path, the shape its last; NULL without memory. */
static struct vm_shape_table *
shape_table_make(
	struct vm_shape *shape)
{
	struct vm_shape_table *table;
	struct vm_shape_entry *entry;
	const struct vm_shape *walk;

	/* Room for a key of each step of the path. */
	table = shape_table_alloc(shape->count);
	if (table == NULL)
		return NULL;
	table->last = shape;

	/* Each key from the last property back; the first met of a key is the one the path has (a later one marks it twice). */
	for (walk = shape; walk->parent != NULL; walk = walk->parent) {
		entry = shape_table_entry(table, walk->key);
		if (entry->key == walk->key) {
			table->duplicates = 1;
			continue;
		}
		entry->key = walk->key;
		entry->slot = walk->count - 1U;
		entry->attributes = walk->attributes;
		table->used++;
	}

	/* Succeeded: the table ends at the shape. */
	return table;
}

/*
 * Gives a shape just made from another the other's key table when that
 * table ends at the other, with the new key; the table then ends at the
 * new shape.  Without memory the new shape makes its own when it is
 * looked up.
 */
static void
shape_table_extend(
	struct vm_heap *heap,
	struct vm_shape *shape,
	struct vm_shape *added)
{
	struct vm_shape_table *table;
	int error;

	/* Only the table that ends at the parent can take the key on. */
	table = shape->table;
	if (table == NULL || table->last != shape)
		return;

	/* The new key, then the new shape shares the table. */
	error = shape_table_put(table, added->key, added->count - 1U, added->attributes);
	if (error != 0)
		return;
	table->last = added;
	table->references++;
	added->table = table;
	shape_table_tell(heap, table);
}

/* Tells the heap what a key table takes outside it. */
static void
shape_table_tell(
	struct vm_heap *heap,
	struct vm_shape_table *table)
{
	size_t bytes;

	/* The table and its entries. */
	bytes = sizeof(*table);
	bytes += ((size_t)table->mask + 1U) * sizeof(*table->entries);
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &table->told, bytes);
}

#if VM_HEAP_NEW
/*
 * Takes the shapes that a marking did not reach out of the transitions that
 * lead to them and out of the inline caches, before they are freed.
 *
 * It comes when all is marked, and before the first cell is freed.  After a
 * marking that keeps the fixed cells every shape is marked, and nothing
 * changes.
 */
void
vm_shapes_prune(
	struct vm_heap *heap)
{
	uint32_t dropped;

	/* A marked shape loses its transitions to the dead ones. */
	dropped = 0;
	heap_fixed_each(&heap->space, shape_prune_cell, &dropped);

	/*
	 * The path to a dead shape of the tree leaves the marked ones somewhere,
	 * for its root is marked, and a dead own layout that a cache knows counts
	 * itself: with nothing counted no cache has the address of a dead shape.
	 */
	if (dropped == 0U)
		return;

	/* No cache may know one by its address, which a shape made later may have. */
	heap_fixed_each(&heap->space, shape_forget_cell, NULL);
}

/* Takes the dead shapes out of the transitions of a cell that is a marked shape, and counts them and the dead shapes a cache knows (context is the count); the heap is told of what a marked shape or code unit has come to keep outside it. */
static void
shape_prune_cell(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	struct vm_heap *heap;
	struct vm_shape *shape;
	uint32_t *dropped;
	int marked;

	/* Another cell. */
	if (cell->type != &shape_type && cell->type != &vm_code_type)
		return;

	/*
	 * One that is freed itself.  A dead shape a cache knows counts, so that the
	 * caches forget it: an own layout is on no transition.
	 */
	dropped = context;
	marked = heap_is_marked(space, cell);
	if (!marked) {
		if (cell->type == &shape_type && ((struct vm_shape *)cell)->head.remembered != 0U)
			(*dropped)++;
		return;
	}

	/* A code unit has no transitions. */
	heap = (struct vm_heap *)(void *)space;
	if (cell->type == &vm_code_type) {
		vm_code_tell(heap, (struct vm_code *)cell);
		return;
	}

	/* The shape's own. */
	shape = (struct vm_shape *)cell;
	*dropped += shape_transition_drop(space, shape);

	/* The table, once, by the shape it ends at. */
	if (shape->table != NULL && shape->table->last == shape)
		shape_table_tell(heap, shape->table);
}

/* Has the caches of a cell that is a marked code unit forget the dead shapes. */
static void
shape_forget_cell(
	struct heap_space *space,
	struct vm_cell *cell,
	void *context)
{
	int marked;

	UNUSED_PARAMETER(context);

	/* Another cell, or a unit that is freed itself. */
	if (cell->type != &vm_code_type)
		return;
	marked = heap_is_marked(space, cell);
	if (!marked)
		return;

	/* The unit's own. */
	vm_code_forget_shapes(space, (struct vm_code *)cell);
}

/*
 * Takes the transitions that lead to dead shapes out of a shape, and gives
 * back most of the room they had.  Reports how many there were.
 */
static uint32_t
shape_transition_drop(
	struct heap_space *space,
	struct vm_shape *shape)
{
	struct vm_heap *heap;
	uint32_t capacity;
	uint32_t dropped;
	uint32_t index;
	uint32_t kept;
	int error;
	int marked;

	/* The others keep their order. */
	kept = 0;
	for (index = 0; index < shape->transition_count; index++) {
		marked = heap_is_marked(space, &shape->transitions[index].shape->head.cell);
		if (!marked)
			continue;
		if (kept != index)
			shape->transitions[kept] = shape->transitions[index];
		kept++;
	}

	/* All of them stay. */
	dropped = shape->transition_count - kept;
	if (dropped == 0U)
		return 0;

	/* None does. */
	heap = (struct vm_heap *)(void *)space;
	if (kept == 0U) {
		shape_transition_release(heap, shape);
		return dropped;
	}

	/* Room that is more than three quarters empty is given back, down to twice what there is. */
	shape->transition_count = kept;
	capacity = shape->transition_capacity;
	while (capacity > SHAPE_TRANSITIONS_MIN && kept <= capacity / 4U)
		capacity /= 2U;
	if (capacity != shape->transition_capacity) {
		error = shape_transition_resize(heap, shape, capacity);
		if (error == 0)
			return dropped;
	}

	/* The places of the others have changed. */
	if (shape->transition_mask != 0U)
		shape_transition_index(shape);
	return dropped;
}
#endif

/*
 * Visits the shapes the heap itself has the address of: the roots, those of a
 * function's first properties, and those the tables of lazy accessors led to.
 */
static void
shape_root_visit(
	struct vm_visitor *visitor,
	void *context)
{
	const struct vm_lazy_layout *layout;
	const struct vm_heap *heap;
	unsigned place;

	/* Each there is; a shape stays where it is. */
	heap = context;
	for (place = 0; place < VM_SHAPE_ROOTS; place++) {
		if (heap->root_shapes[place] != NULL)
			vm_visit_fixed(visitor, heap->root_shapes[place]);
	}

	/* What the next function is given at once. */
	for (place = 0; place < VM_FIRST_COUNT; place++)
		vm_visit_fixed(visitor, heap->first_shapes[place]);

	/* What the next object a table is added to has afterwards; the shape it was added to is on the path to that. */
	for (layout = heap->lazy_layouts; layout != NULL; layout = layout->next)
		vm_visit_fixed(visitor, layout->to);
}

/* Marks a shape's parent and its key, the keys of an own layout, and in the older heap the shapes its transitions lead to. */
static void
shape_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_shape *shape;
	uint32_t index;
	int is_cell;

	/* The path before it, and the key it adds (an atom or a symbol; neither is ever moved, nor is a shape). */
	shape = (struct vm_shape *)cell;
	if (shape->parent != NULL)
		vm_visit_fixed(visitor, &shape->parent->head.cell);
	if (vm_value_is_cell(shape->key))
		vm_visit_fixed(visitor, vm_value_as_cell(shape->key));

	/* The keys of a layout of one object alone, those of its deleted slots too: its table reads them when it grows. */
	if (shape->own != NULL) {
		for (index = 0; index < shape->count; index++) {
			is_cell = vm_value_is_cell(shape->own->keys[index]);
			if (is_cell)
				vm_visit_fixed(visitor, vm_value_as_cell(shape->own->keys[index]));
		}
	}

#if !VM_HEAP_NEW
	/* The shapes made from it. */
	for (index = 0; index < shape->transition_count; index++)
		vm_visit_fixed(visitor, &shape->transitions[index].shape->head.cell);
#endif
}

/* Frees a dead shape's transition table, its share of the key table and an own layout's lists. */
static void
shape_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_shape_table *table;
	struct vm_shape *shape;

	/* The lists of a layout of one object alone, and the transitions the shape owns. */
	shape = (struct vm_shape *)cell;
	shape_own_release(heap, shape);
	shape_transition_release(heap, shape);

	/* The key table, freed by the last shape that shares it, ends at no shape once the one it ended at is gone. */
	table = shape->table;
	shape->table = NULL;
	if (table == NULL)
		return;
	if (table->last == shape)
		table->last = NULL;
	table->references--;
	if (table->references != 0U)
		return;
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &table->told, 0U);
	free(table->entries);
	free(table);
}

/* Finds a key in the table of an own layout; zero when the layout does not have it. */
static int
shape_own_find(
	const struct vm_shape *shape,
	vm_value key,
	uint32_t *slot,
	uint32_t *attributes)
{
	const struct vm_shape_entry *entry;

	/* A key the layout never had has no entry. */
	entry = shape_table_entry(shape->table, key);
	if (entry->key != key)
		return 0;

	/* One deleted holds nothing. */
	if (entry->attributes == SHAPE_DELETED)
		return 0;

	/* Succeeded: the key's slot and attributes. */
	*slot = entry->slot;
	*attributes = entry->attributes;
	return 1;
}

/* Writes the keys, slots and attributes of an own layout in the order of its slots. */
static void
shape_own_keys(
	const struct vm_shape *shape,
	vm_value *keys,
	uint32_t *slots,
	uint32_t *attributes)
{
	const struct vm_shape_own *own;
	uint32_t index;
	uint32_t slot;

	/* The slots that hold a property, from the first. */
	own = shape->own;
	index = 0;
	for (slot = 0; slot < shape->count; slot++) {
		if (own->attributes[slot] == SHAPE_DELETED)
			continue;
		keys[index] = own->keys[slot];
		slots[index] = slot;
		attributes[index] = own->attributes[slot];
		index++;
	}
	assert(index == shape->live);
}

/*
 * Gives an own layout a property in a new slot.  What may fail comes before
 * what changes the layout, so NULL without memory leaves the shape as it was;
 * otherwise the layout the object takes.
 */
static struct vm_shape *
shape_own_add(
	struct vm_heap *heap,
	struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	struct vm_shape_entry *entry;
	struct vm_shape *added;
	uint32_t slot;
	int error;

	/* A mark is not added: deleting marks the key's own slot. */
	assert(attributes != SHAPE_DELETED);

	/* Room in the lists for one slot more. */
	error = shape_own_room(heap, shape);
	if (error != 0)
		return NULL;

	/* Room in the table for a key it has never had. */
	entry = shape_table_entry(shape->table, key);
	if (entry->key != key) {
		error = shape_table_reserve(shape->table, shape->table->used + 1U);
		if (error != 0)
			return NULL;
		shape_table_tell(heap, shape->table);
	}

	/* The layout that may change: the one given, or a new cell with its lists. */
	added = own_writable(heap, shape);
	if (added == NULL)
		return NULL;

	/* The new slot. */
	slot = added->count;
	added->own->keys[slot] = key;
	added->own->attributes[slot] = attributes;

	/* The key's entry, which a key deleted before has already, names the new slot. */
	entry = shape_table_entry(added->table, key);
	if (entry->key != key) {
		entry->key = key;
		added->table->used++;
	}
	entry->slot = slot;
	entry->attributes = attributes;

	/* One slot and one property more. */
	added->count++;
	added->live++;

	/* The shape refers to a key it did not before. */
	vm_heap_barrier_owner(heap, &added->head.cell);

	/* Succeeded: the layout with the property. */
	return added;
}

/*
 * Gives the slot of a key an own layout has other attributes, SHAPE_DELETED
 * to delete it (the slot stays, and holds nothing from then on).  NULL
 * without memory, and the shape is as it was; otherwise the layout the
 * object takes.
 */
static struct vm_shape *
shape_own_change(
	struct vm_heap *heap,
	struct vm_shape *shape,
	vm_value key,
	uint32_t attributes)
{
	struct vm_shape_entry *entry;
	struct vm_shape *changed;

	/* The layout that may change: the one given, or a new cell with its lists. */
	changed = own_writable(heap, shape);
	if (changed == NULL)
		return NULL;

	/* The key's entry, which the caller ensures holds a property. */
	entry = shape_table_entry(changed->table, key);
	assert(entry->key == key);
	assert(entry->attributes != SHAPE_DELETED);

	/* The table and the lists say the same. */
	entry->attributes = attributes;
	changed->own->attributes[entry->slot] = attributes;

	/* A deleted property is one fewer; its slot stays. */
	if (attributes == SHAPE_DELETED)
		changed->live--;

	/* Succeeded: the changed layout. */
	return changed;
}

/*
 * Reports the cell of an own layout that may be changed: the shape itself when
 * no inline cache knows it, and otherwise a new cell that takes its lists and
 * table, leaving the old one empty of them (no object has it from then on).
 * NULL without memory, and the shape is as it was.
 */
static struct vm_shape *
own_writable(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	struct vm_shape *taken;

	/* No cache has its address: it may change where it is. */
	if (shape->head.remembered == 0U)
		return shape;

	/* The new cell.  Its making frees no fixed cell, and the shape stays whole until it is made. */
	taken = vm_heap_alloc(heap, &shape_type, sizeof(*taken));
	if (taken == NULL)
		return NULL;

	/* It is the same layout. */
	taken->key = VM_VALUE_EMPTY;
	taken->head.slot_base = shape->head.slot_base;
	taken->count = shape->count;
	taken->live = shape->live;
	taken->own = shape->own;
	taken->table = shape->table;
	taken->table->last = taken;
	taken->told = shape->told;

	/* The old cell has nothing outside it left, so its end frees nothing. */
	shape->own = NULL;
	shape->table = NULL;
	shape->told = 0;

	/* Succeeded: the object takes the new cell. */
	return taken;
}

/* Gives the lists of an own layout room for one slot more; ENOMEM leaves them as they were. */
static int
shape_own_room(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	struct vm_shape_own *own;
	vm_value *keys;
	uint32_t *attributes;
	uint32_t capacity;

	/* There is room already. */
	own = shape->own;
	if (shape->count < own->capacity)
		return 0;

	/* Twice the room; the sizes of it must not overflow. */
	if (own->capacity > UINT32_MAX / 2U / sizeof(*keys))
		return ENOMEM;
	capacity = own->capacity * 2U;

	/* The larger list of keys. */
	keys = malloc((size_t)capacity * sizeof(*keys));
	if (keys == NULL)
		return ENOMEM;

	/* The larger list of attributes; the lists change only once both are there. */
	attributes = malloc((size_t)capacity * sizeof(*attributes));
	if (attributes == NULL) {
		free(keys);
		return ENOMEM;
	}

	/* The slots move over. */
	memcpy(keys, own->keys, (size_t)shape->count * sizeof(*keys));
	memcpy(attributes, own->attributes, (size_t)shape->count * sizeof(*attributes));
	free(own->keys);
	free(own->attributes);
	own->keys = keys;
	own->attributes = attributes;
	own->capacity = capacity;

	/* The heap counts the larger lists. */
	shape_own_tell(heap, shape);

	/* Succeeded: there is room for a slot. */
	return 0;
}

/* Tells the heap what the lists of an own layout take outside it. */
static void
shape_own_tell(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	size_t bytes;

	/* The structure and the two lists. */
	bytes = sizeof(*shape->own);
	bytes += (size_t)shape->own->capacity * (sizeof(*shape->own->keys) + sizeof(*shape->own->attributes));
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &shape->told, bytes);
}

/* Frees the lists of an own layout, whose bytes were counted; a shape of the tree has none. */
static void
shape_own_release(
	struct vm_heap *heap,
	struct vm_shape *shape)
{
	struct vm_shape_own *own;

	/* A shape without lists of its own. */
	own = shape->own;
	if (own == NULL)
		return;

	/* The heap counts them no more. */
	vm_heap_tell_own(heap, WB_STAT_JS_SHAPE_BYTES, &shape->told, 0U);

	/* The lists and their structure. */
	free(own->keys);
	free(own->attributes);
	free(own);
	shape->own = NULL;
}

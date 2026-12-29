/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cells of a heap whose collector moves them: what a cell begins with,
 * what a type tells the collector, and what C code calls to make a cell, to
 * keep it and to write in it.
 *
 * The engine has this heap in a program that is built with VM_HEAP_NEW 1, where
 * vm/vm.h includes this header, and another one otherwise (vm/heap.c), which
 * gives the same names to different things.  The files of this heap can also be
 * compiled by themselves, without vm/vm.h.
 *
 * A cell is made young, in the nursery.  A collection of the young cells
 * copies the ones that are reached: among the young until they are old
 * enough, and then to the tenured, which do not move again.  A large cell
 * never moves.  A fixed cell (the C state behind an object, a symbol) is made
 * where it stays, and C code may keep its address.
 *
 * A cell that is not young is not looked at by a collection of the young
 * cells unless it is in the remember set.  Every store of a value in a cell
 * therefore goes through vm_write or vm_write_range (or vm_native_write),
 * which put it there.  The maker of a cell alone may store in it as in any
 * memory, up to the next thing that may collect: a cell that is not made
 * young is in the set from the start (but for a body, see vm_native_new).
 *
 * An object that needs more room is replaced by a larger one, and stays as a
 * stale object that says which: a value in a slot may be that of a stale
 * object, and vm_cell_newest reports the one in use.
 */

#ifndef KEILAND_BROWSER_VM_CELL_H
#define KEILAND_BROWSER_VM_CELL_H

#include "vm/value.h"
#include "base/base.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

/* The heap, a walk of its collector over slots, and the C state behind an object. */
struct vm_heap;
struct vm_visitor;
struct vm_native;
struct vm_weak_table_type;
struct vm_incumbent_saved;

/*
 * The bits of a cell's gc word.
 *
 * COLOR and SCANNED are read against the heap's color, which says what they
 * are in a cell that the last marking reached: a marking turns the meaning of
 * the two around instead of clearing them in every cell.
 */

/* The cell is reached, when the bit is the heap's. */
#define VM_GC_COLOR		0x01U

/* The cell is in the remember set. */
#define VM_GC_REMEMBERED	0x02U

/* The cell was allocated by itself, for its size. */
#define VM_GC_LARGE		0x04U

/* The cell is never moved, and C code may keep its address. */
#define VM_GC_FIXED		0x08U

/*
 * The cell is never freed, and refers only to cells that are not either.  No
 * marking looks at it, so that COLOR and SCANNED say nothing of it.
 *
 * Nor does any give its slots the object in use for a stale one: who makes a
 * cell permanent has the newest of each object in it (vm_cell_newest), and does
 * not replace that object later.
 */
#define VM_GC_PERMANENT		0x10U

/* What the cell refers to has been marked, when the bit is the heap's. */
#define VM_GC_SCANNED		0x20U

/* The cell is a body in the list of the owned bodies whose object is young. */
#define VM_GC_OWNED_LISTED	0x40U

/* The cell is an object that a larger one replaced, which its newer refers to. */
#define VM_GC_STALE		0x80U

/* Bits 8 to 15 are the type's own. */
#define VM_GC_TYPE_SHIFT	8U

/* Of an object: its native field is the body that belongs to it. */
#define VM_GC_NATIVE		0x100U

/*
 * Bits 16 to 31: how many collections have copied the cell, up to the most the
 * field holds, 65535.
 */
#define VM_GC_AGE_SHIFT		16U
#define VM_GC_AGE_MASK		0xFFFF0000U

/* The flags of a type: the cell begins with struct vm_object_head. */
#define VM_CELL_OBJECT		0x1U

/*
 * The cell refers to nothing, and the type has no visit; a shared body refers
 * to its object all the same.  A type with ephemerons is none of these
 * (struct vm_weak_table_type).
 */
#define VM_CELL_LEAF		0x2U

/* The cell is a body, and the type begins its struct vm_native_class. */
#define VM_CELL_NATIVE		0x4U

/* The flags of a class of bodies: the body dies with its object. */
#define VM_NATIVE_OWNED		0x1U

/* Every copy of the young cells visits the body, reached or not, for no store in it is told of; whether it lives is decided by the marking. */
#define VM_NATIVE_ALWAYS	0x2U

/*
 * vm_root_add: the visitor has only fixed cells (vm_visit_fixed), which a
 * collection of the young cells need not see.  A variable of vm_keep is none of
 * these: it may have the value of a young object.
 */
#define VM_ROOT_FIXED_ONLY	0x1U

/*
 * The header at the start of every cell.
 *
 * A cell's own structure begins with it, so a pointer to the structure is a
 * pointer to its cell.  A cell's address is a multiple of 8, and so is its
 * size.  A place among the cells with no type is free.  While a collection
 * copies, the type of a cell that was copied is its new address plus 1, and
 * where the cell was tenured, size and gc are a link of the collector's: of a
 * young cell the type is looked at before anything else is read.
 */
struct vm_cell {
	const struct vm_cell_type *type;
	/* In units of 8 bytes, the header included. */
	uint32_t size;
	/* The VM_GC_ bits. */
	uint32_t gc;
};

/*
 * The behavior every cell of one kind shares.  It lives as long as the
 * program: cells point to it.
 *
 * visit hands every slot of a cell to the visitor; of a table with
 * ephemerons, all but their keys and values.  It works on a cell that is all
 * zero after the header.  visit_range visits the slots that begin in the
 * bytes [from, to) of a cell; where it is NULL a large cell is always visited
 * whole.  The parts of a cell have together each slot that visit has, once.  A
 * slot outside the cell, in memory it owns, belongs to one of the parts, always
 * the same, or the type has no visit_range.  The addresses of fixed cells may be
 * left out of all of them, for it is called only to look for young cells.
 * visit_stale visits what a stale object still answers for besides its newer
 * (a function's environment), or is NULL.  weak is NULL for a type without
 * ephemerons.  None of the visits allocates in the heap, and none writes.
 *
 * finalize is that of a type whose cells are all fixed and that is no class of
 * bodies (struct vm_native_class): it frees what a dead cell owns outside the
 * heap, and keeps to what is said of the finalize of a class.
 */
struct vm_cell_type {
	const char *name;
	void (*visit)(struct vm_visitor *visitor, struct vm_cell *cell);
	void (*finalize)(struct vm_heap *heap, struct vm_cell *cell);
	unsigned flags;
	void (*visit_range)(struct vm_visitor *visitor, struct vm_cell *cell, size_t from, size_t to);
	void (*visit_stale)(struct vm_visitor *visitor, struct vm_cell *cell);
	const struct vm_weak_table_type *weak;
};

/*
 * What an object begins with, as far as the collector reads it: the first
 * fields of the engine's own structure of an object.
 *
 * link is newer when the object is stale (VM_GC_STALE), and body is native
 * when the object has a body of its own (VM_GC_NATIVE).
 */
struct vm_object_head {
	struct vm_cell cell;
	const void *shape;
	union {
		vm_value prototype;
		vm_value newer;
	} link;
	union {
		vm_value internal;
		struct vm_native *native;
	} body;
};

/*
 * What a cell with ephemerons begins with: next_weak links the tables a
 * collection has reached, and means nothing at any other time.
 */
struct vm_weak_table {
	struct vm_cell cell;
	struct vm_cell *next_weak;
};

/*
 * Where the ephemerons of a table are: count of them, stride values apart,
 * each its key and then its value.
 */
struct vm_weak_span {
	vm_value *first;
	size_t stride;
	size_t count;
};

/*
 * What a type with ephemerons gives the collector besides its visit.
 *
 * Such a type has neither VM_CELL_LEAF nor VM_CELL_NATIVE: the collector comes
 * to the ephemerons after the visit alone.  Where the table has no other slot,
 * visit is a function that does nothing.
 *
 * span reports where the ephemerons are, all of them in the table's own cell,
 * or, for a type that the heap never moves, in memory outside the heap that
 * the table has as long as it lives and leaves where it is while a collection
 * runs; one with an empty key is none, and its value is not looked at.  A key
 * is a cell, as a rule; one that is not never dies.
 * weed is called each time the collector found keys dead, which it may more
 * than once for one allocation, when their places, died of them this time,
 * have VM_VALUE_EMPTY for the key and the value.  It may move the others
 * within the table.  Neither calls anything of the heap.
 *
 * The key and the value of an ephemeron are both stored by vm_write, with the
 * table as the owner, and one is taken out by VM_VALUE_EMPTY for its key.
 * Neither is an owned body, which dies with its object whatever refers to it
 * (vm_visit_fixed): the value of the object is stored.  Nor is either one that
 * is made later (VM_VALUE_LAZY_TAG).
 *
 * An object has another address after it has moved, and more than one while a
 * stale one refers to it.  So the place of a key does not follow from its
 * address, and whether two keys are the same is told by what the object keeps
 * through all of that, and not by comparing the values.
 */
struct vm_weak_table_type {
	void (*span)(struct vm_cell *table, struct vm_weak_span *span);
	void (*weed)(struct vm_cell *table, size_t died);
};

/*
 * A weak reference of C code (vm_weak_add): value follows its cell as it
 * moves, and is VM_VALUE_EMPTY once the cell died.  It may be the value of a
 * stale object, like any slot (vm_cell_newest).  place is the heap's.
 *
 * It follows no owned body: that one is freed by a copy too, which looks at no
 * slot for a fixed cell, and the slot would have the address of whatever is
 * made there next.  Who has one follows the value of its object.
 *
 * One that was never added is all zero, which vm_weak_remove passes over.
 * While it is added the heap has its address: it is neither moved nor freed
 * before vm_weak_remove.
 */
struct vm_weak {
	vm_value value;
	size_t place;
};

/*
 * A kind of body: the C state behind an object, a fixed cell.
 *
 * parent is the class whose bodies this one's begin with, or NULL.  finalize
 * frees what a dead body owns outside the heap; it allocates nothing in the
 * heap and reads the C fields of other bodies at most.  external reports how
 * many bytes outside the heap a body keeps, and only that: it is called while
 * a collection runs.  Either may be NULL, and both work on a body that is all
 * zero after the header.  The flags of cell have VM_CELL_NATIVE; flags are the
 * VM_NATIVE_ ones.
 *
 * The visit of cell visits the slots of the class alone, and not object: that
 * one the collector visits, or keeps right, for every body.  A class without
 * slots is a leaf, whether its bodies have an object or not.  A body has no
 * ephemerons: the weak of cell is NULL.
 */
struct vm_native_class {
	struct vm_cell_type cell;
	const struct vm_native_class *parent;
	void (*finalize)(struct vm_heap *heap, struct vm_native *native);
	size_t (*external)(const struct vm_native *native);
	unsigned flags;
};

/*
 * What a body begins with: the object that shows it to the scripts, which is
 * VM_VALUE_EMPTY while there is none.  The type of cell is the class's.
 *
 * That object has the body in turn, from the tie (vm_native_tie) for as long as
 * the body has it; what other objects have the use of the body say it in a slot
 * of their own, and not with VM_GC_NATIVE.
 */
struct vm_native {
	struct vm_cell cell;
	vm_value object;
};

/*
 * One pin of a running C function: count values from address on, or, with one
 * of the last two counts there are, the address of what says where the values
 * are.
 */
struct vm_pin_entry {
	void *address;
	size_t count;
};

/*
 * A pinned array that grows: where its owner keeps the array's address and
 * its count, read anew by each collection.  It is a local variable beside the
 * array's own, and vm_pin_vector fills it.
 */
struct vm_pin_vector {
	vm_value *const *first;
	const size_t *count;
};

/* Visits every slot of a structure of C code (vm_visit_value and the others); it neither allocates in the heap nor writes. */
typedef void (*vm_root_visit)(struct vm_visitor *visitor, void *context);

/*
 * The start of a heap, which the inline functions here read.
 *
 * pins is the stack of the slots the running C functions told the collector
 * of: pin_count entries, with room for pin_committed.  A cell is young when
 * its address less young_base is below young_size.  The next young cell is
 * made at nursery_next, if it ends at nursery_end or before; the two are the
 * same while every allocation is to take the long way.  color is the gc word
 * a new cell begins with: the COLOR and SCANNED bits that say it needs no
 * marking.
 */
struct vm_heap_head {
	struct vm_pin_entry *pins;
	size_t pin_count;
	size_t pin_committed;
	uint64_t young_base;
	uint64_t young_size;
	unsigned char *nursery_next;
	unsigned char *nursery_end;
	uint32_t color;
	/* What vm_incumbent_enter set aside last, the head of a chain of all that is set aside now. */
	struct vm_incumbent_saved *incumbent_saved;
};

/* The engine's machine code and its own structures count on these places, where an address has 64 bits. */
_Static_assert(sizeof(void *) != 8U || sizeof(struct vm_cell) == 16U, "the header of a cell is 16 bytes");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_cell, gc) == 12U, "the gc word ends the header");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_object_head, link) == 24U, "the link of an object follows its shape");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_object_head, body) == 32U, "the body of an object follows its link");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_heap_head, young_base) == 24U, "where the young cells begin");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_heap_head, young_size) == 32U, "how many bytes from there are young");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_heap_head, nursery_next) == 40U, "the place of the next cell");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_heap_head, nursery_end) == 48U, "the end of the places for cells");
_Static_assert(sizeof(void *) != 8U || offsetof(struct vm_heap_head, color) == 56U, "the gc word of a new cell");

/* The two constants in slots that are never written, for a parameter that takes a slot's address. */
extern const vm_value vm_undefined_slot;
extern const vm_value vm_null_slot;

/*
 * Makes a cell of bytes bytes, the header included, with its type, its size
 * and its gc word; what follows the header is indeterminate, and the caller
 * writes all of it before anything that may collect.
 *
 * The size in the header may be up to 15 bytes more than was asked for, and may
 * grow when the cell moves; nothing says what is in those.  How many slots a
 * cell has, for its visit as for its owner, is told by a field of its own and
 * never by that size.
 *
 * Returns NULL without memory.  Either may collect first; the second keeps
 * the count values from first on through that, for a caller that has not
 * pinned them.
 */
void *vm_cell_new(struct vm_heap *heap, const struct vm_cell_type *type, size_t bytes);
void *vm_cell_new_keeping(struct vm_heap *heap, const struct vm_cell_type *type, size_t bytes, vm_value *first, size_t count);

/*
 * Makes a fixed cell, all zero after the header, or reports NULL.  It never
 * collects.  A cell that may refer to others is in the remember set from the
 * start, for its maker fills it without telling of each store.
 *
 * The size in the header is that of the place, which may be nearly twice what
 * was asked for: as for the other cells, no slots are counted by it.
 */
void *vm_cell_new_fixed(struct vm_heap *heap, const struct vm_cell_type *type, size_t bytes);

/*
 * Forbids (1) or allows (0) the calling thread to change what the heap has, and
 * reports what it was, to be put back: for a thread that works beside others
 * on what only one of them may change.
 *
 * An assertion stops one that, all the same, makes a fixed cell or a body, adds
 * or takes off a weak reference, asks for the place of an owned body, closes or
 * opens the nursery, or collects.  One that makes another cell is stopped only
 * while the nursery is closed: the allocations it has room for look at nothing
 * else.  And nothing stops one that ties a body, or stores a young cell in one
 * that is not young, which lists the owner.
 */
int vm_cell_forbid(int forbid);

/*
 * Closes the nursery, and opens it again: while it is closed every allocation,
 * of machine code too, goes the long way, which looks at what vm_cell_forbid
 * said.
 *
 * The thread that has the heap calls both: the first before it hands any work
 * to threads that are forbidden to make cells, and the second after the last
 * of them is done, for they may read the heap until then.  The pairs nest.
 * Between the two it makes no cell of any kind either, and collects nothing,
 * which would move and free what they read: an assertion stops it too.
 */
void vm_nursery_close(struct vm_heap *heap);
void vm_nursery_open(struct vm_heap *heap);

/*
 * Visits one slot, count slots that follow one another, or a fixed cell by
 * its address.  A slot without a cell and NULL are passed over.  They are
 * called only by the visit of a type and by a vm_root_visit.
 *
 * vm_visit_fixed is given no owned body, but by the visit of its own object:
 * a body dies with that whoever refers to it, so that everybody else refers to
 * the object, in a slot.
 */
void vm_visit_value(struct vm_visitor *visitor, vm_value *slot);
void vm_visit_values(struct vm_visitor *visitor, vm_value *first, size_t count);
void vm_visit_fixed(struct vm_visitor *visitor, void *cell);

/*
 * Records that owner, a cell that is not young, may refer to a young one from
 * slot, or from anywhere when slot is NULL.  It cannot fail.
 */
void vm_heap_remember(struct vm_heap *heap, struct vm_cell *owner, const vm_value *slot);

/*
 * Follows a value weakly: fills weak, which is not added yet, and returns 0,
 * or ENOMEM.  Neither collects.
 *
 * value is that of no owned body (struct vm_weak).
 *
 * Taking one off leaves it all zero; one that was never added is passed over.
 * It is taken off once its cell died too, and before the heap is destroyed.
 * The finalize of a body takes off those that are in what it frees.
 */
int vm_weak_add(struct vm_heap *heap, struct vm_weak *weak, vm_value value);
void vm_weak_remove(struct vm_heap *heap, struct vm_weak *weak);

/*
 * Makes a body of bytes bytes without an object, all zero after the header, or
 * reports NULL.  It never collects.  The size in the header is that of its
 * place, as for any fixed cell: what it has is told by its own fields.
 *
 * A shared body is in the remember set from the start like any fixed cell,
 * but for one that every copy visits anyway, and one of a class without slots,
 * which the tie to a young object puts there.
 *
 * An owned one never is in the set: the collections visit it together with its
 * object.  Between its making and its tie nothing may collect, for a copy does
 * not find the slots of an owned body without an object, and a marking frees
 * it; what is in it and takes a collection to make is made before the body, or
 * stored after the tie.  Who gives up a body it cannot tie leaves no cell in its
 * slots: until the next marking frees it a check of the heap takes one for a
 * cell that is about to be lost.
 */
struct vm_native *vm_native_new(struct vm_heap *heap, const struct vm_native_class *class, size_t bytes);

/*
 * Ties a body to the object that shows it, or to the one that replaces the
 * body's, which becomes stale only after that.  It never collects and cannot
 * fail; for an owned body, and for no other, vm_native_room made its place
 * before.
 *
 * The object may be of any age.  A collection may have come since it was made,
 * if a pin or another slot kept it and says where it is now.
 */
void vm_native_tie(struct vm_heap *heap, struct vm_native *native, struct vm_cell *object);

/*
 * Makes room for one more owned body of a young object: 0, or ENOMEM.
 *
 * Only the tie of an owned body takes a place: who ties a shared one, or makes
 * or replaces an object without a body, does not ask for any.
 *
 * Every vm_native_tie of an owned body takes a place that a call of its own
 * has promised.  A caller that does not come to the tie, for the object, the
 * body or what is in it could not be made, gives the place back with
 * vm_native_room_end, once; one that was given back too often is an error.
 */
int vm_native_room(struct vm_heap *heap);
void vm_native_room_end(struct vm_heap *heap);

/* Reports the body of an object's value when it is of a class, or of one that begins with it; otherwise NULL. */
struct vm_native *vm_native_of(vm_value value, const struct vm_native_class *class);

/* Stores a value in a slot of a body, and tells the collector of it. */
void vm_native_write(struct vm_heap *heap, struct vm_native *native, vm_value *slot, vm_value value);

/* Pins a parameter that was passed by value, which holds its value already; parameter is its address. */
#define vm_pin_argument(heap, parameter)	vm_pin_local_values((heap), (parameter), 1U)

/* The pins of the running C functions, a stack: these, and the inline ones below. */
void vm_pin_vector(struct vm_heap *heap, struct vm_pin_vector *pin, vm_value *const *first, const size_t *count);
void vm_pin_wb_vector(struct vm_heap *heap, const struct wb_vector *vector);
void vm_unpin_local(struct vm_heap *heap, size_t mark, const vm_value *slot);
void vm_pin_grow(struct vm_heap *heap);

/*
 * Makes room in the stack of pins before it is needed: 0, or ENOMEM when more
 * than half of it is in use and it does not grow.
 *
 * A pin that finds no room ends the program.  Who enters functions and may
 * fail, where the frame of a script is made, calls this first, and fails
 * instead.  It never collects.
 */
int vm_pin_ready(struct vm_heap *heap);

/* The slots that outlive a call: 0, or ENOMEM. */
int vm_pin_global(struct vm_heap *heap, vm_value *slot);
void vm_unpin_global(struct vm_heap *heap, const vm_value *slot);
int vm_root_add(struct vm_heap *heap, vm_root_visit visit, void *context, unsigned flags);
void vm_root_remove(struct vm_heap *heap, vm_root_visit visit, void *context);

/*
 * Tells the heap that a callback has ended: it collects the young cells, of
 * which few are in use then.  It does nothing where the heap must not collect,
 * in a stretch of vm_no_gc_begin or while it is lent.
 */
void vm_heap_callback_end(struct vm_heap *heap);

/*
 * Tells the heap of bytes outside it that a cell keeps from now on, or, below 0,
 * of as many that were told of before and that it no longer keeps.  They count
 * for when the heap collects, and not for its limit.  It never collects, and a
 * finalize may call it.
 */
void vm_heap_external(struct vm_heap *heap, ptrdiff_t bytes);

/*
 * Asks for a collection of the old cells at the next place that may free fixed
 * ones, for a caller whose dead cells may hold what is not memory.  It never
 * collects itself.
 */
void vm_heap_want_collect(struct vm_heap *heap);

/* A stretch of code that must not collect, for it holds the address of a cell that may move. */
void vm_no_gc_begin(struct vm_heap *heap);
void vm_no_gc_end(struct vm_heap *heap);

/*
 * Reports the height of the stack of pins, for vm_pin_leave at the end of
 * the function that asks.
 */
static __inline size_t
vm_pin_enter(
	const struct vm_heap *heap)
{
	const struct vm_heap_head *head;

	/* The entries in use now, all of them callers'. */
	head = (const struct vm_heap_head *)(const void *)heap;
	return head->pin_count;
}

/* Takes off every pin made since vm_pin_enter reported mark. */
static __inline void
vm_pin_leave(
	struct vm_heap *heap,
	size_t mark)
{
	struct vm_heap_head *head;

	/* A stack lower than the mark lost pins of a caller, which holds values nobody visits. */
	head = (struct vm_heap_head *)(void *)heap;
	assert(mark <= head->pin_count);

	/* The entries above the mark are free again. */
	head->pin_count = mark;
}

/*
 * Takes off every pin made since vm_pin_enter reported mark, and gives back
 * the status its caller returns: "return vm_pin_return(heap, mark, status);".
 * It is for an int alone; a function that gives back anything else calls
 * vm_pin_leave and returns that.
 */
static __inline int
vm_pin_return(
	struct vm_heap *heap,
	size_t mark,
	int status)
{
	/* The caller uses no slot of its own any more. */
	vm_pin_leave(heap, mark);

	/* What the caller gives back. */
	return status;
}

/* Puts an entry on the stack of pins, for the functions that pin something. */
static __inline void
vm_pin_push(
	struct vm_heap *heap,
	void *address,
	size_t count)
{
	struct vm_heap_head *head;
	struct vm_pin_entry *entry;

	/* A full table grows, or ends the program. */
	head = (struct vm_heap_head *)(void *)heap;
	if (head->pin_count == head->pin_committed)
		vm_pin_grow(heap);

	/* The entry, which counts from here on. */
	entry = &head->pins[head->pin_count];
	entry->address = address;
	entry->count = count;
	head->pin_count++;
}

/* Pins a local variable that has no value yet: it is undefined afterwards. */
static __inline void
vm_pin_local(
	struct vm_heap *heap,
	vm_value *slot)
{
	/* The slot holds a value before the collector can look at it. */
	*slot = VM_VALUE_UNDEFINED;
	vm_pin_push(heap, slot, 1U);
}

/*
 * Pins count values that follow one another, each of which holds a value
 * already (count may be 0).  They must not move while they are pinned.
 */
static __inline void
vm_pin_local_values(
	struct vm_heap *heap,
	vm_value *first,
	size_t count)
{
	/* The two largest counts say something else (struct vm_pin_entry). */
	assert(count < (size_t)-2);

	/* One entry stands for all of them. */
	vm_pin_push(heap, first, count);
}

/* Tells whether a fixed cell is an owned body. */
static __inline int
vm_cell_is_owned(
	const struct vm_cell *cell)
{
	const struct vm_native_class *class;

	/* Another cell has no class. */
	if ((cell->type->flags & VM_CELL_NATIVE) == 0U)
		return 0;

	/* The type begins the class of a body. */
	class = (const struct vm_native_class *)(const void *)cell->type;
	if ((class->flags & VM_NATIVE_OWNED) != 0U)
		return 1;

	/* It is a shared one. */
	return 0;
}

/*
 * Keeps a cell that is never moved alive in a pinned variable, until another
 * value is stored there.  fixed is the address the cell begins at, never one
 * inside it; NULL keeps nothing.
 *
 * An owned body lives as long as its object, so that the variable has the
 * value of that for one, which was tied before.  The variable is therefore not
 * read as the cell that was given: who needs that keeps its address besides.
 * And as the object may be young, no function for fixed cells alone
 * (VM_ROOT_FIXED_ONLY) visits the variable.
 */
static __inline void
vm_keep(
	vm_value *root,
	const void *fixed)
{
	int owned;

	/* No cell: the variable has the empty value, which the collector passes over. */
	if (fixed == NULL) {
		*root = VM_VALUE_EMPTY;
		return;
	}

	/* What an owned body dies with; before the tie that is nothing, and nothing would keep the body. */
	owned = vm_cell_is_owned((const struct vm_cell *)fixed);
	if (owned) {
		*root = ((const struct vm_native *)fixed)->object;
		assert(*root != VM_VALUE_EMPTY);
		return;
	}

	/* The cell as a value. */
	*root = vm_value_cell(fixed);
}

/*
 * Tells whether a value may be a young cell: every young cell is, and of the
 * values that are no cell only one that is made later (VM_VALUE_LAZY_TAG),
 * where addresses are as small as its number.  A store may take that one for
 * a cell, but what reads the cell asks vm_value_is_cell as well.
 */
static __inline int
vm_value_is_young(
	const struct vm_heap *heap,
	vm_value value)
{
	const struct vm_heap_head *head;

	/* The young cells are one range of addresses, which no number and no small constant is in. */
	head = (const struct vm_heap_head *)(const void *)heap;
	if (value - head->young_base < head->young_size)
		return 1;

	/* A cell elsewhere, or no cell. */
	return 0;
}

/* Tells whether a cell is young. */
static __inline int
vm_cell_is_young(
	const struct vm_heap *heap,
	const void *cell)
{
	int young;

	/* Its address is its value. */
	young = vm_value_is_young(heap, vm_value_cell(cell));
	return young;
}

/*
 * Stores a value in a slot of a cell, owner, and tells the collector of it.
 * The slot is in the cell or in memory the cell owns.
 */
static PORTABLE_ALWAYS_INLINE void
vm_write(
	struct vm_heap *heap,
	void *owner,
	vm_value *slot,
	vm_value value)
{
	struct vm_cell *cell;
	int young;

	/* The store comes first: a cell in the remember set has the value in its slot. */
	*slot = value;

	/* Only a young cell has to be found by a collection of the young. */
	young = vm_value_is_young(heap, value);
	if (!young)
		return;

	/* A young owner is visited by that collection anyway. */
	young = vm_cell_is_young(heap, owner);
	if (young)
		return;

	/* An owner in the set needs no more, but a large one marks the part the slot is in. */
	cell = (struct vm_cell *)owner;
	if ((cell->gc & (VM_GC_REMEMBERED | VM_GC_LARGE)) == VM_GC_REMEMBERED)
		return;

	/* The owner joins the set. */
	vm_heap_remember(heap, cell, slot);
}

/* Tells the collector that count slots of a cell, owner, from first on were just written (copied or moved). */
static __inline void
vm_write_range(
	struct vm_heap *heap,
	void *owner,
	const vm_value *first,
	size_t count)
{
	struct vm_cell *cell;
	size_t index;
	int young;

	/* A young owner is visited whole by a collection of the young. */
	young = vm_cell_is_young(heap, owner);
	if (young)
		return;

	/* Every part of a large owner that has a young cell is told of; one slot does for another owner. */
	cell = (struct vm_cell *)owner;
	for (index = 0; index < count; index++) {
		if ((cell->gc & (VM_GC_REMEMBERED | VM_GC_LARGE)) == VM_GC_REMEMBERED)
			return;

		/* A slot without a young cell asks for nothing. */
		young = vm_value_is_young(heap, first[index]);
		if (young)
			vm_heap_remember(heap, cell, &first[index]);
	}
}

/*
 * Reports the value of the object in use for a value that may be a stale
 * object's; any other value is reported as it is.
 */
static __inline vm_value
vm_cell_newest(
	vm_value value)
{
	const struct vm_cell *cell;
	int is_cell;

	/* A number or a constant is not replaced. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return value;

	/* Follows the objects that were replaced to the one that was not. */
	cell = vm_value_as_cell(value);
	while ((cell->gc & VM_GC_STALE) != 0U) {
		value = ((const struct vm_object_head *)(const void *)cell)->link.newer;
		cell = vm_value_as_cell(value);
	}

	/* The cell of value has not been replaced. */
	return value;
}

#endif

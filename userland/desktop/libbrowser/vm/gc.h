/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What C code tells the collector about the values it holds, and how it
 * writes and compares them.
 *
 * A value C code keeps over anything that may collect is in a slot the
 * collector knows, which it reads and writes at every collection:
 *
 * - a local variable or a parameter is pinned (vm_pin_local and the other
 *   vm_pin_ functions).  The pins are a stack: a function takes the height
 *   as it begins (vm_pin_enter) and gives it back on every way out
 *   (vm_pin_leave).  A native function the engine calls (vm_call, a script)
 *   may leave them to it, which puts the height back when the native
 *   returns, whatever it returns; C code that calls one by its pointer does
 *   not, so a native that is called so leaves none.  A variable that never
 *   holds a cell (a number, a boolean, undefined), or only one that is never
 *   moved and is kept alive otherwise (an atom), needs no pin.
 * - a variable of the file's, or a slot of a structure that lives long, is
 *   a global pin (vm_pin_global) until it is taken off again.
 * - a structure with many slots gives a function that visits each of them
 *   (vm_root_add).
 *
 * A pinned slot holds a value whenever the collector may look, never bytes
 * nobody wrote.  Its cell may be moved: a pointer taken out of the slot
 * (vm_object_of) is good until the next call that may collect, and is taken
 * out anew after it.  A cell is therefore never known by its address: two
 * values are the same object when vm_same_object says so.
 *
 * A cell that is never moved is kept by its address, and C code that holds
 * one over a call of a script in no pinned slot has to be waited for before
 * it can be freed.  The engine counts such C code (struct vm_cover).
 *
 * A comment "gc-lint: RULE NAME reason" says why its line, or the line below
 * it, is right although what it does with NAME (the variable, or another name
 * that the checker's message gives) does not keep that rule.  gc-lint is a
 * checker of these rules that is kept outside this tree.
 *
 * vm/vm.h includes this file at its end; what is not here is in vm/heap-pin.c.
 */

#ifndef KEILAND_BROWSER_VM_GC_H
#define KEILAND_BROWSER_VM_GC_H

#include "vm/vm.h"

#include <assert.h>
#include <stddef.h>

/*
 * A property's key: an atom, a symbol, or an array index as a number.  It is
 * never moved, so it needs no pin.  A string that is no atom is not a key,
 * and names no property if it is given as one: vm_key_from_text makes the
 * key of a string, and vm_to_key that of any value.
 */
typedef vm_value vm_key;

#if !VM_HEAP_NEW
/*
 * A walk of the collector over slots: a function that visits a structure's
 * slots (vm_root_visit) is given one and hands it on.  heap is the heap
 * whose collection runs.
 */
struct vm_visitor {
	struct vm_heap *heap;
};

/* Visits every slot of a structure (vm_visit_value and the others); it neither allocates in the heap nor writes. */
typedef void (*vm_root_visit)(struct vm_visitor *visitor, void *context);

/* vm_root_add: the visitor has only cells that are never moved (vm_visit_fixed). */
#define VM_ROOT_FIXED_ONLY	0x1U

/*
 * A pinned array that grows: where its owner keeps the array's address and
 * its count, read anew by each collection.  It is a local variable beside
 * the array's own, and vm_pin_vector fills it.
 */
struct vm_pin_vector {
	vm_value *const *first;
	const size_t *count;
};

/*
 * One pin of a running C function: count values from address on, or, with
 * one of the last two counts there are, the address of what says where the
 * values are (heap-pin.c).
 */
struct vm_pin_entry {
	void *address;
	size_t count;
};
#endif

/*
 * A cover: the word of the C code that runs now, from where its stretch
 * began (struct vm_segment) to where it calls a script, that every cell that
 * is never moved and that it uses after the call is in a pinned slot
 * (vm_keep).  It is handed from function to function as an argument and is
 * never stored; a function that does not take one ends it, for what it calls
 * is given none.  segment is the number of the stretch it is good for.
 *
 * A call that is given no cover, or one of another stretch (a script or a
 * native was entered since, or that stretch ended), is counted in the agent
 * for as long as it runs.  So a cover that is forgotten makes cells wait,
 * and never frees one too early.
 */
struct vm_cover {
	struct vm_agent *agent;
	uint64_t segment;
};

/* No cover: what a function that gives no word hands to one that takes a cover. */
#define VM_COVER_NONE	((struct vm_cover){ NULL, 0U })

/*
 * A check that the calls are counted as they are.  A test program
 * (VM_GC_TEST_STACK) ends where one does not hold.  Any other goes on: the
 * counts are put back to what they were, or cells wait longer than they need.
 */
#if VM_GC_TEST_STACK
#define VM_COVER_CHECK(holds)	assert(holds)
#else
#define VM_COVER_CHECK(holds)	((void)0)
#endif

/*
 * What the agent said before a counted call, to be put back when it returns
 * (vm_segment_leave); added is what the call itself added to uncovered.
 */
struct vm_segment_call {
	struct vm_segment *segment;
	uint32_t calls;
	uint32_t uncovered;
#if VM_GC_TEST_STACK
	uint32_t added;
#endif
};

/* The cells whose layout only the engine's own files have (vm/bytecode.h, vm/internal.h). */
struct vm_generator;
struct vm_promise;
struct vm_promise_job;

#if !VM_HEAP_NEW
/* The two constants in slots, for a parameter that takes a slot's address. */
extern const vm_value vm_undefined_slot;
extern const vm_value vm_null_slot;

/* The pins of the running C functions, a stack: the ones below, and these. */
void vm_pin_vector(struct vm_heap *heap, struct vm_pin_vector *pin, vm_value *const *first, const size_t *count);
void vm_pin_wb_vector(struct vm_heap *heap, const struct wb_vector *vector);
void vm_unpin_local(struct vm_heap *heap, size_t mark, const vm_value *slot);
void vm_pin_grow(struct vm_heap *heap);
#endif

/*
 * The end of a round of the program's loop, where no C function that pins a
 * slot or holds the address of an object's memory is running: it frees the
 * memory that waits for this (vm_heap_free_later), which stays until it is
 * called.
 */
void vm_pin_round_end(struct vm_heap *heap);

#if !VM_HEAP_NEW
/* Pins a parameter that was passed by value, which holds its value already; parameter is its address. */
#define vm_pin_argument(heap, parameter)	vm_pin_local_values((heap), (parameter), 1U)

/* The slots that outlive a call. */
int vm_pin_global(struct vm_heap *heap, vm_value *slot);
void vm_unpin_global(struct vm_heap *heap, const vm_value *slot);
int vm_root_add(struct vm_heap *heap, vm_root_visit visit, void *context, unsigned flags);
void vm_root_remove(struct vm_heap *heap, vm_root_visit visit, void *context);

/*
 * A stretch of code that must not collect, for it holds a pointer no slot has.
 * It allocates no cell that may move.  The two only count the stretches; in
 * the programs of the test of moving (VM_GC_TEST_STACK) a place in one that
 * may collect ends the program.
 */
void vm_no_gc_begin(struct vm_heap *heap);
void vm_no_gc_end(struct vm_heap *heap);
#endif

/*
 * The covers of what may give one (agent.c).
 *
 * A native asks as it begins, with its own name: the cover is good until it
 * returns.  A native that C code called by its name, not through the engine,
 * gets none.
 *
 * A piece of the host's work (a timer, an event, a part of a round of the
 * program's loop) asks for one as it begins and gives it back as it ends, on
 * the thread that runs the heap's scripts and with none running; begun inside
 * another piece of work, or under a script, it gets none, and what it gives
 * back then changes nothing.  Such a piece is never around a wait that lets
 * another thread run the agent's scripts, and its cover is good on its own
 * thread alone (vm_cover_task_check).
 */
struct vm_cover vm_cover_native(struct vm_realm *realm, vm_native self);
struct vm_cover vm_cover_task_begin(struct vm_heap *heap);
void vm_cover_task_end(struct vm_heap *heap, struct vm_cover cover);
int vm_cover_task_check(const struct vm_agent *agent);

/*
 * The calls of vm/core.h, vm/vm.h and js/js.h with a cover first.
 *
 * What is called and its this (the callee, the constructor, new_target, the
 * array) and the arguments are in slots that stay, whatever the script frees:
 * a pinned variable, a register of a script, the arguments the caller was
 * itself given, or a slot it was itself given.  They are never a field of a
 * cell, of an object's body or of a realm.  The first three are macros like
 * those of vm/core.h.
 */
#define vm_function_call_covered(cover, ...)		vm_function_call_from((cover), __func__, __VA_ARGS__)
#define vm_function_construct_covered(cover, ...)	vm_function_construct_from((cover), __func__, __VA_ARGS__)
#define vm_function_call_array_covered(cover, ...)	vm_function_call_array_from((cover), __func__, __VA_ARGS__)
int vm_generator_resume_covered(struct vm_cover cover, struct vm_realm *realm, vm_value generator, vm_value value, int how, vm_value *result, int *done, int *direct_result, struct vm_realm **result_realm);
int vm_generator_continue_covered(struct vm_cover cover, struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how);
int vm_promise_run_job_covered(struct vm_cover cover, struct vm_realm *realm, vm_value job, vm_value argument);
int vm_run_jobs_covered(struct vm_cover cover, struct vm_realm *realm, vm_job_report report, vm_job_failure failure, void *context);
void vm_heap_collect_covered(struct vm_heap *heap, struct vm_cover cover);

#if VM_HEAP_NEW
/*
 * Tells the heap that a callback has ended, where few of the young cells are in
 * use.  The caller does so at the end of every callback, whatever that made:
 * the heap alone decides what there is to collect, and skips the young cells
 * only when none was made since the last time.  It does nothing where the heap
 * must not collect, in a stretch of vm_no_gc_begin or while it is lent.
 */
void vm_heap_callback_end(struct vm_heap *heap, struct vm_cover cover);
#endif

/* The three values of a descriptor are one run of slots (vm_pin_descriptor). */
_Static_assert(offsetof(struct vm_descriptor, getter) == offsetof(struct vm_descriptor, value) + sizeof(vm_value) &&
	       offsetof(struct vm_descriptor, setter) == offsetof(struct vm_descriptor, getter) + sizeof(vm_value),
	       "the values of a descriptor follow one another");

#if !VM_HEAP_NEW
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
	/* One entry stands for all of them. */
	vm_pin_push(heap, first, count);
}

/*
 * Keeps a cell that is never moved (a DOM node, a fixed string) alive in a
 * pinned variable, until another value is stored there.  fixed is the
 * address the cell begins at, never one inside it; NULL keeps nothing.
 */
static __inline void
vm_keep(
	vm_value *root,
	const void *fixed)
{
	/* No cell: the variable has the empty value, which the collector passes over. */
	if (fixed == NULL) {
		*root = VM_VALUE_EMPTY;
		return;
	}

	/* The cell as a value. */
	*root = vm_value_cell(fixed);
}
#endif

/* Pins the three values of a descriptor, a local variable, as vm_pin_local_values does: they have been given values already. */
static __inline void
vm_pin_descriptor(
	struct vm_heap *heap,
	struct vm_descriptor *descriptor)
{
	/* The value, the getter and the setter, as one entry of the stack. */
	vm_pin_local_values(heap, &descriptor->value, 3U);
}

/*
 * Tells whether a cover is that of the stretch of C code that runs now.
 */
static PORTABLE_ALWAYS_INLINE int
vm_cover_holds(
	const struct vm_agent *agent,
	struct vm_cover cover)
{
	/* No cover at all: a stretch nobody asked a cover of has the number 0 too, so this comes first. */
	if (cover.segment == 0U)
		return 0;

	/* A script runs above the stretch the cover is of. */
	if (agent->segment == NULL)
		return 0;

	/* One of another agent, or of a stretch that ended or that lies below another. */
	if (cover.agent != agent || cover.segment != agent->segment->number)
		return 0;

	/* The host's work goes on on the thread that began it. */
	if (agent->segment == &agent->task_segment)
		return vm_cover_task_check(agent);

	/* So does a native's under it, which only a test looks at; under no such work the outermost call has no cover. */
	VM_COVER_CHECK(agent->began_on == NULL || vm_cover_task_check(agent));

	/* It is this stretch's. */
	return 1;
}

/*
 * Counts a call from C code to a script or a native as it begins, with the
 * cover it was given, and the name of the function that calls.  No stretch
 * of C code runs until something begins one above it.
 */
static PORTABLE_ALWAYS_INLINE void
vm_segment_enter(
	struct vm_agent *agent,
	struct vm_cover cover,
	const char *name,
	struct vm_segment_call *call)
{
	int holds;

	/* As it is now. */
	call->segment = agent->segment;
	call->calls = agent->calls;
	call->uncovered = agent->uncovered;

	/* Without a cover it is waited for, and the first one is known by name. */
	holds = vm_cover_holds(agent, cover);
	if (!holds) {
		if (agent->uncovered == 0U)
			agent->blocker = name;
		agent->uncovered++;
	}

#if VM_GC_TEST_STACK
	/* The check at its end asks for what it added. */
	call->added = agent->uncovered - call->uncovered;
#endif

	/* A script or a native begins. */
	agent->calls++;
	agent->segment = NULL;
}

/* Ends a call that vm_segment_enter counted: the stretch of C code that made it goes on. */
static PORTABLE_ALWAYS_INLINE void
vm_segment_leave(
	struct vm_agent *agent,
	const struct vm_segment_call *call)
{
	/* Whatever ran in it ended all the calls it made. */
	VM_COVER_CHECK(agent->calls == call->calls + 1U);
	VM_COVER_CHECK(agent->uncovered == call->uncovered + call->added);

	/* The counts, and the stretch, as they were: a wrong count made in the call ends with it. */
	agent->calls = call->calls;
	agent->uncovered = call->uncovered;
	agent->segment = call->segment;

	/* Deferred dead fixed cells may be freed once no uncovered call remains on the stack. */
	if (agent->uncovered == 0U && agent->body_heaps != 0U) {
		uint32_t expected;

		expected = 0U;
		(void)portable_atomic_compare_exchange(&agent->terminate, &expected, VM_AGENT_LOOK, 0, PORTABLE_RELAXED,
		    PORTABLE_RELAXED);
	}
}

/*
 * Has the host's piece of work the cover is of stand aside, so that what the
 * caller runs next begins pieces of its own, which get none inside another.
 * Reports the thread that began it, for vm_segment_resume, or NULL where the
 * cover is not that work's and nothing changes.
 */
static __inline const void *
vm_segment_pause(
	struct vm_agent *agent,
	struct vm_cover cover)
{
	const void *began_on;
	int holds;

	/* None, or the cover of a native, whose script goes on below. */
	holds = vm_cover_holds(agent, cover);
	if (!holds || agent->segment != &agent->task_segment)
		return NULL;

	/* No stretch of C code runs until the next piece begins. */
	began_on = agent->began_on;
	agent->task_segment.number = 0U;
	agent->segment = NULL;
	agent->began_on = NULL;
	return began_on;
}

/* Goes on with the piece of work that stood aside, if one did: its cover is good again. */
static __inline void
vm_segment_resume(
	struct vm_agent *agent,
	struct vm_cover cover,
	const void *began_on)
{
	/* The pieces begun meanwhile have ended. */
	if (began_on == NULL)
		return;
	VM_COVER_CHECK(agent->task_segment.number == 0U && agent->calls == 0U);
	agent->task_segment.number = cover.segment;
	agent->segment = &agent->task_segment;
	agent->began_on = began_on;
}

#if !VM_HEAP_NEW
/* Visits a slot: its cell, if it holds one, is kept, and the slot has the cell's address after the collection. */
static __inline void
vm_visit_value(
	struct vm_visitor *visitor,
	vm_value *slot)
{
	/* The heap's own visit skips the numbers, the constants and the empty value. */
	vm_heap_visit_value(visitor->heap, slot);
}

/* Visits count slots that follow one another. */
static __inline void
vm_visit_values(
	struct vm_visitor *visitor,
	vm_value *first,
	size_t count)
{
	size_t index;

	/* Each slot by itself. */
	for (index = 0; index < count; index++)
		vm_heap_visit_value(visitor->heap, &first[index]);
}

#if VM_GC_TEST_STACK
extern const struct vm_cell_type vm_forwarded_type;

/*
 * Tells whether a cell may be visited by its address: its type never moves,
 * it is an atom or a string made to stay, or it is a BigInt made old
 * (vm_heap_alloc_old), which has no mark of its own and which marking by
 * value keeps where it is.
 */
static __inline int
vm_visit_is_fixed(
	const struct vm_heap *heap,
	const struct vm_cell *cell)
{
	int young;

	/* The type says it, or the collection has been here already. */
	if (cell->type == NULL || cell->type == &vm_forwarded_type)
		return 1;
	if ((cell->type->flags & (VM_CELL_PRETENURE | VM_CELL_FIXED)) != 0U)
		return 1;

	/* A string says it itself. */
	if (cell->type == &vm_string_type)
		return (((const struct vm_string *)(const void *)cell)->flags & (VM_STRING_ATOM | VM_STRING_FIXED)) != 0U;

	/* A young BigInt was not made to stay. */
	young = vm_heap_is_young(heap, cell);
	return cell->type == &vm_bigint_type && !young;
}
#endif

/* Visits a cell that is never moved, by its address; NULL is nothing. */
static __inline void
vm_visit_fixed(
	struct vm_visitor *visitor,
	void *cell)
{
#if VM_GC_TEST_STACK
	int fixed;

	/* Only a cell that never moves may be visited by address. */
	if (cell != NULL) {
		fixed = vm_visit_is_fixed(visitor->heap, cell);
		assert(fixed);
	}
#endif

	/* Marking by value leaves the cell where it is. */
	vm_heap_mark(visitor->heap, cell);
}

/*
 * Stores a value in a slot of a cell, owner, and tells the collector of it.
 * The slot is in the cell or in an array the cell owns.
 */
static PORTABLE_ALWAYS_INLINE void
vm_write(
	struct vm_heap *heap,
	void *owner,
	vm_value *slot,
	vm_value value)
{
	/* The store, then the barrier, which looks at what was stored. */
	*slot = value;
	vm_heap_barrier_value(heap, owner, value);
}

/* Tells the collector that count slots of a cell, owner, from first on were just written (copied or moved). */
static PORTABLE_ALWAYS_INLINE void
vm_write_range(
	struct vm_heap *heap,
	void *owner,
	const vm_value *first,
	size_t count)
{
	/* The owner is remembered whole, so where the slots are does not matter. */
	(void)first;
	(void)count;
	vm_heap_barrier_owner(heap, owner);
}
#endif

/*
 * Reports the object in use for one that may be stale (struct vm_object):
 * itself, or the one that took its place.  There is one: NULL is not to be
 * given to this function nor to those below that report the one in use for an
 * object, a function or a promise, since they read its header.
 */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_now(
	struct vm_object *object)
{
#if VM_GC_TEST_STACK
	/* The programs of the test of moving see to it that there is an object. */
	assert(object != NULL && vm_value_is_object(vm_value_cell(object)));
#endif

	/* A larger object may have been replaced by a larger one in its turn. */
	while ((object->cell.gc & VM_GC_STALE) != 0U)
		object = (struct vm_object *)(void *)vm_value_as_cell(object->link.newer);

	/* This one has the object's fields. */
	return object;
}

/* Reports the object in use for one that is only read (vm_object_now). */
static PORTABLE_ALWAYS_INLINE const struct vm_object *
vm_const_object_now(
	const struct vm_object *object)
{
#if VM_GC_TEST_STACK
	/* The programs of the test of moving see to it that there is an object. */
	assert(object != NULL && vm_value_is_object(vm_value_cell(object)));
#endif

	/* A larger object may have been replaced by a larger one in its turn. */
	while ((object->cell.gc & VM_GC_STALE) != 0U)
		object = (const struct vm_object *)(const void *)vm_value_as_cell(object->link.newer);

	/* This one has the object's fields. */
	return object;
}

/* Reports the function in use for one that may be stale. */
static PORTABLE_ALWAYS_INLINE struct vm_function *
vm_function_now(
	struct vm_function *function)
{
	/* A function begins with its object. */
	return (struct vm_function *)(void *)vm_object_now(&function->object);
}

/* Reports the promise in use for one that may be stale. */
static PORTABLE_ALWAYS_INLINE struct vm_promise *
vm_promise_now(
	struct vm_promise *promise)
{
	/* A promise begins with its object. */
	return (struct vm_promise *)(void *)vm_object_now((struct vm_object *)(void *)promise);
}

/* Gives an object another prototype, or none (NULL), and tells the collector of it; the object is not stale. */
static PORTABLE_ALWAYS_INLINE void
vm_object_put_prototype(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_object *prototype)
{
	/* The programs of the test of moving see to it that no one asks a stale one. */
#if VM_GC_TEST_STACK
	assert((object->cell.gc & VM_GC_STALE) == 0U);
#endif

	/* None is null. */
	if (prototype == NULL) {
		object->link.prototype = VM_VALUE_NULL;
		return;
	}

	/* The object is the owner of the slot. */
	vm_write(heap, object, &object->link.prototype, vm_value_cell(vm_object_now(prototype)));
}

/*
 * Reports the object of an object's value, good until the next call that may
 * collect.  The value is an object's: the empty value, which stands for no
 * object in a slot, and null are not to be given to this function nor to
 * vm_function_of and vm_promise_of, and the caller tells them apart first.
 */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_of(
	vm_value value)
{
#if VM_GC_TEST_STACK
	/* The programs of the test of moving see to it that there is an object. */
	assert(vm_value_is_object(value));
#endif

	/* An object begins with its cell, and the value may be that of a stale one. */
	return vm_object_now((struct vm_object *)(void *)vm_value_as_cell(value));
}

/* Tells whether a value refers to a stale object, whose value vm_object_fix makes that of the one in use. */
static PORTABLE_ALWAYS_INLINE int
vm_value_is_stale(
	vm_value value)
{
	/* Only an object's cell has the bit. */
	return vm_value_is_cell(value) && (vm_value_as_cell(value)->gc & VM_GC_STALE) != 0U;
}

/* Reports an object's prototype, or NULL for none; the object is not stale. */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_prototype(
	const struct vm_object *object)
{
	/* The programs of the test of moving see to it that no one asks a stale one. */
#if VM_GC_TEST_STACK
	assert((object->cell.gc & VM_GC_STALE) == 0U);
#endif

	/* The slot has an object's value or null. */
	if (object->link.prototype == VM_VALUE_NULL)
		return NULL;

	/* The prototype may have been replaced since. */
	return vm_object_of(object->link.prototype);
}

/*
 * Reports the elements of an object that is not stale: element_capacity
 * values.  They are part of the cell, so the address is good only until the
 * next call that may collect or that may give the object an element or a
 * property, also where the object itself is in a slot: take it again then.
 */
static PORTABLE_ALWAYS_INLINE vm_value *
vm_object_elements(
	const struct vm_object *object)
{
	/* The programs of the test of moving see to it that no one asks a stale one. */
#if VM_GC_TEST_STACK
	assert((object->cell.gc & VM_GC_STALE) == 0U);
#endif

	/* They end the cell. */
	return (vm_value *)(uintptr_t)((const unsigned char *)object + object->elements_at);
}

/*
 * The cells of the other kinds, each of a value that is known to be of the
 * kind, good until the next call that may collect.  Only a function and a
 * promise are objects as well.
 */

/*
 * Reports the function of a function's value as the value has it, which may
 * be a stale one: only what never changes after it was made may be read of
 * it (its type and kind, its code, realm, native, construct and env).
 */
static PORTABLE_ALWAYS_INLINE struct vm_function *
vm_function_fixed_part(
	vm_value value)
{
	/* The object begins the structure. */
	return (struct vm_function *)(void *)vm_value_as_cell(value);
}

/* Reports the function of a function's value. */
static PORTABLE_ALWAYS_INLINE struct vm_function *
vm_function_of(
	vm_value value)
{
	/* The object begins the structure. */
	return (struct vm_function *)(void *)vm_object_of(value);
}

/* Reports the promise of a promise's value. */
static PORTABLE_ALWAYS_INLINE struct vm_promise *
vm_promise_of(
	vm_value value)
{
	/* The object begins the structure. */
	return (struct vm_promise *)(void *)vm_object_of(value);
}

/* Reports the environment of an environment's value. */
static PORTABLE_ALWAYS_INLINE struct vm_env *
vm_env_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_env *)(void *)vm_value_as_cell(value);
}

/* Reports the BigInt of a BigInt's value. */
static PORTABLE_ALWAYS_INLINE struct vm_bigint *
vm_bigint_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_bigint *)(void *)vm_value_as_cell(value);
}

/* Reports the pair of functions of an accessor's value. */
static PORTABLE_ALWAYS_INLINE struct vm_accessor *
vm_accessor_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_accessor *)(void *)vm_value_as_cell(value);
}

/* Reports the suspended run of a generator cell's value (the internal value of a generator object). */
static PORTABLE_ALWAYS_INLINE struct vm_generator *
vm_generator_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_generator *)(void *)vm_value_as_cell(value);
}

/* Reports the job of a promise job's value. */
static PORTABLE_ALWAYS_INLINE struct vm_promise_job *
vm_promise_job_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_promise_job *)(void *)vm_value_as_cell(value);
}

/* Reports the call stack of a stack trace's value. */
static PORTABLE_ALWAYS_INLINE struct vm_stack_trace *
vm_stack_trace_of(
	vm_value value)
{
	/* The cell begins the structure. */
	return (struct vm_stack_trace *)(void *)vm_value_as_cell(value);
}

/*
 * Reports the object of a slot the collector knows that holds one, and
 * leaves in the slot the address it reports: the same object, so that a
 * function that only reads its slot may do it, as a collection does.
 */
static PORTABLE_ALWAYS_INLINE struct vm_object *
vm_object_fix(
	const vm_value *slot)
{
	struct vm_object *object;

	/* The slot of an object that was replaced has the address of the old cell until then. */
	object = vm_object_of(*slot);
	*(vm_value *)(uintptr_t)slot = vm_value_cell(object);
	return object;
}

/*
 * Tells whether two values, of any kinds, are the same object.  Two that are
 * no objects are the same when they are the same bits, so it is not the ===
 * of numbers and strings: the caller knows that one of them is an object, or
 * compares what the bits stand for itself.
 */
static PORTABLE_ALWAYS_INLINE int
vm_same_object(
	vm_value left,
	vm_value right)
{
	int left_stale;
	int right_stale;

	/* The same cell. */
	if (left == right)
		return 1;

	/* Two cells are one object only when one of them, at least, is stale. */
	left_stale = vm_value_is_stale(left);
	right_stale = vm_value_is_stale(right);
	if (!left_stale && !right_stale)
		return 0;

	/* The other is no object, or it is the object that one of them stands for. */
	if (!vm_value_is_cell(left) || !vm_value_is_cell(right))
		return 0;
	return vm_value_newest(left) == vm_value_newest(right);
}

/* The same of two objects C code holds by their addresses, each of which may be NULL, unlike what vm_object_now is given. */
static PORTABLE_ALWAYS_INLINE int
vm_same_object_at(
	const struct vm_object *left,
	const struct vm_object *right)
{
	/* NULL is the empty value, which is no cell. */
	return vm_same_object(vm_value_cell(left), vm_value_cell(right));
}

#endif

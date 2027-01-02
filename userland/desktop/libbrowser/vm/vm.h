/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared execution engine of browser: the garbage-collected heap,
 * strings, atoms, values, objects, bytecode and interpreter that JavaScript
 * and Wasm share.
 *
 * The heap is non-moving mark-and-sweep.  Its roots are found by scanning
 * the C stack conservatively (every word that points into a live cell
 * keeps it) and by the tracers and root slots its users register; inside
 * the heap each cell's type traces the cells it refers to exactly.  A cell
 * held only from memory the collector cannot see (malloc'd arrays, arenas)
 * must be reported by a tracer, or it is freed under its holder.
 *
 * One heap serves one tab; nothing is shared between heaps.
 *
 * One thread at a time runs a heap's scripts, in tasks of its agent
 * (struct vm_agent: the heap's own, or one its user shares among the heaps
 * of a view): vm_agent_task_begin numbers the task, and any other thread
 * may ask that numbered task to end (vm_agent_request_termination).  The
 * engine looks at the request at every loop's head, at every entry to a
 * function and now and then inside the long native functions, and leaves
 * the task with VM_TERMINATED.
 *
 * The thread that runs a task may lend the heap to another thread for a
 * piece of work that runs no script (vm_heap_lend: the agent's lender runs
 * it there while the task's thread waits).  While the heap is lent it does
 * not collect; the thread it is lent to (a borrower,
 * vm_thread_set_borrower) never collects and never enters a script.
 */

#ifndef KEILAND_BROWSER_VM_H
#define KEILAND_BROWSER_VM_H

#include "base/base.h"
#include "vm/value.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The string's characters are UTF-16 code units rather than Latin-1 bytes. */
#define VM_STRING_WIDE 0x1U

/* The string is its heap's atom for these characters. */
#define VM_STRING_ATOM 0x2U

/* The hash field holds the string's hash. */
#define VM_STRING_HASHED 0x4U

/* The characters are the first length units of a separate buffer cell (struct vm_string_buffered). */
#define VM_STRING_BUFFERED 0x8U

/* The string is never moved, for C code that keeps its address (vm_string_fix and the vm_string_fixed_ functions). */
#define VM_STRING_FIXED 0x10U

/* The longest string, in UTF-16 units (Chromium's; a longer one is a RangeError). */
#define VM_STRING_LENGTH_MAX ((1U << 29) - 24U)

/* The attributes of a property. */
#define VM_PROPERTY_WRITABLE 0x1U
#define VM_PROPERTY_ENUMERABLE 0x2U
#define VM_PROPERTY_CONFIGURABLE 0x4U
#define VM_PROPERTY_ACCESSOR 0x8U
/* A native view's named property, which assignment does not see (only a virtual property carries it). */
#define VM_PROPERTY_NAMED 0x10U

/* The attributes of a property made by assignment. */
#define VM_PROPERTY_DEFAULT (VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE)

/* The status a native function or an engine call reports when it threw (the value is the realm's exception). */
#define VM_THROWN (-1)

/*
 * The status every engine call reports when another thread asked the task
 * that runs to end (vm_heap_request_termination).  Unlike VM_THROWN it is
 * not an exception: no catch and no finally of the script runs, and it goes
 * up through every frame and native function to whoever began the task.
 */
#define VM_TERMINATED (-3)

struct vm_realm;

/*
 * A native function: what it does when called, with the this value and
 * the arguments; it stores its result, and returns 0, VM_THROWN with the
 * realm's exception set, or an errno value.
 */
typedef int (*vm_native)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * A piece of work lent with a heap to another thread (vm_heap_lend), which
 * runs no script: its outcome, 0 or an errno value.
 */
typedef int (*vm_lend_work)(void *argument);

/*
 * The agent's lender: runs a piece of work on its own thread and returns
 * the work's outcome once it ran, while the calling thread waits.
 */
typedef int (*vm_lender)(void *context, vm_lend_work work, void *argument);

/*
 * A stretch of C code: from where a native or a piece of the host's work
 * begins to where it calls a script or a native.  native is the native it
 * begins with (NULL for the host's work and for what runs at a native's
 * end), and number the number it has once something in it asked for a cover
 * (vm/gc.h), 0 until then.
 */
struct vm_segment {
	vm_native native;
	uint64_t number;
};

/*
 * The tasks of the heaps that run on one thread at a time (an agent): the
 * number of the task that runs, 0 between tasks (written by the thread that
 * runs the tasks, read by any through portable_atomic; the numbers are counted for
 * the process, so no two agents' tasks share one), the task another thread
 * asked to end, 0 for none (written by any thread through portable_atomic, put
 * back to 0 by the running thread when a task begins and ends, so that a
 * request never outlives its task; VM_AGENT_DEADLINE while a deadline is
 * set), and the
 * deadline of the running task on the monotonic clock in nanoseconds, 0
 * for none (the running thread's alone), the lender its heaps are lent
 * through (NULL: the work runs on the calling thread; set before the first
 * task), and the running task's number with the moment it began (since: the
 * monotonic clock's milliseconds, cut to 32 bits, in the high half and the
 * number in the low half, 0 between tasks; written by the running thread,
 * read by any through portable_atomic, one word so that a reader never pairs a
 * number with another task's moment).  It must outlive the heaps that use
 * it.
 *
 * The units of work an agent whose user wants them counted runs
 * (vm_agent_unit_begin) are tasks of their own, each with its length told
 * to unit_hook when it ends (the running thread's alone: unit_started_ns
 * when the running unit began, unit_weak whether it is a phase that gives
 * way to a unit begun in it, unit_resume whether the phase goes on after
 * that unit).  An agent with no hook runs no units.
 *
 * What the C code on the stack keeps (vm/gc.h), all of it the running
 * thread's alone: segment is the stretch of C code that runs now, NULL while
 * a script does; task_segment is that of the host's piece of work, and
 * segments the last number a stretch got (no number is given twice).  calls
 * counts the calls from C code to a script or a native that have not
 * returned, and uncovered those of them that came without a cover; blocker
 * is the name of the function that made the first of these.  body_heaps
 * counts the agent's heaps with fixed cells to let go of.  began_on tells
 * the thread that began the piece of work, for the check that it ends there.
 */
typedef void (*vm_unit_hook)(void *context, int64_t length_us, int counted);

struct vm_agent {
	uint32_t task;
	uint32_t terminate;
	uint32_t reserved;
	uint64_t deadline_ns;
	vm_lender lend;
	void *lend_context;
	_Alignas(8) uint64_t since;
	vm_unit_hook unit_hook;
	void *unit_context;
	uint64_t unit_started_ns;
	uint32_t unit_weak;
	uint32_t unit_resume;
	struct vm_segment *segment;
	struct vm_segment task_segment;
	uint64_t segments;
	uint32_t uncovered;
	uint32_t calls;
	uint32_t body_heaps;
	uint32_t due_heaps;
	const char *blocker;
	const void *began_on;
};

/* What terminate holds while the running task has a deadline and nobody asked it to end: no task has this number. */
#define VM_AGENT_DEADLINE	0xFFFFFFFFU

/* What terminate holds while a heap in this agent asks the running script to look for a collection: no task has this number. */
#define VM_AGENT_LOOK		0xFFFFFFFEU

/* The object's flags: array identity, nonextensibility, and immutable BigInt TypedArray content. */
#define VM_OBJECT_ARRAY 0x1U
#define VM_OBJECT_NOT_EXTENSIBLE 0x2U
#define VM_OBJECT_TYPED_BIGINT 0x4U
/* An object that behaves as undefined under typeof, ToBoolean and == (document.all). */
#define VM_OBJECT_HTMLDDA 0x8U
/* An object whose native view answers a string key only when the object stores no such property (the window): a cache may read the stored one. */
#define VM_OBJECT_STRINGS_ORDINARY_FIRST 0x10U
/* A native function of the language's own built-ins: a call stack shows its frame (a host's function shows none). */
#define VM_OBJECT_BUILTIN_FRAME 0x20U
/*
 * A bytecode function whose name property is still the empty name its code
 * gave it (a definition of name that gives a value, or that changes its
 * attributes, clears it; freezing and sealing do not): a call stack shows
 * the name it was inferred by.
 */
#define VM_OBJECT_DEFAULT_NAME 0x40U
/*
 * A global object whose data properties may hold values made later
 * (VM_VALUE_LAZY_TAG); its internal value is its realm, whose lazy_make
 * makes them.  The code that reads its slots without a lookup (the global
 * caches) checks for them by this flag.
 */
#define VM_OBJECT_LAZY_SLOTS 0x80U
/* The object is an error though its kind is another (a DOMException, whose kind is a platform object's): Error.isError says so. */
#define VM_OBJECT_ERROR_DATA 0x100U
/* An error WebAssembly's code never catches: a trap's, or that of a stack overflow.  Scripts catch it as any other. */
#define VM_OBJECT_WASM_UNCATCHABLE 0x200U

/* The hints of ToPrimitive: which of valueOf and toString is tried first. */
#define VM_HINT_DEFAULT 0
#define VM_HINT_NUMBER 1
#define VM_HINT_STRING 2

/* Which fields a property descriptor has. */
#define VM_HAS_VALUE 0x01U
#define VM_HAS_WRITABLE 0x02U
#define VM_HAS_GET 0x04U
#define VM_HAS_SET 0x08U
#define VM_HAS_ENUMERABLE 0x10U
#define VM_HAS_CONFIGURABLE 0x20U

/* The states of a promise. */
#define VM_PROMISE_PENDING 0U
#define VM_PROMISE_FULFILLED 1U
#define VM_PROMISE_REJECTED 2U

/* How a generator or an async function is resumed: with a value, with an exception, or told to return. */
#define VM_RESUME_NEXT 0
#define VM_RESUME_THROW 1
#define VM_RESUME_RETURN 2

/*
 * The operators of vm_numeric: the arithmetic ones on numbers and the
 * bitwise ones on their int32 or uint32 values.
 */
enum vm_numeric_operator {
	VM_NUMERIC_SUB,
	VM_NUMERIC_MUL,
	VM_NUMERIC_DIV,
	VM_NUMERIC_MOD,
	VM_NUMERIC_EXP,
	VM_NUMERIC_AND,
	VM_NUMERIC_OR,
	VM_NUMERIC_XOR,
	VM_NUMERIC_SHL,
	VM_NUMERIC_SAR,
	VM_NUMERIC_SHR,
	VM_NUMERIC_ADD
};

/*
 * The relations of vm_relation.
 */
enum vm_relation {
	VM_RELATION_LESS,
	VM_RELATION_LESS_EQUAL,
	VM_RELATION_GREATER,
	VM_RELATION_GREATER_EQUAL
};

/*
 * The objects of a realm that the engine itself uses, beyond the three
 * prototypes every realm has: the built-ins fill them (js_install_builtins),
 * and until then they are NULL (errors are then thrown as strings).
 */
enum vm_intrinsic {
	VM_INTRINSIC_ERROR_PROTOTYPE,
	VM_INTRINSIC_TYPE_ERROR_PROTOTYPE,
	VM_INTRINSIC_RANGE_ERROR_PROTOTYPE,
	VM_INTRINSIC_REFERENCE_ERROR_PROTOTYPE,
	VM_INTRINSIC_SYNTAX_ERROR_PROTOTYPE,
	VM_INTRINSIC_EVAL_ERROR_PROTOTYPE,
	VM_INTRINSIC_URI_ERROR_PROTOTYPE,
	VM_INTRINSIC_WASM_COMPILE_ERROR_PROTOTYPE,
	VM_INTRINSIC_WASM_LINK_ERROR_PROTOTYPE,
	VM_INTRINSIC_WASM_RUNTIME_ERROR_PROTOTYPE,
	VM_INTRINSIC_BOOLEAN_PROTOTYPE,
	VM_INTRINSIC_NUMBER_PROTOTYPE,
	VM_INTRINSIC_STRING_PROTOTYPE,
	VM_INTRINSIC_SYMBOL_PROTOTYPE,
	VM_INTRINSIC_BIGINT_PROTOTYPE,
	VM_INTRINSIC_ARRAY_BUFFER_PROTOTYPE,
	VM_INTRINSIC_TYPED_ARRAY_PROTOTYPE,
	VM_INTRINSIC_DATA_VIEW_PROTOTYPE,
	VM_INTRINSIC_TYPED_PROTOTYPE_0,
	VM_INTRINSIC_TYPED_PROTOTYPE_1,
	VM_INTRINSIC_TYPED_PROTOTYPE_2,
	VM_INTRINSIC_TYPED_PROTOTYPE_3,
	VM_INTRINSIC_TYPED_PROTOTYPE_4,
	VM_INTRINSIC_TYPED_PROTOTYPE_5,
	VM_INTRINSIC_TYPED_PROTOTYPE_6,
	VM_INTRINSIC_TYPED_PROTOTYPE_7,
	VM_INTRINSIC_TYPED_PROTOTYPE_8,
	VM_INTRINSIC_TYPED_PROTOTYPE_9,
	VM_INTRINSIC_TYPED_PROTOTYPE_10,
	VM_INTRINSIC_THROW_TYPE_ERROR,
	VM_INTRINSIC_REGEXP_PROTOTYPE,
	VM_INTRINSIC_REGEXP,
	VM_INTRINSIC_DATE_PROTOTYPE,
	VM_INTRINSIC_PROMISE_PROTOTYPE,
	VM_INTRINSIC_PROMISE,
	VM_INTRINSIC_GENERATOR_PROTOTYPE,
	VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE,
	VM_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE,
	VM_INTRINSIC_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_ARRAY_VALUES,
	VM_INTRINSIC_ARRAY_ITERATOR_NEXT,
	VM_INTRINSIC_TYPED_ARRAY_VALUES,
	VM_INTRINSIC_STRING_ITERATOR,
	VM_INTRINSIC_STRING_ITERATOR_NEXT,
	VM_INTRINSIC_HAS_INSTANCE,
	VM_INTRINSIC_SYMBOL_REGISTRY,
	VM_INTRINSIC_MAP_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_SET_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_STRING_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_MAP_PROTOTYPE,
	VM_INTRINSIC_SET_PROTOTYPE,
	VM_INTRINSIC_WEAK_MAP_PROTOTYPE,
	VM_INTRINSIC_WEAK_SET_PROTOTYPE,
	VM_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE,
	VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE,
	VM_INTRINSIC_ASYNC_FROM_SYNC_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_EVAL,
	VM_INTRINSIC_REGEXP_STRING_ITERATOR_PROTOTYPE,
	VM_INTRINSIC_ERROR,
	VM_INTRINSIC_ERROR_STACK_GETTER,
	VM_INTRINSIC_ERROR_STACK_SETTER,
	VM_INTRINSIC_OBJECT_TO_STRING,
	VM_INTRINSIC_ERROR_TO_STRING,
	VM_INTRINSIC_FLOAT16_PROTOTYPE,
	/* Functions the interpreter finishes itself on the operands that need no more than the answer (NULL until installed). */
	VM_INTRINSIC_MATH_FLOOR,
	VM_INTRINSIC_MATH_RANDOM,
	VM_INTRINSIC_STRING_CHAR_AT,
	/* The built-ins as the realm was made with them, which the built-ins written in the language use (js/builtin.h). */
	VM_INTRINSIC_PRIMORDIALS,
	/* What the built-ins written in the language made at their first use (NULL until then). */
	VM_INTRINSIC_ITERATOR_PART,
	VM_INTRINSIC_RESOURCE_PART,
	/* The prototypes of WebAssembly's objects (NULL until the realm's WebAssembly object is made). */
	VM_INTRINSIC_WASM_MODULE_PROTOTYPE,
	VM_INTRINSIC_WASM_INSTANCE_PROTOTYPE,
	VM_INTRINSIC_WASM_MEMORY_PROTOTYPE,
	VM_INTRINSIC_WASM_TABLE_PROTOTYPE,
	VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE,
	VM_INTRINSIC_WASM_TAG_PROTOTYPE,
	VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE,
	/* The host's function that reads the bytes of a response for WebAssembly: source, done, failed (NULL: the realm has no responses). */
	VM_INTRINSIC_WASM_SOURCE,
	VM_INTRINSIC_WEAK_REF_PROTOTYPE,
	VM_INTRINSIC_FINALIZATION_REGISTRY_PROTOTYPE,
	VM_INTRINSICS
};

/*
 * The well-known symbols, which every realm of a heap makes
 * when it is made (the engine's own operations look them up, before any
 * built-in exists).
 */
enum vm_well_known {
	VM_SYMBOL_ASYNC_ITERATOR,
	VM_SYMBOL_HAS_INSTANCE,
	VM_SYMBOL_IS_CONCAT_SPREADABLE,
	VM_SYMBOL_ITERATOR,
	VM_SYMBOL_MATCH,
	VM_SYMBOL_MATCH_ALL,
	VM_SYMBOL_REPLACE,
	VM_SYMBOL_SEARCH,
	VM_SYMBOL_SPECIES,
	VM_SYMBOL_SPLIT,
	VM_SYMBOL_TO_PRIMITIVE,
	VM_SYMBOL_TO_STRING_TAG,
	VM_SYMBOL_UNSCOPABLES,
	VM_SYMBOL_DISPOSE,
	VM_SYMBOL_ASYNC_DISPOSE,
	VM_SYMBOLS
};

/* The error kinds of vm_throw_error, in the order of their intrinsic prototypes. */
enum vm_error_kind {
	VM_ERROR_PLAIN,
	VM_ERROR_TYPE,
	VM_ERROR_RANGE,
	VM_ERROR_REFERENCE,
	VM_ERROR_SYNTAX,
	VM_ERROR_EVAL,
	VM_ERROR_URI,
	/* The errors of WebAssembly, installed with its object (js/builtin_error.c). */
	VM_ERROR_WASM_COMPILE,
	VM_ERROR_WASM_LINK,
	VM_ERROR_WASM_RUNTIME
};

/*
 * The kinds of object the built-ins tell apart (Object.prototype.toString,
 * the methods that need a Boolean, a Number, a String or an Error).
 */
enum vm_object_kind {
	VM_KIND_OBJECT,
	VM_KIND_ARRAY,
	VM_KIND_FUNCTION,
	VM_KIND_ARGUMENTS,
	VM_KIND_ERROR,
	VM_KIND_BOOLEAN,
	VM_KIND_NUMBER,
	VM_KIND_STRING,
	VM_KIND_SYMBOL,
	VM_KIND_BIGINT,
	VM_KIND_ARRAY_BUFFER,
	VM_KIND_TYPED_ARRAY,
	VM_KIND_DATA_VIEW,
	VM_KIND_DATE,
	VM_KIND_REGEXP,
	VM_KIND_PLATFORM,
	VM_KIND_PROMISE,
	VM_KIND_GENERATOR,
	VM_KIND_ITERATOR,
	VM_KIND_MAP,
	VM_KIND_SET,
	VM_KIND_WEAK_MAP,
	VM_KIND_WEAK_SET,
	VM_KIND_PROXY,
	VM_KIND_ASYNC_GENERATOR,
	VM_KIND_RAW_JSON,
	VM_KIND_WEAK_REF,
	VM_KIND_FINALIZATION_REGISTRY
};

/*
 * The test in which the C stack keeps no cell that is to move (VM_GC_MOVE and
 * VM_GC_MOVE_STACK, vm/heap.c) is built in: only in test programs, and then in
 * every file of the engine.  Anywhere else what the test needs of the other
 * files (VM_HEAP_TRACE_FIELD and its like, VM_HEAP_GROW_POINT) is what the
 * program does without it.
 */
#ifndef VM_GC_TEST_STACK
#define VM_GC_TEST_STACK	0
#endif

/*
 * Which of the two heaps the engine is built with: 0 the one of vm/heap.c,
 * 1 the one of vm/cell.h.  Every file of a program is compiled with the same.
 */
#ifndef VM_HEAP_NEW
#define VM_HEAP_NEW	0
#endif

#if defined(__has_include)
#if __has_include("browser-heap-stamp.h")
#include "browser-heap-stamp.h"
#if VM_HEAP_NEW != VM_HEAP_BUILT_NEW
#error "VM_HEAP_NEW does not match this build's engine-heap"
#endif
#endif
#endif

/* The test of moving is that of the heap of vm/heap.c, which looks at the C stack; the other has its own (VM_GC_MOVE). */
#if VM_HEAP_NEW && VM_GC_TEST_STACK
#error "VM_GC_TEST_STACK is not for the heap of vm/cell.h"
#endif

/* Heap and cell identity precede the callbacks that refer to them. */
struct vm_heap;
struct vm_cell;
struct interpreter;

#if VM_HEAP_NEW
/* What a cell begins with, its types, and what C code calls. */
#include "vm/cell.h"

/*
 * The flags the types of the older heap have, as far as they still say
 * something: a cell of a type with VM_CELL_PRETENURE or VM_CELL_FIXED, or with a
 * finalize, is made fixed (vm_heap_alloc).
 */
#define VM_CELL_LAZY_SWEEP	0U
#define VM_CELL_SIZED		0U
#define VM_CELL_TEXT		0U
#define VM_CELL_PRETENURE	0x100U
#define VM_CELL_FIXED		0x200U

/* The types are written with the four members both heaps have; what the new ones of the others say is that there is none. */
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#else
/*
 * The behavior every cell of one kind shares.
 *
 * visit hands the collector every slot of a cell (vm_visit_value,
 * vm_visit_values), and by its address a cell that is never moved
 * (vm_visit_fixed); it neither allocates nor writes.  finalize frees what
 * a dead cell owns outside the heap and must not allocate in the heap.
 * Either may be NULL.  A type lives as long as the program: cells point
 * to it.
 *
 * flags is 0 for most types (written by leaving the member out).
 * VM_CELL_LAZY_SWEEP says a dead cell's finalize may run well after the
 * collection that found it dead, on whichever thread allocates: it only
 * frees what the cell itself owns with free, reads no other cell (not even
 * a dead one), touches nothing that belongs to a thread (a thread-local, a
 * table of the main thread, a lock), and neither allocates in the heap nor
 * collects.  A type without a finalize has nothing to run and is lazy
 * without the flag.
 */
#define VM_CELL_LAZY_SWEEP	0x1U

/*
 * VM_CELL_SIZED says a cell of the type may be larger than a block's
 * cells (its size varies, or is past VM_SMALL_MAX): the write barrier
 * looks for its card among the large cells, and a type with a visit but
 * without the flag never gets a large cell (the heap aborts; a type without
 * a visit has no references, so its cells are never a barrier's owner).
 */
#define VM_CELL_SIZED		0x2U

/*
 * VM_CELL_PRETENURE says the cells of the type are never young: they are
 * made among the old cells and are not moved.  A store of one is told to
 * the barrier like any other: the barrier passes over it while only the
 * young cells ask for it, but a marking that ran between the program's
 * stores would have to hear of it.  The check of the barrier for the young
 * cells takes such a cell for an old one; the check of every reference
 * gained (vm_heap_set_verify_edges) does not.
 */
#define VM_CELL_PRETENURE	0x4U

/*
 * VM_CELL_FIXED says that C code keeps the cells of the type by their address
 * without telling the collector (vm/gc.h): the state behind an object, a DOM
 * node.  Only the test of moving reads it (VM_GC_TEST_STACK): there such a
 * cell is made without a collection, is never moved, and is kept by the C
 * stack.  VM_CELL_PRETENURE says as much.  The cells of a type with neither
 * flag are the script's own, which C code holds in slots the collector knows.
 */
#define VM_CELL_FIXED		0x8U

/* VM_CELL_TEXT is of the two types a string that a script makes consists of: its own, and that of the buffer it may share. */
#define VM_CELL_TEXT		0x10U

/* A type without a visit says so for the other heap (vm/cell.h); this one looks at the visit. */
#define VM_CELL_LEAF		0U

/* A type whose cells begin with struct vm_object says so for the other heap (vm/cell.h). */
#define VM_CELL_OBJECT		0U

struct vm_visitor;

struct vm_cell_type {
	const char *name;
	void (*visit)(struct vm_visitor *visitor, struct vm_cell *cell);
	void (*finalize)(struct vm_heap *heap, struct vm_cell *cell);
	unsigned flags;
};

/*
 * The header at the start of every cell.
 *
 * A cell's own structure begins with this header, so a pointer to the
 * structure is a pointer to its cell.  The collector here writes size and
 * does not read it, and of gc it knows VM_GC_STALE alone: the rest is for the
 * collector that moves cells (vm/cell.h), whose cells begin with the same 16
 * bytes.
 */
struct vm_cell {
	const struct vm_cell_type *type;
	/* What the cell takes up, in units of 8 bytes, the header included. */
	uint32_t size;
	uint32_t gc;
};
#endif

/* The header is as long as the one of vm/cell.h. */
_Static_assert(sizeof(void *) != 8U || sizeof(struct vm_cell) == 16U, "the header of a cell is 16 bytes");

/* In gc: the cell is an object that another one replaced (struct vm_object).  vm/cell.h says the same. */
#define VM_GC_STALE		0x80U

/*
 * A string in the heap: Latin-1 (one byte per unit) or UTF-16.
 *
 * Usually the characters follow the header in the same cell; vm_string_latin1
 * and vm_string_units find them wherever they are.  Strings never change after
 * they are made.  An atom is a string interned in its heap's atom table: two
 * atoms with the same characters are the same cell, so atoms compare by
 * pointer.
 *
 * A string with VM_STRING_BUFFERED is a struct vm_string_buffered instead:
 * its characters are the first length units of a buffer cell that other
 * strings share.  Only the strings made by concatenation are like this, so
 * that appending to a string again and again copies the characters once
 * rather than every time (see vm_string_new_concat).
 */
struct vm_string {
	struct vm_cell cell;
	uint32_t length;
	uint32_t hash;
	uint32_t flags;
	uint32_t reserved;
};

/*
 * The characters a growing string shares: capacity units of room, the
 * first used of them written.  The units follow the structure, in the
 * form (narrow or wide) of every string that points here.
 *
 * Units below used never change, so a string that points here keeps its
 * characters whatever is appended later; only the string whose length is
 * used (the last one made from this buffer) may add to it.  generation is
 * how many buffers were made before this one by growing, fixed when this
 * one is made; grown is set once a larger buffer has been made from this
 * one's used units.  A buffer refers to no other cell.
 */
struct vm_string_buffer {
	struct vm_cell cell;
	uint32_t capacity;
	uint32_t used;
	uint16_t generation;
	uint16_t grown;
};

/*
 * The header of a string with VM_STRING_BUFFERED: the string, and the
 * buffer that holds its first length units.  The string is wide exactly
 * when the buffer is, and its length is at most the buffer's used.
 */
struct vm_string_buffered {
	struct vm_string string;
	struct vm_string_buffer *buffer;
};

/*
 * A function that marks cells a subsystem holds outside the heap.
 */
typedef void (*vm_tracer)(struct vm_heap *heap, void *context);

/*
 * A function that lets go of cells an embedder keeps alive of its own, run
 * when the heap's limit is reached (vm_heap_set_pressure).
 */
typedef void (*vm_pressure)(void *context);

/*
 * The work a native call left for its end: it runs when the call returns.  deferred is set when the call failed;
 * the work then does not run a script.
 */
struct vm_realm;
typedef int (*vm_reactions)(struct vm_realm *realm, void *context, int deferred);

/*
 * The part a cell with weak references (a table of ephemerons) takes in a
 * collection.
 *
 * The cell's visit hands the cell to the heap (vm_heap_add_weak) instead of
 * marking what it holds weakly.  Once nothing more is reached strongly, the
 * heap calls visit, which marks what the cell holds for its marked keys
 * (vm_heap_mark_ephemeron), and goes on until a round marks nothing new.
 * Then it calls clear, which drops what the cell holds for its unmarked
 * keys, before the sweep frees them.  A collection that moved cells then
 * calls update, which visits every key and value the cell still holds
 * (vm_heap_visit_value), so that a moved one is found at its new address.
 * None of them may allocate in the heap.  Without memory for a list of the
 * cells handed over, the heap has the traces and the tracers hand them over
 * again and again, and calls visit or clear within vm_heap_add_weak.
 */
struct vm_weak_type {
	void (*visit)(struct vm_heap *heap, struct vm_cell *cell);
	void (*clear)(struct vm_heap *heap, struct vm_cell *cell);
	void (*update)(struct vm_heap *heap, struct vm_cell *cell);
};

/* An incumbent realm set aside while a callback runs. */
struct vm_incumbent_saved;

/* The word of C code on the cells it holds (vm/gc.h). */
struct vm_cover;

#if !VM_HEAP_NEW
/* One pin of a running C function (vm/gc.h). */
struct vm_pin_entry;

/*
 * The ranges the write barrier compares with, at the start of every heap
 * (struct vm_heap begins with it): a value whose bits fall in the target
 * range may be a cell some collection moves or frees on its own, and an
 * owner in the owner range is traced whole by that collection.  Both
 * ranges are empty while the heap has no young cells, so the barrier
 * returns at its first compare.  slow_flags is 0, or VM_CELL_SIZED while
 * the barrier is checked (vm_heap_set_verify): then every owner takes the
 * slow path, which makes sure it is a cell of the heap.  gc_phase tells the
 * inline visits what the running collection does (VM_GC_PHASE_*), and the
 * reach range which cells it looks at: the young ones in a minor collection
 * (the marks and visits of any other return at one compare), else every
 * address but NULL.
 *
 * pins is the stack of the slots the running C functions told the collector
 * of (vm/gc.h): pin_count entries, with room for pin_committed.
 *
 * incumbent_saved is what vm_incumbent_enter set aside last, the head of a
 * chain of all that is set aside now.
 */
struct vm_heap_head {
	uintptr_t target_base;
	uintptr_t target_size;
	uintptr_t owner_base;
	uintptr_t owner_size;
	unsigned slow_flags;
	unsigned gc_phase;
	uintptr_t reach_base;
	uintptr_t reach_size;
	struct vm_pin_entry *pins;
	size_t pin_count;
	size_t pin_committed;
	struct vm_incumbent_saved *incumbent_saved;
};

/*
 * The phases of a collection, for the visits: NONE while no cell moves (no
 * collection runs, or one that only marks and sweeps), MARK while a
 * collection that may move cells finds what is reached (a visit marks, a
 * mark by value pins), and FIX while it writes the new addresses of the
 * cells it moved into the slots that refer to them.  CHECK is no part of a
 * collection: the check of the write barrier only reads the slots, and
 * leaves each as the program wrote it.
 */
#define VM_GC_PHASE_NONE	0U
#define VM_GC_PHASE_MARK	1U
#define VM_GC_PHASE_FIX		2U
#define VM_GC_PHASE_CHECK	3U

/*
 * The cards of the write barrier: a block (64 KiB, aligned) begins with one
 * byte for each 512 bytes of it, 0 when a cell that starts in that part was
 * written since the cards were last cleaned and 0xFF when not, and then a
 * byte that is 0 when any card is dirty.
 */
#define VM_HEAP_BLOCK_MASK	0xFFFFU
#define VM_HEAP_CARD_SHIFT	9U
#define VM_HEAP_CARDS		128U
#define VM_HEAP_CARDS_CLEAN	128U
#define VM_HEAP_CARD_DIRTY	0x00U
#define VM_HEAP_CARD_CLEAN	0xFFU
#endif

/* The modes of the check of the write barrier (vm_heap_set_verify, the environment's VM_GC_VERIFY). */
#define VM_GC_VERIFY_OFF	0
#define VM_GC_VERIFY_ABORT	1
#define VM_GC_VERIFY_REPORT	2

/*
 * What the heap has done, for tests and diagnostics.
 */
struct vm_heap_stats {
	size_t live_bytes;
	size_t live_cells;
	size_t heap_bytes;
	size_t collections;
	size_t old_collections;
	size_t freed_cells;
	size_t large_cells;
};

/* Shapes, execution owners and lexical environments have private definitions. */
struct vm_shape;
struct vm_realm;
struct vm_code;
struct vm_env;

/*
 * A symbol: a unique property key with a description (a string or
 * undefined).  A private name (a class's #x) is a symbol too,
 * marked private_name: it is never listed among an object's keys, and
 * only the class's code can read it.  registered marks a symbol of the
 * global registry (Symbol.for), whose key is its description.
 */
struct vm_symbol {
	struct vm_cell cell;
	vm_value description;
	int private_name;
	int registered;
};

/*
 * A BigInt: a sign and a magnitude of 32-bit limbs (least
 * significant first, no leading zero limb) that follow the structure.
 */
struct vm_bigint {
	struct vm_cell cell;
	uint32_t length;
	uint32_t negative;
};

/*
 * An object: its shape (which names its properties and where each one's
 * value is), its prototype, the values of its named properties (slots), and
 * its elements (the values of its index properties with the default
 * attributes, densely, VM_VALUE_EMPTY for a hole).
 *
 * All of it is one cell: this structure, the fields of the object's own type,
 * if any, the slots, and the elements, which begin elements_at bytes from the
 * cell's start and go on to its end.  The slots begin where the shape says
 * and end where the elements begin.  So an object that needs more room is
 * replaced by a larger one (vm_object_replace, vm/object.c), and the old cell
 * is stale from then on: its shape is no object's, it has room for no
 * element, and link.newer is the object that took its place.  So the address
 * of a slot or of the elements is good only until the next call that may
 * collect or that may give the object an element or a property, and is taken
 * again after it, however the object is kept.  A value that refers to a stale
 * object stands for the object in use, and vm_object_of and vm_object_now
 * report that one; the collector puts it into the slots it visits.  Of a
 * stale object only the type, kind and a function's code, realm, native,
 * construct and env may be read.  Its type and kind are those of the object
 * in use, except where a window was handed on to another (a Proxy handed on
 * to a plain global, or a stale global whose successor became a Proxy,
 * vm_object_stand_for and vm_realm_give_over): a reader that tells a plain
 * object from a Proxy takes the object in use first.
 *
 * link.prototype is an object's value, or VM_VALUE_NULL for none
 * (vm_object_prototype and vm_object_put_prototype read and write it).  For
 * an array, length is the array's length; for other objects it is one past
 * the highest element in use.  kind is an enum vm_object_kind, and
 * internal the value a wrapper holds (a Boolean's, Number's or String's
 * primitive, or a platform object's cell: the DOM node or the event it
 * stands for).  identity is a number given the first time something needs
 * one that stays when the object moves (0 until then): a Map or a Set hashes
 * an object key by it, not by its address.  reserved means what the kind
 * makes it mean, and is zero for a kind that gives it no meaning: a
 * function's flags (VM_FUNCTION_*), or what a platform object of a list
 * keeps (its kind of list, its count).  Every kind of object (functions, the
 * DOM's wrappers, and later Wasm instances) begins with this structure.
 */
struct vm_object {
	struct vm_cell cell;
	struct vm_shape *shape;
	union {
		vm_value prototype;
		vm_value newer;
	} link;
	vm_value internal;
	uint32_t elements_at;
	uint32_t element_capacity;
	uint32_t length;
	uint16_t flags;
	uint16_t kind;
	uint32_t identity;
	uint32_t reserved;
	/* Optional C property operations expose native live views without stored fake slots. */
	const struct vm_native_operations *native_operations;
};

#if VM_HEAP_NEW
/* The collector reads the start of an object through struct vm_object_head (vm/cell.h). */
_Static_assert(offsetof(struct vm_object, cell) == offsetof(struct vm_object_head, cell), "an object begins with its cell");
_Static_assert(offsetof(struct vm_object, shape) == offsetof(struct vm_object_head, shape), "the shape follows the cell");
_Static_assert(offsetof(struct vm_object, link.prototype) == offsetof(struct vm_object_head, link.prototype), "the prototype matches the head");
_Static_assert(offsetof(struct vm_object, link.newer) == offsetof(struct vm_object_head, link.newer), "the newer link matches the head");
_Static_assert(offsetof(struct vm_object, internal) == offsetof(struct vm_object_head, body.internal), "the internal slot matches the head");
#endif

/* Reports the value of the object in use for a cell's value that may be a stale object's; that of any other cell is reported as it is. */
static __inline vm_value
vm_value_newest(
	vm_value value)
{
	const struct vm_object *object;

	/* Follows the objects that were replaced to the one that was not. */
	object = (const struct vm_object *)(const void *)vm_value_as_cell(value);
	while ((object->cell.gc & VM_GC_STALE) != 0U) {
		value = object->link.newer;
		object = (const struct vm_object *)(const void *)vm_value_as_cell(value);
	}

	/* The cell of value has not been replaced. */
	return value;
}

/*
 * Where in an object's memory a slot's value is: bytes from the start of its
 * cell.  It is a type of its own, so that it is not taken for a
 * slot's number, which counts values: only the functions below go from one to
 * the other.  Two objects of one shape have a slot at the same place.
 */
struct vm_slot_at {
	uint32_t bytes;
};

/*
 * Where the slots of an object begin that starts with a type's structure: the
 * structure's size, in whole values.  Each has a root shape of its own
 * (vm_shape_root), so that the objects of one shape have the same.
 */
#define VM_SLOT_BASE(type)	((uint32_t)((sizeof(type) + sizeof(vm_value) - 1U) / sizeof(vm_value) * sizeof(vm_value)))

/*
 * An accessor property's getter and setter (each a function, or
 * undefined), kept in the property's slot.
 */
struct vm_accessor {
	struct vm_cell cell;
	vm_value getter;
	vm_value setter;
};

/*
 * A property found on an object: the object that has it, its attributes
 * and where its value is (a slot or an element, in the object's cell, so the
 * address is good only until the next call that may collect or that may give
 * the object an element or a property).
 */
struct vm_property {
	struct vm_object *holder;
	vm_value *value;
	uint32_t attributes;
	/* Virtual properties publish their data in the caller's property record. */
	vm_value temporary;
};

/*
 * A property descriptor (Object.defineProperty's argument, or what
 * getOwnPropertyDescriptor reports): the fields present (VM_HAS_*), the
 * value or the getter and setter, and the attributes among
 * VM_PROPERTY_WRITABLE, VM_PROPERTY_ENUMERABLE and VM_PROPERTY_CONFIGURABLE
 * (meaningful where present).
 */
struct vm_descriptor {
	uint32_t has;
	uint32_t attributes;
	vm_value value;
	vm_value getter;
	vm_value setter;
};

/*
 * Optional native property policy is shared immutable C code, not a GC owner.
 * Get-own reports missing 0, found 1 or negative errno; other hooks return errno.
 * Virtual data belongs in property.temporary with value pointing to that member.
 * Define receives NULL realm for the heap-level assignment API; it cannot run JS.
 * Get-own may mark a named property VM_PROPERTY_NAMED, which assignment skips.
 * Define/delete may leave handled false for ordinary fallback; own keys append
 * a prefix whose ordering is native policy. Callbacks run no user script, except a define given a realm, whose conversion of the value may.
 * The key never moves (an atom, a symbol or a number).
 *
 * What each may do to the values its caller holds:
 * - get_own may make objects and strings, and values made later, and so
 *   collect: its caller takes the object out of its slot again, whether the
 *   property was found or not.  It changes no object's prototype, so that a
 *   lookup finds its place on the prototype chain again after it.  It writes
 *   temporary last: nothing it calls after that may collect.
 * - own_keys may make strings and objects (the names it lists, the collection
 *   it lists them from), and so collect.
 * - define may make strings and objects, with a realm or without, and so
 *   collect.
 * - delete may make strings and objects as it looks whether there is such a
 *   property, and may tell the window that owns a storage area of the change,
 *   and so collect.
 * - prevent_extensions says whether it is allowed, and nothing else: it makes
 *   nothing and never collects, so its caller goes on with the pointer it has.
 * - get_index and put_index (each may be NULL) are the interpreter's short way
 *   to an element at a non-negative int32 index: they run no script, make
 *   nothing and never collect.
 */
struct vm_native_operations {
	int (*get_own)(struct vm_object *object, vm_value key, struct vm_property *property);
	int (*own_keys)(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
	int (*define)(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
	int (*delete)(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
	int (*prevent_extensions)(struct vm_object *object, int *allowed);
	/* The element at an index, for a[i] without a key, script or an allocation: 1 with the answer (undefined past the elements), 0 for the ordinary way. */
	int (*get_index)(struct vm_object *object, uint32_t index, vm_value *value);
	/* A value written to the element at an index the same way: 1 when done (nothing is written past the elements), 0 for the ordinary way with nothing written. */
	int (*put_index)(struct vm_object *object, uint32_t index, vm_value value);
};

/*
 * A function: an object that can be called, with its realm and what runs
 * when it is called: a code unit of bytecode (with the environment of the
 * code it was made in, NULL for none), or a native function.  A native
 * constructor also has what runs for new (it makes its own object from
 * the realm's new_target); data is what a native function keeps for
 * itself (a bound function's target, this and arguments).  The object's
 * reserved field holds the function's flags (VM_FUNCTION_*).
 */
struct vm_function {
	struct vm_object object;
	struct vm_realm *realm;
	vm_native native;
	vm_native construct;
	struct vm_code *code;
	struct vm_env *env;
	vm_value data;
	/* Embedding-owned immutable source metadata is inherited by nested closures. */
	vm_value source;
	/* VM-owned BoundTargetFunction is undefined for ordinary functions and traced for bound functions. */
	vm_value bound_target;
	/* The objects (an array, innermost first) a name the code does not bind is looked for in before the global ones, or undefined; inherited by nested closures. */
	vm_value scope;
};

/*
 * A native getter that gives its data, with no other effect, when this is
 * its realm's global object: a read with that receiver takes the data
 * without calling it.
 */
#define VM_FUNCTION_FIXED_VALUE	0x1U

/* A function of the browser's own code made a method (vm_function_make_method): it cannot be used with new. */
#define VM_FUNCTION_METHOD	0x2U

/* The function's realm is a cell of the heap, which the function keeps. */
#define VM_FUNCTION_REALM_CELL	0x4U

/* The errors of the script or module are muted: the page is told only "Script error." about them. */
#define VM_SOURCE_MUTED		0x1U

/* The code was made at run time (eval, the Function constructor): positions in it are inside that code's own text. */
#define VM_SOURCE_DYNAMIC	0x2U

/* The script was let in by a policy's nonce or 'strict-dynamic': what it imports is let in too. */
#define VM_SOURCE_CSP_TRUSTED	0x4U

/*
 * The code is no script's (eval's code when no script is known to have made it): it does not stand for its realm as the
 * incumbent, so the one that is looked for goes on past it, out to the frame that called it.
 */
#define VM_SOURCE_NO_SCRIPT	0x8U

/*
 * The metadata of the script a function was made in (a classic script, an
 * event handler, code made at run time).
 *
 * The embedder attaches it to the function it compiled (function->source),
 * and every closure made in that function inherits it, so a function called
 * long after its script ran still says where it came from.  url is the URL
 * of the script (the one of the script that made the code, for code made at
 * run time), NULL when none is known.  base is the URL import() resolves a
 * specifier against in code of this script, NULL when the document's base
 * URL at the time of the call is to be used.  Only native code makes one,
 * and a script never sees the cell.
 */
struct vm_script_source {
	struct vm_cell cell;
	struct vm_string *url;
	struct vm_string *base;
	uint32_t flags;
	/*
	 * Where code made at run time was made (vm_script_source_set_origin):
	 * the name of the function that made it (NULL for none), the source
	 * metadata of that function (undefined when no script made it) and the
	 * position of the call there (line 0 when not known).
	 */
	struct vm_string *origin_name;
	vm_value origin_source;
	uint32_t origin_line;
	uint32_t origin_column;
};

/* The code was made by the Function constructor (its function, named anonymous, stands for the code in a call stack). */
#define VM_SOURCE_FUNCTION	0x10U

/*
 * One frame of a captured call stack: the function's name (the empty value
 * for an anonymous one), the source metadata of the script it is in
 * (undefined when it has none), the function and the this value it was called with
 * (what the text of the frame names the receiver's type and the property
 * after), the position of the call or construction that is running in it
 * (line 0 when not known), and VM_FRAME_* flags.
 */
struct vm_stack_frame {
	vm_value name;
	vm_value source;
	vm_value function;
	vm_value receiver;
	uint32_t line;
	uint32_t column;
	uint32_t flags;
};

/* The frame's function is being run by new. */
#define VM_FRAME_CONSTRUCT	0x1U

/* The frame is a built-in native function's: it has no script and no position. */
#define VM_FRAME_NATIVE		0x2U

/*
 * A native function that runs (vm_call and vm_construct push one on the
 * realm it runs in, innermost first): the function, its this value, and the
 * run of the interpreter and the frame in it that were running when it was
 * called, so a captured call stack puts the native frame above that frame.
 * The realm's visit keeps what a frame holds (vm_natives_trace).
 */
struct vm_native_frame {
	struct vm_native_frame *outer;
	struct vm_function *function;
	vm_value this_value;
	const struct interpreter *run;
	uint32_t base;
	uint32_t flags;
	/* The arguments and the result, slots of the caller's. */
	const vm_value *args;
	unsigned count;
	vm_value *result;
	/* The stretch of C code the native begins. */
	struct vm_segment segment;
};

/* vm_stack_capture: a skip function that is not on the stack keeps every frame (Error.captureStackTrace's own frame, when it was called from C). */
#define VM_STACK_SKIP_SOFT	0x1U

/*
 * The call stack as it was when an error was made, innermost frame first.
 *
 * An error object keeps it until the error's stack text is first read;
 * then text holds that text and the frames are dropped (count 0); before, it
 * is the empty value.  message is the message the error was made with (an
 * empty string without one), which heads the text whatever the message is
 * when it is read; it is the empty value only in a stack
 * Error.captureStackTrace took of an object that is no error, whose text is
 * written at once with the message the object has then.  The frames' names
 * and source metadata are the cells it keeps alive.
 */
struct vm_stack_trace {
	struct vm_cell cell;
	vm_value text;
	vm_value message;
	uint32_t count;
	struct vm_stack_frame frames[];
};

/*
 * The flags in the first unit of a direct eval's record (the rest is the
 * compiler's): the calling code is strict, it is scoped (its names may
 * be its function's scope objects'), it is an arrow function (its this
 * is passed in a register), a function that is not an arrow function is
 * around the call (the code may write new.target), the call is in a
 * class's field initializer or static block (its new.target is undefined
 * and it cannot use arguments; set along with the one before), the call
 * is where super's properties are allowed (so is the code), and the call
 * is where super() is allowed (in a derived class's constructor or an arrow
 * function inside it: so is the code, whose this super() binds).
 */
#define VM_EVAL_RECORD_STRICT	0x1U
#define VM_EVAL_RECORD_SCOPED	0x2U
#define VM_EVAL_RECORD_ARROW	0x4U
#define VM_EVAL_RECORD_NEW_TARGET	0x8U
#define VM_EVAL_RECORD_FIELD	0x10U
#define VM_EVAL_RECORD_SUPER	0x20U
#define VM_EVAL_RECORD_SUPER_CALL	0x40U

/*
 * Runs the source of a direct eval (the compiler's, which the realm's eval
 * installs): the record of the call's scopes (a string constant of the
 * calling code), the environment the call runs in, the this the code
 * sees, and the calling function (for its scope objects and its source);
 * trusted says that the source stood for code by itself.  Stores the
 * completion value.
 */
typedef int (*vm_direct_eval)(struct vm_realm *realm, vm_value source, vm_value record, vm_value env, vm_value this_value, int trusted, struct vm_function *caller, vm_value *result);

/*
 * Compiles a stub (a function parsed but not compiled, VM_CODE_LAZY) at its
 * first call: fills it with its code (vm_code_fill).  Returns 0, VM_THROWN
 * with the exception the compile raised, or an error number.  On a failure
 * the stub is as it was.
 */
struct vm_code;
typedef int (*vm_lazy_compile)(struct vm_realm *realm, struct vm_code *stub);

/*
 * Makes the value a property holds until it is first read (the number its
 * lazy value carries, VM_VALUE_LAZY_TAG): a data property of the realm's
 * global object, or an accessor of an object the realm added lazy accessors
 * to, for which it gives an accessor cell (anything else, as the undefined
 * of a maker that has nothing for the number, is read as an accessor with no
 * getter and no setter).  Stores it and returns 0, or returns an error number, VM_THROWN
 * (with the realm's exception, which the read then throws) or VM_TERMINATED.
 * It runs no script of a page (the engine's own built-ins written in the
 * language may run, which call no function of a page) and adds no property
 * to the object read and removes none; it may allocate, so a read of such a
 * property may collect and enter the interpreter.  It may read the global
 * object's other names made later, which are made first; a read of the name
 * it is making fails with ELOOP (it never reads the global object for what
 * it needs, which a script may have replaced, so it never needs that).
 */
typedef int (*vm_lazy_make)(struct vm_realm *realm, uint32_t number, vm_value *value);

/*
 * Makes the prototype an intrinsic of a realm names, when it belongs to a
 * part the realm makes at its first read: 0, also when it makes none, or an
 * errno value, VM_THROWN or VM_TERMINATED.  It runs no script of a page; it
 * may allocate, so it may collect.
 */
typedef int (*vm_intrinsic_make)(struct vm_realm *realm, unsigned which);

/* A value made later being made now (its lazy value's number), on the C stack of the read, with the one it is nested in. */
struct vm_lazy_frame {
	const struct vm_lazy_frame *outer;
	uint32_t number;
};

/* What the host is told of a string it is asked about: every part of it stands for code by itself (vm_code_like), and it is the text of a function a constructor makes. */
#define VM_COMPILE_TRUSTED	0x1U
#define VM_COMPILE_FUNCTION	0x2U

/*
 * Asks the host whether a string may be compiled as code (eval and the Function constructor), with how saying what is
 * known of it (VM_COMPILE_*): 0 allows it, VM_THROWN means the host threw the error that refuses it, and ENOMEM is a
 * failure to ask.  It may run script.
 */
typedef int (*vm_compile_strings)(struct vm_realm *realm, const struct vm_string *source, unsigned how);

/*
 * Asks the host whether bytes may be compiled as a WebAssembly module: 0 allows it, VM_THROWN means the host threw the
 * CompileError that refuses it, and any other value is a failure to ask.  who heads the message ("WebAssembly.compile()").
 * It runs no script, but it may collect.
 */
typedef int (*vm_compile_wasm)(struct vm_realm *realm, const char *who);

struct wasm_compiling;

/*
 * Gives the host a module's bytes to compile away from the realm's thread
 * (wasm/compile-job.h), and the body that waits for it (a slot): the host
 * calls wasm_api_compiled with both when it is done.  0 when the host took
 * compiling, else an errno value and compiling stays the caller's.  It runs no
 * script and allocates nothing in the heap.
 */
typedef int (*vm_compile_wasm_later)(struct vm_realm *realm, struct wasm_compiling *compiling, const vm_value *request);

/*
 * Asks the host whether a value that is not a string stands for code (eval, the Function constructor and a timer's
 * string): 1 with *string the code, else 0.  It runs nothing and allocates nothing; the string lives as long as the value.
 */
typedef int (*vm_code_like)(struct vm_realm *realm, vm_value value, vm_value *string);

/* Reads the host's current time for Date, in milliseconds since 1970. */
typedef double (*vm_host_clock)(struct vm_realm *realm);

/*
 * Makes the new object of a regular expression literal from its pattern and flags (the RegExp built-ins install it).
 * *compiled is what the literal's last evaluation left there (VM_VALUE_EMPTY the first time): a compiled pattern the
 * hook may use again, which it replaces by the one it used.  The object itself is new at each evaluation.
 */
typedef int (*vm_regexp_literal)(struct vm_realm *realm, vm_value pattern, vm_value flags, vm_value *compiled, vm_value *result);

/*
 * Reads a typed array's length for the engine's own iteration of it (the typed array built-ins install it): 1 with
 * *length set, or 0 when the array is out of bounds or its buffer was detached.
 */
typedef int (*vm_typed_length)(vm_value value, uint32_t *length);

/* How many compiled regular expressions a realm keeps for patterns and flags made again (RegExp, match, split). */
#define VM_REGEXP_CACHE 128U

/* An array Array.prototype.join or toLocaleString is joining, on the C stack of the call, with the one it is nested in. */
struct vm_join_frame {
	const struct vm_join_frame *outer;
	vm_value object;
};

/* The kinds of a record of a rejection. */
#define VM_REJECTION_UNHANDLED	0U
#define VM_REJECTION_HANDLED	1U

/*
 * A promise rejected while nothing handled it (VM_REJECTION_UNHANDLED), or
 * one told of as unhandled that got a handler since (VM_REJECTION_HANDLED),
 * waiting in a realm's list.  source, line and column are where the reason
 * was thrown (undefined and 0 when it was not), muted says that the script
 * the rejection comes from has its errors muted, and window is, for a
 * handled one, the number of the window that told of it
 * (vm_heap_rejection_number).  The realm's lists trace promise and source.
 */
struct vm_rejection {
	vm_value promise;
	vm_value source;
	uint32_t line;
	uint32_t column;
	uint32_t kind;
	uint32_t muted;
	uint32_t window;
};

/*
 * A realm: the global object and the intrinsic objects a script's objects
 * are made from, the exception being thrown, and the VM stack its code
 * runs on.
 *
 * A primary realm registers a tracer that keeps its objects and
 * marks every word of the used stack conservatively (Wasm's raw values sit
 * beside JavaScript's boxed ones there), and lives until vm_realm_destroy.
 * A managed child is itself a cell: functions, global/prototype internal values
 * and embedding Documents retain it. Only GC releases its stack and host hooks.
 * host is what the
 * embedder keeps with the realm (the DOM binding's window).  The
 * microtasks the next checkpoint runs wait in the heap's one queue (the
 * agent's), each with the realm it runs in.
 * lexicals holds the top-level let and const of every script run in the
 * realm (the global declarative record, which the scripts share and which
 * is not the global object): a const is a property that is not writable,
 * and a declaration that has not run yet holds the empty value.
 * throw_value, throw_line and throw_column are where the exception
 * throw_value was last seen leaving a bytecode frame without a handler
 * (throw_line 0 when that place is not known); the embedder reads them
 * with vm_throw_site to report an uncaught exception's place.  A handler
 * of the browser's own code that catches a page's exception keeps them,
 * so that what it reports is reported from the page's place, and so does
 * one of WebAssembly's, for what it throws again.
 * symbols are the well-known symbols (enum vm_well_known).
 * rejections lists (struct vm_rejection) the promises rejected while nothing
 * handled them, and the handlers that came to one already told of.  At the
 * end of a checkpoint they are reported, unless a handler came meanwhile,
 * or, with a host that sets rejections_ready, moved to notices, which the
 * host takes in a task of its own.  reporting_rejection is set while the
 * report of one runs, so the embedder writes it as a promise's ("Uncaught
 * (in promise)").
 */
struct vm_realm {
	struct vm_cell cell;
	struct vm_heap *heap;
	/* Managed child realms and their host are retained by traced references. */
	int managed;
	vm_tracer host_trace;
	void (*host_release)(void *context);
	struct vm_object *global;
	/* The cell scripts are given as this realm's global: the global itself until vm_realm_give_over. */
	struct vm_object *shown;
	/* An object no script sees that names the realm, by which records kept for this window find it. */
	struct vm_object *anchor;
	struct vm_object *object_prototype;
	struct vm_object *function_prototype;
	struct vm_object *array_prototype;
	struct vm_object *intrinsics[VM_INTRINSICS];
	/* What runs a direct eval of the intrinsic eval (NULL until the global functions are installed). */
	vm_direct_eval direct_eval;
	/* What compiles a stub at its first call (NULL: the realm has no stubs). */
	vm_lazy_compile lazy_compile;
	/* What makes the values properties hold until they are read (NULL: none, or no more: such a data property reads as undefined, such an accessor has no getter and no setter). */
	vm_lazy_make lazy_make;
	/* What makes an intrinsic of such a part, for an object another realm's constructor gives its prototype (NULL: none). */
	vm_intrinsic_make intrinsic_make;
	/* The host's check of a string made into code (NULL: any string may be). */
	vm_compile_strings compile_strings;
	/* The host's check of a WebAssembly module made from bytes (NULL: any may be made). */
	vm_compile_wasm compile_wasm;
	/* The host's compiling of a module away from the realm's thread (NULL: bytes are compiled at once). */
	vm_compile_wasm_later compile_wasm_later;
	/* The host's reading of a value that is not a string but stands for code (NULL: none does). */
	vm_code_like code_like;
	/* The host's clock that Date reads (NULL: the system's clock). */
	vm_host_clock host_clock;
	/* What makes a regular expression literal's object (NULL until RegExp is installed). */
	vm_regexp_literal regexp_literal;
	/* What reads a typed array's length for the engine's own iteration (NULL until the typed arrays are installed). */
	vm_typed_length typed_length;
	/*
	 * The regular expressions compiled lately, which only the RegExp built-ins use: their compiled states (VM_VALUE_EMPTY
	 * for none), the hash of each one's pattern, and how many were kept (which slot of a set the next one takes).
	 */
	vm_value regexp_cache[VM_REGEXP_CACHE];
	uint32_t regexp_cache_hash[VM_REGEXP_CACHE];
	uint32_t regexp_cache_next;
	/*
	 * The last match, which RegExp's legacy static properties read (RegExp.$1, leftContext and the others): the string
	 * matched in and RegExp.input's value (both undefined before the first match), and the offsets of the whole match
	 * and of the first nine captures and of the last capture, each a start and an end (both 0 when there is none).
	 */
	vm_value regexp_last_string;
	vm_value regexp_last_input;
	uint32_t regexp_last_pairs[10][2];
	uint32_t regexp_last_paren[2];
	/* The function an import() call calls (undefined until the host sets it), which only the host's code can reach. */
	vm_value import_loader;
	struct vm_symbol *symbols[VM_SYMBOLS];
	struct vm_object *lexicals;
	vm_value exception;
	vm_value throw_value;
	/* The first throwing frame contributes its opaque defining-source metadata. */
	vm_value throw_source;
	uint32_t throw_line;
	char throw_stack[200];
	uint32_t throw_column;
	vm_value callee;
	vm_value new_target;
	/* The innermost run of the interpreter in this realm (NULL when none), which links to the run that entered it. */
	struct interpreter *running;
	/* While a native of this realm runs: the realm that called it (NULL when none did), for the natives that act for their caller. */
	struct vm_realm *caller;
	/* The native functions that run in this realm, innermost first (NULL when none does). */
	struct vm_native_frame *natives;
	/* Set while the language's built-ins are made: their native functions show a frame in a call stack. */
	int builtin_frames;
	vm_value *stack;
	uint32_t stack_capacity;
	uint32_t stack_top;
	/* The stack's first slots that are committed (the rest is only reserved); never below stack_top. */
	uint32_t stack_committed;
	/* The arrays being joined now, innermost first: one met again joins as empty (a cycle). */
	const struct vm_join_frame *joining;
	/* The global object's values being made now, innermost first: one read again while it is made fails (ELOOP). */
	const struct vm_lazy_frame *lazy_making;
	/* Set while the stack room kept back from scripts is lent, a value made later being made (vm_realm_headroom). */
	int headroom;
	void *host;
	/* Where the microtasks of a retired realm are queued instead (a live realm that drains them), or NULL. */
	struct vm_realm *job_target;
	/* Set once the realm is retired: its own microtasks and rejections are dropped. */
	int jobs_retired;
	/* Set while the realm is on the heap's list of realms with rejections to report. */
	int rejection_listed;
	struct wb_vector rejections;
	int reporting_rejection;
	/* The records (struct vm_rejection) a checkpoint left, which the host takes (NULL rejections_ready: none are left). */
	struct wb_vector notices;
	/* The host's note that notices are there; it runs no script (it is called in the checkpoint). */
	void (*rejections_ready)(struct vm_realm *realm);
};

/*
 * One microtask: a function to call with one argument (queueMicrotask's
 * callback), or a promise's job (a cell of vm_promise_job_type: a
 * reaction, or the resolution of a promise with a thenable) with its
 * argument.  realm is the realm the job runs in (the one of the handler
 * it calls), and VM_VALUE_EMPTY as callback marks a job that was dropped.
 * incumbent is the realm of the script that queued it (NULL for none), the
 * incumbent while it runs unless a script runs in it.  task_state is the
 * state of the task it was asked for in, the heap's while it runs.
 */
struct vm_job {
	vm_value callback;
	vm_value argument;
	struct vm_realm *realm;
	struct vm_realm *incumbent;
	vm_value task_state;
};

/*
 * What the heap knows of a FinalizationRegistry's state, a cell that is never
 * moved and begins with this (js/builtin_weakref.c has the rest).  It is in
 * one of the heap's two lists from when it is made until its finalize: among
 * those that wait for their calls, which are roots, or among the others.
 */
struct vm_finalization {
#if VM_HEAP_NEW
	struct vm_weak_table table;
#else
	struct vm_cell cell;
#endif
	/* Its neighbours in the list it is in. */
	struct vm_finalization *next;
	struct vm_finalization *previous;
	/* The realm its calls run in, the one of its cleanup function; NULL once that was retired, when no call is made any more. */
	struct vm_realm *realm;
	/* The incumbent when it was made, which is its calls' too; NULL for none. */
	struct vm_realm *incumbent;
	/* It is among those that wait. */
	int waits;
};

/*
 * What a microtask checkpoint does with an exception a job threw: the
 * embedder reports it (the console's "Uncaught ...") and the checkpoint
 * goes on with the next job.
 */
typedef void (*vm_job_report)(struct vm_realm *realm, vm_value exception, void *context);

/*
 * What a microtask checkpoint does with a job that ended with an error other
 * than an exception, running out of memory or a request to end: the embedder
 * says so and the checkpoint goes on with the next job.
 */
typedef void (*vm_job_failure)(struct vm_realm *realm, int status, void *context);

/* Strings (string.c). */
extern const struct vm_cell_type vm_string_type;

/* Objects (object.c). */
extern const struct vm_cell_type vm_object_type;
extern const struct vm_cell_type vm_array_type;
extern const struct vm_cell_type vm_symbol_type;
extern const struct vm_cell_type vm_bigint_type;
extern const struct vm_cell_type vm_accessor_type;

/* Functions (function.c). */
extern const struct vm_cell_type vm_function_type;

/* Promises (promise.c). */
extern const struct vm_cell_type vm_promise_type;
extern const struct vm_cell_type vm_promise_job_type;

/* The heap (heap.c). */
int vm_heap_create(struct vm_heap **heap, size_t limit);
#if VM_HEAP_NEW
int vm_heap_create_small(struct vm_heap **heap, size_t limit);
#endif
void vm_heap_destroy(struct vm_heap *heap);
void vm_heap_set_stack_base(struct vm_heap *heap, const void *base);
const void *vm_heap_stack_base(const struct vm_heap *heap);
int vm_stack_check(struct vm_realm *realm);
void vm_stack_settle(struct vm_heap *heap);
void *vm_heap_alloc(struct vm_heap *heap, const struct vm_cell_type *type, size_t size);
void *vm_heap_alloc_old(struct vm_heap *heap, const struct vm_cell_type *type, size_t size);
int vm_heap_is_young(const struct vm_heap *heap, const void *cell);
void vm_heap_collect(struct vm_heap *heap);
size_t vm_heap_idle_sweep(struct vm_heap *heap, uint64_t budget_us);
int vm_heap_idle_collect(struct vm_heap *heap, int64_t wait_us);
void vm_heap_set_stress(struct vm_heap *heap, int on);
void vm_heap_set_pressure(struct vm_heap *heap, vm_pressure pressure, void *context);
void vm_heap_set_reactions(struct vm_heap *heap, vm_reactions reactions, void *context);
void vm_heap_reactions_queued(struct vm_heap *heap);
int vm_heap_in_native(const struct vm_heap *heap);
void vm_heap_mark_reached(struct vm_heap *heap, struct vm_cell *cell);
void vm_heap_mark_word(struct vm_heap *heap, uintptr_t word);
void vm_heap_visit_word(struct vm_heap *heap, vm_value *slot);
void vm_heap_visit_cell(struct vm_heap *heap, struct vm_cell **slot);
void vm_heap_visit_slot_value(struct vm_heap *heap, vm_value *slot);
void vm_heap_add_weak(struct vm_heap *heap, struct vm_cell *cell, const struct vm_weak_type *type);
void vm_heap_mark_ephemeron(struct vm_heap *heap, struct vm_cell *key, vm_value value);
int vm_heap_is_marked(struct vm_heap *heap, struct vm_cell *cell);
struct vm_code *vm_heap_kept_code(struct vm_heap *heap, const void *key);
void vm_heap_keep_code(struct vm_heap *heap, const void *key, struct vm_code *code);
struct vm_cell *vm_heap_find_cell(struct vm_heap *heap, uintptr_t word);
void vm_heap_stats(const struct vm_heap *heap, struct vm_heap_stats *stats);
int vm_heap_has_room(struct vm_heap *heap, size_t size, int collect);
int vm_heap_free_later(struct vm_heap *heap, void *memory, size_t bytes);
void vm_heap_external(struct vm_heap *heap, ptrdiff_t bytes);

/* The write barrier's slow paths, the cells traced whole, and the check of the barrier (heap.c). */
void vm_heap_barrier_card(struct vm_heap *heap, struct vm_cell *owner);
void vm_heap_barrier_sized(struct vm_heap *heap, struct vm_cell *owner);
int vm_heap_scan_always(struct vm_heap *heap, struct vm_cell *cell);
void vm_heap_scan_always_remove(struct vm_heap *heap, struct vm_cell *cell);
void vm_heap_set_verify(struct vm_heap *heap, int mode, size_t every);
int vm_heap_set_verify_edges(struct vm_heap *heap);
size_t vm_heap_verify_violations(const struct vm_heap *heap);
void vm_heap_set_minor_every(struct vm_heap *heap, size_t every);
void vm_heap_set_pin_test(struct vm_heap *heap, unsigned permille);
void vm_heap_set_fail_promote(struct vm_heap *heap, size_t from);
void vm_heap_set_move_stress(struct vm_heap *heap, int on, size_t every);
size_t vm_heap_moved_cells(const struct vm_heap *heap);
#if VM_GC_TEST_STACK
void vm_heap_test_grow(struct vm_heap *heap, size_t held);
#endif
void vm_heap_pretenure_begin(struct vm_heap *heap);
void vm_heap_pretenure_end(struct vm_heap *heap);

/*
 * The least number of bytes a heap allocates between two collections, which
 * vm_heap_create chooses by the machine's memory: with a larger one more
 * garbage waits, and the cells of a small heap are traced less often.
 */
#define VM_HEAP_LEAST_SMALL		((size_t)8U * 1024U * 1024U)
#define VM_HEAP_LEAST_LARGE		((size_t)16U * 1024U * 1024U)
void vm_heap_set_least(struct vm_heap *heap, size_t bytes);

/*
 * The young cells (heap.c), which a heap makes only when the environment asks
 * for them (VM_GC_YOUNG=eden,survivor; without it every cell is old and none
 * of these functions has an effect): the pool's size in blocks for Eden and
 * for each survivor space, a minor collection now, how many ran, and the most
 * minor collections a cell lives through before it is made old.
 */
#define VM_YOUNG_EDEN_SMALL		32U
#define VM_YOUNG_SURVIVOR_SMALL		8U
#define VM_YOUNG_EDEN_LARGE		64U
#define VM_YOUNG_SURVIVOR_LARGE		16U
void vm_heap_set_young(struct vm_heap *heap, unsigned eden_blocks, unsigned survivor_blocks);
void vm_heap_minor_collect(struct vm_heap *heap);
size_t vm_heap_minor_collections(const struct vm_heap *heap);
void vm_heap_set_tenure(struct vm_heap *heap, unsigned max);

/* The just-in-time compilers of the heap for the test tools (heap.c): the self-test of the code memory and the mode in effect. */
int vm_heap_jit_selftest(struct vm_heap *heap, unsigned mode, int64_t *detail);
uint32_t vm_heap_jit_mode(const struct vm_heap *heap);

/* The tasks of an agent and their termination from another thread (heap.c). */
void vm_agent_init(struct vm_agent *agent);
uint32_t vm_agent_task_begin(struct vm_agent *agent);
void vm_agent_task_end(struct vm_agent *agent);
uint32_t vm_agent_task_current(struct vm_agent *agent);
int vm_agent_task_since(struct vm_agent *agent, uint32_t *task, uint32_t *milliseconds);
void vm_agent_set_unit_hook(struct vm_agent *agent, vm_unit_hook hook, void *context);
struct vm_agent *vm_agent_unit_begin(struct vm_agent *agent, int weak);
void vm_agent_unit_end(struct vm_agent *began);
void vm_agent_request_termination(struct vm_agent *agent, uint32_t task);
void vm_agent_set_deadline(struct vm_agent *agent, uint32_t milliseconds);
void vm_agent_clear_deadline(struct vm_agent *agent);
int vm_agent_deadline_passed(struct vm_agent *agent);
void vm_heap_set_agent(struct vm_heap *heap, struct vm_agent *agent);
struct vm_agent *vm_heap_agent(struct vm_heap *heap);
uint32_t vm_heap_task_begin(struct vm_heap *heap);
void vm_heap_task_end(struct vm_heap *heap);
uint32_t vm_heap_task_current(struct vm_heap *heap);
void vm_heap_request_termination(struct vm_heap *heap, uint32_t task);
int vm_heap_check_termination(struct vm_heap *heap);
int vm_heap_count_step(struct vm_heap *heap);

/* The heap lent to the agent's lender for work that runs no script, and the threads it is lent to (heap.c). */
void vm_agent_set_lender(struct vm_agent *agent, vm_lender lend, void *context);
int vm_heap_lend(struct vm_heap *heap, vm_lend_work work, void *argument);
int vm_heap_lent(const struct vm_heap *heap);
void vm_thread_set_borrower(int borrower);
int vm_thread_is_borrower(void);
unsigned long vm_borrower_slips(void);

/* Strings (string.c). */
/*
 * The strings that are never moved: C code knows them by their address and
 * keeps them as it keeps any cell (NULL without memory).  Each of the four
 * may collect.  The bytes and units given are in memory that no collection
 * moves or frees while the string is made: not the characters of a string
 * that may be moved, nor memory an object owns (an ArrayBuffer's bytes)
 * unless the caller keeps that object in a slot the collector knows.
 */
struct vm_string *vm_string_fix(struct vm_heap *heap, vm_value string);
struct vm_string *vm_string_fixed_latin1(struct vm_heap *heap, const unsigned char *bytes, size_t length);
struct vm_string *vm_string_fixed_units(struct vm_heap *heap, const uint16_t *units, size_t length);
struct vm_string *vm_string_fixed_utf8(struct vm_heap *heap, const char *bytes, size_t length);
const unsigned char *vm_string_latin1(const struct vm_string *string);
const uint16_t *vm_string_units(const struct vm_string *string);
uint16_t vm_string_at(const struct vm_string *string, size_t index);
uint32_t vm_string_hash(struct vm_string *string);
int vm_string_equal(const struct vm_string *left, const struct vm_string *right);
int vm_string_equal_ascii(const struct vm_string *string, const char *ascii);
int vm_string_equal_units(const struct vm_string *string, const uint16_t *units, size_t length);
int vm_string_compare(const struct vm_string *left, const struct vm_string *right);
int vm_string_to_utf8(const struct vm_string *string, struct wb_buffer *buffer);
int vm_string_append_units(const struct vm_string *string, struct wb_units *units);

/* Atoms (atom.c). */
struct vm_string *vm_atom_from_ascii(struct vm_heap *heap, const char *ascii);
struct vm_string *vm_atom_from_units(struct vm_heap *heap, const uint16_t *units, size_t length);
int vm_key_from_units(struct vm_heap *heap, const uint16_t *units, size_t length, vm_value *key);
struct vm_string *vm_atom_find_units(struct vm_heap *heap, const uint16_t *units, size_t length);

/* Says that several threads make atoms and strings in the heap from now on, each only while held says it may; NULL: one thread again. */
void vm_heap_share_strings(struct vm_heap *heap, int (*held)(void));

/* Values and keys (object.c). */

/*
 * Values a C array keeps while cells are made (count of them, which may grow
 * as the array is filled), for the tracer vm_value_list_trace: it marks them
 * by value, so no collection frees or moves them while the array is used.
 */
struct vm_value_list {
	const vm_value *values;
	size_t count;
};
void vm_value_list_trace(struct vm_heap *heap, void *context);
int vm_value_is_object(vm_value value);
int vm_value_is_htmldda(vm_value value);
int vm_value_is_string(vm_value value);
int vm_value_is_array_index(vm_value key, uint32_t *index);
int vm_key_array_index(vm_value key, uint32_t *index);
vm_value vm_key_from_ascii(struct vm_heap *heap, const char *ascii);

/*
 * The keys the engine asks for most often, made as atoms when a heap is created and kept as long as it lives
 * (heap.c).  vm_common_key_get is for the code outside the vm directory; inside it, vm_common_key is the same read inline.
 */
enum {
	/* The properties of a match's result array, which each exec defines. */
	VM_COMMON_KEY_INDEX,
	VM_COMMON_KEY_INPUT,
	VM_COMMON_KEY_GROUPS,
	/* The keys of objects, functions, iterators and thenables. */
	VM_COMMON_KEY_LENGTH,
	VM_COMMON_KEY_PROTOTYPE,
	VM_COMMON_KEY_CONSTRUCTOR,
	VM_COMMON_KEY_NAME,
	VM_COMMON_KEY_VALUE,
	VM_COMMON_KEY_DONE,
	VM_COMMON_KEY_NEXT,
	VM_COMMON_KEY_THEN,
	VM_COMMON_KEY_TO_STRING,
	VM_COMMON_KEY_VALUE_OF,
	/* RegExp's: lastIndex, exec, and flags with each flag's getter, which every match and replace reads. */
	VM_COMMON_KEY_LAST_INDEX,
	VM_COMMON_KEY_EXEC,
	VM_COMMON_KEY_FLAGS,
	VM_COMMON_KEY_HAS_INDICES,
	VM_COMMON_KEY_GLOBAL,
	VM_COMMON_KEY_IGNORE_CASE,
	VM_COMMON_KEY_MULTILINE,
	VM_COMMON_KEY_DOT_ALL,
	VM_COMMON_KEY_UNICODE,
	VM_COMMON_KEY_UNICODE_SETS,
	VM_COMMON_KEY_STICKY,
	/* The names of a property descriptor's fields (value is above), which every definition from an object reads. */
	VM_COMMON_KEY_ENUMERABLE,
	VM_COMMON_KEY_CONFIGURABLE,
	VM_COMMON_KEY_WRITABLE,
	VM_COMMON_KEY_GET,
	VM_COMMON_KEY_SET,
	VM_COMMON_KEY_COUNT
};
vm_value vm_common_key_get(struct vm_heap *heap, unsigned which);

/* Objects (object.c). */
int vm_proxy_revoke(struct vm_realm *realm, vm_value proxy);
int vm_object_init(struct vm_heap *heap, struct vm_object *object, uint32_t slot_base, struct vm_object *prototype);
struct vm_object *vm_object_alloc(struct vm_heap *heap, const struct vm_cell_type *type, uint32_t slot_base, uint32_t kind, uint32_t slots, uint32_t elements);
int vm_object_replace(struct vm_heap *heap, const vm_value *slot, uint32_t slots, uint32_t elements);
struct vm_symbol *vm_symbol_create(struct vm_heap *heap, vm_value description);

/*
 * Finds an object's own stored property, missing 0 or found 1, with its slot
 * as it is, which may hold a value made later (VM_VALUE_LAZY_TAG) on a global
 * object, or an accessor's on another: its callers either never see a global
 * object and look at no accessor, or look at no value.  The lookups that make
 * such a value first and ask a native object too are in vm/core.h.
 */
int vm_object_get_own_ordinary(struct vm_object *object, vm_value key, struct vm_property *property);
int vm_object_lookup_ends(const struct vm_object *object, vm_value key, int *ends);
/*
 * Puts an object's named properties in an order: the keys given first, then
 * the rest as they were.  A key given that the object lacks is added with
 * its fill value and attributes (fill VM_VALUE_EMPTY: only moved when it is
 * there).  A fill value must be no cell (a lazy value, or empty).  Only
 * named keys of an object that is no array (EINVAL for an array index or an
 * array, whose elements and length the order does not cover, and for a fill
 * that is a cell).  0, or EINVAL or ENOMEM with the object as it was.  It may
 * collect: the caller's pointer to the object is stale after it.
 */
int vm_object_order_keys(struct vm_heap *heap, struct vm_object *object, const vm_value *keys, const vm_value *fill, const uint32_t *attributes, uint32_t count);
/*
 * Adds a property for which the caller has the shape that names it and its
 * slot: room for the slot, then the value and the shape.  ENOMEM leaves the
 * object as it was.  It may collect: the caller's pointer to the object is
 * stale after it, and so is the value the caller gave.
 */
int vm_object_add_shaped(struct vm_heap *heap, struct vm_object *object, struct vm_shape *shape, struct vm_slot_at at, vm_value value);
/*
 * Adds a property by the shape that names it when its slot is there already:
 * 1 when it added it, 0 when it has no room and left the object as it was.
 * It is not a status, and it never collects.
 */
int vm_object_add_in_room(struct vm_heap *heap, struct vm_object *object, struct vm_shape *shape, struct vm_slot_at at, vm_value value);
/*
 * Adds a named property that the object lacks to an object that takes a new
 * one (the caller makes sure of both), in slots the collector knows.  0, or
 * ENOMEM with the object as it was.  It may collect: the caller takes the
 * object out of its slot again.
 */
int vm_object_add_named(struct vm_heap *heap, const vm_value *object, vm_value key, const vm_value *value, uint32_t attributes);
/* Gives a property's new attributes (vm_object_map_attributes), from its key and its attributes now. */
typedef uint32_t (*vm_attribute_map)(void *context, vm_value key, uint32_t attributes);
/*
 * Changes the attributes of an object's named properties, all at once: map is
 * called once for each, and the shape is made again only when one changes.
 * The values stay in their slots.  Elements (indices) are not covered; the
 * accessor bit must not change, which says what the slot holds; map makes no
 * cell and runs no script.  The caller holds the object (a root or a reference
 * that the collector scans).  0, or ENOMEM with the object as it was.
 */
int vm_object_map_attributes(struct vm_heap *heap, struct vm_object *object, vm_attribute_map map, void *context);
/* Gives the key of an accessor of a table by its index, or VM_VALUE_EMPTY for an index that names none.  0 or an error number. */
typedef int (*vm_lazy_key)(struct vm_heap *heap, void *context, uint32_t index, vm_value *key);
/*
 * Adds a table's accessors to an object, each a value made later whose number
 * is first plus its index: realm->lazy_make makes it, as an accessor cell,
 * when it is first read.  The object is an ordinary one with no native
 * operations and an unused internal value, which becomes the realm.
 * attributes include VM_PROPERTY_ACCESSOR.  The keys are added in the
 * table's order; a key the table names twice keeps its first place and the
 * later index's number.  A key the object has already is EINVAL.  The layout
 * made is kept by the heap and used again for the same table added to an
 * object of the same shape, so first belongs to one table only, whose count
 * and attributes are the same every time.  More tables of the same realm may
 * be added one after another, whose numbers do not overlap: the first gives
 * the object's internal value the realm.  The caller holds the object and the
 * realm.  0, or EINVAL or ENOMEM with the object as it was.  It may collect:
 * the caller's pointer to the object is stale after it.
 */
int vm_object_add_lazy_accessors(struct vm_heap *heap, struct vm_object *object, struct vm_realm *realm, uint32_t first, uint32_t count, vm_lazy_key name, void *context, uint32_t attributes);
/*
 * These four and vm_object_own_keys may collect, whether they succeed or fail:
 * the caller's pointer to the object is stale after them, and so is a value it
 * gave.  vm_array_move_dense collects only as the elements become more, which
 * its caller cannot tell.
 */
int vm_object_set(struct vm_heap *heap, struct vm_object *object, vm_value key, vm_value value, int *done);
int vm_object_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *deleted);
/* Moves elements of a dense array in one step when the generic per-index move would be plain own data access; *moved says whether it did. */
int vm_array_move_dense(struct vm_heap *heap, struct vm_object *array, uint32_t source, uint32_t target, uint32_t count, int *moved);
/* EPERM reports a fixed-index shrink refusal after higher deletions and length restoration to the failed index plus one. */
int vm_array_set_length(struct vm_heap *heap, struct vm_object *array, uint32_t length);
int vm_object_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
/* Refuses every later new own property of the object, unless its native operations do not allow that; it never collects, so the caller's pointer stays good. */
int vm_object_prevent_extensions(struct vm_object *object, int *done);
void vm_object_trace(struct vm_visitor *visitor, struct vm_cell *cell);
uint32_t vm_object_identity(struct vm_heap *heap, struct vm_object *object);

/* Finds the slot of a number (as vm_shape_keys gives them) in an object, good until the next call that may collect. */
vm_value *vm_object_slot(struct vm_object *object, uint32_t slot);

/* Shapes (shape.c). */
int vm_shape_roots_create(struct vm_heap *heap);
/* The shape without properties of the objects whose slots begin at a VM_SLOT_BASE, and that of the objects of a shape: made with the heap, so neither fails nor collects. */
struct vm_shape *vm_shape_root(struct vm_heap *heap, uint32_t slot_base);
struct vm_shape *vm_shape_root_of(struct vm_heap *heap, const struct vm_shape *shape);
struct vm_shape *vm_shape_add(struct vm_heap *heap, struct vm_shape *shape, vm_value key, uint32_t attributes);
int vm_shape_find(struct vm_shape *shape, vm_value key, uint32_t *slot, uint32_t *attributes);
/* The shape made before from a shape by adding a key with attributes, or NULL; it makes nothing. */
struct vm_shape *vm_shape_next(const struct vm_shape *shape, vm_value key, uint32_t attributes);
/* The properties of a shape, and the slots it lays out (more when the path has deleted keys). */
uint32_t vm_shape_count(const struct vm_shape *shape);
uint32_t vm_shape_slot_count(const struct vm_shape *shape);
/* The shape without a key it has; the caller ensures it has the key. */
struct vm_shape *vm_shape_delete(struct vm_heap *heap, struct vm_shape *shape, vm_value key);
int vm_shape_keys(const struct vm_shape *shape, vm_value *keys, uint32_t *slots, uint32_t *attributes);
/*
 * A layout of one object alone (an own layout) changes where it is:
 * vm_shape_add, vm_shape_delete and vm_shape_set_attributes given one may
 * return the very pointer they were given, and otherwise a new shape that the
 * object is to take.
 */
/* A layout of one object alone, whose slots are the places in the lists (which it copies); NULL without memory. */
struct vm_shape *vm_shape_own_make(struct vm_heap *heap, const struct vm_shape *from, const vm_value *keys, const uint32_t *attributes, uint32_t count);
/* Gives a key that an own layout has other attributes; returns the layout the object takes, or NULL without memory. */
struct vm_shape *vm_shape_set_attributes(struct vm_heap *heap, struct vm_shape *shape, vm_value key, uint32_t attributes);
/* Reports whether a shape is an own layout. */
int vm_shape_is_own(const struct vm_shape *shape);

/* Functions (function.c). */
int vm_value_is_callable(vm_value value);
int vm_value_is_constructor(vm_value value);
int vm_function_make_method(struct vm_heap *heap, struct vm_function *function);
int vm_construct_this(struct vm_realm *realm, vm_value constructor, vm_value *object);
int vm_construct_prototype(struct vm_realm *realm, vm_value new_target, struct vm_object *fallback, struct vm_object **prototype);
/* Runs a native for C code, with args as the code was itself given them, and takes off the pins the native leaves. */
int vm_native_run(struct vm_realm *realm, vm_native native, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int vm_throw(struct vm_realm *realm, vm_value exception);
int vm_throw_site(const struct vm_realm *realm, vm_value exception, uint32_t *line, uint32_t *column);
const char *vm_throw_stack(const struct vm_realm *realm, vm_value exception);

/* Source metadata and the call stack (function.c, interpreter.c). */
extern const struct vm_cell_type vm_script_source_type;
extern const struct vm_cell_type vm_stack_trace_type;
struct vm_script_source *vm_script_source_create(struct vm_heap *heap, struct vm_string *url, struct vm_string *base, uint32_t flags);
const struct vm_script_source *vm_script_source_of(vm_value source);
vm_value vm_function_debug_value(struct vm_heap *heap, struct vm_function *function);
vm_value vm_running_source(const struct vm_realm *realm);
struct vm_function *vm_running_frame(const struct vm_realm *realm, uint32_t *line, uint32_t *column);
uint32_t vm_running_base(const struct vm_realm *realm);
void vm_script_source_set_origin(struct vm_heap *heap, struct vm_script_source *source, struct vm_string *name, vm_value origin, uint32_t line, uint32_t column);
struct vm_realm *vm_incumbent_realm(const struct vm_heap *heap);
vm_value vm_incumbent_source(const struct vm_heap *heap);
vm_value vm_calling_source(const struct vm_heap *heap);
struct vm_function *vm_incumbent_frame_position(const struct vm_heap *heap, uint32_t *line, uint32_t *column);

/*
 * What vm_incumbent_enter replaced, for vm_incumbent_leave to put back: a
 * variable of the function that calls both, which does not return between
 * them, for the heap refers to it (outer is what was set aside before).
 */
struct vm_incumbent_saved {
	struct vm_incumbent_saved *outer;
	struct vm_realm *incumbent;
	struct interpreter *floor;
};
void vm_incumbent_enter(struct vm_heap *heap, struct vm_realm *incumbent, struct vm_incumbent_saved *saved);
void vm_incumbent_leave(struct vm_heap *heap, const struct vm_incumbent_saved *saved);
int vm_stack_capture(struct vm_realm *realm, uint32_t limit, vm_value skip, unsigned how, struct vm_stack_trace **trace);

/* Realms (realm.c). */
int vm_realm_create(struct vm_heap *heap, struct vm_realm **realm);
/* Gives a window of the heap a number, from 1, by which its rejections are told of again. */
uint32_t vm_heap_rejection_number(struct vm_heap *heap);

/* Makes a collectible child realm; only the heap destroys its resources. */
int vm_realm_create_managed(struct vm_heap *heap, struct vm_realm **realm);
void vm_realm_destroy(struct vm_realm *realm);
/* Puts right the realm's own references to objects that were replaced since they were stored, which a collection does as well. */
void vm_realm_follow(struct vm_realm *realm);
int vm_enqueue_job(struct vm_realm *realm, vm_value callback, vm_value argument);
vm_value vm_task_state(const struct vm_heap *heap);
void vm_set_task_state(struct vm_heap *heap, vm_value state);
/* The embedder's table of the agent's private names (VM_VALUE_UNDEFINED before one is put), which the heap keeps. */
vm_value vm_private_names(const struct vm_heap *heap);
void vm_set_private_names(struct vm_heap *heap, vm_value names);
int vm_run_jobs(struct vm_realm *realm, vm_job_report report, vm_job_failure failure, void *context);
size_t vm_jobs_pending(const struct vm_heap *heap);
int vm_jobs_running(const struct vm_heap *heap);
unsigned vm_script_depth(const struct vm_heap *heap);
uint64_t vm_jobs_generation(const struct vm_heap *heap);
void vm_jobs_retire(struct vm_realm *realm);
void vm_jobs_clear(struct vm_heap *heap);
/*
 * Keeps a cell's value alive until the running job ends (the language's
 * AddToKeptObjects).  *epoch is the holder's note of the job it last did so
 * for, 0 at first: the same holder keeps its value once a job.  Returns 0 or
 * ENOMEM.
 */
int vm_kept_add(struct vm_heap *heap, vm_value value, uint64_t *epoch);
/* Forgets what the jobs before now kept (ClearKeptObjects). */
void vm_kept_clear(struct vm_heap *heap);

/*
 * The states of the heap's FinalizationRegistry objects.  vm_finalization_add
 * puts a new one among them, for the realm of its cleanup function (realm when
 * that has none).  vm_finalization_wait puts one last among those that wait for
 * their calls, which a collection may do; vm_finalization_rest takes it back.
 * Its finalize takes it off the lists with vm_finalization_remove.
 */
void vm_finalization_add(struct vm_heap *heap, struct vm_finalization *made, vm_value cleanup, struct vm_realm *realm);
void vm_finalization_wait(struct vm_heap *heap, struct vm_finalization *finalization);
void vm_finalization_rest(struct vm_heap *heap, struct vm_finalization *finalization);
void vm_finalization_remove(struct vm_heap *heap, struct vm_finalization *finalization);
/* The one that has waited longest for calls in a realm, or NULL. */
struct vm_finalization *vm_finalization_first(const struct vm_realm *realm);

/* Numbers and their decimal text (number.c). */
int vm_number_to_text(double number, int radix, struct wb_buffer *out);
int vm_number_to_fixed(double number, int fraction_digits, struct wb_buffer *out);
int vm_number_to_exponential(double number, int fraction_digits, struct wb_buffer *out);
int vm_number_to_precision(double number, int precision, struct wb_buffer *out);
double vm_number_parse(const char *text, size_t length);
double vm_number_parse_radix(const char *text, size_t length, int radix);

/* JavaScript's operations on values (operation.c). */
int vm_to_boolean(vm_value value);
int vm_to_primitive(struct vm_realm *realm, vm_value value, int hint, vm_value *result);
int vm_ordinary_to_primitive(struct vm_realm *realm, vm_value value, int hint, vm_value *result);
double vm_string_to_number(const struct vm_string *string);
int vm_canonical_numeric_index(vm_value key, double *number, int *canonical);
int vm_to_bigint(struct vm_realm *realm, vm_value value, vm_value *result);
int vm_to_number(struct vm_realm *realm, vm_value value, double *number);
int vm_to_numeric(struct vm_realm *realm, vm_value value, vm_value *numeric);

/* BigInt (bigint.c). */
int vm_bigint_from_double(struct vm_heap *heap, double number, vm_value *result);
int vm_bigint_from_int64(struct vm_heap *heap, int64_t value, vm_value *result);
int vm_bigint_from_digits(struct vm_heap *heap, const char *digits, size_t length, int radix, int negative, vm_value *result);
int vm_bigint_from_text(struct vm_heap *heap, const char *text, size_t length, vm_value *result);
int vm_bigint_to_text(struct vm_heap *heap, const struct vm_bigint *big, int radix, struct wb_buffer *out);
double vm_bigint_to_double(const struct vm_bigint *big);
int vm_bigint_is_zero(const struct vm_bigint *big);
int vm_bigint_compare(const struct vm_bigint *a, const struct vm_bigint *b);
int vm_bigint_compare_double(struct vm_heap *heap, const struct vm_bigint *a, double number, int *order);
int vm_bigint_binary(struct vm_realm *realm, int operator, const struct vm_bigint *left, const struct vm_bigint *right, vm_value *result);
int vm_bigint_negate(struct vm_heap *heap, const struct vm_bigint *big, vm_value *result);
int vm_bigint_add_small(struct vm_heap *heap, const struct vm_bigint *big, int64_t amount, vm_value *result);
int vm_bigint_not(struct vm_heap *heap, const struct vm_bigint *big, vm_value *result);
int vm_bigint_as_n(struct vm_realm *realm, uint64_t bits, int is_signed, const struct vm_bigint *big, vm_value *result);
struct vm_bigint *vm_value_as_bigint(vm_value value);
uint32_t vm_bigint_hash(const struct vm_bigint *big);
uint64_t vm_bigint_to_uint64(const struct vm_bigint *big);
int vm_bigint_from_uint64(struct vm_heap *heap, uint64_t value, vm_value *result);
int vm_to_int32(struct vm_realm *realm, vm_value value, int32_t *number);
int vm_to_uint32(struct vm_realm *realm, vm_value value, uint32_t *number);
int vm_to_key(struct vm_realm *realm, vm_value value, vm_value *key);
int vm_strict_equals(vm_value left, vm_value right);
int vm_loose_equals(struct vm_realm *realm, vm_value left, vm_value right, int *equal);
int vm_add(struct vm_realm *realm, vm_value left, vm_value right, vm_value *result);
int vm_numeric(struct vm_realm *realm, int operator, vm_value left, vm_value right, vm_value *result);
int vm_less(struct vm_realm *realm, vm_value left, vm_value right, vm_value *result);
int vm_relation(struct vm_realm *realm, int relation, vm_value left, vm_value right, vm_value *result);
int vm_typeof(struct vm_realm *realm, vm_value value, vm_value *result);
int vm_throw_error(struct vm_realm *realm, int kind, const char *message);
int vm_error_create(struct vm_realm *realm, int kind, const char *message, vm_value *error_value);
int vm_error_create_string(struct vm_realm *realm, int kind, vm_value message, vm_value *error_value);
int vm_throw_error_string(struct vm_realm *realm, int kind, vm_value message);
int vm_stack_limit(struct vm_realm *realm, uint32_t *limit, int *kept);
/* The two that give an error its stack property and its call stack may collect: the caller's pointer to the object is stale after either. */
int vm_error_stack_define(struct vm_realm *realm, struct vm_object *error_object);
int vm_error_capture(struct vm_realm *realm, struct vm_object *error_object, vm_value skip, vm_value message);
int vm_error_site(vm_value value, vm_value *source, uint32_t *line, uint32_t *column);
int vm_throw_type_error(struct vm_realm *realm, const char *message);
int vm_throw_range_error(struct vm_realm *realm, const char *message);
/* Throws the RangeError of a stack overflow, which WebAssembly's code does not catch: VM_THROWN or ENOMEM. */
int vm_throw_stack_overflow(struct vm_realm *realm);
/* Marks the exception that was just thrown as one WebAssembly's code never catches; one that is no object stays as it is. */
void vm_throw_uncatchable(struct vm_realm *realm);
int vm_throw_reference_error(struct vm_realm *realm, const char *message);
int vm_throw_not_defined(struct vm_realm *realm, vm_value key);
int vm_throw_uninitialized(struct vm_realm *realm, vm_value key);
int vm_throw_redeclared(struct vm_realm *realm, vm_value key, int kind);
int vm_throw_define_refused(struct vm_realm *realm, struct vm_object *object, vm_value key);
int vm_throw_string_length(struct vm_realm *realm);
int vm_string_room(struct vm_realm *realm, size_t length, size_t extra);
int vm_is_space(uint16_t unit);

/*
 * Properties of any value, globals and enumeration (access.c).
 *
 * Any of these may collect, so the caller's own pointer to an object it gives,
 * and a value it holds in no slot the collector knows (vm/gc.h), are of no use
 * after the call.  Each keeps what it is given outside slots by itself.  A
 * descriptor, given or filled in, is the caller's variable, with its three
 * values pinned (vm_pin_descriptor), and a list of keys is one the collector
 * finds the keys of.
 */
int vm_delete_property(struct vm_realm *realm, struct vm_object *object, vm_value key, int *deleted);
int vm_delete(struct vm_realm *realm, vm_value base, vm_value key, int strict, vm_value *result);

/* Realm own-key enumeration appends on success and preserves the caller prefix on failure. */
int vm_own_property_keys(struct vm_realm *realm, struct vm_object *object, struct wb_vector *keys);

/* Prototype operations preserve Proxy internal methods and original requested-prototype ownership. */
int vm_get_prototype(struct vm_realm *realm, struct vm_object *object, vm_value *prototype);
int vm_set_prototype(struct vm_realm *realm, struct vm_object *object, struct vm_object *prototype, int *done);

/* Realm-aware extensibility operations preserve Proxy traps and pure native policy. */
int vm_is_extensible(struct vm_realm *realm, struct vm_object *object, int *extensible);
int vm_prevent_extensions(struct vm_realm *realm, struct vm_object *object, int *done);

/* Array identity unwraps native Proxy targets and rejects revoked records. */
int vm_is_array(struct vm_realm *realm, vm_value value, int *is_array);

/*
 * What VM_OP_DEFINE_GLOBAL_LEXICAL does with a name: a let or const of a
 * script is declared, or a name is only checked, which a script does with
 * all its names before it declares any (a name refused leaves none of them).
 */
enum vm_global_declaration {
	VM_GLOBAL_DECLARE_LET,
	VM_GLOBAL_DECLARE_CONST,
	VM_GLOBAL_CHECK_LEXICAL,
	VM_GLOBAL_CHECK_VAR,
	VM_GLOBAL_CHECK_FUNCTION,
	VM_GLOBAL_CHECK_EVAL_FUNCTION
};

int vm_has_property(struct vm_realm *realm, struct vm_object *object, vm_value key, int *found);
int vm_in(struct vm_realm *realm, vm_value key, vm_value object, vm_value *result);
int vm_instanceof(struct vm_realm *realm, vm_value value, vm_value constructor, vm_value *result);
int vm_ordinary_has_instance(struct vm_realm *realm, vm_value constructor, vm_value value, vm_value *result);
int vm_define_accessor(struct vm_realm *realm, vm_value object, vm_value key, vm_value function, int setter);
int vm_get_global(struct vm_realm *realm, vm_value key, int for_typeof, vm_value *result);
int vm_put_global(struct vm_realm *realm, vm_value key, vm_value value, int strict);
int vm_define_global_var(struct vm_realm *realm, vm_value key);
int vm_define_global_function(struct vm_realm *realm, vm_value key, vm_value function);
int vm_delete_global(struct vm_realm *realm, vm_value key, vm_value *result);
int vm_define_global_lexical(struct vm_realm *realm, vm_value key, uint32_t mode);

/* Classes (class.c). */
int vm_class_setup(struct vm_realm *realm, vm_value constructor, vm_value parent, vm_value *prototype);
int vm_define_method(struct vm_realm *realm, vm_value home, vm_value key, vm_value function, uint32_t kind);
int vm_set_function_name(struct vm_realm *realm, vm_value function, vm_value key, uint32_t prefix);
int vm_get_super(struct vm_realm *realm, vm_value base, vm_value *key, vm_value this_value, vm_value *result);
int vm_super_base(struct vm_realm *realm, vm_value home, vm_value *result);
int vm_put_super(struct vm_realm *realm, vm_value base, vm_value key, vm_value value, vm_value this_value, int strict);
int vm_throw_class_call(struct vm_realm *realm, struct vm_function *function);
int vm_private_get(struct vm_realm *realm, vm_value object, vm_value key, vm_value *result);
int vm_private_set(struct vm_realm *realm, vm_value object, vm_value key, vm_value value);
int vm_private_define(struct vm_realm *realm, vm_value object, vm_value key, vm_value value);
int vm_private_copy(struct vm_realm *realm, vm_value target, vm_value source, vm_value key);
int vm_private_in(struct vm_realm *realm, vm_value key, vm_value object, vm_value *result);

/* Promises (promise.c). */
int vm_value_is_promise(vm_value value);
/* Turns a value into a promise of Promise (PromiseResolve): a promise of Promise as it is, any other value in a new one. */
int vm_promise_coerce(struct vm_realm *realm, vm_value value, vm_value *promise);
int vm_promise_state(vm_value promise, vm_value *result);
/* Tells whether anything handles a promise's rejection. */
int vm_promise_handled(vm_value promise);
/* Records that a window told of a promise's rejection as unhandled, so that a later handler is told of too. */
void vm_promise_reported(vm_value promise, uint32_t window);
int vm_promise_resolving_functions(struct vm_realm *realm, vm_value promise, vm_value *resolve, vm_value *reject);
int vm_promise_resolve(struct vm_realm *realm, vm_value promise, vm_value resolution);
int vm_promise_reject(struct vm_realm *realm, vm_value promise, vm_value reason);
int vm_promise_then(struct vm_realm *realm, vm_value promise, vm_value on_fulfilled, vm_value on_rejected, vm_value derived, vm_value resolve, vm_value reject);
int vm_promise_run_job(struct vm_realm *realm, vm_value job, vm_value argument);

/* Generators and async functions (generator.c). */
int vm_generator_call(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int vm_generator_resume(struct vm_realm *realm, vm_value generator, vm_value value, int how, vm_value *result, int *done, int *direct_result, struct vm_realm **result_realm);
int vm_async_generator_enqueue(struct vm_realm *realm, vm_value generator, int how, vm_value value, vm_value *promise);
struct vm_function *vm_generator_function(const struct vm_object *object);
int vm_delegate_start(struct vm_realm *realm, vm_value iterable, vm_value *result);
int vm_delegate_step(struct vm_realm *realm, vm_value state, vm_value sent, int how, vm_value *result, int *outcome);
int vm_code_is_suspendable(const struct vm_function *function);

/* Asynchronous iteration under yield* (async_iter.c). */
int vm_async_delegate_start(struct vm_realm *realm, vm_value iterable, vm_value *result);
int vm_async_delegate_call(struct vm_realm *realm, vm_value state, vm_value sent, int how, vm_value *result, int *outcome);
int vm_iter_result(struct vm_realm *realm, vm_value result, vm_value *value, int *done);
int vm_async_from_sync_create(struct vm_realm *realm, vm_value iterator, vm_value next, vm_value *result);
int vm_async_from_sync_next(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int vm_async_from_sync_return(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int vm_async_from_sync_throw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Spreading and destructuring (spread.c). */
int vm_iter_start(struct vm_realm *realm, vm_value value, vm_value *iterator);
int vm_iter_start_method(struct vm_realm *realm, vm_value value, vm_value method, vm_value *iterator);
int vm_async_iter_start(struct vm_realm *realm, vm_value value, vm_value *iterator, int *sync);
int vm_iter_next(struct vm_realm *realm, vm_value iterator, vm_value *value, int *done);
int vm_iter_skip(struct vm_realm *realm, vm_value iterator);
int vm_iter_close(struct vm_realm *realm, vm_value iterator, int quiet);
vm_value vm_symbol_key(const struct vm_realm *realm, int which);
int vm_iter_rest(struct vm_realm *realm, vm_value iterator, vm_value *array);
int vm_array_spread(struct vm_realm *realm, vm_value array, vm_value value);
int vm_copy_data_properties(struct vm_realm *realm, vm_value target, vm_value source);
int vm_object_rest(struct vm_realm *realm, vm_value source, vm_value excluded, vm_value *result);
int vm_init_global_lexical(struct vm_realm *realm, vm_value key, vm_value value);
int vm_to_object(struct vm_realm *realm, vm_value value, vm_value *object);
int vm_to_property_descriptor(struct vm_realm *realm, vm_value value, struct vm_descriptor *descriptor);
int vm_from_property_descriptor(struct vm_realm *realm, const struct vm_descriptor *descriptor, vm_value *result);
void vm_complete_property_descriptor(struct vm_descriptor *descriptor);
int vm_get_own_property(struct vm_realm *realm, struct vm_object *object, vm_value key, struct vm_descriptor *descriptor, int *found);
/* Reads only an own property's attributes (VM_PROPERTY_*), as vm_get_own_property finds it, without making a value made later. */
int vm_get_own_attributes(struct vm_realm *realm, struct vm_object *object, vm_value key, uint32_t *attributes, int *found);
int vm_define_ordinary_property(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *done);
int vm_same_value(vm_value left, vm_value right);
int vm_for_in_start(struct vm_realm *realm, vm_value value, vm_value *iterator);
int vm_for_in_next(struct vm_realm *realm, vm_value iterator, vm_value *key, int *done);

/* The interpreter (interpreter.c). */
int vm_interpret(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int vm_interpret_construct(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, vm_value new_target, vm_value *result);

/*
 * The status a caller reports for a lookup that failed (a negative outcome
 * of vm_property_find_own, vm_property_find or vm_property_own_descriptor): a
 * thrown exception (VM_THROWN, a global object's maker threw) or termination
 * (VM_TERMINATED) as it is, any other as its positive error number.  No
 * lookup fails with EPERM or ESRCH, whose negatives these two are.
 */
static __inline int
vm_lookup_status(
	int found)
{
	if (found == VM_THROWN || found == VM_TERMINATED)
		return found;
	return -found;
}

#if VM_HEAP_NEW
/* The older ways to visit a slot and to tell of a store. */
#include "vm/heap-bridge.h"
#else
/*
 * The two ways a visit function or a tracer hands the collector what it
 * refers to.
 *
 * vm_heap_mark, vm_heap_mark_value and vm_heap_mark_word are given the cell
 * (or a word that may point into one) by value: the collector cannot write
 * a new address back, so the cell is marked and pinned, and stays where it
 * is through the collection that is running.  A reference to a cell of a
 * type that is never moved (VM_CELL_PRETENURE, an atom, a large cell) loses
 * nothing by this.
 *
 * vm_heap_visit, vm_heap_visit_value and vm_heap_visit_word are given the
 * slot the reference is kept in: the collector marks the cell and may move
 * it, writing its new address into the slot.  The slot must stay where it
 * is until the collection ends (a field of a cell, an element of an array a
 * cell owns, a root), and nothing else may keep the old address unless it
 * is marked by value in every collection that may move the cell (a copy in
 * a C structure that a tracer marks) or the cell is one that is never moved;
 * a key of a table made from the address is not allowed.  A visited word
 * is a value, or a raw number that never equals the address of a cell's
 * start; one that points inside a cell pins that cell.  A slot may hold
 * NULL (or a value that is no cell), which refers to nothing.
 *
 * While no collection moves cells (the phase is VM_GC_PHASE_NONE), visiting
 * is marking, inline.
 */
static __inline void
vm_heap_mark(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	const struct vm_heap_head *head;

	/* NULL, or a cell the running collection does not look at. */
	head = (const struct vm_heap_head *)(const void *)heap;
	if ((uintptr_t)cell - head->reach_base >= head->reach_size)
		return;

	/* The cell is marked, and pinned. */
	vm_heap_mark_reached(heap, cell);
}

/* Marks by value the cell a value refers to, if it refers to one. */
static __inline void
vm_heap_mark_value(
	struct vm_heap *heap,
	vm_value value)
{
	int is_cell;

	/* Numbers and constants refer to nothing. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return;

	/* The cell. */
	vm_heap_mark(heap, vm_value_as_cell(value));
}

/* Visits the cell a slot refers to, if any. */
static __inline void
vm_heap_visit(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	const struct vm_heap_head *head;

	/* NULL, or a cell the running collection does not look at. */
	head = (const struct vm_heap_head *)(const void *)heap;
	if ((uintptr_t)*slot - head->reach_base >= head->reach_size)
		return;

	/* The slot of an object that was replaced refers to the one in use from now on; none is left when the slots are fixed, and the check of the barrier writes none. */
	if (head->gc_phase < VM_GC_PHASE_FIX)
		*slot = vm_value_as_cell(vm_value_newest(vm_value_cell(*slot)));

	/* A collection that moves nothing marks the cell, which stays where it is. */
	if (head->gc_phase == VM_GC_PHASE_NONE) {
		vm_heap_mark_reached(heap, *slot);
		return;
	}

	/* One that may move it marks it or writes its new address into the slot. */
	vm_heap_visit_cell(heap, slot);
}

/* Visits the cell a value slot refers to, if it refers to one. */
static __inline void
vm_heap_visit_value(
	struct vm_heap *heap,
	vm_value *slot)
{
	const struct vm_heap_head *head;
	int is_cell;

	/* Numbers and constants refer to nothing. */
	is_cell = vm_value_is_cell(*slot);
	if (!is_cell)
		return;

	/* Nor does a cell the running collection does not look at matter. */
	head = (const struct vm_heap_head *)(const void *)heap;
	if ((uintptr_t)*slot - head->reach_base >= head->reach_size)
		return;

	/* The slot of an object that was replaced refers to the one in use from now on; none is left when the slots are fixed, and the check of the barrier writes none. */
	if (head->gc_phase < VM_GC_PHASE_FIX)
		*slot = vm_value_newest(*slot);

	/* A collection that moves nothing marks the cell, which stays where it is. */
	if (head->gc_phase == VM_GC_PHASE_NONE) {
		vm_heap_mark_reached(heap, vm_value_as_cell(*slot));
		return;
	}

	/* One that may move it marks it or writes its new address into the slot. */
	vm_heap_visit_slot_value(heap, slot);
}
#endif

/*
 * Visits a field of a cell (or of a structure the collector reaches through
 * a cell) that points to a cell of a particular type: the pointer is taken
 * into a local, visited, and stored back only when it moved, so the field
 * is written through its own type.  The field's type must be a structure
 * that begins with its struct vm_cell (a pointer to it is a pointer to the
 * cell); the cast hides any other type from the compiler, so the macro is
 * only for the cell structures.
 */
#define VM_HEAP_VISIT_FIELD(heap, field)					\
	do {									\
		struct vm_cell *vm_visited_ = (struct vm_cell *)(void *)(field);	\
		vm_heap_visit((heap), &vm_visited_);				\
		if (vm_visited_ != (struct vm_cell *)(void *)(field))		\
			(field) = (void *)vm_visited_;				\
	} while (0)

/*
 * The mark of a field that refers to one of the script's own cells and is
 * marked by value, which pins the cell: a pointer to a cell's structure
 * (FIELD, which has the object in use from then on if it was that of a
 * replaced one).  In the programs of the test of moving (VM_GC_TEST_STACK)
 * it is a visit instead, so that a pin does not hide who else kept the cell's
 * old address, and so it is with the heap of vm/cell.h, where a mark pins
 * nothing.  A field that is NULL refers to nothing.
 */
#if VM_GC_TEST_STACK || VM_HEAP_NEW
#define VM_HEAP_TRACE_FIELD(heap, field)	VM_HEAP_VISIT_FIELD(heap, field)
#else
#define VM_HEAP_TRACE_FIELD(heap, field)					\
	do {									\
		struct vm_cell *vm_traced_ = (struct vm_cell *)(void *)(field);	\
		if (vm_traced_ != NULL)						\
			vm_traced_ = vm_value_as_cell(vm_value_newest(vm_value_cell(vm_traced_)));	\
		vm_heap_mark((heap), vm_traced_);				\
		if (vm_traced_ != (struct vm_cell *)(void *)(field))		\
			(field) = (void *)vm_traced_;				\
	} while (0)
#endif

/*
 * The place where the slots or the elements of an object, or the entries of
 * a table, are about to grow (grows says whether they do; held is how many
 * values they have room for now).  In the programs of the test of moving the
 * heap may collect here, as it may at an allocation; anywhere else this is
 * nothing, and neither grows nor held is computed.
 */
#if VM_GC_TEST_STACK
#define VM_HEAP_GROW_POINT(heap, grows, held)					\
	do {									\
		if (grows)							\
			vm_heap_test_grow((heap), (held));			\
	} while (0)
#else
#define VM_HEAP_GROW_POINT(heap, grows, held)	((void)0)
#endif

#if !VM_HEAP_NEW
/*
 * The write barrier after values were copied into an owner cell in bulk
 * (a memcpy, a memmove, a table's growth): remembers the owner whatever the
 * values were, while the heap has young cells and the owner is not young.
 * The barriers are always inlined and their test needs no call; only an old
 * owner that may now refer to a young cell calls vm_heap_barrier_card.
 */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier_owner(
	struct vm_heap *heap,
	struct vm_cell *owner)
{
	const struct vm_heap_head *head;

	/* No young cell can be referred to while the target range is empty, and a young owner is traced whole. */
	head = (const struct vm_heap_head *)(const void *)heap;
	if (head->target_size == 0U || (uintptr_t)owner - head->owner_base < head->owner_size)
		return;

	/* The owner's card. */
	vm_heap_barrier_card(heap, owner);
}

/*
 * The write barrier, after a value was stored in a slot of an owner cell:
 * remembers the owner when the value may be a young cell and the owner is
 * not young.  Numbers, the small constants and NULL fall outside every
 * target range, so no test of the value's kind comes first.
 */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier_value(
	struct vm_heap *heap,
	struct vm_cell *owner,
	vm_value value)
{
	const struct vm_heap_head *head;

	/* Not a young cell, or a young owner (traced whole). */
	head = (const struct vm_heap_head *)(const void *)heap;
	if ((uintptr_t)value - head->target_base >= head->target_size ||
	    (uintptr_t)owner - head->owner_base < head->owner_size)
		return;

	/* The owner's card. */
	vm_heap_barrier_card(heap, owner);
}

/* The write barrier after a cell pointer (or NULL) was stored in a slot of an owner cell. */
static PORTABLE_ALWAYS_INLINE void
vm_heap_barrier(
	struct vm_heap *heap,
	struct vm_cell *owner,
	const void *cell)
{
	const struct vm_heap_head *head;

	/* Not a young cell, or a young owner (traced whole). */
	head = (const struct vm_heap_head *)(const void *)heap;
	if ((uintptr_t)cell - head->target_base >= head->target_size ||
	    (uintptr_t)owner - head->owner_base < head->owner_size)
		return;

	/* The owner's card. */
	vm_heap_barrier_card(heap, owner);
}
#endif

#if !defined(VM_SLOT_API) || defined(VM_SLOT_API_OLDER)
/*
 * The functions that take and give values outside slots.  A file that holds
 * its values in slots (VM_SLOT_API) does not have them: vm/core.h has the
 * same on slots.  Only the files that define one of them, or are the way from
 * slots to one, say VM_SLOT_API_OLDER as well.
 */

/* A call with an array of arguments, for the engine's own instructions (spread.c). */
int vm_call_array_engine(struct vm_realm *realm, vm_value function, vm_value this_value, vm_value array, int construct, vm_value *result);
/* The same for C code, with the cover of the C code that calls (vm/gc.h) and its name. */
int vm_call_array_from(struct vm_cover cover, const char *name, struct vm_realm *realm, vm_value function, vm_value this_value, vm_value array, int construct, vm_value *result);

/* Promises (promise.c). */
int vm_promise_create(struct vm_realm *realm, struct vm_object *prototype, vm_value *promise);

/* Strings (string.c). */

/* Reports an old string with the same characters, for a C structure that keeps it for long: the string itself when it is not young.  It is not one that stays where it is (vm_string_fix). */
struct vm_string *vm_string_tenure(struct vm_heap *heap, struct vm_string *string);
#endif

#ifndef VM_SLOT_API
/* The older ways to keep a cell, for which a file with VM_SLOT_API has those of vm/gc.h: the cells C code keeps, by the address of a pointer to one or by a function that marks them (heap.c). */
int vm_heap_add_root(struct vm_heap *heap, struct vm_cell **slot);
void vm_heap_remove_root(struct vm_heap *heap, struct vm_cell **slot);
int vm_heap_add_tracer(struct vm_heap *heap, vm_tracer tracer, void *context);
void vm_heap_remove_tracer(struct vm_heap *heap, vm_tracer tracer, void *context);
#endif

/* The slots of C code, and the writes and comparisons of values, which need what is above. */
#include "vm/gc.h"

/* The calls C code makes on values in such slots. */
#include "vm/core.h"

#endif

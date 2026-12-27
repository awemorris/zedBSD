/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The heap of the engine, in a program that is built with the heap of
 * vm/cell.h: a struct vm_heap begins with the space of the cells, and has what
 * the engine keeps for all of its realms after it.
 *
 * Here is how the two are made and destroyed together, what the engine answers
 * when the heap asks it something (struct heap_hooks), and where the engine has
 * the heap collect: at the end of a round of the program's loop, where no
 * script runs and no function holds the address of a cell.
 */

#include "vm/internal.h"

#if VM_HEAP_NEW

#include "base/os-system.h"
#include "base/stats.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most physical memory a machine has whose heaps are made small. */
#define ENGINE_SMALL_MEMORY	((uint64_t)2U * 1024U * 1024U * 1024U)

/* The sizes of a heap on such a machine, where another heap has the default ones (struct heap_config). */
#define ENGINE_SMALL_NURSERY	((size_t)2U * 1024U * 1024U)
#define ENGINE_SMALL_GRADUATE	((size_t)512U * 1024U)
#define ENGINE_SMALL_FLOOR	((size_t)8U * 1024U * 1024U)

/* The sizes of one of many heaps, a worker's. */
#define ENGINE_ONE_NURSERY	((size_t)1024U * 1024U)
#define ENGINE_ONE_GRADUATE	((size_t)256U * 1024U)
#define ENGINE_ONE_CHUNK	((size_t)512U * 1024U)

/* The most bytes that wait for the end of the round (vm_heap_free_later). */
#define ENGINE_LATER_MOST	((size_t)64U * 1024U * 1024U)

/* The names of the common keys, in the order of VM_COMMON_KEY_*. */
static const char *const engine_common_key_names[VM_COMMON_KEY_COUNT] = {
	"index", "input", "groups",
	"length", "prototype", "constructor", "name", "value", "done", "next", "then", "toString", "valueOf",
	"lastIndex", "exec", "flags", "hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode", "unicodeSets", "sticky",
	"enumerable", "configurable", "writable", "get", "set"
};

/*
 * How often the end of a round dropped pins that were left
 * (vm_pin_round_end), in the whole process: only the first time is reported.
 * It is changed with atomic operations, for heaps may have their own threads.
 */
static unsigned engine_left_told;

/* Forward declarations. */
static int engine_create(struct vm_heap **heap, const struct heap_config *config);
static int engine_fill(struct vm_heap *heap);
static void engine_roots(struct vm_visitor *visitor, void *context);
static void engine_due(void *context, int raise);
static int engine_pressure(void *context);
static int engine_may_release(void *context);
static int engine_weak(struct vm_visitor *visitor, void *context);
static void engine_weak_end(struct vm_visitor *visitor, void *context);
static int engine_is_between(const struct vm_heap *heap);
static void engine_turn(struct vm_heap *heap, int64_t wait_us);
static void engine_count(struct vm_heap *heap);
static void engine_count_collections(struct vm_heap *heap, int idle);
static size_t engine_used(const struct vm_heap *heap);
static void engine_later_free(struct vm_heap *heap);

/*
 * Makes an empty heap, with the sizes that go with the machine's memory.
 *
 * limit is what the bytes of the cells may come to before the heap asks for
 * less; it refuses a cell an eighth above it.  Zero takes the heap's own.
 * Returns 0, or ENOMEM.
 */
int
vm_heap_create(
	struct vm_heap **heap,
	size_t limit)
{
	struct heap_config config;
	uint64_t memory;
	int error;

	/* The heap's own sizes, but for the limit. */
	memset(&config, 0, sizeof(config));
	config.limit_bytes = limit;

	/* A machine with little memory has a heap that takes less from the start and collects earlier. */
	error = wb_os_physical_memory(&memory);
	if (error == 0 && memory <= ENGINE_SMALL_MEMORY) {
		config.nursery_bytes = ENGINE_SMALL_NURSERY;
		config.graduate_bytes = ENGINE_SMALL_GRADUATE;
		config.old_floor_bytes = ENGINE_SMALL_FLOOR;
	}

	/* The heap. */
	return engine_create(heap, &config);
}

/*
 * Makes an empty heap that is one of many (a worker's), which takes little
 * memory from the start; limit is as for vm_heap_create.
 */
int
vm_heap_create_small(
	struct vm_heap **heap,
	size_t limit)
{
	struct heap_config config;

	/* The least of each that does not have the heap copy all the time. */
	memset(&config, 0, sizeof(config));
	config.limit_bytes = limit;
	config.nursery_bytes = ENGINE_ONE_NURSERY;
	config.graduate_bytes = ENGINE_ONE_GRADUATE;
	config.chunk_bytes = ENGINE_ONE_CHUNK;
	config.old_floor_bytes = ENGINE_SMALL_FLOOR;

	/* The heap. */
	return engine_create(heap, &config);
}

/*
 * Destroys a heap and every cell in it, finalizing each that has something to
 * free; NULL is nothing to destroy.
 */
void
vm_heap_destroy(
	struct vm_heap *heap)
{
	struct vm_lazy_layout *layout;
	struct vm_lazy_layout *next;

	/* There is none. */
	if (heap == NULL)
		return;

	/* A realm that its owner has not ended would be left without its record. */
	assert(heap->realms_owned == 0U);

	/* The cells go first: a finalize may give back what the engine keeps for it below. */
	heap_space_destroy(&heap->space);
	wb_stats_add(WB_STAT_JS_LIVE_BYTES, -(int64_t)heap->stats_live_bytes);
	wb_stats_memory_add(WB_MEMORY_JS, -(int64_t)heap->stats_live_bytes);

	/* What the global variable caches counted since the last entry from C is added. */
	vm_global_ic_flush(heap);

	/* The compilers' part goes, after every code unit's state went with its cell. */
	vm_jit_heap_release(heap);

	/* The tables of the engine. */
	vm_atom_table_release(heap);
	wb_vector_release(&heap->roots);
	wb_vector_release(&heap->tracers);
	wb_vector_release(&heap->always);
	wb_vector_release(&heap->weak);
	engine_later_free(heap);
	wb_vector_release(&heap->later);
	vm_jobs_release(heap);

	/* The layouts of the lazy accessors. */
	for (layout = heap->lazy_layouts; layout != NULL; layout = next) {
		next = layout->next;
		free(layout);
	}

	/* The record itself. */
	free(heap);
}

/*
 * Records where the C stack of the heap's tasks begins, by which its depth is
 * measured (vm_stack_check).
 *
 * base is the frame address (PORTABLE_FRAME_ADDRESS()) of main or of a thread's
 * start function.  The heap does not look at the stack.
 */
void
vm_heap_set_stack_base(
	struct vm_heap *heap,
	const void *base)
{
	/* The base from now on. */
	heap->stack_base = base;
}

/*
 * Asks for a collection of all the cells: it comes at the end of the round, or
 * here when the heap may collect wherever it is asked to.
 */
void
vm_heap_collect(
	struct vm_heap *heap)
{
	/* A thread the heap is lent to never collects. */
	if (vm_borrower) {
		vm_borrower_slipped();
		return;
	}

	/* The next place that may free everything does it. */
	heap_due_raise(&heap->space, HEAP_DUE_SIZE);
	if (heap->round_only || heap->space.collecting || heap->space.lent != 0U || heap->space.no_gc != 0U)
		return;

	/* What the functions that run hold by its address stays: nobody has said that they hold nothing. */
	heap_collect(&heap->space, 1, 0);
	engine_count(heap);
}

/*
 * Collects while the heap's thread waits, for wait_us microseconds or, below 0,
 * without an end, when a collection is due or soon would be.  Reports whether
 * it collected all the cells.
 */
int
vm_heap_idle_collect(
	struct vm_heap *heap,
	int64_t wait_us)
{
	uint64_t before;
	int between;

	/* Only the thread that has the heap collects it, between its rounds. */
	between = engine_is_between(heap);
	if (!between || heap->head.pin_count != 0U)
		return 0;

	/* The heap knows whether it is worth it. */
	before = heap->space.counts.olds;
	engine_turn(heap, wait_us);
	if (heap->space.counts.olds == before)
		return 0;

	/* It was. */
	return 1;
}

/*
 * Ends a round of the program's loop, where no C code that pins a slot or
 * holds the address of an object's memory is running: frees the memory that
 * waits for it (vm_heap_free_later), takes off the pins that functions which
 * returned left on the stack, and collects when that is due.
 *
 * A pin left behind names a variable that is gone, which every collection
 * would read.  While a script or a native function runs, the pins are of
 * functions that run too, and nothing is done.  In the test of moving a pin
 * that is left ends the program; otherwise it is dropped, which the process
 * reports the first time.
 */
void
vm_pin_round_end(
	struct vm_heap *heap)
{
	unsigned told;
	int between;

	/* The functions that pinned the slots or hold the addresses are still running, here or on the thread the heap is lent to. */
	between = engine_is_between(heap);
	if (!between)
		return;

	/* No function holds the address of the memory that waits. */
	engine_later_free(heap);

	/* A function that returned left a pin. */
	if (heap->head.pin_count != 0U) {
		told = portable_atomic_fetch_add(&engine_left_told, 1U, PORTABLE_RELAXED);
		if (told == 0U || heap->space.modes.move != 0U)
			fprintf(stderr, "browser: gc: dropped %lu slots pinned by functions that returned\n", (unsigned long)heap->head.pin_count);

		/* The test ends at the first one. */
		if (heap->space.modes.move != 0U)
			abort();

		/* No running function has a pin. */
		heap->head.pin_count = 0;
	}

	/* The heap collects where it costs the least. */
	engine_turn(heap, 0);
}

/*
 * Tells whether the check of the C stack is to refuse, for the running
 * functions have pinned so much that the table has little room left and does
 * not grow (vm_stack_check).
 */
int
heap_pins_short(
	struct vm_heap *heap)
{
	int error;

	/* More than half of the table is free, or it grows now. */
	error = vm_pin_ready(heap);
	if (error == 0)
		return 0;

	/* It is short. */
	return 1;
}

/*
 * Takes memory of the C library's allocator that its object gives up before it
 * dies, to free it at the end of the round.
 *
 * It is not freed at once because a native function may have taken its address
 * before it ran the script that gave it up.  bytes is its size.  Only the
 * heap's thread calls this, and only where script may run.
 *
 * Returns 0, or ENOMEM when no more can wait: the memory stays the caller's.
 */
int
vm_heap_free_later(
	struct vm_heap *heap,
	void *memory,
	size_t bytes)
{
	int error;

	assert(!heap->space.collecting && !vm_borrower);

	/* What waits is bounded, for the round of a script that runs for long does not end. */
	if (bytes > ENGINE_LATER_MOST - heap->later_bytes)
		return ENOMEM;

	/* Adds the memory to what waits. */
	error = wb_vector_push(&heap->later, &memory);
	if (error != 0)
		return error;

	/* Counts it. */
	heap->later_bytes += bytes;

	/* Succeeded: the heap owns the memory. */
	return 0;
}

/*
 * Sets what lets go of the cells the embedder keeps alive of its own (NULL:
 * nothing) when the heap is near its limit.  It must not run script.
 */
void
vm_heap_set_pressure(
	struct vm_heap *heap,
	vm_pressure pressure,
	void *context)
{
	/* The heap asks for it by its hook. */
	heap->pressure = pressure;
	heap->pressure_context = context;
}

/*
 * Reports what the heap has done and has.  It does not count its cells one by
 * one: live_cells and freed_cells are those of the fixed ones that were freed,
 * and 0.
 */
void
vm_heap_stats(
	const struct vm_heap *heap,
	struct vm_heap_stats *stats)
{
	const struct heap_large *large;

	/* The bytes of the cells, and of the places for them. */
	memset(stats, 0, sizeof(*stats));
	stats->live_bytes = engine_used(heap);
	stats->heap_bytes = stats->live_bytes;
	stats->collections = (size_t)heap->space.counts.olds;
	stats->freed_cells = (size_t)heap->space.counts.freed_fixed;

	/* The large ones are in a list. */
	for (large = heap->space.larges; large != NULL; large = large->next)
		stats->large_cells++;
}

/*
 * Tells whether cells of size bytes together would be made, as far as the
 * heap's limit goes.  When collect is set and they would not, a collection is
 * asked for.
 */
int
vm_heap_has_room(
	struct vm_heap *heap,
	size_t size,
	int collect)
{
	int allowed;

	/* An allocation is refused by the same answer. */
	allowed = heap_limit_allows(&heap->space, size);
	if (allowed)
		return 1;

	/* The garbage since the last collection may be all that is in the way. */
	if (!collect || heap->space.collecting || heap->space.lent != 0U)
		return 0;

	/* It is collected where the heap may collect now, and asked for where it may not. */
	vm_heap_collect(heap);

	/* It is asked again where the heap collected at once. */
	return heap_limit_allows(&heap->space, size);
}

/*
 * Runs a mode of the self-test of the just-in-time compilers' code memory
 * (vm_jit_selftest): 0 passed, a positive stage that failed, -1 not
 * supported; *detail what the mode counted.
 */
int
vm_heap_jit_selftest(
	struct vm_heap *heap,
	unsigned mode,
	int64_t *detail)
{
	/* The mode, on the heap. */
	return vm_jit_selftest(heap, mode, detail);
}

/* Reports the mode of the just-in-time compilers in effect in the heap (0 the interpreter only). */
uint32_t
vm_heap_jit_mode(
	const struct vm_heap *heap)
{
	/* The mode, which a lasting failure of the code region turns to 0. */
	return heap->jit.mode;
}

/* Makes a heap with sizes that were chosen: 0, or ENOMEM. */
static int
engine_create(
	struct vm_heap **heap,
	const struct heap_config *config)
{
	struct heap_hooks hooks;
	struct vm_heap *made;
	const char *text;
	int error;

	/* The record, all zero. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* What the heap asks the engine. */
	hooks.context = made;
	hooks.roots = engine_roots;
	hooks.due = engine_due;
	hooks.pressure = engine_pressure;
	hooks.may_release = engine_may_release;
	hooks.weak = engine_weak;
	hooks.weak_end = engine_weak_end;

	/* The places of the cells. */
	error = heap_space_create(&made->space, config, &hooks);
	if (error != 0) {
		free(made);
		return ENOMEM;
	}

	/* The engine's own C code holds addresses of cells that move, so that the heap collects between the rounds alone, unless a test asks for more. */
	made->round_only = 1;
	text = getenv("VM_GC_ANYWHERE");
	if (text != NULL && text[0] == '1' && text[1] == '\0')
		made->round_only = 0;

	made->look = getenv("VM_GC_LOOK") != NULL;

	/* The first round begins here. */
	if (made->round_only)
		vm_no_gc_begin(made);

	/* The engine's part; vm_heap_destroy takes it as far as it came. */
	vm_agent_init(&made->own_agent);
	made->agent = &made->own_agent;
	made->agent->look = (unsigned)made->look;
	wb_vector_init(&made->roots, sizeof(struct vm_cell **));
	wb_vector_init(&made->tracers, sizeof(struct vm_tracer_entry));
	wb_vector_init(&made->always, sizeof(struct vm_cell *));
	wb_vector_init(&made->weak, sizeof(struct vm_weak_entry));
	wb_vector_init(&made->later, sizeof(void *));
	vm_jobs_init(made);
	vm_jit_heap_init(made);

	/* What every realm uses. */
	error = engine_fill(made);
	if (error != 0) {
		vm_heap_destroy(made);
		return error;
	}

	/* Succeeded: the heap is ready for its first realm. */
	*heap = made;
	return 0;
}

/* Makes the cells that a heap has from its start: 0, or ENOMEM. */
static int
engine_fill(
	struct vm_heap *heap)
{
	int error;
	unsigned index;

	/* The root shape, so that giving a new object its shape never allocates. */
	error = vm_shape_roots_create(heap);
	if (error != 0)
		return error;

	/* The atoms of the common keys, which the atom table keeps for the heap's life. */
	for (index = 0; index < VM_COMMON_KEY_COUNT; index++) {
		heap->common_keys[index] = vm_atom_from_ascii(heap, engine_common_key_names[index]);
		if (heap->common_keys[index] == NULL)
			return ENOMEM;
	}

	/* Succeeded: the heap has them all. */
	return 0;
}

/* Visits what the engine keeps for all realms; the realms and the program register their own. */
static void
engine_roots(
	struct vm_visitor *visitor,
	void *context)
{
	struct vm_heap *heap;
	unsigned index;

	/* What a copy need not see: the atoms and the compiled sources never move. */
	heap = context;
	if (visitor->phase != HEAP_PHASE_COPY) {
		(void)vm_atom_table_trace(heap, 0, heap->atoms.capacity);
		for (index = 0; index < VM_KEPT_CODE_MAX; index++)
			vm_visit_fixed(visitor, heap->kept_codes[index]);
	}

	/* The microtasks, the realms with rejections waiting, and the incumbent of the callback that runs. */
	vm_jobs_trace(heap);

	/* What is registered in the older ways. */
	heap_bridge_roots(visitor);
}

/* Notes that a collection is wanted, or no longer: the end of the round asks the heap itself. */
static void
engine_due(
	void *context,
	int raise)
{
	/* No running code looks yet. */
	(void)context;
	(void)raise;
}

/* Has the embedder let go of what it keeps to save work: 1 when there is one that may. */
static int
engine_pressure(
	void *context)
{
	struct vm_heap *heap;

	/* Nobody keeps anything. */
	heap = context;
	if (heap->pressure == NULL)
		return 0;

	/* It does not say whether it had anything. */
	heap->pressure(heap->pressure_context);
	return 1;
}

/* Tells whether the place that has the heap look may free fixed cells: the end of a round alone. */
static int
engine_may_release(
	void *context)
{
	const struct vm_heap *heap;

	/* The place says so (engine_turn). */
	heap = context;
	return heap->release;
}

/* Has the cells with weak references of the older kind mark what they hold for what is reached; tells whether that was anything. */
static int
engine_weak(
	struct vm_visitor *visitor,
	void *context)
{
	/* The visitor has the heap. */
	(void)context;
	return heap_bridge_weak(visitor);
}

/* Has them drop the rest. */
static void
engine_weak_end(
	struct vm_visitor *visitor,
	void *context)
{
	/* The visitor has the heap. */
	(void)context;
	heap_bridge_weak_end(visitor);
}

/* Tells whether the heap's thread is between two rounds: no script and no native runs, and nobody has the heap. */
static int
engine_is_between(
	const struct vm_heap *heap)
{
	/* A thread the heap is lent to is within the round of the one that lent it. */
	if (heap->script_depth != 0U ||
	    heap->native_depth != 0U ||
	    heap->space.lent != 0U ||
	    heap->space.collecting ||
	    vm_borrower)
		return 0;

	/* It is. */
	return 1;
}

/* Collects at the end of a round, or within a wait of wait_us, as far as that is due or soon would be. */
static void
engine_turn(
	struct vm_heap *heap,
	int64_t wait_us)
{
	uint64_t before;
	size_t used;

	/* This is the place the engine's own stretch leaves out; one of a caller's holds all the same. */
	if (heap->round_only)
		vm_no_gc_end(heap);

	/* No function runs that holds the address of a fixed cell. */
	heap->release = 1;
	before = heap->space.counts.olds;
	{ extern PORTABLE_THREAD_LOCAL int gcl_idle; gcl_idle = wait_us != 0; heap_turn_end(&heap->space, 1, wait_us); gcl_idle = 0; }

	/* Few of the young cells are in use now, so that a copy here saves one in the next round. */
	used = (size_t)(heap->head.nursery_next - heap->space.young);
	if (heap->space.counts.olds == before && (used > heap->space.config.nursery_bytes / 2U || heap->space.modes.move != 0U))
		vm_heap_callback_end(heap);

	/* The next round begins. */
	heap->release = 0;
	if (heap->round_only)
		vm_no_gc_begin(heap);

	/* The process's sums. */
	engine_count(heap);
	engine_count_collections(heap, wait_us != 0);
}

/* Brings the process's sums of the bytes of the heaps up to what this one has now. */
static void
engine_count(
	struct vm_heap *heap)
{
	size_t used;

	/* The difference to what was added last. */
	used = engine_used(heap);
	wb_stats_add(WB_STAT_JS_LIVE_BYTES, (int64_t)used - (int64_t)heap->stats_live_bytes);
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)used - (int64_t)heap->stats_live_bytes);
	heap->stats_live_bytes = used;
}

/*
 * Adds the collections since the last time to the process's counters, under
 * the names the other heap has: a copy of the young cells is its minor
 * collection, and one of all the cells while the thread waited (idle) held up
 * nothing and is counted apart.
 */
static void
engine_count_collections(
	struct vm_heap *heap,
	int idle)
{
	const struct heap_counts *now;
	const struct heap_counts *before;
	int64_t took;

	/* The copies. */
	now = &heap->space.counts;
	before = &heap->counted;
	if (now->copies != before->copies) {
		wb_stats_add(WB_STAT_JS_GC_MINOR_COUNT, (int64_t)(now->copies - before->copies));
		wb_stats_add(WB_STAT_JS_GC_MINOR_US, (int64_t)((now->copy_time - before->copy_time) / 1000U));
		wb_stats_max(WB_STAT_JS_GC_MINOR_MAX_US, (int64_t)(now->copy_most / 1000U));
	}
	if (now->copied_bytes != before->copied_bytes || now->promoted_bytes != before->promoted_bytes) {
		wb_stats_add(WB_STAT_JS_GC_SURVIVOR_BYTES, (int64_t)(now->copied_bytes - before->copied_bytes));
		wb_stats_add(WB_STAT_JS_GC_PROMOTED_BYTES, (int64_t)(now->promoted_bytes - before->promoted_bytes));
	}

	/* Those of all the cells. */
	if (now->olds != before->olds) {
		took = (int64_t)((now->old_time - before->old_time) / 1000U);
		if (idle) {
			wb_stats_add(WB_STAT_JS_GC_IDLE_COUNT, (int64_t)(now->olds - before->olds));
			wb_stats_add(WB_STAT_JS_GC_IDLE_US, took);
		} else {
			wb_stats_add(WB_STAT_JS_GC_COUNT, (int64_t)(now->olds - before->olds));
			wb_stats_add(WB_STAT_JS_GC_US, took);
			wb_stats_max(WB_STAT_JS_GC_MAX_US, (int64_t)(now->old_most / 1000U));
		}
	}

	/* They are counted, and the longest is that of the next ones. */
	heap->space.counts.copy_most = 0;
	heap->space.counts.old_most = 0;
	heap->counted = heap->space.counts;
}

/* Reports the bytes of the cells there are. */
static size_t
engine_used(
	const struct vm_heap *heap)
{
	size_t young;

	/* The nursery, and the half in use. */
	young = (size_t)(heap->head.nursery_next - heap->space.young);
	young += (size_t)(heap->space.graduate_end - heap->space.graduate[heap->space.graduate_used]);

	/* The others are counted as they are made. */
	return young + heap->space.tenure_used + heap->space.large_used + heap->space.fixed_used;
}

/* Frees the memory that waits for the end of the round, which no running function has the address of any more. */
static void
engine_later_free(
	struct vm_heap *heap)
{
	void **memory;
	size_t index;

	/* Each piece of memory was given up once. */
	memory = heap->later.items;
	for (index = 0; index < heap->later.count; index++)
		free(memory[index]);

	/* Nothing waits. */
	wb_vector_clear(&heap->later);
	heap->later_bytes = 0;
}



/* The callers of scripts that hold nothing a collection moves but in slots (LOOK_PASS: more of them, by names with commas). */
int
m3_passes(
	const char *name)
{
	static const char *const known[] = { "function_call", "function_apply", "function_bound_call", "prelude_call_as", "window_run_source" };
	static struct { const char *name; int passes; } seen[256];
	const char *more, *at;
	size_t index = ((uintptr_t)name >> 2) % 256U, k, n = strlen(name);

	if (seen[index].name == name)
		return seen[index].passes;
	more = getenv("LOOK_PASS");
	seen[index].name = name;
	seen[index].passes = 0;
	for (k = 0; k < sizeof(known) / sizeof(known[0]); k++)
		if (strcmp(name, known[k]) == 0)
			seen[index].passes = 1;
	for (at = more; at != NULL && (at = strstr(at, name)) != NULL; at += n)
		if ((at == more || at[-1] == ',') && (at[n] == ',' || at[n] == 0))
			seen[index].passes = 1;
	return seen[index].passes;
}

/*
 * Tells whether what is below a call holds nothing a collection moves but in slots: the caller is one of the names, and was reached
 * the way it was read for.
 */
int
m3_lets(
	const char *name,
	const struct vm_segment *segment,
	uint32_t calls)
{
	if (!m3_passes(name))
		return 0;

	/* From an op of a script's: no native, and no other function that has it assign. */
	if (strcmp(name, "access_set_receiver") == 0)
		return segment == NULL && calls > 0U;

	/* From the outside: no script below, so no native that waits for this one. */
	if (strcmp(name, "window_run_source") == 0 || strcmp(name, "timer_run") == 0)
		return calls == 0U;

	/* A native that passes the call on. */
	return segment != NULL && segment->native != NULL && m3_is_through(segment->native);
}

static struct { const char *name; uint64_t bytes; uint64_t count; } m3_waits[512];
static void
m3_report(void)
{
	size_t k;

	for (k = 0; k < 512U; k++)
		if (m3_waits[k].name != NULL)
			fprintf(stderr, "LOOKWAIT %.1f MB %llu %s\n", (double)m3_waits[k].bytes / 1e6, (unsigned long long)m3_waits[k].count, m3_waits[k].name);
}
static void
m3_wait(const struct vm_segment_call *call, uint64_t bytes)
{
	static int told;
	const struct vm_segment_call *before;
	size_t k;

	if (!told) { told = 1; if (getenv("LOOK_STAT") != NULL) atexit(m3_report); }
	for (; call != NULL; call = call->outer) {
		if (m3_lets(call->name, call->segment, call->calls))
			continue;
		for (before = call->outer; before != NULL && before->name != call->name; before = before->outer) { }
		if (before != NULL)
			continue;
		for (k = ((uintptr_t)call->name >> 2) % 512U; m3_waits[k].name != NULL && m3_waits[k].name != call->name; k = (k + 1U) % 512U) { }
		m3_waits[k].name = call->name; m3_waits[k].bytes += bytes; m3_waits[k].count++;
	}
}

/* Collects at a place of the interpreter's where no C function but a native that passes a call on is running (for measuring). */
int m3_knob(int which);
int
m3_look(
	struct vm_heap *heap)
{
	struct heap_space *space = &heap->space;
	size_t left;
	int old;

	if (!heap->look || !heap->round_only || space->no_gc != 1U || space->collecting || space->lent != 0U || space->closed != 0U || vm_borrower)
		return 0;
	left = (size_t)(space->young + space->config.nursery_bytes - space->head.nursery_next);
	old = (space->due & (HEAP_DUE_SIZE | HEAP_DUE_FOLLOW)) != 0U || (uint64_t)space->fixed_used + space->tenure_used + space->large_used + space->external_used > space->soft;
	if (m3_knob(2) != 0) {
		uint64_t mid = (uint64_t)space->soft / 4U * (uint64_t)m3_knob(2);

		if (mid > space->limit_next)
			mid = space->limit_next;
		old = (space->due & HEAP_DUE_FOLLOW) != 0U || (uint64_t)space->fixed_used + space->tenure_used + space->large_used + space->external_used > mid;
	}
	if (space->modes.move != 0U) {
		if (++space->move_count < space->modes.move && !old)
			return 0;
		space->move_count = 0;
	} else if (!old && left > space->config.nursery_bytes / 8U) {
		return 0;
	}
	{
		static uint64_t last;
		uint64_t now = (uint64_t)space->fixed_used + space->tenure_used + space->large_used, grown = now > last ? now - last : 0U;
		last = now;
		if (heap->agent->look_blocked != 0U) {
			m3_wait(heap->agent->look_top, grown);
			return 0;
		}
	}
	vm_no_gc_end(heap);
	heap_collect(space, old, 0);
	vm_no_gc_begin(heap);
	return 1;
}
#endif

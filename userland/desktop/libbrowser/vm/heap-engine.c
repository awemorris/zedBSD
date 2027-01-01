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

	/* A realm that its owner has not ended would be left without its record, and no task cover may still be open. */
	assert(heap->realms_owned == 0U);
	if (heap->agent != NULL)
		VM_COVER_CHECK(heap->agent->task_segment.number == 0U);

	/* Releases any pending collection counts this heap still held on its agent. */
	if (heap->body_counted) {
		heap->body_counted = 0;
		if (heap->agent != NULL && heap->agent->body_heaps != 0U)
			heap->agent->body_heaps--;
	}
	if (heap->due_counted) {
		heap->due_counted = 0;
		if (heap->agent != NULL && heap->agent->due_heaps != 0U)
			heap->agent->due_heaps--;
	}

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
 * Asks for a collection of all the cells: fixed cells are freed immediately
 * only when the caller holds a valid cover and nothing above is uncovered;
 * otherwise fixed cells stay until the next covered collection or end of round.
 */
void
vm_heap_collect_covered(
	struct vm_heap *heap,
	struct vm_cover cover)
{
	int release;

	/* A thread the heap is lent to never collects. */
	if (vm_borrower) {
		vm_borrower_slipped();
		return;
	}

	/* The next place that may free everything does it. */
	heap_due_raise(&heap->space, HEAP_DUE_SIZE);
	if (heap->space.collecting || heap->space.lent != 0U || heap->space.no_gc != 0U)
		return;

	/* Dead fixed cells may be freed only with a valid cover and no uncovered activation above. */
	release = 0;
	if (heap->agent != NULL && vm_cover_holds(heap->agent, cover) && heap->agent->uncovered == 0U)
		release = 1;
	heap->release = release;
	heap_collect(&heap->space, 1, release);
	heap->release = 0;
	engine_count(heap);
	engine_count_collections(heap, 0);
}

/*
 * Tells the heap that a callback has ended: it collects the young cells unless
 * none was made since the last time, and the old ones when that is due.
 *
 * The caller comes here at the end of every callback and leaves out none: what
 * is worth a collection is decided in here alone.  Fixed cells are freed only
 * when the caller holds a valid cover and nothing above is uncovered.
 */
void
vm_heap_callback_end(
	struct vm_heap *heap,
	struct vm_cover cover)
{
	uint64_t before;
	int covered;
	int release;

	/* The same condition as for a collection that is asked for by name. */
	release = 0;
	if (heap->agent != NULL) {
		covered = vm_cover_holds(heap->agent, cover);
		if (covered && heap->agent->uncovered == 0U)
			release = 1;
	}

	/* The young cells, and the old ones if that is due. */
	before = heap->space.counts.olds;
	heap->release = release;
	heap_callback_end(&heap->space, release);
	heap->release = 0;

	/* The copies are counted with the round; a collection of the old cells held up this callback, not an idle time. */
	if (heap->space.counts.olds == before)
		return;
	engine_count(heap);
	engine_count_collections(heap, 0);
}

/*
 * Asks for a collection of the old cells at the next place that may free fixed
 * ones: they hold more than their bytes tell.
 */
void
vm_heap_want_collect(
	struct vm_heap *heap)
{
	/* A place that may not free them is no use to the caller. */
	heap_due_raise(&heap->space, HEAP_DUE_BODY);
}

/*
 * Asks for a collection of all the cells without a cover: moving cells are
 * collected now and dead fixed cells stay until the next covered place or
 * end of round.
 */
void
vm_heap_collect(
	struct vm_heap *heap)
{
	/* Never frees fixed cells without a cover from the caller. */
	vm_heap_collect_covered(heap, VM_COVER_NONE);
}

/*
 * Looks at a loop head or function entry when agent->terminate is not 0:
 * ends the task if termination or deadline arrived, otherwise runs an old
 * collection if one is due and allowed, and clears LOOK when nothing remains
 * due for this cover state.
 */
int
vm_loop_look(
	struct vm_heap *heap)
{
	struct vm_agent *agent;
	uint32_t expected;
	int release;
	int wanted;
	int status;

	/* A termination request or passed deadline always wins. */
	status = vm_termination_poll(heap);
	if (status != 0)
		return status;

	/* While collection is forbidden, leave LOOK set so the next eligible point runs it. */
	if (heap->space.collecting || heap->space.lent != 0U || heap->space.no_gc != 0U)
		return 0;

	/* Fixed cells may be freed only when every C activation on the stack is covered. */
	agent = heap->agent;
	release = 0;
	if (agent->uncovered == 0U)
		release = 1;

	/* Counts the safe place for the mode that frees fixed cells often. */
	if (release)
		heap_place_count(&heap->space);

	/* Collects when an eligible reason is pending. */
	wanted = heap_due_look(&heap->space, release);
	if (wanted) {
		heap_collect(&heap->space, 1, release);
		engine_count(heap);
		engine_count_collections(heap, 0);
	}

	/* Clears LOOK unless another eligible reason or another heap's pending work remains. */
	if (!heap_due_look(&heap->space, release) && agent->due_heaps == 0U && !(agent->uncovered == 0U && agent->body_heaps != 0U)) {
		expected = VM_AGENT_LOOK;
		(void)portable_atomic_compare_exchange(&agent->terminate, &expected, 0U, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);
	}

	/* Succeeded: the script goes on. */
	return 0;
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

	/* A job that ended without a checkpoint keeps nothing any more either. */
	vm_kept_clear(heap);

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
	stats->live_cells = stats->live_bytes / 64U;
	stats->collections = (size_t)(heap->space.counts.olds + heap->space.counts.copies);
	stats->old_collections = (size_t)heap->space.counts.olds;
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

	/* The engine's part; vm_heap_destroy takes it as far as it came. */
	vm_agent_init(&made->own_agent);
	made->agent = &made->own_agent;
	made->space.verify_deadline = &made->agent->deadline_ns;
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
	unsigned index;
	int error;

	/* The root shapes, so that giving a new object its shape never allocates. */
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

/* Notes that a collection is wanted, or no longer, and signals the agent's loop look word. */
static void
engine_due(
	void *context,
	int raise)
{
	struct vm_heap *heap;
	uint32_t expected;
	int has_body;
	int has_other;

	/* Tracks whether this heap holds pending fixed-body or general collection reasons for its agent. */
	heap = context;
	if (heap->agent == NULL)
		return;
	has_body = (heap->space.due & HEAP_DUE_BODY) != 0U;
	if (has_body && !heap->body_counted) {
		heap->body_counted = 1;
		heap->agent->body_heaps++;
	} else if (!has_body && heap->body_counted) {
		heap->body_counted = 0;
		if (heap->agent->body_heaps != 0U)
			heap->agent->body_heaps--;
	}
	has_other = (heap->space.due & ~(uint32_t)HEAP_DUE_BODY) != 0U;
	if (has_other && !heap->due_counted) {
		heap->due_counted = 1;
		heap->agent->due_heaps++;
	} else if (!has_other && heap->due_counted) {
		heap->due_counted = 0;
		if (heap->agent->due_heaps != 0U)
			heap->agent->due_heaps--;
	}

	/* Only a raise asks running code to look; deferred bodies alone wait until uncovered drops to zero. */
	if (!raise)
		return;
	if (heap->space.due == HEAP_DUE_BODY && heap->agent->uncovered != 0U)
		return;

	/* Raises LOOK only from 0, so a termination request or deadline is never overwritten. */
	expected = 0U;
	(void)portable_atomic_compare_exchange(&heap->agent->terminate, &expected, VM_AGENT_LOOK, 0, PORTABLE_RELAXED,
	    PORTABLE_RELAXED);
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

/* Tells whether the next place that looks may free fixed cells: end of round, or a covered running script. */
static int
engine_may_release(
	void *context)
{
	const struct vm_heap *heap;

	/* Either the round-end turn says so, or a script runs with every activation above covered. */
	heap = context;
	if (heap->release)
		return 1;
	if (heap->script_depth != 0U && heap->agent != NULL && heap->agent->uncovered == 0U)
		return 1;
	return 0;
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

/* Has the shapes and the inline caches drop the dead shapes, and the cells with weak references the rest of what they hold. */
static void
engine_weak_end(
	struct vm_visitor *visitor,
	void *context)
{
	struct vm_heap *heap;

	/* All that lives is marked by now, and no cell was freed yet. */
	heap = context;
	vm_shapes_prune(heap);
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

	/* No function runs that holds the address of a fixed cell. */
	heap->release = 1;
	before = heap->space.counts.olds;
	heap_turn_end(&heap->space, 1, wait_us);

	/* Few of the young cells are in use now, so that a copy here saves one in the next round. */
	used = (size_t)(heap->head.nursery_next - heap->space.young);
	if (heap->space.counts.olds == before && (used > heap->space.config.nursery_bytes / 2U || heap->space.modes.move != 0U))
		heap_young_collect(&heap->space);

	/* The next round begins. */
	heap->release = 0;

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

#endif

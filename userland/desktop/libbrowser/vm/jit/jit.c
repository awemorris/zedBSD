/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The configuration of the just-in-time compilers, the heap's part of them,
 * the code units' budgets and the place they run out at (vm_jit_hot), and the
 * heap's counts that go to the process's counters.
 *
 * The configuration is read once in the process from the environment and
 * copied into each heap when the heap is made, so a change to the environment
 * later has no effect (as with BROWSER_JS_LAZY).  A value that is not what its
 * name takes is ignored and one out of its range is brought to the nearer
 * end; nothing is written about either.
 */

#include "vm/jit/feedback.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/jit/opt.h"
#include "vm/jit/typed.h"
#include "vm/jit/masm.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "base/os-system.h"
#include "base/stats.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The defaults of the environment's values.  Most functions of a page run a
 * few times only, and their code would cost more memory and time than it
 * saves, so a function is compiled at its hundredth call.  A loop's
 * iterations count for more than their share of it: one call that stays in a
 * loop is compiled after about 800 of them.
 */
#define JIT_DEFAULT_BASELINE		100U
#define JIT_DEFAULT_OPT			1000U
#define JIT_DEFAULT_LOOP_WEIGHT		8U
#define JIT_DEFAULT_MAX_WORDS		20000U
#define JIT_DEFAULT_OPT_MAX_WORDS	4000U
#define JIT_DEFAULT_VERSIONS		2U
#define JIT_DEFAULT_DEOPT_MAX		8U
#define JIT_DEFAULT_SEAL_BYTES		16384U
#define JIT_DEFAULT_SEAL_MS		50U
#define JIT_DEFAULT_FLUSH_GAP_MS	1000U

/*
 * The default of the words of WebAssembly's units one task compiles: about
 * 3 ms of compile, so that a large module getting hot does not stretch one
 * turn of a page; the units past it are compiled in later tasks.
 */
#define JIT_DEFAULT_WASM_TASK_WORDS	30000U

/*
 * The default of the share of the code memory WebAssembly's units may take, in
 * percent: a large module's code would otherwise fill the region and throw
 * JavaScript's out again and again.
 */
#define JIT_DEFAULT_WASM_SHARE		50U

/* The default code memory of a machine with more than JIT_SMALL_MEMORY of physical memory (or that does not tell), and of one with less. */
#define JIT_CODE_MAX_LARGE		((size_t)16U * 1024U * 1024U)
#define JIT_CODE_MAX_SMALL		((size_t)8U * 1024U * 1024U)
#define JIT_SMALL_MEMORY		((uint64_t)2U * 1024U * 1024U * 1024U)

/* The range of BROWSER_JIT_CODE_MAX: one chunk of 4 KiB pages to 1 GiB. */
#define JIT_CODE_MAX_LOW		((uint64_t)256U * 1024U)
#define JIT_CODE_MAX_HIGH		((uint64_t)1024U * 1024U * 1024U)

/* The upper ends of the other ranges. */
#define JIT_WORDS_MAX			(1U << 24)	/* BROWSER_JIT_MAX_WORDS, BROWSER_JIT_WASM_TASK_WORDS */
#define JIT_VERSIONS_MAX		16U		/* BROWSER_JIT_VERSIONS */
#define JIT_DEOPT_LIMIT			(1U << 16)	/* BROWSER_JIT_DEOPT_MAX */
#define JIT_GAP_MS_MAX			(1U << 20)	/* BROWSER_JIT_FLUSH_GAP_MS */
#define JIT_PERCENT			100U		/* BROWSER_JIT_WASM_SHARE */

/* The choices of the switches (their values are 0 to the count less one). */
#define JIT_MODES			3U
#define JIT_IR_MODES			3U
#define JIT_SWITCH			2U
#define JIT_FAILS			9U
#define JIT_ASSUMES			3U

/* Every typed operation's bit (BROWSER_JIT_OPT_C=all). */
#define JIT_OPERATIONS_ALL		(UINT64_MAX >> (64U - VM_JIT_TYPED_COUNT))

/* The nanoseconds of a millisecond. */
#define JIT_NS_PER_MS			1000000U

/* The calls and the loop weights of the measurement's points (VM_JIT_MEASURE_CALLS_COUNT, VM_JIT_MEASURE_WEIGHTS_COUNT). */
static const uint64_t jit_measure_calls[VM_JIT_MEASURE_CALLS_COUNT] = { 2U, 8U, 32U, 128U, 1024U };
static const uint64_t jit_measure_weights[VM_JIT_MEASURE_WEIGHTS_COUNT] = { 10U, 100U, 1000U };

/* The macro assembler's entry keeps the engine's tag of the int32 values in a register. */
_Static_assert(VM_MASM_TAG_VALUE == VM_VALUE_INT32_TAG, "the macro assembler's tag is the int32 values' tag");

/* The counters of the measurement's points follow one another in the order of the points. */
_Static_assert(WB_STAT_JS_JIT_M_HOT_N1024K1000_COUNT - WB_STAT_JS_JIT_M_HOT_N2K10_COUNT + 1 == VM_JIT_MEASURE_POINTS,
	       "a counter for each point of the measurement, in its order");

/* The process's configuration, made once (vm_jit_config_process). */
static struct vm_jit_config jit_process_config;
static struct wb_once jit_process_once = WB_ONCE_INIT;

/* The number of the next heap (heap->jit.number). */
static uint32_t jit_heap_next;

static void jit_process_make(void *argument);
static const char *jit_getenv(const char *name, void *context);
static int jit_parse_number(const char *text, const char **end, uint64_t *number);
static void jit_parse_choice(const char *text, uint32_t count, uint32_t *field);
static void jit_parse_range(const char *text, uint32_t low, uint32_t high, uint32_t *field);
static void jit_parse_pair(const char *text, uint32_t low, uint32_t high, uint32_t *first, uint32_t *second);
static void jit_parse_size(const char *text, size_t *field);
static void jit_parse_dump(const char *text, char *field);
static void jit_parse_operations(const char *text, uint64_t *operations);
static uint32_t jit_clamp(uint64_t number, uint32_t low, uint32_t high);
static void jit_heap_configure(struct vm_jit_heap *jit, const struct vm_jit_config *config);
static int32_t jit_initial_budget(const struct vm_jit_heap *jit);
static void jit_stats_add(enum wb_stat stat, uint64_t count);
static struct vm_jit_measure *jit_measure_of(struct vm_heap *heap, struct vm_code *code);
static uint32_t jit_measure_traits(const struct vm_jit_config *config, const struct vm_code *code);
static void jit_measure_reach(const struct vm_jit_config *config, struct vm_jit_measure *measure);

/*
 * Tells whether this build can run machine code from code memory: x86_64 on
 * zedBSD, Linux (not Android) and Windows, and riscv64 and arm64 on zedBSD,
 * where the system layer can give that memory.  It does not tell that the
 * compilers write code here, which is vm_masm_supported's answer.
 */
int
vm_jit_supported(void)
{
	int machine;
	int memory;

#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC) && \
    (defined(__ZEDBSD__) || (defined(__linux__) && !defined(__ANDROID__)) || defined(_WIN32))
	/* x86_64 on a system whose code memory the layer knows. */
	machine = 1;
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64 && defined(__ZEDBSD__)
	/* riscv64 on zedBSD. */
	machine = 1;
#elif defined(__aarch64__) && defined(__ZEDBSD__)
	/* arm64 on zedBSD. */
	machine = 1;
#else
	/* Any other: the interpreter only. */
	machine = 0;
#endif

	/* A machine and system whose code memory is not known. */
	if (machine == 0)
		return 0;

	/* The system layer has no memory that may be made executable. */
	memory = wb_os_code_supported();
	if (memory == 0)
		return 0;

	/* Succeeded: machine code can run from code memory here. */
	return 1;
}

/*
 * Fills a configuration with the defaults of the environment's values.
 *
 * The code memory is the larger default; vm_jit_config_process chooses the
 * smaller one on a machine with little memory.
 */
void
vm_jit_config_default(
	struct vm_jit_config *config)
{
	/* No switch on, no directory to dump into. */
	memset(config, 0, sizeof(*config));

	/* When the compilers look at a unit. */
	config->mode = VM_JIT_MODE_DEFAULT;
	config->baseline_calls = JIT_DEFAULT_BASELINE;
	config->opt_calls = JIT_DEFAULT_OPT;
	config->loop_weight = JIT_DEFAULT_LOOP_WEIGHT;

	/* What they take, and how far the optimizing one goes. */
	config->max_words = JIT_DEFAULT_MAX_WORDS;
	config->opt_max_words = JIT_DEFAULT_OPT_MAX_WORDS;
	config->versions = JIT_DEFAULT_VERSIONS;
	config->deopt_max = JIT_DEFAULT_DEOPT_MAX;

	/* The code memory and how it is sealed and flushed. */
	config->code_max = JIT_CODE_MAX_LARGE;
	config->seal_bytes = JIT_DEFAULT_SEAL_BYTES;
	config->seal_ms = JIT_DEFAULT_SEAL_MS;
	config->flush_gap_ms = JIT_DEFAULT_FLUSH_GAP_MS;
	config->seal_misses = VM_JIT_SEAL_MISSES;
	config->region_fail = VM_JIT_FAIL_NONE;

	/* What WebAssembly's units may take. */
	config->wasm_task_words = JIT_DEFAULT_WASM_TASK_WORDS;
	config->wasm_share = JIT_DEFAULT_WASM_SHARE;
}

/*
 * Lays the environment's values over a configuration.
 *
 * lookup gives the value of a name (NULL when it is not set).  A value that
 * is not of its name's form leaves its item as it was; a number out of its
 * range is brought to the nearer end.
 */
void
vm_jit_config_parse(
	struct vm_jit_config *config,
	const char *(*lookup)(const char *name, void *context),
	void *context)
{
	const char *value;

	/* The mode: 0, 1 or 2. */
	value = lookup("BROWSER_JIT", context);
	jit_parse_choice(value, JIT_MODES, &config->mode);

	/* The calls before the baseline compiler and before the optimizing one. */
	value = lookup("BROWSER_JIT_BASELINE", context);
	jit_parse_range(value, 1U, VM_JIT_CALLS_MAX, &config->baseline_calls);
	value = lookup("BROWSER_JIT_OPT", context);
	jit_parse_range(value, 1U, VM_JIT_CALLS_MAX, &config->opt_calls);

	/* The loop heads that count as one call. */
	value = lookup("BROWSER_JIT_LOOP_WEIGHT", context);
	jit_parse_range(value, 1U, VM_JIT_WEIGHT_MAX, &config->loop_weight);

	/* The largest units the compilers take: the baseline one's, and the optimizing one's after a comma. */
	value = lookup("BROWSER_JIT_MAX_WORDS", context);
	jit_parse_pair(value, 1U, JIT_WORDS_MAX, &config->max_words, &config->opt_max_words);

	/* The versions of a unit and the exits before it is not optimized again. */
	value = lookup("BROWSER_JIT_VERSIONS", context);
	jit_parse_range(value, 1U, JIT_VERSIONS_MAX, &config->versions);
	value = lookup("BROWSER_JIT_DEOPT_MAX", context);
	jit_parse_range(value, 1U, JIT_DEOPT_LIMIT, &config->deopt_max);

	/* The code memory, in bytes, kibibytes (K) or mebibytes (M). */
	value = lookup("BROWSER_JIT_CODE_MAX", context);
	jit_parse_size(value, &config->code_max);

	/* The switches of the tests and the tools. */
	value = lookup("BROWSER_JIT_EAGER", context);
	jit_parse_choice(value, JIT_SWITCH, &config->eager);
	value = lookup("BROWSER_JIT_STRESS_EXIT", context);
	jit_parse_pair(value, 0U, UINT32_MAX, &config->stress_exit, &config->stress_seed);
	value = lookup("BROWSER_JIT_VERIFY_IR", context);
	jit_parse_choice(value, JIT_SWITCH, &config->verify_ir);
	value = lookup("BROWSER_JIT_OPT_ASSUME", context);
	jit_parse_choice(value, JIT_ASSUMES, &config->opt_assume);
	value = lookup("BROWSER_JIT_IR_ONLY", context);
	jit_parse_choice(value, JIT_IR_MODES, &config->ir_only);
	value = lookup("BROWSER_JIT_WASM", context);
	jit_parse_choice(value, JIT_SWITCH, &config->wasm);
	value = lookup("BROWSER_JIT_WASM_TASK_WORDS", context);
	jit_parse_range(value, 0U, JIT_WORDS_MAX, &config->wasm_task_words);
	value = lookup("BROWSER_JIT_WASM_SHARE", context);
	jit_parse_range(value, 1U, JIT_PERCENT, &config->wasm_share);
	value = lookup("BROWSER_JIT_DUMP", context);
	jit_parse_dump(value, config->dump);
	value = lookup("BROWSER_JIT_MEASURE", context);
	jit_parse_choice(value, JIT_SWITCH, &config->measure);
	value = lookup("BROWSER_JIT_STEP_HIST", context);
	jit_parse_choice(value, JIT_SWITCH, &config->step_hist);
	value = lookup("BROWSER_JIT_TIME", context);
	jit_parse_choice(value, JIT_SWITCH, &config->time);
	value = lookup("BROWSER_JIT_CALL_FAR", context);
	jit_parse_choice(value, JIT_SWITCH, &config->call_far);
	value = lookup("BROWSER_JIT_OPT_C", context);
	jit_parse_operations(value, &config->opt_c);

	/* When written code is sealed, and how often a full region is flushed. */
	value = lookup("BROWSER_JIT_SEAL_BYTES", context);
	jit_parse_range(value, 0U, UINT32_MAX, &config->seal_bytes);
	value = lookup("BROWSER_JIT_SEAL_MS", context);
	jit_parse_range(value, 0U, UINT32_MAX, &config->seal_ms);
	value = lookup("BROWSER_JIT_FLUSH_GAP_MS", context);
	jit_parse_range(value, 0U, JIT_GAP_MS_MAX, &config->flush_gap_ms);
	value = lookup("BROWSER_JIT_SEAL_MISSES", context);
	jit_parse_range(value, 1U, VM_JIT_CALLS_MAX, &config->seal_misses);

	/* The failure a region's test asks for. */
	value = lookup("BROWSER_JIT_REGION_FAIL", context);
	jit_parse_choice(value, JIT_FAILS, &config->region_fail);
}

/*
 * Gives the process's configuration: the defaults, the code memory chosen by
 * the machine's memory, and the environment's values over them, made once.
 */
const struct vm_jit_config *
vm_jit_config_process(void)
{
	/* Made by the first caller; every other one waits for it. */
	wb_once_run(&jit_process_once, jit_process_make, NULL);

	/* Succeeded: the configuration. */
	return &jit_process_config;
}

/*
 * Makes an empty code region of a limit: no reservation, generation 1.
 *
 * The page size is not read here: the first put reads it.
 */
void
vm_jit_region_init(
	struct vm_jit_region *region,
	size_t limit,
	uint32_t flush_gap_ms,
	uint32_t fail_test)
{
	/* Nothing reserved, committed, written or failed. */
	memset(region, 0, sizeof(*region));

	/* The limit, the gap between flushes and the failure of the tests. */
	region->limit = limit;
	region->flush_gap_ns = (uint64_t)flush_gap_ms * JIT_NS_PER_MS;
	region->fail_test = fail_test;

	/* The first generation (0 means none). */
	region->generation = 1;
}

/*
 * Gives a new heap its part of the compilers: the process's configuration,
 * the mode in effect, the budgets and the code region.
 *
 * With the compilers on, it reserves the region's address space at once
 * (vm_jit_prepare): later, the heap's own memory may have taken the addresses
 * near the engine's code.  A reservation commits nothing (on Windows, the
 * first page of the table of the units' unwind data), and its failure is the
 * region's (it does not fail the heap).  With the compilers off it
 * allocates nothing and calls no system function.
 */
void
vm_jit_heap_init(
	struct vm_heap *heap)
{
	const struct vm_jit_config *config;

	/* The process's configuration. */
	config = vm_jit_config_process();

	/* No code unit, no miss, no time read yet. */
	heap->jit.codes = NULL;
	heap->jit.unsealed_misses = 0;
	heap->jit.clock_task = 0;
	heap->jit.clock_ns = 0;
	heap->jit.number = portable_atomic_fetch_add(&jit_heap_next, 1U, PORTABLE_RELAXED);
	heap->jit.step_hist = NULL;
	heap->jit.inside_hist = NULL;
	memset(&heap->jit.counts, 0, sizeof(heap->jit.counts));
	heap->jit.region.base = NULL;

	/* The configuration and what follows from it. */
	jit_heap_configure(&heap->jit, config);

	/* The region's addresses now, near the engine's code. */
	if (heap->jit.mode != VM_JIT_MODE_OFF)
		(void)vm_jit_prepare(heap);
}

/*
 * Gives a heap a configuration of its own, for the tests and the tools.
 *
 * Called before the heap's first code unit is made: a unit made before keeps
 * the budget it was given.  A reservation no code went into is given back,
 * and the code region is made again from the configuration unless code went
 * into it.  A heap left with the compilers on does not reserve again here:
 * the next install does (vm_jit_prepare).
 */
void
vm_jit_heap_set_config(
	struct vm_heap *heap,
	const struct vm_jit_config *config)
{
	/* A reservation no code used goes: the new configuration's limit is for the next one. */
	vm_jit_region_release_unused(&heap->jit.region);

	/* The configuration and what follows from it. */
	jit_heap_configure(&heap->jit, config);
}

/*
 * Lets go of a heap's part of the compilers when the heap is destroyed,
 * after every cell was finalized: its code region goes back to the system
 * and its counts go to the process's.
 *
 * The region goes even when its pages could not be decommitted first (the
 * release of the reservation takes their commit charge with it), so every
 * committed byte leaves the process's counter; the failed decommit is
 * counted.  A heap destroyed before vm_jit_heap_init (all zero) has nothing
 * to let go.
 */
void
vm_jit_heap_release(
	struct vm_heap *heap)
{
	struct vm_jit_region *region;
	size_t committed;
	int error;

	/* The code region, forced back to the system. */
	region = &heap->jit.region;
	if (region->base != NULL) {
		committed = region->committed;
		error = vm_jit_region_release(region, 1, 0);

		/* Every committed byte went with the reservation. */
		if (committed != 0)
			wb_stats_add(WB_STAT_JS_JIT_CODE_BYTES, -(int64_t)committed);

		/* A decommit that failed first is a failure of the system all the same. */
		if (error != 0) {
			heap->jit.counts.fails++;
			heap->jit.counts.dirty = 1;
		}
	}

	/* What the heap counted since its last exit, and the exits to the step by instruction. */
	vm_jit_flush_stats(heap);
	vm_jit_observe_release(heap);
}

/*
 * Gives a new code unit its budget.  Called by every maker of a code unit's
 * cell, right after the cell is allocated.
 */
void
vm_jit_code_init(
	struct vm_heap *heap,
	struct vm_code *code)
{
	/* The heap's budget of a new unit. */
	code->jit_budget = heap->jit.initial_budget;
}

/*
 * Frees a dead code unit's state of the compilers.  Called by the unit's
 * finalize, which may run long after the unit died: it touches no other cell
 * and nothing of the thread, and only frees and updates the heap's fields.
 */
void
vm_jit_code_free(
	struct vm_heap *heap,
	struct vm_code *code)
{
	struct vm_jit_code *state;

	/* A unit the compilers never looked at has nothing. */
	state = code->jit;
	if (state == NULL)
		return;

	/* Its machine code of the region's generation is dead code now. */
	if (state->generation != 0U && state->generation == heap->jit.region.generation)
		heap->jit.region.dead += state->code_bytes;

	/* Off the heap's list. */
	if (state->prev != NULL)
		state->prev->next = state->next;
	else
		heap->jit.codes = state->next;
	if (state->next != NULL)
		state->next->prev = state->prev;

	/* What it owns, then the state itself: the type feedback lives as long as the state does, which a flush does not end. */
	free(state->measure);
	vm_jit_opt_versions_free(state->versions);
	vm_jit_baseline_free(state->baseline);
	vm_jit_feedback_free(state->feedback);
	vm_jit_ir_dead_free(state->dead);
	free(state);
	code->jit = NULL;
}

/*
 * Gives a code unit's state of the compilers, made and put on the heap's list
 * the first time: NULL when there is no memory for it.
 */
struct vm_jit_code *
vm_jit_code_get(
	struct vm_heap *heap,
	struct vm_code *code)
{
	struct vm_jit_code *state;

	/* Made before. */
	if (code->jit != NULL)
		return code->jit;

	/* A state of no machine code. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return NULL;
	state->tier = VM_JIT_TIER_NONE;

	/* The newest on the heap's list. */
	state->next = heap->jit.codes;
	if (heap->jit.codes != NULL)
		heap->jit.codes->prev = state;
	heap->jit.codes = state;
	code->jit = state;
	return state;
}

/*
 * Decides what a code unit whose budget ran out does: at a function's entry
 * (VM_JIT_HOT_CALL) or at a loop's head (VM_JIT_HOT_LOOP, with the loop
 * hint's offset in pc, which the caller also wrote into its run).
 *
 * Sets the unit's next budget and returns VM_JIT_HOT_GO_ON to run on as if
 * nothing happened, or VM_JIT_HOT_REDISPATCH when the run is to go on where
 * its pc now says.  It makes no cell (so it never collects), never flushes
 * the code region and never fails: a failure inside stays inside.
 */
int
vm_jit_hot(
	struct vm_realm *realm,
	struct vm_code *code,
	unsigned why,
	uint32_t pc)
{
	struct vm_jit_heap *jit;
	struct vm_jit_measure *measure;
	int result;

	/* The heap's part. */
	jit = &realm->heap->jit;

	/* The measurement counts every entry and loop head, and the points they make the unit reach. */
	if (jit->config.measure != 0U) {
		measure = jit_measure_of(realm->heap, code);
		if (measure != NULL) {
			if (why == VM_JIT_HOT_CALL)
				measure->calls++;
			else
				measure->loops++;
			jit_measure_reach(&jit->config, measure);
		}
		code->jit_budget = 0;
		return VM_JIT_HOT_GO_ON;
	}

	/* The modes of the intermediate code alone, which set the unit's budget themselves. */
	if (jit->config.ir_only != 0U) {
		vm_jit_ir_hot(realm, code, why, pc);
		return VM_JIT_HOT_GO_ON;
	}

	/* A unit for the compilers. */
	if (jit->mode != VM_JIT_MODE_OFF) {
		result = vm_jit_baseline_hot(realm, code, why, pc);
		return result;
	}

	/* No compiler: the budget goes out of reach. */
	code->jit_budget = INT32_MAX;
	return VM_JIT_HOT_GO_ON;
}

/*
 * Decides what a unit of WebAssembly's whose budget ran out does, with the
 * run in a frame of it: the same as vm_jit_hot, which compiles it with the
 * frame's instance at hand.  Returns what vm_jit_hot returns.
 */
int
vm_jit_raw_hot(
	struct interpreter *run,
	unsigned why,
	uint32_t pc)
{
	struct vm_jit_heap *jit;
	struct vm_function *function;
	int result;

	/* The instance of the running frame's function, for the compile alone. */
	jit = &run->realm->heap->jit;
	function = vm_function_of(run->realm->stack[run->base + FRAME_FUNCTION]);
	jit->raw_instance = (const struct vm_raw_instance *)(const void *)vm_value_as_cell(function->data);

	/* What a unit whose budget ran out does. */
	result = vm_jit_hot(run->realm, run->code, why, pc);
	jit->raw_instance = NULL;

	/* Succeeded: the answer to the loop. */
	return result;
}

/*
 * Counts the instructions a code unit ran between two places the
 * measurement divides its run at: to the unit, and to the heap's counts of
 * all instructions, of Wasm's, of those after each point the unit reached,
 * and of those the compilers configured would have run.
 */
void
vm_jit_measure_segment(
	struct vm_heap *heap,
	struct vm_code *code,
	uint64_t count)
{
	struct vm_jit_heap *jit;
	struct vm_jit_measure *measure;
	unsigned point;

	/* An empty segment counts nothing. */
	if (count == 0U)
		return;

	/* The unit's record; without one the instructions are lost. */
	jit = &heap->jit;
	measure = jit_measure_of(heap, code);
	if (measure == NULL) {
		jit->counts.m_lost += count;
		jit->counts.dirty = 1;
		return;
	}

	/* Every instruction, and Wasm's. */
	measure->insns += count;
	jit->counts.m_insns += count;
	if ((measure->traits & VM_JIT_TRAIT_RAW) != 0U)
		jit->counts.m_raw += count;

	/* The ones after each point the unit reached. */
	for (point = 0; point < VM_JIT_MEASURE_POINTS; point++) {
		if ((measure->reached & (1U << point)) != 0U)
			jit->counts.m_hot[point] += count;
	}

	/* The ones the baseline compiler and the optimizing one would have run. */
	if ((measure->reached & (1U << VM_JIT_MEASURE_BASE_BIT)) != 0U &&
	    (measure->traits & VM_JIT_TRAIT_BASE) != 0U)
		jit->counts.m_base += count;
	if ((measure->reached & (1U << VM_JIT_MEASURE_OPT_BIT)) != 0U &&
	    (measure->traits & VM_JIT_TRAIT_OPT) != 0U)
		jit->counts.m_opt += count;
	jit->counts.dirty = 1;
}

/*
 * Adds what a heap counted since the last time to the process's counters,
 * and starts the heap's counts again from zero.
 */
void
vm_jit_flush_stats(
	struct vm_heap *heap)
{
	struct vm_jit_counts *counts;
	unsigned index;

	/* A script entered from another's native leaves the counts to the outermost one's end: a native may enter one many times. */
	if (heap->script_depth != 0U)
		return;

	/* Nothing was added since the last time (machine code counts its links without marking dirty). */
	counts = &heap->jit.counts;
	if (counts->dirty == 0 && counts->opt_link == 0U)
		return;

	/* The compilers and the code region. */
	jit_stats_add(WB_STAT_JS_JIT_HOT_COUNT, counts->hot);
	jit_stats_add(WB_STAT_JS_JIT_SEAL_COUNT, counts->seals);
	jit_stats_add(WB_STAT_JS_JIT_SEAL_WASTE_BYTES, counts->seal_waste);
	jit_stats_add(WB_STAT_JS_JIT_FLUSH_COUNT, counts->flushes);
	jit_stats_add(WB_STAT_JS_JIT_FAIL_COUNT, counts->fails);

	/* The measurement's instructions, by kind. */
	jit_stats_add(WB_STAT_JS_JIT_M_INSNS_COUNT, counts->m_insns);
	jit_stats_add(WB_STAT_JS_JIT_M_RAW_COUNT, counts->m_raw);

	/* The instructions run after each of its points. */
	for (index = 0; index < VM_JIT_MEASURE_POINTS; index++)
		jit_stats_add((enum wb_stat)(WB_STAT_JS_JIT_M_HOT_N2K10_COUNT + index), counts->m_hot[index]);

	/* The ones the compilers would have run, the units and what could not be counted. */
	jit_stats_add(WB_STAT_JS_JIT_M_BASE_COUNT, counts->m_base);
	jit_stats_add(WB_STAT_JS_JIT_M_OPT_COUNT, counts->m_opt);
	jit_stats_add(WB_STAT_JS_JIT_M_CODES_COUNT, counts->m_codes);
	jit_stats_add(WB_STAT_JS_JIT_M_LOST_COUNT, counts->m_lost);

	/* The machine code's runs, the loops' heads that went into their versions by themselves among the entries. */
	jit_stats_add(WB_STAT_JS_JIT_ENTER_COUNT, counts->enter + counts->opt_link);
	jit_stats_add(WB_STAT_JS_JIT_STEP_COUNT, counts->steps);
	jit_stats_add(WB_STAT_JS_JIT_OSR_COUNT, counts->osr);
	jit_stats_add(WB_STAT_JS_JIT_UNSEALED_COUNT, counts->unsealed);
	jit_stats_add(WB_STAT_JS_JIT_BAD_ENTRY_COUNT, counts->bad_entry);

	/* The baseline compiler. */
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_COUNT, counts->baseline);
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_FAIL_COUNT, counts->bl_fail);
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_RETRY_COUNT, counts->bl_retry);
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_WORDS_COUNT, counts->bl_words);
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_BYTES, counts->bl_bytes);
	jit_stats_add(WB_STAT_JS_JIT_BASELINE_NS, counts->bl_ns);

	/* Where the region and its calls went. */
	jit_stats_add(WB_STAT_JS_JIT_REGION_NEAR_COUNT, counts->region_near);
	jit_stats_add(WB_STAT_JS_JIT_REGION_FAR_COUNT, counts->region_far);
	jit_stats_add(WB_STAT_JS_JIT_CALL_NEAR_COUNT, counts->call_near);
	jit_stats_add(WB_STAT_JS_JIT_CALL_FAR_COUNT, counts->call_far);
	jit_stats_add(WB_STAT_JS_JIT_RELAY_NEAR_COUNT, counts->relay_near);
	jit_stats_add(WB_STAT_JS_JIT_RELAY_FAR_COUNT, counts->relay_far);

	/* The intermediate code alone. */
	jit_stats_add(WB_STAT_JS_JIT_IR_UNIT_COUNT, counts->ir_unit);
	jit_stats_add(WB_STAT_JS_JIT_IR_GRAPH_COUNT, counts->ir_graph);
	jit_stats_add(WB_STAT_JS_JIT_IR_REFUSED_COUNT, counts->ir_refused);
	jit_stats_add(WB_STAT_JS_JIT_IR_FAIL_COUNT, counts->ir_fail);
	jit_stats_add(WB_STAT_JS_JIT_IR_VIOLATION_COUNT, counts->ir_violation);
	jit_stats_add(WB_STAT_JS_JIT_IR_NODE_COUNT, counts->ir_node);
	jit_stats_add(WB_STAT_JS_JIT_IR_PHI_COUNT, counts->ir_phi);
	jit_stats_add(WB_STAT_JS_JIT_IR_ENTRY_COUNT, counts->ir_entry);
	jit_stats_add(WB_STAT_JS_JIT_IR_SPAN_COUNT, counts->ir_span);
	jit_stats_add(WB_STAT_JS_JIT_IR_UNWALKED_COUNT, counts->ir_unwalked);
	jit_stats_add(WB_STAT_JS_JIT_IR_UNWALKED_GRAPH_COUNT, counts->ir_unwalked_graph);
	jit_stats_add(WB_STAT_JS_JIT_IR_POISON_COUNT, counts->ir_poison);
	jit_stats_add(WB_STAT_JS_JIT_IR_POISON_MISS_COUNT, counts->ir_poison_miss);
	jit_stats_add(WB_STAT_JS_JIT_IR_NS, counts->ir_ns);

	/* The optimizing compiler's versions. */
	jit_stats_add(WB_STAT_JS_JIT_OPT_LOOKS_COUNT, counts->opt_looks);
	jit_stats_add(WB_STAT_JS_JIT_OPT_VERSION_COUNT, counts->opt_version);
	jit_stats_add(WB_STAT_JS_JIT_OPT_VERSION_STRESS_COUNT, counts->opt_version_stress);
	jit_stats_add(WB_STAT_JS_JIT_OPT_OP_DIRECT_COUNT, counts->opt_op_direct);
	jit_stats_add(WB_STAT_JS_JIT_OPT_OP_CALL_COUNT, counts->opt_op_call);
	jit_stats_add(WB_STAT_JS_JIT_OPT_ENTER_COUNT, counts->opt_enter + counts->opt_link);
	jit_stats_add(WB_STAT_JS_JIT_OPT_LINK_COUNT, counts->opt_link);
	jit_stats_add(WB_STAT_JS_JIT_OPT_DEOPT_COUNT, counts->opt_deopt);
	jit_stats_add(WB_STAT_JS_JIT_OPT_DEOPT_STRESS_COUNT, counts->opt_deopt_stress);
	jit_stats_add(WB_STAT_JS_JIT_OPT_LOOP_EXIT_COUNT, counts->opt_loop_exit);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REBUILD_COUNT, counts->opt_rebuild);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REBUILD_STRESS_COUNT, counts->opt_rebuild_stress);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REFUSE_UNIT_COUNT, counts->opt_refuse_unit);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REFUSE_SIZE_COUNT, counts->opt_refuse_size);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REFUSE_BUG_COUNT, counts->opt_refuse_bug);
	jit_stats_add(WB_STAT_JS_JIT_OPT_REFUSE_EXITS_COUNT, counts->opt_refuse_exits);
	jit_stats_add(WB_STAT_JS_JIT_OPT_RETRY_COUNT, counts->opt_retry);
	jit_stats_add(WB_STAT_JS_JIT_OPT_EXIT_STALE_COUNT, counts->opt_stale);
	jit_stats_add(WB_STAT_JS_JIT_OPT_FAULT_BYTES_COUNT, counts->opt_fault_bytes);
	jit_stats_add(WB_STAT_JS_JIT_OPT_BYTES, counts->opt_bytes);

	/* The most of one graph is a largest value, not a sum. */
	if (counts->ir_unwalked_max != 0U)
		wb_stats_max(WB_STAT_JS_JIT_IR_UNWALKED_MAX, (int64_t)counts->ir_unwalked_max);

	/* The heap counts from zero again. */
	memset(counts, 0, sizeof(*counts));
}

/* Makes the process's configuration (wb_once_run's call). */
static void
jit_process_make(
	void *argument)
{
	uint64_t memory;
	int error;

	UNUSED_PARAMETER(argument);

	/* The defaults. */
	vm_jit_config_default(&jit_process_config);

	/* The smaller code memory on a machine that tells it has little memory. */
	error = wb_os_physical_memory(&memory);
	if (error == 0 && memory <= JIT_SMALL_MEMORY)
		jit_process_config.code_max = JIT_CODE_MAX_SMALL;

	/* The environment's values over them. */
	vm_jit_config_parse(&jit_process_config, jit_getenv, NULL);
}

/* Gives an environment variable's value (vm_jit_config_parse's lookup of the process). */
static const char *
jit_getenv(
	const char *name,
	void *context)
{
	const char *value;

	UNUSED_PARAMETER(context);

	/* The value, NULL when the name is not set. */
	value = getenv(name);
	return value;
}

/*
 * Reads a decimal number at the start of a text, which must begin with a
 * digit (no sign, no space).  Gives where the digits end; a number too large
 * for the conversion reads as the largest.  Returns 0 or EINVAL.
 */
static int
jit_parse_number(
	const char *text,
	const char **end,
	uint64_t *number)
{
	char *stop;
	unsigned long long converted;

	/* A digit first: strtoull would take a sign and spaces. */
	if (text[0] < '0' || text[0] > '9')
		return EINVAL;

	/* The digits. */
	errno = 0;
	converted = strtoull(text, &stop, 10);
	*number = (uint64_t)converted;
	if (errno == ERANGE)
		*number = UINT64_MAX;
	*end = stop;

	/* Succeeded: the number and where it ends. */
	return 0;
}

/* Sets a switch from a value that is one digit below count; any other value leaves it. */
static void
jit_parse_choice(
	const char *text,
	uint32_t count,
	uint32_t *field)
{
	/* No value. */
	if (text == NULL)
		return;

	/* One digit, and nothing after it. */
	if (text[0] < '0' || text[0] >= (char)('0' + count))
		return;
	if (text[1] != '\0')
		return;

	/* Succeeded: the switch. */
	*field = (uint32_t)(text[0] - '0');
}

/* Sets a number from a value that is a decimal number alone, brought into [low, high]; any other value leaves it. */
static void
jit_parse_range(
	const char *text,
	uint32_t low,
	uint32_t high,
	uint32_t *field)
{
	const char *end;
	uint64_t number;
	int error;

	/* No value. */
	if (text == NULL)
		return;

	/* The number, with nothing after it. */
	error = jit_parse_number(text, &end, &number);
	if (error != 0)
		return;
	if (end[0] != '\0')
		return;

	/* Succeeded: the number within the range. */
	*field = jit_clamp(number, low, high);
}

/*
 * Sets one or two numbers from a value "first" or "first,second", each
 * brought into [low, high]; without the second, the second field stays.
 * Any other value leaves both.
 */
static void
jit_parse_pair(
	const char *text,
	uint32_t low,
	uint32_t high,
	uint32_t *first,
	uint32_t *second)
{
	const char *end;
	uint64_t first_number;
	uint64_t second_number;
	int error;

	/* No value. */
	if (text == NULL)
		return;

	/* The first number. */
	error = jit_parse_number(text, &end, &first_number);
	if (error != 0)
		return;

	/* The first number alone. */
	if (end[0] == '\0') {
		*first = jit_clamp(first_number, low, high);
		return;
	}

	/* Else a comma and the second number, with nothing after it. */
	if (end[0] != ',')
		return;
	error = jit_parse_number(end + 1, &end, &second_number);
	if (error != 0)
		return;
	if (end[0] != '\0')
		return;

	/* Succeeded: both numbers within the range. */
	*first = jit_clamp(first_number, low, high);
	*second = jit_clamp(second_number, low, high);
}

/*
 * Sets a size from a value that is a decimal number of bytes, or of
 * kibibytes or mebibytes with K or M after it, brought into
 * [JIT_CODE_MAX_LOW, JIT_CODE_MAX_HIGH]; any other value leaves it.
 */
static void
jit_parse_size(
	const char *text,
	size_t *field)
{
	const char *end;
	uint64_t number;
	uint64_t unit;
	int error;

	/* No value. */
	if (text == NULL)
		return;

	/* The number. */
	error = jit_parse_number(text, &end, &number);
	if (error != 0)
		return;

	/* Its unit. */
	unit = 1;
	if (end[0] == 'K') {
		unit = 1024U;
		end++;
	} else if (end[0] == 'M') {
		unit = (uint64_t)1024U * 1024U;
		end++;
	}
	if (end[0] != '\0')
		return;

	/* The bytes, in 64 bits whatever the width of a long. */
	if (number > UINT64_MAX / unit)
		number = UINT64_MAX;
	else
		number *= unit;

	/* Succeeded: the size within the range. */
	if (number < JIT_CODE_MAX_LOW)
		number = JIT_CODE_MAX_LOW;
	if (number > JIT_CODE_MAX_HIGH)
		number = JIT_CODE_MAX_HIGH;
	*field = (size_t)number;
}

/* Sets the directory to dump into, when it fits with its NUL; a longer value leaves it. */
static void
jit_parse_dump(
	const char *text,
	char *field)
{
	size_t length;

	/* No value. */
	if (text == NULL)
		return;

	/* Too long. */
	length = strlen(text);
	if (length >= VM_JIT_DUMP_MAX)
		return;

	/* Succeeded: the directory. */
	memcpy(field, text, length + 1U);
}

/*
 * Sets the typed operations done by their C functions from a value that is
 * "all" or names of operations with commas between them; an empty or unknown
 * name leaves the set as it was.
 */
static void
jit_parse_operations(
	const char *text,
	uint64_t *operations)
{
	const struct vm_jit_typed *typed;
	const char *name;
	const char *comma;
	uint64_t chosen;
	size_t length;
	size_t known;
	uint32_t index;
	int comparison;

	/* No value. */
	if (text == NULL)
		return;

	/* Every operation. */
	comparison = strcmp(text, "all");
	if (comparison == 0) {
		*operations = JIT_OPERATIONS_ALL;
		return;
	}

	/* Each name of the list is an operation's, or the value leaves the set. */
	chosen = 0;
	name = text;
	for (;;) {
		/* The length of the name before the next comma, if there is one. */
		comma = strchr(name, ',');
		if (comma != NULL)
			length = (size_t)(comma - name);
		else
			length = strlen(name);

		/* The operation of that name. */
		for (index = 0; index < VM_JIT_TYPED_COUNT; index++) {
			typed = vm_jit_typed_op((uint32_t)VM_JIT_IR_CHECK_INT32 + index);
			known = strlen(typed->name);
			if (known != length)
				continue;
			comparison = memcmp(typed->name, name, length);
			if (comparison == 0)
				break;
		}
		if (index == VM_JIT_TYPED_COUNT)
			return;
		chosen |= (uint64_t)1 << index;

		/* The next name, or the end of the list. */
		if (comma == NULL)
			break;
		name = comma + 1;
	}

	/* Succeeded: the operations of the list. */
	*operations = chosen;
}

/* Brings a number into [low, high]. */
static uint32_t
jit_clamp(
	uint64_t number,
	uint32_t low,
	uint32_t high)
{
	/* Below the range. */
	if (number < low)
		return low;

	/* Above it. */
	if (number > high)
		return high;

	return (uint32_t)number;
}

/*
 * Gives a heap's part a configuration: the mode in effect, the weight of an
 * entry, a new unit's budget, and an empty code region while it has no
 * reservation.
 */
static void
jit_heap_configure(
	struct vm_jit_heap *jit,
	const struct vm_jit_config *config)
{
	uint32_t operands;
	uint32_t weight;
	int supported;

	/* The heap's copy. */
	memcpy(&jit->config, config, sizeof(jit->config));

	/* Whether machine code can run here at all. */
	supported = vm_jit_supported();

	/* No compiler where the macro assembler writes for no machine, though the code memory works. */
	if (supported)
		supported = vm_masm_supported();

	/* The mode in effect: none where the compilers' code cannot run or be made, and none while measuring. */
	jit->mode = VM_JIT_MODE_OFF;
	if (supported && config->measure == 0U)
		jit->mode = config->mode;

	/* WebAssembly's units count and are compiled only when asked for, and with a compiler in effect. */
	jit->wasm = 0;
	if (jit->mode != VM_JIT_MODE_OFF &&
	    config->wasm != 0U &&
	    config->ir_only == 0U)
		jit->wasm = 1;
	jit->raw_instance = NULL;

	/* None of WebAssembly's units or code counted yet. */
	jit->raw_task = 0;
	jit->raw_task_words = 0;
	jit->raw_generation = 0;
	jit->raw_bytes = 0;

	/* What an entry takes from a budget: the loop heads of one call. */
	weight = config->loop_weight;
	if (weight > VM_JIT_WEIGHT_MAX)
		weight = VM_JIT_WEIGHT_MAX;
	jit->call_weight = (int32_t)weight;

	/* The functions CALL and RETURN fall back to, found once, not on every cold way. */
	(void)vm_jit_op(VM_OP_CALL, &jit->op_call, &operands);
	(void)vm_jit_op(VM_OP_RETURN, &jit->op_return, &operands);

	/* The stress's entries count from its seed. */
	jit->stress_count = config->stress_seed;

	/* A new unit's budget. */
	jit->initial_budget = jit_initial_budget(jit);

	/* The code region, unless it already has a reservation. */
	if (jit->region.base == NULL)
		vm_jit_region_init(&jit->region, config->code_max, config->flush_gap_ms, config->region_fail);
}

/*
 * Gives a new unit's budget: 0 when every unit is looked at from its first
 * entry (the measurement, the intermediate code alone, eager), out of reach
 * with no compiler, else what runs out at the baseline count's call.
 */
static int32_t
jit_initial_budget(
	const struct vm_jit_heap *jit)
{
	uint64_t budget;

	/* The measurement and the intermediate code alone look at every unit at once, whatever the mode. */
	if (jit->config.measure != 0U)
		return 0;
	if (jit->config.ir_only != 0U)
		return 0;

	/* No compiler. */
	if (jit->mode == VM_JIT_MODE_OFF)
		return INT32_MAX;

	/* Eager: the first call. */
	if (jit->config.eager != 0U)
		return 0;

	/* N calls of weight k: below zero at the N-th call. */
	budget = (uint64_t)jit->config.baseline_calls * (uint64_t)jit->call_weight;
	if (budget == 0U)
		return 0;
	budget--;
	if (budget > (uint64_t)INT32_MAX)
		return INT32_MAX;

	return (int32_t)budget;
}

/* Adds a count to a process's counter when it is not zero. */
static void
jit_stats_add(
	enum wb_stat stat,
	uint64_t count)
{
	/* Nothing to add. */
	if (count == 0U)
		return;

	/* The process's counter. */
	wb_stats_add(stat, (int64_t)count);
}

/*
 * Gives a code unit's record of the measurement, made at its first use: the
 * unit's state of the compilers on the heap's list, and the record with the
 * unit's traits.  NULL when the memory for them is not there.
 */
static struct vm_jit_measure *
jit_measure_of(
	struct vm_heap *heap,
	struct vm_code *code)
{
	struct vm_jit_code *state;
	struct vm_jit_measure *measure;

	/* The unit's state, with the record made before. */
	state = vm_jit_code_get(heap, code);
	if (state == NULL)
		return NULL;
	if (state->measure != NULL)
		return state->measure;

	/* The record. */
	measure = calloc(1, sizeof(*measure));
	if (measure == NULL)
		return NULL;

	/* What the unit is, and one more unit counted. */
	measure->traits = jit_measure_traits(&heap->jit.config, code);
	state->measure = measure;
	heap->jit.counts.m_codes++;
	heap->jit.counts.dirty = 1;
	return measure;
}

/*
 * Tells what the measurement sorts a code unit's instructions by: Wasm's,
 * those the baseline compiler would take (not Wasm's, not too long), and
 * those the first optimizing compiler would take (vm_jit_ir_refusal).
 */
static uint32_t
jit_measure_traits(
	const struct vm_jit_config *config,
	const struct vm_code *code)
{
	uint32_t traits;
	uint32_t refusal;

	/* Wasm's: neither compiler of the first versions takes it. */
	if ((code->flags & VM_CODE_RAW) != 0U)
		return VM_JIT_TRAIT_RAW;

	/* The baseline compiler takes a unit up to its length. */
	traits = 0;
	if (code->word_count <= config->max_words)
		traits |= VM_JIT_TRAIT_BASE;

	/* The optimizing compiler takes what it does not refuse. */
	refusal = vm_jit_ir_refusal(code, config->opt_max_words);
	if (refusal == 0U)
		traits |= VM_JIT_TRAIT_OPT;

	return traits;
}

/*
 * Marks the points a code unit's entries and loop heads made it reach: a
 * point (N, k) when calls times k and loops are N times k or more, and the
 * baseline and optimizing points of the configuration by its loop weight.
 */
static void
jit_measure_reach(
	const struct vm_jit_config *config,
	struct vm_jit_measure *measure)
{
	uint64_t weight;
	uint64_t count;
	unsigned calls;
	unsigned weights;
	unsigned point;

	/* The points of the table. */
	for (calls = 0; calls < VM_JIT_MEASURE_CALLS_COUNT; calls++) {
		for (weights = 0; weights < VM_JIT_MEASURE_WEIGHTS_COUNT; weights++) {
			point = calls * VM_JIT_MEASURE_WEIGHTS_COUNT + weights;
			if ((measure->reached & (1U << point)) != 0U)
				continue;
			weight = jit_measure_weights[weights];
			count = measure->calls * weight + measure->loops;
			if (count >= jit_measure_calls[calls] * weight)
				measure->reached |= 1U << point;
		}
	}

	/* The configuration's points. */
	weight = config->loop_weight;
	count = measure->calls * weight + measure->loops;
	if (count >= (uint64_t)config->baseline_calls * weight)
		measure->reached |= 1U << VM_JIT_MEASURE_BASE_BIT;
	if (count >= ((uint64_t)config->baseline_calls + config->opt_calls) * weight)
		measure->reached |= 1U << VM_JIT_MEASURE_OPT_BIT;
}

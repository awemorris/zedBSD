/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the just-in-time compilers, shared by the files of vm/.
 *
 * Every code unit counts down a budget: a function's entry takes the heap's
 * loop weight from it, a loop's head one.  When the budget runs out the
 * interpreter calls vm_jit_hot, the one place that decides whether a unit
 * goes up a tier.  The configuration comes from the environment, read once
 * in the process (BROWSER_JIT and the BROWSER_JIT_* names), and each heap
 * keeps a copy of it with the mode in effect, the state of its units'
 * compilers, its counts and its code memory.
 *
 * The code memory of a heap is one reservation that never moves, committed a
 * chunk at a time from its start.  Machine code is written into its writable
 * part and then sealed: made executable and never written again.  A flush
 * gives the whole region back to the reserved state and moves the region's
 * generation on, which makes every unit's machine code of the old generation
 * meaningless.
 */

#ifndef KEILAND_BROWSER_VM_JIT_H
#define KEILAND_BROWSER_VM_JIT_H

#include "vm/jit/abi.h"

#include <stddef.h>
#include <stdint.h>

struct interpreter;
struct vm_heap;
struct vm_realm;
struct vm_code;
struct vm_jit_baseline;
struct vm_masm_site;
struct vm_jit_feedback;
struct vm_jit_versions;
struct vm_jit_ir_dead;
struct vm_raw_instance;

/* The modes of BROWSER_JIT. */
#define VM_JIT_MODE_OFF		0U	/* the interpreter only */
#define VM_JIT_MODE_BASELINE	1U	/* up to the baseline compiler */
#define VM_JIT_MODE_OPT		2U	/* up to the optimizing compiler */

/*
 * The mode without BROWSER_JIT: the baseline compiler on x86_64, arm64 and
 * riscv64 zedBSD and on x86_64 Linux, the interpreter on every other target.
 */
#if defined(__ZEDBSD__) && (defined(__x86_64__) || defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64))
#define VM_JIT_MODE_DEFAULT	VM_JIT_MODE_BASELINE
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
#define VM_JIT_MODE_DEFAULT	VM_JIT_MODE_BASELINE
#else
#define VM_JIT_MODE_DEFAULT	VM_JIT_MODE_OFF
#endif

/* The limits of the values the environment may give. */
#define VM_JIT_CALLS_MAX	(1U << 20)	/* BROWSER_JIT_BASELINE, BROWSER_JIT_OPT */
#define VM_JIT_WEIGHT_MAX	(1U << 20)	/* BROWSER_JIT_LOOP_WEIGHT */
#define VM_JIT_DUMP_MAX		256U		/* BROWSER_JIT_DUMP's directory, with its NUL */

/* The room of a function's name in what the compilers write of it; a longer one is cut. */
#define VM_JIT_OBSERVE_NAME_MAX	128U

/* The pages of one chunk: the granule the region commits its reservation in. */
#define VM_JIT_CHUNK_PAGES	64U

/*
 * The most pages one wb_os_code_seal changes: zedBSD changes the pages of a
 * region of up to 64 pages in runs, and a larger one page by page.
 */
#define VM_JIT_SEAL_PAGES_MAX	64U

/* The longest wait between flushes a full region asks for: the gap times two to this power. */
#define VM_JIT_FLUSH_STREAK_MAX	6U

/*
 * The default of BROWSER_JIT_SEAL_MISSES: the times a unit's machine code may
 * be found put but not yet sealed (the dispatcher running the interpreter for
 * baseline code, a hot at a call for a version) before the region is sealed
 * whole (vm_jit_note_unsealed).  The environment may give 1 to
 * VM_JIT_CALLS_MAX.
 */
#define VM_JIT_SEAL_MISSES	512U

/* What a code unit's budget ran out at (vm_jit_hot). */
#define VM_JIT_HOT_CALL		0U	/* a function's entry (interpreter_push) */
#define VM_JIT_HOT_LOOP		1U	/* a loop's head (VM_OP_LOOP_HINT) */

/* What vm_jit_hot tells its caller. */
#define VM_JIT_HOT_GO_ON	0	/* run on as if nothing happened */
#define VM_JIT_HOT_REDISPATCH	1	/* run->pc says where to go on: back to the dispatcher */

/* The tiers of a code unit (meaningful only while its generation is the region's). */
#define VM_JIT_TIER_NONE	0U
#define VM_JIT_TIER_BASELINE	1U
#define VM_JIT_TIER_OPT		2U

/* The marks of a code unit's state. */
#define VM_JIT_BASELINE_FAILED	0x1U	/* never compiled by the baseline compiler again */
#define VM_JIT_OPT_ARMED	0x2U	/* its baseline code could run: the next hots count for versions (opt-run.c) */
#define VM_JIT_OPT_DISABLED	0x4U	/* never optimized again */
#define VM_JIT_DROPPED		0x8U	/* its machine code went with a flush: its budget is to be put back (the dispatcher) */

/* The traits of a code unit the measurement sorts its instructions by. */
#define VM_JIT_TRAIT_RAW	0x1U	/* VM_CODE_RAW (Wasm) */
#define VM_JIT_TRAIT_BASE	0x2U	/* the baseline compiler would take it: not raw, word_count <= max_words */
#define VM_JIT_TRAIT_OPT	0x4U	/* the first optimizing compiler would take it */

/* The points of the measurement: calls N times loop weights k (index i * 3 + j). */
#define VM_JIT_MEASURE_CALLS_COUNT	5U	/* 2, 8, 32, 128, 1024 */
#define VM_JIT_MEASURE_WEIGHTS_COUNT	3U	/* 10, 100, 1000 */
#define VM_JIT_MEASURE_POINTS		15U
#define VM_JIT_MEASURE_BASE_BIT		15U	/* (BROWSER_JIT_BASELINE, BROWSER_JIT_LOOP_WEIGHT) */
#define VM_JIT_MEASURE_OPT_BIT		16U	/* (BROWSER_JIT_BASELINE + BROWSER_JIT_OPT, the same weight) */

/* What a region's tests make fail (BROWSER_JIT_REGION_FAIL). */
#define VM_JIT_FAIL_NONE		0U
#define VM_JIT_FAIL_RESERVE_DENIED	1U	/* the reservation, with EACCES (lasting) */
#define VM_JIT_FAIL_SEAL_DENIED		2U	/* a seal, with EACCES (lasting) */
#define VM_JIT_FAIL_COMMIT_SHORT	3U	/* a commit, with ENOMEM (transient) */
#define VM_JIT_FAIL_SEAL_SHORT		4U	/* a seal, with ENOMEM (transient) */
#define VM_JIT_FAIL_DECOMMIT_SHORT	5U	/* a decommit (flush, release), with ENOMEM (transient) */
#define VM_JIT_FAIL_UNWIND_OPEN		6U	/* the table of the units' unwind data, with ENOTSUP (lasting) */
#define VM_JIT_FAIL_UNWIND_ADD_SHORT	7U	/* a unit's entry in it, with ENOMEM (transient) */
#define VM_JIT_FAIL_UNWIND_RESET	8U	/* the entries after the next flush, with ENOTSUP (lasting) */

/*
 * What vm_jit_place takes in the place of the offset of a unit's unwind data
 * (vm_masm_unwind) for code that has none: code that neither moves the stack
 * pointer nor calls, through which a stack is unwound without any.
 */
#define VM_JIT_UNWIND_LEAF		UINT32_MAX

/* The configuration of the compilers, from the environment. */
struct vm_jit_config {
	uint32_t mode;			/* BROWSER_JIT as asked for; the heap's mode says what is in effect */
	uint32_t baseline_calls;	/* BROWSER_JIT_BASELINE */
	uint32_t opt_calls;		/* BROWSER_JIT_OPT */
	uint32_t loop_weight;		/* BROWSER_JIT_LOOP_WEIGHT */
	uint32_t max_words;		/* BROWSER_JIT_MAX_WORDS, first number */
	uint32_t opt_max_words;		/* BROWSER_JIT_MAX_WORDS, second number */
	uint32_t versions;		/* BROWSER_JIT_VERSIONS */
	uint32_t deopt_max;		/* BROWSER_JIT_DEOPT_MAX */
	size_t code_max;		/* BROWSER_JIT_CODE_MAX, bytes */
	uint32_t eager;			/* BROWSER_JIT_EAGER */
	uint32_t stress_exit;		/* BROWSER_JIT_STRESS_EXIT's N (0 off) */
	uint32_t stress_seed;		/* and its seed */
	uint32_t verify_ir;		/* BROWSER_JIT_VERIFY_IR */
	uint32_t opt_assume;		/* BROWSER_JIT_OPT_ASSUME: VM_JIT_IR_ASSUME_* for an instruction with no record */
	uint32_t ir_only;		/* BROWSER_JIT_IR_ONLY: 1 the intermediate code alone, 2 dead registers written over */
	uint32_t wasm;			/* BROWSER_JIT_WASM */
	uint32_t wasm_task_words;	/* BROWSER_JIT_WASM_TASK_WORDS, words of WebAssembly's units one task compiles (0 no limit) */
	uint32_t wasm_share;		/* BROWSER_JIT_WASM_SHARE, percent of the region WebAssembly's code may take */
	uint32_t measure;		/* BROWSER_JIT_MEASURE */
	uint32_t seal_bytes;		/* BROWSER_JIT_SEAL_BYTES */
	uint32_t seal_ms;		/* BROWSER_JIT_SEAL_MS */
	uint32_t flush_gap_ms;		/* BROWSER_JIT_FLUSH_GAP_MS */
	uint32_t seal_misses;		/* BROWSER_JIT_SEAL_MISSES */
	uint32_t region_fail;		/* BROWSER_JIT_REGION_FAIL (tests): VM_JIT_FAIL_* */
	uint32_t step_hist;		/* BROWSER_JIT_STEP_HIST */
	uint32_t call_far;		/* BROWSER_JIT_CALL_FAR (tests): no call of the code goes straight to its function */
	uint32_t time;			/* BROWSER_JIT_TIME */
	uint64_t opt_c;			/* BROWSER_JIT_OPT_C (tests): bit n, the typed operation VM_JIT_IR_CHECK_INT32 + n is done by its C function */
	uint32_t island_reach;		/* how far a cold path may be from its branch, in bytes (tests; no name of the environment; 0: the machine's) */
	char dump[VM_JIT_DUMP_MAX];	/* BROWSER_JIT_DUMP ("" none) */
};

/* What the measurement counted of one code unit (BROWSER_JIT_MEASURE). */
struct vm_jit_measure {
	uint64_t calls;		/* entries counted */
	uint64_t loops;		/* loop heads counted */
	uint64_t insns;		/* instructions run */
	uint32_t reached;	/* bit g: point g reached (VM_JIT_MEASURE_*) */
	uint32_t traits;	/* VM_JIT_TRAIT_* */
};

/*
 * A code unit's state of the compilers (malloc'd; vm_code's jit).  Every one
 * is on its heap's list (vm_jit_heap's codes), which points at no cell.  The
 * later compilers add fields after these, never to struct vm_code.
 */
struct vm_jit_code {
	struct vm_jit_code *prev;	/* the heap's list, newer */
	struct vm_jit_code *next;	/* and older */
	uint32_t tier;			/* VM_JIT_TIER_* */
	uint32_t flags;			/* VM_JIT_BASELINE_FAILED and the like */
	uint32_t generation;		/* the region's generation its machine code is of; 0 for none */
	uint32_t shortages;		/* its baseline compiles in a row that had no memory */
	uint32_t raw_waits;		/* the times in a row a task's limit put its compile off (WebAssembly's units) */
	size_t code_bytes;		/* its machine code's bytes in the region not yet counted dead */
	struct vm_jit_measure *measure;	/* the measurement's counts (NULL unless BROWSER_JIT_MEASURE) */
	struct vm_jit_baseline *baseline;	/* the baseline compiler's */
	struct vm_jit_feedback *feedback;	/* the type feedback's */
	struct vm_jit_versions *versions;	/* the optimizing compiler's */
	struct vm_jit_ir_dead *dead;		/* the dead registers of its loops' heads (BROWSER_JIT_IR_ONLY=2) */
};

/* What a heap counted since its counts were last added to the process's (vm_jit_flush_stats). */
struct vm_jit_counts {
	int dirty;			/* set by every addition below */
	uint64_t hot;
	uint64_t seals;
	uint64_t seal_waste;		/* bytes given up at the end of a page by a whole seal */
	uint64_t flushes;
	uint64_t fails;
	uint64_t m_insns;
	uint64_t m_raw;
	uint64_t m_hot[VM_JIT_MEASURE_POINTS];
	uint64_t m_base;
	uint64_t m_opt;
	uint64_t m_codes;
	uint64_t m_lost;
	uint64_t enter;			/* entries into machine code */
	uint64_t steps;			/* instructions machine code left to the step, those the dispatcher did not enter for included */
	uint64_t baseline;		/* units given baseline machine code */
	uint64_t bl_fail;		/* units the baseline compiler does not take */
	uint64_t bl_retry;		/* compiles put off: no memory, a full or a blocked region */
	uint64_t bl_words;		/* bytecode words compiled */
	uint64_t bl_bytes;		/* machine code placed */
	uint64_t osr;			/* loop heads told to go on in machine code */
	uint64_t unsealed;		/* frames the interpreter ran because the code was not yet sealed */
	uint64_t bad_entry;		/* frames at a pc that is no instruction's head (not to happen) */
	uint64_t bl_ns;			/* the baseline compiler's time (0 unless config.time) */
	uint64_t region_near;		/* reservations within the calls' reach of the engine's code */
	uint64_t region_far;		/* and those that are not */
	uint64_t call_near;		/* calls of C functions placed as the machine's call of an offset (on riscv64 every call, to the relay, whose form is relay_near or relay_far) */
	uint64_t call_far;		/* and those placed with the address in the code (none on riscv64) */
	uint64_t relay_near;		/* relays of the calls put into the region, of the near form */
	uint64_t relay_far;		/* and of the far form */
	uint64_t ir_unit;		/* units given a flow (BROWSER_JIT_IR_ONLY) */
	uint64_t ir_graph;		/* graphs made of their entries */
	uint64_t ir_refused;		/* units the optimizing compiler does not take, or past a limit */
	uint64_t ir_fail;		/* no memory */
	uint64_t ir_violation;		/* what the checks found wrong */
	uint64_t ir_node;		/* the graphs' nodes */
	uint64_t ir_phi;		/* and phis */
	uint64_t ir_entry;		/* the entries of their states */
	uint64_t ir_span;		/* values alive across a collection */
	uint64_t ir_unwalked;		/* edges no walk went along */
	uint64_t ir_unwalked_graph;	/* the graphs with such an edge */
	uint64_t ir_unwalked_max;	/* and the most of one graph */
	uint64_t ir_poison;		/* dead registers written over at loop heads */
	uint64_t ir_poison_miss;	/* loop heads reached with no set of theirs, or in another frame */
	uint64_t ir_ns;			/* the intermediate code's time (0 unless config.time) */
	uint64_t opt_looks;		/* budgets run out of units with rows of versions (those of the rest are hot) */
	uint64_t opt_version;		/* versions placed, without the stress */
	uint64_t opt_version_stress;	/* and with exits it forced */
	uint64_t opt_op_direct;		/* typed operations written as machine code in the versions placed */
	uint64_t opt_op_call;		/* and those left to their C functions */
	uint64_t opt_enter;		/* entries into versions the dispatcher and the entrance made (in enter too) */
	uint64_t opt_link;		/* and those a loop's head in the baseline code made by itself, which machine code adds here without marking dirty */
	uint64_t opt_deopt;		/* exits of operations that would not take their operands */
	uint64_t opt_deopt_stress;	/* and those the stress forced */
	uint64_t opt_loop_exit;		/* exits at loops' heads */
	uint64_t opt_rebuild;		/* versions given up for their exits, to be made again */
	uint64_t opt_rebuild_stress;	/* and for the stress */
	uint64_t opt_refuse_unit;	/* units the optimizing compiler does not take */
	uint64_t opt_refuse_size;	/* instructions whose graph is too large */
	uint64_t opt_refuse_bug;	/* and whose compile failed as it is not to */
	uint64_t opt_refuse_exits;	/* instructions whose versions exited too often */
	uint64_t opt_retry;		/* compiles put off: no memory, a full or a blocked region */
	uint64_t opt_stale;		/* BROWSER_JIT_VERIFY_IR: exits of operations that added nothing to the record */
	uint64_t opt_fault_bytes;	/* versions given up whose bytes their unit did not count */
	uint64_t opt_bytes;		/* machine code of versions placed */
};

/*
 * A heap's code memory: one reservation that never moves, used from its
 * start.  [0, sealed) is executable; [sealed, used) is written and waits for
 * its seal; [used, committed) is writable and free; [committed, reserved) is
 * address space only.  The functions are in jit-region.c, but for the init.
 */
struct vm_jit_region {
	unsigned char *base;		/* wb_os_code_reserve's; NULL before the first put and after the region is given back */
	size_t reserved;		/* its bytes: the limit rounded up to chunks (0 with no reservation) */
	size_t page;			/* wb_os_code_page_size() (0 until the first reservation) */
	size_t chunk_size;		/* VM_JIT_CHUNK_PAGES * page */
	size_t limit;			/* config.code_max */
	size_t committed;		/* [0, committed) is committed; a multiple of chunk_size */
	size_t sealed;			/* [0, sealed) is executable and never written again; a multiple of page */
	size_t used;			/* [0, used) holds code, or was given up at a whole seal */
	size_t dead;			/* bytes of code whose unit died or was dropped */
	size_t waste;			/* bytes of [0, used) a whole seal gave up at the end of a page: no code's */
	uint64_t pending_since_ns;	/* when the oldest code of [sealed, used) began to wait (monotonic); 0 until a tick stamps it */
	uint64_t last_flush_ns;		/* when it was last flushed (0 never) */
	uint64_t retry_ns;		/* while blocked, when the block may be lifted; 0 until a tick stamps it */
	uint64_t flush_gap_ns;		/* config.flush_gap_ms in nanoseconds */
	uint32_t generation;		/* 1 at first; each flush and vm_jit_disable add one, skipping 0 */
	uint32_t full_streak;		/* flushes in a row a full region asked for */
	int full;			/* a put found no room under the limit since the last flush */
	int blocked;			/* a transient failure: no put, no seal and no flush until a tick lifts it at retry_ns */
	int failed;			/* a lasting failure's error (EACCES, ENOTSUP); 0 for none */
	uint32_t fail_test;		/* config.region_fail */
	unsigned char *relay;		/* the newest relay of the calls (vm_masm_relay), in [base, base + used); NULL for none */
	int relay_far;			/* and whether it has the far form */
	uint32_t relay_count;		/* and its entries */
	int reserved_near;		/* whether the reservation lies within the calls' reach of the engine's code */
	struct wb_os_code_unwind *unwind;	/* the reservation's table of the units' unwind data (NULL where the system needs none) */
	int unwind_closed;		/* the tests' failure of the table after a flush: it takes no entry */
};

/* The heap's part (struct vm_heap's jit). */
struct vm_jit_heap {
	struct vm_jit_config config;
	vm_jit_function op_call;	/* CALL's and RETURN's own functions (vm_jit_op), for the short functions' cold ways */
	vm_jit_function op_return;
	uint32_t mode;			/* the mode in effect: config.mode, 0 when unsupported, measuring or disabled */
	uint32_t wasm;			/* whether WebAssembly's units count and are compiled (the mode in effect, config.wasm, no ir_only) */
	const struct vm_raw_instance *raw_instance;	/* the instance of the unit being compiled; NULL outside vm_jit_raw_hot */
	int32_t call_weight;		/* what a function's entry takes from a budget (= config.loop_weight) */
	int32_t initial_budget;		/* a new code unit's budget */
	struct vm_jit_code *codes;	/* every code state of the heap's units, the newest first */
	uint32_t unsealed_misses;	/* the dispatcher's misses of unsealed code since the last seal (config.seal_misses) */
	uint32_t clock_task;		/* the agent's task clock_ns was read in (0: none, read again each time) */
	uint64_t clock_ns;		/* the monotonic time the heap's ticks last read (0: the system has no clock) */
	uint32_t raw_task;		/* the agent's task raw_task_words counts in (0: none yet) */
	uint32_t raw_task_words;	/* the words of WebAssembly's units compiled in that task */
	uint32_t raw_generation;	/* the region's generation raw_bytes counts in (0: none yet) */
	size_t raw_bytes;		/* the machine code of WebAssembly's units placed in that generation */
	uint32_t stress_count;		/* the dispatcher's entries under BROWSER_JIT_STRESS_EXIT, from its seed on */
	uint32_t number;		/* the heap's number in the process, from 0 in the order they are made */
	uint64_t *step_hist;		/* the exits to the step by opcode, VM_OPCODE_COUNT of them (malloc'd; NULL until the first with config.step_hist) */
	uint64_t *inside_hist;		/* the instructions their own functions ran within the machine code by opcode, as step_hist */
	struct vm_jit_region region;
	struct vm_jit_counts counts;
};

/* A relay is made in a buffer of its own and then put, so that a shortage takes none of the region. */
#define VM_JIT_RELAY_BUFFERED	1

/*
 * What vm_jit_place links in a unit's code once it has its place: the calls
 * of C functions that wait for it, and, for a machine whose calls go through
 * a relay, every function by its number.  A relay is used again by later
 * places, so every place of a heap passes the same functions by the same
 * numbers and the same far_call.
 */
struct vm_jit_calls {
	const struct vm_masm_site *sites;
	uint32_t site_count;
	const uint64_t *addresses;	/* address_count functions (0 for none) */
	uint32_t address_count;
	int far_call;			/* the code was compiled to reach nothing (BROWSER_JIT_CALL_FAR): so is a relay */
};

/*
 * Whether an exit of the interpreter has anything for vm_jit_tick to do: a
 * reservation, or a block to lift.  The callers test it so that an exit
 * costs a load and a branch while the region is unused.
 */
static inline int
vm_jit_tick_due(
	const struct vm_jit_heap *jit)
{
	/* A reservation to seal, flush or give back. */
	if (jit->region.base != NULL)
		return 1;

	/* A block that waits for its time. */
	if (jit->region.blocked != 0)
		return 1;

	return 0;
}

/* The configuration and the heap's part (jit.c). */
int vm_jit_supported(void);
void vm_jit_config_default(struct vm_jit_config *config);
void vm_jit_config_parse(struct vm_jit_config *config, const char *(*lookup)(const char *name, void *context), void *context);
const struct vm_jit_config *vm_jit_config_process(void);
void vm_jit_region_init(struct vm_jit_region *region, size_t limit, uint32_t flush_gap_ms, uint32_t fail_test);
void vm_jit_heap_init(struct vm_heap *heap);
void vm_jit_heap_set_config(struct vm_heap *heap, const struct vm_jit_config *config);
void vm_jit_heap_release(struct vm_heap *heap);

/* The code units' state, the budget and the counts (jit.c). */
void vm_jit_code_init(struct vm_heap *heap, struct vm_code *code);
void vm_jit_code_free(struct vm_heap *heap, struct vm_code *code);
struct vm_jit_code *vm_jit_code_get(struct vm_heap *heap, struct vm_code *code);
int vm_jit_hot(struct vm_realm *realm, struct vm_code *code, unsigned why, uint32_t pc);
/* The budget of a unit of WebAssembly's ran out, with the run in a frame of it: vm_jit_hot, and what it returns (jit.c). */
int vm_jit_raw_hot(struct interpreter *run, unsigned why, uint32_t pc);
void vm_jit_measure_segment(struct vm_heap *heap, struct vm_code *code, uint64_t count);
void vm_jit_flush_stats(struct vm_heap *heap);
void vm_jit_observe_release(struct vm_heap *heap);

/* A function's name as the compilers write it, in VM_JIT_OBSERVE_NAME_MAX bytes (jit-observe.c). */
void vm_jit_observe_name(const struct vm_code *code, char *name);

/* The code region, which knows neither the heap nor the clock: the time comes in now_ns, 0 when not known (jit-region.c). */
int vm_jit_region_reserve(struct vm_jit_region *region, uint64_t now_ns);
int vm_jit_region_put(struct vm_jit_region *region, const void *bytes, size_t size, size_t align, uint64_t now_ns, void **place);
int vm_jit_region_seal(struct vm_jit_region *region, int whole, uint64_t now_ns);
int vm_jit_region_sealed(const struct vm_jit_region *region, const void *place, size_t size);
int vm_jit_region_seal_due(const struct vm_jit_region *region, uint64_t now_ns, int urgent, uint32_t seal_bytes, uint32_t seal_ms);
int vm_jit_region_should_flush(const struct vm_jit_region *region, uint64_t now_ns);
int vm_jit_region_flush(struct vm_jit_region *region, int why, uint64_t now_ns);
void vm_jit_region_note_dead(struct vm_jit_region *region, size_t bytes);
int vm_jit_region_unwind(struct vm_jit_region *region, const void *place, size_t size, uint32_t unwind);
int vm_jit_region_release(struct vm_jit_region *region, int force, uint64_t now_ns);
void vm_jit_region_stamp(struct vm_jit_region *region, uint64_t now_ns);

/* The heap's code region: placing, sealing, the exits' ticks and the idle time (jit-region.c). */
int vm_jit_may_place(struct vm_heap *heap);
void vm_jit_region_release_unused(struct vm_jit_region *region);
int vm_jit_prepare(struct vm_heap *heap);
int vm_jit_place(struct vm_heap *heap, const void *bytes, size_t size, size_t align, const struct vm_jit_calls *calls, uint32_t unwind, void **place);
int vm_jit_seal(struct vm_heap *heap, int urgent);
void vm_jit_note_unsealed(struct vm_heap *heap);
void vm_jit_disable(struct vm_heap *heap);
void vm_jit_tick(struct vm_heap *heap);
void vm_jit_idle(struct vm_heap *heap);

/*
 * The dispatcher, which interpreter_loop asks at a frame whose unit has a
 * state: 1 when machine code ran the frame from run->pc on, with what it
 * reported in *status (INTERPRETER_STEP with run->pc at the instruction for
 * the step, 0 when the run moved to a frame or place whose code it could not
 * enter, or the status of a call it made), and 0, with *status and the run as
 * they were, when the interpreter is to run the frame (baseline.c).
 */
int vm_jit_run(struct interpreter *run, int *status);

/* The modes of BROWSER_JIT_IR_ONLY, their part of vm_jit_hot, and the end of what they kept for a unit (ir-mode.c). */
void vm_jit_ir_hot(struct vm_realm *realm, struct vm_code *code, unsigned why, uint32_t pc);
void vm_jit_ir_dead_free(struct vm_jit_ir_dead *dead);

/* The baseline compiler's part of vm_jit_hot, and the end of what it made for a unit (baseline.c). */
int vm_jit_baseline_hot(struct vm_realm *realm, struct vm_code *code, unsigned why, uint32_t pc);
void vm_jit_baseline_free(struct vm_jit_baseline *baseline);

/* The self-test of the code memory: 0 passed, a positive stage that failed, -1 not supported (jit-region.c). */
int vm_jit_selftest(struct vm_heap *heap, unsigned mode, int64_t *detail);

#endif

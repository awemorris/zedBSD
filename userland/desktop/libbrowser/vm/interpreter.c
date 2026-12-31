/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interpreter: runs checked code
 * units on the realm's VM stack.
 *
 * A frame is FRAME_HEADER slots followed by the function's registers.  The
 * header says where the caller's frame is (0 for the frame a run was
 * entered with), where the caller goes on, which function runs, which of
 * the caller's registers takes the result (and whether the frame is a
 * construction, whose result is its this value unless it returns an
 * object), the this value, the number of arguments and new.target
 * (undefined for a call).  A call from
 * bytecode to bytecode pushes a frame and a return pops it, both inside
 * one loop, so script recursion does not recurse in C; a native function
 * runs as a C call, and when it calls a script function the interpreter is
 * entered again (vm_interpret), with its own entry frame, up to
 * INTERPRETER_DEPTH_MAX times.
 *
 * The collector keeps whatever a word of the C stack points at, and the
 * loop's own C frame lives as long as the script it runs.  So a C variable
 * that a function writes a value into is not left in that frame: what calls
 * or constructs from C is a function of its own (PORTABLE_NOINLINE), whose
 * frame ends with the instruction, and one that the loop takes in whole uses
 * the run's slots, which it empties (interpreter_take).  A value left there
 * would keep a dropped object, once for each entry from C, until the script
 * ends.
 *
 * A thrown exception (VM_THROWN) unwinds through the frames of the run:
 * the first handler whose range holds the throwing instruction (for a
 * caller, its call instruction) takes it; a run whose entry frame has no
 * handler returns VM_THROWN to its C caller.  Any other failure (out of
 * memory, a fault in the code's use of environments) ends the run at once.
 *
 * A task another thread asked to end (vm_heap_request_termination) is
 * seen at every loop's head, at every function's entry and resumption and
 * when an exception looks for its handler; the run then ends with
 * VM_TERMINATED like any other failure, so no catch or finally runs.
 */

/* The values here are in slots the collector knows (vm/gc.h, vm/core.h), but for the call with an array, which is an older one. */
#define VM_SLOT_API 1
#define VM_SLOT_API_OLDER 1

#include "vm/arith.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "vm/jit/feedback.h"
#include "vm/raw.h"
#include "base/stats.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* How many times the interpreter may be entered from C at once, and how many more while the realm has its headroom (vm_realm_headroom). */
#define INTERPRETER_DEPTH_MAX	256U
#define INTERPRETER_DEPTH_RESERVE	16U

/* The words of the C stack that are cleared of what ended functions left there (interpreter_clear_stack). */
#define INTERPRETER_CLEAR_WORDS	1024U

/* The most words of frames an object that took another's place is looked for in (vm_interpreter_follow). */
#define INTERPRETER_FOLLOW_WORDS	96U

/* The most frames of a call stack that one error keeps, whatever Error.stackTraceLimit says. */
#define INTERPRETER_STACK_MAX	100U

/* The most frames a call stack is captured with in one walk, into a cell made for that many first (more are counted first). */
#define INTERPRETER_STACK_ONE_WALK	16U

/* The registers of the frame a run is in: slots of the VM stack, which the collector visits and nothing moves. */
#define INTERPRETER_REGISTERS(run)	(&(run)->realm->stack[(run)->base + FRAME_HEADER])

/*
 * The segment of a run the measurement of the compilers' use counts
 * (BROWSER_JIT_MEASURE): the frame whose code unit it counts for, and the
 * instructions run in it since the segment began.  It ends where the frame
 * changes and before a loop's head (vm_jit_measure_segment).
 */
struct interpreter_tally {
	struct vm_code *code;
	uint32_t base;
	uint64_t count;
};

/*
 * The function that runs one instruction for the machine code, which
 * vm_jit_op gives by the instruction's opcode: it takes the run and the
 * instruction's operands (a jump's is not counted), four and five of them
 * with two in one argument.  The machine code takes its address from any,
 * which C never calls.
 */
struct interpreter_op {
	uint32_t operands;
	union {
		vm_jit_function any;
		int (VM_JIT_ABI *f0)(struct interpreter *run);
		int (VM_JIT_ABI *f1)(struct interpreter *run, uint32_t a);
		int (VM_JIT_ABI *f2)(struct interpreter *run, uint32_t a, uint32_t b);
		int (VM_JIT_ABI *f3)(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c);
		int (VM_JIT_ABI *f4)(struct interpreter *run, uint32_t a, uint64_t cb, uint32_t d);
		int (VM_JIT_ABI *f5)(struct interpreter *run, uint32_t a, uint64_t cb, uint64_t ed);
	} function;
};

/* An instruction whose function records the operands, and that function. */
struct interpreter_noted {
	uint32_t opcode;
	struct interpreter_op own;
};

static int interpreter_push(struct interpreter *run, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, uint32_t caller, uint32_t return_pc, uint64_t result_slot, vm_value new_target);
static int interpreter_push_ready(struct interpreter *run, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, uint32_t caller, uint32_t return_pc, uint64_t result_slot, vm_value new_target);
static PORTABLE_NOINLINE int interpreter_push_look(struct interpreter *run, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, uint32_t caller, uint32_t return_pc, uint64_t result_slot, vm_value new_target);
static PORTABLE_NOINLINE int interpreter_push_stub(struct interpreter *run, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, uint32_t caller, uint32_t return_pc, uint64_t result_slot, vm_value new_target);
static int interpreter_materialize(struct vm_realm *realm, struct vm_code *code);
static int interpreter_depth_full(const struct vm_realm *realm);
static int interpreter_arguments(struct vm_realm *realm, uint32_t base, const vm_value *args, unsigned count, vm_value *arguments);
static int interpreter_enter(struct vm_realm *realm, struct vm_function *function, vm_value this_value, const vm_value *args, unsigned count, uint64_t result_slot, vm_value new_target, struct interpreter *run);
static __inline void interpreter_pin_run(struct vm_heap *heap, struct interpreter *run);
static __inline vm_value interpreter_take(struct interpreter *run, unsigned slot);
static int interpreter_key(struct interpreter *run, vm_value value, vm_key *key);
static PORTABLE_ALWAYS_INLINE int interpreter_suspend(struct interpreter *run, const uint32_t *words, vm_value *registers, uint32_t next);
static int interpreter_run(struct interpreter *run);
static int interpreter_loop(struct interpreter *run);
static int interpreter_loop_tail(struct interpreter *run, int *status);
static __inline uint32_t interpreter_call_words(const struct vm_code *code);
static PORTABLE_NOINLINE void interpreter_tally(struct interpreter *run, struct interpreter_tally *tally);
static void interpreter_tally_end(struct interpreter *run, struct interpreter_tally *tally);
static int interpreter_truth(vm_value value);
static int interpreter_numbers(vm_value left, vm_value right);
static int interpreter_loose(vm_value left, vm_value right);
static int interpreter_is_plain_object(vm_value value);
static struct vm_string *interpreter_string(vm_value value);
static int interpreter_native(vm_value value);
static PORTABLE_ALWAYS_INLINE int interpreter_quick(struct interpreter *run, uint32_t opcode, const uint32_t *op, vm_value *registers);
static PORTABLE_NOINLINE int interpreter_join(struct interpreter *run, const uint32_t *op, vm_value *registers);
static PORTABLE_NOINLINE int interpreter_intrinsic(struct interpreter *run, const uint32_t *op, vm_value *registers);
static struct vm_env *interpreter_env_holder(vm_value value, uint32_t hops, uint32_t index);
static struct vm_object *interpreter_element(struct vm_heap *heap, vm_value *base, vm_value key, uint32_t *index);
static struct vm_object *interpreter_hooked(struct vm_heap *heap, vm_value *base, vm_value key, uint32_t *index);
static int interpreter_get_index(struct vm_heap *heap, vm_value *base, vm_value key, vm_value *result);
static int interpreter_put_index(struct vm_heap *heap, vm_value *base, vm_value key, vm_value value);
static int interpreter_step(struct interpreter *run);
static PORTABLE_NOINLINE int interpreter_step_js(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_ALWAYS_INLINE int interpreter_operator_body(struct vm_realm *realm, uint32_t opcode, int two, const uint32_t *words, const vm_value *registers, vm_value *value);
static int interpreter_operator(struct vm_realm *realm, const uint32_t *words, const vm_value *registers, vm_value *value);
static PORTABLE_ALWAYS_INLINE int interpreter_unary_body(struct vm_realm *realm, uint32_t opcode, vm_value operand, vm_value *value);
static PORTABLE_ALWAYS_INLINE int interpreter_property_body(struct interpreter *run, uint32_t opcode, const uint32_t *words, vm_value *registers);
static int interpreter_property(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_NOINLINE int interpreter_template_object(struct interpreter *run, const uint32_t *words);
static PORTABLE_ALWAYS_INLINE int interpreter_scope_body(struct interpreter *run, uint32_t opcode, const uint32_t *words, vm_value *registers);
static int interpreter_scope(struct interpreter *run, const uint32_t *words, vm_value *registers);
static int interpreter_env(vm_value value, uint32_t hops, uint32_t slot, vm_value **place, struct vm_env **owner);
static int interpreter_step_wasm(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_ALWAYS_INLINE int interpreter_call(struct interpreter *run, const uint32_t *words, vm_value *registers, uint32_t next);
static PORTABLE_NOINLINE int interpreter_call_apart(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_NOINLINE int interpreter_call_native(struct interpreter *run, struct vm_function *function, const uint32_t *words, vm_value *registers);
static PORTABLE_ALWAYS_INLINE int interpreter_construct(struct interpreter *run, const uint32_t *words, vm_value *registers, uint32_t next);
static PORTABLE_NOINLINE int interpreter_construct_apart(struct interpreter *run, const uint32_t *words, vm_value *registers);
static int interpreter_not_constructor(struct vm_realm *realm, const struct vm_code *code, const uint32_t *words);
static PORTABLE_NOINLINE int interpreter_for_in_next(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_NOINLINE int interpreter_for_of_next(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_ALWAYS_INLINE int interpreter_return(struct interpreter *run, vm_value value);
static PORTABLE_NOINLINE int interpreter_loop_head(struct interpreter *run);
static int interpreter_throw(struct interpreter *run, vm_value value);
static int interpreter_unwind(struct interpreter *run);
static int interpreter_throw_error(struct vm_realm *realm, uint32_t kind, vm_value message);
static PORTABLE_ALWAYS_INLINE int interpreter_spread_body(struct interpreter *run, uint32_t opcode, const uint32_t *words, vm_value *registers);
static int interpreter_spread(struct interpreter *run, const uint32_t *words, vm_value *registers);
static PORTABLE_ALWAYS_INLINE int interpreter_class_body(struct interpreter *run, uint32_t opcode, const uint32_t *words, vm_value *registers);
static int interpreter_class(struct interpreter *run, const uint32_t *words, vm_value *registers);
static int interpreter_super_construct(struct interpreter *run, const vm_value *constructor, const vm_value *new_target, const vm_value *bound, const vm_value *args, unsigned count);
static int interpreter_super_construct_array(struct interpreter *run, const vm_value *constructor, const vm_value *new_target, const vm_value *bound, const vm_value *array);
static int interpreter_args_rest(struct interpreter *run, vm_value arguments, uint32_t first);
static int interpreter_map_arguments(struct vm_realm *realm, const vm_value *arguments, const vm_value *env, const vm_value *slots, uint32_t count);
static void interpreter_arguments_map_trace(struct vm_visitor *visitor, struct vm_cell *cell);
struct interpreter_arguments_map;
static int interpreter_arguments_slot(struct vm_object *object, vm_value key, uint32_t *index, vm_value **place, struct interpreter_arguments_map **owner);
static void interpreter_arguments_unmap(struct vm_object *object, uint32_t index);
static int interpreter_arguments_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int interpreter_arguments_define(struct vm_realm *realm, struct vm_object *object, vm_key key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int interpreter_arguments_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);

/*
 * The map of an arguments object that follows its function's parameters
 * (its internal value): the environment that holds them, how many indices
 * it covers and how many still follow, then for each index its slot in the
 * environment (ARGUMENTS_UNMAPPED once it no longer follows).  heap is the
 * heap of both, for the write barrier of a store made without a realm.
 */
struct interpreter_arguments_map {
	struct vm_cell cell;
	struct vm_heap *heap;
	struct vm_env *env;
	uint32_t count;
	uint32_t mapped;
	uint32_t slots[];
};

#define ARGUMENTS_UNMAPPED	0xffffffffU

static const struct vm_cell_type interpreter_arguments_map_type = {
	"arguments map", interpreter_arguments_map_trace, NULL, VM_CELL_SIZED
};

static const struct vm_native_operations interpreter_arguments_operations = {
	interpreter_arguments_get_own, NULL, interpreter_arguments_define, interpreter_arguments_delete, NULL, NULL, NULL
};
static struct vm_function *interpreter_function(const struct vm_realm *realm, uint32_t base);
static PORTABLE_NOINLINE int interpreter_op_add_slow(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c);
static int VM_JIT_ABI interpreter_op_add(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c);
static int VM_JIT_ABI interpreter_op_call(struct interpreter *run, uint32_t a, uint64_t cb, uint64_t ed);
static int VM_JIT_ABI interpreter_op_loop_hint(struct interpreter *run);
static int VM_JIT_ABI interpreter_op_throw(struct interpreter *run, uint32_t a);
static int VM_JIT_ABI interpreter_op_construct(struct interpreter *run, uint32_t a, uint64_t cb, uint64_t ed);
static int VM_JIT_ABI interpreter_op_for_in_next(struct interpreter *run, uint32_t a, uint32_t b);
static int VM_JIT_ABI interpreter_op_for_of_next(struct interpreter *run, uint32_t a, uint32_t b);
static int VM_JIT_ABI interpreter_op_return(struct interpreter *run, uint32_t a);
static void interpreter_note_stack(const struct interpreter *run);
static void interpreter_log_throw(struct vm_realm *realm, const char *path);
static void interpreter_stack_trace_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int interpreter_walk(struct vm_realm *realm, vm_value skip, uint32_t limit, struct vm_stack_trace *trace, uint32_t *count);
struct interpreter_walker;
static void interpreter_walk_frame(struct interpreter_walker *walker, struct vm_function *function, vm_value receiver, uint32_t pc, uint32_t flags);
static __inline void interpreter_settle_stack(struct vm_heap *heap);
static PORTABLE_NOINLINE void interpreter_clear_stack(struct vm_heap *heap);
static int interpreter_is_strict(const struct interpreter *run);
static int interpreter_direct_eval(struct interpreter *run, const uint32_t *words, const vm_value *registers);
static int interpreter_nullish_element(struct interpreter *run, const vm_value *base, vm_value key, int write);
static int interpreter_find_scope(struct interpreter *run, vm_key key);
static int interpreter_has_binding(struct interpreter *run, const vm_value *object, vm_key key, int *has);
static double interpreter_f64(vm_value bits);
static vm_value interpreter_bits(double number);

/* The cell type of a captured call stack: it keeps its frames' names and source metadata and its text. */
const struct vm_cell_type vm_stack_trace_type = {
	"stack trace", interpreter_stack_trace_trace, NULL, VM_CELL_SIZED
};

/*
 * Runs a bytecode function with a this value and arguments, entering the
 * interpreter from C; stores the result and returns 0, VM_THROWN with the
 * realm's exception set, or an errno value.
 */
int
vm_interpret(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct interpreter run;
	size_t mark;
	int suspendable;
	int status;

	/* A generator function makes its generator, an async function runs up to its first await. */
	suspendable = vm_code_is_suspendable(function);
	if (suspendable) {
		status = vm_generator_call(realm, function, this_value, args, count, result);
		return status;
	}

	/* An ordinary call, whose values the run keeps. */
	memset(&run, 0, sizeof(run));
	mark = vm_pin_enter(realm->heap);
	interpreter_pin_run(realm->heap, &run);
	status = interpreter_enter(realm, function, this_value, args, count, 0, VM_VALUE_UNDEFINED, &run);
	*result = run.result;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the function's result. */
	return 0;
}

/*
 * Runs a bytecode function as a construction on the object new made (this
 * value; the empty value for a derived class's constructor, whose super
 * call makes it) with a new.target, entering the interpreter from C: the
 * result is that object unless the function returns another object.
 */
int
vm_interpret_construct(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	vm_value *result)
{
	struct interpreter run;
	size_t mark;
	int status;

	/* A call whose frame is marked as a construction. */
	memset(&run, 0, sizeof(run));
	mark = vm_pin_enter(realm->heap);
	interpreter_pin_run(realm->heap, &run);
	status = interpreter_enter(realm, function, this_value, args, count, FRAME_CONSTRUCT, new_target, &run);
	*result = run.result;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}

/*
 * Calls a function whose code is WebAssembly's from C, of a shape, with raw
 * numbers and references for its arguments and results (vm/raw.h).  A stub is
 * compiled first; the arguments are copied to the frame before anything more
 * that may collect.
 */
int
vm_raw_call(
	struct vm_realm *realm,
	vm_value function,
	uint64_t shape,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	struct interpreter run;
	const struct vm_raw_instance *instance;
	const struct vm_cell *cell;
	const struct vm_code *code;
	size_t mark;
	vm_value data;
	uint32_t parameters;
	uint32_t references;
	int is_cell;
	int status;

	/* Only a function of WebAssembly's. */
	is_cell = vm_value_is_cell(function);
	if (!is_cell)
		return EINVAL;
	cell = vm_value_as_cell(function);
	if (cell->type != &vm_function_type)
		return EINVAL;
	code = vm_function_fixed_part(function)->code;
	if (code == NULL || (code->flags & VM_CODE_WASM) == 0U)
		return EINVAL;

	/* The arguments the shape takes are there. */
	parameters = (uint32_t)shape & 0xFFFFU;
	references = (uint32_t)(shape >> 32) & 0xFFFFU;
	if ((parameters != 0U && arguments.numbers == NULL) || (references != 0U && arguments.references == NULL))
		return EINVAL;

	/* A thread a heap is lent to runs no script (counted, to be found). */
	vm_borrower_entry();

	/* The run, which keeps the function until the frame has it. */
	memset(&run, 0, sizeof(run));
	mark = vm_pin_enter(realm->heap);
	interpreter_pin_run(realm->heap, &run);
	run.realm = realm;
	run.result = VM_VALUE_UNDEFINED;
	run.slots[0] = function;
	run.raw_results = results;

	/* Too many entries from C is a stack overflow, and nor may the C stack be nearly used up. */
	if (interpreter_depth_full(realm))
		status = vm_throw_stack_overflow(realm);
	else
		status = vm_stack_check(realm);

	/* A stub is compiled by its first call, by the host of its instance; the function may move meanwhile. */
	if (status == 0) {
		code = vm_function_fixed_part(run.slots[0])->code;
		if ((code->flags & VM_CODE_LAZY) != 0U) {
			data = vm_function_of(run.slots[0])->data;
			instance = (const struct vm_raw_instance *)(const void *)vm_value_as_cell(data);
			status = instance->host->ready(realm, &run.slots[0]);
		}
	}

	/* The function takes and gives what the caller says. */
	if (status == 0) {
		code = vm_function_fixed_part(run.slots[0])->code;
		if (code->raw_shape != shape)
			status = EINVAL;
	}

	/* The entry frame; a collection at its entry finds the arguments in it. */
	if (status == 0) {
		run.entry = realm->stack_top;
		status = vm_raw_push(&run, run.slots[0], 0U, 0U, arguments.numbers, arguments.references);
		if (status != 0)
			realm->stack_top = run.entry;
	}
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	run.slots[0] = VM_VALUE_UNDEFINED;

	/* Runs it, one more entry from C while it runs; the exit does the code region's waiting work. */
	realm->depth++;
	realm->heap->script_depth++;
	wb_stats_js_enter();
	status = interpreter_run(&run);
	wb_stats_js_leave();
	vm_global_ic_flush(realm->heap);
	realm->heap->script_depth--;
	if (vm_jit_tick_due(&realm->heap->jit))
		vm_jit_tick(realm->heap);
	vm_jit_flush_stats(realm->heap);
	realm->depth--;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the results are written. */
	return 0;
}

/*
 * Starts the run of a generator or an async function from C: its frame
 * with the arguments, run until it returns or suspends (generator keeps
 * the frame then, and *suspended says so).  Stores the value returned,
 * yielded or awaited; returns 0, VM_THROWN or an errno value.
 */
int
vm_interpret_start(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	struct vm_generator *generator,
	vm_value *result,
	int *suspended)
{
	struct interpreter run;
	size_t mark;
	int status;

	/* A call whose run saves its frame to the generator when it suspends. */
	memset(&run, 0, sizeof(run));
	mark = vm_pin_enter(realm->heap);
	interpreter_pin_run(realm->heap, &run);
	run.generator = vm_value_cell(generator);
	status = interpreter_enter(realm, function, this_value, args, count, 0, VM_VALUE_UNDEFINED, &run);
	*result = run.result;
	*suspended = run.suspended;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the value it returned or suspended with. */
	return 0;
}

/*
 * Visits the words of a realm's stack, frame by frame from the bottom: the
 * frames are pushed one after another, each its header and its code's
 * registers.  The header's raw numbers carry FRAME_WORD_TAG and refer to
 * nothing; its function, this and new.target are values.  The registers of
 * a frame hold values, except in code with raw numbers (VM_CODE_RAW), whose
 * words may be anything: each that points into a cell pins it.  A stack that
 * does not walk to its top as frames (it never should) has the rest of its
 * words taken as words that may point into cells.  While the barrier is
 * checked, each register is taken as a word that may point inside a cell,
 * which would pin it rather than move it, should a register ever hold one.
 *
 * A frame's size comes from its function's code, which is read before the
 * function's slot is visited; while the slots are fixed, the function may
 * have moved already, and its code is read at its new place (code never
 * moves).
 */
void
vm_interpreter_trace_stack(
	struct vm_heap *heap,
	struct vm_realm *realm)
{
	struct vm_function *function;
	struct vm_cell *cell;
	vm_value *frame;
	uint32_t base;
	uint32_t size;
	uint32_t index;
	int is_cell;
	int raw;

	/* Each frame, from the first pushed. */
	base = 0;
	while (base < realm->stack_top) {
		/* The frame's function, whose code gives its size. */
		frame = &realm->stack[base];
		function = NULL;
#if VM_HEAP_NEW
		/* The slot has the function's place after this visit, whether it moved before or moves now. */
		vm_heap_visit_value(heap, &frame[FRAME_FUNCTION]);
#endif
		is_cell = vm_value_is_cell(frame[FRAME_FUNCTION]);
		if (is_cell) {
			cell = vm_value_as_cell(frame[FRAME_FUNCTION]);
#if !VM_HEAP_NEW
			if (cell->type == &vm_forwarded_type)
				cell = ((struct vm_forwarded *)cell)->to;
#endif
			if (cell->type == &vm_function_type)
				function = (struct vm_function *)cell;
		}
		size = 0;
		if (function != NULL && function->code != NULL && (function->code->flags & VM_CODE_LAZY) == 0U)
			size = FRAME_HEADER + function->code->register_count;

		/* Not a frame: the rest is word by word, each pinning what it points into. */
		if (size == 0 || size > realm->stack_top - base) {
			if (heap->verify == VM_GC_VERIFY_ABORT) {
				fprintf(stderr, "browser: gc verify: the stack of a realm is not a run of frames at %u of %u\n", (unsigned)base, (unsigned)realm->stack_top);
				abort();
			}
			for (index = base; index < realm->stack_top; index++)
				vm_heap_mark_word(heap, (uintptr_t)realm->stack[index]);
			return;
		}

		/* The header's values. */
		raw = (function->code->flags & VM_CODE_RAW) != 0U;
		vm_heap_visit_value(heap, &frame[FRAME_FUNCTION]);
		vm_heap_visit_value(heap, &frame[FRAME_THIS]);
		vm_heap_visit_value(heap, &frame[FRAME_NEW_TARGET]);

		/* The registers: values, or raw words for code with raw numbers (and under the check of the barrier).  WebAssembly's have values in those past their number registers only. */
		if ((function->code->flags & VM_CODE_WASM) != 0U) {
			for (index = FRAME_HEADER + function->code->raw_numbers; index < size; index++)
				vm_heap_visit_value(heap, &frame[index]);
		} else if (raw) {
			for (index = FRAME_HEADER; index < size; index++)
				vm_heap_mark_word(heap, (uintptr_t)frame[index]);
		} else if (heap->verify != VM_GC_VERIFY_OFF) {
			for (index = FRAME_HEADER; index < size; index++)
				vm_heap_visit_word(heap, &frame[index]);
		} else {
			for (index = FRAME_HEADER; index < size; index++)
				vm_heap_visit_value(heap, &frame[index]);
		}

		/* The next frame starts after this one's registers. */
		base += size;
	}
}

/*
 * Puts a new object's value in place of the one it took the place of
 * (vm_object_replace) where the running script has it at hand: in its frame,
 * and in the frames of the same run that called it, as far as a few words
 * go.  A constructor's this and the locals then have the object in use, and
 * so has what they are stored into later.  Nothing depends on it: a value
 * left as it was stands for the same object.
 */
void
vm_interpreter_follow(
	struct vm_heap *heap,
	vm_value old,
	vm_value newer)
{
	const struct vm_code *code;
	const struct interpreter *run;
	vm_value *frame;
	uint32_t base;
	uint32_t size;
	uint32_t index;
	uint32_t looked;

	/* Outside any script there is no frame. */
	run = heap->running;
	if (run == NULL)
		return;

	/* The frames, from the innermost: their values, but not raw numbers. */
	looked = 0;
	base = run->base;
	for (;;) {
		frame = &run->realm->stack[base];
		code = vm_function_fixed_part(frame[FRAME_FUNCTION])->code;
		if ((code->flags & VM_CODE_RAW) != 0U)
			return;
		size = FRAME_HEADER + code->register_count;
		looked += size;
		if (looked > INTERPRETER_FOLLOW_WORDS)
			return;
		for (index = FRAME_THIS; index < size; index++) {
			if (frame[index] == old)
				frame[index] = newer;
		}

		/* The caller's base and one, or 0 when the run began with this frame. */
		base = (uint32_t)frame[FRAME_CALLER];
		if (base == 0U)
			return;
		base--;
	}
}

/*
 * Resumes a suspended generator or async function from C: its frame back
 * on the stack, with the value and how (VM_RESUME_*) in the suspend
 * instruction's registers, run until it returns or suspends again.
 * Stores the value returned, yielded or awaited; returns 0, VM_THROWN or
 * an errno value.
 */
int
vm_interpret_resume(
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how,
	vm_value *result,
	int *suspended)
{
	struct interpreter run;
	struct vm_generator *kept;
	struct vm_generator_registers *regs;
	struct vm_code *code;
	vm_value *frame;
	size_t mark;
	uint32_t size;
	int status;

	/* A thread a heap is lent to runs no script (counted, to be found). */
	vm_borrower_entry();

	/* A task asked to end resumes nothing. */
	*result = VM_VALUE_UNDEFINED;
	*suspended = 0;
	status = vm_termination_poll(realm->heap);
	if (status != 0)
		return status;

	/* Too many entries from C, or a frame that does not fit, is a stack overflow for the script. */
	code = generator->function->code;
	size = FRAME_HEADER + code->register_count;
	if (interpreter_depth_full(realm) || size > realm->stack_capacity - realm->stack_top ||
	    vm_realm_stack_commit(realm, realm->stack_top + size) != 0) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* The run keeps the generator and what the resumption brings, and the function through the generator. */
	memset(&run, 0, sizeof(run));
	mark = vm_pin_enter(realm->heap);
	interpreter_pin_run(realm->heap, &run);
	run.generator = vm_value_cell(generator);
	run.slots[0] = value;

	/* Looks for a pending collection or termination once the generator and value are pinned. */
	if (portable_atomic_load(&realm->heap->agent->terminate, PORTABLE_RELAXED) != 0U) {
		status = vm_loop_look(realm->heap);
		if (status != 0)
			goto cleanup;
	}

	/* Nor may the C stack be nearly used up. */
	status = vm_stack_check(realm);
	if (status != 0)
		goto cleanup;

	/* A generator that never suspended has no frame to go back to. */
	kept = vm_generator_of(run.generator);
	if (kept->registers == VM_VALUE_EMPTY || kept->register_count != code->register_count) {
		status = EINVAL;
		goto cleanup;
	}

	/* The entry frame as it was when it suspended. */
	regs = (struct vm_generator_registers *)(void *)vm_value_as_cell(kept->registers);
	run.realm = realm;
	run.result = VM_VALUE_UNDEFINED;
	run.entry = realm->stack_top;
	run.base = run.entry;
	frame = &realm->stack[run.base];
	realm->stack_top += size;
	frame[FRAME_CALLER] = FRAME_WORD_TAG;
	frame[FRAME_RETURN] = FRAME_WORD_TAG;
	frame[FRAME_FUNCTION] = vm_value_cell(kept->function);
	frame[FRAME_RESULT] = FRAME_WORD_TAG;
	frame[FRAME_THIS] = kept->this_value;
	frame[FRAME_ARGC] = FRAME_WORD_TAG | (uint32_t)kept->argument_count;
	frame[FRAME_NEW_TARGET] = kept->new_target;
	memcpy(&frame[FRAME_HEADER], vm_generator_registers_values(regs), (size_t)code->register_count * sizeof(vm_value));

	/* What the resumption brings, in the suspend instruction's registers. */
	frame[FRAME_HEADER + kept->value_register] = interpreter_take(&run, 0U);
	frame[FRAME_HEADER + kept->how_register] = vm_value_int32(how);

	/* Runs it from after the suspend instruction, one more entry from C while it runs; the exit does the code region's waiting work. */
	run.code = code;
	run.pc = kept->pc;
	realm->depth++;
	realm->heap->script_depth++;
	wb_stats_js_enter();
	status = interpreter_run(&run);
	wb_stats_js_leave();
	vm_global_ic_flush(realm->heap);
	realm->heap->script_depth--;
	if (vm_jit_tick_due(&realm->heap->jit))
		vm_jit_tick(realm->heap);
	vm_jit_flush_stats(realm->heap);
	realm->depth--;
	*result = run.result;
	*suspended = run.suspended;

cleanup:
	/* The run's values are the caller's now, or nobody's. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the value it returned or suspended with. */
	return 0;
}

/*
 * Reports the source metadata of the function the realm's innermost bytecode
 * frame runs (undefined when the realm runs none, or the function has none).
 */
vm_value
vm_running_source(
	const struct vm_realm *realm)
{
	struct vm_function *function;
	const struct interpreter *run;

	/* No bytecode runs. */
	run = realm->running;
	if (run == NULL)
		return VM_VALUE_UNDEFINED;

	/* The function of the frame that is running (the one that called the native function, when one runs). */
	function = interpreter_function(realm, run->base);

	/* Succeeded: what the function was made in. */
	return function->source;
}

/* Reports the base of the frame the realm's innermost run of the interpreter runs (the realm runs one). */
uint32_t
vm_running_base(
	const struct vm_realm *realm)
{
	/* The run's frame. */
	return realm->running->base;
}

/*
 * Reports the function of the realm's innermost bytecode frame and the
 * position of the instruction it stands at (the call of the native function
 * that runs now, when one does); NULL when the realm runs no bytecode.  The
 * line is 0 when the position is not known.
 */
struct vm_function *
vm_running_frame(
	const struct vm_realm *realm,
	uint32_t *line,
	uint32_t *column)
{
	struct vm_function *function;
	const struct interpreter *run;

	/* No bytecode runs. */
	*line = 0;
	*column = 0;
	run = realm->running;
	if (run == NULL)
		return NULL;

	/* The frame that is running, and where it stands. */
	function = interpreter_function(realm, run->base);
	if (function->code != NULL)
		vm_code_position(function->code, run->pc, line, column);

	/* Succeeded: the function. */
	return function;
}

/*
 * Finds the innermost frame of a page's script on the stack of any realm of the heap: the first one, from the innermost
 * run out to floor (NULL: every run), whose code is not the browser's own (VM_CODE_BROWSER).  For the incumbent realm
 * (for_realm), a frame of code that is no script's (VM_SOURCE_NO_SCRIPT) is gone past as well; for the source, it is
 * the one found.  Returns its function and the realm of its run, or NULL when no such frame is on the stack above floor.
 * When position is not NULL, it gets the instruction that frame stands at (the call that waits, for an outer frame).
 */
static struct vm_function *
interpreter_incumbent_frame(
	const struct vm_heap *heap,
	const struct interpreter *floor,
	int for_realm,
	struct vm_realm **frame_realm,
	uint32_t *position)
{
	const struct vm_script_source *script;
	const struct interpreter *run;
	struct vm_function *function;
	uint32_t base;
	uint32_t caller;
	uint32_t pc;

	/* The runs from the innermost out, each from its running frame to its entry frame. */
	for (run = heap->running; run != NULL && run != floor; run = run->heap_outer) {
		base = run->base;
		pc = run->pc;
		for (;;) {
			function = interpreter_function(run->realm, base);
			if (function->code == NULL || (function->code->flags & VM_CODE_BROWSER) == 0U) {
				script = for_realm ? vm_script_source_of(function->source) : NULL;
				if (script == NULL || (script->flags & VM_SOURCE_NO_SCRIPT) == 0U) {
					*frame_realm = run->realm;
					if (position != NULL)
						*position = pc;
					return function;
				}
			}
			caller = (uint32_t)run->realm->stack[base + FRAME_CALLER];
			if (caller == 0U)
				break;
			pc = (uint32_t)run->realm->stack[base + FRAME_RETURN];
			base = caller - 1U;
			pc -= interpreter_call_words(interpreter_function(run->realm, base)->code);
		}
	}

	/* No page's script runs since the callback began. */
	*frame_realm = NULL;
	return NULL;
}

/*
 * Tells the incumbent realm (HTML's incumbent settings object): the realm of the innermost frame of a page's script
 * (code that is not the browser's own, nor eval's code that is no script's) on the stack of any realm of the heap, else
 * the realm of the script that queued the callback that is running, else NULL.
 */
struct vm_realm *
vm_incumbent_realm(
	const struct vm_heap *heap)
{
	struct vm_function *function;
	struct vm_realm *frame_realm;

	/* The page's frame, if any. */
	function = interpreter_incumbent_frame(heap, heap->incumbent_floor, 1, &frame_realm, NULL);
	if (function != NULL)
		return function->realm != NULL ? function->realm : frame_realm;

	/* No page's script runs since the callback began. */
	return heap->incumbent;
}

/*
 * Tells the source metadata (an opaque value, as function->source is) of the innermost frame of a page's script on the
 * stack of any realm of the heap; a frame of code that is no script's is not gone past, so what it imports has no trust.
 * It is undefined when that frame has none, and when no page's script runs: what imports from there has no trust.
 */
vm_value
vm_incumbent_source(
	const struct vm_heap *heap)
{
	struct vm_function *function;
	struct vm_realm *frame_realm;

	/* The page's frame, if any. */
	function = interpreter_incumbent_frame(heap, heap->incumbent_floor, 0, &frame_realm, NULL);
	if (function != NULL)
		return function->source;

	/* No page's script runs since the callback began. */
	return VM_VALUE_UNDEFINED;
}

/*
 * Tells the source metadata of the innermost frame of a page's script on the whole stack of the heap, past the
 * callback that is running as well: the script whose call led here (which removed a frame, say, and so runs the
 * listeners of another window).  Undefined when no page's script is on the stack.
 */
vm_value
vm_calling_source(
	const struct vm_heap *heap)
{
	struct vm_function *function;
	struct vm_realm *frame_realm;

	/* The innermost page's frame, whatever callback it called into. */
	function = interpreter_incumbent_frame(heap, NULL, 0, &frame_realm, NULL);
	if (function != NULL)
		return function->source;

	/* No page's script is on the stack. */
	return VM_VALUE_UNDEFINED;
}

/*
 * Reports the function of the innermost frame of a page's script (code that is not the browser's own) on the stack of
 * any realm of the heap, and the position of the instruction it stands at, as vm_running_frame does for the realm's
 * innermost frame; NULL when no such frame runs since the callback that is running began.  The line is 0 when the
 * position is not known.
 */
struct vm_function *
vm_incumbent_frame_position(
	const struct vm_heap *heap,
	uint32_t *line,
	uint32_t *column)
{
	struct vm_function *function;
	struct vm_realm *frame_realm;
	uint32_t pc;

	/* No page's script runs. */
	*line = 0;
	*column = 0;
	pc = 0;
	function = interpreter_incumbent_frame(heap, heap->incumbent_floor, 1, &frame_realm, &pc);
	if (function == NULL)
		return NULL;

	/* Succeeded: the function, and where it stands. */
	if (function->code != NULL)
		vm_code_position(function->code, pc, line, column);
	return function;
}

/*
 * Captures the call stack of the realm: its innermost frame first, at most
 * limit frames (and at most INTERPRETER_STACK_MAX).
 *
 * When skip is a function, the frames up to and including its innermost
 * one are left out (none are kept when it is not on the stack, unless how
 * has VM_STACK_SKIP_SOFT: then all are), as Error.captureStackTrace's
 * second argument asks.  A realm with no running bytecode has a trace of no
 * frames.  A small limit is walked once, into a cell made for that many
 * frames; a larger one is counted first, so that the cell has no more room
 * than the frames take.  Returns 0 with the trace, or ENOMEM.
 */
int
vm_stack_capture(
	struct vm_realm *realm,
	uint32_t limit,
	vm_value skip,
	unsigned how,
	struct vm_stack_trace **trace)
{
	struct vm_stack_trace *made;
	size_t mark;
	uint32_t count;
	uint32_t room;
	int callable;
	int found;

	/* The most frames kept. */
	*trace = NULL;
	if (limit > INTERPRETER_STACK_MAX)
		limit = INTERPRETER_STACK_MAX;

	/* Only a function is skipped to. */
	callable = vm_value_is_callable(skip);
	if (!callable)
		skip = VM_VALUE_UNDEFINED;

	/* A large limit: the first walk counts the frames to keep (all of them, when a soft skip is not found). */
	room = limit;
	if (limit > INTERPRETER_STACK_ONE_WALK) {
		found = interpreter_walk(realm, skip, limit, NULL, &count);
		if (!found && (how & VM_STACK_SKIP_SOFT) != 0U) {
			skip = VM_VALUE_UNDEFINED;
			interpreter_walk(realm, skip, limit, NULL, &count);
		}
		room = count;
	}

	/* The cell for them (the walks allocate nothing, so no collection runs until the frames are in it).  The function skipped to is kept over it, for the next walk. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &skip);
	made = vm_heap_alloc(realm->heap, &vm_stack_trace_type, sizeof(*made) + (size_t)room * sizeof(made->frames[0]));
	vm_pin_leave(realm->heap, mark);
	if (made == NULL)
		return ENOMEM;

	/* The walk that fills it, writing no more than the cell has room for (all the frames, when a soft skip is not found). */
	found = interpreter_walk(realm, skip, room, made, &count);
	if (!found && (how & VM_STACK_SKIP_SOFT) != 0U)
		interpreter_walk(realm, VM_VALUE_UNDEFINED, room, made, &count);
	made->count = count;

	/* Succeeded: the trace. */
	*trace = made;
	return 0;
}

/*
 * Clears the unused C stack below the caller while a collection or a large
 * owner is recent, as the interpreter does around its calls.
 *
 * A native function that calls scripts step after step does this before each
 * step: its own calls would otherwise stand on what the step before left
 * there, and the collector would take that for values in use until the step
 * ends.
 */
PORTABLE_NOINLINE void
vm_stack_settle(
	struct vm_heap *heap)
{
	/* The words below this frame, which are those of the frames that ended. */
	interpreter_settle_stack(heap);
}

/*
 * Enters the interpreter from C with an entry frame for a function; the
 * result slot says whether it is a construction.  run is the caller's
 * (empty but for its generator, when it has one, and with its values
 * pinned); its result is the function's result, undefined when it failed.
 */
static int
interpreter_enter(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	uint64_t result_slot,
	vm_value new_target,
	struct interpreter *run)
{
	int status;

	/* The run, which keeps what it is entered with until the frame has it. */
	run->realm = realm;
	run->result = VM_VALUE_UNDEFINED;
	run->slots[0] = vm_value_cell(function);
	run->slots[1] = this_value;
	run->slots[2] = new_target;

	/* A thread a heap is lent to runs no script (counted, to be found). */
	vm_borrower_entry();

	/* Too many entries from C is a stack overflow for the script. */
	if (interpreter_depth_full(realm)) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* Nor may the C stack be nearly used up. */
	status = vm_stack_check(realm);
	if (status != 0)
		return status;

	/* The entry frame: no caller. */
	run->entry = realm->stack_top;
	status = interpreter_push(run, vm_function_of(run->slots[0]), run->slots[1], args, count, 0, 0, result_slot, run->slots[2]);
	if (status != 0)
		return status;
	run->slots[0] = VM_VALUE_UNDEFINED;
	run->slots[1] = VM_VALUE_UNDEFINED;
	run->slots[2] = VM_VALUE_UNDEFINED;

	/* Runs it, one more entry from C while it runs; the exit does the code region's waiting work. */
	realm->depth++;
	realm->heap->script_depth++;
	wb_stats_js_enter();
	status = interpreter_run(run);
	wb_stats_js_leave();
	vm_global_ic_flush(realm->heap);
	realm->heap->script_depth--;
	if (vm_jit_tick_due(&realm->heap->jit))
		vm_jit_tick(realm->heap);
	vm_jit_flush_stats(realm->heap);
	realm->depth--;
	if (status != 0) {
		run->result = VM_VALUE_UNDEFINED;
		return status;
	}

	/* Succeeded: the function's result is the run's. */
	return 0;
}

/*
 * Pushes a frame for a bytecode function, which the run goes on in: the
 * header, the arguments in the first registers (undefined for the missing
 * ones), every other register undefined, and the arguments object when the
 * code asks for one.  caller is the caller frame's base plus one (0 for an
 * entry frame); result_slot is the caller's register, with FRAME_CONSTRUCT for
 * new.  When it fails the run is where it was.
 *
 * It may collect: function and the values are read before anything here does,
 * and from the frame afterwards.
 */
static int
interpreter_push(
	struct interpreter *run,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	uint32_t caller,
	uint32_t return_pc,
	uint64_t result_slot,
	vm_value new_target)
{
	struct vm_realm *realm;

	/* A function's entry: a task asked to end or a pending old collection looks here. */
	realm = run->realm;
#if VM_HEAP_NEW
	/* Nothing a collection calls runs a script. */
	assert(!realm->heap->space.collecting);
#endif
	if (portable_atomic_load(&realm->heap->agent->terminate, PORTABLE_RELAXED) != 0U)
		return interpreter_push_look(run, function, this_value, args, count, caller, return_pc, result_slot, new_target);

	/* The ordinary path without polling. */
	return interpreter_push_ready(run, function, this_value, args, count, caller, return_pc, result_slot, new_target);
}

/*
 * Pushes the frame of a function onto the realm's stack after any pending
 * entry check has passed.
 */
static int
interpreter_push_ready(
	struct interpreter *run,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	uint32_t caller,
	uint32_t return_pc,
	uint64_t result_slot,
	vm_value new_target)
{
	struct vm_realm *realm;
	struct vm_code *code;
	vm_value *frame;
	uint32_t base;
	uint32_t size;
	uint32_t index;
	uint32_t result_register;
	int status;

	/* A stub is compiled by its first call, before the frame's size is known. */
	realm = run->realm;
	code = function->code;
	if ((code->flags & VM_CODE_LAZY) != 0U) {
		status = interpreter_push_stub(run, function, this_value, args, count, caller, return_pc, result_slot, new_target);
		return status;
	}

	/* A frame that does not fit is a stack overflow for the script. */
	size = FRAME_HEADER + code->register_count;
	if (size > realm->stack_capacity - realm->stack_top) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* Its slots are committed before they are written; a system that commits no more is an overflow too. */
	if (size > realm->stack_committed - realm->stack_top &&
	    vm_realm_stack_commit(realm, realm->stack_top + size) != 0) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* The frame goes on top of the stack. */
	base = realm->stack_top;
	frame = &realm->stack[base];
	realm->stack_top += size;

	/* The header. */
	result_register = (uint32_t)result_slot;
	interpreter_frame_header(frame, caller, return_pc, vm_value_cell(function), &result_register, result_slot - result_register, &this_value, &count, new_target);

	/* The registers: the arguments, then undefined. */
	for (index = 0; index < code->register_count; index++) {
		frame[FRAME_HEADER + index] = VM_VALUE_UNDEFINED;
		if (index < code->parameter_count && index < count)
			frame[FRAME_HEADER + index] = args[index];
	}

	/* The arguments object in its register, made once the frame is whole (making it may collect; the frame keeps the code). */
	if ((code->flags & VM_CODE_ARGUMENTS) != 0U) {
		status = interpreter_arguments(realm, base, args, count, &frame[FRAME_HEADER + code->arguments_register]);
		if (status != 0) {
			realm->stack_top = base;
			return status;
		}
	}

	/* The entry takes its weight from the code's budget; a budget run out goes to the compilers. */
	code->jit_budget -= realm->heap->jit.call_weight;
	if (code->jit_budget < 0)
		(void)vm_jit_hot(realm, code, VM_JIT_HOT_CALL, 0);

	/* Succeeded: the frame is pushed, and the run goes on at its first instruction. */
	run->base = base;
	run->code = code;
	run->pc = 0;
	return 0;
}

/*
 * Runs vm_loop_look on the cold path of interpreter_push while keeping the
 * unpushed call values pinned, then pushes the frame.
 */
static PORTABLE_NOINLINE int
interpreter_push_look(
	struct interpreter *run,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	uint32_t caller,
	uint32_t return_pc,
	uint64_t result_slot,
	vm_value new_target)
{
	struct vm_heap *heap;
	vm_value kept;
	size_t mark;
	int status;

	/* Pins the three by-value call arguments across any collection vm_loop_look triggers. */
	heap = run->realm->heap;
	mark = vm_pin_enter(heap);
	kept = vm_value_cell(function);
	vm_pin_argument(heap, &kept);
	vm_pin_argument(heap, &this_value);
	vm_pin_argument(heap, &new_target);

	/* Checks termination and runs any due old collection, then pushes the frame. */
	status = vm_loop_look(heap);
	if (status == 0)
		status = interpreter_push_ready(run, vm_function_of(kept), this_value, args, count, caller, return_pc, result_slot, new_target);
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the run goes on in the function. */
	return 0;
}

/*
 * Pushes the frame of a function whose code is a stub: compiles it, then
 * pushes as interpreter_push does.  The compile may collect, and no frame
 * holds the call's values yet, so they are pinned here; it is apart so that
 * the other calls pin nothing.
 */
static PORTABLE_NOINLINE int
interpreter_push_stub(
	struct interpreter *run,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	uint32_t caller,
	uint32_t return_pc,
	uint64_t result_slot,
	vm_value new_target)
{
	struct vm_heap *heap;
	vm_value kept;
	size_t mark;
	int status;

	/* The function (which keeps its realm and its code), the this and new.target; the arguments are where the caller keeps them. */
	heap = run->realm->heap;
	mark = vm_pin_enter(heap);
	kept = vm_value_cell(function);
	vm_pin_argument(heap, &kept);
	vm_pin_argument(heap, &this_value);
	vm_pin_argument(heap, &new_target);

	/* The compile, then the frame, whose size the code now has. */
	status = interpreter_materialize(function->realm, function->code);
	if (status == 0)
		status = interpreter_push(run, vm_function_of(kept), this_value, args, count, caller, return_pc, result_slot, new_target);

	/* The frame has the values, or nobody needs them. */
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the run goes on in the function. */
	return 0;
}

/* Tells whether the interpreter is entered from C as often as it may be (a few times more while the realm has its headroom). */
static int
interpreter_depth_full(
	const struct vm_realm *realm)
{
	unsigned most;

	/* The limit, raised while the realm has the room kept back from scripts. */
	most = INTERPRETER_DEPTH_MAX;
	if (realm->headroom)
		most += INTERPRETER_DEPTH_RESERVE;
	return realm->depth >= most;
}

/*
 * Compiles a stub, the code of a function, at the function's first call.  The
 * realm is the function's own (not the caller's).  It may collect: the caller
 * keeps the function.  Returns 0 with the code filled in, or what the compile
 * (or the stack's room) reported, with the stub as it was.
 */
static int
interpreter_materialize(
	struct vm_realm *realm,
	struct vm_code *code)
{
	int status;

	/* A realm without a compiler for stubs cannot have made one. */
	if (realm->lazy_compile == NULL)
		return EINVAL;

	/* The compile runs wherever the call is: native work must not be nearly out of its room (the parser and the compiler use the half that is left). */
	status = vm_stack_check(realm);
	if (status != 0)
		return status;

	/* The compile. */
	status = realm->lazy_compile(realm, code);
	if (status != 0)
		return status;

	/* A compile that reports success has filled the stub in: its frame is sized from the code. */
	if ((code->flags & VM_CODE_LAZY) != 0U)
		return EINVAL;
	return 0;
}

/*
 * Makes the arguments object of the call whose frame is at base, in the
 * frame's register for it: an object from Object.prototype with the
 * arguments as its elements, its length, and (for sloppy code) the function
 * as callee.  It does not follow the parameters by itself: sloppy code with
 * plain parameters then runs map_arguments, which makes the object follow
 * them.  A call that fails leaves the register to the frame's end.
 */
static int
interpreter_arguments(
	struct vm_realm *realm,
	uint32_t base,
	const vm_value *args,
	unsigned count,
	vm_value *arguments)
{
	struct vm_heap *heap;
	const vm_value *frame;
	vm_value value;
	vm_key key;
	size_t mark;
	unsigned index;
	int error;

	/* What a property gets is read in the call that defines it, which may collect. */
	heap = realm->heap;
	frame = &realm->stack[base];
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &value);

	/* The object, with room for the arguments. */
	error = vm_object_new_arguments(heap, realm->object_prototype, count, arguments);
	if (error != 0)
		goto cleanup;

	/* Each argument as an element. */
	for (index = 0; index < count; index++) {
		error = vm_property_put_own(heap, arguments, vm_value_int32((int32_t)index), &args[index], VM_PROPERTY_DEFAULT);
		if (error != 0)
			goto cleanup;
	}

	/* The length: writable and configurable, not enumerable. */
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);
	value = vm_value_int32((int32_t)count);
	error = vm_property_put_own(heap, arguments, key, &value, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Symbol.iterator: Array.prototype.values, once the built-ins exist. */
	if (realm->intrinsics[VM_INTRINSIC_ARRAY_VALUES] != NULL) {
		value = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ARRAY_VALUES]);
		error = vm_property_put_own(heap, arguments, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &value,
		    VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
		if (error != 0)
			goto cleanup;
	}

	/* callee, whose key is an atom, which lives as long as the heap. */
	key = vm_key_from_ascii(heap, "callee");
	if (key == VM_VALUE_EMPTY) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The function for sloppy code, an accessor that throws for strict code (once the realm has one). */
	if ((vm_function_of(frame[FRAME_FUNCTION])->code->flags & VM_CODE_STRICT) == 0U) {
		error = vm_property_put_own(heap, arguments, key, &frame[FRAME_FUNCTION], VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	} else if (realm->intrinsics[VM_INTRINSIC_THROW_TYPE_ERROR] != NULL) {
		value = vm_value_cell(realm->intrinsics[VM_INTRINSIC_THROW_TYPE_ERROR]);
		error = vm_accessor_new(heap, value, value, &value);
		if (error == 0)
			error = vm_property_put_own(heap, arguments, key, &value, VM_PROPERTY_ACCESSOR);
	}

cleanup:
	/* The object has the values, or it is not used. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the arguments object is in its register. */
	return 0;
}

/* Runs instructions until the entry frame returns, an exception leaves the run, or something fails. */
static int
interpreter_run(
	struct interpreter *run)
{
	int status;

	/* This is the realm's innermost run until it ends; the one it was entered from is outside it. */
	run->outer = run->realm->running;
	run->realm->running = run;
	run->heap_outer = run->realm->heap->running;
	run->realm->heap->running = run;

	/* The instructions, frame after frame. */
	status = interpreter_loop(run);

	/* The run is over: the run it was entered from is the innermost again. */
	run->realm->running = run->outer;
	run->realm->heap->running = run->heap_outer;
	return status;
}

/*
 * The loop of a run.  The running frame's code, constants, registers and pc
 * are kept in locals; the loop finishes the common instructions itself (the
 * moves, the jumps, the operators on int32s and numbers, + on two strings,
 * the environments' slots, the property instructions' caches, an element
 * of an array and the calls of a few intrinsics) and hands any other
 * instruction, and any of these whose operands it does not take, to
 * interpreter_step with the pc written back to the run.  Before anything
 * that can throw, call script or collect, run->pc is the instruction's
 * offset, as interpreter_step has it.  After the step or a failure the locals
 * are read again from the run, whose frame may have changed.  An
 * instruction's width is its opcode's word and its operands (vm_opcodes).
 * What the loop finishes means what interpreter_step and the operators give
 * for the same operands: a change to one is made to both.
 *
 * While the compilers' use is measured (BROWSER_JIT_MEASURE) the loop
 * finishes none: the step runs every instruction, as before the loop
 * finished any, and each is counted to its frame's code unit
 * (interpreter_tally).  The choice is made once a frame, so the loop's own
 * instructions cost nothing more.
 *
 * A frame whose code unit the just-in-time compilers hold a state of is
 * offered to its machine code first (vm_jit_run), each time the locals are
 * read: after a call, a return, an exception's handler and every step.  The
 * code runs what it has templates for and has each other instruction's own
 * function run it; only an instruction the stress of the tests leaves comes
 * back as INTERPRETER_STEP and runs by the same call of interpreter_step as
 * the loop's own.  That call is the only one, so the compiler can keep the
 * step inside the loop.  The dispatcher reports into a variable of its own
 * (jit_status): its address leaves the function, which the loop's status
 * must not, or every step would write it to memory.
 */
static int
interpreter_loop(
	struct interpreter *run)
{
	struct vm_realm *realm;
	struct vm_code *code;
	const uint32_t *words;
	const uint32_t *op;
	const vm_value *constants;
	vm_value *registers;
	vm_value left;
	vm_value right;
	vm_value value;
	double left_number;
	double right_number;
	int64_t wide;
	int32_t whole;
	uint32_t shifted;
	uint32_t pc;
	uint32_t asked;
	int numbers;
	int truth;
	int native;
	int slow;
	int status;
	int measured;
	int own;
	int compiled;
	int jitted;
	int jit_status;
	struct interpreter_tally tally;

	/* Whether the compilers' use is measured, and its segment, which no frame has yet. */
	realm = run->realm;
	measured = 0;
	if (realm->heap->jit.config.measure != 0U)
		measured = 1;
	tally.code = NULL;
	tally.base = 0;
	tally.count = 0;

	/*
	 * Whether the compilers are on.  A heap turns them on before its first
	 * code unit only, and what a disable leaves behind vm_jit_run refuses, so
	 * one look a run is enough.
	 */
	compiled = 0;
	if (realm->heap->jit.mode != VM_JIT_MODE_OFF)
		compiled = 1;

	/* Frame after frame: the running frame read into the locals, then its instructions. */
	for (;;) {
		code = run->code;

		/* WebAssembly's frames run in a loop of their own until the run's entry frame returned or something failed. */
		if ((code->flags & VM_CODE_WASM) != 0U) {
			status = vm_raw_run(run);
			if (interpreter_loop_tail(run, &status) != 0) {
				if (measured)
					interpreter_tally_end(run, &tally);
				return status;
			}
			continue;
		}
		words = code->words;
		constants = code->constants;
		registers = &realm->stack[run->base + FRAME_HEADER];
		pc = run->pc;

		/*
		 * Who runs the frame from here.  While measured the step runs the
		 * instruction, counted first.  A unit with a state of the compilers
		 * is offered to its machine code: what that leaves to the step the
		 * step runs, and any other status goes to the tail as it is.
		 * Machine code goes from one unit's code to another's, so once it
		 * returned 1 the loop's code, words, constants, registers and pc
		 * are the offered frame's: none is used until read from run again.
		 * Otherwise the loop finishes instructions itself (own).
		 */
		slow = 1;
		own = 1;
		if (measured) {
			interpreter_tally(run, &tally);
			own = 0;
		} else if (compiled != 0 && code->jit != NULL) {
			jitted = vm_jit_run(run, &jit_status);
			if (jitted) {
				own = 0;
				if (jit_status == INTERPRETER_STEP) {
					pc = run->pc;
				} else {
					status = jit_status;
					slow = 0;
				}
			}
		}

		/* Instruction after instruction while the loop finishes them itself. */
		while (own) {
			op = &words[pc];

			/*
			 * The instruction, when the loop can finish it.  slow stays
			 * set for one the step is to run; a failure here clears it
			 * and leaves the status, which ends this frame's locals.
			 */
			slow = 1;
			switch (op[0]) {
			case VM_OP_NOP:
				pc += 1U;
				continue;
			case VM_OP_LOOP_HINT:
				/* A loop's head goes on at once while nobody asks for an end and the budget lasts (as the machine code does). */
				asked = portable_atomic_load(&realm->heap->agent->terminate, PORTABLE_RELAXED);
				if (asked == 0U && code->jit_budget > 0) {
					code->jit_budget -= 1;
					pc += 1U;
					continue;
				}

				/* Else it is looked at apart, with run->pc at it. */
				run->pc = pc;
				status = interpreter_loop_head(run);
				if (status == 0) {
					pc += 1U;
					continue;
				}

				/* The frame is looked at again from its head (the compilers have code for it), or the run ends. */
				if (status == INTERPRETER_AGAIN)
					status = 0;
				slow = 0;
				break;
			case VM_OP_MOV:
				registers[op[1]] = registers[op[2]];
				pc += 3U;
				continue;
			case VM_OP_LOAD_CONST:
				registers[op[1]] = constants[op[2]];
				pc += 3U;
				continue;
			case VM_OP_LOAD_INT:
				/* The operand's bits are the int32. */
				registers[op[1]] = vm_value_int32((int32_t)op[2]);
				pc += 3U;
				continue;
			case VM_OP_LOAD_EMPTY:
				registers[op[1]] = VM_VALUE_EMPTY;
				pc += 2U;
				continue;
			case VM_OP_JUMP:
				pc += op[1];
				continue;
			case VM_OP_JUMP_IF_TRUE:
			case VM_OP_JUMP_IF_FALSE:
				/* The register's truth (ToBoolean). */
				truth = interpreter_truth(registers[op[1]]);

				/* The jump is taken when the truth is the one the instruction names. */
				if (op[0] == VM_OP_JUMP_IF_FALSE)
					truth = !truth;
				if (truth) {
					pc += op[2];
				} else {
					pc += 3U;
				}

				/* The run goes on from there. */
				continue;
			case VM_OP_IS_NULLISH:
				/* Strictly undefined or null: an HTMLDDA object is neither. */
				value = registers[op[2]];
				truth = 0;
				if (value == VM_VALUE_UNDEFINED ||
				    value == VM_VALUE_NULL ||
				    value == VM_VALUE_EMPTY)
					truth = 1;

				/* The truth as a boolean value. */
				registers[op[1]] = vm_value_boolean(truth);
				pc += 3U;
				continue;
			case VM_OP_NOT:
				/* The register's truth, negated as a boolean value. */
				truth = interpreter_truth(registers[op[2]]);
				registers[op[1]] = vm_value_boolean(!truth);
				pc += 3U;
				continue;
			case VM_OP_STRICT_EQ:
				/* Two int32s compare by their bits. */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = vm_arith_int32s(left, right);
				if (numbers) {
					truth = 0;
					if (left == right)
						truth = 1;
				} else {
					/* Anything else by the general comparison, which cannot fail. */
					truth = vm_strict_equals(left, right);
				}

				/* The truth as a boolean value. */
				registers[op[1]] = vm_value_boolean(truth);
				pc += 4U;
				continue;
			case VM_OP_ADD:
			case VM_OP_SUB:
				/* Two int32s give an exact sum or difference, an int32 when it is one. */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = vm_arith_int32s(left, right);
				if (numbers) {
					wide = (int64_t)vm_value_as_int32(left);
					if (op[0] == VM_OP_ADD) {
						wide += (int64_t)vm_value_as_int32(right);
					} else {
						wide -= (int64_t)vm_value_as_int32(right);
					}

					/* The result, an int32 when it fits. */
					registers[op[1]] = vm_arith_whole(wide);
					pc += 4U;
					continue;
				}

				/* Two strings join (out of the loop, which they would slow); anything else that is no two numbers is the step's. */
				numbers = interpreter_numbers(left, right);
				if (!numbers) {
					if (op[0] != VM_OP_ADD)
						break;
					run->pc = pc;
					status = interpreter_join(run, op, registers);
					if (status == INTERPRETER_SLOW)
						break;
					if (status != 0) {
						slow = 0;
						break;
					}
					pc += 4U;
					continue;
				}

				/* Two numbers give their double's. */
				left_number = vm_value_as_number(left);
				right_number = vm_value_as_number(right);
				if (op[0] == VM_OP_ADD) {
					registers[op[1]] = vm_value_number(left_number + right_number);
				} else {
					registers[op[1]] = vm_value_number(left_number - right_number);
				}

				/* The next instruction. */
				pc += 4U;
				continue;
			case VM_OP_MUL:
			case VM_OP_DIV:
				/* Two numbers: the double's product or quotient, as the general path computes it. */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = interpreter_numbers(left, right);
				if (!numbers)
					break;
				left_number = vm_value_as_number(left);
				right_number = vm_value_as_number(right);
				if (op[0] == VM_OP_MUL) {
					registers[op[1]] = vm_value_number(left_number * right_number);
				} else {
					registers[op[1]] = vm_value_number(left_number / right_number);
				}

				/* The next instruction. */
				pc += 4U;
				continue;
			case VM_OP_MOD:
				/* A non-negative int32 by a positive one: the remainder is an int32 (no -0). */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = vm_arith_int32s(left, right);
				if (!numbers)
					break;
				if (vm_value_as_int32(left) < 0 || vm_value_as_int32(right) <= 0)
					break;
				registers[op[1]] = vm_value_int32(vm_value_as_int32(left) % vm_value_as_int32(right));
				pc += 4U;
				continue;
			case VM_OP_BIT_AND:
			case VM_OP_BIT_OR:
			case VM_OP_BIT_XOR:
			case VM_OP_SHL:
			case VM_OP_SAR:
			case VM_OP_SHR:
				/* Two int32s: the bitwise operator on them (a shift's count on its low five bits). */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = vm_arith_int32s(left, right);
				if (!numbers)
					break;
				whole = vm_value_as_int32(left);
				shifted = (uint32_t)vm_value_as_int32(right) & 31U;
				registers[op[1]] = vm_arith_bitwise(op[0], whole, vm_value_as_int32(right), shifted);
				pc += 4U;
				continue;
			case VM_OP_LESS:
			case VM_OP_LESS_EQ:
			case VM_OP_GREATER:
			case VM_OP_GREATER_EQ:
				/* Two numbers compare as doubles (a NaN makes every relation false); an int32 is exact as one. */
				left = registers[op[2]];
				right = registers[op[3]];
				numbers = interpreter_numbers(left, right);
				if (!numbers)
					break;
				truth = vm_arith_relation(op[0], left, right);
				registers[op[1]] = vm_value_boolean(truth);
				pc += 4U;

				/* A conditional jump on the result that follows is taken at once. */
				if (pc + 3U <= code->word_count &&
				    op[5] == op[1] &&
				    (op[4] == VM_OP_JUMP_IF_FALSE ||
				     op[4] == VM_OP_JUMP_IF_TRUE)) {
					if (op[4] == VM_OP_JUMP_IF_FALSE)
						truth = !truth;
					if (truth) {
						pc += op[6];
					} else {
						pc += 3U;
					}
				}

				/* The run goes on from there. */
				continue;
			case VM_OP_INC:
			case VM_OP_DEC:
				/* Only a number; anything else is the step's. */
				value = registers[op[2]];
				numbers = vm_value_is_number(value);
				if (!numbers)
					break;

				/* An int32 away from its limit stays one. */
				numbers = vm_value_is_int32(value);
				if (numbers) {
					wide = (int64_t)vm_value_as_int32(value);
					if (op[0] == VM_OP_INC) {
						wide++;
					} else {
						wide--;
					}

					/* The result, an int32 when it fits. */
					registers[op[1]] = vm_arith_whole(wide);
					pc += 3U;
					continue;
				}

				/* A double's is a double's. */
				left_number = vm_value_as_double(value);
				if (op[0] == VM_OP_INC) {
					registers[op[1]] = vm_value_number(left_number + 1.0);
				} else {
					registers[op[1]] = vm_value_number(left_number - 1.0);
				}

				/* The next instruction. */
				pc += 3U;
				continue;
			case VM_OP_TO_NUMBER:
			case VM_OP_TO_NUMERIC:
				/* An int32 is its own ToNumber and ToNumeric; a double is the step's, which makes the number's value. */
				value = registers[op[2]];
				numbers = vm_value_is_int32(value);
				if (!numbers)
					break;
				registers[op[1]] = value;
				pc += 3U;
				continue;
			case VM_OP_GET_ENV:
				/* A slot of an environment that has it; anything else is the step's to report. */
				status = interpreter_quick(run, VM_OP_GET_ENV, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 5U;
				continue;
			case VM_OP_PUT_ENV:
				/* A write to such a slot. */
				status = interpreter_quick(run, VM_OP_PUT_ENV, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 5U;
				continue;
			case VM_OP_GET_PROP:
				/* A string's length, or the read through the instruction's cache, which may call a getter. */
				run->pc = pc;
				status = interpreter_quick(run, VM_OP_GET_PROP, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 4U;
				continue;
			case VM_OP_PUT_PROP:
				/* The write through the instruction's cache, which may call a setter. */
				run->pc = pc;
				status = interpreter_quick(run, VM_OP_PUT_PROP, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 4U;
				continue;
			case VM_OP_GET_GLOBAL:
				/* The global's read through the instruction's cache. */
				run->pc = pc;
				status = interpreter_quick(run, VM_OP_GET_GLOBAL, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 3U;
				continue;
			case VM_OP_PUT_GLOBAL:
				/* The global's write through the instruction's cache (strict code may not make one). */
				run->pc = pc;
				status = interpreter_quick(run, VM_OP_PUT_GLOBAL, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 3U;
				continue;
			case VM_OP_CALL:
				/* A call of an intrinsic on operands that need only its answer (out of the loop); any other call, a bytecode function's at once, is the step's. */
				native = interpreter_native(registers[op[2]]);
				if (!native)
					break;
				run->pc = pc;
				status = interpreter_intrinsic(run, op, registers);
				if (status != 0)
					break;
				pc += INTERPRETER_CALL_WORDS;
				continue;
			case VM_OP_GET_ELEM:
				/* An element an ordinary object or array has at an index key; anything else is the step's. */
				status = interpreter_quick(run, VM_OP_GET_ELEM, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 4U;
				continue;
			case VM_OP_LOOSE_EQ:
				/* Numbers compare as numbers, and null or undefined beside a primitive that is no string; anything else by the general comparison. */
				truth = interpreter_loose(registers[op[2]], registers[op[3]]);
				if (truth < 0)
					break;
				registers[op[1]] = vm_value_boolean(truth);
				pc += 4U;
				continue;
			case VM_OP_NEG:
				/* A number's negation (zero gives -0, a double). */
				value = registers[op[2]];
				numbers = vm_value_is_number(value);
				if (!numbers)
					break;
				registers[op[1]] = vm_value_number(-vm_value_as_number(value));
				pc += 3U;
				continue;
			case VM_OP_BIT_NOT:
				/* An int32's complement. */
				value = registers[op[2]];
				numbers = vm_value_is_int32(value);
				if (!numbers)
					break;
				registers[op[1]] = vm_value_int32(~vm_value_as_int32(value));
				pc += 3U;
				continue;
			case VM_OP_CHECK_INIT:
				/* A binding whose declaration ran goes on; the empty value is the step's ReferenceError. */
				status = interpreter_quick(run, VM_OP_CHECK_INIT, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 3U;
				continue;
			case VM_OP_LOAD_CLOSURE_ENV:
				/* The running function's environment. */
				status = interpreter_quick(run, VM_OP_LOAD_CLOSURE_ENV, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 2U;
				continue;
			case VM_OP_LOAD_THIS:
				/* The this value as it is; the rest is the step's. */
				status = interpreter_quick(run, VM_OP_LOAD_THIS, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 2U;
				continue;
			case VM_OP_PUT_ELEM:
				/* An element an ordinary object or array has takes the value. */
				status = interpreter_quick(run, VM_OP_PUT_ELEM, op, registers);
				if (status != 0) {
					if (status != INTERPRETER_SLOW)
						slow = 0;
					break;
				}
				pc += 4U;
				continue;
			default:
				break;
			}

			/* An instruction for the step, or a failure: either way the frame may change. */
			break;
		}

		/* An instruction the loop did not finish runs by the general step. */
		if (slow) {
			run->pc = pc;
			status = interpreter_step(run);
		}

		/* What the frame's instructions ended with: the locals are read again, or the run ends with its last segment counted. */
		if (interpreter_loop_tail(run, &status) != 0) {
			if (measured)
				interpreter_tally_end(run, &tally);
			return status;
		}
	}
}

/*
 * Finishes what a loop of a run met when a frame's instructions stopped:
 * with a status of 0 the loop goes on with the frame now running, the
 * entry frame's return ends the run with 0, an exception goes to its handler
 * or leaves the run (a task asked to end finds none), and anything else ends
 * the run and drops its frames.  Returns 0 when the loop goes on, else 1 with
 * what the run returns in *status.
 */
static int
interpreter_loop_tail(
	struct interpreter *run,
	int *status)
{
	/* The run goes on: the frame is read again. */
	if (*status == 0)
		return 0;

	/* The entry frame returned. */
	if (*status == INTERPRETER_DONE) {
		*status = 0;
		return 1;
	}

	/* An exception looks for a handler; without one it leaves the run. */
	if (*status == VM_THROWN) {
		*status = interpreter_unwind(run);
		if (*status == 0)
			return 0;
		if (*status == VM_THROWN)
			return 1;
	}

	/* Anything else ends the run and drops its frames. */
	run->realm->stack_top = run->entry;
	return 1;
}

/* How far a frame's return pc is past the call instruction of its caller's code. */
static __inline uint32_t
interpreter_call_words(
	const struct vm_code *code)
{
	/* WebAssembly's frames keep the start of the calling instruction, whose lengths differ. */
	if ((code->flags & VM_CODE_WASM) != 0U)
		return 0;

	/* A call or construct instruction. */
	return INTERPRETER_CALL_WORDS;
}

/*
 * Counts the instruction a measured run is about to run (BROWSER_JIT_MEASURE)
 * to its segment.  A frame other than the segment's ends the segment, and so
 * does a loop's head, before the head's budget is counted, so that a point
 * the head makes the unit reach counts only the instructions after it.  A
 * call stays in its caller's segment and the callee's entry, counted by its
 * push, comes after.  A segment's code needs nothing to keep it: its frame
 * does until the frame is dropped, and nothing collects between that and the
 * next instruction, or the run's end, where the segment is counted.  Nor is
 * a code unit ever moved.
 */
static PORTABLE_NOINLINE void
interpreter_tally(
	struct interpreter *run,
	struct interpreter_tally *tally)
{
	struct vm_heap *heap;

	/* A frame other than the segment's ends it and begins its own. */
	heap = run->realm->heap;
	if (run->code != tally->code || run->base != tally->base) {
		interpreter_tally_end(run, tally);
		tally->code = run->code;
		tally->base = run->base;
	}

	/* A loop's head ends it too. */
	if (run->code->words[run->pc] == VM_OP_LOOP_HINT) {
		vm_jit_measure_segment(heap, tally->code, tally->count);
		tally->count = 0;
	}

	/* The instruction. */
	tally->count++;
}

/* Counts a measured run's segment to its code unit and leaves it empty, with no frame. */
static void
interpreter_tally_end(
	struct interpreter *run,
	struct interpreter_tally *tally)
{
	/* A segment that began. */
	if (tally->code != NULL)
		vm_jit_measure_segment(run->realm->heap, tally->code, tally->count);

	/* Empty. */
	tally->code = NULL;
	tally->base = 0;
	tally->count = 0;
}

/* Tells a value's truth (ToBoolean), the constants and int32s without a call. */
static int
interpreter_truth(
	vm_value value)
{
	int integer;
	int truth;

	/* true, and the false constants. */
	if (value == VM_VALUE_TRUE)
		return 1;
	if (value == VM_VALUE_FALSE ||
	    value == VM_VALUE_UNDEFINED ||
	    value == VM_VALUE_NULL)
		return 0;

	/* An int32 is true unless zero. */
	integer = vm_value_is_int32(value);
	if (integer) {
		if (vm_value_as_int32(value) != 0)
			return 1;
		return 0;
	}

	/* Anything else by the general conversion. */
	truth = vm_to_boolean(value);
	return truth;
}

/* Tells whether two values are both numbers (int32s or doubles). */
static int
interpreter_numbers(
	vm_value left,
	vm_value right)
{
	int left_number;
	int right_number;

	/* Each one's tag. */
	left_number = vm_value_is_number(left);
	right_number = vm_value_is_number(right);
	if (left_number && right_number)
		return 1;

	/* At least one is not. */
	return 0;
}

/*
 * Compares two values with == when no conversion is needed: 1 or 0, or -1
 * when the general comparison must (a string beside a number, an object,
 * a symbol or a BigInt).
 */
static int
interpreter_loose(
	vm_value left,
	vm_value right)
{
	int left_nullish;
	int right_nullish;
	int simple;
	int numbers;
	int booleans;

	/* Two numbers compare by value (a NaN equals nothing). */
	numbers = interpreter_numbers(left, right);
	if (numbers) {
		if (vm_value_as_number(left) == vm_value_as_number(right))
			return 1;
		return 0;
	}

	/* null and undefined equal each other. */
	left_nullish = 0;
	if (left == VM_VALUE_NULL || left == VM_VALUE_UNDEFINED)
		left_nullish = 1;
	right_nullish = 0;
	if (right == VM_VALUE_NULL || right == VM_VALUE_UNDEFINED)
		right_nullish = 1;
	if (left_nullish && right_nullish)
		return 1;

	/* null or undefined on the left equals no number or boolean. */
	if (left_nullish) {
		simple = vm_value_is_number(right);
		if (!simple)
			simple = vm_value_is_boolean(right);
		if (simple)
			return 0;
	}

	/* Nor beside null or undefined on the right. */
	if (right_nullish) {
		simple = vm_value_is_number(left);
		if (!simple)
			simple = vm_value_is_boolean(left);
		if (simple)
			return 0;
	}

	/* Two booleans compare as they are. */
	booleans = vm_value_is_boolean(left);
	if (booleans)
		booleans = vm_value_is_boolean(right);
	if (booleans) {
		if (left == right)
			return 1;
		return 0;
	}

	/* Anything else converts. */
	return -1;
}

/* Tells whether a value is an object of the plain cell types (an ordinary object, an array or a function). */
static int
interpreter_is_plain_object(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only a cell. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* Of those types. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_object_type ||
	    cell->type == &vm_array_type ||
	    cell->type == &vm_function_type)
		return 1;
	return 0;
}

/*
 * Finishes one of the instructions that the loop and the machine code's
 * functions both run at once, when its operands are the common ones: 0 with the
 * result in its register, INTERPRETER_SLOW with nothing written when the
 * instruction is the step's, or the status of a call that failed.  The
 * opcode is a constant at every call, so that only its case is left there.
 * run->pc is the instruction's for a property's and a global's.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_quick(
	struct interpreter *run,
	uint32_t opcode,
	const uint32_t *op,
	vm_value *registers)
{
	struct vm_realm *realm;
	struct vm_object *object;
	struct vm_string *string;
	struct vm_function *function;
	struct vm_env *env;
	vm_value *slots;
	const vm_value *constants;
	vm_value value;
	vm_value key;
	vm_value length_key;
	uint32_t index;
	uint32_t hops;
	int strict;
	int plain;
	int status;

	/* The realm of the run. */
	realm = run->realm;

	/* The instruction. */
	switch (opcode) {
	case VM_OP_GET_ENV:
	case VM_OP_PUT_ENV:
		/* The environment register and the hops and slot: put_env has its environment first. */
		if (opcode == VM_OP_GET_ENV) {
			value = registers[op[2]];
			hops = op[3];
			index = op[4];
		} else {
			value = registers[op[1]];
			hops = op[2];
			index = op[3];
		}

		/* The environment hops out that has the slot; anything else is the step's to report. */
		env = interpreter_env_holder(value, hops, index);
		if (env == NULL)
			return INTERPRETER_SLOW;

		/* The read, or the write with the collector's barrier (no value is read before a call, which would leave it in the loop's frame). */
		slots = vm_env_slots(env);
		if (opcode == VM_OP_GET_ENV) {
			registers[op[1]] = slots[index];
		} else {
			vm_write(realm->heap, env, &slots[index], registers[op[4]]);
		}
		return 0;
	case VM_OP_GET_PROP:
		/* A string's length is read at once. */
		constants = run->code->constants;
		key = constants[op[3]];
		length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
		if (key == length_key) {
			string = interpreter_string(registers[op[2]]);
			if (string != NULL) {
				registers[op[1]] = vm_value_int32((int32_t)string->length);
				return 0;
			}
		}

		/* The read through the instruction's cache, which may call a getter. */
		status = vm_get_cached(realm, run->code, run->pc, &registers[op[2]], key, &run->slots[0]);

		/* The value read goes to its register, unless the read failed. */
		value = interpreter_take(run, 0U);
		if (status == 0)
			registers[op[1]] = value;
		return status;
	case VM_OP_PUT_PROP:
		/* The write through the instruction's cache, which may call a setter. */
		constants = run->code->constants;
		strict = interpreter_is_strict(run);
		status = vm_set_cached(realm, run->code, run->pc, &registers[op[1]], constants[op[2]], registers[op[3]], strict);
		return status;
	case VM_OP_GET_GLOBAL:
		/* The global's read through the instruction's cache. */
		constants = run->code->constants;
		status = vm_get_global_cached(realm, run->code, run->pc, constants[op[2]], 0, &run->slots[0]);

		/* The value read goes to its register, unless the read failed. */
		value = interpreter_take(run, 0U);
		if (status == 0)
			registers[op[1]] = value;
		return status;
	case VM_OP_PUT_GLOBAL:
		/* The global's write through the instruction's cache (strict code may not make one). */
		constants = run->code->constants;
		strict = interpreter_is_strict(run);
		status = vm_put_global_cached(realm, run->code, run->pc, constants[op[1]], registers[op[2]], strict);
		return status;
	case VM_OP_GET_ELEM:
		/* An element an ordinary object or array has at an index key. */
		object = interpreter_element(realm->heap, &registers[op[2]], registers[op[3]], &index);
		if (object == NULL)
			return INTERPRETER_SLOW;
		registers[op[1]] = vm_object_elements(object)[index];
		return 0;
	case VM_OP_PUT_ELEM:
		/* An element an ordinary object or array has takes the value (an element is always a writable data property). */
		object = interpreter_element(realm->heap, &registers[op[1]], registers[op[2]], &index);
		if (object == NULL)
			return INTERPRETER_SLOW;

		/* The write with the collector's barrier. */
		vm_write(realm->heap, object, &vm_object_elements(object)[index], registers[op[3]]);
		return 0;
	case VM_OP_CHECK_INIT:
		/* A binding whose declaration ran goes on; the empty value is the step's ReferenceError. */
		if (registers[op[1]] == VM_VALUE_EMPTY)
			return INTERPRETER_SLOW;
		return 0;
	case VM_OP_LOAD_CLOSURE_ENV:
		/* The running function's environment, undefined for none. */
		function = vm_function_fixed_part(realm->stack[run->base + FRAME_FUNCTION]);
		env = function->env;
		value = VM_VALUE_UNDEFINED;
		if (env != NULL)
			value = vm_value_cell(env);
		registers[op[1]] = value;
		return 0;
	case VM_OP_LOAD_THIS:
		/* An uninitialized this is the step's ReferenceError. */
		value = realm->stack[run->base + FRAME_THIS];
		if (value == VM_VALUE_EMPTY)
			return INTERPRETER_SLOW;

		/* Strict code's this as it is, or an object's in any code; the rest is the step's. */
		strict = interpreter_is_strict(run);
		if (!strict) {
			plain = interpreter_is_plain_object(value);
			if (!plain)
				return INTERPRETER_SLOW;
		}

		/* This value as it is. */
		registers[op[1]] = value;
		return 0;
	default:
		break;
	}

	/* Any other instruction is not one of these. */
	return INTERPRETER_SLOW;
}

/*
 * Runs + on two strings as vm_add runs it, for interpreter_loop: the joined
 * string in the instruction's register, or the failure (the join may throw
 * or collect), or INTERPRETER_SLOW for operands that are no two strings.
 */
static PORTABLE_NOINLINE int
interpreter_join(
	struct interpreter *run,
	const uint32_t *op,
	vm_value *registers)
{
	vm_value joined;
	int status;

	/* Only two strings. */
	if (interpreter_string(registers[op[2]]) == NULL || interpreter_string(registers[op[3]]) == NULL)
		return INTERPRETER_SLOW;

	/* The joined string. */
	status = vm_value_concat(run->realm, registers[op[2]], registers[op[3]], &run->slots[0]);
	joined = interpreter_take(run, 0U);
	if (status != 0)
		return status;
	registers[op[1]] = joined;
	return 0;
}

/*
 * Finishes a call of an intrinsic for interpreter_loop (Math.floor,
 * Math.random and String.prototype.charAt as the realm was made with them)
 * when its operands need no conversion that may call script and give no
 * error: the built-in's value for the same operands in the instruction's
 * register, or INTERPRETER_SLOW for the general call.  It may collect (the
 * operands stay in their registers).
 */
static PORTABLE_NOINLINE int
interpreter_intrinsic(
	struct interpreter *run,
	const uint32_t *op,
	vm_value *registers)
{
	struct vm_realm *realm;
	struct vm_function *function;
	struct vm_string *string;
	struct vm_object *callee;
	vm_value argument;
	vm_value value;
	int32_t position;
	int status;

	/* The callee, a cell, and the first argument (undefined for none). */
	realm = run->realm;
	if (!vm_value_is_cell(registers[op[2]]))
		return INTERPRETER_SLOW;
	callee = vm_object_of(registers[op[2]]);
	argument = VM_VALUE_UNDEFINED;
	if (op[5] != 0U)
		argument = registers[op[4]];

	/* Math.floor of a number: an int32 is its own floor. */
	if (callee == realm->intrinsics[VM_INTRINSIC_MATH_FLOOR]) {
		if (vm_value_is_int32(argument)) {
			registers[op[1]] = argument;
			return 0;
		}
		if (!vm_value_is_number(argument))
			return INTERPRETER_SLOW;
		registers[op[1]] = vm_value_number(floor(vm_value_as_number(argument)));
		return 0;
	}

	/* Math.random: its native needs no frame (it reads no operand and no callee, pins no slot, and throws nothing). */
	if (callee == realm->intrinsics[VM_INTRINSIC_MATH_RANDOM]) {
		function = (struct vm_function *)callee;
		status = function->native(realm, registers[op[3]], &registers[op[4]], op[5], &run->slots[0]);
		value = interpreter_take(run, 0U);
		if (status != 0)
			return INTERPRETER_SLOW;
		registers[op[1]] = value;
		return 0;
	}

	/* String.prototype.charAt on a string at an int32 inside it: the unit's string (the heap's cached one below 256). */
	if (callee == realm->intrinsics[VM_INTRINSIC_STRING_CHAR_AT]) {
		string = interpreter_string(registers[op[3]]);
		if (string == NULL || !vm_value_is_int32(argument))
			return INTERPRETER_SLOW;
		position = vm_value_as_int32(argument);
		if (position < 0 || (uint32_t)position >= string->length)
			return INTERPRETER_SLOW;
		status = vm_string_new_unit(realm->heap, vm_string_at(string, (uint32_t)position), &INTERPRETER_REGISTERS(run)[op[1]]);
		if (status != 0)
			return INTERPRETER_SLOW;
		return 0;
	}

	/* Any other callee is the general call's. */
	return INTERPRETER_SLOW;
}

/* Reports a value's string, or NULL for a value that is no string. */
static struct vm_string *
interpreter_string(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only a cell. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return NULL;

	/* Of the string type. */
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_string_type)
		return NULL;

	/* Succeeded: the string. */
	return (struct vm_string *)cell;
}

/* Reports whether a value is a function with a native (an intrinsic is one), as a call may be finished by interpreter_intrinsic. */
static int
interpreter_native(
	vm_value value)
{
	struct vm_function *function;
	struct vm_cell *cell;
	int is_cell;

	/* Only a cell. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* Of the function type, with a native. */
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_function_type)
		return 0;
	function = vm_function_of(value);
	return function->native != NULL;
}

/*
 * Finds the environment that has a slot, hops out from a register's value:
 * NULL when the value is no environment, or the chain or the environment is
 * too short (the step reports those).
 */
static struct vm_env *
interpreter_env_holder(
	vm_value value,
	uint32_t hops,
	uint32_t index)
{
	struct vm_cell *cell;
	struct vm_env *env;
	int is_cell;

	/* Only an environment's cell. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_env_type)
		return NULL;
	env = (struct vm_env *)cell;

	/* Outwards by the hops. */
	while (env != NULL && hops > 0U) {
		env = env->parent;
		hops--;
	}

	/* One that is there and has the slot. */
	if (env == NULL || index >= env->count)
		return NULL;

	/* Succeeded: the environment. */
	return env;
}

/*
 * Finds the element an ordinary object or array has at an index key: the
 * object, with the index, or NULL when the base is no such object (a typed
 * array, arguments and a String object have native operations), the key no
 * non-negative int32, or no element is there (a hole, or beyond the
 * elements).  An element there is always a writable data property.  The base
 * is in its register, which gets the object in use when it has one that was
 * replaced: that one has room for no element, so only then is it looked at.
 */
static struct vm_object *
interpreter_element(
	struct vm_heap *heap,
	vm_value *base,
	vm_value key,
	uint32_t *index)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int32_t number;
	int integer;
	int is_cell;
	int stale;

	/* A non-negative int32 key on a cell. */
	integer = vm_value_is_int32(key);
	if (!integer)
		return NULL;
	number = vm_value_as_int32(key);
	if (number < 0)
		return NULL;
	is_cell = vm_value_is_cell(*base);
	if (!is_cell)
		return NULL;

again:
	/* An ordinary object or an array, of the plain kinds and without native operations. */
	cell = vm_value_as_cell(*base);
	if (cell->type != &vm_array_type && cell->type != &vm_object_type)
		return NULL;
	object = (struct vm_object *)cell;
	if (object->kind != VM_KIND_ARRAY && object->kind != VM_KIND_OBJECT)
		return NULL;
	if (object->native_operations != NULL)
		return NULL;

	/* An element there, not a hole. */
	*index = (uint32_t)number;
	if (*index >= object->element_capacity) {
		stale = vm_value_is_stale(*base);
		if (!stale)
			return NULL;
		vm_heap_followed(heap);
		vm_object_fix(base);
		goto again;
	}
	if (vm_object_elements(object)[*index] == VM_VALUE_EMPTY)
		return NULL;

	/* Succeeded: the object that has it. */
	return object;
}

/*
 * Finds the object whose own index operations may serve an access with an
 * int32 key: an object with native operations and a non-negative key, with the
 * index, or NULL for anything else.  The base's register gets the object in use before
 * its operations are looked at.
 */
static struct vm_object *
interpreter_hooked(
	struct vm_heap *heap,
	vm_value *base,
	vm_value key,
	uint32_t *index)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int32_t number;
	int is_cell;
	int stale;

	/* A non-negative key on an ordinary object's cell. */
	number = vm_value_as_int32(key);
	if (number < 0)
		return NULL;
	is_cell = vm_value_is_cell(*base);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(*base);
	if (cell->type != &vm_object_type)
		return NULL;

	/* Only the object in use may be read past its header. */
	stale = vm_value_is_stale(*base);
	if (stale) {
		vm_heap_followed(heap);
		vm_object_fix(base);
	}
	object = (struct vm_object *)vm_value_as_cell(*base);
	if (object->native_operations == NULL)
		return NULL;

	/* Succeeded: the object and the index. */
	*index = (uint32_t)number;
	return object;
}

/* Reads base[key] by the object's index operation: 0 with the value in result, INTERPRETER_SLOW with nothing written when the ordinary way has to. */
static int
interpreter_get_index(
	struct vm_heap *heap,
	vm_value *base,
	vm_value key,
	vm_value *result)
{
	struct vm_object *object;
	uint32_t index;
	int handled;

	/* An object that has the operation. */
	object = interpreter_hooked(heap, base, key, &index);
	if (object == NULL)
		return INTERPRETER_SLOW;
	if (object->native_operations->get_index == NULL)
		return INTERPRETER_SLOW;

	/* The operation may leave the access to the ordinary way. */
	handled = object->native_operations->get_index(object, index, result);
	if (!handled)
		return INTERPRETER_SLOW;

	/* Succeeded: the access is done. */
	return 0;
}

/* Writes value to base[key] by the object's index operation: 0 when done, INTERPRETER_SLOW with nothing written when the ordinary way has to. */
static int
interpreter_put_index(
	struct vm_heap *heap,
	vm_value *base,
	vm_value key,
	vm_value value)
{
	struct vm_object *object;
	uint32_t index;
	int handled;

	/* An object that has the operation. */
	object = interpreter_hooked(heap, base, key, &index);
	if (object == NULL)
		return INTERPRETER_SLOW;
	if (object->native_operations->put_index == NULL)
		return INTERPRETER_SLOW;

	/* The operation may leave the access to the ordinary way. */
	handled = object->native_operations->put_index(object, index, value);
	if (!handled)
		return INTERPRETER_SLOW;

	/* Succeeded: the access is done. */
	return 0;
}

/*
 * Runs one instruction: the shared ones and those that jump here, the others
 * by their group.  interpreter_loop finishes the common instructions itself
 * when it can; what it gives must stay what this step gives, so a change to
 * what an instruction means here is made in the loop too.
 */
static int
interpreter_step(
	struct interpreter *run)
{
	const uint32_t *words;
	vm_value *registers;
	uint32_t next;
	int truth;
	int status;

	/* The instruction, the offset after it and the frame's registers. */
	words = run->code->words + run->pc;
	next = run->pc + 1U + vm_opcodes[words[0]].operand_count;
	registers = &run->realm->stack[run->base + FRAME_HEADER];

	/* The shared instructions, and the JavaScript ones that move the pc themselves (an instruction added here is added to interpreter_ops too). */
	switch (words[0]) {
	case VM_OP_NOP:
		run->pc = next;
		return 0;
	case VM_OP_LOOP_HINT:
		status = interpreter_loop_head(run);
		break;
	case VM_OP_MOV:
		registers[words[1]] = registers[words[2]];
		run->pc = next;
		return 0;
	case VM_OP_IS_NULLISH:
		/* Strictly undefined or null: an HTMLDDA object is neither. */
		truth = registers[words[2]] == VM_VALUE_UNDEFINED || registers[words[2]] == VM_VALUE_NULL || registers[words[2]] == VM_VALUE_EMPTY;
		registers[words[1]] = vm_value_boolean(truth);
		run->pc = next;
		return 0;
	case VM_OP_LOAD_CONST:
		registers[words[1]] = run->code->constants[words[2]];
		run->pc = next;
		return 0;
	case VM_OP_LOAD_INT:
		registers[words[1]] = vm_value_int32((int32_t)words[2]);
		run->pc = next;
		return 0;
	case VM_OP_JUMP:
		run->pc += words[1];
		return 0;
	case VM_OP_JUMP_IF_TRUE:
	case VM_OP_JUMP_IF_FALSE:
		/* The jump is taken when the truth is the one the instruction names. */
		truth = vm_to_boolean(registers[words[1]]);
		if (words[0] == VM_OP_JUMP_IF_FALSE)
			truth = !truth;
		if (truth) {
			run->pc += words[2];
		} else {
			run->pc = next;
		}

		/* The run goes on from there. */
		return 0;
	case VM_OP_CALL:
		status = interpreter_call(run, words, registers, next);
		break;
	case VM_OP_CONSTRUCT:
		status = interpreter_construct(run, words, registers, next);
		break;
	case VM_OP_FOR_IN_NEXT:
		status = interpreter_for_in_next(run, words, registers);
		break;
	case VM_OP_FOR_OF_NEXT:
		status = interpreter_for_of_next(run, words, registers);
		break;
	case VM_OP_RETURN:
		status = interpreter_return(run, registers[words[1]]);
		break;
	case VM_OP_THROW:
		status = interpreter_throw(run, registers[words[1]]);
		break;
	case VM_OP_SUSPEND:
	case VM_OP_SUSPEND_RESULT:
	case VM_OP_AWAIT:
		status = interpreter_suspend(run, words, registers, next);
		break;
	default:
		/* The Wasm instructions: br_if sets the pc itself when it jumps. */
		if (words[0] >= VM_OP_I32_CONST && words[0] <= VM_OP_BOX_F64) {
			status = interpreter_step_wasm(run, words, registers);
			return status;
		}

		/* The other JavaScript instructions, all of which go on at the next. */
		status = interpreter_step_js(run, words, registers);
		if (status != 0)
			return status;
		run->pc = next;
		return 0;
	}

	/* The frame is another's, or the run goes on elsewhere in it. */
	if (status == INTERPRETER_AGAIN)
		return 0;
	if (status == INTERPRETER_JUMP) {
		run->pc += words[3];
		return 0;
	}
	if (status != 0)
		return status;

	/* The next instruction. */
	run->pc = next;
	return 0;
}

/*
 * Runs one JavaScript instruction on boxed values; run->pc is not moved.  The
 * step moves it after.  It is kept out of line, or the loop takes the step in
 * whole and grows until it is no longer inlined into interpreter_run.
 */
static PORTABLE_NOINLINE int
interpreter_step_js(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	vm_value value;
	int status;

	/* The operators compute a value into their first register; the rest by what they touch. */
	switch (words[0]) {
	case VM_OP_ADD:
	case VM_OP_SUB:
	case VM_OP_MUL:
	case VM_OP_DIV:
	case VM_OP_MOD:
	case VM_OP_EXP:
	case VM_OP_BIT_AND:
	case VM_OP_BIT_OR:
	case VM_OP_BIT_XOR:
	case VM_OP_SHL:
	case VM_OP_SAR:
	case VM_OP_SHR:
	case VM_OP_LESS:
	case VM_OP_LESS_EQ:
	case VM_OP_GREATER:
	case VM_OP_GREATER_EQ:
	case VM_OP_STRICT_EQ:
	case VM_OP_LOOSE_EQ:
	case VM_OP_INSTANCEOF:
	case VM_OP_IN:
	case VM_OP_NEG:
	case VM_OP_TO_NUMBER:
	case VM_OP_TO_NUMERIC:
	case VM_OP_BIT_NOT:
	case VM_OP_NOT:
	case VM_OP_TYPEOF:
	case VM_OP_INC:
	case VM_OP_DEC:
		/* A failed operator writes nothing (the loop finishes some of them on numbers: keep the two the same). */
		status = interpreter_operator(run->realm, words, registers, &run->slots[0]);
		value = interpreter_take(run, 0U);
		if (status != 0)
			return status;
		registers[words[1]] = value;
		return 0;
	case VM_OP_NEW_OBJECT:
	case VM_OP_NEW_ARRAY:
	case VM_OP_GET_PROP:
	case VM_OP_PUT_PROP:
	case VM_OP_PUT_PROP_STRICT:
	case VM_OP_GET_ELEM:
	case VM_OP_PUT_ELEM:
	case VM_OP_PUT_ELEM_STRICT:
	case VM_OP_DELETE_PROP:
	case VM_OP_DELETE_PROP_STRICT:
	case VM_OP_DELETE_ELEM:
	case VM_OP_DELETE_ELEM_STRICT:
	case VM_OP_DEFINE_PROP:
	case VM_OP_DEFINE_ELEM:
	case VM_OP_DEFINE_GETTER:
	case VM_OP_DEFINE_SETTER:
	case VM_OP_SET_PROTO:
	case VM_OP_ARRAY_PUSH:
	case VM_OP_ARRAY_HOLE:
	case VM_OP_FOR_IN_START:
	case VM_OP_TO_PROPERTY_KEY:
	case VM_OP_NEW_REGEXP:
	case VM_OP_TEMPLATE_OBJECT:
	case VM_OP_TO_STRING:
	case VM_OP_LOAD_EMPTY:
		status = interpreter_property(run, words, registers);
		return status;
	case VM_OP_DELEGATE_START:
	case VM_OP_DELEGATE_STEP:
	case VM_OP_ASYNC_DELEGATE_START:
	case VM_OP_ASYNC_DELEGATE_CALL:
	case VM_OP_ITER_RESULT:
	case VM_OP_ASYNC_ITER_START:
	case VM_OP_CHECK_OBJECT:
	case VM_OP_ITER_START:
	case VM_OP_ITER_NEXT:
	case VM_OP_ITER_REST:
	case VM_OP_ITER_SKIP:
	case VM_OP_ITER_CLOSE:
	case VM_OP_ARRAY_SPREAD:
	case VM_OP_COPY_DATA:
	case VM_OP_OBJECT_REST:
	case VM_OP_CALL_ARRAY:
	case VM_OP_CONSTRUCT_ARRAY:
	case VM_OP_CHECK_COERCIBLE:
	case VM_OP_ARGS_REST:
	case VM_OP_MAP_ARGUMENTS:
		status = interpreter_spread(run, words, registers);
		return status;
	case VM_OP_LOAD_NEW_TARGET:
	case VM_OP_CLASS_SETUP:
	case VM_OP_DEFINE_METHOD:
	case VM_OP_SET_FUNCTION_NAME:
	case VM_OP_LOAD_HOME:
	case VM_OP_LOAD_SCRIPT_BASE:
	case VM_OP_LOAD_IMPORT_LOADER:
	case VM_OP_GET_SUPER:
	case VM_OP_LOAD_SUPER_BASE:
	case VM_OP_PUT_SUPER:
	case VM_OP_PUT_SUPER_STRICT:
	case VM_OP_SET_HOME:
	case VM_OP_SUPER_CONSTRUCT:
	case VM_OP_SUPER_CONSTRUCT_ARRAY:
	case VM_OP_SUPER_CALL:
	case VM_OP_CHECK_UNBOUND:
	case VM_OP_BIND_THIS:
	case VM_OP_NEW_PRIVATE_NAME:
	case VM_OP_PRIVATE_GET:
	case VM_OP_PRIVATE_SET:
	case VM_OP_PRIVATE_DEFINE:
	case VM_OP_PRIVATE_COPY:
	case VM_OP_PRIVATE_IN:
		status = interpreter_class(run, words, registers);
		return status;
	default:
		break;
	}

	/* The globals, environments, closures and the frame's own values. */
	status = interpreter_scope(run, words, registers);
	if (status != 0)
		return status;

	/* Succeeded: the instruction ran. */
	return 0;
}

/*
 * Computes an operator's value from its operand registers (interpreter_loop computes the same on int32s and numbers).
 * The opcode and whether it has two operands (two) are constants where an
 * instruction's own function calls it, so that only its case is left there.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_operator_body(
	struct vm_realm *realm,
	uint32_t opcode,
	int two,
	const uint32_t *words,
	const vm_value *registers,
	vm_value *value)
{
	vm_value left;
	vm_value right;
	int equal;
	int status;

	/* The operands (a unary operator has only the left). */
	left = registers[words[2]];
	right = VM_VALUE_UNDEFINED;
	if (two)
		right = registers[words[3]];

	/* The operator. */
	switch (opcode) {
	case VM_OP_ADD:
		status = vm_add(realm, left, right, value);
		break;
	case VM_OP_SUB:
		status = vm_numeric(realm, VM_NUMERIC_SUB, left, right, value);
		break;
	case VM_OP_MUL:
		status = vm_numeric(realm, VM_NUMERIC_MUL, left, right, value);
		break;
	case VM_OP_DIV:
		status = vm_numeric(realm, VM_NUMERIC_DIV, left, right, value);
		break;
	case VM_OP_MOD:
		status = vm_numeric(realm, VM_NUMERIC_MOD, left, right, value);
		break;
	case VM_OP_EXP:
		status = vm_numeric(realm, VM_NUMERIC_EXP, left, right, value);
		break;
	case VM_OP_BIT_AND:
		status = vm_numeric(realm, VM_NUMERIC_AND, left, right, value);
		break;
	case VM_OP_BIT_OR:
		status = vm_numeric(realm, VM_NUMERIC_OR, left, right, value);
		break;
	case VM_OP_BIT_XOR:
		status = vm_numeric(realm, VM_NUMERIC_XOR, left, right, value);
		break;
	case VM_OP_SHL:
		status = vm_numeric(realm, VM_NUMERIC_SHL, left, right, value);
		break;
	case VM_OP_SAR:
		status = vm_numeric(realm, VM_NUMERIC_SAR, left, right, value);
		break;
	case VM_OP_SHR:
		status = vm_numeric(realm, VM_NUMERIC_SHR, left, right, value);
		break;
	case VM_OP_LESS:
		status = vm_relation(realm, VM_RELATION_LESS, left, right, value);
		break;
	case VM_OP_LESS_EQ:
		status = vm_relation(realm, VM_RELATION_LESS_EQUAL, left, right, value);
		break;
	case VM_OP_GREATER:
		status = vm_relation(realm, VM_RELATION_GREATER, left, right, value);
		break;
	case VM_OP_GREATER_EQ:
		status = vm_relation(realm, VM_RELATION_GREATER_EQUAL, left, right, value);
		break;
	case VM_OP_STRICT_EQ:
		*value = vm_value_boolean(vm_strict_equals(left, right));
		status = 0;
		break;
	case VM_OP_LOOSE_EQ:
		status = vm_loose_equals(realm, left, right, &equal);
		if (status == 0)
			*value = vm_value_boolean(equal);
		break;
	case VM_OP_INSTANCEOF:
		status = vm_instanceof(realm, left, right, value);
		break;
	case VM_OP_IN:
		status = vm_in(realm, left, right, value);
		break;
	default:
		status = interpreter_unary_body(realm, opcode, left, value);
		break;
	}

	/* A failed operator reports why. */
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* The same for the step, which has the opcode in the instruction. */
static int
interpreter_operator(
	struct vm_realm *realm,
	const uint32_t *words,
	const vm_value *registers,
	vm_value *value)
{
	int two;
	int status;

	/* The body with the instruction's opcode and whether it has two operands. */
	two = vm_opcodes[words[0]].operand_count == 3U;
	status = interpreter_operator_body(realm, words[0], two, words, registers, value);
	return status;
}

/*
 * Computes a unary operator's value, inline so that the opcode of the
 * operator's body is known here too.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_unary_body(
	struct vm_realm *realm,
	uint32_t opcode,
	vm_value operand,
	vm_value *value)
{
	struct vm_bigint *big;
	double number;
	int32_t whole;
	int status;

	/* The operators that work on a value as it is. */
	if (opcode == VM_OP_NOT) {
		*value = vm_value_boolean(!vm_to_boolean(operand));
		return 0;
	}

	/* typeof names the type. */
	if (opcode == VM_OP_TYPEOF) {
		status = vm_typeof(realm, operand, value);
		if (status != 0)
			return status;
		return 0;
	}

	/* ToNumeric: a BigInt stays a BigInt. */
	if (opcode == VM_OP_TO_NUMERIC) {
		status = vm_to_numeric(realm, operand, value);
		if (status != 0)
			return status;
		return 0;
	}

	/* The operators that also work on a BigInt. */
	if (opcode == VM_OP_BIT_NOT || opcode == VM_OP_NEG || opcode == VM_OP_INC || opcode == VM_OP_DEC) {
		status = vm_to_numeric(realm, operand, value);
		if (status != 0)
			return status;
		operand = *value;
		big = vm_value_as_bigint(operand);
		if (big != NULL) {
			if (opcode == VM_OP_BIT_NOT)
				status = vm_bigint_not(realm->heap, big, value);
			else if (opcode == VM_OP_NEG)
				status = vm_bigint_negate(realm->heap, big, value);
			else
				status = vm_bigint_add_small(realm->heap, big, opcode == VM_OP_INC ? 1 : -1, value);
			return status;
		}
	}

	/* ~ works on the int32. */
	if (opcode == VM_OP_BIT_NOT) {
		status = vm_to_int32(realm, operand, &whole);
		if (status != 0)
			return status;
		*value = vm_value_int32(~whole);
		return 0;
	}

	/* The others on the number. */
	status = vm_to_number(realm, operand, &number);
	if (status != 0)
		return status;

	/* The operator on the number. */
	switch (opcode) {
	case VM_OP_NEG:
		*value = vm_value_number(-number);
		break;
	case VM_OP_TO_NUMBER:
		*value = vm_value_number(number);
		break;
	case VM_OP_INC:
		*value = vm_value_number(number + 1.0);
		break;
	case VM_OP_DEC:
		*value = vm_value_number(number - 1.0);
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the value. */
	return 0;
}

/*
 * Runs one instruction on objects' properties: making, reading, writing,
 * deleting, defining and enumerating.  interpreter_loop reads and writes an
 * array's element and goes through the property caches itself: a change here
 * to what those mean is made in the loop too.
 * The opcode is a constant where an instruction's own function calls it, so
 * that only its case is left there.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_property_body(
	struct interpreter *run,
	uint32_t opcode,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_realm *realm;
	struct vm_object *object;
	vm_value literal[2];
	vm_value value;
	vm_key key;
	int strict;
	int is_object;
	int is_index;
	int status;

	/* Each instruction; one that computes a value writes it only when it succeeds. */
	realm = run->realm;
	strict = interpreter_is_strict(run);

	/* A STRICT write or deletion is strict whatever its function is. */
	if (opcode >= VM_OP_PUT_PROP_STRICT && opcode <= VM_OP_PUT_SUPER_STRICT)
		strict = 1;
	switch (opcode) {
	case VM_OP_NEW_OBJECT:
		/* A plain object from Object.prototype. */
		status = vm_object_new(realm->heap, realm->object_prototype, &INTERPRETER_REGISTERS(run)[words[1]]);
		return status;
	case VM_OP_NEW_ARRAY:
		/* An empty array from Array.prototype. */
		status = vm_array_new(realm->heap, realm->array_prototype, &INTERPRETER_REGISTERS(run)[words[1]]);
		return status;
	case VM_OP_GET_PROP:
		status = vm_get_cached(realm, run->code, run->pc, &registers[words[2]], run->code->constants[words[3]], &run->slots[0]);
		break;
	case VM_OP_PUT_PROP:
	case VM_OP_PUT_PROP_STRICT:
		status = vm_set_cached(realm, run->code, run->pc, &registers[words[1]], run->code->constants[words[2]], registers[words[3]], strict);
		return status;
	case VM_OP_GET_ELEM:
		/* The base must have properties before the key is converted. */
		if (registers[words[2]] == VM_VALUE_UNDEFINED || registers[words[2]] == VM_VALUE_NULL) {
			status = interpreter_nullish_element(run, &registers[words[2]], registers[words[3]], 0);
			return status;
		}

		/* An element an object reads by its own index operation (a typed array) needs no key. */
		is_index = vm_value_is_int32(registers[words[3]]);
		if (is_index) {
			status = interpreter_get_index(realm->heap, &registers[words[2]], registers[words[3]], &registers[words[1]]);
			if (status != INTERPRETER_SLOW)
				return status;
		}

		/* The key, converted, then the read. */
		status = interpreter_key(run, registers[words[3]], &key);
		if (status == 0)
			status = vm_property_get(realm, &registers[words[2]], key, &run->slots[0]);
		run->slots[1] = VM_VALUE_UNDEFINED;
		break;
	case VM_OP_PUT_ELEM:
	case VM_OP_PUT_ELEM_STRICT:
		/* The base must have properties before the key is converted. */
		if (registers[words[1]] == VM_VALUE_UNDEFINED || registers[words[1]] == VM_VALUE_NULL) {
			status = interpreter_nullish_element(run, &registers[words[1]], registers[words[2]], 1);
			return status;
		}

		/* An element an object writes by its own index operation needs no key. */
		is_index = vm_value_is_int32(registers[words[2]]);
		if (is_index) {
			status = interpreter_put_index(realm->heap, &registers[words[1]], registers[words[2]], registers[words[3]]);
			if (status != INTERPRETER_SLOW)
				return status;
		}

		/* The key, converted, then the write. */
		status = interpreter_key(run, registers[words[2]], &key);
		if (status == 0)
			status = vm_property_set(realm, &registers[words[1]], key, &registers[words[3]], strict);
		run->slots[1] = VM_VALUE_UNDEFINED;
		return status;
	case VM_OP_DELETE_PROP:
	case VM_OP_DELETE_PROP_STRICT:
		status = vm_delete(realm, registers[words[2]], run->code->constants[words[3]], strict, &run->slots[0]);
		break;
	case VM_OP_DELETE_ELEM:
	case VM_OP_DELETE_ELEM_STRICT:
		/* The base must have properties before the key is converted. */
		if (registers[words[2]] == VM_VALUE_UNDEFINED || registers[words[2]] == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot convert undefined or null to object");
			return status;
		}

		/* The key, converted, then the deletion. */
		status = interpreter_key(run, registers[words[3]], &key);
		if (status == 0)
			status = vm_delete(realm, registers[words[2]], key, strict, &run->slots[0]);
		run->slots[1] = VM_VALUE_UNDEFINED;
		break;
	case VM_OP_DEFINE_PROP:
		status = vm_define_data_cached(realm, run->code, run->pc, registers[words[1]], run->code->constants[words[2]], registers[words[3]]);
		return status;
	case VM_OP_DEFINE_ELEM:
	case VM_OP_DEFINE_GETTER:
	case VM_OP_DEFINE_SETTER:
		/* The key as a property key, then the data property or the accessor half. */
		status = interpreter_key(run, registers[words[2]], &key);
		if (status != 0)
			return status;
		if (opcode == VM_OP_DEFINE_ELEM) {
			status = vm_property_define_data(realm, &registers[words[1]], key, &registers[words[3]]);
		} else {
			status = vm_define_accessor(realm, registers[words[1]], key, registers[words[3]], opcode == VM_OP_DEFINE_SETTER);
		}
		run->slots[1] = VM_VALUE_UNDEFINED;

		/* Reports whether the definition succeeded. */
		return status;
	case VM_OP_SET_PROTO:
		/* An object or null becomes the literal's prototype; anything else is ignored. */
		object = vm_object_of(registers[words[1]]);
		value = registers[words[2]];
		is_object = vm_value_is_object(value);
		if (is_object)
			vm_object_put_prototype(realm->heap, object, vm_object_of(value));
		if (value == VM_VALUE_NULL)
			vm_object_put_prototype(realm->heap, object, NULL);
		return 0;
	case VM_OP_ARRAY_PUSH:
		/* The value at the array's end. */
		object = vm_object_of(registers[words[1]]);
		status = vm_property_put_own(realm->heap, &registers[words[1]], vm_value_int32((int32_t)object->length), &registers[words[2]],
		    VM_PROPERTY_DEFAULT);
		return status;
	case VM_OP_ARRAY_HOLE:
		/* The array one longer, with nothing at its end. */
		object = vm_object_of(registers[words[1]]);
		status = vm_array_set_length(realm->heap, object, object->length + 1U);
		return status;
	case VM_OP_FOR_IN_START:
		status = vm_for_in_start(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_TO_PROPERTY_KEY:
		status = vm_to_key(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_NEW_REGEXP:
		/* A new object of the realm's RegExp from the literal's pattern and flags (the built-ins install it). */
		if (realm->regexp_literal == NULL) {
			status = vm_throw_type_error(realm, "regular expressions are not available");
			return status;
		}

		/* The literal's compiled pattern is kept at its pattern constant's index, made the first time (none without memory). */
		literal[0] = run->code->constants[words[2]];
		literal[1] = run->code->constants[words[3]];
		if (run->code->literals == NULL)
			run->code->literals = calloc((size_t)run->code->constant_count + 1U, sizeof(vm_value));
		if (run->code->literals == NULL) {
			run->slots[1] = VM_VALUE_EMPTY;
			status = realm->regexp_literal(realm, literal[0], literal[1], &run->slots[1], &run->slots[0]);
			run->slots[1] = VM_VALUE_UNDEFINED;
			break;
		}

		/* The object, then the pattern it was made from kept for the next evaluation (the code cell may be old). */
		run->slots[1] = run->code->literals[words[2]];
		status = realm->regexp_literal(realm, literal[0], literal[1], &run->slots[1], &run->slots[0]);
		value = interpreter_take(run, 1U);
		if (status == 0 && value != run->code->literals[words[2]])
			vm_write(realm->heap, run->code, &run->code->literals[words[2]], value);
		break;
	case VM_OP_TEMPLATE_OBJECT:
		/* A tagged template's strings, the same object each time the place runs. */
		status = interpreter_template_object(run, words);
		break;
	case VM_OP_TO_STRING:
		/* ToString: a template's substitution. */
		status = vm_value_to_string(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_LOAD_EMPTY:
		/* The mark of a let or const binding whose declaration has not run. */
		registers[words[1]] = VM_VALUE_EMPTY;
		return 0;
	default:
		return EINVAL;
	}

	/* A failed instruction writes nothing. */
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the value in the first operand's register. */
	registers[words[1]] = value;
	return 0;
}

/* The same for the step, which has the opcode in the instruction. */
static int
interpreter_property(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	int status;

	/* The body with the instruction's opcode. */
	status = interpreter_property_body(run, words[0], words, registers);
	return status;
}

/*
 * A tagged template's strings (VM_OP_TEMPLATE_OBJECT, GetTemplateObject):
 * one array for the instruction's place, with the raw texts as its raw
 * property and both frozen, made when the instruction first runs and kept at
 * literals[first].  The array is left in the run's slot 0; the other slots
 * are emptied again.
 */
static PORTABLE_NOINLINE int
interpreter_template_object(
	struct interpreter *run,
	const uint32_t *words)
{
	struct vm_realm *realm;
	struct vm_heap *heap;
	vm_key key;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	uint32_t half;
	int done;
	int status;

	/* The one made before, without an allocation. */
	realm = run->realm;
	heap = realm->heap;
	first = words[2];
	count = words[3];
	if (run->code->literals != NULL && run->code->literals[first] != VM_VALUE_EMPTY) {
		run->slots[0] = run->code->literals[first];
		return 0;
	}

	/* The table that keeps it: without memory there is no object, since another run would make another. */
	if (run->code->literals == NULL)
		run->code->literals = calloc((size_t)run->code->constant_count + 1U, sizeof(vm_value));
	if (run->code->literals == NULL)
		return ENOMEM;

	/* The arrays of the cooked strings (slot 0) and of the raw ones (slot 1). */
	status = vm_array_new(heap, realm->array_prototype, &run->slots[0]);
	if (status == 0)
		status = vm_array_new(heap, realm->array_prototype, &run->slots[1]);

	/*
	 * Each part's cooked and raw text, which are never written or removed: the
	 * attributes of a frozen array from the start.  Slot 2 has the text.
	 */
	for (index = 0; status == 0 && index < count; index++) {
		for (half = 0; status == 0 && half < 2U; half++) {
			run->slots[2] = run->code->constants[first + 2U * index + half];
			status = vm_property_put_own(heap, &run->slots[half], vm_value_int32((int32_t)index), &run->slots[2],
			    VM_PROPERTY_ENUMERABLE);
		}
	}

	/* The lengths as they are, no longer writable. */
	for (half = 0; status == 0 && half < 2U; half++) {
		run->slots[2] = vm_value_int32((int32_t)count);
		key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);
		status = vm_property_put_own(heap, &run->slots[half], key, &run->slots[2], 0);
	}

	/* The raw texts on the strings; slot 2 holds the property's name. */
	if (status == 0) {
		key = vm_key_from_ascii(heap, "raw");
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
		} else {
			run->slots[2] = key;
			status = vm_property_put_own(heap, &run->slots[0], key, &run->slots[1], 0);
		}
	}

	/* No property can be added to either. */
	if (status == 0)
		status = vm_object_prevent_extensions(vm_object_of(run->slots[1]), &done);
	if (status == 0)
		status = vm_object_prevent_extensions(vm_object_of(run->slots[0]), &done);

	/* Kept only when whole (the code cell may be old). */
	if (status == 0)
		vm_write(heap, run->code, &run->code->literals[first], run->slots[0]);
	run->slots[1] = VM_VALUE_UNDEFINED;
	run->slots[2] = VM_VALUE_UNDEFINED;
	return status;
}

/*
 * Tells whether an object environment binds a name (HasBinding of a with
 * statement's object, or of a scope object): the object has the property
 * and its Symbol.unscopables does not hide it.
 */
static int
interpreter_has_binding(
	struct interpreter *run,
	const vm_value *object,
	vm_key key,
	int *has)
{
	struct vm_realm *realm;
	vm_value value;
	int status;

	/* The property, own or inherited. */
	realm = run->realm;
	status = vm_has_property(realm, vm_object_of(*object), key, has);
	if (status != 0 || !*has)
		return status;

	/* An object of unscopables whose property for the name is true hides it. */
	status = vm_property_get(realm, object, vm_symbol_key(realm, VM_SYMBOL_UNSCOPABLES), &run->slots[1]);
	if (status == 0 && vm_value_is_object(run->slots[1]))
		status = vm_property_get(realm, &run->slots[1], key, &run->slots[1]);
	else
		run->slots[1] = VM_VALUE_UNDEFINED;

	/* Nothing hides it when there is no such object. */
	value = interpreter_take(run, 1U);
	if (status != 0)
		return status;
	if (vm_to_boolean(value))
		*has = 0;

	/* Succeeded: whether it binds the name. */
	return 0;
}

/*
 * Finds the first of the running function's scope objects that binds a name
 * (an event handler's element, form and document): the object in the run's
 * first slot, or false when none does.
 */
static int
interpreter_find_scope(
	struct interpreter *run,
	vm_key key)
{
	struct vm_object *objects;
	uint32_t index;
	int has;
	int status;

	/* The function's scope objects, an array or no object at all. */
	run->slots[0] = VM_VALUE_FALSE;
	run->slots[2] = interpreter_function(run->realm, run->base)->scope;
	if (!vm_value_is_object(run->slots[2])) {
		run->slots[2] = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Each object, until one binds the name or a look at one fails. */
	has = 0;
	status = 0;
	for (index = 0; status == 0 && !has; index++) {
		objects = vm_object_of(run->slots[2]);
		if (index >= objects->length)
			break;
		run->slots[0] = vm_object_elements(objects)[index];
		if (vm_value_is_object(run->slots[0]))
			status = interpreter_has_binding(run, &run->slots[0], key, &has);
	}

	/* The last one looked at does not bind it when none does. */
	run->slots[2] = VM_VALUE_UNDEFINED;
	if (!has)
		run->slots[0] = VM_VALUE_FALSE;
	if (status != 0)
		return status;

	/* Succeeded: what was found is in the slot. */
	return 0;
}

/*
 * Runs a direct eval: a source that is not a string is the value itself;
 * a string is compiled in the scopes the record describes and run with
 * the environment of the call and the caller's this (the running frame's,
 * as sloppy code sees it, or for an arrow function the register's).
 */
static int
interpreter_direct_eval(
	struct interpreter *run,
	const uint32_t *words,
	const vm_value *registers)
{
	struct vm_realm *realm;
	const struct vm_string *record;
	vm_value this_value;
	vm_value source;
	int is_string;
	int is_code;
	int status;

	/* Anything but a string is its own value, but one the host says stands for code. */
	realm = run->realm;
	run->slots[0] = registers[words[2]];
	source = registers[words[2]];
	is_code = 0;
	is_string = vm_value_is_string(source);
	if (!is_string) {
		if (realm->code_like != NULL)
			is_code = realm->code_like(realm, source, &source);
		if (!is_code)
			return 0;
	}
	if (realm->direct_eval == NULL)
		return EINVAL;

	/* The code stays in the run's first slot while an object is made for this. */
	run->slots[0] = source;

	/* The this the code sees: an arrow function's from its register, any other's the frame's (still empty before a derived constructor's super call). */
	record = (const struct vm_string *)vm_value_as_cell(run->code->constants[words[5]]);
	if ((vm_string_at(record, 0) & VM_EVAL_RECORD_ARROW) != 0U) {
		this_value = registers[words[3]];
	} else {
		this_value = realm->stack[run->base + FRAME_THIS];
		if (!interpreter_is_strict(run) && (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL)) {
			this_value = vm_value_cell(realm->shown);
		} else if (!interpreter_is_strict(run) && this_value != VM_VALUE_EMPTY) {
			status = vm_to_object(realm, this_value, &run->slots[1]);
			this_value = interpreter_take(run, 1U);
			if (status != 0)
				return status;
		}
	}

	/* The compiler runs it. */
	status = realm->direct_eval(realm, run->slots[0], run->code->constants[words[5]], registers[words[4]], this_value,
	    is_code, interpreter_function(realm, run->base), &run->slots[0]);
	return status;
}

/*
 * Throws the TypeError of reading (write 0) or writing an element of
 * undefined or null: named by its key, as V8 names it (an object key is not
 * converted, which would run code; vm_throw_nullish_access names one it can
 * name without that).
 */
static int
interpreter_nullish_element(
	struct interpreter *run,
	const vm_value *base,
	vm_value key,
	int write)
{
	vm_key converted;
	int is_object;
	int status;

	/* An object key: named, when it can be, as it is. */
	is_object = vm_value_is_object(key);
	if (is_object) {
		status = vm_throw_nullish_access(run->realm, *base, key, write);
		return status;
	}

	/* A primitive key: named as the key it converts to (which runs nothing). */
	status = interpreter_key(run, key, &converted);
	if (status != 0)
		return status;
	status = vm_throw_nullish_access(run->realm, *base, converted, write);
	run->slots[1] = VM_VALUE_UNDEFINED;
	return status;
}

/*
 * Runs one instruction on the scope: globals, environments, closures, this and the callee.
 * The opcode is a constant where an instruction's own function calls it, so
 * that only its case is left there.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_scope_body(
	struct interpreter *run,
	uint32_t opcode,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_realm *realm;
	struct vm_function *function;
	struct vm_function *closure;
	struct vm_env *env;
	struct vm_import_binding *import;
	struct vm_cell *cell;
	vm_value *frame;
	vm_value *place;
	struct vm_env *place_env;
	vm_value value;
	int is_cell;
	int has;
	int strict;
	int status;

	/* Each instruction; one that computes a value writes it only when it succeeds. */
	realm = run->realm;
	frame = &realm->stack[run->base];
	function = interpreter_function(realm, run->base);
	strict = interpreter_is_strict(run);

	/* A STRICT write of a global is strict whatever its function is. */
	if (opcode == VM_OP_PUT_GLOBAL_STRICT)
		strict = 1;
	switch (opcode) {
	case VM_OP_GET_GLOBAL:
	case VM_OP_GET_GLOBAL_TYPEOF:
		status = vm_get_global_cached(realm, run->code, run->pc, run->code->constants[words[2]], opcode == VM_OP_GET_GLOBAL_TYPEOF, &run->slots[0]);
		break;
	case VM_OP_PUT_GLOBAL:
	case VM_OP_PUT_GLOBAL_STRICT:
		status = vm_put_global_cached(realm, run->code, run->pc, run->code->constants[words[1]], registers[words[2]], strict);
		return status;
	case VM_OP_DEFINE_GLOBAL_VAR:
		status = vm_define_global_var(realm, run->code->constants[words[1]]);
		return status;
	case VM_OP_DEFINE_GLOBAL_FUNCTION:
		status = vm_define_global_function(realm, run->code->constants[words[1]], registers[words[2]]);
		return status;
	case VM_OP_DELETE_GLOBAL:
		status = vm_delete_global(realm, run->code->constants[words[2]], &run->slots[0]);
		break;
	case VM_OP_FIND_SCOPE:
		status = interpreter_find_scope(run, run->code->constants[words[2]]);
		break;
	case VM_OP_TO_OBJECT:
		status = vm_to_object(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_HAS_BINDING:
		/* The object register holds what TO_OBJECT made; anything else is a compiler fault, not a crash. */
		if (!vm_value_is_object(registers[words[2]])) {
			status = vm_throw_type_error(realm, "with statement object is not an object");
			return status;
		}
		status = interpreter_has_binding(run, &registers[words[2]], run->code->constants[words[3]], &has);
		run->slots[0] = has ? VM_VALUE_TRUE : VM_VALUE_FALSE;
		break;
	case VM_OP_EVAL_VARS:
		/* The function's eval var object, made (without a prototype) the first time eval code declares a var. */
		status = interpreter_env(registers[words[2]], words[3], words[4], &place, &place_env);
		if (status != 0)
			return status;
		run->slots[0] = *place;
		if (!vm_value_is_object(run->slots[0])) {
			status = vm_object_new(realm->heap, NULL, &run->slots[0]);
			if (status != 0)
				break;

			/* The environment may have been moved while the object was made. */
			status = interpreter_env(registers[words[2]], words[3], words[4], &place, &place_env);
			if (status == 0)
				vm_write(realm->heap, place_env, place, run->slots[0]);
		}
		break;
	case VM_OP_IS_EVAL:
		/* The realm's own eval (another realm's is called as any function). */
		value = VM_VALUE_FALSE;
		if (realm->intrinsics[VM_INTRINSIC_EVAL] != NULL &&
		    vm_same_object(registers[words[2]], vm_value_cell(realm->intrinsics[VM_INTRINSIC_EVAL])))
			value = VM_VALUE_TRUE;
		registers[words[1]] = value;
		return 0;
	case VM_OP_DIRECT_EVAL:
		status = interpreter_direct_eval(run, words, registers);
		break;
	case VM_OP_CHECK_INIT:
		/* A let or const binding read or written before its declaration ran. */
		if (registers[words[1]] == VM_VALUE_EMPTY) {
			status = vm_throw_uninitialized(realm, run->code->constants[words[2]]);
			return status;
		}

		/* An initialized binding goes on. */
		return 0;
	case VM_OP_THROW_ERROR:
		status = interpreter_throw_error(realm, words[1], run->code->constants[words[2]]);
		return status;
	case VM_OP_DEFINE_GLOBAL_LEXICAL:
		status = vm_define_global_lexical(realm, run->code->constants[words[1]], words[2]);
		return status;
	case VM_OP_INIT_GLOBAL_LEXICAL:
		status = vm_init_global_lexical(realm, run->code->constants[words[1]], registers[words[2]]);
		return status;
	case VM_OP_NEW_ENV:
		/* The parent is an environment or undefined. */
		status = interpreter_env(registers[words[2]], 0, 0, &place, &place_env);
		if (status != 0)
			return status;
		env = NULL;
		if (registers[words[2]] != VM_VALUE_UNDEFINED)
			env = vm_env_of(registers[words[2]]);
		status = vm_env_new(realm->heap, env, words[3], &INTERPRETER_REGISTERS(run)[words[1]]);
		return status;
	case VM_OP_GET_ENV:
		/* The slot's value (interpreter_loop reads a slot that is there the same way). */
		status = interpreter_env(registers[words[2]], words[3], words[4], &place, &place_env);
		if (status != 0)
			return status;
		registers[words[1]] = *place;
		return 0;
	case VM_OP_GET_IMPORT:
		/* An import follows its target's current value on every read. */
		value = registers[words[2]];
		is_cell = vm_value_is_cell(value);
		if (!is_cell)
			return vm_throw_reference_error(realm, "Module import is not linked");
		cell = vm_value_as_cell(value);
		if (cell->type != &vm_import_binding_type)
			return vm_throw_reference_error(realm, "Module import is not linked");
		import = (struct vm_import_binding *)cell;
		if (import->env == NULL || import->slot >= import->env->count)
			return EINVAL;
		value = vm_env_slots(import->env)[import->slot];
		if (value == VM_VALUE_EMPTY)
			return vm_throw_reference_error(realm, "Cannot access import before initialization");
		registers[words[1]] = value;
		return 0;
	case VM_OP_PUT_ENV:
		/* The slot takes the value with the barrier (interpreter_loop writes a slot that is there the same way). */
		status = interpreter_env(registers[words[1]], words[2], words[3], &place, &place_env);
		if (status != 0)
			return status;
		vm_write(realm->heap, place_env, place, registers[words[4]]);
		return 0;
	case VM_OP_LOAD_CLOSURE_ENV:
		/* The running function's environment, undefined for none. */
		value = VM_VALUE_UNDEFINED;
		if (function->env != NULL)
			value = vm_value_cell(function->env);
		registers[words[1]] = value;
		return 0;
	case VM_OP_LOAD_THIS:
		/* A derived class's constructor has no this before its super call. */
		value = frame[FRAME_THIS];
		if (value == VM_VALUE_EMPTY) {
			status = vm_throw_reference_error(realm,
			    "'this' has no value yet: a derived constructor has to call super() first");
			return status;
		}

		/* Sloppy code sees the global object for undefined and null, and an object for a primitive. */
		if (!strict && value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
			status = vm_to_object(realm, value, &run->slots[0]);
			break;
		}

		/* The value as it is, or the global object. */
		if (!strict)
			value = vm_value_cell(realm->shown);
		registers[words[1]] = value;
		return 0;
	case VM_OP_LOAD_CALLEE:
		registers[words[1]] = vm_value_cell(function);
		return 0;
	case VM_OP_NEW_CLOSURE:
		/* The environment is one or undefined; the constant is a code unit (the checker saw to it). */
		status = interpreter_env(registers[words[3]], 0, 0, &place, &place_env);
		if (status != 0)
			return status;
		env = NULL;
		if (registers[words[3]] != VM_VALUE_UNDEFINED)
			env = vm_env_of(registers[words[3]]);
		closure = vm_closure_create(realm, (struct vm_code *)vm_value_as_cell(run->code->constants[words[2]]), env);
		if (closure == NULL)
			return ENOMEM;

		/* New closures retain the actual defining function's opaque source before publication. */
		function = interpreter_function(realm, run->base);
		vm_write(realm->heap, closure, &closure->source, function->source);
		vm_write(realm->heap, closure, &closure->scope, function->scope);
		registers[words[1]] = vm_value_cell(closure);
		return 0;
	default:
		return EINVAL;
	}

	/* A failed instruction writes nothing. */
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the value in the first operand's register. */
	registers[words[1]] = value;
	return 0;
}

/* The same for the step, which has the opcode in the instruction. */
static int
interpreter_scope(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	int status;

	/* The body with the instruction's opcode. */
	status = interpreter_scope_body(run, words[0], words, registers);
	return status;
}

/*
 * Finds a slot of an environment some hops out from one; EINVAL when the
 * code's use does not fit what is there (the compiler's fault, not the
 * script's).  With no hops and slot 0, it only checks that the value is an
 * environment or undefined.
 */
static int
interpreter_env(
	vm_value value,
	uint32_t hops,
	uint32_t slot,
	vm_value **place,
	struct vm_env **owner)
{
	struct vm_env *env;
	struct vm_cell *cell;
	int is_cell;

	/* undefined is no environment, which only a check accepts. */
	*place = NULL;
	*owner = NULL;
	if (value == VM_VALUE_UNDEFINED) {
		if (hops == 0 && slot == 0)
			return 0;
		return EINVAL;
	}

	/* The value must be an environment. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return EINVAL;
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_env_type)
		return EINVAL;
	env = (struct vm_env *)cell;

	/* Outwards by the hops. */
	while (hops > 0) {
		env = env->parent;
		if (env == NULL)
			return EINVAL;
		hops--;
	}

	/* The slot must be one of its own (a check of an empty environment asks for none). */
	if (slot >= env->count) {
		if (env->count == 0 && slot == 0)
			return 0;
		return EINVAL;
	}

	/* Succeeded: the slot, and the environment that holds it (for the write barrier). */
	*place = &vm_env_slots(env)[slot];
	*owner = env;
	return 0;
}

/* Runs one Wasm instruction on raw values, moving the pc itself. */
static int
interpreter_step_wasm(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	uint32_t start;
	uint32_t left;
	uint32_t right;
	int status;

	/* The next instruction, unless a branch is taken (jumps count from the instruction's start). */
	start = run->pc;
	run->pc = start + 1U + vm_opcodes[words[0]].operand_count;

	/* Each instruction; an i32 is the low 32 bits, zero-extended. */
	switch (words[0]) {
	case VM_OP_I32_CONST:
		registers[words[1]] = (uint64_t)words[2];
		break;
	case VM_OP_I32_ADD:
		registers[words[1]] = (uint64_t)(uint32_t)((uint32_t)registers[words[2]] + (uint32_t)registers[words[3]]);
		break;
	case VM_OP_I32_SUB:
		registers[words[1]] = (uint64_t)(uint32_t)((uint32_t)registers[words[2]] - (uint32_t)registers[words[3]]);
		break;
	case VM_OP_I32_MUL:
		registers[words[1]] = (uint64_t)(uint32_t)((uint32_t)registers[words[2]] * (uint32_t)registers[words[3]]);
		break;
	case VM_OP_I32_LT_S:
		/* Signed: the two as int32. */
		left = (uint32_t)registers[words[2]];
		right = (uint32_t)registers[words[3]];
		registers[words[1]] = 0U;
		if ((int32_t)left < (int32_t)right)
			registers[words[1]] = 1U;
		break;
	case VM_OP_I32_EQZ:
		registers[words[1]] = 0U;
		if ((uint32_t)registers[words[2]] == 0U)
			registers[words[1]] = 1U;
		break;
	case VM_OP_BR_IF:
		/* Taken when the i32 is not zero. */
		if ((uint32_t)registers[words[1]] == 0U)
			break;
		run->pc = start + words[2];

		/* A branch back is a loop's: a task asked to end leaves there. */
		if ((int32_t)words[2] <= 0) {
			status = vm_termination_poll(run->realm->heap);
			if (status != 0)
				return status;
		}
		break;
	case VM_OP_I64_CONST:
	case VM_OP_F64_CONST:
		/* The low and high words of the bits. */
		registers[words[1]] = (uint64_t)words[2] | ((uint64_t)words[3] << 32);
		break;
	case VM_OP_I64_ADD:
		registers[words[1]] = registers[words[2]] + registers[words[3]];
		break;
	case VM_OP_F64_ADD:
		registers[words[1]] = interpreter_bits(interpreter_f64(registers[words[2]]) + interpreter_f64(registers[words[3]]));
		break;
	case VM_OP_F64_MUL:
		registers[words[1]] = interpreter_bits(interpreter_f64(registers[words[2]]) * interpreter_f64(registers[words[3]]));
		break;
	case VM_OP_BOX_I32:
		registers[words[1]] = vm_value_int32((int32_t)(uint32_t)registers[words[2]]);
		break;
	case VM_OP_BOX_F64:
		registers[words[1]] = vm_value_number(interpreter_f64(registers[words[2]]));
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the instruction ran. */
	return 0;
}

/*
 * Calls a function from bytecode: a bytecode callee gets a frame and runs
 * next, which INTERPRETER_AGAIN says; a native one runs now and its result
 * goes to the register, which 0 says, and run->pc stays at the call for the
 * caller to move.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_call(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers,
	uint32_t next)
{
	struct vm_function *function;
	struct vm_cell *cell;
	vm_value callee;
	int callable;
	int suspendable;
	int status;

	/* Only functions can be called. */
	callee = registers[words[2]];
	callable = vm_value_is_callable(callee);
	if (!callable) {
		status = vm_throw_type_error(run->realm, "value is not a function");
		return status;
	}

	/* An exotic callable must reach generic dispatch before any optimized vm_function access. */
	cell = vm_value_as_cell(callee);
	if (cell->type != &vm_function_type) {
		status = interpreter_call_apart(run, words, registers);
		return status;
	}

	/* A class's constructor runs only with new (all that is read of the function here is what never changes of it). */
	function = vm_function_fixed_part(callee);
	if (function->code != NULL &&
	    (function->code->flags & VM_CODE_CLASS) != 0U) {
		status = vm_throw_class_call(run->realm, function);
		return status;
	}

	/* A function of another realm. */
	if (function->realm != run->realm) {
		status = interpreter_call_apart(run, words, registers);
		return status;
	}

	/* A generator or an async function runs from C, which keeps its frame apart when it suspends. */
	suspendable = vm_code_is_suspendable(function);
	if (suspendable) {
		status = interpreter_call_apart(run, words, registers);
		return status;
	}

	/* A bytecode function: its frame, whose caller goes on after the call. */
	if (function->code != NULL) {
		status = interpreter_push(
		    run,
		    function,
		    registers[words[3]],
		    &registers[words[4]],
		    words[5],
		    run->base + 1U,
		    next,
		    words[1],
		    VM_VALUE_UNDEFINED);
		if (status != 0)
			return status;
		return INTERPRETER_AGAIN;
	}

	/* A native of this realm. */
	status = interpreter_call_native(run, function, words, registers);
	return status;
}

/*
 * Calls, for a call instruction, a callable that no frame of the running
 * realm is pushed for: an exotic one, a function of another realm (whose
 * thrown value is carried over), or a generator or an async function.  The
 * result, a generator or a promise for the last two, goes to the register.
 */
static PORTABLE_NOINLINE int
interpreter_call_apart(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_function *function;
	struct vm_cell *cell;
	vm_value value;
	int status;

	/* Nothing the functions before it left on the C stack shows through its frames. */
	interpreter_settle_stack(run->realm->heap);

	/* A function of this realm is a suspendable one here; the others go through the generic call. */
	cell = vm_value_as_cell(registers[words[2]]);
	function = NULL;
	if (cell->type == &vm_function_type)
		function = vm_function_of(registers[words[2]]);
	if (function != NULL && function->realm == run->realm)
		status = vm_generator_call(function->realm, function, registers[words[3]], &registers[words[4]], words[5], &run->slots[0]);
	else
		status = vm_function_call_engine(run->realm, &registers[words[2]], &registers[words[3]], &registers[words[4]], words[5], &run->slots[0]);

	/* What it left on the C stack holds no object. */
	interpreter_settle_stack(run->realm->heap);
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the result is in the register and the caller goes on. */
	registers[words[1]] = value;
	return 0;
}

/* Calls a native function of this realm for a call instruction and puts its result in the instruction's register. */
static PORTABLE_NOINLINE int
interpreter_call_native(
	struct interpreter *run,
	struct vm_function *function,
	const uint32_t *words,
	vm_value *registers)
{
	vm_value value;
	int status;

	/* Nothing the functions before it left on the C stack shows through its frames. */
	interpreter_settle_stack(run->realm->heap);

	/* The native's call: the frame's registers keep its callee, receiver and arguments. */
	status = vm_call_native_frame(
	    run->realm,
	    function,
	    registers[words[3]],
	    &registers[words[4]],
	    words[5],
	    &run->slots[0]);

	/* What it left on the C stack holds no object. */
	interpreter_settle_stack(run->realm->heap);
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the result is in the register. */
	registers[words[1]] = value;
	return 0;
}

/*
 * Throws the TypeError of new on a value that is no constructor, naming it
 * as the code before the instruction does: a global or a block's variable,
 * or the property it was read from; anything else is an intermediate value.
 */
static int
interpreter_not_constructor(
	struct vm_realm *realm,
	const struct vm_code *code,
	const uint32_t *words)
{
	const struct vm_opcode_info *info;
	const uint32_t *at;
	const uint32_t *found;
	const uint32_t *reach;
	const uint32_t *found_reach;
	struct wb_buffer text;
	uint32_t index;
	int status;

	/* The last instruction that names the constructor's register first, and how far the jumps before it go. */
	found = NULL;
	reach = code->words;
	found_reach = code->words;
	for (at = code->words; at < words; at += 1U + info->operand_count) {
		info = &vm_opcodes[at[0]];
		if (info->operand_count != 0U && info->kinds[0] == VM_OPERAND_REGISTER && at[1] == words[2]) {
			found = at;
			found_reach = reach;
		}
		for (index = 0; index < info->operand_count; index++) {
			if (info->kinds[index] == VM_OPERAND_JUMP && at + (int32_t)at[1U + index] <= words && at + (int32_t)at[1U + index] > reach)
				reach = at + (int32_t)at[1U + index];
		}
	}

	/* Its name (none without such an instruction, or when a jump over it leaves another value there), then the words. */
	wb_buffer_init(&text);
	index = 0;
	if (found != NULL && found_reach <= found) {
		if (found[0] == VM_OP_GET_GLOBAL || found[0] == VM_OP_CHECK_INIT)
			index = 2;
		else if (found[0] == VM_OP_GET_PROP)
			index = 3;
	}
	status = 0;
	if (index != 2U)
		status = wb_buffer_append_string(&text, index == 3U ? "(intermediate value)." : "(intermediate value)");
	if (status == 0 && index != 0U && vm_value_is_string(code->constants[found[index]]))
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(code->constants[found[index]]), &text);
	if (status == 0)
		status = wb_buffer_append_string(&text, " is not a constructor");
	if (status == 0)
		status = vm_throw_type_error(realm, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return status;
}

/*
 * Constructs with new from bytecode: the new object from the constructor's
 * prototype is the this value; a bytecode constructor gets a frame that
 * returns it unless it returns an object, which INTERPRETER_AGAIN says; a
 * native one runs now, which 0 says, with run->pc left at the instruction.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_construct(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers,
	uint32_t next)
{
	struct vm_function *function;
	struct vm_cell *cell;
	vm_value callee;
	vm_value this_value;
	int constructor;
	int status;

	/* Only constructors can be used with new. */
	callee = registers[words[2]];
	constructor = vm_value_is_constructor(callee);
	if (!constructor) {
		/* The name is looked up back from the instruction in the code itself. */
		status = interpreter_not_constructor(run->realm, run->code, run->code->words + run->pc);
		return status;
	}

	/* An exotic callable, a constructor of another realm and a native one run now, in C. */
	cell = vm_value_as_cell(callee);
	if (cell->type != &vm_function_type) {
		status = interpreter_construct_apart(run, words, registers);
		return status;
	}

	/* The same for a function no frame is pushed for. */
	function = vm_function_of(callee);
	if (function->realm != run->realm || function->code == NULL) {
		status = interpreter_construct_apart(run, words, registers);
		return status;
	}

	/* A bytecode constructor: the new object (none for a derived class's), then its frame, marked as a construction. */
	this_value = VM_VALUE_EMPTY;
	if ((function->code->flags & VM_CODE_DERIVED) == 0U) {
		status = vm_construct_this(run->realm, registers[words[3]], &run->slots[0]);
		this_value = interpreter_take(run, 0U);
		if (status != 0)
			return status;

		/* The constructor may have been moved while the object was made. */
		function = vm_function_of(registers[words[2]]);
	}

	/* The frame, with new.target. */
	status = interpreter_push(
	    run,
	    function,
	    this_value,
	    &registers[words[4]],
	    words[5],
	    run->base + 1U,
	    next,
	    words[1] | FRAME_CONSTRUCT,
	    registers[words[3]]);
	if (status != 0)
		return status;

	/* The constructor's code goes on. */
	return INTERPRETER_AGAIN;
}

/*
 * Constructs, for a construct instruction, with a constructor that no frame
 * of the running realm is pushed for: an exotic one, one of another realm
 * (whose thrown value is carried over), or a native one.  The object goes to
 * the register.
 */
static PORTABLE_NOINLINE int
interpreter_construct_apart(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_function *function;
	struct vm_cell *cell;
	vm_value value;
	int status;

	/* Nothing the functions before it left on the C stack shows through its frames. */
	interpreter_settle_stack(run->realm->heap);

	/* A function of this realm is a native one here; the others go through the generic construction. */
	cell = vm_value_as_cell(registers[words[2]]);
	function = NULL;
	if (cell->type == &vm_function_type)
		function = vm_function_of(registers[words[2]]);
	if (function != NULL && function->realm == run->realm)
		status = vm_construct_native_frame(run->realm, function, &registers[words[4]], words[5], registers[words[3]], &run->slots[0]);
	else
		status = vm_function_construct_engine(run->realm, &registers[words[2]], &registers[words[4]], words[5], &registers[words[3]], &run->slots[0]);

	/* What it left on the C stack holds no object. */
	interpreter_settle_stack(run->realm->heap);
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the object is in the register and the caller goes on. */
	registers[words[1]] = value;
	return 0;
}

/* Moves a for-in loop to its next key (0), or says to take its jump when the loop is over (INTERPRETER_JUMP). */
static PORTABLE_NOINLINE int
interpreter_for_in_next(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	vm_value key;
	int done;
	int status;

	/* The next key. */
	status = vm_for_in_next(run->realm, registers[words[2]], &run->slots[0], &done);
	key = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* No key left: the loop ends. */
	if (done)
		return INTERPRETER_JUMP;

	/* Succeeded: the key in the register, and the body runs. */
	registers[words[1]] = key;
	return 0;
}

/* Moves a for-of loop to its iteration's next value (0), or says to take its jump when it has ended (INTERPRETER_JUMP). */
static PORTABLE_NOINLINE int
interpreter_for_of_next(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	vm_value value;
	int done;
	int status;

	/* The next value. */
	status = vm_iter_next(run->realm, registers[words[2]], &run->slots[0], &done);
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* No value left: the loop ends. */
	if (done)
		return INTERPRETER_JUMP;

	/* Succeeded: the value in the register, and the body runs. */
	registers[words[1]] = value;
	return 0;
}

/*
 * Returns from the running frame: to its caller's register, with run->pc
 * after the caller's call (INTERPRETER_AGAIN), or out of the run from the
 * entry frame (INTERPRETER_DONE).
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_return(
	struct interpreter *run,
	vm_value value)
{
	struct vm_realm *realm;
	struct vm_function *function;
	vm_value *frame;
	uint64_t result_slot;
	uint32_t caller;
	uint32_t result_register;
	uint32_t return_pc;
	int is_object;
	int status;

	/* The frame's header, read before the frame is popped. */
	realm = run->realm;
	frame = &realm->stack[run->base];
	caller = (uint32_t)frame[FRAME_CALLER];
	result_slot = frame[FRAME_RESULT];
	result_register = (uint32_t)result_slot;
	return_pc = (uint32_t)frame[FRAME_RETURN];

	/* A construction returns its this value unless the code returned an object. */
	if ((result_slot & FRAME_CONSTRUCT) != 0U) {
		is_object = vm_value_is_object(value);
		if (!is_object && value != VM_VALUE_UNDEFINED && (run->code->flags & VM_CODE_DERIVED) != 0U) {
			status = vm_throw_type_error(realm, "The value that a derived constructor returned is neither an object nor undefined");
			return status;
		}

		/* Any other value that is not an object gives this. */
		if (!is_object)
			value = frame[FRAME_THIS];

		/* A derived class's constructor must have called super. */
		if (value == VM_VALUE_EMPTY) {
			status = vm_throw_reference_error(realm,
			    "'this' has no value yet: a derived constructor has to call super() first");
			return status;
		}
	}

	/* The frame is popped. */
	realm->stack_top = run->base;

	/* The entry frame's return ends the run. */
	if (caller == 0U) {
		run->result = value;
		return INTERPRETER_DONE;
	}

	/* The caller goes on after its call with the value in its register. */
	run->base = caller - 1U;
	function = vm_function_fixed_part(realm->stack[run->base + FRAME_FUNCTION]);
	run->code = function->code;
	run->pc = return_pc;
	realm->stack[run->base + FRAME_HEADER + result_register] = value;

	/* Succeeded: the caller runs next. */
	return INTERPRETER_AGAIN;
}

/*
 * A loop's head that the fast way did not pass: the task may have been asked
 * to end, or the code's budget has run out.  run->pc is the instruction's.
 * Gives 0 to go on at the next instruction, INTERPRETER_AGAIN to look at the
 * frame again from its head (the compilers have code for it), or the status
 * that ends the run.
 */
static PORTABLE_NOINLINE int
interpreter_loop_head(
	struct interpreter *run)
{
	struct vm_realm *realm;
	struct vm_code *code;
	int status;

	/* A task asked to end or a pending old collection looks here. */
	realm = run->realm;
	status = vm_loop_look(realm->heap);
	if (status != 0)
		return status;

	/* The head takes one from the code's budget; a budget run out goes to the compilers, which may say where to go on (run->pc stays). */
	code = run->code;
	code->jit_budget -= 1;
	if (code->jit_budget < 0) {
		status = vm_jit_hot(realm, code, VM_JIT_HOT_LOOP, run->pc);
		if (status != VM_JIT_HOT_GO_ON)
			return INTERPRETER_AGAIN;
	}

	/* Succeeded: the run goes on at the next instruction. */
	return 0;
}

/* Throws a value for a throw instruction: an explicit new throw records its own frame even for the same primitive or undefined. */
static int
interpreter_throw(
	struct interpreter *run,
	vm_value value)
{
	int status;

	/* The place of an earlier exception is forgotten. */
	run->realm->throw_value = VM_VALUE_UNDEFINED;
	run->realm->throw_source = VM_VALUE_UNDEFINED;
	run->realm->throw_line = 0;
	run->realm->throw_column = 0;
	status = vm_throw(run->realm, value);
	return status;
}

/*
 * Suspends the run of a generator or an async function at a suspend
 * instruction: its entry frame's registers and where it goes on are saved
 * to the run's generator, the frame is popped, and the run ends with the
 * value yielded or awaited.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_suspend(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers,
	uint32_t next)
{
	struct vm_realm *realm;
	struct vm_generator *generator;
	struct vm_generator_registers *regs;
	vm_value *frame;
	vm_value *values;
	uint32_t count;
	int raw;

	/* Only the entry frame of a generator's run can suspend (the compiler writes the instruction nowhere else). */
	realm = run->realm;
	frame = &realm->stack[run->base];
	if (run->generator == VM_VALUE_EMPTY || run->base != run->entry)
		return EINVAL;
	generator = vm_generator_of(run->generator);

	/* The register cell, allocated when the run first suspends and reused thereafter. */
	count = run->code->register_count;
	if (generator->registers == VM_VALUE_EMPTY) {
		/* Determines whether the frame stores untagged raw words. */
		raw = 0;
		if ((run->code->flags & VM_CODE_RAW) != 0U)
			raw = 1;

		/* Allocates the moving cell that holds the frame's registers. */
		regs = vm_generator_registers_alloc(realm->heap, count, raw);
		if (regs == NULL)
			return ENOMEM;

		/* Allocation may have collected and moved the generator, so reload it from the pinned run slot. */
		generator = vm_generator_of(run->generator);
		vm_write(realm->heap, generator, &generator->registers, vm_value_cell(regs));
		generator->register_count = count;
	} else {
		regs = (struct vm_generator_registers *)(void *)vm_value_as_cell(generator->registers);
	}

	/* Copies the frame's registers into the moving register cell and notifies the write barrier. */
	values = vm_generator_registers_values(regs);
	memcpy(values, registers, (size_t)count * sizeof(vm_value));
	vm_write_range(realm->heap, regs, values, count);

	/* Saves the frame header values and resumption point on the generator. */
	vm_write(realm->heap, generator, &generator->this_value, frame[FRAME_THIS]);
	generator->argument_count = (uint32_t)frame[FRAME_ARGC];
	vm_write(realm->heap, generator, &generator->new_target, frame[FRAME_NEW_TARGET]);
	generator->pc = next;
	generator->value_register = words[2];
	generator->how_register = words[3];

	/* Only delegated results bypass the built-in generator method's result wrapper. */
	generator->direct_result = 0;
	if (words[0] == VM_OP_SUSPEND_RESULT)
		generator->direct_result = 1;

	/* What the run waits for: an await, or a yield. */
	generator->suspend_kind = VM_SUSPEND_YIELD;
	if (words[0] == VM_OP_AWAIT)
		generator->suspend_kind = VM_SUSPEND_AWAIT;

	/* The frame is popped, and the run ends with the value. */
	run->result = registers[words[1]];
	run->suspended = 1;
	realm->stack_top = run->base;

	/* Succeeded: the run is over until the generator is resumed. */
	return INTERPRETER_DONE;
}

/*
 * Finds the handler of the realm's exception from the running
 * instruction outwards through the run's frames; 0 when one takes it (the
 * run goes on there), VM_THROWN when the run's entry frame has none, and
 * VM_TERMINATED (the exception dropped) when the task was asked to end.
 * An error WebAssembly's code never catches passes the handlers of its
 * frames; a null caught there is kept as the empty value, for its
 * VM_VALUE_NULL is no exception.
 */
static int
interpreter_unwind(
	struct interpreter *run)
{
	struct vm_realm *realm;
	struct vm_function *function;
	const struct vm_handler *handler;
	const struct vm_object *object;
	vm_value caught;
	uint32_t throw_pc;
	uint32_t caller;
	uint32_t index;
	uint32_t handler_count;
	int uncatchable;
	int is_object;
	int status;

	/* A task asked to end gives the exception to no handler: it is dropped with the run's frames. */
	realm = run->realm;
	status = vm_termination_poll(realm->heap);
	if (status != 0) {
		realm->exception = VM_VALUE_UNDEFINED;
		return status;
	}

	/* From the instruction that threw, frame by frame. */
	throw_pc = run->pc;

	/*
	 * A new exception's place is the instruction that threw it; an
	 * exception coming back out of a nested run keeps the place the inner
	 * run found.
	 */
	if (realm->throw_line == 0 || !vm_same_object(realm->throw_value, realm->exception)) {
		realm->throw_value = realm->exception;
		realm->throw_line = 0;
		realm->throw_column = 0;

		/* Preserve defining-source metadata before any bytecode frame is removed. */
		function = interpreter_function(realm, run->base);
		realm->throw_source = function->source;
		vm_code_position(run->code, throw_pc, &realm->throw_line, &realm->throw_column);
		interpreter_note_stack(run);
	}

	/* A trap's error or a stack overflow's passes WebAssembly's handlers, whoever throws it again. */
	uncatchable = 0;
	is_object = vm_value_is_object(realm->exception);
	if (is_object) {
		object = vm_object_of(realm->exception);
		if ((object->flags & VM_OBJECT_WASM_UNCATCHABLE) != 0U)
			uncatchable = 1;
	}

	/* Looks for a handler in each frame outwards. */
	for (;;) {
		/* A frame of WebAssembly's looks at none of its handlers for such an error. */
		handler_count = run->code->handler_count;
		if (uncatchable != 0 && (run->code->flags & VM_CODE_WASM) != 0U)
			handler_count = 0;

		/* A handler of this frame whose range holds the instruction. */
		for (index = 0; index < handler_count; index++) {
			handler = &run->code->handlers[index];
			if (throw_pc < handler->start || throw_pc >= handler->end)
				continue;

			/* A null caught by WebAssembly's code is the empty value, apart from the null reference. */
			caught = realm->exception;
			if ((run->code->flags & VM_CODE_WASM) != 0U && caught == VM_VALUE_NULL)
				caught = VM_VALUE_EMPTY;

			/* It takes the exception, and the frame goes on there. */
			realm->stack[run->base + FRAME_HEADER + handler->exception_register] = caught;
			realm->exception = VM_VALUE_UNDEFINED;
			run->pc = handler->handler;

			/*
			 * A caught exception's place is forgotten, so throwing it again records the new place.  The browser's own
			 * code keeps the place of what it catches from a page's script (a custom element's callback), which it
			 * then reports (reportError) as thrown from there; a throw of its own records its place anew.
			 * WebAssembly's code keeps it too, for what it rethrows is reported from where it was first thrown.
			 */
			if ((run->code->flags & (VM_CODE_BROWSER | VM_CODE_WASM)) != 0U && realm->throw_source != VM_VALUE_UNDEFINED)
				return 0;
			realm->throw_value = VM_VALUE_UNDEFINED;
			realm->throw_source = VM_VALUE_UNDEFINED;
			realm->throw_line = 0;
			return 0;
		}

		/* Without one, the frame is popped; the entry frame's end leaves the run. */
		caller = (uint32_t)realm->stack[run->base + FRAME_CALLER];
		throw_pc = (uint32_t)realm->stack[run->base + FRAME_RETURN];
		realm->stack_top = run->base;
		if (caller == 0U)
			return VM_THROWN;

		/* The caller's call instruction is where the search goes on. */
		run->base = caller - 1U;
		function = vm_function_fixed_part(realm->stack[run->base + FRAME_FUNCTION]);
		run->code = function->code;
		throw_pc -= interpreter_call_words(run->code);
	}
}

/*
 * Runs one instruction of spreading and destructuring.
 * The opcode is a constant where an instruction's own function calls it, so
 * that only its case is left there.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_spread_body(
	struct interpreter *run,
	uint32_t opcode,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_realm *realm;
	vm_value value;
	int done;
	int outcome;
	int how;
	int status;

	/* Each instruction; one that computes a value has it in the run's slot first. */
	realm = run->realm;
	switch (opcode) {
	case VM_OP_DELEGATE_START:
		status = vm_delegate_start(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_DELEGATE_STEP:
		/* Decode the completion before invoking user iterator methods. */
		how = vm_value_as_int32(registers[words[4]]);
		status = vm_delegate_step(realm, registers[words[2]], registers[words[3]], how, &run->slots[0], &outcome);

		/* Both outputs are written once the callbacks and the getters have finished. */
		if (status == 0)
			registers[words[5]] = vm_value_int32(outcome);
		break;
	case VM_OP_ASYNC_DELEGATE_START:
		status = vm_async_delegate_start(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_ASYNC_DELEGATE_CALL:
		/* Decode the completion before invoking user iterator methods. */
		how = vm_value_as_int32(registers[words[4]]);
		status = vm_async_delegate_call(realm, registers[words[2]], registers[words[3]], how, &run->slots[0], &outcome);

		/* Both outputs are written once the callbacks have finished. */
		if (status == 0)
			registers[words[5]] = vm_value_int32(outcome);
		break;
	case VM_OP_ITER_RESULT:
		status = vm_iter_result(realm, registers[words[3]], &run->slots[0], &done);

		/* Both outputs are written once the getters have returned. */
		if (status == 0)
			registers[words[2]] = vm_value_boolean(done);
		break;
	case VM_OP_ITER_START:
		status = vm_iter_start(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_ASYNC_ITER_START:
		status = vm_async_iter_start(realm, registers[words[3]], &run->slots[0], &done);

		/* Both outputs are written once the methods called have returned. */
		if (status == 0)
			registers[words[2]] = vm_value_boolean(done);
		break;
	case VM_OP_CHECK_OBJECT:
		/* An iterator's result must be an object. */
		if (!vm_value_is_object(registers[words[1]])) {
			status = vm_throw_type_error(realm, "Iterator result is not an object");
			return status;
		}

		/* Any object will do. */
		return 0;
	case VM_OP_ITER_NEXT:
		status = vm_iter_next(realm, registers[words[2]], &run->slots[0], &done);
		break;
	case VM_OP_ITER_REST:
		status = vm_iter_rest(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_ITER_SKIP:
		status = vm_iter_skip(realm, registers[words[1]]);
		return status;
	case VM_OP_ITER_CLOSE:
		status = vm_iter_close(realm, registers[words[1]], (int)words[2]);
		return status;
	case VM_OP_ARRAY_SPREAD:
		status = vm_array_spread(realm, registers[words[1]], registers[words[2]]);
		return status;
	case VM_OP_COPY_DATA:
		status = vm_copy_data_properties(realm, registers[words[1]], registers[words[2]]);
		return status;
	case VM_OP_OBJECT_REST:
		status = vm_object_rest(realm, registers[words[2]], registers[words[3]], &run->slots[0]);
		break;
	case VM_OP_CALL_ARRAY:
		/* The C stack is cleared around it as around a call without a spread (interpreter_call_native). */
		interpreter_settle_stack(realm->heap);
		status = vm_call_array_engine(realm, registers[words[2]], registers[words[3]], registers[words[4]], 0, &run->slots[0]);
		interpreter_settle_stack(realm->heap);
		break;
	case VM_OP_CONSTRUCT_ARRAY:
		/* The same around a construction. */
		interpreter_settle_stack(realm->heap);
		status = vm_call_array_engine(realm, registers[words[2]], VM_VALUE_UNDEFINED, registers[words[3]], 1, &run->slots[0]);
		interpreter_settle_stack(realm->heap);
		break;
	case VM_OP_CHECK_COERCIBLE:
		/* An object pattern cannot take its properties from undefined or null. */
		if (registers[words[1]] == VM_VALUE_UNDEFINED || registers[words[1]] == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot destructure a value that is undefined or null.");
			return status;
		}

		/* Any other value can be destructured. */
		return 0;
	case VM_OP_ARGS_REST:
		status = interpreter_args_rest(run, registers[words[2]], words[3]);
		break;
	case VM_OP_MAP_ARGUMENTS:
		status = interpreter_map_arguments(realm, &registers[words[1]], &registers[words[2]],
		    &run->code->constants[words[3]], (uint32_t)realm->stack[run->base + FRAME_ARGC]);
		return status;
	default:
		return EINVAL;
	}

	/* A failed instruction writes nothing. */
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the value in the first operand's register. */
	registers[words[1]] = value;
	return 0;
}

/* The same for the step, which has the opcode in the instruction. */
static int
interpreter_spread(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	int status;

	/* The body with the instruction's opcode. */
	status = interpreter_spread_body(run, words[0], words, registers);
	return status;
}

/*
 * Runs one instruction of classes.
 * The opcode is a constant where an instruction's own function calls it, so
 * that only its case is left there.
 */
static PORTABLE_ALWAYS_INLINE int
interpreter_class_body(
	struct interpreter *run,
	uint32_t opcode,
	const uint32_t *words,
	vm_value *registers)
{
	struct vm_realm *realm;
	struct vm_function *function;
	struct vm_symbol *symbol;
	const struct vm_script_source *script;
	vm_value *header;
	vm_value value;
	int strict;
	int status;

	/* Each instruction; one that computes a value has it in the run's slot first. */
	realm = run->realm;
	switch (opcode) {
	case VM_OP_LOAD_NEW_TARGET:
		registers[words[1]] = realm->stack[run->base + FRAME_NEW_TARGET];
		return 0;
	case VM_OP_CLASS_SETUP:
		status = vm_class_setup(realm, registers[words[2]], registers[words[3]], &run->slots[0]);
		break;
	case VM_OP_DEFINE_METHOD:
		status = vm_define_method(realm, registers[words[1]], registers[words[2]], registers[words[3]], words[4]);
		return status;
	case VM_OP_SET_FUNCTION_NAME:
		status = vm_set_function_name(realm, registers[words[1]], registers[words[2]], words[3]);
		return status;
	case VM_OP_LOAD_HOME:
		/* The running method's home object, in its function's data. */
		function = interpreter_function(realm, run->base);
		registers[words[1]] = function->data;
		return 0;
	case VM_OP_LOAD_SCRIPT_BASE:
		/* The base URL of the script or module the running code was made in (its closures inherit the source). */
		function = interpreter_function(realm, run->base);
		script = vm_script_source_of(function->source);
		value = VM_VALUE_UNDEFINED;
		if (script != NULL && script->base != NULL)
			value = vm_value_cell(script->base);
		registers[words[1]] = value;
		return 0;
	case VM_OP_LOAD_IMPORT_LOADER:
		/* The realm's loader of import(): kept in the realm, where no script can reach or replace it. */
		registers[words[1]] = realm->import_loader;
		return 0;
	case VM_OP_GET_SUPER:
		status = vm_get_super(realm, registers[words[2]], &INTERPRETER_REGISTERS(run)[words[3]], registers[words[4]], &run->slots[0]);
		break;
	case VM_OP_LOAD_SUPER_BASE:
		status = vm_super_base(realm, registers[words[2]], &run->slots[0]);
		break;
	case VM_OP_PUT_SUPER:
	case VM_OP_PUT_SUPER_STRICT:
		/* A STRICT write is strict whatever its function is. */
		strict = 1;
		if (opcode == VM_OP_PUT_SUPER)
			strict = interpreter_is_strict(run);
		status = vm_put_super(realm, registers[words[1]], registers[words[2]], registers[words[3]], registers[words[4]], strict);
		return status;
	case VM_OP_SET_HOME:
		/* Only a bytecode function keeps a home object in its data. */
		if (vm_value_is_object(registers[words[1]])) {
			function = vm_function_of(registers[words[1]]);
			if (function->object.kind == VM_KIND_FUNCTION && function->code != NULL)
				vm_write(realm->heap, function, &function->data, registers[words[2]]);
		}
		return 0;
	case VM_OP_SUPER_CONSTRUCT:
	case VM_OP_SUPER_CONSTRUCT_ARRAY:
		/* The running constructor's own super(...): its function, new.target and this are its frame's. */
		header = &realm->stack[run->base];

		/* The C stack is cleared around it as around new (interpreter_construct_apart). */
		interpreter_settle_stack(realm->heap);
		if (opcode == VM_OP_SUPER_CONSTRUCT)
			status = interpreter_super_construct(run, &header[FRAME_FUNCTION], &header[FRAME_NEW_TARGET], &header[FRAME_THIS], &registers[words[2]], words[3]);
		else
			status = interpreter_super_construct_array(run, &header[FRAME_FUNCTION], &header[FRAME_NEW_TARGET], &header[FRAME_THIS], &registers[words[2]]);
		interpreter_settle_stack(realm->heap);

		/* The object made is this, and super()'s value. */
		if (status == 0)
			header[FRAME_THIS] = run->slots[0];
		break;
	case VM_OP_SUPER_CALL:
		/* The same construction for the constructor around an arrow function, whose own values the registers hold; CHECK_UNBOUND follows. */
		interpreter_settle_stack(realm->heap);
		status = interpreter_super_construct_array(run, &registers[words[2]], &registers[words[3]], NULL, &registers[words[4]]);
		interpreter_settle_stack(realm->heap);
		break;
	case VM_OP_CHECK_UNBOUND:
		/* this is bound once: here after the parent's construction, which may have bound it. */
		if (registers[words[1]] != VM_VALUE_EMPTY) {
			status = vm_throw_reference_error(realm, "super() was called again in a constructor that had called it");
			return status;
		}
		return 0;
	case VM_OP_BIND_THIS:
		/* The constructor's frame takes the this its arrow functions may have bound. */
		realm->stack[run->base + FRAME_THIS] = registers[words[1]];
		return 0;
	case VM_OP_NEW_PRIVATE_NAME:
		/* A symbol marked as a private name, described by the constant. */
		symbol = vm_symbol_create(realm->heap, run->code->constants[words[2]]);
		if (symbol == NULL)
			return ENOMEM;
		symbol->private_name = 1;
		registers[words[1]] = vm_value_cell(symbol);
		return 0;
	case VM_OP_PRIVATE_GET:
		status = vm_private_get(realm, registers[words[2]], registers[words[3]], &run->slots[0]);
		break;
	case VM_OP_PRIVATE_SET:
		status = vm_private_set(realm, registers[words[1]], registers[words[2]], registers[words[3]]);
		return status;
	case VM_OP_PRIVATE_DEFINE:
		status = vm_private_define(realm, registers[words[1]], registers[words[2]], registers[words[3]]);
		return status;
	case VM_OP_PRIVATE_COPY:
		status = vm_private_copy(realm, registers[words[1]], registers[words[2]], registers[words[3]]);
		return status;
	case VM_OP_PRIVATE_IN:
		status = vm_private_in(realm, registers[words[2]], registers[words[3]], &run->slots[0]);
		break;
	default:
		return EINVAL;
	}

	/* A failed instruction writes nothing. */
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;

	/* Succeeded: the value in the first operand's register. */
	registers[words[1]] = value;
	return 0;
}

/* The same for the step, which has the opcode in the instruction. */
static int
interpreter_class(
	struct interpreter *run,
	const uint32_t *words,
	vm_value *registers)
{
	int status;

	/* The body with the instruction's opcode. */
	status = interpreter_class_body(run, words[0], words, registers);
	return status;
}

/*
 * Runs super(...) for a derived class's constructor: the parent (the
 * constructor's own prototype) constructs with the constructor's new.target.
 * The object it makes is left in the run's slot 0, which a failure may leave
 * written; the caller binds it to this.  this is bound once: when bound is
 * not NULL, what it holds after the construction must be the empty value,
 * else a ReferenceError (with NULL the caller checks).  The values are where
 * the collector knows them.
 */
static int
interpreter_super_construct(
	struct interpreter *run,
	const vm_value *constructor,
	const vm_value *new_target,
	const vm_value *bound,
	const vm_value *args,
	unsigned count)
{
	struct vm_realm *realm;
	struct vm_function *function;
	int is_constructor;
	int status;

	/* The parent, which must construct. */
	realm = run->realm;
	function = vm_function_of(*constructor);
	run->slots[0] = VM_VALUE_NULL;
	if (function->object.link.prototype != VM_VALUE_NULL)
		run->slots[0] = vm_value_cell(vm_object_prototype(&function->object));
	is_constructor = vm_value_is_constructor(run->slots[0]);
	if (!is_constructor) {
		status = vm_throw_type_error(realm, "Super constructor is not a constructor");
		return status;
	}

	/* The construction, with the constructor's new.target; the object takes the parent's place. */
	status = vm_function_construct_engine(realm, &run->slots[0], args, count, new_target, &run->slots[0]);
	if (status != 0)
		return status;

	/* this is bound once. */
	if (bound != NULL && *bound != VM_VALUE_EMPTY) {
		status = vm_throw_reference_error(realm, "super() was called again in a constructor that had called it");
		return status;
	}

	/* Succeeded: the object is in slot 0, to be this. */
	return 0;
}

/*
 * The same with the arguments in an array, which a register holds.  The
 * elements are read in turn, and a getter may run script between them: the
 * collector knows of those the list has so far.
 */
static int
interpreter_super_construct_array(
	struct interpreter *run,
	const vm_value *constructor,
	const vm_value *new_target,
	const vm_value *bound,
	const vm_value *array)
{
	struct vm_heap *heap;
	struct vm_pin_vector pin;
	vm_value *args;
	size_t filled;
	size_t mark;
	uint32_t count;
	uint32_t index;
	int status;

	/* The list, as long as the array is now. */
	count = vm_object_of(*array)->length;
	if ((size_t)count + 1U > SIZE_MAX / sizeof(*args))
		return EOVERFLOW;
	args = calloc((size_t)count + 1U, sizeof(*args));
	if (args == NULL)
		return ENOMEM;

	/* The collector sees as many values of it as were read. */
	heap = run->realm->heap;
	filled = 0;
	mark = vm_pin_enter(heap);
	vm_pin_vector(heap, &pin, &args, &filled);

	/* Each element is read into the run's slot, and only then put in the list. */
	status = 0;
	for (index = 0; index < count; index++) {
		status = vm_property_get(run->realm, array, vm_value_int32((int32_t)index), &run->slots[0]);
		if (status != 0)
			goto cleanup;
		args[index] = interpreter_take(run, 0U);
		filled++;
	}

	/* The construction, whose object is left in the same slot. */
	status = interpreter_super_construct(run, constructor, new_target, bound, args, count);

cleanup:
	/* The collector forgets the list before its memory is freed. */
	vm_pin_leave(heap, mark);
	free(args);
	if (status != 0)
		return status;

	/* Succeeded: super() is this. */
	return 0;
}

/*
 * Makes the array of a rest parameter: the arguments object's elements from
 * a first index.  The array is left in the run's slot 0, which a failure may
 * leave written.
 */
static int
interpreter_args_rest(
	struct interpreter *run,
	vm_value arguments,
	uint32_t first)
{
	struct vm_realm *realm;
	uint32_t index;
	int done;
	int status;

	/* The arguments in order, skipping those before the first; the iterator is in a slot of its own. */
	realm = run->realm;
	status = vm_iter_start(realm, arguments, &run->slots[1]);
	for (index = 0; status == 0 && index < first; index++)
		status = vm_iter_next(realm, run->slots[1], &run->slots[0], &done);

	/* The rest as an array. */
	if (status == 0)
		status = vm_iter_rest(realm, run->slots[1], &run->slots[0]);

	/* The iterator is no longer needed after exhaustion or failure. */
	run->slots[1] = VM_VALUE_UNDEFINED;
	if (status != 0)
		return status;

	/* Succeeded: the array. */
	return 0;
}

/* Throws a new error of a kind (enum vm_error_kind) with a message (a string constant). */
static int
interpreter_throw_error(
	struct vm_realm *realm,
	uint32_t kind,
	vm_value message)
{
	struct wb_buffer text;
	int status;

	/* The message as UTF-8. */
	wb_buffer_init(&text);
	status = vm_string_to_utf8((struct vm_string *)vm_value_as_cell(message), &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The error. */
	status = vm_throw_error(realm, (int)kind, wb_buffer_string(&text));
	wb_buffer_release(&text);

	/* Reports the throw. */
	return status;
}

/* Reports the function a frame runs. */
static struct vm_function *
interpreter_function(
	const struct vm_realm *realm,
	uint32_t base)
{
	/* The header's function slot holds its value. */
	return vm_function_of(realm->stack[base + FRAME_FUNCTION]);
}

/* Pins the values of a run, which hold values already (the empty value, 0), for the function that enters it from C. */
static __inline void
interpreter_pin_run(
	struct vm_heap *heap,
	struct interpreter *run)
{
	/* The result, the generator and the slots follow one another: one entry stands for all of them. */
	vm_pin_local_values(heap, &run->result, INTERPRETER_VALUES);
}

/* Takes the value out of one of the run's slots, which keeps nothing alive afterwards. */
static __inline vm_value
interpreter_take(
	struct interpreter *run,
	unsigned slot)
{
	vm_value value;

	/* The slot is for the next instruction to use. */
	value = run->slots[slot];
	run->slots[slot] = VM_VALUE_UNDEFINED;
	return value;
}

/*
 * Converts a value to a property's key, which is never moved; an object's
 * methods run.  The key is left in the run's slot 1 as well, which alone
 * keeps a symbol that such a method made: the instruction empties the slot
 * when it no longer uses the key.  A failure leaves it empty.
 */
static int
interpreter_key(
	struct interpreter *run,
	vm_value value,
	vm_key *key)
{
	int status;

	/* The key; what a failed conversion wrote is none. */
	status = vm_to_key(run->realm, value, &run->slots[1]);
	*key = run->slots[1];
	if (status != 0) {
		run->slots[1] = VM_VALUE_UNDEFINED;
		return status;
	}

	/* Succeeded: the key, kept by the slot. */
	return 0;
}

/*
 * Clears the unused C stack before and after a call out of the loop, while
 * a collection or a large owner is recent (vm_heap.stack_stale).
 */
static __inline void
interpreter_settle_stack(
	struct vm_heap *heap)
{
	/* Most calls find nothing to clear. */
	if (heap->stack_stale != 0U)
		interpreter_clear_stack(heap);
}

/*
 * Clears the part of the C stack below the caller's frame that the functions
 * it called have used.  The functions called next do not write every word of
 * their frames, and the collector would take what the last ones left there
 * for values in use.  The writes are volatile, for nothing reads them.
 */
static PORTABLE_NOINLINE void
interpreter_clear_stack(
	struct vm_heap *heap)
{
	volatile uintptr_t below[INTERPRETER_CLEAR_WORDS];
	volatile uintptr_t *word;
	size_t index;

	/* The words of this function's own frame, which are those of the frames that ended. */
	word = below;
	for (index = 0; index < INTERPRETER_CLEAR_WORDS; index++)
		word[index] = 0;

	/* One clearing less until the next collection, or the next large owner. */
	heap->stack_stale--;
}

/* Tells whether the running code is strict mode code. */
static int
interpreter_is_strict(
	const struct interpreter *run)
{
	/* The code unit's flag. */
	if ((run->code->flags & VM_CODE_STRICT) != 0U)
		return 1;

	/* Sloppy code. */
	return 0;
}

/* Reads a raw f64's bits as a double. */
static double
interpreter_f64(
	vm_value bits)
{
	double number;

	/* The same 64 bits. */
	memcpy(&number, &bits, sizeof(number));

	/* Reports the double. */
	return number;
}

/* Writes a double as a raw f64's bits. */
static vm_value
interpreter_bits(
	double number)
{
	vm_value bits;

	/* The same 64 bits. */
	memcpy(&bits, &number, sizeof(bits));

	/* Reports the bits. */
	return bits;
}

/* Marks what a captured call stack keeps: its text, and each frame's function name and source metadata. */
static void
interpreter_stack_trace_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_stack_trace *trace;
	uint32_t index;

	/* The text, once the stack was read. */
	trace = (struct vm_stack_trace *)cell;
	vm_visit_value(visitor, &trace->text);

	/* The message the error was made with. */
	vm_visit_value(visitor, &trace->message);

	/* The frames, until then. */
	for (index = 0; index < trace->count; index++) {
		vm_visit_value(visitor, &trace->frames[index].name);
		vm_visit_value(visitor, &trace->frames[index].source);
		vm_visit_value(visitor, &trace->frames[index].function);
		vm_visit_value(visitor, &trace->frames[index].receiver);
	}

	/* Succeeded: what the stack names is kept. */
	return;
}

/* What a walk of the frames is at: the trace it fills (NULL to count), how many it may keep and has kept, and the skipping. */
struct interpreter_walker {
	struct vm_realm *realm;
	vm_value skip;
	uint32_t limit;
	struct vm_stack_trace *trace;
	uint32_t count;
	int skipping;
	int full;
};

/* The frame of a native function that browser code called, which shows nothing (walk_frame's flags; not a VM_FRAME_ flag). */
#define INTERPRETER_FRAME_HIDDEN	0x80000000U

/*
 * Walks the realm's frames, innermost first: through each run's frames and
 * on to the run it was entered from, with the frames of the built-in native
 * functions that run above each one.  Stores up to limit frames in the
 * trace (when it is not NULL) and the number of them in *count.
 *
 * A running native function leaves its caller's current instruction at the
 * call or construction (the running instruction), so the position of a
 * frame is that of the instruction its run stopped at, and of an outer
 * frame the call it is waiting for.  When skip is a function, the frames up
 * to and including the innermost one of that function are not kept (none
 * are when it is not on the stack).  The browser's own code, the native
 * functions it calls and the host's native functions show no frame, as a
 * page's call stack shows none in V8.  Reports whether skip was found (1
 * when there is none).
 */
static int
interpreter_walk(
	struct vm_realm *realm,
	vm_value skip,
	uint32_t limit,
	struct vm_stack_trace *trace,
	uint32_t *count)
{
	struct interpreter_walker walker;
	const struct vm_native_frame *native;
	struct interpreter *run;
	struct vm_function *function;
	vm_value receiver;
	uint32_t base;
	uint32_t pc;
	uint32_t caller;
	uint32_t flags;
	uint32_t hidden;

	/* Without a skip every frame counts; with one, none does until it is found. */
	walker.realm = realm;
	walker.skip = skip;
	walker.limit = limit;
	walker.trace = trace;
	walker.count = 0;
	walker.skipping = 0;
	if (skip != VM_VALUE_UNDEFINED)
		walker.skipping = 1;
	walker.full = 0;
	*count = 0;
	native = realm->natives;
	run = realm->running;
	if (run == NULL)
		return !walker.skipping;
	base = run->base;
	pc = run->pc;
	while (!walker.full) {
		/*
		 * The frame's function: a native function the browser's own code
		 * called shows nothing, as a host's does not, unless that code is of
		 * the language's built-ins (VM_CODE_BUILTIN), whose calls of the
		 * built-in natives show as V8's built-ins' do.
		 */
		function = interpreter_function(realm, base);
		hidden = 0;
		if (function->code != NULL && (function->code->flags & (VM_CODE_BROWSER | VM_CODE_BUILTIN)) == VM_CODE_BROWSER)
			hidden = INTERPRETER_FRAME_HIDDEN;

		/* The natives that this frame called and that run now, innermost first (one called from C has no frame under it). */
		while (native != NULL && native->run == NULL)
			native = native->outer;
		while (native != NULL && native->run == run && native->base == base && !walker.full) {
			interpreter_walk_frame(&walker, native->function, native->this_value, 0, native->flags | VM_FRAME_NATIVE | hidden);
			native = native->outer;
		}
		if (walker.full)
			break;

		/* The frame itself: where it stands, its this, and whether new runs it. */
		receiver = realm->stack[base + FRAME_THIS];
		flags = 0;
		if ((realm->stack[base + FRAME_RESULT] & FRAME_CONSTRUCT) != 0U)
			flags = VM_FRAME_CONSTRUCT;
		interpreter_walk_frame(&walker, function, receiver, pc, flags);

		/* The caller in the same run: it stands at the call that is waiting. */
		caller = (uint32_t)realm->stack[base + FRAME_CALLER];
		if (caller != 0U) {
			pc = (uint32_t)realm->stack[base + FRAME_RETURN];
			base = caller - 1U;
			pc -= interpreter_call_words(interpreter_function(realm, base)->code);
			continue;
		}

		/* The entry frame: the run it was entered from stands where its native function was called. */
		run = run->outer;
		if (run == NULL)
			break;
		base = run->base;
		pc = run->pc;
	}

	/* A function that was not found on the stack leaves no frames. */
	if (walker.skipping)
		return 0;
	*count = walker.count;
	return 1;
}

/*
 * Adds one frame to a walk: the frame of the function skipped to ends the
 * skipping, a frame that shows nothing is passed by, and the frames after
 * the limit end the walk.  pc is where a bytecode frame stands.
 */
static void
interpreter_walk_frame(
	struct interpreter_walker *walker,
	struct vm_function *function,
	vm_value receiver,
	uint32_t pc,
	uint32_t flags)
{
	struct vm_realm *realm;
	struct vm_stack_trace *trace;
	struct vm_stack_frame *frame;
	vm_value name;

	/* The frame of the function skipped to ends the skipping. */
	realm = walker->realm;
	if (walker->skipping) {
		if (vm_same_object(vm_value_cell(function), walker->skip))
			walker->skipping = 0;
		return;
	}

	/* The browser's own code, a native function it called, and a native function that is not the language's (or only passes a call on), show no frame. */
	name = VM_VALUE_EMPTY;
	if ((flags & VM_FRAME_NATIVE) != 0U) {
		if ((flags & INTERPRETER_FRAME_HIDDEN) != 0U)
			return;
		if ((function->object.flags & VM_OBJECT_BUILTIN_FRAME) == 0U || function->bound_target != VM_VALUE_UNDEFINED)
			return;

		/* A built-in without a name shows none either. */
		name = vm_function_debug_value(realm->heap, function);
		if (name == VM_VALUE_EMPTY)
			return;
	} else if (function->code != NULL && (function->code->flags & VM_CODE_BROWSER) != 0U) {
		return;
	}

	/* The frames after the limit are not looked at. */
	if (walker->count >= walker->limit) {
		walker->full = 1;
		return;
	}

	/* A count only: nothing more is read. */
	if (walker->trace == NULL) {
		walker->count++;
		return;
	}

	/* One frame: the function, its name, where it stands, its this, and whether new runs it. */
	if ((flags & VM_FRAME_NATIVE) == 0U)
		name = vm_function_debug_value(realm->heap, function);
	if (receiver == VM_VALUE_EMPTY)
		receiver = VM_VALUE_UNDEFINED;
	trace = walker->trace;
	frame = &trace->frames[walker->count];
	vm_write(realm->heap, trace, &frame->name, name);
	vm_write(realm->heap, trace, &frame->source, vm_function_now(function)->source);
	vm_write(realm->heap, trace, &frame->function, vm_value_cell(function));
	vm_write(realm->heap, trace, &frame->receiver, receiver);
	frame->line = 0;
	frame->column = 0;
	if ((flags & VM_FRAME_NATIVE) == 0U)
		vm_code_position(function->code, pc, &frame->line, &frame->column);
	frame->flags = flags & (VM_FRAME_NATIVE | VM_FRAME_CONSTRUCT);
	walker->count++;
}

/* Records where each frame stands, from the throwing frame outwards (line:column of its running instruction), for a developer's diagnosis. */
static void
interpreter_note_stack(
	const struct interpreter *run)
{
	struct vm_realm *realm;
	struct vm_function *function;
	const struct vm_code *code;
	uint32_t base;
	uint32_t caller;
	uint32_t pc;
	uint32_t line;
	uint32_t column;
	size_t used;
	unsigned depth;
	int written;

	realm = run->realm;
	realm->throw_stack[0] = '\0';
	used = 0;
	base = run->base;
	code = run->code;
	pc = run->pc;
	for (depth = 0; depth < 12U; depth++) {
		line = 0;
		column = 0;
		vm_code_position(code, pc, &line, &column);
		written = snprintf(realm->throw_stack + used, sizeof(realm->throw_stack) - used, "%s%u:%u", used == 0 ? "" : " < ", (unsigned)line, (unsigned)column);
		if (written < 0 || (size_t)written >= sizeof(realm->throw_stack) - used)
			break;
		used += (size_t)written;
		caller = (uint32_t)realm->stack[base + FRAME_CALLER];
		if (caller == 0U)
			break;
		pc = (uint32_t)realm->stack[base + FRAME_RETURN];
		base = caller - 1U;
		function = interpreter_function(realm, base);
		code = function->code;
		pc -= interpreter_call_words(code);
	}
	if (getenv("BROWSER_STACK_ALL") != NULL)
		fprintf(stderr, "throw: %s\n", realm->throw_stack);
	if (getenv("BROWSER_THROW_LOG") != NULL)
		interpreter_log_throw(realm, getenv("BROWSER_THROW_LOG"));
}

/*
 * Appends an exception, caught or not, to a log: its script's file name (none for an address that is no .js or m=NAMES,
 * as an inline script's), where its frames stand, and its text.  The text ends, with <the bytes left out>, at a word that
 * may be the page's own: a long one, half a quotation, or one with a character an engine's message has not.
 */
static void
interpreter_log_throw(
	struct vm_realm *realm,
	const char *path)
{
	static const char plain[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$.,:;()[]{}<>#'=+-*!?&|0123456789";
	static unsigned lines;
	const struct vm_script_source *source;
	struct wb_buffer text;
	vm_value exception;
	vm_value string;
	const char *word;
	size_t length;
	size_t mark;
	size_t quote;
	size_t start;
	FILE *file;

	/* A log that is long enough, or that does not open, takes nothing. */
	file = NULL;
	if (lines < 20000U)
		file = fopen(path, "a");
	if (file == NULL)
		return;
	lines++;

	/* The end of the script's address, without the query, and the frames. */
	wb_buffer_init(&text);
	source = vm_script_source_of(realm->throw_source);
	if (source != NULL && source->url != NULL)
		(void)vm_string_to_utf8(source->url, &text);
	word = wb_buffer_string(&text);
	length = strcspn(word, "?#");
	for (start = length; start > 0 && word[start - 1U] != '/'; start--)
		continue;
	if ((length < 3U || memcmp(word + length - 3U, ".js", 3) != 0) && strncmp(word + start, "m=", 2) != 0)
		start = length;
	fprintf(file, "%.*s %s ", (int)(length - start < 60U ? length - start : 60U), word + start, realm->throw_stack);

	/* The exception as a string (it stays the pending one), up to the first word to leave out. */
	wb_buffer_clear(&text);
	mark = vm_pin_enter(realm->heap);
	exception = realm->exception;
	vm_pin_argument(realm->heap, &exception);
	vm_pin_local(realm->heap, &string);
	if (vm_value_to_string(realm, exception, &string) == 0)
		(void)vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(string), &text);
	realm->exception = exception;
	vm_pin_leave(realm->heap, mark);
	(void)wb_buffer_append_byte(&text, ' ');
	for (start = 0; start < text.length && start < 200U; start += length + 1U) {
		word = wb_buffer_string(&text) + start;
		length = strcspn(word, " ");
		quote = strcspn(word, "'");
		if (length > 28U ||
		    strspn(word, plain) < length ||
		    (length > 12U && strcspn(word, "0123456789") < length) ||
		    (quote < length && quote + 1U + strcspn(word + quote + 1U, "'") >= length))
			break;
	}
	fprintf(file, "%.*s<%u>\n", (int)start, wb_buffer_string(&text), (unsigned)(text.length - start));
	fclose(file);
	wb_buffer_release(&text);
}

/*
 * Makes an arguments object follow its function's parameters: the indices
 * below both the argument count and the slots' length whose unit names a
 * slot of the environment read and write that slot from now on.  The three
 * values are in registers and a constant, which the collector knows.
 */
static int
interpreter_map_arguments(
	struct vm_realm *realm,
	const vm_value *arguments,
	const vm_value *env,
	const vm_value *slots,
	uint32_t count)
{
	struct interpreter_arguments_map *map;
	const struct vm_string *units;
	struct vm_object *object;
	uint32_t index;
	uint32_t mapped;
	uint16_t unit;

	/* Only indices that have both an argument and a parameter follow. */
	units = (const struct vm_string *)vm_value_as_cell(*slots);
	if (count > units->length)
		count = units->length;
	mapped = 0;
	for (index = 0; index < count; index++) {
		if (vm_string_at(units, index) != 0U)
			mapped++;
	}
	if (mapped == 0)
		return 0;
	if (!vm_value_is_object(*arguments) || !vm_value_is_cell(*env) || vm_value_as_cell(*env)->type != &vm_env_type)
		return EINVAL;

	/* The map; the units are read again after it. */
	map = vm_heap_alloc(realm->heap, &interpreter_arguments_map_type, sizeof(*map) + (size_t)count * sizeof(uint32_t));
	if (map == NULL)
		return ENOMEM;
	map->heap = realm->heap;
	map->env = vm_env_of(*env);
	map->count = count;
	map->mapped = mapped;
	units = (const struct vm_string *)vm_value_as_cell(*slots);
	for (index = 0; index < count; index++) {
		unit = vm_string_at(units, index);
		map->slots[index] = ARGUMENTS_UNMAPPED;
		if (unit != 0U)
			map->slots[index] = (uint32_t)unit - 1U;
	}

	/* The object reads and writes through it (the object may be older than the map). */
	object = vm_object_of(*arguments);
	vm_write(realm->heap, object, &object->internal, vm_value_cell(map));
	object->native_operations = &interpreter_arguments_operations;
	return 0;
}

/* Marks the environment an arguments map follows. */
static void
interpreter_arguments_map_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct interpreter_arguments_map *map;

	map = (struct interpreter_arguments_map *)cell;
	if (map->env != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, map->env);
}

/* Finds the environment slot a key of a following arguments object reads (0 when the key does not follow). */
static int
interpreter_arguments_slot(
	struct vm_object *object,
	vm_value key,
	uint32_t *index,
	vm_value **place,
	struct interpreter_arguments_map **owner)
{
	struct interpreter_arguments_map *map;

	if (!vm_value_is_cell(object->internal))
		return 0;
	map = (struct interpreter_arguments_map *)vm_value_as_cell(object->internal);
	if (!vm_value_is_array_index(key, index) || *index >= map->count || map->slots[*index] == ARGUMENTS_UNMAPPED)
		return 0;
	if (map->slots[*index] >= map->env->count)
		return 0;
	*place = &vm_env_slots(map->env)[map->slots[*index]];
	*owner = map;
	return 1;
}

/* Stops an index of an arguments object following its parameter; with none left, it is an ordinary object again. */
static void
interpreter_arguments_unmap(
	struct vm_object *object,
	uint32_t index)
{
	struct interpreter_arguments_map *map;

	map = (struct interpreter_arguments_map *)vm_value_as_cell(object->internal);
	map->slots[index] = ARGUMENTS_UNMAPPED;
	map->mapped--;
	if (map->mapped == 0) {
		object->native_operations = NULL;
		object->internal = VM_VALUE_UNDEFINED;
	}
}

/* [[GetOwnProperty]]: an index that follows its parameter has the parameter's value. */
static int
interpreter_arguments_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct interpreter_arguments_map *map;
	vm_value *place;
	uint32_t index;
	int found;

	if (!interpreter_arguments_slot(object, key, &index, &place, &map))
		return 0;
	found = vm_object_get_own_ordinary(object, key, property);
	if (found <= 0 || (property->attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return found;
	property->temporary = *place;
	property->value = &property->temporary;
	return 1;
}

/* [[DefineOwnProperty]]: the ordinary definition, then the parameter takes the value or stops following. */
static int
interpreter_arguments_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct interpreter_arguments_map *map;
	vm_value *place;
	vm_value owner;
	size_t mark;
	uint32_t index;
	int follows;
	int status;

	*handled = 0;
	*done = 0;
	if (!interpreter_arguments_slot(object, key, &index, &place, &map))
		return 0;

	/* Without a realm (an assignment from C), the parameter takes the value and the ordinary write follows. */
	if (realm == NULL) {
		if ((descriptor->has & VM_HAS_VALUE) != 0U)
			vm_write(map->heap, map->env, place, descriptor->value);
		return 0;
	}

	/* The ordinary definition (an absent value is the parameter's, which the property reads). */
	*handled = 1;
	mark = vm_pin_enter(realm->heap);
	owner = vm_value_cell(object);
	vm_pin_argument(realm->heap, &owner);
	status = vm_define_ordinary_property(realm, object, key, descriptor, done);
	vm_pin_leave(realm->heap, mark);
	if (status != 0 || !*done)
		return status;

	/* The object, its map and the parameter's slot, where they are after the definition (which runs no script, so the index still follows). */
	object = vm_object_of(owner);
	follows = interpreter_arguments_slot(object, key, &index, &place, &map);
	if (!follows)
		return 0;

	/* An accessor or a read-only property stops following; a value goes to the parameter. */
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U) {
		interpreter_arguments_unmap(object, index);
		return 0;
	}
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		vm_write(map->heap, map->env, place, descriptor->value);
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U)
		interpreter_arguments_unmap(object, index);
	return 0;
}

/* [[Delete]]: a configurable index stops following, then the ordinary deletion. */
static int
interpreter_arguments_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct interpreter_arguments_map *map;
	struct vm_property property;
	vm_value *place;
	uint32_t index;
	int found;

	UNUSED_PARAMETER(heap);
	*handled = 0;
	if (!interpreter_arguments_slot(object, key, &index, &place, &map))
		return 0;
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found > 0 && (property.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		*handled = 1;
		*deleted = 0;
		return 0;
	}
	interpreter_arguments_unmap(object, index);
	return 0;
}

/*
 * The instructions' own functions for the machine code (vm_jit_op).  Each
 * runs the instruction at run->pc and does not move run->pc past it: it gives
 * 0 for the machine code to go on at the next instruction, or a status, of
 * which INTERPRETER_AGAIN and INTERPRETER_JUMP say where else the run goes
 * on, and never INTERPRETER_SLOW (what the loop's quick way leaves is run
 * here).  The group's body is inline with the opcode a constant, so that only
 * the instruction's case is left.  Each macro makes one instruction's.
 */

/* An instruction the loop has a quick way for: that way, and a function apart with the group's body for the rest, with one operand. */
#define INTERPRETER_QUICK1(name, opcode, group) \
static PORTABLE_NOINLINE int interpreter_op_##name##_slow(struct interpreter *run, uint32_t a); \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a); \
\
static PORTABLE_NOINLINE int \
interpreter_op_##name##_slow( \
	struct interpreter *run, \
	uint32_t a) \
{ \
	const uint32_t op[] = { opcode, a }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
} \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a) \
{ \
	const uint32_t op[] = { opcode, a }; \
	int status; \
\
	/* What the loop finishes at once, else the rest. */ \
	status = interpreter_quick(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	if (status != INTERPRETER_SLOW) \
		return status; \
	status = interpreter_op_##name##_slow(run, a); \
	return status; \
}

/* The same with two operands. */
#define INTERPRETER_QUICK2(name, opcode, group) \
static PORTABLE_NOINLINE int interpreter_op_##name##_slow(struct interpreter *run, uint32_t a, uint32_t b); \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b); \
\
static PORTABLE_NOINLINE int \
interpreter_op_##name##_slow( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b) \
{ \
	const uint32_t op[] = { opcode, a, b }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
} \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b) \
{ \
	const uint32_t op[] = { opcode, a, b }; \
	int status; \
\
	/* What the loop finishes at once, else the rest. */ \
	status = interpreter_quick(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	if (status != INTERPRETER_SLOW) \
		return status; \
	status = interpreter_op_##name##_slow(run, a, b); \
	return status; \
}

/* The same with three operands. */
#define INTERPRETER_QUICK3(name, opcode, group) \
static PORTABLE_NOINLINE int interpreter_op_##name##_slow(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
\
static PORTABLE_NOINLINE int \
interpreter_op_##name##_slow( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	const uint32_t op[] = { opcode, a, b, c }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
} \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	const uint32_t op[] = { opcode, a, b, c }; \
	int status; \
\
	/* What the loop finishes at once, else the rest. */ \
	status = interpreter_quick(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	if (status != INTERPRETER_SLOW) \
		return status; \
	status = interpreter_op_##name##_slow(run, a, b, c); \
	return status; \
}

/* The same with four operands, the second and third in one argument (the second low). */
#define INTERPRETER_QUICK4(name, opcode, group) \
static PORTABLE_NOINLINE int interpreter_op_##name##_slow(struct interpreter *run, uint32_t a, uint64_t cb, uint32_t d); \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint64_t cb, uint32_t d); \
\
static PORTABLE_NOINLINE int \
interpreter_op_##name##_slow( \
	struct interpreter *run, \
	uint32_t a, \
	uint64_t cb, \
	uint32_t d) \
{ \
	const uint32_t op[] = { opcode, a, (uint32_t)cb, (uint32_t)(cb >> 32), d }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
} \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint64_t cb, \
	uint32_t d) \
{ \
	const uint32_t op[] = { opcode, a, (uint32_t)cb, (uint32_t)(cb >> 32), d }; \
	int status; \
\
	/* What the loop finishes at once, else the rest. */ \
	status = interpreter_quick(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	if (status != INTERPRETER_SLOW) \
		return status; \
	status = interpreter_op_##name##_slow(run, a, cb, d); \
	return status; \
}

/* An instruction with no quick way: the group's body with its three operands. */
#define INTERPRETER_OP3(name, opcode, group) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	const uint32_t op[] = { opcode, a, b, c }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
}

/* An instruction with no quick way: the group's body with its one operand. */
#define INTERPRETER_OP1(name, opcode, group) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a) \
{ \
	const uint32_t op[] = { opcode, a }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
}

/* An instruction with no quick way: the group's body with its two operands. */
#define INTERPRETER_OP2(name, opcode, group) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b) \
{ \
	const uint32_t op[] = { opcode, a, b }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
}

/* An instruction with no quick way: the group's body with its four operands. */
#define INTERPRETER_OP4(name, opcode, group) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint64_t cb, uint32_t d); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint64_t cb, \
	uint32_t d) \
{ \
	const uint32_t op[] = { opcode, a, (uint32_t)cb, (uint32_t)(cb >> 32), d }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
}

/* An instruction with no quick way: the group's body with its five operands. */
#define INTERPRETER_OP5(name, opcode, group) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint64_t cb, uint64_t ed); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint64_t cb, \
	uint64_t ed) \
{ \
	const uint32_t op[] = { opcode, a, (uint32_t)cb, (uint32_t)(cb >> 32), (uint32_t)ed, (uint32_t)(ed >> 32) }; \
	int status; \
\
	/* What the step does. */ \
	status = interpreter_##group##_body(run, opcode, op, INTERPRETER_REGISTERS(run)); \
	return status; \
}

/* The same for an operator of two operands, whose value goes to its first register only when it succeeds. */
#define INTERPRETER_OPERATOR3(name, opcode) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	const uint32_t op[] = { opcode, a, b, c }; \
	vm_value *registers; \
	vm_value value; \
	int status; \
\
	/* What the step does. */ \
	registers = INTERPRETER_REGISTERS(run); \
	status = interpreter_operator_body(run->realm, opcode, 1, op, registers, &run->slots[0]); \
	value = interpreter_take(run, 0U); \
	if (status != 0) \
		return status; \
	registers[a] = value; \
	return 0; \
}

INTERPRETER_QUICK1(load_closure_env, VM_OP_LOAD_CLOSURE_ENV, scope)
INTERPRETER_QUICK1(load_this, VM_OP_LOAD_THIS, scope)
INTERPRETER_QUICK2(get_global, VM_OP_GET_GLOBAL, scope)
INTERPRETER_QUICK2(check_init, VM_OP_CHECK_INIT, scope)
INTERPRETER_QUICK3(get_prop, VM_OP_GET_PROP, property)
INTERPRETER_QUICK3(put_prop, VM_OP_PUT_PROP, property)
INTERPRETER_QUICK3(get_elem, VM_OP_GET_ELEM, property)
INTERPRETER_QUICK3(put_elem, VM_OP_PUT_ELEM, property)
INTERPRETER_QUICK4(get_env, VM_OP_GET_ENV, scope)
INTERPRETER_QUICK4(put_env, VM_OP_PUT_ENV, scope)
INTERPRETER_OP3(define_prop, VM_OP_DEFINE_PROP, property)
INTERPRETER_OPERATOR3(loose_eq, VM_OP_LOOSE_EQ)

/* The same as INTERPRETER_OPERATOR3 for an operator of one operand. */
#define INTERPRETER_OPERATOR2(name, opcode) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b) \
{ \
	const uint32_t op[] = { opcode, a, b }; \
	vm_value *registers; \
	vm_value value; \
	int status; \
\
	/* What the step does. */ \
	registers = INTERPRETER_REGISTERS(run); \
	status = interpreter_operator_body(run->realm, opcode, 0, op, registers, &run->slots[0]); \
	value = interpreter_take(run, 0U); \
	if (status != 0) \
		return status; \
	registers[a] = value; \
	return 0; \
}

INTERPRETER_OPERATOR2(neg, VM_OP_NEG)
INTERPRETER_OPERATOR2(to_number, VM_OP_TO_NUMBER)
INTERPRETER_OPERATOR2(bit_not, VM_OP_BIT_NOT)
INTERPRETER_OPERATOR2(typeof, VM_OP_TYPEOF)
INTERPRETER_OPERATOR2(inc, VM_OP_INC)
INTERPRETER_OPERATOR2(dec, VM_OP_DEC)
INTERPRETER_OPERATOR2(to_numeric, VM_OP_TO_NUMERIC)
INTERPRETER_OPERATOR3(sub, VM_OP_SUB)
INTERPRETER_OPERATOR3(mul, VM_OP_MUL)
INTERPRETER_OPERATOR3(less, VM_OP_LESS)
INTERPRETER_OPERATOR3(div, VM_OP_DIV)
INTERPRETER_OPERATOR3(mod, VM_OP_MOD)
INTERPRETER_OPERATOR3(exp, VM_OP_EXP)
INTERPRETER_OPERATOR3(bit_and, VM_OP_BIT_AND)
INTERPRETER_OPERATOR3(bit_or, VM_OP_BIT_OR)
INTERPRETER_OPERATOR3(bit_xor, VM_OP_BIT_XOR)
INTERPRETER_OPERATOR3(shl, VM_OP_SHL)
INTERPRETER_OPERATOR3(sar, VM_OP_SAR)
INTERPRETER_OPERATOR3(shr, VM_OP_SHR)
INTERPRETER_OPERATOR3(less_eq, VM_OP_LESS_EQ)
INTERPRETER_OPERATOR3(greater, VM_OP_GREATER)
INTERPRETER_OPERATOR3(greater_eq, VM_OP_GREATER_EQ)
INTERPRETER_OPERATOR3(instanceof, VM_OP_INSTANCEOF)
INTERPRETER_OPERATOR3(in, VM_OP_IN)
INTERPRETER_OP1(new_object, VM_OP_NEW_OBJECT, property)
INTERPRETER_OP1(new_array, VM_OP_NEW_ARRAY, property)
INTERPRETER_OP1(array_hole, VM_OP_ARRAY_HOLE, property)
INTERPRETER_OP2(set_proto, VM_OP_SET_PROTO, property)
INTERPRETER_OP2(array_push, VM_OP_ARRAY_PUSH, property)
INTERPRETER_OP2(for_in_start, VM_OP_FOR_IN_START, property)
INTERPRETER_OP2(to_property_key, VM_OP_TO_PROPERTY_KEY, property)
INTERPRETER_OP2(to_string, VM_OP_TO_STRING, property)
INTERPRETER_OP3(delete_prop, VM_OP_DELETE_PROP, property)
INTERPRETER_OP3(delete_elem, VM_OP_DELETE_ELEM, property)
INTERPRETER_OP3(put_prop_strict, VM_OP_PUT_PROP_STRICT, property)
INTERPRETER_OP3(put_elem_strict, VM_OP_PUT_ELEM_STRICT, property)
INTERPRETER_OP2(put_global_strict, VM_OP_PUT_GLOBAL_STRICT, scope)
INTERPRETER_OP3(delete_prop_strict, VM_OP_DELETE_PROP_STRICT, property)
INTERPRETER_OP3(delete_elem_strict, VM_OP_DELETE_ELEM_STRICT, property)
INTERPRETER_OP4(put_super_strict, VM_OP_PUT_SUPER_STRICT, class)
INTERPRETER_OP3(define_elem, VM_OP_DEFINE_ELEM, property)
INTERPRETER_OP3(define_getter, VM_OP_DEFINE_GETTER, property)
INTERPRETER_OP3(define_setter, VM_OP_DEFINE_SETTER, property)
INTERPRETER_OP3(new_regexp, VM_OP_NEW_REGEXP, property)
INTERPRETER_OP3(template_object, VM_OP_TEMPLATE_OBJECT, property)
INTERPRETER_OP1(define_global_var, VM_OP_DEFINE_GLOBAL_VAR, scope)
INTERPRETER_OP1(load_callee, VM_OP_LOAD_CALLEE, scope)
INTERPRETER_OP2(put_global, VM_OP_PUT_GLOBAL, scope)
INTERPRETER_OP2(get_global_typeof, VM_OP_GET_GLOBAL_TYPEOF, scope)
INTERPRETER_OP2(define_global_function, VM_OP_DEFINE_GLOBAL_FUNCTION, scope)
INTERPRETER_OP2(delete_global, VM_OP_DELETE_GLOBAL, scope)
INTERPRETER_OP2(get_import, VM_OP_GET_IMPORT, scope)
INTERPRETER_OP2(throw_error, VM_OP_THROW_ERROR, scope)
INTERPRETER_OP2(define_global_lexical, VM_OP_DEFINE_GLOBAL_LEXICAL, scope)
INTERPRETER_OP2(init_global_lexical, VM_OP_INIT_GLOBAL_LEXICAL, scope)
INTERPRETER_OP2(find_scope, VM_OP_FIND_SCOPE, scope)
INTERPRETER_OP2(to_object, VM_OP_TO_OBJECT, scope)
INTERPRETER_OP2(is_eval, VM_OP_IS_EVAL, scope)
INTERPRETER_OP3(new_env, VM_OP_NEW_ENV, scope)
INTERPRETER_OP3(new_closure, VM_OP_NEW_CLOSURE, scope)
INTERPRETER_OP3(has_binding, VM_OP_HAS_BINDING, scope)
INTERPRETER_OP4(eval_vars, VM_OP_EVAL_VARS, scope)
INTERPRETER_OP5(direct_eval, VM_OP_DIRECT_EVAL, scope)
INTERPRETER_OP1(check_coercible, VM_OP_CHECK_COERCIBLE, spread)
INTERPRETER_OP1(check_object, VM_OP_CHECK_OBJECT, spread)
INTERPRETER_OP2(iter_start, VM_OP_ITER_START, spread)
INTERPRETER_OP2(iter_next, VM_OP_ITER_NEXT, spread)
INTERPRETER_OP2(iter_rest, VM_OP_ITER_REST, spread)
INTERPRETER_OP2(array_spread, VM_OP_ARRAY_SPREAD, spread)
INTERPRETER_OP2(copy_data, VM_OP_COPY_DATA, spread)
INTERPRETER_OP2(iter_close, VM_OP_ITER_CLOSE, spread)
INTERPRETER_OP1(iter_skip, VM_OP_ITER_SKIP, spread)
INTERPRETER_OP2(delegate_start, VM_OP_DELEGATE_START, spread)
INTERPRETER_OP2(async_delegate_start, VM_OP_ASYNC_DELEGATE_START, spread)
INTERPRETER_OP3(object_rest, VM_OP_OBJECT_REST, spread)
INTERPRETER_OP3(construct_array, VM_OP_CONSTRUCT_ARRAY, spread)
INTERPRETER_OP3(args_rest, VM_OP_ARGS_REST, spread)
INTERPRETER_OP3(map_arguments, VM_OP_MAP_ARGUMENTS, spread)
INTERPRETER_OP3(async_iter_start, VM_OP_ASYNC_ITER_START, spread)
INTERPRETER_OP3(iter_result, VM_OP_ITER_RESULT, spread)
INTERPRETER_OP4(call_array, VM_OP_CALL_ARRAY, spread)
INTERPRETER_OP5(delegate_step, VM_OP_DELEGATE_STEP, spread)
INTERPRETER_OP5(async_delegate_call, VM_OP_ASYNC_DELEGATE_CALL, spread)
INTERPRETER_OP1(load_new_target, VM_OP_LOAD_NEW_TARGET, class)
INTERPRETER_OP1(load_home, VM_OP_LOAD_HOME, class)
INTERPRETER_OP1(load_script_base, VM_OP_LOAD_SCRIPT_BASE, class)
INTERPRETER_OP1(load_import_loader, VM_OP_LOAD_IMPORT_LOADER, class)
INTERPRETER_OP2(load_super_base, VM_OP_LOAD_SUPER_BASE, class)
INTERPRETER_OP2(set_home, VM_OP_SET_HOME, class)
INTERPRETER_OP2(super_construct_array, VM_OP_SUPER_CONSTRUCT_ARRAY, class)
INTERPRETER_OP1(check_unbound, VM_OP_CHECK_UNBOUND, class)
INTERPRETER_OP1(bind_this, VM_OP_BIND_THIS, class)
INTERPRETER_OP4(super_call, VM_OP_SUPER_CALL, class)
INTERPRETER_OP2(new_private_name, VM_OP_NEW_PRIVATE_NAME, class)
INTERPRETER_OP3(class_setup, VM_OP_CLASS_SETUP, class)
INTERPRETER_OP3(super_construct, VM_OP_SUPER_CONSTRUCT, class)
INTERPRETER_OP3(private_get, VM_OP_PRIVATE_GET, class)
INTERPRETER_OP3(private_set, VM_OP_PRIVATE_SET, class)
INTERPRETER_OP3(private_define, VM_OP_PRIVATE_DEFINE, class)
INTERPRETER_OP3(private_copy, VM_OP_PRIVATE_COPY, class)
INTERPRETER_OP3(private_in, VM_OP_PRIVATE_IN, class)
INTERPRETER_OP3(set_function_name, VM_OP_SET_FUNCTION_NAME, class)
INTERPRETER_OP4(define_method, VM_OP_DEFINE_METHOD, class)
INTERPRETER_OP4(get_super, VM_OP_GET_SUPER, class)
INTERPRETER_OP4(put_super, VM_OP_PUT_SUPER, class)

/* LOOP_HINT for the machine code, whose template passed the head no further. */
static int VM_JIT_ABI
interpreter_op_loop_hint(
	struct interpreter *run)
{
	int status;

	/* What the step does. */
	status = interpreter_loop_head(run);
	return status;
}

/* THROW for the machine code. */
static int VM_JIT_ABI
interpreter_op_throw(
	struct interpreter *run,
	uint32_t a)
{
	int status;

	/* What the step does. */
	status = interpreter_throw(run, INTERPRETER_REGISTERS(run)[a]);
	return status;
}

/* A suspend instruction for the machine code, which ends the run. */
#define INTERPRETER_SUSPEND3(name, opcode) \
static int VM_JIT_ABI interpreter_op_##name(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
\
static int VM_JIT_ABI \
interpreter_op_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	const uint32_t op[] = { opcode, a, b, c }; \
	int status; \
\
	/* What the step does, which goes on after the instruction when the generator is resumed. */ \
	status = interpreter_suspend(run, op, INTERPRETER_REGISTERS(run), run->pc + 4U); \
	return status; \
}

INTERPRETER_SUSPEND3(suspend, VM_OP_SUSPEND)
INTERPRETER_SUSPEND3(suspend_result, VM_OP_SUSPEND_RESULT)
INTERPRETER_SUSPEND3(await, VM_OP_AWAIT)

/* CONSTRUCT for the machine code, which goes on in the new frame or, without one, after the instruction. */
static int VM_JIT_ABI
interpreter_op_construct(
	struct interpreter *run,
	uint32_t a,
	uint64_t cb,
	uint64_t ed)
{
	const uint32_t op[] = { VM_OP_CONSTRUCT, a, (uint32_t)cb, (uint32_t)(cb >> 32), (uint32_t)ed, (uint32_t)(ed >> 32) };
	int status;

	/* What the step does. */
	status = interpreter_construct(run, op, INTERPRETER_REGISTERS(run), run->pc + INTERPRETER_CALL_WORDS);
	return status;
}

/* A loop's next key for the machine code, which takes the jump itself on INTERPRETER_JUMP. */
static int VM_JIT_ABI
interpreter_op_for_in_next(
	struct interpreter *run,
	uint32_t a,
	uint32_t b)
{
	const uint32_t op[] = { VM_OP_FOR_IN_NEXT, a, b, 0 };
	int status;

	/* What the step does. */
	status = interpreter_for_in_next(run, op, INTERPRETER_REGISTERS(run));
	return status;
}

/* The same for a for-of loop's next value. */
static int VM_JIT_ABI
interpreter_op_for_of_next(
	struct interpreter *run,
	uint32_t a,
	uint32_t b)
{
	const uint32_t op[] = { VM_OP_FOR_OF_NEXT, a, b, 0 };
	int status;

	/* What the step does. */
	status = interpreter_for_of_next(run, op, INTERPRETER_REGISTERS(run));
	return status;
}

/* RETURN for the machine code, which leaves it: the frame is popped. */
static int VM_JIT_ABI
interpreter_op_return(
	struct interpreter *run,
	uint32_t a)
{
	int status;

	/* What the step does. */
	status = interpreter_return(run, INTERPRETER_REGISTERS(run)[a]);
	return status;
}

/* The rest of ADD, apart so that the common one keeps no register for it. */
static PORTABLE_NOINLINE int
interpreter_op_add_slow(
	struct interpreter *run,
	uint32_t a,
	uint32_t b,
	uint32_t c)
{
	const uint32_t op[] = { VM_OP_ADD, a, b, c };
	vm_value *registers;
	vm_value value;
	int status;

	/* What the step does, whose value goes to the first register only when it succeeds. */
	registers = INTERPRETER_REGISTERS(run);
	status = interpreter_operator_body(run->realm, VM_OP_ADD, 1, op, registers, &run->slots[0]);
	value = interpreter_take(run, 0U);
	if (status != 0)
		return status;
	registers[a] = value;
	return 0;
}

/* ADD for the machine code: two strings are joined at once, else the rest. */
static int VM_JIT_ABI
interpreter_op_add(
	struct interpreter *run,
	uint32_t a,
	uint32_t b,
	uint32_t c)
{
	const uint32_t op[] = { VM_OP_ADD, a, b, c };
	int status;

	/* What the loop finishes at once, else the rest. */
	status = interpreter_join(run, op, INTERPRETER_REGISTERS(run));
	if (status != INTERPRETER_SLOW)
		return status;
	status = interpreter_op_add_slow(run, a, b, c);
	return status;
}

/* CALL for the machine code: an intrinsic at once, as the loop does, else the call as the step makes it. */
static int VM_JIT_ABI
interpreter_op_call(
	struct interpreter *run,
	uint32_t a,
	uint64_t cb,
	uint64_t ed)
{
	const uint32_t op[] = { VM_OP_CALL, a, (uint32_t)cb, (uint32_t)(cb >> 32), (uint32_t)ed, (uint32_t)(ed >> 32) };
	vm_value *registers;
	int native;
	int status;

	/* An intrinsic of a native callee needs no frame and no call. */
	registers = INTERPRETER_REGISTERS(run);
	native = interpreter_native(registers[op[2]]);
	if (native) {
		status = interpreter_intrinsic(run, op, registers);
		if (status == 0)
			return 0;
	}

	/* Any other call, whose bytecode callee gets its frame here (INTERPRETER_AGAIN). */
	status = interpreter_call(run, op, registers, run->pc + INTERPRETER_CALL_WORDS);
	return status;
}

/*
 * The instructions' own functions of a unit that records what its numbers
 * were (vm/jit/feedback.h): the kinds of the operands, which the record reads
 * from the frame, then the instruction.  Nothing is held across the record,
 * which makes no cell.
 */

/* The recording function of an instruction of one operand. */
#define INTERPRETER_NOTED2(name) \
static int VM_JIT_ABI interpreter_noted_##name(struct interpreter *run, uint32_t a, uint32_t b); \
\
static int VM_JIT_ABI \
interpreter_noted_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b) \
{ \
	int status; \
\
	/* The operand's kind first, then the instruction. */ \
	vm_jit_feedback_note(run); \
	status = interpreter_op_##name(run, a, b); \
	return status; \
}

/* The same for an instruction of two operands. */
#define INTERPRETER_NOTED3(name) \
static int VM_JIT_ABI interpreter_noted_##name(struct interpreter *run, uint32_t a, uint32_t b, uint32_t c); \
\
static int VM_JIT_ABI \
interpreter_noted_##name( \
	struct interpreter *run, \
	uint32_t a, \
	uint32_t b, \
	uint32_t c) \
{ \
	int status; \
\
	/* The operands' kinds first, then the instruction. */ \
	vm_jit_feedback_note(run); \
	status = interpreter_op_##name(run, a, b, c); \
	return status; \
}

INTERPRETER_NOTED3(add)
INTERPRETER_NOTED3(sub)
INTERPRETER_NOTED3(mul)
INTERPRETER_NOTED3(div)
INTERPRETER_NOTED3(mod)
INTERPRETER_NOTED3(bit_and)
INTERPRETER_NOTED3(bit_or)
INTERPRETER_NOTED3(bit_xor)
INTERPRETER_NOTED3(shl)
INTERPRETER_NOTED3(sar)
INTERPRETER_NOTED3(shr)
INTERPRETER_NOTED3(less)
INTERPRETER_NOTED3(less_eq)
INTERPRETER_NOTED3(greater)
INTERPRETER_NOTED3(greater_eq)
INTERPRETER_NOTED3(loose_eq)
INTERPRETER_NOTED2(inc)
INTERPRETER_NOTED2(dec)
INTERPRETER_NOTED2(neg)
INTERPRETER_NOTED2(bit_not)

/* The instructions that record, by the rank vm_jit_op_noted takes; it never changes. */
static const struct interpreter_noted interpreter_noted_ops[] = {
	{ VM_OP_ADD, { 3U, { .f3 = interpreter_noted_add } } },
	{ VM_OP_SUB, { 3U, { .f3 = interpreter_noted_sub } } },
	{ VM_OP_MUL, { 3U, { .f3 = interpreter_noted_mul } } },
	{ VM_OP_DIV, { 3U, { .f3 = interpreter_noted_div } } },
	{ VM_OP_MOD, { 3U, { .f3 = interpreter_noted_mod } } },
	{ VM_OP_BIT_AND, { 3U, { .f3 = interpreter_noted_bit_and } } },
	{ VM_OP_BIT_OR, { 3U, { .f3 = interpreter_noted_bit_or } } },
	{ VM_OP_BIT_XOR, { 3U, { .f3 = interpreter_noted_bit_xor } } },
	{ VM_OP_SHL, { 3U, { .f3 = interpreter_noted_shl } } },
	{ VM_OP_SAR, { 3U, { .f3 = interpreter_noted_sar } } },
	{ VM_OP_SHR, { 3U, { .f3 = interpreter_noted_shr } } },
	{ VM_OP_LESS, { 3U, { .f3 = interpreter_noted_less } } },
	{ VM_OP_LESS_EQ, { 3U, { .f3 = interpreter_noted_less_eq } } },
	{ VM_OP_GREATER, { 3U, { .f3 = interpreter_noted_greater } } },
	{ VM_OP_GREATER_EQ, { 3U, { .f3 = interpreter_noted_greater_eq } } },
	{ VM_OP_LOOSE_EQ, { 3U, { .f3 = interpreter_noted_loose_eq } } },
	{ VM_OP_INC, { 2U, { .f2 = interpreter_noted_inc } } },
	{ VM_OP_DEC, { 2U, { .f2 = interpreter_noted_dec } } },
	{ VM_OP_NEG, { 2U, { .f2 = interpreter_noted_neg } } },
	{ VM_OP_BIT_NOT, { 2U, { .f2 = interpreter_noted_bit_not } } }
};

/* A rank for each instruction that records, and no more. */
_Static_assert(sizeof(interpreter_noted_ops) / sizeof(interpreter_noted_ops[0]) == VM_JIT_OP_NOTED_COUNT,
	       "a function for every rank");

/*
 * The instructions that have a function of their own, by their opcodes, with
 * the number of operands each takes; the others' entries are empty.  It never
 * changes.
 */
static const struct interpreter_op interpreter_ops[VM_OPCODE_COUNT] = {
	[VM_OP_GET_PROP] = { 3U, { .f3 = interpreter_op_get_prop } },
	[VM_OP_PUT_PROP] = { 3U, { .f3 = interpreter_op_put_prop } },
	[VM_OP_GET_GLOBAL] = { 2U, { .f2 = interpreter_op_get_global } },
	[VM_OP_LOAD_CLOSURE_ENV] = { 1U, { .f1 = interpreter_op_load_closure_env } },
	[VM_OP_GET_ENV] = { 4U, { .f4 = interpreter_op_get_env } },
	[VM_OP_PUT_ENV] = { 4U, { .f4 = interpreter_op_put_env } },
	[VM_OP_CHECK_INIT] = { 2U, { .f2 = interpreter_op_check_init } },
	[VM_OP_LOAD_THIS] = { 1U, { .f1 = interpreter_op_load_this } },
	[VM_OP_GET_ELEM] = { 3U, { .f3 = interpreter_op_get_elem } },
	[VM_OP_PUT_ELEM] = { 3U, { .f3 = interpreter_op_put_elem } },
	[VM_OP_ADD] = { 3U, { .f3 = interpreter_op_add } },
	[VM_OP_LOOSE_EQ] = { 3U, { .f3 = interpreter_op_loose_eq } },
	[VM_OP_DEFINE_PROP] = { 3U, { .f3 = interpreter_op_define_prop } },
	[VM_OP_CALL] = { 5U, { .f5 = interpreter_op_call } },
	[VM_OP_NEG] = { 2U, { .f2 = interpreter_op_neg } },
	[VM_OP_TO_NUMBER] = { 2U, { .f2 = interpreter_op_to_number } },
	[VM_OP_BIT_NOT] = { 2U, { .f2 = interpreter_op_bit_not } },
	[VM_OP_TYPEOF] = { 2U, { .f2 = interpreter_op_typeof } },
	[VM_OP_INC] = { 2U, { .f2 = interpreter_op_inc } },
	[VM_OP_DEC] = { 2U, { .f2 = interpreter_op_dec } },
	[VM_OP_TO_NUMERIC] = { 2U, { .f2 = interpreter_op_to_numeric } },
	[VM_OP_SUB] = { 3U, { .f3 = interpreter_op_sub } },
	[VM_OP_MUL] = { 3U, { .f3 = interpreter_op_mul } },
	[VM_OP_LESS] = { 3U, { .f3 = interpreter_op_less } },
	[VM_OP_DIV] = { 3U, { .f3 = interpreter_op_div } },
	[VM_OP_MOD] = { 3U, { .f3 = interpreter_op_mod } },
	[VM_OP_EXP] = { 3U, { .f3 = interpreter_op_exp } },
	[VM_OP_BIT_AND] = { 3U, { .f3 = interpreter_op_bit_and } },
	[VM_OP_BIT_OR] = { 3U, { .f3 = interpreter_op_bit_or } },
	[VM_OP_BIT_XOR] = { 3U, { .f3 = interpreter_op_bit_xor } },
	[VM_OP_SHL] = { 3U, { .f3 = interpreter_op_shl } },
	[VM_OP_SAR] = { 3U, { .f3 = interpreter_op_sar } },
	[VM_OP_SHR] = { 3U, { .f3 = interpreter_op_shr } },
	[VM_OP_LESS_EQ] = { 3U, { .f3 = interpreter_op_less_eq } },
	[VM_OP_GREATER] = { 3U, { .f3 = interpreter_op_greater } },
	[VM_OP_GREATER_EQ] = { 3U, { .f3 = interpreter_op_greater_eq } },
	[VM_OP_INSTANCEOF] = { 3U, { .f3 = interpreter_op_instanceof } },
	[VM_OP_IN] = { 3U, { .f3 = interpreter_op_in } },
	[VM_OP_NEW_OBJECT] = { 1U, { .f1 = interpreter_op_new_object } },
	[VM_OP_NEW_ARRAY] = { 1U, { .f1 = interpreter_op_new_array } },
	[VM_OP_ARRAY_HOLE] = { 1U, { .f1 = interpreter_op_array_hole } },
	[VM_OP_SET_PROTO] = { 2U, { .f2 = interpreter_op_set_proto } },
	[VM_OP_ARRAY_PUSH] = { 2U, { .f2 = interpreter_op_array_push } },
	[VM_OP_FOR_IN_START] = { 2U, { .f2 = interpreter_op_for_in_start } },
	[VM_OP_TO_PROPERTY_KEY] = { 2U, { .f2 = interpreter_op_to_property_key } },
	[VM_OP_TO_STRING] = { 2U, { .f2 = interpreter_op_to_string } },
	[VM_OP_DELETE_PROP] = { 3U, { .f3 = interpreter_op_delete_prop } },
	[VM_OP_DELETE_ELEM] = { 3U, { .f3 = interpreter_op_delete_elem } },
	[VM_OP_DEFINE_ELEM] = { 3U, { .f3 = interpreter_op_define_elem } },
	[VM_OP_DEFINE_GETTER] = { 3U, { .f3 = interpreter_op_define_getter } },
	[VM_OP_DEFINE_SETTER] = { 3U, { .f3 = interpreter_op_define_setter } },
	[VM_OP_NEW_REGEXP] = { 3U, { .f3 = interpreter_op_new_regexp } },
	[VM_OP_TEMPLATE_OBJECT] = { 3U, { .f3 = interpreter_op_template_object } },
	[VM_OP_DEFINE_GLOBAL_VAR] = { 1U, { .f1 = interpreter_op_define_global_var } },
	[VM_OP_LOAD_CALLEE] = { 1U, { .f1 = interpreter_op_load_callee } },
	[VM_OP_PUT_GLOBAL] = { 2U, { .f2 = interpreter_op_put_global } },
	[VM_OP_GET_GLOBAL_TYPEOF] = { 2U, { .f2 = interpreter_op_get_global_typeof } },
	[VM_OP_DEFINE_GLOBAL_FUNCTION] = { 2U, { .f2 = interpreter_op_define_global_function } },
	[VM_OP_DELETE_GLOBAL] = { 2U, { .f2 = interpreter_op_delete_global } },
	[VM_OP_GET_IMPORT] = { 2U, { .f2 = interpreter_op_get_import } },
	[VM_OP_THROW_ERROR] = { 2U, { .f2 = interpreter_op_throw_error } },
	[VM_OP_DEFINE_GLOBAL_LEXICAL] = { 2U, { .f2 = interpreter_op_define_global_lexical } },
	[VM_OP_INIT_GLOBAL_LEXICAL] = { 2U, { .f2 = interpreter_op_init_global_lexical } },
	[VM_OP_FIND_SCOPE] = { 2U, { .f2 = interpreter_op_find_scope } },
	[VM_OP_TO_OBJECT] = { 2U, { .f2 = interpreter_op_to_object } },
	[VM_OP_IS_EVAL] = { 2U, { .f2 = interpreter_op_is_eval } },
	[VM_OP_NEW_ENV] = { 3U, { .f3 = interpreter_op_new_env } },
	[VM_OP_NEW_CLOSURE] = { 3U, { .f3 = interpreter_op_new_closure } },
	[VM_OP_HAS_BINDING] = { 3U, { .f3 = interpreter_op_has_binding } },
	[VM_OP_EVAL_VARS] = { 4U, { .f4 = interpreter_op_eval_vars } },
	[VM_OP_DIRECT_EVAL] = { 5U, { .f5 = interpreter_op_direct_eval } },
	[VM_OP_CHECK_COERCIBLE] = { 1U, { .f1 = interpreter_op_check_coercible } },
	[VM_OP_CHECK_OBJECT] = { 1U, { .f1 = interpreter_op_check_object } },
	[VM_OP_ITER_START] = { 2U, { .f2 = interpreter_op_iter_start } },
	[VM_OP_ITER_NEXT] = { 2U, { .f2 = interpreter_op_iter_next } },
	[VM_OP_ITER_REST] = { 2U, { .f2 = interpreter_op_iter_rest } },
	[VM_OP_ARRAY_SPREAD] = { 2U, { .f2 = interpreter_op_array_spread } },
	[VM_OP_COPY_DATA] = { 2U, { .f2 = interpreter_op_copy_data } },
	[VM_OP_ITER_CLOSE] = { 2U, { .f2 = interpreter_op_iter_close } },
	[VM_OP_ITER_SKIP] = { 1U, { .f1 = interpreter_op_iter_skip } },
	[VM_OP_PUT_PROP_STRICT] = { 3U, { .f3 = interpreter_op_put_prop_strict } },
	[VM_OP_PUT_ELEM_STRICT] = { 3U, { .f3 = interpreter_op_put_elem_strict } },
	[VM_OP_PUT_GLOBAL_STRICT] = { 2U, { .f2 = interpreter_op_put_global_strict } },
	[VM_OP_DELETE_PROP_STRICT] = { 3U, { .f3 = interpreter_op_delete_prop_strict } },
	[VM_OP_DELETE_ELEM_STRICT] = { 3U, { .f3 = interpreter_op_delete_elem_strict } },
	[VM_OP_PUT_SUPER_STRICT] = { 4U, { .f4 = interpreter_op_put_super_strict } },
	[VM_OP_DELEGATE_START] = { 2U, { .f2 = interpreter_op_delegate_start } },
	[VM_OP_ASYNC_DELEGATE_START] = { 2U, { .f2 = interpreter_op_async_delegate_start } },
	[VM_OP_OBJECT_REST] = { 3U, { .f3 = interpreter_op_object_rest } },
	[VM_OP_CONSTRUCT_ARRAY] = { 3U, { .f3 = interpreter_op_construct_array } },
	[VM_OP_ARGS_REST] = { 3U, { .f3 = interpreter_op_args_rest } },
	[VM_OP_MAP_ARGUMENTS] = { 3U, { .f3 = interpreter_op_map_arguments } },
	[VM_OP_ASYNC_ITER_START] = { 3U, { .f3 = interpreter_op_async_iter_start } },
	[VM_OP_ITER_RESULT] = { 3U, { .f3 = interpreter_op_iter_result } },
	[VM_OP_CALL_ARRAY] = { 4U, { .f4 = interpreter_op_call_array } },
	[VM_OP_DELEGATE_STEP] = { 5U, { .f5 = interpreter_op_delegate_step } },
	[VM_OP_ASYNC_DELEGATE_CALL] = { 5U, { .f5 = interpreter_op_async_delegate_call } },
	[VM_OP_LOAD_NEW_TARGET] = { 1U, { .f1 = interpreter_op_load_new_target } },
	[VM_OP_LOAD_HOME] = { 1U, { .f1 = interpreter_op_load_home } },
	[VM_OP_LOAD_SCRIPT_BASE] = { 1U, { .f1 = interpreter_op_load_script_base } },
	[VM_OP_LOAD_IMPORT_LOADER] = { 1U, { .f1 = interpreter_op_load_import_loader } },
	[VM_OP_LOAD_SUPER_BASE] = { 2U, { .f2 = interpreter_op_load_super_base } },
	[VM_OP_SET_HOME] = { 2U, { .f2 = interpreter_op_set_home } },
	[VM_OP_SUPER_CONSTRUCT_ARRAY] = { 2U, { .f2 = interpreter_op_super_construct_array } },
	[VM_OP_SUPER_CALL] = { 4U, { .f4 = interpreter_op_super_call } },
	[VM_OP_CHECK_UNBOUND] = { 1U, { .f1 = interpreter_op_check_unbound } },
	[VM_OP_BIND_THIS] = { 1U, { .f1 = interpreter_op_bind_this } },
	[VM_OP_NEW_PRIVATE_NAME] = { 2U, { .f2 = interpreter_op_new_private_name } },
	[VM_OP_CLASS_SETUP] = { 3U, { .f3 = interpreter_op_class_setup } },
	[VM_OP_SUPER_CONSTRUCT] = { 3U, { .f3 = interpreter_op_super_construct } },
	[VM_OP_PRIVATE_GET] = { 3U, { .f3 = interpreter_op_private_get } },
	[VM_OP_PRIVATE_SET] = { 3U, { .f3 = interpreter_op_private_set } },
	[VM_OP_PRIVATE_DEFINE] = { 3U, { .f3 = interpreter_op_private_define } },
	[VM_OP_PRIVATE_COPY] = { 3U, { .f3 = interpreter_op_private_copy } },
	[VM_OP_PRIVATE_IN] = { 3U, { .f3 = interpreter_op_private_in } },
	[VM_OP_SET_FUNCTION_NAME] = { 3U, { .f3 = interpreter_op_set_function_name } },
	[VM_OP_DEFINE_METHOD] = { 4U, { .f4 = interpreter_op_define_method } },
	[VM_OP_GET_SUPER] = { 4U, { .f4 = interpreter_op_get_super } },
	[VM_OP_PUT_SUPER] = { 4U, { .f4 = interpreter_op_put_super } },
	[VM_OP_LOOP_HINT] = { 0U, { .f0 = interpreter_op_loop_hint } },
	[VM_OP_THROW] = { 1U, { .f1 = interpreter_op_throw } },
	[VM_OP_SUSPEND] = { 3U, { .f3 = interpreter_op_suspend } },
	[VM_OP_SUSPEND_RESULT] = { 3U, { .f3 = interpreter_op_suspend_result } },
	[VM_OP_AWAIT] = { 3U, { .f3 = interpreter_op_await } },
	[VM_OP_CONSTRUCT] = { 5U, { .f5 = interpreter_op_construct } },
	[VM_OP_FOR_IN_NEXT] = { 2U, { .f2 = interpreter_op_for_in_next } },
	[VM_OP_FOR_OF_NEXT] = { 2U, { .f2 = interpreter_op_for_of_next } },
	[VM_OP_RETURN] = { 1U, { .f1 = interpreter_op_return } }
};

/*
 * Gives the function that runs an instruction for the machine code and the
 * number of its operands: 1, or 0 for an instruction that has none.
 */
int
vm_jit_op(
	uint32_t opcode,
	vm_jit_function *function,
	uint32_t *operands)
{
	const struct interpreter_op *entry;

	/* An opcode past the table has no function. */
	if (opcode >= VM_OPCODE_COUNT)
		return 0;

	/* The instruction's entry, empty for one without a function. */
	entry = &interpreter_ops[opcode];
	if (entry->function.any == NULL)
		return 0;

	/* Succeeded: the function and its operands. */
	*function = entry->function.any;
	*operands = entry->operands;
	return 1;
}

/*
 * Gives the instruction of a rank among those that record what their operands
 * were, and its function: 1, or 0 past the last.
 */
int
vm_jit_op_noted(
	uint32_t rank,
	uint32_t *opcode,
	vm_jit_function *function)
{
	/* A rank past the table. */
	if (rank >= VM_JIT_OP_NOTED_COUNT)
		return 0;

	/* Succeeded: the instruction and its function. */
	*opcode = interpreter_noted_ops[rank].opcode;
	*function = interpreter_noted_ops[rank].own.function.any;
	return 1;
}

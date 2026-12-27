/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline just-in-time compiler: the compile of a code unit, the hot
 * units and their install, and the dispatcher.
 *
 * vm_jit_baseline_compile writes a unit's machine code from the templates
 * (baseline.h says what they keep), with the map from each instruction's head
 * to its machine code.  The cold paths are written away from the fast ones:
 * after the last instruction, or in islands among the instructions where the
 * machine's conditional branches do not reach that far.
 *
 * vm_jit_baseline_hot is called when a unit's budget runs out.  It compiles
 * the unit, puts the code in the heap's code region and asks for its seal; a
 * loop that waits for the code gets it sealed at once and goes on in it from
 * the loop's head.  It makes no cell, runs no script and flushes nothing.
 *
 * vm_jit_run is the dispatcher: the interpreter's loop asks it at a frame
 * whose unit has a state of the compilers.  It enters the machine code at
 * run->pc when the unit has some of the region's generation that is sealed:
 * a version of the optimizing compiler made for that instruction first
 * (opt-run.c), else the baseline code.
 *
 * A call, a construction, a return and a loop's head that moved the run to
 * another frame or place report INTERPRETER_AGAIN.  The machine code then
 * asks jit_bl_enter where to go on and jumps straight into that unit's code
 * (or a call's version), without going back to the loop; only a frame with no
 * code to enter goes back.  So every unit's native frame has the same shape
 * (the entry of the first unit is undone by the exit of the last), and the
 * dispatcher's answer (jit_bl_at) has no effect, so that whoever acts on it
 * counts it once.
 *
 * On a machine with no macro assembler the compiler refuses every unit and
 * the interpreter runs every frame.
 */

#include "vm/jit/count.h"
#include "vm/jit/baseline.h"
#include "vm/jit/opt.h"
#include "vm/jit/typed.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "base/base.h"
#include "base/os-system.h"
#include "base/os-time.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The multiplier that spreads the instructions' offsets for BROWSER_JIT_STRESS_EXIT's choice. */
#define JIT_BL_STRESS_MULTIPLIER	0x9E3779B1U

/* The first capacity of the cold paths' table. */
#define JIT_BL_FIRST_SLOWS		16U

/* The alignment of a unit's machine code in the region. */
#define JIT_BL_ALIGN			16U

/* The shortages of memory in a row past which a unit's wait for the next compile no longer doubles. */
#define JIT_BL_SHORTAGE_MAX		10U

/* The bits of the double 1.0. */
#define JIT_BL_ONE_BITS			0x3FF0000000000000ULL

/* The machine code the dispatcher enters at the frame's pc: a version's, or the unit's baseline code. */
struct jit_bl_target {
	const void *code;			/* where to go on */
	const uint64_t *consts;			/* its constant table */
	vm_jit_entry enter;			/* the entry that goes there */
	struct vm_jit_opt *version;		/* the version entered, or NULL for the baseline code */
};

/*
 * What a frame's pc has for the dispatcher.  Nothing is counted or changed
 * when it is asked: who asks counts what it does with the answer.
 */
enum jit_bl_at {
	JIT_BL_AT_NOTHING,	/* no machine code of this generation: the interpreter's */
	JIT_BL_AT_DROPPED,	/* it went with a flush */
	JIT_BL_AT_NO_HEAD,	/* the pc is no instruction's head */
	JIT_BL_AT_UNSEALED,	/* the code waits for its seal */
	JIT_BL_AT_STEP,		/* an instruction that is only the step's */
	JIT_BL_AT_REFUSED,	/* the stress refuses this entry */
	JIT_BL_AT_CODE		/* *target is where to go on */
};

/*
 * A C function that machine code calls, in the member of its own type: the
 * assignment checks its calling convention, which a cast would hide.  Its
 * address is read through any, which C never calls.
 */
union jit_bl_function {
	vm_jit_function any;
	int (VM_JIT_ABI *truth)(vm_value value);
	int (VM_JIT_ABI *strict_eq)(vm_value left, vm_value right);
	const void *(VM_JIT_ABI *enter)(struct interpreter *run, uint64_t *out);
	void (VM_JIT_ABI *tally)(struct interpreter *run);
	int (VM_JIT_ABI *leave)(struct interpreter *run, struct vm_jit_opt *version, uint32_t exit, const uint64_t *locals);
	vm_jit_typed_function typed;
#ifdef JSB_LEAF
	vm_value (VM_JIT_ABI *get)(const struct vm_inline_cache *cache, struct vm_cell *cell, uint32_t tag);
	const void *(VM_JIT_ABI *go)(struct interpreter *run, uint64_t *out, const uint32_t *op);
	int (VM_JIT_ABI *quick)(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t packed);
	int (VM_JIT_ABI *set)(struct vm_heap *heap, const struct vm_inline_cache *cache, struct vm_cell *cell, vm_value value);
#endif
};
#ifdef JSB_LEAF
#define JSB_C_GET	VM_JIT_C_BARRIER
#define JSB_C_SET	(VM_JIT_C_COUNT)
#define JSB_C_QUICK	(VM_JIT_C_COUNT + 1U)
int VM_JIT_ABI jsb_quick_get(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t packed);
int VM_JIT_ABI jsb_quick_set(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t packed);
int VM_JIT_ABI jsb_quick_global(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t dst);
vm_value VM_JIT_ABI jsb_leaf_get(const struct vm_inline_cache *cache, struct vm_cell *cell, uint32_t tag);
int VM_JIT_ABI jsb_leaf_set(struct vm_heap *heap, const struct vm_inline_cache *cache, struct vm_cell *cell, vm_value value);

#if JSB_LEAF == 3
/* A call or a return the short functions leave to the instruction's own function, whose status is the answer. */
static __attribute__((noinline)) const void *
jsb_slow_call(struct interpreter *run, const uint32_t *op)
{
	union { vm_jit_function any; int (VM_JIT_ABI *f5)(struct interpreter *, uint32_t, uint64_t, uint64_t); } function;
	int status;

	function.any = run->realm->heap->jit.jsb_op_call;
	status = function.f5(run, op[1], op[2] | (uint64_t)op[3] << 32, op[4] | (uint64_t)op[5] << 32);
	return (const void *)(intptr_t)status;
}

static __attribute__((noinline)) const void *
jsb_slow_return(struct interpreter *run, const uint32_t *op)
{
	union { vm_jit_function any; int (VM_JIT_ABI *f1)(struct interpreter *, uint32_t); } function;
	int status;

	function.any = run->realm->heap->jit.jsb_op_return;
	status = function.f1(run, op[1]);
	return (const void *)(intptr_t)status;
}

static const void *VM_JIT_ABI
jsb_call(struct interpreter *run, uint64_t *out, const uint32_t *op)
{
	struct vm_realm *realm = run->realm;
	struct vm_heap *heap = realm->heap;
	vm_value *stack = realm->stack;
	vm_value *regs = &stack[run->base + FRAME_HEADER];
	vm_value callee = regs[op[2]];
	const struct vm_jit_code *state;
	const vm_value *args;
	struct vm_function *function;
	struct vm_code *code;
	vm_value *frame;
	vm_value *end;
	vm_value *last;
	uint32_t base, budget;

	if (callee == VM_VALUE_EMPTY || (callee & (VM_VALUE_INT32_TAG | VM_VALUE_OTHER_TAG)) != 0U)
		return jsb_slow_call(run, op);
	function = (struct vm_function *)(uintptr_t)callee;
	if (((struct vm_cell *)function)->type != &vm_function_type || function->code == NULL || function->realm != realm)
		return jsb_slow_call(run, op);
	code = function->code;
	state = code->jit;
	if (state == NULL || state->ready_call != heap->jit.region.generation)
		return jsb_slow_call(run, op);
	if (portable_atomic_load(&heap->agent->terminate, PORTABLE_RELAXED) != 0U || code->jit_budget < heap->jit.call_weight)
		return jsb_slow_call(run, op);
	base = realm->stack_top;
	budget = code->register_count;
	if (FRAME_HEADER + budget > realm->stack_committed - base || FRAME_HEADER + budget > realm->stack_capacity - base)
		return jsb_slow_call(run, op);
	code->jit_budget -= heap->jit.call_weight;
	realm->stack_top = base + FRAME_HEADER + budget;
	frame = &stack[base];
	frame[FRAME_CALLER] = FRAME_WORD_TAG | (run->base + 1U);
	frame[FRAME_RETURN] = FRAME_WORD_TAG | (run->pc + 6U);
	frame[FRAME_FUNCTION] = callee;
	frame[FRAME_RESULT] = FRAME_WORD_TAG | op[1];
	frame[FRAME_THIS] = regs[op[3]];
	frame[FRAME_ARGC] = FRAME_WORD_TAG | op[5];
	frame[FRAME_NEW_TARGET] = VM_VALUE_UNDEFINED;
	frame += FRAME_HEADER;
	run->base = base;
	run->code = code;
	run->pc = 0;
	out[0] = (uint64_t)(uintptr_t)frame;
	args = &regs[op[4]];
	end = frame + budget;
	last = frame + (op[5] < code->parameter_count ? op[5] : code->parameter_count);
#pragma clang loop vectorize(disable) unroll(disable)
	while (frame < last)
		*frame++ = *args++;
#pragma clang loop vectorize(disable) unroll(disable)
	while (frame < end)
		*frame++ = VM_VALUE_UNDEFINED;
	if (state->versions != NULL && state->versions->called != NULL) {
		out[1] = (uint64_t)(uintptr_t)state->versions->called->consts;
		return state->versions->called->target;
	}
	out[1] = (uint64_t)(uintptr_t)state->ready_consts;
	return (const unsigned char *)state->ready_code + (state->ready_map[0] >> VM_JIT_PC_SHIFT);
}

static const void *VM_JIT_ABI
jsb_return(struct interpreter *run, uint64_t *out, const uint32_t *op)
{
	struct vm_realm *realm = run->realm;
	vm_value *frame = &realm->stack[run->base];
	uint32_t caller = (uint32_t)frame[FRAME_CALLER];
	uint64_t slot = frame[FRAME_RESULT];
	uint32_t pc = (uint32_t)frame[FRAME_RETURN];
	const struct vm_jit_code *state;
	struct vm_code *code;
	vm_value *back;
	uint32_t entry;

	if (caller == 0U || (slot & FRAME_CONSTRUCT) != 0U)
		return jsb_slow_return(run, op);
	back = &realm->stack[caller - 1U];
	code = ((struct vm_function *)(uintptr_t)back[FRAME_FUNCTION])->code;
	state = code->jit;
	if (state == NULL || state->ready != realm->heap->jit.region.generation)
		return jsb_slow_return(run, op);
	entry = state->ready_map[pc];
	if (entry == 0U || (entry & VM_JIT_PC_STEP) != 0U)
		return jsb_slow_return(run, op);
	realm->stack_top = run->base;
	run->base = caller - 1U;
	run->code = code;
	run->pc = pc;
	back += FRAME_HEADER;
	back[(uint32_t)slot] = frame[FRAME_HEADER + op[1]];
	out[0] = (uint64_t)(uintptr_t)back;
	out[1] = (uint64_t)(uintptr_t)state->ready_consts;
	return (const unsigned char *)state->ready_code + (entry >> VM_JIT_PC_SHIFT);
}

/* The site of a call or a return. */
static int
jsb_go(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op)
{
	struct vm_masm_arg args[3];

	memset(args, 0, sizeof(args));
	vm_jit_bl_set_pc(bl, pc);
	args[0].kind = VM_MASM_ARG_REG; args[0].reg = VM_MASM_RUN;
	args[1].kind = VM_MASM_ARG_SCRATCH; args[1].value = 0;
	args[2].kind = VM_MASM_ARG_IMM; args[2].value = (int64_t)(intptr_t)&bl->code->words[pc];
	vm_jit_bl_helper_plain(bl, VM_JIT_C_COUNT + (op[0] == VM_OP_CALL ? 5U : 6U), 3U, args);
	if (op[0] == VM_OP_CALL)
		vm_masm_branch_imm(&bl->masm, VM_MASM_NE, VM_MASM_RET, 0, bl->go);
	else
		vm_masm_jump(&bl->masm, bl->go);
	return VM_JIT_BL_DONE;
}
#endif

/* The site of a leaf: GET_PROP and PUT_PROP. */
static int
jsb_leaf(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op)
{
	struct vm_inline_cache *cache = vm_code_cache(bl->code, pc);
	struct vm_masm_arg args[4];
	struct vm_masm *m = &bl->masm;
	vm_masm_label slow;

	if (cache == NULL)
		return VM_JIT_BL_STEP;
#if JSB_LEAF >= 2
	uint32_t first = op[1], second = op[0] == VM_OP_GET_PROP ? op[2] : op[0] == VM_OP_PUT_PROP ? op[3] : 0U;
	if (first > 0xffffU || second > 0xffffU)
		return VM_JIT_BL_STEP;
	memset(args, 0, sizeof(args));
	args[0].kind = VM_MASM_ARG_REG; args[0].reg = VM_MASM_RUN;
	args[1].kind = VM_MASM_ARG_REG; args[1].reg = VM_MASM_REGS;
	args[2].kind = VM_MASM_ARG_IMM; args[2].value = (int64_t)(intptr_t)cache;
	args[3].kind = VM_MASM_ARG_IMM; args[3].value = (int64_t)(first | second << 16);
	(void)slow; (void)m;
	vm_jit_bl_helper(bl, pc, JSB_C_QUICK + (op[0] == VM_OP_GET_PROP ? 0U : op[0] == VM_OP_PUT_PROP ? 1U : 2U), 4U, args);
	return VM_JIT_BL_DONE;
#endif
	slow = vm_jit_bl_slow(bl, pc);
	memset(args, 0, sizeof(args));
	if (op[0] == VM_OP_GET_PROP) {
		vm_jit_bl_load(bl, VM_MASM_T1, op[2]);
		vm_jit_bl_is_cell(bl, VM_MASM_T1, VM_MASM_T2, slow);
		args[0].kind = VM_MASM_ARG_IMM; args[0].value = (int64_t)(intptr_t)cache;
		args[1].kind = VM_MASM_ARG_REG; args[1].reg = VM_MASM_T1;
		args[2].kind = VM_MASM_ARG_IMM; args[2].value = pc + 1U;
		vm_jit_bl_helper_plain(bl, JSB_C_GET, 3U, args);
		vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_RET, 0, slow);
		vm_jit_bl_store(bl, VM_MASM_RET, op[1]);
		return VM_JIT_BL_DONE;
	}
	vm_jit_bl_load(bl, VM_MASM_T1, op[1]);
	vm_jit_bl_is_cell(bl, VM_MASM_T1, VM_MASM_T2, slow);
	vm_masm_mov_imm(m, VM_MASM_T3, (int64_t)(uintptr_t)cache);
	vm_masm_load32u(m, VM_MASM_T4, VM_MASM_T3, (int32_t)offsetof(struct vm_inline_cache, tag));
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T4, (int32_t)pc + 1, slow);
	vm_jit_bl_load(bl, VM_MASM_T2, op[3]);
	args[0].kind = VM_MASM_ARG_IMM; args[0].value = (int64_t)(intptr_t)bl->heap;
	args[1].kind = VM_MASM_ARG_REG; args[1].reg = VM_MASM_T3;
	args[2].kind = VM_MASM_ARG_REG; args[2].reg = VM_MASM_T1;
	args[3].kind = VM_MASM_ARG_REG; args[3].reg = VM_MASM_T2;
	vm_jit_bl_helper_plain(bl, JSB_C_SET, 4U, args);
	vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_RET, 0, slow);
	return VM_JIT_BL_DONE;
}
#endif

/* TAG added to a double's value takes the offset off, and taken from its bits adds it: the two undo each other. */
_Static_assert(VM_VALUE_INT32_TAG + VM_VALUE_DOUBLE_OFFSET == 0, "the doubles' offset is the int32s' tag, negated");

/* The two words the entrance of a unit writes its answer into are two scratch slots. */
_Static_assert(VM_MASM_SCRATCH_SLOTS >= 2U, "the entrance's answer fits the scratch slots");

/*
 * A relay of every function the code calls fits in the room a unit's code
 * leaves for it.  A function added to the numbers past that room needs the
 * room (VM_MASM_RELAY_ROOM) made larger with it.
 */
_Static_assert((uint64_t)VM_JIT_C_COUNT * VM_MASM_RELAY_ENTRY_MAX <= VM_MASM_RELAY_ROOM, "the relay fits its room");

static int jit_bl_heads(struct vm_jit_bl *bl);
static int jit_bl_targets(const struct vm_jit_bl *bl);
static int jit_bl_is_head(const struct vm_jit_bl *bl, uint32_t pc);
static void jit_bl_common_consts(struct vm_jit_bl *bl);
static void jit_bl_range(struct vm_jit_bl *bl);
static uint32_t jit_bl_noted(struct vm_jit_bl *bl, uint32_t opcode);
static uint32_t jit_bl_value_operands(uint32_t opcode);
static void jit_bl_helper_jump(struct vm_jit_bl *bl, uint32_t pc, uint32_t index, uint32_t count, const struct vm_masm_arg *args, vm_masm_label jump);
static int jit_bl_ends(uint32_t opcode);
static uint32_t jit_bl_op_args(const uint32_t *op, uint32_t operands, struct vm_masm_arg *args);
static void jit_bl_arg_imm(struct vm_masm_arg *arg, uint64_t value);
static void jit_bl_emit(struct vm_jit_bl *bl);
static int jit_bl_instruction(struct vm_jit_bl *bl, uint32_t pc);
static int jit_bl_stressed(const struct vm_jit_bl *bl, uint32_t pc);
static uint64_t jit_bl_distance(const struct vm_jit_bl *bl);
static void jit_bl_natural_island(struct vm_jit_bl *bl);
static vm_masm_label jit_bl_cold(struct vm_jit_bl *bl, uint32_t pc, uint32_t kind);
static int jit_bl_compile_timed(struct vm_heap *heap, struct vm_code *code, unsigned char **bytes, size_t *size, struct vm_jit_baseline **baseline);
static int jit_bl_install(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, int32_t retry);
static void jit_bl_unplaced(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, int32_t retry, int error);
static int32_t jit_bl_shortage(struct vm_jit_code *state, int32_t retry);
static void jit_bl_refuse(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state);
static int jit_bl_installed(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, unsigned why, uint32_t pc);
static enum jit_bl_at jit_bl_at(const struct interpreter *run, struct jit_bl_target *target);
static void jit_bl_entered(struct interpreter *run, struct vm_jit_heap *jit, const struct jit_bl_target *target);
static const void *jit_bl_enter_short(const struct interpreter *run, struct vm_jit_heap *jit, const uint64_t **consts);
static const void *VM_JIT_ABI jit_bl_enter(struct interpreter *run, uint64_t *out);

/*
 * What machine code calls for a value's truth and for ===.  The engine's own
 * functions do not name the machine code's convention, so where it may be
 * another than the C compiler's they are called through these two.
 */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
static int VM_JIT_ABI jit_bl_to_boolean(vm_value value);
static int VM_JIT_ABI jit_bl_strict_equals(vm_value left, vm_value right);
#define JIT_BL_TO_BOOLEAN	jit_bl_to_boolean
#define JIT_BL_STRICT_EQUALS	jit_bl_strict_equals
#else
#define JIT_BL_TO_BOOLEAN	vm_to_boolean
#define JIT_BL_STRICT_EQUALS	vm_strict_equals
#endif

/*
 * Compiles a code unit's baseline machine code into a malloc'd buffer.
 *
 * Returns 0 with *bytes, *size and a new struct vm_jit_baseline whose code is
 * not yet set, or an error with none of them: ENOMEM (it may be tried
 * later), or any other (E2BIG, ENOTSUP, EINVAL for a wrong template), which
 * the unit would give every time.  It makes no cell and runs no script.
 */
int
vm_jit_baseline_compile(
	struct vm_heap *heap,
	struct vm_code *code,
	unsigned char **bytes,
	size_t *size,
	struct vm_jit_baseline **baseline)
{
	struct vm_jit_baseline *made;
	struct vm_jit_bl bl;
	int error;

	/* Nothing is made yet. */
	*bytes = NULL;
	*size = 0;
	*baseline = NULL;

	/* A unit the compiler never takes. */
	error = vm_jit_bl_refused(heap, code);
	if (error != 0)
		return error;

	/* The compile's tables, with a label at every instruction's head. */
	error = vm_jit_bl_begin(&bl, heap, code);
	if (error != 0) {
		vm_jit_bl_release(&bl);
		return error;
	}

	/* The machine code, and its branches resolved. */
	jit_bl_emit(&bl);
	error = vm_masm_finish(&bl.masm);
	if (error != 0) {
		vm_jit_bl_release(&bl);
		return error;
	}

	/* What runs the code. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		vm_jit_bl_release(&bl);
		return ENOMEM;
	}

	/* The map and the constant table go to it. */
	made->size = bl.masm.size;
	made->unwind = bl.unwind;
	made->pcmap = bl.pcmap;
	made->word_count = bl.word_count;
	made->consts = bl.consts;
	made->const_count = bl.const_count;
	made->loops = bl.loops;
	made->loop_count = bl.loop_count;
	made->islands = bl.islands;
	bl.pcmap = NULL;
	bl.consts = NULL;
	bl.loops = NULL;

	/* The calls to link when the code is placed. */
	made->sites = bl.masm.sites;
	made->site_count = bl.masm.site_count;
	made->far_calls = bl.masm.far_calls;
	bl.masm.sites = NULL;
	bl.masm.site_count = 0;
	bl.masm.site_capacity = 0;

	/* The code goes to the caller. */
	*bytes = bl.masm.bytes;
	*size = bl.masm.size;
	*baseline = made;
	bl.masm.bytes = NULL;
	vm_jit_bl_release(&bl);

	/* Succeeded: the unit is compiled. */
	return 0;
}

/*
 * Takes a unit whose budget ran out: compiles and installs it, or finds it
 * installed.
 *
 * Returns VM_JIT_HOT_REDISPATCH when a loop's head may go on in the machine
 * code (its budget is then at least 1, so that the head gets past itself),
 * and VM_JIT_HOT_GO_ON otherwise.  The unit's budget says when it is looked
 * at again.
 */
int
vm_jit_baseline_hot(
	struct vm_realm *realm,
	struct vm_code *code,
	unsigned why,
	uint32_t pc)
{
	struct vm_heap *heap;
	struct vm_jit_heap *jit;
	struct vm_jit_code *state;
	int32_t retry;
	int installed;
	int result;

	heap = realm->heap;
	jit = &heap->jit;
	jit->counts.dirty = 1;

	/* The budget of a unit to be tried later: a new unit's, but at least one call's (an eager heap's new unit has 0). */
	retry = jit->initial_budget;
	if (retry < jit->call_weight)
		retry = jit->call_weight;

	/* The unit's state. */
	state = vm_jit_code_get(heap, code);

	/* One more unit whose budget ran out; one with rows of versions is counted apart, for it comes often. */
	if (state != NULL && state->versions != NULL && state->versions->count != 0U)
		jit->counts.opt_looks++;
	else
		jit->counts.hot++;
	if (state == NULL) {
		code->jit_budget = retry;
		return VM_JIT_HOT_GO_ON;
	}

	/* A unit the compiler does not take is never looked at again. */
	if ((state->flags & VM_JIT_BASELINE_FAILED) != 0U) {
		code->jit_budget = INT32_MAX;
		return VM_JIT_HOT_GO_ON;
	}

	/* A unit installed before, whose seal its caller may have waited for. */
	if (state->tier >= VM_JIT_TIER_BASELINE && state->generation == jit->region.generation) {
		result = jit_bl_installed(heap, code, state, why, pc);
		return result;
	}

	/* The machine code, put in the region. */
	installed = jit_bl_install(heap, code, state, retry);
	if (!installed)
		return VM_JIT_HOT_GO_ON;

	/* Its seal: of the whole region for a loop, which waits for it. */
	(void)vm_jit_seal(heap, why == VM_JIT_HOT_LOOP);
	result = jit_bl_installed(heap, code, state, why, pc);
	return result;
}

/*
 * Runs the frame's machine code from run->pc when its code unit has some
 * that may run.
 *
 * Returns 1 with what the code reported in *status (INTERPRETER_STEP with
 * run->pc at the instruction for the step, 0 when the run moved to a frame or
 * place whose code it could not enter, or the status a call it made failed
 * with), or 0, with *status and the run as they were, when the interpreter is
 * to run the frame.  It makes no cell and reads no clock.
 *
 * Once it has entered the machine code it reads no baseline and no state of
 * the unit it entered: the code goes from one unit to another, and that unit
 * may be gone (a collection) before it returns.  The record of an instruction
 * left to the step reads the state of the running frame's unit, which the
 * frame keeps alive.
 */
PORTABLE_NO_SANITIZE_FUNCTION
int
vm_jit_run(
	struct interpreter *run,
	int *status)
{
	struct vm_heap *heap;
	struct vm_jit_heap *jit;
	struct jit_bl_target target;
	enum jit_bl_at answer;
	int reported;

	/* What the frame's pc has; nothing is counted yet. */
	heap = run->realm->heap;
	jit = &heap->jit;
	memset(&target, 0, sizeof(target));
	answer = jit_bl_at(run, &target);

	/* What each answer makes of it. */
	switch (answer) {
	case JIT_BL_AT_NOTHING:
		return 0;
	case JIT_BL_AT_DROPPED:
		/* The unit's budget is a new unit's again (a drop walks no cell, so it is put back here). */
		if (run->code->jit_budget > jit->initial_budget)
			run->code->jit_budget = jit->initial_budget;
		run->code->jit->flags &= ~VM_JIT_DROPPED;
		return 0;
	case JIT_BL_AT_NO_HEAD:
		/* It is not to happen, and is counted. */
		jit->counts.bad_entry++;
		jit->counts.dirty = 1;
		return 0;
	case JIT_BL_AT_UNSEALED:
		/* Enough such misses have the region sealed. */
		vm_jit_note_unsealed(heap);
		jit->counts.unsealed++;
		jit->counts.dirty = 1;
		return 0;
	case JIT_BL_AT_STEP:
		/* The instruction the code only leaves to the step goes there at once, with its operands recorded. */
		if (jit->mode == VM_JIT_MODE_OPT)
			vm_jit_feedback_note(run);
		if (jit->config.step_hist != 0U)
			vm_jit_observe_step(heap, run->code->words[run->pc]);
		JSB(jsb_step[run->code->words[run->pc]]++);
		jit->counts.steps++;
		jit->counts.dirty = 1;
		*status = INTERPRETER_STEP;
		return 1;
	case JIT_BL_AT_REFUSED:
		/* The stress counts the entry it refuses. */
		jit->stress_count++;
		return 0;
	case JIT_BL_AT_CODE:
		break;
	}

	/* The machine code, from the instruction on. */
	jit_bl_entered(run, jit, &target);
	reported = target.enter(run, &run->realm->stack[run->base + FRAME_HEADER], target.consts, target.code);
	if (reported == INTERPRETER_STEP) {
		/* The instruction left to the step records its operands, which the step is about to work on. */
		if (jit->mode == VM_JIT_MODE_OPT)
			vm_jit_feedback_note(run);
		if (jit->config.step_hist != 0U)
			vm_jit_observe_step(heap, run->code->words[run->pc]);
		JSB(jsb_step[run->code->words[run->pc]]++);
		jit->counts.steps++;
	}

	/* What it reported, to the loop. */
	*status = reported;
	return 1;
}

/*
 * Calls a C function that may throw, collect or run script: run->pc is the
 * instruction's before it (a trace and a handler read it), and a status other
 * than 0 leaves the machine code.  The function is named by its number
 * (VM_JIT_C_*, or an instruction's own by its opcode).
 */
void
vm_jit_bl_helper(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t index,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	/* Without a jump of the instruction's own. */
	jit_bl_helper_jump(bl, pc, index, count, args, VM_MASM_NO_LABEL);
}

/*
 * Calls a C function that throws, collects and runs nothing: its result is in
 * RET, and run->pc is not written for it.  The function is named by its
 * number (VM_JIT_C_*).
 */
void
vm_jit_bl_helper_plain(
	struct vm_jit_bl *bl,
	uint32_t index,
	uint32_t count,
	const struct vm_masm_arg *args)
{
	uint64_t address;

	/* The call alone, to the function's address. */
	address = vm_jit_bl_callee(index);
	vm_masm_call(&bl->masm, index, address, count, args);
}

/*
 * Runs the instruction at pc from the machine code by its own function with
 * its operands as arguments: the code goes on at the next instruction when it
 * reports 0, at the jump's target for a loop's end (INTERPRETER_JUMP), and
 * else leaves with the status.
 */
void
vm_jit_bl_step(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	struct vm_masm_arg args[VM_JIT_BL_ARGS_MAX];
	const uint32_t *op;
	vm_jit_function function;
	vm_masm_label jump;
	uint32_t operands;
	uint32_t values;
	uint32_t count;
	uint32_t number;
	uint32_t slot;
	int own;

	/* The run, which every one takes first. */
	op = &bl->words[pc];
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_RUN;
	args[0].value = 0;

	/* Every instruction a template does not finish has a function; a unit with one that has none stays the interpreter's. */
	own = vm_jit_op(op[0], &function, &operands);
	if (!own) {
		vm_masm_fail(&bl->masm, ENOTSUP);
		return;
	}

	/* A function that does not take the instruction's operands is wrong. */
	values = jit_bl_value_operands(op[0]);
	if (operands != values) {
		vm_masm_fail(&bl->masm, EINVAL);
		return;
	}

	/* The tests' count of the instructions run inside the code. */
	if (bl->heap->jit.config.step_hist != 0U) {
		vm_jit_bl_set_pc(bl, pc);
		vm_jit_bl_helper_plain(bl, VM_JIT_C_TALLY, 1U, args);
	}

	/* A loop's end jumps to its target, which the last operand gives. */
	jump = VM_MASM_NO_LABEL;
	if (op[0] == VM_OP_FOR_IN_NEXT || op[0] == VM_OP_FOR_OF_NEXT)
		jump = bl->heads[pc + op[3]];

	/* The instruction's function, whose number is its opcode, or the one that records the operands for a unit that records them. */
	number = op[0];
	slot = vm_jit_feedback_slot(bl->feedback, pc);
	if (slot != VM_JIT_FEEDBACK_NONE)
		number = jit_bl_noted(bl, op[0]);
	count = jit_bl_op_args(op, operands, args);
	jit_bl_helper_jump(bl, pc, number, count, args, jump);
}

/*
 * Makes a cold path that has the instruction at pc run by its own function
 * and goes on at the next one, and gives the label its template's branches go
 * to.
 */
vm_masm_label
vm_jit_bl_slow(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	vm_masm_label label;

	/* The cold path, written later. */
	label = jit_bl_cold(bl, pc, VM_JIT_BL_SLOW_STEP);
	return label;
}

/*
 * Gives the label that leaves the machine code with RET as the status: one
 * for all the branches up to the next island, which writes its code (it is
 * not in the cold paths' table, which the island reads while it writes).
 */
vm_masm_label
vm_jit_bl_exit_ret(
	struct vm_jit_bl *bl)
{
	/* Made at the first branch to it since the last island. */
	if (bl->exit_ret == VM_MASM_NO_LABEL) {
		bl->exit_ret_at = (uint32_t)vm_masm_offset(&bl->masm);
		bl->exit_ret = vm_masm_label_new(&bl->masm);
	}
	return bl->exit_ret;
}

/*
 * Adds an entry of the unit's own to its constant table and gives its index
 * (0 after a failure, which the macro assembler keeps).
 */
uint32_t
vm_jit_bl_const(
	struct vm_jit_bl *bl,
	uint64_t value)
{
	uint64_t *consts;
	uint32_t capacity;
	uint32_t index;

	/* Grows the table when it is full (it begins with the common entries, so it is never empty). */
	if (bl->const_count == bl->const_capacity) {
		capacity = bl->const_capacity * 2U;
		if (capacity > (uint32_t)(INT32_MAX / 8)) {
			vm_masm_fail(&bl->masm, E2BIG);
			return 0;
		}
		consts = realloc(bl->consts, (size_t)capacity * sizeof(*consts));
		if (consts == NULL) {
			vm_masm_fail(&bl->masm, ENOMEM);
			return 0;
		}
		bl->consts = consts;
		bl->const_capacity = capacity;
	}

	/* The new entry. */
	index = bl->const_count;
	bl->consts[index] = value;
	bl->const_count++;
	return index;
}

/* Writes run->pc = pc: before the instruction is left to the step, or a C function that may throw, collect or run script. */
void
vm_jit_bl_set_pc(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	/* The offset is below the most words a unit may have. */
	vm_masm_store32_imm(&bl->masm, VM_MASM_RUN, (int32_t)offsetof(struct interpreter, pc), (int32_t)pc);
}

/* Reads a register of the frame (the compile refused a frame with one out of a displacement's range). */
void
vm_jit_bl_load(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	uint32_t index)
{
	/* Registers are values of 8 bytes. */
	vm_masm_load64(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
}

/* Writes a register of the frame. */
void
vm_jit_bl_store(
	struct vm_jit_bl *bl,
	enum vm_masm_reg src,
	uint32_t index)
{
	/* The frame is a root itself, so there is no barrier. */
	vm_masm_store64(&bl->masm, src, VM_MASM_REGS, (int32_t)(index * 8U));
}

/*
 * Reads the unit's constant at index into dst when the code runs: the
 * collector may have moved the constant's cell since the compile.
 */
void
vm_jit_bl_load_constant(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	uint32_t index)
{
	/* The unit's constants, then the one named. */
	vm_masm_load64(&bl->masm, dst, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_CONSTANTS * 8U));
	vm_masm_load64(&bl->masm, dst, dst, (int32_t)(index * 8U));
}

/*
 * Goes to stop when the running task is asked to end, as the heap's agent of
 * the moment says (another page's may be set later).  T0 is lost.
 */
void
vm_jit_bl_branch_terminate(
	struct vm_jit_bl *bl,
	vm_masm_label stop)
{
	struct vm_masm *m;

	/* The heap, its agent, the request. */
	m = &bl->masm;
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_HEAP * 8U));
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_T0, (int32_t)offsetof(struct vm_heap, agent));
	vm_masm_load32u(m, VM_MASM_T0, VM_MASM_T0, (int32_t)offsetof(struct vm_agent, terminate));
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T0, 0, stop);
}

/* Writes the int32 value of the low 32 bits of src into dst. */
void
vm_jit_bl_box_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	enum vm_masm_reg src)
{
	/* The number below the tag. */
	vm_masm_zext32(&bl->masm, dst, src);
	vm_masm_or(&bl->masm, dst, dst, VM_MASM_TAG);
}

/* Writes the value of a double that is no NaN into dst (vm_value_double). */
void
vm_jit_bl_box_double(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	enum vm_masm_freg src)
{
	/* The bits, moved up by the offset. */
	vm_masm_fmov_to(&bl->masm, dst, src);
	vm_masm_sub(&bl->masm, dst, dst, VM_MASM_TAG);
}

/*
 * Writes the double of a value that is one, and no int32, into dst
 * (vm_value_as_double), and leaves its bits in scratch.
 */
void
vm_jit_bl_unbox_double(
	struct vm_jit_bl *bl,
	enum vm_masm_freg dst,
	enum vm_masm_reg value,
	enum vm_masm_reg scratch)
{
	/* The bits, moved down by the offset. */
	vm_masm_add(&bl->masm, scratch, value, VM_MASM_TAG);
	vm_masm_fmov_from(&bl->masm, dst, scratch);
}

/*
 * Writes a branch to not_cell for a value that is no cell
 * (vm_value_is_cell), losing scratch.  It comes before any read through the
 * value.
 */
void
vm_jit_bl_is_cell(
	struct vm_jit_bl *bl,
	enum vm_masm_reg value,
	enum vm_masm_reg scratch,
	vm_masm_label not_cell)
{
	/* A cell has none of the numbers' and the constants' bits (the mask is made from the tag: it is no 32-bit immediate). */
	vm_masm_ori(&bl->masm, scratch, VM_MASM_TAG, (int32_t)VM_VALUE_OTHER_TAG);
	vm_masm_and(&bl->masm, scratch, value, scratch);
	vm_masm_branch_imm(&bl->masm, VM_MASM_NE, scratch, 0, not_cell);

	/* The empty value has none of them either. */
	vm_masm_branch_imm(&bl->masm, VM_MASM_EQ, value, 0, not_cell);
}

/*
 * Says what the frame's pc has for the dispatcher and, for machine code to
 * enter, where.  It changes nothing: not the counts, not the unit's marks,
 * not the seal's memory.
 */
static enum jit_bl_at
jit_bl_at(
	const struct interpreter *run,
	struct jit_bl_target *target)
{
	const struct vm_jit_heap *jit;
	const struct vm_jit_code *state;
	const struct vm_jit_baseline *baseline;
	struct vm_jit_opt *version;
	uint32_t entry;
	int sealed;

	/* A unit the compilers hold no state of. */
	jit = &run->realm->heap->jit;
	state = run->code->jit;
	if (state == NULL)
		return JIT_BL_AT_NOTHING;

	/* A unit whose machine code went with a flush. */
	if ((state->flags & VM_JIT_DROPPED) != 0U)
		return JIT_BL_AT_DROPPED;

	/* No machine code, or some of an old generation (a disabled heap moves its generation on). */
	if (state->tier == VM_JIT_TIER_NONE || state->generation != jit->region.generation)
		return JIT_BL_AT_NOTHING;

	/* A version of the optimizing compiler at this pc goes first; else the place in the baseline code, which a pc that is no instruction's head has not. */
	version = NULL;
	if (state->versions != NULL)
		version = vm_jit_opt_entered(&jit->region, state->versions, run->pc);
	baseline = state->baseline;
	entry = 0;
	if (version == NULL) {
		if (run->pc < baseline->word_count)
			entry = baseline->pcmap[run->pc];
		if (entry == 0U)
			return JIT_BL_AT_NO_HEAD;

		/* Code not yet sealed cannot run. */
		if (baseline->sealed == 0U) {
			sealed = vm_jit_region_sealed(&jit->region, baseline->code, baseline->size);
			if (!sealed)
				return JIT_BL_AT_UNSEALED;
		}

		/* An instruction the code only leaves to the step. */
		if ((entry & VM_JIT_PC_STEP) != 0U)
			return JIT_BL_AT_STEP;
	}

	/* The stress refuses one entry in N, so that the interpreter goes on from any head too. */
	if (jit->config.stress_exit != 0U && (jit->stress_count + 1U) % jit->config.stress_exit == 0U)
		return JIT_BL_AT_REFUSED;

	/* The machine code of the instruction. */
	target->version = version;
	if (version != NULL) {
		target->code = version->code + version->entry;
		target->consts = version->consts;
		target->enter = version->enter;
	} else {
		target->code = baseline->code + (entry >> VM_JIT_PC_SHIFT);
		target->consts = baseline->consts;
		target->enter = baseline->entry;
	}
	return JIT_BL_AT_CODE;
}

/* Counts an entry into the machine code jit_bl_at gave, and notes the code sealed. */
static void
jit_bl_entered(
	struct interpreter *run,
	struct vm_jit_heap *jit,
	const struct jit_bl_target *target)
{
	/* The stress counts every entry it lets through. */
	if (jit->config.stress_exit != 0U)
		jit->stress_count++;

	/* Sealed code stays so for its generation. */
	if (target->version != NULL) {
		target->version->sealed = 1;
		jit->counts.opt_enter++;
	} else {
		run->code->jit->baseline->sealed = 1;
#if JSB_LEAF == 3
		if (jit->config.stress_exit == 0U && run->code->jit->ready != run->code->jit->generation) {
			struct vm_jit_code *state = run->code->jit;
			uint32_t entry = state->baseline->pcmap[0];

			state->ready = state->generation;
			state->ready_code = state->baseline->code;
			state->ready_consts = state->baseline->consts;
			state->ready_map = state->baseline->pcmap;
			state->ready_call = 0;
			if ((run->code->flags & (VM_CODE_CLASS | VM_CODE_LAZY | VM_CODE_ARGUMENTS | VM_CODE_RAW | VM_CODE_GENERATOR | VM_CODE_ASYNC)) == 0U && entry != 0U && (entry & VM_JIT_PC_STEP) == 0U)
				state->ready_call = state->generation;
		}
#endif
	}
	jit->counts.enter++;
	jit->counts.dirty = 1;
}

/*
 * The entrance's short way for a call and a return: a unit with sealed
 * baseline code of this generation goes on in the version of its first
 * instruction at pc 0, else in its baseline code at the pc (a loop's head
 * there jumps into its version itself).  It counts the entry as
 * jit_bl_entered does.  Anything else (a flush, an instruction that is only
 * the step's, the stress) is left to jit_bl_at.  Gives where to go on, with
 * the constant table in *consts, or NULL.
 */
static const void *
jit_bl_enter_short(
	const struct interpreter *run,
	struct vm_jit_heap *jit,
	const uint64_t **consts)
{
	const struct vm_jit_code *state;
	const struct vm_jit_baseline *baseline;
	const struct vm_jit_opt *called;
	uint32_t entry;

	/* Machine code of this generation, sealed, and no stress that would refuse the entry. */
	state = run->code->jit;
	if (state == NULL || state->tier == VM_JIT_TIER_NONE || (state->flags & VM_JIT_DROPPED) != 0U)
		return NULL;
	if (state->generation != jit->region.generation || jit->config.stress_exit != 0U)
		return NULL;
	baseline = state->baseline;
	if (baseline->sealed == 0U)
		return NULL;

	/* The version of the first instruction, which the dispatcher would enter. */
	if (run->pc == 0U && state->versions != NULL && state->versions->called != NULL) {
		called = state->versions->called;
		jit->counts.opt_enter++;
		jit->counts.enter++;
		jit->counts.dirty = 1;
		*consts = called->consts;
		return called->target;
	}

	/* The baseline code of the instruction, unless it is only the step's. */
	entry = 0;
	if (run->pc < baseline->word_count)
		entry = baseline->pcmap[run->pc];
	if (entry == 0U || (entry & VM_JIT_PC_STEP) != 0U)
		return NULL;
	jit->counts.enter++;
	jit->counts.dirty = 1;
	*consts = baseline->consts;
	return baseline->code + (entry >> VM_JIT_PC_SHIFT);
}

/*
 * The entrance the machine code calls after a frame or place it moved the
 * run to: gives the code to jump to, with the frame's registers in out[0] and
 * the unit's constant table in out[1], or NULL when the loop is to look at
 * the frame.
 *
 * Only an entry that is made is counted here; for any other answer the loop
 * asks again (vm_jit_run) and counts it once.  It makes no cell, so nothing
 * is collected between the frame's move and the jump.
 */
static const void *VM_JIT_ABI
jit_bl_enter(
	struct interpreter *run,
	uint64_t *out)
{
	struct vm_jit_heap *jit;
	struct jit_bl_target target;
	const uint64_t *consts;
	const void *code;
	enum jit_bl_at answer;

	/* Most calls and returns go on in code that is already sealed. */
	jit = &run->realm->heap->jit;
	consts = NULL;
	code = jit_bl_enter_short(run, jit, &consts);
	if (code == NULL) {
		/* Only machine code is gone on in. */
		memset(&target, 0, sizeof(target));
		answer = jit_bl_at(run, &target);
		if (answer != JIT_BL_AT_CODE)
			return NULL;

		/* The counts of an entry, as the dispatcher makes them. */
		jit_bl_entered(run, jit, &target);
		code = target.code;
		consts = target.consts;
	}

	/* What the code holds in its registers. */
	out[0] = (uint64_t)(uintptr_t)&run->realm->stack[run->base + FRAME_HEADER];
	out[1] = (uint64_t)(uintptr_t)consts;
	return code;
}

/* Tells whether the compiler never takes a unit: 0 when it may, or the error of the refusal. */
int
vm_jit_bl_refused(
	const struct vm_heap *heap,
	const struct vm_code *code)
{
	int supported;

	/* The macro assembler writes for no machine. */
	supported = vm_masm_supported();
	if (!supported)
		return ENOTSUP;

	/* Raw numbers in the frame have no templates, and a stub has no instructions. */
	if ((code->flags & (VM_CODE_RAW | VM_CODE_LAZY)) != 0U)
		return ENOTSUP;

	/* A unit of no words has no table (an allocation of none may give NULL, which is not a shortage). */
	if (code->word_count == 0U)
		return ENOTSUP;

	/* Too large a unit. */
	if (code->word_count > heap->jit.config.max_words)
		return E2BIG;

	/* Every register and constant is within an instruction's displacement. */
	if (code->register_count > (uint32_t)(INT32_MAX / 8) || code->constant_count > (uint32_t)(INT32_MAX / 8))
		return E2BIG;

	/* It may be compiled. */
	return 0;
}

/*
 * Begins a compile: the tables, a label at every instruction's head and the
 * exits' labels.  On a failure the caller releases what was made.
 */
int
vm_jit_bl_begin(
	struct vm_jit_bl *bl,
	struct vm_heap *heap,
	struct vm_code *code)
{
	size_t code_max;
	int error;

	/* Nothing is made yet. */
	memset(bl, 0, sizeof(*bl));
	code_max = vm_masm_code_max();
	vm_masm_init(&bl->masm, code_max);

	/* The unit, and what the heap's configuration says of its compile. */
	bl->heap = heap;
	bl->code = code;
	bl->words = code->words;
	bl->word_count = code->word_count;
	bl->stress = heap->jit.config.stress_exit;
	bl->stress_seed = heap->jit.config.stress_seed;
	bl->island_reach = heap->jit.config.island_reach;
	if (bl->island_reach == 0U)
		bl->island_reach = vm_masm_island_reach();

	/* The type feedback is recorded only in mode 2, into the table the unit was given (NULL when it has none). */
	if (heap->jit.mode == VM_JIT_MODE_OPT && code->jit != NULL)
		bl->feedback = code->jit->feedback;

	/* Where the code will be decides the form of its calls. */
	jit_bl_range(bl);

	/* The labels and the map, one a word; the constant table with the common entries. */
	bl->heads = malloc((size_t)bl->word_count * sizeof(*bl->heads));
	bl->pcmap = calloc(bl->word_count, sizeof(*bl->pcmap));
	bl->consts = calloc(VM_JIT_K_UNIT, sizeof(*bl->consts));
	if (bl->heads == NULL || bl->pcmap == NULL || bl->consts == NULL)
		return ENOMEM;
	bl->const_count = VM_JIT_K_UNIT;
	bl->const_capacity = VM_JIT_K_UNIT;
	jit_bl_common_consts(bl);

	/* The instructions' heads, then where the jumps and the handlers go. */
	error = jit_bl_heads(bl);
	if (error != 0)
		return error;
#if JSB_LEAF == 3
	bl->go = vm_masm_label_new(&bl->masm);
#endif
	vm_masm_far_labels(&bl->masm);
	error = jit_bl_targets(bl);
	if (error != 0)
		return error;

	/* The exits. */
	bl->exit = vm_masm_label_new(&bl->masm);
	bl->exit_step = vm_masm_label_new(&bl->masm);
	bl->enter = vm_masm_label_new(&bl->masm);
	bl->exit_ret = VM_MASM_NO_LABEL;
	return bl->masm.error;
}

/* Gives back what a compile still holds. */
void
vm_jit_bl_release(
	struct vm_jit_bl *bl)
{
	/* The assembler's buffers, then the tables. */
	vm_masm_release(&bl->masm);
	free(bl->heads);
	free(bl->pcmap);
	free(bl->consts);
	free(bl->slows);
	free(bl->loops);
}

/* Makes a label at every instruction's head: 0, ENOMEM, or ENOTSUP for words that are no instructions (the unit was checked when it was made). */
static int
jit_bl_heads(
	struct vm_jit_bl *bl)
{
	uint32_t count;
	uint32_t pc;

	/* No word is a head yet. */
	for (pc = 0; pc < bl->word_count; pc++)
		bl->heads[pc] = VM_MASM_NO_LABEL;

	/* Instruction after instruction. */
	pc = 0;
	while (pc < bl->word_count) {
		/* An opcode the compiler does not know. */
		if (bl->words[pc] >= VM_OPCODE_COUNT)
			return ENOTSUP;

		/* An instruction cut short. */
		count = 1U + vm_opcodes[bl->words[pc]].operand_count;
		if (count > bl->word_count - pc)
			return ENOTSUP;

		/* Its label. */
		bl->heads[pc] = vm_masm_label_new(&bl->masm);
		if (bl->heads[pc] == VM_MASM_NO_LABEL)
			return bl->masm.error;
		pc += count;
	}

	/* Every head has its label. */
	return 0;
}

/* Tells whether every jump and every handler goes to an instruction's head: 0, or ENOTSUP. */
static int
jit_bl_targets(
	const struct vm_jit_bl *bl)
{
	const struct vm_opcode_info *info;
	const struct vm_handler *handler;
	uint32_t operand;
	uint32_t index;
	uint32_t pc;
	int head;

	/* The instructions that jump. */
	for (pc = 0; pc < bl->word_count; pc += 1U + info->operand_count) {
		info = &vm_opcodes[bl->words[pc]];
		for (operand = 0; operand < info->operand_count; operand++) {
			if (info->kinds[operand] != VM_OPERAND_JUMP)
				continue;
			head = jit_bl_is_head(bl, pc + bl->words[pc + 1U + operand]);
			if (!head)
				return ENOTSUP;
		}
	}

	/* The handlers: their range (whose end may be the unit's) and where they catch. */
	for (index = 0; index < bl->code->handler_count; index++) {
		handler = &bl->code->handlers[index];
		head = jit_bl_is_head(bl, handler->start);
		if (!head)
			return ENOTSUP;
		head = jit_bl_is_head(bl, handler->end);
		if (!head && handler->end != bl->word_count)
			return ENOTSUP;
		head = jit_bl_is_head(bl, handler->handler);
		if (!head)
			return ENOTSUP;
	}

	/* Every one is a head. */
	return 0;
}

/* Tells whether an instruction begins at a word. */
static int
jit_bl_is_head(
	const struct vm_jit_bl *bl,
	uint32_t pc)
{
	/* Outside the unit. */
	if (pc >= bl->word_count)
		return 0;

	/* An instruction's operand. */
	if (bl->heads[pc] == VM_MASM_NO_LABEL)
		return 0;

	/* A head. */
	return 1;
}

/* Fills the entries every unit's constant table has (the ones not filled stay 0). */
static void
jit_bl_common_consts(
	struct vm_jit_bl *bl)
{
	/* The heap and the types of the cells. */
	bl->consts[VM_JIT_K_HEAP] = (uint64_t)(uintptr_t)bl->heap;
	bl->consts[VM_JIT_K_STRING_TYPE] = (uint64_t)(uintptr_t)&vm_string_type;
	bl->consts[VM_JIT_K_OBJECT_TYPE] = (uint64_t)(uintptr_t)&vm_object_type;
	bl->consts[VM_JIT_K_ARRAY_TYPE] = (uint64_t)(uintptr_t)&vm_array_type;
	bl->consts[VM_JIT_K_FUNCTION_TYPE] = (uint64_t)(uintptr_t)&vm_function_type;
	bl->consts[VM_JIT_K_ENV_TYPE] = (uint64_t)(uintptr_t)&vm_env_type;

	/* The numbers. */
	bl->consts[VM_JIT_K_NAN_VALUE] = VM_VALUE_NAN_BITS + VM_VALUE_DOUBLE_OFFSET;
	bl->consts[VM_JIT_K_ONE_D] = JIT_BL_ONE_BITS;

	/* The unit's constants, read when an instruction runs. */
	bl->consts[VM_JIT_K_CONSTANTS] = (uint64_t)(uintptr_t)bl->code->constants;

	/* The slots the code records its numbers in, 0 when it records none. */
	if (bl->feedback != NULL)
		bl->consts[VM_JIT_K_FEEDBACK] = (uint64_t)(uintptr_t)bl->feedback->slots;
}

/*
 * Tells the assembler where the code may be put, which it needs to know to
 * write a call of a function that is near: the heap's region when it has one,
 * anywhere for the tests' far calls, and nothing (every call goes through a
 * register) when there is no region yet.
 */
static void
jit_bl_range(
	struct vm_jit_bl *bl)
{
	const struct vm_jit_heap *jit;
	uint64_t low;

	/* The tests' far calls: no function is near to every address. */
	jit = &bl->heap->jit;
	if (jit->config.call_far != 0U) {
		vm_masm_place_range(&bl->masm, 0, UINT64_MAX);
		return;
	}

	/* The whole of the region the code goes to. */
	if (jit->region.base == NULL)
		return;
	low = (uint64_t)(uintptr_t)jit->region.base;
	vm_masm_place_range(&bl->masm, low, low + jit->region.reserved);
}

/* Gives the address of a C function that machine code calls by its number, or 0 for a number with none. */
uint64_t
vm_jit_bl_callee(
	uint32_t number)
{
	union jit_bl_function function;
	const struct vm_jit_typed *typed;
	uint64_t address;
	uint32_t operands;
	uint32_t opcode;
	int own;

	/* Each function by its number, in the member of its type. */
	function.any = NULL;
	switch (number) {
#ifdef JSB_LEAF
	case JSB_C_GET:
		function.get = jsb_leaf_get;
		break;
#if JSB_LEAF == 3
	case VM_JIT_C_COUNT + 5U:
		function.go = jsb_call;
		break;
	case VM_JIT_C_COUNT + 6U:
		function.go = jsb_return;
		break;
#endif
	case JSB_C_QUICK:
		function.quick = jsb_quick_get;
		break;
	case JSB_C_QUICK + 1U:
		function.quick = jsb_quick_set;
		break;
	case JSB_C_QUICK + 2U:
		function.quick = jsb_quick_global;
		break;
	case JSB_C_SET:
		function.set = jsb_leaf_set;
		break;
#endif
	case VM_JIT_C_TRUTH:
		function.truth = JIT_BL_TO_BOOLEAN;
		break;
	case VM_JIT_C_STRICT_EQ:
		function.strict_eq = JIT_BL_STRICT_EQUALS;
		break;
	case VM_JIT_C_ENTER:
		function.enter = jit_bl_enter;
		break;
	case VM_JIT_C_TALLY:
		function.tally = vm_jit_observe_inside;
		break;
	case VM_JIT_C_LEAVE:
		function.leave = vm_jit_leave;
		break;
	default:
		/* A typed operation's function, by its node's op. */
		if (number >= VM_JIT_C_TYPED) {
			typed = vm_jit_typed_op((uint32_t)VM_JIT_IR_CHECK_INT32 + (number - VM_JIT_C_TYPED));
			if (typed != NULL)
				function.typed = typed->function;
			break;
		}

		/* The function of an instruction that records, by its rank. */
		if (number >= VM_JIT_C_NOTED) {
			own = vm_jit_op_noted(number - VM_JIT_C_NOTED, &opcode, &function.any);
			if (!own)
				function.any = NULL;
			break;
		}

		/* An instruction's own function, by its opcode. */
		if (number >= VM_OPCODE_COUNT)
			break;
		own = vm_jit_op(number, &function.any, &operands);
		if (!own)
			function.any = NULL;
		break;
	}

	/* What the call goes to: the one place a function's address becomes a number. */
	address = (uint64_t)(uintptr_t)function.any;
	return address;
}

#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64

/* The engine's vm_to_boolean, in the machine code's convention. */
static int VM_JIT_ABI
jit_bl_to_boolean(
	vm_value value)
{
	int truth;

	/* The answer as the engine gives it. */
	truth = vm_to_boolean(value);
	return truth;
}

/* The engine's vm_strict_equals, in the machine code's convention. */
static int VM_JIT_ABI
jit_bl_strict_equals(
	vm_value left,
	vm_value right)
{
	int equal;

	/* The answer as the engine gives it. */
	equal = vm_strict_equals(left, right);
	return equal;
}

#endif

/*
 * Gives the number of the function that records an instruction's operands and
 * runs it.  Every instruction with a slot has one but STRICT_EQ, whose template
 * never leaves to a function, so its own number stands; any other with none
 * would lose its records without a sign, and the compile fails instead.
 */
static uint32_t
jit_bl_noted(
	struct vm_jit_bl *bl,
	uint32_t opcode)
{
	vm_jit_function function;
	uint32_t noted;
	uint32_t rank;
	int own;

	/* The rank of the instruction among those that record. */
	for (rank = 0; rank < VM_JIT_OP_NOTED_COUNT; rank++) {
		own = vm_jit_op_noted(rank, &noted, &function);
		if (own && noted == opcode)
			return VM_JIT_C_NOTED + rank;
	}

	/* None: a list that has lost an instruction is a fault of the compiler. */
	if (opcode != VM_OP_STRICT_EQ)
		vm_masm_fail(&bl->masm, EINVAL);
	return opcode;
}

/* Gives the number of an instruction's operands that its own function takes: all but a jump's. */
static uint32_t
jit_bl_value_operands(
	uint32_t opcode)
{
	const struct vm_opcode_info *info;
	uint32_t index;
	uint32_t count;

	/* Each operand that is no jump's. */
	info = &vm_opcodes[opcode];
	count = 0;
	for (index = 0; index < info->operand_count; index++) {
		if (info->kinds[index] != VM_OPERAND_JUMP)
			count++;
	}
	return count;
}

/*
 * Writes the arguments of an instruction's own function after the first, the
 * run: a 32-bit operand as its sign extension, which riscv64's calling
 * convention wants even of an unsigned argument; of four or five operands the
 * second with the third, and of five the fourth with the fifth, in one
 * argument each, the second and the fourth low.  Returns the number of
 * arguments.
 */
static uint32_t
jit_bl_op_args(
	const uint32_t *op,
	uint32_t operands,
	struct vm_masm_arg *args)
{
	uint32_t index;
	uint64_t packed;

	/* Up to three operands, each in its own. */
	if (operands <= 3U) {
		for (index = 1; index <= operands; index++)
			jit_bl_arg_imm(&args[index], (uint64_t)(int64_t)(int32_t)op[index]);
		return operands + 1U;
	}

	/* The first, then the second with the third. */
	jit_bl_arg_imm(&args[1], (uint64_t)(int64_t)(int32_t)op[1]);
	packed = ((uint64_t)op[3] << 32) | (uint64_t)op[2];
	jit_bl_arg_imm(&args[2], packed);

	/* The fourth alone, or with the fifth. */
	if (operands == 4U) {
		jit_bl_arg_imm(&args[3], (uint64_t)(int64_t)(int32_t)op[4]);
	} else {
		packed = ((uint64_t)op[5] << 32) | (uint64_t)op[4];
		jit_bl_arg_imm(&args[3], packed);
	}
	return 4U;
}

/* Makes an argument a constant. */
static void
jit_bl_arg_imm(
	struct vm_masm_arg *arg,
	uint64_t value)
{
	arg->kind = VM_MASM_ARG_IMM;
	arg->reg = VM_MASM_RUN;
	arg->value = (int64_t)value;
}

/* Writes the unit's machine code: the entry, every instruction, the cold paths left, the exits and the unwind data. */
static void
jit_bl_emit(
	struct vm_jit_bl *bl)
{
	uint32_t pc;
	int transfer;

	/* The entry, which goes on at the instruction the dispatcher names. */
	vm_masm_prologue(&bl->masm);

	/* The instructions, with the cold paths in islands where they must be. */
	pc = 0;
	while (pc < bl->word_count && bl->masm.error == 0) {
		vm_jit_bl_force_island(bl);
		transfer = jit_bl_instruction(bl, pc);
		if (transfer)
			jit_bl_natural_island(bl);
		pc += 1U + vm_opcodes[bl->words[pc]].operand_count;
	}

	/* No unit runs off its end; one that did would end its run with an error. */
	vm_masm_mov_imm32(&bl->masm, VM_MASM_RET, EINVAL);
	vm_masm_jump(&bl->masm, bl->exit);

	/* The cold paths left, which come after everything that runs often. */
	vm_jit_bl_flush_slows(bl);

	/* The way on in another unit's code, then the exit to the step, then every exit's end. */
	vm_jit_bl_emit_enter(bl, 0U, bl->exit);
	vm_masm_bind(&bl->masm, bl->exit_step);
	vm_masm_mov_imm32(&bl->masm, VM_MASM_RET, INTERPRETER_STEP);
	vm_masm_epilogue(&bl->masm, bl->exit);

	/* What the system unwinds the unit's frame by. */
	bl->unwind = vm_masm_unwind(&bl->masm);
}

/*
 * Writes the way the machine code goes on after the run moved to another
 * frame or place: it gives back the slots of the native frame that the code
 * took (slots, 0 for none), asks where (jit_bl_enter, which makes no cell) and
 * jumps there, or goes to bare with 0 for the loop to look at the frame.  bare
 * is the exit that gives back nothing.  The slots go back before the call,
 * whose answer is written into the scratch slots at the stack pointer.
 */
void
vm_jit_bl_emit_enter(
	struct vm_jit_bl *bl,
	uint32_t slots,
	vm_masm_label bare)
{
	struct vm_masm_arg args[2];
	vm_masm_label stays;

	/* The run and the two scratch slots the answer is put in. */
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_RUN;
	args[0].value = 0;
	args[1].kind = VM_MASM_ARG_SCRATCH;
	args[1].reg = VM_MASM_RUN;
	args[1].value = 0;
	stays = vm_masm_label_new(&bl->masm);
	vm_masm_bind(&bl->masm, bl->enter);
	vm_masm_frame_drop(&bl->masm, slots);
	vm_jit_bl_helper_plain(bl, VM_JIT_C_ENTER, 2U, args);

	/* Code to go on in, or back to the loop (whose 0 status RET holds already, and is written again to say so). */
	vm_masm_branch_imm(&bl->masm, VM_MASM_EQ, VM_MASM_RET, 0, stays);
	vm_masm_enter_unit(&bl->masm);
	vm_masm_bind(&bl->masm, stays);
	vm_masm_mov_imm32(&bl->masm, VM_MASM_RET, 0);
	vm_masm_jump(&bl->masm, bare);
#if JSB_LEAF == 3
	/* A call's or a return's answer: the code to go on in, or a status, which is small. */
	if (slots == 0U) {
		stays = vm_masm_label_new(&bl->masm);
		vm_masm_bind(&bl->masm, bl->go);
		vm_masm_sari(&bl->masm, VM_MASM_T1, VM_MASM_RET, 12U);
		vm_masm_branch_imm(&bl->masm, VM_MASM_LES, VM_MASM_T1, 0, stays);
		vm_masm_enter_unit(&bl->masm);
		vm_masm_bind(&bl->masm, stays);
		vm_masm_branch32_imm(&bl->masm, VM_MASM_EQ, VM_MASM_RET, INTERPRETER_AGAIN, bl->enter);
		vm_masm_jump(&bl->masm, bare);
	}
#endif
}

/*
 * Writes one instruction's machine code and its entry of the map.  Returns
 * whether the code always goes elsewhere after it (nothing falls through to
 * what comes next).  An instruction its template does not write is run by its
 * own function, or is the step's where the stress of the tests chose it.
 */
static int
jit_bl_instruction(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	size_t start;
	size_t end;
	uint32_t marks;
	int stressed;
	int leaves;
	int ends;
	int result;

	/* Its head, which every instruction is entered at. */
	vm_masm_bind(&bl->masm, bl->heads[pc]);
	start = vm_masm_offset(&bl->masm);

#ifdef JSB_COUNT
	if (bl->words[pc] == VM_OP_GET_PROP || bl->words[pc] == VM_OP_PUT_PROP) {
		struct vm_inline_cache *cache = vm_code_cache(bl->code, pc);
		if (cache != NULL && cache->depth != 3U) {
			cache->reserved = (cache->tag != pc + 1U ? 1U : 2U + cache->depth) << 8;
			jsb_ic[3][(bl->words[pc] == VM_OP_PUT_PROP ? 8U : 0U) + (cache->reserved >> 8)]++;
		}
	}
#endif

	/* Its template, but where the stress wants an exit. */
	result = VM_JIT_BL_STEP;
	stressed = jit_bl_stressed(bl, pc);
	if (!stressed)
		result = vm_jit_bl_template(bl, pc, &bl->words[pc]);

	/* What was not written is the step's when the stress chose it. */
	leaves = 0;
	if (result == VM_JIT_BL_STEP)
		leaves = stressed;

	/* The step's: the code only leaves there.  Else its function's: called, and the code goes on. */
	marks = 0;
	if (leaves) {
		vm_jit_bl_set_pc(bl, pc);
		vm_masm_jump(&bl->masm, bl->exit_step);
		marks = VM_JIT_PC_STEP;
	} else if (result == VM_JIT_BL_STEP) {
		vm_jit_bl_step(bl, pc);
	}

	/* A template larger than the islands reckon with is wrong. */
	end = vm_masm_offset(&bl->masm);
	if (end - start > VM_JIT_BL_INSN_MAX)
		vm_masm_fail(&bl->masm, EINVAL);

	/* Where the dispatcher enters it. */
	bl->pcmap[pc] = ((uint32_t)start << VM_JIT_PC_SHIFT) | marks;

	/* What goes elsewhere: the step's instructions, a jump and an instruction whose function never goes on. */
	ends = jit_bl_ends(bl->words[pc]);
	if (leaves || ends || bl->words[pc] == VM_OP_JUMP)
		return 1;
	return 0;
}

/*
 * Calls the function of a number for the instruction at pc, with run->pc at
 * it, and goes where its status says: to jump (when it is a label) on
 * INTERPRETER_JUMP, out on any other than 0, else on; an instruction that
 * never goes on at the next leaves with whatever it reported.
 */
static void
jit_bl_helper_jump(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t index,
	uint32_t count,
	const struct vm_masm_arg *args,
	vm_masm_label jump)
{
	vm_masm_label exit_ret;
	int ends;

	/* The instruction's offset and the call. */
	vm_jit_bl_set_pc(bl, pc);
	vm_jit_bl_helper_plain(bl, index, count, args);

	/* A loop's end goes to its target, before any other status leaves. */
	if (jump != VM_MASM_NO_LABEL)
		vm_masm_branch32_imm(&bl->masm, VM_MASM_EQ, VM_MASM_RET, INTERPRETER_JUMP, jump);

	/* Out with what was reported: always for one that never goes on, else when it is not 0. */
	exit_ret = vm_jit_bl_exit_ret(bl);
	ends = jit_bl_ends(index);
	if (ends) {
		vm_masm_jump(&bl->masm, exit_ret);
		return;
	}
	vm_masm_branch32_imm(&bl->masm, VM_MASM_NE, VM_MASM_RET, 0, exit_ret);
}

/* Tells whether an instruction never goes on at the next one: its function pops the frame, throws or ends the run. */
static int
jit_bl_ends(
	uint32_t opcode)
{
	/* The returns, the throw and the suspensions (a number past the opcodes is a C function's, which goes on). */
	switch (opcode) {
	case VM_OP_RETURN:
	case VM_OP_THROW:
	case VM_OP_SUSPEND:
	case VM_OP_SUSPEND_RESULT:
	case VM_OP_AWAIT:
		return 1;
	default:
		break;
	}
	return 0;
}

/* Writes an instruction by the group of templates that has it: what the template did, or VM_JIT_BL_STEP when none has it (baseline.h). */
int
vm_jit_bl_template(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	int result;

	/* The groups. */
	switch (op[0]) {
	case VM_OP_NOP:
	case VM_OP_MOV:
	case VM_OP_LOAD_CONST:
	case VM_OP_LOAD_INT:
	case VM_OP_LOAD_EMPTY:
	case VM_OP_JUMP:
	case VM_OP_JUMP_IF_TRUE:
	case VM_OP_JUMP_IF_FALSE:
	case VM_OP_LOOP_HINT:
		result = vm_jit_bl_control(bl, pc, op);
		break;
	case VM_OP_ADD:
	case VM_OP_SUB:
	case VM_OP_MUL:
	case VM_OP_DIV:
	case VM_OP_MOD:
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
	case VM_OP_INC:
	case VM_OP_DEC:
	case VM_OP_TO_NUMBER:
	case VM_OP_TO_NUMERIC:
	case VM_OP_NEG:
	case VM_OP_BIT_NOT:
	case VM_OP_STRICT_EQ:
	case VM_OP_LOOSE_EQ:
	case VM_OP_NOT:
	case VM_OP_IS_NULLISH:
		result = vm_jit_bl_number(bl, pc, op);
		break;
#if JSB_LEAF == 3
	case VM_OP_CALL:
	case VM_OP_RETURN:
		result = jsb_go(bl, pc, op);
		break;
#endif
#ifdef JSB_LEAF
	case VM_OP_GET_PROP:
	case VM_OP_PUT_PROP:
#if JSB_LEAF >= 2
	case VM_OP_GET_GLOBAL:
	case VM_OP_GET_GLOBAL_TYPEOF:
#endif
		result = jsb_leaf(bl, pc, op);
		break;
#endif
	default:
		result = VM_JIT_BL_STEP;
		break;
	}

	/* What was done with it. */
	return result;
}

/* Tells whether the stress makes an instruction the step's: one in N, by its offset and the seed. */
static int
jit_bl_stressed(
	const struct vm_jit_bl *bl,
	uint32_t pc)
{
	uint32_t mixed;

	/* No stress. */
	if (bl->stress == 0U)
		return 0;

	/* The offset spread over 32 bits. */
	mixed = (pc * JIT_BL_STRESS_MULTIPLIER) ^ bl->stress_seed;
	if (mixed % bl->stress != 0U)
		return 0;

	/* One of the chosen. */
	return 1;
}

/*
 * Gives how far the end of the code is from the first branch that may go to
 * a cold path or the exit with RET not yet written (one of them waits).
 */
static uint64_t
jit_bl_distance(
	const struct vm_jit_bl *bl)
{
	uint64_t distance;
	uint32_t oldest;

	/* The oldest label is the farthest: the exit with RET's, or the first cold path's. */
	oldest = UINT32_MAX;
	if (bl->exit_ret != VM_MASM_NO_LABEL)
		oldest = bl->exit_ret_at;
	if (bl->slow_count != 0U && bl->slows[0].at < oldest)
		oldest = bl->slows[0].at;
	distance = (uint64_t)bl->masm.size - oldest;
	return distance;
}

/*
 * Writes an island before an instruction when the cold paths could be out of
 * their branches' reach after it.  The code before the island jumps over it.
 */
void
vm_jit_bl_force_island(
	struct vm_jit_bl *bl)
{
	uint64_t farthest;
	vm_masm_label over;

	/* Nothing waits. */
	if (bl->slow_count == 0U && bl->exit_ret == VM_MASM_NO_LABEL)
		return;

	/* Where the last cold path could end after the instruction (one more for the exit with RET). */
	farthest = jit_bl_distance(bl) + VM_JIT_BL_INSN_MAX + ((uint64_t)bl->slow_count + 1U) * VM_JIT_BL_SLOW_MAX;
	if (farthest <= bl->island_reach)
		return;

	/* The island, jumped over. */
	over = vm_masm_label_new(&bl->masm);
	vm_masm_jump(&bl->masm, over);
	vm_jit_bl_flush_slows(bl);
	vm_masm_bind(&bl->masm, over);
	bl->islands++;
}

/* Writes an island where nothing falls through to, when the cold paths are half their branches' reach away. */
static void
jit_bl_natural_island(
	struct vm_jit_bl *bl)
{
	uint64_t distance;

	/* Nothing waits. */
	if (bl->slow_count == 0U && bl->exit_ret == VM_MASM_NO_LABEL)
		return;

	/* They are near enough to wait for a later place. */
	distance = jit_bl_distance(bl);
	if (distance <= bl->island_reach / 2U)
		return;

	/* The island. */
	vm_jit_bl_flush_slows(bl);
	bl->islands++;
}

/*
 * Writes the exit with RET and the cold paths that wait.  One out of its
 * branches' reach fails the unit (E2BIG), whatever the machine.
 */
void
vm_jit_bl_flush_slows(
	struct vm_jit_bl *bl)
{
	struct vm_jit_bl_slow slow;
	vm_masm_label exit_ret;
	vm_masm_label other;
	size_t start;
	size_t end;
	uint32_t index;
	uint32_t next;

	/* Nothing waits. */
	if (bl->slow_count == 0U && bl->exit_ret == VM_MASM_NO_LABEL)
		return;

	/* The exit with RET first, so that the cold paths' calls go back to it. */
	exit_ret = vm_jit_bl_exit_ret(bl);
	if ((uint64_t)bl->masm.size - bl->exit_ret_at > bl->island_reach)
		vm_masm_fail(&bl->masm, E2BIG);
	vm_masm_bind(&bl->masm, exit_ret);
	start = vm_masm_offset(&bl->masm);

	/* A run moved to another frame or place goes on in its code, any other status leaves. */
	other = vm_masm_label_new(&bl->masm);
	vm_masm_branch32_imm(&bl->masm, VM_MASM_NE, VM_MASM_RET, INTERPRETER_AGAIN, other);
	vm_masm_jump(&bl->masm, bl->enter);
	vm_masm_bind(&bl->masm, other);
	vm_masm_jump(&bl->masm, bl->exit);

	/* The island reckons this as one cold path, so it is no larger than one. */
	end = vm_masm_offset(&bl->masm);
	if (end - start > VM_JIT_BL_SLOW_MAX)
		vm_masm_fail(&bl->masm, EINVAL);

	/* Each cold path in the order its template asked for it. */
	for (index = 0; index < bl->slow_count; index++) {
		slow = bl->slows[index];

		/* One kind of cold path is written here; any other fails the unit. */
		if (slow.kind != VM_JIT_BL_SLOW_STEP)
			vm_masm_fail(&bl->masm, EINVAL);

		if ((uint64_t)bl->masm.size - slow.at > bl->island_reach)
			vm_masm_fail(&bl->masm, E2BIG);
		vm_masm_bind(&bl->masm, slow.label);
		start = vm_masm_offset(&bl->masm);

		/* The function of the instruction runs it, and the code goes on at the next one. */
		vm_jit_bl_step(bl, slow.pc);
		next = slow.pc + 1U + vm_opcodes[bl->words[slow.pc]].operand_count;
		if (next < bl->word_count) {
			vm_masm_jump(&bl->masm, bl->heads[next]);
		} else {
			/* No unit runs off its end; one that did would end its run with an error. */
			vm_masm_mov_imm32(&bl->masm, VM_MASM_RET, EINVAL);
			vm_masm_jump(&bl->masm, bl->exit);
		}

		/* A cold path larger than the islands reckon with is wrong. */
		end = vm_masm_offset(&bl->masm);
		if (end - start > VM_JIT_BL_SLOW_MAX)
			vm_masm_fail(&bl->masm, EINVAL);
	}

	/* None waits now: the next branch to an exit with RET makes a label of its own. */
	bl->slow_count = 0;
	bl->exit_ret = VM_MASM_NO_LABEL;
}

/* Adds a cold path to be written later and gives its label (VM_MASM_NO_LABEL after a failure). */
static vm_masm_label
jit_bl_cold(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t kind)
{
	struct vm_jit_bl_slow *slows;
	struct vm_jit_bl_slow *slow;
	uint32_t capacity;
	vm_masm_label label;

	/* Its label; a failed assembler writes nothing more. */
	label = vm_masm_label_new(&bl->masm);
	if (label == VM_MASM_NO_LABEL)
		return VM_MASM_NO_LABEL;

	/* Grows the table when it is full (it has no more entries than the code has bytes, so the capacity does not wrap). */
	if (bl->slow_count == bl->slow_capacity) {
		capacity = bl->slow_capacity * 2U;
		if (capacity == 0U)
			capacity = JIT_BL_FIRST_SLOWS;
		slows = realloc(bl->slows, (size_t)capacity * sizeof(*slows));
		if (slows == NULL) {
			vm_masm_fail(&bl->masm, ENOMEM);
			return VM_MASM_NO_LABEL;
		}
		bl->slows = slows;
		bl->slow_capacity = capacity;
	}

	/* The cold path, from here on. */
	slow = &bl->slows[bl->slow_count];
	slow->label = label;
	slow->pc = pc;
	slow->kind = kind;
	slow->at = (uint32_t)vm_masm_offset(&bl->masm);
	bl->slow_count++;
	return label;
}

/* Compiles a unit (vm_jit_baseline_compile), counting the time it took when the heap is to measure it; the clock is not read otherwise. */
static int
jit_bl_compile_timed(
	struct vm_heap *heap,
	struct vm_code *code,
	unsigned char **bytes,
	size_t *size,
	struct vm_jit_baseline **baseline)
{
	uint64_t start_ns;
	uint64_t end_ns;
	int error;

	/* The time is not asked for. */
	if (heap->jit.config.time == 0U) {
		error = vm_jit_baseline_compile(heap, code, bytes, size, baseline);
		return error;
	}

	/* The compile between two readings of the clock. */
	start_ns = wb_os_monotonic_ns();
	error = vm_jit_baseline_compile(heap, code, bytes, size, baseline);
	end_ns = wb_os_monotonic_ns();

	/* The time, of a compile that failed too. */
	if (end_ns > start_ns)
		heap->jit.counts.bl_ns += end_ns - start_ns;
	return error;
}

/*
 * Compiles a unit and puts its machine code in the region.  Returns 1 with
 * the unit's state set, or 0 with the unit's budget set to when it is looked
 * at again (retry, or never).
 */
static int
jit_bl_install(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	int32_t retry)
{
	struct vm_jit_baseline *baseline;
	struct vm_jit_heap *jit;
	struct vm_jit_calls calls;
	uint64_t addresses[VM_JIT_C_COUNT];
	unsigned char *bytes;
	void *place;
	size_t size;
	uint32_t number;
	int may;
	int error;

	/* The region takes no code now: later, or never when the compilers are off. */
	jit = &heap->jit;
	may = vm_jit_may_place(heap);
	if (!may) {
		code->jit_budget = retry;
		if (jit->mode == VM_JIT_MODE_OFF)
			code->jit_budget = INT32_MAX;
		return 0;
	}

	/* The region, before the compile: the calls' forms are chosen by where it is. */
	error = vm_jit_prepare(heap);
	if (error != 0) {
		jit_bl_unplaced(heap, code, state, retry, error);
		return 0;
	}

	/* The unit's type feedback, made the first time it is compiled to record it; without the memory for it the code records nothing. */
	if (jit->mode == VM_JIT_MODE_OPT && state->feedback == NULL)
		state->feedback = vm_jit_feedback_new(code);

	/* The machine code: no memory for it now is tried again later and later, any other error is the unit's. */
	error = jit_bl_compile_timed(heap, code, &bytes, &size, &baseline);
	if (error == ENOMEM) {
		jit->counts.bl_retry++;
		code->jit_budget = jit_bl_shortage(state, retry);
		return 0;
	}
	if (error != 0) {
		jit_bl_refuse(heap, code, state);
		return 0;
	}

	/* The functions the code calls, and where it was compiled to be. */
	for (number = 0; number < VM_JIT_C_COUNT; number++)
		addresses[number] = vm_jit_bl_callee(number);
	calls.sites = baseline->sites;
	calls.site_count = baseline->site_count;
	calls.addresses = addresses;
	calls.address_count = VM_JIT_C_COUNT;
	calls.far_call = 0;
	if (jit->config.call_far != 0U)
		calls.far_call = 1;

	/* Its place in the region, with the calls linked to it. */
	error = vm_jit_place(heap, bytes, size, JIT_BL_ALIGN, &calls, baseline->unwind, &place);
	free(bytes);
	free(baseline->sites);
	baseline->sites = NULL;
	baseline->site_count = 0;
	if (error != 0) {
		vm_jit_baseline_free(baseline);
		jit_bl_unplaced(heap, code, state, retry, error);
		return 0;
	}

	/* What runs the code. */
	baseline->code = place;
	baseline->entry = (vm_jit_entry)wb_os_code_entry(place);

	/* The unit's state, of the region's generation (what is left of an old one goes). */
	vm_jit_baseline_free(state->baseline);
	state->baseline = baseline;
#if JSB_LEAF == 3
	state->ready = 0;
	state->ready_call = 0;
#endif
	state->tier = VM_JIT_TIER_BASELINE;
	state->generation = jit->region.generation;
	state->code_bytes = size;
	state->flags &= ~VM_JIT_DROPPED;
	state->shortages = 0;

	/* What the tools see of it, when they ask. */
	vm_jit_observe_placed(heap, code, baseline);

	/* One more unit with machine code. */
	jit->counts.baseline++;
	jit->counts.bl_words += code->word_count;
	jit->counts.bl_bytes += size;
	jit->counts.call_near += calls.site_count;
	jit->counts.call_far += baseline->far_calls;
	return 1;
}

/* Says when a unit whose code got no place in the region is compiled again, by the error that said so. */
static void
jit_bl_unplaced(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	int32_t retry,
	int error)
{
	/* The region failed for good and the compilers are off. */
	if (heap->jit.mode == VM_JIT_MODE_OFF) {
		code->jit_budget = INT32_MAX;
		return;
	}

	/* Code no region of the limit takes. */
	if (error == EFBIG || error == EINVAL) {
		jit_bl_refuse(heap, code, state);
		return;
	}

	/* A shortage of the program's own memory, which blocked nothing: waited out as a compile's, longer each time. */
	if (error == ENOMEM && heap->jit.region.blocked == 0) {
		heap->jit.counts.bl_retry++;
		code->jit_budget = jit_bl_shortage(state, retry);
		return;
	}

	/* A full or a blocked region: tried again later. */
	heap->jit.counts.bl_retry++;
	code->jit_budget = retry;
}

/*
 * Counts a compile of a unit that had no memory, and gives the unit's budget
 * until the next: retry, doubled for each shortage in a row before (a large
 * unit's compile takes long to find that the memory is short).
 */
static int32_t
jit_bl_shortage(
	struct vm_jit_code *state,
	int32_t retry)
{
	int64_t budget;

	/* The wait of the shortages so far, at most a budget that still runs out. */
	budget = (int64_t)retry << state->shortages;
	if (budget >= INT32_MAX)
		budget = INT32_MAX - 1;

	/* One more; the wait stops growing at the maximum. */
	if (state->shortages < JIT_BL_SHORTAGE_MAX)
		state->shortages++;
	return (int32_t)budget;
}

/* Marks a unit the compiler does not take: it is never compiled nor looked at again. */
static void
jit_bl_refuse(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state)
{
	/* The mark, the count and a budget out of reach. */
	state->flags |= VM_JIT_BASELINE_FAILED;
	heap->jit.counts.bl_fail++;
	heap->jit.counts.dirty = 1;
	code->jit_budget = INT32_MAX;
}

/*
 * Goes on with a unit whose machine code is in the region: what
 * vm_jit_baseline_hot returns.
 *
 * Code not yet sealed is looked at again after one call's budget.  Sealed
 * code is not looked at again in mode 1; in mode 2 the unit's versions count
 * on from here (vm_jit_opt_hot).  A loop goes on in the code whether it is
 * new or was sealed while the interpreter ran the loop.
 */
static int
jit_bl_installed(
	struct vm_heap *heap,
	struct vm_code *code,
	struct vm_jit_code *state,
	unsigned why,
	uint32_t pc)
{
	const struct vm_jit_baseline *baseline;
	struct vm_jit_heap *jit;
	int sealed;
	int rows;

	/* Whether the code may run; a loop that waits for it has the whole region sealed. */
	jit = &heap->jit;
	baseline = state->baseline;
	sealed = vm_jit_region_sealed(&jit->region, baseline->code, baseline->size);
	if (!sealed && why == VM_JIT_HOT_LOOP) {
		(void)vm_jit_seal(heap, 1);
		sealed = vm_jit_region_sealed(&jit->region, baseline->code, baseline->size);
	}

	/* Not yet: the interpreter runs on, and looks again after one call's budget. */
	if (!sealed) {
		code->jit_budget = jit->call_weight;
		return VM_JIT_HOT_GO_ON;
	}

	/* In mode 2 the unit's versions go on from here; in mode 1 the unit is as high as it goes. */
	if (jit->mode == VM_JIT_MODE_OPT)
		vm_jit_opt_hot(heap, code, state, why, pc);
	else
		code->jit_budget = INT32_MAX;
	if (why != VM_JIT_HOT_LOOP)
		return VM_JIT_HOT_GO_ON;

	/*
	 * The loop's head goes on in the machine code.  A unit with no row of
	 * versions moves into the machine code for the first time (a unit with
	 * rows did before, and goes on in it at each hot).
	 */
	rows = state->versions != NULL && state->versions->count != 0U;
	if (!rows) {
		jit->counts.osr++;
		jit->counts.dirty = 1;
	}
	return VM_JIT_HOT_REDISPATCH;
}

#else

/* Compiles nothing: there is no macro assembler for this machine. */
int
vm_jit_baseline_compile(
	struct vm_heap *heap,
	struct vm_code *code,
	unsigned char **bytes,
	size_t *size,
	struct vm_jit_baseline **baseline)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(code);

	/* No code. */
	*bytes = NULL;
	*size = 0;
	*baseline = NULL;
	return ENOTSUP;
}

/* Takes no unit: its budget goes out of reach, and it is given no state. */
int
vm_jit_baseline_hot(
	struct vm_realm *realm,
	struct vm_code *code,
	unsigned why,
	uint32_t pc)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(why);
	UNUSED_PARAMETER(pc);

	/* Never looked at again. */
	code->jit_budget = INT32_MAX;
	return VM_JIT_HOT_GO_ON;
}

/* Runs nothing: the interpreter runs every frame. */
PORTABLE_NO_SANITIZE_FUNCTION
int
vm_jit_run(
	struct interpreter *run,
	int *status)
{
	UNUSED_PARAMETER(run);
	UNUSED_PARAMETER(status);

	/* No machine code. */
	return 0;
}

#endif

/*
 * Links the head of the loop at pc of a unit's baseline code to a version
 * of the optimizing compiler, or unlinks it with NULL: the head reads its
 * entry of the constant table each time round.  A unit with no baseline code
 * or no head of that kind at pc is left alone.
 */
void
vm_jit_baseline_link(
	struct vm_jit_baseline *baseline,
	uint32_t pc,
	const struct vm_jit_opt *version)
{
	uint32_t index;

	/* A unit whose baseline code is gone has no head to write. */
	if (baseline == NULL)
		return;

	/* The head's entry of the table, the one at pc. */
	for (index = 0; index < baseline->loop_count; index++) {
		if (baseline->loops[index].pc == pc) {
			baseline->consts[baseline->loops[index].index] = (uint64_t)(uintptr_t)version;
			return;
		}
	}
}

/*
 * Frees what runs a unit's baseline machine code (NULL for none).  The code
 * itself stays in the region, which gives its bytes back whole.
 */
void
vm_jit_baseline_free(
	struct vm_jit_baseline *baseline)
{
	/* Nothing was made. */
	if (baseline == NULL)
		return;

	/* The map, the constant table, the loops' heads and the calls, then the record. */
	free(baseline->pcmap);
	free(baseline->consts);
	free(baseline->loops);
	free(baseline->sites);
	free(baseline);
}

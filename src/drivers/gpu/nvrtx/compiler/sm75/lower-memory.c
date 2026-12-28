/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lowering of the storage buffer and shared memory accesses, their
 * atomics, the workgroup barriers and memory fences, and the start of a
 * program with shared memory (see lower.h).
 */

#include "drivers/gpu/nvrtx/compiler/sm75/lower.h"

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

/* The unit shared memory is given out in, in bytes (compute-launch.c), and a word of it. */
#define NVRTX_SM75_SHARED_UNIT		256U
#define NVRTX_SM75_SHARED_WORD		4U

/* The instructions that make shared memory zero before the barrier, and the branch back from the last to a pass's first (the third). */
#define NVRTX_SM75_CLEAR_COUNT		8U
#define NVRTX_SM75_CLEAR_BACK		(-6)

/*
 * The predicates of the storage accesses' ranges, P1 to P5: an access takes
 * one by its place in the program, so that accesses near each other seldom
 * wait for one another's.  P0 is the comparisons'.
 */
#define NVRTX_SM75_INSIDE_FIRST		1U
#define NVRTX_SM75_INSIDE_COUNT		5U

/* The kind of each instruction that makes shared memory zero, in order; fixed for the program's life. */
static const int nvrtx_sm75_clear_kinds[NVRTX_SM75_CLEAR_COUNT] = {
	NVRTX_SM75_FIXED,
	NVRTX_SM75_FIXED,
	NVRTX_SM75_FIXED_PREDICATE,
	NVRTX_SM75_VARIABLE_STORE,
	NVRTX_SM75_FIXED,
	NVRTX_SM75_FIXED,
	NVRTX_SM75_FIXED_PREDICATE,
	NVRTX_SM75_CONTROL
};

static int nvrtx_sm75_storage_inside(struct nvrtx_sm75_lowering *lowering, uint32_t slot, uint32_t offset, const uint32_t *condition, uint32_t dst, uint32_t *inside);
static int nvrtx_sm75_storage_address(struct nvrtx_sm75_lowering *lowering, uint32_t slot, uint32_t offset, uint32_t *address);

/*
 * Lowers a storage buffer access: the buffer's address from the root
 * constant buffer plus the byte offset, then a global load or store where the
 * word is inside the buffer (and the access's predicate holds): a load
 * outside gives zero, a store is dropped; or the buffer's size.
 */
int
nvrtx_sm75_lower_storage(
	struct nvrtx_sm75_lowering *lowering,
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t dst)
{
	struct nvrtx_sm75_word word;
	struct nvrtx_sm75_src size;
	const uint32_t *condition;
	uint32_t slot;
	uint32_t address;
	uint32_t guard;
	int error;

	/* The access names a storage buffer of the list. */
	if (instruction->location >= lowering->ir->uniform_count || lowering->ir->uniforms[instruction->location].kind != DRV_GPU_IR_UNIFORM_STORAGE) {
		error = nvrtx_sm75_refuse(lowering, EINVAL, "a storage access names no storage buffer");
		return error;
	}

	/* The buffer's entry of the storage table. */
	slot = lowering->slot[instruction->location];

	/* The size is a word of the buffer's entry. */
	if (instruction->op == DRV_GPU_IR_STORAGE_SIZE) {
		size = nvrtx_sm75_cb(NVRTX_SM75_CB_ROOT, NVRTX_SM75_CB_STORAGE + slot * NVRTX_SM75_CB_STORAGE_ENTRY + NVRTX_SM75_CB_STORAGE_SIZE);
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_mov(&word, dst, &size);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
		if (error != 0)
			return error;

		/* Succeeded: the size is in dst. */
		return 0;
	}

	/* The address of the word. */
	error = nvrtx_sm75_storage_address(lowering, slot, lowering->reg[instruction->src[0]], &address);
	if (error != 0)
		return error;

	/* The predicate of a predicated access, and where the word is inside the buffer. */
	condition = NULL;
	if (instruction->component != 0U) {
		condition = &instruction->src[1];
		if (instruction->op == DRV_GPU_IR_STORE_STORAGE)
			condition = &instruction->src[2];
	}
	error = nvrtx_sm75_storage_inside(lowering, slot, lowering->reg[instruction->src[0]], condition, dst, &guard);

	/* The load or the store, guarded. */
	if (error == 0) {
		nvrtx_sm75_begin(&word);
		if (instruction->op == DRV_GPU_IR_LOAD_STORAGE) {
			nvrtx_sm75_ldg(&word, dst, address);
		} else {
			nvrtx_sm75_stg(&word, address, lowering->reg[instruction->src[1]]);
		}

		/* Only inside the buffer. */
		nvrtx_sm75_guard(&word, guard, 0);

		/* A load writes a result; a store only reads its sources. */
		if (instruction->op == DRV_GPU_IR_LOAD_STORAGE) {
			error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);
		} else {
			error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_STORE);
		}
	}

	/* The address pair goes back. */
	nvrtx_sm75_give(lowering, address);
	nvrtx_sm75_give(lowering, address + 1U);

	/* Reports an emission past the code's room. */
	if (error != 0)
		return error;

	/* Succeeded: the access is made. */
	return 0;
}

/*
 * Lowers a load of a word of a uniform buffer read through the storage
 * table: the buffer's address (LDC.64 from its entry), then LDG at the
 * word's constant offset; a word outside the buffer is zero.
 */
int
nvrtx_sm75_lower_uniform_load(
	struct nvrtx_sm75_lowering *lowering,
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t dst)
{
	struct nvrtx_sm75_word word;
	struct nvrtx_sm75_src offset;
	uint32_t slot;
	uint32_t base;
	uint32_t inside;
	int error;

	/* The buffer's entry of the storage table. */
	slot = lowering->slot[instruction->location] & ~NVRTX_SM75_SLOT_TABLE;

	/* The pair the buffer's address is loaded into. */
	error = nvrtx_sm75_take_pair(lowering, &base);
	if (error != 0)
		return error;

	/* Whether the word is inside the buffer, its offset in the pair for the comparison. */
	offset = nvrtx_sm75_imm(instruction->immediate);
	nvrtx_sm75_begin(&word);
	nvrtx_sm75_mov(&word, base, &offset);
	error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
	if (error == 0)
		error = nvrtx_sm75_storage_inside(lowering, slot, base, NULL, dst, &inside);

	/* The address from the entry. */
	if (error == 0) {
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_ldc(&word, base, NVRTX_SM75_CB_ROOT, NVRTX_SM75_CB_STORAGE + slot * NVRTX_SM75_CB_STORAGE_ENTRY, 1);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);
	}

	/* The word at its offset from it. */
	if (error == 0) {
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_ldg(&word, dst, base);
		nvrtx_sm75_set(&word, NVRTX_SM75_MEM_OFFSET_LOW, NVRTX_SM75_MEM_OFFSET_BITS, instruction->immediate);
		nvrtx_sm75_guard(&word, inside, 0);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);
	}

	/* The address pair goes back. */
	nvrtx_sm75_give(lowering, base);
	nvrtx_sm75_give(lowering, base + 1U);
	if (error != 0)
		return error;

	/* Succeeded: the word is in dst. */
	return 0;
}

/*
 * Lowers an atomic on a storage buffer word (its address from the table)
 * or on a shared memory word (its offset), returning the old value; a
 * subtraction adds the negated value, a compare and exchange writes src[1]
 * where the word equals src[2].  A predicated one runs under its predicate;
 * one outside its storage buffer writes nothing and returns zero.
 */
int
nvrtx_sm75_lower_atomic(
	struct nvrtx_sm75_lowering *lowering,
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t dst)
{
	struct nvrtx_sm75_word word;
	struct nvrtx_sm75_src a;
	struct nvrtx_sm75_src zero;
	uint32_t address;
	uint32_t data;
	uint32_t negated;
	uint32_t operation;
	uint32_t guard;
	const uint32_t *condition;
	int is_signed;
	int shared;
	int error;

	/* The operation and its type. */
	is_signed = 0;
	switch (instruction->immediate) {
	case DRV_GPU_IR_ATOMIC_ADD:
	case DRV_GPU_IR_ATOMIC_SUB:
		operation = NVRTX_SM75_ATOM_ADD;
		break;
	case DRV_GPU_IR_ATOMIC_AND:
		operation = NVRTX_SM75_ATOM_AND;
		break;
	case DRV_GPU_IR_ATOMIC_OR:
		operation = NVRTX_SM75_ATOM_OR;
		break;
	case DRV_GPU_IR_ATOMIC_XOR:
		operation = NVRTX_SM75_ATOM_XOR;
		break;
	case DRV_GPU_IR_ATOMIC_XCHG:
	case DRV_GPU_IR_ATOMIC_CMPXCHG:
		operation = NVRTX_SM75_ATOM_EXCH;
		break;
	case DRV_GPU_IR_ATOMIC_SMIN:
		operation = NVRTX_SM75_ATOM_MIN;
		is_signed = 1;
		break;
	case DRV_GPU_IR_ATOMIC_SMAX:
		operation = NVRTX_SM75_ATOM_MAX;
		is_signed = 1;
		break;
	case DRV_GPU_IR_ATOMIC_UMIN:
		operation = NVRTX_SM75_ATOM_MIN;
		break;
	case DRV_GPU_IR_ATOMIC_UMAX:
		operation = NVRTX_SM75_ATOM_MAX;
		break;
	default:
		error = nvrtx_sm75_refuse(lowering, EINVAL, "an atomic operation the IR does not define");
		return error;
	}

	/* Where the word is: shared memory by its offset, or a storage buffer's word by its address. */
	shared = 0;
	if (instruction->location == DRV_GPU_IR_LOCATION_SHARED)
		shared = 1;
	address = lowering->reg[instruction->src[0]];
	if (shared == 0) {
		if (instruction->location >= lowering->ir->uniform_count || lowering->ir->uniforms[instruction->location].kind != DRV_GPU_IR_UNIFORM_STORAGE) {
			error = nvrtx_sm75_refuse(lowering, EINVAL, "an atomic names no storage buffer");
			return error;
		}

		/* The word's address. */
		error = nvrtx_sm75_storage_address(lowering, lowering->slot[instruction->location], address, &address);
		if (error != 0)
			return error;
	}

	/* A subtraction adds the negated value. */
	data = lowering->reg[instruction->src[1]];
	negated = NVRTX_SM75_RZ;
	error = 0;
	if (instruction->immediate == DRV_GPU_IR_ATOMIC_SUB) {
		error = nvrtx_sm75_take(lowering, &negated);
		if (error == 0) {
			a = nvrtx_sm75_reg(data);
			a.neg = 1;
			zero = nvrtx_sm75_reg(NVRTX_SM75_RZ);
			nvrtx_sm75_begin(&word);
			nvrtx_sm75_iadd3(&word, negated, &a, &zero, &zero);
			error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
			data = negated;
		}
	}

	/* The predicate, which follows the values. */
	condition = NULL;
	if (instruction->component == DRV_GPU_IR_ATOMIC_PREDICATED) {
		condition = &instruction->src[2];
		if (instruction->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
			condition = &instruction->src[3];
	}

	/* A storage buffer's word is also inside the buffer; P0 from the predicate for shared memory. */
	guard = NVRTX_SM75_PT;
	if (error == 0 && shared == 0) {
		error = nvrtx_sm75_storage_inside(lowering, lowering->slot[instruction->location], lowering->reg[instruction->src[0]], condition, dst, &guard);
	} else if (error == 0 && condition != NULL) {
		error = nvrtx_sm75_predicate(lowering, *condition);
		guard = NVRTX_SM75_P0;
	}

	/* The atomic. */
	if (error == 0) {
		nvrtx_sm75_begin(&word);
		if (instruction->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG) {
			nvrtx_sm75_atomic_cas(&word, shared, dst, address, lowering->reg[instruction->src[2]], data);
		} else {
			nvrtx_sm75_atomic(&word, shared, dst, address, data, operation, is_signed);
		}

		/* Appends the atomic, guarded. */
		nvrtx_sm75_guard(&word, guard, 0);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);
	}

	/* The temporaries go back. */
	if (negated != NVRTX_SM75_RZ)
		nvrtx_sm75_give(lowering, negated);
	if (shared == 0) {
		nvrtx_sm75_give(lowering, address);
		nvrtx_sm75_give(lowering, address + 1U);
	}

	/* Reports an emission past the code's room. */
	if (error != 0)
		return error;

	/* Succeeded: the old value is in dst. */
	return 0;
}

/*
 * Lowers a load or a store of a shared memory word, under P0 when predicated.
 */
int
nvrtx_sm75_lower_shared(
	struct nvrtx_sm75_lowering *lowering,
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t dst)
{
	struct nvrtx_sm75_word word;
	uint32_t predicate;
	uint32_t offset;
	int error;

	/* The word's offset in shared memory. */
	offset = lowering->reg[instruction->src[0]];

	/* P0 from the predicate of a predicated access. */
	if (instruction->component != 0U) {
		predicate = instruction->src[1];
		if (instruction->op == DRV_GPU_IR_STORE_SHARED)
			predicate = instruction->src[2];
		error = nvrtx_sm75_predicate(lowering, predicate);
		if (error != 0)
			return error;
	}

	/* The load or the store. */
	nvrtx_sm75_begin(&word);
	if (instruction->op == DRV_GPU_IR_LOAD_SHARED) {
		nvrtx_sm75_lds(&word, dst, offset);
	} else {
		nvrtx_sm75_sts(&word, offset, lowering->reg[instruction->src[1]]);
	}

	/* A predicated one runs under P0. */
	if (instruction->component != 0U)
		nvrtx_sm75_guard(&word, NVRTX_SM75_P0, 0);

	/* A load writes a result; a store only reads its sources. */
	if (instruction->op == DRV_GPU_IR_LOAD_SHARED) {
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);
	} else {
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_STORE);
	}

	/* Reports an emission past the code's room. */
	if (error != 0)
		return error;

	/* Succeeded: the access is made. */
	return 0;
}

/*
 * Starts a compute program that has shared memory with all of it zero, so
 * that a word the program did not write reads as zero.  The invocations
 * share the words out: each stores the word of its linear index and, a
 * workgroup's words further on each pass, the words after it; then the
 * workgroup meets at a barrier.  Every invocation makes the same number of
 * passes, so the threads of a warp never part.  The memory is rounded up to
 * the unit it is given out in.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/compiler/nir/nir_lower_variable_initializers.c
 * (nir_zero_initialize_shared_memory: the words shared out by the local
 * invocation index, then a workgroup barrier).
 */
int
nvrtx_sm75_clear_shared(
	struct nvrtx_sm75_lowering *lowering)
{
	const struct drv_gpu_shader_ir *ir;
	struct drv_gpu_shader_ir_inst part;
	struct nvrtx_sm75_word code[NVRTX_SM75_CLEAR_COUNT];
	struct nvrtx_sm75_src zero;
	struct nvrtx_sm75_src bytes;
	struct nvrtx_sm75_src stride;
	struct nvrtx_sm75_src scale;
	struct nvrtx_sm75_src at;
	struct nvrtx_sm75_src first;
	uint32_t offset;
	uint32_t base;
	uint32_t index;
	int error;

	/* Only a compute program has shared memory. */
	ir = lowering->ir;
	if (ir->stage != DRV_GPU_STAGE_COMPUTE || ir->shared_bytes == 0U)
		return 0;

	/* The register of the invocation's word. */
	error = nvrtx_sm75_take(lowering, &offset);
	if (error != 0)
		return error;

	/* The register of the pass's first word. */
	error = nvrtx_sm75_take(lowering, &base);
	if (error != 0)
		return error;

	/* The invocation's linear index. */
	kern_memset(&part, 0, sizeof(part));
	part.op = DRV_GPU_IR_LOAD_SYSTEM;
	part.component = DRV_GPU_IR_SYSTEM_LOCAL_INDEX;
	error = nvrtx_sm75_lower(lowering, &part, offset);
	if (error != 0)
		return error;

	/* The operands: the memory in whole units, and the bytes one pass of the workgroup covers. */
	lowering->binary->shared_bytes = (ir->shared_bytes + NVRTX_SM75_SHARED_UNIT - 1U) & ~(NVRTX_SM75_SHARED_UNIT - 1U);
	zero = nvrtx_sm75_reg(NVRTX_SM75_RZ);
	bytes = nvrtx_sm75_imm(lowering->binary->shared_bytes);
	stride = nvrtx_sm75_imm(ir->local_size[0] * ir->local_size[1] * ir->local_size[2] * NVRTX_SM75_SHARED_WORD);
	scale = nvrtx_sm75_imm(NVRTX_SM75_SHARED_WORD);
	at = nvrtx_sm75_reg(offset);
	first = nvrtx_sm75_reg(base);

	/* Starts the instructions, each of them empty. */
	for (index = 0U; index < NVRTX_SM75_CLEAR_COUNT; index++)
		nvrtx_sm75_begin(&code[index]);

	/* The offsets of the invocation's and the pass's first words. */
	nvrtx_sm75_imad(&code[0], offset, &at, &scale, &zero, 0);
	nvrtx_sm75_mov(&code[1], base, &zero);

	/* A pass: the word stored where it is inside the memory. */
	nvrtx_sm75_isetp(&code[2], NVRTX_SM75_P0, NVRTX_SM75_ICMP_LT, 0, &at, &bytes);
	nvrtx_sm75_sts(&code[3], offset, NVRTX_SM75_RZ);
	nvrtx_sm75_guard(&code[3], NVRTX_SM75_P0, 0);

	/* Both offsets moved on by the workgroup's words. */
	nvrtx_sm75_iadd3(&code[4], offset, &at, &stride, &zero);
	nvrtx_sm75_iadd3(&code[5], base, &first, &stride, &zero);

	/* Back to the pass's first instruction while words are left. */
	nvrtx_sm75_isetp(&code[6], NVRTX_SM75_P0, NVRTX_SM75_ICMP_LT, 0, &first, &bytes);
	nvrtx_sm75_bra(&code[7], NVRTX_SM75_CLEAR_BACK);
	nvrtx_sm75_bra_if(&code[7], NVRTX_SM75_P0, 0);

	/* They go into the code in order. */
	for (index = 0U; index < NVRTX_SM75_CLEAR_COUNT; index++) {
		error = nvrtx_sm75_emit(lowering, &code[index], nvrtx_sm75_clear_kinds[index]);
		if (error != 0)
			return error;
	}

	/* No invocation goes on before every word is zero. */
	part.op = DRV_GPU_IR_BARRIER;
	part.immediate = DRV_GPU_IR_FENCE_SHARED;
	error = nvrtx_sm75_lower_sync(lowering, &part);
	if (error != 0)
		return error;

	/* The program waits at a barrier even when it names none of its own. */
	lowering->binary->barrier_count = 1U;

	/* Succeeded: the registers go back to the program. */
	nvrtx_sm75_give(lowering, offset);
	nvrtx_sm75_give(lowering, base);
	return 0;
}

/*
 * Lowers a workgroup barrier (after the memory barrier of global memory it
 * names; BAR.SYNC itself orders the workgroup's shared memory) and a memory
 * fence (MEMBAR at the GPU's scope for global memory, the workgroup's
 * otherwise).  Each is followed by a NOP of two cycles.
 *
 * Value referenced: the SM75 code the SASS compiler emits (a NOP of two
 * cycles after an instruction with an execution latency), and Mesa 25.3.6
 * src/nouveau/compiler/nak/calc_instr_deps.rs (calc_delays: the NOP with a
 * delay of 2 after an instruction whose execution latency is above 1) and
 * src/nouveau/compiler/nak/sm70.rs (ShaderModel70::exec_latency: BAR and
 * MEMBAR).
 *
 * Procedure referenced: Mesa 25.3.6 src/nouveau/compiler/nak/from_nir.rs
 * (ShaderFromNir::parse_intrinsic, nir_intrinsic_barrier: the MEMBAR's
 * scope, the GPU's for global memory and the workgroup's otherwise).
 */
int
nvrtx_sm75_lower_sync(
	struct nvrtx_sm75_lowering *lowering,
	const struct drv_gpu_shader_ir_inst *instruction)
{
	struct nvrtx_sm75_word word;
	uint32_t scope;
	int membar;
	int error;

	/* Whether a MEMBAR comes, and its scope. */
	scope = NVRTX_SM75_MEMBAR_CTA;
	if ((instruction->immediate & DRV_GPU_IR_FENCE_GLOBAL) != 0U)
		scope = NVRTX_SM75_MEMBAR_GPU;
	membar = 1;
	if (instruction->op == DRV_GPU_IR_BARRIER && scope != NVRTX_SM75_MEMBAR_GPU)
		membar = 0;

	/* The MEMBAR and its NOP. */
	if (membar != 0) {
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_membar(&word, scope);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_SYNC);
		if (error != 0)
			return error;

		/* The NOP of two cycles after it. */
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_nop(&word);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
		if (error != 0)
			return error;
	}

	/* A fence is only the MEMBAR. */
	if (instruction->op == DRV_GPU_IR_FENCE)
		return 0;

	/* The barrier and its NOP. */
	nvrtx_sm75_begin(&word);
	nvrtx_sm75_bar(&word);
	error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_SYNC);
	if (error != 0)
		return error;

	/* The NOP of two cycles after it. */
	nvrtx_sm75_begin(&word);
	nvrtx_sm75_nop(&word);
	error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
	if (error != 0)
		return error;

	/* Succeeded: the workgroup has met. */
	return 0;
}

/*
 * Sets the predicate an access of a word of the storage table's buffer runs
 * under (*inside): the access's own condition (a Boolean value, NULL for
 * none), and the word's byte offset (a register) below the buffer's size.
 * Both are whole words, so a word that starts below the size ends by it.
 * The access's result dst (RZ for none) is made zero for a word outside; where
 * the condition does not hold it is left as it was.
 */
static int
nvrtx_sm75_storage_inside(
	struct nvrtx_sm75_lowering *lowering,
	uint32_t slot,
	uint32_t offset,
	const uint32_t *condition,
	uint32_t dst,
	uint32_t *inside)
{
	struct nvrtx_sm75_word word;
	struct nvrtx_sm75_src a;
	struct nvrtx_sm75_src b;
	struct nvrtx_sm75_src zero;
	uint32_t guard;
	int error;

	/* The access's predicate, first from its condition. */
	*inside = NVRTX_SM75_INSIDE_FIRST + lowering->index % NVRTX_SM75_INSIDE_COUNT;
	zero = nvrtx_sm75_reg(NVRTX_SM75_RZ);
	guard = NVRTX_SM75_PT;
	if (condition != NULL) {
		a = nvrtx_sm75_value(lowering, *condition);
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_isetp(&word, *inside, NVRTX_SM75_ICMP_NE, 0, &a, &zero);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED_PREDICATE);
		if (error != 0)
			return error;
		guard = *inside;
	}

	/* The result of a word outside, which a load or an atomic inside replaces. */
	if (dst != NVRTX_SM75_RZ) {
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_mov(&word, dst, &zero);
		nvrtx_sm75_guard(&word, guard, 0);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
		if (error != 0)
			return error;
	}

	/* The offset below the size; where the condition does not hold the predicate stays false. */
	a = nvrtx_sm75_reg(offset);
	b = nvrtx_sm75_cb(NVRTX_SM75_CB_ROOT, NVRTX_SM75_CB_STORAGE + slot * NVRTX_SM75_CB_STORAGE_ENTRY + NVRTX_SM75_CB_STORAGE_SIZE);
	nvrtx_sm75_begin(&word);
	nvrtx_sm75_isetp(&word, *inside, NVRTX_SM75_ICMP_LT, 0, &a, &b);
	nvrtx_sm75_guard(&word, guard, 0);
	error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED_PREDICATE);
	if (error != 0)
		return error;

	/* Succeeded: the predicate says whether the access is made. */
	return 0;
}

/*
 * Computes a storage word's address into a new register pair: the
 * buffer's 64-bit address (LDC.64 from the table) plus the 32-bit byte
 * offset (IMAD.WIDE.U32 offset * 1 + address).
 */
static int
nvrtx_sm75_storage_address(
	struct nvrtx_sm75_lowering *lowering,
	uint32_t slot,
	uint32_t offset,
	uint32_t *address)
{
	struct nvrtx_sm75_word word;
	struct nvrtx_sm75_src a;
	struct nvrtx_sm75_src one;
	struct nvrtx_sm75_src base_pair;
	uint32_t base;
	int error;

	/* The pair the buffer's address is loaded into. */
	error = nvrtx_sm75_take_pair(lowering, &base);
	if (error != 0)
		return error;

	/* The pair the word's address goes into. */
	error = nvrtx_sm75_take_pair(lowering, address);
	if (error != 0) {
		nvrtx_sm75_give(lowering, base);
		nvrtx_sm75_give(lowering, base + 1U);
		return error;
	}

	/* The buffer's address from its entry. */
	nvrtx_sm75_begin(&word);
	nvrtx_sm75_ldc(&word, base, NVRTX_SM75_CB_ROOT, NVRTX_SM75_CB_STORAGE + slot * NVRTX_SM75_CB_STORAGE_ENTRY, 1);
	error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_VARIABLE_WRITE);

	/* The address plus the offset. */
	if (error == 0) {
		a = nvrtx_sm75_reg(offset);
		one = nvrtx_sm75_imm(1U);
		base_pair = nvrtx_sm75_reg(base);
		nvrtx_sm75_begin(&word);
		nvrtx_sm75_imad_wide(&word, *address, &a, &one, &base_pair);
		error = nvrtx_sm75_emit(lowering, &word, NVRTX_SM75_FIXED);
	}

	/* The buffer's address is no longer needed. */
	nvrtx_sm75_give(lowering, base);
	nvrtx_sm75_give(lowering, base + 1U);

	/* An emission past the code's room gives the word's pair back too. */
	if (error != 0) {
		nvrtx_sm75_give(lowering, *address);
		nvrtx_sm75_give(lowering, *address + 1U);
		return error;
	}

	/* Succeeded: the pair holds the word's address. */
	return 0;
}

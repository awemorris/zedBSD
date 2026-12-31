/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of WebAssembly's memory and globals: the
 * loads and stores of 1, 4 and 8 bytes, the memory's size in pages, and the
 * globals of numbers.  Those of 2 bytes are the interpreter's.
 *
 * The code reads the memory's size and bytes from the memory itself at every
 * instruction, so a memory that grew, by this instance or another, needs
 * nothing.  The address is the i32 register's value and the offset added in
 * 64 bits, and one that is not wholly in the memory goes to a cold path,
 * where the interpreter's code traps with its own words.  A load or a store
 * writes nothing before all its checks are made, so the cold path begins the
 * instruction again.  The addresses of the memory and of the globals' places
 * are in the unit's constant table: they never change while the instance
 * lives.
 */

#include "vm/jit/baseline.h"
#include "vm/raw.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static void raw_global(struct vm_jit_bl *bl, const uint32_t *op, int set);
static void raw_memory_size(struct vm_jit_bl *bl, const uint32_t *op);
static uint32_t raw_memory_entry(struct vm_jit_bl *bl);
static void raw_place(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, uint32_t width);
static void raw_load(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, uint32_t width);
static void raw_store(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, uint32_t width);

/*
 * Writes the machine code of the instruction at pc, whose words begin at op,
 * when it is one of the memory's or of the globals: VM_JIT_BL_DONE, or
 * VM_JIT_BL_STEP, with nothing written, for one that has no template.
 */
int
vm_jit_raw_memory(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	/* Each instruction by the bytes it touches. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_GLOBAL_GET:
		raw_global(bl, op, 0);
		break;
	case VM_RAW_GLOBAL_SET:
		raw_global(bl, op, 1);
		break;
	case VM_RAW_MEMORY_SIZE:
		raw_memory_size(bl, op);
		break;
	case VM_RAW_I32_LOAD8_S:
	case VM_RAW_I32_LOAD8_U:
	case VM_RAW_I64_LOAD8_S:
	case VM_RAW_I64_LOAD8_U:
		raw_load(bl, pc, op, 1U);
		break;
	case VM_RAW_I32_LOAD:
	case VM_RAW_I64_LOAD32_S:
	case VM_RAW_I64_LOAD32_U:
		raw_load(bl, pc, op, 4U);
		break;
	case VM_RAW_I64_LOAD:
		raw_load(bl, pc, op, 8U);
		break;
	case VM_RAW_STORE8:
		raw_store(bl, pc, op, 1U);
		break;
	case VM_RAW_STORE32:
		raw_store(bl, pc, op, 4U);
		break;
	case VM_RAW_STORE64:
		raw_store(bl, pc, op, 8U);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/* Writes GLOBAL_GET or GLOBAL_SET: the register and the global's 64 bits, one into the other. */
static void
raw_global(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int set)
{
	struct vm_masm *m;
	uint64_t *place;
	uint32_t index;
	uint32_t a;

	/* The place of the global's bits, which the instance keeps. */
	m = &bl->masm;
	a = op[0] >> 16;
	place = bl->instance->globals[op[1]];
	index = vm_jit_bl_const(bl, (uint64_t)(uintptr_t)place);
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_CONSTS, (int32_t)(index * 8U));

	/* The bits as they are. */
	if (set) {
		vm_jit_bl_load(bl, VM_MASM_T0, a);
		vm_masm_store64(m, VM_MASM_T0, VM_MASM_T1, 0);
		return;
	}
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_T1, 0);
	vm_jit_bl_store(bl, VM_MASM_T0, a);
}

/* Writes MEMORY_SIZE: the memory's size in pages of 64 KiB. */
static void
raw_memory_size(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	struct vm_masm *m;
	uint32_t entry;

	/* The size the memory has now. */
	m = &bl->masm;
	entry = raw_memory_entry(bl);
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_CONSTS, (int32_t)(entry * 8U));
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_T1, (int32_t)offsetof(struct vm_raw_memory, size));
	vm_masm_shri(m, VM_MASM_T0, VM_MASM_T0, 16U);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Gives the unit's constant entry of its instance's memory, made at the first instruction that asks for it. */
static uint32_t
raw_memory_entry(
	struct vm_jit_bl *bl)
{
	/* An entry of 0 is one of the common ones, so it stands for none yet. */
	if (bl->raw_memory == 0U)
		bl->raw_memory = vm_jit_bl_const(bl, (uint64_t)(uintptr_t)bl->instance->memory);
	return bl->raw_memory;
}

/*
 * Writes T0 = the host's address of the access of width bytes of a load or a
 * store: the i32 of the address's register plus the offset, which must be
 * wholly in the memory (and, on a machine that wants it, a multiple of the
 * width), or the code goes to the cold path.  T1 to T3 are lost.
 */
static void
raw_place(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	uint32_t width)
{
	struct vm_masm *m;
	vm_masm_label slow;
	uint32_t offset;
	uint32_t address;
	uint32_t entry;

	/* The address, an i32 read with its upper half zero. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	address = op[1] & 0xFFFFU;
	vm_masm_load32u(m, VM_MASM_T0, VM_MASM_REGS, (int32_t)(address * 8U));

	/* The offset is unsigned: one past INT32_MAX is not an immediate of the machine's add. */
	offset = op[2];
	if (offset != 0U) {
		if (offset <= (uint32_t)INT32_MAX) {
			vm_masm_addi(m, VM_MASM_T0, VM_MASM_T0, (int32_t)offset);
		} else {
			vm_masm_mov_imm(m, VM_MASM_T1, (int64_t)(uint64_t)offset);
			vm_masm_add(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		}
	}

	/* An address that is not a multiple of the width is the interpreter's where a load of the machine wants one. */
	if (VM_MASM_ALIGNED != 0 && width > 1U) {
		vm_masm_andi(m, VM_MASM_T1, VM_MASM_T0, (int32_t)(width - 1U));
		vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T1, 0, slow);
	}

	/* The end of the access against the size the memory has now, in 64 bits. */
	entry = raw_memory_entry(bl);
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_CONSTS, (int32_t)(entry * 8U));
	vm_masm_load64(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_raw_memory, size));
	vm_masm_addi(m, VM_MASM_T3, VM_MASM_T0, (int32_t)width);
	vm_masm_branch(m, VM_MASM_GTU, VM_MASM_T3, VM_MASM_T2, slow);

	/* The place in the memory's bytes. */
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_T1, (int32_t)offsetof(struct vm_raw_memory, bytes));
	vm_masm_add(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
}

/* Writes a load: the bytes at the address, extended as the operation says, into the value's register. */
static void
raw_load(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	uint32_t width)
{
	struct vm_masm *m;

	/* The checked address. */
	m = &bl->masm;
	raw_place(bl, pc, op, width);

	/* The bytes, the machine being little-endian as the memory is. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I32_LOAD8_U:
	case VM_RAW_I64_LOAD8_U:
		vm_masm_load8u(m, VM_MASM_T0, VM_MASM_T0, 0);
		break;
	case VM_RAW_I32_LOAD8_S:
		/* The sign to 32 bits, with the upper half zero. */
		vm_masm_load8u(m, VM_MASM_T0, VM_MASM_T0, 0);
		vm_masm_shli(m, VM_MASM_T0, VM_MASM_T0, 56U);
		vm_masm_sari(m, VM_MASM_T0, VM_MASM_T0, 56U);
		vm_masm_zext32(m, VM_MASM_T0, VM_MASM_T0);
		break;
	case VM_RAW_I64_LOAD8_S:
		vm_masm_load8u(m, VM_MASM_T0, VM_MASM_T0, 0);
		vm_masm_shli(m, VM_MASM_T0, VM_MASM_T0, 56U);
		vm_masm_sari(m, VM_MASM_T0, VM_MASM_T0, 56U);
		break;
	case VM_RAW_I32_LOAD:
	case VM_RAW_I64_LOAD32_U:
		vm_masm_load32u(m, VM_MASM_T0, VM_MASM_T0, 0);
		break;
	case VM_RAW_I64_LOAD32_S:
		vm_masm_load32s(m, VM_MASM_T0, VM_MASM_T0, 0);
		break;
	default:
		/* What is left is I64_LOAD. */
		vm_masm_load64(m, VM_MASM_T0, VM_MASM_T0, 0);
		break;
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[1] >> 16);
}

/* Writes a store: the low bytes of the value's register at the address. */
static void
raw_store(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	uint32_t width)
{
	struct vm_masm *m;

	/* The checked address, then the value, read once nothing else can fail. */
	m = &bl->masm;
	raw_place(bl, pc, op, width);
	vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);

	/* As many bytes as the operation writes. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_STORE8:
		vm_masm_store8(m, VM_MASM_T1, VM_MASM_T0, 0);
		break;
	case VM_RAW_STORE32:
		vm_masm_store32(m, VM_MASM_T1, VM_MASM_T0, 0);
		break;
	default:
		/* What is left is STORE64. */
		vm_masm_store64(m, VM_MASM_T1, VM_MASM_T0, 0);
		break;
	}
}

#endif

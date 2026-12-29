/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 frame and spill code.
 *
 * Each test builds a machine function by hand with physical registers (the
 * state after allocation), lays out its frame, prints it one instruction per
 * line as "block: OPCODE operands" and compares it with a text written by
 * hand from the frame rules: operands are written destination first, ".N" is
 * the access size in bytes, "$n" an immediate, "sN" a frame slot, "bN" a
 * block and "symN" a symbol.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"


/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[A64_OP_LIMIT] = {
	"?",
	"MOV", "MOVZ", "MOVK", "MOVN", "ORR_IMM_ZR",
	"ADD", "SUB", "AND", "ORR", "EOR", "MVN", "NEG",
	"MUL", "SDIV", "UDIV", "LSL", "LSR", "ASR",
	"SXTB", "SXTH", "SXTW", "UXTB", "UXTH", "UXTW",
	"CMP", "CSET", "REV16", "REV",
	"ADRP", "ADD_LO12", "LDR_GOT",
	"LDR", "STR", "LDR_FP", "STR_FP", "LDP", "STP",
	"B", "BCOND", "CBZ", "CBNZ", "TBZ", "TBNZ", "BL", "RET", "JMP_TABLE", "JT_TARGET",
	"SUB_SP", "ALLOCA_ADDR", "MOV_FROM_SP", "MOV_TO_SP",
	"FMOV", "FMOV_TO_GPR", "FMOV_FROM_GPR", "FMOV_ZERO",
	"FADD", "FSUB", "FMUL", "FDIV", "FNEG", "FCMP",
	"SCVTF", "UCVTF", "FCVTZS", "FCVTZU", "FCVT",
	"LDAR", "STLR", "ATOMIC_RMW_LOOP", "CMPXCHG_LOOP", "DMB",
	"MRS_TP", "TLS_LE", "TLS_IE", "TLS_GD", "ASM", "TRAP", "UMULH", "SMULH", "ROR"
};

/* One machine function under test and the memory that holds it. */
struct fixture {
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
};

/* Writes a physical register by its name: x0 to x30, v0 to v31, sp and xzr. */
static void
print_register(
	struct zc_buf *out,
	cg_reg reg)
{
	/* The general registers come first in the numbering, then the V registers. */
	if (reg >= A64_X0 && reg <= A64_X30)
		zc_buf_printf(out, "x%u", (unsigned)(reg - A64_X0));
	else if (reg >= A64_V0 && reg <= A64_V31)
		zc_buf_printf(out, "v%u", (unsigned)(reg - A64_V0));
	else if (reg == A64_SP)
		zc_buf_puts(out, "sp");
	else if (reg == A64_XZR)
		zc_buf_puts(out, "xzr");
	else
		zc_buf_printf(out, "?%u", (unsigned)reg);
}

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct cg_operand *operand)
{
	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		print_register(out, operand->u.reg);
		zc_buf_printf(out, ".%u", operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		zc_buf_putc(out, '[');
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld].%u", (long)operand->u.mem.disp, operand->size);
		break;

	case CG_OPD_SYM:
		zc_buf_printf(out, "sym%u", (unsigned)operand->u.sym.symbol);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the whole machine function, one instruction a line, ended by a NUL. */
static void
print_function(
	struct zc_buf *out,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;

	/* Each block in order, each instruction of it in order. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_names[inst->opcode]);
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (position == 0)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

				print_operand(out, &inst->op[position]);
			}

			zc_buf_putc(out, '\n');
		}
	}

	/* Ends the text so that it can be compared as a string. */
	zc_buf_putc(out, 0);
}

/* Joins lines (ended by NULL) into one text, each ended by a newline. */
static void
join_lines(
	struct zc_buf *out,
	const char *const *lines)
{
	size_t number;

	/* Appends each line and its newline. */
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		zc_buf_puts(out, lines[number]);
		zc_buf_putc(out, '\n');
	}
}

/* Compares two texts line by line and reports the first line that differs, naming the case. */
static void
compare_text(
	const char *name,
	const char *actual,
	const char *expected)
{
	char actual_line[256];
	char expected_line[256];
	size_t length;
	unsigned line_number;
	unsigned long failures_before;

	line_number = 1;
	failures_before = check_failures;

	/* Walks both texts a line at a time; a text that ends early differs from one that goes on. */
	while (*actual != '\0' || *expected != '\0') {
		length = strcspn(actual, "\n");
		if (length > sizeof(actual_line) - 1)
			length = sizeof(actual_line) - 1;

		memcpy(actual_line, actual, length);
		actual_line[length] = '\0';
		actual += strcspn(actual, "\n");
		if (*actual == '\n')
			actual++;

		length = strcspn(expected, "\n");
		if (length > sizeof(expected_line) - 1)
			length = sizeof(expected_line) - 1;

		memcpy(expected_line, expected, length);
		expected_line[length] = '\0';
		expected += strcspn(expected, "\n");
		if (*expected == '\n')
			expected++;

		CHECK_STR(actual_line, expected_line);
		if (check_failures != failures_before) {
			printf("  in case %s, line %u\n", name, line_number);
			return;
		}

		line_number++;
	}
}

/* Starts a machine function with its entry block. */
static void
fixture_open(
	struct fixture *fx)
{
	/* The arena holds the function's small data. */
	zc_arena_init(&fx->arena, 0);
	cg_func_init(&fx->func, &fx->arena, "f");
	fx->block = cg_block_new(&fx->func);
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct fixture *fx)
{
	/* The function first, since its arena holds its tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
}

/* Appends an instruction of up to three operands to a block. */
static void
add_inst(
	struct cg_block *block,
	uint32_t opcode,
	unsigned count,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* The operands go in written order. */
	inst = cg_append(block, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends a load or a store of a slot: the register is x with the given size and the access has the given size. */
static void
add_slot_access(
	struct cg_block *block,
	uint32_t opcode,
	cg_reg reg,
	unsigned reg_size,
	uint32_t slot,
	int64_t disp,
	unsigned access_size)
{
	/* A load or a store is a register and a memory operand on the slot. */
	add_inst(block, opcode, 2, cg_opd_reg(reg, reg_size), cg_opd_slot(slot, disp, access_size), cg_opd_none());
}

/* Appends a return that returns nothing in registers. */
static void
add_return(
	struct cg_block *block)
{
	/* The return's operand is the mask of the registers it returns in. */
	add_inst(block, A64_RET, 1, cg_opd_imm(0, 4), cg_opd_none(), cg_opd_none());
}

/* Appends a call to symbol 1 that passes the given number of bytes on the stack. */
static void
add_call(
	struct cg_block *block,
	uint64_t stack_bytes)
{
	/* The packed operand carries the bytes of stack arguments from bit 20 up. */
	add_inst(block, A64_BL, 2, cg_opd_sym(1, 0, CG_REF_CALL), cg_opd_imm((int64_t)(stack_bytes << 20), 8), cg_opd_none());
}

/* Lays out the frame of the function, prints it and compares it with the expected lines. */
static void
expect_frame(
	const char *name,
	struct fixture *fx,
	const char *const *expected_lines)
{
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lays out the frame. */
	a64_finish_frame(&fx->func);

	/* Compares the printed code with the hand-written text. */
	zc_buf_init(&actual);
	zc_buf_init(&expected);
	print_function(&actual, &fx->func);
	join_lines(&expected, expected_lines);
	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Checks the table of opcode names against the opcodes the tests use. */
static void
test_opcode_names(void)
{
	/* The table is indexed by opcode, so a few anchors across it show that it lines up. */
	CHECK_STR(opcode_names[A64_MOV], "MOV");
	CHECK_STR(opcode_names[A64_ORR_IMM_ZR], "ORR_IMM_ZR");
	CHECK_STR(opcode_names[A64_LDR], "LDR");
	CHECK_STR(opcode_names[A64_STP], "STP");
	CHECK_STR(opcode_names[A64_BL], "BL");
	CHECK_STR(opcode_names[A64_ALLOCA_ADDR], "ALLOCA_ADDR");
	CHECK_STR(opcode_names[A64_TLS_GD], "TLS_GD");
}

/* Checks a64 frame leaf: a function with no slots, saves or calls still has the frame record, and each return gets its own epilogue. */
static void
test_a64_frame_leaf(void)
{
	static const char *const one_return[] = {
		"0: SUB sp.8, sp.8, $16",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD x0.8, x0.8, $1",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $1",
		NULL
	};
	static const char *const two_returns[] = {
		"0: SUB sp.8, sp.8, $16",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: CBNZ x0.4, b2",
		"0: B b1",
		"1: ADD sp.8, x29.8, $0",
		"1: LDP x29.8, x30.8, [sp+0].8",
		"1: ADD sp.8, sp.8, $16",
		"1: RET $0",
		"2: ADD sp.8, x29.8, $0",
		"2: LDP x29.8, x30.8, [sp+0].8",
		"2: ADD sp.8, sp.8, $16",
		"2: RET $1",
		NULL
	};
	struct fixture fx;

	/* No slot and no saves: the frame is the 16-byte record, the stack pointer drops by 16 and the record is at its bottom. */
	fixture_open(&fx);
	add_inst(fx.block, A64_ADD, 3, cg_opd_reg(A64_X0, 8), cg_opd_reg(A64_X0, 8), cg_opd_imm(1, 8));
	add_inst(fx.block, A64_RET, 1, cg_opd_imm(1, 4), cg_opd_none(), cg_opd_none());
	expect_frame("one return", &fx, one_return);
	fixture_close(&fx);

	/* Two returns each pop the frame; the prologue is only in the entry block. */
	fixture_open(&fx);
	cg_block_new(&fx.func);
	cg_block_new(&fx.func);
	add_inst(fx.block, A64_CBNZ, 2, cg_opd_reg(A64_X0, 4), cg_opd_block(2), cg_opd_none());
	add_inst(fx.block, A64_B, 1, cg_opd_block(1), cg_opd_none(), cg_opd_none());
	add_return(cg_block_at(&fx.func, 1));
	add_inst(cg_block_at(&fx.func, 2), A64_RET, 1, cg_opd_imm(1, 4), cg_opd_none(), cg_opd_none());
	expect_frame("two returns", &fx, two_returns);
	fixture_close(&fx);
}

/* Checks a64 frame record at bottom: the frame record is right above the outgoing area, slots are above it and the caller's arguments start at the end of the frame. */
static void
test_a64_frame_record_at_bottom(void)
{
	static const char *const expected[] = {
		"0: SUB sp.8, sp.8, $64",
		"0: STP x29.8, x30.8, [sp+32].8",
		"0: ADD x29.8, sp.8, $32",
		"0: LDR x0.8, [x29+16].8",
		"0: LDR x1.8, [x29+40].8",
		"0: BL sym1, $33554432",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $32",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	uint32_t slot;
	uint32_t marker;

	/* The call passes 32 bytes on the stack, so the record is 32 bytes above sp; the one 8-byte slot starts 16 bytes above x29. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	marker = cg_slot_new(&fx.func, 0, 16);
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, slot, 0, 8);

	/* The marker slot of size zero stands at the end of the frame: 16 + 8 rounded up to 32 above x29, so its displacement 8 is 40. */
	add_slot_access(fx.block, A64_LDR, A64_X1, 8, marker, 8, 8);
	add_call(fx.block, 32);
	add_return(fx.block);
	expect_frame("record", &fx, expected);

	/* The slots are placed from the first byte above the saves. */
	CHECK_I64(cg_slot_at(&fx.func, slot)->offset, 16);
	CHECK_I64(cg_slot_at(&fx.func, marker)->offset, 32);
	fixture_close(&fx);
}

/* Checks a64 frame slots alignment: slots are placed larger alignment first, each at its alignment, and an odd save shifts them. */
static void
test_a64_frame_slots_alignment(void)
{
	static const char *const plain[] = {
		"0: SUB sp.8, sp.8, $48",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: LDR x0.8, [x29+32].8",
		"0: LDR x1.4, [x29+40].4",
		"0: STR x2.4, [x29+44].1",
		"0: LDR_FP v16.16, [x29+16].16",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $48",
		"0: RET $0",
		NULL
	};
	static const char *const shifted[] = {
		"0: SUB sp.8, sp.8, $64",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: STR x19.8, [x29+16].8",
		"0: LDR x0.8, [x29+48].8",
		"0: LDR x1.4, [x29+56].4",
		"0: STR x2.4, [x29+60].1",
		"0: LDR_FP v16.16, [x29+32].16",
		"0: LDR x19.8, [x29+16].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $64",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	uint32_t byte_slot;
	uint32_t word_slot;
	uint32_t vector_slot;
	uint32_t long_slot;

	/* Slots of 1, 4, 16 and 8 bytes: the 16-byte one first at 16, then 8 at 32, 4 at 40 and 1 at 44; the end 45 rounds to a 48-byte frame. */
	fixture_open(&fx);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	word_slot = cg_slot_new(&fx.func, 4, 4);
	vector_slot = cg_slot_new(&fx.func, 16, 16);
	long_slot = cg_slot_new(&fx.func, 8, 8);
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, long_slot, 0, 8);
	add_slot_access(fx.block, A64_LDR, A64_X1, 4, word_slot, 0, 4);
	add_slot_access(fx.block, A64_STR, A64_X2, 4, byte_slot, 0, 1);
	add_slot_access(fx.block, A64_LDR_FP, A64_V16, 16, vector_slot, 0, 16);
	add_return(fx.block);
	expect_frame("plain", &fx, plain);
	fixture_close(&fx);

	/* One saved register moves the first slot to 24, so the 16-byte slot goes to 32, then 8 at 48, 4 at 56 and 1 at 60; the end 61 rounds to 64. */
	fixture_open(&fx);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	word_slot = cg_slot_new(&fx.func, 4, 4);
	vector_slot = cg_slot_new(&fx.func, 16, 16);
	long_slot = cg_slot_new(&fx.func, 8, 8);
	fx.func.used_callee_saved = (uint64_t)1 << A64_X19;
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, long_slot, 0, 8);
	add_slot_access(fx.block, A64_LDR, A64_X1, 4, word_slot, 0, 4);
	add_slot_access(fx.block, A64_STR, A64_X2, 4, byte_slot, 0, 1);
	add_slot_access(fx.block, A64_LDR_FP, A64_V16, 16, vector_slot, 0, 16);
	add_return(fx.block);
	expect_frame("shifted by a save", &fx, shifted);
	fixture_close(&fx);
}

/* Checks a64 frame callee saved gpr fpr: x19 to x28 then d8 to d15, in register order whatever order the bits were set, eight bytes each. */
static void
test_a64_frame_callee_saved_gpr_fpr(void)
{
	static const char *const five[] = {
		"0: SUB sp.8, sp.8, $64",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: STR x19.8, [x29+16].8",
		"0: STR x21.8, [x29+24].8",
		"0: STR x28.8, [x29+32].8",
		"0: STR_FP v9.8, [x29+40].8",
		"0: STR_FP v15.8, [x29+48].8",
		"0: LDR x0.8, [x29+56].8",
		"0: LDR x19.8, [x29+16].8",
		"0: LDR x21.8, [x29+24].8",
		"0: LDR x28.8, [x29+32].8",
		"0: LDR_FP v9.8, [x29+40].8",
		"0: LDR_FP v15.8, [x29+48].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $64",
		"0: RET $0",
		NULL
	};
	static const char *const all[] = {
		"0: SUB sp.8, sp.8, $160",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: STR x19.8, [x29+16].8",
		"0: STR x20.8, [x29+24].8",
		"0: STR x21.8, [x29+32].8",
		"0: STR x22.8, [x29+40].8",
		"0: STR x23.8, [x29+48].8",
		"0: STR x24.8, [x29+56].8",
		"0: STR x25.8, [x29+64].8",
		"0: STR x26.8, [x29+72].8",
		"0: STR x27.8, [x29+80].8",
		"0: STR x28.8, [x29+88].8",
		"0: STR_FP v8.8, [x29+96].8",
		"0: STR_FP v9.8, [x29+104].8",
		"0: STR_FP v10.8, [x29+112].8",
		"0: STR_FP v11.8, [x29+120].8",
		"0: STR_FP v12.8, [x29+128].8",
		"0: STR_FP v13.8, [x29+136].8",
		"0: STR_FP v14.8, [x29+144].8",
		"0: STR_FP v15.8, [x29+152].8",
		"0: LDR x19.8, [x29+16].8",
		"0: LDR x20.8, [x29+24].8",
		"0: LDR x21.8, [x29+32].8",
		"0: LDR x22.8, [x29+40].8",
		"0: LDR x23.8, [x29+48].8",
		"0: LDR x24.8, [x29+56].8",
		"0: LDR x25.8, [x29+64].8",
		"0: LDR x26.8, [x29+72].8",
		"0: LDR x27.8, [x29+80].8",
		"0: LDR x28.8, [x29+88].8",
		"0: LDR_FP v8.8, [x29+96].8",
		"0: LDR_FP v9.8, [x29+104].8",
		"0: LDR_FP v10.8, [x29+112].8",
		"0: LDR_FP v11.8, [x29+120].8",
		"0: LDR_FP v12.8, [x29+128].8",
		"0: LDR_FP v13.8, [x29+136].8",
		"0: LDR_FP v14.8, [x29+144].8",
		"0: LDR_FP v15.8, [x29+152].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $160",
		"0: RET $0",
		NULL
	};
	static const char *const unused[] = {
		"0: SUB sp.8, sp.8, $16",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	uint32_t slot;
	cg_reg reg;

	/* Five registers: 40 bytes of saves from x29 + 16, so the slot is at 56 and the frame is 64 bytes. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	fx.func.used_callee_saved = ((uint64_t)1 << A64_V15) | ((uint64_t)1 << A64_X28) | ((uint64_t)1 << A64_V9) |
				    ((uint64_t)1 << A64_X19) | ((uint64_t)1 << A64_X21);
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, slot, 0, 8);
	add_return(fx.block);
	expect_frame("five", &fx, five);
	fixture_close(&fx);

	/* All eighteen callee-saved registers: 144 bytes of saves, a 160-byte frame. */
	fixture_open(&fx);
	for (reg = A64_X19;
	     reg <= A64_X28;
	     reg++)
		fx.func.used_callee_saved |= (uint64_t)1 << reg;

	for (reg = A64_V8;
	     reg <= A64_V15;
	     reg++)
		fx.func.used_callee_saved |= (uint64_t)1 << reg;

	add_return(fx.block);
	expect_frame("all", &fx, all);
	fixture_close(&fx);

	/* The argument registers, x29 and x30 and the other V registers are not saved even when their bits are set. */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << A64_X0) | ((uint64_t)1 << A64_X18) | ((uint64_t)1 << A64_X29) |
				    ((uint64_t)1 << A64_X30) | ((uint64_t)1 << A64_V0) | ((uint64_t)1 << A64_V16);
	add_return(fx.block);
	expect_frame("none saved", &fx, unused);
	fixture_close(&fx);
}

/* Checks a64 frame outgoing area: the largest stack_bytes of the calls sets the area; the record's pair store reaches 504 bytes. */
static void
test_a64_frame_outgoing_area(void)
{
	static const char *const largest[] = {
		"0: SUB sp.8, sp.8, $64",
		"0: STP x29.8, x30.8, [sp+48].8",
		"0: ADD x29.8, sp.8, $48",
		"0: BL sym1, $16777216",
		"0: BL sym1, $50331648",
		"0: BL sym1, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	static const char *const reach[] = {
		"0: SUB sp.8, sp.8, $512",
		"0: STP x29.8, x30.8, [sp+496].8",
		"0: ADD x29.8, sp.8, $496",
		"0: BL sym1, $520093696",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	static const char *const beyond[] = {
		"0: SUB sp.8, sp.8, $528",
		"0: ADD x15.8, sp.8, $512",
		"0: STP x29.8, x30.8, [x15+0].8",
		"0: MOV x29.8, x15.8",
		"0: BL sym1, $536870912",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	static const char *const rounded[] = {
		"0: SUB sp.8, sp.8, $528",
		"0: ADD x15.8, sp.8, $512",
		"0: STP x29.8, x30.8, [x15+0].8",
		"0: MOV x29.8, x15.8",
		"0: BL sym1, $528482304",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	struct fixture fx;

	/* Calls with 16, 48 and 0 bytes of arguments: the area is the largest, 48. */
	fixture_open(&fx);
	add_call(fx.block, 16);
	add_call(fx.block, 48);
	add_call(fx.block, 0);
	add_return(fx.block);
	expect_frame("largest", &fx, largest);
	fixture_close(&fx);

	/* 496 bytes is the last area a pair store at sp + area reaches (the limit is 504). */
	fixture_open(&fx);
	add_call(fx.block, 496);
	add_return(fx.block);
	expect_frame("reach", &fx, reach);
	fixture_close(&fx);

	/* 512 bytes is out of reach, so x15 holds the record's address. */
	fixture_open(&fx);
	add_call(fx.block, 512);
	add_return(fx.block);
	expect_frame("beyond", &fx, beyond);
	fixture_close(&fx);

	/* An area that is not a multiple of 16 is rounded up first: 504 bytes become 512 and take the same path. */
	fixture_open(&fx);
	add_call(fx.block, 504);
	add_return(fx.block);
	expect_frame("rounded", &fx, rounded);
	fixture_close(&fx);
}

/* Checks a64 frame alloca: the block starts at sp plus the outgoing area, and the stack pointer subtraction is left alone. */
static void
test_a64_frame_alloca(void)
{
	static const char *const small[] = {
		"0: SUB sp.8, sp.8, $48",
		"0: STP x29.8, x30.8, [sp+32].8",
		"0: ADD x29.8, sp.8, $32",
		"0: ADD x9.8, x0.8, $15",
		"0: AND x9.8, x9.8, $-16",
		"0: SUB_SP x9.8",
		"0: ADD x10.8, sp.8, $32",
		"0: BL sym1, $33554432",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	static const char *const no_calls[] = {
		"0: SUB sp.8, sp.8, $16",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: SUB_SP x9.8",
		"0: ADD x10.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	static const char *const large[] = {
		"0: MOVZ x15.8, $4128, $0",
		"0: SUB sp.8, sp.8, x15.8",
		"0: MOVZ x15.8, $4112, $0",
		"0: ADD x15.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [x15+0].8",
		"0: MOV x29.8, x15.8",
		"0: SUB_SP x9.8",
		"0: MOVZ x15.8, $4112, $0",
		"0: ADD x10.8, sp.8, x15.8",
		"0: BL sym1, $4311744512",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	struct fixture fx;

	/* A 16-byte-rounded request, a result and a call with 32 bytes of arguments: the block's address is sp + 32. */
	fixture_open(&fx);
	add_inst(fx.block, A64_ADD, 3, cg_opd_reg(A64_X9, 8), cg_opd_reg(A64_X0, 8), cg_opd_imm(15, 8));
	add_inst(fx.block, A64_AND, 3, cg_opd_reg(A64_X9, 8), cg_opd_reg(A64_X9, 8), cg_opd_imm(-16, 8));
	add_inst(fx.block, A64_SUB_SP, 1, cg_opd_reg(A64_X9, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_ALLOCA_ADDR, 1, cg_opd_reg(A64_X10, 8), cg_opd_none(), cg_opd_none());
	add_call(fx.block, 32);
	add_return(fx.block);
	expect_frame("small", &fx, small);
	fixture_close(&fx);

	/* With no calls the area is empty and the block starts at sp itself. */
	fixture_open(&fx);
	add_inst(fx.block, A64_SUB_SP, 1, cg_opd_reg(A64_X9, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_ALLOCA_ADDR, 1, cg_opd_reg(A64_X10, 8), cg_opd_none(), cg_opd_none());
	add_return(fx.block);
	expect_frame("no calls", &fx, no_calls);
	fixture_close(&fx);

	/* An area of 4112 bytes is not an add immediate, so it is made in x15 first. */
	fixture_open(&fx);
	add_inst(fx.block, A64_SUB_SP, 1, cg_opd_reg(A64_X9, 8), cg_opd_none(), cg_opd_none());
	add_inst(fx.block, A64_ALLOCA_ADDR, 1, cg_opd_reg(A64_X10, 8), cg_opd_none(), cg_opd_none());
	add_call(fx.block, 4112);
	add_return(fx.block);
	expect_frame("large area", &fx, large);
	fixture_close(&fx);
}

/* Checks a64 frame varargs save areas: the two save areas are 16-aligned slots, the marker slot is the caller's first stack argument, and an address of it is an add from x29. */
static void
test_a64_frame_varargs_save_areas(void)
{
	static const char *const expected[] = {
		"0: SUB sp.8, sp.8, $208",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: STR x0.8, [x29+16].8",
		"0: STR x7.8, [x29+72].8",
		"0: STR_FP v0.16, [x29+80].16",
		"0: STR_FP v7.16, [x29+192].16",
		"0: LDR x9.8, [x29+216].8",
		"0: ADD x10.8, x29.8, $224",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $208",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	uint32_t general_area;
	uint32_t vector_area;
	uint32_t marker;

	/* 64 bytes for x0 to x7 at 16, 128 bytes for q0 to q7 at 80, the end 208 is the caller's first stack argument. */
	fixture_open(&fx);
	general_area = cg_slot_new(&fx.func, 64, 16);
	vector_area = cg_slot_new(&fx.func, 128, 16);
	marker = cg_slot_new(&fx.func, 0, 16);
	add_slot_access(fx.block, A64_STR, A64_X0, 8, general_area, 0, 8);
	add_slot_access(fx.block, A64_STR, A64_X7, 8, general_area, 56, 8);
	add_slot_access(fx.block, A64_STR_FP, A64_V0, 16, vector_area, 0, 16);
	add_slot_access(fx.block, A64_STR_FP, A64_V7, 16, vector_area, 112, 16);
	add_slot_access(fx.block, A64_LDR, A64_X9, 8, marker, 8, 8);

	/* The address of the second stack argument is a slot-form add; it becomes an add from x29. */
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X10, 8), cg_opd_slot(marker, 16, 8), cg_opd_none());
	add_return(fx.block);
	expect_frame("save areas", &fx, expected);
	fixture_close(&fx);
}

/* Builds a 64-bit value from its two halves. */
static int64_t
make_value(
	uint32_t high,
	uint32_t low)
{
	/* The value is built unsigned and then read as signed. */
	return (int64_t)(((uint64_t)high << 32) | (uint64_t)low);
}

/* Checks a64 frame large offset uses x15: an access whose displacement does not fit goes through x15, and the limits of the scaled and unscaled forms are exact. */
static void
test_a64_frame_large_offset_uses_x15(void)
{
	static const char *const accesses[] = {
		"0: MOVZ x15.8, $40048, $0",
		"0: SUB sp.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: MOVZ x15.8, $40032, $0",
		"0: ADD x15.8, x29.8, x15.8",
		"0: LDR x0.8, [x15+0].8",
		"0: LDR x1.8, [x29+32760].8",
		"0: ADD x15.8, x29.8, $32768",
		"0: LDR x2.8, [x15+0].8",
		"0: LDR x3.4, [x29+35].4",
		"0: SUB x15.8, x29.8, $257",
		"0: LDR x4.4, [x15+0].4",
		"0: LDR x5.4, [x29-256].4",
		"0: ADD x15.8, x29.8, $260",
		"0: LDR x6.8, [x15+0].8",
		"0: LDR x7.4, [x29+255].4",
		"0: LDR x8.4, [x29+256].4",
		"0: LDR_FP v16.16, [x29+65520].16",
		"0: ADD x15.8, x29.8, $65536",
		"0: LDR_FP v17.16, [x15+0].16",
		"0: ADD x15.8, x29.8, $32768",
		"0: STR x10.8, [x15+0].8",
		"0: ADD x15.8, x29.8, $65536",
		"0: STR_FP v18.16, [x15+0].16",
		"0: SUB x15.8, x29.8, $264",
		"0: LDR x9.8, [x15+0].8",
		"0: STP x19.8, x20.8, [x29+16].8",
		"0: STP x19.8, x20.8, [x29+504].8",
		"0: ADD x15.8, x29.8, $512",
		"0: STP x19.8, x20.8, [x15+0].8",
		"0: ADD x15.8, x29.8, $20",
		"0: LDP x19.8, x20.8, [x15+0].8",
		"0: LDP x19.8, x20.8, [x29-512].8",
		"0: SUB x15.8, x29.8, $513",
		"0: LDP x19.8, x20.8, [x15+0].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: MOVZ x15.8, $40048, $0",
		"0: ADD sp.8, sp.8, x15.8",
		"0: RET $0",
		NULL
	};
	static const char *const addresses[] = {
		"0: MOVZ x15.8, $40048, $0",
		"0: SUB sp.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: MOVZ x15.8, $40032, $0",
		"0: ADD x9.8, x29.8, x15.8",
		"0: ADD x10.8, x29.8, $16",
		"0: SUB x11.8, x29.8, $8",
		"0: MOVZ x15.8, $34432, $0",
		"0: MOVK x15.8, $1, $16",
		"0: SUB x12.8, x29.8, x15.8",
		"0: ORR_IMM_ZR x15.8, $71777214294589695",
		"0: ADD x13.8, x29.8, x15.8",
		"0: MOVN x15.8, $32768, $48",
		"0: ADD x14.8, x29.8, x15.8",
		"0: MOVN x15.8, $60875, $16",
		"0: MOVK x15.8, $32767, $48",
		"0: ADD x17.8, x29.8, x15.8",
		"0: MOVZ x15.8, $52719, $0",
		"0: MOVK x15.8, $35243, $16",
		"0: MOVK x15.8, $17767, $32",
		"0: MOVK x15.8, $291, $48",
		"0: ADD x19.8, x29.8, x15.8",
		"0: MOVZ x15.8, $22136, $0",
		"0: MOVK x15.8, $65535, $16",
		"0: MOVK x15.8, $4660, $32",
		"0: ADD x20.8, x29.8, x15.8",
		"0: MOVN x15.8, $25923, $0",
		"0: MOVK x15.8, $22136, $32",
		"0: MOVK x15.8, $4660, $48",
		"0: ADD x21.8, x29.8, x15.8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: MOVZ x15.8, $40048, $0",
		"0: ADD sp.8, sp.8, x15.8",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	uint32_t big_slot;
	uint32_t word_slot;
	uint32_t pair_slot;

	/* Slots: 16 bytes (align 16) at 16, 40000 bytes at 32, 8 bytes at 40032; the end 40040 rounds to a 40048-byte frame. */
	fixture_open(&fx);
	big_slot = cg_slot_new(&fx.func, 40000, 8);
	word_slot = cg_slot_new(&fx.func, 8, 8);
	pair_slot = cg_slot_new(&fx.func, 16, 16);

	/* Scaled limits: 8 * 4095 = 32760 fits, the next unit does not; 5004 units of the slot after the big one does not. */
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, word_slot, 0, 8);
	add_slot_access(fx.block, A64_LDR, A64_X1, 8, big_slot, 32728, 8);
	add_slot_access(fx.block, A64_LDR, A64_X2, 8, big_slot, 32736, 8);

	/* Unscaled limits: 35 is not a multiple of 4 but is within -256 to 255; -257 is not; 260 is neither a multiple of 8 nor within 255. */
	add_slot_access(fx.block, A64_LDR, A64_X3, 4, big_slot, 3, 4);
	add_slot_access(fx.block, A64_LDR, A64_X4, 4, big_slot, -289, 4);
	add_slot_access(fx.block, A64_LDR, A64_X5, 4, big_slot, -288, 4);
	add_slot_access(fx.block, A64_LDR, A64_X6, 8, big_slot, 228, 8);
	add_slot_access(fx.block, A64_LDR, A64_X7, 4, big_slot, 223, 4);
	add_slot_access(fx.block, A64_LDR, A64_X8, 4, big_slot, 224, 4);

	/* A q register scales by 16: 16 * 4095 = 65520 fits, 65536 does not. */
	add_slot_access(fx.block, A64_LDR_FP, A64_V16, 16, big_slot, 65488, 16);
	add_slot_access(fx.block, A64_LDR_FP, A64_V17, 16, big_slot, 65504, 16);

	/* Stores take the same path: the stored register is not touched and the address goes through x15. */
	add_slot_access(fx.block, A64_STR, A64_X10, 8, big_slot, 32736, 8);
	add_slot_access(fx.block, A64_STR_FP, A64_V18, 16, big_slot, 65504, 16);

	/* -264 is a multiple of 8 but below the unscaled range, and a negative displacement has no scaled form. */
	add_slot_access(fx.block, A64_LDR, A64_X9, 8, big_slot, -296, 8);

	/* A pair holds a multiple of 8 from -512 to 504. */
	add_inst(fx.block, A64_STP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, 0, 8));
	add_inst(fx.block, A64_STP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, 488, 8));
	add_inst(fx.block, A64_STP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, 496, 8));
	add_inst(fx.block, A64_LDP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, 4, 8));
	add_inst(fx.block, A64_LDP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, -528, 8));
	add_inst(fx.block, A64_LDP, 3, cg_opd_reg(A64_X19, 8), cg_opd_reg(A64_X20, 8), cg_opd_slot(pair_slot, -529, 8));
	add_return(fx.block);
	expect_frame("accesses", &fx, accesses);
	fixture_close(&fx);

	/* The address of a slot as a slot-form add, with distances that are immediates and distances that need x15. */
	fixture_open(&fx);
	big_slot = cg_slot_new(&fx.func, 40000, 8);
	word_slot = cg_slot_new(&fx.func, 8, 8);
	pair_slot = cg_slot_new(&fx.func, 16, 16);
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X9, 8), cg_opd_slot(word_slot, 0, 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X10, 8), cg_opd_slot(pair_slot, 0, 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X11, 8), cg_opd_slot(big_slot, -40, 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X12, 8), cg_opd_slot(big_slot, -100000, 8), cg_opd_none());

	/* The constants: 0x00ff00ff00ff00ff is a logical immediate, 0x7fffffffffffffff has three all-one chunks, 0x7fffffff1234ffff has two. */
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X13, 8), cg_opd_slot(big_slot, make_value(0x00ff00ffU, 0x00ff00dfU), 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X14, 8), cg_opd_slot(big_slot, make_value(0x7fffffffU, 0xffffffdfU), 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X17, 8), cg_opd_slot(big_slot, make_value(0x7fffffffU, 0x1234ffdfU), 8), cg_opd_none());

	/* Four chunks that are neither zero nor all ones, and a tie between one zero chunk and one all-ones chunk: both start with a movz. */
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X19, 8), cg_opd_slot(big_slot, make_value(0x01234567U, 0x89abcdcfU), 8), cg_opd_none());
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X20, 8), cg_opd_slot(big_slot, make_value(0x00001234U, 0xffff5658U), 8), cg_opd_none());

	/* One all-ones chunk and no zero chunk is already enough for movn to start. */
	add_inst(fx.block, A64_ADD, 2, cg_opd_reg(A64_X21, 8), cg_opd_slot(big_slot, make_value(0x12345678U, 0xffff9a9cU), 8), cg_opd_none());
	add_return(fx.block);
	expect_frame("addresses", &fx, addresses);
	fixture_close(&fx);
}

/* Builds a function whose one slot has the given size and lays out its frame. */
static void
expect_frame_of_slot(
	const char *name,
	uint64_t slot_size,
	const char *const *expected_lines)
{
	struct fixture fx;

	/* One slot and nothing else: the frame is the record, the slot and the rounding. */
	fixture_open(&fx);
	cg_slot_new(&fx.func, slot_size, 8);
	add_return(fx.block);
	expect_frame(name, &fx, expected_lines);
	fixture_close(&fx);
}

/* Checks a64 frame large frame adjust: the frame size is an add immediate up to 4095 and the multiples of 4096 up to 0xfff000, and otherwise is made in x15. */
static void
test_a64_frame_large_frame_adjust(void)
{
	static const char *const below[] = {
		"0: SUB sp.8, sp.8, $4080",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $4080",
		"0: RET $0",
		NULL
	};
	static const char *const page[] = {
		"0: SUB sp.8, sp.8, $4096",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $4096",
		"0: RET $0",
		NULL
	};
	static const char *const above[] = {
		"0: MOVZ x15.8, $4112, $0",
		"0: SUB sp.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: MOVZ x15.8, $4112, $0",
		"0: ADD sp.8, sp.8, x15.8",
		"0: RET $0",
		NULL
	};
	static const char *const last_shifted[] = {
		"0: SUB sp.8, sp.8, $16773120",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16773120",
		"0: RET $0",
		NULL
	};
	static const char *const past_shifted[] = {
		"0: MOVZ x15.8, $61456, $0",
		"0: MOVK x15.8, $255, $16",
		"0: SUB sp.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: MOVZ x15.8, $61456, $0",
		"0: MOVK x15.8, $255, $16",
		"0: ADD sp.8, sp.8, x15.8",
		"0: RET $0",
		NULL
	};
	static const char *const sixteen_mib[] = {
		"0: MOVZ x15.8, $256, $16",
		"0: SUB sp.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: MOVZ x15.8, $256, $16",
		"0: ADD sp.8, sp.8, x15.8",
		"0: RET $0",
		NULL
	};
	static const char *const area_and_frame[] = {
		"0: MOVZ x15.8, $4128, $0",
		"0: SUB sp.8, sp.8, x15.8",
		"0: MOVZ x15.8, $4112, $0",
		"0: ADD x15.8, sp.8, x15.8",
		"0: STP x29.8, x30.8, [x15+0].8",
		"0: MOV x29.8, x15.8",
		"0: BL sym1, $4311744512",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $16",
		"0: RET $0",
		NULL
	};
	struct fixture fx;

	/* The slot starts 16 bytes above x29, so a slot of 4064 bytes makes a 4080-byte frame, 4080 bytes make 4096 and 4096 bytes make 4112. */
	expect_frame_of_slot("4080", 4064, below);
	expect_frame_of_slot("4096", 4080, page);
	expect_frame_of_slot("4112", 4096, above);

	/* The largest add immediate is 0xfff000 = 16773120; 0xfff010 is not an immediate and needs two moves into x15. */
	expect_frame_of_slot("0xfff000", 16773104, last_shifted);
	expect_frame_of_slot("0xfff010", 16773120, past_shifted);

	/* 0x1000000 is one move of 0x0100 shifted left by 16. */
	expect_frame_of_slot("0x1000000", 16777200, sixteen_mib);

	/* A call with 4112 bytes of arguments: the area and the frame are both made in x15. */
	fixture_open(&fx);
	add_call(fx.block, 4112);
	add_return(fx.block);
	expect_frame("area and frame", &fx, area_and_frame);
	fixture_close(&fx);
}

/* Checks a64 spill code gpr fpr: a load or store of a general register is ldr or str of eight bytes, of a V register ldr or str of a d register, and the slot is placed in the frame. */
static void
test_a64_spill_code_gpr_fpr(void)
{
	static const char *const spills[] = {
		"0: LDR x16.8, [s0+0].8",
		"0: STR x16.8, [s0+0].8",
		"0: LDR_FP v30.8, [s1+0].8",
		"0: STR_FP v30.8, [s1+0].8",
		NULL
	};
	static const char *const placed[] = {
		"0: SUB sp.8, sp.8, $32",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: LDR x16.8, [x29+16].8",
		"0: STR x16.8, [x29+16].8",
		"0: LDR_FP v30.8, [x29+24].8",
		"0: STR_FP v30.8, [x29+24].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $32",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	struct zc_vec insts;
	struct zc_buf actual;
	struct zc_buf expected;
	struct cg_inst *inst;
	struct cg_inst *added;
	size_t number;
	uint32_t general_slot;
	uint32_t vector_slot;

	/* Two spill slots of eight bytes. */
	fixture_open(&fx);
	general_slot = cg_slot_new(&fx.func, 8, 8);
	vector_slot = cg_slot_new(&fx.func, 8, 8);
	cg_slot_at(&fx.func, general_slot)->is_spill = 1;
	cg_slot_at(&fx.func, vector_slot)->is_spill = 1;

	/* Asks for a load and a store of each class. */
	zc_vec_init(&insts, sizeof(struct cg_inst));
	a64_spill_code(&fx.func, &insts, A64_X16, A64_CLASS_GPR, (int32_t)general_slot, 1);
	a64_spill_code(&fx.func, &insts, A64_X16, A64_CLASS_GPR, (int32_t)general_slot, 0);
	a64_spill_code(&fx.func, &insts, A64_V30, A64_CLASS_FPR, (int32_t)vector_slot, 1);
	a64_spill_code(&fx.func, &insts, A64_V30, A64_CLASS_FPR, (int32_t)vector_slot, 0);
	CHECK_U64(insts.count, 4);

	/* Puts them in the block to print them. */
	for (number = 0;
	     number < insts.count;
	     number++) {
		inst = zc_vec_at(&insts, number);
		added = cg_append(fx.block, inst->opcode, inst->operand_count, NULL);
		memcpy(added->op, inst->op, sizeof(inst->op));
	}

	zc_buf_init(&actual);
	zc_buf_init(&expected);
	print_function(&actual, &fx.func);
	join_lines(&expected, spills);
	zc_buf_putc(&expected, 0);
	compare_text("spills", (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);

	/* The spill slots are placed like any slot: 16 and 24 above x29, so the frame is 32 bytes. */
	add_return(fx.block);
	expect_frame("placed", &fx, placed);
	zc_vec_free(&insts);
	fixture_close(&fx);
}

/* Checks a64 frame paired callee-saved saves and restores across all 0..10 GPR x 0..8 FPR combinations. */
static void
test_a64_frame_paired_saves(void)
{
	static const char *const five_paired[] = {
		"0: SUB sp.8, sp.8, $64",
		"0: STP x29.8, x30.8, [sp+0].8",
		"0: ADD x29.8, sp.8, $0",
		"0: STP x19.8, x21.8, [x29+16].8",
		"0: STR x28.8, [x29+32].8",
		"0: STP v9.8, v15.8, [x29+40].8",
		"0: LDR x0.8, [x29+56].8",
		"0: LDP x19.8, x21.8, [x29+16].8",
		"0: LDR x28.8, [x29+32].8",
		"0: LDP v9.8, v15.8, [x29+40].8",
		"0: ADD sp.8, x29.8, $0",
		"0: LDP x29.8, x30.8, [sp+0].8",
		"0: ADD sp.8, sp.8, $64",
		"0: RET $0",
		NULL
	};
	struct fixture fx;
	struct fixture plain;
	uint32_t slot;
	uint32_t plain_slot;
	unsigned gpr_count;
	unsigned fpr_count;
	unsigned idx;
	unsigned save_count;
	unsigned restore_count;
	unsigned expected_saves;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t i;

	/* Verifies exact pairing and class boundary behavior on the five-register case. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.used_callee_saved = ((uint64_t)1 << A64_V15) | ((uint64_t)1 << A64_X28) | ((uint64_t)1 << A64_V9) |
				    ((uint64_t)1 << A64_X19) | ((uint64_t)1 << A64_X21);
	add_slot_access(fx.block, A64_LDR, A64_X0, 8, slot, 0, 8);
	add_return(fx.block);
	expect_frame("five paired", &fx, five_paired);
	fixture_close(&fx);

	/* Tests every combination of 0..10 GPRs and 0..8 FPRs against the unpaired -O1 layout. */
	for (gpr_count = 0;
	     gpr_count <= 10;
	     gpr_count++) {
		for (fpr_count = 0;
		     fpr_count <= 8;
		     fpr_count++) {
			fixture_open(&fx);
			fixture_open(&plain);
			fx.func.passes = IR_PASS_PUSH_SAVES;
			slot = cg_slot_new(&fx.func, 8, 8);
			plain_slot = cg_slot_new(&plain.func, 8, 8);

			for (idx = 0;
			     idx < gpr_count;
			     idx++) {
				fx.func.used_callee_saved |= (uint64_t)1 << (A64_X19 + idx);
				plain.func.used_callee_saved |= (uint64_t)1 << (A64_X19 + idx);
			}

			for (idx = 0;
			     idx < fpr_count;
			     idx++) {
				fx.func.used_callee_saved |= (uint64_t)1 << (A64_V8 + idx);
				plain.func.used_callee_saved |= (uint64_t)1 << (A64_V8 + idx);
			}

			add_slot_access(fx.block, A64_LDR, A64_X0, 8, slot, 0, 8);
			add_return(fx.block);
			add_slot_access(plain.block, A64_LDR, A64_X0, 8, plain_slot, 0, 8);
			add_return(plain.block);

			a64_finish_frame(&fx.func);
			a64_finish_frame(&plain.func);

			/* Frame size and slot offsets stay identical to the unpaired frame. */
			CHECK_U64(fx.func.frame_size, plain.func.frame_size);
			CHECK_I64(cg_slot_at(&fx.func, slot)->offset, cg_slot_at(&plain.func, plain_slot)->offset);

			/* Checks that save pairs and restore pairs match in count, registers, class and offsets. */
			block = cg_block_at(&fx.func, 0);
			save_count = 0;
			restore_count = 0;
			for (i = 0;
			     i < cg_inst_count(block);
			     i++) {
				inst = cg_inst_at(block, i);
				if (inst->opcode == A64_STP && inst->op[2].u.mem.base == A64_X29) {
					CHECK_I64((inst->op[0].u.reg >= A64_V0), (inst->op[1].u.reg >= A64_V0));
					CHECK_I64(inst->op[2].u.mem.disp, (int64_t)(16 + save_count * 8));
					save_count += 2;
				} else if ((inst->opcode == A64_STR || inst->opcode == A64_STR_FP) &&
					   inst->op[1].u.mem.base == A64_X29) {
					CHECK_I64(inst->op[1].u.mem.disp, (int64_t)(16 + save_count * 8));
					save_count++;
				} else if (inst->opcode == A64_LDP && inst->op[2].u.mem.base == A64_X29) {
					CHECK_I64((inst->op[0].u.reg >= A64_V0), (inst->op[1].u.reg >= A64_V0));
					CHECK_I64(inst->op[2].u.mem.disp, (int64_t)(16 + restore_count * 8));
					restore_count += 2;
				} else if ((inst->opcode == A64_LDR || inst->opcode == A64_LDR_FP) &&
					   inst->op[1].u.mem.base == A64_X29 &&
					   inst->op[0].u.reg != A64_X0) {
					CHECK_I64(inst->op[1].u.mem.disp, (int64_t)(16 + restore_count * 8));
					restore_count++;
				}
			}

			expected_saves = gpr_count + fpr_count;
			CHECK_U64(save_count, expected_saves);
			CHECK_U64(restore_count, expected_saves);

			fixture_close(&plain);
			fixture_close(&fx);
		}
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_opcode_names();
	test_a64_frame_leaf();
	test_a64_frame_record_at_bottom();
	test_a64_frame_slots_alignment();
	test_a64_frame_callee_saved_gpr_fpr();
	test_a64_frame_paired_saves();
	test_a64_frame_outgoing_area();
	test_a64_frame_alloca();
	test_a64_frame_varargs_save_areas();
	test_a64_frame_large_offset_uses_x15();
	test_a64_frame_large_frame_adjust();
	test_a64_spill_code_gpr_fpr();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

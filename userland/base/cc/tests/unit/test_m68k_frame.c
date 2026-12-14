/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k frame and spill code.
 *
 * Each test builds an allocated machine function by hand, lays out its frame
 * with m68k_finish_frame and prints every instruction as "block: OPCODE
 * operands" (source first, as in the text; "%name.N" a register accessed with
 * N bytes, "[%base+disp].N" memory, "$n" an immediate, "$0xN" the register mask
 * of movem) for comparison with lines written by hand.  The offsets are
 * derived from the frame layout rules: the saved a6 at [a6], the preserved
 * registers below it in the order of their numbers (d2..d7, then a2..a5) as
 * one movem, the slots below those from the largest alignment down, and the
 * arguments of calls at a7.  link reserves the saves, the slots and the
 * largest argument area, a multiple of 4; a function that holds nothing in
 * its frame still links with an amount of 0, since a6 is the frame pointer
 * of every function.
 *
 * The bit of a register in the movem mask is its number: d0 is bit 0, d7 bit
 * 7, a0 bit 8 and a5 bit 13.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[M68K_OP_LIMIT] = {
	"?",
	"MOVE", "MOVEQ", "MOVEA", "LEA", "PEA", "CLR",
	"ADD", "ADDX", "SUB", "SUBX", "AND", "OR", "EOR", "NOT", "NEG", "NEGX",
	"MULS", "MULU", "DIVS", "DIVU", "DIVSL", "DIVUL",
	"LSL", "LSR", "ASR", "EXT", "EXTB", "SWAP",
	"CMP", "CMPA", "TST", "SCC",
	"BCC", "BRA", "JMP_TABLE", "JT_TARGET", "BSR", "JSR", "RTS",
	"LINK", "UNLK", "MOVEM", "ALLOCA_ADDR", "SP_ADJUST",
	"FMOVE", "FARITH", "FNEG", "FCMP", "FBCC", "FSCC", "FMOVE_FPCR"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[M68K_REG_LIMIT] = {
	"?",
	"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
	"a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
	"fp0", "fp1", "fp2", "fp3", "fp4", "fp5", "fp6", "fp7",
	"fpcr", "pc"
};

/* A machine function and its arena. */
struct frame_fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	uint32_t call_symbol;
};

/* Writes one operand of an instruction; the immediate of movem is a register mask, written in hexadecimal. */
static void
print_operand(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_inst *inst,
	const struct cg_operand *operand)
{
	const struct ir_symbol *symbol;

	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		zc_buf_printf(out, "%%%s.%u", register_names[operand->u.reg], operand->size);
		break;

	case CG_OPD_IMM:
		if (inst->opcode == M68K_MOVEM)
			zc_buf_printf(out, "$0x%lx", (unsigned long)operand->u.imm);
		else
			zc_buf_printf(out, "$%ld", (long)operand->u.imm);

		break;

	case CG_OPD_MEM:
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "[s%ld%+ld].%u", (long)operand->u.mem.slot, (long)operand->u.mem.disp, operand->size);
		else
			zc_buf_printf(out, "[%%%s%+ld].%u", register_names[operand->u.mem.base], (long)operand->u.mem.disp, operand->size);

		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		zc_buf_printf(out, "$%s", symbol->name);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes one instruction as "block: OPCODE operands". */
static void
print_instruction(
	struct zc_buf *out,
	const struct ir_module *module,
	uint32_t block_number,
	const struct cg_inst *inst)
{
	unsigned position;

	zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_names[inst->opcode]);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (position == 0)
			zc_buf_putc(out, ' ');
		else
			zc_buf_puts(out, ", ");

		print_operand(out, module, inst, &inst->op[position]);
	}

	zc_buf_putc(out, '\n');
}

/* Writes the whole machine function, one instruction a line, with a NUL at the end. */
static void
print_function(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_func *func)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* Each block in order, each instruction of it in order. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++)
			print_instruction(out, module, block_number, cg_inst_at(block, inst_number));
	}

	/* Ends the text so that it can be compared as a string. */
	zc_buf_putc(out, 0);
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

/* Starts an empty machine function named "f" and a module with a function to call. */
static void
fixture_open(
	struct frame_fixture *fx)
{
	/* The diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_m68k_frame", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_m68k, &fx->diag);
	fx->call_symbol = ir_symbol_get(&fx->module, "g", IR_SYM_FUNCTION);
	cg_func_init(&fx->func, &fx->arena, "f");
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct frame_fixture *fx)
{
	/* The machine function first, since its arena holds the tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Appends a two-operand instruction to a block. */
static void
add2(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 2, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends a one-operand instruction to a block. */
static void
add1(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 1, NULL);
	inst->op[0] = first;
}

/* Appends a call that builds stack_bytes of arguments. */
static void
add_call(
	const struct frame_fixture *fx,
	struct cg_block *block,
	uint64_t stack_bytes)
{
	struct cg_inst *inst;

	inst = cg_append(block, M68K_JSR, 3, NULL);
	inst->op[0] = cg_opd_sym(fx->call_symbol + 1, 0, CG_REF_CALL);
	inst->op[1] = cg_opd_imm((int64_t)stack_bytes, 4);
	inst->op[2] = cg_opd_imm(0, 4);
}

/* Appends a two-way branch on the equal condition and a jump. */
static void
add_branch(
	struct cg_block *block,
	uint32_t taken,
	uint32_t fallen)
{
	add2(block, M68K_BCC, cg_opd_imm(M68K_CC_EQ, 4), cg_opd_block(taken));
	add1(block, M68K_BRA, cg_opd_block(fallen));
}

/* Returns the bit of a register in the used-callee-saved word of a function. */
static uint64_t
saved_bit(
	cg_reg reg)
{
	return (uint64_t)1 << reg;
}

/* Lays out the frame of a fixture's function, checks the result against the rules of an allocated function and compares it with the lines (ended by NULL). */
static void
expect_frame(
	const char *name,
	struct frame_fixture *fx,
	const char *const *lines)
{
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;
	int status;

	/* The machine function as the allocator leaves it: flow graph known, then the frame is laid out. */
	cg_func_compute_cfg(&fx->func, &m68k_cg_target_ops);
	m68k_finish_frame(&fx->func);
	status = cg_verify(&fx->func, &m68k_cg_target_ops, 1, &fx->diag);
	CHECK_I64(status, 0);

	/* The text of the function. */
	zc_buf_init(&actual);
	print_function(&actual, &fx->module, &fx->func);

	/* The text written by hand. */
	zc_buf_init(&expected);
	for (number = 0;
	     lines[number] != NULL;
	     number++) {
		zc_buf_puts(&expected, lines[number]);
		zc_buf_putc(&expected, '\n');
	}

	zc_buf_putc(&expected, 0);
	compare_text(name, (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
}

/* Checks a function with nothing to keep: it links with 0 and has no save. */
static void
test_frame_leaf_no_slots(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $0",
		"0: MOVEQ $7, %d0.4",
		"0: UNLK %a6.4",
		"0: RTS $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The caller-saved registers d0, d1, a0 and a1 are saved by nobody, whatever the allocation says. */
	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D0) | saved_bit(M68K_D1) | saved_bit(M68K_A0) | saved_bit(M68K_A1);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVEQ, cg_opd_imm(7, 4), cg_opd_reg(M68K_D0, 4));
	add1(block, M68K_RTS, cg_opd_imm(1, 4));
	expect_frame("leaf", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks the slot offsets of slots of alignment 4, 2 and 1.
 *
 * The slots are placed from the lowest address up by alignment, the largest
 * first: the 4-byte slot at 0, the 2-byte slot at 4 and the byte at 6, 7
 * bytes in all.  The area is rounded to 8 and lies below a6, so the offsets
 * from a6 are -8, -4 and -2, and the frame is 8.
 */
static void
test_frame_slots_alignment(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-8",
		"0: MOVE %d0.1, [%a6-2].1",
		"0: MOVE %d0.4, [%a6-8].4",
		"0: MOVE %d0.2, [%a6-4].2",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t byte_slot;
	uint32_t long_slot;
	uint32_t word_slot;

	fixture_open(&fx);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	long_slot = cg_slot_new(&fx.func, 4, 4);
	word_slot = cg_slot_new(&fx.func, 2, 2);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 1), cg_opd_slot(byte_slot, 0, 1));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(long_slot, 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 2), cg_opd_slot(word_slot, 0, 2));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("alignment", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks a slot of 8 bytes with an alignment of 4 (a floating point slot) and the displacement inside a slot.
 *
 * The 4-byte slot is at 0 and the 8-byte slot at 4, 12 bytes in all, so the
 * offsets are -12 and -8, and an access 4 bytes into the second is at -4.
 */
static void
test_frame_slots_word_aligned(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-12",
		"0: MOVE %d0.4, [%a6-12].4",
		"0: MOVE %d0.4, [%a6-8].4",
		"0: MOVE %d0.4, [%a6-4].4",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t first_slot;
	uint32_t second_slot;

	fixture_open(&fx);
	first_slot = cg_slot_new(&fx.func, 4, 4);
	second_slot = cg_slot_new(&fx.func, 8, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(first_slot, 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(second_slot, 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(second_slot, 4, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("word aligned", &fx, expected);
	fixture_close(&fx);
}

/* Checks a frame of a megabyte and the link amount that is no longer a word. */
static void
test_frame_large(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-1048576",
		"0: LEA [%a6-1048576].4, %a0.4",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 1048576, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_LEA, cg_opd_slot(slot, 0, 4), cg_opd_reg(M68K_A0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("large", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks the saves of the callee-saved registers the allocation used.
 *
 * d2 (bit 2) and a3 (bit 11) make the mask 0x804 and 8 bytes of saves; one
 * movem at a6 - 8 stores them, d2 at the lowest address, and the same movem
 * restores them before unlk.  With a 4-byte slot the area is 8 + 4 = 12 deep
 * and the slot is below the saves at -12.  With a 1-byte slot and a single
 * saved register the area is 4 + 1 rounded to 8.  All of d2..d7 and a2..a5
 * make the mask 0x3cfc and 40 bytes.
 */
static void
test_frame_callee_saved(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-8",
		"0: MOVEM $0x804, [%a6-8].4",
		"0: MOVEQ $1, %d2.4",
		"0: MOVEM [%a6-8].4, $0x804",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_slot[] = {
		"0: LINK %a6.4, $-12",
		"0: MOVEM $0x804, [%a6-8].4",
		"0: MOVE %d0.4, [%a6-12].4",
		"0: MOVEM [%a6-8].4, $0x804",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_byte[] = {
		"0: LINK %a6.4, $-8",
		"0: MOVEM $0x10, [%a6-4].4",
		"0: MOVE %d0.1, [%a6-8].1",
		"0: MOVEM [%a6-4].4, $0x10",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_all[] = {
		"0: LINK %a6.4, $-40",
		"0: MOVEM $0x3cfc, [%a6-40].4",
		"0: MOVEM [%a6-40].4, $0x3cfc",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D2) | saved_bit(M68K_A3);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVEQ, cg_opd_imm(1, 4), cg_opd_reg(M68K_D2, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("saves", &fx, expected);
	fixture_close(&fx);

	/* A slot goes below the saves, not over them. */
	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D2) | saved_bit(M68K_A3);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot, 0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("saves and a slot", &fx, expected_slot);
	fixture_close(&fx);

	/* The area is rounded to 4 after the saves, so a single byte takes a whole word. */
	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D4);
	slot = cg_slot_new(&fx.func, 1, 1);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 1), cg_opd_slot(slot, 0, 1));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("a byte below a save", &fx, expected_byte);
	fixture_close(&fx);

	/* Every preserved register: d2..d7 and a2..a5. */
	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D2) | saved_bit(M68K_D3) | saved_bit(M68K_D4) | saved_bit(M68K_D5) |
		saved_bit(M68K_D6) | saved_bit(M68K_D7) | saved_bit(M68K_A2) | saved_bit(M68K_A3) |
		saved_bit(M68K_A4) | saved_bit(M68K_A5) | saved_bit(M68K_A6) | saved_bit(M68K_A7);
	block = cg_block_new(&fx.func);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("all saves", &fx, expected_all);
	fixture_close(&fx);
}

/*
 * Checks that a register an instruction names is saved though the allocation did not record it.
 *
 * The lowering fixes some registers (d1 for a remainder, a0 for a hidden
 * result); the ones among them that a call preserves must be saved.  d3 (bit
 * 3) is named as a register, a2 (bit 10) as the base of a memory operand and
 * a1 as the index of one (a1 is not preserved: nothing is saved for it).
 */
static void
test_frame_fixed_register_saved(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-8",
		"0: MOVEM $0x408, [%a6-8].4",
		"0: MOVE %d3.4, %d0.4",
		"0: MOVE [%a2+0].4, [%a0+4].4",
		"0: MOVE [%a0+0].4, %d0.4",
		"0: MOVEM [%a6-8].4, $0x408",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_none[] = {
		"0: LINK %a6.4, $0",
		"0: MOVE %d1.4, %d0.4",
		"0: MOVE %a6.4, %d0.4",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D3, 4), cg_opd_reg(M68K_D0, 4));
	add2(block, M68K_MOVE, cg_opd_mem(M68K_A2, CG_REG_NONE, 1, 0, 4), cg_opd_mem(M68K_A0, CG_REG_NONE, 1, 4, 4));
	add2(block, M68K_MOVE, cg_opd_mem(M68K_A0, M68K_A1, 1, 0, 4), cg_opd_reg(M68K_D0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("fixed registers", &fx, expected);
	fixture_close(&fx);

	/* Caller-saved registers and the frame pointer are saved by nobody. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D1, 4), cg_opd_reg(M68K_D0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_A6, 4), cg_opd_reg(M68K_D0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("no fixed saves", &fx, expected_none);
	fixture_close(&fx);
}

/*
 * Checks that a spill slot saves the four scratch registers.
 *
 * d6, d7, a4 and a5 (bits 6, 7, 12 and 13, mask 0x30c0) are the registers the
 * spill code uses, so a function with a spill slot saves them though the
 * allocation names none: 16 bytes of saves and the 4-byte slot below them make
 * 20.  A slot that is not a spill slot saves nothing of them.
 */
static void
test_frame_spill_saves_scratch(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-20",
		"0: MOVEM $0x30c0, [%a6-16].4",
		"0: MOVEM [%a6-20].4, $0x40",
		"0: MOVEM $0x40, [%a6-20].4",
		"0: MOVEM [%a6-16].4, $0x30c0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_plain[] = {
		"0: LINK %a6.4, $-4",
		"0: MOVE %d0.4, [%a6-4].4",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	cg_slot_at(&fx.func, slot)->is_spill = 1;
	block = cg_block_new(&fx.func);
	m68k_spill_code(&fx.func, &block->insts, M68K_D6, M68K_CLASS_DATA, (int32_t)slot, 1);
	m68k_spill_code(&fx.func, &block->insts, M68K_D6, M68K_CLASS_DATA, (int32_t)slot, 0);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("spill saves", &fx, expected);
	fixture_close(&fx);

	/* A slot that is not a spill slot saves none of them. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot, 0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("no spill", &fx, expected_plain);
	fixture_close(&fx);
}

/*
 * Checks the outgoing argument area.
 *
 * The area is the largest the calls need: 16, 48 and 0 make 48, which link
 * reserves below the slots (here none).  A call that needs no argument leaves
 * the frame at 0, since no alignment padding is wanted.
 */
static void
test_frame_outgoing_area(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-48",
		"0: JSR $g, $16, $0",
		"0: JSR $g, $48, $0",
		"0: JSR $g, $0, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_empty[] = {
		"0: LINK %a6.4, $0",
		"0: JSR $g, $0, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_slot[] = {
		"0: LINK %a6.4, $-28",
		"0: MOVE %d0.4, [%a6-4].4",
		"0: JSR $g, $24, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_first[] = {
		"0: LINK %a6.4, $-16",
		"0: JSR $g, $16, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/* A call that is the very first instruction of the function is counted as well. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_call(&fx, block, 16);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("call first", &fx, expected_first);
	fixture_close(&fx);

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_call(&fx, block, 16);
	add_call(&fx, block, 48);
	add_call(&fx, block, 0);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("outgoing", &fx, expected);
	fixture_close(&fx);

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_call(&fx, block, 0);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("empty call", &fx, expected_empty);
	fixture_close(&fx);

	/* The slot and the arguments add up: 4 + 24. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot, 0, 4));
	add_call(&fx, block, 24);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("slot and arguments", &fx, expected_slot);
	fixture_close(&fx);
}

/*
 * Checks the address of a stack allocation.
 *
 * The block starts at a7 above the arguments of the calls, which are built at
 * a7 itself: with an argument area of 32 the address is a7 + 32, written as a
 * copy of a7 and an add.  Without any call the address is a7.
 */
static void
test_frame_alloca(void)
{
	static const char *const expected_with_call[] = {
		"0: LINK %a6.4, $-32",
		"0: SUB %d1.4, %a7.4",
		"0: MOVE %a7.4, %d0.4",
		"0: ADD $32, %d0.4",
		"0: JSR $g, $32, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_without_call[] = {
		"0: LINK %a6.4, $-4",
		"0: MOVEM $0x8, [%a6-4].4",
		"0: SUB %d1.4, %a7.4",
		"0: MOVE %a7.4, %d0.4",
		"0: MOVEM [%a6-4].4, $0x8",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	fx.func.needs_frame_pointer = 1;
	block = cg_block_new(&fx.func);
	add2(block, M68K_SUB, cg_opd_reg(M68K_D1, 4), cg_opd_reg(M68K_A7, 4));
	add1(block, M68K_ALLOCA_ADDR, cg_opd_reg(M68K_D0, 4));
	add_call(&fx, block, 32);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("alloca with a call", &fx, expected_with_call);
	fixture_close(&fx);

	/* With no call the address is a7 itself; the saves are addressed from a6, which does not move with a7. */
	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D3);
	block = cg_block_new(&fx.func);
	add2(block, M68K_SUB, cg_opd_reg(M68K_D1, 4), cg_opd_reg(M68K_A7, 4));
	add1(block, M68K_ALLOCA_ADDR, cg_opd_reg(M68K_D0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("alloca without a call", &fx, expected_without_call);
	fixture_close(&fx);
}

/*
 * Checks that every return gets its epilogue, in every block.
 *
 * Block 0 branches to block 1 or 2, and both return; both get the restore of
 * the saved d4 (bit 4, mask 0x10) and the unlk.
 */
static void
test_frame_later_blocks(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-4",
		"0: MOVEM $0x10, [%a6-4].4",
		"0: BCC $7, b1",
		"0: BRA b2",
		"1: MOVEM [%a6-4].4, $0x10",
		"1: UNLK %a6.4",
		"1: RTS $0",
		"2: MOVEM [%a6-4].4, $0x10",
		"2: UNLK %a6.4",
		"2: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *entry;
	struct cg_block *first;
	struct cg_block *second;

	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D4);
	entry = cg_block_new(&fx.func);
	first = cg_block_new(&fx.func);
	second = cg_block_new(&fx.func);
	add_branch(entry, 1, 2);
	add1(first, M68K_RTS, cg_opd_imm(0, 4));
	add1(second, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("later blocks", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks a block that starts with a return and one that starts with a stack allocation address.
 *
 * The prologue goes in front of whatever the entry block starts with: link,
 * the saves, then the instruction.
 */
static void
test_frame_first_instruction(void)
{
	static const char *const expected_return[] = {
		"0: LINK %a6.4, $0",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const char *const expected_alloca[] = {
		"0: LINK %a6.4, $0",
		"0: MOVE %a7.4, %d0.4",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("return first", &fx, expected_return);
	fixture_close(&fx);

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, M68K_ALLOCA_ADDR, cg_opd_reg(M68K_D0, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("alloca first", &fx, expected_alloca);
	fixture_close(&fx);
}

/*
 * Checks a slot above 4 in size together with saves and a call, so that the sum rounds.
 *
 * 6 bytes of one slot of alignment 2 make an area of 6, and two saves (8) make
 * 14, rounded to 16 (the offset of the slot is -16 + 0, so it stays 2-aligned
 * and below the saves); a call of 6 bytes (not a multiple of 4: the isel gives
 * multiples, but the frame must stay a multiple of 4) adds to 22 and rounds to 24.
 */
static void
test_frame_rounding(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-24",
		"0: MOVEM $0xc, [%a6-8].4",
		"0: MOVE %d0.2, [%a6-16].2",
		"0: JSR $g, $6, $0",
		"0: MOVEM [%a6-8].4, $0xc",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	fixture_open(&fx);
	fx.func.used_callee_saved = saved_bit(M68K_D2) | saved_bit(M68K_D3);
	slot = cg_slot_new(&fx.func, 6, 2);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 2), cg_opd_slot(slot, 0, 2));
	add_call(&fx, block, 6);
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("rounding", &fx, expected);
	fixture_close(&fx);
}

/* Checks that an instruction the frame has nothing to do with is left as it is, including the adjustment of a7. */
static void
test_frame_passthrough(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $0",
		"0: SP_ADJUST $-8",
		"0: SP_ADJUST $8",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, M68K_SP_ADJUST, cg_opd_imm(-8, 4));
	add1(block, M68K_SP_ADJUST, cg_opd_imm(8, 4));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("pass through", &fx, expected);
	fixture_close(&fx);
}

/*
 * Checks the spill loads and stores.
 *
 * A data register is moved with movem (which leaves the condition codes alone) with a one-register mask,
 * d3 -> bit 3 (0x8), d7 -> 0x80; an address register is loaded with movea and stored with movem, a0 -> bit 8
 * (0x100), a5 -> bit 13 (0x2000).  Each goes to the end of the list.
 */
static void
test_spill_code(void)
{
	static const char *const expected_lines[] = {
		"0: RTS $0",
		"0: MOVEM [s3+0].4, $0x8",
		"0: MOVEM $0x80, [s3+0].4",
		"0: MOVEA [s0+0].4, %a0.4",
		"0: MOVEM $0x2000, [s7+0].4",
		"0: MOVEM $0x100, [s1+0].4",
		NULL
	};
	struct frame_fixture fx;
	struct zc_vec insts;
	struct cg_inst *inst;
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;
	uint32_t inst_number;

	/* The instruction list starts with one instruction, which the spill code must leave where it is and add after. */
	fixture_open(&fx);
	zc_vec_init(&insts, sizeof(struct cg_inst));
	inst = zc_vec_push(&insts);
	inst->opcode = M68K_RTS;
	inst->operand_count = 1;
	inst->op[0] = cg_opd_imm(0, 4);

	/* A load reads the slot into the register and a store writes the register into the slot, one word each. */
	m68k_spill_code(&fx.func, &insts, M68K_D3, M68K_CLASS_DATA, 3, 1);
	CHECK_U64(insts.count, 2);
	m68k_spill_code(&fx.func, &insts, M68K_D7, M68K_CLASS_DATA, 3, 0);
	m68k_spill_code(&fx.func, &insts, M68K_A0, M68K_CLASS_ADDR, 0, 1);
	m68k_spill_code(&fx.func, &insts, M68K_A5, M68K_CLASS_ADDR, 7, 0);
	m68k_spill_code(&fx.func, &insts, M68K_A0, M68K_CLASS_ADDR, 1, 0);
	CHECK_U64(insts.count, 6);

	zc_buf_init(&actual);
	for (inst_number = 0;
	     inst_number < insts.count;
	     inst_number++)
		print_instruction(&actual, &fx.module, 0, (const struct cg_inst *)zc_vec_at(&insts, inst_number));

	zc_buf_putc(&actual, 0);
	zc_buf_init(&expected);
	for (number = 0;
	     expected_lines[number] != NULL;
	     number++) {
		zc_buf_puts(&expected, expected_lines[number]);
		zc_buf_putc(&expected, '\n');
	}

	zc_buf_putc(&expected, 0);
	compare_text("spill list", (const char *)actual.data, (const char *)expected.data);
	zc_buf_free(&actual);
	zc_buf_free(&expected);
	zc_vec_free(&insts);
	fixture_close(&fx);
}

/* Checks that no spill instruction names a register, so that a spill between a compare and a branch cannot change what they read. */
static void
test_spill_keeps_flags(void)
{
	struct frame_fixture fx;
	struct zc_vec insts;
	struct cg_inst *inst;
	struct cg_operand_info info;
	uint32_t inst_number;
	cg_reg reg;
	unsigned reg_class;
	int is_load;

	/* Each register of each class, loaded and stored. */
	fixture_open(&fx);
	zc_vec_init(&insts, sizeof(struct cg_inst));
	for (reg = M68K_D0;
	     reg <= M68K_A7;
	     reg++) {
		reg_class = M68K_CLASS_DATA;
		if (reg >= M68K_A0)
			reg_class = M68K_CLASS_ADDR;

		for (is_load = 0;
		     is_load < 2;
		     is_load++)
			m68k_spill_code(&fx.func, &insts, reg, reg_class, 0, is_load);
	}

	/* None is a move, which would set the condition codes; each is a movem or the movea load of an address register. */
	CHECK_U64(insts.count, 32);
	for (inst_number = 0;
	     inst_number < insts.count;
	     inst_number++) {
		inst = zc_vec_at(&insts, inst_number);
		CHECK(inst->opcode == M68K_MOVEM || inst->opcode == M68K_MOVEA);
		CHECK(inst->opcode != M68K_MOVE);
		m68k_operand_info(inst, &info);
		CHECK_I64(info.is_terminator, 0);
		CHECK_I64(info.is_call, 0);
	}

	zc_vec_free(&insts);
	fixture_close(&fx);
}

/*
 * Checks the frame of slots the selection made for over-aligned objects: each has the alignment less 2 bytes more than
 * its object and is laid out aligned to 4, and the rounded objects fit their slots without touching the others, whatever
 * a multiple of 2 a6 is.
 *
 * The slots, as the selection makes them: A holds 8 bytes aligned to 8 (14 bytes), B 4 bytes aligned to 4, C 4 bytes
 * aligned to 16 (18 bytes) and D one byte.  They are placed A at 0, B at 16, C at 20 and D at 38; the area ends at 39 and
 * starts 40 below a6, so the offsets are -40, -24, -20 and -2 and the frame is 40 bytes.
 */
static void
test_overaligned_frame(void)
{
	static const char *const expected[] = {
		"0: LINK %a6.4, $-40",
		"0: MOVE %d0.4, [%a6-40].4",
		"0: MOVE %d0.4, [%a6-24].4",
		"0: MOVE %d0.4, [%a6-20].4",
		"0: MOVE %d0.1, [%a6-2].1",
		"0: UNLK %a6.4",
		"0: RTS $0",
		NULL
	};
	static const uint64_t object_size[4] = { 8, 4, 4, 1 };
	static const unsigned object_align[4] = { 8, 4, 16, 1 };
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot[4];
	uint32_t start[4];
	uint32_t end[4];
	uint32_t frame;
	unsigned bias;
	unsigned number;
	unsigned other;

	fixture_open(&fx);
	slot[0] = cg_slot_new(&fx.func, 14, 4);
	slot[1] = cg_slot_new(&fx.func, 4, 4);
	slot[2] = cg_slot_new(&fx.func, 18, 4);
	slot[3] = cg_slot_new(&fx.func, 1, 1);
	block = cg_block_new(&fx.func);
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot[0], 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot[1], 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 4), cg_opd_slot(slot[2], 0, 4));
	add2(block, M68K_MOVE, cg_opd_reg(M68K_D0, 1), cg_opd_slot(slot[3], 0, 1));
	add1(block, M68K_RTS, cg_opd_imm(0, 4));
	expect_frame("over-aligned slots", &fx, expected);

	/* Every a6 a multiple of 2 gives rounded objects that sit inside their slots and apart from each other. */
	CHECK_I64(cg_slot_at(&fx.func, slot[0])->offset, -40);
	CHECK_I64(cg_slot_at(&fx.func, slot[1])->offset, -24);
	CHECK_I64(cg_slot_at(&fx.func, slot[2])->offset, -20);
	CHECK_I64(cg_slot_at(&fx.func, slot[3])->offset, -2);
	for (bias = 0;
	     bias < 32;
	     bias += 2) {
		frame = 0x10000U + bias;
		for (number = 0;
		     number < 4;
		     number++) {
			start[number] = frame + (uint32_t)cg_slot_at(&fx.func, slot[number])->offset;
			end[number] = start[number] + (uint32_t)cg_slot_at(&fx.func, slot[number])->size;

			/* The object: the slot's start, rounded up to the object's alignment when that is more than 4 (the others are used where they are). */
			if (object_align[number] > 4) {
				start[number] = (start[number] + object_align[number] - 1) & ~((uint32_t)object_align[number] - 1);
				CHECK_U64(start[number] % object_align[number], 0);
			}

			CHECK(start[number] + object_size[number] <= end[number]);
			CHECK(start[number] + object_size[number] <= frame);
		}

		for (number = 0;
		     number < 4;
		     number++) {
			for (other = number + 1;
			     other < 4;
			     other++)
				CHECK(start[number] + object_size[number] <= start[other] || start[other] + object_size[other] <= start[number]);
		}
	}

	fixture_close(&fx);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_frame_leaf_no_slots();
	test_frame_slots_alignment();
	test_frame_slots_word_aligned();
	test_frame_large();
	test_frame_callee_saved();
	test_frame_fixed_register_saved();
	test_frame_spill_saves_scratch();
	test_frame_outgoing_area();
	test_frame_alloca();
	test_frame_later_blocks();
	test_frame_first_instruction();
	test_frame_rounding();
	test_frame_passthrough();
	test_spill_code();
	test_spill_keeps_flags();
	test_overaligned_frame();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

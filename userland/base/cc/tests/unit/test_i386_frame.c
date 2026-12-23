/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 frame and spill code.
 *
 * Each test builds an allocated machine function by hand, lays out its frame
 * with i386_finish_frame and prints every instruction as "block: OPCODE
 * operands" (destination first; "%name.N" a register accessed with N bytes,
 * "[%base+disp].N" memory, "$n" an immediate) for comparison with lines written
 * by hand.  The offsets are derived from the frame layout rules: the saved
 * ebp at [ebp], the preserved registers below it in the order of their
 * numbers (ebx, esi, edi), the slots below those from the largest alignment
 * down, and the arguments of calls at esp.  A slot is aligned to 4 at most,
 * since the entry keeps esp only a multiple of 4 and the selection rounds the
 * address of a slot that wants more.  The size subtracted from esp is 8 more
 * than a multiple of 16, so that esp is a multiple of 16 at a call when the
 * entry had esp + 4 a multiple of 16; a function that makes no call and holds
 * nothing in its frame subtracts nothing.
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
#include "i386/i386.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[I386_OP_LIMIT] = {
	"?",
	"MOV", "MOVSX", "MOVZX", "LEA",
	"ADD", "ADC", "SUB", "SBB", "AND", "OR", "XOR", "CMP", "TEST",
	"IMUL2", "IMUL3", "MUL1", "NEG", "NOT", "SHL", "SHR", "SAR", "SHLD", "SHRD",
	"CLTD", "IDIV", "DIV", "SETCC",
	"JCC", "JMP", "JMP_TABLE", "JT_TARGET", "CALL", "RET", "RET_POP",
	"PUSH", "POP", "ALLOCA_ADDR", "SP_ADJUST",
	"FLD", "FSTP", "FILD", "FISTP", "FARITH", "FCHS",
	"FUCOMPP", "FNSTSW_AX", "SAHF", "FUCOMIP", "FPOP", "FNSTCW", "FLDCW",
	"GOT_BASE",
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_CMPXCHG8B", "LOCK_ARITH",
	"ATOMIC8"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[9] = {
	"?", "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"
};

/* A machine function and its arena. */
struct frame_fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	uint32_t call_symbol;
};

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_operand *operand)
{
	const struct ir_symbol *symbol;

	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		zc_buf_printf(out, "%%%s.%u", register_names[operand->u.reg], operand->size);
		break;

	case CG_OPD_IMM:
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

/* Writes the instructions of a list, one a line, as "block: OPCODE operands". */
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

		print_operand(out, module, &inst->op[position]);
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
	zc_diag_init(&fx->diag, "test_i386_frame", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_i386, &fx->diag);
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
	add2(block, I386_CALL, cg_opd_sym(fx->call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm((int64_t)stack_bytes, 4));
}

/* Appends a two-way branch on the equal condition and a jump. */
static void
add_branch(
	struct cg_block *block,
	uint32_t taken,
	uint32_t fallen)
{
	add2(block, I386_JCC, cg_opd_imm(I386_CC_E, 4), cg_opd_block(taken));
	add1(block, I386_JMP, cg_opd_block(fallen));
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
	cg_func_compute_cfg(&fx->func, &i386_cg_target_ops);
	i386_finish_frame(&fx->func);
	status = cg_verify(&fx->func, &i386_cg_target_ops, 1, &fx->diag);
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

/* Checks a function with nothing to keep: it has no subtraction and no slot. */
static void
test_frame_leaf_no_slots(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: MOV %eax.4, $7",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* No slot, no call and no preserved register: the frame is nothing, so there is no subtraction from esp. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_imm(7, 4));
	add1(block, I386_RET, cg_opd_imm(1, 4));
	expect_frame("leaf", &fx, expected);
	fixture_close(&fx);
}

/* Checks the offsets of slots of different sizes and alignments, up to 4. */
static void
test_frame_slots_alignment(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $56",
		"0: MOV [%ebp-4].1, %eax.1",
		"0: MOV [%ebp-52].4, %eax.4",
		"0: MOV [%ebp-44].4, %eax.4",
		"0: MOV %eax.4, [%ebp-32].4",
		"0: MOV [%ebp-12].4, %eax.4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t byte_slot;
	uint32_t quad_slot;
	uint32_t word_slot;
	uint32_t wide_slot;
	uint32_t second_quad_slot;

	/*
	 * Five slots of sizes and alignments 1/1, 8/4, 4/4, 28/4 and 8/4 (the
	 * 28 bytes are what a 16-byte slot aligned to 16 becomes, with room to
	 * round its address up).  The largest alignment goes lowest, equal
	 * alignments in the order of their numbers: 8 at 0, 4 at 8, 28 at 12, 8 at
	 * 40 and the byte at 48, ending at 49.  The area starts 52 below ebp (49
	 * rounded up to a word), so the offsets are -52, -44, -40, -12 and -4.  The
	 * frame is 56, which is 8 above 48.
	 */
	fixture_open(&fx);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	quad_slot = cg_slot_new(&fx.func, 8, 4);
	word_slot = cg_slot_new(&fx.func, 4, 4);
	wide_slot = cg_slot_new(&fx.func, 28, 4);
	second_quad_slot = cg_slot_new(&fx.func, 8, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(byte_slot, 0, 1), cg_opd_reg(I386_EAX, 1));
	add2(block, I386_MOV, cg_opd_slot(quad_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add2(block, I386_MOV, cg_opd_slot(word_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_slot(wide_slot, 8, 4));
	add2(block, I386_MOV, cg_opd_slot(second_quad_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("slots", &fx, expected);

	/* Every slot sits at a multiple of its own alignment from ebp. */
	CHECK_I64(cg_slot_at(&fx.func, quad_slot)->offset, -52);
	CHECK_I64(cg_slot_at(&fx.func, word_slot)->offset, -44);
	CHECK_I64(cg_slot_at(&fx.func, wide_slot)->offset, -40);
	CHECK_I64(cg_slot_at(&fx.func, second_quad_slot)->offset, -12);
	CHECK_I64(cg_slot_at(&fx.func, byte_slot)->offset, -4);
	fixture_close(&fx);
}

/* Checks the usual slots of 4 and 8 bytes aligned to 4, which round the frame up without a call. */
static void
test_frame_slots_word_aligned(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-16].4, %eax.4",
		"0: MOV [%ebp-12].4, %eax.4",
		"0: MOV [%ebp-8].4, %eax.4",
		"0: MOV [%ebp-4].1, %eax.1",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_one[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-8].4, %eax.4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t word_slot;
	uint32_t double_slot;
	uint32_t byte_slot;

	/*
	 * A word, a double (8 bytes aligned to 4) and a byte: the word at 0, the
	 * double at 4 to 12, the byte at 12, so the area is 13 bytes and starts 16
	 * below ebp.  The offsets are -16, -12 and -4 and the need of 16 rounds up to
	 * a frame of 24 (8 above 16).
	 */
	fixture_open(&fx);
	word_slot = cg_slot_new(&fx.func, 4, 4);
	double_slot = cg_slot_new(&fx.func, 8, 4);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(word_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add2(block, I386_MOV, cg_opd_slot(double_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add2(block, I386_MOV, cg_opd_slot(double_slot, 4, 4), cg_opd_reg(I386_EAX, 4));
	add2(block, I386_MOV, cg_opd_slot(byte_slot, 0, 1), cg_opd_reg(I386_EAX, 1));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("word aligned", &fx, expected);
	fixture_close(&fx);

	/* One slot of 8 bytes aligned to 4 needs exactly 8, the smallest frame there is. */
	fixture_open(&fx);
	double_slot = cg_slot_new(&fx.func, 8, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(double_slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("one double", &fx, expected_one);
	CHECK_I64(cg_slot_at(&fx.func, double_slot)->offset, -8);
	fixture_close(&fx);
}

/* Checks a frame too large for 8 bits of a displacement and of a size (one slot of a mebibyte). */
static void
test_frame_large(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $1048584",
		"0: MOV [%ebp-1048580].4, %eax.4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * A 1048576-byte slot aligned to 4 with a 4-byte one aligned to 4: the area
	 * ends at 1048580, so it starts that far below ebp and the frame is the
	 * next size that is 8 above a multiple of 16, 1048584.
	 */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 1048576, 4);
	cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("large", &fx, expected);
	fixture_close(&fx);
}

/* Checks the saves of the callee-saved registers the allocation used, and only those. */
static void
test_frame_callee_saved(void)
{
	static const char *const expected_two[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV [%ebp-8].4, %edi.4",
		"0: MOV [%ebp-12].4, %eax.4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %edi.4, [%ebp-8].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_three[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV [%ebp-8].4, %esi.4",
		"0: MOV [%ebp-12].4, %edi.4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esi.4, [%ebp-8].4",
		"0: MOV %edi.4, [%ebp-12].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_none[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: MOV %eax.4, $1",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * ebx and edi in use and a slot of 4: the saves are 8 bytes, ebx at -4 and
	 * edi at -8 (register order, skipping esi), the slot below them at -12, and
	 * the 12 needed make a frame of 24.
	 */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_EDI);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("two saves", &fx, expected_two);
	fixture_close(&fx);

	/* All three, and no slot: 12 bytes make a frame of 24 (the least above 12 that is 8 above a multiple of 16), and the saves are restored before the frame is dropped. */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI);
	block = cg_block_new(&fx.func);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("three saves", &fx, expected_three);
	fixture_close(&fx);

	/* The caller-saved registers are not saved, whatever the bits say. */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << I386_EAX) | ((uint64_t)1 << I386_ECX) | ((uint64_t)1 << I386_EDX);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_imm(1, 4));
	add1(block, I386_RET, cg_opd_imm(1, 4));
	expect_frame("caller-saved", &fx, expected_none);
	fixture_close(&fx);
}

/* Checks that a callee-saved register an instruction names is saved though the allocation did not record it. */
static void
test_frame_fixed_register_saved(void)
{
	static const char *const expected_register[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-4].4, %esi.4",
		"0: MOV %esi.4, $1",
		"0: MOV %esi.4, [%ebp-4].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_memory[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV %eax.4, [%ebx+4].4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* A register operand: esi is written, and nothing says the allocation used it. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_ESI, 4), cg_opd_imm(1, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("register operand", &fx, expected_register);
	fixture_close(&fx);

	/* A memory operand's base: ebx is read as a base register. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_mem(I386_EBX, CG_REG_NONE, 1, 4, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("memory base", &fx, expected_memory);
	fixture_close(&fx);
}

/* Checks atomic8 frame: a function with an 8-byte atomic access saves and restores ebx and esi, which the expansion uses, though the allocation did not record them and no instruction names them. */
static void
test_atomic8_frame(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $40",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV [%ebp-8].4, %esi.4",
		"0: ATOMIC8 $3, [%ebp-32].4, [%ebp-24].4, [%ebp-16].4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esi.4, [%ebp-8].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_other[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV [%ebp-8].4, %esi.4",
		"0: ATOMIC8 $0, [%ebp-24].4, [%ebp-16].4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esi.4, [%ebp-8].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t addresses;
	uint32_t value;
	uint32_t result;

	/* Three slots of eight bytes, the operands of a read-modify-write: the saves are 8 bytes and the slots 24, which make 32, and the frame is the next size that is 8 above a multiple of 16, 40. */
	fixture_open(&fx);
	addresses = cg_slot_new(&fx.func, 8, 4);
	value = cg_slot_new(&fx.func, 8, 4);
	result = cg_slot_new(&fx.func, 8, 4);
	block = cg_block_new(&fx.func);
	inst = cg_append(block, I386_ATOMIC8, 4, NULL);
	inst->op[0] = cg_opd_imm(3, 4);
	inst->op[1] = cg_opd_slot(addresses, 0, 4);
	inst->op[2] = cg_opd_slot(value, 0, 4);
	inst->op[3] = cg_opd_slot(result, 0, 4);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("8-byte atomic", &fx, expected);
	fixture_close(&fx);

	/* A load names two slots, and is saved for in the same way. */
	fixture_open(&fx);
	addresses = cg_slot_new(&fx.func, 8, 4);
	result = cg_slot_new(&fx.func, 8, 4);
	block = cg_block_new(&fx.func);
	inst = cg_append(block, I386_ATOMIC8, 3, NULL);
	inst->op[0] = cg_opd_imm(0, 4);
	inst->op[1] = cg_opd_slot(addresses, 0, 4);
	inst->op[2] = cg_opd_slot(result, 0, 4);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("8-byte atomic load", &fx, expected_other);
	fixture_close(&fx);
}

/* Checks the saves of esi and edi that a spill slot calls for. */
static void
test_frame_spill_saves_scratch(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-4].4, %esi.4",
		"0: MOV [%ebp-8].4, %edi.4",
		"0: MOV %esi.4, [%ebp-12].4",
		"0: MOV [%ebp-12].4, %esi.4",
		"0: MOV %esi.4, [%ebp-4].4",
		"0: MOV %edi.4, [%ebp-8].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_plain[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-4].4, %eax.4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * One spill slot, and neither esi nor edi named by the allocation: both are
	 * saved, since the spill code uses them, and the slot is below the saves.
	 * The saves are 8 and the slot 4, 12 in all, a frame of 24.
	 */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	cg_slot_at(&fx.func, slot)->is_spill = 1;
	block = cg_block_new(&fx.func);
	i386_spill_code(&fx.func, &block->insts, I386_ESI, I386_CLASS_GPR, (int32_t)slot, 1);
	i386_spill_code(&fx.func, &block->insts, I386_ESI, I386_CLASS_GPR, (int32_t)slot, 0);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("spill saves", &fx, expected);
	fixture_close(&fx);

	/* A slot that is not a spill slot saves nothing of the scratch registers. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("no spill", &fx, expected_plain);
	fixture_close(&fx);
}

/* Checks the area of the arguments of calls and the alignment of esp at a call. */
static void
test_frame_outgoing_area(void)
{
	static const char *const expected_calls[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $56",
		"0: MOV [%ebp-4].4, %eax.4",
		"0: CALL $g, $16",
		"0: CALL $g, $48",
		"0: CALL $g, $0",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_empty[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: CALL $g, $0",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_sixteen[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: CALL $g, $16",
		"0: SP_ADJUST $-4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * Three calls with 16, 48 and 0 bytes of arguments and one slot of 4: the
	 * area at esp is the largest, 48, and the slot (4 bytes below ebp) and it
	 * make 52, which rounds up to a frame of 56 (8 above 48).
	 */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 4, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add_call(&fx, block, 16);
	add_call(&fx, block, 48);
	add_call(&fx, block, 0);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("outgoing", &fx, expected_calls);
	fixture_close(&fx);

	/* A call with no arguments and nothing else in the frame still needs 8, so that esp is a multiple of 16 at the call. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_call(&fx, block, 0);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("empty call", &fx, expected_empty);
	fixture_close(&fx);

	/* An argument area of 16 and the adjustment after a callee that pops its hidden pointer: 16 rounds up to 24, and the adjustment is left alone. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_call(&fx, block, 16);
	add1(block, I386_SP_ADJUST, cg_opd_imm(-4, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("sixteen", &fx, expected_sixteen);
	fixture_close(&fx);
}

/* Checks the address of a stack allocation. */
static void
test_frame_alloca(void)
{
	static const char *const expected_with_call[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $40",
		"0: SUB %esp.4, %ecx.4",
		"0: LEA %eax.4, [%esp+32].4",
		"0: CALL $g, $32",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	static const char *const expected_without_call[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: SUB %esp.4, %ecx.4",
		"0: LEA %edx.4, [%esp+0].4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/*
	 * The allocated block starts at esp plus the outgoing area, so that the
	 * arguments of a later call, built at esp, do not overlap it: here a call
	 * with 32 bytes of arguments, so the address is esp + 32, and the frame is
	 * 40 (8 above 32).
	 */
	fixture_open(&fx);
	fx.func.needs_frame_pointer = 1;
	block = cg_block_new(&fx.func);
	add2(block, I386_SUB, cg_opd_reg(I386_ESP, 4), cg_opd_reg(I386_ECX, 4));
	add1(block, I386_ALLOCA_ADDR, cg_opd_reg(I386_EAX, 4));
	add_call(&fx, block, 32);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("alloca with a call", &fx, expected_with_call);
	fixture_close(&fx);

	/* With no call the address is esp itself; the saves are addressed from ebp, which does not move with esp, and the frame is 8 so that the blocks stay aligned. */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << I386_EBX;
	block = cg_block_new(&fx.func);
	add2(block, I386_SUB, cg_opd_reg(I386_ESP, 4), cg_opd_reg(I386_ECX, 4));
	add1(block, I386_ALLOCA_ADDR, cg_opd_reg(I386_EDX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("alloca without a call", &fx, expected_without_call);
	fixture_close(&fx);
}

/* Checks a frame whose returns are in blocks other than the entry, and the return that pops the hidden pointer. */
static void
test_frame_later_blocks(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $8",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: JCC $4, b1",
		"0: JMP b2",
		"1: MOV %eax.4, $1",
		"1: MOV %ebx.4, [%ebp-4].4",
		"1: MOV %esp.4, %ebp.4",
		"1: POP %ebp.4",
		"1: RET $1",
		"2: MOV %eax.4, $2",
		"2: MOV %ebx.4, [%ebp-4].4",
		"2: MOV %esp.4, %ebp.4",
		"2: POP %ebp.4",
		"2: RET_POP $4",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* Both blocks return: each gets its own restore and drop of the frame, and only the entry block gets the prologue. */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << I386_EBX;
	block = cg_block_new(&fx.func);
	add_branch(block, 1, 2);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_imm(1, 4));
	add1(block, I386_RET, cg_opd_imm(1, 4));
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_imm(2, 4));
	add1(block, I386_RET_POP, cg_opd_imm(4, 4));
	expect_frame("later blocks", &fx, expected);
	fixture_close(&fx);
}

/* Checks a return and an allocation that are the first instruction of a block other than the entry. */
static void
test_frame_first_instruction(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: JCC $4, b1",
		"0: JMP b2",
		"1: MOV %esp.4, %ebp.4",
		"1: POP %ebp.4",
		"1: RET_POP $4",
		"2: LEA %eax.4, [%esp+16].4",
		"2: CALL $g, $16",
		"2: MOV %esp.4, %ebp.4",
		"2: POP %ebp.4",
		"2: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* The return that pops the hidden pointer is the first instruction of block 1, and the allocation the first of block 2, whose call has 16 bytes of arguments. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add_branch(block, 1, 2);
	block = cg_block_new(&fx.func);
	add1(block, I386_RET_POP, cg_opd_imm(4, 4));
	block = cg_block_new(&fx.func);
	add1(block, I386_ALLOCA_ADDR, cg_opd_reg(I386_EAX, 4));
	add_call(&fx, block, 16);
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("first instruction", &fx, expected);
	fixture_close(&fx);
}

/* Checks a slot of 16 bytes with a save: the slot clears the save and the frame is a size that is 8 above a multiple of 16. */
static void
test_frame_wide_slot_with_save(void)
{
	static const char *const expected[] = {
		"0: PUSH %ebp.4",
		"0: MOV %ebp.4, %esp.4",
		"0: SUB %esp.4, $24",
		"0: MOV [%ebp-4].4, %ebx.4",
		"0: MOV [%ebp-20].4, %eax.4",
		"0: MOV %ebx.4, [%ebp-4].4",
		"0: MOV %esp.4, %ebp.4",
		"0: POP %ebp.4",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * A slot of 16 aligned to 4 and the save of ebx (4): the two need 20, so the
	 * slot starts 20 below ebp, which leaves the save at -4 clear of it (-20 to
	 * -4).  The frame is 24.
	 */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << I386_EBX;
	slot = cg_slot_new(&fx.func, 16, 4);
	block = cg_block_new(&fx.func);
	add2(block, I386_MOV, cg_opd_slot(slot, 0, 4), cg_opd_reg(I386_EAX, 4));
	add1(block, I386_RET, cg_opd_imm(0, 4));
	expect_frame("wide slot", &fx, expected);
	CHECK_I64(cg_slot_at(&fx.func, slot)->offset, -20);
	fixture_close(&fx);
}

/* Checks the spill code: a load and a store of one word that leave the other instructions where they are. */
static void
test_spill_code(void)
{
	static const char *const expected_lines[] = {
		"0: RET $0",
		"0: MOV %ecx.4, [s3+0].4",
		"0: MOV [s3+0].4, %edx.4",
		"0: MOV %esi.4, [s0+0].4",
		"0: MOV [s7+0].4, %edi.4",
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
	inst->opcode = I386_RET;
	inst->operand_count = 1;
	inst->op[0] = cg_opd_imm(0, 4);

	/* A load reads the slot into the register and a store writes the register into the slot, one word each. */
	i386_spill_code(&fx.func, &insts, I386_ECX, I386_CLASS_GPR, 3, 1);
	CHECK_U64(insts.count, 2);
	i386_spill_code(&fx.func, &insts, I386_EDX, I386_CLASS_GPR, 3, 0);
	i386_spill_code(&fx.func, &insts, I386_ESI, I386_CLASS_GPR, 0, 1);
	i386_spill_code(&fx.func, &insts, I386_EDI, I386_CLASS_GPR, 7, 0);
	CHECK_U64(insts.count, 5);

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

/*
 * Runs every test of this program and reports the counts.
 */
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
	test_atomic8_frame();
	test_frame_spill_saves_scratch();
	test_frame_outgoing_area();
	test_frame_alloca();
	test_frame_later_blocks();
	test_frame_first_instruction();
	test_frame_wide_slot_with_save();
	test_spill_code();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

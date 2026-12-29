/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 frame and spill code.
 *
 * Each test builds an allocated machine function by hand, lays out its frame
 * with x64_finish_frame and prints every instruction as "block: OPCODE
 * operands" (destination first; "%name.N" a register accessed with N bytes,
 * "[%base+disp].N" memory, "$n" an immediate) for comparison with lines written
 * by hand.  The offsets are derived from the frame layout rules: the saved
 * rbp at [rbp], the preserved registers below it in the order of their
 * numbers, the slots below those from the largest alignment down, and the
 * arguments of calls at rsp, the whole size a multiple of 16.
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
#include "x86_64/x64.h"

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[X64_OP_LIMIT] = {
	"?",
	"MOV", "MOVABS", "MOVSX", "MOVZX", "ZEXT32", "ZERO", "LEA",
	"ADD", "SUB", "AND", "OR", "XOR", "CMP", "TEST",
	"IMUL2", "IMUL3", "NEG", "NOT", "SHL", "SHR", "SAR",
	"CQTO", "CLTD", "IDIV", "DIV", "SETCC",
	"JCC", "JMP", "JMP_TABLE", "JT_TARGET", "CALL", "RET",
	"PUSH", "POP", "ALLOCA_ADDR",
	"MOVSS", "MOVSD", "MOVAPS", "MOVQ_TO_GPR", "MOVQ_TO_XMM",
	"ADDSS", "ADDSD", "SUBSS", "SUBSD", "MULSS", "MULSD", "DIVSS", "DIVSD",
	"UCOMISS", "UCOMISD", "XMM_ZERO",
	"CVTSI2SS", "CVTSI2SD", "CVTTSS2SI", "CVTTSD2SI", "CVTSS2SD", "CVTSD2SS",
	"FLD", "FSTP", "FILD", "FISTP", "FARITH", "FCHS", "FUCOMIP", "FPOP",
	"FNSTCW", "FLDCW",
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_ADD", "LOCK_AND", "LOCK_OR", "LOCK_XOR",
	"MFENCE", "TLS_GD", "FS_BASE", "ASM", "UD2", "MUL1", "IMUL1", "ROL"
};

/* The names of the physical registers, indexed by the register number of the target. */
static const char *const register_names[34] = {
	"?",
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
	"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	"xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
	"rip"
};

/* The second operand of a call: how many bytes of arguments go on the stack, above bit 16, and the registers used below. */
#define STACK_ARGUMENTS(bytes, registers)	(((int64_t)(bytes) << 16) | (int64_t)(registers))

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

/* Writes the whole machine function, one instruction a line, with a NUL at the end. */
static void
print_function(
	struct zc_buf *out,
	const struct ir_module *module,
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

				print_operand(out, module, &inst->op[position]);
			}

			zc_buf_putc(out, '\n');
		}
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
	zc_diag_init(&fx->diag, "test_x64_frame", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_x86_64, &fx->diag);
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
	cg_func_compute_cfg(&fx->func, &x64_cg_target_ops);
	x64_finish_frame(&fx->func);
	status = cg_verify(&fx->func, &x64_cg_target_ops, 1, &fx->diag);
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

/* Checks frame leaf no slots. */
static void
test_frame_leaf_no_slots(void)
{
	static const char *const expected[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: MOV %rax.4, $7",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $1",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/* No slot, no call and no preserved register: the frame is nothing, so there is no subtraction from rsp. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 4), cg_opd_imm(7, 4));
	add1(block, X64_RET, cg_opd_imm(1, 4));
	expect_frame("leaf", &fx, expected);
	fixture_close(&fx);
}

/* Checks frame slots alignment. */
static void
test_frame_slots_alignment(void)
{
	static const char *const expected[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $48",
		"0: MOV [%rbp-12].1, %rax.1",
		"0: MOV [%rbp-32].8, %rax.8",
		"0: MOV [%rbp-16].4, %rax.4",
		"0: MOV %rax.8, [%rbp-40].8",
		"0: MOV [%rbp-24].8, %rax.8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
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
	 * Five slots of sizes and alignments 1, 8, 4, 16 and 8.  The largest
	 * alignment goes lowest, equal alignments in the order of their numbers:
	 * 16 at 0, 8 at 16, the second 8 at 24, 4 at 32 and 1 at 36, ending at
	 * 37.  The area starts 48 below rbp, the end rounded up to the 16 of the
	 * largest alignment, so those offsets become -48, -32, -24, -16 and -12.
	 */
	fixture_open(&fx);
	byte_slot = cg_slot_new(&fx.func, 1, 1);
	quad_slot = cg_slot_new(&fx.func, 8, 8);
	word_slot = cg_slot_new(&fx.func, 4, 4);
	wide_slot = cg_slot_new(&fx.func, 16, 16);
	second_quad_slot = cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(byte_slot, 0, 1), cg_opd_reg(X64_RAX, 1));
	add2(block, X64_MOV, cg_opd_slot(quad_slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_MOV, cg_opd_slot(word_slot, 0, 4), cg_opd_reg(X64_RAX, 4));
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_slot(wide_slot, 8, 8));
	add2(block, X64_MOV, cg_opd_slot(second_quad_slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("slots", &fx, expected);

	/* Every slot sits at a multiple of its own alignment from rbp, which is a multiple of 16. */
	CHECK_I64(cg_slot_at(&fx.func, wide_slot)->offset, -48);
	CHECK_I64(cg_slot_at(&fx.func, quad_slot)->offset, -32);
	CHECK_I64(cg_slot_at(&fx.func, second_quad_slot)->offset, -24);
	CHECK_I64(cg_slot_at(&fx.func, word_slot)->offset, -16);
	CHECK_I64(cg_slot_at(&fx.func, byte_slot)->offset, -12);
	fixture_close(&fx);
}

/* Checks a frame too large for 16 bits of a displacement and of a size (one slot of a mebibyte). */
static void
test_frame_large(void)
{
	static const char *const expected[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $1048592",
		"0: MOV [%rbp-1048592].8, %rax.8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * A 1048576-byte slot with a 8-byte one: the largest alignment is 16 and
	 * the area ends at 1048584, so it starts 1048592 below rbp (the next
	 * multiple of 16) and the frame is the same.
	 */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 1048576, 16);
	cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("large", &fx, expected);
	fixture_close(&fx);
}

/* Checks frame callee saved. */
static void
test_frame_callee_saved(void)
{
	static const char *const expected_three[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $32",
		"0: MOV [%rbp-8].8, %rbx.8",
		"0: MOV [%rbp-16].8, %r13.8",
		"0: MOV [%rbp-24].8, %r15.8",
		"0: CMP %rax.4, $0",
		"0: JCC $5, b1",
		"0: JMP b2",
		"1: MOV %rbx.8, [%rbp-8].8",
		"1: MOV %r13.8, [%rbp-16].8",
		"1: MOV %r15.8, [%rbp-24].8",
		"1: MOV %rsp.8, %rbp.8",
		"1: POP %rbp.8",
		"1: RET $1",
		"2: MOV %rbx.8, [%rbp-8].8",
		"2: MOV %r13.8, [%rbp-16].8",
		"2: MOV %r15.8, [%rbp-24].8",
		"2: MOV %rsp.8, %rbp.8",
		"2: POP %rbp.8",
		"2: RET $1",
		NULL
	};
	static const char *const expected_one[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-8].8, %r12.8",
		"0: MOV %r12.8, [%rbp-8].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/*
	 * Three preserved registers are saved at 8, 16 and 24 below rbp in the
	 * order of their numbers (rbx, r13, r15), however the bits were set, and
	 * rax, which a call does not preserve, is not saved even though its bit
	 * is set.  24 bytes of saves round up to a frame of 32.  The prologue is
	 * in the entry block and each of the two returns restores before leaving.
	 */
	fixture_open(&fx);
	fx.func.used_callee_saved = ((uint64_t)1 << X64_R15) | ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R13) | ((uint64_t)1 << X64_RAX);
	block = cg_block_new(&fx.func);
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 4), cg_opd_imm(0, 4));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(1));
	add1(block, X64_JMP, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(1, 4));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(1, 4));
	expect_frame("three saved", &fx, expected_three);
	fixture_close(&fx);

	/* One register: eight bytes of saves still make a frame of 16. */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << X64_R12;
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("one saved", &fx, expected_one);
	fixture_close(&fx);
}

/* Checks frame outgoing area. */
static void
test_frame_outgoing_area(void)
{
	static const char *const expected_calls[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $64",
		"0: MOV [%rbp-8].8, %rax.8",
		"0: CALL $g, $1048578",
		"0: CALL $g, $3145729",
		"0: CALL $g, $5",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const expected_slots_only[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $32",
		"0: MOV [%rbp-24].8, %rax.8",
		"0: CALL $g, $5",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t slot;

	/*
	 * Three calls with 16, 48 and 0 bytes of stack arguments and one slot of
	 * 8: the area at rsp is the largest, 48, and the slot (8 bytes below rbp)
	 * and it make 56, which rounds up to a frame of 64.
	 */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(16, 2), 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(48, 1), 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(0, 5), 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("outgoing", &fx, expected_calls);
	fixture_close(&fx);

	/* Calls with no stack arguments add nothing: a 24-byte slot alone makes 24, a frame of 32. */
	fixture_open(&fx);
	slot = cg_slot_new(&fx.func, 24, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(0, 5), 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("slots only", &fx, expected_slots_only);
	fixture_close(&fx);
}

/* Checks frame alloca. */
static void
test_frame_alloca(void)
{
	static const char *const expected_with_call[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $32",
		"0: SUB %rsp.8, %rcx.8",
		"0: LEA %rax.8, [%rsp+32].8",
		"0: CALL $g, $2097152",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const expected_without_call[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-8].8, %rbx.8",
		"0: SUB %rsp.8, %rcx.8",
		"0: LEA %rdx.8, [%rsp+0].8",
		"0: MOV %rbx.8, [%rbp-8].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/*
	 * The allocated block starts at rsp plus the outgoing area, so that the
	 * arguments of a later call, built at rsp, do not overlap it: here a call
	 * with 32 bytes of stack arguments, so the address is rsp + 32.
	 */
	fixture_open(&fx);
	fx.func.needs_frame_pointer = 1;
	block = cg_block_new(&fx.func);
	add2(block, X64_SUB, cg_opd_reg(X64_RSP, 8), cg_opd_reg(X64_RCX, 8));
	add1(block, X64_ALLOCA_ADDR, cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(32, 0), 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("alloca with a call", &fx, expected_with_call);
	fixture_close(&fx);

	/* With no call the address is rsp itself; the saves are addressed from rbp, which does not move with rsp. */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << X64_RBX;
	block = cg_block_new(&fx.func);
	add2(block, X64_SUB, cg_opd_reg(X64_RSP, 8), cg_opd_reg(X64_RCX, 8));
	add1(block, X64_ALLOCA_ADDR, cg_opd_reg(X64_RDX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("alloca without a call", &fx, expected_without_call);
	fixture_close(&fx);
}

/* Checks a call and an allocation that are the first instruction of a block other than the entry. */
static void
test_frame_later_blocks(void)
{
	static const char *const expected[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $48",
		"0: JMP b1",
		"1: CALL $g, $3145728",
		"1: JMP b2",
		"2: LEA %rax.8, [%rsp+48].8",
		"2: CALL $g, $2097152",
		"2: MOV %rsp.8, %rbp.8",
		"2: POP %rbp.8",
		"2: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;

	/*
	 * A call is the first instruction of block 1 and the second of block 2,
	 * with 48 and 32 bytes of stack arguments, and an allocation is the first
	 * instruction of block 2.  The area of the arguments is the largest of
	 * them, 48, wherever the call is, and the allocation starts above it; the
	 * frame is 48.
	 */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add1(block, X64_JMP, cg_opd_block(1));
	block = cg_block_new(&fx.func);
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(48, 0), 8));
	add1(block, X64_JMP, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, X64_ALLOCA_ADDR, cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(STACK_ARGUMENTS(32, 0), 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("later blocks", &fx, expected);
	fixture_close(&fx);
}

/* Checks frame varargs save area. */
static void
test_frame_varargs_save_area(void)
{
	static const char *const expected[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $192",
		"0: MOV [%rbp-8].8, %rbx.8",
		"0: MOV [%rbp-192].8, %rdi.8",
		"0: MOVAPS [%rbp-144].16, %xmm0.16",
		"0: MOVAPS [%rbp-32].16, %xmm7.16",
		"0: MOV [%rbp-16].8, %rax.8",
		"0: MOV %rbx.8, [%rbp-8].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	uint32_t save_area;
	uint32_t local;

	/*
	 * The register save area of a variadic function is 176 bytes aligned to
	 * 16, with one more 8-byte slot and one saved register.  The slots take
	 * 184 bytes (the area at 0, the 8-byte slot at 176), the saved register
	 * 8 more, 192 in all, already a multiple of 16: the area starts 192 below
	 * rbp, the vector registers saved at +48 and +160 land at -144 and -32 (both
	 * multiples of 16, as the aligned stores need), the other slot at -16, and
	 * the saved register at -8 above it.
	 */
	fixture_open(&fx);
	fx.func.used_callee_saved = (uint64_t)1 << X64_RBX;
	save_area = cg_slot_new(&fx.func, 176, 16);
	local = cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(save_area, 0, 8), cg_opd_reg(X64_RDI, 8));
	add2(block, X64_MOVAPS, cg_opd_slot(save_area, 48, 16), cg_opd_reg(X64_XMM0, 16));
	add2(block, X64_MOVAPS, cg_opd_slot(save_area, 160, 16), cg_opd_reg(X64_XMM7, 16));
	add2(block, X64_MOV, cg_opd_slot(local, 0, 8), cg_opd_reg(X64_RAX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("varargs", &fx, expected);

	/* The area is at a multiple of 16 from rbp, and its end is not past the saves. */
	CHECK_I64(cg_slot_at(&fx.func, save_area)->offset, -192);
	CHECK_I64(cg_slot_at(&fx.func, save_area)->offset % 16, 0);
	CHECK(cg_slot_at(&fx.func, save_area)->offset + 176 <= -16);
	fixture_close(&fx);
}

/* Checks that a function of the Microsoft convention saves rsi, rdi and xmm6 to xmm15, and none of the vector registers when it keeps to the general registers. */
static void
test_frame_ms_abi(void)
{
	static const char *const general_only[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-8].8, %rsi.8",
		"0: MOV [%rbp-16].8, %rdi.8",
		"0: MOV %rsi.8, [%rbp-8].8",
		"0: MOV %rdi.8, [%rbp-16].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	struct zc_buf actual;
	unsigned movaps_count;
	const char *text;

	/* Without the restriction: ten aligned stores in the prologue and ten loads in the epilogue. */
	fixture_open(&fx);
	fx.func.target_flags = X64_FUNC_MS_ABI;
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	cg_func_compute_cfg(&fx.func, &x64_cg_target_ops);
	x64_finish_frame(&fx.func);
	zc_buf_init(&actual);
	print_function(&actual, &fx.module, &fx.func);
	movaps_count = 0;
	for (text = strstr((const char *)actual.data, "MOVAPS"); text != NULL; text = strstr(text + 1, "MOVAPS"))
		movaps_count++;
	CHECK_U64(movaps_count, 20);
	zc_buf_free(&actual);
	fixture_close(&fx);

	/* With it: only rsi and rdi. */
	fixture_open(&fx);
	fx.func.target_flags = X64_FUNC_MS_ABI | X64_FUNC_GENERAL_REGS_ONLY;
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("ms_abi general registers", &fx, general_only);
	fixture_close(&fx);
}

/* Prints the instructions of a vector into text, one a line, for a comparison. */
static void
print_instruction_list(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct zc_vec *insts)
{
	const struct cg_inst *inst;
	size_t number;
	unsigned position;

	/* Each instruction in order. */
	for (number = 0;
	     number < insts->count;
	     number++) {
		inst = zc_vec_at(insts, number);
		zc_buf_puts(out, opcode_names[inst->opcode]);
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

	zc_buf_putc(out, 0);
}

/* Checks the frames of the push-saves pass: the saves are pushed right after rbp and popped before it. */
static void
test_frame_push_saves(void)
{
	static const char *const nothing[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: MOV %rax.4, $7",
		"0: POP %rbp.8",
		"0: RET $1",
		NULL
	};
	static const char *const slot_only[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-8].8, %rax.8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const alloca_only[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, %rcx.8",
		"0: LEA %rdx.8, [%rsp+0].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const one[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: PUSH %rbx.8",
		"0: SUB %rsp.8, $8",
		"0: MOV %rbx.8, [%rbp-8].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const two_and_slot[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: PUSH %rbx.8",
		"0: PUSH %r12.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-24].8, %rax.8",
		"0: LEA %rsp.8, [%rbp-16].8",
		"0: POP %r12.8",
		"0: POP %rbx.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const two_and_alloca[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: PUSH %rbx.8",
		"0: PUSH %r12.8",
		"0: SUB %rsp.8, %rcx.8",
		"0: LEA %rdx.8, [%rsp+0].8",
		"0: LEA %rsp.8, [%rbp-16].8",
		"0: POP %r12.8",
		"0: POP %rbx.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	static const char *const five_two_returns[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: PUSH %rbx.8",
		"0: PUSH %r12.8",
		"0: PUSH %r13.8",
		"0: PUSH %r14.8",
		"0: PUSH %r15.8",
		"0: SUB %rsp.8, $8",
		"0: CMP %rax.4, $0",
		"0: JCC $5, b1",
		"0: JMP b2",
		"1: LEA %rsp.8, [%rbp-40].8",
		"1: POP %r15.8",
		"1: POP %r14.8",
		"1: POP %r13.8",
		"1: POP %r12.8",
		"1: POP %rbx.8",
		"1: POP %rbp.8",
		"1: RET $1",
		"2: LEA %rsp.8, [%rbp-40].8",
		"2: POP %r15.8",
		"2: POP %r14.8",
		"2: POP %r13.8",
		"2: POP %r12.8",
		"2: POP %rbx.8",
		"2: POP %rbp.8",
		"2: RET $1",
		NULL
	};
	static const char *const ms_general_only[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV [%rbp-8].8, %rsi.8",
		"0: MOV [%rbp-16].8, %rdi.8",
		"0: MOV %rsi.8, [%rbp-8].8",
		"0: MOV %rdi.8, [%rbp-16].8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	struct cg_block *second;
	struct cg_block *third;
	uint32_t slot;

	/* Nothing saved, reserved or allocated: rsp is still rbp at the return, so no move back. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 4), cg_opd_imm(7, 4));
	add1(block, X64_RET, cg_opd_imm(1, 4));
	expect_frame("push, nothing", &fx, nothing);
	fixture_close(&fx);

	/* A slot and nothing saved: 8 bytes round up to 16, and rsp moves back. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	slot = cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, slot", &fx, slot_only);
	fixture_close(&fx);

	/* An allocation with an empty frame still needs rsp moved back. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	block = cg_block_new(&fx.func);
	add2(block, X64_SUB, cg_opd_reg(X64_RSP, 8), cg_opd_reg(X64_RCX, 8));
	add1(block, X64_ALLOCA_ADDR, cg_opd_reg(X64_RDX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, alloca", &fx, alloca_only);
	fixture_close(&fx);

	/* One register: pushed, moved back from its slot; the frame of 16 leaves 8 to reserve. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.used_callee_saved = (uint64_t)1 << X64_RBX;
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, one", &fx, one);
	fixture_close(&fx);

	/* Two registers and a slot: saves 16, slot to 24, frame 32, so 16 to reserve; rsp is set to the last push. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.used_callee_saved = ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12);
	slot = cg_slot_new(&fx.func, 8, 8);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_slot(slot, 0, 8), cg_opd_reg(X64_RAX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, two and a slot", &fx, two_and_slot);
	fixture_close(&fx);

	/* Two registers and an allocation: the frame is the saves, and the lea skips the allocation. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.used_callee_saved = ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12);
	block = cg_block_new(&fx.func);
	add2(block, X64_SUB, cg_opd_reg(X64_RSP, 8), cg_opd_reg(X64_RCX, 8));
	add1(block, X64_ALLOCA_ADDR, cg_opd_reg(X64_RDX, 8));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, two and alloca", &fx, two_and_alloca);
	fixture_close(&fx);

	/* All five, as __builtin_unwind_init asks: 40 bytes round up to 48, and each return pops in reverse. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.used_callee_saved = ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12) | ((uint64_t)1 << X64_R13)
		| ((uint64_t)1 << X64_R14) | ((uint64_t)1 << X64_R15);
	block = cg_block_new(&fx.func);
	second = cg_block_new(&fx.func);
	third = cg_block_new(&fx.func);
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 4), cg_opd_imm(0, 4));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(1));
	add1(block, X64_JMP, cg_opd_block(2));
	add1(second, X64_RET, cg_opd_imm(1, 4));
	add1(third, X64_RET, cg_opd_imm(1, 4));
	expect_frame("push, five", &fx, five_two_returns);
	fixture_close(&fx);

	/* A function of the Microsoft convention keeps the moves. */
	fixture_open(&fx);
	fx.func.passes = IR_PASS_PUSH_SAVES;
	fx.func.target_flags = X64_FUNC_MS_ABI | X64_FUNC_GENERAL_REGS_ONLY;
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("push, ms_abi", &fx, ms_general_only);
	fixture_close(&fx);
}

/* Checks spill code gpr xmm. */
static void
test_spill_code_gpr_xmm(void)
{
	static const char *const expected_lines[] = {
		"RET $0",
		"MOV %r10.8, [s3+0].8",
		"MOV [s3+0].8, %r11.8",
		"MOVSD %xmm14.8, [s2+0].8",
		"MOVSD [s5+0].8, %xmm15.8",
		"MOV %rax.8, [s0+0].8",
		NULL
	};
	static const char *const expected_frame[] = {
		"0: PUSH %rbp.8",
		"0: MOV %rbp.8, %rsp.8",
		"0: SUB %rsp.8, $16",
		"0: MOV %r10.8, [%rbp-16].8",
		"0: MOVSD [%rbp-8].8, %xmm15.8",
		"0: MOV %rsp.8, %rbp.8",
		"0: POP %rbp.8",
		"0: RET $0",
		NULL
	};
	struct frame_fixture fx;
	struct cg_block *block;
	struct cg_inst *inst;
	struct zc_vec insts;
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;
	uint32_t first_slot;
	uint32_t second_slot;

	/* The instruction list starts with one instruction, which the spill code must leave where it is and add after. */
	fixture_open(&fx);
	zc_vec_init(&insts, sizeof(struct cg_inst));
	inst = zc_vec_push(&insts);
	inst->opcode = X64_RET;
	inst->operand_count = 1;
	inst->op[0] = cg_opd_imm(0, 4);

	/* A general register is loaded and stored as 8 bytes with the plain move, and a vector register with the scalar double move. */
	x64_spill_code(&fx.func, &insts, X64_R10, X64_CLASS_GPR, 3, 1);
	CHECK_U64(insts.count, 2);
	x64_spill_code(&fx.func, &insts, X64_R11, X64_CLASS_GPR, 3, 0);
	x64_spill_code(&fx.func, &insts, X64_XMM14, X64_CLASS_XMM, 2, 1);
	x64_spill_code(&fx.func, &insts, X64_XMM15, X64_CLASS_XMM, 5, 0);
	x64_spill_code(&fx.func, &insts, X64_RAX, X64_CLASS_GPR, 0, 1);
	CHECK_U64(insts.count, 6);

	zc_buf_init(&actual);
	print_instruction_list(&actual, &fx.module, &insts);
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

	/*
	 * The spill slots are frame slots like the others: two of 8 bytes make 16,
	 * the first of them (the lower number) at the lower address, -16, and the
	 * second at -8, and a frame of 16.
	 */
	fixture_open(&fx);
	first_slot = cg_slot_new(&fx.func, 8, 8);
	second_slot = cg_slot_new(&fx.func, 8, 8);
	cg_slot_at(&fx.func, first_slot)->is_spill = 1;
	cg_slot_at(&fx.func, second_slot)->is_spill = 1;
	block = cg_block_new(&fx.func);
	x64_spill_code(&fx.func, &block->insts, X64_R10, X64_CLASS_GPR, (int32_t)first_slot, 1);
	x64_spill_code(&fx.func, &block->insts, X64_XMM15, X64_CLASS_XMM, (int32_t)second_slot, 0);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_frame("spill slots", &fx, expected_frame);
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
	test_frame_large();
	test_frame_callee_saved();
	test_frame_outgoing_area();
	test_frame_alloca();
	test_frame_later_blocks();
	test_frame_varargs_save_area();
	test_frame_ms_abi();
	test_frame_push_saves();
	test_spill_code_gpr_xmm();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

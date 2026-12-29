/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of x86_64 floating point.
 *
 * Every function is written as IR text, lowered, and its machine code is
 * printed one instruction per line as "block: OPCODE operands" and compared
 * with a text written by hand from the selection rules: operands are
 * written destination first; "vN" is virtual register N (the registers of
 * the IR function come first, in order, then the temporaries the selection
 * makes; a long double register has none), "%name" a physical register,
 * ".N" the width of the access in bytes and "sN" a frame slot (the slots of
 * the long double registers come first, then the temporaries).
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

/* The suffixes of the condition codes, indexed by the code. */
static const char *const condition_names[16] = {
	"O", "NO", "B", "AE", "E", "NE", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G"
};

/* Which IR operations a successfully lowered test function used; the last test reads it. */
static unsigned char covered_operations[IR_UNREACHABLE + 1];

/* One IR function under test: its module, the machine function made from it and the diagnostics. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	struct ir_func *ir;
	int parsed;
	int lowered;
};

/* Writes one register operand. */
static void
print_register(
	struct zc_buf *out,
	cg_reg reg)
{
	/* A virtual register is numbered from CG_VREG_BASE; a physical one has a name. */
	if (reg >= CG_VREG_BASE)
		zc_buf_printf(out, "v%u", (unsigned)(reg - CG_VREG_BASE));
	else
		zc_buf_printf(out, "%%%s", register_names[reg]);
}

/* Writes one operand of an instruction. */
static void
print_operand(
	struct zc_buf *out,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned position)
{
	const struct cg_operand *operand;
	const struct ir_symbol *symbol;
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a jump or a set, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_JCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_SETCC && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == X64_CALL) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gp=%lu sse=%lu al=%lu stack=%lu}", packed & 15UL, (packed >> 4) & 15UL, (packed >> 8) & 1UL, packed >> 16);
		return;
	}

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
		if (operand->u.mem.slot >= 0) {
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		} else if (operand->u.mem.symbol != 0) {
			symbol = ir_symbol_at(module, operand->u.mem.symbol - 1);
			zc_buf_printf(out, "$%s", symbol->name);
		} else {
			print_register(out, operand->u.mem.base);
		}

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		if (operand->u.mem.symbol != 0) {
			reference = "pcrel";
			if (operand->u.mem.ref == CG_REF_GOT)
				reference = "got";

			zc_buf_printf(out, " %s", reference);
		}

		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";

		zc_buf_printf(out, "$%s %s", symbol->name, reference);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%u", (unsigned)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the whole machine function, one instruction a line. */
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

				print_operand(out, module, inst, position);
			}

			zc_buf_putc(out, '\n');
		}
	}

	/* Ends the text so that it can be compared as a string. */
	zc_buf_putc(out, 0);
}

/* Joins lines (ended by NULL) into one text, each ended by a newline, and ends it with a NUL. */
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

/* Parses IR text into a fresh module of the x86_64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_x64_isel", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_x86_64, &fx->diag);

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
}

/* Finds the IR function of the given name. */
static struct ir_func *
fixture_function(
	struct fixture *fx,
	const char *name)
{
	uint32_t symbol;

	/* The symbol of the function and its body. */
	symbol = ir_symbol_find(&fx->module, name);
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return NULL;

	return ir_symbol_at(&fx->module, symbol)->func;
}

/* Lowers the named function, builds its flow graph and checks the machine rules of the result. */
static void
fixture_lower(
	struct fixture *fx,
	const char *name)
{
	struct ir_block *block;
	uint32_t block_number;
	uint32_t inst_number;
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = x64_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &x64_cg_target_ops);
	status = cg_verify(&fx->func, &x64_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);

	/* Remembers which operations were lowered. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++)
			covered_operations[ir_inst_at(block, inst_number)->op] = 1;
	}
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct fixture *fx)
{
	/* The machine function first, since its arena holds the maps. */
	if (fx->lowered)
		cg_func_free(&fx->func);

	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Lowers function $f of the IR lines and compares its machine code with the expected lines. */
static void
expect_f(
	const char *name,
	const char *const *ir_lines,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	/* Compares the printed machine code with the hand-written text. */
	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&expected);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_close(&fx);
}

/*
 * Checks fp const zero and bits: +0 is an xor of the register with itself, any
 * other value is built in a general register and moved across; -0.0 is not
 * zero, and a 64-bit pattern whose upper half is clear uses the 32-bit move.
 *
 * Bit patterns: 1.0f = 0x3f800000 (exponent 127 = 0x7f in bits 30..23);
 * 1.0 = 0x3ff0000000000000 (exponent 1023 = 0x3ff in bits 62..52);
 * a quiet NaN has the exponent all ones and the top fraction bit set, giving
 * 0x7ff8000000000000.
 */
static void
test_fp_const_zero_and_bits(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f32 0",
		"  v2 = const.f64 0",
		"  v3 = const.f32 0x3f800000",
		"  v4 = const.f64 0x3ff0000000000000",
		"  v5 = const.f64 0x8000000000000000",
		"  v6 = const.f32 0x80000000",
		"  v7 = const.f64 0x7ff8000000000000",
		"  v8 = const.f64 0x80000000",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: XMM_ZERO v0.16",
		"1: XMM_ZERO v1.16",
		"1: MOV v8.4, $1065353216",
		"1: MOVQ_TO_XMM v2.8, v8.8",
		"1: MOVABS v9.8, $4607182418800017408",
		"1: MOVQ_TO_XMM v3.8, v9.8",
		"1: MOVABS v10.8, $-9223372036854775808",
		"1: MOVQ_TO_XMM v4.8, v10.8",
		"1: MOV v11.4, $-2147483648",
		"1: MOVQ_TO_XMM v5.8, v11.8",
		"1: MOVABS v12.8, $9221120237041090560",
		"1: MOVQ_TO_XMM v6.8, v12.8",
		"1: MOV v13.4, $-2147483648",
		"1: MOVQ_TO_XMM v7.8, v13.8",
		"1: RET mask=0",
		NULL
	};

	expect_f("const", ir, expected);
}

/*
 * Checks fp arith ss sd: each operation in both widths copies the first
 * operand into the result and operates on it; a result that is also the
 * second operand is made in a new register, a result that is the first operand
 * needs no copy.
 */
static void
test_fp_arith_ss_sd(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f32 v2, f64 v3, f64 v4) -> f64 {",
		"b0:",
		"  v5 = fadd.f32 v1, v2",
		"  v6 = fsub.f32 v1, v2",
		"  v7 = fmul.f32 v5, v6",
		"  v8 = fdiv.f32 v7, v2",
		"  v9 = fadd.f64 v3, v4",
		"  v10 = fsub.f64 v3, v4",
		"  v11 = fmul.f64 v9, v10",
		"  v12 = fdiv.f64 v11, v4",
		"  v4 = fsub.f64 v3, v4",
		"  v3 = fadd.f64 v3, v4",
		"  v13 = fmul.f64 v3, v3",
		"  ret v13",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVSS v0.4, %xmm0.4",
		"0: MOVSS v1.4, %xmm1.4",
		"0: MOVSD v2.8, %xmm2.8",
		"0: MOVSD v3.8, %xmm3.8",
		"0: JMP b1",
		"1: MOVAPS v4.16, v0.16",
		"1: ADDSS v4.4, v1.4",
		"1: MOVAPS v5.16, v0.16",
		"1: SUBSS v5.4, v1.4",
		"1: MOVAPS v6.16, v4.16",
		"1: MULSS v6.4, v5.4",
		"1: MOVAPS v7.16, v6.16",
		"1: DIVSS v7.4, v1.4",
		"1: MOVAPS v8.16, v2.16",
		"1: ADDSD v8.8, v3.8",
		"1: MOVAPS v9.16, v2.16",
		"1: SUBSD v9.8, v3.8",
		"1: MOVAPS v10.16, v8.16",
		"1: MULSD v10.8, v9.8",
		"1: MOVAPS v11.16, v10.16",
		"1: DIVSD v11.8, v3.8",
		"1: MOVAPS v13.16, v2.16",
		"1: SUBSD v13.8, v3.8",
		"1: MOVAPS v3.16, v13.16",
		"1: ADDSD v2.8, v3.8",
		"1: MOVAPS v12.16, v2.16",
		"1: MULSD v12.8, v2.8",
		"1: MOVSD %xmm0.8, v12.8",
		"1: RET mask=4",
		NULL
	};

	expect_f("arith", ir, expected);
}

/*
 * Checks fp neg sign bit: the value is taken to a general register and its
 * sign bit, bit 31 of a float and bit 63 of a double, is flipped by an
 * exclusive or with 0x80000000 (as a signed 32-bit immediate, -2147483648)
 * or with 0x8000000000000000 built in a register.
 */
static void
test_fp_neg_sign_bit(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fneg.f32 v1",
		"  v4 = fneg.f64 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVSS v0.4, %xmm0.4",
		"0: MOVSD v1.8, %xmm1.8",
		"0: JMP b1",
		"1: MOVQ_TO_GPR v4.8, v0.8",
		"1: XOR v4.4, $-2147483648",
		"1: MOVQ_TO_XMM v2.8, v4.8",
		"1: MOVQ_TO_GPR v5.8, v1.8",
		"1: MOVABS v6.8, $-9223372036854775808",
		"1: XOR v5.8, v6.8",
		"1: MOVQ_TO_XMM v3.8, v5.8",
		"1: RET mask=0",
		NULL
	};

	expect_f("neg", ir, expected);
}

/*
 * Checks fp compare all conditions: UCOMISD sets ZF, PF, CF to 111 when
 * unordered, 000 when the first operand is greater, 001 when less and 100
 * when equal.  Equal is ZF set and PF clear (E and NP, ANDed); not equal or
 * unordered is ZF clear or PF set (NE and P, ORed); greater is A and greater
 * or equal is AE, both false when unordered; less than and less or equal
 * compare the other way round with A and AE.
 */
static void
test_fp_compare_all_conditions(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fcmp.feq.f64 v1, v2",
		"  v4 = fcmp.fne.f64 v1, v2",
		"  v5 = fcmp.flt.f64 v1, v2",
		"  v6 = fcmp.fle.f64 v1, v2",
		"  v7 = fcmp.fgt.f64 v1, v2",
		"  v8 = fcmp.fge.f64 v1, v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOVSD v0.8, %xmm0.8",
		"0: MOVSD v1.8, %xmm1.8",
		"0: JMP b1",
		"1: UCOMISD v0.8, v1.8",
		"1: SETCC v8.1, E",
		"1: SETCC v9.1, NP",
		"1: AND v8.1, v9.1",
		"1: MOVZX v2.4, v8.1",
		"1: UCOMISD v0.8, v1.8",
		"1: SETCC v10.1, NE",
		"1: SETCC v11.1, P",
		"1: OR v10.1, v11.1",
		"1: MOVZX v3.4, v10.1",
		"1: UCOMISD v1.8, v0.8",
		"1: SETCC v12.1, A",
		"1: MOVZX v4.4, v12.1",
		"1: UCOMISD v1.8, v0.8",
		"1: SETCC v13.1, AE",
		"1: MOVZX v5.4, v13.1",
		"1: UCOMISD v0.8, v1.8",
		"1: SETCC v14.1, A",
		"1: MOVZX v6.4, v14.1",
		"1: UCOMISD v0.8, v1.8",
		"1: SETCC v15.1, AE",
		"1: MOVZX v7.4, v15.1",
		"1: RET mask=0",
		NULL
	};
	static const char *const float_ir[] = {
		"func $f global (f32 v1, f32 v2) -> void {",
		"b0:",
		"  v3 = fcmp.fne.f32 v1, v2",
		"  v4 = fcmp.flt.f32 v1, v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: MOVSS v0.4, %xmm0.4",
		"0: MOVSS v1.4, %xmm1.4",
		"0: JMP b1",
		"1: UCOMISS v0.4, v1.4",
		"1: SETCC v4.1, NE",
		"1: SETCC v5.1, P",
		"1: OR v4.1, v5.1",
		"1: MOVZX v2.4, v4.1",
		"1: UCOMISS v1.4, v0.4",
		"1: SETCC v6.1, A",
		"1: MOVZX v3.4, v6.1",
		"1: RET mask=0",
		NULL
	};
	static const char *const unfused_ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fgt.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const unfused_expected[] = {
		"0: MOVSD v0.8, %xmm0.8",
		"0: MOVSD v1.8, %xmm1.8",
		"0: JMP b1",
		"1: UCOMISD v0.8, v1.8",
		"1: SETCC v3.1, A",
		"1: MOVZX v2.4, v3.1",
		"1: TEST v2.4, v2.4",
		"1: JCC NE, b2",
		"1: JMP b3",
		"2: MOV %rax.4, v2.4",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		NULL
	};

	expect_f("double conditions", double_ir, double_expected);
	expect_f("float conditions", float_ir, float_expected);

	/* A comparison whose result has another user is not fused: it makes the 0 or 1 and the branch tests it. */
	expect_f("compare used twice", unfused_ir, unfused_expected);
}

/* One floating condition fused with its branch: its text, the compare line and the jumps of the machine blocks 1 to 3. */
struct fused_case {
	const char *condition;
	const char *compare;
	const char *jumps[3];
};

/*
 * Checks fp compare fused branch: the comparison writes the branch itself.  A
 * single condition jumps to the true block and falls to the false one; equal
 * leaves for the false block when ZF is clear or PF is set (NE, P); not equal
 * leaves for the true block when either holds.  The true block is machine
 * block 2 and the false block is 3.
 */
static void
test_fp_compare_fused_branch(void)
{
	static const struct fused_case cases[6] = {
		{ "feq", "1: UCOMISD v0.8, v1.8", { "1: JCC NE, b3", "1: JCC P, b3", "1: JMP b2" } },
		{ "fne", "1: UCOMISD v0.8, v1.8", { "1: JCC NE, b2", "1: JCC P, b2", "1: JMP b3" } },
		{ "flt", "1: UCOMISD v1.8, v0.8", { "1: JCC A, b2", "1: JMP b3", NULL } },
		{ "fle", "1: UCOMISD v1.8, v0.8", { "1: JCC AE, b2", "1: JMP b3", NULL } },
		{ "fgt", "1: UCOMISD v0.8, v1.8", { "1: JCC A, b2", "1: JMP b3", NULL } },
		{ "fge", "1: UCOMISD v0.8, v1.8", { "1: JCC AE, b2", "1: JMP b3", NULL } }
	};
	static const char *const single_ir[] = {
		"func $f global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.flt.f32 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const single_expected[] = {
		"0: MOVSS v0.4, %xmm0.4",
		"0: MOVSS v1.4, %xmm1.4",
		"0: JMP b1",
		"1: UCOMISS v1.4, v0.4",
		"1: JCC A, b2",
		"1: JMP b3",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		NULL
	};
	char ir_line[64];
	const char *ir[10];
	const char *expected[16];
	unsigned number;
	unsigned count;
	unsigned jump;

	/* Each condition, written as a comparison followed by the branch on it. */
	for (number = 0;
	     number < 6;
	     number++) {
		sprintf(ir_line, "  v3 = fcmp.%s.f64 v1, v2", cases[number].condition);
		ir[0] = "func $f global (f64 v1, f64 v2) -> i32 {";
		ir[1] = "b0:";
		ir[2] = ir_line;
		ir[3] = "  cbr v3, b1, b2";
		ir[4] = "b1:";
		ir[5] = "  ret 1";
		ir[6] = "b2:";
		ir[7] = "  ret 2";
		ir[8] = "}";
		ir[9] = NULL;

		count = 0;
		expected[count++] = "0: MOVSD v0.8, %xmm0.8";
		expected[count++] = "0: MOVSD v1.8, %xmm1.8";
		expected[count++] = "0: JMP b1";
		expected[count++] = cases[number].compare;
		for (jump = 0;
		     jump < 3 && cases[number].jumps[jump] != NULL;
		     jump++)
			expected[count++] = cases[number].jumps[jump];

		expected[count++] = "2: MOV %rax.4, $1";
		expected[count++] = "2: RET mask=1";
		expected[count++] = "3: MOV %rax.4, $2";
		expected[count++] = "3: RET mask=1";
		expected[count] = NULL;
		expect_f(cases[number].condition, ir, expected);
	}

	/* The fused comparison of floats uses the single-precision compare. */
	expect_f("fused float", single_ir, single_expected);
}

/*
 * Checks fp sitofp widths: a 32-bit or 64-bit integer converts as it is with
 * the width as the instruction's suffix; a narrower one is sign-extended to 32
 * bits first; a constant is moved into a register.
 */
static void
test_fp_sitofp_widths(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i16 v2, i32 v3, i64 v4) -> void {",
		"b0:",
		"  v5 = sitofp.f64.i8 v1",
		"  v6 = sitofp.f64.i16 v2",
		"  v7 = sitofp.f64.i32 v3",
		"  v8 = sitofp.f64.i64 v4",
		"  v9 = sitofp.f32.i32 v3",
		"  v10 = sitofp.f32.i64 v4",
		"  v11 = sitofp.f32.i8 v1",
		"  v12 = sitofp.f64.i32 -5",
		"  ret",
		"}",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = sitofp.f64.i64 2147483647",
		"  v2 = sitofp.f64.i64 -2147483648",
		"  v3 = sitofp.f64.i64 2147483648",
		"  v4 = sitofp.f64.i64 -2147483649",
		"  ret",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: JMP b1",
		"1: MOV v4.8, $2147483647",
		"1: CVTSI2SD v0.8, v4.8",
		"1: MOV v5.8, $-2147483648",
		"1: CVTSI2SD v1.8, v5.8",
		"1: MOVABS v6.8, $2147483648",
		"1: CVTSI2SD v2.8, v6.8",
		"1: MOVABS v7.8, $-2147483649",
		"1: CVTSI2SD v3.8, v7.8",
		"1: RET mask=0",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.2, %rsi.2",
		"0: MOV v2.4, %rdx.4",
		"0: MOV v3.8, %rcx.8",
		"0: JMP b1",
		"1: MOVSX v12.4, v0.1",
		"1: CVTSI2SD v4.8, v12.4",
		"1: MOVSX v13.4, v1.2",
		"1: CVTSI2SD v5.8, v13.4",
		"1: CVTSI2SD v6.8, v2.4",
		"1: CVTSI2SD v7.8, v3.8",
		"1: CVTSI2SS v8.4, v2.4",
		"1: CVTSI2SS v9.4, v3.8",
		"1: MOVSX v14.4, v0.1",
		"1: CVTSI2SS v10.4, v14.4",
		"1: MOV v15.4, $-5",
		"1: CVTSI2SD v11.8, v15.4",
		"1: RET mask=0",
		NULL
	};

	expect_f("sitofp", ir, expected);

	/* A 64-bit constant is moved with the short form up to the edge of a sign-extended 32-bit value and with the long form beyond it. */
	expect_f("sitofp constants", constant_ir, constant_expected);
}

/*
 * Checks fp uitofp u64 sequence: a narrow unsigned value is zero-extended to
 * 64 bits and converted as signed.  A 64-bit one is tested for the top bit: if
 * clear it converts as signed, if set it is halved with its lowest bit ORed
 * back in (so the rounding sees the dropped bit), converted and doubled.
 */
static void
test_fp_uitofp_u64_sequence(void)
{
	static const char *const ir[] = {
		"func $f global (i8 v1, i32 v2, i64 v3) -> void {",
		"b0:",
		"  v4 = uitofp.f64.i8 v1",
		"  v5 = uitofp.f64.i32 v2",
		"  v6 = uitofp.f64.i64 v3",
		"  v7 = uitofp.f32.i64 v3",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.4, %rsi.4",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOVZX v7.4, v0.1",
		"1: CVTSI2SD v3.8, v7.8",
		"1: ZEXT32 v8.4, v1.4",
		"1: CVTSI2SD v4.8, v8.8",
		"1: TEST v2.8, v2.8",
		"1: JCC S, b3",
		"1: JMP b2",
		"2: CVTSI2SD v5.8, v2.8",
		"2: JMP b4",
		"3: MOV v9.8, v2.8",
		"3: SHR v9.8, $1",
		"3: MOV v10.8, v2.8",
		"3: AND v10.8, $1",
		"3: OR v9.8, v10.8",
		"3: CVTSI2SD v5.8, v9.8",
		"3: ADDSD v5.8, v5.8",
		"3: JMP b4",
		"4: TEST v2.8, v2.8",
		"4: JCC S, b6",
		"4: JMP b5",
		"5: CVTSI2SS v6.4, v2.8",
		"5: JMP b7",
		"6: MOV v11.8, v2.8",
		"6: SHR v11.8, $1",
		"6: MOV v12.8, v2.8",
		"6: AND v12.8, $1",
		"6: OR v11.8, v12.8",
		"6: CVTSI2SS v6.4, v11.8",
		"6: ADDSS v6.4, v6.4",
		"6: JMP b7",
		"7: RET mask=0",
		NULL
	};

	expect_f("uitofp", ir, expected);
}

/*
 * Checks fp fptoui u64 sequence: a result narrower than 64 bits converts as a
 * signed 64-bit value, whose low bytes are the answer.  A 64-bit result
 * compares the value with 2^63 (binary64 0x43e0000000000000, exponent
 * 63 + 1023 = 0x43e; binary32 0x5f000000, exponent 63 + 127 = 0xbe): below it
 * the conversion is signed; at or above (AE: carry clear) 2^63 is taken off,
 * the rest converts, and the top bit is set again with an exclusive or.
 */
static void
test_fp_fptoui_u64_sequence(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f32 v2) -> void {",
		"b0:",
		"  v3 = fptoui.i32.f64 v1",
		"  v4 = fptoui.i64.f64 v1",
		"  v5 = fptoui.i64.f32 v2",
		"  v6 = fptoui.i8.f32 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVSD v0.8, %xmm0.8",
		"0: MOVSS v1.4, %xmm1.4",
		"0: JMP b1",
		"1: CVTTSD2SI v2.8, v0.8",
		"1: MOVABS v6.8, $4890909195324358656",
		"1: MOVQ_TO_XMM v7.8, v6.8",
		"1: UCOMISD v0.8, v7.8",
		"1: JCC AE, b3",
		"1: JMP b2",
		"2: CVTTSD2SI v3.8, v0.8",
		"2: JMP b4",
		"3: MOVAPS v8.16, v0.16",
		"3: SUBSD v8.8, v7.8",
		"3: CVTTSD2SI v3.8, v8.8",
		"3: MOVABS v9.8, $-9223372036854775808",
		"3: XOR v3.8, v9.8",
		"3: JMP b4",
		"4: MOV v10.4, $1593835520",
		"4: MOVQ_TO_XMM v11.8, v10.8",
		"4: UCOMISS v1.4, v11.4",
		"4: JCC AE, b6",
		"4: JMP b5",
		"5: CVTTSS2SI v4.8, v1.4",
		"5: JMP b7",
		"6: MOVAPS v12.16, v1.16",
		"6: SUBSS v12.4, v11.4",
		"6: CVTTSS2SI v4.8, v12.4",
		"6: MOVABS v13.8, $-9223372036854775808",
		"6: XOR v4.8, v13.8",
		"6: JMP b7",
		"7: CVTTSS2SI v5.8, v1.4",
		"7: RET mask=0",
		NULL
	};
	static const char *const signed_ir[] = {
		"func $f global (f64 v1, f32 v2) -> void {",
		"b0:",
		"  v3 = fptosi.i8.f64 v1",
		"  v4 = fptosi.i16.f32 v2",
		"  v5 = fptosi.i32.f64 v1",
		"  v6 = fptosi.i64.f64 v1",
		"  v7 = fptosi.i64.f32 v2",
		"  v8 = fptosi.i32.f32 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const signed_expected[] = {
		"0: MOVSD v0.8, %xmm0.8",
		"0: MOVSS v1.4, %xmm1.4",
		"0: JMP b1",
		"1: CVTTSD2SI v2.4, v0.8",
		"1: CVTTSS2SI v3.4, v1.4",
		"1: CVTTSD2SI v4.4, v0.8",
		"1: CVTTSD2SI v5.8, v0.8",
		"1: CVTTSS2SI v6.8, v1.4",
		"1: CVTTSS2SI v7.4, v1.4",
		"1: RET mask=0",
		NULL
	};

	expect_f("fptoui", ir, expected);

	/* A signed result converts to 32 bits unless it is 64 bits wide. */
	expect_f("fptosi", signed_ir, signed_expected);
}

/* Checks fp resize: a float widens with CVTSS2SD and a double narrows with CVTSD2SS. */
static void
test_fp_resize(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f64 v2) -> void {",
		"b0:",
		"  v3 = fpext.f64.f32 v1",
		"  v4 = fptrunc.f32.f64 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOVSS v0.4, %xmm0.4",
		"0: MOVSD v1.8, %xmm1.8",
		"0: JMP b1",
		"1: CVTSS2SD v2.8, v0.4",
		"1: CVTSD2SS v3.4, v1.8",
		"1: RET mask=0",
		NULL
	};

	expect_f("resize", ir, expected);
}

/*
 * Checks fp x87 arith order: the second operand is loaded first so that the
 * first is on top of the x87 stack and the instruction (top op next) computes
 * first op second; subtraction and division would give the reverse otherwise.
 * The result is stored with a pop and the second operand popped after.  The
 * constants are 1.0 (sign and exponent 0x3fff, significand with the integer
 * bit set) and 2.0 (exponent 0x4000).
 */
static void
test_fp_x87_arith_order(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0x3fff:0x8000000000000000",
		"  v2 = const.f80 0x4000:0x8000000000000000",
		"  v3 = fadd.f80 v1, v2",
		"  v4 = fsub.f80 v1, v2",
		"  v5 = fmul.f80 v3, v4",
		"  v6 = fdiv.f80 v5, v2",
		"  v7 = fneg.f80 v6",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOVABS v0.8, $-9223372036854775808",
		"1: MOV [s0+0].8, v0.8",
		"1: MOV [s0+8].2, $16383",
		"1: MOVABS v1.8, $-9223372036854775808",
		"1: MOV [s1+0].8, v1.8",
		"1: MOV [s1+8].2, $16384",
		"1: FLD [s1+0].10",
		"1: FLD [s0+0].10",
		"1: FARITH $0",
		"1: FSTP [s2+0].10",
		"1: FPOP",
		"1: FLD [s1+0].10",
		"1: FLD [s0+0].10",
		"1: FARITH $1",
		"1: FSTP [s3+0].10",
		"1: FPOP",
		"1: FLD [s3+0].10",
		"1: FLD [s2+0].10",
		"1: FARITH $2",
		"1: FSTP [s4+0].10",
		"1: FPOP",
		"1: FLD [s1+0].10",
		"1: FLD [s4+0].10",
		"1: FARITH $3",
		"1: FSTP [s5+0].10",
		"1: FPOP",
		"1: FLD [s5+0].10",
		"1: FCHS",
		"1: FSTP [s6+0].10",
		"1: RET mask=0",
		NULL
	};

	expect_f("x87 arith", ir, expected);
}

/*
 * Checks fp x87 compare: FUCOMI sets the flags as UCOMISD does, so the rules
 * are the same; the operand compared against is loaded first, the other on top
 * (swapped for less than and less or equal), the compare pops the top and a
 * pop removes the other, leaving the integer flags alone.
 */
static void
test_fp_x87_compare(void)
{
	static const char *const ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = const.f80 0x3fff:7",
		"  v2 = const.f80 0x3fff:1",
		"  v3 = const.f80 0x3fff:2",
		"  v4 = fcmp.feq.f80 v3, v2",
		"  v5 = fcmp.fne.f80 v3, v2",
		"  v6 = fcmp.flt.f80 v3, v2",
		"  v7 = fcmp.fle.f80 v3, v2",
		"  v8 = fcmp.fgt.f80 v3, v2",
		"  v9 = fcmp.fge.f80 v3, v2",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV [s0+0].8, $7",
		"1: MOV [s0+8].2, $16383",
		"1: MOV [s1+0].8, $1",
		"1: MOV [s1+8].2, $16383",
		"1: MOV [s2+0].8, $2",
		"1: MOV [s2+8].2, $16383",
		"1: FLD [s1+0].10",
		"1: FLD [s2+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v6.1, E",
		"1: SETCC v7.1, NP",
		"1: AND v6.1, v7.1",
		"1: MOVZX v0.4, v6.1",
		"1: FLD [s1+0].10",
		"1: FLD [s2+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v8.1, NE",
		"1: SETCC v9.1, P",
		"1: OR v8.1, v9.1",
		"1: MOVZX v1.4, v8.1",
		"1: FLD [s2+0].10",
		"1: FLD [s1+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v10.1, A",
		"1: MOVZX v2.4, v10.1",
		"1: FLD [s2+0].10",
		"1: FLD [s1+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v11.1, AE",
		"1: MOVZX v3.4, v11.1",
		"1: FLD [s1+0].10",
		"1: FLD [s2+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v12.1, A",
		"1: MOVZX v4.4, v12.1",
		"1: FLD [s1+0].10",
		"1: FLD [s2+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: SETCC v13.1, AE",
		"1: MOVZX v5.4, v13.1",
		"1: MOV %rax.4, $0",
		"1: RET mask=1",
		NULL
	};
	static const char *const fused_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = const.f80 0x3fff:7",
		"  v2 = const.f80 0x3fff:1",
		"  v3 = const.f80 0x3fff:2",
		"  v4 = fcmp.fne.f80 v3, v2",
		"  cbr v4, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"}",
		NULL
	};
	static const char *const fused_expected[] = {
		"0: JMP b1",
		"1: MOV [s0+0].8, $7",
		"1: MOV [s0+8].2, $16383",
		"1: MOV [s1+0].8, $1",
		"1: MOV [s1+8].2, $16383",
		"1: MOV [s2+0].8, $2",
		"1: MOV [s2+8].2, $16383",
		"1: FLD [s1+0].10",
		"1: FLD [s2+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: JCC NE, b2",
		"1: JCC P, b2",
		"1: JMP b3",
		"2: MOV %rax.4, $1",
		"2: RET mask=1",
		"3: MOV %rax.4, $2",
		"3: RET mask=1",
		NULL
	};

	expect_f("x87 compare", ir, expected);

	/* A comparison fused with its branch writes the jumps after the pops. */
	expect_f("x87 fused", fused_ir, fused_expected);
}

/*
 * Checks fp x87 conversions: an integer or a float or double goes through a
 * slot, since the x87 unit loads only from memory; an unsigned 64-bit integer
 * adds 2^64 (binary32 0x5f800000) selected by the sign without a branch; a
 * conversion to a narrower format stores the x87 value in that width.
 */
static void
test_fp_x87_conversions(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i64 v2, f32 v3, f64 v4) -> void {",
		"b0:",
		"  v5 = sitofp.f80.i32 v1",
		"  v6 = uitofp.f80.i64 v2",
		"  v7 = fpext.f80.f32 v3",
		"  v8 = fpext.f80.f64 v4",
		"  v9 = fptrunc.f32.f80 v5",
		"  v10 = fptrunc.f64.f80 v6",
		"  v11 = sitofp.f80.i64 v2",
		"  v12 = uitofp.f80.i32 v1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.4, %rdi.4",
		"0: MOV v1.8, %rsi.8",
		"0: MOVSS v2.4, %xmm0.4",
		"0: MOVSD v3.8, %xmm1.8",
		"0: JMP b1",
		"1: MOV [s6+0].4, v0.4",
		"1: FILD [s6+0].4",
		"1: FSTP [s0+0].10",
		"1: MOV [s7+0].8, v1.8",
		"1: FILD [s7+0].8",
		"1: MOV v6.8, v1.8",
		"1: SAR v6.8, $63",
		"1: AND v6.4, $1602224128",
		"1: MOV [s8+0].4, v6.4",
		"1: FLD [s8+0].4",
		"1: FARITH $0",
		"1: FSTP [s1+0].10",
		"1: FPOP",
		"1: MOVSS [s9+0].4, v2.4",
		"1: FLD [s9+0].4",
		"1: FSTP [s2+0].10",
		"1: MOVSD [s10+0].8, v3.8",
		"1: FLD [s10+0].8",
		"1: FSTP [s3+0].10",
		"1: FLD [s0+0].10",
		"1: FSTP [s11+0].4",
		"1: MOVSS v4.4, [s11+0].4",
		"1: FLD [s1+0].10",
		"1: FSTP [s12+0].8",
		"1: MOVSD v5.8, [s12+0].8",
		"1: MOV [s13+0].8, v1.8",
		"1: FILD [s13+0].8",
		"1: FSTP [s4+0].10",
		"1: ZEXT32 v7.4, v0.4",
		"1: MOV [s14+0].8, v7.8",
		"1: FILD [s14+0].8",
		"1: FSTP [s5+0].10",
		"1: RET mask=0",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i8 v1, i16 v2) -> void {",
		"b0:",
		"  v3 = sitofp.f80.i8 v1",
		"  v4 = uitofp.f80.i16 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MOV v0.1, %rdi.1",
		"0: MOV v1.2, %rsi.2",
		"0: JMP b1",
		"1: MOVSX v2.4, v0.1",
		"1: MOV [s2+0].4, v2.4",
		"1: FILD [s2+0].4",
		"1: FSTP [s0+0].10",
		"1: MOVZX v3.4, v1.2",
		"1: MOV [s3+0].8, v3.8",
		"1: FILD [s3+0].8",
		"1: FSTP [s1+0].10",
		"1: RET mask=0",
		NULL
	};

	expect_f("x87 convert", ir, expected);
	expect_f("x87 narrow integers", narrow_ir, narrow_expected);
}

/*
 * Checks fp x87 truncate control word: the control word is saved, ORed with
 * 0x0c00 (rounding control, bits 10 and 11, set to 11 = toward zero; 3072),
 * installed, the conversion done and the saved word put back.  A result narrower
 * than 64 bits, signed or not, converts as a signed 64-bit integer; an unsigned
 * 64-bit result compares with 2^63 first, takes it off when at or above it and
 * sets the top bit with an exclusive or.
 */
static void
test_fp_x87_truncate_control_word(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0x3fff:7",
		"  v2 = const.f80 0x3fff:1",
		"  v3 = fptosi.i32.f80 v2",
		"  v4 = fptosi.i64.f80 v2",
		"  v5 = fptoui.i16.f80 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV [s0+0].8, $7",
		"1: MOV [s0+8].2, $16383",
		"1: MOV [s1+0].8, $1",
		"1: MOV [s1+8].2, $16383",
		"1: FNSTCW [s2+0].2",
		"1: MOVZX v3.4, [s2+0].2",
		"1: OR v3.4, $3072",
		"1: MOV [s3+0].2, v3.2",
		"1: FLDCW [s3+0].2",
		"1: FLD [s1+0].10",
		"1: FISTP [s4+0].8",
		"1: FLDCW [s2+0].2",
		"1: MOV v0.4, [s4+0].4",
		"1: FNSTCW [s5+0].2",
		"1: MOVZX v4.4, [s5+0].2",
		"1: OR v4.4, $3072",
		"1: MOV [s6+0].2, v4.2",
		"1: FLDCW [s6+0].2",
		"1: FLD [s1+0].10",
		"1: FISTP [s7+0].8",
		"1: FLDCW [s5+0].2",
		"1: MOV v1.8, [s7+0].8",
		"1: FNSTCW [s8+0].2",
		"1: MOVZX v5.4, [s8+0].2",
		"1: OR v5.4, $3072",
		"1: MOV [s9+0].2, v5.2",
		"1: FLDCW [s9+0].2",
		"1: FLD [s1+0].10",
		"1: FISTP [s10+0].8",
		"1: FLDCW [s8+0].2",
		"1: MOV v2.2, [s10+0].2",
		"1: RET mask=0",
		NULL
	};
	static const char *const unsigned_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0x3fff:7",
		"  v2 = const.f80 0x3fff:1",
		"  v3 = fptoui.i64.f80 v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const unsigned_expected[] = {
		"0: JMP b1",
		"1: MOV [s0+0].8, $7",
		"1: MOV [s0+8].2, $16383",
		"1: MOV [s1+0].8, $1",
		"1: MOV [s1+8].2, $16383",
		"1: FNSTCW [s2+0].2",
		"1: MOVZX v1.4, [s2+0].2",
		"1: OR v1.4, $3072",
		"1: MOV [s3+0].2, v1.2",
		"1: FLDCW [s3+0].2",
		"1: MOV [s5+0].4, $1593835520",
		"1: FLD [s5+0].4",
		"1: FLD [s1+0].10",
		"1: FUCOMIP",
		"1: FPOP",
		"1: JCC AE, b3",
		"1: JMP b2",
		"2: FLD [s1+0].10",
		"2: FISTP [s4+0].8",
		"2: FLDCW [s2+0].2",
		"2: MOV v0.8, [s4+0].8",
		"2: JMP b4",
		"3: FLD [s5+0].4",
		"3: FLD [s1+0].10",
		"3: FARITH $1",
		"3: FISTP [s4+0].8",
		"3: FPOP",
		"3: FLDCW [s2+0].2",
		"3: MOV v0.8, [s4+0].8",
		"3: MOVABS v2.8, $-9223372036854775808",
		"3: XOR v0.8, v2.8",
		"3: JMP b4",
		"4: RET mask=0",
		NULL
	};

	expect_f("x87 truncate", ir, expected);

	/* An unsigned 64-bit result branches, with the control word restored on both paths. */
	expect_f("x87 truncate unsigned 64", unsigned_ir, unsigned_expected);
}

/*
 * Checks fp f80 constant store: the low eight bytes are one store of a
 * sign-extended 32-bit immediate when they fit, else built in a register; the
 * top two bytes (sign and exponent) are a 16-bit immediate, stored as a signed
 * value of that width.
 */
static void
test_fp_f80_constant_store(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = const.f80 0xbfff:5",
		"  v2 = const.f80 0x7fff:0xffffffffffffffff",
		"  v3 = const.f80 0x8000:0x80000000",
		"  v4 = const.f80 0x0:0x7fffffff",
		"  v5 = const.f80 0x3fff:0xc000000000000000",
		"  v6 = const.f80 0x1:0xffffffff80000000",
		"  v7 = const.f80 0x1:0xffffffff7fffffff",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV [s0+0].8, $5",
		"1: MOV [s0+8].2, $-16385",
		"1: MOV [s1+0].8, $-1",
		"1: MOV [s1+8].2, $32767",
		"1: MOVABS v0.8, $2147483648",
		"1: MOV [s2+0].8, v0.8",
		"1: MOV [s2+8].2, $-32768",
		"1: MOV [s3+0].8, $2147483647",
		"1: MOV [s3+8].2, $0",
		"1: MOVABS v1.8, $-4611686018427387904",
		"1: MOV [s4+0].8, v1.8",
		"1: MOV [s4+8].2, $16383",
		"1: MOV [s5+0].8, $-2147483648",
		"1: MOV [s5+8].2, $1",
		"1: MOVABS v2.8, $-2147483649",
		"1: MOV [s6+0].8, v2.8",
		"1: MOV [s6+8].2, $1",
		"1: RET mask=0",
		NULL
	};

	expect_f("f80 constants", ir, expected);
}

/*
 * Checks fp every opcode covered: the machine code of every floating IR
 * operation was made by the tests above, which is also the check that none of
 * them stops at an unwritten body.
 */
static void
test_fp_every_opcode_covered(void)
{
	static const enum ir_op operations[] = {
		IR_CONST, IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FNEG, IR_FCMP,
		IR_SITOFP, IR_UITOFP, IR_FPTOSI, IR_FPTOUI, IR_FPEXT, IR_FPTRUNC
	};
	unsigned number;

	/* Each floating operation was lowered. */
	for (number = 0;
	     number < sizeof(operations) / sizeof(operations[0]);
	     number++)
		CHECK_U64(covered_operations[operations[number]], 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_fp_const_zero_and_bits();
	test_fp_arith_ss_sd();
	test_fp_neg_sign_bit();
	test_fp_compare_all_conditions();
	test_fp_compare_fused_branch();
	test_fp_sitofp_widths();
	test_fp_uitofp_u64_sequence();
	test_fp_fptoui_u64_sequence();
	test_fp_resize();
	test_fp_x87_arith_order();
	test_fp_x87_compare();
	test_fp_x87_conversions();
	test_fp_x87_truncate_control_word();
	test_fp_f80_constant_store();
	test_fp_every_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

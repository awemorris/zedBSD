/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 C99 and C17 back end: the stack position of a
 * variable length array, the thread-local models, the atomic operations and
 * the fences, and the calling convention of complex numbers.
 *
 * Each function is written as IR text, lowered, and its machine code printed
 * one instruction per line as "block: OPCODE operands" (the form of
 * test_a64_isel: operands written destination first, "vN" a virtual
 * register, "%name" a physical register, ".N" the width, "$name" a symbol)
 * and compared with a text written by hand from the rules the cases name.
 * The register numbering is the one of the selection: the registers of the IR
 * function come first, in order, then the temporaries the selection makes.
 *
 * Values referenced: [ARMARM] A64 base instructions (LDAR, STLR, LDAXR,
 * STLXR, CLREX, DMB, MRS, MOV to and from sp); [AAELF64] 2026Q3, "Thread-Local
 * Storage"; [AAPCS64] 2026Q3, "Parameter passing" and "Homogeneous
 * Aggregates" (a complex number is a pair of the members of its type).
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

/* The names of the condition codes, indexed by the code. */
static const char *const condition_names[15] = {
	"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"
};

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

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	switch (opcode) {
	case A64_MOV: return "MOV";
	case A64_MOVZ: return "MOVZ";
	case A64_MOVK: return "MOVK";
	case A64_MOVN: return "MOVN";
	case A64_ORR_IMM_ZR: return "ORR_IMM_ZR";
	case A64_ADD: return "ADD";
	case A64_SUB: return "SUB";
	case A64_AND: return "AND";
	case A64_ORR: return "ORR";
	case A64_EOR: return "EOR";
	case A64_MVN: return "MVN";
	case A64_NEG: return "NEG";
	case A64_MUL: return "MUL";
	case A64_SDIV: return "SDIV";
	case A64_UDIV: return "UDIV";
	case A64_LSL: return "LSL";
	case A64_LSR: return "LSR";
	case A64_ASR: return "ASR";
	case A64_SXTB: return "SXTB";
	case A64_SXTH: return "SXTH";
	case A64_SXTW: return "SXTW";
	case A64_UXTB: return "UXTB";
	case A64_UXTH: return "UXTH";
	case A64_UXTW: return "UXTW";
	case A64_CMP: return "CMP";
	case A64_CSET: return "CSET";
	case A64_REV16: return "REV16";
	case A64_REV: return "REV";
	case A64_ADRP: return "ADRP";
	case A64_ADD_LO12: return "ADD_LO12";
	case A64_LDR_GOT: return "LDR_GOT";
	case A64_LDR: return "LDR";
	case A64_STR: return "STR";
	case A64_LDR_FP: return "LDR_FP";
	case A64_STR_FP: return "STR_FP";
	case A64_LDP: return "LDP";
	case A64_STP: return "STP";
	case A64_B: return "B";
	case A64_BCOND: return "BCOND";
	case A64_CBZ: return "CBZ";
	case A64_CBNZ: return "CBNZ";
	case A64_TBZ: return "TBZ";
	case A64_TBNZ: return "TBNZ";
	case A64_BL: return "BL";
	case A64_RET: return "RET";
	case A64_JMP_TABLE: return "JMP_TABLE";
	case A64_JT_TARGET: return "JT_TARGET";
	case A64_SUB_SP: return "SUB_SP";
	case A64_ALLOCA_ADDR: return "ALLOCA_ADDR";
	case A64_MOV_FROM_SP: return "MOV_FROM_SP";
	case A64_MOV_TO_SP: return "MOV_TO_SP";
	case A64_FMOV: return "FMOV";
	case A64_FMOV_TO_GPR: return "FMOV_TO_GPR";
	case A64_FMOV_FROM_GPR: return "FMOV_FROM_GPR";
	case A64_FMOV_ZERO: return "FMOV_ZERO";
	case A64_FADD: return "FADD";
	case A64_FSUB: return "FSUB";
	case A64_FMUL: return "FMUL";
	case A64_FDIV: return "FDIV";
	case A64_FNEG: return "FNEG";
	case A64_FCMP: return "FCMP";
	case A64_SCVTF: return "SCVTF";
	case A64_UCVTF: return "UCVTF";
	case A64_FCVTZS: return "FCVTZS";
	case A64_FCVTZU: return "FCVTZU";
	case A64_FCVT: return "FCVT";
	case A64_LDAR: return "LDAR";
	case A64_STLR: return "STLR";
	case A64_ATOMIC_RMW_LOOP: return "ATOMIC_RMW_LOOP";
	case A64_CMPXCHG_LOOP: return "CMPXCHG_LOOP";
	case A64_DMB: return "DMB";
	case A64_MRS_TP: return "MRS_TP";
	case A64_TLS_LE: return "TLS_LE";
	case A64_TLS_IE: return "TLS_IE";
	case A64_TLS_GD: return "TLS_GD";
	case A64_ASM: return "ASM";
	default: return "?";
	}
}

/* Writes one register operand: a virtual register as vN, a physical one by its name. */
static void
print_register(
	struct zc_buf *out,
	cg_reg reg)
{
	/* A virtual register is numbered from CG_VREG_BASE. */
	if (reg >= CG_VREG_BASE) {
		zc_buf_printf(out, "v%u", (unsigned)(reg - CG_VREG_BASE));
		return;
	}

	/* The general registers, then the V registers, then the stack pointer and the zero register. */
	if (reg >= A64_X0 && reg <= A64_X30)
		zc_buf_printf(out, "%%x%u", (unsigned)(reg - A64_X0));
	else if (reg >= A64_V0 && reg <= A64_V31)
		zc_buf_printf(out, "%%v%u", (unsigned)(reg - A64_V0));
	else if (reg == A64_SP)
		zc_buf_puts(out, "%sp");
	else if (reg == A64_XZR)
		zc_buf_puts(out, "%xzr");
	else
		zc_buf_puts(out, "%?");
}

/* Writes the name of a symbol and its addend. */
static void
print_symbol(
	struct zc_buf *out,
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend)
{
	const struct ir_symbol *definition;

	/* The operands count symbols from 1. */
	definition = ir_symbol_at(module, symbol - 1);
	zc_buf_printf(out, "$%s", definition->name);
	if (addend != 0)
		zc_buf_printf(out, "%+ld", (long)addend);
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
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch or a set, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_BCOND && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_CSET && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 15]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == A64_BL) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gpr=%lu fpr=%lu x8=%lu stack=%lu}", packed & 255UL, (packed >> 8) & 255UL, (packed >> 16) & 1UL, packed >> 20);
		return;
	}

	/* The loops carry the access width in the size of their immediate. */
	if (operand->kind == CG_OPD_IMM && (inst->opcode == A64_ATOMIC_RMW_LOOP || inst->opcode == A64_CMPXCHG_LOOP)) {
		zc_buf_printf(out, "$%ld.%u", (long)operand->u.imm, operand->size);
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
			print_symbol(out, module, operand->u.mem.symbol, 0);
		} else {
			print_register(out, operand->u.mem.base);
		}

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		print_symbol(out, module, operand->u.sym.symbol, operand->u.sym.addend);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";
		else if (operand->u.sym.ref == CG_REF_GOT)
			reference = "got";
		else if (operand->u.sym.ref == CG_REF_TLS_LE)
			reference = "tls_le";
		else if (operand->u.sym.ref == CG_REF_TLS_IE)
			reference = "tls_ie";
		else if (operand->u.sym.ref == CG_REF_TLS_GD)
			reference = "tls_gd";

		zc_buf_printf(out, " %s", reference);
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
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_name(inst->opcode));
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

/* Parses IR text given as one text into a fresh module of the arm64 target. */
static void
fixture_parse_text(
	struct fixture *fx,
	const char *text,
	size_t length)
{
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_a64_c17", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_arm64, &fx->diag);

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
}

/* Parses IR text into a fresh module of the arm64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;

	/* Joins the lines and reads them. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	fixture_parse_text(fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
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
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = a64_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &a64_cg_target_ops);
	status = cg_verify(&fx->func, &a64_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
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

/*
 * Lowers a function and compares its machine code with the expected lines.
 *
 * shared is the module's may_be_shared (the choice of the general-dynamic model); the result is a set of bits: 1 when
 * the function was marked as needing a frame pointer and 2 when it was marked as making calls.
 */
static int
expect_function(
	const char *name,
	const char *const *ir_lines,
	int shared,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int flags;

	/* Parses the module; the model is chosen from the flag the driver sets after the parse. */
	flags = 0;
	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		fx.module.may_be_shared = shared;
		fixture_lower(&fx, "f");
	}

	/* Compares the printed machine code with the hand-written text. */
	if (fx.lowered) {
		if (fx.func.needs_frame_pointer)
			flags |= 1;

		if (fx.func.has_calls)
			flags |= 2;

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
	return flags;
}

/*
 * Checks a64 c17 atomic load store orders.
 *
 * Procedure referenced: [ARMARM] LDAR and STLR; [C17] 7.17.3.  A relaxed access is a plain load or store; every
 * stronger order of a load (consume, acquire, seq_cst) is a load-acquire and every stronger order of a store
 * (release, seq_cst) is a store-release.  The width of the access is the memory operand's; a stored zero comes from
 * the zero register.
 */
static void
test_a64_c17_atomic_load_store_orders(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2, i64 v3, i8 v4, i16 v5) -> i32 {",
		"b0:",
		"  v6 = atomic.load.i32 [v1] relaxed",
		"  v7 = atomic.load.i32 [v1] acquire",
		"  v8 = atomic.load.i64 [v1] seq_cst",
		"  v9 = atomic.load.i8 [v1] consume",
		"  v10 = atomic.load.i16 [v1] seq_cst",
		"  atomic.store.i32 [v1], v2 relaxed",
		"  atomic.store.i64 [v1], v3 release",
		"  atomic.store.i8 [v1], v4 seq_cst",
		"  atomic.store.i32 [v1], 0 seq_cst",
		"  atomic.store.i16 [v1], v5 relaxed",
		"  atomic.store.i64 [v1], 7 release",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.4, %x3.4",
		"0: MOV v4.4, %x4.4",
		"0: B b1",
		"1: LDR v5.4, [v0+0].4",
		"1: LDAR v6.4, [v0+0].4",
		"1: LDAR v7.8, [v0+0].8",
		"1: LDAR v8.4, [v0+0].1",
		"1: LDAR v9.4, [v0+0].2",
		"1: STR v1.4, [v0+0].4",
		"1: STLR v2.8, [v0+0].8",
		"1: STLR v3.4, [v0+0].1",
		"1: STLR %xzr.4, [v0+0].4",
		"1: STR v4.4, [v0+0].2",
		"1: MOVZ v10.8, $7, $0",
		"1: STLR v10.8, [v0+0].8",
		"1: MOV %x0.4, v6.4",
		"1: RET mask=1",
		NULL
	};

	expect_function("load store orders", ir, 0, expected);
}

/*
 * Checks a64 c17 rmw loop expansion.
 *
 * Procedure referenced: [ARMARM] B2.9 (the exclusive pair); the pseudo-instruction takes the address in x9 and the
 * operand in x10 and gives the old value in x12, so that nothing a spill makes can come inside the loop: the
 * neighbours of the pseudo are only copies.  The operation numbers are those of enum ir_rmw_op (xchg 0, add 1,
 * sub 2) and the size of the operand is the access width.
 */
static void
test_a64_c17_rmw_loop_expansion(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  v5 = atomic.rmw.xchg.i64 [v1], v3 relaxed",
		"  v6 = atomic.rmw.sub.i8 [v1], 1 acq_rel",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.4, %x1.4",
		"0: MOV v2.8, %x2.8",
		"0: B b1",
		"1: MOV %x9.8, v0.8",
		"1: MOV %x10.8, v1.8",
		"1: ATOMIC_RMW_LOOP $1.4",
		"1: MOV v3.4, %x12.4",
		"1: MOV %x9.8, v0.8",
		"1: MOV %x10.8, v2.8",
		"1: ATOMIC_RMW_LOOP $0.8",
		"1: MOV v4.8, %x12.8",
		"1: MOVZ v6.4, $1, $0",
		"1: MOV %x9.8, v0.8",
		"1: MOV %x10.8, v6.8",
		"1: ATOMIC_RMW_LOOP $2.1",
		"1: MOV v5.4, %x12.4",
		"1: MOV %x0.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	struct cg_inst probe;
	struct cg_operand_info info;
	struct zc_buf out;
	struct zc_diag diag;
	struct ir_module module;
	const char *text;
	int status;
	unsigned position;

	expect_function("rmw loops", ir, 0, expected);

	/* The pseudo's fixed registers: x9 and x10 read, x12 written, x13 and x15 destroyed. */
	memset(&probe, 0, sizeof(probe));
	probe.opcode = A64_ATOMIC_RMW_LOOP;
	probe.operand_count = 1;
	probe.op[0] = cg_opd_imm(1, 8);
	memset(&info, 0, sizeof(info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info.tied[position] = -1;

	a64_operand_info(&probe, &info);
	CHECK(info.implicit_uses != NULL && info.implicit_uses[0] == A64_X9 && info.implicit_uses[1] == A64_X10 && info.implicit_uses[2] == CG_REG_NONE);
	CHECK(info.implicit_defs != NULL && info.implicit_defs[0] == A64_X12 && info.implicit_defs[1] == CG_REG_NONE);
	CHECK(info.clobbers != NULL && info.clobbers[0] == A64_X13 && info.clobbers[1] == A64_X15 && info.clobbers[2] == CG_REG_NONE);
	CHECK_I64(info.is_call, 0);
	CHECK_I64(info.is_terminator, 0);

	/* The whole pipeline writes the loop as one unbroken run of four instructions between the copies. */
	zc_diag_init(&diag, "test_a64_c17", NULL);
	ir_module_init(&module, &zc_target_arm64, &diag);
	status = ir_parse("func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = atomic.rmw.add.i64 [v1], v2 seq_cst\n  ret v3\n}\n", strlen("func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = atomic.rmw.add.i64 [v1], v2 seq_cst\n  ret v3\n}\n"), "case.ir", &module);
	CHECK_I64(status, 0);
	zc_buf_init(&out);
	status = cg_compile_with(&module, &a64_cg_target_ops, 0, &out, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&out, 0);
	text = (const char *)out.data;
	CHECK(strstr(text, "1:\n\tldaxr\tx12, [x9]\n\tadd\tx13, x12, x10\n\tstlxr\tw15, x13, [x9]\n\tcbnz\tw15, 1b\n") != NULL);
	CHECK(strstr(text, "\tmov\tx9, ") != NULL);
	CHECK(strstr(text, "\tmov\tx10, ") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/*
 * Checks a64 c17 cmpxchg expansion.
 *
 * Procedure referenced: [ARMARM] B2.9 and CLREX; [C17] 7.17.7.4.  The object's address is in x9, the expected value
 * (read from its place) in x10 and the new value in x11; the loop leaves the old value in x12.  The result is the
 * comparison of x12 with x10 and a failed exchange writes the old value back where the expected one was, in a block
 * of its own.  A byte and a halfword are zero-extended on both sides before the comparison.  Each exchange makes
 * two blocks (the write-back and the join), numbered after the block of the function.
 */
static void
test_a64_c17_cmpxchg_expansion(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3, i32 v4, i8 v5, i16 v6) -> i32 {",
		"b0:",
		"  v7 = cmpxchg.i64 [v1], [v2], v3 seq_cst acquire",
		"  v8 = cmpxchg.i32 [v1], [v2], v4 relaxed relaxed",
		"  v9 = cmpxchg.i8 [v1], [v2], v5 acq_rel relaxed",
		"  v10 = cmpxchg.i16 [v1], [v2], v6 release relaxed",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: MOV v1.8, %x1.8",
		"0: MOV v2.8, %x2.8",
		"0: MOV v3.4, %x3.4",
		"0: MOV v4.4, %x4.4",
		"0: MOV v5.4, %x5.4",
		"0: B b1",
		"1: MOV %x9.8, v0.8",
		"1: LDR %x10.8, [v1+0].8",
		"1: MOV %x11.8, v2.8",
		"1: CMPXCHG_LOOP $0.8",
		"1: CMP %x12.8, %x10.8",
		"1: CSET v6.4, eq",
		"1: MOV v10.8, %x12.8",
		"1: BCOND eq, b3",
		"1: B b2",
		"2: STR v10.8, [v1+0].8",
		"2: B b3",
		"3: MOV %x9.8, v0.8",
		"3: LDR %x10.4, [v1+0].4",
		"3: MOV %x11.8, v3.8",
		"3: CMPXCHG_LOOP $0.4",
		"3: CMP %x12.4, %x10.4",
		"3: CSET v7.4, eq",
		"3: MOV v11.4, %x12.4",
		"3: BCOND eq, b5",
		"3: B b4",
		"4: STR v11.4, [v1+0].4",
		"4: B b5",
		"5: MOV %x9.8, v0.8",
		"5: LDR %x10.4, [v1+0].1",
		"5: MOV %x11.8, v4.8",
		"5: CMPXCHG_LOOP $0.1",
		"5: UXTB %x12.4, %x12.4",
		"5: UXTB %x10.4, %x10.4",
		"5: CMP %x12.4, %x10.4",
		"5: CSET v8.4, eq",
		"5: MOV v12.4, %x12.4",
		"5: BCOND eq, b7",
		"5: B b6",
		"6: STR v12.4, [v1+0].1",
		"6: B b7",
		"7: MOV %x9.8, v0.8",
		"7: LDR %x10.4, [v1+0].2",
		"7: MOV %x11.8, v5.8",
		"7: CMPXCHG_LOOP $0.2",
		"7: UXTH %x12.4, %x12.4",
		"7: UXTH %x10.4, %x10.4",
		"7: CMP %x12.4, %x10.4",
		"7: CSET v9.4, eq",
		"7: MOV v13.4, %x12.4",
		"7: BCOND eq, b9",
		"7: B b8",
		"8: STR v13.4, [v1+0].2",
		"8: B b9",
		"9: MOV %x0.4, v6.4",
		"9: RET mask=1",
		NULL
	};
	struct cg_inst probe;
	struct cg_operand_info info;
	struct zc_buf out;
	struct zc_diag diag;
	struct ir_module module;
	const char *text;
	const char *source;
	int status;
	unsigned position;

	expect_function("cmpxchg", ir, 0, expected);

	/* The pseudo's fixed registers: x9, x10 and x11 read, x12 written, x15 destroyed. */
	memset(&probe, 0, sizeof(probe));
	probe.opcode = A64_CMPXCHG_LOOP;
	probe.operand_count = 1;
	probe.op[0] = cg_opd_imm(0, 8);
	memset(&info, 0, sizeof(info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info.tied[position] = -1;

	a64_operand_info(&probe, &info);
	CHECK(info.implicit_uses != NULL && info.implicit_uses[0] == A64_X9 && info.implicit_uses[1] == A64_X10 && info.implicit_uses[2] == A64_X11 && info.implicit_uses[3] == CG_REG_NONE);
	CHECK(info.implicit_defs != NULL && info.implicit_defs[0] == A64_X12 && info.implicit_defs[1] == CG_REG_NONE);
	CHECK(info.clobbers != NULL && info.clobbers[0] == A64_X15 && info.clobbers[1] == CG_REG_NONE);

	/* The whole pipeline writes the loop of an eight-byte exchange as the fixed text. */
	source = "func $f global (i64 v1, i64 v2, i64 v3) -> i32 {\nb0:\n  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst\n  ret v4\n}\n";
	zc_diag_init(&diag, "test_a64_c17", NULL);
	ir_module_init(&module, &zc_target_arm64, &diag);
	status = ir_parse(source, strlen(source), "case.ir", &module);
	CHECK_I64(status, 0);
	zc_buf_init(&out);
	status = cg_compile_with(&module, &a64_cg_target_ops, 0, &out, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&out, 0);
	text = (const char *)out.data;
	CHECK(strstr(text, "1:\n\tldaxr\tx12, [x9]\n\tcmp\tx12, x10\n\tb.ne\t2f\n\tstlxr\tw15, x11, [x9]\n\tcbnz\tw15, 1b\n\tb\t3f\n2:\n\tclrex\n3:\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/*
 * Checks a64 c17 fences.
 *
 * Procedure referenced: [ARMARM] DMB and its ISH and ISHLD options; [C17] 7.17.4.  An acquire (and a consume) fence
 * is the load barrier, option 1; a release, acquire-release or sequentially consistent fence is the full barrier,
 * option 0; a relaxed fence and every signal fence write nothing.
 */
static void
test_a64_c17_fences(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence relaxed",
		"  fence acquire",
		"  fence release",
		"  fence acq_rel",
		"  fence seq_cst",
		"  fence consume",
		"  fence.signal seq_cst",
		"  fence.signal acquire",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: DMB $1",
		"1: DMB $0",
		"1: DMB $0",
		"1: DMB $0",
		"1: DMB $1",
		"1: RET mask=0",
		NULL
	};

	expect_function("fences", ir, 0, expected);
}

/*
 * Checks a64 c17 tls le ie gd sequences.
 *
 * Procedure referenced: [AAELF64] 2026Q3, "Thread-Local Storage".  A defined symbol of an executable is local-exec
 * (the thread pointer, then the offset added in two steps, with the addend of the address in the symbol operand);
 * any other symbol of an executable is initial-exec (the offset loaded from the GOT, then added to the thread
 * pointer, with a nonzero addend added after it); a module that may go into a shared object is general-dynamic (the
 * four-instruction call, whose result in x0 is copied out and has the addend added after it).
 */
static void
test_a64_c17_tls_le_ie_gd_sequences(void)
{
	static const char *const ir_le[] = {
		"object $v size 8 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $v",
		"  v2 = globaladdr $v+4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_le[] = {
		"0: B b1",
		"1: MRS_TP v2.8",
		"1: TLS_LE v0.8, v2.8, $v tls_le",
		"1: MRS_TP v3.8",
		"1: TLS_LE v1.8, v3.8, $v+4 tls_le",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const ir_ie[] = {
		"declare object $w tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $w",
		"  v2 = globaladdr $w+16",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_ie[] = {
		"0: B b1",
		"1: TLS_IE v0.8, $w tls_ie",
		"1: MRS_TP v2.8",
		"1: ADD v0.8, v0.8, v2.8",
		"1: TLS_IE v1.8, $w tls_ie",
		"1: MRS_TP v3.8",
		"1: ADD v1.8, v1.8, v3.8",
		"1: ADD v1.8, v1.8, $16",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_gd_definition[] = {
		"0: B b1",
		"1: TLS_GD $v tls_gd",
		"1: MOV v0.8, %x0.8",
		"1: TLS_GD $v tls_gd",
		"1: MOV v1.8, %x0.8",
		"1: ADD v1.8, v1.8, $4",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_gd[] = {
		"0: B b1",
		"1: TLS_GD $w tls_gd",
		"1: MOV v0.8, %x0.8",
		"1: TLS_GD $w tls_gd",
		"1: MOV v1.8, %x0.8",
		"1: ADD v1.8, v1.8, $16",
		"1: MOV %x0.8, v1.8",
		"1: RET mask=1",
		NULL
	};

	int flags;

	/* A module that is not a shared object's chooses by what the symbol is, and makes no call. */
	flags = expect_function("local-exec", ir_le, 0, expected_le);
	CHECK_I64(flags & 2, 0);
	flags = expect_function("initial-exec", ir_ie, 0, expected_ie);
	CHECK_I64(flags & 2, 0);

	/* A module that may be shared calls for every symbol, defined or not, and the function is one that makes calls. */
	flags = expect_function("general-dynamic", ir_ie, 1, expected_gd);
	CHECK_I64(flags & 2, 2);
	flags = expect_function("general-dynamic of a definition", ir_le, 1, expected_gd_definition);
	CHECK_I64(flags & 2, 2);
}

/*
 * Checks a64 c17 vla stack save restore.
 *
 * Procedure referenced: [ARMARM] ADD (immediate) (the form that reads and writes sp, which is how "mov x, sp" and
 * "mov sp, x" are written).  The saved position is the stack pointer and the restore writes it back, in between
 * which a variable-sized block takes room below it; the function needs the frame pointer because sp moves.
 */
static void
test_a64_c17_vla_stack_save_restore(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  v2 = stacksave",
		"  v3 = alloca v1 align 16",
		"  stackrestore v2",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: MOV_FROM_SP v1.8",
		"1: ADD v3.8, v0.8, $15",
		"1: AND v3.8, v3.8, $-16",
		"1: SUB_SP v3.8",
		"1: ALLOCA_ADDR v2.8",
		"1: MOV_TO_SP v1.8",
		"1: RET mask=0",
		NULL
	};
	static const char *const ir_save_only[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = stacksave",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_save_only[] = {
		"0: B b1",
		"1: MOV_FROM_SP v0.8",
		"1: RET mask=0",
		NULL
	};
	static const char *const ir_restore_only[] = {
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  stackrestore v1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected_restore_only[] = {
		"0: MOV v0.8, %x0.8",
		"0: B b1",
		"1: MOV_TO_SP v0.8",
		"1: RET mask=0",
		NULL
	};
	int flags;

	/* The block takes room below the saved position, and the frame pointer is needed. */
	flags = expect_function("stack save and restore", ir, 0, expected);
	CHECK_I64(flags & 1, 1);

	/* A save or a restore alone moves or reads sp, so each needs the frame pointer by itself. */
	flags = expect_function("stack save", ir_save_only, 0, expected_save_only);
	CHECK_I64(flags & 1, 1);
	flags = expect_function("stack restore", ir_restore_only, 0, expected_restore_only);
	CHECK_I64(flags & 1, 1);
}

/* Checks the register of one piece of an argument or result. */
static void
expect_piece(
	const struct a64_arg_loc *loc,
	unsigned index,
	cg_reg reg,
	uint64_t value_offset,
	unsigned size)
{
	CHECK_U64(loc->parts[index].reg, reg);
	CHECK_U64(loc->parts[index].value_offset, value_offset);
	CHECK_U64(loc->parts[index].size, size);
}

/*
 * Checks a64 complex float hfa.
 *
 * Procedure referenced: [AAPCS64] 2026Q3, "Homogeneous Aggregates" and "Parameter passing" (Stage C of an HFA: one V
 * register for each member).  A float _Complex is two floats, an HFA of two members of four bytes: the first
 * argument goes in the low four bytes of v0 and v1 and the result comes back there.  An integer argument that
 * follows takes x0 (the stages count the two kinds of register apart).
 */
static void
test_a64_complex_float_hfa(void)
{
	static const struct ir_agg_leaf leaves[] = { {0, IR_F32, 0}, {4, IR_F32, 0} };
	static const struct ir_agg complex_float = { 8, 4, 2, leaves, IR_AGG_COMPLEX, 4 };
	struct a64_classification cls;
	struct a64_call_layout layout;
	struct zc_arena arena;
	enum ir_type types[2];
	const struct ir_agg *aggs[2];
	enum ir_type member;
	unsigned count;

	/* Two members of one floating type. */
	CHECK_I64(a64_is_hfa(&complex_float, &member, &count), 1);
	CHECK_U64(member, IR_F32);
	CHECK_U64(count, 2);
	a64_classify(IR_BLK, &complex_float, &cls);
	CHECK_U64(cls.kind, A64_ARG_HFA);
	CHECK_U64(cls.reg_count, 2);
	CHECK_U64(cls.member_type, IR_F32);
	CHECK_U64(cls.member_size, 4);
	CHECK_U64(cls.size, 8);

	/* An argument in v0 and v1, an integer after it in x0, and the result in v0 and v1. */
	zc_arena_init(&arena, 0);
	types[0] = IR_BLK;
	types[1] = IR_I32;
	aggs[0] = &complex_float;
	aggs[1] = NULL;
	a64_layout_call(2, types, aggs, IR_BLK, &complex_float, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 2);
	CHECK_I64(layout.args[0].on_stack, 0);
	expect_piece(&layout.args[0], 0, A64_V0, 0, 4);
	expect_piece(&layout.args[0], 1, A64_V1, 4, 4);
	CHECK_U64(layout.args[1].part_count, 1);
	expect_piece(&layout.args[1], 0, A64_X0, 0, 4);
	CHECK_U64(layout.ret.part_count, 2);
	CHECK_I64(layout.ret.indirect_result, 0);
	expect_piece(&layout.ret, 0, A64_V0, 0, 4);
	expect_piece(&layout.ret, 1, A64_V1, 4, 4);
	zc_arena_free(&arena);
}

/*
 * Checks a64 complex long double.
 *
 * Procedure referenced: [AAPCS64] 2026Q3, "Homogeneous Aggregates" (the members may be quad-precision) and "Result
 * return".  A long double _Complex is two members of sixteen bytes: the 32 bytes do not make it indirect, because an
 * HFA is passed in registers at Stage B before the rule about composites larger than 16 bytes; it takes q0 and q1.
 * A double _Complex is two members of eight bytes, in the low halves of v0 and v1.
 */
static void
test_a64_complex_long_double(void)
{
	static const struct ir_agg_leaf quad_leaves[] = { {0, IR_F128, 0}, {16, IR_F128, 0} };
	static const struct ir_agg_leaf double_leaves[] = { {0, IR_F64, 0}, {8, IR_F64, 0} };
	static const struct ir_agg complex_quad = { 32, 16, 2, quad_leaves, IR_AGG_COMPLEX, 16 };
	static const struct ir_agg complex_double = { 16, 8, 2, double_leaves, IR_AGG_COMPLEX, 8 };
	struct a64_classification cls;
	struct a64_call_layout layout;
	struct zc_arena arena;
	enum ir_type types[1];
	const struct ir_agg *aggs[1];

	a64_classify(IR_BLK, &complex_quad, &cls);
	CHECK_U64(cls.kind, A64_ARG_HFA);
	CHECK_U64(cls.reg_count, 2);
	CHECK_U64(cls.member_type, IR_F128);
	CHECK_U64(cls.member_size, 16);
	CHECK_U64(cls.size, 32);
	CHECK_U64(cls.align, 16);

	/* An argument in q0 and q1, and the result in q0 and q1 (the V register numbers are the q register numbers). */
	zc_arena_init(&arena, 0);
	types[0] = IR_BLK;
	aggs[0] = &complex_quad;
	a64_layout_call(1, types, aggs, IR_BLK, &complex_quad, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 2);
	CHECK_I64(layout.args[0].on_stack, 0);
	CHECK_I64(layout.args[0].by_reference, 0);
	expect_piece(&layout.args[0], 0, A64_V0, 0, 16);
	expect_piece(&layout.args[0], 1, A64_V1, 16, 16);
	CHECK_U64(layout.ret.part_count, 2);
	CHECK_I64(layout.ret.indirect_result, 0);
	expect_piece(&layout.ret, 0, A64_V0, 0, 16);
	expect_piece(&layout.ret, 1, A64_V1, 16, 16);

	/* A double complex is two doubles in v0 and v1. */
	types[0] = IR_BLK;
	aggs[0] = &complex_double;
	a64_layout_call(1, types, aggs, IR_BLK, &complex_double, &arena, &layout);
	expect_piece(&layout.args[0], 0, A64_V0, 0, 8);
	expect_piece(&layout.args[0], 1, A64_V1, 8, 8);
	expect_piece(&layout.ret, 0, A64_V0, 0, 8);
	expect_piece(&layout.ret, 1, A64_V1, 8, 8);
	zc_arena_free(&arena);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_a64_c17_atomic_load_store_orders();
	test_a64_c17_rmw_loop_expansion();
	test_a64_c17_cmpxchg_expansion();
	test_a64_c17_fences();
	test_a64_c17_tls_le_ie_gd_sequences();
	test_a64_c17_vla_stack_save_restore();
	test_a64_complex_float_hfa();
	test_a64_complex_long_double();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

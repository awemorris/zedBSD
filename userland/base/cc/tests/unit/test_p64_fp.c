/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the conversions between integer and floating point of the
 * 64-bit PowerPC.
 *
 * The lowering tests compare the machine instructions of small IR functions
 * with text written by hand from the instruction set (the integer extended to
 * a doubleword, stored in a temporary slot, loaded into a floating register
 * and converted; the other way round through a doubleword that is read back
 * whole or as its low word, which is at the higher address on a big endian
 * CPU).  "vN" is virtual register N (the IR function's registers first, in order,
 * then the temporaries), "sN" a frame slot.
 *
 * The run tests take the same functions through allocation and the frame layout
 * and run the machine instructions on a small machine (the integer and floating
 * instructions the conversions use, with a floating register holding a
 * double as eight bytes): the result must be what C computes for the same
 * conversion, for integers and floating values at the edges of each range.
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
#include "ppc/ppc.h"

/* The size of the memory of the machine and where its stack starts. */
#define MEMORY_SIZE		0x10000UL
#define STACK_TOP		0xF000UL

/* The most instructions the machine runs for one call of a function. */
#define STEP_LIMIT		2000

/* One IR module lowered, allocated and laid out by the 64-bit CPU. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func out;
	int module_ready;
	int function_ready;
};

/* The state of the small machine. */
struct machine {
	uint64_t gpr[32];
	uint64_t fpr[32];
	unsigned char memory[MEMORY_SIZE];
	int failed;
};

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	/* The opcodes the conversions and the frame use. */
	switch (opcode) {
	case PPC_LI: return "LI";
	case PPC_MR: return "MR";
	case PPC_EXTSB: return "EXTSB";
	case PPC_EXTSH: return "EXTSH";
	case PPC_EXTSW: return "EXTSW";
	case PPC_RLDICL: return "RLDICL";
	case PPC_LOAD: return "LOAD";
	case PPC_STORE: return "STORE";
	case PPC_LFD: return "LFD";
	case PPC_STFD: return "STFD";
	case PPC_FMR: return "FMR";
	case PPC_FRSP: return "FRSP";
	case PPC_FCTIDZ: return "FCTIDZ";
	case PPC_FCFID: return "FCFID";
	case PPC_B: return "B";
	case PPC_BLR: return "BLR";
	default: return "?";
	}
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
		if (operand->u.reg >= CG_VREG_BASE)
			zc_buf_printf(out, "v%u.%u", (unsigned)(operand->u.reg - CG_VREG_BASE), operand->size);
		else
			zc_buf_printf(out, "%%%s.%u", ppc_register_name(operand->u.reg, operand->size), operand->size);

		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		zc_buf_printf(out, "[s%ld%+ld].%u", (long)operand->u.mem.slot, (long)operand->u.mem.disp, operand->size);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(out, "b%lu", (unsigned long)operand->u.block);
		break;

	default:
		zc_buf_puts(out, "?");
		break;
	}
}

/* Writes the machine function, one instruction a line as "block: OPCODE operands", with a NUL at the end. */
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
			zc_buf_printf(out, "%u: %s", (unsigned)block_number, opcode_name(inst->opcode));
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (position == 0)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

				if (inst->opcode == PPC_BLR)
					zc_buf_printf(out, "mask=%ld", (long)inst->op[position].u.imm);
				else
					print_operand(out, &inst->op[position]);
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

/* Frees what a fixture holds. */
static void
fixture_free(
	struct fixture *fx)
{
	if (fx->function_ready)
		cg_func_free(&fx->out);

	if (fx->module_ready)
		ir_module_free(&fx->module);

	zc_arena_free(&fx->arena);
	memset(fx, 0, sizeof(*fx));
}

/* Parses IR text into a fresh module of the 64-bit target: 0, or -1. */
static int
fixture_parse_text(
	struct fixture *fx,
	const char *text,
	size_t length)
{
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_p64_fp", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_ppc64, &fx->diag);
	fx->module_ready = 1;

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	return status;
}

/* Parses IR text given as lines ended by NULL into a fresh module of the 64-bit target: 0, or -1. */
static int
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Joins the lines and reads them. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = fixture_parse_text(fx, (const char *)text.data, text.length);
	zc_buf_free(&text);
	return status;
}

/* Lowers the IR function "f" of a fixture into machine instructions over virtual registers: 0, or -1. */
static int
fixture_lower(
	struct fixture *fx)
{
	const struct ir_func *func;
	uint32_t symbol;
	int status;

	/* The symbol of the function and its body. */
	symbol = ir_symbol_find(&fx->module, "f");
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return -1;

	func = ir_symbol_at(&fx->module, symbol)->func;

	/* Starts the machine function and lowers into it, then checks the rules the allocator relies on. */
	cg_func_init(&fx->out, &fx->arena, "f");
	fx->function_ready = 1;
	status = p64_cg_target_ops.lower_function(&fx->out, &fx->module, func, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return status;

	cg_func_compute_cfg(&fx->out, &p64_cg_target_ops);
	status = cg_verify(&fx->out, &p64_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	return status;
}

/* Lowers the function f of the IR lines and compares the machine instructions with the expected lines. */
static void
expect_lowering(
	const char *name,
	const char *const *ir_lines,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;
	int status;

	status = fixture_parse(&fx, ir_lines);
	if (status == 0)
		status = fixture_lower(&fx);

	if (status == 0) {
		zc_buf_init(&actual);
		print_function(&actual, &fx.out);
		zc_buf_init(&expected);
		join_lines(&expected, expected_lines);
		zc_buf_putc(&expected, 0);
		compare_text(name, (const char *)actual.data, (const char *)expected.data);
		zc_buf_free(&actual);
		zc_buf_free(&expected);
	}

	fixture_free(&fx);
}

/* Checks the integer to floating conversions: the extension, the store, the load of the doubleword, the conversion. */
static void
test_integer_to_float(void)
{
	static const char *const ir_i32_f64[] = {
		"func $f global (i32 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_i32_f64[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: EXTSW v2.8, v0.4",
		"1: STORE [s0+0].8, v2.8",
		"1: LFD v3.8, [s0+0].8",
		"1: FCFID v1.8, v3.8",
		"1: FMR %f1.8, v1.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir_i32_f32[] = {
		"func $f global (i32 v1) -> f32 {",
		"b0:",
		"  v2 = sitofp.f32.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_i32_f32[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: EXTSW v2.8, v0.4",
		"1: STORE [s0+0].8, v2.8",
		"1: LFD v3.8, [s0+0].8",
		"1: FCFID v4.8, v3.8",
		"1: FRSP v1.4, v4.8",
		"1: FMR %f1.4, v1.4",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir_i64_f64[] = {
		"func $f global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_i64_f64[] = {
		"0: MR v0.8, %r3.8",
		"0: B b1",
		"1: STORE [s0+0].8, v0.8",
		"1: LFD v2.8, [s0+0].8",
		"1: FCFID v1.8, v2.8",
		"1: FMR %f1.8, v1.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir_narrow[] = {
		"func $f global (i8 v1, i16 v2) -> f64 {",
		"b0:",
		"  v3 = sitofp.f64.i8 v1",
		"  v4 = sitofp.f64.i16 v2",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected_narrow[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: B b1",
		"1: EXTSB v4.8, v0.4",
		"1: STORE [s0+0].8, v4.8",
		"1: LFD v5.8, [s0+0].8",
		"1: FCFID v2.8, v5.8",
		"1: EXTSH v6.8, v1.4",
		"1: STORE [s1+0].8, v6.8",
		"1: LFD v7.8, [s1+0].8",
		"1: FCFID v3.8, v7.8",
		"1: FMR %f1.8, v3.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const ir_unsigned[] = {
		"func $f global (i32 v1, i8 v2, i16 v3) -> f32 {",
		"b0:",
		"  v4 = uitofp.f64.i32 v1",
		"  v5 = uitofp.f32.i8 v2",
		"  v6 = uitofp.f32.i16 v3",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected_unsigned[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: MR v2.4, %r5.4",
		"0: B b1",
		"1: RLDICL v6.8, v0.4, $0, $32",
		"1: STORE [s0+0].8, v6.8",
		"1: LFD v7.8, [s0+0].8",
		"1: FCFID v3.8, v7.8",
		"1: RLDICL v8.8, v1.4, $0, $56",
		"1: STORE [s1+0].8, v8.8",
		"1: LFD v9.8, [s1+0].8",
		"1: FCFID v10.8, v9.8",
		"1: FRSP v4.4, v10.8",
		"1: RLDICL v11.8, v2.4, $0, $48",
		"1: STORE [s2+0].8, v11.8",
		"1: LFD v12.8, [s2+0].8",
		"1: FCFID v13.8, v12.8",
		"1: FRSP v5.4, v13.8",
		"1: FMR %f1.4, v5.4",
		"1: BLR mask=4",
		NULL
	};

	/* A 32-bit integer is sign extended to a doubleword, which fcfid converts to a double; a single is that double rounded once. */
	expect_lowering("sitofp i32 to f64", ir_i32_f64, expected_i32_f64);
	expect_lowering("sitofp i32 to f32", ir_i32_f32, expected_i32_f32);

	/* A 64-bit integer needs no extension. */
	expect_lowering("sitofp i64 to f64", ir_i64_f64, expected_i64_f64);

	/* A byte and a halfword are sign extended by the instruction of their width, and each conversion has a slot of its own. */
	expect_lowering("sitofp narrow", ir_narrow, expected_narrow);

	/* An unsigned value is zero extended from its width: the rotate that keeps the low 32, 8 and 16 bits (the mask begins at bit 32, 56 and 48). */
	expect_lowering("uitofp", ir_unsigned, expected_unsigned);
}

/* Checks the floating to integer conversions: the rounding toward zero in a floating register, the store of the doubleword, the load of all of it or of its low word. */
static void
test_float_to_integer(void)
{
	static const char *const ir_f64_i32[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptosi.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_f64_i32[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: FCTIDZ v2.8, v0.8",
		"1: STFD [s0+0].8, v2.8",
		"1: LOAD v1.4, [s0+4].4",
		"1: EXTSW %r3.8, v1.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const ir_f32_i64[] = {
		"func $f global (f32 v1) -> i64 {",
		"b0:",
		"  v2 = fptosi.i64.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_f32_i64[] = {
		"0: FMR v0.4, %f1.4",
		"0: B b1",
		"1: FCTIDZ v2.8, v0.4",
		"1: STFD [s0+0].8, v2.8",
		"1: LOAD v1.8, [s0+0].8",
		"1: MR %r3.8, v1.8",
		"1: BLR mask=1",
		NULL
	};
	static const char *const ir_unsigned[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptoui.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected_unsigned[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: FCTIDZ v2.8, v0.8",
		"1: STFD [s0+0].8, v2.8",
		"1: LOAD v1.4, [s0+4].4",
		"1: EXTSW %r3.8, v1.4",
		"1: BLR mask=1",
		NULL
	};

	/* A signed 32-bit result is the low word of the doubleword, which is at +4 in the slot, then extended for the return; a 64-bit result is the whole doubleword. */
	expect_lowering("fptosi f64 to i32", ir_f64_i32, expected_f64_i32);
	expect_lowering("fptosi f32 to i64", ir_f32_i64, expected_f32_i64);

	/* An unsigned 32-bit result is read the same way (the return extends an int by the function's own rule). */
	expect_lowering("fptoui f64 to i32", ir_unsigned, expected_unsigned);
}

/* Checks a conversion of a constant: the integer is made in its extended form and no extension instruction is written. */
static void
test_constant_source(void)
{
	static const char *const ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = sitofp.f64.i32 -5",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LI v1.8, $-5",
		"1: STORE [s0+0].8, v1.8",
		"1: LFD v2.8, [s0+0].8",
		"1: FCFID v0.8, v2.8",
		"1: FMR %f1.8, v0.8",
		"1: BLR mask=4",
		NULL
	};

	/* The constant is a doubleword already: -5 is made with one li, as a sign extended value. */
	expect_lowering("constant source", ir, expected);
}

/* Checks that conversions in one function use a slot each, stored and loaded through its own. */
static void
test_separate_slots(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = sitofp.f64.i32 v1",
		"  v4 = fptosi.i32.f64 v2",
		"  v5 = uitofp.f64.i32 v1",
		"  ret v4",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf actual;
	const char *found;
	unsigned number;
	unsigned count;
	char pattern[16];

	/* Three conversions: three slots of eight bytes and eight-byte alignment, each named by one store and one load. */
	CHECK_I64(fixture_parse(&fx, ir), 0);
	CHECK_I64(fixture_lower(&fx), 0);
	CHECK_U64(cg_slot_count(&fx.out), 3);
	for (number = 0;
	     number < cg_slot_count(&fx.out);
	     number++) {
		CHECK_U64(cg_slot_at(&fx.out, number)->size, 8);
		CHECK_U64(cg_slot_at(&fx.out, number)->align, 8);
	}

	zc_buf_init(&actual);
	print_function(&actual, &fx.out);
	for (number = 0;
	     number < 3;
	     number++) {
		sprintf(pattern, "[s%u+", number);
		count = 0;
		found = strstr((const char *)actual.data, pattern);
		while (found != NULL) {
			count++;
			found = strstr(found + 1, pattern);
		}

		CHECK_U64(count, 2);
	}

	zc_buf_free(&actual);
	fixture_free(&fx);
}

/* Returns the double a floating register holds. */
static double
fpr_value(
	const struct machine *m,
	unsigned number)
{
	double value;

	/* The register holds the eight bytes of a double. */
	memcpy(&value, &m->fpr[number], sizeof(value));

	/* Succeeded: the value. */
	return value;
}

/* Sets a floating register to a double. */
static void
fpr_set(
	struct machine *m,
	unsigned number,
	double value)
{
	/* The register holds the eight bytes of a double. */
	memcpy(&m->fpr[number], &value, sizeof(value));
}

/* Returns the number of a general register in the hardware's numbering. */
static unsigned
hardware(
	cg_reg reg)
{
	/* r0 is numbered after the others; every other general register is its own number. */
	if (reg == PPC_R0)
		return 0;

	return (unsigned)reg;
}

/* Reads a big endian value from the memory of the machine, or records a failure. */
static uint64_t
machine_read(
	struct machine *m,
	uint64_t address,
	unsigned size)
{
	uint64_t value;
	unsigned number;

	/* An address outside the memory is a failure. */
	if (address + size > MEMORY_SIZE) {
		m->failed = 1;
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value = (value << 8) | (uint64_t)m->memory[address + number];

	/* Succeeded: the value. */
	return value;
}

/* Writes a big endian value to the memory of the machine, or records a failure. */
static void
machine_write(
	struct machine *m,
	uint64_t address,
	unsigned size,
	uint64_t value)
{
	unsigned number;

	/* An address outside the memory is a failure. */
	if (address + size > MEMORY_SIZE) {
		m->failed = 1;
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		m->memory[address + number] = (unsigned char)(value >> (8 * (size - 1 - number)));
}

/*
 * Runs the machine instructions of a function that has been allocated and given its frame, from block 0 to the return.
 *
 * A memory operand is the base register and a displacement that fits 16 bits, and a doubleword access of a general register is at
 * a multiple of 4.  Returns 0, or -1 when the function does something the machine does not know.
 */
static int
machine_run(
	struct machine *m,
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *op;
	uint64_t address;
	uint64_t value;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned steps;
	unsigned mask_begin;
	unsigned shift;
	unsigned memory_position;
	double number;

	/* Starts at the first instruction of the entry block. */
	block_number = 0;
	inst_number = 0;
	steps = 0;
	while (steps < STEP_LIMIT && !m->failed) {
		block = cg_block_at(func, block_number);
		if (inst_number >= cg_inst_count(block))
			return -1;

		inst = cg_inst_at(block, inst_number);
		op = inst->op;
		inst_number++;
		steps++;

		/* Runs the instruction. */
		switch (inst->opcode) {
		case PPC_LI:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)op[1].u.imm;
			break;

		case PPC_MR:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_LIS:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)(op[1].u.imm * 65536);
			break;

		case PPC_ORI:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] | (uint64_t)op[2].u.imm;
			break;

		case PPC_ORIS:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] | ((uint64_t)op[2].u.imm << 16);
			break;

		case PPC_RLDICR:
			/* Rotates left and keeps the bits from the most significant to bit me. */
			shift = (unsigned)op[2].u.imm;
			value = m->gpr[hardware(op[1].u.reg)];
			if (shift != 0)
				value = (value << shift) | (value >> (64 - shift));

			if (op[3].u.imm != 63)
				value &= ~(((uint64_t)1 << (63 - (unsigned)op[3].u.imm)) - 1);

			m->gpr[hardware(op[0].u.reg)] = value;
			break;

		case PPC_ADDI:
			m->gpr[hardware(op[0].u.reg)] = m->gpr[hardware(op[1].u.reg)] + (uint64_t)op[2].u.imm;
			break;

		case PPC_EXTSB:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)(int64_t)(int8_t)m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_EXTSH:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)(int64_t)(int16_t)m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_EXTSW:
			m->gpr[hardware(op[0].u.reg)] = (uint64_t)(int64_t)(int32_t)m->gpr[hardware(op[1].u.reg)];
			break;

		case PPC_RLDICL:
			/* Rotates left and keeps the bits from mb to the end (counted from the most significant). */
			shift = (unsigned)op[2].u.imm;
			mask_begin = (unsigned)op[3].u.imm;
			value = m->gpr[hardware(op[1].u.reg)];
			if (shift != 0)
				value = (value << shift) | (value >> (64 - shift));

			if (mask_begin != 0)
				value &= (((uint64_t)1 << (64 - mask_begin)) - 1);

			m->gpr[hardware(op[0].u.reg)] = value;
			break;

		case PPC_LOAD:
		case PPC_STORE:
		case PPC_LFD:
		case PPC_STFD:
			/* The memory operand is the second operand of a load and the first of a store. */
			memory_position = 0;
			if (inst->opcode == PPC_LOAD || inst->opcode == PPC_LFD)
				memory_position = 1;

			if (op[memory_position].kind != CG_OPD_MEM || op[memory_position].u.mem.slot >= 0 || op[memory_position].u.mem.index != CG_REG_NONE ||
			    op[memory_position].u.mem.disp < -32768 || op[memory_position].u.mem.disp > 32767) {
				m->failed = 1;
				break;
			}

			if ((inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE) && op[memory_position].size == 8 && (op[memory_position].u.mem.disp & 3) != 0) {
				m->failed = 1;
				break;
			}

			address = m->gpr[hardware(op[memory_position].u.mem.base)] + (uint64_t)op[memory_position].u.mem.disp;
			if (inst->opcode == PPC_LOAD)
				m->gpr[hardware(op[0].u.reg)] = machine_read(m, address, op[1].size);
			else if (inst->opcode == PPC_STORE)
				machine_write(m, address, op[0].size, m->gpr[hardware(op[1].u.reg)]);
			else if (inst->opcode == PPC_LFD)
				m->fpr[op[0].u.reg - PPC_F0] = machine_read(m, address, 8);
			else
				machine_write(m, address, 8, m->fpr[op[1].u.reg - PPC_F0]);

			break;

		case PPC_STU:
			/* The store with update of the prologue. */
			address = m->gpr[hardware(op[0].u.mem.base)] + (uint64_t)op[0].u.mem.disp;
			machine_write(m, address, 8, m->gpr[hardware(op[1].u.reg)]);
			m->gpr[hardware(op[0].u.mem.base)] = address;
			break;

		case PPC_FMR:
			m->fpr[op[0].u.reg - PPC_F0] = m->fpr[op[1].u.reg - PPC_F0];
			break;

		case PPC_FRSP:
			/* Rounds the double to a single and holds it as the double of the same value. */
			number = fpr_value(m, op[1].u.reg - PPC_F0);
			fpr_set(m, op[0].u.reg - PPC_F0, (double)(float)number);
			break;

		case PPC_FCTIDZ:
			/* Rounds toward zero to a doubleword (only values that fit are tested). */
			number = fpr_value(m, op[1].u.reg - PPC_F0);
			m->fpr[op[0].u.reg - PPC_F0] = (uint64_t)(int64_t)number;
			break;

		case PPC_FCFID:
			/* The doubleword in the register is a signed integer. */
			number = (double)(int64_t)m->fpr[op[1].u.reg - PPC_F0];
			fpr_set(m, op[0].u.reg - PPC_F0, number);
			break;

		case PPC_B:
			block_number = op[0].u.block;
			inst_number = 0;
			break;

		case PPC_BLR:
			return 0;

		default:
			return -1;
		}
	}

	/* The function did not return in the steps allowed. */
	return -1;
}

/* Takes the function f of an IR text through lowering, allocation and the frame layout, so that the machine can run it: 0, or -1. */
static int
fixture_prepare(
	struct fixture *fx,
	const char *ir)
{
	int status;

	/* Reads and lowers the function. */
	status = fixture_parse_text(fx, ir, strlen(ir));
	if (status == 0)
		status = fixture_lower(fx);

	if (status != 0)
		return status;

	/* Allocates registers and slots, and the frame. */
	status = cg_allocate(&fx->out, &p64_cg_target_ops, 1, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return status;

	p64_cg_target_ops.finish_frame(&fx->out);
	status = cg_verify(&fx->out, &p64_cg_target_ops, 1, &fx->diag);
	CHECK_I64(status, 0);
	return status;
}

/* Runs a prepared function with an integer or floating argument and returns the integer or floating result as bits. */
static uint64_t
call_function(
	struct fixture *fx,
	int input_is_float,
	int output_is_float,
	uint64_t input_bits)
{
	struct machine *m;
	uint64_t output_bits;
	int status;

	/* The machine starts from zero, the argument in its register and the stack where the frame can be taken. */
	m = calloc(1, sizeof(*m));
	CHECK(m != NULL);
	if (m == NULL)
		return 0;

	m->gpr[1] = STACK_TOP;
	if (input_is_float)
		m->fpr[1] = input_bits;
	else
		m->gpr[3] = input_bits;

	/* Runs the function and reads the register the result is returned in. */
	status = machine_run(m, &fx->out);
	CHECK_I64(status, 0);
	CHECK_I64(m->failed, 0);
	if (output_is_float)
		output_bits = m->fpr[1];
	else
		output_bits = m->gpr[3];

	CHECK_U64(m->gpr[1], STACK_TOP);
	free(m);

	/* Succeeded: the register. */
	return output_bits;
}

/* Checks the integer to floating conversions on the machine against C, for values at the edges of each integer range. */
static void
test_run_integer_to_float(void)
{
	static const struct {
		const char *name;
		const char *ir;
		int is_signed;
		unsigned bits;
		int to_single;
	} cases[] = {
		{ "sitofp i32 f64", "func $f global (i32 v1) -> f64 {\nb0:\n  v2 = sitofp.f64.i32 v1\n  ret v2\n}\n", 1, 32, 0 },
		{ "sitofp i32 f32", "func $f global (i32 v1) -> f32 {\nb0:\n  v2 = sitofp.f32.i32 v1\n  ret v2\n}\n", 1, 32, 1 },
		{ "sitofp i64 f64", "func $f global (i64 v1) -> f64 {\nb0:\n  v2 = sitofp.f64.i64 v1\n  ret v2\n}\n", 1, 64, 0 },
		{ "sitofp i16 f64", "func $f global (i16 v1) -> f64 {\nb0:\n  v2 = sitofp.f64.i16 v1\n  ret v2\n}\n", 1, 16, 0 },
		{ "sitofp i8 f32", "func $f global (i8 v1) -> f32 {\nb0:\n  v2 = sitofp.f32.i8 v1\n  ret v2\n}\n", 1, 8, 1 },
		{ "uitofp i32 f64", "func $f global (i32 v1) -> f64 {\nb0:\n  v2 = uitofp.f64.i32 v1\n  ret v2\n}\n", 0, 32, 0 },
		{ "uitofp i32 f32", "func $f global (i32 v1) -> f32 {\nb0:\n  v2 = uitofp.f32.i32 v1\n  ret v2\n}\n", 0, 32, 1 },
		{ "uitofp i16 f64", "func $f global (i16 v1) -> f64 {\nb0:\n  v2 = uitofp.f64.i16 v1\n  ret v2\n}\n", 0, 16, 0 },
		{ "uitofp i8 f64", "func $f global (i8 v1) -> f64 {\nb0:\n  v2 = uitofp.f64.i8 v1\n  ret v2\n}\n", 0, 8, 0 }
	};
	static const int64_t values[] = {
		0, 1, -1, 2, 127, -128, 128, 255, 256, 32767, -32768, 65535, 65536, 123456789, -987654321,
		2147483647, -2147483647 - 1, 4294967295UL, 16777217, 4294967294UL, 3000000000UL,
		9007199254740993L, -9007199254740993L, 9223372036854775807L, -9223372036854775807L - 1
	};
	struct fixture fx;
	double result;
	double expected;
	uint64_t input;
	uint64_t mask;
	uint64_t result_bits;
	unsigned case_number;
	unsigned value_number;
	unsigned long failures_before;

	/* Every function is run on every value, cut to the width of its argument: the machine receives the low bits of r3 with the upper bits filled with a pattern. */
	for (case_number = 0;
	     case_number < sizeof(cases) / sizeof(cases[0]);
	     case_number++) {
		failures_before = check_failures;
		if (fixture_prepare(&fx, cases[case_number].ir) != 0) {
			fixture_free(&fx);
			continue;
		}

		for (value_number = 0;
		     value_number < sizeof(values) / sizeof(values[0]);
		     value_number++) {
			mask = ~(uint64_t)0;
			if (cases[case_number].bits < 64)
				mask = ((uint64_t)1 << cases[case_number].bits) - 1;

			/* The value as the width holds it, and the upper bits of the register filled with a pattern, as a caller that does not extend leaves them. */
			input = ((uint64_t)values[value_number]) & mask;
			if (cases[case_number].bits < 64)
				input |= ~mask & 0xF0F0F0F000000000UL;

			/* What C computes for the same conversion. */
			if (cases[case_number].is_signed) {
				switch (cases[case_number].bits) {
				case 8:
					expected = (double)(int8_t)(input & mask);
					break;
				case 16:
					expected = (double)(int16_t)(input & mask);
					break;
				case 32:
					expected = (double)(int32_t)(input & mask);
					break;
				default:
					expected = (double)(int64_t)input;
					break;
				}
			} else {
				expected = (double)(input & mask);
			}

			if (cases[case_number].to_single)
				expected = (double)(float)expected;

			result_bits = call_function(&fx, 0, 1, input);
			memcpy(&result, &result_bits, sizeof(result));
			CHECK(result == expected);
			if (result != expected)
				printf("  in case %s, value %ld: got %.17g, expected %.17g\n", cases[case_number].name, (long)values[value_number], result, expected);
		}

		if (check_failures != failures_before)
			printf("  in run case %s\n", cases[case_number].name);

		fixture_free(&fx);
	}
}

/* Checks the floating to integer conversions on the machine against C, for values at the edges of each range. */
static void
test_run_float_to_integer(void)
{
	static const struct {
		const char *name;
		const char *ir;
		int is_signed;
		unsigned bits;
		int from_single;
	} cases[] = {
		{ "fptosi f64 i32", "func $f global (f64 v1) -> i32 {\nb0:\n  v2 = fptosi.i32.f64 v1\n  ret v2\n}\n", 1, 32, 0 },
		{ "fptosi f32 i32", "func $f global (f32 v1) -> i32 {\nb0:\n  v2 = fptosi.i32.f32 v1\n  ret v2\n}\n", 1, 32, 1 },
		{ "fptosi f64 i64", "func $f global (f64 v1) -> i64 {\nb0:\n  v2 = fptosi.i64.f64 v1\n  ret v2\n}\n", 1, 64, 0 },
		{ "fptosi f32 i64", "func $f global (f32 v1) -> i64 {\nb0:\n  v2 = fptosi.i64.f32 v1\n  ret v2\n}\n", 1, 64, 1 },
		{ "fptoui f64 i32", "func $f global (f64 v1) -> i32 {\nb0:\n  v2 = fptoui.i32.f64 v1\n  ret v2\n}\n", 0, 32, 0 },
		{ "fptoui f32 i32", "func $f global (f32 v1) -> i32 {\nb0:\n  v2 = fptoui.i32.f32 v1\n  ret v2\n}\n", 0, 32, 1 }
	};
	static const double values[] = {
		0.0, 0.5, 0.9999, 1.0, 1.5, -0.5, -1.0, -1.5, -2.9, 255.75, 65535.99, 2147483647.0, -2147483648.0, 2147483583.0,
		4294967295.0, 3000000000.0, 16777216.0, 123456789.123, 1e10, -1e10, 1e15, -4503599627370496.0
	};
	struct fixture fx;
	uint64_t result;
	uint64_t expected;
	uint64_t input;
	double value;
	unsigned case_number;
	unsigned value_number;
	unsigned long failures_before;

	/* Every function is run on every value that its result type can hold. */
	for (case_number = 0;
	     case_number < sizeof(cases) / sizeof(cases[0]);
	     case_number++) {
		failures_before = check_failures;
		if (fixture_prepare(&fx, cases[case_number].ir) != 0) {
			fixture_free(&fx);
			continue;
		}

		for (value_number = 0;
		     value_number < sizeof(values) / sizeof(values[0]);
		     value_number++) {
			value = values[value_number];
			if (cases[case_number].from_single)
				value = (double)(float)value;

			/* A value outside the range of the result type is undefined. */
			if (cases[case_number].bits == 32 && cases[case_number].is_signed && (value >= 2147483648.0 || value <= -2147483649.0))
				continue;

			if (cases[case_number].bits == 32 && !cases[case_number].is_signed && (value >= 4294967296.0 || value <= -1.0))
				continue;

			/* What C computes: the value truncated toward zero. */
			if (cases[case_number].bits == 64)
				expected = (uint64_t)(int64_t)value;
			else if (cases[case_number].is_signed)
				expected = (uint64_t)(uint32_t)(int32_t)value;
			else
				expected = (uint64_t)(uint32_t)value;

			/* The result of 32 bits is the low word of the register; the upper bits are not defined. */
			memcpy(&input, &value, sizeof(input));
			result = call_function(&fx, 1, 0, input);
			if (cases[case_number].bits == 32)
				result &= 0xFFFFFFFFUL;

			CHECK_U64(result, expected);
			if (result != expected)
				printf("  in case %s, value %.17g\n", cases[case_number].name, value);
		}

		if (check_failures != failures_before)
			printf("  in run case %s\n", cases[case_number].name);

		fixture_free(&fx);
	}
}

/* Checks the conversions of constants on the machine: the constant is made in its extended form, signed or unsigned by the conversion, whatever its width. */
static void
test_run_constants(void)
{
	static const struct {
		const char *ir;
		double expected;
	} cases[] = {
		{ "func $f global () -> f64 {\nb0:\n  v1 = sitofp.f64.i8 -56\n  ret v1\n}\n", -56.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = uitofp.f64.i8 200\n  ret v1\n}\n", 200.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = sitofp.f64.i16 -300\n  ret v1\n}\n", -300.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = uitofp.f64.i16 65535\n  ret v1\n}\n", 65535.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = sitofp.f64.i32 -2147483647\n  ret v1\n}\n", -2147483647.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = uitofp.f64.i32 4294967295\n  ret v1\n}\n", 4294967295.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = uitofp.f64.i32 -1\n  ret v1\n}\n", 4294967295.0 },
		{ "func $f global () -> f64 {\nb0:\n  v1 = sitofp.f64.i64 -4503599627370497\n  ret v1\n}\n", -4503599627370497.0 },
		{ "func $f global () -> f32 {\nb0:\n  v1 = uitofp.f32.i16 40000\n  ret v1\n}\n", 40000.0 }
	};
	struct fixture fx;
	struct zc_buf text;
	uint64_t bits;
	double result;
	unsigned number;

	/* Each function has no argument and returns the converted constant in f1. */
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		if (fixture_prepare(&fx, cases[number].ir) != 0) {
			fixture_free(&fx);
			continue;
		}

		bits = call_function(&fx, 0, 1, 0);
		memcpy(&result, &bits, sizeof(result));
		CHECK(result == cases[number].expected);
		if (result != cases[number].expected)
			printf("  in constant case %u: got %.17g, expected %.17g\n", number, result, cases[number].expected);

		fixture_free(&fx);
	}

	zc_buf_init(&text);
	zc_buf_free(&text);
}

/* Runs a function with two conversions on the machine: both integers are in memory at the end, in two slots, so neither overwrote the other. */
static void
test_run_two_conversions(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i32 v2) -> f64 {",
		"b0:",
		"  v3 = sitofp.f64.i32 v1",
		"  v4 = sitofp.f64.i32 v2",
		"  ret v3",
		"}",
		NULL
	};
	struct fixture fx;
	struct machine *m;
	uint64_t address;
	int found_first;
	int found_second;
	int status;

	/* The first conversion's integer is 7 and the second's is -9; the function returns the first. */
	CHECK_I64(fixture_parse(&fx, ir), 0);
	CHECK_I64(fixture_lower(&fx), 0);
	CHECK_U64(cg_slot_count(&fx.out), 2);
	status = cg_allocate(&fx.out, &p64_cg_target_ops, 1, &fx.diag);
	CHECK_I64(status, 0);
	p64_cg_target_ops.finish_frame(&fx.out);
	m = calloc(1, sizeof(*m));
	CHECK(m != NULL);
	if (m != NULL) {
		m->gpr[1] = STACK_TOP;
		m->gpr[3] = 7;
		m->gpr[4] = (uint64_t)(int64_t)-9;
		status = machine_run(m, &fx.out);
		CHECK_I64(status, 0);
		CHECK(fpr_value(m, 1) == 7.0);

		/* Looks through the frame for the two doublewords: each is there only when the conversions had slots of their own. */
		found_first = 0;
		found_second = 0;
		for (address = STACK_TOP - 256;
		     address < STACK_TOP;
		     address += 8) {
			if (machine_read(m, address, 8) == 7)
				found_first = 1;

			if (machine_read(m, address, 8) == (uint64_t)(int64_t)-9)
				found_second = 1;
		}

		CHECK_I64(found_first, 1);
		CHECK_I64(found_second, 1);
		free(m);
	}

	fixture_free(&fx);
}

int
main(void)
{
	test_integer_to_float();
	test_float_to_integer();
	test_constant_source();
	test_separate_slots();
	test_run_integer_to_float();
	test_run_float_to_integer();
	test_run_constants();
	test_run_two_conversions();
	return check_report("test_p64_fp");
}

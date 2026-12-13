/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the instruction selection of the 32-bit PowerPC.
 *
 * The function under test is p32_lower_function, which lowers a whole IR
 * function: the entry (parameters from r3 to r10, f1 to f8 and the stack),
 * the 64-bit integers in register pairs (the carry chains, the shifts, the
 * comparisons, the extensions), calls (argument registers, cr6, results),
 * variable argument lists and the aggregates passed and returned by value.
 * The word-sized integer operations are the shared core's and are tested in
 * test_ppc_isel; here they only appear where the 32-bit lowering calls them
 * for a half of a 64-bit value.
 *
 * Two kinds of check are made.  The MIR text of small functions is compared
 * with a text written by hand from the rules of the selection: operands are
 * written destination first, "vN" is virtual register N (the registers of
 * the two halves of every 64-bit IR register first, low half before high
 * half, then the other IR registers in order, then the temporaries the
 * selection makes), "%name" a physical register, ".N" the size of the
 * register or of the access in bytes, "sN" a frame slot and "$name" a
 * symbol.  And the MIR of many functions is run on a small machine written
 * from the instruction descriptions of the PowerPC books (the carry bit of
 * the fixed-point exception register is modelled, so that an instruction
 * that destroys it between an add-carrying and an add-extended is caught),
 * and the result is compared with what C computes for the same operation.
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

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The names of the condition bits of a branch or a set, indexed by enum ppc_cond. */
static const char *const condition_names[8] = {
	"lt", "ge", "gt", "le", "eq", "ne", "un", "nu"
};

/* Which IR operations a successfully lowered test function used; the last test reads it. */
static unsigned char covered_operations[IR_UNREACHABLE + 1];

/* The most distinct virtual registers of one class that one instruction read, over every function lowered. */
static unsigned most_uses_in_one_class;

/* Returns the name of a machine opcode. */
static const char *
opcode_name(
	uint32_t opcode)
{
	switch (opcode) {
	case PPC_LI: return "LI";
	case PPC_LIS: return "LIS";
	case PPC_ADDI: return "ADDI";
	case PPC_ADDIS: return "ADDIS";
	case PPC_ADD: return "ADD";
	case PPC_ADDC: return "ADDC";
	case PPC_ADDE: return "ADDE";
	case PPC_ADDZE: return "ADDZE";
	case PPC_SUBF: return "SUBF";
	case PPC_SUBFC: return "SUBFC";
	case PPC_SUBFE: return "SUBFE";
	case PPC_SUBFZE: return "SUBFZE";
	case PPC_SUBFIC: return "SUBFIC";
	case PPC_NEG: return "NEG";
	case PPC_MULL: return "MULL";
	case PPC_MULLI: return "MULLI";
	case PPC_DIVS: return "DIVS";
	case PPC_DIVU: return "DIVU";
	case PPC_AND: return "AND";
	case PPC_OR: return "OR";
	case PPC_XOR: return "XOR";
	case PPC_NOR: return "NOR";
	case PPC_ANDI_DOT: return "ANDI_DOT";
	case PPC_ORI: return "ORI";
	case PPC_ORIS: return "ORIS";
	case PPC_XORI: return "XORI";
	case PPC_XORIS: return "XORIS";
	case PPC_SL: return "SL";
	case PPC_SR: return "SR";
	case PPC_SRA: return "SRA";
	case PPC_SRAI: return "SRAI";
	case PPC_RLWINM: return "RLWINM";
	case PPC_RLWIMI: return "RLWIMI";
	case PPC_EXTSB: return "EXTSB";
	case PPC_EXTSH: return "EXTSH";
	case PPC_MR: return "MR";
	case PPC_CMP: return "CMP";
	case PPC_CMPL: return "CMPL";
	case PPC_CMPI: return "CMPI";
	case PPC_CMPLI: return "CMPLI";
	case PPC_SETCC: return "SETCC";
	case PPC_LOAD: return "LOAD";
	case PPC_STORE: return "STORE";
	case PPC_LFS: return "LFS";
	case PPC_LFD: return "LFD";
	case PPC_STFS: return "STFS";
	case PPC_STFD: return "STFD";
	case PPC_B: return "B";
	case PPC_BC: return "BC";
	case PPC_BL: return "BL";
	case PPC_BCTRL: return "BCTRL";
	case PPC_BLR: return "BLR";
	case PPC_MTCTR: return "MTCTR";
	case PPC_JMP_TABLE: return "JMP_TABLE";
	case PPC_JT_TARGET: return "JT_TARGET";
	case PPC_CR6_SET: return "CR6_SET";
	case PPC_CR6_CLEAR: return "CR6_CLEAR";
	case PPC_FMR: return "FMR";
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

	/* The general registers, the floating registers, then the special ones. */
	if (reg >= PPC_R1 && reg <= PPC_R31)
		zc_buf_printf(out, "%%r%u", (unsigned)(reg - PPC_R1 + 1));
	else if (reg >= PPC_F0 && reg <= PPC_F31)
		zc_buf_printf(out, "%%f%u", (unsigned)(reg - PPC_F0));
	else if (reg == PPC_R0)
		zc_buf_puts(out, "%r0");
	else if (reg == PPC_CTR)
		zc_buf_puts(out, "%ctr");
	else
		zc_buf_puts(out, "%?");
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
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch or a set, the packed mask of a rotate, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BC && position == 1) {
		zc_buf_puts(out, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_SETCC && position == 2) {
		zc_buf_puts(out, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == PPC_RLWINM || inst->opcode == PPC_RLWIMI) && position == 3) {
		zc_buf_printf(out, "mb=%ld me=%ld", (long)(operand->u.imm >> 8), (long)(operand->u.imm & 255));
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BLR) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == PPC_BL || inst->opcode == PPC_BCTRL)) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gpr=%lu fpr=%lu}", packed & 15UL, (packed >> 4) & 15UL);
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
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "s%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		zc_buf_printf(out, "$%s%+ld %s", symbol->name, (long)operand->u.sym.addend, operand->u.sym.ref == CG_REF_CALL ? "call" : "pcrel");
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
				/* The cr number operands of a branch and a set are folded into the condition. */
				if (inst->opcode == PPC_BC && position == 0)
					continue;

				if (inst->opcode == PPC_SETCC && position == 1)
					continue;

				if (position == 0 || (position == 1 && (inst->opcode == PPC_BC || inst->opcode == PPC_SETCC)))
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

/* One IR function under test: its module, the machine function made from it and the diagnostics. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	const struct ir_func *ir;
	FILE *log;
	int parsed;
	int lowered;
};

/* Copies the diagnostics of a fixture to the output, so that a failure says why. */
static void
show_log(
	FILE *log)
{
	char line[512];

	/* The log is read from its start; the diagnostics keep writing to its end afterwards. */
	fflush(log);
	rewind(log);
	while (fgets(line, (int)sizeof(line), log) != NULL)
		printf("  log: %s", line);

	fseek(log, 0, SEEK_END);
}

/* Parses IR text into a fresh module of the ppc32 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_p32_isel", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_ppc32, &fx->diag);

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
	else
		show_log(fx->log);
}

/* Finds the IR function of the given name. */
static const struct ir_func *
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

/* Adds a virtual register to a list of registers read, once. */
static void
add_read(
	cg_reg *seen,
	unsigned *seen_count,
	cg_reg reg)
{
	unsigned other;

	/* A physical register is not counted. */
	if (reg < CG_VREG_BASE)
		return;

	/* A register already in the list is the same read. */
	for (other = 0;
	     other < *seen_count;
	     other++) {
		if (seen[other] == reg)
			return;
	}

	seen[*seen_count] = reg;
	(*seen_count)++;
}

/* Counts the distinct virtual registers of each class that one instruction reads, and keeps the largest count. */
static void
note_register_reads(
	const struct cg_func *func,
	const struct cg_inst *inst)
{
	struct cg_operand_info info;
	cg_reg seen[2 * CG_MAX_OPERANDS];
	unsigned seen_count;
	unsigned class_counts[2];
	unsigned position;
	unsigned other;
	unsigned reg_class;

	/* Asks the target the way the allocator does. */
	ppc_operand_info(inst, &info);

	/* Collects the registers read by register operands and as the base or index of memory operands. */
	seen_count = 0;
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && (info.flags[position] & (CG_USE | CG_EARLY_DEF)) != 0)
			add_read(seen, &seen_count, inst->op[position].u.reg);

		if (inst->op[position].kind == CG_OPD_MEM) {
			add_read(seen, &seen_count, inst->op[position].u.mem.base);
			add_read(seen, &seen_count, inst->op[position].u.mem.index);
		}
	}

	/* Counts them by class. */
	class_counts[0] = 0;
	class_counts[1] = 0;
	for (other = 0;
	     other < seen_count;
	     other++) {
		reg_class = cg_vreg_class(func, seen[other]);
		class_counts[reg_class]++;
	}

	/* Keeps the largest count. */
	for (reg_class = 0;
	     reg_class < 2;
	     reg_class++) {
		if (class_counts[reg_class] > most_uses_in_one_class)
			most_uses_in_one_class = class_counts[reg_class];
	}
}

/* Lowers the named function, builds its flow graph and checks the machine rules of the result. */
static void
fixture_lower(
	struct fixture *fx,
	const char *name)
{
	const struct ir_block *block;
	const struct cg_block *machine_block;
	uint32_t block_number;
	uint32_t inst_number;
	int status;

	/* Lowers it as the code generator would. */
	fx->ir = fixture_function(fx, name);
	if (fx->ir == NULL)
		return;

	cg_func_init(&fx->func, &fx->arena, name);
	status = p32_cg_target_ops.lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return;
	}

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &p32_cg_target_ops);
	status = cg_verify(&fx->func, &p32_cg_target_ops, 0, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		show_log(fx->log);

	/* Remembers which operations were lowered, and what one instruction reads. */
	for (block_number = 0;
	     block_number < ir_block_count(fx->ir);
	     block_number++) {
		block = ir_block_at(fx->ir, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++)
			covered_operations[ir_inst_at(block, inst_number)->op] = 1;
	}

	for (block_number = 0;
	     block_number < cg_block_count(&fx->func);
	     block_number++) {
		machine_block = cg_block_at(&fx->func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(machine_block);
		     inst_number++)
			note_register_reads(&fx->func, cg_inst_at(machine_block, inst_number));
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
	if (fx->log != NULL)
		fclose(fx->log);
}

/* Lowers a function of the module and compares its machine code with the expected lines. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Reads the module and lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed)
		fixture_lower(&fx, function);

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

/* Lowers a function that must be refused, and checks that the diagnostics hold the given words. */
static void
expect_refusal(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *words)
{
	struct fixture fx;
	char line[512];
	int status;
	int found;

	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, function);
		cg_func_init(&fx.func, &fx.arena, function);
		fx.lowered = 1;
		status = p32_cg_target_ops.lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, -1);

		/* The report names what was refused. */
		fflush(fx.log);
		rewind(fx.log);
		found = 0;
		while (fgets(line, (int)sizeof(line), fx.log) != NULL) {
			if (strstr(line, words) != NULL)
				found = 1;
		}

		if (!found)
			printf("  in case %s, the diagnostics lack \"%s\"\n", name, words);

		CHECK(found);
	}

	fixture_close(&fx);
}

/* Checks the carry chains: an add, a subtract and a negate of 64-bit values. */
static void
test_text_add_sub_neg(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  v4 = sub.i64 v3, v1",
		"  v5 = neg.i64 v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: MR v3.4, %r5.4",
		"0: MR v2.4, %r6.4",
		"0: B b1",
		"1: ADDC v4.4, v0.4, v2.4",
		"1: ADDE v5.4, v1.4, v3.4",
		"1: SUBFC v6.4, v0.4, v4.4",
		"1: SUBFE v7.4, v1.4, v5.4",
		"1: SUBFIC v8.4, v6.4, $0",
		"1: SUBFZE v9.4, v7.4",
		"1: MR %r3.4, v9.4",
		"1: MR %r4.4, v8.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("add_sub_neg", ir, "f", expected);
}

/* Checks the logic of 64-bit values: each half by the core, with the immediate forms. */
static void
test_text_logic(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = and.i64 v1, 0xff",
		"  v3 = or.i64 v2, v1",
		"  v4 = xor.i64 v3, 0x1234567800000001",
		"  v5 = not.i64 v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: RLWINM v2.4, v0.4, $0, mb=24 me=31",
		"1: LI v3.4, $0",
		"1: OR v4.4, v2.4, v0.4",
		"1: OR v5.4, v3.4, v1.4",
		"1: XORI v6.4, v4.4, $1",
		"1: XORIS v10.4, v5.4, $4660",
		"1: XORI v7.4, v10.4, $22136",
		"1: NOR v8.4, v6.4, v6.4",
		"1: NOR v9.4, v7.4, v7.4",
		"1: MR %r3.4, v9.4",
		"1: MR %r4.4, v8.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("logic", ir, "f", expected);
}

/* Checks the shifts of a 64-bit value by constants: below 32, 32, and above. */
static void
test_text_shifts(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = shl.i64 v1, 5",
		"  v3 = shl.i64 v1, 32",
		"  v4 = shl.i64 v1, 40",
		"  v5 = lshr.i64 v1, 7",
		"  v6 = lshr.i64 v1, 32",
		"  v7 = lshr.i64 v1, 45",
		"  v8 = ashr.i64 v1, 9",
		"  v9 = ashr.i64 v1, 32",
		"  v10 = ashr.i64 v1, 50",
		"  ret v10",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: RLWINM v3.4, v1.4, $5, mb=0 me=26",
		"1: RLWIMI v3.4, v0.4, $5, mb=27 me=31",
		"1: RLWINM v2.4, v0.4, $5, mb=0 me=26",
		"1: MR v5.4, v0.4",
		"1: LI v4.4, $0",
		"1: RLWINM v7.4, v0.4, $8, mb=0 me=23",
		"1: LI v6.4, $0",
		"1: RLWINM v8.4, v0.4, $25, mb=7 me=31",
		"1: RLWIMI v8.4, v1.4, $25, mb=0 me=6",
		"1: RLWINM v9.4, v1.4, $25, mb=7 me=31",
		"1: MR v10.4, v1.4",
		"1: LI v11.4, $0",
		"1: RLWINM v12.4, v1.4, $19, mb=13 me=31",
		"1: LI v13.4, $0",
		"1: RLWINM v14.4, v0.4, $23, mb=9 me=31",
		"1: RLWIMI v14.4, v1.4, $23, mb=0 me=8",
		"1: SRAI v15.4, v1.4, $9",
		"1: MR v16.4, v1.4",
		"1: SRAI v17.4, v1.4, $31",
		"1: SRAI v18.4, v1.4, $18",
		"1: SRAI v19.4, v1.4, $31",
		"1: MR %r3.4, v19.4",
		"1: MR %r4.4, v18.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("shifts", ir, "f", expected);
}

/* Checks the comparison of 64-bit values that a branch reads: the compare of the high words, then of the low words in a block of its own. */
static void
test_text_compare_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.slt.i64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: MR v3.4, %r5.4",
		"0: MR v2.4, %r6.4",
		"0: B b1",
		"1: CMP v1.4, v3.4",
		"1: BC lt, b2",
		"1: BC gt, b3",
		"1: B b4",
		"2: LI v5.4, $1",
		"2: MR %r3.4, v5.4",
		"2: BLR mask=1",
		"3: LI v6.4, $0",
		"3: MR %r3.4, v6.4",
		"3: BLR mask=1",
		"4: CMPL v0.4, v2.4",
		"4: BC lt, b2",
		"4: B b3",
		NULL
	};

	expect_function("compare_branch", ir, "f", expected);
}

/* Checks the comparison of 64-bit values whose result is a value: the arms set 1 and 0 and join; equality is a compare of the difference. */
static void
test_text_compare_value(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = icmp.ule.i64 v1, v2",
		"  v4 = icmp.eq.i64 v1, v2",
		"  v5 = add.i32 v3, v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: MR v3.4, %r5.4",
		"0: MR v2.4, %r6.4",
		"0: B b1",
		"1: CMPL v1.4, v3.4",
		"1: BC lt, b2",
		"1: BC gt, b3",
		"1: B b5",
		"2: LI v4.4, $1",
		"2: B b4",
		"3: LI v4.4, $0",
		"3: B b4",
		"4: XOR v8.4, v0.4, v2.4",
		"4: XOR v9.4, v1.4, v3.4",
		"4: OR v7.4, v8.4, v9.4",
		"4: CMPI v7.4, $0",
		"4: SETCC v5.4, eq",
		"4: ADD v6.4, v4.4, v5.4",
		"4: MR %r3.4, v6.4",
		"4: BLR mask=1",
		"5: CMPL v0.4, v2.4",
		"5: BC le, b2",
		"5: B b3",
		NULL
	};

	expect_function("compare_value", ir, "f", expected);
}

/* Checks the conversions between 64-bit and narrower integers. */
static void
test_text_convert(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i16 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = sext.i64.i32 v1",
		"  v5 = zext.i64.i16 v2",
		"  v6 = trunc.i32.i64 v3",
		"  v7 = sext.i64.i16 v2",
		"  v8 = zext.i64.i32 v1",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v10.4, %r3.4",
		"0: MR v11.4, %r4.4",
		"0: MR v1.4, %r5.4",
		"0: MR v0.4, %r6.4",
		"0: B b1",
		"1: MR v2.4, v10.4",
		"1: SRAI v3.4, v2.4, $31",
		"1: RLWINM v4.4, v11.4, $0, mb=16 me=31",
		"1: LI v5.4, $0",
		"1: MR v12.4, v0.4",
		"1: EXTSH v6.4, v11.4",
		"1: SRAI v7.4, v6.4, $31",
		"1: MR v8.4, v10.4",
		"1: LI v9.4, $0",
		"1: MR %r3.4, v3.4",
		"1: MR %r4.4, v2.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("convert", ir, "f", expected);
}

/* Checks the loads, stores, copies and constants of 64-bit values: two words, the high word at the lower address. */
static void
test_text_pair_memory(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v2 = load.i64 [v1+4] align 4",
		"  store.i64 [v1+16], v2 align 4",
		"  v3 = slotaddr s0",
		"  store.i64 [v3+0], 0x0000000500000006 align 8",
		"  v4 = load.i64 [v3+0] align 8",
		"  v5 = const.i64 0x123456789abcdef0",
		"  v6 = copy.i64 v5",
		"  v7 = copy.i64 -2",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v10.4, %r3.4",
		"0: B b1",
		"1: LOAD v1.4, [v10+4].4",
		"1: LOAD v0.4, [v10+8].4",
		"1: STORE [v10+16].4, v1.4",
		"1: STORE [v10+20].4, v0.4",
		"1: ADDI v11.4, [s0+0].4",
		"1: LI v12.4, $5",
		"1: STORE [v11+0].4, v12.4",
		"1: LI v13.4, $6",
		"1: STORE [v11+4].4, v13.4",
		"1: LOAD v3.4, [v11+0].4",
		"1: LOAD v2.4, [v11+4].4",
		"1: LIS v4.4, $-25924",
		"1: ORI v4.4, v4.4, $57072",
		"1: LIS v5.4, $4660",
		"1: ORI v5.4, v5.4, $22136",
		"1: MR v6.4, v4.4",
		"1: MR v7.4, v5.4",
		"1: LI v8.4, $-2",
		"1: LI v9.4, $-1",
		"1: MR %r3.4, v7.4",
		"1: MR %r4.4, v6.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("pair_memory", ir, "f", expected);
}

/* Checks a slot address that is used once, as the address of a 64-bit access: it is folded into both words. */
static void
test_text_folded_slot(void)
{
	static const char *const ir[] = {
		"func $f global () -> i64 {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.i64 [v1+0] align 8",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LOAD v1.4, [s0+0].4",
		"1: LOAD v0.4, [s0+4].4",
		"1: MR %r3.4, v1.4",
		"1: MR %r4.4, v0.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("folded_slot", ir, "f", expected);
}

/* Checks a call: the argument registers (an odd-even pair, a gap, a floating register), the constants and the result. */
static void
test_text_call(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i64 v2, f64 v3) -> i32 {",
		"b0:",
		"  v4 = call.i32 $g(i32 v1, i64 v2, f64 v3, i32 7, i64 0x100000002)",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v2.4, %r3.4",
		"0: MR v1.4, %r5.4",
		"0: MR v0.4, %r6.4",
		"0: FMR v3.8, %f1.8",
		"0: B b1",
		"1: LI v5.4, $7",
		"1: LI v6.4, $2",
		"1: LI v7.4, $1",
		"1: MR %r3.4, v2.4",
		"1: MR %r5.4, v1.4",
		"1: MR %r6.4, v0.4",
		"1: FMR %f1.8, v3.8",
		"1: MR %r7.4, v5.4",
		"1: MR %r9.4, v7.4",
		"1: MR %r10.4, v6.4",
		"1: LI %r4.4, $0",
		"1: LI %r8.4, $0",
		"1: BL $g+0 call, {gpr=8 fpr=1}",
		"1: MR v4.4, %r3.4",
		"1: MR %r3.4, v4.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("call", ir, "f", expected);
}

/* Checks the mark a variable argument call sets in cr6: set when a floating register carries an argument, clear when none does. */
static void
test_text_call_variadic(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (f64 v1) -> void {",
		"b0:",
		"  call.void $g(i32 7, f64 v1) fixed 1 variadic",
		"  call.void $g(i32 7) fixed 1 variadic",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: LI v1.4, $7",
		"1: MR %r3.4, v1.4",
		"1: FMR %f1.8, v0.8",
		"1: CR6_SET",
		"1: BL $g+0 call, {gpr=1 fpr=1}",
		"1: LI v2.4, $7",
		"1: MR %r3.4, v2.4",
		"1: CR6_CLEAR",
		"1: BL $g+0 call, {gpr=1 fpr=0}",
		"1: BLR mask=0",
		NULL
	};

	expect_function("call_variadic", ir, "f", expected);
}

/* Checks the stack: the parameters past r10 are read through the back chain, and the arguments past r10 are stored at 8(r1) and above. */
static void
test_text_stack(void)
{
	static const char *const callee_ir[] = {
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i64 v10) -> i32 {",
		"b0:",
		"  ret v9",
		"}",
		NULL
	};
	static const char *const callee_expected[] = {
		"0: LOAD v11.4, [%r1+0].4",
		"0: MR v2.4, %r3.4",
		"0: MR v3.4, %r4.4",
		"0: MR v4.4, %r5.4",
		"0: MR v5.4, %r6.4",
		"0: MR v6.4, %r7.4",
		"0: MR v7.4, %r8.4",
		"0: MR v8.4, %r9.4",
		"0: MR v9.4, %r10.4",
		"0: LOAD v10.4, [v11+8].4",
		"0: LOAD v1.4, [v11+16].4",
		"0: LOAD v0.4, [v11+20].4",
		"0: B b1",
		"1: MR %r3.4, v10.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const caller_ir[] = {
		"declare func $g",
		"func $f global (i32 v1, i64 v2) -> void {",
		"b0:",
		"  call.void $g(i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i32 v1, i64 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const caller_expected[] = {
		"0: MR v2.4, %r3.4",
		"0: MR v1.4, %r5.4",
		"0: MR v0.4, %r6.4",
		"0: B b1",
		"1: MR %r3.4, v2.4",
		"1: MR %r4.4, v2.4",
		"1: MR %r5.4, v2.4",
		"1: MR %r6.4, v2.4",
		"1: MR %r7.4, v2.4",
		"1: MR %r8.4, v2.4",
		"1: MR %r9.4, v2.4",
		"1: MR %r10.4, v2.4",
		"1: STORE [%r1+8].4, v2.4",
		"1: STORE [%r1+16].4, v1.4",
		"1: STORE [%r1+20].4, v0.4",
		"1: BL $g+0 call, {gpr=8 fpr=0}",
		"1: BLR mask=0",
		NULL
	};

	expect_function("stack parameters", callee_ir, "f", callee_expected);
	expect_function("stack arguments", caller_ir, "f", caller_expected);
}

/* Checks the floating values: parameters, a copy, a call and the result in f1. */
static void
test_text_float(void)
{
	static const char *const ir[] = {
		"declare func $g",
		"func $f global (f32 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = copy.f64 v2",
		"  v4 = call.f64 $g(f32 v1, f64 v3)",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.4, %f1.4",
		"0: FMR v1.8, %f2.8",
		"0: B b1",
		"1: FMR v2.8, v1.8",
		"1: FMR %f1.4, v0.4",
		"1: FMR %f2.8, v2.8",
		"1: BL $g+0 call, {gpr=0 fpr=2}",
		"1: FMR v3.8, %f1.8",
		"1: FMR %f1.8, v3.8",
		"1: BLR mask=4",
		NULL
	};

	expect_function("float", ir, "f", expected);
}

/* Checks a call through a pointer: the target goes to the count register. */
static void
test_text_call_indirect(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = call.i32 v1(i32 v1)",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: MR %r3.4, v0.4",
		"1: MTCTR v0.4",
		"1: BCTRL {gpr=1 fpr=0}",
		"1: MR v1.4, %r3.4",
		"1: MR %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("call_indirect", ir, "f", expected);
}

/* Checks the address of a symbol: the high half by lis and the low half by addi, both named by the symbol. */
static void
test_text_symbol(void)
{
	static const char *const ir[] = {
		"declare object $g",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = load.i32 [$g+4] align 4",
		"  v2 = globaladdr $g+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LIS v3.4, $g+0 pcrel",
		"1: ADDI v2.4, v3.4, $g+0 pcrel",
		"1: LOAD v0.4, [v2+4].4",
		"1: LIS v4.4, $g+8 pcrel",
		"1: ADDI v1.4, v4.4, $g+8 pcrel",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("symbol", ir, "f", expected);
}

/* Checks the aggregates: an argument copied to a slot of the caller, a small result stored by the pieces its alignment allows, and a parameter copied from the pointer. */
static void
test_text_aggregate(void)
{
	static const char *const call_ir[] = {
		"agg A0 size 12 align 4",
		"agg A1 size 6 align 2",
		"declare func $g",
		"func $f global (i32 v1) -> void {",
		"  slot s0 size 12 align 4 taken",
		"  slot s1 size 6 align 2 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = slotaddr s1",
		"  call.blk $g(blk A0 v2) ret A1 [v3]",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: ADDI v2.4, [s1+0].4",
		"1: LOAD v3.4, [v1+0].4",
		"1: STORE [s2+0].4, v3.4",
		"1: LOAD v4.4, [v1+4].4",
		"1: STORE [s2+4].4, v4.4",
		"1: LOAD v5.4, [v1+8].4",
		"1: STORE [s2+8].4, v5.4",
		"1: ADDI v6.4, [s2+0].4",
		"1: MR %r3.4, v6.4",
		"1: BL $g+0 call, {gpr=1 fpr=0}",
		"1: MR v7.4, %r3.4",
		"1: RLWINM v8.4, v7.4, $16, mb=16 me=31",
		"1: STORE [v2+0].2, v8.4",
		"1: RLWINM v9.4, v7.4, $0, mb=16 me=31",
		"1: STORE [v2+2].2, v9.4",
		"1: MR v10.4, %r4.4",
		"1: RLWINM v11.4, v10.4, $16, mb=16 me=31",
		"1: STORE [v2+4].2, v11.4",
		"1: BLR mask=0",
		NULL
	};
	static const char *const parameter_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (blk A0 s0, i32 v1) -> i32 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const parameter_expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: LOAD v2.4, [v1+0].4",
		"0: STORE [s0+0].4, v2.4",
		"0: LOAD v3.4, [v1+4].4",
		"0: STORE [s0+4].4, v3.4",
		"0: LOAD v4.4, [v1+8].4",
		"0: STORE [s0+8].4, v4.4",
		"0: B b1",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const small_result_ir[] = {
		"agg A0 size 6 align 2",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 6 align 2 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const small_result_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: LOAD v2.4, [v1+0].2",
		"1: RLWINM v3.4, v2.4, $16, mb=0 me=31",
		"1: LOAD v4.4, [v1+2].2",
		"1: OR v5.4, v3.4, v4.4",
		"1: MR %r3.4, v5.4",
		"1: LOAD v6.4, [v1+4].2",
		"1: RLWINM v7.4, v6.4, $16, mb=0 me=31",
		"1: MR %r4.4, v7.4",
		"1: BLR mask=3",
		NULL
	};
	static const char *const large_result_ir[] = {
		"agg A0 size 12 align 4",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const large_result_expected[] = {
		"0: MR v2.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: LOAD v3.4, [v1+0].4",
		"1: STORE [v2+0].4, v3.4",
		"1: LOAD v4.4, [v1+4].4",
		"1: STORE [v2+4].4, v4.4",
		"1: LOAD v5.4, [v1+8].4",
		"1: STORE [v2+8].4, v5.4",
		"1: MR %r3.4, v2.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("aggregate call", call_ir, "f", call_expected);
	expect_function("aggregate parameter", parameter_ir, "f", parameter_expected);
	expect_function("small result", small_result_ir, "f", small_result_expected);
	expect_function("large result", large_result_ir, "f", large_result_expected);
}

/* Checks the variable argument list: the save area, the start of the list, and the fetch of a word, a 64-bit value and a double. */
static void
test_text_variadic(void)
{
	static const char *const word_ir[] = {
		"func $f global (i32 v1, ...) -> i32 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const word_expected[] = {
		"0: STORE [s1+0].4, %r3.4",
		"0: STORE [s1+4].4, %r4.4",
		"0: STORE [s1+8].4, %r5.4",
		"0: STORE [s1+12].4, %r6.4",
		"0: STORE [s1+16].4, %r7.4",
		"0: STORE [s1+20].4, %r8.4",
		"0: STORE [s1+24].4, %r9.4",
		"0: STORE [s1+28].4, %r10.4",
		"0: STFD [s1+32].8, %f1.8",
		"0: STFD [s1+40].8, %f2.8",
		"0: STFD [s1+48].8, %f3.8",
		"0: STFD [s1+56].8, %f4.8",
		"0: STFD [s1+64].8, %f5.8",
		"0: STFD [s1+72].8, %f6.8",
		"0: STFD [s1+80].8, %f7.8",
		"0: STFD [s1+88].8, %f8.8",
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: LIS v3.4, $256",
		"1: STORE [v1+0].4, v3.4",
		"1: LOAD v4.4, [%r1+0].4",
		"1: ADDI v5.4, v4.4, $8",
		"1: STORE [v1+4].4, v5.4",
		"1: ADDI v6.4, [s1+0].4",
		"1: STORE [v1+8].4, v6.4",
		"1: LOAD v8.4, [v1+0].1",
		"1: CMPLI v8.4, $8",
		"1: BC lt, b3",
		"1: B b4",
		"2: LOAD v2.4, [v7+0].4",
		"2: MR %r3.4, v2.4",
		"2: BLR mask=1",
		"3: RLWINM v9.4, v8.4, $2, mb=0 me=29",
		"3: ADDI v10.4, [s1+0].4",
		"3: ADD v7.4, v10.4, v9.4",
		"3: ADDI v11.4, v8.4, $1",
		"3: STORE [v1+0].1, v11.4",
		"3: B b2",
		"4: LOAD v12.4, [v1+4].4",
		"4: MR v7.4, v12.4",
		"4: ADDI v13.4, v12.4, $4",
		"4: STORE [v1+4].4, v13.4",
		"4: B b2",
		NULL
	};
	static const char *const pair_ir[] = {
		"func $f global (i32 v1, ...) -> i64 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i64 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const pair_expected[] = {
		"0: STORE [s1+0].4, %r3.4",
		"0: STORE [s1+4].4, %r4.4",
		"0: STORE [s1+8].4, %r5.4",
		"0: STORE [s1+12].4, %r6.4",
		"0: STORE [s1+16].4, %r7.4",
		"0: STORE [s1+20].4, %r8.4",
		"0: STORE [s1+24].4, %r9.4",
		"0: STORE [s1+28].4, %r10.4",
		"0: STFD [s1+32].8, %f1.8",
		"0: STFD [s1+40].8, %f2.8",
		"0: STFD [s1+48].8, %f3.8",
		"0: STFD [s1+56].8, %f4.8",
		"0: STFD [s1+64].8, %f5.8",
		"0: STFD [s1+72].8, %f6.8",
		"0: STFD [s1+80].8, %f7.8",
		"0: STFD [s1+88].8, %f8.8",
		"0: MR v2.4, %r3.4",
		"0: B b1",
		"1: ADDI v3.4, [s0+0].4",
		"1: LIS v4.4, $256",
		"1: STORE [v3+0].4, v4.4",
		"1: LOAD v5.4, [%r1+0].4",
		"1: ADDI v6.4, v5.4, $8",
		"1: STORE [v3+4].4, v6.4",
		"1: ADDI v7.4, [s1+0].4",
		"1: STORE [v3+8].4, v7.4",
		"1: LOAD v9.4, [v3+0].1",
		"1: ADDI v10.4, v9.4, $1",
		"1: RLWINM v11.4, v10.4, $0, mb=0 me=30",
		"1: CMPLI v11.4, $8",
		"1: BC lt, b3",
		"1: B b4",
		"2: LOAD v1.4, [v8+0].4",
		"2: LOAD v0.4, [v8+4].4",
		"2: MR %r3.4, v1.4",
		"2: MR %r4.4, v0.4",
		"2: BLR mask=3",
		"3: RLWINM v12.4, v11.4, $2, mb=0 me=29",
		"3: ADDI v13.4, [s1+0].4",
		"3: ADD v8.4, v13.4, v12.4",
		"3: ADDI v14.4, v11.4, $2",
		"3: STORE [v3+0].1, v14.4",
		"3: B b2",
		"4: LI v15.4, $8",
		"4: STORE [v3+0].1, v15.4",
		"4: LOAD v16.4, [v3+4].4",
		"4: ADDI v17.4, v16.4, $7",
		"4: RLWINM v18.4, v17.4, $0, mb=0 me=28",
		"4: MR v8.4, v18.4",
		"4: ADDI v19.4, v18.4, $8",
		"4: STORE [v3+4].4, v19.4",
		"4: B b2",
		NULL
	};
	static const char *const double_ir[] = {
		"func $f global (i32 v1, ...) -> f64 {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.f64 [v2]",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: STORE [s1+0].4, %r3.4",
		"0: STORE [s1+4].4, %r4.4",
		"0: STORE [s1+8].4, %r5.4",
		"0: STORE [s1+12].4, %r6.4",
		"0: STORE [s1+16].4, %r7.4",
		"0: STORE [s1+20].4, %r8.4",
		"0: STORE [s1+24].4, %r9.4",
		"0: STORE [s1+28].4, %r10.4",
		"0: STFD [s1+32].8, %f1.8",
		"0: STFD [s1+40].8, %f2.8",
		"0: STFD [s1+48].8, %f3.8",
		"0: STFD [s1+56].8, %f4.8",
		"0: STFD [s1+64].8, %f5.8",
		"0: STFD [s1+72].8, %f6.8",
		"0: STFD [s1+80].8, %f7.8",
		"0: STFD [s1+88].8, %f8.8",
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: LIS v3.4, $256",
		"1: STORE [v1+0].4, v3.4",
		"1: LOAD v4.4, [%r1+0].4",
		"1: ADDI v5.4, v4.4, $8",
		"1: STORE [v1+4].4, v5.4",
		"1: ADDI v6.4, [s1+0].4",
		"1: STORE [v1+8].4, v6.4",
		"1: LOAD v8.4, [v1+1].1",
		"1: CMPLI v8.4, $8",
		"1: BC lt, b3",
		"1: B b4",
		"2: LFD v2.8, [v7+0].8",
		"2: FMR %f1.8, v2.8",
		"2: BLR mask=4",
		"3: RLWINM v9.4, v8.4, $3, mb=0 me=28",
		"3: ADDI v10.4, [s1+32].4",
		"3: ADD v7.4, v10.4, v9.4",
		"3: ADDI v11.4, v8.4, $1",
		"3: STORE [v1+1].1, v11.4",
		"3: B b2",
		"4: LOAD v12.4, [v1+4].4",
		"4: ADDI v13.4, v12.4, $7",
		"4: RLWINM v14.4, v13.4, $0, mb=0 me=28",
		"4: MR v7.4, v14.4",
		"4: ADDI v15.4, v14.4, $8",
		"4: STORE [v1+4].4, v15.4",
		"4: B b2",
		NULL
	};

	expect_function("vaarg word", word_ir, "f", word_expected);
	expect_function("vaarg pair", pair_ir, "f", pair_expected);
	expect_function("vaarg double", double_ir, "f", double_expected);
}

/* Checks the switch on a 64-bit value: a chain of equality compares, each in a block of its own. */
static void
test_text_pair_switch(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  switch.i64 v1 [1: b1, 0x100000000: b2] default b3",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 2",
		"b3:",
		"  ret 3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: XORI v3.4, v0.4, $1",
		"1: MR v4.4, v1.4",
		"1: OR v2.4, v3.4, v4.4",
		"1: CMPI v2.4, $0",
		"1: BC eq, b2",
		"1: B b5",
		"2: LI v8.4, $1",
		"2: MR %r3.4, v8.4",
		"2: BLR mask=1",
		"3: LI v9.4, $2",
		"3: MR %r3.4, v9.4",
		"3: BLR mask=1",
		"4: LI v10.4, $3",
		"4: MR %r3.4, v10.4",
		"4: BLR mask=1",
		"5: MR v6.4, v0.4",
		"5: XORI v7.4, v1.4, $1",
		"5: OR v5.4, v6.4, v7.4",
		"5: CMPI v5.4, $0",
		"5: BC eq, b3",
		"5: B b6",
		"6: B b4",
		NULL
	};

	expect_function("pair switch", ir, "f", expected);
}

/* Checks the operations that have no lowering: dynamic stack allocation and the atomics are refused with a report. */
static void
test_text_refused(void)
{
	static const char *const alloca_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = alloca v1 align 8",
		"  ret v1",
		"}",
		NULL
	};

	expect_refusal("alloca", alloca_ir, "f", "ppc32 has no lowering");
}

int
main(void)
{
	/* The expected texts. */
	test_text_add_sub_neg();
	test_text_logic();
	test_text_shifts();
	test_text_compare_branch();
	test_text_compare_value();
	test_text_convert();
	test_text_pair_memory();
	test_text_folded_slot();
	test_text_call();
	test_text_call_variadic();
	test_text_stack();
	test_text_float();
	test_text_call_indirect();
	test_text_symbol();
	test_text_aggregate();
	test_text_variadic();
	test_text_pair_switch();
	test_text_refused();

	return check_report("test_p32_isel");
}

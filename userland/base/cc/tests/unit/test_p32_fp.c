/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the floating point of the 32-bit PowerPC.
 *
 * The functions under test are p32_lower_function (which sends the floating
 * instructions to the shared core's ppc_isel_fp_op and to p32_fp_convert)
 * and, for the shared core, p64_lower_function: the arithmetic, the
 * negation, the format changes, the comparison (as a value, fused with the
 * branch after it, and not fused), the constants and the conversions between
 * a 32-bit integer and floating point.
 *
 * Two kinds of check are made.  The MIR text of small functions is compared
 * with a text written by hand from the rules of the selection: operands are
 * written destination first, "vN" is virtual register N (the IR registers in
 * order from 0, then the temporaries the selection makes), "%name" a physical
 * register, ".N" the size of the register or of the access in bytes, "sN" a
 * frame slot.  And the MIR of many functions is run on a small machine
 * written from the instruction descriptions of the PowerPC books and the
 * result is compared with what C computes for the same operation, over
 * values that include the two zeros, the infinities, a NaN, the denormals,
 * the ties of the rounding and the edges of the 32-bit integers.  The
 * machine keeps a floating register as a double; it fails an instruction that
 * works on a binary32 value (the single-precision forms) on a register that
 * does not hold a value of binary32, and it leaves the upper word of the
 * result of fctiwz undefined, so that a use of it is seen.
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

/* The names of the condition bits of a branch or a set, indexed by enum ppc_cond. */
static const char *const condition_names[8] = {
	"lt", "ge", "gt", "le", "eq", "ne", "un", "nu"
};

/*
 * The target the fixtures are made for: the 32-bit CPU, or the 64-bit one
 * for the few tests of the shared core as that CPU uses it.
 */
static const struct zc_target *fixture_target = &zc_target_ppc32;
static const struct cg_target_ops *fixture_ops = &p32_cg_target_ops;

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
	case PPC_FADD: return "FADD";
	case PPC_FSUB: return "FSUB";
	case PPC_FMUL: return "FMUL";
	case PPC_FDIV: return "FDIV";
	case PPC_FNEG: return "FNEG";
	case PPC_FCMPU: return "FCMPU";
	case PPC_FRSP: return "FRSP";
	case PPC_FCTIWZ: return "FCTIWZ";
	case PPC_CROR: return "CROR";
	case PPC_EXTSW: return "EXTSW";
	case PPC_RLDICL: return "RLDICL";
	case PPC_RLDICR: return "RLDICR";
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
	/* The CR field is not written when it is cr0, which every compare of this CPU writes. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_BC && position == 1) {
		if (inst->op[0].u.imm != 0)
			zc_buf_printf(out, "cr%ld.", (long)inst->op[0].u.imm);

		zc_buf_puts(out, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == PPC_SETCC && position == 2) {
		if (inst->op[1].u.imm != 0)
			zc_buf_printf(out, "cr%ld.", (long)inst->op[1].u.imm);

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

/* Parses IR text into a fresh module of the ppc32 target. */
static void
fixture_parse_text(
	struct fixture *fx,
	const char *text,
	size_t length)
{
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_p32_fp", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, fixture_target, &fx->diag);

	/* Reads the text. */
	status = ir_parse(text, length, "case.ir", &fx->module);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
	else
		show_log(fx->log);
}

/* Parses IR text given as lines that end with NULL. */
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
	status = fixture_ops->lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(fx->log);
		return;
	}

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, fixture_ops);
	status = cg_verify(&fx->func, fixture_ops, 0, &fx->diag);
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
		status = fixture_ops->lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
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

/* Checks the arithmetic and the negation of binary64: one instruction each, in the double form. */
static void
test_text_arith_f64(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2) -> f64 {",
		"b0:",
		"  v3 = fadd.f64 v1, v2",
		"  v4 = fsub.f64 v3, v1",
		"  v5 = fmul.f64 v4, v2",
		"  v6 = fdiv.f64 v5, v3",
		"  v7 = fneg.f64 v6",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: B b1",
		"1: FADD v2.8, v0.8, v1.8",
		"1: FSUB v3.8, v2.8, v0.8",
		"1: FMUL v4.8, v3.8, v1.8",
		"1: FDIV v5.8, v4.8, v2.8",
		"1: FNEG v6.8, v5.8",
		"1: FMR %f1.8, v6.8",
		"1: BLR mask=4",
		NULL
	};

	expect_function("arith f64", ir, "f", expected);
}

/* Checks the arithmetic of binary32: the operands are of size 4, which the output writes as the single forms. */
static void
test_text_arith_f32(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1, f32 v2) -> f32 {",
		"b0:",
		"  v3 = fadd.f32 v1, v2",
		"  v4 = fsub.f32 v3, v1",
		"  v5 = fmul.f32 v4, v2",
		"  v6 = fdiv.f32 v5, v3",
		"  v7 = fneg.f32 v6",
		"  ret v7",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.4, %f1.4",
		"0: FMR v1.4, %f2.4",
		"0: B b1",
		"1: FADD v2.4, v0.4, v1.4",
		"1: FSUB v3.4, v2.4, v0.4",
		"1: FMUL v4.4, v3.4, v1.4",
		"1: FDIV v5.4, v4.4, v2.4",
		"1: FNEG v6.4, v5.4",
		"1: FMR %f1.4, v6.4",
		"1: BLR mask=4",
		NULL
	};

	expect_function("arith f32", ir, "f", expected);
}

/* Checks the format changes: an extension moves the register (size 8 from size 4) and a truncation rounds. */
static void
test_text_format(void)
{
	static const char *const ir[] = {
		"func $f global (f32 v1) -> f32 {",
		"b0:",
		"  v2 = fpext.f64.f32 v1",
		"  v3 = fptrunc.f32.f64 v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.4, %f1.4",
		"0: B b1",
		"1: FMR v1.8, v0.4",
		"1: FRSP v2.4, v1.8",
		"1: FMR %f1.4, v2.4",
		"1: BLR mask=4",
		NULL
	};

	expect_function("format", ir, "f", expected);
}

/* Checks the value of a comparison: the compare writes cr1, a less-or-equal and a greater-or-equal copy the bit into the equal bit, and the set reads cr1. */
static void
test_text_compare_value(void)
{
	static const char *const conditions[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	static const char *const bits[6] = { "cr1.eq", "cr1.ne", "cr1.lt", "cr1.eq", "cr1.gt", "cr1.eq" };
	static const char *const rotates[6] = { NULL, NULL, NULL, "1: CROR $6, $4, $6", NULL, "1: CROR $6, $5, $6" };
	char text[6][128];
	const char *ir[8];
	const char *expected[12];
	unsigned number;
	unsigned count;
	unsigned type_number;
	const char *type_name;
	unsigned size;
	char name[64];
	char first[64];
	char second[64];
	char compare[64];
	char set[64];
	char mover[64];

	for (type_number = 0;
	     type_number < 2;
	     type_number++) {
		type_name = type_number == 0 ? "f64" : "f32";
		size = type_number == 0 ? 8 : 4;
		for (number = 0;
		     number < 6;
		     number++) {
			sprintf(text[0], "func $f global (%s v1, %s v2) -> i32 {", type_name, type_name);
			sprintf(text[1], "  v3 = fcmp.%s.%s v1, v2", conditions[number], type_name);
			ir[0] = text[0];
			ir[1] = "b0:";
			ir[2] = text[1];
			ir[3] = "  ret v3";
			ir[4] = "}";
			ir[5] = NULL;

			sprintf(first, "0: FMR v0.%u, %%f1.%u", size, size);
			sprintf(second, "0: FMR v1.%u, %%f2.%u", size, size);
			sprintf(compare, "1: FCMPU v0.%u, v1.%u", size, size);
			sprintf(set, "1: SETCC v2.4, %s", bits[number]);
			sprintf(mover, "1: MR %%r3.4, v2.4");
			count = 0;
			expected[count++] = first;
			expected[count++] = second;
			expected[count++] = "0: B b1";
			expected[count++] = compare;
			if (rotates[number] != NULL)
				expected[count++] = rotates[number];

			expected[count++] = set;
			expected[count++] = mover;
			expected[count++] = "1: BLR mask=1";
			expected[count] = NULL;
			sprintf(name, "compare value %s.%s", conditions[number], type_name);
			expect_function(name, ir, "f", expected);
		}
	}
}

/* Checks a comparison that the branch after it alone reads: the branch reads cr1 itself, and no set is made. */
static void
test_text_compare_branch(void)
{
	static const char *const conditions[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	static const char *const bits[6] = { "cr1.eq", "cr1.ne", "cr1.lt", "cr1.eq", "cr1.gt", "cr1.eq" };
	static const char *const rotates[6] = { NULL, NULL, NULL, "1: CROR $6, $4, $6", NULL, "1: CROR $6, $5, $6" };
	char text[2][128];
	const char *ir[12];
	const char *expected[16];
	unsigned number;
	unsigned count;
	unsigned type_number;
	const char *type_name;
	unsigned size;
	char name[64];
	char first[64];
	char second[64];
	char compare[64];
	char branch[64];

	for (type_number = 0;
	     type_number < 2;
	     type_number++) {
		type_name = type_number == 0 ? "f64" : "f32";
		size = type_number == 0 ? 8 : 4;
		for (number = 0;
		     number < 6;
		     number++) {
			sprintf(text[0], "func $f global (%s v1, %s v2) -> i32 {", type_name, type_name);
			sprintf(text[1], "  v3 = fcmp.%s.%s v1, v2", conditions[number], type_name);
			ir[0] = text[0];
			ir[1] = "b0:";
			ir[2] = text[1];
			ir[3] = "  cbr v3, b1, b2";
			ir[4] = "b1:";
			ir[5] = "  ret 1";
			ir[6] = "b2:";
			ir[7] = "  ret 0";
			ir[8] = "}";
			ir[9] = NULL;

			sprintf(first, "0: FMR v0.%u, %%f1.%u", size, size);
			sprintf(second, "0: FMR v1.%u, %%f2.%u", size, size);
			sprintf(compare, "1: FCMPU v0.%u, v1.%u", size, size);
			sprintf(branch, "1: BC %s, b2", bits[number]);
			count = 0;
			expected[count++] = first;
			expected[count++] = second;
			expected[count++] = "0: B b1";
			expected[count++] = compare;
			if (rotates[number] != NULL)
				expected[count++] = rotates[number];

			expected[count++] = branch;
			expected[count++] = "1: B b3";
			expected[count++] = "2: LI v3.4, $1";
			expected[count++] = "2: MR %r3.4, v3.4";
			expected[count++] = "2: BLR mask=1";
			expected[count++] = "3: LI v4.4, $0";
			expected[count++] = "3: MR %r3.4, v4.4";
			expected[count++] = "3: BLR mask=1";
			expected[count] = NULL;
			sprintf(name, "compare branch %s.%s", conditions[number], type_name);
			expect_function(name, ir, "f", expected);
		}
	}
}

/* Checks a comparison that two instructions read: it is not fused, so its value is made and the branch compares it with zero. */
static void
test_text_compare_shared(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fle.f64 v1, v2",
		"  cbr v3, b1, b2",
		"b1:",
		"  ret v3",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.8, %f2.8",
		"0: B b1",
		"1: FCMPU v0.8, v1.8",
		"1: CROR $6, $4, $6",
		"1: SETCC v2.4, cr1.eq",
		"1: CMPI v2.4, $0",
		"1: BC ne, b2",
		"1: B b3",
		"2: MR %r3.4, v2.4",
		"2: BLR mask=1",
		"3: LI v3.4, $0",
		"3: MR %r3.4, v3.4",
		"3: BLR mask=1",
		NULL
	};

	expect_function("compare shared", ir, "f", expected);
}

/* Checks that a comparison of words that a branch reads still fuses in the 32-bit lowering: the compare, the branch, and no set. */
static void
test_text_word_compare_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i32 v1, 5",
		"  cbr v2, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: CMPI v0.4, $5",
		"1: BC lt, b2",
		"1: B b3",
		"2: LI v2.4, $1",
		"2: MR %r3.4, v2.4",
		"2: BLR mask=1",
		"3: LI v3.4, $0",
		"3: MR %r3.4, v3.4",
		"3: BLR mask=1",
		NULL
	};

	expect_function("word compare branch", ir, "f", expected);
}

/* Checks the conversions from an integer: the exponent word of 2^52, the integer (with its sign bit flipped when signed) in the low word, and the constant subtracted, built in the same slot. */
static void
test_text_to_float(void)
{
	static const char *const signed_ir[] = {
		"func $f global (i32 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: LIS v2.4, $17200",
		"1: STORE [s0+0].4, v2.4",
		"1: XORIS v3.4, v0.4, $32768",
		"1: STORE [s0+4].4, v3.4",
		"1: LFD v4.8, [s0+0].8",
		"1: LIS v5.4, $-32768",
		"1: STORE [s0+4].4, v5.4",
		"1: LFD v6.8, [s0+0].8",
		"1: FSUB v1.8, v4.8, v6.8",
		"1: FMR %f1.8, v1.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const unsigned_ir[] = {
		"func $f global (i32 v1) -> f32 {",
		"b0:",
		"  v2 = uitofp.f32.i32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const unsigned_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: LIS v2.4, $17200",
		"1: STORE [s0+0].4, v2.4",
		"1: STORE [s0+4].4, v0.4",
		"1: LFD v3.8, [s0+0].8",
		"1: LI v4.4, $0",
		"1: STORE [s0+4].4, v4.4",
		"1: LFD v5.8, [s0+0].8",
		"1: FSUB v6.8, v3.8, v5.8",
		"1: FRSP v1.4, v6.8",
		"1: FMR %f1.4, v1.4",
		"1: BLR mask=4",
		NULL
	};
	static const char *const narrow_ir[] = {
		"func $f global (i16 v1, i8 v2) -> f64 {",
		"b0:",
		"  v3 = sitofp.f64.i16 v1",
		"  v4 = uitofp.f64.i8 v2",
		"  v5 = fadd.f64 v3, v4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const narrow_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: B b1",
		"1: EXTSH v5.4, v0.4",
		"1: LIS v6.4, $17200",
		"1: STORE [s0+0].4, v6.4",
		"1: XORIS v7.4, v5.4, $32768",
		"1: STORE [s0+4].4, v7.4",
		"1: LFD v8.8, [s0+0].8",
		"1: LIS v9.4, $-32768",
		"1: STORE [s0+4].4, v9.4",
		"1: LFD v10.8, [s0+0].8",
		"1: FSUB v2.8, v8.8, v10.8",
		"1: RLWINM v11.4, v1.4, $0, mb=24 me=31",
		"1: LIS v12.4, $17200",
		"1: STORE [s1+0].4, v12.4",
		"1: STORE [s1+4].4, v11.4",
		"1: LFD v13.8, [s1+0].8",
		"1: LI v14.4, $0",
		"1: STORE [s1+4].4, v14.4",
		"1: LFD v15.8, [s1+0].8",
		"1: FSUB v3.8, v13.8, v15.8",
		"1: FADD v4.8, v2.8, v3.8",
		"1: FMR %f1.8, v4.8",
		"1: BLR mask=4",
		NULL
	};

	static const char *const byte_ir[] = {
		"func $f global (i8 v1) -> f32 {",
		"b0:",
		"  v2 = sitofp.f32.i8 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const byte_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: EXTSB v2.4, v0.4",
		"1: LIS v3.4, $17200",
		"1: STORE [s0+0].4, v3.4",
		"1: XORIS v4.4, v2.4, $32768",
		"1: STORE [s0+4].4, v4.4",
		"1: LFD v5.8, [s0+0].8",
		"1: LIS v6.4, $-32768",
		"1: STORE [s0+4].4, v6.4",
		"1: LFD v7.8, [s0+0].8",
		"1: FSUB v8.8, v5.8, v7.8",
		"1: FRSP v1.4, v8.8",
		"1: FMR %f1.4, v1.4",
		"1: BLR mask=4",
		NULL
	};

	expect_function("signed to double", signed_ir, "f", signed_expected);
	expect_function("signed byte to float", byte_ir, "f", byte_expected);
	expect_function("unsigned to float", unsigned_ir, "f", unsigned_expected);
	expect_function("narrow to double", narrow_ir, "f", narrow_expected);
}

/* Checks the conversion of a constant: it is made in a register first, the narrow one by its width and the signedness of the conversion. */
static void
test_text_constant_to_float(void)
{
	static const char *const ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = sitofp.f64.i8 -2",
		"  v2 = uitofp.f64.i8 -2",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LI v2.4, $-2",
		"1: LIS v3.4, $17200",
		"1: STORE [s0+0].4, v3.4",
		"1: XORIS v4.4, v2.4, $32768",
		"1: STORE [s0+4].4, v4.4",
		"1: LFD v5.8, [s0+0].8",
		"1: LIS v6.4, $-32768",
		"1: STORE [s0+4].4, v6.4",
		"1: LFD v7.8, [s0+0].8",
		"1: FSUB v0.8, v5.8, v7.8",
		"1: LI v8.4, $254",
		"1: LIS v9.4, $17200",
		"1: STORE [s1+0].4, v9.4",
		"1: STORE [s1+4].4, v8.4",
		"1: LFD v10.8, [s1+0].8",
		"1: LI v11.4, $0",
		"1: STORE [s1+4].4, v11.4",
		"1: LFD v12.8, [s1+0].8",
		"1: FSUB v1.8, v10.8, v12.8",
		"1: FMR %f1.8, v1.8",
		"1: BLR mask=4",
		NULL
	};

	expect_function("constant to float", ir, "f", expected);
}

/* Checks the conversions to an integer: fctiwz into a floating register, a store of it, and a load of the low word (offset 4 of the big-endian doubleword). */
static void
test_text_to_integer(void)
{
	static const char *const double_ir[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptosi.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const double_expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: B b1",
		"1: FCTIWZ v2.8, v0.8",
		"1: STFD [s0+0].8, v2.8",
		"1: LOAD v1.4, [s0+4].4",
		"1: MR %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const float_ir[] = {
		"func $f global (f32 v1) -> i16 {",
		"b0:",
		"  v2 = fptosi.i16.f32 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const float_expected[] = {
		"0: FMR v0.4, %f1.4",
		"0: B b1",
		"1: FCTIWZ v2.8, v0.4",
		"1: STFD [s0+0].8, v2.8",
		"1: LOAD v1.4, [s0+4].4",
		"1: EXTSH %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("double to integer", double_ir, "f", double_expected);
	expect_function("float to short", float_ir, "f", float_expected);
}

/* Checks the constants: one word for binary32, two words for binary64 (equal words share a register), stored to a slot and loaded into the floating register. */
static void
test_text_constant(void)
{
	static const char *const single_ir[] = {
		"func $f global () -> f32 {",
		"b0:",
		"  v1 = const.f32 0x3f800000",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const single_expected[] = {
		"0: B b1",
		"1: LIS v1.4, $16256",
		"1: STORE [s0+0].4, v1.4",
		"1: LFS v0.4, [s0+0].4",
		"1: FMR %f1.4, v0.4",
		"1: BLR mask=4",
		NULL
	};
	static const char *const one_ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = const.f64 0x3ff0000000000000",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const one_expected[] = {
		"0: B b1",
		"1: LIS v1.4, $16368",
		"1: LI v2.4, $0",
		"1: STORE [s0+0].4, v1.4",
		"1: STORE [s0+4].4, v2.4",
		"1: LFD v0.8, [s0+0].8",
		"1: FMR %f1.8, v0.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const zero_ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = const.f64 0x0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: B b1",
		"1: LI v1.4, $0",
		"1: STORE [s0+0].4, v1.4",
		"1: STORE [s0+4].4, v1.4",
		"1: LFD v0.8, [s0+0].8",
		"1: FMR %f1.8, v0.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const same_ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = const.f64 0x1234567812345678",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const same_expected[] = {
		"0: B b1",
		"1: LIS v1.4, $4660",
		"1: ORI v1.4, v1.4, $22136",
		"1: STORE [s0+0].4, v1.4",
		"1: STORE [s0+4].4, v1.4",
		"1: LFD v0.8, [s0+0].8",
		"1: FMR %f1.8, v0.8",
		"1: BLR mask=4",
		NULL
	};
	static const char *const negative_ir[] = {
		"func $f global () -> f64 {",
		"b0:",
		"  v1 = const.f64 0x8000000000000000",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const negative_expected[] = {
		"0: B b1",
		"1: LIS v1.4, $-32768",
		"1: LI v2.4, $0",
		"1: STORE [s0+0].4, v1.4",
		"1: STORE [s0+4].4, v2.4",
		"1: LFD v0.8, [s0+0].8",
		"1: FMR %f1.8, v0.8",
		"1: BLR mask=4",
		NULL
	};

	expect_function("constant single", single_ir, "f", single_expected);
	expect_function("constant one", one_ir, "f", one_expected);
	expect_function("constant zero", zero_ir, "f", zero_expected);
	expect_function("constant same words", same_ir, "f", same_expected);
	expect_function("constant negative zero", negative_ir, "f", negative_expected);
}

/* Checks the shared core as the 64-bit CPU uses it: the arithmetic and a fused comparison (the loop of that CPU fuses it). */
static void
test_text_64_bit(void)
{
	static const char *const ir[] = {
		"func $f global (f64 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fadd.f64 v1, v1",
		"  v4 = fpext.f64.f32 v2",
		"  v5 = fmul.f64 v3, v4",
		"  v6 = fcmp.fle.f64 v5, v1",
		"  cbr v6, b1, b2",
		"b1:",
		"  ret 1",
		"b2:",
		"  ret 0",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: FMR v0.8, %f1.8",
		"0: FMR v1.4, %f2.4",
		"0: B b1",
		"1: FADD v2.8, v0.8, v0.8",
		"1: FMR v3.8, v1.4",
		"1: FMUL v4.8, v2.8, v3.8",
		"1: FCMPU v4.8, v0.8",
		"1: CROR $6, $4, $6",
		"1: BC cr1.eq, b2",
		"1: B b3",
		"2: LI v6.4, $1",
		"2: EXTSW %r3.8, v6.4",
		"2: BLR mask=1",
		"3: LI v7.4, $0",
		"3: EXTSW %r3.8, v7.4",
		"3: BLR mask=1",
		NULL
	};
	static const char *const value_ir[] = {
		"func $f global (f32 v1, f32 v2) -> i32 {",
		"b0:",
		"  v3 = fcmp.fne.f32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const value_expected[] = {
		"0: FMR v0.4, %f1.4",
		"0: FMR v1.4, %f2.4",
		"0: B b1",
		"1: FCMPU v0.4, v1.4",
		"1: SETCC v2.4, cr1.ne",
		"1: EXTSW %r3.8, v2.4",
		"1: BLR mask=1",
		NULL
	};

	fixture_target = &zc_target_ppc64;
	fixture_ops = &p64_cg_target_ops;
	expect_function("64-bit fused", ir, "f", expected);
	expect_function("64-bit value", value_ir, "f", value_expected);
	fixture_target = &zc_target_ppc32;
	fixture_ops = &p32_cg_target_ops;
}

/* Checks what is refused: a floating value to an unsigned integer and anything with a 64-bit integer are calls the lowering of runtime operations makes. */
static void
test_text_refused(void)
{
	static const char *const unsigned_ir[] = {
		"func $f global (f64 v1) -> i32 {",
		"b0:",
		"  v2 = fptoui.i32.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const wide_ir[] = {
		"func $f global (f64 v1) -> i64 {",
		"b0:",
		"  v2 = fptosi.i64.f64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const from_wide_ir[] = {
		"func $f global (i64 v1) -> f64 {",
		"b0:",
		"  v2 = sitofp.f64.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const unsigned_wide_ir[] = {
		"func $f global (i64 v1) -> f32 {",
		"b0:",
		"  v2 = uitofp.f32.i64 v1",
		"  ret v2",
		"}",
		NULL
	};

	expect_refusal("fptoui", unsigned_ir, "f", "converts with fptoui only through a call");
	expect_refusal("fptosi i64", wide_ir, "f", "converts with fptosi only through a call");
	expect_refusal("sitofp i64", from_wide_ir, "f", "converts with sitofp only through a call");
	expect_refusal("uitofp i64", unsigned_wide_ir, "f", "converts with uitofp only through a call");
}

/*
 * The machine the semantic tests run the MIR on.
 *
 * It follows the instruction descriptions of the PowerPC books ("PowerPC
 * Microprocessor Family: The Programming Environments for 32-Bit
 * Microprocessors", chapter 8) for the instructions the floating point
 * lowering produces.  A general register is 32 bits.  A floating register is
 * the 64 bits of a double; a binary32 value is held as the double that equals
 * it.  The condition register is 32 bits, numbered from the most significant
 * bit: cr0 is bits 0 to 3 and cr1 bits 4 to 7, each less, greater, equal and
 * unordered (summary overflow for cr0).  The fields of an instruction (a
 * 16-bit immediate, a rotate count, a displacement) are checked against the
 * range its encoding has.
 */

/* The address of the first byte of the machine's memory, and its size. */
#define GUEST_BASE		0x2c000U
#define GUEST_SIZE		0x4000U

/* Where the frame slots are: slot n is at GUEST_BASE + SLOT_SPACING * n. */
#define SLOT_SPACING		0x200U

/* The most instructions one run may execute. */
#define RUN_LIMIT		2000U

/* The state of one run. */
struct machine {
	uint32_t *regs;
	uint64_t *fregs;
	size_t reg_count;
	int cr[32];
	uint8_t memory[GUEST_SIZE];
	const struct cg_func *func;
	char error[160];
};

/* The machine every run uses; it is large, so it is not on the stack. */
static struct machine the_machine;

/* Returns the next pseudo-random number (xorshift64). */
static uint64_t
next_random(
	uint64_t *state)
{
	uint64_t value;

	value = *state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*state = value;

	/* Succeeded: the number. */
	return value;
}

/* Returns the double a floating register's bits are. */
static double
double_of(
	uint64_t bits)
{
	double value;

	memcpy(&value, &bits, sizeof(value));

	/* Succeeded: the number. */
	return value;
}

/* Returns the bits of a double. */
static uint64_t
bits_of(
	double value)
{
	uint64_t bits;

	memcpy(&bits, &value, sizeof(bits));

	/* Succeeded: the bits. */
	return bits;
}

/* Returns the float four bytes are. */
static float
float_of(
	uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));

	/* Succeeded: the number. */
	return value;
}

/* Returns the bits of a float. */
static uint32_t
float_bits_of(
	float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));

	/* Succeeded: the bits. */
	return bits;
}

/* Tells whether a double is a NaN. */
static int
is_nan(
	double value)
{
	return value != value;
}

/* Tells whether a double holds a value of binary32: a NaN or a number a float has exactly. */
static int
is_single(
	double value)
{
	volatile float narrowed;

	if (is_nan(value))
		return 1;

	narrowed = (float)value;
	return (double)narrowed == value;
}

/* Reads a general register. */
static uint32_t
reg_get(
	const struct machine *m,
	cg_reg reg)
{
	if (reg >= m->reg_count)
		return 0;

	/* Succeeded: the value. */
	return m->regs[reg];
}

/* Writes a general register. */
static void
reg_put(
	struct machine *m,
	cg_reg reg,
	uint32_t value)
{
	if (reg >= m->reg_count) {
		strcpy(m->error, "register out of range");
		return;
	}

	m->regs[reg] = value;
}

/* Returns the value of a register or immediate operand. */
static uint32_t
opd_get(
	const struct machine *m,
	const struct cg_inst *inst,
	unsigned position)
{
	if (inst->op[position].kind == CG_OPD_REG)
		return reg_get(m, inst->op[position].u.reg);

	/* Succeeded: an immediate. */
	return (uint32_t)inst->op[position].u.imm;
}

/* Reads a floating register as a double. */
static double
freg_get(
	struct machine *m,
	const struct cg_inst *inst,
	unsigned position)
{
	cg_reg reg;

	reg = inst->op[position].u.reg;
	if (reg >= m->reg_count) {
		strcpy(m->error, "floating register out of range");
		return 0.0;
	}

	/* Succeeded: the value. */
	return double_of(m->fregs[reg]);
}

/* Writes a floating register. */
static void
freg_put(
	struct machine *m,
	cg_reg reg,
	uint64_t bits)
{
	if (reg >= m->reg_count) {
		strcpy(m->error, "floating register out of range");
		return;
	}

	m->fregs[reg] = bits;
}

/* Returns the effective address of a memory operand: a frame slot has an address chosen by its number. */
static uint32_t
effective_address(
	const struct machine *m,
	const struct cg_operand *operand)
{
	uint32_t base;

	if (operand->u.mem.slot >= 0)
		base = GUEST_BASE + SLOT_SPACING * (uint32_t)operand->u.mem.slot;
	else
		base = reg_get(m, operand->u.mem.base);

	/* Succeeded: the address, modulo the word. */
	return base + (uint32_t)operand->u.mem.disp;
}

/* Returns the index in the memory of an address and size, or -1 when it is outside. */
static long
guest_index(
	uint32_t address,
	unsigned size)
{
	if (address < GUEST_BASE || (uint64_t)address + size > (uint64_t)GUEST_BASE + GUEST_SIZE)
		return -1;

	/* Succeeded: the offset. */
	return (long)(address - GUEST_BASE);
}

/* Reads size bytes at an address, big endian. */
static uint64_t
guest_read(
	struct machine *m,
	uint32_t address,
	unsigned size)
{
	uint64_t value;
	long index;
	unsigned number;

	index = guest_index(address, size);
	if (index < 0) {
		sprintf(m->error, "load outside the memory at %lx", (unsigned long)address);
		return 0;
	}

	value = 0;
	for (number = 0;
	     number < size;
	     number++)
		value = (value << 8) | m->memory[index + (long)number];

	/* Succeeded: the value. */
	return value;
}

/* Writes size bytes at an address, big endian. */
static void
guest_write(
	struct machine *m,
	uint32_t address,
	unsigned size,
	uint64_t value)
{
	long index;
	unsigned number;

	index = guest_index(address, size);
	if (index < 0) {
		sprintf(m->error, "store outside the memory at %lx", (unsigned long)address);
		return;
	}

	for (number = 0;
	     number < size;
	     number++)
		m->memory[index + (long)number] = (uint8_t)(value >> (8 * (size - 1 - number)));
}

/* Returns the mask of the bits start to end, numbered from the most significant bit of 32. */
static uint32_t
mask_bits(
	unsigned start,
	unsigned end)
{
	uint32_t mask;
	unsigned number;

	mask = 0;
	for (number = 0;
	     number < 32;
	     number++) {
		if (start <= end) {
			if (number >= start && number <= end)
				mask |= (uint32_t)1 << (31 - number);
		} else {
			if (number >= start || number <= end)
				mask |= (uint32_t)1 << (31 - number);
		}
	}

	/* Succeeded: the mask. */
	return mask;
}

/* Rotates a 32-bit value left. */
static uint32_t
rotate32(
	uint32_t value,
	unsigned count)
{
	count &= 31U;
	if (count == 0)
		return value;

	/* Succeeded: the rotated value. */
	return (value << count) | (value >> (32 - count));
}

/* Sets cr0 from a signed comparison. */
static void
compare_signed(
	struct machine *m,
	int32_t left,
	int32_t right)
{
	m->cr[0] = left < right;
	m->cr[1] = left > right;
	m->cr[2] = left == right;
	m->cr[3] = 0;
}

/* Tells whether the condition holds for a CR field. */
static int
condition_holds(
	const struct machine *m,
	int64_t field,
	int64_t condition)
{
	const int *bits;

	bits = &m->cr[4 * field];
	switch (condition) {
	case PPC_CC_LT: return bits[0];
	case PPC_CC_GE: return !bits[0];
	case PPC_CC_GT: return bits[1];
	case PPC_CC_LE: return !bits[1];
	case PPC_CC_EQ: return bits[2];
	case PPC_CC_NE: return !bits[2];
	case PPC_CC_UN: return bits[3];
	default: return !bits[3];
	}
}

/* Checks that an immediate or a displacement of an instruction fits the field it is written in; returns 0, or -1 with the error set. */
static int
check_fields(
	struct machine *m,
	const struct cg_inst *inst)
{
	const struct cg_slot *slot;
	int64_t value;
	unsigned position;
	int is_signed16;
	int is_unsigned16;

	is_signed16 = 0;
	is_unsigned16 = 0;
	position = 2;
	switch (inst->opcode) {
	case PPC_LI:
	case PPC_LIS:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_CMPI:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_ORI:
	case PPC_XORIS:
		is_unsigned16 = 1;
		break;

	default:
		break;
	}

	/* A field of 16 signed or unsigned bits. */
	if (is_signed16 || is_unsigned16) {
		if (inst->op[position].kind != CG_OPD_IMM) {
			strcpy(m->error, "immediate field is no immediate");
			return -1;
		}

		value = inst->op[position].u.imm;
		if (is_signed16 && (value < -32768 || value > 32767)) {
			sprintf(m->error, "%s immediate %ld out of 16 signed bits", opcode_name(inst->opcode), (long)value);
			return -1;
		}

		if (is_unsigned16 && (value < 0 || value > 65535)) {
			sprintf(m->error, "%s immediate %ld out of 16 unsigned bits", opcode_name(inst->opcode), (long)value);
			return -1;
		}
	}

	/* The rotate fields. */
	if (inst->opcode == PPC_RLWINM) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 31 || (inst->op[3].u.imm >> 8) > 31 || (inst->op[3].u.imm & 255) > 31) {
			strcpy(m->error, "rotate field out of range");
			return -1;
		}
	}

	/* The displacement of a load or a store: 16 signed bits, and an access of a double or a word is on an address of its size. */
	if (inst->opcode == PPC_LOAD || inst->opcode == PPC_LFS || inst->opcode == PPC_LFD) {
		value = inst->op[1].u.mem.disp;
		if (value < -32768 || value > 32767) {
			sprintf(m->error, "displacement %ld out of 16 signed bits", (long)value);
			return -1;
		}
	}

	if (inst->opcode == PPC_STORE || inst->opcode == PPC_STFS || inst->opcode == PPC_STFD) {
		value = inst->op[0].u.mem.disp;
		if (value < -32768 || value > 32767) {
			sprintf(m->error, "displacement %ld out of 16 signed bits", (long)value);
			return -1;
		}
	}

	/* An access to a frame slot lies inside the slot, and the slot is aligned for the access. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_MEM && inst->op[position].u.mem.slot >= 0) {
			slot = cg_slot_at(m->func, (uint32_t)inst->op[position].u.mem.slot);
			if (inst->op[position].u.mem.disp < 0 || (uint64_t)inst->op[position].u.mem.disp + inst->op[position].size > slot->size) {
				strcpy(m->error, "access outside its slot");
				return -1;
			}

			if (slot->align < inst->op[position].size || inst->op[position].u.mem.disp % (int64_t)inst->op[position].size != 0) {
				strcpy(m->error, "access not aligned in its slot");
				return -1;
			}
		}
	}

	/* The CR bit numbers of a condition-register instruction are 0 to 31. */
	if (inst->opcode == PPC_CROR) {
		for (position = 0;
		     position < 3;
		     position++) {
			if (inst->op[position].kind != CG_OPD_IMM || inst->op[position].u.imm < 0 || inst->op[position].u.imm > 31) {
				strcpy(m->error, "cr bit number out of range");
				return -1;
			}
		}
	}

	/* Succeeded: every field fits. */
	return 0;
}

/* Rounds a double toward zero into the 32-bit integer fctiwz makes: a NaN and a value too small give the smallest, one too large the largest. */
static uint32_t
convert_toward_zero(
	double value)
{
	if (is_nan(value))
		return 0x80000000U;

	if (value >= 2147483648.0)
		return 0x7fffffffU;

	if (value <= -2147483648.0)
		return 0x80000000U;

	/* Succeeded: the value is in range, so the cast truncates. */
	return (uint32_t)(int32_t)value;
}

/* Checks that the operands of a floating operation have the size of its type; returns 0, or -1 with the error set. */
static int
check_float_sizes(
	struct machine *m,
	const struct cg_inst *inst,
	unsigned count)
{
	unsigned position;

	for (position = 1;
	     position < count;
	     position++) {
		if (inst->op[position].size != inst->op[0].size) {
			sprintf(m->error, "%s operands of different sizes", opcode_name(inst->opcode));
			return -1;
		}
	}

	/* Succeeded: the sizes agree. */
	return 0;
}

/* Executes one floating-point arithmetic instruction: the double form for size 8, the single form for size 4. */
static int
execute_arithmetic(
	struct machine *m,
	const struct cg_inst *inst)
{
	double a;
	double b;
	double result;
	volatile float single_a;
	volatile float single_b;
	volatile float single_result;
	volatile double double_a;
	volatile double double_b;
	volatile double double_result;

	if (check_float_sizes(m, inst, 3) != 0)
		return -1;

	a = freg_get(m, inst, 1);
	b = freg_get(m, inst, 2);
	if (inst->op[0].size == 4) {
		/* The single-precision forms need operands that are binary32 values. */
		if (!is_single(a) || !is_single(b)) {
			strcpy(m->error, "single-precision operation on a value that is not binary32");
			return -1;
		}

		single_a = (float)a;
		single_b = (float)b;
		switch (inst->opcode) {
		case PPC_FADD: single_result = single_a + single_b; break;
		case PPC_FSUB: single_result = single_a - single_b; break;
		case PPC_FMUL: single_result = single_a * single_b; break;
		default: single_result = single_a / single_b; break;
		}

		result = (double)single_result;
	} else {
		double_a = a;
		double_b = b;
		switch (inst->opcode) {
		case PPC_FADD: double_result = double_a + double_b; break;
		case PPC_FSUB: double_result = double_a - double_b; break;
		case PPC_FMUL: double_result = double_a * double_b; break;
		default: double_result = double_a / double_b; break;
		}

		result = double_result;
	}

	freg_put(m, inst->op[0].u.reg, bits_of(result));
	return m->error[0] != '\0' ? -1 : 0;
}

/* Executes one MIR instruction other than a control transfer: returns 0, or -1 with the error set. */
static int
execute_data(
	struct machine *m,
	const struct cg_inst *inst)
{
	double value;
	volatile float narrowed;
	uint32_t result;
	uint32_t word;

	/* The fields of the instruction must fit the encoding. */
	if (check_fields(m, inst) != 0)
		return -1;

	/* Executes by the opcode. */
	switch (inst->opcode) {
	case PPC_LI:
		reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm);
		break;

	case PPC_LIS:
		reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm << 16);
		break;

	case PPC_ORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_XORIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ ((uint32_t)inst->op[2].u.imm << 16));
		break;

	case PPC_EXTSB:
		reg_put(m, inst->op[0].u.reg, (uint32_t)(((int32_t)(opd_get(m, inst, 1) & 0xffU) ^ 0x80) - 0x80));
		break;

	case PPC_EXTSH:
		reg_put(m, inst->op[0].u.reg, (uint32_t)(((int32_t)(opd_get(m, inst, 1) & 0xffffU) ^ 0x8000) - 0x8000));
		break;

	case PPC_RLWINM:
		result = rotate32(opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & mask_bits((unsigned)(inst->op[3].u.imm >> 8), (unsigned)(inst->op[3].u.imm & 255));
		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_MR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1));
		break;

	case PPC_CMP:
		compare_signed(m, (int32_t)opd_get(m, inst, 0), (int32_t)opd_get(m, inst, 1));
		break;

	case PPC_CMPI:
		compare_signed(m, (int32_t)opd_get(m, inst, 0), (int32_t)inst->op[1].u.imm);
		break;

	case PPC_SETCC:
		reg_put(m, inst->op[0].u.reg, condition_holds(m, inst->op[1].u.imm, inst->op[2].u.imm) ? 1U : 0U);
		break;

	case PPC_LOAD:
		reg_put(m, inst->op[0].u.reg, (uint32_t)guest_read(m, effective_address(m, &inst->op[1]), inst->op[1].size));
		break;

	case PPC_STORE:
		guest_write(m, effective_address(m, &inst->op[0]), inst->op[0].size, opd_get(m, inst, 1));
		break;

	case PPC_LFD:
		freg_put(m, inst->op[0].u.reg, guest_read(m, effective_address(m, &inst->op[1]), 8));
		break;

	case PPC_STFD:
		guest_write(m, effective_address(m, &inst->op[0]), 8, m->fregs[inst->op[1].u.reg]);
		break;

	case PPC_LFS:
		/* A single is widened to the double that equals it. */
		word = (uint32_t)guest_read(m, effective_address(m, &inst->op[1]), 4);
		freg_put(m, inst->op[0].u.reg, bits_of((double)float_of(word)));
		break;

	case PPC_STFS:
		/* A double is rounded to a single. */
		narrowed = (float)freg_get(m, inst, 1);
		guest_write(m, effective_address(m, &inst->op[0]), 4, float_bits_of(narrowed));
		break;

	case PPC_FMR:
		/* A move to a register of binary32 from one of binary64 would keep bits that are no binary32. */
		if (inst->op[0].size == 4 && inst->op[1].size == 8) {
			strcpy(m->error, "fmr narrows");
			return -1;
		}

		freg_put(m, inst->op[0].u.reg, m->fregs[inst->op[1].u.reg]);
		break;

	case PPC_FADD:
	case PPC_FSUB:
	case PPC_FMUL:
	case PPC_FDIV:
		if (execute_arithmetic(m, inst) != 0)
			return -1;

		break;

	case PPC_FNEG:
		if (check_float_sizes(m, inst, 2) != 0)
			return -1;

		freg_put(m, inst->op[0].u.reg, m->fregs[inst->op[1].u.reg] ^ ((uint64_t)1 << 63));
		break;

	case PPC_FRSP:
		/* The result is a binary32 value, in the double that equals it. */
		if (inst->op[0].size != 4 || inst->op[1].size != 8) {
			strcpy(m->error, "frsp sizes");
			return -1;
		}

		narrowed = (float)freg_get(m, inst, 1);
		freg_put(m, inst->op[0].u.reg, bits_of((double)narrowed));
		break;

	case PPC_FCTIWZ:
		/* The integer is the low word; the high word is left undefined. */
		value = freg_get(m, inst, 1);
		freg_put(m, inst->op[0].u.reg, ((uint64_t)0xdeadbeefU << 32) | convert_toward_zero(value));
		break;

	case PPC_FCMPU:
		/* One of less, greater, equal and unordered is set, in cr1. */
		if (check_float_sizes(m, inst, 2) != 0)
			return -1;

		if (inst->op[0].size == 4 && (!is_single(freg_get(m, inst, 0)) || !is_single(freg_get(m, inst, 1)))) {
			strcpy(m->error, "single-precision compare of a value that is not binary32");
			return -1;
		}

		value = freg_get(m, inst, 0);
		if (is_nan(value) || is_nan(freg_get(m, inst, 1))) {
			m->cr[4] = 0;
			m->cr[5] = 0;
			m->cr[6] = 0;
			m->cr[7] = 1;
		} else {
			m->cr[4] = value < freg_get(m, inst, 1);
			m->cr[5] = value > freg_get(m, inst, 1);
			m->cr[6] = value == freg_get(m, inst, 1);
			m->cr[7] = 0;
		}
		break;

	case PPC_CROR:
		/* The first bit becomes the or of the other two. */
		m->cr[inst->op[0].u.imm] = (m->cr[inst->op[1].u.imm] != 0 || m->cr[inst->op[2].u.imm] != 0);
		break;

	default:
		sprintf(m->error, "no semantics for %s", opcode_name(inst->opcode));
		return -1;
	}

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/*
 * Runs a lowered function until it returns: 0 with the registers r3 and f1
 * in the machine, or -1 with the error text set.
 */
static int
run_function(
	struct machine *m)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned long steps;

	block_number = 0;
	inst_number = 0;
	steps = 0;

	/* Executes instructions one at a time, following branches. */
	for (;;) {
		steps++;
		if (steps > RUN_LIMIT) {
			strcpy(m->error, "step limit");
			return -1;
		}

		block = cg_block_at(m->func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			strcpy(m->error, "fell off the end of a block");
			return -1;
		}

		inst = cg_inst_at(block, inst_number);
		switch (inst->opcode) {
		case PPC_B:
			block_number = inst->op[0].u.block;
			inst_number = 0;
			break;

		case PPC_BC:
			if (condition_holds(m, inst->op[0].u.imm, inst->op[1].u.imm)) {
				block_number = inst->op[2].u.block;
				inst_number = 0;
			} else {
				inst_number++;
			}
			break;

		case PPC_BLR:
			return 0;

		default:
			if (execute_data(m, inst) != 0)
				return -1;

			inst_number++;
			break;
		}
	}
}

/* Starts a run: clears the machine and gives the registers of the function their start. */
static void
machine_start(
	struct machine *m,
	const struct fixture *fx)
{
	free(m->regs);
	free(m->fregs);
	memset(m, 0, sizeof(*m));
	m->reg_count = (size_t)CG_VREG_BASE + fx->func.vreg_count + 8;
	m->regs = calloc(m->reg_count, sizeof(uint32_t));
	m->fregs = calloc(m->reg_count, sizeof(uint64_t));
	m->func = &fx->func;
}

/* Lowers the function f of an IR text; returns 1 when it is ready to run. */
static int
prepare(
	struct fixture *fx,
	const char *text)
{
	fixture_parse_text(fx, text, strlen(text));
	if (fx->parsed)
		fixture_lower(fx, "f");

	return fx->lowered;
}

/*
 * Runs the prepared function: the first general argument registers (r3...),
 * the first floating argument registers (f1...), the result in r3 and f1.
 * Returns 0 when it returned, or -1 after printing the machine's error.
 */
static int
run_with(
	struct fixture *fx,
	const char *name,
	const uint32_t *general,
	unsigned general_count,
	const uint64_t *floating,
	unsigned floating_count,
	uint32_t *result_general,
	uint64_t *result_floating)
{
	struct machine *m;
	unsigned number;
	int status;

	m = &the_machine;
	machine_start(m, fx);
	for (number = 0;
	     number < general_count;
	     number++)
		m->regs[PPC_R3 + number] = general[number];

	for (number = 0;
	     number < floating_count;
	     number++)
		m->fregs[PPC_F1 + number] = floating[number];

	status = run_function(m);
	if (status != 0)
		printf("  in case %s: machine error: %s\n", name, m->error);

	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	*result_general = m->regs[PPC_R3];
	*result_floating = m->fregs[PPC_F1];

	/* Succeeded: the function returned. */
	return 0;
}

/* The values the floating operations are tried with. */
#define DOUBLE_LIMIT	160U
#define INTEGER_LIMIT	160U

/* The bits of the doubles, and of the floats (as 32 bits), every operation is tried with. */
static uint64_t double_values[DOUBLE_LIMIT];
static uint32_t float_values[DOUBLE_LIMIT];
static unsigned double_count;
static unsigned float_count;

/* The 32-bit integers every conversion is tried with. */
static uint32_t integer_values[INTEGER_LIMIT];
static unsigned integer_count;

/* Adds a double (and the float it rounds to) to the tables. */
static void
add_double(
	double value)
{
	volatile float narrowed;

	double_values[double_count] = bits_of(value);
	double_count++;
	narrowed = (float)value;
	float_values[float_count] = float_bits_of(narrowed);
	float_count++;
}

/* Adds a double by its bits. */
static void
add_double_bits(
	uint64_t bits)
{
	add_double(double_of(bits));
}

/* Adds a float by its bits (as a double, which every float is exactly). */
static void
add_float_bits(
	uint32_t bits)
{
	double_values[double_count] = bits_of((double)float_of(bits));
	double_count++;
	float_values[float_count] = bits;
	float_count++;
}

/* Adds an integer to the table. */
static void
add_integer(
	uint32_t value)
{
	integer_values[integer_count] = value;
	integer_count++;
}

/* Fills the value tables once. */
static void
build_values(void)
{
	uint64_t seed;
	unsigned number;

	/* The zeros, the units, the halves, the ties of rounding to an integer. */
	add_double(0.0);
	add_double_bits(0x8000000000000000U);
	add_double(1.0);
	add_double(-1.0);
	add_double(0.5);
	add_double(-0.5);
	add_double(1.5);
	add_double(-1.5);
	add_double(2.5);
	add_double(-2.5);
	add_double(0.1);
	add_double(-0.1);
	add_double(3.14159265358979323846);
	add_double(100.0);
	add_double(255.0);
	add_double(65536.0);

	/* The edges of the 32-bit integers. */
	add_double(2147483647.0);
	add_double(2147483647.5);
	add_double(2147483647.9999999);
	add_double(2147483648.0);
	add_double(-2147483647.0);
	add_double(-2147483648.0);
	add_double(-2147483648.5);
	add_double(-2147483648.9999999);
	add_double(-2147483649.0);
	add_double(4294967295.0);
	add_double(4294967296.0);

	/* The ties and the limits of binary32 and binary64. */
	add_double(16777216.0);
	add_double(16777217.0);
	add_double(33554433.0);
	add_double(9007199254740992.0);
	add_double(1e10);
	add_double(1e300);
	add_double(-1e300);
	add_double(1e-300);
	add_double(1e-310);
	add_double(3.4028234663852886e38);
	add_double(3.4028235677973366e38);
	add_double(1.1754943508222875e-38);
	add_double(1.401298464324817e-45);
	add_double(7.00649232162408535e-46);
	add_double(1e-46);

	/* The extremes of binary64, the infinities and a NaN (both signs). */
	add_double_bits(0x0000000000000001U);
	add_double_bits(0x000fffffffffffffU);
	add_double_bits(0x0010000000000000U);
	add_double_bits(0x7fefffffffffffffU);
	add_double_bits(0x7ff0000000000000U);
	add_double_bits(0xfff0000000000000U);
	add_double_bits(0x7ff8000000000000U);
	add_double_bits(0xfff8000000000000U);

	/* The floats of the extremes: a denormal, the least normal, the greatest, the infinities, a NaN. */
	add_float_bits(0x00000001U);
	add_float_bits(0x007fffffU);
	add_float_bits(0x00800000U);
	add_float_bits(0x7f7fffffU);
	add_float_bits(0x7f800000U);
	add_float_bits(0xff800000U);
	add_float_bits(0x7fc00000U);
	add_float_bits(0x33800000U);

	/* Integers: the edges of the widths, the ties of rounding to binary32, then pseudo-random ones. */
	add_integer(0);
	add_integer(1);
	add_integer(2);
	add_integer(3);
	add_integer(0x7fU);
	add_integer(0x80U);
	add_integer(0xffU);
	add_integer(0x100U);
	add_integer(0x7fffU);
	add_integer(0x8000U);
	add_integer(0xffffU);
	add_integer(0x10000U);
	add_integer(0x7fffffU);
	add_integer(0x800000U);
	add_integer(0xffffffU);
	add_integer(0x1000000U);
	add_integer(0x1000001U);
	add_integer(0x1000002U);
	add_integer(0x1000003U);
	add_integer(0x2000001U);
	add_integer(0x7fffffc0U);
	add_integer(0x7fffffffU);
	add_integer(0x80000000U);
	add_integer(0x80000001U);
	add_integer(0xffffff80U);
	add_integer(0xffffff7fU);
	add_integer(0xffff8000U);
	add_integer(0xfffffffeU);
	add_integer(0xffffffffU);
	add_integer(0x12345678U);
	add_integer(0xdeadbeefU);
	add_integer(0xfffff000U);
	seed = 0x9e3779b97f4a7c15U;
	for (number = 0;
	     number < 40;
	     number++)
		add_integer((uint32_t)(next_random(&seed) >> 16));
}

/* Writes a 64-bit value as hexadecimal text for a failure report. */
static void
format_hex(
	char *text,
	uint64_t value)
{
	sprintf(text, "0x%lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
}

/* Checks a binary64 result against the expected one: the same bits, or both NaN (the bits of a NaN are not defined here). */
static void
check_double_result(
	const char *name,
	uint64_t first,
	uint64_t second,
	uint64_t actual,
	uint64_t expected)
{
	char text[4][32];

	if (actual == expected || (is_nan(double_of(actual)) && is_nan(double_of(expected)))) {
		CHECK(1);
		return;
	}

	format_hex(text[0], first);
	format_hex(text[1], second);
	format_hex(text[2], actual);
	format_hex(text[3], expected);
	printf("  in case %s on %s, %s: got %s, expected %s\n", name, text[0], text[1], text[2], text[3]);
	CHECK_U64(actual, expected);
}

/* Checks a binary32 result (held as a double) against the expected float. */
static void
check_float_result(
	const char *name,
	uint64_t first,
	uint64_t second,
	uint64_t actual,
	float expected)
{
	check_double_result(name, first, second, actual, bits_of((double)expected));
}

/* The reference arithmetic of C, in binary64. */
static double
reference_double(
	unsigned op,
	double a,
	double b)
{
	volatile double left;
	volatile double right;
	volatile double result;

	left = a;
	right = b;
	switch (op) {
	case 0: result = left + right; break;
	case 1: result = left - right; break;
	case 2: result = left * right; break;
	default: result = left / right; break;
	}

	/* Succeeded: the result. */
	return result;
}

/* The reference arithmetic of C, in binary32. */
static float
reference_float(
	unsigned op,
	float a,
	float b)
{
	volatile float left;
	volatile float right;
	volatile float result;

	left = a;
	right = b;
	switch (op) {
	case 0: result = left + right; break;
	case 1: result = left - right; break;
	case 2: result = left * right; break;
	default: result = left / right; break;
	}

	/* Succeeded: the result. */
	return result;
}

/* Runs a function of two floating parameters over every pair of values and returns through the callback's check. */
static void
run_float_pairs(
	struct fixture *fx,
	const char *name,
	int single,
	unsigned op,
	int same)
{
	uint64_t floating[2];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned first;
	unsigned second;
	double a;
	double b;

	for (first = 0;
	     first < double_count;
	     first++) {
		for (second = 0;
		     second < double_count;
		     second++) {
			if (same && second != first)
				continue;

			if (single) {
				a = (double)float_of(float_values[first]);
				b = (double)float_of(float_values[second]);
			} else {
				a = double_of(double_values[first]);
				b = double_of(double_values[second]);
			}

			floating[0] = bits_of(a);
			floating[1] = bits_of(b);
			if (run_with(fx, name, NULL, 0, floating, 2, &general_result, &floating_result) != 0)
				return;

			if (single)
				check_float_result(name, floating[0], floating[1], floating_result, reference_float(op, (float)a, (float)b));
			else
				check_double_result(name, floating[0], floating[1], floating_result, bits_of(reference_double(op, a, b)));
		}
	}
}

/* Checks the arithmetic of binary64 and binary32 against C over every pair of values, and with both operands the same register. */
static void
test_semantic_arith(void)
{
	static const char *const ops[4] = { "fadd", "fsub", "fmul", "fdiv" };
	struct fixture fx;
	char text[256];
	char name[64];
	unsigned type_number;
	unsigned op;
	unsigned same;
	const char *type_name;

	for (type_number = 0;
	     type_number < 2;
	     type_number++) {
		type_name = type_number == 0 ? "f64" : "f32";
		for (op = 0;
		     op < 4;
		     op++) {
			for (same = 0;
			     same < 2;
			     same++) {
				sprintf(text, "func $f global (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s.%s v1, %s\n  ret v3\n}\n", type_name, type_name, type_name, ops[op], type_name, same ? "v1" : "v2");
				sprintf(name, "%s.%s%s", ops[op], type_name, same ? " same" : "");
				if (prepare(&fx, text))
					run_float_pairs(&fx, name, type_number == 1, op, same);

				fixture_close(&fx);
			}
		}
	}
}

/* Checks the negation (both types, the sign of a zero and of a NaN included) and the two format changes. */
static void
test_semantic_unary(void)
{
	struct fixture fx;
	uint64_t floating[1];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned number;
	volatile float narrowed;
	double value;

	/* A negation flips the sign bit. */
	if (prepare(&fx, "func $f global (f64 v1) -> f64 {\nb0:\n  v2 = fneg.f64 v1\n  ret v2\n}\n")) {
		for (number = 0;
		     number < double_count;
		     number++) {
			floating[0] = double_values[number];
			if (run_with(&fx, "fneg.f64", NULL, 0, floating, 1, &general_result, &floating_result) != 0)
				break;

			/* The bits are compared, so that a NaN keeps its payload and a zero its sign. */
			CHECK_U64(floating_result, floating[0] ^ ((uint64_t)1 << 63));
		}
	}

	fixture_close(&fx);

	if (prepare(&fx, "func $f global (f32 v1) -> f32 {\nb0:\n  v2 = fneg.f32 v1\n  ret v2\n}\n")) {
		for (number = 0;
		     number < float_count;
		     number++) {
			value = (double)float_of(float_values[number]);
			floating[0] = bits_of(value);
			if (run_with(&fx, "fneg.f32", NULL, 0, floating, 1, &general_result, &floating_result) != 0)
				break;

			check_float_result("fneg.f32", floating[0], 0, floating_result, -float_of(float_values[number]));
		}
	}

	fixture_close(&fx);

	/* An extension keeps the value. */
	if (prepare(&fx, "func $f global (f32 v1) -> f64 {\nb0:\n  v2 = fpext.f64.f32 v1\n  ret v2\n}\n")) {
		for (number = 0;
		     number < float_count;
		     number++) {
			floating[0] = bits_of((double)float_of(float_values[number]));
			if (run_with(&fx, "fpext", NULL, 0, floating, 1, &general_result, &floating_result) != 0)
				break;

			check_double_result("fpext", floating[0], 0, floating_result, bits_of((double)float_of(float_values[number])));
		}
	}

	fixture_close(&fx);

	/* A truncation rounds to binary32: the ties go to even, an overflow to infinity, a tiny value to zero or a denormal. */
	if (prepare(&fx, "func $f global (f64 v1) -> f32 {\nb0:\n  v2 = fptrunc.f32.f64 v1\n  ret v2\n}\n")) {
		for (number = 0;
		     number < double_count;
		     number++) {
			floating[0] = double_values[number];
			if (run_with(&fx, "fptrunc", NULL, 0, floating, 1, &general_result, &floating_result) != 0)
				break;

			narrowed = (float)double_of(floating[0]);
			check_float_result("fptrunc", floating[0], 0, floating_result, narrowed);
		}
	}

	fixture_close(&fx);
}

/* Returns what C says of a floating comparison (C's operators: the ordered ones are false for a NaN, the inequality true). */
static int
reference_compare(
	unsigned cond,
	double a,
	double b)
{
	switch (cond) {
	case 0: return a == b;
	case 1: return a != b;
	case 2: return a < b;
	case 3: return a <= b;
	case 4: return a > b;
	default: return a >= b;
	}
}

/* Checks the comparison as a value, as a fused branch, and as a branch that is not fused, over every pair of values, for every condition and both types. */
static void
test_semantic_compare(void)
{
	static const char *const conditions[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	static const char *const shapes[3] = {
		"func $f global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = fcmp.%s.%s v1, v2\n  ret v3\n}\n",
		"func $f global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = fcmp.%s.%s v1, v2\n  cbr v3, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n",
		"func $f global (%s v1, %s v2) -> i32 {\nb0:\n  v3 = fcmp.%s.%s v1, v2\n  cbr v3, b1, b2\nb1:\n  ret v3\nb2:\n  ret 0\n}\n"
	};
	static const char *const shape_names[3] = { "value", "fused", "shared" };
	struct fixture fx;
	char text[512];
	char name[64];
	uint64_t floating[2];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned type_number;
	unsigned cond;
	unsigned shape;
	unsigned first;
	unsigned second;
	const char *type_name;
	double a;
	double b;

	for (type_number = 0;
	     type_number < 2;
	     type_number++) {
		type_name = type_number == 0 ? "f64" : "f32";
		for (cond = 0;
		     cond < 6;
		     cond++) {
			for (shape = 0;
			     shape < 3;
			     shape++) {
				sprintf(text, shapes[shape], type_name, type_name, conditions[cond], type_name);
				sprintf(name, "compare %s.%s %s", conditions[cond], type_name, shape_names[shape]);
				if (prepare(&fx, text)) {
					for (first = 0;
					     first < double_count;
					     first++) {
						for (second = 0;
						     second < double_count;
						     second++) {
							if (type_number == 0) {
								a = double_of(double_values[first]);
								b = double_of(double_values[second]);
							} else {
								a = (double)float_of(float_values[first]);
								b = (double)float_of(float_values[second]);
							}

							floating[0] = bits_of(a);
							floating[1] = bits_of(b);
							if (run_with(&fx, name, NULL, 0, floating, 2, &general_result, &floating_result) != 0)
								break;

							if (general_result != (uint32_t)reference_compare(cond, a, b)) {
								printf("  in case %s on %.17g, %.17g: got %lu\n", name, a, b, (unsigned long)general_result);
								CHECK_U64(general_result, (uint32_t)reference_compare(cond, a, b));
							} else {
								CHECK(1);
							}
						}
					}
				}

				fixture_close(&fx);
			}
		}
	}
}

/* Checks a comparison whose result a later block reads while the branch right after it tests another value: it is not fused, and its value must still be made. */
static void
test_semantic_compare_other_branch(void)
{
	struct fixture fx;
	uint64_t floating[2];
	uint32_t general[1];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned first;
	unsigned second;
	unsigned flag;
	double a;
	double b;
	uint32_t expected;

	if (prepare(&fx, "func $f global (f64 v1, f64 v2, i32 v3) -> i32 {\nb0:\n  v4 = fcmp.flt.f64 v1, v2\n  cbr v3, b1, b2\nb1:\n  ret v4\nb2:\n  ret 5\n}\n")) {
		for (first = 0;
		     first < double_count;
		     first++) {
			for (second = 0;
			     second < double_count;
			     second += 3) {
				for (flag = 0;
				     flag < 2;
				     flag++) {
					a = double_of(double_values[first]);
					b = double_of(double_values[second]);
					floating[0] = bits_of(a);
					floating[1] = bits_of(b);
					general[0] = flag;
					if (run_with(&fx, "compare other branch", general, 1, floating, 2, &general_result, &floating_result) != 0)
						break;

					expected = flag ? (uint32_t)(a < b) : 5U;
					CHECK_U64(general_result, expected);
				}
			}
		}
	}

	fixture_close(&fx);
}

/* Checks that a comparison of words that a branch reads still gives the right branch (the register form and the immediate form). */
static void
test_semantic_word_compare_branch(void)
{
	struct fixture fx;
	uint32_t general[2];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned first;
	unsigned second;

	if (prepare(&fx, "func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = icmp.slt.i32 v1, v2\n  cbr v3, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n")) {
		for (first = 0;
		     first < integer_count;
		     first++) {
			for (second = 0;
			     second < integer_count;
			     second++) {
				general[0] = integer_values[first];
				general[1] = integer_values[second];
				if (run_with(&fx, "word compare register", general, 2, NULL, 0, &general_result, &floating_result) != 0)
					break;

				CHECK_U64(general_result, (uint32_t)((int32_t)general[0] < (int32_t)general[1]));
			}
		}
	}

	fixture_close(&fx);

	if (prepare(&fx, "func $f global (i32 v1) -> i32 {\nb0:\n  v2 = icmp.slt.i32 v1, 5\n  cbr v2, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n")) {
		for (first = 0;
		     first < integer_count;
		     first++) {
			general[0] = integer_values[first];
			if (run_with(&fx, "word compare immediate", general, 1, NULL, 0, &general_result, &floating_result) != 0)
				break;

			CHECK_U64(general_result, (uint32_t)((int32_t)general[0] < 5));
		}
	}

	fixture_close(&fx);
}

/* Returns the width of an integer type name in bits. */
static unsigned
width_of(
	const char *type_name)
{
	if (strcmp(type_name, "i8") == 0)
		return 8;

	if (strcmp(type_name, "i16") == 0)
		return 16;

	/* Succeeded: the only other one is i32. */
	return 32;
}

/* Returns the value of the low bits of an integer, extended by the sign or by zeros, as a double. */
static double
extended_value(
	uint32_t value,
	unsigned width,
	int is_signed)
{
	uint32_t mask;
	uint32_t low;

	mask = width == 32 ? 0xffffffffU : (((uint32_t)1 << width) - 1);
	low = value & mask;
	if (is_signed && width < 32 && (low & ((uint32_t)1 << (width - 1))) != 0)
		low |= ~mask;

	if (is_signed)
		return (double)(int32_t)low;

	/* Succeeded: the unsigned value. */
	return (double)low;
}

/* Checks the conversions from an integer (32 bits and the two narrow widths, signed and unsigned, to both types), over the integer values, the narrow ones with random bits above the width in the register. */
static void
test_semantic_to_float(void)
{
	static const char *const widths[3] = { "i32", "i16", "i8" };
	static const char *const signs[2] = { "sitofp", "uitofp" };
	struct fixture fx;
	char text[256];
	char name[64];
	uint64_t seed;
	uint32_t general[1];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned width_number;
	unsigned sign;
	unsigned type_number;
	unsigned number;
	unsigned width;
	const char *type_name;
	double expected;
	volatile float narrowed;

	seed = 0x2545f4914f6cdd1dU;
	for (width_number = 0;
	     width_number < 3;
	     width_number++) {
		width = width_of(widths[width_number]);
		for (sign = 0;
		     sign < 2;
		     sign++) {
			for (type_number = 0;
			     type_number < 2;
			     type_number++) {
				type_name = type_number == 0 ? "f64" : "f32";
				sprintf(text, "func $f global (%s v1) -> %s {\nb0:\n  v2 = %s.%s.%s v1\n  ret v2\n}\n", widths[width_number], type_name, signs[sign], type_name, widths[width_number]);
				sprintf(name, "%s.%s.%s", signs[sign], type_name, widths[width_number]);
				if (prepare(&fx, text)) {
					for (number = 0;
					     number < integer_count;
					     number++) {
						/* The bits above a narrow width are not defined: random ones. */
						general[0] = integer_values[number];
						if (width < 32)
							general[0] = (general[0] & (((uint32_t)1 << width) - 1)) | ((uint32_t)next_random(&seed) & ~(((uint32_t)1 << width) - 1));

						if (run_with(&fx, name, general, 1, NULL, 0, &general_result, &floating_result) != 0)
							break;

						expected = extended_value(general[0], width, sign == 0);
						if (type_number == 0) {
							check_double_result(name, general[0], 0, floating_result, bits_of(expected));
						} else {
							narrowed = (float)expected;
							check_float_result(name, general[0], 0, floating_result, narrowed);
						}
					}
				}

				fixture_close(&fx);
			}
		}
	}
}

/* Checks the conversions of constants: the width and the signedness decide the value, as for a register. */
static void
test_semantic_constant_to_float(void)
{
	static const char *const widths[3] = { "i32", "i16", "i8" };
	static const char *const signs[2] = { "sitofp", "uitofp" };
	struct fixture fx;
	char text[256];
	char name[64];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned width_number;
	unsigned sign;
	unsigned type_number;
	unsigned number;
	unsigned width;
	const char *type_name;
	double expected;
	volatile float narrowed;

	for (width_number = 0;
	     width_number < 3;
	     width_number++) {
		width = width_of(widths[width_number]);
		for (sign = 0;
		     sign < 2;
		     sign++) {
			for (type_number = 0;
			     type_number < 2;
			     type_number++) {
				type_name = type_number == 0 ? "f64" : "f32";
				for (number = 0;
				     number < integer_count;
				     number++) {
					sprintf(text, "func $f global () -> %s {\nb0:\n  v1 = %s.%s.%s %ld\n  ret v1\n}\n", type_name, signs[sign], type_name, widths[width_number], (long)(int32_t)integer_values[number]);
					sprintf(name, "%s.%s.%s constant", signs[sign], type_name, widths[width_number]);
					if (prepare(&fx, text)) {
						if (run_with(&fx, name, NULL, 0, NULL, 0, &general_result, &floating_result) == 0) {
							expected = extended_value(integer_values[number], width, sign == 0);
							if (type_number == 0) {
								check_double_result(name, integer_values[number], 0, floating_result, bits_of(expected));
							} else {
								narrowed = (float)expected;
								check_float_result(name, integer_values[number], 0, floating_result, narrowed);
							}
						}
					}

					fixture_close(&fx);
				}
			}
		}
	}
}

/* Returns what fctiwz makes of a value, as C: truncation toward zero, the limits for what is out of range, the smallest for a NaN. */
static uint32_t
reference_to_integer(
	double value)
{
	if (is_nan(value))
		return 0x80000000U;

	if (value >= 2147483648.0)
		return 0x7fffffffU;

	if (value <= -2147483649.0)
		return 0x80000000U;

	/* Succeeded: in range; the cast truncates (the one value below -2^31 that is above -2^31 - 1 is -2^31). */
	if (value < -2147483648.0)
		return 0x80000000U;

	return (uint32_t)(int32_t)value;
}

/* Checks the conversions to a signed integer (32 bits and the two narrow widths) from both types: the low bits of the 32-bit result. */
static void
test_semantic_to_integer(void)
{
	static const char *const widths[3] = { "i32", "i16", "i8" };
	struct fixture fx;
	char text[256];
	char name[64];
	uint64_t floating[1];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned width_number;
	unsigned type_number;
	unsigned number;
	unsigned width;
	const char *type_name;
	double value;
	uint32_t expected;
	uint32_t mask;

	for (width_number = 0;
	     width_number < 3;
	     width_number++) {
		width = width_of(widths[width_number]);
		for (type_number = 0;
		     type_number < 2;
		     type_number++) {
			type_name = type_number == 0 ? "f64" : "f32";
			sprintf(text, "func $f global (%s v1) -> %s {\nb0:\n  v2 = fptosi.%s.%s v1\n  ret v2\n}\n", type_name, widths[width_number], widths[width_number], type_name);
			sprintf(name, "fptosi.%s.%s", widths[width_number], type_name);
			if (prepare(&fx, text)) {
				for (number = 0;
				     number < double_count;
				     number++) {
					if (type_number == 0)
						value = double_of(double_values[number]);
					else
						value = (double)float_of(float_values[number]);

					floating[0] = bits_of(value);
					if (run_with(&fx, name, NULL, 0, floating, 1, &general_result, &floating_result) != 0)
						break;

					/* The result is extended from its width by the return. */
					expected = reference_to_integer(value);
					if (width < 32) {
						mask = ((uint32_t)1 << width) - 1;
						expected &= mask;
						if ((expected & ((uint32_t)1 << (width - 1))) != 0)
							expected |= ~mask;
					}

					if (general_result != expected) {
						printf("  in case %s on %.17g: got 0x%lx, expected 0x%lx\n", name, value, (unsigned long)general_result, (unsigned long)expected);
						CHECK_U64(general_result, expected);
					} else {
						CHECK(1);
					}
				}
			}

			fixture_close(&fx);
		}
	}
}

/* Checks the constants: every pattern of bits comes back exactly, in both types (a binary32 constant as the double that equals it). */
static void
test_semantic_constant(void)
{
	struct fixture fx;
	char text[256];
	uint64_t seed;
	uint32_t general_result;
	uint64_t floating_result;
	uint64_t bits;
	unsigned number;
	float expected;

	seed = 0x0123456789abcdefU;
	for (number = 0;
	     number < double_count + 60;
	     number++) {
		if (number < double_count)
			bits = double_values[number];
		else
			bits = next_random(&seed);

		/* A pattern with equal words shares a register: made so on every ninth. */
		if (number >= double_count && number % 9 == 0)
			bits = (bits & 0xffffffffU) | (bits << 32);

		sprintf(text, "func $f global () -> f64 {\nb0:\n  v1 = const.f64 0x%lx%08lx\n  ret v1\n}\n", (unsigned long)(bits >> 32), (unsigned long)(bits & 0xffffffffU));
		if (prepare(&fx, text)) {
			if (run_with(&fx, "const.f64", NULL, 0, NULL, 0, &general_result, &floating_result) == 0)
				check_double_result("const.f64", bits, 0, floating_result, bits);
		}

		fixture_close(&fx);
	}

	for (number = 0;
	     number < float_count + 60;
	     number++) {
		if (number < float_count)
			bits = float_values[number];
		else
			bits = (uint32_t)(next_random(&seed) >> 11);

		sprintf(text, "func $f global () -> f32 {\nb0:\n  v1 = const.f32 0x%lx\n  ret v1\n}\n", (unsigned long)bits);
		if (prepare(&fx, text)) {
			if (run_with(&fx, "const.f32", NULL, 0, NULL, 0, &general_result, &floating_result) == 0) {
				expected = float_of((uint32_t)bits);
				check_float_result("const.f32", bits, 0, floating_result, expected);
			}
		}

		fixture_close(&fx);
	}
}

/* Checks a function that uses most of the floating operations together, so that the values live across the others. */
static void
test_semantic_combined(void)
{
	struct fixture fx;
	uint64_t floating[2];
	uint32_t general[1];
	uint32_t general_result;
	uint64_t floating_result;
	unsigned number;
	double a;
	double b;
	double expected;
	int32_t integer;
	volatile double accumulator;

	/* result = (double)(int)(a * b) - (a + (double)seven) : integer conversion, constants and arithmetic in one function. */
	if (prepare(&fx, "func $f global (f64 v1, f64 v2, i32 v3) -> f64 {\nb0:\n  v4 = fmul.f64 v1, v2\n  v5 = fptosi.i32.f64 v4\n  v6 = sitofp.f64.i32 v5\n  v7 = sitofp.f64.i32 v3\n  v8 = fadd.f64 v1, v7\n  v9 = const.f64 0x4000000000000000\n  v10 = fmul.f64 v8, v9\n  v11 = fsub.f64 v6, v10\n  ret v11\n}\n")) {
		for (number = 0;
		     number < integer_count;
		     number++) {
			a = (double)(int32_t)integer_values[number] / 7.0;
			b = (double)(int32_t)integer_values[(number + 5) % integer_count] / 3.0;
			floating[0] = bits_of(a);
			floating[1] = bits_of(b);
			general[0] = integer_values[(number + 11) % integer_count];
			if (run_with(&fx, "combined", general, 1, floating, 2, &general_result, &floating_result) != 0)
				break;

			accumulator = a * b;
			integer = (int32_t)reference_to_integer(accumulator);
			expected = (double)integer - (a + (double)(int32_t)general[0]) * 2.0;
			check_double_result("combined", floating[0], floating[1], floating_result, bits_of(expected));
		}
	}

	fixture_close(&fx);
}

int
main(void)
{
	build_values();

	/* The expected texts. */
	test_text_arith_f64();
	test_text_arith_f32();
	test_text_format();
	test_text_compare_value();
	test_text_compare_branch();
	test_text_compare_shared();
	test_text_word_compare_branch();
	test_text_to_float();
	test_text_constant_to_float();
	test_text_to_integer();
	test_text_constant();
	test_text_64_bit();
	test_text_refused();

	/* The meaning of the MIR, by running it. */
	test_semantic_arith();
	test_semantic_unary();
	test_semantic_compare();
	test_semantic_compare_other_branch();
	test_semantic_word_compare_branch();
	test_semantic_to_float();
	test_semantic_constant_to_float();
	test_semantic_to_integer();
	test_semantic_constant();
	test_semantic_combined();

	/* No instruction reads more than two registers of a class, which is what the spill code of the allocator relies on. */
	CHECK(most_uses_in_one_class <= 2);

	/* Every floating operation the lowering handles was met in a test. */
	CHECK(covered_operations[IR_FADD] && covered_operations[IR_FSUB] && covered_operations[IR_FMUL] && covered_operations[IR_FDIV]);
	CHECK(covered_operations[IR_FNEG] && covered_operations[IR_FCMP] && covered_operations[IR_FPEXT] && covered_operations[IR_FPTRUNC]);
	CHECK(covered_operations[IR_SITOFP] && covered_operations[IR_UITOFP] && covered_operations[IR_FPTOSI] && covered_operations[IR_CONST]);

	free(the_machine.regs);
	free(the_machine.fregs);
	return check_report("test_p32_fp");
}

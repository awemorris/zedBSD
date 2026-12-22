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

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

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
	case PPC_SYNC: return "SYNC";
	case PPC_LWSYNC: return "LWSYNC";
	case PPC_ISYNC: return "ISYNC";
	case PPC_ATOMIC_RMW_LOOP: return "ATOMIC_RMW_LOOP";
	case PPC_CMPXCHG_LOOP: return "CMPXCHG_LOOP";
	case PPC_GOT_BASE: return "GOT_BASE";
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

/* Returns the word that follows a symbol operand and says how the symbol is reached. */
static const char *
reference_name(
	enum cg_sym_ref ref)
{
	/* A call, and a distance from the thread pointer. */
	if (ref == CG_REF_CALL)
		return "call";

	if (ref == CG_REF_TLS_LE)
		return "tls_le";

	if (ref == CG_REF_TLS_IE)
		return "tls_ie";

	if (ref == CG_REF_TLS_GD)
		return "tls_gd";

	/* Any other symbol is named by its address. */
	return "pcrel";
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

		/* A slot of a table is named by its symbol too. */
		if (operand->u.mem.symbol != 0) {
			symbol = ir_symbol_at(module, operand->u.mem.symbol - 1);
			zc_buf_printf(out, " $%s %s", symbol->name, reference_name(operand->u.mem.ref));
		}

		zc_buf_printf(out, "%+ld", (long)operand->u.mem.disp);
		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		zc_buf_printf(out, "$%s%+ld %s", symbol->name, (long)operand->u.sym.addend, reference_name(operand->u.sym.ref));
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
	zc_diag_init(&fx->diag, "test_p32_isel", fx->log);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_ppc32, &fx->diag);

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

/* Lowers a function of the module made as the options say (position independent, or for a shared object) and compares its machine code with the expected lines. */
static void
expect_function_with(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines,
	int pic,
	int may_be_shared)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Reads the module, sets the options and lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		fx.module.pic = pic;
		fx.module.may_be_shared = may_be_shared;
		fixture_lower(&fx, function);
	}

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

/* Lowers a function of the module and compares its machine code with the expected lines. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	const char *const *expected_lines)
{
	expect_function_with(name, ir_lines, function, expected_lines, 0, 0);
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

/* Checks the immediates of the compare of a half against a constant: the signed form at the edge of 16 bits, the unsigned form at the edge, and a constant made in a register. */
static void
test_text_compare_constants(void)
{
	static const char *const signed_edge_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.slt.i64 v1, 0xffff80000000ffff",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const signed_edge_expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: CMPI v1.4, $-32768",
		"1: BC lt, b2",
		"1: BC gt, b3",
		"1: B b5",
		"2: LI v2.4, $1",
		"2: B b4",
		"3: LI v2.4, $0",
		"3: B b4",
		"4: MR %r3.4, v2.4",
		"4: BLR mask=1",
		"5: CMPLI v0.4, $65535",
		"5: BC lt, b2",
		"5: B b3",
		NULL
	};
	static const char *const unsigned_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.ult.i64 v1, 0x0000800000010000",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const unsigned_expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: CMPLI v1.4, $32768",
		"1: BC lt, b2",
		"1: BC gt, b3",
		"1: B b5",
		"2: LI v2.4, $1",
		"2: B b4",
		"3: LI v2.4, $0",
		"3: B b4",
		"4: MR %r3.4, v2.4",
		"4: BLR mask=1",
		"5: LIS v3.4, $1",
		"5: CMPL v0.4, v3.4",
		"5: BC lt, b2",
		"5: B b3",
		NULL
	};
	static const char *const register_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = icmp.sgt.i64 v1, 0x0000800000000000",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const register_expected[] = {
		"0: MR v1.4, %r3.4",
		"0: MR v0.4, %r4.4",
		"0: B b1",
		"1: LIS v3.4, $0",
		"1: ORI v3.4, v3.4, $32768",
		"1: CMP v1.4, v3.4",
		"1: BC gt, b2",
		"1: BC lt, b3",
		"1: B b5",
		"2: LI v2.4, $1",
		"2: B b4",
		"3: LI v2.4, $0",
		"3: B b4",
		"4: MR %r3.4, v2.4",
		"4: BLR mask=1",
		"5: CMPLI v0.4, $0",
		"5: BC gt, b2",
		"5: B b3",
		NULL
	};

	expect_function("compare signed edge", signed_edge_ir, "f", signed_edge_expected);
	expect_function("compare unsigned", unsigned_ir, "f", unsigned_expected);
	expect_function("compare in a register", register_ir, "f", register_expected);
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
		"  call.void $g(f64 v1) unprototyped",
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
		"1: FMR %f1.8, v0.8",
		"1: CR6_SET",
		"1: BL $g+0 call, {gpr=0 fpr=1}",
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

/* Checks a 64-bit load through the address of a symbol: the address is made once for the two words. */
static void
test_text_symbol_pair(void)
{
	static const char *const ir[] = {
		"declare object $g",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = load.i64 [$g+4] align 4",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: LIS v3.4, $g+0 pcrel",
		"1: ADDI v2.4, v3.4, $g+0 pcrel",
		"1: LOAD v1.4, [v2+4].4",
		"1: LOAD v0.4, [v2+8].4",
		"1: MR %r3.4, v1.4",
		"1: MR %r4.4, v0.4",
		"1: BLR mask=3",
		NULL
	};

	expect_function("symbol pair", ir, "f", expected);
}

/*
 * Checks the local-exec model: a thread-local symbol is the thread pointer r2 plus a constant, as the high half added to
 * r2 and then the low half, with the offset in the relocation of both halves; a symbol this module does not define is
 * made the same way, since the link is static; a load through the address has its own offset as its displacement.
 *
 * Values referenced: [PPC32ABI] thread-local storage (the @tprel@ha and @tprel@l halves of the offset from the thread pointer r2).
 */
static void
test_p32_tls_local_exec(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"declare object $e tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		"func $g global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		"func $h global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		"func $k global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $t+0 tls_le",
		"1: ADDI v0.4, v0.4, $t+0 tls_le",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $t+8 tls_le",
		"1: ADDI v0.4, v0.4, $t+8 tls_le",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_external[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $e+0 tls_le",
		"1: ADDI v0.4, v0.4, $e+0 tls_le",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_load[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $t+0 tls_le",
		"1: ADDI v0.4, v0.4, $t+0 tls_le",
		"1: LOAD v1.4, [v0+4].4",
		"1: MR %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function("tls local exec", ir, "f", expected);
	expect_function("tls local exec with an offset", ir, "g", expected_offset);
	expect_function("tls of another module", ir, "h", expected_external);
	expect_function("tls load", ir, "k", expected_load);
}

/*
 * Checks the initial-exec model: in position-independent code a symbol this module does not define has its offset from
 * the thread pointer read from its word of the table (a load based on r30, which the function makes first) and added to
 * r2 by an add that names the symbol; an offset is added after it; a symbol this module defines, and any symbol where
 * the code is not position independent, keeps the local-exec sequence.
 *
 * Values referenced: [PPC32ABI] thread-local storage (lwz of x@got@tprel(r30) and add of x@tls).
 */
static void
test_p32_tls_initial_exec(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"declare object $e tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		"func $g global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e+8",
		"  ret v1",
		"}",
		"func $h global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		"func $k global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: LOAD v1.4, [%r30 $e tls_ie+0].4",
		"1: ADD v0.4, v1.4, $e+0 tls_ie",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: LOAD v1.4, [%r30 $e tls_ie+0].4",
		"1: ADD v0.4, v1.4, $e+0 tls_ie",
		"1: ADDI v0.4, v0.4, $8",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_defined[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $t+0 tls_le",
		"1: ADDI v0.4, v0.4, $t+0 tls_le",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_load[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: LOAD v2.4, [%r30 $e tls_ie+0].4",
		"1: ADD v0.4, v2.4, $e+0 tls_ie",
		"1: LOAD v1.4, [v0+4].4",
		"1: MR %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_static[] = {
		"0: B b1",
		"1: ADDIS v0.4, %r2.4, $e+0 tls_le",
		"1: ADDI v0.4, v0.4, $e+0 tls_le",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};

	expect_function_with("tls initial exec", ir, "f", expected, 1, 0);
	expect_function_with("tls initial exec with an offset", ir, "g", expected_offset, 1, 0);
	expect_function_with("tls of this module in position-independent code", ir, "h", expected_defined, 1, 0);
	expect_function_with("tls initial exec load", ir, "k", expected_load, 1, 0);
	expect_function_with("tls of another module without position independence", ir, "f", expected_static, 0, 0);
}

/*
 * Checks the general-dynamic model: r3 is made from the symbol's pair of words of the table (an addi on r30, which the
 * function makes first), the call to __tls_get_addr names the symbol, and the address is moved out of r3 with the offset
 * added after it; it is the same for a symbol this module defines and one it does not.  The call is a call: the function
 * saves the link register.
 *
 * Values referenced: [PPC32ABI] thread-local storage (addi r3, r30, x@got@tlsgd and bl __tls_get_addr(x@tlsgd)@plt).
 */
static void
test_p32_tls_general_dynamic(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"declare object $e tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		"func $g global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e+8",
		"  ret v1",
		"}",
		"func $k global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  v2 = load.i32 [v1+4] align 4",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: ADDI %r3.4, %r30.4, $t+0 tls_gd",
		"1: BL $t+0 tls_gd, {gpr=1 fpr=0}",
		"1: MR v0.4, %r3.4",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: ADDI %r3.4, %r30.4, $e+0 tls_gd",
		"1: BL $e+0 tls_gd, {gpr=1 fpr=0}",
		"1: MR v0.4, %r3.4",
		"1: ADDI v0.4, v0.4, $8",
		"1: MR %r3.4, v0.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const expected_load[] = {
		"0: GOT_BASE %r30.4",
		"0: B b1",
		"1: ADDI %r3.4, %r30.4, $t+0 tls_gd",
		"1: BL $t+0 tls_gd, {gpr=1 fpr=0}",
		"1: MR v0.4, %r3.4",
		"1: LOAD v1.4, [v0+4].4",
		"1: MR %r3.4, v1.4",
		"1: BLR mask=1",
		NULL
	};

	struct fixture fx;

	expect_function_with("tls general dynamic", ir, "f", expected, 1, 1);
	expect_function_with("tls general dynamic of another module with an offset", ir, "g", expected_offset, 1, 1);
	expect_function_with("tls general dynamic load", ir, "k", expected_load, 1, 1);

	/* The function is marked as one that calls, as the call it makes is. */
	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.module.pic = 1;
		fx.module.may_be_shared = 1;
		fixture_lower(&fx, "f");
		if (fx.lowered)
			CHECK(fx.func.has_calls);
	}

	fixture_close(&fx);
}

/* Lowers a function of a module that may go into a shared object but is not position independent, and checks that the general-dynamic model is refused with a report that names it. */
static void
test_p32_tls_general_dynamic_refused(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	struct fixture fx;
	char line[512];
	int status;
	int found;

	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.module.may_be_shared = 1;
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		fx.lowered = 1;
		status = p32_cg_target_ops.lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, -1);

		/* The report names the model and what it needs. */
		fflush(fx.log);
		rewind(fx.log);
		found = 0;
		while (fgets(line, (int)sizeof(line), fx.log) != NULL) {
			if (strstr(line, "general-dynamic") != NULL && strstr(line, "position-independent") != NULL)
				found = 1;
		}

		CHECK(found);
	}

	fixture_close(&fx);
}

/* Lowers an address of the frame, which this target refuses with a report that names the builtin. */
static void
check_p32_address_refused(
	const char *const *ir,
	const char *message)
{
	struct fixture fx;
	char line[512];
	int status;
	int found;

	fixture_parse(&fx, ir);
	if (fx.parsed) {
		fx.ir = fixture_function(&fx, "f");
		cg_func_init(&fx.func, &fx.arena, "f");
		fx.lowered = 1;
		status = p32_cg_target_ops.lower_function(&fx.func, &fx.module, fx.ir, &fx.diag);
		CHECK_I64(status, -1);

		/* The report names the builtin. */
		fflush(fx.log);
		rewind(fx.log);
		found = 0;
		while (fgets(line, (int)sizeof(line), fx.log) != NULL) {
			if (strstr(line, message) != NULL)
				found = 1;
		}

		CHECK(found);
	}

	fixture_close(&fx);
}

/* Lowers a frame address and a return address, which this target refuses. */
static void
test_p32_frameaddr_refused(void)
{
	static const char *const frame_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = frameaddr",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const return_ir[] = {
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = retaddr",
		"  ret v1",
		"}",
		NULL
	};

	check_p32_address_refused(frame_ir, "__builtin_frame_address is not supported");
	check_p32_address_refused(return_ir, "__builtin_return_address is not supported");
}

/*
 * Compiles the module to assembly text and assembles it, and checks the relocations of the code in order: the types
 * are those of the local-exec sequence, each at the half-word of its instruction (the instruction's offset plus 2),
 * with the symbol and the addend of the access.
 *
 * Values referenced: [PPC32ABI] thread-local storage (R_PPC_TPREL16_HA and R_PPC_TPREL16_LO) and the numbers in the
 * relocation table of the ABI.
 */
static void
test_p32_tls_relocations(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		NULL
	};
	struct fixture fx;
	struct zc_buf text;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t text_index;
	int status;

	fixture_parse(&fx, ir);
	if (!fx.parsed) {
		fixture_close(&fx);
		return;
	}

	/* Writes the assembly text of the module and assembles it. */
	zc_buf_init(&text);
	zc_obj_init(&obj, &zc_target_ppc32);
	status = cg_compile(&fx.module, 0, &text, &fx.diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = as_assemble("case.s", (const char *)text.data, text.length, &zc_target_ppc32, &obj, &fx.diag);
		CHECK_I64(status, 0);
	}

	/* The two halves: the high half first, 4 bytes before the low half, both against the symbol with the offset as the addend. */
	if (status == 0) {
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		section = zc_obj_section_at(&obj, text_index);
		CHECK_U64(section->relocs.count, 2);
		if (section->relocs.count == 2) {
			reloc = (const struct zc_obj_reloc *)zc_vec_at((struct zc_vec *)&section->relocs, 0);
			symbol = zc_obj_symbol_at(&obj, reloc->symbol);
			CHECK_U64(reloc->type, ZC_R_PPC_TPREL16_HA);
			CHECK_STR(symbol->name, "t");
			CHECK_I64(reloc->addend, 8);
			CHECK_U64(reloc->offset, 2);

			reloc = (const struct zc_obj_reloc *)zc_vec_at((struct zc_vec *)&section->relocs, 1);
			symbol = zc_obj_symbol_at(&obj, reloc->symbol);
			CHECK_U64(reloc->type, ZC_R_PPC_TPREL16_LO);
			CHECK_STR(symbol->name, "t");
			CHECK_I64(reloc->addend, 8);
			CHECK_U64(reloc->offset, 6);
		}
	}

	zc_obj_free(&obj);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/*
 * Compiles the module made as the options say to assembly text, assembles it, and returns the relocations of the code
 * of the thread-local sequences (those of the types given) in order, as the type, the symbol's name and the offset of
 * the field.  Returns the number found.
 */
static unsigned
tls_relocations(
	const char *const *ir_lines,
	int may_be_shared,
	const uint32_t *types,
	unsigned type_count,
	uint32_t *found_types,
	char found_names[][16],
	uint32_t *found_offsets,
	unsigned limit)
{
	struct fixture fx;
	struct zc_buf text;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t text_index;
	unsigned found;
	unsigned index;
	unsigned number;
	int status;

	found = 0;
	fixture_parse(&fx, ir_lines);
	if (!fx.parsed) {
		fixture_close(&fx);
		return 0;
	}

	/* The code of a module that is position independent, with the shared-object choice the case asks for. */
	fx.module.pic = 1;
	fx.module.may_be_shared = may_be_shared;
	zc_buf_init(&text);
	zc_obj_init(&obj, &zc_target_ppc32);
	status = cg_compile(&fx.module, 0, &text, &fx.diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = as_assemble("case.s", (const char *)text.data, text.length, &zc_target_ppc32, &obj, &fx.diag);
		CHECK_I64(status, 0);
	}

	/* Keeps the relocations of the types asked for. */
	if (status == 0) {
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		section = zc_obj_section_at(&obj, text_index);
		for (index = 0;
		     index < section->relocs.count;
		     index++) {
			reloc = (const struct zc_obj_reloc *)zc_vec_at((struct zc_vec *)&section->relocs, index);
			for (number = 0;
			     number < type_count;
			     number++) {
				if (reloc->type != types[number] || found >= limit)
					continue;

				symbol = zc_obj_symbol_at(&obj, reloc->symbol);
				found_types[found] = reloc->type;
				found_offsets[found] = (uint32_t)reloc->offset;
				strncpy(found_names[found], symbol->name, 15);
				found_names[found][15] = '\0';
				found++;
			}
		}
	}

	zc_obj_free(&obj);
	zc_buf_free(&text);
	fixture_close(&fx);
	return found;
}

/*
 * Checks the relocations of the initial-exec and general-dynamic sequences in the object the assembler makes: the load
 * of the symbol's word of the table is GOT_TPREL16 at the half-word of its instruction (the instruction's offset plus
 * 2) followed by the add's TLS marker one word later; the addi of the pair of words is GOT_TLSGD16 at its half-word,
 * and the call has the TLSGD marker first and then the PLTREL24 call to __tls_get_addr, both at the call's offset.
 *
 * Values referenced: [PPC32ABI] thread-local storage and the numbers in the relocation table of the ABI
 * (R_PPC_GOT_TPREL16, R_PPC_TLS, R_PPC_GOT_TLSGD16, R_PPC_TLSGD, R_PPC_PLTREL24).
 */
static void
test_p32_tls_dynamic_relocations(void)
{
	static const char *const ir_ie[] = {
		"declare object $e tls",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const ir_gd[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i32 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	static const uint32_t types[5] = {
		ZC_R_PPC_GOT_TPREL16, ZC_R_PPC_TLS, ZC_R_PPC_GOT_TLSGD16, ZC_R_PPC_TLSGD, ZC_R_PPC_PLTREL24
	};
	uint32_t found_types[8];
	uint32_t found_offsets[8];
	char found_names[8][16];
	unsigned found;

	/* Initial-exec: the load and then the add, against the symbol. */
	found = tls_relocations(ir_ie, 0, types, 5, found_types, found_names, found_offsets, 8);
	CHECK_U64(found, 2);
	if (found == 2) {
		CHECK_U64(found_types[0], ZC_R_PPC_GOT_TPREL16);
		CHECK_STR(found_names[0], "e");
		CHECK_U64(found_types[1], ZC_R_PPC_TLS);
		CHECK_STR(found_names[1], "e");
		CHECK_U64(found_offsets[1], found_offsets[0] + 2U);
	}

	/* General-dynamic: the addi, then the marker, then the call to the function that finds the block. */
	found = tls_relocations(ir_gd, 1, types, 5, found_types, found_names, found_offsets, 8);
	CHECK_U64(found, 3);
	if (found == 3) {
		CHECK_U64(found_types[0], ZC_R_PPC_GOT_TLSGD16);
		CHECK_STR(found_names[0], "t");
		CHECK_U64(found_types[1], ZC_R_PPC_TLSGD);
		CHECK_STR(found_names[1], "t");
		CHECK_U64(found_offsets[1], found_offsets[0] + 2U);
		CHECK_U64(found_types[2], ZC_R_PPC_PLTREL24);
		CHECK_STR(found_names[2], "__tls_get_addr");
		CHECK_U64(found_offsets[2], found_offsets[1]);
	}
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

	static const char *const two_ir[] = {
		"agg A0 size 12 align 4",
		"declare func $g",
		"func $f global (i32 v1, i32 v2) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1, blk A0 v2)",
		"  ret",
		"}",
		NULL
	};
	static const char *const two_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: MR v1.4, %r4.4",
		"0: B b1",
		"1: LOAD v2.4, [v0+0].4",
		"1: STORE [s0+0].4, v2.4",
		"1: LOAD v3.4, [v0+4].4",
		"1: STORE [s0+4].4, v3.4",
		"1: LOAD v4.4, [v0+8].4",
		"1: STORE [s0+8].4, v4.4",
		"1: ADDI v5.4, [s0+0].4",
		"1: LOAD v6.4, [v1+0].4",
		"1: STORE [s1+0].4, v6.4",
		"1: LOAD v7.4, [v1+4].4",
		"1: STORE [s1+4].4, v7.4",
		"1: LOAD v8.4, [v1+8].4",
		"1: STORE [s1+8].4, v8.4",
		"1: ADDI v9.4, [s1+0].4",
		"1: MR %r3.4, v5.4",
		"1: MR %r4.4, v9.4",
		"1: BL $g+0 call, {gpr=2 fpr=0}",
		"1: BLR mask=0",
		NULL
	};
	static const char *const tiny_ir[] = {
		"agg A0 size 3 align 1",
		"func $f global (i32 v1) -> blk A0 {",
		"  slot s0 size 3 align 1 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const tiny_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: ADDI v1.4, [s0+0].4",
		"1: LOAD v2.4, [v1+0].1",
		"1: RLWINM v3.4, v2.4, $24, mb=0 me=31",
		"1: LOAD v4.4, [v1+1].1",
		"1: RLWINM v5.4, v4.4, $16, mb=0 me=31",
		"1: OR v6.4, v3.4, v5.4",
		"1: LOAD v7.4, [v1+2].1",
		"1: RLWINM v8.4, v7.4, $8, mb=0 me=31",
		"1: OR v9.4, v6.4, v8.4",
		"1: MR %r3.4, v9.4",
		"1: BLR mask=1",
		NULL
	};
	static const char *const constant_ir[] = {
		"func $f global () -> i64 {",
		"b0:",
		"  ret 0x100000002",
		"}",
		NULL
	};
	static const char *const constant_expected[] = {
		"0: B b1",
		"1: LI %r3.4, $1",
		"1: LI %r4.4, $2",
		"1: BLR mask=3",
		NULL
	};

	expect_function("two aggregate arguments", two_ir, "f", two_expected);
	expect_function("tiny result", tiny_ir, "f", tiny_expected);
	expect_function("returned constant", constant_ir, "f", constant_expected);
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
		"3: LOAD v10.4, [v1+8].4",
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
		"3: LOAD v13.4, [v3+8].4",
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
		"3: LOAD v10.4, [v1+8].4",
		"3: ADDI v11.4, v10.4, $32",
		"3: ADD v7.4, v11.4, v9.4",
		"3: ADDI v12.4, v8.4, $1",
		"3: STORE [v1+1].1, v12.4",
		"3: B b2",
		"4: LOAD v13.4, [v1+4].4",
		"4: ADDI v14.4, v13.4, $7",
		"4: RLWINM v15.4, v14.4, $0, mb=0 me=28",
		"4: MR v7.4, v15.4",
		"4: ADDI v16.4, v15.4, $8",
		"4: STORE [v1+4].4, v16.4",
		"4: B b2",
		NULL
	};

	static const char *const given_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = vaarg.i32 [v1]",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const given_expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: LOAD v3.4, [v0+0].1",
		"1: CMPLI v3.4, $8",
		"1: BC lt, b3",
		"1: B b4",
		"2: LOAD v1.4, [v2+0].4",
		"2: MR %r3.4, v1.4",
		"2: BLR mask=1",
		"3: RLWINM v4.4, v3.4, $2, mb=0 me=29",
		"3: LOAD v5.4, [v0+8].4",
		"3: ADD v2.4, v5.4, v4.4",
		"3: ADDI v6.4, v3.4, $1",
		"3: STORE [v0+0].1, v6.4",
		"3: B b2",
		"4: LOAD v7.4, [v0+4].4",
		"4: MR v2.4, v7.4",
		"4: ADDI v8.4, v7.4, $4",
		"4: STORE [v0+4].4, v8.4",
		"4: B b2",
		NULL
	};

	expect_function("vaarg word", word_ir, "f", word_expected);
	expect_function("vaarg pair", pair_ir, "f", pair_expected);
	expect_function("vaarg double", double_ir, "f", double_expected);
	expect_function("vaarg given list", given_ir, "f", given_expected);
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

/* Checks an unconditional branch between blocks, which the core makes and this lowering numbers. */
static void
test_text_branch(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  br b1",
		"b1:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MR v0.4, %r3.4",
		"0: B b1",
		"1: B b2",
		"2: MR %r3.4, v0.4",
		"2: BLR mask=1",
		NULL
	};

	expect_function("branch", ir, "f", expected);
}

/* The memory orders in the order of the standard's enumeration, as the IR text spells them. */
static const char *const order_names[6] = {
	"relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst"
};

/*
 * The barriers the 32-bit CPU puts around an access, by memory order: sync is its only barrier, because the bit
 * that makes a sync a lwsync is reserved in the 32-bit books.  NULL is no barrier, and "-" an order the access
 * cannot have.  The rows are the rules of the barrier table, not a copy of the code's own table.
 */
static const char *const load_before[6] = { NULL, NULL, NULL, "-", "-", "SYNC" };
static const char *const load_after[6] = { NULL, "SYNC", "SYNC", "-", "-", "SYNC" };
static const char *const store_before[6] = { NULL, "-", "-", "SYNC", "-", "SYNC" };
static const char *const update_before[6] = { NULL, NULL, NULL, "SYNC", "SYNC", "SYNC" };
static const char *const update_after[6] = { NULL, "ISYNC", "ISYNC", NULL, "ISYNC", "ISYNC" };
static const char *const fence_barrier[6] = { NULL, "SYNC", "SYNC", "SYNC", "SYNC", "SYNC" };

/* The expected lines of one case, built a line at a time. */
struct line_list {
	char text[40][96];
	const char *pointer[41];
	unsigned count;
};

/* Adds one line, formatted, to a list. */
static void
line_add(
	struct line_list *list,
	const char *format,
	...)
{
	va_list arguments;

	/* The list holds a fixed number of lines; more is a mistake of the test. */
	CHECK(list->count < 40);
	if (list->count >= 40)
		return;

	va_start(arguments, format);
	vsprintf(list->text[list->count], format, arguments);
	va_end(arguments);
	list->pointer[list->count] = list->text[list->count];
	list->count++;
	list->pointer[list->count] = NULL;
}

/* Adds the line of a barrier named by a table, or nothing for no barrier. */
static void
line_add_barrier(
	struct line_list *list,
	unsigned block,
	const char *name)
{
	if (name != NULL)
		line_add(list, "%u: %s", block, name);
}

/* Tells whether a machine function holds an instruction of the opcode. */
static int
function_has_opcode(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every instruction of every block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode == opcode)
				return 1;
		}
	}

	return 0;
}

/* Lowers one atomic function and compares its machine code with the expected lines; the text names the case. */
static void
expect_atomic(
	const char *name,
	const char *text,
	const struct line_list *expected)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf wanted;

	/* Reads the module, lowers the function and compares the printed code with the lines written by hand. */
	fixture_parse_text(&fx, text, strlen(text));
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		zc_buf_init(&actual);
		zc_buf_init(&wanted);
		print_function(&actual, &fx.module, &fx.func);
		join_lines(&wanted, expected->pointer);
		zc_buf_putc(&wanted, 0);
		compare_text(name, (const char *)actual.data, (const char *)wanted.data);
		zc_buf_free(&actual);
		zc_buf_free(&wanted);

		/* This CPU has no lwsync and no doubleword reservation, whatever the lines say. */
		CHECK(!function_has_opcode(&fx.func, PPC_LWSYNC));
		CHECK(!function_has_opcode(&fx.func, PPC_LDARX));
		CHECK(!function_has_opcode(&fx.func, PPC_STDCX));
	}

	fixture_close(&fx);
}

/* Checks the loads and the stores: one access of the size, with the barriers of the order. */
static void
test_p32_atomic_isel_access(void)
{
	static const char *const size_names[3] = { "i8", "i16", "i32" };
	static const char *const return_moves[3] = { "EXTSB", "EXTSH", "MR" };
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;
	unsigned size;
	unsigned bytes;

	/* A load of every size and every order it can have. */
	for (size = 0;
	     size < 3;
	     size++) {
		bytes = 1U << size;
		for (order = 0;
		     order < 6;
		     order++) {
			if (load_before[order] != NULL && load_before[order][0] == '-')
				continue;

			sprintf(text, "func $f global (i32 v1) -> %s {\nb0:\n  v2 = atomic.load.%s [v1] %s\n  ret v2\n}\n", size_names[size], size_names[size], order_names[order]);
			sprintf(name, "atomic load %s %s", size_names[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.4, %%r3.4");
			line_add(&expected, "0: B b1");
			line_add_barrier(&expected, 1, load_before[order]);
			line_add(&expected, "1: LOAD v1.4, [v0+0].%u", bytes);
			line_add_barrier(&expected, 1, load_after[order]);
			/* A narrow result is extended to a word in r3 by the calling convention. */
			line_add(&expected, "1: %s %%r3.4, v1.4", return_moves[size]);
			line_add(&expected, "1: BLR mask=1");
			expect_atomic(name, text, &expected);
		}
	}

	/* A store of every size and every order it can have. */
	for (size = 0;
	     size < 3;
	     size++) {
		bytes = 1U << size;
		for (order = 0;
		     order < 6;
		     order++) {
			if (store_before[order] != NULL && store_before[order][0] == '-')
				continue;

			sprintf(text, "func $f global (i32 v1, %s v2) -> void {\nb0:\n  atomic.store.%s [v1], v2 %s\n  ret\n}\n", size_names[size], size_names[size], order_names[order]);
			sprintf(name, "atomic store %s %s", size_names[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.4, %%r3.4");
			line_add(&expected, "0: MR v1.4, %%r4.4");
			line_add(&expected, "0: B b1");
			line_add_barrier(&expected, 1, store_before[order]);
			line_add(&expected, "1: STORE [v0+0].%u, v1.4", bytes);
			line_add(&expected, "1: BLR mask=0");
			expect_atomic(name, text, &expected);
		}
	}
}

/* Checks the read-modify-writes: the six operations in every order and every size, the operation and the width in the loop's operand. */
static void
test_p32_atomic_isel_update(void)
{
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	static const char *const size_names[3] = { "i8", "i16", "i32" };
	static const char *const return_moves[3] = { "EXTSB", "EXTSH", "MR" };
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned operation;
	unsigned order;
	unsigned size;

	/* Every size, every operation and every order. */
	for (size = 0;
	     size < 3;
	     size++) {
		for (operation = 0;
		     operation < 6;
		     operation++) {
			for (order = 0;
			     order < 6;
			     order++) {
				sprintf(text, "func $f global (i32 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 %s\n  ret v3\n}\n", size_names[size], size_names[size], operation_names[operation], size_names[size], order_names[order]);
				sprintf(name, "atomic %s %s %s", operation_names[operation], size_names[size], order_names[order]);

				/* The address and the operand go to r3 and r4; the loop's operand is the operation with the width above it; the old value is in r5. */
				expected.count = 0;
				line_add(&expected, "0: MR v0.4, %%r3.4");
				line_add(&expected, "0: MR v1.4, %%r4.4");
				line_add(&expected, "0: B b1");
				line_add(&expected, "1: MR %%r3.4, v0.4");
				line_add(&expected, "1: MR %%r4.4, v1.4");
				line_add_barrier(&expected, 1, update_before[order]);
				line_add(&expected, "1: ATOMIC_RMW_LOOP $%u", (1U << size) * 256 + operation);
				line_add_barrier(&expected, 1, update_after[order]);
				line_add(&expected, "1: MR v2.4, %%r5.4");
				line_add(&expected, "1: %s %%r3.4, v2.4", return_moves[size]);
				line_add(&expected, "1: BLR mask=1");
				expect_atomic(name, text, &expected);
			}
		}
	}
}

/* Checks the compare-and-exchange of every size: the expected value read into r4, the compare of the value found, and the failing path that writes it back. */
static void
test_p32_atomic_isel_cmpxchg(void)
{
	static const char *const size_names[3] = { "i8", "i16", "i32" };
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;
	unsigned size;
	unsigned bytes;

	for (size = 0;
	     size < 3;
	     size++) {
		bytes = 1U << size;
		for (order = 0;
		     order < 6;
		     order++) {
			sprintf(text, "func $f global (i32 v1, i32 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 %s relaxed\n  ret v4\n}\n", size_names[size], size_names[size], order_names[order]);
			sprintf(name, "cmpxchg %s %s", size_names[size], order_names[order]);
			expected.count = 0;
			line_add(&expected, "0: MR v0.4, %%r3.4");
			line_add(&expected, "0: MR v1.4, %%r4.4");
			line_add(&expected, "0: MR v2.4, %%r5.4");
			line_add(&expected, "0: B b1");
			line_add(&expected, "1: MR %%r3.4, v0.4");
			line_add(&expected, "1: LOAD %%r4.4, [v1+0].%u", bytes);
			line_add(&expected, "1: MR %%r5.4, v2.4");
			line_add_barrier(&expected, 1, update_before[order]);
			line_add(&expected, "1: CMPXCHG_LOOP $%u", bytes);
			line_add_barrier(&expected, 1, update_after[order]);
			line_add(&expected, "1: CMP %%r6.4, %%r4.4");
			line_add(&expected, "1: SETCC v3.4, eq");
			line_add(&expected, "1: MR v4.4, %%r6.4");
			line_add(&expected, "1: BC eq, b3");
			line_add(&expected, "1: B b2");
			line_add(&expected, "2: STORE [v1+0].%u, v4.4", bytes);
			line_add(&expected, "2: B b3");
			line_add(&expected, "3: MR %%r3.4, v3.4");
			line_add(&expected, "3: BLR mask=1");
			expect_atomic(name, text, &expected);
		}
	}
}

/* Checks the fences: sync for every order but relaxed, and nothing for a relaxed fence or a signal fence. */
static void
test_p32_atomic_isel_fence(void)
{
	char text[512];
	char name[64];
	struct line_list expected;
	unsigned order;

	for (order = 0;
	     order < 6;
	     order++) {
		sprintf(text, "func $f global () -> void {\nb0:\n  fence %s\n  ret\n}\n", order_names[order]);
		sprintf(name, "fence %s", order_names[order]);
		expected.count = 0;
		line_add(&expected, "0: B b1");
		line_add_barrier(&expected, 1, fence_barrier[order]);
		line_add(&expected, "1: BLR mask=0");
		expect_atomic(name, text, &expected);
	}

	/* A signal fence orders nothing between processors. */
	sprintf(text, "func $f global () -> void {\nb0:\n  fence.signal seq_cst\n  ret\n}\n");
	expected.count = 0;
	line_add(&expected, "0: B b1");
	line_add(&expected, "1: BLR mask=0");
	expect_atomic("fence signal", text, &expected);
}

/*
 * Writes the IR text of a function that keeps many values alive across an atomic update, so that the allocation has
 * to spill: the values are made from the parameter, the atomic add comes, and the values are summed afterwards.
 */
static void
make_spilling_text(
	struct zc_buf *text,
	unsigned live_count,
	const char *kind)
{
	unsigned number;

	/* The parameters, and the values that stay alive across the update. */
	zc_buf_puts(text, "func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n");
	for (number = 0;
	     number < live_count;
	     number++)
		zc_buf_printf(text, "  v%u = add.i32 v1, %u\n", 3 + number, 100 + number);

	/* The update: its result is added to the sum at the end as well. */
	if (strcmp(kind, "rmw") == 0) {
		zc_buf_printf(text, "  v%u = atomic.rmw.add.i32 [v1], v2 seq_cst\n", 3 + live_count);
	} else {
		zc_buf_printf(text, "  v%u = cmpxchg.i32 [v1], [v2], v2 seq_cst seq_cst\n", 3 + live_count);
	}

	/* The sum of everything. */
	zc_buf_printf(text, "  v%u = add.i32 v%u, v3\n", 4 + live_count, 3 + live_count);
	for (number = 1;
	     number < live_count;
	     number++)
		zc_buf_printf(text, "  v%u = add.i32 v%u, v%u\n", 4 + live_count + number, 3 + live_count + number, 3 + number);

	zc_buf_printf(text, "  ret v%u\n}\n", 3 + live_count + live_count);
}

/* Tells whether an instruction names a physical register in a list of registers (an implicit use, definition or clobber). */
static int
list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned number;

	/* A missing list names nothing. */
	if (list == NULL)
		return 0;

	for (number = 0;
	     list[number] != CG_REG_NONE;
	     number++) {
		if (list[number] == reg)
			return 1;
	}

	return 0;
}

/* Tells whether an allocated instruction reads a register: as an operand, as the base or index of a memory operand, or implicitly. */
static int
inst_reads(
	const struct cg_inst *inst,
	cg_reg reg)
{
	struct cg_operand_info info;
	unsigned position;

	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg == reg && (info.flags[position] & CG_USE) != 0)
			return 1;

		if (inst->op[position].kind == CG_OPD_MEM && (inst->op[position].u.mem.base == reg || inst->op[position].u.mem.index == reg))
			return 1;
	}

	return list_has(info.implicit_uses, reg);
}

/* Tells whether an allocated instruction writes a register: as an operand it defines, implicitly, or by destroying it. */
static int
inst_writes(
	const struct cg_inst *inst,
	cg_reg reg)
{
	struct cg_operand_info info;
	unsigned position;

	ppc_operand_info(inst, &info);
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg == reg && (info.flags[position] & CG_DEF) != 0)
			return 1;
	}

	if (list_has(info.implicit_defs, reg))
		return 1;

	return list_has(info.clobbers, reg);
}

/*
 * Checks that no value survives a reservation loop in a register the loop destroys.
 *
 * The registers the loop destroys are r6, r7 and r8 (r7 and r8 for the compare-and-exchange, whose r6 is the value
 * it found); a value alive across it that the allocator had put in one of them would be lost, and a read of them
 * after the loop that no instruction after it has written is such a value.
 */
static void
check_no_survivor(
	const struct cg_func *func,
	uint32_t block_number,
	uint32_t loop_number,
	const cg_reg *destroyed,
	const char *name)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	unsigned long failures_before;
	uint32_t inst_number;
	unsigned number;
	int written[3];

	block = cg_block_at(func, block_number);
	written[0] = 0;
	written[1] = 0;
	written[2] = 0;
	failures_before = check_failures;

	/* Walks what follows the loop in its block; every read of a destroyed register must come after a write of it. */
	for (inst_number = loop_number + 1;
	     inst_number < cg_inst_count(block);
	     inst_number++) {
		inst = cg_inst_at(block, inst_number);
		for (number = 0;
		     destroyed[number] != CG_REG_NONE;
		     number++) {
			if (!written[number] && inst_reads(inst, destroyed[number])) {
				printf("  in case %s: the instruction %u of the block reads a register the loop destroyed\n", name, (unsigned)inst_number);
				CHECK(0);
			}

			if (inst_writes(inst, destroyed[number]))
				written[number] = 1;
		}
	}

	CHECK(check_failures == failures_before);
}

/*
 * Checks the reservation loops of a function that has to spill: the allocation puts nothing that is alive across
 * a loop in a register the loop destroys, and the frame comes out valid.
 */
static void
test_p32_atomic_isel_spill(void)
{
	static const char *const kinds[2] = { "rmw", "cmpxchg" };
	static const unsigned opcodes[2] = { PPC_ATOMIC_RMW_LOOP, PPC_CMPXCHG_LOOP };
	static const cg_reg update_destroyed[] = { PPC_R6, PPC_R7, PPC_R8, CG_REG_NONE };
	static const cg_reg exchange_destroyed[] = { PPC_R7, PPC_R8, CG_REG_NONE };
	const cg_reg *const destroyed[2] = { update_destroyed, exchange_destroyed };
	struct fixture fx;
	struct zc_buf text;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	unsigned loops;
	unsigned spills;
	unsigned kind;
	int status;

	for (kind = 0;
	     kind < 2;
	     kind++) {
		zc_buf_init(&text);
		make_spilling_text(&text, 40, kinds[kind]);
		zc_buf_putc(&text, 0);
		fixture_parse_text(&fx, (const char *)text.data, strlen((const char *)text.data));
		zc_buf_free(&text);
		if (fx.parsed)
			fixture_lower(&fx, "f");

		if (!fx.lowered) {
			fixture_close(&fx);
			continue;
		}

		/* Assigns the registers with the spills, lays out the frame and verifies the result. */
		status = cg_allocate(&fx.func, &p32_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		if (status != 0) {
			show_log(fx.log);
			fixture_close(&fx);
			continue;
		}

		p32_cg_target_ops.finish_frame(&fx.func);
		status = cg_verify(&fx.func, &p32_cg_target_ops, 1, &fx.diag);
		CHECK_I64(status, 0);
		if (status != 0)
			show_log(fx.log);

		/* The allocation had to spill. */
		spills = 0;
		for (slot_number = 0;
		     slot_number < cg_slot_count(&fx.func);
		     slot_number++) {
			if (cg_slot_at(&fx.func, slot_number)->is_spill)
				spills++;
		}

		CHECK(spills > 0);

		/* Finds the loop; there is one, and nothing that survives it is in a register it destroys. */
		loops = 0;
		for (block_number = 0;
		     block_number < cg_block_count(&fx.func);
		     block_number++) {
			block = cg_block_at(&fx.func, block_number);
			for (inst_number = 0;
			     inst_number < cg_inst_count(block);
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				if (inst->opcode != opcodes[kind])
					continue;

				loops++;
				check_no_survivor(&fx.func, block_number, inst_number, destroyed[kind], kinds[kind]);
			}
		}

		CHECK_U64(loops, 1);

		fixture_close(&fx);
	}
}

/* Lowers the function f of an IR text in a child process and tells whether the child aborted on an internal error. */
static int
lowering_aborts(
	const char *text)
{
	struct fixture fx;
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		fixture_parse_text(&fx, text, strlen(text));
		if (fx.parsed)
			fixture_lower(&fx, "f");

		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	return 0;
}

/* Checks that a 64-bit atomic never reaches this CPU's lowering: it is a call by then, and a 64-bit value here is an internal error. */
static void
test_p32_atomic_isel_wide(void)
{
	static const char *const forms[5] = {
		"func $f global (i32 v1) -> i64 {\nb0:\n  v2 = atomic.load.i64 [v1] relaxed\n  ret v2\n}\n",
		"func $f global (i32 v1, i64 v2) -> void {\nb0:\n  atomic.store.i64 [v1], v2 relaxed\n  ret\n}\n",
		"func $f global (i32 v1, i64 v2) -> i64 {\nb0:\n  v3 = atomic.rmw.add.i64 [v1], v2 seq_cst\n  ret v3\n}\n",
		"func $f global (i32 v1, i32 v2, i64 v3) -> i32 {\nb0:\n  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst\n  ret v4\n}\n",
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = atomic.load.i32 [v1] relaxed\n  ret v2\n}\n"
	};
	unsigned number;

	/* The four 64-bit forms abort; the 32-bit load, the same shape, does not. */
	for (number = 0;
	     number < 4;
	     number++)
		CHECK_I64(lowering_aborts(forms[number]), 1);

	CHECK_I64(lowering_aborts(forms[4]), 0);
}

/* Checks the lowering of the atomics: accesses, read-modify-writes, compare-and-exchanges and fences. */
static void
test_p32_atomic_isel(void)
{
	test_p32_atomic_isel_access();
	test_p32_atomic_isel_update();
	test_p32_atomic_isel_cmpxchg();
	test_p32_atomic_isel_fence();
	test_p32_atomic_isel_spill();
	test_p32_atomic_isel_wide();
}

/*
 * A small machine that runs the MIR the lowering makes, written from the
 * descriptions of the instructions in the PowerPC books.  The registers are
 * 32 bits wide.  The carry bit of the exception register is kept apart, so
 * that an instruction in between that destroys it is seen; the result of an
 * add-extended or a subtract-extended depends on it.  The fields of an
 * instruction (a 16-bit immediate, a rotate count, a displacement) are
 * checked against the range its encoding has.
 */

/* The address of the first byte of the machine's memory, and its size. */
#define GUEST_BASE		0x20000U
#define GUEST_SIZE		0x20000U

/* The frame of the function (r1) and the frame of its caller, whose parameter area is 8 bytes above its start. */
#define FRAME_ADDRESS		0x2a000U
#define CALLER_ADDRESS		0x2a400U

/* Where the frame slots are: slot n is at SLOTS_ADDRESS + SLOT_SPACING * n. */
#define SLOTS_ADDRESS		0x2c000U
#define SLOT_SPACING		0x200U

/* The address of symbol n is SYMBOLS_ADDRESS + SYMBOL_SPACING * n, plus the offset of the operand. */
#define SYMBOLS_ADDRESS		0x30000U
#define SYMBOL_SPACING		0x1000U

/*
 * The thread-local block of the simulated thread, and the thread pointer r2, which is 0x7000 bytes past the start of
 * the block (variant I).  The variable of a symbol is at a distance from the start of the block that the symbol's
 * number gives.
 */
#define TLS_BLOCK_ADDRESS	0x3a000U
#define TLS_BIAS		0x7000U
#define THREAD_POINTER		(TLS_BLOCK_ADDRESS + TLS_BIAS)

/*
 * The global offset table of the simulated module, which r30 points to once the function has made it: the word of
 * symbol n (for the offset from the thread pointer) and its pair of words (the module number and the offset in the
 * block, for the general-dynamic call) are at GOT_ENTRIES + 8 * (n - 1) from the table's start.
 */
#define GOT_ADDRESS		0x3e000U
#define GOT_ENTRIES		0x100U

/* The most instructions one run may execute, and the most calls it may record. */
#define RUN_LIMIT		200000U
#define CALL_LIMIT		8U

/* What one call of a function outside the function under test saw. */
struct call_record {
	uint32_t gpr[8];
	uint64_t fpr[8];
	uint32_t stack[16];
	int cr6;
	uint32_t target;
	int named;
};

/* The state of one run. */
struct machine {
	uint32_t *regs;
	size_t reg_count;
	uint64_t *fregs;
	int lt;
	int gt;
	int eq;
	int ca;
	int cr6;
	uint8_t memory[GUEST_SIZE];
	const struct ir_module *module;
	const struct cg_func *func;
	struct call_record calls[CALL_LIMIT];
	unsigned call_count;
	uint32_t result_high;
	uint32_t result_low;
	uint64_t result_float;
	int interfere;			/* the next compare-and-exchange loop finds the object changed (by another thread) by 100 */
	char error[160];
};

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

/* Sign-extends the low 32 bits of a value. */
static int64_t
sx32(
	uint64_t value)
{
	uint32_t low;

	low = (uint32_t)(value & 0xffffffffU);
	if ((low & 0x80000000U) != 0)
		return (int64_t)low - ((int64_t)1 << 32);

	/* Succeeded: a non-negative value. */
	return (int64_t)low;
}

/* Reads a register. */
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

/* Writes a register. */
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

/* Returns the distance of the variable of a thread-local symbol from the start of the thread-local block. */
static uint32_t
tls_block_offset(
	uint32_t symbol)
{
	return 0x20U + 0x100U * (symbol - 1U);
}

/* Returns the distance from the start of the table of the word (or the pair of words) of a thread-local symbol. */
static uint32_t
got_offset(
	uint32_t symbol)
{
	return GOT_ENTRIES + 8U * (symbol - 1U);
}

/* Returns the address of a symbol operand, or for a thread-local reference the distance of the variable and the addend from the thread pointer. */
static uint32_t
symbol_address(
	const struct cg_operand *operand)
{
	if (operand->u.sym.ref == CG_REF_TLS_LE)
		return tls_block_offset((uint32_t)operand->u.sym.symbol) - TLS_BIAS + (uint32_t)operand->u.sym.addend;

	/* The general-dynamic addi names the pair of words of the table. */
	if (operand->u.sym.ref == CG_REF_TLS_GD)
		return got_offset((uint32_t)operand->u.sym.symbol);

	return SYMBOLS_ADDRESS + SYMBOL_SPACING * (uint32_t)(operand->u.sym.symbol - 1) + (uint32_t)operand->u.sym.addend;
}

/* Returns the effective address of a memory operand. */
static uint32_t
effective_address(
	const struct machine *m,
	const struct cg_operand *operand)
{
	uint32_t base;

	/* A frame slot has an address chosen at the start of the run; any other base is a register. */
	if (operand->u.mem.slot >= 0)
		base = SLOTS_ADDRESS + SLOT_SPACING * (uint32_t)operand->u.mem.slot;
	else
		base = reg_get(m, operand->u.mem.base);

	/* The slot of a symbol of the table is at the symbol's distance from the table's start, which the link makes. */
	if (operand->u.mem.symbol != 0)
		base += got_offset((uint32_t)operand->u.mem.symbol);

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

/* Returns the mask of the bits start to end, numbered from the most significant bit of 32 (wrapping when start is above end). */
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

/* Sets cr0 from a comparison of two values: signed or unsigned. */
static void
compare_values(
	struct machine *m,
	uint32_t left,
	uint32_t right,
	int is_signed)
{
	if (is_signed) {
		m->lt = sx32(left) < sx32(right);
		m->gt = sx32(left) > sx32(right);
	} else {
		m->lt = left < right;
		m->gt = left > right;
	}

	m->eq = left == right;
}

/* Tells whether the condition holds for cr0. */
static int
condition_holds(
	const struct machine *m,
	int64_t condition)
{
	switch (condition) {
	case PPC_CC_LT: return m->lt;
	case PPC_CC_GE: return !m->lt;
	case PPC_CC_GT: return m->gt;
	case PPC_CC_LE: return !m->gt;
	case PPC_CC_EQ: return m->eq;
	case PPC_CC_NE: return !m->eq;
	default: return 0;
	}
}

/* Checks that an immediate or a displacement of an instruction fits the field it is written in; returns 0, or -1 with the error set. */
static int
check_fields(
	struct machine *m,
	const struct cg_inst *inst)
{
	int64_t value;
	unsigned position;
	int is_signed16;
	int is_unsigned16;

	is_signed16 = 0;
	is_unsigned16 = 0;
	position = 2;
	switch (inst->opcode) {
	case PPC_LI:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_ADDI:
		if (inst->op[1].kind != CG_OPD_MEM && inst->op[2].kind == CG_OPD_IMM)
			is_signed16 = 1;
		break;

	case PPC_ADDIS:
		if (inst->op[2].kind == CG_OPD_IMM)
			is_signed16 = 1;
		break;

	case PPC_SUBFIC:
	case PPC_MULLI:
		is_signed16 = 1;
		break;

	case PPC_LIS:
		position = 1;
		if (inst->op[1].kind == CG_OPD_IMM)
			is_signed16 = 1;
		break;

	case PPC_CMPI:
		position = 1;
		is_signed16 = 1;
		break;

	case PPC_ORI:
	case PPC_ORIS:
	case PPC_XORI:
	case PPC_XORIS:
	case PPC_ANDI_DOT:
		is_unsigned16 = 1;
		break;

	case PPC_CMPLI:
		position = 1;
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
	if (inst->opcode == PPC_RLWINM || inst->opcode == PPC_RLWIMI) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 31 || (inst->op[3].u.imm >> 8) > 31 || (inst->op[3].u.imm & 255) > 31) {
			strcpy(m->error, "rotate field out of range");
			return -1;
		}
	}

	if (inst->opcode == PPC_SRAI) {
		if (inst->op[2].u.imm < 0 || inst->op[2].u.imm > 31) {
			strcpy(m->error, "srai count out of range");
			return -1;
		}
	}

	/* The displacement of a load or a store: 16 signed bits. */
	if (inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE) {
		position = inst->opcode == PPC_LOAD ? 1 : 0;
		value = inst->op[position].u.mem.disp;
		if (value < -32768 || value > 32767) {
			sprintf(m->error, "displacement %ld out of 16 signed bits", (long)value);
			return -1;
		}
	}

	/* Succeeded: every field fits. */
	return 0;
}

/* Records a call of a function outside the function under test (what the argument registers and the parameter area hold) and gives the registers its results. */
static void
record_call(
	struct machine *m,
	uint32_t target)
{
	struct call_record *record;
	unsigned number;

	if (m->call_count >= CALL_LIMIT) {
		strcpy(m->error, "too many calls");
		return;
	}

	record = &m->calls[m->call_count];
	m->call_count++;
	record->target = target;
	record->cr6 = m->cr6;
	for (number = 0;
	     number < 8;
	     number++) {
		record->gpr[number] = reg_get(m, PPC_R3 + number);
		record->fpr[number] = m->fregs[PPC_F1 + number];
	}

	for (number = 0;
	     number < 16;
	     number++)
		record->stack[number] = (uint32_t)guest_read(m, reg_get(m, PPC_R1) + 8 + 4 * number, 4);

	/* The call destroys the registers the convention leaves to the callee, so that a value kept in one of them is seen to be lost. */
	for (number = 0;
	     number < 8;
	     number++)
		reg_put(m, PPC_R3 + number, 0xdead0000U + number);

	reg_put(m, PPC_R11, 0xdead0011U);
	reg_put(m, PPC_R12, 0xdead0012U);
	reg_put(m, PPC_R0, 0xdead0000U);
	m->ca = 0;

	/* The results. */
	reg_put(m, PPC_R3, m->result_high);
	reg_put(m, PPC_R4, m->result_low);
	m->fregs[PPC_F1] = m->result_float;
}

/*
 * Executes a read-modify-write loop whole, as the one thread sees it: the word at the address in r3 is read, the
 * operation of the loop's operand is made with r4, the result is written back, and r5 holds the old value.  The
 * registers the loop destroys (r6, r7, r8 and cr0) are given values that no correct lowering reads afterwards.
 */
static int
execute_update_loop(
	struct machine *m,
	const struct cg_inst *inst)
{
	uint32_t address;
	uint32_t old_value;
	uint32_t operand;
	uint32_t new_value;
	unsigned operation;
	unsigned size;

	operation = (unsigned)(inst->op[0].u.imm & 255);
	size = (unsigned)(inst->op[0].u.imm >> 8);
	if (size != 1 && size != 2 && size != 4) {
		sprintf(m->error, "update loop of %u bytes on the 32-bit CPU", size);
		return -1;
	}

	address = reg_get(m, PPC_R3);
	operand = reg_get(m, PPC_R4);
	old_value = (uint32_t)guest_read(m, address, size);

	/* The six operations; the subtract is the old value less the operand. */
	switch (operation) {
	case IR_RMW_XCHG:
		new_value = operand;
		break;
	case IR_RMW_ADD:
		new_value = old_value + operand;
		break;
	case IR_RMW_SUB:
		new_value = old_value - operand;
		break;
	case IR_RMW_AND:
		new_value = old_value & operand;
		break;
	case IR_RMW_OR:
		new_value = old_value | operand;
		break;
	default:
		new_value = old_value ^ operand;
		break;
	}

	guest_write(m, address, size, new_value);
	reg_put(m, PPC_R5, old_value);
	reg_put(m, PPC_R6, 0xdead0006U);
	reg_put(m, PPC_R7, 0xdead0007U);
	reg_put(m, PPC_R8, 0xdead0008U);
	m->lt = 1;
	m->gt = 0;
	m->eq = 0;

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/*
 * Executes a compare-and-exchange loop whole: the word at the address in r3 is read into r6, and r5 is written to it
 * when it equals r4.  A test that sets interfere has another thread change the word first.
 */
static int
execute_exchange_loop(
	struct machine *m,
	const struct cg_inst *inst)
{
	uint32_t address;
	uint32_t found;
	uint32_t mask;
	unsigned size;

	size = (unsigned)inst->op[0].u.imm;
	if (size != 1 && size != 2 && size != 4) {
		sprintf(m->error, "exchange loop of %ld bytes on the 32-bit CPU", (long)inst->op[0].u.imm);
		return -1;
	}

	mask = 0xffffffffU;
	if (size != 4)
		mask = (1U << (8 * size)) - 1U;

	address = reg_get(m, PPC_R3);
	if (m->interfere) {
		guest_write(m, address, size, (guest_read(m, address, size) + 100U) & mask);
		m->interfere = 0;
	}

	found = (uint32_t)guest_read(m, address, size);
	if (found == (reg_get(m, PPC_R4) & mask))
		guest_write(m, address, size, reg_get(m, PPC_R5) & mask);

	reg_put(m, PPC_R6, found);
	reg_put(m, PPC_R7, 0xdead0007U);
	reg_put(m, PPC_R8, 0xdead0008U);
	m->lt = 1;
	m->gt = 1;
	m->eq = 0;

	/* Succeeded unless an access went wrong. */
	if (m->error[0] != '\0')
		return -1;

	return 0;
}

/* Executes one MIR instruction other than a control transfer: returns 0, or -1 with the error set. */
static int
execute_data(
	struct machine *m,
	const struct cg_inst *inst)
{
	uint32_t a;
	uint32_t b;
	uint32_t result;
	uint64_t sum;
	uint32_t count;
	const char *name;
	unsigned long length;
	unsigned long position;
	uint32_t destination;
	uint32_t pair;

	/* The fields of the instruction must fit the encoding. */
	if (check_fields(m, inst) != 0)
		return -1;

	/* Executes by the opcode. */
	switch (inst->opcode) {
	case PPC_LI:
		reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm);
		break;

	case PPC_LIS:
		if (inst->op[1].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, ((symbol_address(&inst->op[1]) + 0x8000U) >> 16) << 16);
		else
			reg_put(m, inst->op[0].u.reg, (uint32_t)inst->op[1].u.imm << 16);
		break;

	case PPC_ADDI:
		if (inst->op[1].kind == CG_OPD_MEM)
			reg_put(m, inst->op[0].u.reg, effective_address(m, &inst->op[1]));
		else if (inst->op[2].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint32_t)(((int32_t)(symbol_address(&inst->op[2]) & 0xffffU) ^ 0x8000) - 0x8000));
		else
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_ADDIS:
		if (inst->op[2].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + (((symbol_address(&inst->op[2]) + 0x8000U) >> 16) << 16));
		else
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + ((uint32_t)inst->op[2].u.imm << 16));
		break;

	case PPC_ADD:
		/* An add that names a thread-local symbol adds the thread pointer. */
		if (inst->op[2].kind == CG_OPD_SYM)
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + reg_get(m, PPC_R2));
		else
			reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) + opd_get(m, inst, 2));
		break;

	case PPC_GOT_BASE:
		reg_put(m, inst->op[0].u.reg, GOT_ADDRESS);
		break;

	case PPC_ADDC:
	case PPC_ADDE:
	case PPC_ADDZE:
		a = opd_get(m, inst, 1);
		b = 0;
		if (inst->opcode != PPC_ADDZE)
			b = opd_get(m, inst, 2);

		sum = (uint64_t)a + b;
		if (inst->opcode != PPC_ADDC)
			sum += (uint64_t)(m->ca ? 1 : 0);

		reg_put(m, inst->op[0].u.reg, (uint32_t)sum);
		m->ca = (int)(sum >> 32);
		break;

	case PPC_SUBF:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 2) - opd_get(m, inst, 1));
		break;

	case PPC_SUBFC:
	case PPC_SUBFE:
	case PPC_SUBFZE:
		/* The result is the complement of the first operand plus the second and the carry in (1 for subfc). */
		a = ~opd_get(m, inst, 1);
		b = 0;
		if (inst->opcode != PPC_SUBFZE)
			b = opd_get(m, inst, 2);

		sum = (uint64_t)a + b;
		if (inst->opcode == PPC_SUBFC)
			sum += 1;
		else
			sum += (uint64_t)(m->ca ? 1 : 0);

		reg_put(m, inst->op[0].u.reg, (uint32_t)sum);
		m->ca = (int)(sum >> 32);
		break;

	case PPC_SUBFIC:
		sum = (uint64_t)(~opd_get(m, inst, 1)) + (uint32_t)inst->op[2].u.imm + 1;
		reg_put(m, inst->op[0].u.reg, (uint32_t)sum);
		m->ca = (int)(sum >> 32);
		break;

	case PPC_NEG:
		reg_put(m, inst->op[0].u.reg, (uint32_t)0 - opd_get(m, inst, 1));
		break;

	case PPC_AND:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) & opd_get(m, inst, 2));
		break;

	case PPC_OR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | opd_get(m, inst, 2));
		break;

	case PPC_XOR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ opd_get(m, inst, 2));
		break;

	case PPC_NOR:
		reg_put(m, inst->op[0].u.reg, ~(opd_get(m, inst, 1) | opd_get(m, inst, 2)));
		break;

	case PPC_ANDI_DOT:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) & (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_ORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_ORIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) | ((uint32_t)inst->op[2].u.imm << 16));
		break;

	case PPC_XORI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ (uint32_t)inst->op[2].u.imm);
		break;

	case PPC_XORIS:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) ^ ((uint32_t)inst->op[2].u.imm << 16));
		break;

	case PPC_MULL:
	case PPC_MULLI:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1) * opd_get(m, inst, 2));
		break;

	case PPC_SL:
	case PPC_SR:
	case PPC_SRA:
		/* slw, srw, sraw: the count is the low 6 bits, and 32 or more shifts everything out. */
		a = opd_get(m, inst, 1);
		count = opd_get(m, inst, 2) & 0x3fU;
		if (inst->opcode == PPC_SL)
			result = count >= 32 ? 0 : (a << count);
		else if (inst->opcode == PPC_SR)
			result = count >= 32 ? 0 : (a >> count);
		else
			result = count >= 32 ? (uint32_t)(sx32(a) < 0 ? -1 : 0) : (uint32_t)(sx32(a) >> count);

		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_SRAI:
		a = opd_get(m, inst, 1);
		count = (uint32_t)inst->op[2].u.imm;
		reg_put(m, inst->op[0].u.reg, (uint32_t)(sx32(a) >> count));
		m->ca = (sx32(a) < 0 && count != 0 && (a & (((uint32_t)1 << count) - 1)) != 0) ? 1 : 0;
		break;

	case PPC_RLWINM:
		result = rotate32(opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & mask_bits((unsigned)(inst->op[3].u.imm >> 8), (unsigned)(inst->op[3].u.imm & 255));
		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_RLWIMI:
		b = mask_bits((unsigned)(inst->op[3].u.imm >> 8), (unsigned)(inst->op[3].u.imm & 255));
		result = (rotate32(opd_get(m, inst, 1), (unsigned)inst->op[2].u.imm) & b) | (reg_get(m, inst->op[0].u.reg) & ~b);
		reg_put(m, inst->op[0].u.reg, result);
		break;

	case PPC_EXTSB:
		reg_put(m, inst->op[0].u.reg, (uint32_t)(((int32_t)(opd_get(m, inst, 1) & 0xffU) ^ 0x80) - 0x80));
		break;

	case PPC_EXTSH:
		reg_put(m, inst->op[0].u.reg, (uint32_t)(((int32_t)(opd_get(m, inst, 1) & 0xffffU) ^ 0x8000) - 0x8000));
		break;

	case PPC_MR:
		reg_put(m, inst->op[0].u.reg, opd_get(m, inst, 1));
		break;

	case PPC_FMR:
		m->fregs[inst->op[0].u.reg] = m->fregs[inst->op[1].u.reg];
		break;

	case PPC_CMP:
		compare_values(m, opd_get(m, inst, 0), opd_get(m, inst, 1), 1);
		break;

	case PPC_CMPL:
		compare_values(m, opd_get(m, inst, 0), opd_get(m, inst, 1), 0);
		break;

	case PPC_CMPI:
		compare_values(m, opd_get(m, inst, 0), (uint32_t)inst->op[1].u.imm, 1);
		break;

	case PPC_CMPLI:
		compare_values(m, opd_get(m, inst, 0), (uint32_t)inst->op[1].u.imm, 0);
		break;

	case PPC_SETCC:
		reg_put(m, inst->op[0].u.reg, condition_holds(m, inst->op[2].u.imm) ? 1U : 0U);
		break;

	case PPC_LOAD:
		reg_put(m, inst->op[0].u.reg, (uint32_t)guest_read(m, effective_address(m, &inst->op[1]), inst->op[1].size));
		break;

	case PPC_STORE:
		guest_write(m, effective_address(m, &inst->op[0]), inst->op[0].size, opd_get(m, inst, 1));
		break;

	case PPC_LFD:
		m->fregs[inst->op[0].u.reg] = guest_read(m, effective_address(m, &inst->op[1]), 8);
		break;

	case PPC_STFD:
		guest_write(m, effective_address(m, &inst->op[0]), 8, m->fregs[inst->op[1].u.reg]);
		break;

	case PPC_LFS:
		/* The test keeps the four bytes of a single as they are; no arithmetic is done on them. */
		m->fregs[inst->op[0].u.reg] = guest_read(m, effective_address(m, &inst->op[1]), 4);
		break;

	case PPC_STFS:
		guest_write(m, effective_address(m, &inst->op[0]), 4, m->fregs[inst->op[1].u.reg]);
		break;

	case PPC_SYNC:
	case PPC_ISYNC:
		/* One thread: a barrier orders nothing that can be seen. */
		break;

	case PPC_LWSYNC:
		/* The 32-bit books have no lwsync: the bit that makes it is reserved. */
		strcpy(m->error, "lwsync on the 32-bit CPU");
		return -1;

	case PPC_ATOMIC_RMW_LOOP:
		return execute_update_loop(m, inst);

	case PPC_CMPXCHG_LOOP:
		return execute_exchange_loop(m, inst);

	case PPC_CR6_SET:
		m->cr6 = 1;
		break;

	case PPC_CR6_CLEAR:
		m->cr6 = 0;
		break;

	case PPC_MTCTR:
		reg_put(m, PPC_CTR, opd_get(m, inst, 0));
		break;

	case PPC_BCTRL:
		record_call(m, reg_get(m, PPC_CTR));
		break;

	case PPC_BL:
		/* The call that finds a thread-local block: r3 must hold the symbol's pair of words, which has the module and the offset in the block. */
		if (inst->op[0].u.sym.ref == CG_REF_TLS_GD) {
			pair = reg_get(m, PPC_R3);
			if (pair != GOT_ADDRESS + got_offset((uint32_t)inst->op[0].u.sym.symbol)) {
				strcpy(m->error, "the general-dynamic call is not given the symbol's pair of words");
				return -1;
			}

			if (guest_read(m, pair, 4) != 1U) {
				strcpy(m->error, "the pair of words is not of the executable's module");
				return -1;
			}

			reg_put(m, PPC_R3, TLS_BLOCK_ADDRESS + (uint32_t)guest_read(m, pair + 4U, 4));
			break;
		}

		/* The library functions the lowering may call, and any other function is recorded. */
		name = ir_symbol_at(m->module, inst->op[0].u.sym.symbol - 1)->name;
		if (strcmp(name, "memcpy") == 0) {
			destination = reg_get(m, PPC_R3);
			length = (unsigned long)reg_get(m, PPC_R5);
			for (position = 0;
			     position < length;
			     position++)
				guest_write(m, destination + (uint32_t)position, 1, guest_read(m, reg_get(m, PPC_R4) + (uint32_t)position, 1));
		} else if (strcmp(name, "memset") == 0) {
			destination = reg_get(m, PPC_R3);
			length = (unsigned long)reg_get(m, PPC_R5);
			for (position = 0;
			     position < length;
			     position++)
				guest_write(m, destination + (uint32_t)position, 1, reg_get(m, PPC_R4) & 0xffU);
		} else {
			record_call(m, inst->op[0].u.sym.symbol - 1);
		}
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
 * Runs a lowered function until it returns: 0 with the registers r3 and r4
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
			if (condition_holds(m, inst->op[1].u.imm)) {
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

/* The machine every run uses; it is large, so it is not on the stack. */
static struct machine the_machine;

/* The values every 64-bit operation is tried with: the edges of the halves, of the sign and of the carry. */
static const uint64_t edge_values[] = {
	0, 1, 2, 3, 31, 32, 63, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000,
	0x7fffffffU, 0x80000000U, 0xffffffffU, 0xfffffffeU,
	Q(1, 0), Q(1, 1), Q(1, 0xffffffffU), Q(2, 0x80000000U), Q(0x7fffffffU, 0xffffffffU),
	Q(0x80000000U, 0), Q(0x80000000U, 1), Q(0xffffffffU, 0), Q(0xffffffffU, 0xffffffffU),
	Q(0xfffffffeU, 0xffffffffU), Q(0x12345678U, 0x9abcdef0U), Q(0xfedcba98U, 0x76543210U),
	Q(0x7fffffffU, 0), Q(0x80000000U, 0xffffffffU), Q(0x00010000U, 0x0000ffffU)
};

#define EDGE_COUNT	(sizeof(edge_values) / sizeof(edge_values[0]))

/* The constants an operand of an operation is tried as. */
static const uint64_t immediate_values[] = {
	0, 1, 0xff, 0xffff, 0x10000, 0x7fffffffU, 0x80000000U, 0xffffffffU,
	Q(1, 0), Q(0x12345678U, 0x9abcdef0U), Q(0xffffffffU, 0xfffffffeU), Q(0x80000000U, 0),
	Q(0x8000, 0), Q(0xffff, 0xffff), Q(0xffff8000U, 0x8000), Q(0x7fff, 0xffffU)
};

#define IMMEDIATE_COUNT	(sizeof(immediate_values) / sizeof(immediate_values[0]))

/* Writes a 64-bit constant as an IR hexadecimal literal. */
static void
format_constant(
	char *text,
	uint64_t value)
{
	sprintf(text, "0x%lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
}

/* Writes a 64-bit value as hexadecimal text for a failure report. */
static void
format_hex(
	char *text,
	uint64_t value)
{
	sprintf(text, "0x%lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffU));
}

/* Starts a run: clears the machine, sets r1 and the frames, and gives the registers of the function their start. */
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
	m->module = &fx->module;
	m->func = &fx->func;

	/* The stack pointer, and at its start the back chain: the caller's stack pointer. */
	m->regs[PPC_R1] = FRAME_ADDRESS;
	guest_write(m, FRAME_ADDRESS, 4, CALLER_ADDRESS);

	/* The thread pointer is the machine's. */
	m->regs[PPC_R2] = THREAD_POINTER;
}

/* Sets the first argument registers of a run, and the words of the caller's parameter area. */
static void
machine_arguments(
	struct machine *m,
	const uint32_t *registers,
	unsigned register_count,
	const uint32_t *stack,
	unsigned stack_count)
{
	unsigned number;

	for (number = 0;
	     number < register_count;
	     number++)
		m->regs[PPC_R3 + number] = registers[number];

	for (number = 0;
	     number < stack_count;
	     number++)
		guest_write(m, CALLER_ADDRESS + 8 + 4 * number, 4, stack[number]);
}

/* Runs the lowered function of a fixture and reports a machine error; returns 0 when it returned. */
static int
machine_run(
	struct machine *m,
	const char *name)
{
	int status;

	status = run_function(m);
	if (status != 0)
		printf("  in case %s: machine error: %s\n", name, m->error);

	CHECK_I64(status, 0);
	return status;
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

/* Lowers the function f of IR text given as lines; returns 1 when it is ready to run. */
static int
prepare_lines(
	struct fixture *fx,
	const char *const *lines)
{
	fixture_parse(fx, lines);
	if (fx->parsed)
		fixture_lower(fx, "f");

	return fx->lowered;
}

/* Runs a function of two 64-bit parameters and returns its 64-bit result. */
static uint64_t
run_pair(
	struct fixture *fx,
	const char *name,
	uint64_t first,
	uint64_t second)
{
	struct machine *m;
	uint32_t registers[4];

	m = &the_machine;
	machine_start(m, fx);
	registers[0] = (uint32_t)(first >> 32);
	registers[1] = (uint32_t)first;
	registers[2] = (uint32_t)(second >> 32);
	registers[3] = (uint32_t)second;
	machine_arguments(m, registers, 4, NULL, 0);
	if (machine_run(m, name) != 0)
		return 0;

	/* Succeeded: r3 is the high word and r4 the low word. */
	return ((uint64_t)m->regs[PPC_R3] << 32) | m->regs[PPC_R4];
}

/* Checks a 64-bit result against the expected one, naming the case and the inputs. */
static void
check_pair(
	const char *name,
	uint64_t first,
	uint64_t second,
	uint64_t actual,
	uint64_t expected)
{
	char text[3][32];

	if (actual == expected) {
		CHECK(1);
		return;
	}

	format_hex(text[0], first);
	format_hex(text[1], second);
	format_hex(text[2], actual);
	printf("  in case %s on %s, %s: got %s, expected 0x%lx%08lx\n", name, text[0], text[1], text[2], (unsigned long)(expected >> 32), (unsigned long)(expected & 0xffffffffU));
	CHECK_U64(actual, expected);
}

/* Returns the result of a 64-bit operation computed by C. */
static uint64_t
apply_binary(
	const char *op,
	uint64_t a,
	uint64_t b)
{
	if (strcmp(op, "add") == 0)
		return a + b;

	if (strcmp(op, "sub") == 0)
		return a - b;

	if (strcmp(op, "and") == 0)
		return a & b;

	if (strcmp(op, "or") == 0)
		return a | b;

	/* Succeeded: the only other one is xor. */
	return a ^ b;
}

/* The operations of two operands of 64 bits. */
static const char *const binary_ops[] = { "add", "sub", "and", "or", "xor" };

/* Runs one binary function over every pair of edge values and compares with C. */
static void
run_binary_function(
	struct fixture *fx,
	const char *name,
	const char *op,
	int first_constant,
	uint64_t first_value,
	int second_constant,
	uint64_t second_value)
{
	unsigned a_number;
	unsigned b_number;
	uint64_t a;
	uint64_t b;
	uint64_t left;
	uint64_t right;

	for (a_number = 0;
	     a_number < EDGE_COUNT;
	     a_number++) {
		for (b_number = 0;
		     b_number < EDGE_COUNT;
		     b_number++) {
			a = edge_values[a_number];
			b = edge_values[b_number];
			left = first_constant ? first_value : a;
			right = second_constant ? second_value : b;
			check_pair(name, a, b, run_pair(fx, name, a, b), apply_binary(op, left, right));
		}
	}
}

/* Checks add, subtract, and, or and xor of 64-bit values: two registers, a constant either side, and the result in a register that is also an operand. */
static void
test_semantic_binary(void)
{
	char text[1024];
	char constant[40];
	char name[96];
	struct fixture fx;
	unsigned op_number;
	unsigned number;

	for (op_number = 0;
	     op_number < sizeof(binary_ops) / sizeof(binary_ops[0]);
	     op_number++) {
		/* Two registers. */
		sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = %s.i64 v1, v2\n  ret v3\n}\n", binary_ops[op_number]);
		sprintf(name, "%s registers", binary_ops[op_number]);
		if (prepare(&fx, text))
			run_binary_function(&fx, name, binary_ops[op_number], 0, 0, 0, 0);

		fixture_close(&fx);

		/* The result is also the first operand, and the second. */
		sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = copy.i64 v1\n  v3 = %s.i64 v3, v2\n  ret v3\n}\n", binary_ops[op_number]);
		sprintf(name, "%s alias first", binary_ops[op_number]);
		if (prepare(&fx, text))
			run_binary_function(&fx, name, binary_ops[op_number], 0, 0, 0, 0);

		fixture_close(&fx);
		sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = copy.i64 v2\n  v3 = %s.i64 v1, v3\n  ret v3\n}\n", binary_ops[op_number]);
		sprintf(name, "%s alias second", binary_ops[op_number]);
		if (prepare(&fx, text))
			run_binary_function(&fx, name, binary_ops[op_number], 0, 0, 0, 0);

		fixture_close(&fx);

		/* The same register twice. */
		sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = %s.i64 v1, v1\n  ret v3\n}\n", binary_ops[op_number]);
		sprintf(name, "%s same register", binary_ops[op_number]);
		if (prepare(&fx, text)) {
			for (number = 0;
			     number < EDGE_COUNT;
			     number++)
				check_pair(name, edge_values[number], 0, run_pair(&fx, name, edge_values[number], 0), apply_binary(binary_ops[op_number], edge_values[number], edge_values[number]));
		}

		fixture_close(&fx);

		/* A constant second, then a constant first. */
		for (number = 0;
		     number < IMMEDIATE_COUNT;
		     number++) {
			format_constant(constant, immediate_values[number]);
			sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = %s.i64 v1, %s\n  ret v3\n}\n", binary_ops[op_number], constant);
			sprintf(name, "%s register, %s", binary_ops[op_number], constant);
			if (prepare(&fx, text))
				run_binary_function(&fx, name, binary_ops[op_number], 0, 0, 1, immediate_values[number]);

			fixture_close(&fx);
			sprintf(text, "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = %s.i64 %s, v2\n  ret v3\n}\n", binary_ops[op_number], constant);
			sprintf(name, "%s %s, register", binary_ops[op_number], constant);
			if (prepare(&fx, text))
				run_binary_function(&fx, name, binary_ops[op_number], 1, immediate_values[number], 0, 0);

			fixture_close(&fx);
		}
	}
}

/* Checks negate and not of 64-bit values, with the result in the operand's own register too. */
static void
test_semantic_unary(void)
{
	static const char *const ops[2] = { "neg", "not" };
	char text[512];
	char name[64];
	struct fixture fx;
	unsigned op_number;
	unsigned number;
	unsigned form;
	uint64_t expected;

	for (op_number = 0;
	     op_number < 2;
	     op_number++) {
		for (form = 0;
		     form < 2;
		     form++) {
			if (form == 0)
				sprintf(text, "func $f global (i64 v1) -> i64 {\nb0:\n  v2 = %s.i64 v1\n  ret v2\n}\n", ops[op_number]);
			else
				sprintf(text, "func $f global (i64 v1) -> i64 {\nb0:\n  v2 = copy.i64 v1\n  v2 = %s.i64 v2\n  ret v2\n}\n", ops[op_number]);

			sprintf(name, "%s form %u", ops[op_number], form);
			if (prepare(&fx, text)) {
				for (number = 0;
				     number < EDGE_COUNT;
				     number++) {
					expected = op_number == 0 ? (uint64_t)0 - edge_values[number] : ~edge_values[number];
					check_pair(name, edge_values[number], 0, run_pair(&fx, name, edge_values[number], 0), expected);
				}
			}

			fixture_close(&fx);
		}
	}
}

/* Checks every constant shift of a 64-bit value, every count from 0 to 63, with the result in the operand's own register too. */
static void
test_semantic_shifts(void)
{
	static const char *const ops[3] = { "shl", "lshr", "ashr" };
	char text[512];
	char name[64];
	struct fixture fx;
	unsigned op_number;
	unsigned count;
	unsigned number;
	unsigned form;
	uint64_t value;
	uint64_t expected;

	for (op_number = 0;
	     op_number < 3;
	     op_number++) {
		for (count = 0;
		     count < 64;
		     count++) {
			for (form = 0;
			     form < 2;
			     form++) {
				if (form == 0)
					sprintf(text, "func $f global (i64 v1) -> i64 {\nb0:\n  v2 = %s.i64 v1, %u\n  ret v2\n}\n", ops[op_number], count);
				else
					sprintf(text, "func $f global (i64 v1) -> i64 {\nb0:\n  v2 = copy.i64 v1\n  v2 = %s.i64 v2, %u\n  ret v2\n}\n", ops[op_number], count);

				sprintf(name, "%s by %u form %u", ops[op_number], count, form);
				if (!prepare(&fx, text)) {
					fixture_close(&fx);
					continue;
				}

				for (number = 0;
				     number < EDGE_COUNT;
				     number++) {
					value = edge_values[number];
					if (op_number == 0)
						expected = value << count;
					else if (op_number == 1)
						expected = value >> count;
					else
						expected = (uint64_t)((int64_t)value >> count);

					check_pair(name, value, 0, run_pair(&fx, name, value, 0), expected);
				}

				fixture_close(&fx);
			}
		}
	}
}

/* The conditions of an integer comparison, in the order of enum ir_cond. */
static const char *const condition_texts[10] = {
	"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
};

/* Returns what C says a condition of an integer comparison gives. */
static int
apply_condition(
	unsigned condition,
	uint64_t a,
	uint64_t b)
{
	switch (condition) {
	case 0: return a == b;
	case 1: return a != b;
	case 2: return (int64_t)a < (int64_t)b;
	case 3: return (int64_t)a <= (int64_t)b;
	case 4: return (int64_t)a > (int64_t)b;
	case 5: return (int64_t)a >= (int64_t)b;
	case 6: return a < b;
	case 7: return a <= b;
	case 8: return a > b;
	default: return a >= b;
	}
}

/* Runs a comparison function over every pair of edge values. */
static void
run_compare_function(
	struct fixture *fx,
	const char *name,
	unsigned condition,
	int first_constant,
	uint64_t first_value,
	int second_constant,
	uint64_t second_value)
{
	unsigned a_number;
	unsigned b_number;
	uint64_t a;
	uint64_t b;
	uint64_t left;
	uint64_t right;
	struct machine *m;
	uint32_t registers[4];
	char texts[2][32];

	m = &the_machine;
	for (a_number = 0;
	     a_number < EDGE_COUNT;
	     a_number++) {
		for (b_number = 0;
		     b_number < EDGE_COUNT;
		     b_number++) {
			a = edge_values[a_number];
			b = edge_values[b_number];
			left = first_constant ? first_value : a;
			right = second_constant ? second_value : b;
			machine_start(m, fx);
			registers[0] = (uint32_t)(a >> 32);
			registers[1] = (uint32_t)a;
			registers[2] = (uint32_t)(b >> 32);
			registers[3] = (uint32_t)b;
			machine_arguments(m, registers, 4, NULL, 0);
			if (machine_run(m, name) != 0)
				return;

			if (m->regs[PPC_R3] != (uint32_t)apply_condition(condition, left, right)) {
				format_hex(texts[0], a);
				format_hex(texts[1], b);
				printf("  in case %s on %s, %s: got %lu\n", name, texts[0], texts[1], (unsigned long)m->regs[PPC_R3]);
			}

			CHECK_U64(m->regs[PPC_R3], (uint32_t)apply_condition(condition, left, right));
		}
	}
}

/* Checks every comparison of 64-bit values: as a value and as a branch, two registers or a constant either side. */
static void
test_semantic_compare(void)
{
	char text[1024];
	char constant[40];
	char name[96];
	struct fixture fx;
	unsigned condition;
	unsigned number;
	unsigned fused;
	unsigned form;
	const char *body;

	for (condition = 0;
	     condition < 10;
	     condition++) {
		for (fused = 0;
		     fused < 2;
		     fused++) {
			body = "  ret v3\n}\n";
			if (fused)
				body = "  cbr v3, b1, b2\nb1:\n  ret 1\nb2:\n  ret 0\n}\n";

			/* Two registers. */
			sprintf(text, "func $f global (i64 v1, i64 v2) -> i32 {\nb0:\n  v3 = icmp.%s.i64 v1, v2\n%s", condition_texts[condition], body);
			sprintf(name, "%s registers fused %u", condition_texts[condition], fused);
			if (prepare(&fx, text))
				run_compare_function(&fx, name, condition, 0, 0, 0, 0);

			fixture_close(&fx);

			/* The same register on both sides. */
			sprintf(text, "func $f global (i64 v1, i64 v2) -> i32 {\nb0:\n  v3 = icmp.%s.i64 v1, v1\n%s", condition_texts[condition], body);
			sprintf(name, "%s same register fused %u", condition_texts[condition], fused);
			if (prepare(&fx, text)) {
				for (number = 0;
				     number < EDGE_COUNT;
				     number++) {
					run_pair(&fx, name, edge_values[number], 0);
					CHECK_U64(the_machine.regs[PPC_R3], (uint32_t)apply_condition(condition, edge_values[number], edge_values[number]));
				}
			}

			fixture_close(&fx);

			/* A constant on one side. */
			for (number = 0;
			     number < IMMEDIATE_COUNT;
			     number++) {
				for (form = 0;
				     form < 2;
				     form++) {
					format_constant(constant, immediate_values[number]);
					if (form == 0)
						sprintf(text, "func $f global (i64 v1, i64 v2) -> i32 {\nb0:\n  v3 = icmp.%s.i64 v1, %s\n%s", condition_texts[condition], constant, body);
					else
						sprintf(text, "func $f global (i64 v1, i64 v2) -> i32 {\nb0:\n  v3 = icmp.%s.i64 %s, v2\n%s", condition_texts[condition], constant, body);

					sprintf(name, "%s %s form %u fused %u", condition_texts[condition], constant, form, fused);
					if (prepare(&fx, text)) {
						if (form == 0)
							run_compare_function(&fx, name, condition, 0, 0, 1, immediate_values[number]);
						else
							run_compare_function(&fx, name, condition, 1, immediate_values[number], 0, 0);
					}

					fixture_close(&fx);
				}
			}
		}
	}
}

/* Runs the function of a fixture with the first argument registers given, and returns r3 and r4 as one 64-bit value. */
static uint64_t
run_words(
	struct fixture *fx,
	const char *name,
	const uint32_t *registers,
	unsigned register_count)
{
	struct machine *m;

	m = &the_machine;
	machine_start(m, fx);
	machine_arguments(m, registers, register_count, NULL, 0);
	if (machine_run(m, name) != 0)
		return 0;

	/* Succeeded: r3 is the high word and r4 the low word. */
	return ((uint64_t)m->regs[PPC_R3] << 32) | m->regs[PPC_R4];
}

/* Checks the comparison of two constants of 64 bits: both are made in registers. */
static void
test_semantic_compare_constants(void)
{
	static const uint64_t values[] = { 0, 5, Q(1, 0), Q(0x80000000U, 0), Q(0xffffffffU, 0xffffffffU) };
	char text[256];
	char first[40];
	char second[40];
	char name[160];
	struct fixture fx;
	unsigned condition;
	unsigned a;
	unsigned b;
	uint32_t none[1];

	none[0] = 0;
	for (condition = 0;
	     condition < 10;
	     condition++) {
		for (a = 0;
		     a < sizeof(values) / sizeof(values[0]);
		     a++) {
			for (b = 0;
			     b < sizeof(values) / sizeof(values[0]);
			     b++) {
				format_constant(first, values[a]);
				format_constant(second, values[b]);
				sprintf(text, "func $f global () -> i32 {\nb0:\n  v1 = icmp.%s.i64 %s, %s\n  ret v1\n}\n", condition_texts[condition], first, second);
				sprintf(name, "compare constants %s %s %s", condition_texts[condition], first, second);
				if (prepare(&fx, text)) {
					run_words(&fx, name, none, 0);
					CHECK_U64(the_machine.regs[PPC_R3], (uint32_t)apply_condition(condition, values[a], values[b]));
				}

				fixture_close(&fx);
			}
		}
	}
}

/* Checks the extensions and the truncations between 64-bit values and narrower integers, with random bits above the narrow values. */
static void
test_semantic_convert(void)
{
	static const unsigned widths[3] = { 8, 16, 32 };
	char text[512];
	char name[64];
	struct fixture fx;
	unsigned width_number;
	unsigned width;
	unsigned op;
	unsigned number;
	uint64_t state;
	uint32_t registers[2];
	uint64_t value;
	uint64_t expected;
	uint64_t mask;
	uint64_t actual;

	state = Q(0x9e3779b9U, 0x7f4a7c15U);
	for (width_number = 0;
	     width_number < 3;
	     width_number++) {
		width = widths[width_number];
		mask = ((uint64_t)1 << width) - 1;

		/* An extension of a narrow register to 64 bits, signed and unsigned. */
		for (op = 0;
		     op < 2;
		     op++) {
			sprintf(text, "func $f global (i%u v1) -> i64 {\nb0:\n  v2 = %s.i64.i%u v1\n  ret v2\n}\n", width, op == 0 ? "sext" : "zext", width);
			sprintf(name, "%s from %u", op == 0 ? "sext" : "zext", width);
			if (prepare(&fx, text)) {
				for (number = 0;
				     number < 200;
				     number++) {
					registers[0] = (uint32_t)next_random(&state);
					value = registers[0] & mask;
					if (op == 0 && (value & ((uint64_t)1 << (width - 1))) != 0)
						expected = value | ~mask;
					else
						expected = value;

					actual = run_words(&fx, name, registers, 1);
					check_pair(name, registers[0], 0, actual, expected);
				}
			}

			fixture_close(&fx);
		}

		/* A truncation of 64 bits to a narrow value, which the return extends by the sign. */
		sprintf(text, "func $f global (i64 v1) -> i%u {\nb0:\n  v2 = trunc.i%u.i64 v1\n  ret v2\n}\n", width, width);
		sprintf(name, "trunc to %u", width);
		if (prepare(&fx, text)) {
			for (number = 0;
			     number < EDGE_COUNT;
			     number++) {
				registers[0] = (uint32_t)(edge_values[number] >> 32);
				registers[1] = (uint32_t)edge_values[number];
				actual = run_words(&fx, name, registers, 2) >> 32;
				value = edge_values[number] & mask;
				if (width < 32 && (value & ((uint64_t)1 << (width - 1))) != 0)
					value |= ~mask & 0xffffffffU;

				check_pair(name, edge_values[number], 0, actual, value);
			}
		}

		fixture_close(&fx);
	}
}

/* Checks the loads and stores of 64-bit values: the bytes in memory are the high word first, at offsets that need the 16-bit field and past it. */
static void
test_semantic_memory(void)
{
	static const int64_t offsets[] = { 0, 1, 3, 4, 7, 100, -8, 32760, -32768, 40000, -40000 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	uint32_t registers[3];
	uint32_t base;
	unsigned offset_number;
	unsigned number;
	uint64_t value;
	uint64_t stored;

	m = &the_machine;
	for (offset_number = 0;
	     offset_number < sizeof(offsets) / sizeof(offsets[0]);
	     offset_number++) {
		sprintf(text, "func $f global (i32 v1, i64 v2) -> i64 {\nb0:\n  store.i64 [v1%+ld], v2 align 1\n  v3 = load.i64 [v1%+ld] align 1\n  ret v3\n}\n", (long)offsets[offset_number], (long)offsets[offset_number]);
		sprintf(name, "memory offset %ld", (long)offsets[offset_number]);
		if (!prepare(&fx, text)) {
			fixture_close(&fx);
			continue;
		}

		base = offsets[offset_number] >= 0 ? 0x22000U : 0x2e000U;
		for (number = 0;
		     number < EDGE_COUNT;
		     number++) {
			value = edge_values[number];
			machine_start(m, &fx);
			registers[0] = base;
			registers[1] = (uint32_t)(value >> 32);
			registers[2] = (uint32_t)value;
			machine_arguments(m, registers, 1, NULL, 0);
			m->regs[PPC_R5] = registers[1];
			m->regs[PPC_R6] = registers[2];
			if (machine_run(m, name) != 0)
				continue;

			/* The memory holds the high word at the lower address. */
			stored = guest_read(m, base + (uint32_t)offsets[offset_number], 4) << 32;
			stored |= guest_read(m, base + (uint32_t)offsets[offset_number] + 4, 4);
			check_pair(name, value, 0, stored, value);
			check_pair(name, value, 0, ((uint64_t)m->regs[PPC_R3] << 32) | m->regs[PPC_R4], value);
		}

		fixture_close(&fx);
	}
}

/* Checks the constants: a constant, a copy of a constant and a returned constant. */
static void
test_semantic_constant(void)
{
	static const char *const forms[3] = {
		"func $f global () -> i64 {\nb0:\n  v1 = const.i64 %s\n  ret v1\n}\n",
		"func $f global () -> i64 {\nb0:\n  v1 = copy.i64 %s\n  ret v1\n}\n",
		"func $f global () -> i64 {\nb0:\n  ret %s\n}\n"
	};
	char text[256];
	char constant[40];
	char name[64];
	struct fixture fx;
	unsigned form;
	unsigned number;
	uint32_t none[1];

	none[0] = 0;
	for (form = 0;
	     form < 3;
	     form++) {
		for (number = 0;
		     number < EDGE_COUNT;
		     number++) {
			format_constant(constant, edge_values[number]);
			sprintf(text, forms[form], constant);
			sprintf(name, "constant form %u %s", form, constant);
			if (prepare(&fx, text))
				check_pair(name, 0, 0, run_words(&fx, name, none, 0), edge_values[number]);

			fixture_close(&fx);
		}
	}
}

/* Checks a switch on a 64-bit value: each case, the values between, and the default. */
static void
test_semantic_switch(void)
{
	static const uint64_t cases[] = { 0, 5, 0x7fffffffU, Q(1, 0), Q(0x80000000U, 0), Q(0xffffffffU, 0xffffffffU) };
	static const char text[] =
		"func $f global (i64 v1) -> i32 {\n"
		"b0:\n"
		"  switch.i64 v1 [0: b1, 5: b2, 0x7fffffff: b3, 0x100000000: b4, 0x8000000000000000: b5, 0xffffffffffffffff: b6] default b7\n"
		"b1:\n  ret 10\nb2:\n  ret 11\nb3:\n  ret 12\nb4:\n  ret 13\nb5:\n  ret 14\nb6:\n  ret 15\nb7:\n  ret 99\n}\n";
	struct fixture fx;
	unsigned number;
	unsigned other;
	uint64_t value;
	uint32_t expected;
	uint32_t registers[2];
	uint64_t actual;

	if (prepare(&fx, text)) {
		for (number = 0;
		     number < EDGE_COUNT + sizeof(cases) / sizeof(cases[0]);
		     number++) {
			value = number < EDGE_COUNT ? edge_values[number] : cases[number - EDGE_COUNT];
			expected = 99;
			for (other = 0;
			     other < sizeof(cases) / sizeof(cases[0]);
			     other++) {
				if (cases[other] == value)
					expected = 10 + other;
			}

			registers[0] = (uint32_t)(value >> 32);
			registers[1] = (uint32_t)value;
			actual = run_words(&fx, "switch", registers, 2);
			check_pair("switch", value, 0, actual >> 32, expected);
		}
	}

	fixture_close(&fx);
}

/* Checks the address of a symbol: lis and addi together make the address of the symbol plus the offset. */
static void
test_semantic_symbol(void)
{
	static const char text[] =
		"declare object $a\n"
		"declare object $g\n"
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $g+40000\n"
		"  ret v1\n"
		"}\n";
	struct fixture fx;
	uint32_t none[1];
	uint32_t symbol;

	none[0] = 0;
	if (prepare(&fx, text)) {
		symbol = ir_symbol_find(&fx.module, "g");
		check_pair("symbol", 0, 0, run_words(&fx, "symbol", none, 0) >> 32, SYMBOLS_ADDRESS + SYMBOL_SPACING * symbol + 40000);
	}

	fixture_close(&fx);
}

/*
 * Checks the address of a thread-local symbol: the thread pointer r2 plus the distance of the variable (the two
 * halves, with the high half adjusted for the sign of the low half, for offsets that are small, negative and past 16
 * bits) is the start of the thread-local block plus the variable's place in it and the offset, and a load through the
 * address reads the variable.  The thread pointer is not changed.
 */
static void
test_semantic_tls(void)
{
	static const int offsets[4] = { 0, 8, -12, 70000 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	uint32_t none[1];
	uint32_t symbol;
	uint32_t variable;
	unsigned trial;
	unsigned external;

	none[0] = 0;
	m = &the_machine;

	/* A symbol this module defines and one it does not, each with the offsets. */
	for (external = 0;
	     external < 2;
	     external++) {
		for (trial = 0;
		     trial < 4;
		     trial++) {
			sprintf(text,
				"object $t size 65536 align 8 global tls zero\n"
				"declare object $e tls\n"
				"func $f global () -> i32 {\n"
				"b0:\n"
				"  v1 = globaladdr $%s%+d\n"
				"  ret v1\n"
				"}\n",
				external ? "e" : "t",
				offsets[trial]);
			sprintf(name, "tls %s offset %d", external ? "external" : "defined", offsets[trial]);
			if (prepare(&fx, text)) {
				symbol = ir_symbol_find(&fx.module, external ? "e" : "t");
				check_pair(name, 0, 0, run_words(&fx, name, none, 0) >> 32, (uint32_t)(TLS_BLOCK_ADDRESS + tls_block_offset(symbol + 1) + (uint32_t)offsets[trial]));
				CHECK_U64(m->regs[PPC_R2], THREAD_POINTER);
			}

			fixture_close(&fx);
		}
	}

	/* A load through the address of the variable reads the variable. */
	sprintf(text,
		"object $t size 65536 align 8 global tls zero\n"
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = load.i32 [$t+4] align 4\n"
		"  ret v1\n"
		"}\n");
	if (prepare(&fx, text)) {
		symbol = ir_symbol_find(&fx.module, "t");
		variable = TLS_BLOCK_ADDRESS + tls_block_offset(symbol + 1);
		machine_start(m, &fx);
		guest_write(m, variable + 4U, 4, 0x600dcafeU);
		if (machine_run(m, "tls load") == 0)
			CHECK_U64(m->regs[PPC_R3], 0x600dcafeU);
	}

	fixture_close(&fx);
}

/*
 * Lowers the function f of IR text as a position-independent module, for a shared object or not; returns 1 when it is
 * ready to run.
 */
static int
prepare_dynamic(
	struct fixture *fx,
	const char *text,
	int may_be_shared)
{
	fixture_parse_text(fx, text, strlen(text));
	if (fx->parsed) {
		fx->module.pic = 1;
		fx->module.may_be_shared = may_be_shared;
		fixture_lower(fx, "f");
	}

	return fx->lowered;
}

/*
 * Checks the address of a thread-local symbol by the initial-exec and the general-dynamic models: the machine's table
 * holds, as the link would make it, the offset of the variable from the thread pointer in the symbol's word and the
 * module number and the offset in the block in its pair of words; the address r3 gets is the start of the thread-local
 * block plus the variable's place in it plus the offset (offsets that are small, negative and past 16 bits), r30 is the
 * table's start, and the thread pointer is not changed.  A load through the address reads the variable.
 */
static void
test_semantic_tls_dynamic(void)
{
	static const int offsets[4] = { 0, 8, -12, 70000 };
	char text[512];
	char name[96];
	struct fixture fx;
	struct machine *m;
	uint32_t none[1];
	uint32_t symbol;
	uint32_t variable;
	unsigned trial;
	unsigned external;
	unsigned shared;

	none[0] = 0;
	m = &the_machine;

	/* Each model, a symbol this module defines and one it does not, each with the offsets. */
	for (shared = 0;
	     shared < 2;
	     shared++) {
		for (external = 0;
		     external < 2;
		     external++) {
			/* Initial-exec is for the symbol of another module; the symbol of this one is local-exec in code that is not for a shared object. */
			if (!shared && !external)
				continue;

			for (trial = 0;
			     trial < 4;
			     trial++) {
				sprintf(text,
					"object $t size 65536 align 8 global tls zero\n"
					"declare object $e tls\n"
					"func $f global () -> i32 {\n"
					"b0:\n"
					"  v1 = globaladdr $%s%+d\n"
					"  ret v1\n"
					"}\n",
					external ? "e" : "t",
					offsets[trial]);
				sprintf(name, "tls %s %s offset %d", shared ? "general dynamic" : "initial exec", external ? "external" : "defined", offsets[trial]);
				if (prepare_dynamic(&fx, text, (int)shared)) {
					symbol = ir_symbol_find(&fx.module, external ? "e" : "t");
					machine_start(m, &fx);
					if (shared) {
						guest_write(m, GOT_ADDRESS + got_offset(symbol + 1), 4, 1);
						guest_write(m, GOT_ADDRESS + got_offset(symbol + 1) + 4U, 4, tls_block_offset(symbol + 1));
					} else {
						guest_write(m, GOT_ADDRESS + got_offset(symbol + 1), 4, tls_block_offset(symbol + 1) - TLS_BIAS);
					}

					machine_arguments(m, none, 0, NULL, 0);
					if (machine_run(m, name) == 0) {
						CHECK_U64(m->regs[PPC_R3], (uint32_t)(TLS_BLOCK_ADDRESS + tls_block_offset(symbol + 1) + (uint32_t)offsets[trial]));
						CHECK_U64(m->regs[PPC_R2], THREAD_POINTER);
						CHECK_U64(m->regs[PPC_R30], GOT_ADDRESS);
					}
				}

				fixture_close(&fx);
			}
		}
	}

	/* A load through the address of the variable reads the variable. */
	for (shared = 0;
	     shared < 2;
	     shared++) {
		sprintf(text,
			"declare object $e tls\n"
			"func $f global () -> i32 {\n"
			"b0:\n"
			"  v1 = load.i32 [$e+4] align 4\n"
			"  ret v1\n"
			"}\n");
		sprintf(name, "tls %s load", shared ? "general dynamic" : "initial exec");
		if (prepare_dynamic(&fx, text, (int)shared)) {
			symbol = ir_symbol_find(&fx.module, "e");
			variable = TLS_BLOCK_ADDRESS + tls_block_offset(symbol + 1);
			machine_start(m, &fx);
			if (shared) {
				guest_write(m, GOT_ADDRESS + got_offset(symbol + 1), 4, 1);
				guest_write(m, GOT_ADDRESS + got_offset(symbol + 1) + 4U, 4, tls_block_offset(symbol + 1));
			} else {
				guest_write(m, GOT_ADDRESS + got_offset(symbol + 1), 4, tls_block_offset(symbol + 1) - TLS_BIAS);
			}

			guest_write(m, variable + 4U, 4, 0x600dcafeU);
			if (machine_run(m, name) == 0)
				CHECK_U64(m->regs[PPC_R3], 0x600dcafeU);
		}

		fixture_close(&fx);
	}
}

/* Checks the argument registers of a call and the result: an odd-even pair, a gap that holds 0, and a 64-bit result in r3 and r4. */
static void
test_semantic_call(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (i32 v1, i64 v2, i32 v3, i64 v4) -> i64 {\n"
		"b0:\n"
		"  v5 = call.i64 $g(i32 v1, i64 v2, i32 v3, i64 v4)\n"
		"  ret v5\n"
		"}\n";
	struct fixture fx;
	struct machine *m;
	uint32_t registers[8];
	const struct call_record *record;

	if (!prepare(&fx, text)) {
		fixture_close(&fx);
		return;
	}

	m = &the_machine;
	machine_start(m, &fx);
	registers[0] = 0x11111111U;
	registers[1] = 0xdeadbeefU;
	registers[2] = 0x22222222U;
	registers[3] = 0x33333333U;
	registers[4] = 0x44444444U;
	registers[5] = 0xdeadbeefU;
	registers[6] = 0x55555555U;
	registers[7] = 0x66666666U;
	machine_arguments(m, registers, 8, NULL, 0);
	m->result_high = 0xabcdef01U;
	m->result_low = 0x23456789U;
	if (machine_run(m, "call") == 0) {
		CHECK_U64(m->call_count, 1);
		record = &m->calls[0];

		/* The words are where the convention puts them, and the gaps (r4 and r8) are zero. */
		CHECK_U64(record->gpr[0], 0x11111111U);
		CHECK_U64(record->gpr[1], 0);
		CHECK_U64(record->gpr[2], 0x22222222U);
		CHECK_U64(record->gpr[3], 0x33333333U);
		CHECK_U64(record->gpr[4], 0x44444444U);
		CHECK_U64(record->gpr[5], 0);
		CHECK_U64(record->gpr[6], 0x55555555U);
		CHECK_U64(record->gpr[7], 0x66666666U);

		/* The result comes back as it was. */
		CHECK_U64(m->regs[PPC_R3], 0xabcdef01U);
		CHECK_U64(m->regs[PPC_R4], 0x23456789U);
	}

	fixture_close(&fx);
}

/* Checks the stack: parameters read through the back chain and arguments stored in the parameter area, in the order the convention places them. */
static void
test_semantic_stack(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, i32 v9, i64 v10) -> void {\n"
		"b0:\n"
		"  call.void $g(i32 v9, i64 v10, i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7)\n"
		"  ret\n"
		"}\n";
	struct fixture fx;
	struct machine *m;
	uint32_t registers[8];
	uint32_t stack[4];
	const struct call_record *record;
	unsigned number;

	if (!prepare(&fx, text)) {
		fixture_close(&fx);
		return;
	}

	m = &the_machine;
	machine_start(m, &fx);
	for (number = 0;
	     number < 8;
	     number++)
		registers[number] = 0x1000U + number;

	/* v9 at the start of the parameter area, then v10 aligned to 8. */
	stack[0] = 0x2009U;
	stack[1] = 0xdeadbeefU;
	stack[2] = 0x30000001U;
	stack[3] = 0x30000002U;
	machine_arguments(m, registers, 8, stack, 4);
	if (machine_run(m, "stack") == 0) {
		CHECK_U64(m->call_count, 1);
		record = &m->calls[0];
		CHECK_U64(record->gpr[0], 0x2009U);
		CHECK_U64(record->gpr[1], 0);
		CHECK_U64(record->gpr[2], 0x30000001U);
		CHECK_U64(record->gpr[3], 0x30000002U);
		CHECK_U64(record->gpr[4], 0x1000U);
		CHECK_U64(record->gpr[5], 0x1001U);
		CHECK_U64(record->gpr[6], 0x1002U);
		CHECK_U64(record->gpr[7], 0x1003U);
		CHECK_U64(record->stack[0], 0x1004U);
		CHECK_U64(record->stack[1], 0x1005U);
		CHECK_U64(record->stack[2], 0x1006U);
	}

	fixture_close(&fx);
}

/* Checks a very long argument list: a parameter and an argument whose place is past the reach of a 16-bit displacement. */
static void
test_semantic_long_list(void)
{
	enum { COUNT = 8200 };
	char *text;
	char piece[64];
	struct fixture fx;
	struct machine *m;
	uint32_t *stack;
	unsigned number;
	uint32_t registers[1];

	m = &the_machine;
	text = malloc((size_t)COUNT * 40 + 256);
	stack = malloc(sizeof(uint32_t) * COUNT);

	/* The last parameter is read from 32772(r1 of the caller). */
	strcpy(text, "func $f global (");
	for (number = 1;
	     number <= COUNT;
	     number++) {
		sprintf(piece, "%si32 v%u", number == 1 ? "" : ", ", number);
		strcat(text, piece);
	}

	sprintf(piece, ") -> i32 {\nb0:\n  ret v%u\n}\n", (unsigned)COUNT);
	strcat(text, piece);
	if (prepare(&fx, text)) {
		machine_start(m, &fx);
		for (number = 0;
		     number < COUNT - 8;
		     number++)
			stack[number] = 0x50000000U + number;

		machine_arguments(m, NULL, 0, stack, COUNT - 8);
		if (machine_run(m, "long parameter list") == 0)
			CHECK_U64(m->regs[PPC_R3], 0x50000000U + COUNT - 9);
	}

	fixture_close(&fx);

	/* The last argument of a call is stored at 32772(r1). */
	strcpy(text, "declare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.void $g(");
	for (number = 1;
	     number <= COUNT;
	     number++) {
		sprintf(piece, "%si32 %u", number == 1 ? "" : ", ", 1000 + number);
		strcat(text, piece);
	}

	strcat(text, ")\n  ret\n}\n");
	if (prepare(&fx, text)) {
		machine_start(m, &fx);
		registers[0] = 1;
		machine_arguments(m, registers, 1, NULL, 0);
		if (machine_run(m, "long argument list") == 0) {
			for (number = 0;
			     number < COUNT - 8;
			     number++)
				CHECK_U64(guest_read(m, FRAME_ADDRESS + 8 + 4 * number, 4), 1000 + 9 + number);
		}
	}

	fixture_close(&fx);
	free(text);
	free(stack);
}

/* Checks the floating values past f8: parameters read from the stack, arguments stored there, a float on the stack in 4 bytes, and the result in f1. */
static void
test_semantic_float_stack(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f32 v10, f32 v11) -> f64 {\n"
		"b0:\n"
		"  call.void $g(f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f32 v10, f32 v11)\n"
		"  ret v9\n"
		"}\n";
	struct fixture fx;
	struct machine *m;
	uint32_t stack[4];
	unsigned number;

	if (!prepare(&fx, text)) {
		fixture_close(&fx);
		return;
	}

	m = &the_machine;
	machine_start(m, &fx);
	for (number = 0;
	     number < 8;
	     number++)
		m->fregs[PPC_F1 + number] = Q(0x3ff00000U + number, 0x01010101U * number);

	stack[0] = 0x40240000U;
	stack[1] = 0x12345678U;
	stack[2] = 0x41200000U;
	stack[3] = 0x42280000U;
	machine_arguments(m, NULL, 0, stack, 4);
	if (machine_run(m, "float stack") == 0) {
		CHECK_U64(m->call_count, 1);
		for (number = 0;
		     number < 8;
		     number++)
			CHECK_U64(m->calls[0].fpr[number], Q(0x3ff00000U + number, 0x01010101U * number));

		CHECK_U64(m->calls[0].stack[0], 0x40240000U);
		CHECK_U64(m->calls[0].stack[1], 0x12345678U);
		CHECK_U64(m->calls[0].stack[2], 0x41200000U);
		CHECK_U64(m->calls[0].stack[3], 0x42280000U);
		CHECK_U64(m->fregs[PPC_F1], Q(0x40240000U, 0x12345678U));
	}

	fixture_close(&fx);
}

/* Checks cr6: set when a floating register carries an argument of a variable argument call, cleared when none does, and the floating argument itself. */
static void
test_semantic_call_variadic(void)
{
	static const char with_float[] =
		"declare func $g\n"
		"func $f global (i32 v1, f64 v2) -> void {\n"
		"b0:\n"
		"  call.void $g(i32 v1, f64 v2) fixed 1 variadic\n"
		"  ret\n"
		"}\n";
	static const char without_float[] =
		"declare func $g\n"
		"func $f global (i32 v1) -> void {\n"
		"b0:\n"
		"  call.void $g(i32 v1) fixed 1 variadic\n"
		"  ret\n"
		"}\n";
	struct fixture fx;
	struct machine *m;
	uint32_t registers[1];

	m = &the_machine;
	registers[0] = 77;
	if (prepare(&fx, with_float)) {
		machine_start(m, &fx);
		machine_arguments(m, registers, 1, NULL, 0);
		m->fregs[PPC_F1] = Q(0x40091eb8U, 0x51eb851fU);
		m->cr6 = 0;
		if (machine_run(m, "variadic with float") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].cr6, 1);
			CHECK_U64(m->calls[0].gpr[0], 77);
			CHECK_U64(m->calls[0].fpr[0], Q(0x40091eb8U, 0x51eb851fU));
		}
	}

	fixture_close(&fx);
	if (prepare(&fx, without_float)) {
		machine_start(m, &fx);
		machine_arguments(m, registers, 1, NULL, 0);
		m->cr6 = 1;
		if (machine_run(m, "variadic without float") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].cr6, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks that a narrow argument is widened by the signedness of its C type, and that a call through a pointer reaches the pointer. */
static void
test_semantic_call_widening(void)
{
	static const char text[] =
		"declare func $g\n"
		"func $f global (i8 v1, i16 v2, i8 v3, i16 v4) -> void {\n"
		"b0:\n"
		"  call.void $g(i8 v1, i16 v2, i8 v3, i16 v4)\n"
		"  ret\n"
		"}\n";
	static const char indirect[] =
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 v1(i32 v1)\n"
		"  ret v2\n"
		"}\n";
	struct fixture fx;
	struct machine *m;
	struct ir_inst *call;
	uint32_t registers[4];
	uint64_t state;
	unsigned number;

	state = Q(0x1234567U, 0x89abcdefU);
	m = &the_machine;
	fixture_parse_text(&fx, text, strlen(text));
	if (fx.parsed) {
		/* The parser leaves the signedness unset, so the test sets it before the lowering: signed, signed, unsigned, unsigned. */
		fx.ir = fixture_function(&fx, "f");
		call = (struct ir_inst *)ir_inst_at(ir_block_at(fx.ir, 0), 0);
		call->call->args[0].ext = IR_EXT_SIGN;
		call->call->args[1].ext = IR_EXT_SIGN;
		call->call->args[2].ext = IR_EXT_ZERO;
		call->call->args[3].ext = IR_EXT_ZERO;
		fixture_lower(&fx, "f");
		for (number = 0;
		     fx.lowered && number < 100;
		     number++) {
			registers[0] = (uint32_t)next_random(&state);
			registers[1] = (uint32_t)next_random(&state);
			registers[2] = (uint32_t)next_random(&state);
			registers[3] = (uint32_t)next_random(&state);
			machine_start(m, &fx);
			machine_arguments(m, registers, 4, NULL, 0);
			if (machine_run(m, "widening") != 0)
				break;

			CHECK_U64(m->calls[0].gpr[0], (uint32_t)(((int32_t)(registers[0] & 0xffU) ^ 0x80) - 0x80));
			CHECK_U64(m->calls[0].gpr[1], (uint32_t)(((int32_t)(registers[1] & 0xffffU) ^ 0x8000) - 0x8000));
			CHECK_U64(m->calls[0].gpr[2], registers[2] & 0xffU);
			CHECK_U64(m->calls[0].gpr[3], registers[3] & 0xffffU);
		}
	}

	fixture_close(&fx);
	if (prepare(&fx, indirect)) {
		registers[0] = 0x12345670U;
		machine_start(m, &fx);
		machine_arguments(m, registers, 1, NULL, 0);
		m->result_high = 5;
		if (machine_run(m, "indirect") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].target, 0x12345670U);
			CHECK_U64(m->calls[0].gpr[0], 0x12345670U);
			CHECK_U64(m->regs[PPC_R3], 5);
		}
	}

	fixture_close(&fx);
}

/*
 * Checks the fetch of variable arguments: a word, a 64-bit value in an odd-even
 * pair, the overflow area after the registers (a 64-bit value aligned to 8),
 * and a double from the floating registers and then the overflow area.
 */
static void
test_semantic_vaarg(void)
{
	static const char *const mixed[] = {
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  v4 = vaarg.i64 [v2]",
		"  v5 = vaarg.i32 [v2]",
		"  v6 = vaarg.i64 [v2]",
		"  v7 = vaarg.i32 [v2]",
		"  v8 = vaarg.i64 [v2]",
		"  v9 = vaarg.i32 [v2]",
		"  store.i32 [v1+0], v3 align 4",
		"  store.i64 [v1+8], v4 align 8",
		"  store.i32 [v1+16], v5 align 4",
		"  store.i64 [v1+24], v6 align 8",
		"  store.i32 [v1+32], v7 align 4",
		"  store.i64 [v1+40], v8 align 8",
		"  store.i32 [v1+48], v9 align 4",
		"  vaend [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const edge[] = {
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  v4 = vaarg.i32 [v2]",
		"  v5 = vaarg.i32 [v2]",
		"  v6 = vaarg.i32 [v2]",
		"  v7 = vaarg.i32 [v2]",
		"  v8 = vaarg.i32 [v2]",
		"  v9 = vaarg.i64 [v2]",
		"  v10 = vaarg.i32 [v2]",
		"  store.i32 [v1+0], v3 align 4",
		"  store.i32 [v1+4], v4 align 4",
		"  store.i32 [v1+8], v5 align 4",
		"  store.i32 [v1+12], v6 align 4",
		"  store.i32 [v1+16], v7 align 4",
		"  store.i32 [v1+20], v8 align 4",
		"  store.i64 [v1+24], v9 align 8",
		"  store.i32 [v1+32], v10 align 4",
		"  ret",
		"}",
		NULL
	};
	static const char *const doubles[] = {
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.f64 [v2]",
		"  v4 = vaarg.f64 [v2]",
		"  v5 = vaarg.f64 [v2]",
		"  v6 = vaarg.f64 [v2]",
		"  v7 = vaarg.f64 [v2]",
		"  v8 = vaarg.f64 [v2]",
		"  v9 = vaarg.f64 [v2]",
		"  v10 = vaarg.f64 [v2]",
		"  v11 = vaarg.f64 [v2]",
		"  store.f64 [v1+0], v3 align 8",
		"  store.f64 [v1+8], v4 align 8",
		"  store.f64 [v1+16], v5 align 8",
		"  store.f64 [v1+24], v6 align 8",
		"  store.f64 [v1+32], v7 align 8",
		"  store.f64 [v1+40], v8 align 8",
		"  store.f64 [v1+48], v9 align 8",
		"  store.f64 [v1+56], v10 align 8",
		"  store.f64 [v1+64], v11 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const named_float[] = {
		"func $f global (i32 v1, f64 v2, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v3 = slotaddr s0",
		"  vastart [v3]",
		"  v4 = vaarg.f64 [v3]",
		"  v5 = vaarg.f64 [v3]",
		"  store.f64 [v1+0], v4 align 8",
		"  store.f64 [v1+8], v5 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const given[] = {
		"agg A0 size 12 align 4",
		"func $f global (i32 v1, i32 v2) -> void {",
		"b0:",
		"  v3 = vaarg.i32 [v2]",
		"  v4 = vaarg.i64 [v2]",
		"  v5 = vaarg.f64 [v2]",
		"  v6 = vaarg.i32 [v2]",
		"  v7 = vaarg.i64 [v2]",
		"  v8 = vaarg.f64 [v2]",
		"  vaarg.blk A0 [v2], [v1]",
		"  store.i32 [v1+16], v3 align 4",
		"  store.i64 [v1+24], v4 align 8",
		"  store.f64 [v1+32], v5 align 8",
		"  store.i32 [v1+40], v6 align 4",
		"  store.i64 [v1+48], v7 align 8",
		"  store.f64 [v1+56], v8 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const aggregate[] = {
		"agg A0 size 12 align 4",
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  vaarg.blk A0 [v2], [v1]",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	struct machine *m;
	uint32_t registers[8];
	uint32_t stack[8];
	uint32_t out;
	unsigned number;

	m = &the_machine;
	out = 0x24000U;

	/* A word in r4, a pair in r5 and r6, a word in r7, a pair in r9 and r10 (r8 is skipped by the alignment), then the overflow area. */
	if (prepare_lines(&fx, mixed)) {
		machine_start(m, &fx);
		registers[0] = out;
		registers[1] = 0xa1a1a1a1U;
		registers[2] = 0xb2b2b2b2U;
		registers[3] = 0xc3c3c3c3U;
		registers[4] = 0xd4d4d4d4U;
		registers[5] = 0xdeadbeefU;
		registers[6] = 0xe5e5e5e5U;
		registers[7] = 0xf6f6f6f6U;
		stack[0] = 0x11000001U;
		stack[1] = 0xdeadbeefU;
		stack[2] = 0x22000002U;
		stack[3] = 0x33000003U;
		stack[4] = 0x44000004U;
		machine_arguments(m, registers, 8, stack, 5);
		if (machine_run(m, "vaarg mixed") == 0) {
			CHECK_U64(guest_read(m, out + 0, 4), 0xa1a1a1a1U);
			CHECK_U64(guest_read(m, out + 8, 4), 0xb2b2b2b2U);
			CHECK_U64(guest_read(m, out + 12, 4), 0xc3c3c3c3U);
			CHECK_U64(guest_read(m, out + 16, 4), 0xd4d4d4d4U);
			CHECK_U64(guest_read(m, out + 24, 4), 0xe5e5e5e5U);
			CHECK_U64(guest_read(m, out + 28, 4), 0xf6f6f6f6U);
			CHECK_U64(guest_read(m, out + 32, 4), 0x11000001U);
			CHECK_U64(guest_read(m, out + 40, 4), 0x22000002U);
			CHECK_U64(guest_read(m, out + 44, 4), 0x33000003U);
			CHECK_U64(guest_read(m, out + 48, 4), 0x44000004U);
		}
	}

	fixture_close(&fx);

	/* Six words fill r4 to r9; a 64-bit value then does not fit in r10 alone, so it and the next word are in the overflow area. */
	if (prepare_lines(&fx, edge)) {
		machine_start(m, &fx);
		registers[0] = out;
		for (number = 1;
		     number < 7;
		     number++)
			registers[number] = 0x10000000U * number + number;

		registers[7] = 0xdeadbeefU;
		stack[0] = 0x71000001U;
		stack[1] = 0x72000002U;
		stack[2] = 0x73000003U;
		machine_arguments(m, registers, 8, stack, 3);
		if (machine_run(m, "vaarg edge") == 0) {
			for (number = 0;
			     number < 6;
			     number++)
				CHECK_U64(guest_read(m, out + 4 * number, 4), registers[number + 1]);

			CHECK_U64(guest_read(m, out + 24, 4), 0x71000001U);
			CHECK_U64(guest_read(m, out + 28, 4), 0x72000002U);
			CHECK_U64(guest_read(m, out + 32, 4), 0x73000003U);
		}
	}

	fixture_close(&fx);

	/* Eight doubles come from f1 to f8, the ninth from the overflow area. */
	if (prepare_lines(&fx, doubles)) {
		machine_start(m, &fx);
		registers[0] = out;
		machine_arguments(m, registers, 1, NULL, 0);
		for (number = 0;
		     number < 8;
		     number++)
			m->fregs[PPC_F1 + number] = Q(0x40000000U + number, 0x11111111U * number);

		guest_write(m, CALLER_ADDRESS + 8, 4, 0x40100000U);
		guest_write(m, CALLER_ADDRESS + 12, 4, 0x99999999U);
		if (machine_run(m, "vaarg doubles") == 0) {
			for (number = 0;
			     number < 8;
			     number++)
				CHECK_U64(guest_read(m, out + 8 * number, 8), Q(0x40000000U + number, 0x11111111U * number));

			CHECK_U64(guest_read(m, out + 64, 8), Q(0x40100000U, 0x99999999U));
		}
	}

	fixture_close(&fx);

	/* A named double takes f1, so the first double fetched is f2. */
	if (prepare_lines(&fx, named_float)) {
		machine_start(m, &fx);
		registers[0] = out;
		machine_arguments(m, registers, 1, NULL, 0);
		m->fregs[PPC_F1] = Q(0x3ff00000U, 1);
		m->fregs[PPC_F2] = Q(0x40000000U, 2);
		m->fregs[PPC_F3] = Q(0x40080000U, 3);
		if (machine_run(m, "vaarg named float") == 0) {
			CHECK_U64(guest_read(m, out + 0, 8), Q(0x40000000U, 2));
			CHECK_U64(guest_read(m, out + 8, 8), Q(0x40080000U, 3));
		}
	}

	fixture_close(&fx);

	/* A list made elsewhere: the save area is the one the list points to, not a slot of this function. */
	if (prepare_lines(&fx, given)) {
		machine_start(m, &fx);
		guest_write(m, 0x26000U, 1, 5);
		guest_write(m, 0x26001U, 1, 7);
		guest_write(m, 0x26004U, 4, 0x27000U);
		guest_write(m, 0x26008U, 4, 0x26100U);
		for (number = 0;
		     number < 8;
		     number++)
			guest_write(m, 0x26100U + 4 * number, 4, 0x50000000U + number);
		guest_write(m, 0x26100U + 32 + 56, 4, 0x40220000U);
		guest_write(m, 0x26100U + 32 + 60, 4, 0x77777777U);
		guest_write(m, 0x27000U, 4, 0x61000001U);
		guest_write(m, 0x27004U, 4, 0xdeadbeefU);
		guest_write(m, 0x27008U, 4, 0x62000002U);
		guest_write(m, 0x2700cU, 4, 0x63000003U);
		guest_write(m, 0x27010U, 4, 0x40240000U);
		guest_write(m, 0x27014U, 4, 0x88888888U);
		guest_write(m, 0x27018U, 4, 0x25000U);
		for (number = 0;
		     number < 12;
		     number++)
			guest_write(m, 0x25000U + number, 1, 0x30U + number);
		registers[0] = out;
		registers[1] = 0x26000U;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "vaarg given list") == 0) {
			CHECK_U64(guest_read(m, out + 16, 4), 0x50000005U);
			CHECK_U64(guest_read(m, out + 24, 4), 0x50000006U);
			CHECK_U64(guest_read(m, out + 28, 4), 0x50000007U);
			CHECK_U64(guest_read(m, out + 32, 8), Q(0x40220000U, 0x77777777U));
			CHECK_U64(guest_read(m, out + 40, 4), 0x61000001U);
			CHECK_U64(guest_read(m, out + 48, 4), 0x62000002U);
			CHECK_U64(guest_read(m, out + 52, 4), 0x63000003U);
			CHECK_U64(guest_read(m, out + 56, 8), Q(0x40240000U, 0x88888888U));
			for (number = 0;
			     number < 12;
			     number++)
				CHECK_U64(guest_read(m, out + number, 1), 0x30U + number);
			CHECK_U64(guest_read(m, 0x26000U, 1), 8);
			CHECK_U64(guest_read(m, 0x26001U, 1), 8);
			CHECK_U64(guest_read(m, 0x26004U, 4), 0x2701cU);
			CHECK_U64(guest_read(m, 0x26008U, 4), 0x26100U);
		}
	}

	fixture_close(&fx);

	/* An aggregate is passed by the address of a copy, which is copied to the destination. */
	if (prepare_lines(&fx, aggregate)) {
		machine_start(m, &fx);
		for (number = 0;
		     number < 12;
		     number++)
			guest_write(m, 0x25000U + number, 1, 0x30U + number);

		registers[0] = out;
		registers[1] = 0x25000U;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "vaarg aggregate") == 0) {
			for (number = 0;
			     number < 12;
			     number++)
				CHECK_U64(guest_read(m, out + number, 1), 0x30U + number);
		}
	}

	fixture_close(&fx);
}

/* Fills a range of the machine's memory with a pattern of distinct bytes. */
static void
fill_pattern(
	struct machine *m,
	uint32_t address,
	unsigned size,
	unsigned seed)
{
	unsigned number;

	for (number = 0;
	     number < size;
	     number++)
		guest_write(m, address + number, 1, (seed + 7 * number) & 0xffU);
}

/* Checks the aggregates: arguments copied for the callee (inline and by the library), small results stored byte for byte, small results loaded in r3 and r4, large results copied to the caller's buffer, and parameters copied before any register is lost. */
static void
test_semantic_aggregate(void)
{
	static const unsigned small_sizes[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	static const unsigned small_aligns[] = { 1, 2, 1, 4, 1, 2, 1, 8 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	uint32_t registers[4];
	unsigned number;
	unsigned size;
	unsigned align;
	unsigned byte;
	uint32_t word_high;
	uint32_t word_low;
	uint32_t copy;

	m = &the_machine;

	/* The slot of the copy of an aggregate is aligned to a word whatever the aggregate's own alignment. */
	if (prepare(&fx, "agg A0 size 5 align 1\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.blk $g() ret A0 [v1]\n  ret\n}\n")) {
		CHECK_U64(cg_slot_count(&fx.func), 0);
	}

	fixture_close(&fx);
	if (prepare(&fx, "agg A0 size 5 align 1\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n")) {
		CHECK_U64(cg_slot_count(&fx.func), 1);
		CHECK(cg_slot_at(&fx.func, 0)->align >= 4);
		CHECK_U64(cg_slot_at(&fx.func, 0)->size, 5);
	}

	fixture_close(&fx);
	if (prepare(&fx, "agg A0 size 6 align 2\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n")) {
		CHECK_U64(cg_slot_count(&fx.func), 1);
		CHECK(cg_slot_at(&fx.func, 0)->align >= 4);
	}

	fixture_close(&fx);

	/* A large result is written by the callee into the buffer whose address is the first argument; the caller stores nothing there. */
	if (prepare(&fx, "agg A0 size 12 align 4\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.blk $g() ret A0 [v1]\n  ret\n}\n")) {
		machine_start(m, &fx);
		for (byte = 0;
		     byte < 16;
		     byte++)
			guest_write(m, 0x25000U + byte, 1, 0xaaU);

		registers[0] = 0x25000U;
		machine_arguments(m, registers, 1, NULL, 0);
		m->result_high = 0x01020304U;
		m->result_low = 0x05060708U;
		if (machine_run(m, "large result of a call") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].gpr[0], 0x25000U);
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, 0x25000U + byte, 1), 0xaaU);
		}
	}

	fixture_close(&fx);

	/* An aggregate argument is copied to a slot, and the callee gets its address. */
	for (size = 12; size <= 40; size += 28) {
		sprintf(text, "agg A0 size %u align 4\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n", size);
		sprintf(name, "aggregate argument %u", size);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, size, 0x40);
			registers[0] = 0x25000U;
			machine_arguments(m, registers, 1, NULL, 0);
			if (machine_run(m, name) == 0) {
				CHECK_U64(m->call_count, 1);
				copy = m->calls[0].gpr[0];
				CHECK(copy != 0x25000U);
				for (byte = 0;
				     byte < size;
				     byte++)
					CHECK_U64(guest_read(m, copy + byte, 1), (0x40U + 7 * byte) & 0xffU);
			}
		}

		fixture_close(&fx);
	}

	for (number = 0;
	     number < sizeof(small_sizes) / sizeof(small_sizes[0]);
	     number++) {
		size = small_sizes[number];
		align = small_aligns[number];

		/* A small result is stored with exactly its bytes, and the bytes after them are left. */
		sprintf(text, "agg A0 size %u align %u\ndeclare func $g\nfunc $f global (i32 v1) -> void {\nb0:\n  call.blk $g() ret A0 [v1]\n  ret\n}\n", size, align);
		sprintf(name, "small result stored %u/%u", size, align);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			for (byte = 0;
			     byte < 16;
			     byte++)
				guest_write(m, 0x25000U + byte, 1, 0xaaU);

			registers[0] = 0x25000U;
			machine_arguments(m, registers, 1, NULL, 0);
			m->result_high = 0x01020304U;
			m->result_low = 0x05060708U;
			if (machine_run(m, name) == 0) {
				for (byte = 0;
				     byte < 16;
				     byte++) {
					if (byte < size)
						CHECK_U64(guest_read(m, 0x25000U + byte, 1), byte + 1);
					else
						CHECK_U64(guest_read(m, 0x25000U + byte, 1), 0xaaU);
				}
			}
		}

		fixture_close(&fx);

		/* A small result is returned as the first bytes of a doubleword in r3 and r4, the rest zero. */
		sprintf(text, "agg A0 size %u align %u\nfunc $f global (i32 v1) -> blk A0 {\nb0:\n  ret v1\n}\n", size, align);
		sprintf(name, "small result returned %u/%u", size, align);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, 16, 0x51);
			registers[0] = 0x25000U;
			machine_arguments(m, registers, 1, NULL, 0);
			if (machine_run(m, name) == 0) {
				word_high = 0;
				word_low = 0;
				for (byte = 0;
				     byte < size;
				     byte++) {
					if (byte < 4)
						word_high |= (uint32_t)((0x51U + 7 * byte) & 0xffU) << (24 - 8 * byte);
					else
						word_low |= (uint32_t)((0x51U + 7 * byte) & 0xffU) << (24 - 8 * (byte - 4));
				}

				CHECK_U64(m->regs[PPC_R3], word_high);
				if (size > 4)
					CHECK_U64(m->regs[PPC_R4], word_low);
			}
		}

		fixture_close(&fx);
	}

	/* A large result is copied to the buffer whose address came in r3, and the address is returned. */
	for (size = 12; size <= 40; size += 28) {
		sprintf(text, "agg A0 size %u align 4\nfunc $f global (i32 v1) -> blk A0 {\nb0:\n  ret v1\n}\n", size);
		sprintf(name, "large result %u", size);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, size, 0x61);
			for (byte = 0;
			     byte < size + 4;
			     byte++)
				guest_write(m, 0x26000U + byte, 1, 0xaaU);

			registers[0] = 0x26000U;
			registers[1] = 0x25000U;
			machine_arguments(m, registers, 2, NULL, 0);
			if (machine_run(m, name) == 0) {
				CHECK_U64(m->regs[PPC_R3], 0x26000U);
				for (byte = 0;
				     byte < size;
				     byte++)
					CHECK_U64(guest_read(m, 0x26000U + byte, 1), (0x61U + 7 * byte) & 0xffU);

				CHECK_U64(guest_read(m, 0x26000U + size, 1), 0xaaU);
			}
		}

		fixture_close(&fx);
	}

	/* An aggregate parameter is copied into its slot, even by the library, without losing the parameter after it. */
	for (size = 12; size <= 40; size += 28) {
		sprintf(text, "agg A0 size %u align 4\nfunc $f global (blk A0 s0, i32 v1) -> i32 {\n  slot s0 size %u align 4 taken\nb0:\n  ret v1\n}\n", size, size);
		sprintf(name, "aggregate parameter %u", size);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, size, 0x71);
			registers[0] = 0x25000U;
			registers[1] = 0x0badcafeU;
			machine_arguments(m, registers, 2, NULL, 0);
			if (machine_run(m, name) == 0) {
				CHECK_U64(m->regs[PPC_R3], 0x0badcafeU);
				for (byte = 0;
				     byte < size;
				     byte++)
					CHECK_U64(guest_read(m, SLOTS_ADDRESS + byte, 1), (0x71U + 7 * byte) & 0xffU);
			}
		}

		fixture_close(&fx);
	}
}

/* The layouts of float _Complex and double _Complex, as the IR text writes them. */
#define COMPLEX_LAYOUTS \
	"agg A0 size 8 align 4 complex leaves 0:f32 4:f32\n" \
	"agg A1 size 16 align 8 complex leaves 0:f64 8:f64\n"

/*
 * Checks the complex numbers, which pass like a structure of their two members: an argument is copied to a slot of the
 * caller and the callee gets the address in one general register or one stack word, a float _Complex result comes back
 * in r3:r4 and a double _Complex result through the buffer whose address is in r3, and no floating-point register is
 * used for either.
 *
 * Values referenced: [PPC32ABI] 3.2.3.1 (a structure is passed by the address of a copy, as one word), 3.2.5 (the
 * BSD variant returns an aggregate of up to 8 bytes in r3:r4, a larger one through the buffer).
 */
static void
test_semantic_complex(void)
{
	static const char *const variadic_register[] = {
		COMPLEX_LAYOUTS,
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  vaarg.blk A1 [v2], [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const variadic_float[] = {
		COMPLEX_LAYOUTS,
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  vaarg.blk A0 [v2], [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const variadic_stack[] = {
		COMPLEX_LAYOUTS,
		"func $f global (i32 v1, ...) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  vastart [v2]",
		"  v3 = vaarg.i32 [v2]",
		"  v4 = vaarg.i32 [v2]",
		"  v5 = vaarg.i32 [v2]",
		"  v6 = vaarg.i32 [v2]",
		"  v7 = vaarg.i32 [v2]",
		"  v8 = vaarg.i32 [v2]",
		"  v9 = vaarg.i32 [v2]",
		"  store.i32 [v1+16], v9 align 4",
		"  vaarg.blk A1 [v2], [v1]",
		"  ret",
		"}",
		NULL
	};
	char text[1024];
	char name[64];
	struct fixture fx;
	struct machine *m;
	uint32_t registers[10];
	uint32_t stack[4];
	uint32_t copy;
	unsigned number;
	unsigned byte;
	unsigned size;
	unsigned seven;

	m = &the_machine;

	/* A float _Complex argument after an int: r3 is the int and r4 the address of a copy, and no floating-point register is loaded. */
	for (size = 8; size <= 16; size += 8) {
		sprintf(text, COMPLEX_LAYOUTS "declare func $g\nfunc $f global (i32 v1, i32 v2) -> void {\nb0:\n  call.void $g(i32 v2, blk A%u v1)\n  ret\n}\n", size / 8 - 1);
		sprintf(name, "complex argument %u", size);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, size, 0x40);
			registers[0] = 0x25000U;
			registers[1] = 0x1234abcdU;
			machine_arguments(m, registers, 2, NULL, 0);
			for (number = 0;
			     number < 8;
			     number++)
				m->fregs[PPC_F1 + number] = 0;

			if (machine_run(m, name) == 0) {
				CHECK_U64(m->call_count, 1);
				CHECK_U64(m->calls[0].gpr[0], 0x1234abcdU);
				copy = m->calls[0].gpr[1];
				CHECK(copy != 0x25000U);
				for (byte = 0;
				     byte < size;
				     byte++)
					CHECK_U64(guest_read(m, copy + byte, 1), (0x40U + 7 * byte) & 0xffU);

				for (number = 0;
				     number < 8;
				     number++)
					CHECK_U64(m->calls[0].fpr[number], 0);
			}
		}

		fixture_close(&fx);
	}

	/* Seven ints take r3..r9, so the address of the copy is in r10 and the int after it is the first stack word. */
	sprintf(text, COMPLEX_LAYOUTS "declare func $g\nfunc $f global (i32 v1, i32 v2) -> void {\nb0:\n  call.void $g(i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, blk A1 v1, i32 v2)\n  ret\n}\n");
	if (prepare(&fx, text)) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 16, 0x50);
		registers[0] = 0x25000U;
		registers[1] = 0x5a5a5a5aU;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "complex argument in r10") == 0) {
			CHECK_U64(m->call_count, 1);
			for (number = 0;
			     number < 7;
			     number++)
				CHECK_U64(m->calls[0].gpr[number], 0x5a5a5a5aU);

			copy = m->calls[0].gpr[7];
			CHECK(copy != 0x25000U);
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, copy + byte, 1), (0x50U + 7 * byte) & 0xffU);

			CHECK_U64(m->calls[0].stack[0], 0x5a5a5a5aU);
		}
	}

	fixture_close(&fx);

	/* Eight ints take r3..r10, so the address of the copy is the first stack word and the int after it the second. */
	sprintf(text, COMPLEX_LAYOUTS "declare func $g\nfunc $f global (i32 v1, i32 v2) -> void {\nb0:\n  call.void $g(i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, i32 v2, blk A0 v1, i32 v2)\n  ret\n}\n");
	if (prepare(&fx, text)) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 8, 0x60);
		registers[0] = 0x25000U;
		registers[1] = 0x5b5b5b5bU;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "complex argument on the stack") == 0) {
			CHECK_U64(m->call_count, 1);
			for (number = 0;
			     number < 8;
			     number++)
				CHECK_U64(m->calls[0].gpr[number], 0x5b5b5b5bU);

			copy = m->calls[0].stack[0];
			CHECK(copy != 0x25000U);
			for (byte = 0;
			     byte < 8;
			     byte++)
				CHECK_U64(guest_read(m, copy + byte, 1), (0x60U + 7 * byte) & 0xffU);

			CHECK_U64(m->calls[0].stack[1], 0x5b5b5b5bU);
		}
	}

	fixture_close(&fx);

	/* A float _Complex result of a call comes back in r3 (real) and r4 (imaginary) and is stored as the two words, the first named int staying r3. */
	if (prepare(&fx, COMPLEX_LAYOUTS "declare func $g\nfunc $f global (i32 v1, i32 v2) -> void {\nb0:\n  call.blk $g(i32 v2) ret A0 [v1]\n  ret\n}\n")) {
		machine_start(m, &fx);
		for (byte = 0;
		     byte < 16;
		     byte++)
			guest_write(m, 0x25000U + byte, 1, 0xaaU);

		registers[0] = 0x25000U;
		registers[1] = 0x1234abcdU;
		machine_arguments(m, registers, 2, NULL, 0);
		m->result_high = 0x01020304U;
		m->result_low = 0x05060708U;
		if (machine_run(m, "float complex result of a call") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].gpr[0], 0x1234abcdU);
			for (byte = 0;
			     byte < 16;
			     byte++) {
				if (byte < 8)
					CHECK_U64(guest_read(m, 0x25000U + byte, 1), byte + 1);
				else
					CHECK_U64(guest_read(m, 0x25000U + byte, 1), 0xaaU);
			}
		}
	}

	fixture_close(&fx);

	/* A double _Complex result of a call goes through the buffer whose address is r3, and the first named int is r4; the caller stores nothing. */
	if (prepare(&fx, COMPLEX_LAYOUTS "declare func $g\nfunc $f global (i32 v1, i32 v2) -> void {\nb0:\n  call.blk $g(i32 v2) ret A1 [v1]\n  ret\n}\n")) {
		machine_start(m, &fx);
		for (byte = 0;
		     byte < 20;
		     byte++)
			guest_write(m, 0x25000U + byte, 1, 0xaaU);

		registers[0] = 0x25000U;
		registers[1] = 0x1234abcdU;
		machine_arguments(m, registers, 2, NULL, 0);
		m->result_high = 0x01020304U;
		m->result_low = 0x05060708U;
		if (machine_run(m, "double complex result of a call") == 0) {
			CHECK_U64(m->call_count, 1);
			CHECK_U64(m->calls[0].gpr[0], 0x25000U);
			CHECK_U64(m->calls[0].gpr[1], 0x1234abcdU);
			for (byte = 0;
			     byte < 20;
			     byte++)
				CHECK_U64(guest_read(m, 0x25000U + byte, 1), 0xaaU);
		}
	}

	fixture_close(&fx);

	/* A function that returns a float _Complex loads the two words of the value into r3 and r4. */
	if (prepare(&fx, COMPLEX_LAYOUTS "func $f global (i32 v1) -> blk A0 {\nb0:\n  ret v1\n}\n")) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 8, 0x51);
		registers[0] = 0x25000U;
		machine_arguments(m, registers, 1, NULL, 0);
		if (machine_run(m, "float complex result") == 0) {
			CHECK_U64(m->regs[PPC_R3], 0x51585f66U);
			CHECK_U64(m->regs[PPC_R4], 0x6d747b82U);
		}
	}

	fixture_close(&fx);

	/* A function that returns a double _Complex copies it to the buffer in r3 and returns the address; the named int is r5. */
	if (prepare(&fx, COMPLEX_LAYOUTS "func $f global (i32 v1, i32 v2) -> blk A1 {\nb0:\n  ret v1\n}\n")) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 16, 0x61);
		for (byte = 0;
		     byte < 20;
		     byte++)
			guest_write(m, 0x26000U + byte, 1, 0xaaU);

		registers[0] = 0x26000U;
		registers[1] = 0x25000U;
		registers[2] = 0x1234abcdU;
		machine_arguments(m, registers, 3, NULL, 0);
		if (machine_run(m, "double complex result") == 0) {
			CHECK_U64(m->regs[PPC_R3], 0x26000U);
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, 0x26000U + byte, 1), (0x61U + 7 * byte) & 0xffU);

			CHECK_U64(guest_read(m, 0x26000U + 16, 1), 0xaaU);
		}
	}

	fixture_close(&fx);

	/* A complex parameter is the address in one word: r3, then the address in r4, then the int in r5, and the value is copied into the slot. */
	for (size = 8; size <= 16; size += 8) {
		sprintf(text, COMPLEX_LAYOUTS "func $f global (i32 v1, blk A%u s0, i32 v2) -> i32 {\n  slot s0 size %u align %u taken\nb0:\n  ret v2\n}\n", size / 8 - 1, size, size / 2);
		sprintf(name, "complex parameter %u", size);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			fill_pattern(m, 0x25000U, size, 0x71);
			registers[0] = 0x11111111U;
			registers[1] = 0x25000U;
			registers[2] = 0x0badcafeU;
			machine_arguments(m, registers, 3, NULL, 0);
			if (machine_run(m, name) == 0) {
				CHECK_U64(m->regs[PPC_R3], 0x0badcafeU);
				for (byte = 0;
				     byte < size;
				     byte++)
					CHECK_U64(guest_read(m, SLOTS_ADDRESS + byte, 1), (0x71U + 7 * byte) & 0xffU);
			}
		}

		fixture_close(&fx);
	}

	/* With seven int parameters the address of a complex parameter is r10 and the next int is the first word of the caller's parameter area. */
	if (prepare(&fx, COMPLEX_LAYOUTS "func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, blk A1 s0, i32 v8) -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  ret v8\n}\n")) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 16, 0x81);
		for (number = 0;
		     number < 7;
		     number++)
			registers[number] = 0x11111111U * (number + 1);

		registers[7] = 0x25000U;
		stack[0] = 0x0badcafeU;
		machine_arguments(m, registers, 8, stack, 1);
		if (machine_run(m, "complex parameter in r10") == 0) {
			CHECK_U64(m->regs[PPC_R3], 0x0badcafeU);
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, SLOTS_ADDRESS + byte, 1), (0x81U + 7 * byte) & 0xffU);
		}
	}

	fixture_close(&fx);

	/* With eight int parameters the address is the first stack word and the next int is the second. */
	if (prepare(&fx, COMPLEX_LAYOUTS "func $f global (i32 v1, i32 v2, i32 v3, i32 v4, i32 v5, i32 v6, i32 v7, i32 v8, blk A0 s0, i32 v9) -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n  ret v9\n}\n")) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 8, 0x91);
		for (number = 0;
		     number < 8;
		     number++)
			registers[number] = 0x11111111U * (number + 1);

		stack[0] = 0x25000U;
		stack[1] = 0x0badcafeU;
		machine_arguments(m, registers, 8, stack, 2);
		if (machine_run(m, "complex parameter on the stack") == 0) {
			CHECK_U64(m->regs[PPC_R3], 0x0badcafeU);
			for (byte = 0;
			     byte < 8;
			     byte++)
				CHECK_U64(guest_read(m, SLOTS_ADDRESS + byte, 1), (0x91U + 7 * byte) & 0xffU);
		}
	}

	fixture_close(&fx);

	/* va_arg of a double _Complex takes the address from the next general register and copies 16 bytes. */
	if (prepare_lines(&fx, variadic_register)) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 16, 0xa1);
		registers[0] = 0x24000U;
		registers[1] = 0x25000U;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "vaarg double complex") == 0) {
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, 0x24000U + byte, 1), (0xa1U + 7 * byte) & 0xffU);
		}
	}

	fixture_close(&fx);

	/* va_arg of a float _Complex takes the address the same way and copies 8 bytes. */
	if (prepare_lines(&fx, variadic_float)) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 8, 0xb1);
		for (byte = 0;
		     byte < 12;
		     byte++)
			guest_write(m, 0x24000U + byte, 1, 0xaaU);

		registers[0] = 0x24000U;
		registers[1] = 0x25000U;
		machine_arguments(m, registers, 2, NULL, 0);
		if (machine_run(m, "vaarg float complex") == 0) {
			for (byte = 0;
			     byte < 8;
			     byte++)
				CHECK_U64(guest_read(m, 0x24000U + byte, 1), (0xb1U + 7 * byte) & 0xffU);

			CHECK_U64(guest_read(m, 0x24000U + 8, 1), 0xaaU);
		}
	}

	fixture_close(&fx);

	/* Seven variable ints take r4..r10, so the address of the complex is the first word of the overflow area. */
	if (prepare_lines(&fx, variadic_stack)) {
		machine_start(m, &fx);
		fill_pattern(m, 0x25000U, 16, 0xc1);
		registers[0] = 0x24000U;
		for (seven = 1;
		     seven < 8;
		     seven++)
			registers[seven] = 0x01010101U * seven;

		stack[0] = 0x25000U;
		machine_arguments(m, registers, 8, stack, 1);
		if (machine_run(m, "vaarg complex in the overflow area") == 0) {
			CHECK_U64(guest_read(m, 0x24000U + 16, 4), 0x07070707U);
			for (byte = 0;
			     byte < 16;
			     byte++)
				CHECK_U64(guest_read(m, 0x24000U + byte, 1), (0xc1U + 7 * byte) & 0xffU);
		}
	}

	fixture_close(&fx);
}

/* The addresses the atomic programs use: the object, and the place that holds the expected value. */
#define ATOMIC_OBJECT		0x22000U
#define ATOMIC_EXPECTED		0x22100U

/* The values the atomic programs are tried with: the edges of the word. */
static const uint32_t atomic_values[] = {
	0, 1, 2, 0x7fffffffU, 0x80000000U, 0xffffffffU, 0x12345678U, 0xfedcba98U
};

#define ATOMIC_VALUE_COUNT	(sizeof(atomic_values) / sizeof(atomic_values[0]))

/* Returns the value a read-modify-write stores at the size, as C computes it. */
static uint32_t
atomic_apply(
	unsigned operation,
	uint32_t old_value,
	uint32_t operand,
	unsigned size)
{
	uint32_t result;

	switch (operation) {
	case 0:
		result = operand;
		break;
	case 1:
		result = old_value + operand;
		break;
	case 2:
		result = old_value - operand;
		break;
	case 3:
		result = old_value & operand;
		break;
	case 4:
		result = old_value | operand;
		break;
	default:
		result = old_value ^ operand;
		break;
	}

	if (size != 4)
		result &= (1U << (8 * size)) - 1U;

	return result;
}

/* Returns what a function that returns a value of the size has in r3 for it: a byte and a halfword are sign extended. */
static uint32_t
atomic_result(
	uint32_t value,
	unsigned size)
{
	if (size == 1)
		return (uint32_t)(int32_t)(int8_t)value;

	if (size == 2)
		return (uint32_t)(int32_t)(int16_t)value;

	return value;
}

/* Checks the six read-modify-writes of every size in every order on every pair of values: the old value is the result and the memory holds what C computes. */
static void
test_semantic_atomic_update(void)
{
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	static const char *const types[3] = { "i8", "i16", "i32" };
	static const unsigned sizes[3] = { 1, 2, 4 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	unsigned type;
	unsigned operation;
	unsigned order;
	unsigned first;
	unsigned second;
	uint32_t registers[2];
	uint32_t mask;

	m = &the_machine;
	for (type = 0;
	     type < 3;
	     type++) {
		mask = 0xffffffffU;
		if (sizes[type] != 4)
			mask = (1U << (8 * sizes[type])) - 1U;

		for (operation = 0;
		     operation < 6;
		     operation++) {
			for (order = 0;
			     order < 6;
			     order++) {
				sprintf(text, "func $f global (i32 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 %s\n  ret v3\n}\n", types[type], types[type], operation_names[operation], types[type], order_names[order]);
				sprintf(name, "update %s %s %s", operation_names[operation], types[type], order_names[order]);
				if (!prepare(&fx, text)) {
					fixture_close(&fx);
					continue;
				}

				for (first = 0;
				     first < ATOMIC_VALUE_COUNT;
				     first++) {
					for (second = 0;
					     second < ATOMIC_VALUE_COUNT;
					     second++) {
						machine_start(m, &fx);
						guest_write(m, ATOMIC_OBJECT, sizes[type], atomic_values[first]);
						guest_write(m, ATOMIC_OBJECT + 4, 4, 0x55aa55aaU);
						registers[0] = ATOMIC_OBJECT;
						registers[1] = atomic_values[second];
						machine_arguments(m, registers, 2, NULL, 0);
						if (machine_run(m, name) != 0)
							continue;

						/* The result is the old value, the object holds the new one, and its neighbour is as it was. */
						CHECK_U64(m->regs[PPC_R3], atomic_result(atomic_values[first] & mask, sizes[type]));
						CHECK_U64(guest_read(m, ATOMIC_OBJECT, sizes[type]), atomic_apply(operation, atomic_values[first] & mask, atomic_values[second], sizes[type]));
						CHECK_U64(guest_read(m, ATOMIC_OBJECT + 4, 4), 0x55aa55aaU);
					}
				}

				fixture_close(&fx);
			}
		}
	}
}

/* Checks the compare-and-exchange of every size: on a match the new value is stored and the place of the expected one is left; on a mismatch the value found goes there. */
static void
test_semantic_atomic_cmpxchg(void)
{
	static const char *const types[3] = { "i8", "i16", "i32" };
	static const unsigned sizes[3] = { 1, 2, 4 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	unsigned type;
	unsigned order;
	unsigned first;
	unsigned second;
	unsigned third;
	uint32_t registers[3];
	uint32_t found;
	uint32_t expected;
	uint32_t desired;
	uint32_t mask;
	int matches;

	m = &the_machine;
	for (type = 0;
	     type < 3;
	     type++) {
		mask = 0xffffffffU;
		if (sizes[type] != 4)
			mask = (1U << (8 * sizes[type])) - 1U;

		for (order = 0;
		     order < 6;
		     order++) {
			sprintf(text, "func $f global (i32 v1, i32 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 %s relaxed\n  ret v4\n}\n", types[type], types[type], order_names[order]);
			sprintf(name, "cmpxchg %s %s", types[type], order_names[order]);
			if (!prepare(&fx, text)) {
				fixture_close(&fx);
				continue;
			}

			for (first = 0;
			     first < ATOMIC_VALUE_COUNT;
			     first++) {
				for (second = 0;
				     second < ATOMIC_VALUE_COUNT;
				     second++) {
					for (third = 0;
					     third < 3;
					     third++) {
						found = atomic_values[first] & mask;
						expected = atomic_values[second] & mask;
						desired = atomic_values[(second + 3) % ATOMIC_VALUE_COUNT] & mask;
						matches = found == expected;
						machine_start(m, &fx);
						guest_write(m, ATOMIC_OBJECT, sizes[type], found);
						guest_write(m, ATOMIC_EXPECTED, sizes[type], expected);
						registers[0] = ATOMIC_OBJECT;
						registers[1] = ATOMIC_EXPECTED;
						registers[2] = desired;
						machine_arguments(m, registers, 3, NULL, 0);
						if (machine_run(m, name) != 0)
							continue;

						/* On a match the object takes the new value; on a mismatch it keeps its own and the expected place takes it. */
						CHECK_U64(m->regs[PPC_R3], matches ? 1 : 0);
						if (matches) {
							CHECK_U64(guest_read(m, ATOMIC_OBJECT, sizes[type]), desired);
							CHECK_U64(guest_read(m, ATOMIC_EXPECTED, sizes[type]), expected);
						} else {
							CHECK_U64(guest_read(m, ATOMIC_OBJECT, sizes[type]), found);
							CHECK_U64(guest_read(m, ATOMIC_EXPECTED, sizes[type]), found);
						}
					}
				}
			}

			fixture_close(&fx);
		}
	}
}

/*
 * Checks the updates and the compare-and-exchange of a byte and of a halfword at every place in a word: the
 * neighbours are not changed, an add wraps at the width without a carry into the next byte, and a failing exchange
 * leaves the value found in a place of its own width with the bytes around it as they were.
 */
static void
test_semantic_atomic_subword(void)
{
	static const char *const types[2] = { "i8", "i16" };
	static const unsigned sizes[2] = { 1, 2 };
	static const char *const operation_names[6] = { "xchg", "add", "sub", "and", "or", "xor" };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	unsigned type;
	unsigned operation;
	unsigned offset;
	unsigned first;
	unsigned number;
	uint32_t registers[3];
	uint32_t mask;
	uint32_t old_value;
	uint32_t operand;
	uint32_t new_value;
	uint32_t part;

	m = &the_machine;
	for (type = 0;
	     type < 2;
	     type++) {
		mask = (1U << (8 * sizes[type])) - 1U;
		for (operation = 0;
		     operation < 6;
		     operation++) {
			sprintf(text, "func $f global (i32 v1, %s v2) -> %s {\nb0:\n  v3 = atomic.rmw.%s.%s [v1], v2 seq_cst\n  ret v3\n}\n", types[type], types[type], operation_names[operation], types[type]);
			sprintf(name, "subword %s %s", operation_names[operation], types[type]);
			if (!prepare(&fx, text)) {
				fixture_close(&fx);
				continue;
			}

			for (offset = 0;
			     offset < 4;
			     offset += sizes[type]) {
				for (first = 0;
				     first < ATOMIC_VALUE_COUNT;
				     first++) {
					old_value = atomic_values[first] & mask;
					operand = atomic_values[(first + 5) % ATOMIC_VALUE_COUNT];
					machine_start(m, &fx);
					for (number = 0;
					     number < 8;
					     number++)
						guest_write(m, ATOMIC_OBJECT + number, 1, 0x30U + number);

					guest_write(m, ATOMIC_OBJECT + offset, sizes[type], old_value);
					registers[0] = ATOMIC_OBJECT + offset;
					registers[1] = operand;
					machine_arguments(m, registers, 2, NULL, 0);
					if (machine_run(m, name) != 0)
						continue;

					/* The old value comes back, the object is the new value, and each other byte is as it was. */
					new_value = atomic_apply(operation, old_value, operand, sizes[type]);
					CHECK_U64(m->regs[PPC_R3], atomic_result(old_value, sizes[type]));
					for (number = 0;
					     number < 8;
					     number++) {
						part = 0x30U + number;
						if (number >= offset && number < offset + sizes[type])
							part = (new_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

						CHECK_U64(guest_read(m, ATOMIC_OBJECT + number, 1), part);
					}
				}
			}

			fixture_close(&fx);
		}

		/* The wrap of the width: the largest value plus one is zero, and the next byte does not take the carry. */
		sprintf(text, "func $f global (i32 v1) -> %s {\nb0:\n  v2 = atomic.rmw.add.%s [v1], 1 seq_cst\n  ret v2\n}\n", types[type], types[type]);
		sprintf(name, "wrap %s", types[type]);
		if (prepare(&fx, text)) {
			machine_start(m, &fx);
			guest_write(m, ATOMIC_OBJECT, 4, 0x11223344U);
			guest_write(m, ATOMIC_OBJECT, sizes[type], mask);
			registers[0] = ATOMIC_OBJECT;
			machine_arguments(m, registers, 1, NULL, 0);
			if (machine_run(m, name) == 0) {
				CHECK_U64(guest_read(m, ATOMIC_OBJECT, sizes[type]), 0);
				CHECK_U64(guest_read(m, ATOMIC_OBJECT + sizes[type], 1), type == 0 ? 0x22U : 0x33U);
			}
		}

		fixture_close(&fx);

		/* "a += 3; fence; a ^= 5": the result is the value the first update left, and the object is the second's. */
		sprintf(text, "func $f global (i32 v1) -> %s {\nb0:\n  v2 = atomic.rmw.add.%s [v1], 3 seq_cst\n  fence acq_rel\n  v3 = atomic.rmw.xor.%s [v1], 5 acq_rel\n  ret v3\n}\n", types[type], types[type], types[type]);
		sprintf(name, "plus %s", types[type]);
		if (prepare(&fx, text)) {
			for (first = 0;
			     first < ATOMIC_VALUE_COUNT;
			     first++) {
				old_value = atomic_values[first] & mask;
				machine_start(m, &fx);
				guest_write(m, ATOMIC_OBJECT, 4, 0x11223344U);
				guest_write(m, ATOMIC_OBJECT + 1 + type, 1, 0x99U);
				guest_write(m, ATOMIC_OBJECT, sizes[type], old_value);
				registers[0] = ATOMIC_OBJECT;
				machine_arguments(m, registers, 1, NULL, 0);
				if (machine_run(m, name) != 0)
					continue;

				new_value = atomic_apply(0, 0, old_value + 3U, sizes[type]);
				CHECK_U64(m->regs[PPC_R3], atomic_result(new_value, sizes[type]));
				CHECK_U64(guest_read(m, ATOMIC_OBJECT, sizes[type]), new_value ^ 5U);
				CHECK_U64(guest_read(m, ATOMIC_OBJECT + sizes[type], 1), 0x99U);
			}
		}

		fixture_close(&fx);

		/* A failing exchange: the expected place takes the value found at its width, and its neighbours stay. */
		sprintf(text, "func $f global (i32 v1, i32 v2, %s v3) -> i32 {\nb0:\n  v4 = cmpxchg.%s [v1], [v2], v3 seq_cst relaxed\n  ret v4\n}\n", types[type], types[type]);
		sprintf(name, "failing exchange %s", types[type]);
		if (!prepare(&fx, text)) {
			fixture_close(&fx);
			continue;
		}

		for (offset = 0;
		     offset < 4;
		     offset += sizes[type]) {
			for (first = 0;
			     first < ATOMIC_VALUE_COUNT;
			     first++) {
				old_value = atomic_values[first] & mask;
				machine_start(m, &fx);
				for (number = 0;
				     number < 8;
				     number++) {
					guest_write(m, ATOMIC_OBJECT + number, 1, 0x30U + number);
					guest_write(m, ATOMIC_EXPECTED + number, 1, 0x50U + number);
				}

				guest_write(m, ATOMIC_OBJECT + offset, sizes[type], old_value);
				guest_write(m, ATOMIC_EXPECTED + offset, sizes[type], old_value ^ 1U);
				registers[0] = ATOMIC_OBJECT + offset;
				registers[1] = ATOMIC_EXPECTED + offset;
				registers[2] = 0x77U;
				machine_arguments(m, registers, 3, NULL, 0);
				if (machine_run(m, name) != 0)
					continue;

				/* No exchange: the result is 0, the object is unchanged, and the expected place holds the value found. */
				CHECK_U64(m->regs[PPC_R3], 0);
				for (number = 0;
				     number < 8;
				     number++) {
					part = 0x30U + number;
					if (number >= offset && number < offset + sizes[type])
						part = (old_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

					CHECK_U64(guest_read(m, ATOMIC_OBJECT + number, 1), part);
					part = 0x50U + number;
					if (number >= offset && number < offset + sizes[type])
						part = (old_value >> (8 * (offset + sizes[type] - 1 - number))) & 0xffU;

					CHECK_U64(guest_read(m, ATOMIC_EXPECTED + number, 1), part);
				}
			}
		}

		fixture_close(&fx);
	}
}

/* Checks the loads and the stores of a byte, a halfword and a word: what is stored is what is loaded, and no neighbour changes. */
static void
test_semantic_atomic_access(void)
{
	static const char *const type_names[3] = { "i8", "i16", "i32" };
	static const unsigned type_bytes[3] = { 1, 2, 4 };
	char text[512];
	char name[64];
	struct fixture fx;
	struct machine *m;
	unsigned type;
	unsigned order;
	unsigned offset;
	unsigned value_number;
	unsigned number;
	uint32_t registers[2];
	uint32_t value;
	uint32_t expected;
	unsigned long failures_before;

	m = &the_machine;
	for (type = 0;
	     type < 3;
	     type++) {
		for (order = 0;
		     order < 6;
		     order++) {
			/* A store of an order a store cannot have is not tried, and neither is a load of one a load cannot have. */
			if (order == 1 || order == 2 || order == 4)
				continue;

			sprintf(text, "func $f global (i32 v1, %s v2) -> %s {\nb0:\n  atomic.store.%s [v1], v2 %s\n  v3 = atomic.load.%s [v1] %s\n  ret v3\n}\n", type_names[type], type_names[type], type_names[type], order_names[order] , type_names[type], order == 3 ? "relaxed" : order_names[order]);
			sprintf(name, "access %s %s", type_names[type], order_names[order]);
			if (!prepare(&fx, text)) {
				fixture_close(&fx);
				continue;
			}

			for (offset = 0;
			     offset < 4;
			     offset += type_bytes[type]) {
				for (value_number = 0;
				     value_number < ATOMIC_VALUE_COUNT;
				     value_number++) {
					value = atomic_values[value_number];
					machine_start(m, &fx);
					for (number = 0;
					     number < 8;
					     number++)
						guest_write(m, ATOMIC_OBJECT + number, 1, 0x30U + number);

					registers[0] = ATOMIC_OBJECT + offset;
					registers[1] = value;
					machine_arguments(m, registers, 2, NULL, 0);
					failures_before = check_failures;
					if (machine_run(m, name) != 0)
						continue;

					/* The load gives back the stored bytes, extended as the calling convention says of the type's result. */
					expected = value;
					if (type == 0)
						expected = (uint32_t)(int32_t)(int8_t)value;
					else if (type == 1)
						expected = (uint32_t)(int32_t)(int16_t)value;

					CHECK_U64(m->regs[PPC_R3], expected);

					/* The bytes of the object are the low bytes of the value, high byte first; every other byte is as it was. */
					for (number = 0;
					     number < 8;
					     number++) {
						if (number >= offset && number < offset + type_bytes[type])
							CHECK_U64(guest_read(m, ATOMIC_OBJECT + number, 1), (value >> (8 * (offset + type_bytes[type] - 1 - number))) & 0xffU);
						else
							CHECK_U64(guest_read(m, ATOMIC_OBJECT + number, 1), 0x30U + number);
					}

					if (check_failures != failures_before)
						printf("  in case %s at offset %u\n", name, offset);
				}
			}

			fixture_close(&fx);
		}
	}
}

/*
 * Checks programs made of atomics: "a += 3" and its old value, "a ^= 5", a fence between two updates, and the
 * increment as a compare-and-exchange loop, which also runs when another thread changes the object under it.
 */
static void
test_semantic_atomic_programs(void)
{
	static const char *const increment_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"  slot s0 size 4 align 4 taken",
		"b0:",
		"  v2 = slotaddr s0",
		"  v3 = atomic.load.i32 [v1] relaxed",
		"  store.i32 [v2+0], v3 align 4",
		"  br b1",
		"b1:",
		"  v4 = load.i32 [v2+0] align 4",
		"  v5 = add.i32 v4, 1",
		"  v6 = cmpxchg.i32 [v1], [v2], v5 seq_cst relaxed",
		"  cbr v6, b2, b1",
		"b2:",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const plus_ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.rmw.add.i32 [v1], 3 seq_cst",
		"  fence acq_rel",
		"  v3 = atomic.rmw.xor.i32 [v1], 5 acq_rel",
		"  v4 = atomic.load.i32 [v1] seq_cst",
		"  v5 = add.i32 v2, v3",
		"  v6 = add.i32 v5, v4",
		"  ret v6",
		"}",
		NULL
	};
	struct fixture fx;
	struct machine *m;
	unsigned number;
	unsigned interfere;
	uint32_t registers[1];
	uint32_t start;
	uint32_t second;
	uint32_t third;

	m = &the_machine;

	/* "a += 3; fence; a ^= 5; load": the results are the two old values and the last load. */
	if (prepare_lines(&fx, plus_ir)) {
		for (number = 0;
		     number < ATOMIC_VALUE_COUNT;
		     number++) {
			start = atomic_values[number];
			machine_start(m, &fx);
			guest_write(m, ATOMIC_OBJECT, 4, start);
			registers[0] = ATOMIC_OBJECT;
			machine_arguments(m, registers, 1, NULL, 0);
			if (machine_run(m, "plus") != 0)
				continue;

			second = start + 3U;
			third = second ^ 5U;
			CHECK_U64(guest_read(m, ATOMIC_OBJECT, 4), third);
			CHECK_U64(m->regs[PPC_R3], start + second + third);
		}
	}

	fixture_close(&fx);

	/* The increment loop: one pass, and two when another thread adds 100 under the first compare. */
	if (prepare_lines(&fx, increment_ir)) {
		for (interfere = 0;
		     interfere < 2;
		     interfere++) {
			for (number = 0;
			     number < ATOMIC_VALUE_COUNT;
			     number++) {
				start = atomic_values[number];
				machine_start(m, &fx);
				guest_write(m, ATOMIC_OBJECT, 4, start);
				registers[0] = ATOMIC_OBJECT;
				machine_arguments(m, registers, 1, NULL, 0);
				m->interfere = (int)interfere;
				if (machine_run(m, "increment") != 0)
					continue;

				/* The result is the value the successful pass saw, and the object is one more. */
				second = start;
				if (interfere)
					second = start + 100U;

				CHECK_U64(m->regs[PPC_R3], second);
				CHECK_U64(guest_read(m, ATOMIC_OBJECT, 4), second + 1U);
			}
		}
	}

	fixture_close(&fx);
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
	test_text_compare_constants();
	test_text_convert();
	test_text_pair_memory();
	test_text_folded_slot();
	test_text_call();
	test_text_call_variadic();
	test_text_stack();
	test_text_float();
	test_text_call_indirect();
	test_text_symbol();
	test_text_symbol_pair();
	test_p32_tls_local_exec();
	test_p32_tls_initial_exec();
	test_p32_tls_general_dynamic();
	test_p32_tls_general_dynamic_refused();
	test_p32_frameaddr_refused();
	test_p32_tls_relocations();
	test_p32_tls_dynamic_relocations();
	test_text_aggregate();
	test_text_variadic();
	test_text_pair_switch();
	test_text_branch();
	test_p32_atomic_isel();

	/* The meaning of the MIR, by running it. */
	test_semantic_binary();
	test_semantic_unary();
	test_semantic_shifts();
	test_semantic_compare();
	test_semantic_compare_constants();
	test_semantic_convert();
	test_semantic_memory();
	test_semantic_constant();
	test_semantic_switch();
	test_semantic_symbol();
	test_semantic_tls();
	test_semantic_tls_dynamic();
	test_semantic_call();
	test_semantic_stack();
	test_semantic_long_list();
	test_semantic_float_stack();
	test_semantic_call_variadic();
	test_semantic_call_widening();
	test_semantic_vaarg();
	test_semantic_aggregate();
	test_semantic_complex();
	test_semantic_atomic_update();
	test_semantic_atomic_cmpxchg();
	test_semantic_atomic_access();
	test_semantic_atomic_subword();
	test_semantic_atomic_programs();

	/* No instruction reads more than two registers of a class, which is what the spill code of the allocator relies on. */
	CHECK(most_uses_in_one_class <= 2);

	/* Every operation the lowering handles was met in a test: the 64-bit operations, the memory, the calls and the variable arguments. */
	CHECK(covered_operations[IR_ADD] && covered_operations[IR_SUB] && covered_operations[IR_NEG]);
	CHECK(covered_operations[IR_AND] && covered_operations[IR_OR] && covered_operations[IR_XOR] && covered_operations[IR_NOT]);
	CHECK(covered_operations[IR_SHL] && covered_operations[IR_LSHR] && covered_operations[IR_ASHR]);
	CHECK(covered_operations[IR_ICMP] && covered_operations[IR_SEXT] && covered_operations[IR_ZEXT] && covered_operations[IR_TRUNC]);
	CHECK(covered_operations[IR_LOAD] && covered_operations[IR_STORE] && covered_operations[IR_COPY] && covered_operations[IR_CONST]);
	CHECK(covered_operations[IR_SLOTADDR] && covered_operations[IR_GLOBALADDR] && covered_operations[IR_CALL]);
	CHECK(covered_operations[IR_VASTART] && covered_operations[IR_VAARG] && covered_operations[IR_SWITCH] && covered_operations[IR_RET]);
	CHECK(covered_operations[IR_CBR] && covered_operations[IR_BR]);

	free(the_machine.regs);
	free(the_machine.fregs);
	return check_report("test_p32_isel");
}

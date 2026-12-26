/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 C99 and C17 back end: the stack save and restore of variable length
 * arrays, the thread-local access models, the atomic operations and fences, and the calling
 * convention of complex values.
 *
 * Each case is written as IR text.  The machine code the instruction selection makes is printed
 * one instruction per line, "block: OPCODE operands", and compared with lines written by hand from
 * the lowering rules ("vN" is virtual register N, "%name" a physical register, "$N" an immediate,
 * "[base+disp].N" a memory access of N bytes, "bN" a block).  The same IR is also compiled all the
 * way to an object, and the words of the object are compared with words written by hand from the
 * instruction formats of the instruction set manual, with the register fields left out where the
 * register allocator chooses them; the relocations are compared with the psABI.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/*
 * The relocation numbers of the thread pointer relative forms, and the fields of an instruction word.
 *
 * Values referenced: [RVPSABI] "Relocations" table (TPREL_HI20 29, TPREL_LO12_I 30, TPREL_ADD 32)
 * and [RVISA] "RV32/64G Instruction Set Listings" (the rd field is bits 11 to 7, rs1 bits 19 to 15
 * and rs2 bits 24 to 20).
 */
#define T_R_TPREL_HI20		29U
#define T_R_TPREL_LO12_I	30U
#define T_R_TPREL_ADD		32U
#define F_RD			((uint32_t)0x1FU << 7)
#define F_RS1			((uint32_t)0x1FU << 15)
#define F_RS2			((uint32_t)0x1FU << 20)

/* The names of the MIR opcodes, indexed by the opcode. */
static const char *const opcode_names[RV_OP_LIMIT] = {
	"?",
	"MV", "LI", "LUI", "LA",
	"ADD", "ADDW", "SUB", "SUBW", "AND", "OR", "XOR",
	"SLL", "SLLW", "SRL", "SRLW", "SRA", "SRAW", "SLT", "SLTU",
	"ADDI", "ADDIW", "ANDI", "ORI", "XORI", "SLTI", "SLTIU",
	"SLLI", "SLLIW", "SRLI", "SRLIW", "SRAI", "SRAIW",
	"MUL", "MULW", "DIV", "DIVU", "DIVW", "DIVUW", "REM", "REMU", "REMW", "REMUW",
	"LB", "LH", "LW", "LD", "LBU", "LHU", "LWU",
	"SB", "SH", "SW", "SD",
	"SLOTADDR",
	"BCC", "J", "JMP_TABLE", "JT_TARGET", "CALL", "CALLR", "RET",
	"SUB_SP", "ALLOCA_ADDR",
	"FLW", "FLD", "FSW", "FSD",
	"FMV_S", "FMV_D", "FNEG_S", "FNEG_D",
	"FADD_S", "FADD_D", "FSUB_S", "FSUB_D", "FMUL_S", "FMUL_D", "FDIV_S", "FDIV_D",
	"FEQ_S", "FEQ_D", "FLT_S", "FLT_D", "FLE_S", "FLE_D",
	"FCVT_S_D", "FCVT_D_S",
	"FCVT_W_S", "FCVT_WU_S", "FCVT_L_S", "FCVT_LU_S",
	"FCVT_W_D", "FCVT_WU_D", "FCVT_L_D", "FCVT_LU_D",
	"FCVT_S_W", "FCVT_S_WU", "FCVT_S_L", "FCVT_S_LU",
	"FCVT_D_W", "FCVT_D_WU", "FCVT_D_L", "FCVT_D_LU",
	"FMV_X_W", "FMV_X_D", "FMV_W_X", "FMV_D_X",
	"SP_SAVE", "SP_RESTORE",
	"LR", "SC", "AMO", "FENCE", "CAS", "ATOMIC_SUBWORD",
	"TLS_LE", "TLS_IE", "TLS_GD",
	"ASM", "TRAP", "MULHU", "MULH"
};

/* The ABI names of the physical registers, indexed by the register number of the target (x0 is 1, f0 is 33). */
static const char *const register_names[RV_REG_LIMIT] = {
	"?",
	"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
	"s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
	"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
	"s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
	"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7",
	"fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
	"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
	"fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
};

/* One IR module under test: the module, the arena of the machine function and the diagnostics. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	struct ir_func *ir;
	int parsed;
	int lowered;
};

/* One instruction word to look for in an object: the bits of mask must equal the bits of value. */
struct word_pattern {
	uint32_t value;
	uint32_t mask;
};

/* The scratch file the assembler's messages are written to, opened on first use. */
static FILE *diagnostic_stream;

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
	static const char *const condition_names[8] = { "EQ", "NE", "?", "?", "LT", "GE", "LTU", "GEU" };
	const struct cg_operand *operand;
	const struct ir_symbol *symbol;
	const char *reference;
	unsigned long packed;

	operand = &inst->op[position];

	/* The condition of a branch, the mask of a return and the packed registers of a call are not plain numbers. */
	if (operand->kind == CG_OPD_IMM && inst->opcode == RV_BCC && position == 0) {
		zc_buf_puts(out, condition_names[operand->u.imm & 7]);
		return;
	}

	if (operand->kind == CG_OPD_IMM && inst->opcode == RV_RET) {
		zc_buf_printf(out, "mask=%ld", (long)operand->u.imm);
		return;
	}

	if (operand->kind == CG_OPD_IMM && (inst->opcode == RV_CALL || inst->opcode == RV_CALLR)) {
		packed = (unsigned long)operand->u.imm;
		zc_buf_printf(out, "{gp=%lu fp=%lu stack=%lu}", packed & 15UL, (packed >> 4) & 15UL, packed >> 8);
		return;
	}

	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		print_register(out, operand->u.reg);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "$%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		zc_buf_putc(out, '[');
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(out, "slot%ld", (long)operand->u.mem.slot);
		else
			print_register(out, operand->u.mem.base);

		zc_buf_printf(out, "%+ld].%u", (long)operand->u.mem.disp, operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		reference = "pcrel";
		if (operand->u.sym.ref == CG_REF_CALL)
			reference = "call";
		else if (operand->u.sym.ref == CG_REF_TLS_LE)
			reference = "tls_le";
		else if (operand->u.sym.ref == CG_REF_TLS_IE)
			reference = "tls_ie";
		else if (operand->u.sym.ref == CG_REF_TLS_GD)
			reference = "tls_gd";

		zc_buf_printf(out, "$%s", symbol->name);
		if (operand->u.sym.addend != 0)
			zc_buf_printf(out, "%+ld", (long)operand->u.sym.addend);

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

/* Parses IR text into a fresh module of the riscv64 target; the lines end with NULL. */
static void
fixture_parse(
	struct fixture *fx,
	const char *const *lines,
	int shared)
{
	struct zc_buf text;
	int status;

	/* Starts the diagnostics, the module and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_rv_c17", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_riscv64, &fx->diag);
	fx->module.may_be_shared = shared;

	/* Reads the text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &fx->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status == 0)
		fx->parsed = 1;
}

/* Lowers the named function, builds its flow graph and checks the machine rules of the result. */
static void
fixture_lower(
	struct fixture *fx,
	const char *name)
{
	uint32_t symbol;
	int status;

	/* Finds the function. */
	symbol = ir_symbol_find(&fx->module, name);
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return;

	/* Lowers it as the code generator would. */
	fx->ir = ir_symbol_at(&fx->module, symbol)->func;
	cg_func_init(&fx->func, &fx->arena, name);
	status = rv_lower_function(&fx->func, &fx->module, fx->ir, &fx->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fx->lowered = 1;

	/* The machine function must satisfy the rules every target's output satisfies. */
	cg_func_compute_cfg(&fx->func, &rv_cg_target_ops);
	status = cg_verify(&fx->func, &rv_cg_target_ops, 0, &fx->diag);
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

/* Lowers a function and compares its machine code with the expected lines. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	int shared,
	const char *function,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lowers the function. */
	fixture_parse(&fx, ir_lines, shared);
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

/* Opens the scratch file the assembler's messages go to, once. */
static void
open_diagnostic_stream(void)
{
	/* The first call makes the file; the later ones reuse it. */
	if (diagnostic_stream == NULL)
		diagnostic_stream = tmpfile();
}

/*
 * Compiles the IR text to an object: the instruction selection, the allocation and the text of the
 * code generator, then the assembler.  Returns 1 and the object, or 0 after a failed check.
 */
static int
compile_object(
	const char *name,
	const char *const *ir_lines,
	int shared,
	struct zc_obj *obj)
{
	struct fixture fx;
	struct zc_buf text;
	struct zc_diag diag;
	int status;
	int built;

	/* The module, from the text. */
	built = 0;
	fixture_parse(&fx, ir_lines, shared);
	if (!fx.parsed) {
		fixture_close(&fx);
		return 0;
	}

	/* The code generator writes the assembly text of the whole module. */
	zc_buf_init(&text);
	status = cg_compile_with(&fx.module, &rv_cg_target_ops, 0, &text, &fx.diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* The assembler of this tool set turns the text into the object. */
		open_diagnostic_stream();
		zc_diag_init(&diag, "test_rv_c17", diagnostic_stream);
		zc_obj_init(obj, &zc_target_riscv64);
		status = as_assemble_ops("c17.s", (const char *)text.data, text.length, &zc_target_riscv64, &rv_as_target_ops, obj, &diag);
		check_count++;
		if (status != 0 || diag.error_count != 0) {
			printf("  case %s did not assemble\n", name);
			check_fail(__FILE__, __LINE__, "the emitted text assembles");
			zc_obj_free(obj);
		} else {
			built = 1;
		}
	}

	zc_buf_free(&text);
	fixture_close(&fx);

	/* Succeeded when the object was made. */
	return built;
}

/* Returns the text section of an assembled object. */
static const struct zc_obj_section *
text_section(
	const struct zc_obj *obj)
{
	uint32_t index;

	/* The assembler always creates it. */
	index = zc_obj_find_section(obj, ".text");
	return zc_obj_section_at(obj, index);
}

/* Returns the instruction word at a word index of a section, least significant byte first. */
static uint32_t
word_at(
	const struct zc_obj_section *section,
	size_t index)
{
	const unsigned char *bytes;

	/* The four bytes of the word, the first being the lowest. */
	bytes = (const unsigned char *)section->data.data + index * 4;
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Tells whether the word at an index matches a pattern: 1 or 0. */
static int
word_matches(
	const struct zc_obj_section *section,
	size_t index,
	const struct word_pattern *pattern)
{
	/* The bits the mask names must be the bits of the value. */
	if ((word_at(section, index) & pattern->mask) == (pattern->value & pattern->mask))
		return 1;

	return 0;
}

/* Returns the word index of the first run of consecutive words that match the patterns from a start index, or -1. */
static long
find_sequence(
	const struct zc_obj_section *section,
	size_t start,
	const struct word_pattern *patterns,
	unsigned count)
{
	size_t total;
	size_t index;
	unsigned number;
	int all;

	/* Tries every position where the whole run still fits. */
	total = (size_t)(section->data.length / 4);
	for (index = start;
	     index + count <= total;
	     index++) {
		all = 1;
		for (number = 0;
		     number < count && all;
		     number++) {
			if (!word_matches(section, index + number, &patterns[number]))
				all = 0;
		}

		if (all)
			return (long)index;
	}

	/* No such run. */
	return -1;
}

/* Counts the words of a section that match a pattern. */
static unsigned
count_words(
	const struct zc_obj_section *section,
	const struct word_pattern *pattern)
{
	size_t total;
	size_t index;
	unsigned count;

	/* Looks at every word. */
	count = 0;
	total = (size_t)(section->data.length / 4);
	for (index = 0;
	     index < total;
	     index++) {
		if (word_matches(section, index, pattern))
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/* Finds the relocation at a byte offset of a section, or NULL. */
static const struct zc_obj_reloc *
reloc_at(
	const struct zc_obj_section *section,
	uint64_t offset)
{
	const struct zc_obj_reloc *reloc;
	size_t index;

	/* Looks through the relocations for the offset. */
	for (index = 0;
	     index < section->relocs.count;
	     index++) {
		reloc = (const struct zc_obj_reloc *)zc_vec_at(&section->relocs, index);
		if (reloc->offset == offset)
			return reloc;
	}

	return NULL;
}

/* Checks that the relocation at a word index has a type, a symbol name and an addend. */
static void
check_reloc(
	const struct zc_obj *obj,
	const struct zc_obj_section *section,
	size_t word_index,
	uint32_t type,
	const char *symbol_name,
	int64_t addend)
{
	const struct zc_obj_reloc *reloc;

	/* The relocation must exist; then its three fields are compared. */
	reloc = reloc_at(section, (uint64_t)word_index * 4);
	CHECK(reloc != NULL);
	if (reloc == NULL)
		return;

	CHECK_U64(reloc->type, type);
	CHECK_STR(zc_obj_symbol_at(obj, reloc->symbol)->name, symbol_name);
	CHECK_I64(reloc->addend, addend);
}

/* Returns the register number of the field of a word at a bit position. */
static unsigned
field_of(
	uint32_t word,
	unsigned shift)
{
	/* A register field is five bits wide. */
	return (unsigned)((word >> shift) & 31U);
}

/*
 * The atomic loads and stores in every order, and the fences, as machine code.
 *
 * Values referenced: [RVISA] Table "Mappings from C/C++ primitives to RISC-V primitives" (the
 * loads, stores and fences of each memory order) and "Memory-Ordering Instructions" (FENCE: fm in
 * bits 31 to 28, predecessor 27 to 24, successor 23 to 20; the set bits i 8, o 4, r 2, w 1).
 */
static void
test_rv_c17_atomics_machine_code(void)
{
	static const char *const load_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] relaxed",
		"  v3 = atomic.load.i32 [v1] acquire",
		"  v4 = atomic.load.i32 [v1] consume",
		"  v5 = atomic.load.i32 [v1] seq_cst",
		"  v6 = atomic.load.i8 [v1] seq_cst",
		"  v7 = atomic.load.i64 [v1] acquire",
		"  ret v2",
		"}",
		NULL
	};
	/* fence r,rw: predecessor 0010, successor 0011, so the field is 0x23 = 35; fence rw,rw is 0x33 = 51. */
	static const char *const load_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LW v1, [v0+0].4",
		"1: LW v2, [v0+0].4",
		"1: FENCE $35",
		"1: LW v3, [v0+0].4",
		"1: FENCE $35",
		"1: FENCE $51",
		"1: LW v4, [v0+0].4",
		"1: FENCE $35",
		"1: FENCE $51",
		"1: LB v5, [v0+0].1",
		"1: FENCE $35",
		"1: LD v6, [v0+0].8",
		"1: FENCE $35",
		"1: MV %a0, v1",
		"1: RET mask=1",
		NULL
	};
	static const char *const store_ir[] = {
		"func $f global (i64 v1, i32 v2, i64 v3, i8 v4) -> void {",
		"b0:",
		"  atomic.store.i32 [v1], v2 relaxed",
		"  atomic.store.i32 [v1], v2 release",
		"  atomic.store.i32 [v1], v2 seq_cst",
		"  atomic.store.i8 [v1], v4 release",
		"  atomic.store.i64 [v1], v3 seq_cst",
		"  atomic.store.i32 [v1], 5 release",
		"  atomic.store.i32 [v1], 0 release",
		"  ret",
		"}",
		NULL
	};
	/* fence rw,w: predecessor 0011, successor 0001, so the field is 0x31 = 49. */
	static const char *const store_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: MV v3, %a3",
		"0: SLLI v3, v3, $56",
		"0: SRAI v3, v3, $56",
		"0: J b1",
		"1: SW [v0+0].4, v1",
		"1: FENCE $49",
		"1: SW [v0+0].4, v1",
		"1: FENCE $49",
		"1: SW [v0+0].4, v1",
		"1: FENCE $49",
		"1: SB [v0+0].1, v3",
		"1: FENCE $49",
		"1: SD [v0+0].8, v2",
		"1: LI v4, $5",
		"1: FENCE $49",
		"1: SW [v0+0].4, v4",
		"1: FENCE $49",
		"1: SW [v0+0].4, %zero",
		"1: RET mask=0",
		NULL
	};
	static const char *const fence_ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence relaxed",
		"  fence acquire",
		"  fence consume",
		"  fence release",
		"  fence acq_rel",
		"  fence seq_cst",
		"  fence.signal seq_cst",
		"  ret",
		"}",
		NULL
	};
	/* fence.tso is fm 1000 with the sets rw,rw, so the field is 0x833 = 2099. */
	static const char *const fence_expected[] = {
		"0: J b1",
		"1: FENCE $35",
		"1: FENCE $35",
		"1: FENCE $49",
		"1: FENCE $2099",
		"1: FENCE $51",
		"1: RET mask=0",
		NULL
	};

	/* A load is the load alone when relaxed, followed by fence r,rw for the stronger orders, and preceded by fence rw,rw for seq_cst. */
	expect_function("atomic loads", load_ir, 0, "f", load_expected);

	/* A store is the store alone when relaxed and preceded by fence rw,w otherwise; a zero is the zero register. */
	expect_function("atomic stores", store_ir, 0, "f", store_expected);

	/* A relaxed fence and a signal fence make nothing. */
	expect_function("fences", fence_ir, 0, "f", fence_expected);
}

/*
 * The immediate of an AMO is the ordering bits (aq 2, rl 4), the funct5 field shifted up by 3 (add 0,
 * swap 1, xor 4, or 8, and 12), and 1 for a doubleword.
 */
static void
test_rv_c17_atomics_rmw_code(void)
{
	static const char *const rmw_ir[] = {
		"func $f global (i64 v1, i32 v2, i64 v3) -> void {",
		"b0:",
		"  v4 = atomic.rmw.add.i32 [v1], v2 relaxed",
		"  v5 = atomic.rmw.add.i32 [v1], v2 acquire",
		"  v6 = atomic.rmw.add.i64 [v1], v3 release",
		"  v7 = atomic.rmw.xchg.i32 [v1], v2 acq_rel",
		"  v8 = atomic.rmw.and.i64 [v1], v3 seq_cst",
		"  v9 = atomic.rmw.or.i32 [v1], v2 seq_cst",
		"  v10 = atomic.rmw.xor.i64 [v1], v3 relaxed",
		"  v11 = atomic.rmw.sub.i32 [v1], v2 seq_cst",
		"  v12 = atomic.rmw.sub.i64 [v1], v3 acquire",
		"  ret",
		"}",
		NULL
	};
	/* The IR registers v1 to v12 are v0 to v11; the two negated values are the first temporaries v12 and v13. */
	static const char *const rmw_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: J b1",
		"1: AMO v3, v0, v1, $0",
		"1: AMO v4, v0, v1, $2",
		"1: AMO v5, v0, v2, $5",
		"1: AMO v6, v0, v1, $14",
		"1: AMO v7, v0, v2, $103",
		"1: AMO v8, v0, v1, $70",
		"1: AMO v9, v0, v2, $33",
		"1: SUBW v12, %zero, v1",
		"1: AMO v10, v0, v12, $6",
		"1: SUB v13, %zero, v2",
		"1: AMO v11, v0, v13, $3",
		"1: RET mask=0",
		NULL
	};

	/* Each operation and order has the funct5 and ordering bits of the table, the width bit for a doubleword, and a subtraction adds the negated value. */
	expect_function("atomic read-modify-write", rmw_ir, 0, "f", rmw_expected);
}

/*
 * The compare and exchange: the expected value is read into t1, the desired value is in t2 unless it
 * is zero, the loop leaves the old value, and a failure writes it over the expected value.
 */
static void
test_rv_c17_atomics_cmpxchg_code(void)
{
	static const char *const cas_ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const cas_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: J b1",
		"1: LD %t1, [v1+0].8",
		"1: MV %t2, v2",
		"1: CAS v4, v0, %t1, %t2",
		"1: SUB v5, v4, %t1",
		"1: SLTIU v3, v5, $1",
		"1: BCC NE, v3, %zero, b3",
		"1: J b2",
		"2: SD [v1+0].8, v4",
		"2: J b3",
		"3: MV %a0, v3",
		"3: RET mask=1",
		NULL
	};
	static const char *const zero_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i32 [v1], [v2], 0 acquire relaxed",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LW %t1, [v1+0].4",
		"1: CAS v3, v0, %t1, %zero",
		"1: SUB v4, v3, %t1",
		"1: SLTIU v2, v4, $1",
		"1: BCC NE, v2, %zero, b3",
		"1: J b2",
		"2: SW [v1+0].4, v3",
		"2: J b3",
		"3: MV %a0, v2",
		"3: RET mask=1",
		NULL
	};
	struct fixture fx;
	const struct cg_inst *swap;

	/* The doubleword exchange with a register as the desired value. */
	expect_function("cmpxchg doubleword", cas_ir, 0, "f", cas_expected);

	/* The word exchange with a zero desired value uses the zero register and no copy. */
	expect_function("cmpxchg word zero", zero_ir, 0, "f", zero_expected);

	/* The old value of a word loop is a four-byte register operand, which selects lr.w and sc.w. */
	fixture_parse(&fx, zero_ir, 0);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			swap = cg_inst_at(cg_block_at(&fx.func, 1), 1);
			CHECK_U64(swap->opcode, RV_CAS);
			CHECK_U64(swap->op[0].size, 4);
		}
	}

	fixture_close(&fx);
}

/* Checks the words the atomic loads, stores and fences become in an object. */
static void
test_rv_c17_atomics_object_words(void)
{
	static const char *const load_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] seq_cst",
		"  ret v2",
		"}",
		"func $g global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = atomic.load.i64 [v1] acquire",
		"  ret v2",
		"}",
		"func $h global (i64 v1) -> i8 {",
		"b0:",
		"  v2 = atomic.load.i8 [v1] relaxed",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const store_ir[] = {
		"func $f global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  atomic.store.i32 [v1], v2 seq_cst",
		"  ret",
		"}",
		"func $g global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  atomic.store.i8 [v1], v2 release",
		"  ret",
		"}",
		"func $h global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  atomic.store.i64 [v1], v2 relaxed",
		"  ret",
		"}",
		"func $i global () -> void {",
		"b0:",
		"  fence acq_rel",
		"  fence acquire",
		"  fence release",
		"  fence seq_cst",
		"  ret",
		"}",
		NULL
	};
	/*
	 * fence rw,rw: fm 0000 pred 0011 succ 0011 is the field 0x033, the word 0x0330000F (opcode 0001111);
	 * fence r,rw 0x023; fence rw,w 0x031; fence.tso fm 1000 with rw,rw is 0x833.
	 * lw: imm 0, funct3 010, opcode 0000011 = 0x00002003; ld funct3 011 = 0x00003003; lb funct3 000 = 0x00000003.
	 * sw: imm 0, funct3 010, opcode 0100011 = 0x00002023; sb 0x00000023.
	 */
	static const struct word_pattern seq_cst_load[3] = {
		{ 0x0330000FU, 0xFFFFFFFFU },
		{ 0x00002003U, ~(F_RD | F_RS1) },
		{ 0x0230000FU, 0xFFFFFFFFU }
	};
	static const struct word_pattern acquire_load[2] = {
		{ 0x00003003U, ~(F_RD | F_RS1) },
		{ 0x0230000FU, 0xFFFFFFFFU }
	};
	static const struct word_pattern relaxed_byte_load = { 0x00000003U, ~(F_RD | F_RS1) };
	static const struct word_pattern fence_read_rw = { 0x0230000FU, 0xFFFFFFFFU };
	static const struct word_pattern fence_rw_rw = { 0x0330000FU, 0xFFFFFFFFU };
	static const struct word_pattern fence_rw_w = { 0x0310000FU, 0xFFFFFFFFU };
	static const struct word_pattern fence_tso = { 0x8330000FU, 0xFFFFFFFFU };
	static const struct word_pattern seq_cst_store[2] = {
		{ 0x0310000FU, 0xFFFFFFFFU },
		{ 0x00002023U, ~(F_RS1 | F_RS2) }
	};
	static const struct word_pattern release_byte_store[2] = {
		{ 0x0310000FU, 0xFFFFFFFFU },
		{ 0x00000023U, ~(F_RS1 | F_RS2) }
	};
	struct zc_obj obj;
	const struct zc_obj_section *text;

	/* The loads: fence rw,rw, lw and fence r,rw; ld and fence r,rw; a relaxed byte load with no fence of its own. */
	if (compile_object("loads", load_ir, 0, &obj)) {
		text = text_section(&obj);
		CHECK(find_sequence(text, 0, seq_cst_load, 3) >= 0);
		CHECK(find_sequence(text, 0, acquire_load, 2) >= 0);
		CHECK_U64(count_words(text, &relaxed_byte_load), 1);

		/* Two functions have a fence r,rw after the load and one has the full fence before it; the relaxed function has none. */
		CHECK_U64(count_words(text, &fence_read_rw), 2);
		CHECK_U64(count_words(text, &fence_rw_rw), 1);
		zc_obj_free(&obj);
	}

	/* The stores and the fences. */
	if (compile_object("stores", store_ir, 0, &obj)) {
		text = text_section(&obj);
		CHECK(find_sequence(text, 0, seq_cst_store, 2) >= 0);
		CHECK(find_sequence(text, 0, release_byte_store, 2) >= 0);

		/* Two ordered stores and the release fence of the fence function have a fence rw,w each; the relaxed store has none. */
		CHECK_U64(count_words(text, &fence_rw_w), 3);
		CHECK_U64(count_words(text, &fence_tso), 1);
		CHECK_U64(count_words(text, &fence_read_rw), 1);
		CHECK_U64(count_words(text, &fence_rw_rw), 1);
		zc_obj_free(&obj);
	}
}

/* Checks the words of the AMO instructions in an object. */
static void
test_rv_c17_atomics_amo_words(void)
{
	static const char *const rmw_ir[] = {
		"func $f1 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $f2 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i32 [v1], v2 relaxed",
		"  ret v3",
		"}",
		"func $f3 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i32 [v1], v2 acquire",
		"  ret v3",
		"}",
		"func $f4 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i32 [v1], v2 release",
		"  ret v3",
		"}",
		"func $f5 global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.add.i64 [v1], v2 acq_rel",
		"  ret v3",
		"}",
		"func $f6 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.xchg.i32 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $f7 global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.and.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $f8 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.or.i32 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $f9 global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.xor.i64 [v1], v2 relaxed",
		"  ret v3",
		"}",
		"func $f10 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.sub.i32 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		NULL
	};
	/*
	 * An AMO word is funct5 (bits 31 to 27), aq (26), rl (25), rs2, rs1, funct3 (14 to 12), rd, opcode 0101111 = 0x2F.
	 * add is funct5 00000, swap 00001, xor 00100, or 01000, and 01100; the word has funct3 010 and the doubleword 011.
	 * amoadd.w.aqrl: bits 31 to 25 are 0000011, so 0x06000000 | 0x2000 | 0x2F = 0x0600202F.
	 * relaxed adds nothing (0x0000202F), acquire sets aq (0x0400202F), release sets rl (0x0200202F).
	 * amoadd.d.aqrl is 0x0600302F; amoswap.w.aqrl: funct5 00001 puts bit 27 on, 0x0E00202F;
	 * amoand.d.aqrl: funct5 01100 is 0x60000000, 0x6600302F; amoor.w.aqrl: funct5 01000 is 0x40000000, 0x4600202F;
	 * amoxor.d (relaxed): funct5 00100 is 0x20000000, 0x2000302F.
	 */
	static const struct word_pattern add_w_aqrl = { 0x0600202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern add_w = { 0x0000202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern add_w_aq = { 0x0400202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern add_w_rl = { 0x0200202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern add_d_aqrl = { 0x0600302FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern swap_w_aqrl = { 0x0E00202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern and_d_aqrl = { 0x6600302FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern or_w_aqrl = { 0x4600202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern xor_d = { 0x2000302FU, ~(F_RD | F_RS1 | F_RS2) };
	/* subw rd, zero, rs2: funct7 0100000, rs1 0, funct3 000, opcode 0111011 = 0x4000003B. */
	static const struct word_pattern negate_then_add[2] = {
		{ 0x4000003BU, ~(F_RD | F_RS2) },
		{ 0x0600202FU, ~(F_RD | F_RS1 | F_RS2) }
	};
	struct zc_obj obj;
	const struct zc_obj_section *text;

	/* Every AMO of the module is one instruction: the word or doubleword form with the order bits of its table row. */
	if (compile_object("amo", rmw_ir, 0, &obj)) {
		text = text_section(&obj);

		/* add.w is seen with all four orderings: seq_cst twice (add and sub), relaxed, acquire and release once. */
		CHECK_U64(count_words(text, &add_w_aqrl), 2);
		CHECK_U64(count_words(text, &add_w), 1);
		CHECK_U64(count_words(text, &add_w_aq), 1);
		CHECK_U64(count_words(text, &add_w_rl), 1);
		CHECK_U64(count_words(text, &add_d_aqrl), 1);
		CHECK_U64(count_words(text, &swap_w_aqrl), 1);
		CHECK_U64(count_words(text, &and_d_aqrl), 1);
		CHECK_U64(count_words(text, &or_w_aqrl), 1);
		CHECK_U64(count_words(text, &xor_d), 1);

		/* The subtraction negates the operand with subw and then adds. */
		CHECK(find_sequence(text, 0, negate_then_add, 2) >= 0);
		zc_obj_free(&obj);
	}
}

/* Checks the load-reserved, store-conditional loop of the compare and exchange in an object. */
static void
test_rv_c17_atomics_cas_words(void)
{
	static const char *const cas_ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		"func $g global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i32 [v1], [v2], 0 release relaxed",
		"  ret v3",
		"}",
		NULL
	};
	/*
	 * lr.d.aqrl: funct5 00010, aq, rl, rs2 0, funct3 011: 0x10000000 | 0x06000000 | 0x3000 | 0x2F = 0x1600302F.
	 * bne old, t1, +12: B-type, rs2 = x6, funct3 001, the offset 12 = 0b1100 puts imm[4:1] = 0110 in bits 11 to 8:
	 *   (6 << 20) | (1 << 12) | (6 << 8) | 0x63 = 0x00601663.
	 * sc.d.rl t4, t2, (rs1): funct5 00011, aq 0, rl 1, rs2 = x7, funct3 011, rd = x29:
	 *   0x1A000000 | (7 << 20) | 0x3000 | (29 << 7) | 0x2F = 0x1A703EAF.
	 * bnez t4, -12 is bne x29, x0, -12: the offset 0x1FF4 gives imm[12] = 1, imm[10:5] = 111111, imm[4:1] = 1010, imm[11] = 1:
	 *   0x80000000 | 0x7E000000 | (29 << 15) | (1 << 12) | (0xA << 8) | (1 << 7) | 0x63 = 0xFE0E9AE3.
	 * sub rd, rs1, t1: funct7 0100000, rs2 = x6: 0x40000033 | (6 << 20) = 0x40600033.
	 * sltiu rd, rs1, 1: imm 1, funct3 011, opcode 0010011 = 0x00103013.
	 */
	static const struct word_pattern doubleword_loop[6] = {
		{ 0x1600302FU, ~(F_RD | F_RS1) },
		{ 0x00601663U, ~F_RS1 },
		{ 0x1A703EAFU, ~F_RS1 },
		{ 0xFE0E9AE3U, 0xFFFFFFFFU },
		{ 0x40600033U, ~(F_RD | F_RS1) },
		{ 0x00103013U, ~(F_RD | F_RS1) }
	};
	/* The word loop with a zero desired value: lr.w.aqrl (funct3 010), the same bne, and sc.w.rl t4, zero, (rs1) (rs2 = x0, funct3 010: 0x1A002EAF). */
	static const struct word_pattern word_loop[4] = {
		{ 0x1600202FU, ~(F_RD | F_RS1) },
		{ 0x00601663U, ~F_RS1 },
		{ 0x1A002EAFU, ~F_RS1 },
		{ 0xFE0E9AE3U, 0xFFFFFFFFU }
	};
	struct zc_obj obj;
	const struct zc_obj_section *text;

	/* The doubleword loop with the old value subtracted and set to 0 or 1; the word loop of the second function. */
	if (compile_object("cas", cas_ir, 0, &obj)) {
		text = text_section(&obj);
		CHECK(find_sequence(text, 0, doubleword_loop, 6) >= 0);
		CHECK(find_sequence(text, 0, word_loop, 4) >= 0);
		zc_obj_free(&obj);
	}
}

/*
 * The byte and halfword read-modify-write and compare and exchange: an add, a subtraction and an exchange
 * use the loop of the sub-word pseudo-instruction on t0 to t2; an and, an or and an xor are one AMO on the
 * aligned word; the result is the old field cut out of the word and put in the canonical form.
 */
static void
test_rv_c17_atomics_subword_code(void)
{
	static const char *const add_ir[] = {
		"func $f global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.add.i8 [v1], v2 relaxed",
		"  ret",
		"}",
		NULL
	};
	static const char *const add_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $56",
		"0: SRAI v1, v1, $56",
		"0: J b1",
		"1: ANDI v3, v0, $3",
		"1: SLLI v3, v3, $3",
		"1: MV %t1, v0",
		"1: MV %t2, v1",
		"1: ATOMIC_SUBWORD %t0, %t1, %t2, $0",
		"1: MV v4, %t0",
		"1: SRL v2, v4, v3",
		"1: SLLI v2, v2, $56",
		"1: SRAI v2, v2, $56",
		"1: RET mask=0",
		NULL
	};
	static const char *const subtract_ir[] = {
		"func $f global (i64 v1, i16 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.sub.i16 [v1], v2 acquire",
		"  v4 = atomic.rmw.xchg.i16 [v1], v2 seq_cst",
		"  ret",
		"}",
		NULL
	};
	/* The subtraction adds the negated value (acquire is bit 2: the immediate is 2); the exchange has funct5 1, so 1 << 3 | both bits = 14. */
	static const char *const subtract_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $48",
		"0: SRAI v1, v1, $48",
		"0: J b1",
		"1: SUB v4, %zero, v1",
		"1: ANDI v5, v0, $3",
		"1: SLLI v5, v5, $3",
		"1: MV %t1, v0",
		"1: MV %t2, v4",
		"1: ATOMIC_SUBWORD %t0, %t1, %t2, $2",
		"1: MV v6, %t0",
		"1: SRL v2, v6, v5",
		"1: SLLI v2, v2, $48",
		"1: SRAI v2, v2, $48",
		"1: ANDI v7, v0, $3",
		"1: SLLI v7, v7, $3",
		"1: MV %t1, v0",
		"1: MV %t2, v1",
		"1: ATOMIC_SUBWORD %t0, %t1, %t2, $14",
		"1: MV v8, %t0",
		"1: SRL v3, v8, v7",
		"1: SLLI v3, v3, $48",
		"1: SRAI v3, v3, $48",
		"1: RET mask=0",
		NULL
	};
	static const char *const bits_ir[] = {
		"func $f global (i64 v1, i8 v2, i16 v3) -> void {",
		"b0:",
		"  v4 = atomic.rmw.and.i8 [v1], v2 relaxed",
		"  v5 = atomic.rmw.or.i16 [v1], v3 release",
		"  v6 = atomic.rmw.xor.i8 [v1], v2 acq_rel",
		"  ret",
		"}",
		NULL
	};
	/* The AMO immediates: and is funct5 12 << 3 = 96; or is 8 << 3 = 64 with the release bit 4 = 68; xor is 4 << 3 = 32 with both bits 6 = 38. */
	static const char *const bits_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: SLLI v1, v1, $56",
		"0: SRAI v1, v1, $56",
		"0: MV v2, %a2",
		"0: SLLI v2, v2, $48",
		"0: SRAI v2, v2, $48",
		"0: J b1",
		"1: ANDI v6, v0, $3",
		"1: SLLI v6, v6, $3",
		"1: ANDI v7, v0, $-4",
		"1: XORI v10, v1, $-1",
		"1: ANDI v8, v10, $255",
		"1: SLL v9, v8, v6",
		"1: XORI v9, v9, $-1",
		"1: AMO v11, v7, v9, $96",
		"1: SRL v3, v11, v6",
		"1: SLLI v3, v3, $56",
		"1: SRAI v3, v3, $56",
		"1: ANDI v12, v0, $3",
		"1: SLLI v12, v12, $3",
		"1: ANDI v13, v0, $-4",
		"1: SLLI v14, v2, $48",
		"1: SRLI v14, v14, $48",
		"1: SLL v15, v14, v12",
		"1: AMO v16, v13, v15, $68",
		"1: SRL v4, v16, v12",
		"1: SLLI v4, v4, $48",
		"1: SRAI v4, v4, $48",
		"1: ANDI v17, v0, $3",
		"1: SLLI v17, v17, $3",
		"1: ANDI v18, v0, $-4",
		"1: ANDI v19, v1, $255",
		"1: SLL v20, v19, v17",
		"1: AMO v21, v18, v20, $38",
		"1: SRL v5, v21, v17",
		"1: SLLI v5, v5, $56",
		"1: SRAI v5, v5, $56",
		"1: RET mask=0",
		NULL
	};
	static const char *const swap_ir[] = {
		"func $f global (i64 v1, i64 v2, i16 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i16 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const swap_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: MV v2, %a2",
		"0: SLLI v2, v2, $48",
		"0: SRAI v2, v2, $48",
		"0: J b1",
		"1: LH v4, [v1+0].2",
		"1: ANDI v5, v0, $3",
		"1: SLLI v5, v5, $3",
		"1: MV %t0, v4",
		"1: MV %t1, v0",
		"1: MV %t2, v2",
		"1: ATOMIC_SUBWORD %t0, %t1, %t2",
		"1: MV v6, %t0",
		"1: SRL v7, v6, v5",
		"1: SLLI v7, v7, $48",
		"1: SRAI v7, v7, $48",
		"1: SUB v8, v7, v4",
		"1: SLTIU v3, v8, $1",
		"1: BCC NE, v3, %zero, b3",
		"1: J b2",
		"2: SH [v1+0].2, v7",
		"2: J b3",
		"3: MV %a0, v3",
		"3: RET mask=1",
		NULL
	};
	static const char *const zero_ir[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i8 [v1], [v2], 0 acquire relaxed",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const zero_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: LB v3, [v1+0].1",
		"1: ANDI v4, v0, $3",
		"1: SLLI v4, v4, $3",
		"1: MV %t0, v3",
		"1: MV %t1, v0",
		"1: MV %t2, %zero",
		"1: ATOMIC_SUBWORD %t0, %t1, %t2",
		"1: MV v5, %t0",
		"1: SRL v6, v5, v4",
		"1: SLLI v6, v6, $56",
		"1: SRAI v6, v6, $56",
		"1: SUB v7, v6, v3",
		"1: SLTIU v2, v7, $1",
		"1: BCC NE, v2, %zero, b3",
		"1: J b2",
		"2: SB [v1+0].1, v6",
		"2: J b3",
		"3: MV %a0, v2",
		"3: RET mask=1",
		NULL
	};

	/* A byte add: the loop on t0 to t2, with the old field cut out of the word and made canonical. */
	expect_function("byte add", add_ir, 0, "f", add_expected);

	/* A halfword subtraction negates the value and adds; an exchange is the same loop with funct5 1. */
	expect_function("halfword subtract and exchange", subtract_ir, 0, "f", subtract_expected);

	/* An and has ones outside the field (the complement of the zero-extended complement); an or and an xor have zeros there. */
	expect_function("and or xor", bits_ir, 0, "f", bits_expected);

	/* The compare and exchange has the expected value read from its object, the new value copied even when it is zero, and the write-back of the old field. */
	expect_function("halfword compare and exchange", swap_ir, 0, "f", swap_expected);
	expect_function("byte compare and exchange with zero", zero_ir, 0, "f", zero_expected);
}

/* Checks the words of the byte and halfword atomics in an object: the loops are on the fixed registers, so the words are known whole. */
static void
test_rv_c17_atomics_subword_words(void)
{
	static const char *const subword_ir[] = {
		"func $f1 global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.add.i8 [v1], v2 relaxed",
		"  ret",
		"}",
		"func $f2 global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.xchg.i8 [v1], v2 acquire",
		"  ret",
		"}",
		"func $f3 global (i64 v1, i64 v2, i16 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i16 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		"func $f4 global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.and.i8 [v1], v2 relaxed",
		"  ret",
		"}",
		"func $f5 global (i64 v1, i16 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.or.i16 [v1], v2 release",
		"  ret",
		"}",
		"func $f6 global (i64 v1, i8 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.xor.i8 [v1], v2 acq_rel",
		"  ret",
		"}",
		NULL
	};
	/*
	 * The words, from the instruction formats with t0 = x5, t1 = x6, t2 = x7, t4 = x29, t5 = x30, t6 = x31 (the same derivation
	 * as the emitter test): the front is andi t6, t1, 3; slli t6, t6, 3; andi t1, t1, -4; addi t5, zero, 255; sll t5, t5, t6; sll t2, t2, t6.
	 */
	static const struct word_pattern byte_add[13] = {
		{ 0x00337F93U, 0xFFFFFFFFU }, { 0x003F9F93U, 0xFFFFFFFFU }, { 0xFFC37313U, 0xFFFFFFFFU },
		{ 0x0FF00F13U, 0xFFFFFFFFU }, { 0x01FF1F33U, 0xFFFFFFFFU }, { 0x01F393B3U, 0xFFFFFFFFU },
		{ 0x100322AFU, 0xFFFFFFFFU }, { 0x00728FB3U, 0xFFFFFFFFU }, { 0x005FCFB3U, 0xFFFFFFFFU },
		{ 0x01EFFFB3U, 0xFFFFFFFFU }, { 0x005FCFB3U, 0xFFFFFFFFU }, { 0x19F32FAFU, 0xFFFFFFFFU },
		{ 0xFE0F94E3U, 0xFFFFFFFFU }
	};
	static const struct word_pattern byte_swap_acquire[12] = {
		{ 0x00337F93U, 0xFFFFFFFFU }, { 0x003F9F93U, 0xFFFFFFFFU }, { 0xFFC37313U, 0xFFFFFFFFU },
		{ 0x0FF00F13U, 0xFFFFFFFFU }, { 0x01FF1F33U, 0xFFFFFFFFU }, { 0x01F393B3U, 0xFFFFFFFFU },
		{ 0x140322AFU, 0xFFFFFFFFU }, { 0x0072CFB3U, 0xFFFFFFFFU }, { 0x01EFFFB3U, 0xFFFFFFFFU },
		{ 0x005FCFB3U, 0xFFFFFFFFU }, { 0x19F32FAFU, 0xFFFFFFFFU }, { 0xFE0F96E3U, 0xFFFFFFFFU }
	};
	static const struct word_pattern halfword_compare[17] = {
		{ 0x00337F93U, 0xFFFFFFFFU }, { 0x003F9F93U, 0xFFFFFFFFU }, { 0xFFC37313U, 0xFFFFFFFFU },
		{ 0x00010F37U, 0xFFFFFFFFU }, { 0xFFFF0F13U, 0xFFFFFFFFU }, { 0x01FF1F33U, 0xFFFFFFFFU },
		{ 0x01F393B3U, 0xFFFFFFFFU }, { 0x01F29EB3U, 0xFFFFFFFFU }, { 0x160322AFU, 0xFFFFFFFFU },
		{ 0x01D2CFB3U, 0xFFFFFFFFU }, { 0x01EFFFB3U, 0xFFFFFFFFU }, { 0x000F9C63U, 0xFFFFFFFFU },
		{ 0x0072CFB3U, 0xFFFFFFFFU }, { 0x01EFFFB3U, 0xFFFFFFFFU }, { 0x005FCFB3U, 0xFFFFFFFFU },
		{ 0x1BF32FAFU, 0xFFFFFFFFU }, { 0xFE0F90E3U, 0xFFFFFFFFU }
	};
	/*
	 * The AMO words on the aligned word: funct5 (and 01100, or 01000, xor 00100) << 27, aq << 26, rl << 25, funct3 010, opcode 0x2F:
	 * and relaxed 0x6000202F; or with rl 0x4000202F | 0x02000000 = 0x4200202F; xor with aq and rl 0x2000202F | 0x06000000 = 0x2600202F.
	 */
	static const struct word_pattern and_relaxed = { 0x6000202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern or_release = { 0x4200202FU, ~(F_RD | F_RS1 | F_RS2) };
	static const struct word_pattern xor_acq_rel = { 0x2600202FU, ~(F_RD | F_RS1 | F_RS2) };
	struct zc_obj obj;
	const struct zc_obj_section *text;

	/* The loops of the pseudo-instruction are found whole, and the AMOs of the bit operations once each. */
	if (compile_object("sub-word", subword_ir, 0, &obj)) {
		text = text_section(&obj);
		CHECK(find_sequence(text, 0, byte_add, 13) >= 0);
		CHECK(find_sequence(text, 0, byte_swap_acquire, 12) >= 0);
		CHECK(find_sequence(text, 0, halfword_compare, 17) >= 0);
		CHECK_U64(count_words(text, &and_relaxed), 1);
		CHECK_U64(count_words(text, &or_release), 1);
		CHECK_U64(count_words(text, &xor_acq_rel), 1);
		zc_obj_free(&obj);
	}
}

/* Counts the instructions of a function that have the opcode; sets the block and index of the first one when it is found. */
static unsigned
count_opcode(
	const struct cg_func *func,
	uint32_t opcode,
	uint32_t *block_found,
	uint32_t *index_found)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	/* Every block, every instruction. */
	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != opcode)
				continue;

			if (count == 0) {
				*block_found = block_number;
				*index_found = inst_number;
			}

			count++;
		}
	}

	/* Succeeded: the number found. */
	return count;
}

/* Checks the width of the first register of every sub-word pseudo-instruction: the printed text does not show it. */
static void
check_subword_widths(
	const struct cg_func *func,
	unsigned size,
	unsigned expected_count)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned count;

	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != RV_ATOMIC_SUBWORD)
				continue;

			CHECK_U64(inst->op[0].size, size);
			CHECK_U64(inst->op[0].u.reg, RV_X5);
			CHECK_U64(inst->op[1].u.reg, RV_X6);
			CHECK_U64(inst->op[2].u.reg, RV_X7);
			count++;
		}
	}

	CHECK_U64(count, expected_count);
}

/* Checks that the seven operations of a width make the expected pseudo-instructions: the loop for add, subtract, exchange and compare and exchange, one AMO for and, or and xor. */
static void
test_rv_c17_atomics_subword_widths(void)
{
	static const char *const byte_ir[] = {
		"func $f global (i64 v1, i64 v2, i8 v3) -> void {",
		"b0:",
		"  v4 = atomic.rmw.add.i8 [v1], v3 relaxed",
		"  v5 = atomic.rmw.sub.i8 [v1], v3 relaxed",
		"  v6 = atomic.rmw.xchg.i8 [v1], v3 relaxed",
		"  v7 = atomic.rmw.and.i8 [v1], v3 relaxed",
		"  v8 = atomic.rmw.or.i8 [v1], v3 relaxed",
		"  v9 = atomic.rmw.xor.i8 [v1], v3 relaxed",
		"  v10 = cmpxchg.i8 [v1], [v2], v3 relaxed relaxed",
		"  ret",
		"}",
		NULL
	};
	static const char *const halfword_ir[] = {
		"func $f global (i64 v1, i64 v2, i16 v3) -> void {",
		"b0:",
		"  v4 = atomic.rmw.add.i16 [v1], v3 relaxed",
		"  v5 = atomic.rmw.sub.i16 [v1], v3 relaxed",
		"  v6 = atomic.rmw.xchg.i16 [v1], v3 relaxed",
		"  v7 = atomic.rmw.and.i16 [v1], v3 relaxed",
		"  v8 = atomic.rmw.or.i16 [v1], v3 relaxed",
		"  v9 = atomic.rmw.xor.i16 [v1], v3 relaxed",
		"  v10 = cmpxchg.i16 [v1], [v2], v3 relaxed relaxed",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	uint32_t block_number;
	uint32_t inst_number;

	/* Bytes: four loops, three AMOs, and the width of each loop is one. */
	fixture_parse(&fx, byte_ir, 0);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			check_subword_widths(&fx.func, 1, 4);
			CHECK_U64(count_opcode(&fx.func, RV_AMO, &block_number, &inst_number), 3);
		}
	}

	fixture_close(&fx);

	/* Halfwords: the same counts, and the width of each loop is two. */
	fixture_parse(&fx, halfword_ir, 0);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			check_subword_widths(&fx.func, 2, 4);
			CHECK_U64(count_opcode(&fx.func, RV_AMO, &block_number, &inst_number), 3);
		}
	}

	fixture_close(&fx);
}

/* Returns 1 when the opcode is a plain copy or a load: the only instructions that may sit between the first write of t0, t1 or t2 and the pseudo-instruction. */
static int
is_copy_or_load(
	uint32_t opcode)
{
	/* A copy, and the loads that bring a spilled value back or read the expected value. */
	return opcode == RV_MV || opcode == RV_LB || opcode == RV_LH || opcode == RV_LW || opcode == RV_LD;
}

/* Returns 1 when the register is t0, t1 or t2. */
static int
is_fixed_register(
	cg_reg reg)
{
	/* The three registers of the loop and of the word compare and exchange. */
	return reg == RV_X5 || reg == RV_X6 || reg == RV_X7;
}

/*
 * Counts the writes of t0, t1 and t2 before the pseudo-instruction: those in the run of copies and loads that ends at it, and those in the whole block.
 * A call of a general-dynamic thread-local sequence is also checked to be before that run: a call overwrites the three registers.
 * Sets the block of the pseudo-instruction and its index.
 */
static void
count_fixed_writes(
	const struct cg_func *func,
	uint32_t opcode,
	uint32_t *block_found,
	uint32_t *index_found,
	unsigned *window_writes,
	unsigned *all_writes)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t pseudo_index;
	uint32_t number;
	uint32_t window_start;

	/* The pseudo-instruction is there once. */
	CHECK_U64(count_opcode(func, opcode, block_found, &pseudo_index), 1);
	*index_found = pseudo_index;
	block = cg_block_at(func, *block_found);

	/* Walks back over copies and loads, counting the writes of the three registers. */
	*window_writes = 0;
	window_start = pseudo_index;
	while (window_start > 0) {
		inst = cg_inst_at(block, window_start - 1);
		if (!is_copy_or_load(inst->opcode))
			break;

		if (inst->op[0].kind == CG_OPD_REG && is_fixed_register(inst->op[0].u.reg))
			(*window_writes)++;

		window_start--;
	}

	/* The writes of the whole block before the pseudo-instruction. */
	*all_writes = 0;
	for (number = 0;
	     number < pseudo_index;
	     number++) {
		inst = cg_inst_at(block, number);
		if (inst->operand_count > 0 && inst->op[0].kind == CG_OPD_REG && is_fixed_register(inst->op[0].u.reg))
			(*all_writes)++;
	}

	/* The call is before the run, not in it. */
	for (number = 0;
	     number < cg_inst_count(block);
	     number++) {
		inst = cg_inst_at(block, number);
		if (inst->opcode == RV_TLS_GD)
			CHECK(number < window_start);
	}
}

/* Checks that the writes of t0, t1 and t2 before the pseudo-instruction are exactly the expected number, all in the run of copies and loads that ends at it. */
static void
check_fixed_window(
	const struct cg_func *func,
	uint32_t opcode,
	unsigned expected_writes)
{
	uint32_t block_number;
	uint32_t index;
	unsigned window_writes;
	unsigned all_writes;

	count_fixed_writes(func, opcode, &block_number, &index, &window_writes, &all_writes);
	CHECK_U64(window_writes, expected_writes);
	CHECK_U64(all_writes, expected_writes);
}

/*
 * Checks that evaluating the new value of a compare and exchange, which can be the address of a thread-local object made by a call, comes before the first write of t0, t1 or t2.
 */
static void
test_rv_c17_atomics_tls_order(void)
{
	static const char *const word_ir[] = {
		"declare object $e tls",
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i64 [v1], [v2], $e seq_cst seq_cst",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const word_expected[] = {
		"0: MV v0, %a0",
		"0: MV v1, %a1",
		"0: J b1",
		"1: TLS_GD $e tls_gd",
		"1: MV v3, %a0",
		"1: LD %t1, [v1+0].8",
		"1: MV %t2, v3",
		"1: CAS v4, v0, %t1, %t2",
		"1: SUB v5, v4, %t1",
		"1: SLTIU v2, v5, $1",
		"1: BCC NE, v2, %zero, b3",
		"1: J b2",
		"2: SD [v1+0].8, v4",
		"2: J b3",
		"3: MV %a0, v2",
		"3: RET mask=1",
		NULL
	};
	static const char *const halfword_ir[] = {
		"declare object $e tls",
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i16 [v1], [v2], $e seq_cst seq_cst",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const add_ir[] = {
		"declare object $e tls",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  v2 = atomic.rmw.add.i8 [v1], $e relaxed",
		"  ret",
		"}",
		NULL
	};
	struct fixture fx;
	uint32_t block_number;
	uint32_t index;

	/* A word compare and exchange in a module that may be shared: the call comes first, then the load into t1, then the copy into t2. */
	expect_function("cmpxchg with a thread-local new value", word_ir, 1, "f", word_expected);
	fixture_parse(&fx, word_ir, 1);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			CHECK_U64(count_opcode(&fx.func, RV_TLS_GD, &block_number, &index), 1);
			check_fixed_window(&fx.func, RV_CAS, 2);
		}
	}

	fixture_close(&fx);

	/* A halfword compare and exchange: the call is made before any of the three registers is written. */
	fixture_parse(&fx, halfword_ir, 1);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			CHECK_U64(count_opcode(&fx.func, RV_TLS_GD, &block_number, &index), 1);
			check_fixed_window(&fx.func, RV_ATOMIC_SUBWORD, 3);
		}
	}

	fixture_close(&fx);

	/* A byte add of such a value: the same. */
	fixture_parse(&fx, add_ir, 1);
	if (fx.parsed) {
		fixture_lower(&fx, "f");
		if (fx.lowered) {
			CHECK_U64(count_opcode(&fx.func, RV_TLS_GD, &block_number, &index), 1);
			check_fixed_window(&fx.func, RV_ATOMIC_SUBWORD, 2);
		}
	}

	fixture_close(&fx);
}

/* How many values are alive across the atomic of the spill cases: more than the registers of the allocator. */
#define SPILL_VALUES	40U

/*
 * Writes the IR of a function that keeps SPILL_VALUES values alive across one atomic statement, so that the allocator spills.
 * The values are loaded from the first parameter before the statement and summed after it; first_value is the number of the first of them.
 */
static void
build_spill_ir(
	char (*storage)[96],
	const char **lines,
	const char *header,
	const char *statement,
	unsigned first_value)
{
	unsigned number;
	unsigned line;

	/* The header, the block and the loads of the values. */
	line = 0;
	lines[line++] = header;
	lines[line++] = "b0:";
	for (number = 0;
	     number < SPILL_VALUES;
	     number++) {
		sprintf(storage[line], "  v%u = load.i64 [v1+%u] align 8", first_value + number, number * 8);
		lines[line] = storage[line];
		line++;
	}

	/* The statement, then the sum that keeps every value alive up to here. */
	lines[line++] = statement;
	for (number = 0;
	     number < SPILL_VALUES - 1;
	     number++) {
		if (number == 0)
			sprintf(storage[line], "  v%u = add.i64 v%u, v%u", first_value + SPILL_VALUES, first_value, first_value + 1);
		else
			sprintf(storage[line], "  v%u = add.i64 v%u, v%u", first_value + SPILL_VALUES + number, first_value + SPILL_VALUES + number - 1, first_value + number + 1);

		lines[line] = storage[line];
		line++;
	}

	/* The address is alive after the statement too. */
	sprintf(storage[line], "  v%u = add.i64 v%u, v1", first_value + SPILL_VALUES + SPILL_VALUES - 1, first_value + SPILL_VALUES + SPILL_VALUES - 2);
	lines[line] = storage[line];
	line++;
	sprintf(storage[line], "  ret v%u", first_value + SPILL_VALUES + SPILL_VALUES - 1);
	lines[line] = storage[line];
	line++;
	lines[line++] = "}";
	lines[line] = NULL;
}

/* Counts the instructions that read or write a frame slot: the spill code. */
static unsigned
count_slot_accesses(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	unsigned count;

	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (inst->op[position].kind == CG_OPD_MEM && inst->op[position].u.mem.slot >= 0)
					count++;
			}
		}
	}

	return count;
}

/*
 * Lowers and allocates a function whose values are mostly spilled and checks that the pseudo-instruction is still on t0, t1 and t2,
 * that only copies and loads are before it down to its first copy, and that a copy of t0 follows it.
 */
static void
check_pseudo_with_spills(
	const char *name,
	const char *const *ir_lines,
	uint32_t opcode,
	unsigned maximum_writes)
{
	struct fixture fx;
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t index;
	unsigned window_writes;
	unsigned all_writes;
	int status;

	/* Lowers the function and allocates registers with the target's tables. */
	fixture_parse(&fx, ir_lines, 0);
	if (fx.parsed)
		fixture_lower(&fx, "f");

	if (fx.lowered) {
		status = cg_allocate(&fx.func, &rv_cg_target_ops, 0, &fx.diag);
		if (status != 0)
			printf("  in case %s\n", name);

		CHECK_I64(status, 0);
		if (status == 0) {
			/* The values were spilled, and the pseudo-instruction keeps its three registers. */
			CHECK(count_slot_accesses(&fx.func) > 0);
			CHECK_U64(count_opcode(&fx.func, opcode, &block_number, &index), 1);
			count_fixed_writes(&fx.func, opcode, &block_number, &index, &window_writes, &all_writes);

			/* A copy that the allocator removed leaves fewer writes; the ones left are all in the run before the pseudo-instruction. */
			CHECK(window_writes <= maximum_writes);
			CHECK_U64(all_writes, window_writes);
			block = cg_block_at(&fx.func, block_number);
			inst = cg_inst_at(block, index);
			CHECK_U64(inst->op[0].u.reg, RV_X5);
			CHECK_U64(inst->op[1].u.reg, RV_X6);
			CHECK_U64(inst->op[2].u.reg, RV_X7);

			/* The next instruction takes the old word out of t0: a copy or the shift of the field. */
			inst = cg_inst_at(block, index + 1);
			CHECK(inst->opcode == RV_MV || inst->opcode == RV_SRL);
			CHECK_U64(inst->op[1].u.reg, RV_X5);

			/* The frame and the machine rules after allocation. */
			rv_finish_frame(&fx.func);
			status = cg_verify(&fx.func, &rv_cg_target_ops, 1, &fx.diag);
			if (status != 0)
				printf("  in case %s\n", name);

			CHECK_I64(status, 0);
		}
	}

	fixture_close(&fx);
}

/* Checks that the byte add and the halfword compare and exchange stay on t0, t1 and t2 when the values around them are spilled. */
static void
test_rv_c17_atomics_subword_spill(void)
{
	char add_storage[2 * SPILL_VALUES + 12][96];
	char swap_storage[2 * SPILL_VALUES + 12][96];
	const char *add_lines[2 * SPILL_VALUES + 12];
	const char *swap_lines[2 * SPILL_VALUES + 12];

	/* The byte add: the parameters are v1 and v2, the result v3, the values from v4. */
	build_spill_ir(add_storage, add_lines, "func $f global (i64 v1, i8 v2) -> i64 {", "  v3 = atomic.rmw.add.i8 [v1], v2 seq_cst", 4);
	check_pseudo_with_spills("byte add with spills", add_lines, RV_ATOMIC_SUBWORD, 2);

	/* The halfword compare and exchange: the parameters are v1 to v3, the result v4, the values from v5. */
	build_spill_ir(swap_storage, swap_lines, "func $f global (i64 v1, i64 v2, i16 v3) -> i64 {", "  v4 = cmpxchg.i16 [v1], [v2], v3 seq_cst seq_cst", 5);
	check_pseudo_with_spills("halfword compare and exchange with spills", swap_lines, RV_ATOMIC_SUBWORD, 3);
}

/* Checks the atomic operations. */
static void
test_rv_c17_atomics(void)
{
	test_rv_c17_atomics_machine_code();
	test_rv_c17_atomics_rmw_code();
	test_rv_c17_atomics_cmpxchg_code();
	test_rv_c17_atomics_object_words();
	test_rv_c17_atomics_amo_words();
	test_rv_c17_atomics_cas_words();
	test_rv_c17_atomics_subword_code();
	test_rv_c17_atomics_subword_words();
	test_rv_c17_atomics_subword_widths();
	test_rv_c17_atomics_tls_order();
	test_rv_c17_atomics_subword_spill();
}

/*
 * The three thread-local access models: the model is chosen by whether the module may go into a
 * shared object and whether the symbol is defined in it.
 *
 * Procedure referenced: [RVPSABI] "Thread Local Storage" (local exec: lui %tprel_hi, add %tprel_add,
 * lo12 %tprel_lo; initial exec: auipc %tls_ie_pcrel_hi, ld %pcrel_lo, add tp; general dynamic:
 * auipc %tls_gd_pcrel_hi, addi %pcrel_lo, call __tls_get_addr).
 */
static void
test_rv_c17_tls_sequences(void)
{
	static const char *const tls_ir[] = {
		"object $t size 4 align 4 global tls zero",
		"declare object $e tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e+8",
		"  ret v1",
		"}",
		"func $h global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		"func $k global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		NULL
	};
	/* The offset of a local-exec reference goes into its relocation; the other two models add it afterwards. */
	static const char *const local_expected[] = {
		"0: J b1",
		"1: TLS_LE v0, $t+8 tls_le",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const initial_expected[] = {
		"0: J b1",
		"1: TLS_IE v0, $e tls_ie",
		"1: ADDI v0, v0, $8",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const initial_plain_expected[] = {
		"0: J b1",
		"1: TLS_IE v0, $e tls_ie",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const dynamic_offset_expected[] = {
		"0: J b1",
		"1: TLS_GD $e tls_gd",
		"1: MV v0, %a0",
		"1: ADDI v0, v0, $8",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	static const char *const dynamic_defined_expected[] = {
		"0: J b1",
		"1: TLS_GD $t tls_gd",
		"1: MV v0, %a0",
		"1: MV %a0, v0",
		"1: RET mask=1",
		NULL
	};
	/*
	 * The words, with the register fields chosen by the allocator left out.
	 * lui rd, 0: 0x00000037.  add rd, rs1, tp: rs2 = x4: 0x00400033.  addi rd, rs1, 0: 0x00000013.
	 * auipc rd, 0: 0x00000017.  ld rd, 0(rs1): 0x00003003.
	 * General dynamic: auipc a0, 0 = 0x00000517 (rd = x10), addi a0, a0, 0 = 0x00050513
	 * (rs1 = 10 << 15, rd = 10 << 7), then "call" is auipc ra, 0 (0x00000097) and jalr ra, 0(ra) (0x000080E7).
	 */
	static const struct word_pattern local_exec[3] = {
		{ 0x00000037U, ~F_RD },
		{ 0x00400033U, ~(F_RD | F_RS1) },
		{ 0x00000013U, ~(F_RD | F_RS1) }
	};
	static const struct word_pattern initial_exec[3] = {
		{ 0x00000017U, ~F_RD },
		{ 0x00003003U, ~(F_RD | F_RS1) },
		{ 0x00400033U, ~(F_RD | F_RS1) }
	};
	static const struct word_pattern general_dynamic[4] = {
		{ 0x00000517U, 0xFFFFFFFFU },
		{ 0x00050513U, 0xFFFFFFFFU },
		{ 0x00000097U, 0xFFFFFFFFU },
		{ 0x000080E7U, 0xFFFFFFFFU }
	};
	struct zc_obj obj;
	const struct zc_obj_section *text;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *label;
	long index;
	uint32_t word;

	/* An executable that defines the symbol reaches it at a fixed offset from the thread pointer, the reference offset in the addend. */
	expect_function("local exec", tls_ir, 0, "f", local_expected);

	/* An executable that only refers to the symbol loads its offset from the GOT; the reference offset is added after. */
	expect_function("initial exec with offset", tls_ir, 0, "g", initial_expected);
	expect_function("initial exec", tls_ir, 0, "h", initial_plain_expected);

	/* A module that may go into a shared object always asks the runtime, for a symbol it defines as well. */
	expect_function("general dynamic with offset", tls_ir, 1, "g", dynamic_offset_expected);
	expect_function("general dynamic of a defined symbol", tls_ir, 1, "k", dynamic_defined_expected);

	/* The local-exec object: three consecutive words with the three thread pointer relocations, naming t with the addend 8, on one register. */
	if (compile_object("local exec object", tls_ir, 0, &obj)) {
		text = text_section(&obj);
		index = find_sequence(text, 0, local_exec, 3);
		CHECK(index >= 0);
		if (index >= 0) {
			check_reloc(&obj, text, (size_t)index, T_R_TPREL_HI20, "t", 8);
			check_reloc(&obj, text, (size_t)index + 1, T_R_TPREL_ADD, "t", 8);
			check_reloc(&obj, text, (size_t)index + 2, T_R_TPREL_LO12_I, "t", 8);
			word = word_at(text, (size_t)index);
			CHECK_U64(field_of(word_at(text, (size_t)index + 1), 7), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 1), 15), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 2), 7), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 2), 15), field_of(word, 7));
		}

		/* The initial-exec sequence of the second function: auipc with the GOT relocation, ld through a label, add of tp. */
		index = find_sequence(text, 0, initial_exec, 3);
		CHECK(index >= 0);
		if (index >= 0) {
			check_reloc(&obj, text, (size_t)index, ZC_R_RISCV_TLS_GOT_HI20, "e", 0);
			reloc = reloc_at(text, ((uint64_t)index + 1) * 4);
			CHECK(reloc != NULL);
			if (reloc != NULL) {
				/* The low part names the label of the auipc, which is at the offset of the auipc. */
				CHECK_U64(reloc->type, ZC_R_RISCV_PCREL_LO12_I);
				label = zc_obj_symbol_at(&obj, reloc->symbol);
				CHECK_U64(label->value, (uint64_t)index * 4);
				CHECK_I64(reloc->addend, 0);
			}

			word = word_at(text, (size_t)index);
			CHECK_U64(field_of(word_at(text, (size_t)index + 1), 7), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 1), 15), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 2), 7), field_of(word, 7));
			CHECK_U64(field_of(word_at(text, (size_t)index + 2), 15), field_of(word, 7));
		}

		zc_obj_free(&obj);
	}

	/* The general-dynamic object: auipc a0 and addi a0 with the label, then the call with the PLT relocation on the runtime function. */
	if (compile_object("general dynamic object", tls_ir, 1, &obj)) {
		text = text_section(&obj);
		index = find_sequence(text, 0, general_dynamic, 4);
		CHECK(index >= 0);
		if (index >= 0) {
			check_reloc(&obj, text, (size_t)index, ZC_R_RISCV_TLS_GD_HI20, "t", 0);
			reloc = reloc_at(text, ((uint64_t)index + 1) * 4);
			CHECK(reloc != NULL);
			if (reloc != NULL) {
				CHECK_U64(reloc->type, ZC_R_RISCV_PCREL_LO12_I);
				label = zc_obj_symbol_at(&obj, reloc->symbol);
				CHECK_U64(label->value, (uint64_t)index * 4);
			}

			check_reloc(&obj, text, (size_t)index + 2, ZC_R_RISCV_CALL_PLT, "__tls_get_addr", 0);
		}

		zc_obj_free(&obj);
	}
}

/*
 * The stack position of variable length arrays: a save is a copy of sp, a restore sets sp back, and
 * the allocation between them moves sp by the size rounded up to 16.
 */
static void
test_rv_c17_vla_stack(void)
{
	static const char *const vla_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = stacksave",
		"  v3 = alloca v1 align 16",
		"  stackrestore v2",
		"  v4 = stacksave",
		"  v5 = alloca v1 align 8",
		"  stackrestore v4",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const vla_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: SP_SAVE v1",
		"1: ADDI v5, v0, $15",
		"1: ANDI v5, v5, $-16",
		"1: SUB_SP v5",
		"1: ALLOCA_ADDR v2",
		"1: SP_RESTORE v1",
		"1: SP_SAVE v3",
		"1: ADDI v6, v0, $15",
		"1: ANDI v6, v6, $-16",
		"1: SUB_SP v6",
		"1: ALLOCA_ADDR v4",
		"1: SP_RESTORE v3",
		"1: MV %a0, v2",
		"1: RET mask=1",
		NULL
	};
	static const char *const object_ir[] = {
		"func $f global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = stacksave",
		"  v3 = alloca v1 align 16",
		"  stackrestore v2",
		"  ret v1",
		"}",
		NULL
	};
	/*
	 * mv rd, sp is addi rd, sp, 0: imm 0, rs1 = x2, funct3 000, opcode 0010011 = 0x00010013.
	 * sub sp, sp, rs2: funct7 0100000, rs1 = x2, rd = x2, opcode 0110011 = 0x40000000 | 0x10000 | 0x100 | 0x33 = 0x40010133.
	 * mv sp, rs is addi sp, rs, 0: rd = x2: 0x00000113.
	 */
	static const struct word_pattern save = { 0x00010013U, ~F_RD };
	static const struct word_pattern allocate = { 0x40010133U, ~F_RS2 };
	static const struct word_pattern restore = { 0x00000113U, ~F_RS1 };
	struct zc_obj obj;
	const struct zc_obj_section *text;
	long first;
	long second;
	long third;
	unsigned saved;
	unsigned restored;

	/* The two scopes: each save is a copy of sp, each allocation rounds its size up to 16, each restore sets sp from the saved value. */
	expect_function("vla scopes", vla_ir, 0, "f", vla_expected);

	/* The object: mv rd, sp then sub sp, sp, rs then mv sp, rs with the saved register restored. */
	if (compile_object("vla object", object_ir, 0, &obj)) {
		text = text_section(&obj);

		/* The prologue sets up s0 with an addi of a frame size that is not zero, so the first match of mv rd, sp is the save. */
		first = find_sequence(text, 0, &save, 1);
		CHECK(first >= 0);
		if (first >= 0) {
			second = find_sequence(text, (size_t)first + 1, &allocate, 1);
			CHECK(second > first);
			third = find_sequence(text, (size_t)first + 1, &restore, 1);
			CHECK(third > second);
			if (third > second) {
				saved = field_of(word_at(text, (size_t)first), 7);
				restored = field_of(word_at(text, (size_t)third), 15);
				CHECK_U64(restored, saved);
			}
		}

		zc_obj_free(&obj);
	}
}

/*
 * The calling convention of complex values: a complex float and a complex double travel as two
 * floating registers, a complex long double (32 bytes) by reference.
 *
 * Procedure referenced: [RVPSABI] "Hardware Floating-point Calling Convention" (a struct of two
 * floating-point members in two floating registers; larger than two XLEN by reference) and
 * "Integer Calling Convention" (a complex type is passed as a struct of two reals).
 */
static void
test_rv_c17_complex(void)
{
	static const char *const param_ir[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"agg A1 size 8 align 4 complex leaves 0:f32 4:f32",
		"agg A2 size 32 align 16 complex leaves 0:f128 16:f128",
		"func $f global (blk A0 s0, blk A1 s1, blk A2 s2) -> void {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 8 align 4 taken",
		"  slot s2 size 32 align 16 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const param_expected[] = {
		"0: FSD [slot0+0].8, %fa0",
		"0: FSD [slot0+8].8, %fa1",
		"0: FSW [slot1+0].4, %fa2",
		"0: FSW [slot1+4].4, %fa3",
		"0: MV v0, %a0",
		"0: LD v1, [v0+0].8",
		"0: SD [slot2+0].8, v1",
		"0: LD v1, [v0+8].8",
		"0: SD [slot2+8].8, v1",
		"0: LD v1, [v0+16].8",
		"0: SD [slot2+16].8, v1",
		"0: LD v1, [v0+24].8",
		"0: SD [slot2+24].8, v1",
		"0: J b1",
		"1: RET mask=0",
		NULL
	};
	static const char *const return_ir[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"agg A1 size 8 align 4 complex leaves 0:f32 4:f32",
		"agg A2 size 32 align 16 complex leaves 0:f128 16:f128",
		"declare func $g",
		"func $d global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		"func $s global (i64 v1) -> blk A1 {",
		"b0:",
		"  ret v1",
		"}",
		"func $l global (i64 v1) -> blk A2 {",
		"b0:",
		"  ret v1",
		"}",
		"func $c global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		"func $e global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A1 [v1]",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_return_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: FLD %fa0, [v0+0].8",
		"1: FLD %fa1, [v0+8].8",
		"1: RET mask=12",
		NULL
	};
	static const char *const float_return_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: FLW %fa0, [v0+0].4",
		"1: FLW %fa1, [v0+4].4",
		"1: RET mask=12",
		NULL
	};
	static const char *const long_return_expected[] = {
		"0: MV v1, %a0",
		"0: MV v0, %a1",
		"0: J b1",
		"1: LD v2, [v0+0].8",
		"1: SD [v1+0].8, v2",
		"1: LD v2, [v0+8].8",
		"1: SD [v1+8].8, v2",
		"1: LD v2, [v0+16].8",
		"1: SD [v1+16].8, v2",
		"1: LD v2, [v0+24].8",
		"1: SD [v1+24].8, v2",
		"1: RET mask=0",
		NULL
	};
	static const char *const double_result_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: FSD [v0+0].8, %fa0",
		"1: FSD [v0+8].8, %fa1",
		"1: RET mask=0",
		NULL
	};
	static const char *const float_result_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: CALL $g call, {gp=0 fp=0 stack=0}",
		"1: FSW [v0+0].4, %fa0",
		"1: FSW [v0+4].4, %fa1",
		"1: RET mask=0",
		NULL
	};
	static const char *const call_ir[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"agg A1 size 8 align 4 complex leaves 0:f32 4:f32",
		"agg A2 size 32 align 16 complex leaves 0:f128 16:f128",
		"declare func $g",
		"func $f global (i64 v1) -> void {",
		"b0:",
		"  call.void $g(blk A0 v1, blk A1 v1, blk A2 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MV v0, %a0",
		"0: J b1",
		"1: LD v1, [v0+0].8",
		"1: SD [slot0+0].8, v1",
		"1: LD v1, [v0+8].8",
		"1: SD [slot0+8].8, v1",
		"1: LD v1, [v0+16].8",
		"1: SD [slot0+16].8, v1",
		"1: LD v1, [v0+24].8",
		"1: SD [slot0+24].8, v1",
		"1: SLOTADDR v2, [slot0+0].8",
		"1: FLD %fa0, [v0+0].8",
		"1: FLD %fa1, [v0+8].8",
		"1: FLW %fa2, [v0+0].4",
		"1: FLW %fa3, [v0+4].4",
		"1: MV %a0, v2",
		"1: CALL $g call, {gp=1 fp=4 stack=0}",
		"1: RET mask=0",
		NULL
	};
	/*
	 * fld fa0, 0(rs1): imm 0, funct3 011, rd = x10, opcode 0000111 = 0x00003507; fa1 at offset 8: imm 8 << 20 | rd = x11:
	 * 0x00803587.  flw: funct3 010: fa0 0x00002507; fa1 at offset 4: 0x00402587.
	 */
	static const struct word_pattern double_load[2] = {
		{ 0x00003507U, ~F_RS1 },
		{ 0x00803587U, ~F_RS1 }
	};
	static const struct word_pattern float_load[2] = {
		{ 0x00002507U, ~F_RS1 },
		{ 0x00402587U, ~F_RS1 }
	};
	struct zc_obj obj;
	const struct zc_obj_section *text;

	/* A complex double, a complex float and a complex long double as parameters: the first two in the floating registers, the third copied from the address in a0. */
	expect_function("complex parameters", param_ir, 0, "f", param_expected);

	/* A complex double and a complex float come back in fa0 and fa1; a complex long double is stored through the address in a0. */
	expect_function("complex double return", return_ir, 0, "d", double_return_expected);
	expect_function("complex float return", return_ir, 0, "s", float_return_expected);
	expect_function("complex long double return", return_ir, 0, "l", long_return_expected);

	/* The caller stores the two registers of a result into the object it was given. */
	expect_function("complex double result", return_ir, 0, "c", double_result_expected);
	expect_function("complex float result", return_ir, 0, "e", float_result_expected);

	/* As arguments: floating registers for the first two, a copy by address for the third. */
	expect_function("complex arguments", call_ir, 0, "f", call_expected);

	/* The words of the returns: two loads into fa0 and fa1 with the offsets of the parts. */
	if (compile_object("complex object", return_ir, 0, &obj)) {
		text = text_section(&obj);
		CHECK(find_sequence(text, 0, double_load, 2) >= 0);
		CHECK(find_sequence(text, 0, float_load, 2) >= 0);
		zc_obj_free(&obj);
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
	test_rv_c17_atomics();
	test_rv_c17_tls_sequences();
	test_rv_c17_vla_stack();
	test_rv_c17_complex();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

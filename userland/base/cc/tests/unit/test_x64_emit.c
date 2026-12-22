/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 assembly text.
 *
 * Each test builds a machine function by hand, writes it with
 * x64_emit_body and compares the text with lines written by hand from the
 * AT&T syntax: the source first, the destination last, a size suffix on
 * the mnemonic where no register fixes the size, a tab between the mnemonic
 * and its operands.  The function under test is the third symbol of its
 * module (the two runtime functions come first), so its labels are
 * ".L2.<block>".  The register names are those of the Intel manual's
 * table of general registers by operand size.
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

/* The module, the symbols and the machine function one test writes. */
struct emit_fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_arena arena;
	struct cg_func func;
	uint32_t function_symbol;	/* the function itself, which numbers the labels */
	uint32_t call_symbol;		/* an undefined function to call */
	uint32_t data_symbol;		/* a data object to address */
	uint32_t tls_symbol;		/* an object to address as thread-local data */
};

/*
 * The names of the general registers, [hardware number][1, 2, 4, 8 bytes],
 * written out from the Intel manual's table of general registers by
 * operand size.
 */
static const char *const manual_names[16][4] = {
	{ "al", "ax", "eax", "rax" },
	{ "cl", "cx", "ecx", "rcx" },
	{ "dl", "dx", "edx", "rdx" },
	{ "bl", "bx", "ebx", "rbx" },
	{ "spl", "sp", "esp", "rsp" },
	{ "bpl", "bp", "ebp", "rbp" },
	{ "sil", "si", "esi", "rsi" },
	{ "dil", "di", "edi", "rdi" },
	{ "r8b", "r8w", "r8d", "r8" },
	{ "r9b", "r9w", "r9d", "r9" },
	{ "r10b", "r10w", "r10d", "r10" },
	{ "r11b", "r11w", "r11d", "r11" },
	{ "r12b", "r12w", "r12d", "r12" },
	{ "r13b", "r13w", "r13d", "r13" },
	{ "r14b", "r14w", "r14d", "r14" },
	{ "r15b", "r15w", "r15d", "r15" }
};

/* The condition suffixes by the 4-bit code of the Jcc and SETcc opcodes, from the Intel manual's table of conditions. */
static const char *const manual_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
};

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

/* Starts a module with the symbols the tests use and an empty machine function named "f". */
static void
fixture_open(
	struct emit_fixture *fx)
{
	/* The module of the x86_64 target and the arena of the machine function. */
	memset(fx, 0, sizeof(*fx));
	zc_diag_init(&fx->diag, "test_x64_emit", NULL);
	zc_arena_init(&fx->arena, 0);
	ir_module_init(&fx->module, &zc_target_x86_64, &fx->diag);

	/* The symbols, numbered in the order they are made: the runtime functions memcpy and memset come first. */
	fx->function_symbol = ir_symbol_get(&fx->module, "f", IR_SYM_FUNCTION);
	fx->call_symbol = ir_symbol_get(&fx->module, "g", IR_SYM_FUNCTION);
	fx->data_symbol = ir_symbol_get(&fx->module, "d", IR_SYM_OBJECT);
	fx->tls_symbol = ir_symbol_get(&fx->module, "t", IR_SYM_OBJECT);
	CHECK_U64(fx->function_symbol, 2);

	/* The machine function has the name of the symbol, which is how the emitter finds its number. */
	cg_func_init(&fx->func, &fx->arena, "f");
}

/* Frees what a fixture holds. */
static void
fixture_close(
	struct emit_fixture *fx)
{
	/* The machine function first, since its arena holds the tables. */
	cg_func_free(&fx->func);
	zc_arena_free(&fx->arena);
	ir_module_free(&fx->module);
}

/* Appends an instruction of no operand to a block. */
static void
add0(
	struct cg_block *block,
	uint32_t opcode)
{
	cg_append(block, opcode, 0, NULL);
}

/* Appends an instruction of one operand to a block. */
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

/* Appends an instruction of two operands (destination first) to a block. */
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

/* Appends an instruction of three operands to a block. */
static void
add3(
	struct cg_block *block,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	inst = cg_append(block, opcode, 3, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Returns a memory operand on a symbol that is also added to a base register (the local-exec thread offset). */
static struct cg_operand
symmem_with_base(
	uint32_t symbol,
	int64_t disp,
	enum cg_sym_ref ref,
	cg_reg base)
{
	struct cg_operand operand;

	/* The operand of a symbol, with the register that holds the thread pointer added to it. */
	operand = cg_opd_symmem(symbol, disp, ref, 8);
	operand.u.mem.base = base;

	/* Succeeded: the operand. */
	return operand;
}

/* Writes the function of a fixture and compares the text with the lines (ended by NULL), each ended by a newline. */
static void
expect_text(
	const char *name,
	struct emit_fixture *fx,
	const char *const *lines)
{
	struct zc_buf actual;
	struct zc_buf expected;
	size_t number;

	/* The text of the emitter, ended with a NUL so that it compares as a string. */
	zc_buf_init(&actual);
	x64_emit_body(&fx->func, &fx->module, &actual);
	zc_buf_putc(&actual, 0);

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

/* Checks the names of every general register at every size and of the vector registers. */
static void
check_register_names(void)
{
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	unsigned number;
	unsigned size_index;

	/* The sixteen general registers in the order of their hardware numbers, at the four sizes. */
	for (number = 0;
	     number < 16;
	     number++) {
		for (size_index = 0;
		     size_index < 4;
		     size_index++)
			CHECK_STR(x64_register_name(X64_RAX + number, sizes[size_index]), manual_names[number][size_index]);
	}

	/* A vector register has one name at the three sizes a scalar or a whole register is read at. */
	CHECK_STR(x64_register_name(X64_XMM0, 4), "xmm0");
	CHECK_STR(x64_register_name(X64_XMM3, 8), "xmm3");
	CHECK_STR(x64_register_name(X64_XMM9, 16), "xmm9");
	CHECK_STR(x64_register_name(X64_XMM15, 16), "xmm15");
}

/* Checks emit registers. */
static void
test_emit_registers(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tmovq\t%rbx, %rax",
		"\tmovl\t%r9d, %r10d",
		"\tmovw\t%si, %di",
		"\tmovb\t%spl, %bpl",
		"\tmovb\t%r8b, %r15b",
		"\tmovw\t%r13w, %r12w",
		"\tmovl\t%ecx, %edx",
		"\tmovq\t%rsp, %rbp",
		"\tmovl\t%r15d, %ebx",
		"\tmovaps\t%xmm14, %xmm1",
		"\tmovsd\t%xmm7, %xmm0",
		"\tmovss\t%xmm8, %xmm15",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	/* The names of the registers themselves. */
	check_register_names();

	/* Moves between registers of every kind: the destination is the second operand of the text. */
	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RBX, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_R10, 4), cg_opd_reg(X64_R9, 4));
	add2(block, X64_MOV, cg_opd_reg(X64_RDI, 2), cg_opd_reg(X64_RSI, 2));
	add2(block, X64_MOV, cg_opd_reg(X64_RBP, 1), cg_opd_reg(X64_RSP, 1));
	add2(block, X64_MOV, cg_opd_reg(X64_R15, 1), cg_opd_reg(X64_R8, 1));
	add2(block, X64_MOV, cg_opd_reg(X64_R12, 2), cg_opd_reg(X64_R13, 2));
	add2(block, X64_MOV, cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RCX, 4));
	add2(block, X64_MOV, cg_opd_reg(X64_RBP, 8), cg_opd_reg(X64_RSP, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_RBX, 4), cg_opd_reg(X64_R15, 4));
	add2(block, X64_MOVAPS, cg_opd_reg(X64_XMM1, 16), cg_opd_reg(X64_XMM14, 16));
	add2(block, X64_MOVSD, cg_opd_reg(X64_XMM0, 8), cg_opd_reg(X64_XMM7, 8));
	add2(block, X64_MOVSS, cg_opd_reg(X64_XMM15, 4), cg_opd_reg(X64_XMM8, 4));
	expect_text("registers", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit memory forms. */
static void
test_emit_memory_forms(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tmovq\t(%rbx), %rax",
		"\tmovq\t16(%rbx), %rax",
		"\tmovl\t-8(%rbp), %eax",
		"\tmovq\t%rcx, 8(%rsp)",
		"\tleaq\t12(%rbx,%rcx,4), %rax",
		"\tleaq\t(,%rsi,8), %rdx",
		"\tleaq\t(%rdi,%r9,1), %rdx",
		"\tmovq\t4096, %rax",
		"\tmovq\t0, %rax",
		"\tmovq\t-129(%r13), %r12",
		"\tmovl\t$-1, %eax",
		"\taddq\t$128, %rax",
		"\tmovabsq\t$-9223372036854775808, %rax",
		"\tmovabsq\t$9223372036854775807, %rax",
		"\tmovb\t$0, (%rax)",
		"\tmovw\t$7, 2(%rax)",
		"\tmovq\t%rax, -2147483648(%rsp)",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* A base alone: no displacement when it is zero, a signed one otherwise. */
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 16, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 4), cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -8, 4));
	add2(block, X64_MOV, cg_opd_mem(X64_RSP, CG_REG_NONE, 1, 8, 8), cg_opd_reg(X64_RCX, 8));

	/* A base with an index and a scale; an index with no base is written with no displacement when it is zero; a scale of 1 is written. */
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RBX, X64_RCX, 4, 12, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RDX, 8), cg_opd_mem(CG_REG_NONE, X64_RSI, 8, 0, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RDX, 8), cg_opd_mem(X64_RDI, X64_R9, 1, 0, 8));

	/* An absolute address and an extended base. */
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 4096, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_R12, 8), cg_opd_mem(X64_R13, CG_REG_NONE, 1, -129, 8));

	/* Immediates are signed decimal numbers, whatever their width. */
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 4), cg_opd_imm(-1, 4));
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 8), cg_opd_imm(128, 8));
	add2(block, X64_MOVABS, cg_opd_reg(X64_RAX, 8), cg_opd_imm(INT64_MIN, 8));
	add2(block, X64_MOVABS, cg_opd_reg(X64_RAX, 8), cg_opd_imm(INT64_MAX, 8));
	add2(block, X64_MOV, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 1), cg_opd_imm(0, 4));
	add2(block, X64_MOV, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 2, 2), cg_opd_imm(7, 4));

	/* The most negative displacement a 32-bit field holds. */
	add2(block, X64_MOV, cg_opd_mem(X64_RSP, CG_REG_NONE, 1, -2147483647 - 1, 8), cg_opd_reg(X64_RAX, 8));
	expect_text("memory forms", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit rip got plt. */
static void
test_emit_rip_got_plt(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tleaq\td(%rip), %rax",
		"\tleaq\td+8(%rip), %rax",
		"\tleaq\td-8(%rip), %rax",
		"\tleaq\td+1(%rip), %rax",
		"\tmovq\td@GOTPCREL(%rip), %rax",
		"\tmovq\td@GOTPCREL+4(%rip), %rcx",
		"\tmovl\td+16(%rip), %edx",
		"\tmovl\t%edx, d(%rip)",
		"\tcall\tg@PLT",
		"\tcall\tg",
		"\tcall\tg@PLT+8",
		"\tcall\t*%rax",
		"\tcall\t*%r11",
		"\tcall\t*8(%rbx)",
		"\tcall\t*g@GOTPCREL(%rip)",
		"\tjmp\t.L2.0",
		".L2.1:",
		"\tjne\t.L2.0",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* A PC-relative symbol, with an addend written as part of the symbol and not of the register. */
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), cg_opd_symmem(fx.data_symbol + 1, 0, CG_REF_PCREL, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), cg_opd_symmem(fx.data_symbol + 1, 8, CG_REF_PCREL, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), cg_opd_symmem(fx.data_symbol + 1, -8, CG_REF_PCREL, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), cg_opd_symmem(fx.data_symbol + 1, 1, CG_REF_PCREL, 8));

	/* The slot of the symbol in the global offset table, with and without an addend. */
	add2(block, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_symmem(fx.data_symbol + 1, 0, CG_REF_GOT, 8));
	add2(block, X64_MOV, cg_opd_reg(X64_RCX, 8), cg_opd_symmem(fx.data_symbol + 1, 4, CG_REF_GOT, 8));

	/* A load and a store of the symbol itself, 32 bits wide. */
	add2(block, X64_MOV, cg_opd_reg(X64_RDX, 4), cg_opd_symmem(fx.data_symbol + 1, 16, CG_REF_PCREL, 4));
	add2(block, X64_MOV, cg_opd_symmem(fx.data_symbol + 1, 0, CG_REF_PCREL, 4), cg_opd_reg(X64_RDX, 4));

	/* Calls: through the procedure linkage table, direct, with an addend, and through a register or memory. */
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_CALL), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 0, CG_REF_PCREL), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_sym(fx.call_symbol + 1, 8, CG_REF_CALL), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_reg(X64_RAX, 8), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_reg(X64_R11, 8), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 8, 8), cg_opd_imm(0, 8));
	add2(block, X64_CALL, cg_opd_symmem(fx.call_symbol + 1, 0, CG_REF_GOT, 8), cg_opd_imm(0, 8));

	/* Branches name blocks by their labels; the second operand of the conditional one is the target (a jump to the next block would fall through). */
	add1(block, X64_JMP, cg_opd_block(0));
	block = cg_block_new(&fx.func);
	add2(block, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(0));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("rip got plt", &fx, expected);
	fixture_close(&fx);
}

/*
 * One family of sized instructions: its base name, which operand gives the
 * width the suffix names, and which widths exist.
 */
struct sized_family {
	uint32_t opcode;
	const char *base;
	unsigned operand;
	unsigned first_size;	/* the smallest width that exists: 1 or 2 or 4 */
};

/* Checks the suffix of every sized family at every width it has, with the other operands of other widths so that only the named one can decide. */
static void
check_sized_suffixes(void)
{
	static const struct sized_family families[] = {
		{ X64_MOV, "mov", 0, 1 }, { X64_LEA, "lea", 0, 4 }, { X64_ADD, "add", 0, 1 },
		{ X64_SUB, "sub", 0, 1 }, { X64_AND, "and", 0, 1 }, { X64_OR, "or", 0, 1 },
		{ X64_XOR, "xor", 0, 1 }, { X64_CMP, "cmp", 0, 1 }, { X64_TEST, "test", 0, 1 },
		{ X64_NEG, "neg", 0, 1 }, { X64_NOT, "not", 0, 1 }, { X64_SHL, "shl", 0, 1 },
		{ X64_SHR, "shr", 0, 1 }, { X64_SAR, "sar", 0, 1 }, { X64_IMUL2, "imul", 0, 2 },
		{ X64_IMUL3, "imul", 0, 2 }, { X64_IDIV, "idiv", 2, 4 }, { X64_DIV, "div", 2, 4 },
		{ X64_CVTSI2SS, "cvtsi2ss", 1, 4 }, { X64_CVTSI2SD, "cvtsi2sd", 1, 4 },
		{ X64_CVTTSS2SI, "cvttss2si", 0, 4 }, { X64_CVTTSD2SI, "cvttsd2si", 0, 4 },
		{ X64_FILD, "fild", 0, 4 }, { X64_FISTP, "fistp", 0, 4 },
		{ X64_XCHG, "xchg", 0, 1 }, { X64_LOCK_XADD, "lock xadd", 0, 1 },
		{ X64_LOCK_CMPXCHG, "lock cmpxchg", 1, 1 }, { X64_LOCK_ADD, "lock add", 0, 1 },
		{ X64_LOCK_AND, "lock and", 0, 1 }, { X64_LOCK_OR, "lock or", 0, 1 },
		{ X64_LOCK_XOR, "lock xor", 0, 1 }
	};
	static const char *const suffixes[4] = { "b", "w", "l", "q" };
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	struct cg_inst inst;
	char expected[24];
	unsigned family;
	unsigned size_index;
	unsigned other_size;
	unsigned operand;

	/* Every family at each of its widths. */
	for (family = 0;
	     family < sizeof(families) / sizeof(families[0]);
	     family++) {
		for (size_index = 0;
		     size_index < 4;
		     size_index++) {
			if (sizes[size_index] < families[family].first_size)
				continue;

			/* x87 integers and conversions have no byte or word form, and a multiply has no byte form: only the widths from the first one are tried. */
			memset(&inst, 0, sizeof(inst));
			inst.opcode = families[family].opcode;
			inst.operand_count = 3;

			/* Every operand but the one that names the width is given another width. */
			other_size = 8;
			if (sizes[size_index] == 8)
				other_size = 1;

			for (operand = 0;
			     operand < 3;
			     operand++)
				inst.op[operand] = cg_opd_reg(X64_RCX, other_size);

			inst.op[families[family].operand] = cg_opd_reg(X64_RAX, sizes[size_index]);
			sprintf(expected, "%s%s", families[family].base, suffixes[size_index]);
			CHECK_STR(x64_mnemonic(&inst), expected);
		}
	}

	/* A conversion and a move name the width of the source and then that of the destination, whatever the third operand. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = X64_MOVSX;
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(X64_RAX, 8);
	inst.op[1] = cg_opd_reg(X64_RCX, 2);
	CHECK_STR(x64_mnemonic(&inst), "movswq");
	inst.opcode = X64_MOVZX;
	inst.op[0] = cg_opd_reg(X64_RAX, 4);
	inst.op[1] = cg_opd_reg(X64_RCX, 1);
	CHECK_STR(x64_mnemonic(&inst), "movzbl");

	/* The conditions, in the order of their codes. */
	for (family = 0;
	     family < 16;
	     family++) {
		memset(&inst, 0, sizeof(inst));
		inst.opcode = X64_JCC;
		inst.operand_count = 2;
		inst.op[0] = cg_opd_imm((int64_t)family, 4);
		inst.op[1] = cg_opd_imm(5, 4);
		sprintf(expected, "j%s", manual_conditions[family]);
		CHECK_STR(x64_mnemonic(&inst), expected);

		memset(&inst, 0, sizeof(inst));
		inst.opcode = X64_SETCC;
		inst.operand_count = 2;
		inst.op[0] = cg_opd_reg(X64_RAX, 1);
		inst.op[1] = cg_opd_imm((int64_t)family, 4);
		sprintf(expected, "set%s", manual_conditions[family]);
		CHECK_STR(x64_mnemonic(&inst), expected);
	}
}

/* Checks emit mnemonic suffixes. */
static void
test_emit_mnemonic_suffixes(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\taddb\t%cl, %al",
		"\taddw\t$300, %ax",
		"\taddl\t$-1, %eax",
		"\taddq\t%rcx, %rax",
		"\tcmpq\t$5, %rax",
		"\tcmpl\t%eax, (%rbx)",
		"\ttestq\t%rax, %rax",
		"\tsubl\t8(%rsp), %edx",
		"\tandb\t$15, %sil",
		"\torw\t%dx, %cx",
		"\txorq\t$-2, %r8",
		"\tnegl\t%eax",
		"\tnotq\t(%rdi)",
		"\tshlq\t$3, %rax",
		"\tshrl\t%cl, %edx",
		"\tsarb\t$1, %al",
		"\timulw\t%cx, %ax",
		"\timull\t%esi, %edi",
		"\timulq\t8(%rbx), %rax",
		"\timull\t$5, %ebx, %eax",
		"\timulq\t$-3, (%rsi), %r9",
		"\tcqto",
		"\tcltd",
		"\tidivl\t%ecx",
		"\tidivq\t(%rbx)",
		"\tdivl\t%esi",
		"\tdivq\t%r10",
		"\tmovsbw\t%cl, %ax",
		"\tmovsbl\t%dil, %eax",
		"\tmovsbq\t(%rbx), %rax",
		"\tmovswl\t%cx, %eax",
		"\tmovswq\t%si, %r8",
		"\tmovslq\t%ecx, %rax",
		"\tmovzbw\t%cl, %ax",
		"\tmovzbl\t%sil, %r9d",
		"\tmovzbq\t%dl, %rax",
		"\tmovzwl\t(%rax), %eax",
		"\tmovzwq\t%cx, %rcx",
		"\tsete\t%al",
		"\tsetl\t%r10b",
		"\tsetnp\t%dil",
		"\tjb\t.L2.1",
		"\tjge\t.L2.1",
		"\tjp\t.L2.1",
		"\tjmp\t.L2.1",
		"\tpushq\t%rbp",
		"\tpopq\t%rbp",
		"\tleaq\t8(%rax), %rcx",
		"\tleal\t8(%rax), %ecx",
		"\tmovq\t%xmm0, %rax",
		"\tmovq\t%rcx, %xmm1",
		"\taddss\t%xmm1, %xmm0",
		"\taddsd\t(%rax), %xmm2",
		"\tsubss\t%xmm3, %xmm2",
		"\tsubsd\t%xmm4, %xmm5",
		"\tmulss\t%xmm6, %xmm7",
		"\tmulsd\t%xmm8, %xmm9",
		"\tdivss\t%xmm10, %xmm11",
		"\tdivsd\t%xmm12, %xmm13",
		"\tucomiss\t%xmm1, %xmm0",
		"\tucomisd\t%xmm3, %xmm2",
		"\txorps\t%xmm2, %xmm2",
		"\tcvtsi2ssl\t%eax, %xmm1",
		"\tcvtsi2ssq\t%rax, %xmm1",
		"\tcvtsi2sdl\t(%rbx), %xmm0",
		"\tcvtsi2sdq\t%rcx, %xmm0",
		"\tcvttss2sil\t%xmm1, %eax",
		"\tcvttss2siq\t%xmm1, %rax",
		"\tcvttsd2sil\t%xmm0, %edx",
		"\tcvttsd2siq\t%xmm0, %rdx",
		"\tcvtss2sd\t%xmm1, %xmm0",
		"\tcvtsd2ss\t(%rax), %xmm0",
		"\tflds\t(%rax)",
		"\tfldl\t8(%rax)",
		"\tfldt\t-16(%rbp)",
		"\tfstps\t(%rax)",
		"\tfstpl\t8(%rax)",
		"\tfstpt\t-16(%rbp)",
		"\tfildl\t(%rax)",
		"\tfildq\t(%rax)",
		"\tfistpl\t(%rax)",
		"\tfistpq\t-8(%rbp)",
		"\tfadd\t%st(1), %st",
		"\tfsub\t%st(1), %st",
		"\tfmul\t%st(1), %st",
		"\tfdiv\t%st(1), %st",
		"\tfchs",
		"\tfucomip\t%st(1), %st",
		"\tfstp\t%st(0)",
		"\tfnstcw\t-2(%rbp)",
		"\tfldcw\t-4(%rbp)",
		"\tret",
		".L2.1:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct cg_block *target;

	/* The suffix of each family at each width. */
	check_sized_suffixes();

	fixture_open(&fx);
	block = cg_block_new(&fx.func);
	target = cg_block_new(&fx.func);

	/* Two-operand arithmetic: the width of the first operand, the destination, picks the suffix. */
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 1), cg_opd_reg(X64_RCX, 1));
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 2), cg_opd_imm(300, 2));
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 4), cg_opd_imm(-1, 4));
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RCX, 8));
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 8), cg_opd_imm(5, 8));
	add2(block, X64_CMP, cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 4), cg_opd_reg(X64_RAX, 4));
	add2(block, X64_TEST, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_SUB, cg_opd_reg(X64_RDX, 4), cg_opd_mem(X64_RSP, CG_REG_NONE, 1, 8, 4));
	add2(block, X64_AND, cg_opd_reg(X64_RSI, 1), cg_opd_imm(15, 1));
	add2(block, X64_OR, cg_opd_reg(X64_RCX, 2), cg_opd_reg(X64_RDX, 2));
	add2(block, X64_XOR, cg_opd_reg(X64_R8, 8), cg_opd_imm(-2, 8));

	/* One-operand arithmetic and the shifts, whose count is an immediate or %cl. */
	add1(block, X64_NEG, cg_opd_reg(X64_RAX, 4));
	add1(block, X64_NOT, cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_SHL, cg_opd_reg(X64_RAX, 8), cg_opd_imm(3, 1));
	add2(block, X64_SHR, cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RCX, 1));
	add2(block, X64_SAR, cg_opd_reg(X64_RAX, 1), cg_opd_imm(1, 1));

	/* Multiplies in the two and the three operand forms: the immediate comes first in the text. */
	add2(block, X64_IMUL2, cg_opd_reg(X64_RAX, 2), cg_opd_reg(X64_RCX, 2));
	add2(block, X64_IMUL2, cg_opd_reg(X64_RDI, 4), cg_opd_reg(X64_RSI, 4));
	add2(block, X64_IMUL2, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 8, 8));
	add3(block, X64_IMUL3, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RBX, 4), cg_opd_imm(5, 4));
	add3(block, X64_IMUL3, cg_opd_reg(X64_R9, 8), cg_opd_mem(X64_RSI, CG_REG_NONE, 1, 0, 8), cg_opd_imm(-3, 8));

	/* The division family: only the divisor is written; the others are implicit. */
	add2(block, X64_CQTO, cg_opd_reg(X64_RDX, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CLTD, cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RAX, 4));
	add3(block, X64_IDIV, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RCX, 4));
	add3(block, X64_IDIV, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RDX, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 8));
	add3(block, X64_DIV, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RSI, 4));
	add3(block, X64_DIV, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RDX, 8), cg_opd_reg(X64_R10, 8));

	/* Extensions: the suffix names the source width and then the destination width. */
	add2(block, X64_MOVSX, cg_opd_reg(X64_RAX, 2), cg_opd_reg(X64_RCX, 1));
	add2(block, X64_MOVSX, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RDI, 1));
	add2(block, X64_MOVSX, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 1));
	add2(block, X64_MOVSX, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RCX, 2));
	add2(block, X64_MOVSX, cg_opd_reg(X64_R8, 8), cg_opd_reg(X64_RSI, 2));
	add2(block, X64_MOVSX, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RCX, 4));
	add2(block, X64_MOVZX, cg_opd_reg(X64_RAX, 2), cg_opd_reg(X64_RCX, 1));
	add2(block, X64_MOVZX, cg_opd_reg(X64_R9, 4), cg_opd_reg(X64_RSI, 1));
	add2(block, X64_MOVZX, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RDX, 1));
	add2(block, X64_MOVZX, cg_opd_reg(X64_RAX, 4), cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 2));
	add2(block, X64_MOVZX, cg_opd_reg(X64_RCX, 8), cg_opd_reg(X64_RCX, 2));

	/* Conditions: a set takes its byte register, a jump its target block. */
	add2(block, X64_SETCC, cg_opd_reg(X64_RAX, 1), cg_opd_imm(X64_CC_E, 4));
	add2(block, X64_SETCC, cg_opd_reg(X64_R10, 1), cg_opd_imm(X64_CC_L, 4));
	add2(block, X64_SETCC, cg_opd_reg(X64_RDI, 1), cg_opd_imm(X64_CC_NP, 4));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_B, 4), cg_opd_block(1));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_GE, 4), cg_opd_block(1));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_P, 4), cg_opd_block(1));
	add1(block, X64_JMP, cg_opd_block(1));

	/* Stack and address instructions. */
	add1(block, X64_PUSH, cg_opd_reg(X64_RBP, 8));
	add1(block, X64_POP, cg_opd_reg(X64_RBP, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RCX, 8), cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 8, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RCX, 4), cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 8, 4));

	/* Vector registers: the move between a general and a vector register, the arithmetic and the comparisons. */
	add2(block, X64_MOVQ_TO_GPR, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_XMM0, 8));
	add2(block, X64_MOVQ_TO_XMM, cg_opd_reg(X64_XMM1, 8), cg_opd_reg(X64_RCX, 8));
	add2(block, X64_ADDSS, cg_opd_reg(X64_XMM0, 4), cg_opd_reg(X64_XMM1, 4));
	add2(block, X64_ADDSD, cg_opd_reg(X64_XMM2, 8), cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_SUBSS, cg_opd_reg(X64_XMM2, 4), cg_opd_reg(X64_XMM3, 4));
	add2(block, X64_SUBSD, cg_opd_reg(X64_XMM5, 8), cg_opd_reg(X64_XMM4, 8));
	add2(block, X64_MULSS, cg_opd_reg(X64_XMM7, 4), cg_opd_reg(X64_XMM6, 4));
	add2(block, X64_MULSD, cg_opd_reg(X64_XMM9, 8), cg_opd_reg(X64_XMM8, 8));
	add2(block, X64_DIVSS, cg_opd_reg(X64_XMM11, 4), cg_opd_reg(X64_XMM10, 4));
	add2(block, X64_DIVSD, cg_opd_reg(X64_XMM13, 8), cg_opd_reg(X64_XMM12, 8));
	add2(block, X64_UCOMISS, cg_opd_reg(X64_XMM0, 4), cg_opd_reg(X64_XMM1, 4));
	add2(block, X64_UCOMISD, cg_opd_reg(X64_XMM2, 8), cg_opd_reg(X64_XMM3, 8));
	add1(block, X64_XMM_ZERO, cg_opd_reg(X64_XMM2, 16));

	/* Conversions: the integer width picks the suffix, the vector register the rest of the name. */
	add2(block, X64_CVTSI2SS, cg_opd_reg(X64_XMM1, 4), cg_opd_reg(X64_RAX, 4));
	add2(block, X64_CVTSI2SS, cg_opd_reg(X64_XMM1, 4), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_CVTSI2SD, cg_opd_reg(X64_XMM0, 8), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 4));
	add2(block, X64_CVTSI2SD, cg_opd_reg(X64_XMM0, 8), cg_opd_reg(X64_RCX, 8));
	add2(block, X64_CVTTSS2SI, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_XMM1, 4));
	add2(block, X64_CVTTSS2SI, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_XMM1, 4));
	add2(block, X64_CVTTSD2SI, cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_XMM0, 8));
	add2(block, X64_CVTTSD2SI, cg_opd_reg(X64_RDX, 8), cg_opd_reg(X64_XMM0, 8));
	add2(block, X64_CVTSS2SD, cg_opd_reg(X64_XMM0, 8), cg_opd_reg(X64_XMM1, 4));
	add2(block, X64_CVTSD2SS, cg_opd_reg(X64_XMM0, 4), cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 8));

	/* The x87 stack: memory operands of 4, 8 and 10 bytes, integers of 4 and 8, the arithmetic by its code. */
	add1(block, X64_FLD, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 4));
	add1(block, X64_FLD, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 8, 8));
	add1(block, X64_FLD, cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -16, 10));
	add1(block, X64_FSTP, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 4));
	add1(block, X64_FSTP, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 8, 8));
	add1(block, X64_FSTP, cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -16, 10));
	add1(block, X64_FILD, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 4));
	add1(block, X64_FILD, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 8));
	add1(block, X64_FISTP, cg_opd_mem(X64_RAX, CG_REG_NONE, 1, 0, 4));
	add1(block, X64_FISTP, cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -8, 8));
	add1(block, X64_FARITH, cg_opd_imm(X64_FARITH_ADD, 4));
	add1(block, X64_FARITH, cg_opd_imm(X64_FARITH_SUB, 4));
	add1(block, X64_FARITH, cg_opd_imm(X64_FARITH_MUL, 4));
	add1(block, X64_FARITH, cg_opd_imm(X64_FARITH_DIV, 4));
	add0(block, X64_FCHS);
	add0(block, X64_FUCOMIP);
	add0(block, X64_FPOP);
	add1(block, X64_FNSTCW, cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -2, 2));
	add1(block, X64_FLDCW, cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -4, 2));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	add1(target, X64_RET, cg_opd_imm(0, 4));
	expect_text("mnemonic suffixes", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit zext32 and zero. */
static void
test_emit_zext32_and_zero(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tmovl\t%ecx, %eax",
		"\tmovl\t%r9d, %r8d",
		"\tmovl\t12(%rbx), %esi",
		"\txorl\t%eax, %eax",
		"\txorl\t%r9d, %r9d",
		"\txorl\t%edx, %edx",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* A 32-bit move that clears the upper half of the destination, from a register and from memory. */
	add2(block, X64_ZEXT32, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RCX, 4));
	add2(block, X64_ZEXT32, cg_opd_reg(X64_R8, 4), cg_opd_reg(X64_R9, 4));
	add2(block, X64_ZEXT32, cg_opd_reg(X64_RSI, 4), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 12, 4));

	/* A zero is the exclusive or of the register with itself; the operand is written twice. */
	add1(block, X64_ZERO, cg_opd_reg(X64_RAX, 4));
	add1(block, X64_ZERO, cg_opd_reg(X64_R9, 4));
	add1(block, X64_ZERO, cg_opd_reg(X64_RDX, 4));
	expect_text("zext32 and zero", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit jump table. */
static void
test_emit_jump_table(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tcmpl\t$2, %eax",
		"\tleaq\t.L2.j0(%rip), %r11",
		"\tmovslq\t(%r11,%rax,4), %rax",
		"\taddq\t%r11, %rax",
		"\tjmp\t*%rax",
		"\t.p2align\t2",
		".L2.j0:",
		"\t.long\t.L2.1-.L2.j0",
		"\t.long\t.L2.2-.L2.j0",
		"\t.long\t.L2.1-.L2.j0",
		".L2.1:",
		"\tleaq\t.L2.j3(%rip), %r10",
		"\tmovslq\t(%r10,%r11,4), %r11",
		"\taddq\t%r10, %r11",
		"\tjmp\t*%r11",
		"\t.p2align\t2",
		".L2.j3:",
		"\t.long\t.L2.2-.L2.j3",
		".L2.2:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);

	/* The first table: an instruction before the jump, three entries, and the label of the table after the jump. */
	block = cg_block_new(&fx.func);
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 4), cg_opd_imm(2, 4));
	add2(block, X64_JMP_TABLE, cg_opd_reg(X64_RAX, 8), cg_opd_imm(0, 4));
	add1(block, X64_JT_TARGET, cg_opd_block(1));
	add1(block, X64_JT_TARGET, cg_opd_block(2));
	add1(block, X64_JT_TARGET, cg_opd_block(1));

	/* The second: its index is in r11, so the table address goes to r10; its number is written in the labels. */
	block = cg_block_new(&fx.func);
	add2(block, X64_JMP_TABLE, cg_opd_reg(X64_R11, 8), cg_opd_imm(3, 4));
	add1(block, X64_JT_TARGET, cg_opd_block(2));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("jump table", &fx, expected);
	fixture_close(&fx);
}

/* Checks emit block labels. */
static void
test_emit_block_labels(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tjmp\t.L2.2",
		".L2.1:",
		".L2.2:",
		"\tjmp\t.L2.0",
		".L2.3:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;
	struct zc_buf label;

	fixture_open(&fx);

	/* Every block has a label, the entry block and an empty block included, in the order of the blocks. */
	block = cg_block_new(&fx.func);
	add1(block, X64_JMP, cg_opd_block(2));
	cg_block_new(&fx.func);
	block = cg_block_new(&fx.func);
	add1(block, X64_JMP, cg_opd_block(0));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("block labels", &fx, expected);

	/* The label of a block and of a table are the ones the code generator's own functions write. */
	zc_buf_init(&label);
	cg_emit_block_label(&fx.module, fx.function_symbol, 7, &label);
	zc_buf_putc(&label, 0);
	CHECK_STR((const char *)label.data, ".L2.7");
	zc_buf_reset(&label);
	cg_emit_local_label(&fx.module, fx.function_symbol, 'j', 1, &label);
	zc_buf_putc(&label, 0);
	CHECK_STR((const char *)label.data, ".L2.j1");
	zc_buf_free(&label);
	fixture_close(&fx);
}

/* Checks that a jump to the next block falls through and that a conditional jump to it before a jump elsewhere is inverted. */
static void
test_emit_fall_through(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tcmpl\t$2, %eax",
		"\tjbe\t.L2.2",
		".L2.1:",
		"\tjne\t.L2.0",
		"\tjmp\t.L2.3",
		".L2.2:",
		".L2.3:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);

	/* A conditional jump to the next block and a jump to a later one: the opposite condition jumps to the later one. */
	block = cg_block_new(&fx.func);
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 4), cg_opd_imm(2, 4));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_A, 4), cg_opd_block(1));
	add1(block, X64_JMP, cg_opd_block(2));

	/* A conditional jump elsewhere stays, and so does the jump after it to a block that does not follow. */
	block = cg_block_new(&fx.func);
	add2(block, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(0));
	add1(block, X64_JMP, cg_opd_block(3));

	/* A jump to the next block is left out. */
	block = cg_block_new(&fx.func);
	add1(block, X64_JMP, cg_opd_block(3));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("fall through", &fx, expected);
	fixture_close(&fx);
}

/* Checks that a floating-point comparison's branches, which end a block as two conditional jumps and a jump, invert only the conditional jump that goes to the next block. */
static void
test_emit_fall_through_second_branch(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\tcmpl\t$2, %eax",
		"\tja\t.L2.2",
		"\tjae\t.L2.3",
		".L2.1:",
		"\tret",
		".L2.2:",
		"\tret",
		".L2.3:",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);

	/* Two conditional jumps and a jump: the first goes to block 2, the second to the next block, the jump to block 3. */
	block = cg_block_new(&fx.func);
	add2(block, X64_CMP, cg_opd_reg(X64_RAX, 4), cg_opd_imm(2, 4));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_A, 4), cg_opd_block(2));
	add2(block, X64_JCC, cg_opd_imm(X64_CC_B, 4), cg_opd_block(1));
	add1(block, X64_JMP, cg_opd_block(3));

	/* Three blocks that return. */
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	block = cg_block_new(&fx.func);
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("fall through, second jump", &fx, expected);
	fixture_close(&fx);
}

/* Checks that the register moves that copy a value to the register it is already in are gone from compiled code: a chain of additions keeps one register, with no move between the steps. */
static void
test_emit_copies_removed(void)
{
	static const char text[] =
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v3 = add.i32 v2, 2\n"
	    "  v4 = mul.i32 v3, v3\n"
	    "  ret v4\n"
	    "}\n";
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf out;
	int status;

	/* Reads the function and writes the assembly of the whole module. */
	zc_diag_init(&diag, "test_x64_emit", NULL);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	status = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(status, 0);
	zc_buf_init(&out);
	if (status == 0) {
		status = cg_compile(&module, 1, &out, &diag);
		CHECK_I64(status, 0);
		zc_buf_putc(&out, 0);
	}

	/* The two additions follow one another on the same register: a move between them would have been the copy of a value to itself. */
	if (status == 0)
		CHECK(strstr((const char *)out.data, "\taddl\t$1, %eax\n\taddl\t$2, %eax\n") != NULL);

	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks emit c17 forms. */
static void
test_emit_c17_forms(void)
{
	static const char *const expected[] = {
		".L2.0:",
		"\txchgq\t%rax, (%rdi)",
		"\txchgl\t%ecx, 8(%rsi)",
		"\txchgb\t%dl, (%rbx)",
		"\tlock xaddq\t%rax, (%rdi)",
		"\tlock xaddw\t%cx, 2(%rdi)",
		"\tlock cmpxchgq\t%rcx, (%rdi)",
		"\tlock cmpxchgl\t%ecx, (%rdi)",
		"\tlock cmpxchgb\t%cl, 1(%rdi)",
		"\tlock addl\t$1, (%rdi)",
		"\tlock andq\t%rax, (%rdi)",
		"\tlock orw\t$4, 6(%rdi)",
		"\tlock xorb\t%cl, (%rdi)",
		"\tmfence",
		"\tmovq\t%fs:0, %rax",
		"\tmovq\t%fs:0, %r9",
		"\tleaq\tt@tpoff(%rax), %rax",
		"\tleaq\tt@tpoff+4(%rcx), %rdx",
		"\tmovq\tt@gottpoff(%rip), %rcx",
		"\taddq\t%rcx, %rax",
		"\t.byte\t0x66",
		"\tleaq\tt@tlsgd(%rip), %rdi",
		"\t.short\t0x6666",
		"\t.byte\t0x48",
		"\tcall\t__tls_get_addr@PLT",
		"\t.byte\t0x66",
		"\tleaq\tt@tlsgd+8(%rip), %rdi",
		"\t.short\t0x6666",
		"\t.byte\t0x48",
		"\tcall\t__tls_get_addr@PLT",
		"\tret",
		NULL
	};
	struct emit_fixture fx;
	struct cg_block *block;

	fixture_open(&fx);
	block = cg_block_new(&fx.func);

	/* An exchange: the register is first in MIR and in the text. */
	add2(block, X64_XCHG, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_XCHG, cg_opd_reg(X64_RCX, 4), cg_opd_mem(X64_RSI, CG_REG_NONE, 1, 8, 4));
	add2(block, X64_XCHG, cg_opd_reg(X64_RDX, 1), cg_opd_mem(X64_RBX, CG_REG_NONE, 1, 0, 1));

	/* Locked exchange-and-add and compare-and-swap: the expected value in rax is implicit. */
	add2(block, X64_LOCK_XADD, cg_opd_reg(X64_RAX, 8), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 8));
	add2(block, X64_LOCK_XADD, cg_opd_reg(X64_RCX, 2), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 2, 2));
	add3(block, X64_LOCK_CMPXCHG, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RCX, 8), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 8));
	add3(block, X64_LOCK_CMPXCHG, cg_opd_reg(X64_RAX, 4), cg_opd_reg(X64_RCX, 4), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 4));
	add3(block, X64_LOCK_CMPXCHG, cg_opd_reg(X64_RAX, 1), cg_opd_reg(X64_RCX, 1), cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 1, 1));

	/* Locked read-modify-write of memory: the operand that is not memory is first in the text. */
	add2(block, X64_LOCK_ADD, cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 4), cg_opd_imm(1, 4));
	add2(block, X64_LOCK_AND, cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 8), cg_opd_reg(X64_RAX, 8));
	add2(block, X64_LOCK_OR, cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 6, 2), cg_opd_imm(4, 2));
	add2(block, X64_LOCK_XOR, cg_opd_mem(X64_RDI, CG_REG_NONE, 1, 0, 1), cg_opd_reg(X64_RCX, 1));
	add0(block, X64_MFENCE);

	/* The thread pointer, and the local-exec and initial-exec forms built on it. */
	add1(block, X64_FS_BASE, cg_opd_reg(X64_RAX, 8));
	add1(block, X64_FS_BASE, cg_opd_reg(X64_R9, 8));
	add2(block, X64_LEA, cg_opd_reg(X64_RAX, 8), symmem_with_base(fx.tls_symbol + 1, 0, CG_REF_TLS_LE, X64_RAX));
	add2(block, X64_LEA, cg_opd_reg(X64_RDX, 8), symmem_with_base(fx.tls_symbol + 1, 4, CG_REF_TLS_LE, X64_RCX));
	add2(block, X64_MOV, cg_opd_reg(X64_RCX, 8), cg_opd_symmem(fx.tls_symbol + 1, 0, CG_REF_TLS_IE, 8));
	add2(block, X64_ADD, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RCX, 8));

	/* The general-dynamic sequence, whose byte count the linker relies on. */
	add1(block, X64_TLS_GD, cg_opd_sym(fx.tls_symbol + 1, 0, CG_REF_TLS_GD));
	add1(block, X64_TLS_GD, cg_opd_sym(fx.tls_symbol + 1, 8, CG_REF_TLS_GD));
	add1(block, X64_RET, cg_opd_imm(0, 4));
	expect_text("c17 forms", &fx, expected);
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
	test_emit_registers();
	test_emit_memory_forms();
	test_emit_rip_got_plt();
	test_emit_mnemonic_suffixes();
	test_emit_zext32_and_zero();
	test_emit_jump_table();
	test_emit_block_labels();
	test_emit_fall_through();
	test_emit_fall_through_second_branch();
	test_emit_copies_removed();
	test_emit_c17_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

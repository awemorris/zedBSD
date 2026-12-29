/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 lowering of the C99 and C17 operations: the
 * stack save and restore of variable length arrays, the thread-local
 * access models ([TLS] 4.1.6, 4.3.6, 4.4.6), the atomics ([SDM3] 8.1.2,
 * 8.2), and the complex values of the calling convention ([X64] 3.2.3),
 * compared with MIR texts written by hand, and run on the host through
 * the loader where the host is x86_64.
 *
 * Every function is written as IR text, lowered, and printed one
 * instruction per line as "block: OPCODE operands".  Operands are written
 * destination first; "vN" is virtual register N (the registers of the IR
 * function come first, in order, from v0, then the temporaries the
 * selection makes), "%name" a physical register, ".N" the width of the
 * access in bytes, "sN" a frame slot and "$name" a symbol.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "tests/x64run.h"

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

/* The names of the ways a symbol is referenced, indexed by enum cg_sym_ref. */
static const char *const reference_names[6] = {
	"pcrel", "got", "call", "tpoff", "gottpoff", "tlsgd"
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

/* An IR module taken through the code generator and the assembler and loaded into memory. */
struct unit {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
	int loaded;
};

/* Two doubles, which the host passes and returns as the psABI passes a double _Complex. */
struct host_double_pair {
	double real;
	double imaginary;
};

/* Whether the generated code can be run here: it is x86_64 machine code. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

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
			zc_buf_printf(out, " %s", reference_names[operand->u.mem.ref]);
			if (operand->u.mem.base != CG_REG_NONE) {
				zc_buf_puts(out, " base ");
				print_register(out, operand->u.mem.base);
			}
		}

		zc_buf_printf(out, "].%u", operand->size);
		break;

	case CG_OPD_SYM:
		symbol = ir_symbol_at(module, operand->u.sym.symbol - 1);
		zc_buf_printf(out, "$%s %s", symbol->name, reference_names[operand->u.sym.ref]);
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
	zc_diag_init(&fx->diag, "test_x64_c17", NULL);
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

	fx->ir = ir_symbol_at(&fx->module, symbol)->func;

	/* Lowers it as the code generator would. */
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

/* Lowers a function and compares its machine code with the expected lines; shared says whether the module may go into a shared object. */
static void
expect_function(
	const char *name,
	const char *const *ir_lines,
	const char *function,
	int shared,
	const char *const *expected_lines)
{
	struct fixture fx;
	struct zc_buf actual;
	struct zc_buf expected;

	/* Lowers the function. */
	fixture_parse(&fx, ir_lines);
	if (fx.parsed) {
		fx.module.may_be_shared = shared;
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

/*
 * Checks stacksave and stackrestore: the position is the stack pointer, and the restore puts it back.
 *
 * Values referenced: [X64] 3.2.2 (rsp is the end of the frame; an alloca of 32 bytes is rounded up to a multiple of 16).
 */
static void
test_x64_stacksave_restore(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  v1 = stacksave",
		"  v2 = alloca 32 align 16",
		"  stackrestore v1",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MOV v0.8, %rsp.8",
		"1: MOV v2.8, $32",
		"1: ADD v2.8, $15",
		"1: AND v2.8, $-16",
		"1: SUB %rsp.8, v2.8",
		"1: ALLOCA_ADDR v1.8",
		"1: MOV %rsp.8, v0.8",
		"1: RET mask=0",
		NULL
	};

	expect_function("stacksave restore", ir, "f", 0, expected);
}

/*
 * Checks the local-exec model: a thread-local symbol defined here, in an executable, is read from the thread pointer plus a constant.
 *
 * Procedure referenced: [TLS] 4.4.6 (x86-64 local exec: movq %fs:0, %rax; leaq x@tpoff(%rax), %rax).
 */
static void
test_x64_tls_local_exec(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: FS_BASE v0.8",
		"1: LEA v0.8, [$t+0 tpoff base v0].8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: JMP b1",
		"1: FS_BASE v0.8",
		"1: LEA v0.8, [$t+8 tpoff base v0].8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("local exec", ir, "f", 0, expected);
	expect_function("local exec with an offset", ir, "g", 0, expected_offset);
}

/*
 * Checks the initial-exec model: a thread-local symbol of another module has its thread offset in a GOT slot.
 *
 * Procedure referenced: [TLS] 4.3.6 (x86-64 initial exec: movq x@gottpoff(%rip), %rax; addq %fs:0, %rax).
 */
static void
test_x64_tls_initial_exec(void)
{
	static const char *const ir[] = {
		"declare object $e tls",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e",
		"  ret v1",
		"}",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e+16",
		"  ret v1",
		"}",
		"func $h global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $e+4294967296",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_far[] = {
		"0: JMP b1",
		"1: FS_BASE v0.8",
		"1: MOV v1.8, [$e+0 gottpoff].8",
		"1: ADD v0.8, v1.8",
		"1: MOVABS v2.8, $4294967296",
		"1: ADD v0.8, v2.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: FS_BASE v0.8",
		"1: MOV v1.8, [$e+0 gottpoff].8",
		"1: ADD v0.8, v1.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: JMP b1",
		"1: FS_BASE v0.8",
		"1: MOV v1.8, [$e+0 gottpoff].8",
		"1: ADD v0.8, v1.8",
		"1: ADD v0.8, $16",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};

	expect_function("initial exec", ir, "f", 0, expected);
	expect_function("initial exec with an offset", ir, "g", 0, expected_offset);
	expect_function("initial exec with a far offset", ir, "h", 0, expected_far);
}

/*
 * Checks the general-dynamic model: the call finds the address in rax, and its 16 bytes keep the form the linker relaxes.
 *
 * Procedure referenced: [TLS] 4.1.6 (x86-64 general dynamic: data16 leaq x@tlsgd(%rip), %rdi;
 * data16 data16 rex64 call __tls_get_addr@PLT, 16 bytes in all); [SDM2] LEA (REX.W 8D /r) and
 * CALL (E8 rel32) encodings.
 */
static void
test_x64_tls_general_dynamic(void)
{
	static const char *const ir[] = {
		"object $t size 16 align 8 global tls zero",
		"func $f global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t",
		"  ret v1",
		"}",
		"func $g global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+8",
		"  ret v1",
		"}",
		"func $h global () -> i64 {",
		"b0:",
		"  v1 = globaladdr $t+4294967296",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const expected_far[] = {
		"0: JMP b1",
		"1: TLS_GD $t tlsgd",
		"1: MOV v0.8, %rax.8",
		"1: MOVABS v1.8, $4294967296",
		"1: ADD v0.8, v1.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: TLS_GD $t tlsgd",
		"1: MOV v0.8, %rax.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected_offset[] = {
		"0: JMP b1",
		"1: TLS_GD $t tlsgd",
		"1: MOV v0.8, %rax.8",
		"1: ADD v0.8, $8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const unsigned char head[4] = { 0x66, 0x48, 0x8D, 0x3D };
	static const unsigned char tail[4] = { 0x66, 0x66, 0x48, 0xE8 };
	struct fixture fx;
	struct zc_buf text;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	uint32_t text_index;
	size_t position;
	size_t found;
	size_t number;
	int seen;
	int status;

	expect_function("general dynamic", ir, "f", 1, expected);
	expect_function("general dynamic with an offset", ir, "g", 1, expected_offset);
	expect_function("general dynamic with a far offset", ir, "h", 1, expected_far);

	/* Compiles and assembles the module, then finds the 16-byte sequence in the code. */
	fixture_parse(&fx, ir);
	if (!fx.parsed) {
		fixture_close(&fx);
		return;
	}

	fx.module.may_be_shared = 1;
	zc_buf_init(&text);
	zc_obj_init(&obj, &zc_target_x86_64);
	status = cg_compile(&fx.module, 0, &text, &fx.diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = as_assemble("case.s", (const char *)text.data, text.length, &zc_target_x86_64, &obj, &fx.diag);
		CHECK_I64(status, 0);
	}

	if (status == 0) {
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		section = zc_obj_section_at(&obj, text_index);

		/* The sequence starts at the 66 48 8D 3D of the data16 lea and the call's prefixes 66 66 48 E8 follow after the 4-byte displacement. */
		found = (size_t)-1;
		for (position = 0;
		     position + 16 <= section->data.length;
		     position++) {
			if (memcmp(section->data.data + position, head, 4) == 0 &&
			    memcmp(section->data.data + position + 8, tail, 4) == 0) {
				found = position;
				break;
			}
		}

		CHECK(found != (size_t)-1);
		if (found != (size_t)-1) {
			/* The descriptor is relocated by R_X86_64_TLSGD and the call by R_X86_64_PLT32, each with the addend -4 of a displacement at the end of its instruction. */
			seen = 0;
			for (number = 0;
			     number < section->relocs.count;
			     number++) {
				reloc = (const struct zc_obj_reloc *)zc_vec_at((struct zc_vec *)&section->relocs, number);
				if (reloc->offset == found + 4) {
					CHECK_U64(reloc->type, ZC_R_X86_64_TLSGD);
					CHECK_I64(reloc->addend, -4);
					seen |= 1;
				}

				if (reloc->offset == found + 12) {
					CHECK_U64(reloc->type, ZC_R_X86_64_PLT32);
					CHECK_I64(reloc->addend, -4);
					seen |= 2;
				}
			}

			CHECK_I64(seen, 3);
		}
	}

	zc_obj_free(&obj);
	zc_buf_free(&text);
	fixture_close(&fx);
}

/*
 * Checks atomic loads and stores: every load is a move, and a store is a move except when sequentially consistent, which exchanges.
 *
 * Procedure referenced: [SDM3] 8.2.2 (loads are not reordered with loads, stores not with stores);
 * 8.1.2.2 (XCHG with memory is locked, so it orders the store before later loads).
 */
static void
test_x64_atomic_load_store(void)
{
	static const char *const load_ir[] = {
		"func $f global (i64 v1) -> i32 {",
		"b0:",
		"  v2 = atomic.load.i32 [v1] relaxed",
		"  v3 = atomic.load.i32 [v1] acquire",
		"  v4 = atomic.load.i32 [v1] seq_cst",
		"  ret v4",
		"}",
		"func $g global (i64 v1) -> void {",
		"b0:",
		"  v2 = atomic.load.i8 [v1] seq_cst",
		"  v3 = atomic.load.i16 [v1] seq_cst",
		"  v4 = atomic.load.i64 [v1] seq_cst",
		"  ret",
		"}",
		NULL
	};
	static const char *const load_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v1.4, [v0+0].4",
		"1: MOV v2.4, [v0+0].4",
		"1: MOV v3.4, [v0+0].4",
		"1: MOV %rax.4, v3.4",
		"1: RET mask=1",
		NULL
	};
	static const char *const sizes_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOV v1.1, [v0+0].1",
		"1: MOV v2.2, [v0+0].2",
		"1: MOV v3.8, [v0+0].8",
		"1: RET mask=0",
		NULL
	};
	static const char *const store_ir[] = {
		"func $f global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  atomic.store.i32 [v1], v2 relaxed",
		"  atomic.store.i32 [v1], v2 release",
		"  atomic.store.i32 [v1], v2 seq_cst",
		"  ret",
		"}",
		"func $g global (i64 v1, i8 v2, i16 v3, i64 v4) -> void {",
		"b0:",
		"  atomic.store.i8 [v1], v2 relaxed",
		"  atomic.store.i16 [v1], v3 release",
		"  atomic.store.i64 [v1], v4 relaxed",
		"  atomic.store.i8 [v1], v2 seq_cst",
		"  atomic.store.i16 [v1], v3 seq_cst",
		"  atomic.store.i64 [v1], v4 seq_cst",
		"  ret",
		"}",
		NULL
	};
	static const char *const store_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV [v0+0].4, v1.4",
		"1: MOV [v0+0].4, v1.4",
		"1: MOV v2.4, v1.4",
		"1: XCHG v2.4, [v0+0].4",
		"1: RET mask=0",
		NULL
	};
	static const char *const store_sizes_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.1, %rsi.1",
		"0: MOV v2.2, %rdx.2",
		"0: MOV v3.8, %rcx.8",
		"0: JMP b1",
		"1: MOV [v0+0].1, v1.1",
		"1: MOV [v0+0].2, v2.2",
		"1: MOV [v0+0].8, v3.8",
		"1: MOV v4.1, v1.1",
		"1: XCHG v4.1, [v0+0].1",
		"1: MOV v5.2, v2.2",
		"1: XCHG v5.2, [v0+0].2",
		"1: MOV v6.8, v3.8",
		"1: XCHG v6.8, [v0+0].8",
		"1: RET mask=0",
		NULL
	};

	expect_function("loads", load_ir, "f", 0, load_expected);
	expect_function("load sizes", load_ir, "g", 0, sizes_expected);
	expect_function("stores", store_ir, "f", 0, store_expected);
	expect_function("store sizes", store_ir, "g", 0, store_sizes_expected);
}

/*
 * Checks read-modify-write: exchange, add and subtract are one locked instruction; and, or and xor whose old value is read loop on a locked compare-and-exchange.
 *
 * Procedure referenced: [SDM2] XCHG, XADD, NEG and CMPXCHG pages; subtracting is adding the negation.
 */
static void
test_x64_atomic_rmw(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.xchg.i32 [v1], v2 seq_cst",
		"  v4 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  v5 = atomic.rmw.sub.i32 [v1], v2 seq_cst",
		"  v6 = atomic.rmw.and.i32 [v1], v2 seq_cst",
		"  ret v6",
		"}",
		"func $g global (i64 v1, i8 v2, i64 v3) -> i64 {",
		"b0:",
		"  v4 = atomic.rmw.xchg.i8 [v1], v2 relaxed",
		"  v5 = atomic.rmw.add.i64 [v1], v3 acq_rel",
		"  v6 = atomic.rmw.or.i64 [v1], 12 seq_cst",
		"  v7 = atomic.rmw.xor.i8 [v1], v2 seq_cst",
		"  ret v6",
		"}",
		"func $h global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v1 = atomic.rmw.add.i64 [v1], v2 seq_cst",
		"  ret v1",
		"}",
		"object $cell size 8 align 8 global zero",
		"func $i global () -> i64 {",
		"b0:",
		"  v2 = globaladdr $cell",
		"  v1 = atomic.rmw.and.i64 [v2], 3 seq_cst",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const first_register_expected[] = {
		"0: JMP b1",
		"1: MOV v1.8, [$cell+0 got].8",
		"1: MOV %rax.8, [v1+0].8",
		"1: JMP b2",
		"2: MOV v2.8, %rax.8",
		"2: AND v2.8, $3",
		"2: LOCK_CMPXCHG %rax.8, v2.8, [v1+0].8",
		"2: JCC NE, b2",
		"2: JMP b3",
		"3: MOV v0.8, %rax.8",
		"3: MOV %rax.8, v0.8",
		"3: RET mask=1",
		NULL
	};
	static const char *const alias_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: MOV v2.8, v1.8",
		"1: LOCK_XADD v2.8, [v0+0].8",
		"1: MOV v0.8, v2.8",
		"1: MOV %rax.8, v0.8",
		"1: RET mask=1",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: MOV v2.4, v1.4",
		"1: XCHG v2.4, [v0+0].4",
		"1: MOV v3.4, v1.4",
		"1: LOCK_XADD v3.4, [v0+0].4",
		"1: MOV v4.4, v1.4",
		"1: NEG v4.4",
		"1: LOCK_XADD v4.4, [v0+0].4",
		"1: MOV %rax.4, [v0+0].4",
		"1: JMP b2",
		"2: MOV v6.4, %rax.4",
		"2: AND v6.4, v1.4",
		"2: LOCK_CMPXCHG %rax.4, v6.4, [v0+0].4",
		"2: JCC NE, b2",
		"2: JMP b3",
		"3: MOV v5.4, %rax.4",
		"3: MOV %rax.4, v5.4",
		"3: RET mask=1",
		NULL
	};
	static const char *const sizes_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.1, %rsi.1",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOV v3.1, v1.1",
		"1: XCHG v3.1, [v0+0].1",
		"1: MOV v4.8, v2.8",
		"1: LOCK_XADD v4.8, [v0+0].8",
		"1: MOV %rax.8, [v0+0].8",
		"1: JMP b2",
		"2: MOV v7.8, %rax.8",
		"2: OR v7.8, $12",
		"2: LOCK_CMPXCHG %rax.8, v7.8, [v0+0].8",
		"2: JCC NE, b2",
		"2: JMP b3",
		"3: MOV v5.8, %rax.8",
		"3: LOCK_XOR [v0+0].1, v1.1",
		"3: MOV %rax.8, v5.8",
		"3: RET mask=1",
		NULL
	};

	expect_function("rmw", ir, "f", 0, expected);
	expect_function("rmw sizes", ir, "g", 0, sizes_expected);
	expect_function("rmw result is the address", ir, "h", 0, alias_expected);
	expect_function("rmw result in the first register", ir, "i", 0, first_register_expected);
}

/*
 * Checks read-modify-write of and, or and xor whose old value nobody reads: one locked instruction on memory.
 *
 * Procedure referenced: [SDM2] AND, OR and XOR pages (a memory destination may carry the LOCK prefix).
 */
static void
test_x64_atomic_rmw_unused(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> void {",
		"b0:",
		"  v3 = atomic.rmw.and.i32 [v1], v2 seq_cst",
		"  v4 = atomic.rmw.or.i32 [v1], v2 seq_cst",
		"  v5 = atomic.rmw.xor.i32 [v1], 7 seq_cst",
		"  ret",
		"}",
		"func $g global (i64 v1, i8 v2, i64 v3) -> void {",
		"b0:",
		"  v4 = atomic.rmw.and.i8 [v1], v2 relaxed",
		"  v5 = atomic.rmw.or.i64 [v1], v3 seq_cst",
		"  v6 = atomic.rmw.xor.i64 [v1], 3 acq_rel",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.4, %rsi.4",
		"0: JMP b1",
		"1: LOCK_AND [v0+0].4, v1.4",
		"1: LOCK_OR [v0+0].4, v1.4",
		"1: LOCK_XOR [v0+0].4, $7",
		"1: RET mask=0",
		NULL
	};
	static const char *const sizes_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.1, %rsi.1",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: LOCK_AND [v0+0].1, v1.1",
		"1: LOCK_OR [v0+0].8, v2.8",
		"1: LOCK_XOR [v0+0].8, $3",
		"1: RET mask=0",
		NULL
	};

	expect_function("rmw unused", ir, "f", 0, expected);
	expect_function("rmw unused sizes", ir, "g", 0, sizes_expected);
}

/*
 * Checks compare-and-exchange: the expected value goes through rax, a failure writes what memory held back, and the result is the flag.
 *
 * Procedure referenced: [SDM2] CMPXCHG page (rax is compared with the destination; on equal ZF is
 * set and the source is stored, otherwise ZF is cleared and the destination is loaded into rax).
 */
static void
test_x64_cmpxchg(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		"func $g global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = cmpxchg.i32 [v1], [v2], 5 acq_rel acquire",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: MOV v2.8, %rdx.8",
		"0: JMP b1",
		"1: MOV %rax.8, [v1+0].8",
		"1: LOCK_CMPXCHG %rax.8, v2.8, [v0+0].8",
		"1: SETCC v4.1, E",
		"1: JCC E, b3",
		"1: JMP b2",
		"2: MOV [v1+0].8, %rax.8",
		"2: JMP b3",
		"3: MOVZX v3.4, v4.1",
		"3: MOV %rax.4, v3.4",
		"3: RET mask=1",
		NULL
	};
	static const char *const immediate_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: MOV v1.8, %rsi.8",
		"0: JMP b1",
		"1: MOV v3.4, $5",
		"1: MOV %rax.4, [v1+0].4",
		"1: LOCK_CMPXCHG %rax.4, v3.4, [v0+0].4",
		"1: SETCC v4.1, E",
		"1: JCC E, b3",
		"1: JMP b2",
		"2: MOV [v1+0].4, %rax.4",
		"2: JMP b3",
		"3: MOVZX v2.4, v4.1",
		"3: MOV %rax.4, v2.4",
		"3: RET mask=1",
		NULL
	};

	expect_function("cmpxchg", ir, "f", 0, expected);
	expect_function("cmpxchg immediate", ir, "g", 0, immediate_expected);
}

/*
 * Checks fences: only a sequentially consistent thread fence is an instruction.
 *
 * Procedure referenced: [SDM3] 8.2.2 (only a store followed by a load of another location is
 * reordered; MFENCE orders it), a signal fence orders the compiler only.
 */
static void
test_x64_fence(void)
{
	static const char *const ir[] = {
		"func $f global () -> void {",
		"b0:",
		"  fence seq_cst",
		"  ret",
		"}",
		"func $g global () -> void {",
		"b0:",
		"  fence acquire",
		"  fence release",
		"  fence acq_rel",
		"  fence relaxed",
		"  fence.signal seq_cst",
		"  ret",
		"}",
		NULL
	};
	static const char *const expected[] = {
		"0: JMP b1",
		"1: MFENCE",
		"1: RET mask=0",
		NULL
	};
	static const char *const none_expected[] = {
		"0: JMP b1",
		"1: RET mask=0",
		NULL
	};

	expect_function("fence seq_cst", ir, "f", 0, expected);
	expect_function("other fences", ir, "g", 0, none_expected);
}

/*
 * Checks the classification of complex values: float _Complex is one SSE eightbyte, double _Complex two, and long double _Complex is COMPLEX_X87.
 *
 * Values referenced: [X64] 3.2.3 (a complex T is classified as struct { T real; T imag; }; complex
 * long double is class COMPLEX_X87, passed in memory and returned in st0 and st1), 3.1.2 (sizes).
 */
static void
test_x64_classify_complex(void)
{
	static const struct ir_agg_leaf float_leaves[2] = { { 0, IR_F32, 0 }, { 4, IR_F32, 0 } };
	static const struct ir_agg_leaf double_leaves[2] = { { 0, IR_F64, 0 }, { 8, IR_F64, 0 } };
	static const struct ir_agg_leaf long_leaves[2] = { { 0, IR_F80, 0 }, { 16, IR_F80, 0 } };
	static const struct ir_agg float_complex = { 8, 4, 2, float_leaves, IR_AGG_COMPLEX, 4 };
	static const struct ir_agg double_complex = { 16, 8, 2, double_leaves, IR_AGG_COMPLEX, 8 };
	static const struct ir_agg long_complex = { 32, 16, 2, long_leaves, IR_AGG_COMPLEX, 16 };
	static const struct ir_agg double_struct = { 16, 8, 2, double_leaves, 0, 8 };
	static const struct ir_agg float_struct = { 8, 4, 2, float_leaves, 0, 4 };
	struct x64_classification classification;

	/* A float pair is the eightbyte of two floats: one SSE class. */
	memset(&classification, 0xA5, sizeof(classification));
	x64_classify_agg(&float_complex, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
	CHECK_U64(classification.in_memory, 0);
	CHECK_U64(classification.is_x87, 0);
	CHECK_U64(classification.is_complex_x87, 0);

	/* A double pair is two eightbytes, each SSE. */
	memset(&classification, 0xA5, sizeof(classification));
	x64_classify_agg(&double_complex, &classification);
	CHECK_U64(classification.eightbyte_count, 2);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
	CHECK_U64(classification.classes[1], X64_CLASS_SSE);
	CHECK_U64(classification.in_memory, 0);
	CHECK_U64(classification.is_complex_x87, 0);

	/* A long double pair is COMPLEX_X87: no eightbyte, not memory by class, flagged as the x87 pair. */
	memset(&classification, 0xA5, sizeof(classification));
	x64_classify_agg(&long_complex, &classification);
	CHECK_U64(classification.is_complex_x87, 1);
	CHECK_U64(classification.in_memory, 0);
	CHECK_U64(classification.is_x87, 0);
	CHECK_U64(classification.eightbyte_count, 0);
	CHECK_U64(classification.classes[0], X64_CLASS_COMPLEX_X87);
	CHECK_U64(classification.classes[1], X64_CLASS_NO_CLASS);

	/* A struct of the same leaves without the complex mark is classified alike: the pair is the struct. */
	x64_classify_agg(&double_struct, &classification);
	CHECK_U64(classification.eightbyte_count, 2);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
	CHECK_U64(classification.classes[1], X64_CLASS_SSE);
	CHECK_U64(classification.is_complex_x87, 0);

	x64_classify_agg(&float_struct, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
}

/*
 * Checks the return and the call of complex values: the long double pair is loaded imaginary part first into the x87 stack and stored real part first from it, and the layout puts it in memory as an argument.
 *
 * Procedure referenced: [X64] 3.2.3 "Returning of Values" rule 8 (complex long double: real part in st0,
 * imaginary part in st1); "Parameter Passing" (COMPLEX_X87 is passed in memory).
 */
static void
test_x64_complex_return_and_call(void)
{
	static const char *const ir[] = {
		"agg A0 size 32 align 16 complex leaves 0:f80 16:f80",
		"agg A1 size 16 align 8 complex leaves 0:f64 8:f64",
		"declare func $g",
		"func $ret_long global (i64 v1) -> blk A0 {",
		"b0:",
		"  ret v1",
		"}",
		"func $call_long global (i64 v1) -> void {",
		"b0:",
		"  call.blk $g() ret A0 [v1]",
		"  ret",
		"}",
		"func $ret_double global (i64 v1) -> blk A1 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const return_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: FLD [v0+16].10",
		"1: FLD [v0+0].10",
		"1: RET mask=0",
		NULL
	};
	static const char *const call_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: CALL $g call, {gp=0 sse=0 al=0 stack=0}",
		"1: FSTP [v0+0].10",
		"1: FSTP [v0+16].10",
		"1: RET mask=0",
		NULL
	};
	static const char *const double_expected[] = {
		"0: MOV v0.8, %rdi.8",
		"0: JMP b1",
		"1: MOVSD %xmm0.8, [v0+0].8",
		"1: MOVSD %xmm1.8, [v0+8].8",
		"1: RET mask=12",
		NULL
	};
	static const struct ir_agg_leaf float_leaves[2] = { { 0, IR_F32, 0 }, { 4, IR_F32, 0 } };
	static const struct ir_agg_leaf double_leaves[2] = { { 0, IR_F64, 0 }, { 8, IR_F64, 0 } };
	static const struct ir_agg_leaf long_leaves[2] = { { 0, IR_F80, 0 }, { 16, IR_F80, 0 } };
	static const struct ir_agg float_complex = { 8, 4, 2, float_leaves, IR_AGG_COMPLEX, 4 };
	static const struct ir_agg double_complex = { 16, 8, 2, double_leaves, IR_AGG_COMPLEX, 8 };
	static const struct ir_agg long_complex = { 32, 16, 2, long_leaves, IR_AGG_COMPLEX, 16 };
	const struct ir_agg *aggs[3];
	enum ir_type types[3];
	struct x64_call_layout layout;
	struct zc_arena arena;

	expect_function("return long double complex", ir, "ret_long", 0, return_expected);
	expect_function("call long double complex", ir, "call_long", 0, call_expected);
	expect_function("return double complex", ir, "ret_double", 0, double_expected);

	/* A long double pair returned comes back in the x87 pair, with no hidden pointer, and as an argument takes 32 bytes of stack. */
	zc_arena_init(&arena, 0);
	types[0] = IR_BLK;
	aggs[0] = &long_complex;
	x64_layout_call(1, types, aggs, IR_BLK, &long_complex, &arena, &layout);
	CHECK_U64(layout.ret.in_x87_pair, 1);
	CHECK_U64(layout.ret.in_x87, 0);
	CHECK_U64(layout.ret.by_hidden_pointer, 0);
	CHECK_U64(layout.ret.part_count, 0);
	CHECK_U64(layout.gp_used, 0);
	CHECK_U64(layout.args[0].on_stack, 1);
	CHECK_U64(layout.args[0].stack_offset, 0);
	CHECK_U64(layout.args[0].stack_size, 32);
	CHECK_U64(layout.stack_bytes, 32);

	/* A double pair uses xmm0 and xmm1 for the result and for the argument; a float pair one SSE register of 8 bytes. */
	types[0] = IR_BLK;
	types[1] = IR_BLK;
	aggs[0] = &double_complex;
	aggs[1] = &float_complex;
	x64_layout_call(2, types, aggs, IR_BLK, &double_complex, &arena, &layout);
	CHECK_U64(layout.ret.in_x87_pair, 0);
	CHECK_U64(layout.ret.part_count, 2);
	CHECK_U64(layout.ret.parts[0].reg, X64_XMM0);
	CHECK_U64(layout.ret.parts[1].reg, X64_XMM1);
	CHECK_U64(layout.ret.parts[1].value_offset, 8);
	CHECK_U64(layout.args[0].part_count, 2);
	CHECK_U64(layout.args[0].parts[0].reg, X64_XMM0);
	CHECK_U64(layout.args[0].parts[1].reg, X64_XMM1);
	CHECK_U64(layout.args[1].part_count, 1);
	CHECK_U64(layout.args[1].parts[0].reg, X64_XMM2);
	CHECK_U64(layout.args[1].parts[0].size, 8);
	CHECK_U64(layout.sse_used, 3);
	zc_arena_free(&arena);
}

/* Compiles IR text with the code generator and the assembler and loads the object into executable memory: 0, or -1 after a failed check. */
static int
unit_open(
	struct unit *unit,
	const char *const *lines,
	int optimize)
{
	struct zc_buf text;
	char message[256];
	int status;

	/* Starts with nothing built. */
	memset(unit, 0, sizeof(*unit));
	zc_diag_init(&unit->diag, "test_x64_c17", stderr);
	zc_buf_init(&unit->text);
	zc_obj_init(&unit->obj, &zc_target_x86_64);
	ir_module_init(&unit->module, &zc_target_x86_64, &unit->diag);

	/* Reads and verifies the IR text. */
	zc_buf_init(&text);
	join_lines(&text, lines);
	status = ir_parse((const char *)text.data, text.length, "unit.ir", &unit->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = ir_verify(&unit->module, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Compiles it, assembles the text and loads the object. */
	status = cg_compile(&unit->module, optimize, &unit->text, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = as_assemble("unit.s", (const char *)unit->text.data, unit->text.length, &zc_target_x86_64, &unit->obj, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	message[0] = '\0';
	status = x64run_load(&unit->obj, NULL, 0, &unit->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	unit->loaded = 1;
	return 0;
}

/* Frees a unit and unmaps its code. */
static void
unit_close(
	struct unit *unit)
{
	if (unit->loaded)
		x64run_unload(&unit->image);

	zc_obj_free(&unit->obj);
	zc_buf_free(&unit->text);
	ir_module_free(&unit->module);
}

/* Returns the address of a function of a loaded unit as a function pointer, which an object pointer cannot be converted to in strict C. */
static void (*
unit_function(
	const struct unit *unit,
	const char *name))(void)
{
	void *address;
	void (*function)(void);

	address = x64run_symbol(&unit->image, &unit->obj, name);
	if (address == NULL)
		printf("  no symbol %s\n", name);

	CHECK(address != NULL);
	function = NULL;
	if (address != NULL)
		memcpy(&function, &address, sizeof(function));

	return function;
}

/*
 * Runs generated atomics, stack save and restore and complex values on the host, and checks the values worked out by hand.
 *
 * The expected values follow from the operation: add and subtract change memory by the operand
 * and return the old value, and, or and xor combine bitwise (0xFF and 0x0F is 0x0F, 0x0F or 0xF0
 * is 0xFF, 0xFF xor 0x0F is 0xF0), exchange swaps, a failed compare-and-exchange returns 0 and
 * leaves the value found in the expected cell; the sum of 0 to 999 is 499500.  A host with
 * another instruction set cannot run the code: the test says SKIP and counts as a failure so that
 * a skipped run is never taken for a pass.
 */
static void
test_x64_c17_run(void)
{
	static const char *const ir[] = {
		"agg A0 size 32 align 16 complex leaves 0:f80 16:f80",
		"agg A1 size 16 align 8 complex leaves 0:f64 8:f64",
		"func $t_add global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.add.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_sub global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.sub.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_and global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.and.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_or global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.or.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_xor global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.xor.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_xchg global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.xchg.i64 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_and_unused global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.and.i64 [v1], v2 seq_cst",
		"  v4 = atomic.load.i64 [v1] seq_cst",
		"  ret v4",
		"}",
		"func $t_or_unused global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.or.i64 [v1], v2 seq_cst",
		"  v4 = atomic.load.i64 [v1] seq_cst",
		"  ret v4",
		"}",
		"func $t_xor_unused global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = atomic.rmw.xor.i64 [v1], v2 seq_cst",
		"  v4 = atomic.load.i64 [v1] seq_cst",
		"  ret v4",
		"}",
		"func $t_add32 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = atomic.rmw.add.i32 [v1], v2 seq_cst",
		"  ret v3",
		"}",
		"func $t_and8 global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = trunc.i8.i32 v2",
		"  v4 = atomic.rmw.and.i8 [v1], v3 seq_cst",
		"  v5 = zext.i32.i8 v4",
		"  ret v5",
		"}",
		"func $t_cas global (i64 v1, i64 v2, i64 v3) -> i32 {",
		"b0:",
		"  v4 = cmpxchg.i64 [v1], [v2], v3 seq_cst seq_cst",
		"  ret v4",
		"}",
		"func $t_store_load global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  atomic.store.i64 [v1], v2 seq_cst",
		"  fence seq_cst",
		"  v3 = atomic.load.i64 [v1] acquire",
		"  ret v3",
		"}",
		"func $t_fence global () -> i32 {",
		"b0:",
		"  fence seq_cst",
		"  fence.signal acq_rel",
		"  ret 7",
		"}",
		"func $stack_run global (i64 v1) -> void {",
		"b0:",
		"  v2 = stacksave",
		"  v3 = copy.i64 0",
		"  v4 = copy.i64 0",
		"  br b1",
		"b1:",
		"  v5 = icmp.ult.i64 v3, 1000",
		"  cbr v5, b2, b3",
		"b2:",
		"  v6 = stacksave",
		"  v7 = alloca 32 align 16",
		"  store.i64 [v7+0], v3 align 8",
		"  v8 = load.i64 [v7+0] align 8",
		"  v4 = add.i64 v4, v8",
		"  stackrestore v6",
		"  v3 = add.i64 v3, 1",
		"  br b1",
		"b3:",
		"  v9 = stacksave",
		"  v10 = sub.i64 v9, v2",
		"  store.i64 [v1+0], v4 align 8",
		"  store.i64 [v1+8], v10 align 8",
		"  ret",
		"}",
		"func $cd_swap global (blk A1 s0) -> blk A1 {",
		"  slot s0 size 16 align 8 taken",
		"  slot s1 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.f64 [v1+0] align 8",
		"  v3 = load.f64 [v1+8] align 8",
		"  v4 = slotaddr s1",
		"  store.f64 [v4+0], v3 align 8",
		"  store.f64 [v4+8], v2 align 8",
		"  ret v4",
		"}",
		"func $cx_swap global (blk A0 s0) -> blk A0 {",
		"  slot s0 size 32 align 16 taken",
		"  slot s1 size 32 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = load.f80 [v1+0] align 16",
		"  v3 = load.f80 [v1+16] align 16",
		"  v4 = slotaddr s1",
		"  store.f80 [v4+0], v3 align 16",
		"  store.f80 [v4+16], v2 align 16",
		"  ret v4",
		"}",
		"func $cx_run global () -> f64 {",
		"  slot s0 size 32 align 16 taken",
		"  slot s1 size 32 align 16 taken",
		"b0:",
		"  v1 = const.f80 0x3fff:0xc000000000000000",
		"  v2 = const.f80 0x4000:0xa000000000000000",
		"  v3 = slotaddr s0",
		"  store.f80 [v3+0], v1 align 16",
		"  store.f80 [v3+16], v2 align 16",
		"  v4 = slotaddr s1",
		"  call.blk $cx_swap(blk A0 v3) ret A0 [v4]",
		"  v5 = load.f80 [v4+0] align 16",
		"  v6 = load.f80 [v4+16] align 16",
		"  v7 = fptrunc.f64.f80 v5",
		"  v8 = fptrunc.f64.f80 v6",
		"  v9 = const.f64 0x4059000000000000",
		"  v10 = fmul.f64 v7, v9",
		"  v11 = fadd.f64 v10, v8",
		"  ret v11",
		"}",
		NULL
	};
	struct unit unit;
	int64_t (*binary)(int64_t *, int64_t);
	int32_t (*binary32)(int32_t *, int32_t);
	int32_t (*cas)(int64_t *, int64_t *, int64_t);
	int32_t (*fence)(void);
	void (*stack_run)(int64_t *);
	struct host_double_pair (*swap)(struct host_double_pair);
	double (*cx_run)(void);
	struct host_double_pair pair;
	struct host_double_pair swapped;
	int64_t cell;
	int64_t expected_cell;
	int64_t result;
	int64_t stack_results[2];
	int32_t cell32;
	int32_t result32;
	unsigned char cell8;
	int optimize;

	/* Code for x86_64 runs only on an x86_64 host. */
	if (!host_is_x86_64) {
		printf("  SKIP: the host is not x86_64, so the generated code cannot run\n");
		CHECK(host_is_x86_64);
		return;
	}

	/* The same functions run as compiled without and with the IR optimizer. */
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, ir, optimize) != 0) {
			unit_close(&unit);
			continue;
		}

		/* Add and subtract return the old value and change memory by the operand. */
		cell = 10;
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_add");
		result = binary(&cell, 7);
		CHECK_I64(result, 10);
		CHECK_I64(cell, 17);
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_sub");
		result = binary(&cell, 4);
		CHECK_I64(result, 17);
		CHECK_I64(cell, 13);

		/* The bit operations whose old value is read, through the compare-and-exchange loop. */
		cell = 0xFF;
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_and");
		result = binary(&cell, 0x0F);
		CHECK_I64(result, 0xFF);
		CHECK_I64(cell, 0x0F);
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_or");
		result = binary(&cell, 0xF0);
		CHECK_I64(result, 0x0F);
		CHECK_I64(cell, 0xFF);
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_xor");
		result = binary(&cell, 0x0F);
		CHECK_I64(result, 0xFF);
		CHECK_I64(cell, 0xF0);

		/* Exchange returns the old value and stores the new. */
		cell = 5;
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_xchg");
		result = binary(&cell, 9);
		CHECK_I64(result, 5);
		CHECK_I64(cell, 9);

		/* The bit operations whose old value nobody reads, then a load of the new value. */
		cell = 0x3C;
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_and_unused");
		result = binary(&cell, 0x0F);
		CHECK_I64(result, 0x0C);
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_or_unused");
		result = binary(&cell, 0x30);
		CHECK_I64(result, 0x3C);
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_xor_unused");
		result = binary(&cell, 0xFF);
		CHECK_I64(result, 0xC3);

		/* Narrow operands: a 32-bit add and an 8-bit and that leaves the other bytes alone. */
		cell32 = 100;
		binary32 = (int32_t (*)(int32_t *, int32_t))unit_function(&unit, "t_add32");
		result32 = binary32(&cell32, 23);
		CHECK_I64(result32, 100);
		CHECK_I64(cell32, 123);
		cell8 = 0xF3;
		binary32 = (int32_t (*)(int32_t *, int32_t))unit_function(&unit, "t_and8");
		result32 = binary32((int32_t *)&cell8, 0x3F);
		CHECK_I64(result32, 0xF3);
		CHECK_I64(cell8, 0x33);

		/* A successful compare-and-exchange stores and leaves the expected cell; a failed one reports what it found. */
		cas = (int32_t (*)(int64_t *, int64_t *, int64_t))unit_function(&unit, "t_cas");
		cell = 9;
		expected_cell = 9;
		result32 = cas(&cell, &expected_cell, 21);
		CHECK_I64(result32, 1);
		CHECK_I64(cell, 21);
		CHECK_I64(expected_cell, 9);
		result32 = cas(&cell, &expected_cell, 33);
		CHECK_I64(result32, 0);
		CHECK_I64(cell, 21);
		CHECK_I64(expected_cell, 21);

		/* A store, a fence and a load. */
		binary = (int64_t (*)(int64_t *, int64_t))unit_function(&unit, "t_store_load");
		result = binary(&cell, 123456789012);
		CHECK_I64(result, 123456789012);
		CHECK_I64(cell, 123456789012);
		fence = (int32_t (*)(void))unit_function(&unit, "t_fence");
		CHECK_I64(fence(), 7);

		/* A thousand saves, allocations and restores add the loop counter, and the stack pointer is where it began. */
		stack_run = (void (*)(int64_t *))unit_function(&unit, "stack_run");
		stack_results[0] = -1;
		stack_results[1] = -1;
		stack_run(stack_results);
		CHECK_I64(stack_results[0], 499500);
		CHECK_I64(stack_results[1], 0);

		/* A double _Complex is passed and returned in xmm0 and xmm1, as the host passes a struct of two doubles. */
		swap = (struct host_double_pair (*)(struct host_double_pair))unit_function(&unit, "cd_swap");
		pair.real = 1.5;
		pair.imaginary = 2.5;
		swapped = swap(pair);
		CHECK(swapped.real == 2.5);
		CHECK(swapped.imaginary == 1.5);

		/* A long double _Complex passed in memory and returned in st0 and st1 swaps its parts: 2.5 * 100 + 1.5. */
		cx_run = (double (*)(void))unit_function(&unit, "cx_run");
		CHECK(cx_run() == 251.5);

		unit_close(&unit);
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
	test_x64_stacksave_restore();
	test_x64_tls_local_exec();
	test_x64_tls_initial_exec();
	test_x64_tls_general_dynamic();
	test_x64_atomic_load_store();
	test_x64_atomic_rmw();
	test_x64_atomic_rmw_unused();
	test_x64_cmpxchg();
	test_x64_fence();
	test_x64_classify_complex();
	test_x64_complex_return_and_call();
	test_x64_c17_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

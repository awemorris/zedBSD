/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of inline assembly on x86_64: the expansion of a template into
 * text, the text a C statement becomes at -O0 and -O1 and its assembly by the
 * tools, and the code run on the host.
 *
 * Every expectation is worked out by hand from the rules of the template and
 * of the constraint letters and from the instruction set, not from another
 * compiler: the registers a letter names, the order in which the other
 * registers are taken, and what an instruction does.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_obj.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "fe/fe.h"
#include "x86_64/x64.h"
#include "tests/unit/fe_testlib.h"
#include "tests/x64run.h"

/* Whether the generated code can be run here: the host is x86_64. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/*
 * One template written by hand: its text, whether it is basic, its operands
 * and the text the emitter writes for it.
 */
struct template_case {
	const char *name;
	const char *text;
	int is_basic;
	unsigned operand_count;
	const struct cg_asm_operand *operands;
	const char *expected;
};

/*
 * A C program compiled for x86_64, assembled and loaded into executable memory of the host.
 */
struct host_program {
	struct fe_test_unit unit;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
};

/* No operands. */
static const struct cg_asm_operand no_operands[1] = {
	{ CG_ASM_IMM, 0, 0, 0 }
};

/* rax (4 bytes) and rcx (4 bytes). */
static const struct cg_asm_operand eax_ecx[2] = {
	{ CG_ASM_REG, X64_RAX, 4, 0 }, { CG_ASM_REG, X64_RCX, 4, 0 }
};

/* rsi (8 bytes). */
static const struct cg_asm_operand rsi_only[1] = {
	{ CG_ASM_REG, X64_RSI, 8, 0 }
};

/* r9 (2 bytes). */
static const struct cg_asm_operand r9_word[1] = {
	{ CG_ASM_REG, X64_R9, 2, 0 }
};

/* rax (8 bytes) and the memory at rdx. */
static const struct cg_asm_operand rax_memory[2] = {
	{ CG_ASM_REG, X64_RAX, 8, 0 }, { CG_ASM_MEM, X64_RDX, 8, 0 }
};

/* rbx (4 bytes) and the constant 5. */
static const struct cg_asm_operand ebx_five[2] = {
	{ CG_ASM_REG, X64_RBX, 4, 0 }, { CG_ASM_IMM, 0, 0, 5 }
};

/* rbx (4 bytes) and the constant -3. */
static const struct cg_asm_operand ebx_minus_three[2] = {
	{ CG_ASM_REG, X64_RBX, 4, 0 }, { CG_ASM_IMM, 0, 0, -3 }
};

/* rax (8 bytes). */
static const struct cg_asm_operand rax_only[1] = {
	{ CG_ASM_REG, X64_RAX, 8, 0 }
};

/* xmm0 and xmm13, both 8 bytes. */
static const struct cg_asm_operand xmm0_xmm13[2] = {
	{ CG_ASM_REG, X64_XMM0, 8, 0 }, { CG_ASM_REG, X64_XMM13, 8, 0 }
};

/* Eleven operands: ten constants and rdi at number 10. */
static const struct cg_asm_operand eleven[11] = {
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 },
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 },
	{ CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_IMM, 0, 0, 0 }, { CG_ASM_REG, X64_RDI, 4, 0 }
};

/*
 * The templates and the text each one becomes.  A basic text is written as it
 * is; an extended one has its % forms replaced, and either way the line
 * ends with a newline that is not doubled.
 */
static const struct template_case template_cases[] = {
	{ "plain", "cpuid", 0, 0, no_operands, "\tcpuid\n" },
	{ "empty extended", "", 0, 0, no_operands, "" },
	{ "empty basic", "", 1, 0, no_operands, "" },
	{ "basic", "pause", 1, 0, no_operands, "\tpause\n" },
	{ "basic keeps the percent", "movl %eax, %ebx", 1, 0, no_operands, "\tmovl %eax, %ebx\n" },
	{ "two registers", "movl %1, %0", 0, 2, eax_ecx, "\tmovl %ecx, %eax\n" },
	{ "modifiers", "x %k0 %q0 %w0 %b0", 0, 1, rsi_only, "\tx %esi %rsi %si %sil\n" },
	{ "modifier then plain", "x %b0 %0", 0, 1, r9_word, "\tx %r9b %r9w\n" },
	{ "memory", "movq %1, %0", 0, 2, rax_memory, "\tmovq (%rdx), %rax\n" },
	{ "constant", "addl %1, %0", 0, 2, ebx_five, "\taddl $5, %ebx\n" },
	{ "bare constant", "movl $%c1, %0", 0, 2, ebx_minus_three, "\tmovl $-3, %ebx\n" },
	{ "double percent", "movq %%fs:0, %0", 0, 1, rax_only, "\tmovq %fs:0, %rax\n" },
	{ "vector registers", "addsd %1, %0", 0, 2, xmm0_xmm13, "\taddsd %xmm13, %xmm0\n" },
	{ "two lines", "cld\n\trep movsl", 0, 0, no_operands, "\tcld\n\trep movsl\n" },
	{ "newline at the end", "nop\n", 0, 0, no_operands, "\tnop\n" },
	{ "two digit number", "x %10", 0, 11, eleven, "\tx %edi\n" },
	{ "high byte of rax", "x %h0", 0, 1, rax_only, "\tx %ah\n" },
	{ "high byte of rbx", "x %h0", 0, 2, ebx_five, "\tx %bh\n" },
	{ "percent before h", "x %%h0 %h0", 0, 1, rax_only, "\tx %h0 %ah\n" }
};

static void test_template_expansion(void);
static void test_text_of_statements(void);
static void test_host_runs(void);

/*
 * Compiles source for x86_64 into assembly text: 0, or -1.
 *
 * The caller closes the unit with fe_test_close and frees the text, which ends with a NUL that is not part of its length minus one.
 */
static int
compile_to_text(
	struct fe_test_unit *unit,
	const char *source,
	int optimize,
	struct zc_buf *text)
{
	int status;

	/* Translates the program and checks the IR. */
	status = fe_test_open(unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = fe_test_compile(unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  translation failed: %s", source);
		fe_test_close(unit);
		return -1;
	}

	status = ir_verify(&unit->module, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* The optimizer works on the module the front end made. */
	if (optimize != 0)
		ir_opt_run(&unit->module, 1);

	/* Writes the assembly of every function. */
	zc_buf_init(text);
	status = cg_compile(&unit->module, optimize, text, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(text);
		fe_test_close(unit);
		return -1;
	}

	/* The text ends with a NUL, which the callers that search it need and which is not part of the assembly. */
	zc_buf_putc(text, 0);

	/* Succeeded: the text is in place. */
	return 0;
}

/*
 * Compiles source for x86_64, assembles it and loads the object into the host: 0, or -1.
 *
 * The caller closes a loaded program with host_unload.
 */
static int
host_load(
	struct host_program *program,
	const char *source,
	int optimize)
{
	char message[256];
	int status;

	/* Generated code can only be run on a host of the same machine. */
	if (host_is_x86_64 == 0) {
		printf("SKIP host_load: the host is not x86_64\n");
		return -1;
	}

	status = compile_to_text(&program->unit, source, optimize, &program->text);
	if (status != 0)
		return -1;

	/* Assembles the text into an object. */
	zc_obj_init(&program->obj, &zc_target_x86_64);
	status = as_assemble("unit.s", (const char *)program->text.data, program->text.length - 1, &zc_target_x86_64, &program->obj, &program->unit.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	/* Loads the object into executable memory. */
	message[0] = '\0';
	status = x64run_load(&program->obj, NULL, 0, &program->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0) {
		zc_obj_free(&program->obj);
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	/* Succeeded: the functions can be called. */
	return 0;
}

/*
 * Returns the host address of the function name of a loaded program, or NULL.
 */
static void *
host_symbol(
	struct host_program *program,
	const char *name)
{
	void *address;

	address = x64run_symbol(&program->image, &program->obj, name);
	CHECK(address != NULL);

	/* Succeeded: the address, or NULL after the failed check. */
	return address;
}

/*
 * Frees a loaded program.
 */
static void
host_unload(
	struct host_program *program)
{
	x64run_unload(&program->image);
	zc_obj_free(&program->obj);
	zc_buf_free(&program->text);
	fe_test_close(&program->unit);
}

/*
 * Checks that the pieces appear in the text in the order given, each after the end of the one before; the list ends with NULL.
 */
static void
expect_in_order(
	const char *name,
	const char *text,
	const char *const *pieces)
{
	const char *position;
	const char *found;
	unsigned number;

	position = text;
	for (number = 0;
	     pieces[number] != NULL;
	     number++) {
		found = strstr(position, pieces[number]);
		CHECK(found != NULL);
		if (found == NULL) {
			printf("  in %s: missing or out of order: %s\n", name, pieces[number]);
			return;
		}

		position = found + strlen(pieces[number]);
	}
}

/*
 * Checks that the text assembles without an error.
 */
static void
expect_assembles(
	const char *name,
	struct fe_test_unit *unit,
	const struct zc_buf *text)
{
	struct zc_obj obj;
	int status;

	zc_obj_init(&obj, &zc_target_x86_64);
	status = as_assemble("unit.s", (const char *)text->data, text->length - 1, &zc_target_x86_64, &obj, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		printf("  in %s: the text does not assemble\n", name);

	zc_obj_free(&obj);
}

/*
 * Checks the expansion of the templates: what x64_emit_asm writes for each.
 *
 * Values referenced: GCC 14 manual, Extended-Asm.html (the public user
 * documentation): %% is one %, an operand is written by %N, and the
 * modifiers k, q, w, b, h and c.
 */
static void
test_template_expansion(void)
{
	struct zc_buf out;
	struct cg_asm description;
	unsigned count;
	unsigned number;

	count = (unsigned)(sizeof(template_cases) / sizeof(template_cases[0]));
	for (number = 0;
	     number < count;
	     number++) {
		memset(&description, 0, sizeof(description));
		description.text = template_cases[number].text;
		description.is_basic = template_cases[number].is_basic;
		description.operand_count = template_cases[number].operand_count;
		description.operands = template_cases[number].operands;

		zc_buf_init(&out);
		x64_emit_asm(&description, &out);
		zc_buf_putc(&out, 0);
		CHECK_STR((const char *)out.data, template_cases[number].expected);
		if (strcmp((const char *)out.data, template_cases[number].expected) != 0)
			printf("  in case %s\n", template_cases[number].name);

		zc_buf_free(&out);
	}
}

/*
 * Checks the text of C statements at -O0 and -O1: the instruction in its place, the saves of the callee-saved registers the statement names, and that every text assembles.
 *
 * Values referenced: [SDM2] Vol.2 CPUID (the instruction is encoded as 0F A2) and the System V convention that rbx and r12 to r15 are callee-saved ([X64] 3.2.1).
 */
static void
test_text_of_statements(void)
{
	static const char *const cpuid_source =
		"unsigned f(unsigned l){unsigned a,b,c,d;__asm__ __volatile__(\"cpuid\":\"=a\"(a),\"=b\"(b),\"=c\"(c),\"=d\"(d):\"a\"(l),\"c\"(0U));return a^b^c^d;}\n";
	static const char *const rdtsc_source =
		"unsigned long long f(void){unsigned lo,hi;__asm__ volatile(\"rdtsc\":\"=a\"(lo),\"=d\"(hi));return ((unsigned long long)hi<<32)|lo;}\n";
	static const char *const add_source =
		"int f(int x){__asm__(\"addl $%c1, %0\":\"+r\"(x):\"i\"(40));return x;}\n";
	static const char *const empty_source =
		"void f(void){__asm__ volatile(\"\":::\"memory\");}\n";
	static const char *const saves_source =
		"void f(void){__asm__ volatile(\"nop\":::\"rbx\",\"r12\",\"r13\",\"r14\",\"r15\");}\n";
	static const char *const cpuid_pieces[] = {
		"\tmovl\t$0, %ecx\n", "\tcpuid\n", NULL
	};
	static const char *const cpuid_saves[] = {
		"\tmovq\t%rbx, -8(%rbp)\n", NULL
	};
	static const char *const rdtsc_pieces[] = {
		"\trdtsc\n", NULL
	};
	static const char *const add_pieces[] = {
		"\taddl $40, %eax\n", NULL
	};
	static const char *const save_pieces[] = {
		"\tmovq\t%rbx, -8(%rbp)\n", "\tmovq\t%r12, -16(%rbp)\n", "\tmovq\t%r13, -24(%rbp)\n",
		"\tmovq\t%r14, -32(%rbp)\n", "\tmovq\t%r15, -40(%rbp)\n", NULL
	};
	struct fe_test_unit unit;
	struct zc_buf text;
	int optimize;
	int status;

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = compile_to_text(&unit, cpuid_source, optimize, &text);
		if (status == 0) {
			expect_in_order("cpuid", (const char *)text.data, cpuid_pieces);
			expect_in_order("cpuid saves rbx", (const char *)text.data, cpuid_saves);
			expect_assembles("cpuid", &unit, &text);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		status = compile_to_text(&unit, rdtsc_source, optimize, &text);
		if (status == 0) {
			expect_in_order("rdtsc", (const char *)text.data, rdtsc_pieces);
			expect_assembles("rdtsc", &unit, &text);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		status = compile_to_text(&unit, add_source, optimize, &text);
		if (status == 0) {
			expect_in_order("add", (const char *)text.data, add_pieces);
			expect_assembles("add", &unit, &text);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		/* An empty template writes no line: no line holds only the tab. */
		status = compile_to_text(&unit, empty_source, optimize, &text);
		if (status == 0) {
			CHECK(strstr((const char *)text.data, "\t\n") == NULL);
			CHECK(strstr((const char *)text.data, "ret") != NULL);
			expect_assembles("empty", &unit, &text);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}

		/* The prologue saves rbx and r12 to r15 in that order just below the saved rbp. */
		status = compile_to_text(&unit, saves_source, optimize, &text);
		if (status == 0) {
			expect_in_order("saves", (const char *)text.data, save_pieces);
			expect_assembles("saves", &unit, &text);
			zc_buf_free(&text);
			fe_test_close(&unit);
		}
	}
}

/*
 * Reads the vendor name of the first processor from /proc/cpuinfo into vendor: 0, or -1 when it cannot be read.
 */
static int
read_vendor(
	char *vendor,
	size_t size)
{
	FILE *file;
	char line[256];
	char *colon;
	size_t length;
	int found;

	file = fopen("/proc/cpuinfo", "r");
	if (file == NULL)
		return -1;

	found = -1;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "vendor_id", 9) != 0)
			continue;

		colon = strchr(line, ':');
		if (colon == NULL)
			continue;

		colon++;
		while (*colon == ' ' || *colon == '\t')
			colon++;

		length = strlen(colon);
		while (length > 0 && (colon[length - 1] == '\n' || colon[length - 1] == ' '))
			length--;

		if (length + 1 > size)
			break;

		memcpy(vendor, colon, length);
		vendor[length] = '\0';
		found = 0;
		break;
	}

	fclose(file);

	/* Succeeded when a vendor line was read. */
	return found;
}

/*
 * Runs the statements on the host at -O0 and -O1 and checks what each function returns.
 *
 * Values referenced: [SDM2] Vol.2 CPUID (leaf 0 writes the vendor string in EBX, EDX, ECX in that order; leaf 1 EDX has the feature bits FPU 0,
 * TSC 4, CX8 8, CMOV 15, SSE 25, SSE2 26), RDTSC (a counter that does not go back), ADD, MOVB, MOVW, MOVL (a 32-bit move clears the upper half of the register [SDM1] 3.4.1.1)
 * and ADDSD, ADDSS.  Every sum and constant is computed by hand.
 */
static void
test_host_runs(void)
{
	static const char *const lines[] = {
		"typedef unsigned int u32;",
		"void vendor(char *out) { u32 a, b, c, d; int i;",
		"  __asm__ volatile(\"cpuid\" : \"=a\"(a), \"=b\"(b), \"=c\"(c), \"=d\"(d) : \"a\"(0U), \"c\"(0U));",
		"  for (i = 0; i < 4; i++) { out[i] = (char)(b >> (8 * i)); out[4 + i] = (char)(d >> (8 * i)); out[8 + i] = (char)(c >> (8 * i)); }",
		"  out[12] = 0; }",
		"u32 leaf1_edx(void) { u32 a, b, c, d;",
		"  __asm__ volatile(\"cpuid\" : \"=a\"(a), \"=b\"(b), \"=c\"(c), \"=d\"(d) : \"a\"(1U), \"c\"(0U));",
		"  return d; }",
		"unsigned long long tsc(void) { u32 lo, hi;",
		"  __asm__ volatile(\"rdtsc\" : \"=a\"(lo), \"=d\"(hi));",
		"  return ((unsigned long long)hi << 32) | lo; }",
		"int add_tie(int x, int y) { int r; __asm__(\"addl %2, %0\" : \"=r\"(r) : \"0\"(x), \"r\"(y)); return r; }",
		"int add_plus(int x, int y) { __asm__(\"addl %1, %0\" : \"+r\"(x) : \"r\"(y)); return x; }",
		"int add_imm(int x) { __asm__(\"addl %1, %0\" : \"+r\"(x) : \"i\"(40)); return x; }",
		"int const_c(void) { int r; __asm__(\"movl $%c1, %0\" : \"=r\"(r) : \"n\"(7)); return r; }",
		"int mem_in(int v) { int r; __asm__(\"movl %1, %0\" : \"=r\"(r) : \"m\"(v)); return r; }",
		"int mem_out(void) { int v = 0; __asm__(\"movl %1, %0\" : \"=m\"(v) : \"r\"(77)); return v; }",
		"int mem_plus(int v) { __asm__(\"addl $5, %0\" : \"+m\"(v)); return v; }",
		"double add_x(double a, double b) { __asm__(\"addsd %1, %0\" : \"+x\"(a) : \"x\"(b)); return a; }",
		"float add_xs(float a, float b) { __asm__(\"addss %1, %0\" : \"+x\"(a) : \"x\"(b)); return a; }",
		"u32 byte_mod(u32 x, u32 y) { __asm__(\"movb %b1, %b0\" : \"+r\"(x) : \"r\"(y)); return x; }",
		"u32 word_mod(u32 x, u32 y) { __asm__(\"movw %w1, %w0\" : \"+r\"(x) : \"r\"(y)); return x; }",
		"unsigned long low_k(unsigned long v) { unsigned long r; __asm__(\"movl %k1, %k0\" : \"=r\"(r) : \"r\"(v)); return r; }",
		"int keep(int x) { int a = x + 1, b = x + 2, c = x + 3, d = x + 4, e = x + 5, f = x + 6, g = x + 7, h = x + 8;",
		"  __asm__ volatile(\"movl $1, %%ebx\\n\\tmovl $2, %%r12d\\n\\tmovl $3, %%r13d\\n\\tmovl $4, %%r14d\\n\\tmovl $5, %%r15d\\n\\tmovl $6, %%esi\\n\\tmovl $7, %%edi\"",
		"    : : : \"rbx\", \"r12\", \"r13\", \"r14\", \"r15\", \"rsi\", \"rdi\");",
		"  return a + b + c + d + e + f + g + h; }",
		"u32 high_a(u32 v) { u32 r; __asm__(\"movzbl %h1, %0\" : \"=r\"(r) : \"a\"(v)); return r; }",
		"u32 high_r(u32 v) { u32 r; __asm__(\"movzbl %h1, %0\" : \"=r\"(r) : \"r\"(v)); return r; }",
		"u32 high_q(u32 v) { u32 r; __asm__(\"movzbl %h1, %0\" : \"=r\"(r) : \"Q\"(v)); return r; }",
		"u32 swap_q(u32 v) { __asm__(\"xchgb %b0, %h0\" : \"+Q\"(v)); return v; }",
		"u32 two_digits(u32 v) { u32 r; __asm__(\"movzbl %h10, %0\" : \"=r\"(r) : \"i\"(1), \"i\"(2), \"i\"(3), \"i\"(4), \"i\"(5), \"i\"(6), \"i\"(7), \"i\"(8), \"i\"(9), \"r\"(v) : \"rcx\", \"rdx\"); return r; }",
		"u32 many_h(u32 v, u32 w) { u32 x, y, z; __asm__(\"movzbl %h3, %0\\n\\tmovzbl %h4, %1\\n\\tleal (%q0,%q1), %2\" : \"=&r\"(x), \"=&r\"(y), \"=&r\"(z) : \"r\"(v), \"r\"(w)); return z; }",
		NULL
	};
	unsigned int (*leaf1_edx)(void);
	uint64_t (*tsc)(void);
	unsigned long (*low_k)(unsigned long);
	unsigned int (*byte_mod)(unsigned int, unsigned int);
	unsigned int (*word_mod)(unsigned int, unsigned int);
	unsigned int (*high_a)(unsigned int);
	unsigned int (*high_r)(unsigned int);
	unsigned int (*high_q)(unsigned int);
	unsigned int (*swap_q)(unsigned int);
	unsigned int (*two_digits)(unsigned int);
	unsigned int (*many_h)(unsigned int, unsigned int);
	double (*add_x)(double, double);
	float (*add_xs)(float, float);
	int (*add_tie)(int, int);
	int (*add_plus)(int, int);
	int (*add_imm)(int);
	int (*const_c)(void);
	int (*mem_in)(int);
	int (*mem_out)(void);
	int (*mem_plus)(int);
	int (*keep)(int);
	void (*vendor)(char *);
	struct host_program program;
	struct zc_buf source;
	char name[16];
	char expected[64];
	uint64_t first;
	uint64_t second;
	unsigned int edx;
	unsigned number;
	size_t line;
	int optimize;
	int status;
	int readable;

	if (host_is_x86_64 == 0) {
		printf("SKIP test_host_runs: the host is not x86_64\n");
		return;
	}

	/* The source is the lines, each ended by a newline. */
	zc_buf_init(&source);
	for (line = 0;
	     lines[line] != NULL;
	     line++) {
		zc_buf_puts(&source, lines[line]);
		zc_buf_putc(&source, '\n');
	}

	zc_buf_putc(&source, 0);

	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = host_load(&program, (const char *)source.data, optimize);
		if (status != 0)
			continue;

		*(void **)&vendor = host_symbol(&program, "vendor");
		*(void **)&leaf1_edx = host_symbol(&program, "leaf1_edx");
		*(void **)&tsc = host_symbol(&program, "tsc");
		*(void **)&add_tie = host_symbol(&program, "add_tie");
		*(void **)&add_plus = host_symbol(&program, "add_plus");
		*(void **)&add_imm = host_symbol(&program, "add_imm");
		*(void **)&const_c = host_symbol(&program, "const_c");
		*(void **)&mem_in = host_symbol(&program, "mem_in");
		*(void **)&mem_out = host_symbol(&program, "mem_out");
		*(void **)&mem_plus = host_symbol(&program, "mem_plus");
		*(void **)&add_x = host_symbol(&program, "add_x");
		*(void **)&add_xs = host_symbol(&program, "add_xs");
		*(void **)&byte_mod = host_symbol(&program, "byte_mod");
		*(void **)&word_mod = host_symbol(&program, "word_mod");
		*(void **)&low_k = host_symbol(&program, "low_k");
		*(void **)&keep = host_symbol(&program, "keep");
		*(void **)&high_a = host_symbol(&program, "high_a");
		*(void **)&high_r = host_symbol(&program, "high_r");
		*(void **)&high_q = host_symbol(&program, "high_q");
		*(void **)&swap_q = host_symbol(&program, "swap_q");
		*(void **)&two_digits = host_symbol(&program, "two_digits");
		*(void **)&many_h = host_symbol(&program, "many_h");

		/* cpuid leaf 0: twelve printable characters that are the vendor the host reports. */
		if (vendor != NULL) {
			memset(name, 'Z', sizeof(name));
			vendor(name);
			for (number = 0;
			     number < 12;
			     number++)
				CHECK(name[number] >= 0x20 && name[number] <= 0x7e);

			CHECK_U64((unsigned char)name[12], 0);
			readable = read_vendor(expected, sizeof(expected));
			if (readable == 0)
				CHECK_STR(name, expected);
			else
				printf("SKIP vendor comparison: /proc/cpuinfo has no vendor_id\n");
		}

		/* cpuid leaf 1: the features every x86_64 processor has. */
		if (leaf1_edx != NULL) {
			edx = leaf1_edx();
			CHECK_U64((edx >> 0) & 1U, 1);
			CHECK_U64((edx >> 4) & 1U, 1);
			CHECK_U64((edx >> 8) & 1U, 1);
			CHECK_U64((edx >> 15) & 1U, 1);
			CHECK_U64((edx >> 25) & 1U, 1);
			CHECK_U64((edx >> 26) & 1U, 1);
		}

		/* The time stamp counter is not zero and does not go back. */
		if (tsc != NULL) {
			first = tsc();
			second = tsc();
			CHECK(first != 0);
			CHECK(second >= first);
		}

		if (add_tie != NULL) {
			CHECK_I64(add_tie(40, 2), 42);
			CHECK_I64(add_tie(-5, 3), -2);
		}

		if (add_plus != NULL)
			CHECK_I64(add_plus(7, 8), 15);

		if (add_imm != NULL)
			CHECK_I64(add_imm(2), 42);

		if (const_c != NULL)
			CHECK_I64(const_c(), 7);

		if (mem_in != NULL)
			CHECK_I64(mem_in(1234), 1234);

		if (mem_out != NULL)
			CHECK_I64(mem_out(), 77);

		if (mem_plus != NULL)
			CHECK_I64(mem_plus(10), 15);

		if (add_x != NULL)
			CHECK(add_x(1.5, 2.25) == 3.75);

		if (add_xs != NULL)
			CHECK(add_xs(0.5f, 0.25f) == 0.75f);

		/* movb replaces the low byte, movw the low word. */
		if (byte_mod != NULL)
			CHECK_U64(byte_mod(0x1200U, 0x34U), 0x1234U);

		if (word_mod != NULL)
			CHECK_U64(word_mod(0x12345678U, 0xABCDU), 0x1234ABCDU);

		/* A 32-bit move clears the upper half of the destination. */
		if (low_k != NULL)
			CHECK_U64(low_k(0x1122334455667788UL), 0x55667788UL);

		/* Eight values live across a statement that destroys the registers the allocator likes best: 8 * 10 + (1 + ... + 8) = 116. */
		if (keep != NULL)
			CHECK_I64(keep(10), 116);

		/* %h writes bits 8 to 15, of a fixed register or of one the statement chose. */
		if (high_a != NULL)
			CHECK_U64(high_a(0x1234U), 0x12U);

		if (high_r != NULL)
			CHECK_U64(high_r(0x1234U), 0x12U);

		if (high_q != NULL)
			CHECK_U64(high_q(0x1234U), 0x12U);

		if (swap_q != NULL)
			CHECK_U64(swap_q(0xabcd1234U), 0xabcd3412U);

		if (two_digits != NULL)
			CHECK_U64(two_digits(0x1234U), 0x12U);

		if (many_h != NULL)
			CHECK_U64(many_h(0x1234U, 0x5678U), 0x68U);

		host_unload(&program);
	}

	zc_buf_free(&source);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	test_template_expansion();
	test_text_of_statements();
	test_host_runs();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_asm");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

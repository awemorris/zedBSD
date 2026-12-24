/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the asm statement of a function body: the tree it makes, the
 * mistakes it reports, and the IR it translates to.
 *
 * Every expectation is worked out by hand from the form of the statement
 * (a template, a list of outputs, a list of inputs, a list of clobbers) and
 * from the rules of the constraints, not from the output of the tools.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * One body of a function and the tree its statements dump to.
 */
struct dump_case {
	const char *body;
	const char *expected;
};

/*
 * One statement that is a mistake and a part of the diagnostic it makes.
 */
struct error_case {
	const char *body;
	const char *text;
};

/*
 * The declarations the statements of the cases use: unsigned a and b, an
 * unsigned long p, a double z, a structure with a bit-field s, a register
 * object r.
 */
#define DECLARATIONS "unsigned a, b; unsigned long p; double z; struct S { int f : 3; } s; register int r; "

/*
 * The declarations of the statements that must be accepted: as DECLARATIONS
 * with an array and no register object.
 */
#define OK_DECLARATIONS "unsigned a, b; unsigned long p; double z; struct S { int f : 3; } s; char buf[4]; "

/*
 * The statements of the programs of this tree, as dumps (syntax-only).
 */
static const struct dump_case dump_cases[] = {
	{ "{ __asm__ __volatile__(\"cpuid\" : \"=a\"(a), \"=b\"(b) : \"a\"(l), \"c\"(0)); }",
	  "(block (asm volatile \"cpuid\" (out \"=a\" a) (out \"=b\" b) (in \"a\" l) (in \"c\" 0)))" },
	{ "{ __asm__(\"pause\"); }",
	  "(block (asm basic \"pause\"))" },
	{ "{ __asm__ volatile(\"\" ::: \"memory\"); }",
	  "(block (asm volatile \"\" memory))" },
	{ "{ __asm__(\"addl %[y], %[x]\" : [x] \"+r\"(a) : [y] \"r\"(b)); }",
	  "(block (asm \"addl %1, %0\" (out [x] \"+r\" a) (in [y] \"r\" b)))" },
	{ "{ __asm__(\"movl %k[y], %0\" : \"=r\"(a) : [y] \"r\"(b)); }",
	  "(block (asm \"movl %k1, %0\" (out \"=r\" a) (in [y] \"r\" b)))" },
	{ "{ __asm__(\"cld\\n\\trep movsl\" : \"+D\"(d), \"+S\"(s), \"+c\"(n) : : \"memory\", \"%eax\", \"cc\", \"rax\"); }",
	  "(block (asm \"cld\\n\\trep movsl\" (out \"+D\" d) (out \"+S\" s) (out \"+c\" n) memory (clobber \"rax\")))" },
	{ "{ __asm__ __inline__ volatile(\"nop\" : : ); }",
	  "(block (asm volatile \"nop\"))" },
	{ "{ __asm__(\"x\" : \"=&r\"(a) : \"0\"(b)); }",
	  "(block (asm \"x\" (out \"=&r\" a) (in \"0\" b)))" },
	{ "{ __asm__(\"%%\" ::: \"r8d\", \"r15b\", \"xmm9\", \"%ah\"); }",
	  "(block (asm \"%%\" (clobber \"r8\" \"r15\" \"xmm9\" \"rax\")))" },
	{ "{ __asm__(\"x\" ::: \"ymm0\", \"%ymm15\", \"xmm0\"); }",
	  "(block (asm \"x\" (clobber \"xmm0\" \"xmm15\")))" },
	{ "{ __asm__(\"a\\\"b\\\\c\"); }",
	  "(block (asm basic \"a\\\"b\\\\c\"))" },
	{ "{ __asm__ volatile(\"inb %w1, %0\" : \"=a\"(a) : \"Nd\"(p)); }",
	  "(block (asm volatile \"inb %w1, %0\" (out \"=a\" a) (in \"d\" p)))" },
	{ "{ __asm__(\"x\" : \"=qm\"(a), \"=rm\"(b), \"=g\"(c), \"=q\"(d) : \"ir\"(1), \"mi\"(e), \"Ir\"(2)); }",
	  "(block (asm \"x\" (out \"=r\" a) (out \"=r\" b) (out \"=r\" c) (out \"=r\" d) (in \"r\" 1) (in \"m\" e) (in \"r\" 2)))" }
};

/*
 * The statements that are mistakes of one sentence each, and what the
 * diagnostic says.  The text of a mistake that is a template or a clobber
 * names the same statement in every case.
 */
static const struct error_case error_cases[] = {
	{ "__asm__ goto(\"jmp %l0\" : : : : L); L: ;", "asm goto is not supported" },
	{ "__asm__(\"x\" : : : : );", "asm goto is not supported" },
	{ "__asm__(L\"x\");", "the asm template must be an ordinary string literal" },
	{ "__asm__(\"x\" : L\"=r\"(a));", "an asm constraint must be an ordinary string literal" },
	{ "__asm__(\"x\" : : : L\"memory\");", "an asm clobber must be an ordinary string literal" },
	{ "__asm__(\"a\\0b\");", "the asm template contains a null character" },
	{ "__asm__(\"x\" : \"=r,m\"(a));", "unsupported asm constraint '=r,m'" },
	{ "__asm__(\"x\" : \"=R\"(a));", "unsupported asm constraint '=R'" },
	{ "__asm__(\"x\" : \"=Q\"(z));", "the type of asm operand 0 does not fit its constraint" },
	{ "__asm__(\"x\" : : \"N\"(1));", "unsupported asm constraint 'N'" },
	{ "__asm__(\"x\" : \"=r\"(a) : \"0r\"(b));", "unsupported asm constraint '0r'" },
	{ "__asm__(\"x\" : \"=ri\"(a));", "unsupported asm constraint '=ri'" },
	{ "__asm__(\"x\" : \"=&m\"(a));", "unsupported asm constraint '=&m'" },
	{ "__asm__(\"x\" : \"=i\"(a));", "unsupported asm constraint '=i'" },
	{ "__asm__(\"x\" : \"r\"(a));", "an asm output constraint must begin with '=' or '+'" },
	{ "__asm__(\"x\" : : \"=r\"(a));", "'=' is only allowed in an asm output constraint" },
	{ "__asm__(\"x\" : : \"+r\"(a));", "'+' is only allowed in an asm output constraint" },
	{ "__asm__(\"x\" : : \"&r\"(a));", "'&' is only allowed in an asm output constraint" },
	{ "__asm__(\"x\" : \"=r\"(1));", "asm output operand 0 is not a modifiable lvalue" },
	{ "__asm__(\"x\" : : \"m\"(1));", "asm memory operand 0 is not an lvalue" },
	{ "const char c[4]; __asm__(\"x\" : \"+m\"(c));", "asm output operand 0 is not a modifiable lvalue" },
	{ "const char c[2][4]; __asm__(\"x\" : \"=m\"(c));", "asm output operand 0 is not a modifiable lvalue" },
	{ "__asm__(\"x\" : \"=m\"(f));", "asm memory operand 0 is not an lvalue" },
	{ "__asm__(\"x\" : \"=r\"(z));", "the type of asm operand 0 does not fit its constraint" },
	{ "__asm__(\"x\" : \"=x\"(a));", "the type of asm operand 0 does not fit its constraint" },
	{ "__asm__(\"x\" : : \"r\"(s));", "the type of asm operand 0 does not fit its constraint" },
	{ "__asm__(\"x\" : : \"i\"(a));", "an asm immediate operand is not an integer constant expression" },
	{ "__asm__(\"x\" : \"=r\"(a) : \"1\"(b));", "asm matching constraint '1' names no register output" },
	{ "__asm__(\"x\" : \"=m\"(a) : \"0\"(b));", "asm matching constraint '0' names no register output" },
	{ "__asm__(\"x\" : \"=r\"(a) : \"0\"(b), \"0\"(b));", "asm output 0 is matched by more than one input" },
	{ "__asm__(\"x\" : \"+r\"(a) : \"0\"(b));", "asm output 0 is matched by more than one input" },
	{ "__asm__(\"x\" : \"=a\"(a), \"=a\"(b));", "two asm outputs use the register 'rax'" },
	{ "__asm__(\"x\" : : \"a\"(a), \"a\"(b));", "two asm inputs use the register 'rax'" },
	{ "__asm__(\"x\" : \"+c\"(a) : \"c\"(b));", "two asm inputs use the register 'rcx'" },
	{ "__asm__(\"x\" : \"=a\"(a) : \"0\"(b), \"a\"(b));", "two asm inputs use the register 'rax'" },
	{ "__asm__(\"x\" : \"=&a\"(a) : \"a\"(b));", "an early-clobber asm output and an input use the register 'rax'" },
	{ "__asm__(\"x\" : \"=a\"(a) : : \"eax\");", "the asm clobber 'eax' is the register of an operand" },
	{ "__asm__(\"x\" : : : \"foo\");", "unknown asm clobber 'foo'" },
	{ "__asm__(\"x\" : : : \"rsp\");", "the asm clobber 'rsp' is the stack pointer or the frame pointer" },
	{ "__asm__(\"x\" : : : \"%rbp\");", "the asm clobber '%rbp' is the stack pointer or the frame pointer" },
	{ "__asm__(\"x\" : [n] \"=r\"(a) : [n] \"r\"(b));", "duplicate asm operand name 'n'" },
	{ "__asm__(\"%[z]\" : \"=r\"(a));", "the asm template names no operand 'z'" },
	{ "__asm__(\"%2\" : \"=r\"(a) : \"r\"(b));", "the asm template names operand 2, but there are 2" },
	{ "__asm__(\"%h0\" : \"=x\"(z));", "the asm operand modifier 'h' does not fit operand 0" },
	{ "__asm__(\"%h0\" : \"=m\"(a));", "the asm operand modifier 'h' does not fit operand 0" },
	{ "__asm__(\"%l0\" : \"=r\"(a));", "unsupported asm operand modifier 'l'" },
	{ "__asm__(\"%k0\" : \"=x\"(z));", "the asm operand modifier 'k' does not fit operand 0" },
	{ "__asm__(\"%c0\" : \"=r\"(a));", "the asm operand modifier 'c' does not fit operand 0" },
	{ "__asm__(\"%k0\" : \"=m\"(a));", "the asm operand modifier 'k' does not fit operand 0" },
	{ "__asm__(\"%=\" : \"=r\"(a));", "unsupported '=' after '%' in the asm template" },
	{ "__asm__(\"%k\" : \"=r\"(a));", "unsupported 'k' after '%' in the asm template" },
	{ "__asm__(\"x%\" : \"=r\"(a));", "'%' at the end of the asm template" },
	{ "__asm__(\"%[x\" : [x] \"=r\"(a));", "unterminated operand name in the asm template" },
	{ "__asm__(\"x\" : : \"m\"(s.f));", "the address of a bit-field is required" },
	{ "__asm__(\"x\" : : \"m\"(r));", "the address of the register object 'r' is required" }
};

/*
 * The statements that are accepted, with what they use.
 */
static const char *const ok_cases[] = {
	"__asm__(\"x\" : \"=a\"(a) : \"a\"(b));",
	"__asm__(\"x\" : \"=&r\"(a) : \"r\"(b));",
	"__asm__(\"x\" : \"=&a\"(a) : \"0\"(b));",
	"__asm__(\"x\" : \"+&a\"(a));",
	"__asm__(\"x\" : \"+m\"(a));",
	"__asm__(\"x\" : \"=m\"(a) : \"m\"(b));",
	"__asm__(\"x\" : \"+m\"(buf));",
	"__asm__(\"x\" : \"=m\"(buf) : \"m\"(buf));",
	"__asm__(\"x\" : : \"i\"(40));",
	"__asm__(\"x\" : : \"n\"(-1));",
	"__asm__(\"x\" : \"=x\"(z) : \"x\"(z));",
	"__asm__(\"x\" : \"+x\"(z));",
	"__asm__(\"x\" : \"=r\"(s.f));",
	"__asm__(\"x\" : : \"r\"(&a));",
	"__asm__(\"x\" : : \"r\"(buf));",
	"__asm__(\"%% %0\" : \"=r\"(a));",
	"__asm__(\"movl %c1, %0\" : \"=r\"(a) : \"i\"(5));",
	"__asm__(\"x\" : : : \"memory\", \"cc\", \"rbx\", \"r12d\", \"xmm0\");",
	"__asm__(\"x\" : \"=x\"(z) : \"0\"(z));",
	"__asm__(\"movq %q1, %w0 # %b0 %k1\" : \"=r\"(a) : \"r\"(b));",
	"__asm__(\"inb %w1, %b0\" : \"=a\"(a) : \"Nd\"(0x60));",
	"__asm__(\"x %w1\" : \"=qm\"(a) : \"Nd\"(b));",
	"__asm__(\"xchgb %b0, %h0\" : \"+a\"(a));",
	"__asm__(\"xchgb %b0, %h0\" : \"+Q\"(a));",
	"__asm__(\"movb %h1, %b0\" : \"=&Q\"(a) : \"Qi\"(b));",
	"__asm__(\"movb %h1, %b0\" : \"=Qm\"(a) : \"mQ\"(b));",
	"__asm__(\"movb %h1, %b0\" : \"=Qr\"(a) : \"Qg\"(b));"
};

/*
 * The six statements of the programs of this tree that the x86_64 code
 * generator will have to lower, each in a function of its own.
 */
static const char *const tree_cases[] = {
	"typedef unsigned int uint32_t;\nvoid f(uint32_t leaf, uint32_t subleaf)\n{ uint32_t eax, ebx, ecx, edx; __asm__ __volatile__(\"cpuid\" : \"=a\"(eax), \"=b\"(ebx), \"=c\"(ecx), \"=d\"(edx) : \"a\"(leaf), \"c\"(subleaf)); }\n",
	"typedef unsigned int uint32_t;\nvoid f(void)\n{ uint32_t eax, ebx, ecx, edx; __asm__ __volatile__(\"cpuid\" : \"=a\"(eax), \"=b\"(ebx), \"=c\"(ecx), \"=d\"(edx) : \"a\"(1), \"c\"(0)); }\n",
	"typedef unsigned int uint32_t;\nvoid f(void)\n{ uint32_t eax, edx; __asm__ __volatile__(\"xgetbv\" : \"=a\"(eax), \"=d\"(edx) : \"c\"(0)); }\n",
	"typedef unsigned int uint32_t;\nvoid f(void)\n{ uint32_t low, high; __asm__ volatile(\"rdtsc\" : \"=a\"(low), \"=d\"(high)); }\n",
	"void f(void)\n{ __asm__ __volatile__(\"pause\"); }\n",
	"unsigned long f(unsigned long *to, const unsigned long *from, unsigned long count)\n{ __asm__ __volatile__(\"rep movsb\" : \"+D\"(to), \"+S\"(from), \"+c\"(count) : : \"memory\"); return count; }\n"
};

static int open_source(struct fe_test_unit *unit, const char *target, const char *source, enum fe_standard standard, unsigned flags);
static void build_body(struct zc_buf *source, const char *prelude, const char *body);
static void check_dump(const char *body, const char *expected);
static void expect_error(const char *body, const char *text);
static void expect_errors_in(const char *source, const char *text);
static void expect_errors_on(const char *target, const char *source, const char *text);
static void expect_ir_on(const char *target, const char *source, const char *const *needles);
static void expect_clobbers_on(const char *target, const char *source, const char *const *names, unsigned count);
static void expect_riscv64_error(const char *body, const char *text);
static void expect_arm64_error(const char *body, const char *text);
static void expect_ok(const char *body);
static void expect_translated(const char *source);
static const struct ir_func *find_function(const struct ir_module *module, const char *name);
static const struct ir_inst *find_asm(const struct ir_func *func, unsigned wanted, const struct ir_block **block, uint32_t *position);
static int has_slot_address_taken(const struct ir_func *func, const char *name);

static void test_syntax_dump(void);
static void test_syntax_recovery(void);
static void test_semantic_errors(void);
static void test_accepted_statements(void);
static void test_tree_statements(void);
static void test_cross_cutting_errors(void);
static void test_translation_cpuid(void);
static void test_translation_forms(void);
static void test_riscv64_asm(void);
static void test_arm64_asm(void);
static void test_register_variables(void);
static void test_letter_choice(void);

/*
 * Opens source under a target and standard: 0, or -1.
 *
 * The test library opens every unit as C89, so the preprocessor and the
 * keyword table follow the standard after the options change.
 */
static int
open_source(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	enum fe_standard standard,
	unsigned flags)
{
	int status;

	status = fe_test_open(unit, target, source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The standard changes before the first token is read. */
	if (standard != FE_STD_C89) {
		unit->options.standard = standard;
		if (standard == FE_STD_C11)
			unit->pp_options.standard = PP_STD_C11;
		else if (standard == FE_STD_C17)
			unit->pp_options.standard = PP_STD_C17;
		else
			unit->pp_options.standard = PP_STD_C23;

		fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
	}

	/* Succeeded: the unit is open. */
	return 0;
}

/*
 * Writes void f(void) around the declarations and the statement.
 */
static void
build_body(
	struct zc_buf *source,
	const char *prelude,
	const char *body)
{
	zc_buf_init(source);
	zc_buf_puts(source, "void f(void)\n{ ");
	zc_buf_puts(source, prelude);
	zc_buf_puts(source, body);
	zc_buf_puts(source, " }\n");
	zc_buf_putc(source, 0);
	(void)prelude;
}

/*
 * Reads the body of f syntax-only and compares the dump of its statements.
 */
static void
check_dump(
	const char *body,
	const char *expected)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	struct zc_buf text;
	const struct fe_stmt *stmt;
	int status;

	zc_buf_init(&source);
	zc_buf_puts(&source, "void f(void)\n");
	zc_buf_puts(&source, body);
	zc_buf_puts(&source, "\n");
	zc_buf_putc(&source, 0);
	status = open_source(&unit, "x86_64", (const char *)source.data, FE_STD_C89, FE_TEST_SYNTAX_ONLY);
	zc_buf_free(&source);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);

	/* Dumps the body of the function. */
	stmt = fe_test_function_body(&unit, "f");
	CHECK(stmt != NULL);
	if (stmt != NULL) {
		zc_buf_init(&text);
		fe_stmt_dump(stmt, &text);
		zc_buf_putc(&text, 0);
		CHECK_STR((const char *)text.data, expected);
		zc_buf_free(&text);
	}

	fe_test_close(&unit);
}

/*
 * Checks that a statement is a mistake with a part of the diagnostic.
 */
static void
expect_error(
	const char *body,
	const char *text)
{
	struct zc_buf source;

	build_body(&source, DECLARATIONS, body);
	expect_errors_in((const char *)source.data, text);
	zc_buf_free(&source);
}

/*
 * Checks that a unit is refused and its diagnostics contain text.
 */
static void
expect_errors_in(
	const char *source,
	const char *text)
{
	expect_errors_on("x86_64", source, text);
}

/*
 * Checks that a unit is refused on a target and its diagnostics contain text.
 */
static void
expect_errors_on(
	const char *target,
	const char *source,
	const char *text)
{
	struct fe_test_unit unit;
	int status;

	status = open_source(&unit, target, source, FE_STD_C89, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, -1);
	CHECK(fe_test_diag_contains(&unit, text) != 0);
	if (fe_test_diag_contains(&unit, text) == 0)
		printf("  source: %s", source);

	fe_test_close(&unit);
}

/*
 * Checks that a statement is a mistake on riscv64 with a part of the
 * diagnostic.
 */
static void
expect_riscv64_error(
	const char *body,
	const char *text)
{
	struct zc_buf source;

	build_body(&source, DECLARATIONS, body);
	expect_errors_on("riscv64", (const char *)source.data, text);
	zc_buf_free(&source);
}

/*
 * Checks that a statement is a mistake on arm64 with a part of the
 * diagnostic.
 */
static void
expect_arm64_error(
	const char *body,
	const char *text)
{
	struct zc_buf source;

	build_body(&source, DECLARATIONS, body);
	expect_errors_on("arm64", (const char *)source.data, text);
	zc_buf_free(&source);
}

/*
 * Checks that a unit translates on a target to IR that passes the checks of
 * the IR, and that the printed IR holds each of the needles in order of
 * appearance anywhere.
 */
static void
expect_ir_on(
	const char *target,
	const char *source,
	const char *const *needles)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	unsigned index;
	int status;

	status = open_source(&unit, target, source, FE_STD_C89, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  source: %s", source);
		fe_test_close(&unit);
		return;
	}

	CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
	zc_buf_init(&text);
	ir_print(&unit.module, &text);
	zc_buf_putc(&text, 0);
	for (index = 0; needles[index] != NULL; index++) {
		CHECK(strstr((const char *)text.data, needles[index]) != NULL);
		if (strstr((const char *)text.data, needles[index]) == NULL)
			printf("  missing: %s\n  in: %s\n", needles[index], (const char *)text.data);
	}

	zc_buf_free(&text);
	fe_test_close(&unit);
}

/*
 * Checks the clobbers of the first asm statement of f on a target.
 */
static void
expect_clobbers_on(
	const char *target,
	const char *source,
	const char *const *names,
	unsigned count)
{
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_inst *inst;
	const struct ir_block *block;
	uint32_t position;
	unsigned index;
	int status;

	status = open_source(&unit, target, source, FE_STD_C89, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit.module, "f");
	inst = NULL;
	if (status == 0 && func != NULL)
		inst = find_asm(func, 0, &block, &position);

	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->inline_asm->clobber_count, count);
		if (inst->inline_asm->clobber_count == count) {
			for (index = 0; index < count; index++)
				CHECK_STR(inst->inline_asm->clobbers[index], names[index]);
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks that a statement is accepted and its IR is valid.
 */
static void
expect_ok(
	const char *body)
{
	struct zc_buf source;

	build_body(&source, OK_DECLARATIONS, body);
	expect_translated((const char *)source.data);
	zc_buf_free(&source);
}

/*
 * Checks that a unit translates to IR that passes the checks of the IR.
 */
static void
expect_translated(
	const char *source)
{
	struct fe_test_unit unit;
	int status;

	status = open_source(&unit, "x86_64", source, FE_STD_C89, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  source: %s", source);
	} else {
		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
	}

	fe_test_close(&unit);
}

/*
 * Returns the body of the function name in the module, or NULL.
 */
static const struct ir_func *
find_function(
	const struct ir_module *module,
	const char *name)
{
	uint32_t index;

	index = ir_symbol_find(module, name);
	if (index == IR_NONE)
		return NULL;

	return ir_symbol_at(module, index)->func;
}

/*
 * Returns the wanted-th asm instruction of a function (from 0) with its
 * block and its position in the block, or NULL.
 */
static const struct ir_inst *
find_asm(
	const struct ir_func *func,
	unsigned wanted,
	const struct ir_block **block,
	uint32_t *position)
{
	const struct ir_block *current;
	const struct ir_inst *inst;
	uint32_t block_index;
	uint32_t index;

	/* Looks at every instruction of every block in order. */
	for (block_index = 0;
	     block_index < ir_block_count(func);
	     block_index++) {
		current = ir_block_at(func, block_index);
		for (index = 0;
		     index < ir_inst_count(current);
		     index++) {
			inst = ir_inst_at(current, index);
			if (inst->op != IR_ASM)
				continue;

			if (wanted == 0) {
				*block = current;
				*position = index;
				return inst;
			}

			wanted--;
		}
	}

	return NULL;
}

/*
 * Tells whether the slot named name is marked address taken.
 */
static int
has_slot_address_taken(
	const struct ir_func *func,
	const char *name)
{
	const struct ir_slot *slot;
	unsigned index;

	for (index = 0;
	     index < func->slots.count;
	     index++) {
		slot = ir_slot_at(func, index);
		if (slot->name != NULL && strcmp(slot->name, name) == 0)
			return slot->address_taken;
	}

	return -1;
}

/*
 * The tree the syntax-only mode makes: qualifiers, operand names, the
 * clobber forms and the escapes of the template.
 */
static void
test_syntax_dump(void)
{
	size_t index;

	/* Each body is one statement, dumped as the form says. */
	for (index = 0; index < sizeof(dump_cases) / sizeof(dump_cases[0]); index++)
		check_dump(dump_cases[index].body, dump_cases[index].expected);
}

/*
 * The recovery after a mistake: a mistake of meaning keeps the next
 * statements, and a mistake of spelling drops the rest of its statement.
 */
static void
test_syntax_recovery(void)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	const struct fe_stmt *stmt;
	int status;

	/* Two mistakes of meaning (the letter R, the register foo): exactly two errors, and both statements read as null. */
	status = open_source(&unit, "x86_64", "unsigned a, b;\nvoid f(void)\n{ __asm__(\"x\" : \"=R\"(a)); b = 1; __asm__(\"y\" : : : \"foo\"); b = 2; }\n", FE_STD_C89, FE_TEST_SYNTAX_ONLY);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 2);
		stmt = fe_test_function_body(&unit, "f");
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			zc_buf_init(&text);
			fe_stmt_dump(stmt, &text);
			zc_buf_putc(&text, 0);
			CHECK_STR((const char *)text.data, "(block (null) (expr (= b 1)) (null) (expr (= b 2)))");
			zc_buf_free(&text);
		}

		fe_test_close(&unit);
	}

	/* A mistake of spelling (the list is not closed) skips to the semicolon: the next statement stays. */
	status = open_source(&unit, "x86_64", "unsigned a, b, c;\nvoid f(void)\n{ __asm__(\"x\" : \"=r\"(a) b = 1; c = 2; }\n", FE_STD_C89, FE_TEST_SYNTAX_ONLY);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		stmt = fe_test_function_body(&unit, "f");
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			zc_buf_init(&text);
			fe_stmt_dump(stmt, &text);
			zc_buf_putc(&text, 0);
			CHECK_STR((const char *)text.data, "(block (null) (expr (= c 2)))");
			zc_buf_free(&text);
		}

		fe_test_close(&unit);
	}
}

/*
 * The mistakes of meaning, one statement each, in the typed mode.
 */
static void
test_semantic_errors(void)
{
	struct zc_buf body;
	size_t index;
	unsigned count;

	/* Each statement is refused with its own sentence. */
	for (index = 0; index < sizeof(error_cases) / sizeof(error_cases[0]); index++)
		expect_error(error_cases[index].body, error_cases[index].text);

	/* Eleven outputs are one too many. */
	zc_buf_init(&body);
	zc_buf_puts(&body, "__asm__(\"x\" : ");
	for (count = 0; count < 11; count++) {
		if (count > 0)
			zc_buf_puts(&body, ", ");

		zc_buf_puts(&body, "\"=r\"(a)");
	}

	zc_buf_puts(&body, ");");
	zc_buf_putc(&body, 0);
	expect_error((const char *)body.data, "too many asm outputs (at most 10)");
	zc_buf_free(&body);

	/* Ten '+' outputs imply ten inputs; with eleven written inputs that is thirty-one operands. */
	zc_buf_init(&body);
	zc_buf_puts(&body, "__asm__(\"x\" : ");
	for (count = 0; count < 10; count++) {
		if (count > 0)
			zc_buf_puts(&body, ", ");

		zc_buf_puts(&body, "\"+r\"(a)");
	}

	zc_buf_puts(&body, " : ");
	for (count = 0; count < 11; count++) {
		if (count > 0)
			zc_buf_puts(&body, ", ");

		zc_buf_puts(&body, "\"r\"(b)");
	}

	zc_buf_puts(&body, ");");
	zc_buf_putc(&body, 0);
	expect_error((const char *)body.data, "too many asm operands (at most 30)");
	zc_buf_free(&body);

	/* Ten '+' outputs and ten inputs are exactly thirty operands. */
	zc_buf_init(&body);
	zc_buf_puts(&body, "__asm__(\"x\" : ");
	for (count = 0; count < 10; count++) {
		if (count > 0)
			zc_buf_puts(&body, ", ");

		zc_buf_puts(&body, "\"+r\"(a)");
	}

	zc_buf_puts(&body, " : ");
	for (count = 0; count < 10; count++) {
		if (count > 0)
			zc_buf_puts(&body, ", ");

		zc_buf_puts(&body, "\"r\"(b)");
	}

	zc_buf_puts(&body, ");");
	zc_buf_putc(&body, 0);
	expect_ok((const char *)body.data);
	zc_buf_free(&body);
}

/*
 * The statements that are accepted in the typed mode.
 */
static void
test_accepted_statements(void)
{
	size_t index;

	/* Each statement translates and passes the IR checks. */
	for (index = 0; index < sizeof(ok_cases) / sizeof(ok_cases[0]); index++)
		expect_ok(ok_cases[index]);
}

/*
 * The statements of the programs of this tree.
 */
static void
test_tree_statements(void)
{
	size_t index;

	for (index = 0; index < sizeof(tree_cases) / sizeof(tree_cases[0]); index++)
		expect_translated(tree_cases[index]);
}

/*
 * The mistakes that depend on the target, the standard, OpenMP and the
 * place of the statement.
 */
static void
test_cross_cutting_errors(void)
{
	struct fe_test_unit unit;
	int status;

	/* Another target has no asm statements yet. */
	status = open_source(&unit, "m68k", "void f(void)\n{ __asm__(\"nop\"); }\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, -1);
		CHECK(fe_test_diag_contains(&unit, "asm statements are not supported on this target yet") != 0);
		fe_test_close(&unit);
	}

	/* An atomic object is not an operand (C11). */
	status = open_source(&unit, "x86_64", "void f(void)\n{ _Atomic int at; __asm__(\"x\" : \"=r\"(at)); }\n", FE_STD_C11, FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK(fe_test_error_count(&unit) >= 1);
		CHECK(fe_test_diag_contains(&unit, "asm operand 0 cannot be atomic") != 0);
		fe_test_close(&unit);
	}

	/* Operands belong to the asm statement of a function body. */
	status = open_source(&unit, "x86_64", "unsigned a;\n__asm__(\"x\" : \"=r\"(a));\n", FE_STD_C89, FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "extended asm is only allowed inside a function") != 0);
		fe_test_close(&unit);
	}

	/* A structured block of OpenMP cannot hold an asm statement. */
	status = open_source(&unit, "x86_64", "void f(void)\n{\n#pragma omp parallel\n{ __asm__(\"nop\"); }\n}\n", FE_STD_C17, FE_TEST_NO_CODEGEN);
	if (status == 0) {
		unit.pp_options.openmp = 1;
		unit.options.openmp = 1;
		fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
		fe_test_parse(&unit);
		CHECK(fe_test_error_count(&unit) >= 1);
		CHECK(fe_test_diag_contains(&unit, "an asm statement cannot be inside an OpenMP structured block") != 0);
		fe_test_close(&unit);
	}
}

/*
 * The IR of the statement of cpuid: four outputs and two inputs.
 */
static void
test_translation_cpuid(void)
{
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_inst *inst;
	const struct ir_block *block;
	const struct ir_inst *after;
	uint32_t position;
	unsigned index;
	int status;
	char letters[8];

	status = open_source(&unit, "x86_64", "unsigned f(unsigned l){unsigned a,b,c,d;__asm__ __volatile__(\"cpuid\":\"=a\"(a),\"=b\"(b),\"=c\"(c),\"=d\"(d):\"a\"(l),\"c\"(0U));return a^b^c^d;}\n", FE_STD_C89, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit.module, "f");
	CHECK(func != NULL);
	if (status != 0 || func == NULL) {
		fe_test_close(&unit);
		return;
	}

	inst = find_asm(func, 0, &block, &position);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK(find_asm(func, 1, &block, &position) == NULL);
		inst = find_asm(func, 0, &block, &position);
		CHECK_U64(inst->flags & IR_FLAG_VOLATILE, IR_FLAG_VOLATILE);
		CHECK_U64(inst->result, 0);
		CHECK_U64(inst->type, IR_VOID);
		CHECK_U64(inst->inline_asm->operand_count, 6);
		CHECK_U64(inst->inline_asm->output_count, 4);
		for (index = 0; index < 6; index++) {
			letters[index] = inst->inline_asm->operands[index].letter;
			CHECK_U64(inst->inline_asm->operands[index].type, IR_I32);
		}

		letters[6] = 0;
		CHECK_STR(letters, "abcdac");

		/* The outputs are addresses held in registers; the immediate input is a 0. */
		for (index = 0; index < 4; index++) {
			CHECK_U64(inst->inline_asm->operands[index].value.kind, IR_OPD_VREG);
			CHECK_U64(inst->inline_asm->operands[index].flags, IR_ASM_OPD_OUT);
		}

		CHECK_U64(inst->inline_asm->operands[5].value.kind, IR_OPD_IMM);
		CHECK_U64(inst->inline_asm->operands[5].value.u.imm, 0);

		/* After the statement each output slot is loaded and stored to the variable, in order. */
		for (index = 0; index < 4; index++) {
			after = ir_inst_at(block, position + 1 + 2 * index);
			CHECK_U64(after->op, IR_LOAD);
			CHECK_U64(after->a[0].kind, IR_OPD_VREG);
			CHECK_U64(after->a[0].u.vreg, inst->inline_asm->operands[index].value.u.vreg);
			after = ir_inst_at(block, position + 2 + 2 * index);
			CHECK_U64(after->op, IR_STORE);
		}
	}

	CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
	fe_test_close(&unit);
}

/*
 * The IR of the other forms: a '+' output, a memory output, the memory
 * clobber, a basic statement and the clobber registers.
 */
static void
test_translation_forms(void)
{
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_inst *inst;
	const struct ir_block *block;
	uint32_t position;
	int status;

	/* A '+' register output adds an input of its own after the written ones. */
	status = open_source(&unit, "x86_64", "int f(int x,int y){__asm__(\"addl %1, %0\":\"+r\"(x):\"r\"(y));return x;}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->operand_count, 3);
			CHECK_U64(inst->inline_asm->output_count, 1);
			CHECK_U64(inst->inline_asm->operands[2].letter, '0');
			CHECK_U64(inst->inline_asm->operands[2].flags, 0);
			CHECK_U64(inst->flags & IR_FLAG_VOLATILE, 0);
			CHECK_STR(inst->inline_asm->text, "addl %1, %0");
		}

		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}

	/* A memory output is the address of the object, which then lives in memory. */
	status = open_source(&unit, "x86_64", "int f(int v){__asm__(\"addl $5, %0\":\"+m\"(v));return v;}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->operand_count, 1);
			CHECK_U64(inst->inline_asm->operands[0].letter, 'm');
			CHECK_U64(inst->inline_asm->operands[0].type, IR_VOID);
			CHECK_U64(inst->inline_asm->operands[0].flags, IR_ASM_OPD_OUT);
		}

		CHECK_I64(has_slot_address_taken(func, "v"), 1);
		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}

	/* The memory clobber with no operand. */
	status = open_source(&unit, "x86_64", "void f(void){__asm__ volatile(\"\":::\"memory\");}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->operand_count, 0);
			CHECK_U64(inst->inline_asm->flags, IR_ASM_MEMORY);
			CHECK_STR(inst->inline_asm->text, "");
			CHECK_U64(inst->flags & IR_FLAG_VOLATILE, IR_FLAG_VOLATILE);
		}

		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}

	/* A basic statement is basic and not volatile on its own account. */
	status = open_source(&unit, "x86_64", "void f(void){__asm__(\"pause\");}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->flags, IR_ASM_BASIC);
			CHECK_U64(inst->flags & IR_FLAG_VOLATILE, 0);
			CHECK_STR(inst->inline_asm->text, "pause");
		}

		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}

	/* The clobbers are 64-bit names; cc is dropped. */
	status = open_source(&unit, "x86_64", "int f(int x){__asm__(\"x\":\"=r\"(x)::\"ebx\",\"xmm3\",\"cc\");return x;}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->clobber_count, 2);
			if (inst->inline_asm->clobber_count == 2) {
				CHECK_STR(inst->inline_asm->clobbers[0], "rbx");
				CHECK_STR(inst->inline_asm->clobbers[1], "xmm3");
			}
		}

		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}

	/* A ymm clobber is kept by the name of its xmm register. */
	status = open_source(&unit, "x86_64", "void f(void){__asm__ volatile(\"x\":::\"ymm7\",\"%ymm12\");}\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->inline_asm->clobber_count, 2);
			if (inst->inline_asm->clobber_count == 2) {
				CHECK_STR(inst->inline_asm->clobbers[0], "xmm7");
				CHECK_STR(inst->inline_asm->clobbers[1], "xmm12");
			}
		}

		CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);
		fe_test_close(&unit);
	}
}

/*
 * The asm statements of riscv64: the letters r, f, m, i, n and the digits,
 * the names of the psABI in a clobber, the registers the compiler keeps, and
 * the letters and modifiers of x86_64 that this target does not have.
 */
static void
test_riscv64_asm(void)
{
	static const char *const rdtime_needles[] = {
		"asm \"rdtime %0\" (out r.i64 [v", "]) !volatile", NULL
	};
	static const char *const float_needles[] = {
		"asm \"fadd.d %0,%1,%2\" (out f.f64 [v", "in f.f64 v", NULL
	};
	static const char *const mixed_needles[] = {
		"out r.i32 [v", "in 0.i32 v", "in i.i32 40", "in m.void [v", NULL
	};
	static const char *const constant_needles[] = {
		"asm \"li %0, %c1\" (out r.i32 [v", "in i.i32 5", NULL
	};
	static const char *const names[] = { "a0", "fa0", "ra", "s11", "t6" };
	static const char *const reserved[] = { "zero", "gp", "tp", "x0", "x3", "x4" };
	static const char *const stack[] = { "sp", "fp", "s0", "x2", "x8" };
	static const char *const unknown_letters[] = { "=a", "=x", "=S", "=D", "=b", "=I", "=J", "=K", "=A", "=v" };
	static const char *const unknown_inputs[] = { "a", "x", "I", "J", "K", "A", "vr" };
	static const char *const unknown_modifiers[] = { "%k0", "%q0", "%w0", "%b0", "%z0", "%i0" };
	struct zc_buf body;
	unsigned index;

	/* rdtime: one register output. */
	expect_ir_on("riscv64", "void f(void)\n{ unsigned long t; __asm__ volatile(\"rdtime %0\" : \"=r\"(t)); }\n", rdtime_needles);

	/* A floating register: three f operands of a double. */
	expect_ir_on("riscv64", "void f(void)\n{ double d, a, b; __asm__(\"fadd.d %0,%1,%2\" : \"=f\"(d) : \"f\"(a), \"f\"(b)); }\n", float_needles);

	/* A match, an immediate and a memory input. */
	expect_ir_on("riscv64", "void f(int *p)\n{ int x, y; __asm__(\"addiw %0, %1, %2\" : \"=r\"(x) : \"0\"(y), \"i\"(40), \"m\"(*p)); }\n", mixed_needles);

	/* The names of the psABI and the x names come out as the psABI's names. */
	expect_clobbers_on("riscv64", "void f(void)\n{ __asm__(\"nop\" : : : \"x10\", \"f10\", \"ra\", \"s11\", \"x31\", \"cc\", \"memory\"); }\n", names, 5);

	/* The registers the compiler keeps and the frame cannot be clobbered. */
	for (index = 0; index < sizeof(reserved) / sizeof(reserved[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : : \"");
		zc_buf_puts(&body, reserved[index]);
		zc_buf_puts(&body, "\");");
		zc_buf_putc(&body, 0);
		expect_riscv64_error((const char *)body.data, "is a register the compiler reserves");
		zc_buf_free(&body);
	}

	for (index = 0; index < sizeof(stack) / sizeof(stack[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : : \"");
		zc_buf_puts(&body, stack[index]);
		zc_buf_puts(&body, "\");");
		zc_buf_putc(&body, 0);
		expect_riscv64_error((const char *)body.data, "is the stack pointer or the frame pointer");
		zc_buf_free(&body);
	}

	/* A register of x86_64 is no register here. */
	expect_riscv64_error("__asm__(\"x\" : : : \"rax\");", "unknown asm clobber 'rax'");
	expect_riscv64_error("__asm__(\"x\" : : : \"xmm0\");", "unknown asm clobber 'xmm0'");
	expect_riscv64_error("__asm__(\"x\" : : : \"ymm0\");", "unknown asm clobber 'ymm0'");

	/* The letters of x86_64 and the letters this tree does not take. */
	for (index = 0; index < sizeof(unknown_letters) / sizeof(unknown_letters[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : \"");
		zc_buf_puts(&body, unknown_letters[index]);
		zc_buf_puts(&body, "\"(a));");
		zc_buf_putc(&body, 0);
		expect_riscv64_error((const char *)body.data, "unsupported asm constraint");
		zc_buf_free(&body);
	}

	for (index = 0; index < sizeof(unknown_inputs) / sizeof(unknown_inputs[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : \"");
		zc_buf_puts(&body, unknown_inputs[index]);
		zc_buf_puts(&body, "\"(a));");
		zc_buf_putc(&body, 0);
		expect_riscv64_error((const char *)body.data, "unsupported asm constraint");
		zc_buf_free(&body);
	}

	/* The modifiers of x86_64 and the generic ones this tree does not take. */
	for (index = 0; index < sizeof(unknown_modifiers) / sizeof(unknown_modifiers[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"");
		zc_buf_puts(&body, unknown_modifiers[index]);
		zc_buf_puts(&body, "\" : \"=r\"(a));");
		zc_buf_putc(&body, 0);
		expect_riscv64_error((const char *)body.data, "unsupported asm operand modifier");
		zc_buf_free(&body);
	}

	/* The modifier c fits an immediate and not a register. */
	expect_ir_on("riscv64", "void f(void)\n{ unsigned a; __asm__(\"li %0, %c1\" : \"=r\"(a) : \"i\"(5)); }\n", constant_needles);
	expect_riscv64_error("__asm__(\"li %0, %c1\" : \"=r\"(a) : \"r\"(b));", "the asm operand modifier 'c' does not fit operand 1");

	/* A floating output holds a floating type and a register output an integer. */
	expect_riscv64_error("__asm__(\"x\" : \"=f\"(a));", "the type of asm operand 0 does not fit its constraint");
	expect_riscv64_error("__asm__(\"x\" : \"=r\"(z));", "the type of asm operand 0 does not fit its constraint");

	/* x86_64 has no f. */
	expect_error("__asm__(\"x\" : \"=f\"(z));", "unsupported asm constraint '=f'");
	expect_error("__asm__(\"x\" : : \"f\"(z));", "unsupported asm constraint 'f'");
}

/*
 * The asm statements of arm64: the letters r, w, m, i, n and the digits, the
 * names of AAPCS64 in a clobber, the registers the compiler keeps, and the
 * letters and modifiers of the other targets that this one does not have.
 */
static void
test_arm64_asm(void)
{
	static const char *const mrs_needles[] = {
		"asm \"mrs %0, cntvct_el0\" (out r.i64 [v", "]) !volatile", NULL
	};
	static const char *const float_needles[] = {
		"asm \"fadd %d0, %d1, %d2\" (out w.f64 [v", "in w.f64 v", "in w.f64 v", NULL
	};
	static const char *const mixed_needles[] = {
		"out r.i32 [v", "in 0.i32 v", "in i.i32 40", "in m.void [v", NULL
	};
	static const char *const constant_needles[] = {
		"asm \"mov %0, %c1\" (out r.i32 [v", "in i.i32 5", NULL
	};
	static const char *const names[] = { "x10", "v10", "x30", "v8", "x16" };
	static const char *const stack[] = { "sp", "wsp", "x29", "w29", "fp" };
	static const char *const reserved[] = { "x18", "w18", "xzr", "wzr" };
	static const char *const unknown_names[] = { "rax", "t0", "f10", "x31", "v32" };
	static const char *const unknown_letters[] = { "=f", "=x", "=a", "=I", "=Q" };
	static const char *const unknown_inputs[] = { "f", "x", "a", "I", "Q", "K" };
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_inst *inst;
	const struct ir_block *block;
	uint32_t position;
	struct zc_buf body;
	unsigned index;
	int status;

	/* mrs: one register output. */
	expect_ir_on("arm64", "void f(void)\n{ unsigned long t; __asm__ volatile(\"mrs %0, cntvct_el0\" : \"=r\"(t)); }\n", mrs_needles);

	/* A floating register: three w operands of a double. */
	expect_ir_on("arm64", "void f(void)\n{ double d, a, b; __asm__(\"fadd %d0, %d1, %d2\" : \"=w\"(d) : \"w\"(a), \"w\"(b)); }\n", float_needles);

	/* A match, an immediate and a memory input. */
	expect_ir_on("arm64", "void f(int *p)\n{ int x, y; __asm__(\"add %w0, %w1, #%2\" : \"=r\"(x) : \"0\"(y), \"i\"(40), \"m\"(*p)); }\n", mixed_needles);

	/* The names of AAPCS64 come out as x and v names. */
	expect_clobbers_on("arm64", "void f(void)\n{ __asm__(\"nop\" : : : \"w10\", \"d10\", \"lr\", \"q8\", \"x16\", \"cc\", \"memory\"); }\n", names, 5);

	/* The memory clobber is a flag of the statement, and cc is dropped. */
	status = open_source(&unit, "arm64", "void f(void)\n{ __asm__(\"nop\" : : : \"w10\", \"d10\", \"lr\", \"q8\", \"x16\", \"cc\", \"memory\"); }\n", FE_STD_C89, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		func = find_function(&unit.module, "f");
		inst = NULL;
		if (func != NULL)
			inst = find_asm(func, 0, &block, &position);

		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK((inst->inline_asm->flags & IR_ASM_MEMORY) != 0);

		fe_test_close(&unit);
	}

	/* The registers the compiler keeps and the frame cannot be clobbered. */
	for (index = 0; index < sizeof(stack) / sizeof(stack[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : : \"");
		zc_buf_puts(&body, stack[index]);
		zc_buf_puts(&body, "\");");
		zc_buf_putc(&body, 0);
		expect_arm64_error((const char *)body.data, "is the stack pointer or the frame pointer");
		zc_buf_free(&body);
	}

	for (index = 0; index < sizeof(reserved) / sizeof(reserved[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : : \"");
		zc_buf_puts(&body, reserved[index]);
		zc_buf_puts(&body, "\");");
		zc_buf_putc(&body, 0);
		expect_arm64_error((const char *)body.data, "is a register the compiler reserves");
		zc_buf_free(&body);
	}

	/* The registers of the other targets are no registers here. */
	for (index = 0; index < sizeof(unknown_names) / sizeof(unknown_names[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : : \"");
		zc_buf_puts(&body, unknown_names[index]);
		zc_buf_puts(&body, "\");");
		zc_buf_putc(&body, 0);
		expect_arm64_error((const char *)body.data, "unknown asm clobber");
		zc_buf_free(&body);
	}

	/* The letters of the other targets and the letters this tree does not take. */
	for (index = 0; index < sizeof(unknown_letters) / sizeof(unknown_letters[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : \"");
		zc_buf_puts(&body, unknown_letters[index]);
		zc_buf_puts(&body, "\"(a));");
		zc_buf_putc(&body, 0);
		expect_arm64_error((const char *)body.data, "unsupported asm constraint");
		zc_buf_free(&body);
	}

	for (index = 0; index < sizeof(unknown_inputs) / sizeof(unknown_inputs[0]); index++) {
		zc_buf_init(&body);
		zc_buf_puts(&body, "__asm__(\"x\" : : \"");
		zc_buf_puts(&body, unknown_inputs[index]);
		zc_buf_puts(&body, "\"(a));");
		zc_buf_putc(&body, 0);
		expect_arm64_error((const char *)body.data, "unsupported asm constraint");
		zc_buf_free(&body);
	}

	/* A modifier that is not in the table. */
	expect_arm64_error("__asm__(\"%k0\" : \"=r\"(a));", "unsupported asm operand modifier");
	expect_arm64_error("__asm__(\"%z0\" : \"=r\"(a));", "unsupported asm operand modifier");

	/* The modifiers of a general register do not fit a floating one, and the other way round. */
	expect_arm64_error("__asm__(\"%w0\" : \"=w\"(z));", "the asm operand modifier 'w' does not fit operand 0");
	expect_arm64_error("__asm__(\"%x0\" : \"=w\"(z));", "the asm operand modifier 'x' does not fit operand 0");
	expect_arm64_error("__asm__(\"%s0\" : \"=r\"(a));", "the asm operand modifier 's' does not fit operand 0");
	expect_arm64_error("__asm__(\"%q0\" : \"=r\"(a));", "the asm operand modifier 'q' does not fit operand 0");
	expect_arm64_error("__asm__(\"%b0\" : \"=r\"(a));", "the asm operand modifier 'b' does not fit operand 0");
	expect_arm64_error("__asm__(\"%h0\" : \"=r\"(a));", "the asm operand modifier 'h' does not fit operand 0");
	expect_arm64_error("__asm__(\"%d0\" : \"=r\"(a));", "the asm operand modifier 'd' does not fit operand 0");

	/* The modifier c fits an immediate and not a register. */
	expect_ir_on("arm64", "void f(void)\n{ unsigned a; __asm__(\"mov %0, %c1\" : \"=r\"(a) : \"i\"(5)); }\n", constant_needles);
	expect_arm64_error("__asm__(\"mov %0, %c1\" : \"=r\"(a) : \"r\"(b));", "the asm operand modifier 'c' does not fit operand 1");

	/* A floating output holds a floating type and a register output an integer. */
	expect_arm64_error("__asm__(\"x\" : \"=w\"(a));", "the type of asm operand 0 does not fit its constraint");
	expect_arm64_error("__asm__(\"x\" : \"=r\"(z));", "the type of asm operand 0 does not fit its constraint");

	/* A long double fits no register letter. */
	expect_arm64_error("long double ld; __asm__(\"x\" : \"=w\"(ld));", "the type of asm operand 0 does not fit its constraint");
	expect_arm64_error("long double ld; __asm__(\"x\" : : \"w\"(ld));", "the type of asm operand 0 does not fit its constraint");
}

/*
 * Checks which letter of several the IR of the statement has on x86_64: the
 * first register letter, but r in place of a Q written before it.
 */
static void
test_letter_choice(void)
{
	static const struct {
		const char *source;
		const char *needle;	/* the operand as the IR prints it */
	} cases[] = {
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Q\"(b)); }\n", "(in Q.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"rQ\"(b)); }\n", "(in r.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Qr\"(b)); }\n", "(in r.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Qq\"(b)); }\n", "(in r.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Qg\"(b)); }\n", "(in r.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Qi\"(b)); }\n", "(in Q.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"mQ\"(b)); }\n", "(in Q.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"Qa\"(b)); }\n", "(in Q.i32 v" },
		{ "void f(int b)\n{ __asm__(\"x\" : : \"ar\"(b)); }\n", "(in a.i32 v" },
		{ "void f(void)\n{ int a; __asm__(\"x\" : \"=Qm\"(a)); }\n", "(out Q.i32 [v" },
		{ "void f(void)\n{ int a; __asm__(\"x\" : \"=Qr\"(a)); }\n", "(out r.i32 [v" }
	};
	const char *needles[2];
	unsigned index;

	/* Translates one statement for each constraint. */
	needles[1] = NULL;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		needles[0] = cases[index].needle;
		expect_ir_on("x86_64", cases[index].source, needles);
	}
}

/*
 * A register variable with an asm label holds its register in an asm
 * statement that uses it as an operand: the registers of the three
 * targets, and the mistakes the compiler finds.
 */
static void
test_register_variables(void)
{
	static const char *const x86_needles[] = {
		"out r@rax.i64 [v", "in r@rdi.i64 v", "in 0.i64 v", NULL
	};
	static const char *const arm64_needles[] = {
		"out r@x0.i64 [v", "out r@x1.i64 [v", "in 0.i64 v", "in 1.i64 v", NULL
	};
	static const char *const riscv64_needles[] = {
		"out r@a0.i64 [v", "in r@a7.i64 v", "in 0.i64 v", NULL
	};
	static const char *const float_needles[] = {
		"out x@xmm3.f64 [v", NULL
	};

	/* The variables an operand names are in their registers. */
	expect_ir_on("x86_64",
		     "long f(long n)\n{ register long rdi __asm__(\"rdi\") = n; register long rax __asm__(\"rax\") = 60;\n"
		     "  __asm__ volatile(\"syscall\" : \"+r\"(rax) : \"r\"(rdi) : \"rcx\", \"r11\", \"memory\"); return rax; }\n",
		     x86_needles);
	expect_ir_on("arm64",
		     "unsigned long f(unsigned long n)\n{ register unsigned long x0 __asm__(\"x0\") = n; register unsigned long x1 __asm__(\"x1\") = n;\n"
		     "  __asm__ volatile(\"smc #0\" : \"+r\"(x0), \"+r\"(x1) : : \"memory\"); return x0; }\n",
		     arm64_needles);
	expect_ir_on("riscv64",
		     "long f(long n)\n{ register long a0 __asm__(\"a0\") = n; register long a7 __asm__(\"a7\") = 93;\n"
		     "  __asm__ volatile(\"ecall\" : \"+r\"(a0) : \"r\"(a7) : \"memory\"); return a0; }\n",
		     riscv64_needles);
	expect_ir_on("x86_64",
		     "double f(void)\n{ register double d __asm__(\"xmm3\"); __asm__(\"xorpd %0, %0\" : \"=x\"(d)); return d; }\n",
		     float_needles);

	/* A register variable that is no operand of an asm statement is an ordinary variable. */
	expect_translated("long f(long n)\n{ register long r __asm__(\"rbx\") = n; return r + 1; }\n");

	/* A name that is no register of the target, a register the compiler keeps, a type that is no scalar, and a variable that is not a register one. */
	expect_errors_on("x86_64", "void f(void)\n{ register long r __asm__(\"x0\"); }\n", "invalid register name 'x0'");
	expect_errors_on("x86_64", "void f(void)\n{ register long r __asm__(\"rsp\"); }\n", "is kept by the compiler");
	expect_errors_on("arm64", "void f(void)\n{ register long r __asm__(\"sp\"); }\n", "is kept by the compiler");
	expect_errors_on("arm64", "void f(void)\n{ register long r __asm__(\"x29\"); }\n", "is kept by the compiler");
	expect_errors_on("arm64", "void f(void)\n{ register long r __asm__(\"x18\"); }\n", "is kept by the compiler");
	expect_errors_on("riscv64", "void f(void)\n{ register long r __asm__(\"sp\"); }\n", "is kept by the compiler");
	expect_errors_on("riscv64", "void f(void)\n{ register long r __asm__(\"gp\"); }\n", "is kept by the compiler");
	expect_errors_on("x86_64", "struct s { long a, b; };\nvoid f(void)\n{ register struct s r __asm__(\"rbx\"); }\n", "does not have a scalar type");
	expect_errors_on("x86_64", "void f(void)\n{ static long r __asm__(\"rbx\"); }\n", "asm label on a block-scope declaration is not supported");

	/* A letter that fixes another register, and a letter of the other class. */
	expect_errors_on("x86_64", "long f(void)\n{ register long r __asm__(\"rbx\") = 1; __asm__(\"\" : : \"a\"(r)); return 0; }\n", "constraint asks for");
	expect_errors_on("arm64", "void f(void)\n{ register long r __asm__(\"x0\") = 1; __asm__(\"\" : : \"w\"(r)); }\n", "constraint cannot use");

	/* Two operands in one register, and an operand in a register that is also clobbered. */
	expect_errors_on("arm64", "void f(void)\n{ register long a __asm__(\"x0\") = 1; register long b __asm__(\"x0\") = 2; __asm__(\"\" : : \"r\"(a), \"r\"(b)); }\n", "two asm inputs use the register 'x0'");
	expect_errors_on("arm64", "void f(void)\n{ register long a __asm__(\"x0\") = 1; __asm__(\"\" : : \"r\"(a) : \"x0\"); }\n", "the asm clobber 'x0' is the register of an operand");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_syntax_dump();
	test_syntax_recovery();
	test_semantic_errors();
	test_accepted_statements();
	test_tree_statements();
	test_cross_cutting_errors();
	test_translation_cpuid();
	test_translation_forms();
	test_riscv64_asm();
	test_arm64_asm();
	test_register_variables();
	test_letter_choice();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_asm_stmt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

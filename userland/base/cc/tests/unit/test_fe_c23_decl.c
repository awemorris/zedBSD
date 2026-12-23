/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 front end, part two: function declarators,
 * va_start, identifier lists, unnamed parameters, labels and the empty
 * initializer ([C23] 6.7.7.4, 6.9.2, 6.8.2, 6.8.3, 6.7.11, 7.16.1.4).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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
#include "cg/cg.h"
#include "as/as.h"
#include "lib/zc_obj.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"
#include "tests/x64run.h"

/* Whether the generated x86_64 code can be run here: the host is x86_64. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/* The targets the interpreter runs the programs for. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

/* How many targets target_names holds. */
#define TARGET_COUNT 3

/* A flag of this test for count_diagnostics: -pedantic-errors. */
#define TEST_PEDANTIC_ERRORS	32U

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static void count_diagnostics(const char *source, enum fe_standard standard, unsigned flags, unsigned long *errors, unsigned long *warnings);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static int diagnostics_have(const char *source, enum fe_standard standard, unsigned flags, const char *text);
static int run_program(const char *target, const char *source, enum fe_standard standard, int *exit_status);
static void check_run(const char *source, int expected);
static void check_run_parts(const char *first, const char *second, int expected);
static void check_errors(const char *source, enum fe_standard standard, unsigned long expected);
static void check_compiles(const char *source, enum fe_standard standard);
static void check_target_code(const char *target, const char *source);
static void check_ir_has(const char *source, const char *text);
static void run_host_sum(const char *source);
static void run_host_vla(const char *source);

static void test_empty_parens_prototype(void);
static void test_ellipsis_only(void);
static void test_va_start_second_ignored(void);
static void test_kr_definition_removed(void);
static void test_unnamed_parameters(void);
static void test_label_before_declaration(void);
static void test_label_at_end(void);
static void test_empty_initializer_scalar(void);
static void test_empty_initializer_aggregate(void);
static void test_empty_initializer_vla(void);
static void test_compound_literal_empty(void);
static void test_va_zero_named_abi(void);

/*
 * Makes the preprocessor and the front end of a unit follow standard.
 *
 * The test library opens every unit as C90, so the keyword table is built
 * again after the options change.
 */
static void
use_standard(
	struct fe_test_unit *unit,
	enum fe_standard standard)
{
	/* The preprocessor reads its options when it scans, so changing them before the first token is enough. */
	unit->options.standard = standard;
	if (standard == FE_STD_C23)
		unit->pp_options.standard = PP_STD_C23;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else if (standard == FE_STD_C11)
		unit->pp_options.standard = PP_STD_C11;
	else if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else
		unit->pp_options.standard = PP_STD_C89;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Parses source under standard with the fe_test flags and reports how many errors and warnings it gave.
 */
static void
count_diagnostics(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long *errors,
	unsigned long *warnings)
{
	struct fe_test_unit unit;
	int status;

	*errors = 0;
	*warnings = 0;

	/* Opens the unit with analysis and no code generation, then parses it. */
	status = fe_test_open(&unit, "x86_64", source, flags | FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, standard);
	if ((flags & TEST_PEDANTIC_ERRORS) != 0)
		unit.options.pedantic_errors = 1;

	fe_test_parse(&unit);
	*errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	fe_test_close(&unit);
}

/*
 * Parses source under standard with the flags and tells whether a diagnostic holds text: 1 or 0.
 */
static int
diagnostics_have(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	const char *text)
{
	struct fe_test_unit unit;
	int status;
	int found;

	status = fe_test_open(&unit, "x86_64", source, flags | FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return 0;

	use_standard(&unit, standard);
	if ((flags & TEST_PEDANTIC_ERRORS) != 0)
		unit.options.pedantic_errors = 1;

	fe_test_parse(&unit);
	found = fe_test_diag_contains(&unit, text);
	fe_test_close(&unit);

	/* Succeeded: whether the text was found. */
	return found;
}

/*
 * Parses source under standard and returns the number of errors.
 */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	unsigned long errors;
	unsigned long warnings;

	count_diagnostics(source, standard, 0, &errors, &warnings);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Checks that source gives exactly expected errors under standard.
 */
static void
check_errors(
	const char *source,
	enum fe_standard standard,
	unsigned long expected)
{
	unsigned long errors;

	errors = count_errors(source, standard);
	if (errors != expected)
		printf("  source: %s", source);

	CHECK_U64(errors, expected);
}

/*
 * Checks that source translates to IR under standard with no error.
 */
static void
check_compiles(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	int status;

	/* Opens the unit with code generation on, then translates it. */
	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, standard);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/*
 * Compiles source for target under C23 and runs main in the interpreter: 0, or -1
 * when the program does not translate or does not exit.
 */
static int
run_program(
	const char *target,
	const char *source,
	enum fe_standard standard,
	int *exit_status)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int outcome;

	*exit_status = -1;

	/* Translates the unit. */
	status = fe_test_open(&unit, target, source, 0);
	if (status != 0)
		return -1;

	use_standard(&unit, standard);
	status = fe_test_compile(&unit);
	if (status != 0) {
		printf("  translation failed: %s", source);
		fe_test_close(&unit);
		return -1;
	}

	/* Runs main; only a normal exit counts. */
	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	outcome = -1;
	if (result.status == IR_INTERP_EXIT) {
		*exit_status = result.exit_code & 255;
		outcome = 0;
	}

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded when main exited. */
	return outcome;
}

/*
 * Checks that the C23 program source runs on x86_64 and exits with expected.
 */
static void
check_run(
	const char *source,
	int expected)
{
	int exit_status;
	int status;

	status = run_program("x86_64", source, FE_STD_C23, &exit_status);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	if (exit_status != expected)
		printf("  source: %s", source);

	CHECK_I64(exit_status, expected);
}

/*
 * Checks that the C23 program made of two parts, one after the other, runs and exits with expected.
 *
 * C90 compilers need only accept a string literal of 509 characters, so a longer program is written in two.
 */
static void
check_run_parts(
	const char *first,
	const char *second,
	int expected)
{
	char source[2048];

	CHECK(strlen(first) + strlen(second) < sizeof(source));
	strcpy(source, first);
	strcat(source, second);
	check_run(source, expected);
}

/*
 * Checks that the code generator makes the assembly text of the C23 program source for target.
 */
static void
check_target_code(
	const char *target,
	const char *source)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;

	/* Translates the program, then lowers every function. */
	status = fe_test_open(&unit, target, source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, FE_STD_C23);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	zc_buf_init(&text);
	status = cg_compile(&unit.module, 0, &text, &unit.diag);
	CHECK_I64(status, 0);
	CHECK(text.length > 0);
	zc_buf_free(&text);
	fe_test_close(&unit);
}

/*
 * Checks that the printed IR of the C23 program source, for x86_64, holds text.
 */
static void
check_ir_has(
	const char *source,
	const char *text)
{
	struct fe_test_unit unit;
	struct zc_buf printed;
	int status;
	int found;

	/* Translates the program and prints the module. */
	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, FE_STD_C23);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	zc_buf_init(&printed);
	ir_print(&unit.module, &printed);
	zc_buf_putc(&printed, 0);

	/* The text is somewhere in the IR. */
	found = 0;
	if (strstr((const char *)printed.data, text) != NULL)
		found = 1;

	if (found == 0)
		printf("  IR lacks %s:\n%s\n", text, (const char *)printed.data);

	CHECK_I64(found, 1);
	zc_buf_free(&printed);
	fe_test_close(&unit);
}

/*
 * A C23 program compiled for x86_64 and loaded into executable memory of the host.
 */
struct host_program {
	struct fe_test_unit unit;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
	int loaded;
};

/*
 * Compiles source for x86_64 under C23, assembles it and loads the object into the host: 0, or -1.
 *
 * The caller closes a loaded program with host_unload.
 */
static int
host_load(
	struct host_program *program,
	const char *source)
{
	struct x64run_import imports[1];
	char message[256];
	int status;

	program->loaded = 0;

	/* Generated code can only be run on a host of the same machine. */
	if (host_is_x86_64 == 0) {
		printf("SKIP host_load: the host is not x86_64\n");
		CHECK(host_is_x86_64 != 0);
		return -1;
	}

	/* Translates the program. */
	status = fe_test_open(&program->unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	use_standard(&program->unit, FE_STD_C23);
	status = fe_test_compile(&program->unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&program->unit);
		return -1;
	}

	/* Writes the assembly of every function. */
	zc_buf_init(&program->text);
	status = cg_compile(&program->unit.module, 0, &program->text, &program->unit.diag);
	CHECK_I64(status, 0);

	/* Assembles the text into an object. */
	zc_obj_init(&program->obj, &zc_target_x86_64);
	status = as_assemble("unit.s", (const char *)program->text.data, program->text.length, &zc_target_x86_64, &program->obj, &program->unit.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	/* Loads the object into executable memory; nothing is imported. */
	imports[0].name = NULL;
	imports[0].address = NULL;
	message[0] = '\0';
	status = x64run_load(&program->obj, imports, 0, &program->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0) {
		zc_obj_free(&program->obj);
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	program->loaded = 1;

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
	program->loaded = 0;
}

/*
 * Loads source and calls sum(3, 1, 2, 3): the result is 6.
 */
static void
run_host_sum(
	const char *source)
{
	struct host_program program;
	int (*sum)(int, ...);
	void *address;
	int status;

	status = host_load(&program, source);
	if (status != 0)
		return;

	/* The host calls the function the way a C program calls a function that takes only an ellipsis. */
	address = host_symbol(&program, "sum");
	if (address != NULL) {
		memcpy(&sum, &address, sizeof(address));
		CHECK_I64(sum(3, 1, 2, 3), 6);
		CHECK_I64(sum(0), 0);
		CHECK_I64(sum(5, 10, 20, 30, 40, 50), 150);
	}

	host_unload(&program);
}

/*
 * Loads a program with a variable length array that has an empty initializer and runs it on the stack the host has just dirtied.
 *
 * The interpreter gives every block of the stack as zeros, so only the host
 * can show a clear that is missing or short.
 */
static void
run_host_vla(
	const char *source)
{
	struct host_program program;
	int (*dirty)(int);
	int (*clean)(int);
	void *address;
	int status;

	status = host_load(&program, source);
	if (status != 0)
		return;

	address = host_symbol(&program, "dirty");
	memcpy(&dirty, &address, sizeof(address));
	address = host_symbol(&program, "clean");
	memcpy(&clean, &address, sizeof(address));

	/* The first call leaves 0x55 bytes where the arrays of the second go; every array of the second is zero. */
	dirty(400);
	CHECK_I64(clean(5), 0);
	dirty(400);
	CHECK_I64(clean(1), 0);
	dirty(400);
	CHECK_I64(clean(17), 0);

	host_unload(&program);
}

/* Checks that () is a prototype in C23. */
static void
test_empty_parens_prototype(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* [C23] 6.7.7.4p13: f() is declared as if it were f(void), so a call with an argument has too many. */
	check_errors("int f(); int g(void) { return f(1); }\n", FE_STD_C23, 1);

	/* The prototype f(void) is not compatible with f(int) (6.7.7.4p14). */
	check_errors("int f(); int f(int);\n", FE_STD_C23, 1);

	/* A definition with no parameters agrees with the declaration (); calling it with none is right. */
	check_errors("int f(); int f(void) { return 0; } int g(void) { return f(); }\n", FE_STD_C23, 0);

	/* Before C23 () says nothing about the parameters, so both of the above are accepted. */
	check_errors("int f(); int g(void) { return f(1); }\n", FE_STD_C17, 0);
	check_errors("int f(); int f(int);\n", FE_STD_C17, 0);

	/* A definition written with () takes no arguments and runs. */
	check_run("int f() { return 3; }\nint main(void) { return f(); }\n", 3);

	/* A declaration with no parameters in C23 gives no warning of its own. */
	count_diagnostics("int f();\n", FE_STD_C23, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
}

/* Checks a parameter list of only .... */
static void
test_ellipsis_only(void)
{
	/* [C23] 6.7.7.4: a parameter type list may be only an ellipsis. */
	check_errors("int f(...);\n", FE_STD_C23, 0);

	/* Before C23 the ellipsis needs a named parameter before it. */
	check_errors("int f(...);\n", FE_STD_C17, 1);

	/* The function reads its first argument with the one-argument va_start and returns it: f(7) is 7. */
	check_run("int f(...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\tint x;\n"
	    "\t__builtin_va_start(ap);\n"
	    "\tx = __builtin_va_arg(ap, int);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn x;\n"
	    "}\n"
	    "int main(void) { return f(7); }\n", 7);

	/* A call with no argument at all is accepted for a function that takes only the ellipsis. */
	check_errors("int f(...); int g(void) { return f(); }\n", FE_STD_C23, 0);
}

/* Checks that the second argument of va_start is not evaluated. */
static void
test_va_start_second_ignored(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* [C23] 7.16.1.4p4: only the first argument is evaluated, so a name that is never declared is not looked up. */
	check_errors("int g(int n, ...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\t__builtin_va_start(ap, junk_never_declared);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn n;\n"
	    "}\n", FE_STD_C23, 0);

	/* Every additional argument is ignored, in the form the Recommended practice of 7.16.1.4 shows. */
	check_errors("void miaou(...)\n"
	    "{\n"
	    "\t__builtin_va_list vl;\n"
	    "\t__builtin_va_start(vl, 1, 3.0, \"12\", xd);\n"
	    "\t__builtin_va_end(vl);\n"
	    "}\n", FE_STD_C23, 0);

	/* Before C23 the second argument is an expression of the program and an undeclared name is an error. */
	check_errors("int g(int n, ...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\t__builtin_va_start(ap, junk_never_declared);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn n;\n"
	    "}\n", FE_STD_C17, 1);

	/* The argument is still not used: the arguments after the count are 10, 20 and 30, whose sum is 60. */
	check_run("int sum(int n, ...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\tint s;\n"
	    "\ts = 0;\n"
	    "\t__builtin_va_start(ap, whatever_is_not_declared);\n"
	    "\twhile (n-- > 0)\n"
	    "\t\ts += __builtin_va_arg(ap, int);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn s;\n"
	    "}\n"
	    "int main(void) { return sum(3, 10, 20, 30); }\n", 60);

	/* The older form with the last named parameter gives no diagnostic. */
	check_errors("int g(int n, ...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\t__builtin_va_start(ap, n);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn n;\n"
	    "}\n", FE_STD_C23, 0);

	/* No standard warns about the older form that names the last parameter, and C23 does not look at the name at all. */
	count_diagnostics("int g(int n, int m, ...) { __builtin_va_list ap; __builtin_va_start(ap, m); __builtin_va_end(ap); return n; }\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	count_diagnostics("int g(int n, int m, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); __builtin_va_end(ap); return m; }\n", FE_STD_C23, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	count_diagnostics("int g(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); __builtin_va_end(ap); return n; }\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* Before C23 a name that is not the last named parameter is warned about, once. */
	count_diagnostics("int g(int n, int m, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); __builtin_va_end(ap); return m; }\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* Before C23 a third argument is not part of the call. */
	check_errors("int g(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n, 1); __builtin_va_end(ap); return n; }\n", FE_STD_C17, 1);
	check_errors("int g(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n, 1); __builtin_va_end(ap); return n; }\n", FE_STD_C23, 0);

	/* va_start outside a function that takes an ellipsis is an error in C23 too. */
	check_errors("int g(int n) { __builtin_va_list ap; __builtin_va_start(ap); return n; }\n", FE_STD_C23, 1);
}

/* Checks the removal of identifier lists. */
static void
test_kr_definition_removed(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* [C23] 6.9.2 and Annex M.2: a definition has no identifier list, so it is one error. */
	check_errors("int f(a) int a; { return a; }\n", FE_STD_C23, 1);
	check_errors("int h(a, b) { return 0; }\n", FE_STD_C23, 1);

	/* Nor does a declaration (6.7.7.4 has only a parameter type list). */
	check_errors("int g(a, b);\n", FE_STD_C23, 1);

	/* C17 6.9.1 still has the definition; a declaration with an identifier list was never allowed. */
	check_errors("int f(a) int a; { return a; }\n", FE_STD_C17, 0);
	check_errors("int g(a, b);\n", FE_STD_C17, 1);

	/* The new style definition of the same function is fine in C23. */
	check_errors("int f(int a) { return a; }\n", FE_STD_C23, 0);

	/* The refused definition is skipped as a whole, so the body gives no second error. */
	check_errors("int f(a) int a; { return a + undeclared_name; }\n", FE_STD_C23, 1);

	/* Before C23 a name with no declaration is an error, and in C90 only a warning with -Wall. */
	check_errors("int f(a) { return 0; }\n", FE_STD_C17, 1);
	check_errors("int f(a) { return 0; }\n", FE_STD_C23, 1);
	count_diagnostics("int f(a) { return 0; }\n", FE_STD_C89, FE_TEST_WALL, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);
}

/* Checks unnamed parameters of a function definition. */
static void
test_unnamed_parameters(void)
{
	/* [C23] 6.9.2: a parameter of a definition needs no name; f(1, 2) returns b, which is 2. */
	check_run("int f(int, int b) { return b; }\nint main(void) { return f(1, 2); }\n", 2);

	/* The unnamed parameters before and after a named one keep the places of the arguments. */
	check_run("int f(int, int, int c, int) { return c; }\nint main(void) { return f(1, 2, 3, 4); }\n", 3);

	/* An unnamed parameter of a definition gives no error in C23, and one in C17. */
	check_errors("void h(int) {}\n", FE_STD_C23, 0);
	check_errors("void h(int) {}\n", FE_STD_C17, 1);

	/* An unnamed parameter of variably modified type still takes its place. */
	check_run("int k(int n, int [n]) { return n; }\n"
	    "int main(void) { int a[3]; return k(3, a); }\n", 3);

	/* The size expression of an unnamed parameter is evaluated on entry as any other is: n goes from 3 to 4. */
	check_run("int k(int n, int (*)[n++]) { return n; }\n"
	    "int main(void) { int a[3][3]; return k(3, a); }\n", 4);

	/* A parameter of void type with a name stays an error. */
	check_errors("void h(void x) {}\n", FE_STD_C23, 1);
}

/* Checks a label before a declaration. */
static void
test_label_before_declaration(void)
{
	/* [C23] 6.8.2p4 and 6.8.3p1: a label may precede a declaration; syntax and meaning only, since the goto loops. */
	check_errors("void f(void) { L: int x = 1; (void)x; goto L; }\n", FE_STD_C23, 0);
	check_compiles("void f(void) { L: int x = 1; (void)x; goto L; }\n", FE_STD_C23);

	/* Before C23 it is an extension. */
	check_errors("void f(void) { L: int x = 1; (void)x; goto L; }\n", FE_STD_C17, 0);

	/* A case label may precede a declaration, which a jump to the next label skips: f(1) is 2 and f(5) is 7. */
	check_run("int f(int n)\n"
	    "{\n"
	    "\tswitch (n) {\n"
	    "\tcase 1: int y = 2; return y;\n"
	    "\tdefault: return 7;\n"
	    "\t}\n"
	    "}\n"
	    "int main(void) { return f(1) * 10 + f(5); }\n", 27);
	check_errors("int f(int n) { switch (n) { case 1: int y = 2; return y; } return 0; }\n", FE_STD_C17, 0);

	/* A jump forward to the label runs the declaration after it: r stays 0 and x is 4. */
	check_run("int main(void) { int r = 0; goto L; r = 9; L: int x = 4; return r + x; }\n", 4);

	/* Labels in a row, each its own block item, before a declaration. */
	check_errors("void f(void) { A: B: int x = 1; (void)x; goto A; goto B; }\n", FE_STD_C23, 0);

	/* A label that is the body of an if is not a block item, so a declaration cannot follow it there. */
	check_errors("void f(int c) { if (c) L: int x = 1; }\n", FE_STD_C23, 1);

	/* The same holds for a case label that is the body of a switch. */
	check_errors("void f(int n) { switch (n) case 1: int y = 1; }\n", FE_STD_C23, 1);

	/* A label has a name space of its own, so a typedef name may be a label in every edition (C90 6.1.2.3). */
	check_errors("typedef int T; void f(void) { T: ; goto T; }\n", FE_STD_C23, 0);
	check_errors("typedef int T; void f(void) { T: ; goto T; }\n", FE_STD_C17, 0);
	check_errors("typedef int T; void f(void) { T: ; goto T; }\n", FE_STD_C89, 0);
}

/* Checks a label at the end of a compound statement. */
static void
test_label_at_end(void)
{
	/* [C23] 6.8.3p2: a label at the end of a compound statement labels a null statement, which is an extension before C23. */
	check_errors("void f(void) { goto E; E: }\n", FE_STD_C23, 0);
	check_errors("void f(void) { goto E; E: }\n", FE_STD_C17, 0);

	/* The same at the end of a switch body and of a nested block. */
	check_errors("int f(int n) { switch (n) { case 1: } return n; }\n", FE_STD_C23, 0);
	check_errors("void f(void) { { goto E; E: } }\n", FE_STD_C23, 0);
	check_errors("int f(int n) { switch (n) { default: } return n; }\n", FE_STD_C23, 0);

	/* The function runs on through the label: f(1) jumps to E, and main returns 4. */
	check_run("int f(int n) { if (n) goto E; return 1; E: }\n"
	    "int main(void) { f(1); return 4; }\n", 4);

	/* A label with no statement outside a block is still an error. */
	check_errors("void f(int c) { if (c) L: }\n", FE_STD_C23, 1);
}

/* Checks the empty initializer of scalars. */
static void
test_empty_initializer_scalar(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* [C23] 6.7.11p11 and p12: an empty initializer gives a scalar zero.  The automatic objects are set to other values in each round, so a missing store shows. */
	check_run("int g = {};\n"
	    "double gd = {};\n"
	    "int *gp = {};\n"
	    "int main(void)\n"
	    "{\n"
	    "\tint i;\n"
	    "\tfor (i = 0; i < 3; i++) {\n"
	    "\t\tint x = {};\n"
	    "\t\tdouble d = {};\n"
	    "\t\tint *p = {};\n"
	    "\t\tif (x != 0) return 1;\n"
	    "\t\tif (d != 0.0) return 2;\n"
	    "\t\tif (p != 0) return 3;\n"
	    "\t\tx = 77;\n"
	    "\t\td = 3.5;\n"
	    "\t\tp = &x;\n"
	    "\t}\n"
	    "\tif (g != 0) return 4;\n"
	    "\tif (gd != 0.0) return 5;\n"
	    "\tif (gp != 0) return 6;\n"
	    "\treturn 0;\n"
	    "}\n", 0);

	/* No diagnostic in C23, even with -pedantic. */
	count_diagnostics("int x = {};\n", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* C17 with -pedantic gives one warning and no error. */
	count_diagnostics("int x = {};\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* -pedantic-errors makes it an error, and the message names the standard. */
	count_diagnostics("int x = {};\n", FE_STD_C17, TEST_PEDANTIC_ERRORS, &errors, &warnings);
	CHECK_U64(errors, 1);
	CHECK(diagnostics_have("int x = {};\n", FE_STD_C17, FE_TEST_PEDANTIC, "empty initializer is a C23 feature") != 0);

	/* Without -pedantic C17 says nothing. */
	count_diagnostics("int x = {};\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* A scalar takes no more than one expression or the empty initializer. */
	check_errors("int x = {{}};\n", FE_STD_C23, 1);
}

/* Checks the empty initializer of aggregates and unions. */
static void
test_empty_initializer_aggregate(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* [C23] 6.7.11p11: every member and every padding bit is zero; the objects are dirtied in each round to show a missing clear. */
	check_run_parts("struct S { int a; double b; char c[3]; };\n"
	    "union U { int i; char c[8]; };\n"
	    "static int arr[4] = {};\n"
	    "static struct S gs = {};\n"
	    "int main(void)\n"
	    "{\n"
	    "\tint round;\n"
	    "\tunsigned k;\n"
	    "\tfor (round = 0; round < 2; round++) {\n"
	    "\t\tstruct S s = {};\n"
	    "\t\tunion U u = {};\n"
	    "\t\tchar *p;\n",
	    "\t\tp = (char *)&s;\n"
	    "\t\tfor (k = 0; k < sizeof s; k++)\n"
	    "\t\t\tif (p[k] != 0) return 1;\n"
	    "\t\tp = (char *)&u;\n"
	    "\t\tfor (k = 0; k < sizeof u; k++)\n"
	    "\t\t\tif (p[k] != 0) return 2;\n"
	    "\t\tif (s.a != 0 || s.b != 0.0 || s.c[0] != 0 || s.c[1] != 0 || s.c[2] != 0) return 3;\n"
	    "\t\ts.a = 9;\n"
	    "\t\ts.b = 1.5;\n"
	    "\t\ts.c[0] = 1;\n"
	    "\t\ts.c[2] = 3;\n"
	    "\t\tu.c[7] = 7;\n"
	    "\t\tu.i = 5;\n"
	    "\t}\n"
	    "\tfor (k = 0; k < 4; k++)\n"
	    "\t\tif (arr[k] != 0) return 4;\n"
	    "\tif (gs.a != 0 || gs.b != 0.0) return 5;\n"
	    "\treturn 0;\n"
	    "}\n", 0);

	/* A nested aggregate and an array of aggregates take empty initializers too. */
	check_run("struct P { int a; int b; };\n"
	    "struct Q { struct P p; int v[3]; };\n"
	    "int main(void)\n"
	    "{\n"
	    "\tstruct Q q = { {} , {} };\n"
	    "\tstruct P ps[2] = {};\n"
	    "\treturn q.p.a + q.p.b + q.v[0] + q.v[1] + q.v[2] + ps[0].a + ps[1].b;\n"
	    "}\n", 0);

	/* C17 with -pedantic warns once for each list; C23 does not. */
	count_diagnostics("int a[2] = {};\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	count_diagnostics("int a[2] = {};\n", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* Every standard before C23 reports it under -pedantic, C90 in its own words. */
	count_diagnostics("int a[2] = {};\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(warnings, 1);
	count_diagnostics("int a[2] = {};\n", FE_STD_C11, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(warnings, 1);
	CHECK(diagnostics_have("int a[2] = {};\n", FE_STD_C99, FE_TEST_PEDANTIC, "empty initializer is a C23 feature") != 0);
	count_diagnostics("int a[2] = {};\n", FE_STD_C89, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(warnings, 1);
	CHECK(diagnostics_have("int a[2] = {};\n", FE_STD_C89, FE_TEST_PEDANTIC, "ISO C90 does not allow an empty initializer list") != 0);

	/* -pedantic-errors turns each of them into an error. */
	count_diagnostics("int a[2] = {};\n", FE_STD_C17, TEST_PEDANTIC_ERRORS, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int a[2] = {};\n", FE_STD_C89, TEST_PEDANTIC_ERRORS, &errors, &warnings);
	CHECK_U64(errors, 1);
}

/* Checks the empty initializer of a variable length array. */
static void
test_empty_initializer_vla(void)
{
	/* [C23] 6.7.11p4: a variable length array takes the empty initializer, and the whole array is zero.  Each round dirties the array that the next round allocates at the same place. */
	check_run("int f(int n) { int a[n] = {}; int s = 0; int i; for (i = 0; i < n; i++) s += a[i]; return s; }\n"
	    "int main(void)\n"
	    "{\n"
	    "\tint r;\n"
	    "\tint i;\n"
	    "\tint n;\n"
	    "\tint s;\n"
	    "\tn = 5;\n"
	    "\ts = 0;\n"
	    "\tfor (r = 0; r < 3; r++) {\n"
	    "\t\tint a[n] = {};\n"
	    "\t\tfor (i = 0; i < n; i++) {\n"
	    "\t\t\ts += a[i];\n"
	    "\t\t\ta[i] = 100;\n"
	    "\t\t}\n"
	    "\t}\n"
	    "\treturn s + f(5);\n"
	    "}\n", 0);

	/* The size is the whole array: wide elements and two dimensions are cleared to their last byte. */
	check_run("int main(void)\n"
	    "{\n"
	    "\tint r;\n"
	    "\tint i;\n"
	    "\tint n;\n"
	    "\tint s;\n"
	    "\tn = 3;\n"
	    "\ts = 0;\n"
	    "\tfor (r = 0; r < 2; r++) {\n"
	    "\t\tdouble d[n] = {};\n"
	    "\t\tlong m[n][2] = {};\n"
	    "\t\tfor (i = 0; i < n; i++) {\n"
	    "\t\t\tif (d[i] != 0.0) s += 1;\n"
	    "\t\t\tif (m[i][0] != 0 || m[i][1] != 0) s += 1;\n"
	    "\t\t\td[i] = 2.5;\n"
	    "\t\t\tm[i][0] = -1;\n"
	    "\t\t\tm[i][1] = -1;\n"
	    "\t\t}\n"
	    "\t}\n"
	    "\treturn s;\n"
	    "}\n", 0);

	/* The host runs the same arrays on a stack that holds 0x55 bytes where they are put: ints, bytes and a two-dimensional array of shorts. */
	run_host_vla("int dirty(int n)\n"
	    "{\n"
	    "\tint b[n];\n"
	    "\tint i;\n"
	    "\tfor (i = 0; i < n; i++) b[i] = 0x55555555;\n"
	    "\treturn b[n - 1];\n"
	    "}\n"
	    "int clean(int n)\n"
	    "{\n"
	    "\tint a[n] = {};\n"
	    "\tunsigned char c[n + 1] = {};\n"
	    "\tshort h[n][3] = {};\n"
	    "\tint s = 0;\n"
	    "\tint i;\n"
	    "\tfor (i = 0; i < n; i++) s += a[i] + h[i][0] + h[i][1] + h[i][2];\n"
	    "\tfor (i = 0; i <= n; i++) s += c[i];\n"
	    "\treturn s;\n"
	    "}\n");

	/* The clear is a loop of single-byte stores that counts below the size, so it stops at the last byte. */
	check_ir_has("int f(int n) { int a[n] = {}; return a[0]; }\n", "icmp.ult.i64");
	check_ir_has("int f(int n) { int a[n] = {}; return a[0]; }\n", "store.i8 [");

	/* Any other initializer of a variable length array is still an error. */
	check_errors("int f(int n) { int a[n] = {1}; return a[0]; }\n", FE_STD_C23, 1);
	check_errors("int f(int n) { int a[n] = {0, 0}; return a[0]; }\n", FE_STD_C23, 1);

	/* Before C23 the empty one is an error too. */
	check_errors("int f(int n) { int a[n] = {}; return a[0]; }\n", FE_STD_C17, 1);
}

/* Checks the empty initializer of compound literals. */
static void
test_compound_literal_empty(void)
{
	/* [C23] 6.7.11 applies to compound literals (6.5.3.6): the empty ones are zero. */
	check_run("int main(void)\n"
	    "{\n"
	    "\tint r;\n"
	    "\tint round;\n"
	    "\tint *p;\n"
	    "\tr = 0;\n"
	    "\tfor (round = 0; round < 2; round++) {\n"
	    "\t\tif ((int){} != 0) r |= 1;\n"
	    "\t\tif ((struct { int a, b; }){}.b != 0) r |= 2;\n"
	    "\t\tp = (int[3]){};\n"
	    "\t\tif (p[0] != 0 || p[1] != 0 || p[2] != 0) r |= 4;\n"
	    "\t\tp[0] = 9;\n"
	    "\t\tp[2] = 9;\n"
	    "\t}\n"
	    "\treturn r;\n"
	    "}\n", 0);

	/* An array of unknown size has nothing to take its length from (6.7.11p4). */
	check_errors("int a[] = {};\n", FE_STD_C23, 1);
	check_errors("void f(void) { int *p = (int[]){}; (void)p; }\n", FE_STD_C23, 1);
}

/* Checks a variadic function with no named parameter. */
static void
test_va_zero_named_abi(void)
{
	const char *source;
	unsigned index;
	int exit_status;
	int status;

	/* The function has no named parameter: it reads the count and then that many ints; sum(3, 1, 2, 3) is 6. */
	source = "int sum(...)\n"
	    "{\n"
	    "\t__builtin_va_list ap;\n"
	    "\tint n;\n"
	    "\tint s;\n"
	    "\ts = 0;\n"
	    "\t__builtin_va_start(ap);\n"
	    "\tn = __builtin_va_arg(ap, int);\n"
	    "\twhile (n-- > 0)\n"
	    "\t\ts += __builtin_va_arg(ap, int);\n"
	    "\t__builtin_va_end(ap);\n"
	    "\treturn s;\n"
	    "}\n"
	    "int main(void) { return sum(3, 1, 2, 3); }\n";

	/* The interpreter of each target: the list starts at the first argument. */
	for (index = 0; index < TARGET_COUNT; index++) {
		status = run_program(target_names[index], source, FE_STD_C23, &exit_status);
		CHECK_I64(status, 0);
		if (status == 0)
			CHECK_I64(exit_status, 6);
	}

	/* The code of all three targets is generated. */
	for (index = 0; index < TARGET_COUNT; index++)
		check_target_code(target_names[index], source);

	/* The code of x86_64 runs on the host: gp_offset starts at 0, and the six registers hold the arguments. */
	run_host_sum(source);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_empty_parens_prototype();
	test_ellipsis_only();
	test_va_start_second_ignored();
	test_kr_definition_removed();
	test_unnamed_parameters();
	test_label_before_declaration();
	test_label_at_end();
	test_empty_initializer_scalar();
	test_empty_initializer_aggregate();
	test_empty_initializer_vla();
	test_compound_literal_empty();
	test_va_zero_named_abi();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23_decl");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

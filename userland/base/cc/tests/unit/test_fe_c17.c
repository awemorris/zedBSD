/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C11 and C17 additions of the front end: _Alignas
 * and _Alignof (C17 6.7.5, 6.5.3.4), _Noreturn (6.7.4), generic
 * selection (6.5.1.1), the u8, u and U literals (6.4.4.4, 6.4.5), and the
 * diagnostics that change with the standard.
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

static int open_lexer(struct fe_test_unit *unit, const char *source, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static struct fe_token take(struct fe_test_unit *unit);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static void count_diagnostics(const char *source, enum fe_standard standard, unsigned flags, unsigned long *errors, unsigned long *warnings);
static int compile_standard(struct fe_test_unit *unit, const char *source, enum fe_standard standard);
static int run_program(const char *source, enum fe_standard standard, int *exit_status);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static void check_symbol_align(const char *source, const char *name, unsigned align);
static void check_alignof(const char *type_text, unsigned align);
static void check_string(const char *source, enum fe_char_kind kind, unsigned element_size, const unsigned char *bytes, size_t count);
static void check_run(const char *source, int expected);

/*
 * Opens source for reading tokens under standard: 0, or -1.
 */
static int
open_lexer(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, "x86_64", source);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	use_standard(unit, standard);

	/* Succeeded: the lexer is ready. */
	return 0;
}

/*
 * Opens source for a full parse under standard with the fe_test flags: 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the translation unit with the options of the flags. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Switches the unit to the standard. */
	use_standard(unit, standard);

	/* Succeeded: the unit is ready to be parsed. */
	return 0;
}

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
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else
		unit->pp_options.standard = PP_STD_C89;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Takes the current token as a copy and consumes it.
 */
static struct fe_token
take(
	struct fe_test_unit *unit)
{
	struct fe_token token;
	const struct fe_token *current;

	/* Copies the token out of the ring, which the next advance reuses. */
	current = fe_peek(&unit->ctx.lexer, 0);
	token = *current;
	fe_advance(&unit->ctx.lexer);

	/* Succeeded: the caller owns the copy. */
	return token;
}

/*
 * Parses source under standard and reports how many errors and warnings it gave.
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

	/* Opens the unit, parses it, and reads the counts the diagnostic sink kept. */
	status = open_unit(&unit, source, flags | FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	*errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	fe_test_close(&unit);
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
 * Translates source under standard into unit->module: 0, or -1.
 */
static int
compile_standard(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with code generation on, then translates it. */
	status = open_unit(unit, source, 0, standard);
	if (status != 0)
		return -1;

	status = fe_test_compile(unit);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* Succeeded: the module holds the unit; the caller closes it. */
	return 0;
}

/*
 * Compiles source under standard and runs main in the interpreter: 0, or -1
 * when the program does not translate or does not exit.
 */
static int
run_program(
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
	status = compile_standard(&unit, source, standard);
	if (status != 0)
		return -1;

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
 * Finds the module symbol called name of a translated unit, or NULL.
 */
static const struct ir_symbol *
find_symbol(
	const struct fe_test_unit *unit,
	const char *name)
{
	uint32_t index;

	index = ir_symbol_find(&unit->module, name);
	if (index == IR_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return ir_symbol_at(&unit->module, index);
}

/*
 * Checks that the object name of the C17 program source is emitted with this alignment.
 */
static void
check_symbol_align(
	const char *source,
	const char *name,
	unsigned align)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	status = compile_standard(&unit, source, FE_STD_C17);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The object is there with the alignment the specifiers gave. */
	symbol = find_symbol(&unit, name);
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->align, align);

	fe_test_close(&unit);
}

/*
 * Checks that _Alignof of the type is align: a static assertion that it is holds, and one that it is not fails.
 */
static void
check_alignof(
	const char *type_text,
	unsigned align)
{
	char source[256];

	/* The value is the one that was computed by hand. */
	sprintf(source, "_Static_assert(_Alignof(%s) == %uU, \"alignof\");\n", type_text, align);
	CHECK_U64(count_errors(source, FE_STD_C17), 0);

	/* Any other value is refused, so the assertion is really evaluated. */
	sprintf(source, "_Static_assert(_Alignof(%s) != %uU, \"alignof\");\n", type_text, align);
	CHECK_U64(count_errors(source, FE_STD_C17), 1);
}

/*
 * Checks that the first token of source (C17) is a string literal of this prefix with exactly these element bytes, terminating zero included, and no diagnostic.
 */
static void
check_string(
	const char *source,
	enum fe_char_kind kind,
	unsigned element_size,
	const unsigned char *bytes,
	size_t count)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	status = open_lexer(&unit, source, FE_STD_C17);
	if (status != 0)
		return;

	/* The literal has the prefix, the element size and the bytes. */
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.char_kind, kind);
	CHECK_I64(token.wide, kind == FE_CHAR_WIDE);
	CHECK_U64(token.element_size, element_size);
	CHECK_U64(token.element_count, count);
	if (token.element_count == count)
		CHECK_MEM(token.bytes, bytes, count * element_size);

	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/*
 * Checks that the C17 program source runs and exits with expected.
 */
static void
check_run(
	const char *source,
	int expected)
{
	int exit_status;
	int status;

	status = run_program(source, FE_STD_C17, &exit_status);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(exit_status, expected);
}

/*
 * Checks _Alignas.
 *
 * Values referenced: [C17] 6.7.5p3 (the constant is zero or a valid
 * alignment), p6 (_Alignas of a type name is _Alignas of its _Alignof), p7
 * (zero has no effect; the strictest specifier is the requirement) and the
 * x86_64 sizes and alignments of the basic types (int 4, double 8).
 */
static void
test_alignas(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* An object is aligned as asked; the type name form asks for the alignment of the type. */
	check_symbol_align("_Alignas(16) int a;\n", "a", 16);
	check_symbol_align("_Alignas(double) char c;\n", "c", 8);
	check_symbol_align("_Alignas(32) int a = 1;\n", "a", 32);

	/* Zero has no effect, so int keeps its 4. */
	check_symbol_align("_Alignas(0) int z;\n", "z", 4);

	/* The strictest of several specifiers counts, whatever their order. */
	check_symbol_align("_Alignas(4) _Alignas(8) int y;\n", "y", 8);
	check_symbol_align("_Alignas(8) _Alignas(4) int y;\n", "y", 8);

	/* A member asked to be aligned to 8 starts at the offset 8 and makes the struct 16 bytes of alignment 8. */
	status = compile_standard(&unit, "struct S { char c; _Alignas(8) int i; };\nstruct S s;\n_Static_assert(__builtin_offsetof(struct S, i) == 8, \"offset\");\n_Static_assert(sizeof(struct S) == 16, \"size\");\n_Static_assert(_Alignof(struct S) == 8, \"align\");\n", FE_STD_C17);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = find_symbol(&unit, "s");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 16);
			CHECK_U64(symbol->align, 8);
		}

		fe_test_close(&unit);
	}

	/* The assertions would fail with a wrong offset: a member of 4 only is at the offset 4. */
	CHECK_U64(count_errors("struct S { char c; int i; };\n_Static_assert(__builtin_offsetof(struct S, i) == 8, \"offset\");\n", FE_STD_C17), 1);

	/* An object of automatic storage keeps the alignment up to 16. */
	check_run("int main(void) { _Alignas(16) int x = 3; return (int)(((unsigned long)&x) % 16UL) + x; }\n", 3);

	/* A static object may ask for more. */
	check_symbol_align("_Alignas(64) static int t = 5;\nint use(void) { return t; }\n", "t", 64);

	/* The syntax-only reading declares the object without knowing the value. */
	status = open_unit(&unit, "_Alignas(4 + 4) int a;\n", FE_TEST_SYNTAX_ONLY, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(fe_scope_lookup(&unit.ctx, "a") != NULL);
		fe_test_close(&unit);
	}

	/* The specifier is an extension name in C99, where _Alignas is only an identifier. */
	CHECK(count_errors("_Alignas(8) int a;\n", FE_STD_C99) != 0);
}

/*
 * Checks the diagnostics of _Alignas.
 *
 * Values referenced: [C17] 6.7.5p2 (not with typedef or register, nor in a
 * declaration of a function or a bit-field), p3 (a valid alignment), p5 (not
 * less strict than the type needs).
 */
static void
test_alignas_errors(void)
{
	/* Not a power of two, and negative. */
	CHECK_U64(count_errors("_Alignas(3) int a;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("_Alignas(-1) int a;\n", FE_STD_C17), 1);

	/* A multiple of two that is not a power of two is not an alignment, whether the type needs it or not. */
	CHECK_U64(count_errors("_Alignas(24) int a;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("_Alignas(6) char a;\n", FE_STD_C17), 1);

	/* Less strict than the 4 an int needs, and than the 2 of a short. */
	CHECK_U64(count_errors("_Alignas(1) short b;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("_Alignas(1) int b;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("_Alignas(2) short b;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Alignas(2) double d;\n", FE_STD_C17), 1);

	/* Not in a typedef, a bit-field, a parameter, a function or a register object. */
	CHECK_U64(count_errors("typedef _Alignas(8) int T;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("struct S { _Alignas(8) int f : 3; };\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(_Alignas(8) int p);\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("_Alignas(8) void g(void);\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void h(void) { register _Alignas(8) int r; }\n", FE_STD_C17), 1);

	/* An object of automatic storage can be aligned up to 4096, itself or through its type; larger alignments and VLAs above 16 are refused. */
	CHECK_U64(count_errors("void h(void) { _Alignas(32) int x; _Alignas(4096) char y[8]; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("void k(void) { struct { _Alignas(32) char c; } s; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("struct A { _Alignas(32) char c; };\nvoid m(void) { struct A a; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("void v(int n) { _Alignas(32) int a[n]; }\n", FE_STD_C17), 1);

	/* The smallest alignment is valid, and a bit-field refuses even that. */
	CHECK_U64(count_errors("_Alignas(1) char c;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("struct S { _Alignas(1) int f : 3; };\n", FE_STD_C17), 1);

	/* A member too is checked against its type, and the alignment of its declaration applies to every declarator. */
	CHECK_U64(count_errors("struct S { _Alignas(1) int m; };\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("struct S { _Alignas(8) int a, b; };\n_Static_assert(__builtin_offsetof(struct S, b) == 8, \"second declarator\");\n", FE_STD_C17), 0);

	/* A compound literal of automatic storage is an object of automatic storage too, with its suffixes read once. */
	CHECK_U64(count_errors("struct A { _Alignas(32) char c; };\nvoid m(void) { char x; x = (struct A){ 0 }.c; x = 1; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("struct A { _Alignas(4096) char c; };\nvoid m(void) { struct A *p = &(struct A){ 0 }; (void)p; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("struct A { _Alignas(32) char c; };\nstruct A *p = &(struct A){ 0 };\n", FE_STD_C17), 0);

	/* Up to 4096 is accepted in a block, and any valid alignment outside one. */
	CHECK_U64(count_errors("void h(void) { _Alignas(16) int x; _Alignas(8) char c; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Alignas(32) static int t;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("void h(void) { static _Alignas(64) int t; }\n", FE_STD_C17), 0);

	/* The largest alignment that is accepted is 4096. */
	CHECK_U64(count_errors("_Alignas(4096) int big;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Alignas(8192) int big;\n", FE_STD_C17), 1);

	/* A constant that is not constant is refused once. */
	CHECK_U64(count_errors("int n;\n_Alignas(n) int a;\n", FE_STD_C17), 1);
}

/*
 * Checks _Alignof.
 *
 * Values referenced: [C17] 6.5.3.4p1 (a type name of a complete object type),
 * p3 (the alignment of an array is its element's) and the x86_64 alignments
 * (char 1, short 2, int 4, long 8, long long 8, float 4, double 8, long
 * double 16, pointer 8).
 */
static void
test_alignof(void)
{
	/* The alignments of the basic types of x86_64. */
	check_alignof("char", 1);
	check_alignof("short", 2);
	check_alignof("int", 4);
	check_alignof("long", 8);
	check_alignof("long long", 8);
	check_alignof("float", 4);
	check_alignof("double", 8);
	check_alignof("long double", 16);
	check_alignof("void *", 8);

	/* An array is aligned as its element; a struct as its strictest member. */
	check_alignof("int[10]", 4);
	check_alignof("struct { char c; double d; }", 8);

	/* A function type, void and an incomplete array have no alignment. */
	CHECK_U64(count_errors("unsigned long a = _Alignof(void);\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("unsigned long a = _Alignof(int());\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("unsigned long a = _Alignof(int[]);\n", FE_STD_C17), 1);

	/* The operand is a parenthesized type name, not an expression. */
	CHECK_U64(count_errors("int x;\nunsigned long a = _Alignof x;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("int x;\nunsigned long a = _Alignof(x);\n", FE_STD_C17), 1);

	/* The value is a constant of type size_t, usable as an array length. */
	CHECK_U64(count_errors("int a[_Alignof(double)];\n_Static_assert(sizeof(a) == 8 * sizeof(int), \"length\");\n_Static_assert(sizeof(_Alignof(char)) == 8, \"size_t\");\n", FE_STD_C17), 0);

	/* _Alignof is a keyword of C17 only. */
	CHECK(count_errors("unsigned long a = _Alignof(int);\n", FE_STD_C99) != 0);
}

/*
 * Checks _Noreturn.
 *
 * Values referenced: [C17] 6.7.4p2 (a function specifier is used only in the
 * declaration of an identifier for a function).
 */
static void
test_noreturn(void)
{
	struct fe_test_unit unit;
	struct fe_symbol *symbol;
	int status;

	/* The function is marked noreturn, and a plain one is not. */
	status = open_unit(&unit, "_Noreturn void die(void);\nvoid live(void);\n_Noreturn void both(void) { for (;;) { } }\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);

		symbol = fe_scope_lookup(&unit.ctx, "die");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		symbol = fe_scope_lookup(&unit.ctx, "live");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 0);

		symbol = fe_scope_lookup(&unit.ctx, "both");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		fe_test_close(&unit);
	}

	/* Not on an object, a typedef or a member. */
	CHECK_U64(count_errors("_Noreturn int x;\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("typedef _Noreturn void F(void);\n", FE_STD_C17), 1);

	/* A pointer to a function is an object, not a function. */
	CHECK_U64(count_errors("_Noreturn void (*fp)(void);\n", FE_STD_C17), 1);
}

/*
 * Checks generic selection.
 *
 * Values referenced: [C17] 6.5.1.1p2 to p4 (the controlling expression is
 * not evaluated and has the type after the lvalue, array and function
 * conversions, so its qualifiers are dropped; the result is the matching
 * association's expression, which is not evaluated unless chosen; the
 * selection has its type and lvalue-ness) and 6.4.4.4p10 (a character
 * constant has type int).
 */
static void
test_generic_selection(void)
{
	unsigned long errors;
	unsigned long warnings;
	int exit_status;
	int status;

	/* The matching type wins; default is the fallback. */
	check_run("int main(void) { return _Generic(1, int: 10, long: 20, default: 30); }\n", 10);
	check_run("int main(void) { return _Generic(1L, int: 10, long: 20); }\n", 20);
	check_run("int main(void) { return _Generic(1.5, int: 10, long: 20, default: 30); }\n", 30);
	check_run("int main(void) { return _Generic(1u, unsigned: 3, default: 4); }\n", 3);
	check_run("int main(void) { return _Generic(1.0f, default: 0, float: 5); }\n", 5);

	/* A character constant is an int. */
	check_run("int main(void) { return _Generic('a', char: 1, int: 2); }\n", 2);

	/* A qualified type is another type: const int does not match an int controlling expression. */
	check_run("int main(void) { return _Generic(1, const int: 2, default: 3); }\n", 3);

	/* The qualifiers of the controlling expression are dropped: a const int object selects int. */
	check_run("int main(void) { const int ci = 0; return _Generic(ci, int: 1, const int: 2); }\n", 1);

	/* An array is a pointer to its element, a function a pointer to the function. */
	check_run("int main(void) { char a[3]; return _Generic(a, char *: 1, default: 2); }\n", 1);
	check_run("int main(void) { return _Generic(main, int (*)(void): 1, default: 2); }\n", 1);
	check_run("int main(void) { return _Generic(\"text\", char *: 1, default: 2); }\n", 1);

	/* The associations that are not chosen, and the controlling expression, are not evaluated. */
	check_run("int main(void) { int x = 7; int r = _Generic(1, int: 3, default: x++); return r * 10 + x; }\n", 37);
	check_run("int main(void) { int x = 7; int r = _Generic(x++, int: 3, default: 4); return r * 10 + x; }\n", 37);

	/* The chosen expression is an lvalue when it is one, and the selection has its type. */
	check_run("int main(void) { int a = 1; int b = 2; _Generic(1, int: a, default: b) = 9; return a * 10 + b; }\n", 92);
	check_run("int main(void) { return sizeof(_Generic(1, int: (char)1, default: 2)); }\n", 1);
	check_run("int main(void) { return sizeof(_Generic(1, int: 'a', long: (char)1)); }\n", 4);

	/* A selection is a constant when its result is. */
	CHECK_U64(count_errors("int a[_Generic(1, int: 3, default: 4)];\n_Static_assert(sizeof(a) == 3 * sizeof(int), \"constant\");\n", FE_STD_C17), 0);

	/* Qualified types differ, so int and const int are two associations. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int: 1, const int: 2, default: 3); }\n", FE_STD_C17), 0);

	/* The keyword is accepted in C99 as an extension of the reserved spelling, without a diagnostic under -pedantic. */
	status = run_program("int main(void) { return _Generic(1, int: 4, default: 5); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 4);

	count_diagnostics("int a = _Generic(1, int: 1, default: 2);\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* In C90 _Generic is a name. */
	CHECK(count_errors("int a = _Generic(1, int: 1, default: 2);\n", FE_STD_C89) != 0);
}

/*
 * Checks the diagnostics of generic selection.
 *
 * Values referenced: [C17] 6.5.1.1p2 (one default at most; complete object
 * types; no two compatible types; exactly one compatible type when there is
 * no default).
 */
static void
test_generic_errors(void)
{
	/* The same type twice, in two spellings too. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int: 1, int: 2); }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int: 1, signed int: 2); }\n", FE_STD_C17), 1);

	/* Two defaults. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, default: 1, default: 2); }\n", FE_STD_C17), 1);

	/* No association matches and there is no default. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, long: 1); }\n", FE_STD_C17), 1);

	/* A type that is not a complete object type. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int[]: 1, default: 2); }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, void: 1, default: 2); }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int (void): 1, default: 2); }\n", FE_STD_C17), 1);

	/* After a mistake the rest of the selection is read over, up to its parenthesis, and no further: the last case is the missing comma, the missing semicolon before the brace, and the undeclared y. */
	CHECK_U64(count_errors("void f(int x) { x = _Generic(1, (int)x: 1); x = 2; }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(int x) { int a = _Generic(1, (int)x: 1); int b = 2; }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(int x) { int a = _Generic(1 x, int: 1); int b = 2; }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1; int b = y; }\n", FE_STD_C17), 2);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1 }\nint b = y;\n", FE_STD_C17), 3);

	/* A selection with no association, and a missing colon. */
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1); }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(void) { int a = _Generic(1, int 1); }\n", FE_STD_C17), 1);
}

/*
 * Checks the u8, u and U literals.
 *
 * Values referenced: [C17] 6.4.5p5 and p6 (a u8 literal is UTF-8 bytes; u is
 * char16_t elements in UTF-16, which holds a character above FFFF as a
 * surrogate pair; U is char32_t elements, one per character; a prefixed
 * literal joined to a plain one has the prefix), 6.4.4.4p10 and p11 (the
 * constants have the types char16_t and char32_t); RFC 2781 clause 2.1 (the
 * surrogates of U+1F600 are D83D and DE00, of U+10000 D800 and DC00, of
 * U+10FFFF DBFF and DFFF); char16_t is unsigned short and char32_t unsigned
 * int; the target is little endian.
 */
static void
test_utf_literals(void)
{
	static const unsigned char utf8_e_acute[] = { 0xC3, 0xA9, 0x00 };
	static const unsigned char utf16_emoji[] = { 0x3D, 0xD8, 0x00, 0xDE, 0x00, 0x00 };
	static const unsigned char utf16_e_acute[] = { 0xE9, 0x00, 0x00, 0x00 };
	static const unsigned char utf16_edges[] = { 0x00, 0xD8, 0x00, 0xDC, 0xFF, 0xDB, 0xFF, 0xDF, 0xFF, 0xFF, 0x00, 0x00 };
	static const unsigned char utf16_escape[] = { 0x34, 0x12, 0x00, 0x00 };
	static const unsigned char utf32_emoji[] = { 0x00, 0xF6, 0x01, 0x00, 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char utf32_e_acute[] = { 0xE9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char wide_a[] = { 0x61, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char joined_utf16[] = { 0x61, 0x00, 0x62, 0x00, 0x00, 0x00 };
	static const unsigned char joined_utf8[] = { 0x61, 0x62, 0x00 };
	static const unsigned char joined_utf32[] = { 0x61, 0x00, 0x00, 0x00, 0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

	/* A wide literal is the one that is marked wide. */
	check_string("L\"a\"", FE_CHAR_WIDE, 4, wide_a, 2);

	/* The three prefixes with a universal character name. */
	check_string("u8\"\\u00e9\"", FE_CHAR_UTF8, 1, utf8_e_acute, 3);
	check_string("u\"\\U0001F600\"", FE_CHAR_UTF16, 2, utf16_emoji, 3);
	check_string("U\"\\U0001F600a\"", FE_CHAR_UTF32, 4, utf32_emoji, 3);

	/* A UTF-8 string and a plain one keep the bytes of the source. */
	check_string("u8\"\xC3\xA9\"", FE_CHAR_UTF8, 1, utf8_e_acute, 3);
	check_string("\"\xC3\xA9\"", FE_CHAR_PLAIN, 1, utf8_e_acute, 3);

	/* A character written in the source as UTF-8 is one code point. */
	check_string("u\"\xC3\xA9\"", FE_CHAR_UTF16, 2, utf16_e_acute, 2);
	check_string("U\"\xC3\xA9\"", FE_CHAR_UTF32, 4, utf32_e_acute, 2);

	/* The surrogate pairs at the edges of the planes, then the last unit of the plane 0. */
	check_string("u\"\\U00010000\\U0010FFFF\\uFFFF\"", FE_CHAR_UTF16, 2, utf16_edges, 6);

	/* A character above FFFF written in the source is a surrogate pair too. */
	check_string("u\"\xF0\x9F\x98\x80\"", FE_CHAR_UTF16, 2, utf16_emoji, 3);

	/* An escape with a number is one element. */
	check_string("u\"\\x1234\"", FE_CHAR_UTF16, 2, utf16_escape, 2);

	/* Adjacent literals: a plain one takes the prefix of the others. */
	check_string("\"a\" u\"b\"", FE_CHAR_UTF16, 2, joined_utf16, 3);
	check_string("u\"a\" \"b\"", FE_CHAR_UTF16, 2, joined_utf16, 3);
	check_string("u8\"a\" \"b\"", FE_CHAR_UTF8, 1, joined_utf8, 3);
	check_string("\"a\" U\"b\"", FE_CHAR_UTF32, 4, joined_utf32, 3);

	/* The sizes and the types of the literals and the constants. */
	CHECK_U64(count_errors("_Static_assert(sizeof(u\"ab\") == 6, \"u\");\n_Static_assert(sizeof(U\"ab\") == 12, \"U\");\n_Static_assert(sizeof(u8\"ab\") == 3, \"u8\");\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Static_assert(_Generic(u\"a\", unsigned short *: 1, default: 0) == 1, \"u\");\n_Static_assert(_Generic(U\"a\", unsigned int *: 1, default: 0) == 1, \"U\");\n_Static_assert(_Generic(u8\"a\", char *: 1, default: 0) == 1, \"u8\");\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Static_assert(_Generic(u'a', unsigned short: 1, default: 0) == 1, \"u\");\n_Static_assert(_Generic(U'a', unsigned int: 1, default: 0) == 1, \"U\");\n_Static_assert(_Generic('a', int: 1, default: 0) == 1, \"plain\");\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("_Static_assert(u'a' == 0x61, \"u\");\n_Static_assert(U'\\U0001F600' == 0x1F600, \"U\");\n_Static_assert(u'\\u00e9' == 0xE9, \"u\");\n_Static_assert(U'\\xFFFFFFFF' == 0xFFFFFFFFU, \"U\");\n", FE_STD_C17), 0);

	/* The same program runs: the elements are what the arrays hold. */
	check_run("int main(void) { const unsigned short *p = u\"\\U0001F600\"; return p[0] == 0xD83D && p[1] == 0xDE00 && p[2] == 0 ? 7 : 1; }\n", 7);
	check_run("int main(void) { const unsigned int *p = U\"\\U0001F600a\"; return p[0] == 0x1F600U && p[1] == 0x61U && p[2] == 0 ? 8 : 1; }\n", 8);
	check_run("int main(void) { const char *p = u8\"\\u00e9\"; return (unsigned char)p[0] == 0xC3 && (unsigned char)p[1] == 0xA9 && p[2] == 0 ? 9 : 1; }\n", 9);
}

/*
 * Checks that the u8, u and U literals initialize arrays of their element type.
 *
 * Values referenced: [C17] 6.7.9p14 (an array of character type is
 * initialized by a character string literal or UTF-8 string literal) and p15
 * (an array with element type compatible with wchar_t, char16_t or char32_t
 * by a wide string literal with the matching prefix).
 */
static void
test_utf_array_initializers(void)
{
	/* The arrays take their length and their elements from the literals. */
	check_run("int main(void) { unsigned short a[] = u\"a\\U0001F600\"; return sizeof(a) == 8 && a[0] == 0x61 && a[1] == 0xD83D && a[2] == 0xDE00 && a[3] == 0 ? 5 : 1; }\n", 5);
	check_run("int main(void) { unsigned int a[] = U\"a\\U0001F600\"; return sizeof(a) == 12 && a[0] == 0x61U && a[1] == 0x1F600U && a[2] == 0 ? 6 : 1; }\n", 6);
	check_run("int main(void) { char a[] = u8\"\\u00e9\"; return sizeof(a) == 3 && (unsigned char)a[0] == 0xC3 && (unsigned char)a[1] == 0xA9 && a[2] == 0 ? 7 : 1; }\n", 7);
	check_run("unsigned short g[] = u\"ab\";\nunsigned int h[3] = U\"x\";\nint main(void) { return sizeof(g) == 6 && g[1] == 0x62 && h[0] == 0x78 && h[1] == 0 && h[2] == 0 ? 8 : 1; }\n", 8);

	/* The prefix has to match the element type. */
	CHECK_U64(count_errors("unsigned short x[] = U\"a\";\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("unsigned int x[] = u\"a\";\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("char x[] = u\"a\";\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("unsigned short x[] = \"a\";\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("unsigned short x[1] = u\"ab\";\n", FE_STD_C17), 1);
}

/*
 * Checks the diagnostics of the u8, u and U literals.
 *
 * Values referenced: [C17] 6.4.5p5 (the prefixes of adjacent literals), and
 * 6.4.4.4p11 (a constant of char16_t that needs two elements, or of several
 * characters, has an implementation-defined value: here the first element
 * with a warning, and an error for several characters).
 */
static void
test_utf_literal_errors(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	/* Different prefixes cannot be joined. */
	status = open_lexer(&unit, "u8\"a\" u\"b\"", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "u\"a\" L\"b\"", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "u\"a\" U\"b\"", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "u8\"a\" U\"b\"", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* A u or U constant of several characters. */
	status = open_lexer(&unit, "u'ab'", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "U'ab'", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* A character that needs a surrogate pair is a warning and the first surrogate. */
	status = open_lexer(&unit, "u'\\U0001F600'", FE_STD_C17);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_CHAR_CONST);
		CHECK_U64(token.int_value, 0xD83D);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_U64(unit.diag.warning_count, 1);
		fe_test_close(&unit);
	}

	/* Two elements that are not a surrogate pair are several characters. */
	status = open_lexer(&unit, "u'\\xD83D\\x61'", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "u'\\xD83D\\xE000'", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* The first surrogate of U+10000 is D800, the lowest of them. */
	status = open_lexer(&unit, "u'\\U00010000'", FE_STD_C17);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.int_value, 0xD800);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_U64(unit.diag.warning_count, 1);
		fe_test_close(&unit);
	}

	/* An escape that does not fit the element, and an empty constant. */
	status = open_lexer(&unit, "u\"\\x10000\"", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "u''", FE_STD_C17);
	if (status == 0) {
		take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* C90 still refuses a narrow and a wide literal joined, and the later standards accept it. */
	CHECK_U64(count_errors("const void *p = \"a\" L\"b\";\n", FE_STD_C89), 1);
	CHECK_U64(count_errors("const void *p = \"a\" L\"b\";\n", FE_STD_C17), 0);
}

/*
 * Checks the extension table of C17.
 *
 * Values referenced: [C17] 6.7.10 (_Static_assert) and 6.7.2.1 (an unnamed
 * structure member) are the language of C17 and no extension there, and
 * 6.9p1 (a translation unit has at least one external declaration) stays a
 * pedantic diagnostic.
 */
static void
test_c17_extension_table(void)
{
	struct fe_test_unit unit;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* Nothing C17 has is an extension under -pedantic. */
	count_diagnostics("_Static_assert(1, \"\");\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	count_diagnostics("struct S { struct { int a; }; int b; };\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	count_diagnostics("inline int f(void);\nlong long v;\n_Bool b;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* An empty translation unit is. */
	count_diagnostics("", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* C99 has the first two as extensions. */
	count_diagnostics("_Static_assert(1, \"\");\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* The messages name the standard. */
	status = open_unit(&unit, "", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_I64(fe_test_diag_contains(&unit, "ISO C17"), 1);
		fe_test_close(&unit);
	}
}

/*
 * Checks that C17 is translated.
 */
static void
test_c17_translate_gate(void)
{
	struct fe_test_unit unit;
	int status;

	/* The translation of a C17 unit is accepted and has no error. */
	status = compile_standard(&unit, "int main(void) { return 0; }\n", FE_STD_C17);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_I64(fe_test_diag_contains(&unit, "can be translated"), 0);
		CHECK(find_symbol(&unit, "main") != NULL);
		fe_test_close(&unit);
	}

	/* An error of the unit is still an error. */
	CHECK_U64(count_errors("int main(void) { return x; }\n", FE_STD_C17), 1);
}

/*
 * Checks a program that uses the features together.
 *
 * Values referenced: _Generic(1u, unsigned: 3, ...) is 3, _Alignof(double) is
 * 8 on x86_64, and u8"ab" is two bytes and the terminator.
 */
static void
test_c17_run(void)
{
	/* 3 + 8 + 3 is 14. */
	check_run("int f(void) { return _Generic(1u, unsigned: 3, default: 4) + _Alignof(double) + (int)sizeof(u8\"ab\"); }\nint main(void) { return f(); }\n", 14);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_alignas();
	test_alignas_errors();
	test_alignof();
	test_noreturn();
	test_generic_selection();
	test_generic_errors();
	test_utf_literals();
	test_utf_array_initializers();
	test_utf_literal_errors();
	test_c17_extension_table();
	test_c17_translate_gate();
	test_c17_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

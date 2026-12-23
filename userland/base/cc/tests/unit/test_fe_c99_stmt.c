/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 statements and function rules of the front end:
 * declarations mixed with statements (C99 6.8.2), the declaration in a for
 * statement (6.8.5), the predefined identifier __func__ (6.4.2.2) and the
 * inline definitions of C99 6.7.4.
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

static unsigned long count_errors(const char *source, enum fe_standard standard);
static unsigned long count_errors_with(const char *source, enum fe_standard standard, unsigned flags, unsigned long *warnings, const char *text, int *found);
static int run_program(const char *source, enum fe_standard standard, int *exit_status);
static int open_standard(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);

/*
 * Opens source for a translation under standard: 0, or -1.
 *
 * The test library opens every unit as C90, so the keyword table is made
 * again after the standard is set.
 */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with the flags. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor and the lexer follow the standard. */
	unit->options.standard = standard;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else
		unit->pp_options.standard = PP_STD_C89;

	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Reads source under standard with the checks on and no code generation and
 * counts the errors; the text, when not NULL, is searched in the diagnostics.
 */
static unsigned long
count_errors_with(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long *warnings,
	const char *text,
	int *found)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	errors = 0;
	if (warnings != NULL)
		*warnings = 0;

	if (found != NULL)
		*found = 0;

	/* Reads the whole unit. */
	status = open_standard(&unit, source, flags | FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	if (warnings != NULL)
		*warnings = unit.diag.warning_count;

	if (text != NULL && found != NULL)
		*found = fe_test_diag_contains(&unit, text);

	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Reads source under standard and counts the errors.
 */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	unsigned long errors;

	errors = count_errors_with(source, standard, 0, NULL, NULL, NULL);

	/* Succeeded: the number of errors. */
	return errors;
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
	status = open_standard(&unit, source, 0, standard);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	if (status != 0) {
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
 * Checks declarations mixed with statements.
 *
 * Values referenced: [C99] 6.8.2 (a block item is a declaration or a
 * statement, in any order), 6.2.1 (a name is visible from the end of its
 * declarator); [C23] 6.8.3p1 (a label is a block item, so a declaration may
 * follow it, which the earlier editions have as an extension).
 */
static void
test_mixed_declarations(void)
{
	unsigned long errors;
	int found;

	/* A declaration after a statement is read in C99 and in C17. */
	CHECK_U64(count_errors("int f(void) { int a = 1; a++; int b = a; return b; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int f(void) { int a = 1; a++; int b = a; return b; }\n", FE_STD_C17), 0);

	/* The name is visible only after its declaration: the use before it is undeclared. */
	errors = count_errors_with("int f(void) { int a = 1; b = a; int b = a; return b; }\n", FE_STD_C99, 0, NULL, "undeclared identifier 'b'", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A declaration after a label of a block is an extension; where one statement has to follow the label it stays an error. */
	CHECK_U64(count_errors("int f(void) { L: int x = 1; return x; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int f(void) { L: int x = 1; return x; }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("int f(int a) { if (a) L: int x = 1; return a; }\n", FE_STD_C89), 1);
	CHECK_U64(count_errors("int f(int a) { if (a) L: int x = 1; return a; }\n", FE_STD_C17), 1);

	/* In C90 it opens the declarations again, but a statement after the label closes them. */
	CHECK_U64(count_errors("int f(int a) { a++; L: int x = 1; int y = 2; return x + y; }\n", FE_STD_C89), 0);
	CHECK_U64(count_errors("int f(int a) { switch (a) { case 1: case 2: int x; x = a; return x; default: int y = 3; return y; } }\n", FE_STD_C89), 0);
	CHECK_U64(count_errors("int f(int a) { L: ; int x = 1; return x; }\n", FE_STD_C89), 1);
	CHECK_U64(count_errors("int f(int a) { L: int x = 1; a++; int y = 2; return x + y; }\n", FE_STD_C89), 1);

	/* A label may be the last item of a block. */
	CHECK_U64(count_errors("void f(int a) { if (a) goto L; a++; L: }\n", FE_STD_C89), 0);
	CHECK_U64(count_errors("void f(int a) { switch (a) { case 1: a++; default: } }\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("void f(int a) { if (a) L: }\n", FE_STD_C17), 1);

	/* A label before a statement is fine, and a declaration may follow it. */
	CHECK_U64(count_errors("int f(void) { L: ; int x = 1; return x; }\n", FE_STD_C99), 0);

	/* A label before a statement is read in every standard, with the statement after it. */
	CHECK_U64(count_errors("int f(void) { L: return 1; }\n", FE_STD_C89), 0);
	CHECK_U64(count_errors("int f(void) { L: return 1; }\n", FE_STD_C99), 0);

	/* C90 keeps its rule: a declaration after a statement is an error. */
	errors = count_errors_with("int f(void) { int a = 0; a++; int b = 1; return b; }\n", FE_STD_C89, 0, NULL, "after a statement", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
}

/*
 * Checks that mixed declarations run.
 *
 * Values referenced: [C99] 6.8.2 and 6.7.8 (an initializer is evaluated when
 * its declaration is reached).
 */
static void
test_mixed_declarations_run(void)
{
	int exit_status;
	int status;

	/* a = 1, then 2, b = 2. */
	status = run_program("int main(void) { int a = 1; a++; int b = a; return b; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 2);

	/* a = 1 + 2 = 3, b = 3 * 2 = 6 then 7, c = 3 + 7 = 10. */
	status = run_program("int main(void) { int a = 1; a += 2; int b = a * 2; b++; int c = a + b; return c; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 10);

	/* A label and case labels still label statements: r = 2 after the goto, then case 2 adds 40. */
	status = run_program("int main(void) { int r = 0; goto L; r = 1; L: r += 2; switch (r) { case 1: r = 5; break; case 2: r += 40; break; default: r = 0; } int z = r; return z; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 42);

	/* The operand of an assumption is not evaluated: n stays 7. */
	status = run_program("int main(void) { int n = 7; __attribute__((assume(n++))); __attribute__((assume((n += 5, 1)))); return n; }\n", FE_STD_C17, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 7);

	/* Declarations after case labels: r = 2 takes case 2, where y = 2 + 3 = 5 and z = 5 * 8 = 40. */
	status = run_program("int main(void) { int r = 2; switch (r) { case 1: int x = 9; return x; case 2: int y = r + 3; int z = y * 8; return z + r; default: } return 0; }\n", FE_STD_C89, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 42);

	/* A goto back to a label before a declaration sets the object again: x is 1 each time, and n counts to 3. */
	status = run_program("int main(void) { int n = 0; again: int x = 0; x++; n++; if (n < 3) goto again; return n * 10 + x; }\n", FE_STD_C17, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 31);

	/* A block inside the function: x = 12, y = 13, and x = 13 after the block. */
	status = run_program("int main(void) { int x = 4; { x = x * 3; int y = x + 1; x = y; } return x; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 13);
}

/*
 * Checks the scope of a declaration in a for statement.
 *
 * Values referenced: [C99] 6.8.5p5 (the loop is a block, and so is its body,
 * so the declaration is visible only through the statement), 6.2.1p4.
 */
static void
test_for_declaration_scope(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *loop;
	int exit_status;
	int status;

	/* The name ends with the statement. */
	CHECK_U64(count_errors("int f(void) { for (int i = 0; i < 3; i++) {} return i; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int f(void) { for (int i = 0; i < 3; i++) {} return i; }\n", FE_STD_C17), 1);

	/* The name hides an outer one inside the statement only. */
	CHECK_U64(count_errors("int f(void) { int i = 7; for (int i = 0; i < 3; i++) ; return i; }\n", FE_STD_C99), 0);
	status = run_program("int main(void) { int i = 7; for (int i = 0; i < 3; i++) ; return i; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 7);

	/* The condition, the step and the body see the name: 0 + 1 + 2. */
	status = run_program("int main(void) { int s = 0; for (int i = 0; i < 3; i++) s += i; return s; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 3);

	/* A block of the body may declare the name again: the loop runs for i = 0 and 1, adding 5 each time. */
	status = run_program("int main(void) { int r = 0; for (int i = 0; i < 2; i++) { int i = 5; r += i; } return r; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 10);

	/* The statement keeps its declaration and the objects it declared, in order. */
	status = open_standard(&unit, "int f(void) { for (int i = 0, j = 1; i < 1; i++) ; return 0; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 2) {
			loop = body->items[0];
			CHECK_U64(loop->kind, FE_S_FOR);
			CHECK(loop->init_decl != NULL);
			if (loop->init_decl != NULL)
				CHECK_U64(loop->init_decl->decl_count, 2);

			CHECK(loop->scope != NULL);
			if (loop->scope != NULL && loop->scope->count == 2) {
				CHECK_STR(loop->scope->symbols[0]->name, "i");
				CHECK_STR(loop->scope->symbols[1]->name, "j");
			} else {
				CHECK(0);
			}
		} else {
			CHECK(0);
		}

		fe_test_close(&unit);
	}

	/* Two loops one after the other may use the same name. */
	CHECK_U64(count_errors("int f(void) { int s = 0; for (int i = 0; i < 2; i++) s += i; for (int i = 5; i < 7; i++) s += i; return s; }\n", FE_STD_C99), 0);

	/* A declaration in a for statement is an error in C90. */
	CHECK_U64(count_errors("void f(void) { for (int i = 0; i < 3; i++) ; }\n", FE_STD_C89), 1);
}

/*
 * Checks what a for declaration may declare.
 *
 * Values referenced: [C99] 6.8.5p3 (the declaration part shall only declare
 * identifiers for objects having storage class auto or register).
 */
static void
test_for_declaration_storage_errors(void)
{
	static const struct {
		const char *source;
		unsigned long errors;
	} cases[] = {
		/* static, extern and typedef are refused, one error each. */
		{"void f(void) { for (static int i = 0; ;) ; }\n", 1},
		{"void f(void) { for (extern int i; ;) ; }\n", 1},
		{"void f(void) { for (typedef int T; ;) ; }\n", 1},
		/* auto and register, and no storage class, are the objects the rule allows. */
		{"void f(void) { for (register int i = 0; i < 1; i++) ; }\n", 0},
		{"void f(void) { for (auto int i = 0; i < 1; i++) ; }\n", 0},
		{"void f(void) { for (int i = 0, j = 1; i < j; i++) ; }\n", 0},
		{"void f(void) { for (int *p = 0, i = 1; i < 2; i++) ; }\n", 0},
		/* A declaration of a tag declares no object. */
		{"void f(void) { for (struct s { int a; }; ;) ; }\n", 1},
		{"void f(void) { for (struct s { int a; } v; ;) ; }\n", 1},
		/* A function and an enumeration constant are not objects. */
		{"void f(void) { for (int g(void); ;) ; }\n", 1},
		{"void f(void) { for (enum e { A } i = A; ;) ; }\n", 1},
		{"void f(void) { for (enum { A } i = A; ;) ; }\n", 1},
		{"void f(void) { for (int i = 0, g(void); ;) ; }\n", 1},
		{"void f(void) { for (static int i = 0, j = 1; ;) ; }\n", 1},
		/* A declaration that declares nothing is a warning of the declaration itself, as an empty clause. */
		{"void f(void) { for (int; ;) ; }\n", 0}
	};
	unsigned index;

	/* Each source is read as C99 and as C17. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		CHECK_U64(count_errors(cases[index].source, FE_STD_C99), cases[index].errors);
		CHECK_U64(count_errors(cases[index].source, FE_STD_C17), cases[index].errors);
	}
}

/*
 * Checks that for statements with declarations run.
 *
 * Values referenced: [C99] 6.8.5.3 (the declaration is evaluated once, the
 * condition before each pass and the step after each pass).
 */
static void
test_for_declaration_run(void)
{
	int exit_status;
	int status;

	/* 1*10 + 2*9 + 3*8 + 4*7 = 10 + 18 + 24 + 28 = 80. */
	status = run_program("int main(void) { int s = 0; for (int i = 1, j = 10; i <= 4; i++, j--) s += i * j; return s; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 80);

	/* continue skips i = 2 and break leaves at i = 5: 0 + 1 + 3 + 4 = 8. */
	status = run_program("int main(void) { int s = 0; for (int i = 0; i < 10; i++) { if (i == 2) continue; if (i == 5) break; s += i; } return s; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 8);

	/* The initializer may use an outer object: 3 + 2 + 1. */
	status = run_program("int main(void) { int n = 3; int s = 0; for (int i = n; i > 0; i--) s += i; return s; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 6);

	/* With no condition the loop ends by return at i = 4. */
	status = run_program("int main(void) { for (int i = 0; ; i++) { if (i == 4) return i; } }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 4);

	/* A declaration without an initializer is assigned in the step: 0 then 1 then 2. */
	status = run_program("int main(void) { int s = 0; for (int i; s < 3; s++) i = s; return s; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 3);
}

/*
 * Checks the type of __func__.
 *
 * Values referenced: [C99] 6.4.2.2p1 (as if static const char
 * __func__[] = "function-name"; were declared at the start of the body), so
 * the array has the length of the name and the terminating zero.
 */
static void
test_func_name_type(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *item;
	const struct fe_type *type;
	unsigned long errors;
	int found;
	int status;
	int exit_status;

	/* In foo the type is const char[4]: f, o, o and the zero. */
	status = open_standard(&unit, "void foo(void) { __func__; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "foo");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			item = body->items[0];
			CHECK(item->expr != NULL);
			type = NULL;
			if (item->expr != NULL)
				type = item->expr->type;

			CHECK(type != NULL);
			if (type != NULL) {
				CHECK_U64(type->kind, FE_TY_ARRAY);
				CHECK_U64(type->array_length, 4);
				CHECK_U64(type->base->kind, FE_TY_CHAR);
				CHECK_U64(type->base->quals, FE_QUAL_CONST);
				CHECK_I64(type->array_complete, 1);
				CHECK_I64(item->expr->is_lvalue, 1);
			}
		}

		fe_test_close(&unit);
	}

	/* A longer name: a_longer_name has 13 characters, so 14 elements. */
	status = open_standard(&unit, "void a_longer_name(void) { __func__; }\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "a_longer_name");
		if (body != NULL && body->item_count == 1 && body->items[0]->expr != NULL && body->items[0]->expr->type != NULL)
			CHECK_U64(body->items[0]->expr->type->array_length, 14);
		else
			CHECK(0);

		fe_test_close(&unit);
	}

	/* sizeof __func__ is the length: foo is 4 bytes with the zero. */
	status = run_program("int foo(void) { return sizeof __func__; } int main(void) { return foo(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 4);

	/* The name is not a keyword: outside a function it is an undeclared identifier. */
	errors = count_errors_with("int n = sizeof __func__;\n", FE_STD_C99, 0, NULL, "undeclared identifier '__func__'", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* In C90 there is no such name. */
	CHECK_U64(count_errors("void foo(void) { const char *p = __func__; }\n", FE_STD_C89), 1);
}

/*
 * Checks the object the module holds for __func__: the characters of foo and the zero, one byte each.
 *
 * Values referenced: [C99] 6.4.2.2p1.
 */
static void
test_func_name_data(void)
{
	static const unsigned char expected[] = {'f', 'o', 'o', 0};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	size_t count;
	size_t index;
	size_t found;
	int status;

	/* Compiles a function that uses __func__ twice. */
	status = open_standard(&unit, "int foo(void) { return __func__[0] + __func__[1]; }\n", 0, FE_STD_C99);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);

	/* The module holds exactly one string object, with the bytes of the name. */
	found = 0;
	count = unit.module.symbols.count;
	for (index = 0; index < count; index++) {
		symbol = ir_symbol_at(&unit.module, (uint32_t)index);
		if (symbol->string_literal == 0)
			continue;

		found++;
		CHECK_U64(symbol->size, 4);
		CHECK(symbol->data != NULL);
		if (symbol->data != NULL) {
			CHECK_U64(symbol->data->bytes.length, 4);
			if (symbol->data->bytes.length == 4)
				CHECK_MEM(symbol->data->bytes.data, expected, 4);
		}
	}

	CHECK_U64(found, 1);
	fe_test_close(&unit);
}

/*
 * Checks that __func__ holds the name of the function.
 *
 * Values referenced: [C99] 6.4.2.2p1.
 */
static void
test_func_name_run(void)
{
	int exit_status;
	int status;

	/* 'f' is 102, the second element is 0, and sizeof is 2: 104. */
	status = run_program("int f(void) { return __func__[0] + __func__[1] + (sizeof __func__); } int main(void) { return f(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 104);

	/* Two uses in one function name the same array. */
	status = run_program("int g(void) { return __func__ == __func__; } int main(void) { return g(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 1);

	/* The arrays of two functions are different objects. */
	status = run_program("const char *p(void) { return __func__; } const char *q(void) { return __func__; } int main(void) { return p() != q(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 1);

	/* A declaration of the name in an inner block hides the predefined one. */
	status = run_program("int main(void) { { int __func__ = 5; return __func__; } }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 5);

	/* The characters of main: m, a, i, n and the zero. */
	status = run_program("int main(void) { return (__func__[0] == 'm' && __func__[1] == 'a' && __func__[2] == 'i' && __func__[3] == 'n' && __func__[4] == 0) ? 7 : 1; }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 7);

	/* Counting the characters of hello gives 5, also from a nested block and as an argument. */
	status = run_program("int len(const char *s) { int n = 0; while (s[n]) n++; return n; } int hello(void) { { return len(__func__); } } int main(void) { return hello(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 5);
}

/*
 * Checks that an inline definition makes no external definition.
 *
 * Values referenced: [C99] 6.7.4p7 (an inline definition does not provide
 * an external definition; the call may use it or the external definition of
 * another unit, and the front end always calls the external one).
 */
static void
test_inline_definition_not_emitted(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;
	int found;
	unsigned long errors;

	/* The call refers to sq, and nothing defines it. */
	status = open_standard(&unit, "inline int sq(int x) { return x * x; } int use(void) { return sq(3); }\n", 0, FE_STD_C99);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = find_symbol(&unit, "sq");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->defined, 0);
			CHECK(symbol->func == NULL);
		}

		symbol = find_symbol(&unit, "use");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK(symbol->func != NULL);

		fe_test_close(&unit);
	}

	/* A function that only said inline and is not called has no symbol with a body either. */
	status = open_standard(&unit, "inline int sq(int x) { return x * x; } int other(void) { return 1; }\n", 0, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	/* C90 keeps its refusal of a non-static inline function. */
	errors = count_errors_with("inline int sq(int x) { return x * x; }\n", FE_STD_C89, FE_TEST_NO_CODEGEN, NULL, NULL, &found);
	CHECK_U64(errors, 0);
	status = open_standard(&unit, "inline int sq(int x) { return x * x; }\n", 0, FE_STD_C89);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, -1);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "non-static inline function 'sq' is not supported") != 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks the definitions that are external definitions although they say inline.
 *
 * Values referenced: [C99] 6.7.4p7 (a definition is an inline definition only
 * when every file-scope declaration of the function has inline and none has
 * extern; with any other declaration, or extern on the definition, it is an
 * external definition).
 */
static void
test_inline_external_definition(void)
{
	static const char *const sources[] = {
		/* A later declaration with extern. */
		"inline int sq(int x) { return x * x; } extern int sq(int);\n",
		/* A later declaration without inline. */
		"inline int sq(int x) { return x * x; } int sq(int);\n",
		/* An earlier declaration without inline. */
		"int sq(int); inline int sq(int x) { return x * x; }\n",
		/* extern on the definition itself. */
		"extern inline int sq(int x) { return x * x; }\n"
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned index;
	int status;
	int exit_status;

	/* Each of them defines sq in the module, as an ordinary external function. */
	for (index = 0; index < ZC_COUNTOF(sources); index++) {
		status = open_standard(&unit, sources[index], 0, FE_STD_C99);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = find_symbol(&unit, "sq");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->defined, 1);
			CHECK(symbol->func != NULL);
			CHECK_I64(symbol->discardable, 0);
		}

		fe_test_close(&unit);
	}

	/* The definition is the one that runs: 3 * 3. */
	status = run_program("inline int sq(int x) { return x * x; } extern int sq(int); int main(void) { return sq(3); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 9);
}

/*
 * Checks that static inline functions are as in C90.
 *
 * Values referenced: [C99] 6.7.4p7 applies to functions with external
 * linkage only; a static function is defined by its body.
 */
static void
test_inline_static_unchanged(void)
{
	static const enum fe_standard standards[] = {FE_STD_C89, FE_STD_C99};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned index;
	int status;
	int exit_status;

	for (index = 0; index < ZC_COUNTOF(standards); index++) {
		/* Not called: the function is not generated. */
		status = open_standard(&unit, "static inline int t(void) { return 1; } int other(void) { return 0; }\n", 0, standards[index]);
		if (status == 0) {
			status = fe_test_compile(&unit);
			CHECK_I64(status, 0);
			symbol = find_symbol(&unit, "t");
			if (symbol != NULL)
				CHECK(symbol->func == NULL);

			fe_test_close(&unit);
		}

		/* Called: it is generated, and the linker may drop it. */
		status = open_standard(&unit, "static inline int t(void) { return 1; } int use(void) { return t(); }\n", 0, standards[index]);
		if (status == 0) {
			status = fe_test_compile(&unit);
			CHECK_I64(status, 0);
			symbol = find_symbol(&unit, "t");
			CHECK(symbol != NULL);
			if (symbol != NULL) {
				CHECK(symbol->func != NULL);
				CHECK_I64(symbol->discardable, 1);
			}

			fe_test_close(&unit);
		}
	}

	/* And it runs. */
	status = run_program("static inline int t(void) { return 1; } int main(void) { return t(); }\n", FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 1);
}

/*
 * Checks what the body of an inline definition may not contain.
 *
 * Values referenced: [C99] 6.7.4p3 (an inline definition of a function with
 * external linkage shall not contain a definition of a modifiable object with
 * static storage duration, and shall not contain a reference to an
 * identifier with internal linkage).
 */
static void
test_inline_constraints(void)
{
	static const struct {
		const char *source;
		unsigned long errors;
	} cases[] = {
		/* A modifiable static object is refused; a const one is not. */
		{"inline int f(void) { static int c; return c; }\n", 1},
		{"inline int f(void) { static const int k = 1; return k; }\n", 0},
		{"inline int f(void) { static int a[2]; return a[0]; }\n", 1},
		{"inline int f(void) { static const int a[2] = {1, 2}; return a[0]; }\n", 0},
		/* An identifier with internal linkage may not be referenced, an object or a function. */
		{"static int g; inline int f(void) { return g; }\n", 1},
		{"static const int k = 1; inline int f(void) { return k; }\n", 1},
		{"static int h(void) { return 1; } inline int f(void) { return h(); }\n", 1},
		/* An identifier with external linkage may. */
		{"extern int e; int h(void); inline int f(void) { return e + h(); }\n", 0},
		/* Both mistakes are two errors. */
		{"static int g; inline int f(void) { static int c; return g + c; }\n", 2},
		/* A later declaration without inline or with extern makes the definition external, with no constraint. */
		{"static int g; inline int f(void) { return g; } extern int f(void);\n", 0},
		{"inline int f(void) { static int c; return c; } extern int f(void);\n", 0},
		{"inline int f(void) { static int c; return c; } int f(void);\n", 0},
		/* A static function or a function that is not inline has no constraint. */
		{"static inline int f(void) { static int c; return c++; }\n", 0},
		{"int f(void) { static int c; return c; }\n", 0},
		{"static int g; int f(void) { return g; }\n", 0}
	};
	unsigned index;
	unsigned long errors;
	int found;

	/* Each source is read as C99 and as C17. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		CHECK_U64(count_errors(cases[index].source, FE_STD_C99), cases[index].errors);
		CHECK_U64(count_errors(cases[index].source, FE_STD_C17), cases[index].errors);
	}

	/* The message names the rule. */
	errors = count_errors_with("inline int f(void) { static int c; return c; }\n", FE_STD_C99, 0, NULL, "static storage duration", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("static int g; inline int f(void) { return g; }\n", FE_STD_C99, 0, NULL, "internal linkage", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* The errors are at the definition of the object and at the reference. */
	errors = count_errors_with("inline int f(void) { static int c; return c; }\n", FE_STD_C99, 0, NULL, "1:33: error: an inline definition", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("static int g; inline int f(void) { return g; }\n", FE_STD_C99, 0, NULL, "1:43: error: an inline definition", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* C90 reads the same bodies without these rules. */
	CHECK_U64(count_errors("inline int f(void) { static int c; return c; }\n", FE_STD_C89), 0);
}

/*
 * Checks that an inline definition is not an extension in C99 and C17.
 *
 * Values referenced: [C99] 6.7.4 (inline is a function specifier).
 */
static void
test_inline_definition_not_extension(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* With -pedantic a definition with inline is the language in C99 and C17: no warning. */
	errors = count_errors_with("inline int f(void) { return 0; }\n", FE_STD_C99, FE_TEST_PEDANTIC, &warnings, NULL, NULL);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	errors = count_errors_with("inline int f(void) { return 0; }\n", FE_STD_C17, FE_TEST_PEDANTIC, &warnings, NULL, NULL);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
}

/*
 * Checks the return statement and main.
 *
 * Values referenced: [C99] 6.8.6.4p1 (a return statement without an
 * expression shall only appear in a function whose return type is void),
 * 6.7.4p4 (the inline specifier shall not appear in a declaration of main in
 * a hosted environment).
 */
static void
test_return_and_main_constraints(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* A return without a value in a function that returns int. */
	CHECK_U64(count_errors("int f(void) { return; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int f(void) { return; }\n", FE_STD_C17), 1);

	/* A function that returns void may. */
	CHECK_U64(count_errors("void f(void) { return; }\n", FE_STD_C99), 0);

	/* C90 only warns, under -Wall. */
	errors = count_errors_with("int f(void) { return; }\n", FE_STD_C89, FE_TEST_WALL, &warnings, NULL, NULL);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* main may not be inline. */
	CHECK_U64(count_errors("inline int main(void) { return 0; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int main(void); inline int main(void);\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("int main(void) { return 0; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("inline int main(void) { return 0; }\n", FE_STD_C89), 0);

	/* Only in a hosted environment: a freestanding one gives main no special meaning. */
	CHECK_U64(count_errors_with("inline int main(void) { return 0; }\n", FE_STD_C99, FE_TEST_FREESTANDING, NULL, NULL, NULL), 0);
	CHECK_U64(count_errors_with("int main(void); inline int main(void);\n", FE_STD_C23, FE_TEST_FREESTANDING, NULL, NULL, NULL), 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_mixed_declarations();
	test_mixed_declarations_run();
	test_for_declaration_scope();
	test_for_declaration_storage_errors();
	test_for_declaration_run();
	test_func_name_type();
	test_func_name_data();
	test_func_name_run();
	test_inline_definition_not_emitted();
	test_inline_external_definition();
	test_inline_static_unchanged();
	test_inline_constraints();
	test_inline_definition_not_extension();
	test_return_and_main_constraints();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c99_stmt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

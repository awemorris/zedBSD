/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the variable length array declarations of the front end:
 * the declarators (C99 6.7.5.2, 6.7.5.3), their constraints, the sizeof of
 * a variable length array (6.5.3.4) and the jumps into their scope
 * (6.8.4.2, 6.8.6.1).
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

static int open_standard(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static unsigned long count_errors_text(const char *source, enum fe_standard standard, const char *text, int *found);
static const struct fe_symbol *find_local(const struct fe_stmt *block, const char *name);
static const struct fe_stmt *find_item(const struct fe_stmt *block, enum fe_stmt_kind kind, unsigned nth);
static const struct fe_stmt *find_label(const struct fe_stmt *stmt, const char *name);
static const struct fe_stmt *find_goto(const struct fe_stmt *stmt, const char *name, unsigned nth);
static const struct fe_stmt *find_goto_counted(const struct fe_stmt *stmt, const char *name, unsigned nth, unsigned *seen);
static unsigned long count_warnings(const char *source, enum fe_standard standard);
static unsigned scope_depth(const struct fe_vla_scope *scope);
static const struct fe_expr *last_expression(const struct fe_stmt *body);

/*
 * Opens source for a translation under standard: 0, or -1.
 *
 * The test library opens every unit as C90, so the lexer is made again
 * after the standard is set.
 */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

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
 * Reads source under standard with the checks on and no code generation and counts the errors; text is searched in the diagnostics.
 */
static unsigned long
count_errors_text(
	const char *source,
	enum fe_standard standard,
	const char *text,
	int *found)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	if (found != NULL)
		*found = 0;

	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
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

	errors = count_errors_text(source, standard, NULL, NULL);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Reads source under standard and counts the warnings.
 */
static unsigned long
count_warnings(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	unsigned long warnings;
	int status;

	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	warnings = unit.diag.warning_count;
	fe_test_close(&unit);

	/* Succeeded: the number of warnings. */
	return warnings;
}

/*
 * Finds the object or typedef called name among the symbols a block declared, or NULL.
 */
static const struct fe_symbol *
find_local(
	const struct fe_stmt *block,
	const char *name)
{
	unsigned index;

	if (block == NULL || block->scope == NULL)
		return NULL;

	/* Looks at the symbols in the order they were declared. */
	for (index = 0; index < block->scope->count; index++) {
		if (strcmp(block->scope->symbols[index]->name, name) == 0)
			return block->scope->symbols[index];
	}

	return NULL;
}

/*
 * Finds the nth (from 0) item of kind among the direct items of a block, or NULL.
 */
static const struct fe_stmt *
find_item(
	const struct fe_stmt *block,
	enum fe_stmt_kind kind,
	unsigned nth)
{
	unsigned index;

	/* Looks at the items in the order they were written. */
	for (index = 0; index < block->item_count; index++) {
		if (block->items[index]->kind != kind)
			continue;

		if (nth == 0)
			return block->items[index];

		nth--;
	}

	return NULL;
}

/*
 * Finds the label statement called name anywhere under stmt, or NULL.
 */
static const struct fe_stmt *
find_label(
	const struct fe_stmt *stmt,
	const char *name)
{
	const struct fe_stmt *found;
	unsigned index;

	if (stmt == NULL)
		return NULL;

	if (stmt->kind == FE_S_LABEL && strcmp(stmt->label->name, name) == 0)
		return stmt;

	/* Looks inside the statements of a block. */
	for (index = 0; index < stmt->item_count; index++) {
		found = find_label(stmt->items[index], name);
		if (found != NULL)
			return found;
	}

	found = find_label(stmt->body, name);
	if (found != NULL)
		return found;

	found = find_label(stmt->else_body, name);
	return found;
}

/*
 * Counts the gotos to the label called name in source order under stmt and returns the nth (from 0), or NULL; *seen counts the ones passed.
 */
static const struct fe_stmt *
find_goto_counted(
	const struct fe_stmt *stmt,
	const char *name,
	unsigned nth,
	unsigned *seen)
{
	const struct fe_stmt *found;
	unsigned index;

	if (stmt == NULL)
		return NULL;

	if (stmt->kind == FE_S_GOTO && strcmp(stmt->label->name, name) == 0) {
		if (*seen == nth)
			return stmt;

		(*seen)++;
	}

	/* Looks inside the statements of a block, in source order. */
	for (index = 0; index < stmt->item_count; index++) {
		found = find_goto_counted(stmt->items[index], name, nth, seen);
		if (found != NULL)
			return found;
	}

	found = find_goto_counted(stmt->body, name, nth, seen);
	if (found != NULL)
		return found;

	found = find_goto_counted(stmt->else_body, name, nth, seen);
	return found;
}

/*
 * Finds the nth (from 0, in source order) goto to the label called name under stmt, or NULL.
 */
static const struct fe_stmt *
find_goto(
	const struct fe_stmt *stmt,
	const char *name,
	unsigned nth)
{
	const struct fe_stmt *found;
	unsigned seen;

	seen = 0;
	found = find_goto_counted(stmt, name, nth, &seen);
	return found;
}

/*
 * The depth of a scope of variable length arrays: 0 for none.
 */
static unsigned
scope_depth(
	const struct fe_vla_scope *scope)
{
	if (scope == NULL)
		return 0;

	return scope->depth;
}

/*
 * The expression of the last statement of a function body.
 */
static const struct fe_expr *
last_expression(
	const struct fe_stmt *body)
{
	const struct fe_stmt *last;

	last = body->items[body->item_count - 1];
	if (last->kind != FE_S_EXPR)
		return NULL;

	return last->expr;
}

/*
 * Checks the declarators of variable length arrays.
 *
 * Values referenced: [C99] 6.7.5.2p3 and p4 (an array whose size is not an
 * integer constant expression is a variable length array; so is an array of
 * variable length elements, whatever its own size), 6.7.5.2p5.
 */
static void
test_vla_declarator(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_symbol *a;
	const struct fe_symbol *b;
	const struct fe_symbol *c;
	const struct fe_symbol *d;
	struct zc_buf text;
	int status;

	/* a is a variable length array of int whose size is n; b is a variable length array of fixed double[3]. */
	status = open_standard(&unit, "void f(int n) { int a[n]; double b[n][3]; int c[3][n]; int d[3][4]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body == NULL) {
		fe_test_close(&unit);
		return;
	}

	a = find_local(body, "a");
	b = find_local(body, "b");
	c = find_local(body, "c");
	d = find_local(body, "d");
	CHECK(a != NULL && b != NULL && c != NULL && d != NULL);
	if (a == NULL || b == NULL || c == NULL || d == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* a: variable length, complete, the size expression is the identifier n. */
	CHECK_I64(a->type->kind, FE_TY_ARRAY);
	CHECK_I64(a->type->is_vla, 1);
	CHECK_I64(a->type->array_complete, 1);
	CHECK_U64(a->type->array_length, 0);
	CHECK(a->type->vla_length != NULL);
	if (a->type->vla_length != NULL) {
		CHECK_I64(a->type->vla_length->kind, FE_E_IDENT);
		CHECK_STR(a->type->vla_length->name, "n");
	}

	CHECK_I64(a->type->base->kind, FE_TY_INT);
	zc_buf_init(&text);
	fe_type_print(a->type, &text);
	CHECK_STR((const char *)text.data, "array[*] of int");
	zc_buf_free(&text);

	/* b: the outer array is variable, the element array of three doubles is fixed. */
	CHECK_I64(b->type->is_vla, 1);
	CHECK_I64(b->type->base->kind, FE_TY_ARRAY);
	CHECK_I64(b->type->base->is_vla, 0);
	CHECK_U64(b->type->base->array_length, 3);
	CHECK_I64(b->type->base->base->kind, FE_TY_DOUBLE);

	/* c: three arrays of n ints is variable too, since the element has no constant size. */
	CHECK_I64(c->type->is_vla, 1);
	CHECK_I64(c->type->base->is_vla, 1);
	CHECK(c->type->vla_length != NULL);
	if (c->type->vla_length != NULL)
		CHECK_I64(c->type->vla_length->kind, FE_E_INT);

	/* d: a fixed size and a fixed element stay an ordinary array. */
	CHECK_I64(d->type->is_vla, 0);
	CHECK_U64(d->type->array_length, 3);
	CHECK_I64(d->type->base->is_vla, 0);

	/* The block holds a variable length array, which the code generator saves the stack for. */
	CHECK_I64(body->has_vla, 1);

	/* Two declarations never share a node. */
	CHECK(a->type != b->type);
	fe_test_close(&unit);

	/* The C17 translation reads the same declaration. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; double b[n][3]; }\n", FE_STD_C17), 0);

	/* A length that is a constant folded from constants is fixed; a const object is not a constant (6.6p6). */
	status = open_standard(&unit, "void f(void) { int a[2 * 3]; const int k = 3; int b[k]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	a = find_local(body, "a");
	b = find_local(body, "b");
	CHECK(a != NULL && b != NULL);
	if (a != NULL && b != NULL) {
		CHECK_I64(a->type->is_vla, 0);
		CHECK_U64(a->type->array_length, 6);
		CHECK_I64(b->type->is_vla, 1);
	}

	fe_test_close(&unit);

	/* A size that is not an integer is an error, and a negative constant size stays an error; zero is accepted as an extension. */
	CHECK_U64(count_errors("void f(double d) { int a[d]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int *p) { int a[p]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { int a[-1]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { int a[0]; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void f(int n) { int a[0][n]; }\n", FE_STD_C99), 0);

	/* C90 does not have the declarator: its constant-only rule is the same as before. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; }\n", FE_STD_C89), 1);
}

/*
 * Checks the * form of the size in a function declaration.
 *
 * Values referenced: [C99] 6.7.5.2p4 and footnote 124 (the size * is only
 * for declarations with function prototype scope), 6.7.5.3p12 ([*] belongs to
 * a function declarator that is not part of a definition).
 */
static void
test_vla_prototype_star(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	int found;
	int status;

	/* A declaration may say [*], in both standards. */
	CHECK_U64(count_errors("void g(int n, int a[*]);\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void g(int n, int a[*]);\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("void g(int a[*][*]);\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void g(int a[*][3]);\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void g(int (*cb)(int a[*]));\n", FE_STD_C99), 0);

	/* The array parameter is the pointer to its element. */
	status = open_standard(&unit, "void g(int n, int a[*]);\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		symbol = fe_scope_lookup(&unit.ctx, "g");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->type->func->param_count, 2);
			CHECK_I64(symbol->type->func->params[1].type->kind, FE_TY_POINTER);
			CHECK_I64(symbol->type->func->params[1].type->base->kind, FE_TY_INT);
		}

		fe_test_close(&unit);
	}

	/* A definition has to give the size. */
	found = 0;
	CHECK_U64(count_errors_text("void g(int n, int a[*]) {}\n", FE_STD_C99, "'[*]' is not allowed in the parameters of a function definition", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("void g(int n, int a[*][*]) {}\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void g(int n, int a[n]) {}\n", FE_STD_C99), 0);

	/* A declaration inside a block is not a prototype. */
	found = 0;
	CHECK_U64(count_errors_text("void f(void) { int x[*]; }\n", FE_STD_C99, "'[*]' is only allowed", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("int x[*];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(void) { int (*p)[*]; }\n", FE_STD_C99), 1);

	/* [*p] is the expression *p, not the star. */
	CHECK_U64(count_errors("void f(int *p) { int x[*p]; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void g(int *p, int a[*p]);\n", FE_STD_C99), 0);

	/* The star is not an array size with static, and it is a form only of the later standards. */
	found = 0;
	CHECK_U64(count_errors_text("void g(int a[static *]);\n", FE_STD_C99, "needs a size, not '*'", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("void g(int a[*]);\n", FE_STD_C89), 1);

	/* An element of unspecified size is a variable length array without a size expression, which the pointer parameter points to. */
	status = open_standard(&unit, "void g(int a[2][*]);\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = fe_scope_lookup(&unit.ctx, "g");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->type->func->params[0].type->kind, FE_TY_POINTER);
			CHECK_I64(symbol->type->func->params[0].type->base->kind, FE_TY_ARRAY);
			CHECK_I64(symbol->type->func->params[0].type->base->is_vla, 1);
			CHECK(symbol->type->func->params[0].type->base->vla_length == NULL);
		}

		fe_test_close(&unit);
	}

	/* A star inside parentheses is still the parameter's, and a definition may not have it. */
	CHECK_U64(count_errors("void g(int (a[*]));\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void g(int (a[*])) {}\n", FE_STD_C99), 1);

	/* A definition with two of them reports the first one's place (line 1). */
	status = open_standard(&unit, "void g(int a[*],\n int b[*]) {}\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK_I64(fe_test_diag_contains(&unit, ":1:"), 1);
		CHECK_I64(fe_test_diag_contains(&unit, ":2:"), 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks static and the qualifiers inside the brackets of a parameter.
 *
 * Values referenced: [C99] 6.7.5.2p1 (they appear only in a parameter's
 * outermost array derivation), 6.7.5.3p7 (the parameter is a qualified
 * pointer; static says how many elements the argument gives access to).
 */
static void
test_param_array_static_and_qualifiers(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct fe_param *params;
	int status;

	status = open_standard(&unit, "void h(int a[static 3], int b[const 4], int c[static const restrict 5], int d[3], int e[restrict]);\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	symbol = fe_scope_lookup(&unit.ctx, "h");
	CHECK(symbol != NULL);
	if (symbol == NULL) {
		fe_test_close(&unit);
		return;
	}

	CHECK_U64(symbol->type->func->param_count, 5);
	params = symbol->type->func->params;

	/* a is int *, with static and 3 elements promised. */
	CHECK_I64(params[0].type->kind, FE_TY_POINTER);
	CHECK_U64(params[0].type->quals, 0);
	CHECK_I64(params[0].type->param_array_static, 1);
	CHECK_U64(params[0].type->param_array_quals, 0);
	CHECK_I64(params[0].type->base->kind, FE_TY_INT);

	/* b is int *const. */
	CHECK_I64(params[1].type->kind, FE_TY_POINTER);
	CHECK_U64(params[1].type->quals, FE_QUAL_CONST);
	CHECK_U64(params[1].type->param_array_quals, FE_QUAL_CONST);
	CHECK_I64(params[1].type->param_array_static, 0);

	/* c is int *const restrict with static. */
	CHECK_I64(params[2].type->kind, FE_TY_POINTER);
	CHECK_U64(params[2].type->quals, FE_QUAL_CONST | FE_QUAL_RESTRICT);
	CHECK_U64(params[2].type->param_array_quals, FE_QUAL_CONST | FE_QUAL_RESTRICT);
	CHECK_I64(params[2].type->param_array_static, 1);

	/* d wrote nothing in its brackets and e only restrict. */
	CHECK_U64(params[3].type->quals, 0);
	CHECK_I64(params[3].type->param_array_static, 0);
	CHECK_U64(params[3].type->param_array_quals, 0);
	CHECK_U64(params[4].type->quals, FE_QUAL_RESTRICT);
	CHECK_I64(params[4].type->param_array_static, 0);

	/* The adjusted pointer types print as such. */
	CHECK_STR(fe_test_type_of(&unit, "h"), "function(pointer to int, const pointer to int, const restrict pointer to int, pointer to int, restrict pointer to int) returning void");
	fe_test_close(&unit);

	/* volatile is a qualifier of the pointer too, alone and with the others. */
	status = open_standard(&unit, "void w(int a[volatile 2], int b[const volatile 3]);\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = fe_scope_lookup(&unit.ctx, "w");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->type->func->params[0].type->quals, FE_QUAL_VOLATILE);
			CHECK_U64(symbol->type->func->params[1].type->quals, FE_QUAL_CONST | FE_QUAL_VOLATILE);
		}

		fe_test_close(&unit);
	}

	/* _Atomic is one too in C17. */
	status = open_standard(&unit, "void w(int a[_Atomic 2]);\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = fe_scope_lookup(&unit.ctx, "w");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->type->func->params[0].type->quals, FE_QUAL_ATOMIC);

		fe_test_close(&unit);
	}

	/* An array of pointers as a parameter is still an array in its outermost derivation. */
	status = open_standard(&unit, "void t(int *a[static 3]);\nvoid v(int (a)[const 2]);\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = fe_scope_lookup(&unit.ctx, "t");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->type->func->params[0].type->kind, FE_TY_POINTER);
			CHECK_I64(symbol->type->func->params[0].type->param_array_static, 1);
			CHECK_I64(symbol->type->func->params[0].type->base->kind, FE_TY_POINTER);
		}

		symbol = fe_scope_lookup(&unit.ctx, "v");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->type->func->params[0].type->quals, FE_QUAL_CONST);

		fe_test_close(&unit);
	}

	/* The same in a definition, and in C17. */
	CHECK_U64(count_errors("void d(int a[static 3]) { a[0] = 1; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void h(int a[static 3], int b[const 4]);\n", FE_STD_C17), 0);

	/* Only the outermost array of a parameter may say them. */
	CHECK_U64(count_errors("void k(int a[2][static 3]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int a[2][const 3]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int (*a)[static 3]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int a[static 2][static 3]);\n", FE_STD_C99), 1);

	/* A declarator inside parentheses is read like the rest. */
	CHECK_U64(count_errors("void k(int (a[2][static 3]));\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int (a[static 3])[2]);\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void k(int (a[static 3])[static 2]);\n", FE_STD_C99), 1);

	/* A declaration that is not a parameter may not. */
	CHECK_U64(count_errors("void f(void) { int m[static 3]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(void) { int m[const 3]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int m[static 3];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("typedef int T[const 3];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("struct s { int a[static 3]; };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(void) { int x = sizeof(int[static 3]); }\n", FE_STD_C99), 1);

	/* static is written once and needs a size. */
	CHECK_U64(count_errors("void k(int a[static static 3]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int a[static]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void k(int a[static const]);\n", FE_STD_C99), 1);

	/* A size may be a variable in a parameter with static. */
	CHECK_U64(count_errors("void k(int n, int a[static n]);\n", FE_STD_C99), 0);
}

/*
 * Checks the constraints on identifiers of variably modified type.
 *
 * Values referenced: [C99] 6.7.5.2p2 (an ordinary identifier of variably
 * modified type has block scope and no linkage, or prototype scope; an
 * object of static storage duration is not a variable length array) and
 * 6.7.5.2 EXAMPLE 4 (each declaration there, valid or invalid).
 */
static void
test_vla_constraints(void)
{
	/* File scope is refused for the array, the pointer and the typedef. */
	CHECK_U64(count_errors("int n;\nint a[n];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nint A[n];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nextern int (*p2)[n];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nstatic int (*p2)[n];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\ntypedef int T[n];\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nint B[100];\n", FE_STD_C99), 0);

	/* A prototype may use a variable length array, and a definition adjusts it to a pointer. */
	CHECK_U64(count_errors("extern int n;\nvoid fvla(int m, int C[m][m]);\nvoid fvla(int m, int C[m][m]) { }\n", FE_STD_C99), 0);

	/* The array of a block with static or extern storage is refused. */
	CHECK_U64(count_errors("void f(int n) { static int a[n]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { extern int a[n]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { static int a[3][n]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { extern int (*r)[n]; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { typedef int T[n]; static T x; }\n", FE_STD_C99), 1);

	/* A pointer to a variable length array may be automatic or static (EXAMPLE 4). */
	CHECK_U64(count_errors("void f(int n) { int (*p)[n]; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void f(int n) { static int (*p)[n]; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int B[100];\nvoid f(int m) { static int (*q)[m] = &B; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void f(int n) { typedef int T[n]; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void f(int n) { int a[n]; register int b[n]; }\n", FE_STD_C99), 0);

	/* A member is not an ordinary identifier. */
	CHECK_U64(count_errors("extern int n;\nstruct s { int a[n]; };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nstruct s { int (*y)[n]; };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("extern int n;\nunion u { int a[n]; };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { struct s { int a[n]; int b; }; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { struct s { int a[4]; int (*b)[3]; }; }\n", FE_STD_C99), 0);

	/* A member that was refused is kept as an int, so its struct has a size and nothing else is reported. */
	CHECK_U64(count_errors("extern int n;\nstruct s { int a[n]; };\nint z[sizeof(struct s)];\n", FE_STD_C99), 1);

	/* A function does not have one. */
	CHECK_U64(count_errors("extern int n;\nint (*f(void))[n];\n", FE_STD_C99), 1);

	/* A parameter may have a variably modified type in a definition. */
	CHECK_U64(count_errors("void f(int n, int (*p)[n], int a[n][n]) { }\n", FE_STD_C99), 0);

	/* The diagnostics say what is wrong. */
	{
		int found;

		found = 0;
		CHECK_U64(count_errors_text("void f(int n) { static int a[n]; }\n", FE_STD_C99, "static storage duration and a variable length array type", &found), 1);
		CHECK_I64(found, 1);
		found = 0;
		CHECK_U64(count_errors_text("int n;\nint a[n];\n", FE_STD_C99, "needs block scope and no linkage", &found), 1);
		CHECK_I64(found, 1);
		found = 0;
		CHECK_U64(count_errors_text("extern int n;\nstruct s { int a[n]; };\n", FE_STD_C99, "member 'a' has a variably modified type", &found), 1);
		CHECK_I64(found, 1);
	}
}

/*
 * Checks that a variable length array cannot be initialized.
 *
 * Values referenced: [C99] 6.7.8p3.
 */
static void
test_vla_initializer_error(void)
{
	int found;

	found = 0;
	CHECK_U64(count_errors_text("void f(int n) { int a[n] = { 0 }; }\n", FE_STD_C99, "a variable length array cannot be initialized", &found), 1);
	CHECK_I64(found, 1);
	CHECK_I64(count_errors_text("void f(int n) { int a[n] = { 0 }; }\n", FE_STD_C99, ":1:28:", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("void f(int n) { int a[n] = { 0 }; }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(int n) { int a[n] = 0; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { int a[2][n] = { { 0 } }; }\n", FE_STD_C99), 1);

	/* The next declarator is still read: one error, no more. */
	CHECK_U64(count_errors("void f(int n) { int a[n] = { 0, 1 }, c = 1; c++; }\n", FE_STD_C99), 1);

	/* Arrays of fixed size, and pointers to variable length arrays, are initialized as always. */
	CHECK_U64(count_errors("void f(int n) { int b[3] = { 1, 2, 3 }; int (*p)[n] = 0; }\n", FE_STD_C99), 0);
}

/*
 * Checks sizeof of variably modified operands.
 *
 * Values referenced: [C99] 6.5.3.4p2 (a variable length array operand is
 * evaluated and gives its size at run time; any other operand gives an
 * integer constant), 6.7.5.2p4 (an array of variable length elements is
 * variable too).
 */
static void
test_vla_sizeof_kind(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *expr;
	struct fe_const constant;
	int status;
	int evaluated;

	/* sizeof a, with a a variable length array. */
	status = open_standard(&unit, "void f(int n) { int a[n]; sizeof a; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	expr = last_expression(body);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_SIZEOF_VLA);
		CHECK_I64(expr->type->kind, FE_TY_ULONG);
		CHECK(expr->left != NULL);
		CHECK_I64(expr->is_lvalue, 0);
		evaluated = fe_const_eval(&unit.ctx, expr, FE_CONST_INTEGRAL, &constant);
		CHECK_I64(evaluated, 0);
	}

	fe_test_close(&unit);

	/* sizeof b, with b an array of three variable length arrays: variable too. */
	status = open_standard(&unit, "void f(int n) { int b[3][n]; sizeof b; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL)
			CHECK_I64(expr->kind, FE_E_SIZEOF_VLA);

		fe_test_close(&unit);
	}

	/* sizeof of a type name that is a variable length array keeps the type name. */
	status = open_standard(&unit, "void f(int n) { sizeof(int[n]); }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_SIZEOF_VLA);
			CHECK(expr->type_operand != NULL);
			CHECK(expr->left == NULL);
			if (expr->type_operand != NULL)
				CHECK_I64(expr->type_operand->is_vla, 1);
		}

		fe_test_close(&unit);
	}

	/* sizeof *p, the variable length array a pointer points to. */
	status = open_standard(&unit, "void f(int n) { int (*p)[n]; sizeof *p; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL)
			CHECK_I64(expr->kind, FE_E_SIZEOF_VLA);

		fe_test_close(&unit);
	}

	/* sizeof p, a pointer: the constant 8. */
	status = open_standard(&unit, "void f(int n) { int (*p)[n]; sizeof p; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 8);
			CHECK_I64(expr->type->kind, FE_TY_ULONG);
			CHECK_I64(expr->is_lvalue, 0);
		}

		fe_test_close(&unit);
	}

	/* sizeof(int (*)[n]) is a pointer's size too. */
	status = open_standard(&unit, "void f(int n) { sizeof(int (*)[n]); }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 8);
		}

		fe_test_close(&unit);
	}

	/* sizeof a[0] with a of n arrays of four ints: one row of 4 * 4 bytes, a constant. */
	status = open_standard(&unit, "void f(int n) { int a[n][4]; sizeof a[0]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 16);
			CHECK_I64(expr->type->kind, FE_TY_ULONG);
		}

		fe_test_close(&unit);
	}

	/* sizeof c[0] with c of n ints: one int. */
	status = open_standard(&unit, "void f(int n) { int c[n]; sizeof c[0]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 4);
		}

		fe_test_close(&unit);
	}

	/* A parameter of array type is a pointer: sizeof a is 8 in a definition. */
	status = open_standard(&unit, "void f(int n, int a[n]) { sizeof a; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 8);
		}

		fe_test_close(&unit);
	}

	/* An array of three pointers to variable length arrays has a size known now: 3 * 8. */
	status = open_standard(&unit, "void f(int n) { int (*q[3])[n]; sizeof q; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 24);
		}

		fe_test_close(&unit);
	}

	/* A function type has no size, even when its result type is variably modified. */
	CHECK_U64(count_errors("void f(int n) { sizeof(int (*(void))[n]); }\n", FE_STD_C99), 1);

	/* A constant array still folds. */
	status = open_standard(&unit, "void f(int n) { int d[5]; sizeof d; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		expr = last_expression(fe_test_function_body(&unit, "f"));
		CHECK(expr != NULL);
		if (expr != NULL) {
			CHECK_I64(expr->kind, FE_E_INT);
			CHECK_U64(expr->int_value, 20);
		}

		fe_test_close(&unit);
	}

	/* A sizeof of a variable length array is not an integer constant expression, so it cannot size a fixed array: it makes a variable one. */
	status = open_standard(&unit, "void f(int n) { int a[n]; int b[sizeof a]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(find_local(body, "b") != NULL);
		if (find_local(body, "b") != NULL)
			CHECK_I64(find_local(body, "b")->type->is_vla, 1);

		fe_test_close(&unit);
	}
}

/*
 * Checks the compatibility rule of arrays with variable length.
 *
 * Values referenced: [C99] 6.7.5.2p6 (if both sizes are integer constant
 * expressions they have the same value; a variable length size is not
 * compared), 6.2.7p3 (the composite of an array of known constant size and a
 * variable length array is the array of known size).
 */
static void
test_vla_compatibility(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_symbol *a;
	const struct fe_symbol *b;
	const struct fe_symbol *c;
	const struct fe_symbol *p;
	const struct fe_symbol *q;
	const struct fe_type *composite;
	int status;

	/* The address of a variable length array is a pointer to an array of 5 ints. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; int (*p)[5] = &a; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("void f(int n) { int a[5]; int (*p)[n] = &a; }\n", FE_STD_C99), 0);

	CHECK_U64(count_warnings("void f(int n) { int a[n]; int (*p)[5] = &a; }\n", FE_STD_C99), 0);
	CHECK_U64(count_warnings("void f(int n) { int a[5]; int (*p)[n] = &a; }\n", FE_STD_C99), 0);

	/* Two fixed arrays of different sizes are still incompatible: the compiler warns about the pointer types. */
	CHECK_U64(count_warnings("void f(void) { int (*q)[5]; int (*r)[6] = q; }\n", FE_STD_C99), 1);

	/* Whatever the size, the elements have to agree. */
	CHECK_U64(count_warnings("void f(int n) { int a[n]; long (*p)[5] = &a; }\n", FE_STD_C99), 1);

	status = open_standard(&unit, "void f(int n) { int a[n]; int b[5]; int c[7]; int (*p)[n]; int (*q)[5]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	a = find_local(body, "a");
	b = find_local(body, "b");
	c = find_local(body, "c");
	p = find_local(body, "p");
	q = find_local(body, "q");
	CHECK(a != NULL && b != NULL && c != NULL && p != NULL && q != NULL);
	if (a == NULL || b == NULL || c == NULL || p == NULL || q == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* A variable length array is compatible with an array of any size, in both orders. */
	CHECK_I64(fe_type_compatible(a->type, b->type), 1);
	CHECK_I64(fe_type_compatible(b->type, a->type), 1);
	CHECK_I64(fe_type_compatible(a->type, c->type), 1);
	CHECK_I64(fe_type_compatible(p->type, q->type), 1);

	/* Fixed arrays are compared as before. */
	CHECK_I64(fe_type_compatible(b->type, c->type), 0);
	CHECK_I64(fe_type_compatible(b->type, b->type), 1);

	/* Different elements are not compatible. */
	CHECK_I64(fe_type_compatible(a->type, p->type), 0);

	/* The composite takes the known constant size, from either side, and is a variable length array only when nothing is known. */
	composite = fe_type_composite(&unit.ctx, a->type, b->type);
	CHECK_I64(composite->is_vla, 0);
	CHECK_U64(composite->array_length, 5);
	composite = fe_type_composite(&unit.ctx, b->type, a->type);
	CHECK_I64(composite->is_vla, 0);
	CHECK_U64(composite->array_length, 5);
	composite = fe_type_composite(&unit.ctx, a->type, a->type);
	CHECK_I64(composite->is_vla, 1);
	fe_test_close(&unit);

	/* An array of no size gives way to a variable length array, in both orders. */
	status = open_standard(&unit, "extern int e[];\nvoid f(int n) { int a[n]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	b = fe_scope_lookup(&unit.ctx, "e");
	a = find_local(fe_test_function_body(&unit, "f"), "a");
	CHECK(a != NULL && b != NULL);
	if (a != NULL && b != NULL) {
		composite = fe_type_composite(&unit.ctx, b->type, a->type);
		CHECK_I64(composite->is_vla, 1);
		composite = fe_type_composite(&unit.ctx, a->type, b->type);
		CHECK_I64(composite->is_vla, 1);
		CHECK_I64(fe_type_compatible(a->type, b->type), 1);
	}

	fe_test_close(&unit);
}

/*
 * Checks the compatibility of arrays whose own length is constant and whose element has a variable length.
 *
 * Values referenced: [C99] 6.7.5.2p6 (for two array types to be compatible,
 * if both size specifiers are integer constant expressions they have the same
 * value; the outer array of int c[3][n] has the constant size 3 although its
 * type is a variable length array type by 6.7.5.2p4).
 */
static void
test_vla_compatibility_outer(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_symbol *c;
	const struct fe_symbol *d;
	const struct fe_symbol *e;
	const struct fe_symbol *g;
	const struct fe_symbol *h;
	int status;

	/* The pointer to int[3][n] is not the pointer to int[4][6], but is to int[3][6]. */
	CHECK_U64(count_warnings("void f(int n) { int c[3][n]; int (*p)[4][6] = &c; }\n", FE_STD_C99), 1);
	CHECK_U64(count_warnings("void f(int n) { int c[3][n]; int (*p)[3][6] = &c; }\n", FE_STD_C99), 0);
	CHECK_U64(count_warnings("void f(int n) { int c[3][n]; int (*p)[3][n] = &c; }\n", FE_STD_C99), 0);

	/* Two declarations of a function with such a parameter must agree on the constant outer size. */
	CHECK_U64(count_errors("void g(int n, int (*a)[3][n]);\nvoid g(int n, int (*a)[4][6]);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void g(int n, int (*a)[3][n]);\nvoid g(int n, int (*a)[3][6]);\n", FE_STD_C99), 0);

	status = open_standard(&unit, "void f(int n) { int c[3][n]; int d[4][6]; int e[3][6]; int g[4][n]; int h[n][n]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	c = find_local(body, "c");
	d = find_local(body, "d");
	e = find_local(body, "e");
	g = find_local(body, "g");
	h = find_local(body, "h");
	CHECK(c != NULL && d != NULL && e != NULL && g != NULL && h != NULL);
	if (c != NULL && d != NULL && e != NULL && g != NULL && h != NULL) {
		/* The constant outer sizes 3 and 4 differ, whatever the elements are. */
		CHECK_I64(fe_type_compatible(c->type, d->type), 0);
		CHECK_I64(fe_type_compatible(d->type, c->type), 0);
		CHECK_I64(fe_type_compatible(c->type, g->type), 0);

		/* The same constant outer size and a variable element is compatible with the constant element. */
		CHECK_I64(fe_type_compatible(c->type, e->type), 1);
		CHECK_I64(fe_type_compatible(e->type, c->type), 1);

		/* An outer size that is not constant is not compared. */
		CHECK_I64(fe_type_compatible(h->type, d->type), 1);
		CHECK_I64(fe_type_compatible(h->type, c->type), 1);
	}

	fe_test_close(&unit);
}

/*
 * Checks a typedef of variably modified type.
 *
 * Values referenced: [C99] 6.7.7p3 (the size of a typedef's variable
 * length array is fixed where the typedef is declared), 6.7.5.2p2 (a
 * typedef name is an ordinary identifier with block scope and no linkage),
 * 6.8.6.1p1 (the scope of an identifier of variably modified type).
 */
static void
test_vla_typedef(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_symbol *t;
	const struct fe_symbol *x;
	const struct fe_symbol *y;
	const struct fe_symbol *fixed;
	int status;

	status = open_standard(&unit, "void f(int n) { typedef int T[n]; T x; n++; T y[2]; typedef int U[4]; U u; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	t = find_local(body, "T");
	x = find_local(body, "x");
	y = find_local(body, "y");
	fixed = find_local(body, "u");
	CHECK(t != NULL && x != NULL && y != NULL && fixed != NULL);
	if (t == NULL || x == NULL || y == NULL || fixed == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* T is a variable length array that its own declaration owns. */
	CHECK_I64(t->kind, FE_SYM_TYPEDEF);
	CHECK_I64(t->type->is_vla, 1);
	CHECK(t->type->vla_owner == t);

	/* x has the type of T itself, so it shares T's size. */
	CHECK_I64(x->type->is_vla, 1);
	CHECK(x->type == t->type);
	CHECK(x->type->vla_owner == t);
	CHECK_I64(body->has_vla, 1);

	/* y is two of T: its own node is variable (the element is) and y owns it, the element is T's. */
	CHECK_I64(y->type->is_vla, 1);
	CHECK(y->type->vla_owner == y);
	CHECK(y->type->base == t->type);

	/* A typedef of a fixed array is not variably modified: an object of it is an ordinary array that nothing owns. */
	CHECK_I64(fixed->type->is_vla, 0);
	CHECK(fixed->type->vla_owner == NULL);
	fe_test_close(&unit);

	/* A typedef of a two-dimensional array owns both of its arrays. */
	status = open_standard(&unit, "void f(int n) { typedef int W[n][n]; W w; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		t = find_local(body, "W");
		CHECK(t != NULL);
		if (t != NULL) {
			CHECK(t->type->vla_owner == t);
			CHECK_I64(t->type->base->is_vla, 1);
			CHECK(t->type->base->vla_owner == t);
		}

		fe_test_close(&unit);
	}

	/* The block keeps what the code generator evaluates: not a static object of fixed size, not a typedef of fixed size. */
	status = open_standard(&unit, "void f(int n) { static int s; typedef int U[4]; int a[n]; extern int e; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(find_local(body, "a") != NULL);
		CHECK(find_local(body, "s") == NULL);
		CHECK(find_local(body, "U") == NULL);
		CHECK(find_local(body, "e") == NULL);
		CHECK_U64(body->scope->count, 1);
		fe_test_close(&unit);
	}

	/* A typedef of an array of T owns its own node; T keeps the node it owns. */
	status = open_standard(&unit, "void f(int n) { typedef int T[n]; typedef T V[3]; V v; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		t = find_local(body, "T");
		x = find_local(body, "V");
		CHECK(t != NULL && x != NULL);
		if (t != NULL && x != NULL) {
			CHECK(t->type->vla_owner == t);
			CHECK(x->type->vla_owner == x);
			CHECK(x->type->base == t->type);
		}

		fe_test_close(&unit);
	}

	/* A typedef of a pointer to a variable length array owns the array. */
	status = open_standard(&unit, "void f(int n) { typedef int (*P)[n]; P p; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		t = find_local(body, "P");
		CHECK(t != NULL);
		if (t != NULL) {
			CHECK_I64(t->type->kind, FE_TY_POINTER);
			CHECK_I64(t->type->base->is_vla, 1);
			CHECK(t->type->base->vla_owner == t);
		}

		CHECK_I64(body->has_vla, 1);
		fe_test_close(&unit);
	}

	/* A block that declares no variably modified identifier has no stack to restore. */
	status = open_standard(&unit, "void f(int n) { typedef int U[4]; int a[4]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_I64(fe_test_function_body(&unit, "f")->has_vla, 0);
		fe_test_close(&unit);
	}

	/* A typedef of a variable length array in C17, and used in a declaration of another typedef. */
	CHECK_U64(count_errors("void f(int n) { typedef int T[n]; typedef T V[3]; V v; }\n", FE_STD_C17), 0);
}

/*
 * Checks which declaration owns the size of a variable length array node.
 *
 * Values referenced: [C99] 6.7.5.2p5 (the size of an object or a parameter
 * is evaluated at its declaration), 6.7.7p3 (the size of a typedef at the
 * typedef), [C23] 6.7.3.6 (typeof of an expression has the type of the
 * operand).
 */
static void
test_vla_owner(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_symbol *a;
	const struct fe_symbol *b;
	const struct fe_symbol *p;
	const struct fe_symbol *t;
	int status;

	status = open_standard(&unit, "void f(int n) { int a[n]; __typeof__(a) b; int (*p)[n]; typedef __typeof__(a) T; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	a = find_local(body, "a");
	b = find_local(body, "b");
	p = find_local(body, "p");
	t = find_local(body, "T");
	CHECK(a != NULL && b != NULL && p != NULL && t != NULL);
	if (a == NULL || b == NULL || p == NULL || t == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* An object owns the node of its declarator. */
	CHECK(a->type->vla_owner == a);

	/* typeof of the object has the same node, which only reads the size. */
	CHECK(b->type == a->type);

	/* A pointer to a variable length array owns the array it points to. */
	CHECK(p->type->base->vla_owner == p);

	/* A typedef of the type of the object does not take the node from the object. */
	CHECK(t->type->vla_owner == a);
	fe_test_close(&unit);
}

/*
 * Checks that a goto cannot jump into the scope of a variable length array.
 *
 * Values referenced: [C99] 6.8.6.1p1 (a goto shall not jump from outside
 * the scope of an identifier having a variably modified type to inside that
 * scope; a jump out of a scope is allowed).
 */
static void
test_vla_goto_into_scope(void)
{
	int found;

	/* Forward into the block of an array. */
	found = 0;
	CHECK_U64(count_errors_text("void f(int n) { goto L; { int a[n]; L: ; } }\n", FE_STD_C99, "jump into the scope of a variable length array", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("void f(int n) { goto L; { int a[n]; L: ; } }\n", FE_STD_C17), 1);

	/* From one block to the label of another block at the same depth. */
	CHECK_U64(count_errors("void f(int n) { { int a[n]; L: ; } { int b[n]; goto L; } }\n", FE_STD_C99), 1);

	/* From outside, after the block ended. */
	CHECK_U64(count_errors("void f(int n) { { int a[n]; L: ; } goto L; }\n", FE_STD_C99), 1);

	/* Backward in the same scope. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; L: ; goto L; }\n", FE_STD_C99), 0);

	/* Out of the scope, backward. */
	CHECK_U64(count_errors("void f(int n) { L: ; { int a[n]; goto L; } }\n", FE_STD_C99), 0);

	/* Out of the scope, forward. */
	CHECK_U64(count_errors("void f(int n) { { int a[n]; goto L; } L: ; }\n", FE_STD_C99), 0);

	/* Over the declaration of an array in the same block. */
	CHECK_U64(count_errors("void f(int n) { goto L; int a[n]; L: ; }\n", FE_STD_C99), 1);

	/* A pointer to a variable length array and a typedef of one also have the scope. */
	CHECK_U64(count_errors("void f(int n) { goto L; static int (*p)[n]; L: ; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { goto L; int (*p)[n]; L: ; }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { goto L; typedef int T[n]; L: ; }\n", FE_STD_C99), 1);

	/* Types of fixed size have none. */
	CHECK_U64(count_errors("void f(int n) { goto L; int b[4]; typedef int T[4]; int (*q)[4]; L: ; }\n", FE_STD_C99), 0);

	/* A jump in a loop, within the scope that is open, is fine. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; again: ; { int b[n]; goto again; } }\n", FE_STD_C99), 0);

	/* Into a nested block of a deeper scope from a shallower one. */
	CHECK_U64(count_errors("void f(int n) { int a[n]; goto L; { int b[n]; L: ; } }\n", FE_STD_C99), 1);

	/* Each bad goto is reported once. */
	CHECK_U64(count_errors("void f(int n) { goto L; goto L; { int a[n]; L: ; } }\n", FE_STD_C99), 2);

	/* A for statement's own declaration has the scope of the loop. */
	CHECK_U64(count_errors("void f(int n) { goto L; for (int a[n]; ; ) { L: ; } }\n", FE_STD_C99), 1);

	/* A goto inside any statement is checked: the then and else parts, loops, labels, switch bodies and blocks. */
	CHECK_U64(count_errors("void f(int n) { if (n) goto L; { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { if (n) n++; else goto L; { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { while (n) goto L; { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { do goto L; while (n); { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { for (;;) { goto L; } { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { K: goto L; { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { switch (n) { case 1: goto L; } { int a[n]; L: ; } }\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("void f(int n) { switch (n) { default: goto L; } { int a[n]; L: ; } }\n", FE_STD_C99), 1);
}

/*
 * Checks that a switch cannot jump into the scope of a variable length array.
 *
 * Values referenced: [C99] 6.8.4.2p2 (if a switch statement has an
 * associated case or default label within the scope of an identifier with a
 * variably modified type, the entire switch statement shall be within the
 * scope of that identifier).
 */
static void
test_vla_switch_into_scope(void)
{
	int found;

	/* The array is declared before the first label, in the switch's body. */
	found = 0;
	CHECK_U64(count_errors_text("void f(int n, int k) { switch (k) { int a[n]; case 1: ; } }\n", FE_STD_C99, "switch jumps into the scope of a variable length array", &found), 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { int a[n]; case 1: ; } }\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { int a[n]; default: ; } }\n", FE_STD_C99), 1);

	/* The array is inside a block of one case. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { case 1: { int a[n]; } } }\n", FE_STD_C99), 0);

	/* A label of the same switch inside that block. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { case 1: { int a[n]; case 2: ; } } }\n", FE_STD_C99), 1);

	/* An array between two cases is in the scope of the second. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { case 1: ; int a[n]; case 2: ; } }\n", FE_STD_C99), 1);

	/* A switch that is itself inside the scope of the array is fine. */
	CHECK_U64(count_errors("void f(int n, int k) { int a[n]; switch (k) { case 1: ; default: ; } }\n", FE_STD_C99), 0);

	/* An inner switch in the scope of an array of an outer case is entirely in it. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { case 1: { int a[n]; switch (k) { case 2: ; } } } }\n", FE_STD_C99), 0);

	/* A fixed array declared before a case is no problem. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { int a[4]; case 1: ; } }\n", FE_STD_C99), 0);

	/* The array of a block that ended is not in scope at the labels after it. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { { int a[n]; } case 1: ; } }\n", FE_STD_C99), 0);

	/* C90 has neither. */
	CHECK_U64(count_errors("void f(int n, int k) { switch (k) { case 1: ; } }\n", FE_STD_C89), 0);
}

/*
 * Checks the scopes the declarations make, as the code generator reads them.
 *
 * Values referenced: [C99] 6.8.6.1 and 6.8.4.2 (the scope of a declaration
 * begins at it and ends with the block; scopes nest).  The depth is the
 * number of such scopes that contain a point, here counted by hand from
 * the declarations written before it in the enclosing blocks.
 */
static void
test_vla_depths_recorded(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *inner;
	const struct fe_stmt *sw;
	const struct fe_stmt *label0;
	const struct fe_stmt *label1;
	const struct fe_stmt *label2;
	const struct fe_stmt *goto1;
	const struct fe_stmt *goto0;
	int status;

	/*
	 * L0 comes before any array: depth 0.  After int a[n]: depth 1 (L1).
	 * The inner block adds int (*p)[n]: depth 2 (L2, the switch, its case,
	 * and the goto to L1).  The last goto, to L0, is outside the inner
	 * block again: depth 1.
	 */
	status = open_standard(&unit, "void f(int n, int k) { L0: ; int a[n]; L1: ; { int (*p)[n]; L2: ; switch (k) { case 1: ; } goto L1; } goto L0; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body == NULL) {
		fe_test_close(&unit);
		return;
	}

	label0 = find_label(body, "L0");
	label1 = find_label(body, "L1");
	label2 = find_label(body, "L2");
	CHECK(label0 != NULL && label1 != NULL && label2 != NULL);
	inner = find_item(body, FE_S_COMPOUND, 0);
	CHECK(inner != NULL);
	if (label0 == NULL || label1 == NULL || label2 == NULL || inner == NULL) {
		fe_test_close(&unit);
		return;
	}

	CHECK_U64(scope_depth(label0->label->vla_scope), 0);
	CHECK_U64(scope_depth(label1->label->vla_scope), 1);
	CHECK_U64(scope_depth(label2->label->vla_scope), 2);

	/* L1's scope is the parent of L2's, and the outermost has no parent. */
	CHECK(label2->label->vla_scope->parent == label1->label->vla_scope);
	CHECK(label1->label->vla_scope->parent == NULL);

	/* The switch and its case are at depth 2, in the scope of L2. */
	sw = find_item(inner, FE_S_SWITCH, 0);
	CHECK(sw != NULL);
	if (sw != NULL) {
		CHECK_U64(scope_depth(sw->vla_scope), 2);
		CHECK(sw->vla_scope == label2->label->vla_scope);
		CHECK(sw->body != NULL);
		if (sw->body != NULL && sw->body->item_count > 0) {
			CHECK_I64(sw->body->items[0]->kind, FE_S_CASE);
			CHECK_U64(scope_depth(sw->body->items[0]->vla_scope), 2);
		}
	}

	/* The goto to L1 is inside the inner block (depth 2); the goto to L0 is outside it (depth 1). */
	goto1 = find_goto(body, "L1", 0);
	goto0 = find_goto(body, "L0", 0);
	CHECK(goto1 != NULL && goto0 != NULL);
	if (goto1 != NULL)
		CHECK_U64(scope_depth(goto1->vla_scope), 2);

	if (goto0 != NULL)
		CHECK_U64(scope_depth(goto0->vla_scope), 1);

	/* Both blocks hold a declaration the code generator has to save the stack for. */
	CHECK_I64(body->has_vla, 1);
	CHECK_I64(inner->has_vla, 1);
	fe_test_close(&unit);

	/* A block that ended leaves no scope at the label after it. */
	status = open_standard(&unit, "void f(int n) { { int a[n]; } L: ; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK_U64(scope_depth(find_label(body, "L")->label->vla_scope), 0);
		CHECK_I64(body->has_vla, 0);
		CHECK_I64(find_item(body, FE_S_COMPOUND, 0)->has_vla, 1);
		fe_test_close(&unit);
	}

	/* A for statement's declaration ends with the statement. */
	status = open_standard(&unit, "void f(int n) { for (int a[n]; ; ) { break; } L: ; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK_U64(scope_depth(find_label(body, "L")->label->vla_scope), 0);
		CHECK_I64(body->has_vla, 0);
		CHECK_I64(find_item(body, FE_S_FOR, 0)->has_vla, 1);
		fe_test_close(&unit);
	}

	/* The parameters of variably modified type do not begin a scope. */
	status = open_standard(&unit, "void f(int n, int a[n][n], int (*p)[n]) { L: ; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK_U64(scope_depth(find_label(body, "L")->label->vla_scope), 0);
		CHECK_I64(body->has_vla, 0);
		fe_test_close(&unit);
	}

	/* A pointer to a variable length array and a typedef of one are scopes too: depth 2 after both, and the block keeps both for the code generator. */
	status = open_standard(&unit, "void f(int n) { typedef int T[n]; static int (*p)[n]; L: ; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK_U64(scope_depth(find_label(body, "L")->label->vla_scope), 2);
		CHECK(find_local(body, "T") != NULL);
		CHECK(find_local(body, "p") != NULL);
		fe_test_close(&unit);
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
	test_vla_declarator();
	test_vla_prototype_star();
	test_param_array_static_and_qualifiers();
	test_vla_constraints();
	test_vla_initializer_error();
	test_vla_sizeof_kind();
	test_vla_compatibility();
	test_vla_compatibility_outer();
	test_vla_typedef();
	test_vla_owner();
	test_vla_goto_into_scope();
	test_vla_switch_into_scope();
	test_vla_depths_recorded();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_vla");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

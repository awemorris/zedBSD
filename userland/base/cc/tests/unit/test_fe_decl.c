/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of declarations.
 *
 * The cases read declarations in the syntax-only mode, where an array
 * length, a bit-field width and an enumerator value are known only when they
 * are integer literals.  Declarations inside a block are read by pushing a
 * block scope and calling fe_parse_block_declaration, which needs no
 * statement parser.  The cases that define a function need the statement
 * parser to read the body, so they run only when FE_DECL_TEST_BODIES is 1.
 *
 * Values referenced: [C90] 6.5 (declarations), 6.5.2 (type specifiers),
 * 6.5.2.1 (structure and union specifiers), 6.5.2.2 (enumeration specifiers),
 * 6.5.4 (declarators), 6.5.4.3 (function declarators), 6.7 (external
 * definitions), 6.1.2.2 (linkage); every expected text is derived by hand
 * from those rules.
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
 * Whether the cases that define a function run: reading a body needs the
 * statement parser, which comes with the statements.
 */
#ifndef FE_DECL_TEST_BODIES
#define FE_DECL_TEST_BODIES	1
#endif

static unsigned long errors_of(const char *source, unsigned flags);
static unsigned long nesting_errors_of(const struct zc_buf *source, const char *message, int *has_message);
static void put_repeated(struct zc_buf *source, const char *text, unsigned long count);
static unsigned long warnings_of(const char *source, unsigned flags);
static void check_one_error(const char *source, const char *text);
static void test_decl_nested_redefinition(void);
static void test_decl_missing_semicolon_at_end(void);
static void test_decl_idle(void);
static void test_decl_typedef_aligned(void);
static void test_decl_member_packed(void);
static void test_decl_member_gnu_attr(void);
static void test_decl_auto_type(void);
static void test_decl_anonymous_prefix(void);
static void test_decl_zero_array(void);
static void c11_diagnostics_of_lines(const char *const *lines, size_t count, unsigned long *warnings, unsigned long *errors);
static void check_type(struct fe_test_unit *unit, const char *name, const char *expected);
static void print_type(const struct fe_type *type, char *text, size_t size);
static const struct fe_record *tag_record_of(struct fe_test_unit *unit, const char *tag);
static int open_unit(struct fe_test_unit *unit, const char *source, unsigned flags);
static void diagnostics_of(const char *source, unsigned flags, enum fe_standard standard, int pedantic_errors, unsigned long *warnings, unsigned long *errors);

/* Checks decl declarators. */
static void
test_decl_declarators(void)
{
	struct fe_test_unit unit;
	int status;

	/* The declarators of 6.5.4, each read left to right and built from the inside out. */
	status = open_unit(&unit, "int *a[3];\nint (*b)[3];\nint (*f(int))(double);\nchar **const *p;\nint (*fp)(void);\nint c[2][3];\nint d[];\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "a", "array[3] of pointer to int");
	check_type(&unit, "b", "pointer to array[3] of int");
	check_type(&unit, "f", "function(int) returning pointer to function(double) returning int");
	check_type(&unit, "p", "pointer to const pointer to pointer to char");
	check_type(&unit, "fp", "pointer to function(void) returning int");
	check_type(&unit, "c", "array[2] of array[3] of int");
	check_type(&unit, "d", "array[] of int");
	fe_test_close(&unit);

	/* Qualifiers belong to the thing they follow. */
	status = open_unit(&unit, "const int *a;\nint *const b;\nvolatile char *const *c;\nconst int d[2];\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "a", "pointer to const int");
	check_type(&unit, "b", "const pointer to int");
	check_type(&unit, "c", "pointer to const pointer to volatile char");
	check_type(&unit, "d", "array[2] of const int");
	fe_test_close(&unit);

	/* Types that cannot be built are errors: an array of functions, a function returning a function or an array, a zero length. */
	CHECK_U64(errors_of("int f(void)[3];\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f2[3](void);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int g(void)(void);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int (a[2])(void);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int z[-1];\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("int h[3][];\n", FE_TEST_SYNTAX_ONLY), 1);

	/* A length that is not a literal is left unevaluated in this mode, so the array is incomplete. */
	status = open_unit(&unit, "int u[2 + 3];\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "u", "array[] of int");
	fe_test_close(&unit);

	/* Several declarators share their specifiers. */
	status = open_unit(&unit, "int a, *b, c[4], (*d)(void);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "a", "int");
	check_type(&unit, "b", "pointer to int");
	check_type(&unit, "c", "array[4] of int");
	check_type(&unit, "d", "pointer to function(void) returning int");
	fe_test_close(&unit);
}

/* Checks decl typedef ambiguity. */
static void
test_decl_typedef_ambiguity(void)
{
	struct fe_test_unit unit;
	struct zc_vec locals;
	struct fe_symbol *symbol;
	int status;

	/* A typedef name used as a type specifier. */
	status = open_unit(&unit, "typedef int T;\nT x;\nint f(T);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "x", "int");
	check_type(&unit, "f", "function(int) returning int");
	fe_test_close(&unit);

	/* In a parameter, "int (T)" is a function taking T (6.5.4.3), adjusted to a pointer to function. */
	status = open_unit(&unit, "typedef int T;\nint g(int (T));\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "g", "function(pointer to function(int) returning int) returning int");
	fe_test_close(&unit);

	/* After a type word an identifier is the name being declared, even if it is a typedef name. */
	status = open_unit(&unit, "typedef int T;\nvoid h(unsigned T);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "h", "function(unsigned int) returning void");
	fe_test_close(&unit);

	/* An inner declaration hides the typedef name, so the name is an object there and a type again outside. */
	status = open_unit(&unit, "typedef int T;\nlong T;\nT after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	CHECK_U64(fe_is_typedef_name(&unit.ctx, "T"), 1);
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	symbol = fe_scope_lookup(&unit.ctx, "T");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->kind, FE_SYM_OBJECT);
		CHECK_U64(fe_is_typedef_name(&unit.ctx, "T"), 0);
	}

	fe_scope_pop(&unit.ctx);
	CHECK_U64(fe_is_typedef_name(&unit.ctx, "T"), 1);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	CHECK_U64(locals.count, 2);
	check_type(&unit, "after", "int");
	zc_vec_free(&locals);
	fe_test_close(&unit);

#if FE_DECL_TEST_BODIES
	/* The same through a function body. */
	status = open_unit(&unit, "typedef int T;\nvoid f(void) { long T; }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
#endif
}

/* Checks decl specifiers. */
static void
test_decl_specifiers(void)
{
	struct fe_test_unit unit;
	int status;

	/* Combinations C90 6.5.2 does not list are one error each. */
	CHECK_U64(errors_of("long short x;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("unsigned float y;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int int z;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("static extern int w;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("const const int v;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("signed unsigned a;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("short long b;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("long long long c;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("void int d;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("char double e;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct S { int a; } int f;\n", FE_TEST_SYNTAX_ONLY), 1);

	/* No type word is the implicit int, and -Wall mentions it. */
	status = open_unit(&unit, "static x;\n", FE_TEST_SYNTAX_ONLY | FE_TEST_WALL);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "x", "int");
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
	CHECK_U64(warnings_of("static x;\n", FE_TEST_SYNTAX_ONLY), 0);

	/* The permitted combinations, each in every order that is legal. */
	status = open_unit(&unit,
	    "long long q;\n"
	    "unsigned u;\n"
	    "unsigned long int ul;\n"
	    "int long unsigned ul2;\n"
	    "signed char sc;\n"
	    "unsigned char uc;\n"
	    "char c;\n"
	    "short int s;\n"
	    "unsigned short us;\n"
	    "long double ld;\n"
	    "double d;\n"
	    "float fl;\n"
	    "long int li;\n"
	    "signed sg;\n"
	    "unsigned long long ull;\n"
	    "long unsigned int long ull2;\n"
	    "_Bool b;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "q", "long long");
	check_type(&unit, "u", "unsigned int");
	check_type(&unit, "ul", "unsigned long");
	check_type(&unit, "ul2", "unsigned long");
	check_type(&unit, "sc", "signed char");
	check_type(&unit, "uc", "unsigned char");
	check_type(&unit, "c", "char");
	check_type(&unit, "s", "short");
	check_type(&unit, "us", "unsigned short");
	check_type(&unit, "ld", "long double");
	check_type(&unit, "d", "double");
	check_type(&unit, "fl", "float");
	check_type(&unit, "li", "long");
	check_type(&unit, "sg", "int");
	check_type(&unit, "ull", "unsigned long long");
	check_type(&unit, "ull2", "unsigned long long");
	check_type(&unit, "b", "_Bool");
	fe_test_close(&unit);

	/* Qualifiers and storage classes in any order with the type word. */
	status = open_unit(&unit, "int const volatile a;\nconst volatile unsigned b;\nvolatile int *const c;\nstatic const int d;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "a", "const volatile int");
	check_type(&unit, "b", "const volatile unsigned int");
	check_type(&unit, "c", "const pointer to volatile int");
	check_type(&unit, "d", "const int");
	fe_test_close(&unit);

	/* A qualified typedef adds its qualifiers to those written. */
	status = open_unit(&unit, "typedef volatile int V;\nconst V x;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "x", "const volatile int");
	fe_test_close(&unit);

	/* A storage class is not allowed where there is no declaration of an object. */
	CHECK_U64(errors_of("struct S { static int a; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(static int a);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("auto int g;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("inline int h;\n", FE_TEST_SYNTAX_ONLY), 1);

	/* A declaration that declares nothing is a warning, and one that declares a tag is not. */
	CHECK_U64(errors_of("int;\nconst;\nstruct { int a; };\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("int;\nconst;\nstruct { int a; };\n", FE_TEST_SYNTAX_ONLY), 3);
	CHECK_U64(warnings_of("struct S { int a; };\nenum { A, B };\nunion U { int a; };\nstruct S;\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("struct S { int a; };\nenum { A, B };\nunion U { int a; };\nstruct S;\n", FE_TEST_SYNTAX_ONLY), 0);

#if FE_DECL_TEST_BODIES
	/* A function with no specifier has an int result. */
	status = open_unit(&unit, "f() { }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	check_type(&unit, "f", "function() returning int");
	fe_test_close(&unit);
#endif
}

/* Checks decl struct union. */
static void
test_decl_struct_union(void)
{
	struct fe_test_unit unit;
	const struct fe_record *record;
	const struct fe_member *member;
	uint64_t offset;
	char text[256];
	int status;

	/* A struct that has a pointer to itself, declared with a variable. */
	status = open_unit(&unit, "struct S { int a; struct S *n; } s;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "s", "struct S");
	record = tag_record_of(&unit, "S");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->complete, 1);
		CHECK_U64(record->member_count, 2);
		member = fe_record_find_member(record, "n", &offset);
		CHECK(member != NULL);
		if (member != NULL) {
			print_type(member->type, text, sizeof(text));
			CHECK_STR(text, "pointer to struct S");
			CHECK_U64(offset, 8);
		}
	}

	fe_test_close(&unit);

	/* A struct with no tag, a union and an enumeration. */
	status = open_unit(&unit,
	    "struct { int x; } *p;\n"
	    "union U { int a; float b; } u;\n"
	    "enum Color { RED, GREEN = 5, BLUE } c;\n"
	    "enum { A = 3, B, C = 1, D } e;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "p", "pointer to struct <anonymous>");
	check_type(&unit, "u", "union U");
	check_type(&unit, "c", "enum Color");
	CHECK_U64(fe_scope_lookup(&unit.ctx, "RED")->enum_value, 0);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "GREEN")->enum_value, 5);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "BLUE")->enum_value, 6);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "A")->enum_value, 3);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "B")->enum_value, 4);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "C")->enum_value, 1);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "D")->enum_value, 2);
	CHECK_U64(fe_scope_lookup(&unit.ctx, "RED")->kind, FE_SYM_ENUM_CONST);
	record = tag_record_of(&unit, "U");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->size, 4);
		CHECK_U64(record->kind, FE_TY_UNION);
	}

	fe_test_close(&unit);

	/* Errors in member lists: one each. */
	CHECK_U64(errors_of("struct S { int a; int a; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct E { };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct B { float f : 3; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct S2 { int a; } ; struct S2 { int b; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct W { int a : 0; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct W2 { int a : 40; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct F { int f(void); };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct I { struct Later l; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct K { void v; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("union V { int a; } ; struct V { int a; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("struct { int a; } ; \n", FE_TEST_SYNTAX_ONLY), 1);

	/* Bit-fields: widths, an unnamed one and a zero-width one. */
	status = open_unit(&unit, "struct F { unsigned a : 3; int : 0; int b : 5; int c; unsigned : 2; } f;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	record = tag_record_of(&unit, "F");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->member_count, 5);
		CHECK_U64(record->members[0].is_bitfield, 1);
		CHECK_U64(record->members[0].bit_width, 3);
		CHECK_U64(record->members[1].is_bitfield, 1);
		CHECK_U64(record->members[1].bit_width, 0);
		CHECK(record->members[1].name == NULL);
		CHECK_U64(record->members[2].bit_width, 5);
		CHECK_U64(record->members[3].is_bitfield, 0);
		CHECK_U64(record->members[4].bit_width, 2);
	}

	fe_test_close(&unit);

	/* A nested struct and an array of structs. */
	status = open_unit(&unit, "struct P { char c; struct { int a; int b; } in; } p[3];\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "p", "array[3] of struct P");
	fe_test_close(&unit);

	/* A trailing comma in an enumerator list is an extension; only -pedantic mentions it. */
	CHECK_U64(warnings_of("enum { X, Y, } z;\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("enum { X, Y, } z;\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC), 1);
	CHECK_U64(errors_of("enum { };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum E { A, A };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum E { A }; enum E { B };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum E { A = 3000000000 };\n", FE_TEST_SYNTAX_ONLY), 1);
}

/* Checks decl params. */
static void
test_decl_params(void)
{
	struct fe_test_unit unit;
	struct fe_symbol *symbol;
	int status;

	/* The forms of a parameter list: void, empty, ellipsis, adjusted types and qualifiers. */
	status = open_unit(&unit,
	    "int f1(void);\n"
	    "int f2();\n"
	    "int f3(int, ...);\n"
	    "int f4(int a[]);\n"
	    "int f5(int g(void));\n"
	    "int f6(const char *s, register int r);\n"
	    "int f7(int a[3][4]);\n"
	    "int f8(char *argv[], int (*cmp)(const void *, const void *));\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "f1", "function(void) returning int");
	check_type(&unit, "f2", "function() returning int");
	check_type(&unit, "f3", "function(int, ...) returning int");
	check_type(&unit, "f4", "function(pointer to int) returning int");
	check_type(&unit, "f5", "function(pointer to function(void) returning int) returning int");
	check_type(&unit, "f6", "function(pointer to const char, int) returning int");
	check_type(&unit, "f7", "function(pointer to array[4] of int) returning int");
	check_type(&unit, "f8", "function(pointer to pointer to char, pointer to function(pointer to const void, pointer to const void) returning int) returning int");

	/* Whether the list is a prototype, its length and its ellipsis. */
	symbol = fe_scope_lookup(&unit.ctx, "f1");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->type->func->prototyped, 1);
		CHECK_U64(symbol->type->func->param_count, 0);
		CHECK_U64(symbol->type->func->variadic, 0);
	}

	symbol = fe_scope_lookup(&unit.ctx, "f2");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->type->func->prototyped, 0);

	symbol = fe_scope_lookup(&unit.ctx, "f3");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->type->func->prototyped, 1);
		CHECK_U64(symbol->type->func->param_count, 1);
		CHECK_U64(symbol->type->func->variadic, 1);
	}

	symbol = fe_scope_lookup(&unit.ctx, "f6");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_STR(symbol->type->func->params[0].name, "s");
		CHECK_U64(symbol->type->func->params[1].storage_register, 1);
	}

	fe_test_close(&unit);

	/* Parameter names do not leak out of the list. */
	status = open_unit(&unit, "int f(int visible);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK(fe_scope_lookup(&unit.ctx, "visible") == NULL);
	fe_test_close(&unit);

	/* Mistakes in parameter lists are one error each. */
	CHECK_U64(errors_of("int f(void, int);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int, void);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(void x);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(...);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(a, b);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int a, int a);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int, ...;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(a, a);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int a,);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int a, b);\n", FE_TEST_SYNTAX_ONLY), 1);
}

/* Checks decl old style. */
static void
test_decl_old_style(void)
{
#if FE_DECL_TEST_BODIES
	struct fe_test_unit unit;
	struct fe_symbol *symbol;
	char text[256];
	int status;

	/* The types of an old-style definition: the function type holds the promoted types. */
	status = open_unit(&unit, "int f(a, b) int a; char *b; { return 0; }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	symbol = fe_scope_lookup(&unit.ctx, "f");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->type->func->old_style, 1);
		CHECK_U64(symbol->type->func->prototyped, 0);
		CHECK_U64(symbol->type->func->param_count, 2);
		print_type(symbol->type->func->params[0].type, text, sizeof(text));
		CHECK_STR(text, "int");
		print_type(symbol->type->func->params[1].type, text, sizeof(text));
		CHECK_STR(text, "pointer to char");
	}

	fe_test_close(&unit);

	/* A float parameter is promoted in the type and stays a float in the body. */
	status = open_unit(&unit, "int g(x) float x; { }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	symbol = fe_scope_lookup(&unit.ctx, "g");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		print_type(symbol->type->func->params[0].type, text, sizeof(text));
		CHECK_STR(text, "double");
		CHECK(symbol->function != NULL);
		if (symbol->function != NULL) {
			print_type(symbol->function->params[0]->type, text, sizeof(text));
			CHECK_STR(text, "float");
		}
	}

	fe_test_close(&unit);

	/* A declaration of a name that is not in the list is an error. */
	CHECK_U64(errors_of("int h(a) int b; { }\n", FE_TEST_SYNTAX_ONLY), 1);

	/* A name with no declaration is an int. */
	status = open_unit(&unit, "int k(a) { }\n", FE_TEST_SYNTAX_ONLY | FE_TEST_WALL);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	symbol = fe_scope_lookup(&unit.ctx, "k");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		print_type(symbol->type->func->params[0].type, text, sizeof(text));
		CHECK_STR(text, "int");
	}

	fe_test_close(&unit);
#else
	/* Without function bodies only the declaration of an identifier list can be checked. */
	CHECK_U64(errors_of("int f(a, b);\n", FE_TEST_SYNTAX_ONLY), 1);
#endif
}

/* Checks decl linkage. */
static void
test_decl_linkage(void)
{
	struct fe_test_unit unit;
	struct zc_vec locals;
	struct fe_symbol *symbol;
	struct fe_symbol *file_symbol;
	struct fe_symbol *entity;
	int status;

	/* A later extern takes the internal linkage of the earlier static. */
	status = open_unit(&unit, "static int x;\nextern int x;\nint f(void);\nstatic int g(void);\nint g(void);\nint ext;\nconst int c = 1;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	symbol = fe_scope_lookup(&unit.ctx, "x");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->linkage, FE_LINK_INTERNAL);

	entity = fe_scope_entity(&unit.ctx, "x");
	CHECK(entity != NULL);
	if (entity != NULL)
		CHECK_U64(entity->linkage, FE_LINK_INTERNAL);

	symbol = fe_scope_lookup(&unit.ctx, "f");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->linkage, FE_LINK_EXTERNAL);

	symbol = fe_scope_lookup(&unit.ctx, "g");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->linkage, FE_LINK_INTERNAL);

	symbol = fe_scope_lookup(&unit.ctx, "ext");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->linkage, FE_LINK_EXTERNAL);
		CHECK_U64(symbol->tentative, 1);
		CHECK_U64(symbol->defined, 0);
	}

	symbol = fe_scope_lookup(&unit.ctx, "c");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->defined, 1);
		CHECK_U64(symbol->has_initializer, 1);
		CHECK_U64(symbol->tentative, 0);
	}

	fe_test_close(&unit);

	/* One name cannot be both internal and external. */
	CHECK_U64(errors_of("extern int y;\nstatic int y;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("static int w;\nint w;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("register int r;\n", FE_TEST_SYNTAX_ONLY), 1);

	/* A declaration inside a block with extern is the same entity as the file's. */
	status = open_unit(&unit, "int z;\nextern int z;\nint plain;\nstatic int fixed;\nint f2(void);\nextern int z2;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	file_symbol = fe_scope_lookup(&unit.ctx, "z");
	CHECK(file_symbol != NULL);
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	symbol = fe_scope_lookup(&unit.ctx, "z");
	CHECK(symbol != NULL);
	if (symbol != NULL && file_symbol != NULL) {
		CHECK(symbol != file_symbol);
		CHECK(symbol->entity == file_symbol->entity);
		CHECK_U64(symbol->linkage, FE_LINK_EXTERNAL);
	}

	/* Without extern a block's object has no linkage and is an automatic object; static has none either. */
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	symbol = fe_scope_lookup(&unit.ctx, "plain");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->linkage, FE_LINK_NONE);
		CHECK_U64(symbol->defined, 1);
	}

	CHECK_U64(locals.count, 1);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	symbol = fe_scope_lookup(&unit.ctx, "fixed");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->linkage, FE_LINK_NONE);
		CHECK_U64(symbol->storage, FE_SC_STATIC);
	}

	CHECK_U64(locals.count, 1);

	/* A function declared in a block has external linkage. */
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	symbol = fe_scope_lookup(&unit.ctx, "f2");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->kind, FE_SYM_FUNCTION);
		CHECK_U64(symbol->linkage, FE_LINK_EXTERNAL);
	}

	/* The entity of a name first declared in a block is known after the block. */
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	fe_scope_pop(&unit.ctx);
	CHECK(fe_scope_entity(&unit.ctx, "z2") != NULL);
	CHECK(fe_scope_lookup(&unit.ctx, "z2") == NULL);
	CHECK_U64(fe_test_error_count(&unit), 0);
	zc_vec_free(&locals);
	fe_test_close(&unit);

	/* A declaration in a block that disagrees with a later one in the file is an error. */
	status = open_unit(&unit, "extern int z2;\ndouble z2;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	fe_scope_pop(&unit.ctx);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	zc_vec_free(&locals);
	fe_test_close(&unit);

	/* A static function cannot be declared in a block, and an extern object there cannot have an initializer. */
	status = open_unit(&unit, "static int f(void);\nextern int e = 1;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 2);
	zc_vec_free(&locals);
	fe_test_close(&unit);
}

/* Checks decl redeclaration. */
static void
test_decl_redeclaration(void)
{
	struct fe_test_unit unit;
	int status;

	/* Two tentative definitions are fine, and a definition after one is fine. */
	CHECK_U64(errors_of("int a;\nint a;\nint a = 3;\n", FE_TEST_SYNTAX_ONLY), 0);

	/* Two definitions, a repeated typedef and a conflicting type are one error each. */
	CHECK_U64(errors_of("int b = 1;\nint b = 2;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("typedef int T;\ntypedef int T;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int c;\nchar c;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int f(int);\nint f(long);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int d;\nint d(void);\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("typedef int e;\nint e;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum { k };\nint k;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("int const m;\nint m;\n", FE_TEST_SYNTAX_ONLY), 1);

	/* A prototype and a declaration without one agree, and the composite type has the prototype. */
	status = open_unit(&unit, "int f(int);\nint f();\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "f", "function(int) returning int");
	fe_test_close(&unit);

	/* An array of unknown length is completed by a later declaration. */
	status = open_unit(&unit, "extern int arr[];\nextern int arr[3];\nint (*fn)();\nint (*fn)(int);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "arr", "array[3] of int");
	check_type(&unit, "fn", "pointer to function(int) returning int");
	fe_test_close(&unit);

	/* Several initialized declarators in a row are read through their initializers. */
	status = open_unit(&unit, "int p = 1, q = (2, 3), *r = &p, s[2] = { 1, 2 }, t = sizeof(int);\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "r", "pointer to int");
	check_type(&unit, "s", "array[2] of int");
	check_type(&unit, "t", "int");
	fe_test_close(&unit);
}

/* Checks decl tags scope. */
static void
test_decl_tags_scope(void)
{
	struct fe_test_unit unit;
	struct zc_vec locals;
	const struct fe_record *outer;
	const struct fe_record *inner;
	int status;

	/* A struct defined in an inner block is a different type from the incomplete one outside. */
	status = open_unit(&unit, "struct S;\nstruct S { int a; } t;\nstruct S *p;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	outer = tag_record_of(&unit, "S");
	CHECK(outer != NULL);
	if (outer != NULL)
		CHECK_U64(outer->complete, 0);

	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	inner = tag_record_of(&unit, "S");
	CHECK(inner != NULL);
	if (inner != NULL && outer != NULL) {
		CHECK(inner != outer);
		CHECK_U64(inner->complete, 1);
	}

	fe_scope_pop(&unit.ctx);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(tag_record_of(&unit, "S") == outer);
	if (outer != NULL)
		CHECK_U64(outer->complete, 0);

	zc_vec_free(&locals);
	fe_test_close(&unit);

	/* "struct S;" in an inner scope declares a new incomplete type that hides the complete one outside. */
	status = open_unit(&unit, "struct S { int a; };\nstruct S;\nstruct S *q;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	outer = tag_record_of(&unit, "S");
	CHECK(outer != NULL);
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	status = fe_parse_block_declaration(&unit.ctx, &locals);
	CHECK_I64(status, 0);
	inner = tag_record_of(&unit, "S");
	CHECK(inner != NULL);
	if (inner != NULL && outer != NULL) {
		CHECK(inner != outer);
		CHECK_U64(inner->complete, 0);
		CHECK_U64(outer->complete, 1);
	}

	fe_scope_pop(&unit.ctx);
	CHECK(tag_record_of(&unit, "S") == outer);
	CHECK_U64(fe_test_error_count(&unit), 0);
	zc_vec_free(&locals);
	fe_test_close(&unit);

	/* A struct and its later completion are the same type. */
	status = open_unit(&unit, "struct N *head;\nstruct N { struct N *next; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	outer = tag_record_of(&unit, "N");
	CHECK(outer != NULL);
	if (outer != NULL)
		CHECK_U64(outer->complete, 1);

	check_type(&unit, "head", "pointer to struct N");
	fe_test_close(&unit);

	/* A reference to an enumeration before its definition, and the wrong kind of tag, are errors. */
	CHECK_U64(errors_of("enum E x;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct T { int a; };\nunion T u;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum E { A };\nstruct E s;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct T { int a; };\nstruct T { int b; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("enum E { A };\nenum E v;\n", FE_TEST_SYNTAX_ONLY), 0);

	/* A struct declared in a parameter list does not leave it. */
	status = open_unit(&unit, "void f(struct Q *p);\nstruct Q *later;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

#if FE_DECL_TEST_BODIES
	/* The same through a function body. */
	status = open_unit(&unit, "struct S;\nvoid g(void) { struct S { int a; } t; }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	outer = tag_record_of(&unit, "S");
	CHECK(outer != NULL);
	if (outer != NULL)
		CHECK_U64(outer->complete, 0);

	fe_test_close(&unit);
#endif
}

/*
 * Checks that a declaration cut off by the end of the input is reported at the end of the last line.
 */
static void
test_decl_missing_semicolon_at_end(void)
{
	check_one_error("int x", "test.c:1:6: error: expected ';' after the declaration");
	check_one_error("int x\n", "test.c:1:6: error: expected ';' after the declaration");
	check_one_error("int y;\nint x\n\n", "test.c:3:1: error: expected ';' after the declaration");
}

/*
 * Checks that a definition of a tag inside its own member or enumerator list is an error, and that the forms that only name the tag, or define it in an inner scope, are not.
 */
static void
test_decl_nested_redefinition(void)
{
	check_one_error("struct s { struct s { int a; } m; };\n", "nested redefinition of 'struct s'");
	check_one_error("union u { union u { int a; } m; };\n", "nested redefinition of 'union u'");
	check_one_error("struct s;\nstruct s { struct s { int a; } m; };\n", "nested redefinition of 'struct s'");
	check_one_error("struct s { int a[sizeof(struct s { int b; })]; };\n", "nested redefinition of 'struct s'");
	check_one_error("struct s { struct t { struct s { int a; } n; } m; };\n", "nested redefinition of 'struct s'");
	check_one_error("void f(struct s { struct s { int a; } m; } x);\n", "nested redefinition of 'struct s'");
	check_one_error("void f(void) { struct s { struct s { int a; } m; } x; }\n", "nested redefinition of 'struct s'");
	check_one_error("enum e { A = sizeof(enum e { B }) };\n", "nested redefinition of 'enum e'");
	check_one_error("struct s { struct s { int a; } m; };\nint x[sizeof(struct s) == sizeof(int) ? 1 : -1];\n", "nested redefinition of 'struct s'");
	CHECK_U64(errors_of("struct s { struct s { int a; } m; };\nstruct s { int b; };\n", FE_TEST_NO_CODEGEN), 2);
	CHECK_U64(errors_of("struct s { int a; };\nvoid f(void) { struct s { struct s *p; } x; }\n", FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(errors_of("struct s { struct s *p; struct s *q[2]; };\n", FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(errors_of("struct s { int (*f)(struct s { int a; } *); };\n", FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(errors_of("struct s { int a; };\nvoid f(void) { struct s { int b[sizeof(struct s *)]; } x; }\n", FE_TEST_NO_CODEGEN), 0);
}

/* Checks decl attributes syntax. */
static void
test_decl_attributes_syntax(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct fe_record *record;
	int status;

	/* An attribute may stand among the declaration specifiers, before or after the type, and after the declarator. */
	status = open_unit(&unit,
	                   "int __attribute__((unused)) a;\n"
	                   "int b __attribute__((unused));\n"
	                   "__attribute__((unused)) int c;\n"
	                   "static __attribute__((unused)) int d;\n"
	                   "const int __attribute__((unused)) e;\n"
	                   "int *__attribute__((unused)) f;\n"
	                   "int g[3] __attribute__((unused));\n"
	                   "int h __attribute__((unused)), i __attribute__((unused));\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	check_type(&unit, "a", "int");
	check_type(&unit, "b", "int");
	check_type(&unit, "c", "int");
	check_type(&unit, "d", "int");
	check_type(&unit, "e", "const int");
	check_type(&unit, "f", "pointer to int");
	check_type(&unit, "g", "array[3] of int");
	check_type(&unit, "h", "int");
	check_type(&unit, "i", "int");
	fe_test_close(&unit);

	/* On a tag the attribute stands right after the keyword or after the closing brace and reaches the record. */
	status = open_unit(&unit,
	                   "struct __attribute__((packed)) P { char c; int i; };\n"
	                   "struct Q { char c; } __attribute__((aligned(8)));\n"
	                   "union __attribute__((__aligned__(16))) U { char c; };\n"
	                   "struct __attribute__((packed)) N;\n"
	                   "struct R { int i; } __attribute__((packed)) r;\n"
	                   "enum E { A } __attribute__((unused)) e;\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	record = tag_record_of(&unit, "P");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_I64(record->packed, 1);
		CHECK_U64(record->size, 5);
	}

	record = tag_record_of(&unit, "Q");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->forced_align, 8);
		CHECK_U64(record->size, 8);
	}

	record = tag_record_of(&unit, "U");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_U64(record->forced_align, 16);

	record = tag_record_of(&unit, "R");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_I64(record->packed, 1);

	fe_test_close(&unit);

	/* A function declarator takes the attribute after its parameter list and before the semicolon, and before the declarator. */
	status = open_unit(&unit,
	                   "void f(void) __attribute__((noreturn));\n"
	                   "__attribute__((noreturn)) void g(void);\n"
	                   "void __attribute__((__noreturn__)) h(void);\n"
	                   "void (*__attribute__((unused)) fp)(void);\n"
	                   "int k(int a __attribute__((unused)), int b);\n"
	                   "void m(void) __attribute__((weak)), n(void) __attribute__((used));\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	check_type(&unit, "f", "function(void) returning void");
	check_type(&unit, "g", "function(void) returning void");
	check_type(&unit, "h", "function(void) returning void");
	check_type(&unit, "fp", "pointer to function(void) returning void");
	check_type(&unit, "k", "function(int, int) returning int");
	symbol = fe_scope_lookup(&unit.ctx, "f");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->is_noreturn, 1);

	symbol = fe_scope_lookup(&unit.ctx, "g");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->is_noreturn, 1);

	symbol = fe_scope_lookup(&unit.ctx, "h");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->is_noreturn, 1);

	symbol = fe_scope_lookup(&unit.ctx, "m");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->attrs.weak, 1);
		CHECK_I64(symbol->attrs.used, 0);
	}

	symbol = fe_scope_lookup(&unit.ctx, "n");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->attrs.weak, 0);
		CHECK_I64(symbol->attrs.used, 1);
	}

	fe_test_close(&unit);

	/* An attribute list may be given more than once and with more than one attribute; the spellings with underscores are the same. */
	status = open_unit(&unit,
	                   "int a __attribute__((weak)) __attribute__((used));\n"
	                   "int b __attribute__((weak, used, aligned(8)));\n"
	                   "int c __attribute((weak));\n"
	                   "int d __attribute__((__weak__, __used__));\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	symbol = fe_scope_lookup(&unit.ctx, "a");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->attrs.weak, 1);
		CHECK_I64(symbol->attrs.used, 1);
	}

	symbol = fe_scope_lookup(&unit.ctx, "b");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->attrs.weak, 1);
		CHECK_I64(symbol->attrs.used, 1);
		CHECK_U64(symbol->attrs.aligned, 8);
	}

	symbol = fe_scope_lookup(&unit.ctx, "c");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->attrs.weak, 1);

	symbol = fe_scope_lookup(&unit.ctx, "d");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->attrs.weak, 1);
		CHECK_I64(symbol->attrs.used, 1);
	}

	fe_test_close(&unit);

	/* An attribute on a typedef reaches the typedef's symbol, and its aligned sets the alignment of the type, which is still int. */
	status = open_unit(&unit, "typedef int __attribute__((aligned(8))) t8;\nt8 x;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	check_type(&unit, "x", "int");
	symbol = fe_scope_lookup(&unit.ctx, "t8");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->attrs.aligned, 8);
		CHECK_U64(fe_type_align(&unit.ctx, symbol->type), 8);
	}

	symbol = fe_scope_lookup(&unit.ctx, "x");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(fe_type_align(&unit.ctx, symbol->type), 8);
		CHECK_U64(fe_type_size(&unit.ctx, symbol->type, NULL), 4);
	}

	fe_test_close(&unit);

	/* A block-scope declaration takes attributes in the same places. */
	CHECK_U64(errors_of("void f(void) { int a __attribute__((unused)); __attribute__((unused)) int b; static int c __attribute__((used)); }\n", FE_TEST_SYNTAX_ONLY), 0);

	/* An attribute is allowed on the members of a tag, and on a declaration after the members. */
	CHECK_U64(errors_of("struct S { int a __attribute__((aligned(8))); char b __attribute__((unused)); };\n", FE_TEST_SYNTAX_ONLY), 0);

	/* A list that is not closed or that has no name is an error, and the declaration after it is still read. */
	status = open_unit(&unit, "int a __attribute__((unused;\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK(fe_test_error_count(&unit) >= 1);
	check_type(&unit, "after", "int");
	fe_test_close(&unit);
	CHECK(errors_of("int a __attribute__(unused);\n", FE_TEST_SYNTAX_ONLY) >= 1);
}

/*
 * Checks the aligned attribute of a typedef, which sets the alignment of the
 * type it names, lower or higher than the natural one.
 *
 * Values referenced: every expected number is what GCC 14 gives for the same
 * declarations with -m32 (i386) and -m64 (x86_64), printed by _Alignof and
 * offsetof; a false check is an array of size -1.
 */
static void
test_decl_typedef_aligned(void)
{
	static const char declarations[] =
		"typedef int I16 __attribute__((aligned(16)));\n"
		"typedef double D2 __attribute__((aligned(2)));\n"
		"typedef long long L8 __attribute__((aligned(8)));\n"
		"typedef int __attribute__((aligned(8))) T8;\n"
		"typedef const int CI16 __attribute__((aligned(16)));\n"
		"struct S8 { double d; };\n"
		"typedef struct S8 S2 __attribute__((aligned(2)));\n"
		"typedef struct __attribute__((aligned(4))) { double d; } SA4;\n"
		"typedef D2 D4 __attribute__((aligned(4)));\n"
		"typedef double DA2[2] __attribute__((aligned(2)));\n";
	static const char objects[] =
		"typedef int IM __attribute__((aligned));\n"
		"struct A { char c; I16 x; } a;\n"
		"struct B { char c; D2 d; } b;\n"
		"struct C { char c; L8 l; } c;\n"
		"struct D { char c; S2 s; } d;\n"
		"struct E { char c; const I16 x; } e;\n"
		"struct F { char c; DA2 a; } f;\n"
		"struct __attribute__((packed)) P { char c; I16 x; } p;\n"
		"struct H { char c; T8 t; } h;\n";
	static const char more_objects[] =
		"struct J { char c; D4 d; } j;\n"
		"struct K { char c; SA4 s; } k;\n"
		"I16 gi; D2 gd; L8 gl;\n";
	static const struct {
		const char *target;
		const char *condition;
	} cases[] = {
		{ "x86_64", "_Alignof(I16) == 16 && sizeof(I16) == 4" },
		{ "x86_64", "_Alignof(D2) == 2 && __alignof__(D2) == 2" },
		{ "x86_64", "_Alignof(L8) == 8 && _Alignof(T8) == 8" },
		{ "x86_64", "_Alignof(CI16) == 16 && _Alignof(const I16) == 16" },
		{ "x86_64", "_Alignof(S2) == 2 && _Alignof(SA4) == 8 && _Alignof(D4) == 4" },
		{ "x86_64", "_Alignof(DA2) == 2 && _Alignof(IM) == 16" },
		{ "x86_64", "__builtin_offsetof(struct A, x) == 16 && sizeof(struct A) == 32 && _Alignof(struct A) == 16" },
		{ "x86_64", "__builtin_offsetof(struct B, d) == 2 && sizeof(struct B) == 10 && _Alignof(struct B) == 2" },
		{ "x86_64", "__builtin_offsetof(struct C, l) == 8 && sizeof(struct C) == 16" },
		{ "x86_64", "__builtin_offsetof(struct D, s) == 2 && sizeof(struct D) == 10" },
		{ "x86_64", "__builtin_offsetof(struct E, x) == 16 && __builtin_offsetof(struct F, a) == 2 && sizeof(struct F) == 18" },
		{ "x86_64", "__builtin_offsetof(struct P, x) == 1 && sizeof(struct P) == 5" },
		{ "x86_64", "__builtin_offsetof(struct H, t) == 8 && __builtin_offsetof(struct J, d) == 4 && __builtin_offsetof(struct K, s) == 8" },
		{ "x86_64", "__alignof__(gi) == 16 && __alignof__(gd) == 2 && __alignof__(gl) == 8" },
		{ "i386", "_Alignof(I16) == 16 && sizeof(I16) == 4" },
		{ "i386", "_Alignof(D2) == 2 && __alignof__(D2) == 2" },
		{ "i386", "_Alignof(L8) == 8 && __alignof__(L8) == 8 && _Alignof(T8) == 8" },
		{ "i386", "_Alignof(CI16) == 16 && _Alignof(const I16) == 16" },
		{ "i386", "_Alignof(S2) == 2 && _Alignof(SA4) == 4 && _Alignof(D4) == 4" },
		{ "i386", "_Alignof(DA2) == 2 && _Alignof(IM) == 16" },
		{ "i386", "__builtin_offsetof(struct A, x) == 16 && sizeof(struct A) == 32 && _Alignof(struct A) == 16" },
		{ "i386", "__builtin_offsetof(struct B, d) == 2 && sizeof(struct B) == 10 && _Alignof(struct B) == 2" },
		{ "i386", "__builtin_offsetof(struct C, l) == 8 && sizeof(struct C) == 16" },
		{ "i386", "__builtin_offsetof(struct D, s) == 2 && sizeof(struct D) == 10" },
		{ "i386", "__builtin_offsetof(struct E, x) == 16 && __builtin_offsetof(struct F, a) == 2 && sizeof(struct F) == 18" },
		{ "i386", "__builtin_offsetof(struct P, x) == 1 && sizeof(struct P) == 5" },
		{ "i386", "__builtin_offsetof(struct H, t) == 8 && __builtin_offsetof(struct J, d) == 4 && __builtin_offsetof(struct K, s) == 4" },
		{ "i386", "__alignof__(gi) == 16 && __alignof__(gd) == 2 && __alignof__(gl) == 8" }
	};
	struct fe_test_unit unit;
	char source[4096];
	unsigned long errors;
	size_t index;
	uint32_t number;
	int status;

	/* Each condition is checked in a unit of its own, on its target. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		sprintf(source, "%s%s%stypedef char check[(%s) ? 1 : -1];\n", declarations, objects, more_objects, cases[index].condition);
		status = fe_test_open(&unit, cases[index].target, source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		/* The unit opens as C90; _Alignof needs C17, so the standard is changed and the lexer made again before the first token. */
		unit.options.standard = FE_STD_C17;
		unit.pp_options.standard = PP_STD_C17;
		fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
		fe_test_parse(&unit);
		errors = fe_test_error_count(&unit);
		fe_test_close(&unit);
		CHECK_U64(errors, 0);
		if (errors != 0)
			printf("  typedef aligned case %s: %s\n", cases[index].target, cases[index].condition);
	}

	/* An array of elements whose size is not a multiple of their alignment is refused, as GCC and clang do. */
	CHECK_U64(errors_of("typedef int I8 __attribute__((aligned(8)));\nI8 y[2];\n", 0), 1);
	CHECK_U64(errors_of("typedef char C2[3] __attribute__((aligned(2)));\nC2 x[2];\n", 0), 1);
	CHECK_U64(errors_of("typedef int I4 __attribute__((aligned(4)));\nI4 z[2];\ntypedef double D2 __attribute__((aligned(2)));\nD2 w[3];\n", 0), 0);
	CHECK_U64(errors_of("typedef int I8 __attribute__((aligned(8)));\nI8 *p; I8 q; struct { I8 a; } s[2];\n", 0), 0);

	/* An aligned object of the type is defined at the type's alignment. */
	status = fe_test_open(&unit, "x86_64", "typedef int I16 __attribute__((aligned(16)));\nI16 g = 1;\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		number = ir_symbol_find(&unit.module, "g");
		CHECK(number != IR_NONE);
		if (number != IR_NONE)
			CHECK_U64(ir_symbol_at(&unit.module, number)->align, 16);

		fe_test_close(&unit);
	}
}

/*
 * Checks the packed and aligned attributes of a member, written among its
 * specifiers, after its declarator or after the width of a bit-field.
 *
 * Values referenced: every expected number is what GCC 14 gives for the same
 * declarations on x86_64, i386, aarch64, riscv64 and powerpc; a false check
 * is an array of size -1.
 */
static void
test_decl_member_packed(void)
{
	static const char members[] =
		"struct T4 { int i; };\n"
		"struct A { char c; int x __attribute__((packed)); };\n"
		"struct B { char c; __attribute__((packed)) int x; };\n"
		"struct C { char c; int __attribute__((packed)) x; };\n"
		"struct D { char c; int x __attribute__((packed, aligned(2))); };\n"
		"struct F { char c; int a, x __attribute__((packed)); };\n";
	static const char more_members[] =
		"struct G { char c; struct T4 x __attribute__((packed)); char d; };\n"
		"struct I { char c; __attribute__((aligned(8))) int x; };\n"
		"struct M { char c; int x[] __attribute__((packed)); };\n"
		"union U { char c; int x __attribute__((packed)); };\n"
		"struct BA { char c; int b:4 __attribute__((packed)); };\n"
		"struct BB { char c; int b:28 __attribute__((packed)); char d; };\n";
	static const char bitfields[] =
		"struct BE { char c; int :28 __attribute__((packed)); char d; };\n"
		"struct BH { short s; int a:4, b:28 __attribute__((packed)); };\n"
		"struct BK { char c; int b:4 __attribute__((aligned(4))); };\n"
		"struct BL { char c; int a:4; int b:4 __attribute__((aligned(2))); };\n"
		"struct BP { char c; int b:4 __attribute__((packed, aligned(2))); };\n"
		"union BU { char c; int b:4 __attribute__((aligned(8))); };\n";
	static const char *const targets[] = { "x86_64", "i386", "arm64", "riscv64", "ppc32" };
	static const char *const conditions[] = {
		"__builtin_offsetof(struct A, x) == 1 && sizeof(struct A) == 5 && _Alignof(struct A) == 1",
		"__builtin_offsetof(struct B, x) == 1 && __builtin_offsetof(struct C, x) == 1 && sizeof(struct C) == 5",
		"__builtin_offsetof(struct D, x) == 2 && sizeof(struct D) == 6 && _Alignof(struct D) == 2",
		"__builtin_offsetof(struct F, x) == 8 && sizeof(struct F) == 12 && _Alignof(struct F) == 4",
		"__builtin_offsetof(struct G, x) == 1 && __builtin_offsetof(struct G, d) == 5 && sizeof(struct G) == 6",
		"__builtin_offsetof(struct I, x) == 8 && sizeof(struct I) == 16",
		"__builtin_offsetof(struct M, x) == 1 && sizeof(struct M) == 1 && sizeof(union U) == 4 && _Alignof(union U) == 1",
		"sizeof(struct BA) == 2 && _Alignof(struct BA) == 1 && sizeof(struct BB) == 6 && _Alignof(struct BB) == 1",
		"sizeof(struct BE) == 6 && sizeof(struct BH) == 8 && _Alignof(struct BH) == 4",
		"sizeof(struct BK) == 8 && _Alignof(struct BK) == 4 && sizeof(struct BL) == 4",
		"sizeof(struct BP) == 4 && _Alignof(struct BP) == 2 && sizeof(union BU) == 8 && _Alignof(union BU) == 8"
	};
	struct fe_test_unit unit;
	char source[4096];
	unsigned long errors;
	size_t target;
	size_t index;
	int status;

	/* Each condition is checked in a unit of its own, on each target. */
	for (target = 0; target < ZC_COUNTOF(targets); target++) {
		for (index = 0; index < ZC_COUNTOF(conditions); index++) {
			sprintf(source, "%s%s%stypedef char check[(%s) ? 1 : -1];\n", members, more_members, bitfields, conditions[index]);
			status = fe_test_open(&unit, targets[target], source, 0);
			CHECK_I64(status, 0);
			if (status != 0)
				continue;

			/* _Alignof and the flexible array member need C17, so the standard is changed and the lexer made again before the first token. */
			unit.options.standard = FE_STD_C17;
			unit.pp_options.standard = PP_STD_C17;
			fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
			fe_test_parse(&unit);
			errors = fe_test_error_count(&unit);
			fe_test_close(&unit);
			CHECK_U64(errors, 0);
			if (errors != 0)
				printf("  member packed case %s: %s\n", targets[target], conditions[index]);
		}
	}
}

/*
 * Checks the packed and aligned attributes of the gnu prefix on members, tags,
 * typedefs and objects, which mean what the same names mean in __attribute__.
 *
 * Values referenced: every expected number is what GCC 14 and clang 19 give for
 * the same declarations on x86_64, except the size of N, which is GCC's (clang
 * gives 5); a false check is an array of size -1.
 */
static void
test_decl_member_gnu_attr(void)
{
	static const char members[] =
		"struct A { char c; [[gnu::packed]] int x; };\n"
		"struct B { char c; int x [[gnu::packed]]; };\n"
		"struct D { char c; [[gnu::aligned(8)]] int x; };\n"
		"struct E { char c; int x [[gnu::aligned(8)]]; };\n"
		"struct F { char c; [[__gnu__::__packed__]] int x; };\n"
		"struct [[gnu::packed]] G { char c; int x; };\n";
	static const char more_members[] =
		"struct I { char c; [[gnu::aligned]] int x; };\n"
		"struct J { char c; [[gnu::packed, gnu::aligned(2)]] int x; };\n"
		"typedef int T8 [[gnu::aligned(8)]];\n"
		"struct L { char c; T8 x; };\n"
		"enum [[gnu::packed]] P { P0 };\n"
		"struct [[gnu::aligned(16)]] M;\n"
		"struct M { int a; };\n"
		"struct [[gnu::packed]] N;\n"
		"struct N { char c; int x; };\n";
	static const char *const conditions[] = {
		"__builtin_offsetof(struct A, x) == 1 && sizeof(struct A) == 5 && _Alignof(struct A) == 1",
		"__builtin_offsetof(struct B, x) == 1 && sizeof(struct B) == 5",
		"__builtin_offsetof(struct D, x) == 8 && sizeof(struct D) == 16 && _Alignof(struct D) == 8",
		"__builtin_offsetof(struct E, x) == 8 && sizeof(struct E) == 16 && _Alignof(struct E) == 8",
		"__builtin_offsetof(struct F, x) == 1 && sizeof(struct F) == 5",
		"__builtin_offsetof(struct G, x) == 1 && sizeof(struct G) == 5 && _Alignof(struct G) == 1",
		"__builtin_offsetof(struct I, x) == 16 && sizeof(struct I) == 32 && _Alignof(struct I) == 16",
		"__builtin_offsetof(struct J, x) == 2 && sizeof(struct J) == 6 && _Alignof(struct J) == 2",
		"__builtin_offsetof(struct L, x) == 8 && sizeof(struct L) == 16 && _Alignof(struct L) == 8",
		"sizeof(enum P) == 1",
		"_Alignof(struct M) == 16 && sizeof(struct M) == 16",
		"sizeof(struct N) == 8 && _Alignof(struct N) == 4"
	};
	struct fe_test_unit unit;
	char source[2048];
	unsigned long errors;
	size_t index;
	int status;

	/* Each condition is checked in a unit of its own. */
	for (index = 0; index < ZC_COUNTOF(conditions); index++) {
		sprintf(source, "%s%stypedef char check[(%s) ? 1 : -1];\n", members, more_members, conditions[index]);
		status = fe_test_open(&unit, "x86_64", source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		/* _Alignof needs C17, so the standard is changed and the lexer made again before the first token. */
		unit.options.standard = FE_STD_C23;
		unit.pp_options.standard = PP_STD_C23;
		fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
		fe_test_parse(&unit);
		errors = fe_test_error_count(&unit);
		fe_test_close(&unit);
		CHECK_U64(errors, 0);
		if (errors != 0)
			printf("  gnu attribute case: %s\n", conditions[index]);
	}
}

/* Checks decl recovery. */
static void
test_decl_recovery(void)
{
	struct fe_test_unit unit;
	int status;

	/* After a declaration that declares nothing and one with an empty initializer the later ones are still read. */
	status = open_unit(&unit, "int ; int x; int y = ; int z;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_U64(unit.diag.warning_count, 1);
	check_type(&unit, "x", "int");
	check_type(&unit, "z", "int");
	fe_test_close(&unit);

	/* A missing semicolon is one error, and the next declaration is read. */
	status = open_unit(&unit, "int a b; int c;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	check_type(&unit, "c", "int");
	fe_test_close(&unit);

	/* The semicolon of a damaged declaration is dropped with it, so it is not read as a declaration of its own. */
	CHECK_U64(warnings_of("int a b; int c;\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC), 0);

	/* A closing brace with nothing open is one error and does not stop the reading. */
	status = open_unit(&unit, "int a;\n}\nint b;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	check_type(&unit, "b", "int");
	fe_test_close(&unit);

	/* A damaged declarator list is skipped to its semicolon. */
	status = open_unit(&unit, "int *, ;\nint k;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, -1);
	check_type(&unit, "k", "int");
	fe_test_close(&unit);

	/* A damaged struct member is skipped, the rest of the declaration is read. */
	status = open_unit(&unit, "struct S { int a; float : 3 : ; int b; } s; int after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, -1);
	check_type(&unit, "after", "int");
	fe_test_close(&unit);

	/* A source with no declaration is an extension, which only -pedantic mentions. */
	CHECK_U64(errors_of("", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("", FE_TEST_SYNTAX_ONLY), 0);

	/* A stray semicolon at file scope is harmless. */
	CHECK_U64(errors_of(";\nint a;\n;\n", FE_TEST_SYNTAX_ONLY), 0);
}

/*
 * Checks the declarations that have no effect: one that declares nothing, and
 * attributes with nothing to apply to.
 *
 * Expectations: [C17] 6.7p2 (a declaration declares at least a declarator, a
 * tag, or the members of an enumeration), 6.7.4p2 (inline and _Noreturn are
 * for a function), 6.9p2 (no auto or register at file scope); a diagnostic is
 * all a constraint asks for, and gcc and clang warn.
 */
static void
test_decl_idle(void)
{
	static const char *const idle[] = {
		"int;\n",
		"typedef int T;\nT;\n",
		"typedef int T;\nvoid f(void) { T; }\n",
		"typedef int T;\nvoid f(void) { int a; a = 0; T; }\n",
		"typedef struct s { int a; } T;\nT;\n",
		"typedef struct s { int a; } T;\nvoid f(void) { T; }\n",
		"typedef enum { A } T;\nvoid f(void) { T; }\n",
		"struct s { int a; };\nvoid f(void) { __typeof__(struct s); }\n",
		"void f(void) { int; }\n",
		"void f(void) { register int; }\n",
		"void f(void) { static; }\n",
		"extern;\n",
		"typedef int;\n",
		"__attribute__((unused)) int;\n",
		"__attribute__((unused));\n",
		"__attribute__((aligned(16))) __attribute__((weak));\n",
		"__attribute__((fallthrough));\n",
		"__extension__ __attribute__((unused));\n",
		"int x; __attribute__((visibility(\"hidden\"))); int y;\n"
	};
	static const char *const wrong[] = {
		"inline;\n",
		"inline int;\n",
		"void f(void) { inline int; }\n",
		"inline struct s { int a; };\n",
		"_Noreturn int;\n",
		"auto;\n",
		"register int;\n",
		"short char;\n"
	};
	unsigned long warnings;
	unsigned long errors;
	size_t index;

	/* Each is one warning, one error with -pedantic-errors, and nothing in a system header. */
	for (index = 0; index < ZC_COUNTOF(idle); index++) {
		diagnostics_of(idle[index], 0, FE_STD_C17, 0, &warnings, &errors);
		CHECK_U64(errors, 0);
		CHECK_U64(warnings, 1);
		if (errors != 0 || warnings != 1)
			printf("  idle declaration: %s\n", idle[index]);

		diagnostics_of(idle[index], 0, FE_STD_C17, 1, &warnings, &errors);
		CHECK_U64(errors, 1);
	}

	diagnostics_of("# 1 \"a.h\" 1 3\nint;\ntypedef int T;\nT;\n__attribute__((unused));\n", 0, FE_STD_C17, 0, &warnings, &errors);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* A specifier that only a declarator, or no declaration at file scope, can have is an error. */
	for (index = 0; index < ZC_COUNTOF(wrong); index++) {
		diagnostics_of(wrong[index], 0, FE_STD_C17, 0, &warnings, &errors);
		CHECK(errors >= 1);
		if (errors == 0)
			printf("  wrong declaration: %s\n", wrong[index]);
	}
}

/* Checks decl anonymous flexible. */
static void
test_decl_anonymous_flexible(void)
{
	struct fe_test_unit unit;
	const struct fe_record *record;
	const struct fe_member *member;
	uint64_t offset;
	int status;

	/* An unnamed union member: the enclosing struct has three members and finds the inner names. */
	status = open_unit(&unit, "struct S { int a; union { int b; float c; }; int d; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	record = tag_record_of(&unit, "S");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->member_count, 3);
		CHECK_STR(record->members[0].name, "a");
		CHECK(record->members[1].name == NULL);
		CHECK_U64(record->members[1].is_anonymous, 1);
		CHECK_STR(record->members[2].name, "d");
		member = fe_record_find_member(record, "c", &offset);
		CHECK(member != NULL);
		CHECK_U64(offset, 4);
		member = fe_record_find_member(record, "d", &offset);
		CHECK(member != NULL);
		CHECK_U64(offset, 8);
	}

	fe_test_close(&unit);

	/* A struct with a tag in a member position declares only the tag, with a warning. */
	status = open_unit(&unit, "struct T { int a; struct U { int x; }; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 1);
	record = tag_record_of(&unit, "T");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_U64(record->member_count, 1);

	CHECK(tag_record_of(&unit, "U") != NULL);
	fe_test_close(&unit);

	/* A flexible array member at the end of a struct that has another member. */
	status = open_unit(&unit, "struct D { int n; char name[]; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	record = tag_record_of(&unit, "D");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->member_count, 2);
		CHECK_U64(record->members[1].is_flexible, 1);
		CHECK_U64(record->members[0].is_flexible, 0);
		CHECK_U64(record->has_flexible_member, 1);
		CHECK_U64(record->size, 4);
	}

	fe_test_close(&unit);

	/* A flexible member that is not last, alone, in a union, or whose struct is an array element: one error each. */
	CHECK_U64(errors_of("struct E { char name[]; int n; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct F { char name[]; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("union G { int n; char name[]; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct D { int n; char name[]; };\nstruct D a[2];\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct S2 { int b; union { int b; }; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct S3 { union { int b; }; int b; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct S4 { union { int b; }; struct { int b; }; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct H { int n; int tail[3]; };\n", FE_TEST_SYNTAX_ONLY), 0);

	/* A struct that has a flexible member as a member of another struct is common and only warned about. */
	status = open_unit(&unit, "struct D { int n; char name[]; };\nstruct W { int k; struct D d; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 1);
	fe_test_close(&unit);

	/* The unnamed member's names are found through two levels. */
	status = open_unit(&unit, "struct N { int a; struct { int b; union { int c; char d; }; }; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	record = tag_record_of(&unit, "N");
	CHECK(record != NULL);
	if (record != NULL) {
		member = fe_record_find_member(record, "d", &offset);
		CHECK(member != NULL);
		CHECK_U64(offset, 8);
	}

	fe_test_close(&unit);
}

/* Checks bit-fields of types other than int (C99 6.7.2.1p4, C17 6.7.2.1p5). */
static void
test_decl_bitfield_types(void)
{
	struct fe_test_unit unit;
	const struct fe_record *record;
	unsigned long warnings;
	unsigned long errors;
	unsigned index;
	int status;

	/* The integer types, a qualified one, a typedef and an enum make bit-fields. */
	status = open_unit(&unit,
	    "typedef unsigned char u8;\n"
	    "enum E { E0, E1 };\n"
	    "struct T { unsigned char a : 4; short b : 3; long c : 5; long long d : 40; enum E e : 2; const unsigned short f : 9; u8 g : 4; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	record = tag_record_of(&unit, "T");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->member_count, 7);
		for (index = 0; index < record->member_count && index < 7; index++)
			CHECK_U64(record->members[index].is_bitfield, 1);
		CHECK_U64(record->members[0].bit_width, 4);
		CHECK_U64(record->members[3].bit_width, 40);
		CHECK_U64(record->members[5].bit_width, 9);
	}

	fe_test_close(&unit);

	/* An enumeration with no negative enumerator reads as unsigned in a bit-field. */
	status = open_unit(&unit,
	    "enum EU { EU0, EU3 = 3 };\n"
	    "enum ES { ESN = -1, ES1 = 1 };\n"
	    "enum EZ { EZ0 = 0 };\n"
	    "struct W { enum EU a : 2; enum ES b : 2; };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	record = tag_record_of(&unit, "EU");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_I64(record->enum_unsigned, 1);

	record = tag_record_of(&unit, "ES");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_I64(record->enum_unsigned, 0);

	record = tag_record_of(&unit, "EZ");
	CHECK(record != NULL);
	if (record != NULL)
		CHECK_I64(record->enum_unsigned, 1);

	record = tag_record_of(&unit, "W");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_I64(fe_type_bitfield_signed(&unit.ctx, record->members[0].type), 0);
		CHECK_I64(fe_type_bitfield_signed(&unit.ctx, record->members[1].type), 1);
		CHECK_I64(fe_type_bitfield_signed(&unit.ctx, unit.ctx.basic[FE_TY_INT]), 1);
		CHECK_I64(fe_type_bitfield_signed(&unit.ctx, unit.ctx.basic[FE_TY_UINT]), 0);
	}

	fe_test_close(&unit);

	/* A type that is not an integer type is an error. */
	CHECK_U64(errors_of("struct B { float x : 3; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct B { int *p : 3; };\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("struct B { int pad; float : 3; };\n", FE_TEST_SYNTAX_ONLY), 1);

	/* An atomic type is an error, whichever spelling makes it. */
	diagnostics_of("struct A { int pad; _Atomic int x : 3; };\n", FE_TEST_SYNTAX_ONLY, FE_STD_C17, 0, &warnings, &errors);
	CHECK_U64(errors, 1);
	diagnostics_of("struct A { int pad; _Atomic(unsigned char) y : 2; };\n", FE_TEST_SYNTAX_ONLY, FE_STD_C17, 0, &warnings, &errors);
	CHECK_U64(errors, 1);

	/* C90 with -pedantic warns once; -pedantic-errors makes it an error; int and unsigned int never. */
	diagnostics_of("struct S { unsigned char a : 4; short b : 3; };\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("struct S { unsigned char a : 4; };\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(errors, 1);
	diagnostics_of("struct S { unsigned char a : 4; };\n", FE_TEST_SYNTAX_ONLY, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("struct S { int a : 4; unsigned b : 3; };\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* C99 and C17 have it, so nothing is said under -pedantic. */
	diagnostics_of("struct S { unsigned char a : 4; };\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C99, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("struct S { unsigned char a : 4; };\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C17, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* A system header may use the extension even in C90 with -pedantic-errors. */
	diagnostics_of("#include <netinet/tcp.h>\n", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(errors, 0);
}

/*
 * Checks the nesting limits of declarations: parenthesized declarators and
 * structures read by recursion, and the depth of a type, which counts
 * pointers, arrays, functions and the members of structures.
 */
static void
test_decl_nesting_limit(void)
{
	struct zc_buf source;
	char line[96];
	unsigned long errors;
	unsigned long index;
	int found;

	/* A parenthesized declarator is a level: 1023 pairs and the declarator itself make 1024. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "(", 1023);
	zc_buf_puts(&source, "y");
	put_repeated(&source, ")", 1023);
	zc_buf_puts(&source, ";\n");
	errors = nesting_errors_of(&source, "declarator is nested too deeply", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	zc_buf_free(&source);

	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "(", 1024);
	zc_buf_puts(&source, "y");
	put_repeated(&source, ")", 1024);
	zc_buf_puts(&source, ";\n");
	errors = nesting_errors_of(&source, "declarator is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* Structures defined inside each other are a level each, and the member int of the innermost one more. */
	zc_buf_init(&source);
	put_repeated(&source, "struct { ", 1023);
	zc_buf_puts(&source, "int x;");
	put_repeated(&source, " } m;", 1023);
	zc_buf_puts(&source, "\n");
	errors = nesting_errors_of(&source, "type specifier is nested too deeply", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	zc_buf_free(&source);

	zc_buf_init(&source);
	put_repeated(&source, "struct { ", 1024);
	zc_buf_puts(&source, "int x;");
	put_repeated(&source, " } m;", 1024);
	zc_buf_puts(&source, "\n");
	errors = nesting_errors_of(&source, "type specifier is nested too deeply", &found);
	CHECK(errors >= 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* Pointers: 1024 levels of type, and one error for each declaration that has more. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "*", 1024);
	zc_buf_puts(&source, "p;\n");
	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	zc_buf_free(&source);

	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "*", 1025);
	zc_buf_puts(&source, "p;\n");
	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* Arrays count as pointers do. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "int a");
	put_repeated(&source, "[1]", 1025);
	zc_buf_puts(&source, ";\n");
	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* A typedef chain that adds a pointer at each step. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "typedef int t0;\n");
	for (index = 1; index <= 1024; index++) {
		sprintf(line, "typedef t%lu *t%lu;\n", index - 1, index);
		zc_buf_puts(&source, line);
	}

	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	sprintf(line, "typedef t1024 *t1025;\n");
	zc_buf_puts(&source, line);
	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* Structures defined one after the other, each holding the one before: s1023 reaches 1024 levels, s1024 does not. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "struct s0 { int x; };\n");
	for (index = 1; index <= 1023; index++) {
		sprintf(line, "struct s%lu { struct s%lu m; };\n", index, index - 1);
		zc_buf_puts(&source, line);
	}

	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	sprintf(line, "struct s1024 { struct s1023 m; };\n");
	zc_buf_puts(&source, line);
	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* The same names declared twice with a type past the limit read and compare without a crash. */
	zc_buf_init(&source);
	for (index = 0; index < 2; index++) {
		zc_buf_puts(&source, "extern int ");
		put_repeated(&source, "*", 1025);
		zc_buf_puts(&source, "p;\n");
	}

	errors = nesting_errors_of(&source, "type is nested too deeply", &found);
	CHECK(errors >= 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	/* Far past the limit is an error and not a crash. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "(", 100000);
	zc_buf_puts(&source, "y");
	put_repeated(&source, ")", 100000);
	zc_buf_puts(&source, ";\n");
	errors = nesting_errors_of(&source, "declarator is nested too deeply", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	zc_buf_free(&source);

	zc_buf_init(&source);
	zc_buf_puts(&source, "int ");
	put_repeated(&source, "(*", 100000);
	zc_buf_puts(&source, "p");
	put_repeated(&source, ")(void)", 100000);
	zc_buf_puts(&source, ";\n");
	errors = nesting_errors_of(&source, "is nested too deeply", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	zc_buf_free(&source);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_decl_declarators();
	test_decl_typedef_ambiguity();
	test_decl_specifiers();
	test_decl_struct_union();
	test_decl_params();
	test_decl_old_style();
	test_decl_linkage();
	test_decl_redeclaration();
	test_decl_tags_scope();
	test_decl_nested_redefinition();
	test_decl_missing_semicolon_at_end();
	test_decl_attributes_syntax();
	test_decl_typedef_aligned();
	test_decl_member_packed();
	test_decl_member_gnu_attr();
	test_decl_recovery();
	test_decl_idle();
	test_decl_anonymous_flexible();
	test_decl_bitfield_types();
	test_decl_nesting_limit();
	test_decl_auto_type();
	test_decl_anonymous_prefix();
	test_decl_zero_array();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_decl");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/* Appends text count times. */
static void
put_repeated(
	struct zc_buf *source,
	const char *text,
	unsigned long count)
{
	unsigned long index;

	for (index = 0; index < count; index++)
		zc_buf_puts(source, text);
}

/*
 * Reads source (text without the end byte) without code generation and
 * returns the errors it reported; *has_message tells whether they contain
 * message, and no nesting level is open when the unit ends.
 */
static unsigned long
nesting_errors_of(
	const struct zc_buf *source,
	const char *message,
	int *has_message)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	unsigned long errors;
	int status;

	/* Copies the source with its end byte. */
	zc_buf_init(&text);
	zc_buf_append(&text, source->data, source->length);
	zc_buf_putc(&text, 0);

	/* Opens and reads it. */
	status = open_unit(&unit, (const char *)text.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&text);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	*has_message = fe_test_diag_contains(&unit, message);
	CHECK_U64(unit.ctx.nesting, 0);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/* Opens source for the x86_64 target with the flags: 0, or -1 (and a failed check). */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the source with an initialized front end context. */
	status = fe_test_open(unit, "x86_64", source, flags);
	if (status != 0) {
		CHECK(status == 0);
		return -1;
	}

	/* Succeeded: the unit is open. */
	return 0;
}

/* Parses source in a fresh unit and returns how many errors were reported. */
static unsigned long
errors_of(
	const char *source,
	unsigned flags)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Opens and parses the source. */
	status = open_unit(&unit, source, flags);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/* Parses source in a fresh unit and returns how many warnings were reported. */
static unsigned long
warnings_of(
	const char *source,
	unsigned flags)
{
	struct fe_test_unit unit;
	unsigned long warnings;
	int status;

	/* Opens and parses the source. */
	status = open_unit(&unit, source, flags);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	warnings = unit.diag.warning_count;
	fe_test_close(&unit);

	/* Reports the number of warnings. */
	return warnings;
}

/* Checks the printed type of a visible name. */
static void
check_type(
	struct fe_test_unit *unit,
	const char *name,
	const char *expected)
{
	const char *text;

	/* Prints the type the name has. */
	text = fe_test_type_of(unit, name);
	CHECK(text != NULL);
	if (text == NULL)
		return;

	CHECK_STR(text, expected);
}

/* Prints a type into text, truncated to size. */
static void
print_type(
	const struct fe_type *type,
	char *text,
	size_t size)
{
	struct zc_buf buffer;
	size_t length;

	/* Prints, then copies what fits. */
	zc_buf_init(&buffer);
	fe_type_print(type, &buffer);
	length = buffer.length;
	if (length >= size)
		length = size - 1;

	memcpy(text, buffer.data, length);
	text[length] = '\0';
	zc_buf_free(&buffer);
}

/* Finds the record a tag names from the current scope outward, or NULL. */
static const struct fe_record *
tag_record_of(
	struct fe_test_unit *unit,
	const char *tag)
{
	struct fe_symbol *symbol;

	/* Looks the tag up. */
	symbol = fe_scope_lookup_tag(&unit->ctx, tag, 0);
	if (symbol == NULL)
		return NULL;

	/* Succeeded: the record the tag names. */
	return symbol->record;
}

/* Parses source under a standard and pedantic setting and returns the warning and error counts. */
static void
diagnostics_of(
	const char *source,
	unsigned flags,
	enum fe_standard standard,
	int pedantic_errors,
	unsigned long *warnings,
	unsigned long *errors)
{
	struct fe_test_unit unit;
	int status;

	/* Reports 999 for both when the unit cannot be opened. */
	*warnings = 999;
	*errors = 999;
	status = open_unit(&unit, source, flags);
	if (status != 0)
		return;

	/* The context reads the options when it meets an extension, so they can be changed after the open. */
	unit.options.standard = standard;
	unit.options.pedantic_errors = pedantic_errors;
	fe_test_parse(&unit);
	*warnings = unit.diag.warning_count;
	*errors = fe_test_error_count(&unit);
	fe_test_close(&unit);
}

/* Parses source and checks that it gives one error, whose text holds text. */
static void
check_one_error(
	const char *source,
	const char *text)
{
	struct fe_test_unit unit;
	int status;

	status = open_unit(&unit, source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, text), 1);
	fe_test_close(&unit);
}

/* Joins the lines of a source, which keeps each string within the length C90 allows, and reads it as C11 without code generation. */
static void
c11_diagnostics_of_lines(
	const char *const *lines,
	size_t count,
	unsigned long *warnings,
	unsigned long *errors)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	size_t index;
	int status;

	/* Reports 999 for both when the unit cannot be opened. */
	*warnings = 999;
	*errors = 999;
	zc_buf_init(&source);
	for (index = 0; index < count; index++)
		zc_buf_puts(&source, lines[index]);

	zc_buf_putc(&source, 0);
	status = open_unit(&unit, (const char *)source.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&source);
	if (status != 0)
		return;

	/* The unit opens as C89, so the keyword table is built again for C11. */
	unit.options.standard = FE_STD_C11;
	unit.pp_options.standard = PP_STD_C11;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
	fe_test_parse(&unit);
	*warnings = unit.diag.warning_count;
	*errors = fe_test_error_count(&unit);
	fe_test_close(&unit);
}

/*
 * Checks that an unnamed struct or union is a member whatever stands before
 * its keyword, and that a declaration without a member list of its own is
 * not one.
 *
 * Expectations: [C11] 6.7.2.1p13 (a specifier with no tag and a member list
 * declares an unnamed member; a typedef name, a tag or a typeof does not),
 * 6.7.5 (_Alignas raises the member's alignment), 6.7.3p2 and 6.7.4p2
 * (restrict is for pointers to objects and inline for functions), and GCC,
 * which ignores aligned and packed written before the keyword of such a
 * member.  The sizes and offsets are those of x86_64 worked out by hand.
 */
static void
test_decl_anonymous_prefix(void)
{
	static const char *const members[] = {
		"struct t1 { __extension__ union { int a; }; int b; };\n",
		"struct t2 { const struct { int a; }; int b; };\n",
		"struct t3 { volatile union { int a; }; int b; };\n",
		"struct t4 { char c; _Alignas(16) struct { int a; }; int b; };\n",
		"struct t5 { char c; __attribute__((packed)) struct { char d; int a; }; int b; };\n",
		"struct t6 { char c; __attribute__((aligned(16))) struct { int a; }; int b; };\n",
		"struct t7 { char c; struct { int a; } __attribute__((aligned(16))); int b; };\n",
		"struct t8 { char c; __extension__ _Alignas(8) const union { int a; long l; }; int b; };\n",
		"struct t9 { char c; __extension__ struct { __extension__ union { int a; char d; }; int e; }; int b; };\n",
		"#define N __extension__ const union { long x; }\n",
		"struct m2 { char c; N; int b; };\n",
		"_Static_assert(sizeof(struct t1) == 8 && __builtin_offsetof(struct t1, b) == 4, \"t1\");\n",
		"_Static_assert(sizeof(struct t2) == 8 && __builtin_offsetof(struct t2, b) == 4, \"t2\");\n",
		"_Static_assert(sizeof(struct t3) == 8 && __builtin_offsetof(struct t3, b) == 4, \"t3\");\n",
		"_Static_assert(sizeof(struct t4) == 32 && __builtin_offsetof(struct t4, a) == 16 && __builtin_offsetof(struct t4, b) == 20, \"t4\");\n",
		"_Static_assert(sizeof(struct t5) == 16 && __builtin_offsetof(struct t5, b) == 12, \"t5\");\n",
		"_Static_assert(sizeof(struct t6) == 12 && __builtin_offsetof(struct t6, b) == 8, \"t6\");\n",
		"_Static_assert(sizeof(struct t7) == 48 && __builtin_offsetof(struct t7, b) == 32, \"t7\");\n",
		"_Static_assert(sizeof(struct t8) == 24 && __builtin_offsetof(struct t8, a) == 8 && __builtin_offsetof(struct t8, b) == 16, \"t8\");\n",
		"_Static_assert(sizeof(struct t9) == 16 && __builtin_offsetof(struct t9, e) == 8 && __builtin_offsetof(struct t9, b) == 12, \"t9\");\n",
		"_Static_assert(sizeof(struct m2) == 24 && __builtin_offsetof(struct m2, x) == 8 && __builtin_offsetof(struct m2, b) == 16, \"m2\");\n",
		"struct t1 one;\n",
		"int *first(struct t9 *p) { one.a = 1; p->d = 2; return &p->e; }\n"
	};
	static const char *const nothing[] = {
		"typedef struct { int a; } T;\n",
		"struct S;\n",
		"struct u1 { char c; T; int b; };\n",
		"struct u2 { char c; struct S; int b; };\n",
		"struct u3 { char c; struct V { int a; }; int b; };\n",
		"struct u4 { char c; enum { E1, E2 }; int b; };\n",
		"struct u5 { char c; __typeof__(struct { int q; }); int b; };\n",
		"#define D typedef struct { int z; } Z; struct m3 { char c; Z; int b; };\n",
		"D\n",
		"#define M struct { int a; }; T;\n",
		"struct m1 { char c; M int b; };\n",
		"_Static_assert(sizeof(struct u1) == 8 && sizeof(struct u2) == 8 && sizeof(struct u3) == 8, \"u1\");\n",
		"_Static_assert(sizeof(struct u4) == 8 && sizeof(struct u5) == 8, \"u4\");\n",
		"_Static_assert(sizeof(struct m3) == 8 && sizeof(struct m1) == 12, \"m\");\n"
	};
	static const char *const system_header[] = {
		"# 1 \"x.h\" 1 3\n",
		"struct s { __extension__ union { int a; }; const struct { int b; }; int c; };\n",
		"_Static_assert(sizeof(struct s) == 12 && __builtin_offsetof(struct s, c) == 8, \"s\");\n"
	};
	static const char *const qualified[] = {
		"struct c { struct { int a; } const; volatile union { int v; }; const struct { struct { int n; }; }; int b; };\n",
		"struct c x;\n",
		"_Static_assert(_Generic(&x.a, const int *: 1, default: 0), \"a\");\n",
		"_Static_assert(_Generic(&x.v, volatile int *: 1, default: 0), \"v\");\n",
		"_Static_assert(_Generic(&x.n, const int *: 1, default: 0), \"n\");\n",
		"_Static_assert(_Generic(&x.b, int *: 1, default: 0), \"b\");\n"
	};
	static const char *const writes[] = {
		"struct c { const struct { int a; }; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"struct c { struct { int a; } const; int b; }; struct c x; void f(void) { x.a = 1; }\n",
		"struct c { const struct { struct { int n; }; }; int b; }; void f(struct c *p) { p->n++; }\n",
		"struct c { const struct { int a; }; int b; }; void f(struct c *p, struct c *q) { *p = *q; }\n"
	};
	static const char *const specifiers[] = {
		"struct c { restrict struct { int a; }; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"struct c { struct { int a; } restrict; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"struct c { inline struct { int a; }; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"union c { __inline__ union { int a; }; int b; }; void f(union c *p) { p->a = 1; }\n",
		"struct c { _Noreturn struct { int a; }; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"union c { _Noreturn union { int a; }; int b; }; void f(union c *p) { p->a = 1; }\n",
		"struct c { inline int a; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"struct c { _Noreturn int a; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"union c { inline int a; int b; }; void f(union c *p) { p->a = 1; }\n",
		"union c { _Noreturn int a; int b; }; void f(union c *p) { p->a = 1; }\n",
		"struct c { inline int (*fp)(void); }; void f(struct c *p) { p->fp = 0; }\n",
		"struct c { _Noreturn void (*fp)(void); }; void f(struct c *p) { p->fp = 0; }\n",
		"struct c { _Noreturn int a : 4; int b; }; void f(struct c *p) { p->a = 1; }\n",
		"struct c { struct { restrict struct { int a; }; }; int b; }; void f(struct c *p) { p->a = 1; }\n"
	};
	unsigned long warnings;
	unsigned long errors;
	unsigned index;

	c11_diagnostics_of_lines(members, ZC_COUNTOF(members), &warnings, &errors);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* The seven declarations that declare no member are warned about, and add nothing. */
	c11_diagnostics_of_lines(nothing, ZC_COUNTOF(nothing), &warnings, &errors);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 7);

	c11_diagnostics_of_lines(system_header, ZC_COUNTOF(system_header), &warnings, &errors);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	c11_diagnostics_of_lines(qualified, ZC_COUNTOF(qualified), &warnings, &errors);
	CHECK_U64(errors, 0);

	/* A member of a const unnamed member, or a struct that holds one, cannot be assigned. */
	for (index = 0; index < sizeof(writes) / sizeof(writes[0]); index++) {
		c11_diagnostics_of_lines(&writes[index], 1, &warnings, &errors);
		CHECK(errors > 0);
	}

	/* restrict and inline cannot stand before an unnamed member; its members are still found. */
	for (index = 0; index < sizeof(specifiers) / sizeof(specifiers[0]); index++) {
		c11_diagnostics_of_lines(&specifiers[index], 1, &warnings, &errors);
		CHECK_U64(errors, 1);
	}
}

/* Tests GNU __auto_type inference and its constraints in C89 and C11. */
static void
test_decl_auto_type(void)
{
	struct fe_test_unit unit;
	unsigned long warnings;
	unsigned long errors;
	int status;

	/* Infers the type of a file-scope object and a block-scope object in C11. */
	status = open_unit(&unit,
			   "__auto_type g = 42L;\n"
			   "int f(void) {\n"
			   "    __auto_type a = 1;\n"
			   "    const __auto_type b = 2.5;\n"
			   "    static __auto_type c = &g;\n"
			   "    return a + (int)b + (int)(*c);\n"
			   "}\n",
			   FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.options.standard = FE_STD_C11;
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		check_type(&unit, "g", "long");
		fe_test_close(&unit);
	}

	/* Works in C89 under -pedantic without warning. */
	diagnostics_of("int f(void) { __auto_type x = 1; return x; }\n",
		       FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC,
		       FE_STD_C89,
		       0,
		       &warnings,
		       &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* A long long integer constant in a system header is silent under C89 -pedantic, while user code still diagnoses it. */
	diagnostics_of("# 1 \"sys.h\" 3\nlong q = 4LL;\n",
		       FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC,
		       FE_STD_C89,
		       0,
		       &warnings,
		       &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("long q = 4LL;\n",
		       FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC,
		       FE_STD_C89,
		       0,
		       &warnings,
		       &errors);
	CHECK(warnings > 0);
	CHECK_U64(errors, 0);
	diagnostics_of("long q = 4LL;\n",
		       FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC,
		       FE_STD_C99,
		       0,
		       &warnings,
		       &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("long q = 4L;\n",
		       FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC,
		       FE_STD_C89,
		       0,
		       &warnings,
		       &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* File-scope [[deprecated]];, [[maybe_unused]];, and __extension__; follow GCC; [[fallthrough]]; stays an error. */
	diagnostics_of("[[deprecated]];\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("[[maybe_unused]];\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("__extension__;\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C11, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("[[fallthrough]];\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK(errors > 0);

	/* __extension__ suppresses -pedantic diagnostics on declarations and expressions. */
	diagnostics_of("__extension__ long long x = 4LL;\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("int f(void) { return (int)__extension__ (4LL); }\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* An __extension__ silences only its own member, parameter or old-style declaration, also inside an inner struct. */
	diagnostics_of("struct s { __extension__ long long a; long long b; };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("struct s { __extension__ long long a; long long b; };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(errors, 1);
	diagnostics_of("void f(__extension__ long long a, long long b);\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("void g(a, b)\n__extension__ long long a;\nlong long b;\n{\n}\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("struct t { __extension__ struct { long long c; } d; long long e; };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 1);

	/* A damaged member declaration does not leave the diagnostics off. */
	diagnostics_of("struct s { __extension__ int 1; long long b; };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C89, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK(errors > 0);

	/* A lone file-scope semicolon is an error under -pedantic-errors. */
	diagnostics_of(";\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C11, 1, &warnings, &errors);
	CHECK_U64(errors, 1);

	/* Useless qualifiers and storage classes on empty tag declarations warn; file-scope register/auto errors; plain struct/static declarator are clean. */
	diagnostics_of("const struct s;\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("static struct s { int x; };\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("register struct s { int x; };\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(errors, 1);
	diagnostics_of("struct s { int x; }; static struct s v;\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* [[gnu: :unused]] with separated colons is rejected while [[gnu::unused]] is accepted. */
	diagnostics_of("[[gnu: :unused]] int x;\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK(errors > 0);
	diagnostics_of("[[gnu::unused]] int x;\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* A case label overflowing a narrower switch type warns; values that fit or same-width sign changes do not. */
	diagnostics_of("void f(int x) { switch (x) { case 0x1ffffffffL: break; } }\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("void f(int x) { switch (x) { case -2L: case 0xffffffffU: break; } }\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* Requires an initializer, a single plain declarator, and no self-reference. */
	CHECK(errors_of("int f(void) { __auto_type x; return 0; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { __auto_type x = 1, y = 2; return x; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { __auto_type x = x; return x; }\n", FE_TEST_NO_CODEGEN) > 0);
	/* The name of a __auto_type object begins after its initializer, which sees the outer one; a C23 auto name does not. */
	CHECK_U64(errors_of("int x = 1; int f(void) { __auto_type x = x; return x; }\n", FE_TEST_NO_CODEGEN), 0);
	diagnostics_of("double x = 2.5; int f(void) { __auto_type x = x; _Static_assert(sizeof x == sizeof(double), \"\"); return (int)x; }\n", FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(errors, 0);
	CHECK(errors_of("int f(void) { __auto_type x = (int)sizeof x; return x; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { int x = 1; __auto_type x = x; return x; }\n", FE_TEST_NO_CODEGEN) > 0);
	diagnostics_of("int x = 1; int f(void) { auto x = x; return x; }\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK(errors > 0);
	CHECK(errors_of("int f(void) { int a = 1; __auto_type *p = &a; return *p; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { __auto_type int x = 1; return x; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { typedef __auto_type t = 1; return 0; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("void f(__auto_type x) { (void)x; }\n", FE_TEST_NO_CODEGEN) > 0);
	CHECK(errors_of("int f(void) { return (int)sizeof(__auto_type); }\n", FE_TEST_NO_CODEGEN) > 0);

	/* Automatic objects allow alignments up to 4096; larger requests, VLAs above 16, and aligned parameters fail. */
	CHECK_U64(errors_of("void f(void) { __attribute__((aligned(64))) char b[128]; __attribute__((aligned(4096))) int p; (void)b; (void)p; }\n", FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(errors_of("struct __attribute__((aligned(4096))) S { char c; }; void f(void) { struct S s; (void)s; }\n", FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(errors_of("void f(void) { int x __attribute__((aligned(8192))); (void)x; }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("void f(void) { int x __attribute__((aligned(65536))); (void)x; }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("void f(int n) { __attribute__((aligned(64))) int a[n]; (void)a; }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("void f(int n) { struct __attribute__((aligned(64))) S { char c; }; struct S a[n]; (void)a; }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("void f(int p __attribute__((aligned(64)))) { (void)p; }\n", FE_TEST_NO_CODEGEN), 1);
}

/* Checks zero-size arrays as a GNU C extension: diagnostics, layout, initializers, codegen, and pointer subtraction. */
static void
test_decl_zero_array(void)
{
	struct fe_test_unit unit;
	const struct fe_record *record;
	const struct ir_symbol *sym;
	const struct ir_symbol *candidate;
	struct zc_buf ir;
	unsigned long warnings;
	unsigned long errors;
	int status;

	/* Diagnostic behavior: silent by default, warning with -pedantic, error with -pedantic-errors, suppressed by __extension__. */
	diagnostics_of("struct a { int n; char x[0]; };\nchar z[0];\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("char z[0];\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C99, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("char z[0];\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C99, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 1);
	diagnostics_of("__extension__ char z[0];\nstruct a { int n; __extension__ char x[0]; };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, FE_STD_C99, 1, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("char z[-1];\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK_U64(errors, 1);

	/* sizeof, offset, align in struct (middle, end, sole) and union, and sizeof a / sizeof a[0]. */
	diagnostics_of(
	    "char a[0];\n"
	    "int b[0];\n"
	    "struct mid { char a; int x[0]; char b; };\n"
	    "struct end { int n; char x[0]; };\n"
	    "struct sole { int x[0]; };\n"
	    "_Static_assert(sizeof(a) == 0, \"\");\n"
	    "_Static_assert(sizeof(b) == 0, \"\");\n"
	    "_Static_assert(sizeof(b) / sizeof(b[0]) == 0, \"\");\n"
	    "_Static_assert(sizeof(struct mid) == 8, \"\");\n"
	    "_Static_assert(__alignof__(struct mid) == 4, \"\");\n",
	    FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of(
	    "struct mid { char a; int x[0]; char b; };\n"
	    "struct end { int n; char x[0]; };\n"
	    "struct sole { int x[0]; };\n"
	    "_Static_assert(__builtin_offsetof(struct mid, x) == 4, \"\");\n"
	    "_Static_assert(__builtin_offsetof(struct mid, b) == 4, \"\");\n"
	    "_Static_assert(sizeof(struct end) == 4, \"\");\n"
	    "_Static_assert(sizeof(struct sole) == 0, \"\");\n"
	    "_Static_assert(__alignof__(struct sole) == 4, \"\");\n",
	    FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of(
	    "union u1 { int a; double b[0]; };\n"
	    "union u2 { int x[0]; };\n"
	    "_Static_assert(sizeof(union u1) == 8, \"\");\n"
	    "_Static_assert(__alignof__(union u1) == 8, \"\");\n"
	    "_Static_assert(sizeof(union u2) == 0, \"\");\n"
	    "_Static_assert(__alignof__(union u2) == 4, \"\");\n",
	    FE_TEST_NO_CODEGEN, FE_STD_C11, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);

	/* Record offsets verified directly. */
	status = open_unit(&unit, "struct mid { char a; int x[0]; char b; };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_parse(&unit), 0);
	record = tag_record_of(&unit, "mid");
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_U64(record->size, 8);
		CHECK_U64(record->align, 4);
		CHECK_U64(record->members[1].offset, 4);
		CHECK_U64(record->members[2].offset, 4);
	}
	fe_test_close(&unit);

	/* Initializers: {} and "" clean, non-empty top-level warns, struct member [0] with values errors. */
	diagnostics_of("int a[0] = {};\nchar s[0] = \"\";\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("int a[0] = { 1 };\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("char s[0] = \"a\";\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK_U64(warnings, 1);
	CHECK_U64(errors, 0);
	diagnostics_of("struct S { int n; int x[0]; } a = { 1 };\nstruct S b = { 1, {} };\n", FE_TEST_NO_CODEGEN, FE_STD_C23, 0, &warnings, &errors);
	CHECK_U64(warnings, 0);
	CHECK_U64(errors, 0);
	diagnostics_of("struct S { int n; int x[0]; } a = { 1, { 2 } };\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK(errors > 0);
	diagnostics_of("struct S { int n; int x[0]; } a = { 1, 2 };\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK(errors > 0);
	diagnostics_of("struct S { int n; char x[0]; } a = { 1, \"a\" };\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK(errors > 0);

	/* Pointer subtraction of pointers to zero-size type is an error (no divide by zero). */
	diagnostics_of("int f(int (*p)[0], int (*q)[0]) { return (int)(p - q); }\n", FE_TEST_NO_CODEGEN, FE_STD_C99, 0, &warnings, &errors);
	CHECK(errors > 0);

	/* Global and automatic zero-size objects, x[i] address calculation, and pass/return by value of size-0 struct. */
	status = open_unit(&unit,
	    "char g0[0];\n"
	    "struct S { int n; char x[0]; };\n"
	    "struct Z { int x[0]; };\n"
	    "struct Z pass_ret(struct Z z) { return z; }\n"
	    "int f(int i) {\n"
	    "  int a[0] = {};\n"
	    "  struct S s;\n"
	    "  struct Z z;\n"
	    "  z = pass_ret(z);\n"
	    "  (void)a;\n"
	    "  (void)z;\n"
	    "  return (int)(&s.x[i] - &s.x[0]);\n"
	    "}\n",
	    0);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_compile(&unit), 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	sym = NULL;
	for (errors = 0; errors < unit.module.symbols.count; errors++) {
		candidate = ir_symbol_at(&unit.module, (uint32_t)errors);
		if (strcmp(candidate->name, "g0") == 0) {
			sym = candidate;
			break;
		}
	}
	CHECK(sym != NULL);
	if (sym != NULL) {
		CHECK_U64(sym->size, 0);
		CHECK_U64(sym->defined, 1);
	}
	zc_buf_init(&ir);
	ir_print(&unit.module, &ir);
	CHECK(ir.length > 0);
	zc_buf_free(&ir);
	fe_test_close(&unit);
}

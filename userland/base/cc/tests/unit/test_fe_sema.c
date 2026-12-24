/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the semantic checks.
 *
 * Each case puts declarations and one expression in the body of a function,
 * reads the unit with the checks of expressions switched on, and compares
 * the type of the whole expression, the number of errors and warnings, or the
 * shape of the typed tree with what the rules of C90 6.2 and 6.3 give: the
 * integral promotions and the usual arithmetic conversions of 6.2.1.1 and
 * 6.3, the constraints of every operator, the conversions of a call
 * (6.3.2.2) and of an assignment (6.3.16.1), and the null pointer constant of
 * 6.2.2.3.  The expected texts are worked out by hand from those rules, for
 * the LP64 targets (int 32 bits, long and pointers 64 bits).
 *
 * Values referenced: [C90] 6.2.1.1 (characters and integers), 6.2.1.5
 * (usual arithmetic conversions), 6.2.2.1 (lvalues), 6.2.2.3 (pointers),
 * 6.3.1 to 6.3.17 (expressions), 6.3.16.1 (simple assignment).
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
 * One expression, the type it has when the checks accept it, and how many
 * errors and warnings the checks report for it.  The type is compared only
 * for a case that expects no error, because the node that stands in for a
 * mistake is an int whatever the expression was.
 */
struct typing_case {
	const char *expression;
	const char *type;
	unsigned errors;
	unsigned warnings;
};

/*
 * The outcome of typing one expression.
 */
struct typing {
	char type[256];
	unsigned errors;
	unsigned warnings;
	int ok;
};

static unsigned count_text(const char *text, const char *needle);
static void type_it(const char *target, const char *declarations, const char *expression, struct typing *typing);
static void check_typings(const char *target, const char *declarations, const struct typing_case *cases, size_t count);
static const struct fe_expr *open_expression(struct fe_test_unit *unit, const char *target, const char *declarations, const char *expression, unsigned flags);
static int open_source(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);
static unsigned long count_errors_of(const char *target, const char *source);
static const struct fe_symbol *declared_symbol(const struct fe_stmt *body, unsigned item);
static const char *type_text(const struct fe_type *type);
static void count_hook(void *argument, const struct fe_expr *expr);

/*
 * The names of the functions after which a program continues twice: the
 * setjmp family of the C library, the entry points its setjmp macros call and
 * vfork.  A function that calls one keeps all its locals in memory.
 */
static const char *const returns_twice_names[] = {
	"setjmp", "_setjmp", "sigsetjmp", "__zed_setjmp",
	"__zed_setjmp_v2", "__zed_sigsetjmp_v2", "vfork"
};

/*
 * The targets the <setjmp.h> calls are read on.
 */
static const char *const setjmp_targets[] = { "x86_64", "arm64", "riscv64" };

/*
 * The types of the constants.
 */
static const struct typing_case constant_cases[] = {
	{ "'a'", "int", 0, 0 },
	{ "L'a'", "int", 0, 0 },
	{ "1", "int", 0, 0 },
	{ "1u", "unsigned int", 0, 0 },
	{ "1L", "long", 0, 0 },
	{ "1UL", "unsigned long", 0, 0 },
	{ "2147483647", "int", 0, 0 },
	{ "2147483648", "long", 0, 0 },
	{ "4294967296", "long", 0, 0 },
	{ "0xffffffff", "unsigned int", 0, 0 },
	{ "0x80000000", "unsigned int", 0, 0 },
	{ "1.0f", "float", 0, 0 },
	{ "1.0", "double", 0, 0 },
	{ "1.0L", "long double", 0, 0 },
	{ "\"ab\"", "array[3] of char", 0, 0 },
	{ "\"\"", "array[1] of char", 0, 0 },
	{ "\"a\" \"bc\"", "array[4] of char", 0, 0 },
	{ "L\"ab\"", "array[3] of int", 0, 0 },
	{ "sizeof \"ab\"", "unsigned long", 0, 0 },
	{ "sizeof(int)", "unsigned long", 0, 0 },
	{ "1LL", "long long", 0, 0 },
	{ "1ULL", "unsigned long long", 0, 0 }
};

/*
 * The types of arithmetic (6.2.1.1, 6.2.1.5, 6.3.3 to 6.3.12).
 */
static const struct typing_case arith_cases[] = {
	{ "(char)1 + (char)2", "int", 0, 0 },
	{ "(unsigned char)1 * (unsigned char)1", "int", 0, 0 },
	{ "(short)1 + (unsigned short)1", "int", 0, 0 },
	{ "1u + 1", "unsigned int", 0, 0 },
	{ "1L + 1u", "long", 0, 0 },
	{ "1UL + 1L", "unsigned long", 0, 0 },
	{ "1 & 1L", "long", 0, 0 },
	{ "(unsigned)1 % 2", "unsigned int", 0, 0 },
	{ "1.0f + 1", "float", 0, 0 },
	{ "1.0f + 1.0", "double", 0, 0 },
	{ "1.0f + 1.0L", "long double", 0, 0 },
	{ "1 / 2.0f", "float", 0, 0 },
	{ "(long)1 + 1.0f", "float", 0, 0 },
	{ "(short)1 << 2L", "int", 0, 0 },
	{ "1u << 2", "unsigned int", 0, 0 },
	{ "1 << 2", "int", 0, 0 },
	{ "1L << 2", "long", 0, 0 },
	{ "~(unsigned char)0", "int", 0, 0 },
	{ "~0u", "unsigned int", 0, 0 },
	{ "-1u", "unsigned int", 0, 0 },
	{ "-(unsigned short)1", "int", 0, 0 },
	{ "+(char)1", "int", 0, 0 },
	{ "-1.5f", "float", 0, 0 },
	{ "!1.5", "int", 0, 0 },
	{ "1 < 2.0", "int", 0, 0 },
	{ "1u < -1", "int", 0, 0 },
	{ "1 && 2.0", "int", 0, 0 },
	{ "1.5 || 0", "int", 0, 0 },
	{ "1 == 1.0f", "int", 0, 0 },
	{ "sizeof(int)", "unsigned long", 0, 0 },
	{ "1.5 % 2", NULL, 1, 0 },
	{ "1.5 << 1", NULL, 1, 0 },
	{ "~1.5", NULL, 1, 0 },
	{ "1.5 & 1", NULL, 1, 0 },
	{ "(void)0 + 1", NULL, 1, 0 }
};

/*
 * The types of the mixed-sign integer pairs on an ILP32 target (long is as wide
 * as int), with the declarations "struct B { unsigned u32:32; long long w:40; }
 * b; unsigned long ul; long long ll;"; the values are those of clang's _Generic.
 */
static const struct typing_case arith_ilp32_cases[] = {
	{ "1U + 1L", "unsigned long", 0, 0 },
	{ "1L + 1U", "unsigned long", 0, 0 },
	{ "1UL + 1LL", "long long", 0, 0 },
	{ "1LL + 1UL", "long long", 0, 0 },
	{ "1UL + 1L", "unsigned long", 0, 0 },
	{ "1ULL + 1L", "unsigned long long", 0, 0 },
	{ "1U + 1LL", "long long", 0, 0 },
	{ "sizeof(int) + 0L", "unsigned long", 0, 0 },
	{ "b.u32 + 0L", "unsigned long", 0, 0 },
	{ "b.w + 0UL", "long long", 0, 0 },
	{ "1 ? 1U : 1L", "unsigned long", 0, 0 },
	{ "1 ? 1UL : 1LL", "long long", 0, 0 },
	{ "ul * ll", "long long", 0, 0 },
	{ "ll - ul", "long long", 0, 0 },
	{ "1L < 1U", "int", 0, 0 }
};

/*
 * The same expressions on an LP64 target (long is wider than int), where the
 * pairs of unsigned int with long and unsigned long with long long go the
 * other way.
 */
static const struct typing_case arith_lp64_cases[] = {
	{ "1U + 1L", "long", 0, 0 },
	{ "1L + 1U", "long", 0, 0 },
	{ "1UL + 1LL", "unsigned long long", 0, 0 },
	{ "1LL + 1UL", "unsigned long long", 0, 0 },
	{ "1UL + 1L", "unsigned long", 0, 0 },
	{ "1ULL + 1L", "unsigned long long", 0, 0 },
	{ "1U + 1LL", "long long", 0, 0 },
	{ "sizeof(int) + 0L", "unsigned long", 0, 0 },
	{ "b.u32 + 0L", "long", 0, 0 },
	{ "b.w + 0UL", "unsigned long long", 0, 0 },
	{ "1 ? 1U : 1L", "long", 0, 0 },
	{ "1 ? 1UL : 1LL", "unsigned long long", 0, 0 },
	{ "ul * ll", "unsigned long long", 0, 0 },
	{ "ll - ul", "unsigned long long", 0, 0 },
	{ "1L < 1U", "int", 0, 0 }
};

/* The ILP32 and LP64 targets the cases above are read on. */
static const char *const arith_ilp32_targets[] = { "i386", "ppc32", "m68k" };
static const char *const arith_lp64_targets[] = { "x86_64", "arm64", "riscv64", "ppc64" };

/*
 * The types of bit-fields of types wider than int after the promotions, with
 * the declarations of the case that uses this table; the values are those of
 * clang's _Generic.
 */
static const struct typing_case wide_bitfield_cases[] = {
	{ "b.a + 0", "int", 0, 0 },
	{ "b.b + 0", "unsigned int", 0, 0 },
	{ "b.c + 0", "int", 0, 0 },
	{ "b.d + 0", "unsigned long", 0, 0 },
	{ "b.e + 0", "int", 0, 0 },
	{ "b.f + 0", "int", 0, 0 },
	{ "b.h + 0", "int", 0, 0 },
	{ "b.f32 + 0", "unsigned int", 0, 0 },
	{ "b.s32 + 0", "int", 0, 0 }
};

/*
 * The types of bit-fields and enumerations in arithmetic (6.2.1.1), with the
 * declarations "struct B { int f:3; unsigned u:3; unsigned w:32; } b; enum E
 * { EA, EB } e; enum N { NA = -1, NB } n;".  An enumeration with no negative
 * constant is an unsigned int, one with a negative constant an int, and the
 * constants of both are int.
 */
static const struct typing_case bitfield_cases[] = {
	{ "b.f", "int", 0, 0 },
	{ "b.f + 1", "int", 0, 0 },
	{ "b.u", "unsigned int", 0, 0 },
	{ "b.u + 1", "int", 0, 0 },
	{ "b.u + 1u", "unsigned int", 0, 0 },
	{ "-b.u", "int", 0, 0 },
	{ "~b.u", "int", 0, 0 },
	{ "b.u << 1", "int", 0, 0 },
	{ "b.w + 1", "unsigned int", 0, 0 },
	{ "~b.w", "unsigned int", 0, 0 },
	{ "b.w << 1", "unsigned int", 0, 0 },
	{ "b.u < 1", "int", 0, 0 },
	{ "b.u ? 1 : 2u", "unsigned int", 0, 0 },
	{ "b.u ? b.u : b.u", "int", 0, 0 },
	{ "e + 1", "unsigned int", 0, 0 },
	{ "e << 1", "unsigned int", 0, 0 },
	{ "EA", "int", 0, 0 },
	{ "EA + EB", "int", 0, 0 },
	{ "-e", "unsigned int", 0, 0 },
	{ "e + 1u", "unsigned int", 0, 0 },
	{ "n + 1", "int", 0, 0 },
	{ "-n", "int", 0, 0 },
	{ "n + 1u", "unsigned int", 0, 0 },
	{ "NA + NB", "int", 0, 0 },
	{ "e = 1", "enum E", 0, 0 },
	{ "e = EA", "enum E", 0, 0 }
};

/*
 * Pointer arithmetic, comparison and subscripts (6.3.2.1, 6.3.3.2, 6.3.6,
 * 6.3.8, 6.3.9), with the declarations
 * "int *p, *q; char *c; void *v; int a[4]; const int *cp; int (*fp)(void);".
 */
static const struct typing_case pointer_cases[] = {
	{ "p + 1", "pointer to int", 0, 0 },
	{ "1 + p", "pointer to int", 0, 0 },
	{ "p - q", "long", 0, 0 },
	{ "p - cp", "long", 0, 0 },
	{ "p - 1", "pointer to int", 0, 0 },
	{ "a + 1", "pointer to int", 0, 0 },
	{ "*a", "int", 0, 0 },
	{ "p[1]", "int", 0, 0 },
	{ "1[p]", "int", 0, 0 },
	{ "a[2]", "int", 0, 0 },
	{ "&p[1]", "pointer to int", 0, 0 },
	{ "&a", "pointer to array[4] of int", 0, 0 },
	{ "&a[3]", "pointer to int", 0, 0 },
	{ "*p++", "int", 0, 0 },
	{ "p++", "pointer to int", 0, 0 },
	{ "--p", "pointer to int", 0, 0 },
	{ "v++", NULL, 1, 0 },
	{ "++v", NULL, 1, 0 },
	{ "*cp", "const int", 0, 0 },
	{ "&*cp", "pointer to const int", 0, 0 },
	{ "(p, q)", "pointer to int", 0, 0 },
	{ "p == q", "int", 0, 0 },
	{ "p == 0", "int", 0, 0 },
	{ "0 == p", "int", 0, 0 },
	{ "p == (void *)0", "int", 0, 0 },
	{ "fp == (void *)0", "int", 0, 0 },
	{ "(void *)0 != fp", "int", 0, 0 },
	{ "fp == ((void *)0)", "int", 0, 0 },
	{ "fp != 0", "int", 0, 0 },
	{ "p == v", "int", 0, 0 },
	{ "p == cp", "int", 0, 0 },
	{ "p == c", "int", 0, 1 },
	{ "fp == v", "int", 0, 0 },
	{ "v != fp", "int", 0, 0 },
	{ "p == 1", NULL, 1, 0 },
	{ "p == 1.0", NULL, 1, 0 },
	{ "p < q", "int", 0, 0 },
	{ "p < cp", "int", 0, 0 },
	{ "p < v", "int", 0, 1 },
	{ "v < p", "int", 0, 1 },
	{ "v >= cp", "int", 0, 1 },
	{ "p < c", NULL, 1, 0 },
	{ "p < 0", NULL, 1, 0 },
	{ "p + q", NULL, 1, 0 },
	{ "p - c", NULL, 1, 0 },
	{ "1 - p", NULL, 1, 0 },
	{ "v + 1", NULL, 1, 0 },
	{ "v - 1", NULL, 1, 0 },
	{ "p + 1.0", NULL, 1, 0 },
	{ "v[0]", NULL, 1, 0 },
	{ "p[q]", NULL, 1, 0 },
	{ "1[2]", NULL, 1, 0 },
	{ "*v", NULL, 1, 0 },
	{ "*1", NULL, 1, 0 },
	{ "p && q", "int", 0, 0 },
	{ "!p", "int", 0, 0 },
	{ "p++ + 1", "pointer to int", 0, 0 }
};

/*
 * Lvalues, modifiable lvalues and the address operator (6.2.2.1, 6.3.3.2),
 * with the declarations "extern const int k; int a[3]; struct S { const int m;
 * } s; register int r; struct B { int f:3; } b, bb; int f(void); int x;
 * register int ra[2];".
 */
static const struct typing_case lvalue_cases[] = {
	{ "k", "const int", 0, 0 },
	{ "k = 2", NULL, 1, 0 },
	{ "++k", NULL, 1, 0 },
	{ "k--", NULL, 1, 0 },
	{ "k += 1", NULL, 1, 0 },
	{ "a = 0", NULL, 1, 0 },
	{ "s = s", NULL, 1, 0 },
	{ "s.m", "const int", 0, 0 },
	{ "s.m = 1", NULL, 1, 0 },
	{ "&r", NULL, 1, 0 },
	{ "r = 1", "int", 0, 0 },
	{ "r + 1", "int", 0, 0 },
	{ "&b.f", NULL, 1, 0 },
	{ "sizeof b.f", NULL, 1, 0 },
	{ "b.f = 1", "int", 0, 0 },
	{ "b.f + 1", "int", 0, 0 },
	{ "bb = b", "struct B", 0, 0 },
	{ "f() = 1", NULL, 1, 0 },
	{ "f = 0", NULL, 1, 0 },
	{ "(x) = 1", "int", 0, 0 },
	{ "x = 1", "int", 0, 0 },
	{ "x++ = 1", NULL, 1, 0 },
	{ "(x = 1) = 2", NULL, 1, 0 },
	{ "-x = 1", NULL, 1, 0 },
	{ "1 = x", NULL, 1, 0 },
	{ "&x", "pointer to int", 0, 0 },
	{ "&k", "pointer to const int", 0, 0 },
	{ "*&x", "int", 0, 0 },
	{ "&f", "pointer to function(void) returning int", 0, 0 },
	{ "&1", NULL, 1, 0 },
	{ "&(x + 1)", NULL, 1, 0 },
	{ "&f()", NULL, 1, 0 },
	{ "&a[1]", "pointer to int", 0, 0 },
	{ "a[1] = 2", "int", 0, 0 },
	{ "ra[0]", NULL, 1, 0 },
	{ "sizeof ra", "unsigned long", 0, 0 },
	{ "++x", "int", 0, 0 },
	{ "x--", "int", 0, 0 },
	{ "++a", NULL, 1, 0 },
	{ "++s", NULL, 1, 0 },
	{ "++1", NULL, 1, 0 }
};

/*
 * Calls (6.3.2.2), with the declarations "int f(int, double); int g(); int
 * v(int, ...); struct P { int a; } mk(void); int (*fp)(int); int x; int *p;
 * char *cp2(void);".
 */
static const struct typing_case call_cases[] = {
	{ "f(1, 2)", "int", 0, 0 },
	{ "f(1, 2.0f)", "int", 0, 0 },
	{ "f(1)", NULL, 1, 0 },
	{ "f()", NULL, 1, 0 },
	{ "f(1, 2, 3)", NULL, 1, 0 },
	{ "f(p, 1)", "int", 0, 1 },
	{ "f(1, p)", NULL, 1, 0 },
	{ "f(mk(), 1)", NULL, 1, 0 },
	{ "g()", "int", 0, 0 },
	{ "g(1, 2.0f)", "int", 0, 0 },
	{ "g(mk())", "int", 0, 0 },
	{ "v(1, (char)2, 1.0f)", "int", 0, 0 },
	{ "v(1)", "int", 0, 0 },
	{ "v()", NULL, 1, 0 },
	{ "v(1, mk())", "int", 0, 0 },
	{ "mk()", "struct P", 0, 0 },
	{ "mk().a", "int", 0, 0 },
	{ "mk().a = 1", NULL, 1, 0 },
	{ "mk(1)", NULL, 1, 0 },
	{ "3(1)", NULL, 1, 0 },
	{ "x(1)", NULL, 1, 0 },
	{ "fp(1)", "int", 0, 0 },
	{ "(*fp)(1)", "int", 0, 0 },
	{ "(&f)(1, 2)", "int", 0, 0 },
	{ "f", "function(int, double) returning int", 0, 0 },
	{ "cp2()", "pointer to char", 0, 0 },
	{ "*cp2()", "char", 0, 0 },
	{ "f(1, 2) + 1", "int", 0, 0 },
	{ "f(f(1, 2), 3)", "int", 0, 0 }
};

/*
 * Conditional expressions (6.3.15), with the declarations "int *p; const int
 * *cp; struct S { int a; } s, t; struct T { int b; } u; double d; char c;
 * void *v; const void *cv; int (*fn)(void);".
 */
static const struct typing_case conditional_cases[] = {
	{ "1 ? 1 : 2.0", "double", 0, 0 },
	{ "1 ? 'a' : 1L", "long", 0, 0 },
	{ "1 ? 1u : 1", "unsigned int", 0, 0 },
	{ "1 ? d : c", "double", 0, 0 },
	{ "c ? 1 : 2", "int", 0, 0 },
	{ "p ? 1 : 2", "int", 0, 0 },
	{ "1 ? (int *)0 : 0", "pointer to int", 0, 0 },
	{ "1 ? 0 : p", "pointer to int", 0, 0 },
	{ "1 ? (const int *)0 : (int *)0", "pointer to const int", 0, 0 },
	{ "1 ? p : cp", "pointer to const int", 0, 0 },
	{ "1 ? (void *)0 : (int *)0", "pointer to int", 0, 0 },
	{ "1 ? (void *)p : (int *)0", "pointer to void", 0, 0 },
	{ "1 ? \"a\" : \"bc\"", "pointer to char", 0, 0 },
	{ "1 ? (void)0 : (void)1", "void", 0, 0 },
	{ "1 ? s : s", "struct S", 0, 0 },
	{ "1 ? s : t", "struct S", 0, 0 },
	{ "1 ? (void)0 : 1", NULL, 1, 0 },
	{ "1 ? 1 : p", NULL, 1, 0 },
	{ "1 ? p : (char *)0", NULL, 1, 0 },
	{ "1 ? s : u", NULL, 1, 0 },
	{ "s ? 1 : 2", NULL, 1, 0 },
	{ "1 ? s : 1", NULL, 1, 0 },
	{ "c ? v : fn", "pointer to void", 0, 0 },
	{ "c ? fn : v", "pointer to void", 0, 0 },
	{ "c ? fn : cv", "pointer to const void", 0, 0 },
	{ "c ? *fn : v", "pointer to void", 0, 0 },
	{ "c ? fn : (void *)0", "pointer to function(void) returning int", 0, 0 },
	{ "c ? 0 : fn", "pointer to function(void) returning int", 0, 0 },
	{ "c ? p : fn", NULL, 1, 0 }
};

/*
 * Assignments and compound assignments (6.3.16), with the declarations "int
 * *p; const int *cp; char *c; const char *cc; double d; struct S { int a; }
 * s; struct T { int b; } t; int i; void *v; int (*fn)(void);".
 */
static const struct typing_case assign_cases[] = {
	{ "bl = p", "_Bool", 0, 0 },
	{ "vi = 1", "int", 0, 0 },
	{ "p = cp", "pointer to int", 0, 1 },
	{ "cp = p", "pointer to const int", 0, 0 },
	{ "p = c", "pointer to int", 0, 1 },
	{ "p = 0", "pointer to int", 0, 0 },
	{ "p = 1", "pointer to int", 0, 1 },
	{ "p = (void *)0", "pointer to int", 0, 0 },
	{ "p = v", "pointer to int", 0, 0 },
	{ "v = p", "pointer to void", 0, 0 },
	{ "v = cp", "pointer to void", 0, 1 },
	{ "p = fn", "pointer to int", 0, 1 },
	{ "v = fn", "pointer to void", 0, 0 },
	{ "fn = 0", "pointer to function(void) returning int", 0, 0 },
	{ "fn = p", "pointer to function(void) returning int", 0, 1 },
	{ "c = \"abc\"", "pointer to char", 0, 0 },
	{ "cc = \"abc\"", "pointer to const char", 0, 0 },
	{ "c = cc", "pointer to char", 0, 1 },
	{ "d = p", NULL, 1, 0 },
	{ "i = p", "int", 0, 1 },
	{ "p = i", "pointer to int", 0, 1 },
	{ "p = d", NULL, 1, 0 },
	{ "i = 1.5", "int", 0, 0 },
	{ "d = i", "double", 0, 0 },
	{ "s = t", NULL, 1, 0 },
	{ "s = s", "struct S", 0, 0 },
	{ "i = s", NULL, 1, 0 },
	{ "s = i", NULL, 1, 0 },
	{ "i += 1.5", "int", 0, 0 },
	{ "d += 1", "double", 0, 0 },
	{ "i <<= 2", "int", 0, 0 },
	{ "i %= 2", "int", 0, 0 },
	{ "d %= 2", NULL, 1, 0 },
	{ "d <<= 2", NULL, 1, 0 },
	{ "p += 1", "pointer to int", 0, 0 },
	{ "p -= i", "pointer to int", 0, 0 },
	{ "p += p", NULL, 1, 0 },
	{ "p *= 2", NULL, 1, 0 },
	{ "i += p", NULL, 1, 0 },
	{ "s += 1", NULL, 1, 0 },
	{ "v += 1", NULL, 1, 0 }
};

/* Counts how many times needle occurs in text. */
static unsigned
count_text(
	const char *text,
	const char *needle)
{
	const char *found;
	unsigned count;

	/* Walks along the text from one occurrence to the next. */
	count = 0;
	found = strstr(text, needle);
	while (found != NULL) {
		count++;
		found = strstr(found + strlen(needle), needle);
	}

	/* Succeeded: the number of occurrences. */
	return count;
}

/* Types one expression after its declarations and gathers the type text and the counts of errors and warnings. */
static void
type_it(
	const char *target,
	const char *declarations,
	const char *expression,
	struct typing *typing)
{
	struct zc_buf type_buffer;
	struct zc_buf diagnostics;
	size_t length;
	int status;

	memset(typing, 0, sizeof(*typing));
	zc_buf_init(&type_buffer);
	zc_buf_init(&diagnostics);

	/* Types the expression. */
	status = fe_test_expr_type(target, declarations, expression, &type_buffer, &diagnostics);
	if (status == 0) {
		typing->ok = 1;
		length = type_buffer.length;
		if (length >= sizeof(typing->type))
			length = sizeof(typing->type) - 1;

		memcpy(typing->type, type_buffer.data, length);
		typing->type[length] = '\0';
	}

	/* Counts the messages the checks wrote. */
	if (diagnostics.data != NULL) {
		typing->errors = count_text((const char *)diagnostics.data, "error:");
		typing->warnings = count_text((const char *)diagnostics.data, "warning:");
	}

	zc_buf_free(&type_buffer);
	zc_buf_free(&diagnostics);
}

/* Checks every case of a table against the type and the counts the rules give. */
static void
check_typings(
	const char *target,
	const char *declarations,
	const struct typing_case *cases,
	size_t count)
{
	struct typing typing;
	unsigned long before;
	size_t index;

	/* Types each expression in turn. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		type_it(target, declarations, cases[index].expression, &typing);
		CHECK(typing.ok != 0);
		if (typing.ok != 0 && cases[index].type != NULL && cases[index].errors == 0)
			CHECK_STR(typing.type, cases[index].type);

		CHECK_U64(typing.errors, cases[index].errors);
		CHECK_U64(typing.warnings, cases[index].warnings);
		if (check_failures != before)
			printf("  in [%s] the expression: %s\n", declarations, cases[index].expression);
	}
}

/* Opens a source text, parses it and returns 0, or -1 when it could not be opened. */
static int
open_source(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the unit with the checks of the expressions on, then reads it. */
	status = fe_test_open(unit, target, source, flags);
	if (status != 0)
		return -1;

	fe_test_parse(unit);

	/* Succeeded: the unit is read. */
	return 0;
}

/* Reads source for target without code generation and returns how many errors it reports (999 when it did not open). */
static unsigned long
count_errors_of(
	const char *target,
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Reads the whole unit with the checks on and counts what they reported. */
	status = open_source(&unit, target, source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return 999;

	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/* Opens declarations and one expression statement, reads them and returns the typed root of the expression, or NULL. */
static const struct fe_expr *
open_expression(
	struct fe_test_unit *unit,
	const char *target,
	const char *declarations,
	const char *expression,
	unsigned flags)
{
	struct zc_buf source;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	int status;

	/* Makes the same function the type helper of the test library makes. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "void fe_test_expression(void)\n{\n");
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\n(");
	zc_buf_puts(&source, expression);
	zc_buf_puts(&source, ");\n}\n");
	zc_buf_putc(&source, 0);

	status = open_source(unit, target, (const char *)source.data, flags);
	zc_buf_free(&source);
	if (status != 0)
		return NULL;

	/* The expression is the last statement of the body. */
	body = fe_test_function_body(unit, "fe_test_expression");
	if (body == NULL || body->item_count == 0)
		return NULL;

	last = body->items[body->item_count - 1];
	if (last->kind != FE_S_EXPR)
		return NULL;

	/* Succeeded: the typed root. */
	return last->expr;
}

/* Returns the symbol an item of a block declares, or NULL. */
static const struct fe_symbol *
declared_symbol(
	const struct fe_stmt *body,
	unsigned item)
{
	/* The item has to be a declaration of an object. */
	if (body == NULL || item >= body->item_count)
		return NULL;

	if (body->items[item]->kind != FE_S_DECL || body->items[item]->decl_count == 0)
		return NULL;

	/* Succeeded: the first object the item declares. */
	return body->items[item]->decls[0].symbol;
}

/*
 * How many times the test hook was called and the type of the root of the
 * last call, for the test of the hook.
 */
static unsigned hook_calls;
static char hook_last[64];

/* Records one call of the test hook. */
static void
count_hook(
	void *argument,
	const struct fe_expr *expr)
{
	const char *text;

	/* Counts the call and keeps the type of the root. */
	ZC_UNUSED_PARAMETER(argument);
	hook_calls++;
	text = type_text(expr->type);
	strncpy(hook_last, text, sizeof(hook_last) - 1);
	hook_last[sizeof(hook_last) - 1] = '\0';
}

/* Prints a type in words into a static buffer, for a check. */
static const char *
type_text(
	const struct fe_type *type)
{
	static char text[256];
	struct zc_buf buffer;
	size_t length;

	/* Writes the type, then copies it out of the buffer that is freed. */
	zc_buf_init(&buffer);
	fe_type_print(type, &buffer);
	length = buffer.length;
	if (length >= sizeof(text))
		length = sizeof(text) - 1;

	memcpy(text, buffer.data, length);
	text[length] = '\0';
	zc_buf_free(&buffer);

	/* Succeeded: the text. */
	return text;
}

/* Checks the types of constants, on the three targets where the targets differ. */
static void
test_sema_constant_types(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;
	int status;

	/* The type of every kind of constant. */
	check_typings("x86_64", "", constant_cases, ZC_COUNTOF(constant_cases));

	/* A wide character constant has the type wchar_t of the target: int, unsigned int, int. */
	root = open_expression(&unit, "arm64", "", "L'a'", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_STR(type_text(root->type), "unsigned int");

	fe_test_close(&unit);

	root = open_expression(&unit, "riscv64", "", "L'a'", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_STR(type_text(root->type), "int");

	fe_test_close(&unit);

	/* A wide string literal has elements of wchar_t. */
	root = open_expression(&unit, "arm64", "", "L\"ab\"", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_STR(type_text(root->type), "array[3] of unsigned int");

	fe_test_close(&unit);

	/* A character constant keeps its value, and a string literal is an lvalue. */
	root = open_expression(&unit, "x86_64", "", "'a'", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_INT);
		CHECK_U64(root->int_value, 97);
		CHECK_U64(root->is_lvalue, 0);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "", "\"ab\"", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_STRING);
		CHECK_U64(root->is_lvalue, 1);
	}

	fe_test_close(&unit);

	/* sizeof is folded to a constant of type size_t: the three bytes of "ab" and its terminator. */
	root = open_expression(&unit, "x86_64", "", "sizeof \"ab\"", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_INT);
		CHECK_U64(root->int_value, 3);
		CHECK_STR(type_text(root->type), "unsigned long");
	}

	fe_test_close(&unit);

	/* The test hook is called with the typed root of each full expression: the array size and the statement. */
	status = fe_test_open(&unit, "x86_64", "int a[1 + 2];\nvoid f(void) { (1 + 2L); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	hook_calls = 0;
	hook_last[0] = '\0';
	unit.options.test_hook = count_hook;
	unit.options.test_hook_argument = NULL;
	fe_test_parse(&unit);
	CHECK_U64(hook_calls, 2);
	CHECK_STR(hook_last, "long");
	fe_test_close(&unit);

	/* long long is an extension of C89 that -pedantic reports once, and nothing reports without it. */
	root = open_expression(&unit, "x86_64", "", "1LL + 2ULL + 3LL", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK(root != NULL);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "", "1LL + 2ULL", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);
}

/* Checks the types of arithmetic and its operands, including bit-fields and enumerations. */
static void
test_sema_arith_types(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;
	size_t index;

	/* The usual arithmetic conversions and the promotions give the type of every operation. */
	check_typings("x86_64", "", arith_cases, ZC_COUNTOF(arith_cases));

	/* A bit-field is promoted by its width, and an enumeration by its sign. */
	check_typings("x86_64", "struct B { int f:3; unsigned u:3; unsigned w:32; } b; enum E { EA, EB } e; enum N { NA = -1, NB } n;", bitfield_cases, ZC_COUNTOF(bitfield_cases));

	/* A bit-field of a type wider than int is promoted by its width: narrower than int is int, as wide as int is int or unsigned int by its sign, wider keeps its type. */
	check_typings("x86_64", "enum EU { EU0, EU3 = 3 }; enum ES { ESN = -1, ES1 }; struct B { unsigned long a:4; unsigned long b:32; long c:32; unsigned long d:33; unsigned long long e:31; enum EU f:2; unsigned char h:8; enum EU f32:32; enum ES s32:32; } b;", wide_bitfield_cases, ZC_COUNTOF(wide_bitfield_cases));

	/* The operand that is of another type than the result is converted by a node. */
	root = open_expression(&unit, "x86_64", "int i; long l;", "i + l", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_BINARY);
		CHECK_U64(root->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->type), "long");
		CHECK_U64(root->left->left->kind, FE_E_IDENT);
		CHECK_U64(root->right->kind, FE_E_IDENT);
		CHECK_U64(root->is_lvalue, 0);
	}

	fe_test_close(&unit);

	/* Every binary operator converts both operands to the common type. */
	root = open_expression(&unit, "x86_64", "int i; long l;", "i * l", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->type), "long");
		CHECK_U64(root->right->kind, FE_E_IDENT);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int i; long l;", "l & i", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->left->kind, FE_E_IDENT);
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "long");
	}

	fe_test_close(&unit);

	/* A narrow operand is promoted by a node, and a value that has the type already is not wrapped. */
	root = open_expression(&unit, "x86_64", "char c; int i;", "c + i", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->type), "int");
		CHECK_U64(root->right->kind, FE_E_IDENT);
	}

	fe_test_close(&unit);

	/* The shift count is promoted alone, so a long count does not widen an int. */
	root = open_expression(&unit, "x86_64", "char c; long l;", "c << l", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_STR(type_text(root->type), "int");
		CHECK_U64(root->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->type), "int");
		CHECK_U64(root->right->kind, FE_E_IDENT);
		CHECK_STR(type_text(root->right->type), "long");
	}

	fe_test_close(&unit);

	/* The same on the other targets. */
	check_typings("arm64", "", arith_cases, ZC_COUNTOF(arith_cases));
	check_typings("riscv64", "", arith_cases, ZC_COUNTOF(arith_cases));

	/* The common type of a mixed-sign pair of long and int, or of long and long long, depends on how wide long is. */
	for (index = 0; index < ZC_COUNTOF(arith_ilp32_targets); index++)
		check_typings(arith_ilp32_targets[index], "struct B { unsigned u32:32; long long w:40; } b; unsigned long ul; long long ll;", arith_ilp32_cases, ZC_COUNTOF(arith_ilp32_cases));

	for (index = 0; index < ZC_COUNTOF(arith_lp64_targets); index++)
		check_typings(arith_lp64_targets[index], "struct B { unsigned u32:32; long long w:40; } b; unsigned long ul; long long ll;", arith_lp64_cases, ZC_COUNTOF(arith_lp64_cases));

	/* A compound assignment computes in the common type of its two operands, which is not the type of its value. */
	for (index = 0; index < ZC_COUNTOF(arith_ilp32_targets); index++) {
		root = open_expression(&unit, arith_ilp32_targets[index], "unsigned long ul; long long ll; unsigned u; long l;", "ul /= ll", FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL) {
			CHECK_STR(type_text(root->type_operand), "long long");
			CHECK_STR(type_text(root->type), "unsigned long");
		}

		fe_test_close(&unit);

		root = open_expression(&unit, arith_ilp32_targets[index], "unsigned long ul; long long ll; unsigned u; long l;", "u += l", FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL)
			CHECK_STR(type_text(root->type_operand), "unsigned long");

		fe_test_close(&unit);
	}

	for (index = 0; index < ZC_COUNTOF(arith_lp64_targets); index++) {
		root = open_expression(&unit, arith_lp64_targets[index], "unsigned long ul; long long ll; unsigned u; long l;", "ul /= ll", FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL)
			CHECK_STR(type_text(root->type_operand), "unsigned long long");

		fe_test_close(&unit);

		root = open_expression(&unit, arith_lp64_targets[index], "unsigned long ul; long long ll; unsigned u; long l;", "u += l", FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL)
			CHECK_STR(type_text(root->type_operand), "long");

		fe_test_close(&unit);
	}

	/* A constant folds in the common type too: -1 as an unsigned long is above zero only where long is as wide as int (a negative array size is the error). */
	for (index = 0; index < ZC_COUNTOF(arith_ilp32_targets); index++) {
		CHECK_U64(count_errors_of(arith_ilp32_targets[index], "char k[((0U - 1L) > 0) ? 1 : -1];"), 0);
		CHECK_U64(count_errors_of(arith_ilp32_targets[index], "char k[((0U - 1L) > 0) == (sizeof(long) == sizeof(int)) ? 1 : -1];"), 0);
		CHECK_U64(count_errors_of(arith_ilp32_targets[index], "char k[((0UL - 1LL) > 0) ? 1 : -1];"), 1);
	}

	for (index = 0; index < ZC_COUNTOF(arith_lp64_targets); index++) {
		CHECK_U64(count_errors_of(arith_lp64_targets[index], "char k[((0U - 1L) > 0) ? 1 : -1];"), 1);
		CHECK_U64(count_errors_of(arith_lp64_targets[index], "char k[((0U - 1L) > 0) == (sizeof(long) == sizeof(int)) ? 1 : -1];"), 0);
		CHECK_U64(count_errors_of(arith_lp64_targets[index], "char k[((0UL - 1LL) > 0) ? 1 : -1];"), 0);
	}
}

/* Checks pointer arithmetic, comparisons, subscripts and the objects whose address is taken. */
static void
test_sema_pointer_ops(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;
	const struct fe_symbol *symbol;
	int status;

	/* The type of every pointer operation and the mistakes that are reported. */
	check_typings("x86_64", "int *p, *q; char *c; void *v; int a[4]; const int *cp; int (*fp)(void);", pointer_cases, ZC_COUNTOF(pointer_cases));

	/*
	 * Ordering a pointer to void against a pointer to an object breaks the
	 * constraint of 6.3.8 (compatible object types): a warning, and an error
	 * under -pedantic-errors; the same text compared for equality is allowed.
	 */
	status = fe_test_open(&unit, "x86_64", "void f(void) { void *v; int *p; (void)(p < v); (void)(v <= p); (void)(p == v); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	unit.options.pedantic_errors = 1;
	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, 2);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	status = fe_test_open(&unit, "x86_64", "void f(void) { void *v; int *p; (void)(p < v); (void)(v <= p); (void)(p == v); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 2);
	fe_test_close(&unit);

	/* A subscript is the dereference of a sum, and the array operand has decayed. */
	root = open_expression(&unit, "x86_64", "int a[4]; int i;", "a[i]", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_DEREF);
		CHECK_U64(root->is_lvalue, 1);
		CHECK_U64(root->left->kind, FE_E_BINARY);
		CHECK_U64(root->left->op, FE_P_PLUS);
		CHECK_U64(root->left->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->left->type), "pointer to int");
		CHECK_U64(root->left->left->left->kind, FE_E_IDENT);
		CHECK_U64(root->left->right->kind, FE_E_IDENT);
		CHECK_STR(type_text(root->left->type), "pointer to int");

		/* An array that decays has its address taken, so it has to live in memory. */
		symbol = root->left->left->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->address_taken, 1);
	}

	fe_test_close(&unit);

	/* The integer first is the same subscript. */
	root = open_expression(&unit, "x86_64", "int *p;", "2[p]", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_DEREF);
		CHECK_U64(root->left->op, FE_P_PLUS);
		CHECK_STR(type_text(root->type), "int");
	}

	fe_test_close(&unit);

	/* An integer added to a pointer is left as it is, for the code generator to scale. */
	root = open_expression(&unit, "x86_64", "int *p; short s;", "p + s", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->right->kind, FE_E_IDENT);
		CHECK_STR(type_text(root->right->type), "short");
	}

	fe_test_close(&unit);

	/* A pointer that is compared with a null pointer constant has the constant converted to the pointer type. */
	root = open_expression(&unit, "x86_64", "int *p;", "p == 0", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "pointer to int");
	}

	fe_test_close(&unit);

	/* The address of an array element is the address of the array's object. */
	root = open_expression(&unit, "x86_64", "int a[4]; int *p;", "&a[1]", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		symbol = root->left->left->left->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_STR(symbol->name, "a");
			CHECK_U64(symbol->address_taken, 1);
		}
	}

	fe_test_close(&unit);

	/* A pointer that only moves does not take the address of the pointer variable. */
	root = open_expression(&unit, "x86_64", "int *p;", "&p[1]", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		symbol = root->left->left->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_STR(symbol->name, "p");
			CHECK_U64(symbol->address_taken, 0);
		}
	}

	fe_test_close(&unit);
}

/* Checks lvalues, what may be assigned, and which objects have their address taken. */
static void
test_sema_lvalues(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;
	const struct fe_stmt *body;
	const struct fe_symbol *symbol;
	int status;

	/* The type of every case and the mistakes that are reported. */
	check_typings("x86_64", "extern const int k; int a[3]; struct S { const int m; } s; register int r; struct B { int f:3; } b, bb; int f(void); int x; register int ra[2];", lvalue_cases, ZC_COUNTOF(lvalue_cases));

	/* A name is an lvalue, and an operation's result is not. */
	root = open_expression(&unit, "x86_64", "int x;", "x", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_IDENT);
		CHECK_U64(root->is_lvalue, 1);
		CHECK_U64(root->symbol->address_taken, 0);
		CHECK_U64(root->symbol->used, 1);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int x;", "x + 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->is_lvalue, 0);
		CHECK_U64(root->left->symbol->address_taken, 0);
	}

	fe_test_close(&unit);

	/* A parenthesized lvalue is still an lvalue; an assignment's value is not one. */
	root = open_expression(&unit, "x86_64", "int x;", "(x)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_U64(root->is_lvalue, 1);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int x;", "x = 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_ASSIGN);
		CHECK_U64(root->is_lvalue, 0);
		CHECK_U64(root->left->is_lvalue, 1);
	}

	fe_test_close(&unit);

	/* The address operator marks the object, whether it is a name or a member of one. */
	root = open_expression(&unit, "x86_64", "int x;", "&x", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		symbol = root->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->address_taken, 1);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "struct T { int m; int n; } t;", "&t.n", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->left->kind, FE_E_MEMBER);
		CHECK_U64(root->left->member_offset, 4);
		symbol = root->left->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->address_taken, 1);
	}

	fe_test_close(&unit);

	/* A member of an object keeps the qualifiers of the object, and a member through a pointer is an lvalue. */
	root = open_expression(&unit, "x86_64", "struct T { int m; } t; const struct T ct; struct T *tp;", "ct.m", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_STR(type_text(root->type), "const int");

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "struct T { int m; } t; const struct T ct; struct T *tp;", "tp->m", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_ARROW);
		CHECK_U64(root->is_lvalue, 1);
		CHECK_STR(type_text(root->type), "int");
	}

	fe_test_close(&unit);

	/* A bit-field member is marked, and a member of a structure returned by a call is not an lvalue. */
	root = open_expression(&unit, "x86_64", "struct B { int f:3; } b;", "b.f", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->is_bitfield, 1);
		CHECK_U64(root->is_lvalue, 1);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "struct P { int a; } mk(void);", "mk().a", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_U64(root->is_lvalue, 0);

	fe_test_close(&unit);

	/* An object with linkage is one entity for the whole unit, and the entity has its address taken too. */
	status = open_source(&unit, "x86_64", "int g;\nvoid h(void) { extern int g; (&g); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	body = fe_test_function_body(&unit, "h");
	CHECK(body != NULL && body->item_count != 0);
	if (body != NULL && body->item_count != 0) {
		root = body->items[body->item_count - 1]->expr;
		symbol = root->left->symbol;
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->address_taken, 1);
			CHECK(symbol->entity != NULL && symbol->entity != symbol);
			if (symbol->entity != NULL)
				CHECK_U64(symbol->entity->address_taken, 1);
		}
	}

	fe_test_close(&unit);

	/* Only a modifiable lvalue can be assigned: an array, a function, a const object and a value cannot. */
	root = open_expression(&unit, "x86_64", "int a[2]; int x; const int k; int f(void);", "a", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_I64(fe_is_modifiable_lvalue(root), 0);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int a[2]; int x; const int k; int f(void);", "x", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_I64(fe_is_modifiable_lvalue(root), 1);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int a[2]; int x; const int k; int f(void);", "k", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_I64(fe_is_modifiable_lvalue(root), 0);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int a[2]; int x; const int k; int f(void);", "f", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->is_lvalue, 0);
		CHECK_I64(fe_is_modifiable_lvalue(root), 0);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int a[2]; int x; const int k; int f(void);", "x + 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_I64(fe_is_modifiable_lvalue(root), 0);

	fe_test_close(&unit);

	/* A member through a pointer is an lvalue even when the pointer is a value; the dereference of a function pointer is not one. */
	root = open_expression(&unit, "x86_64", "struct T { int m; } *tp;", "(tp + 1)->m", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_U64(root->is_lvalue, 1);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int (*fn)(void);", "*fn", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_DEREF);
		CHECK_U64(root->is_lvalue, 0);
	}

	fe_test_close(&unit);

	/* A member of an incomplete type is reported as such. */
	status = open_source(&unit, "x86_64", "struct Inc; void h(struct Inc *ip) { (ip->m); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "incomplete type") != 0);
	fe_test_close(&unit);

	/* A member found through an unnamed member has the offset from the outer structure. */
	root = open_expression(&unit, "x86_64", "struct U { int a; struct { int b; int c; }; } u;", "u.c", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_MEMBER);
		CHECK_U64(root->member_offset, 8);
	}

	fe_test_close(&unit);
}

/* Checks calls: the number of arguments, the conversion of each argument, and the default promotions. */
static void
test_sema_calls(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;
	const struct fe_symbol *symbol;
	struct zc_buf source;
	size_t index;
	int status;

	/* The type of every call and the mistakes that are reported. */
	check_typings("x86_64", "int f(int, double); int g(); int v(int, ...); struct P { int a; } mk(void); int (*fp)(int); int x; int *p; char *cp2(void);", call_cases, ZC_COUNTOF(call_cases));

	/* A prototype converts an argument to its parameter: the integer 2 becomes a double. */
	root = open_expression(&unit, "x86_64", "int f(int, double);", "f(1, 2)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_CALL);
		CHECK_U64(root->arg_count, 2);
		CHECK_U64(root->args[0]->kind, FE_E_INT);
		CHECK_STR(type_text(root->args[0]->type), "int");
		CHECK_U64(root->args[1]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[1]->type), "double");
		CHECK_U64(root->is_lvalue, 0);

		/* The function is called through the pointer its designator decays to. */
		CHECK_U64(root->left->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->left->type), "pointer to function(int, double) returning int");
		CHECK_U64(root->left->left->kind, FE_E_IDENT);
	}

	fe_test_close(&unit);

	/* Without a prototype a float is promoted to double and the other arguments keep their type. */
	root = open_expression(&unit, "x86_64", "int g();", "g(1, 2.0f, (char)3)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->args[0]->kind, FE_E_INT);
		CHECK_U64(root->args[1]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[1]->type), "double");
		CHECK_U64(root->args[2]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[2]->type), "int");
	}

	fe_test_close(&unit);

	/* The variable part of a prototype is promoted the same way. */
	root = open_expression(&unit, "x86_64", "int v(int, ...);", "v(1, (char)2, 1.0f)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->args[0]->kind, FE_E_INT);
		CHECK_U64(root->args[1]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[1]->type), "int");
		CHECK_U64(root->args[2]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[2]->type), "double");
	}

	fe_test_close(&unit);

	/* An argument that is an array is passed as a pointer to its first element. */
	root = open_expression(&unit, "x86_64", "int h(int *); int a[2];", "h(a)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->args[0]->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->args[0]->type), "pointer to int");
		CHECK_U64(root->args[0]->left->kind, FE_E_IDENT);
	}

	fe_test_close(&unit);

	/* A function that calls one the program may return from twice keeps all its locals in memory; any other function does not. */
	status = open_source(&unit, "x86_64", "int setjmp(int *);\nint plain(int);\nint g(void) { setjmp(0); return 0; }\nint h(void) { plain(0); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	symbol = fe_scope_lookup(&unit.ctx, "g");
	CHECK(symbol != NULL && symbol->function != NULL);
	if (symbol != NULL && symbol->function != NULL)
		CHECK_U64(symbol->function->calls_returns_twice, 1);

	symbol = fe_scope_lookup(&unit.ctx, "h");
	CHECK(symbol != NULL && symbol->function != NULL);
	if (symbol != NULL && symbol->function != NULL)
		CHECK_U64(symbol->function->calls_returns_twice, 0);

	fe_test_close(&unit);

	/* Every name of the setjmp family the library and its headers use is one that returns twice, the versioned entry points included. */
	for (index = 0; index < sizeof(returns_twice_names) / sizeof(returns_twice_names[0]); index++) {
		zc_buf_init(&source);
		zc_buf_printf(&source, "int %s(int *);\nint g(void) { %s(0); return 0; }\n", returns_twice_names[index], returns_twice_names[index]);
		zc_buf_putc(&source, 0);
		status = open_source(&unit, "x86_64", (const char *)source.data, FE_TEST_NO_CODEGEN);
		zc_buf_free(&source);
		CHECK_I64(status, 0);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = fe_scope_lookup(&unit.ctx, "g");
		CHECK(symbol != NULL && symbol->function != NULL);
		if (symbol != NULL && symbol->function != NULL)
			CHECK_U64(symbol->function->calls_returns_twice, 1);

		fe_test_close(&unit);
	}

	/* So does the returns_twice attribute on a name of the program's own, written on the first declaration or on a later one; a name without it does not. */
	status = open_source(&unit, "x86_64", "int save(int *) __attribute__((returns_twice));\nint later(int *);\nint later(int *) __attribute__((returns_twice));\nint other(int *);\nint g(void) { save(0); return 0; }\nint h(void) { later(0); return 0; }\nint k(void) { other(0); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	symbol = fe_scope_lookup(&unit.ctx, "g");
	CHECK(symbol != NULL && symbol->function != NULL);
	if (symbol != NULL && symbol->function != NULL)
		CHECK_U64(symbol->function->calls_returns_twice, 1);

	symbol = fe_scope_lookup(&unit.ctx, "h");
	CHECK(symbol != NULL && symbol->function != NULL);
	if (symbol != NULL && symbol->function != NULL)
		CHECK_U64(symbol->function->calls_returns_twice, 1);

	symbol = fe_scope_lookup(&unit.ctx, "k");
	CHECK(symbol != NULL && symbol->function != NULL);
	if (symbol != NULL && symbol->function != NULL)
		CHECK_U64(symbol->function->calls_returns_twice, 0);

	fe_test_close(&unit);

	/* The calls of <setjmp.h> as the compiler reads them (it does not define __GNUC__, so the macros name the versioned entry points) mark the function on every target. */
	for (index = 0; index < 3; index++) {
		status = open_source(&unit, setjmp_targets[index], "#include <setjmp.h>\njmp_buf b;\nsigjmp_buf sb;\nint g(void) { return setjmp(b); }\nint h(void) { return sigsetjmp(sb, 1); }\nint k(void) { return 0; }\n", FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		CHECK_U64(unit.diag.error_count, 0);
		CHECK_U64(unit.diag.warning_count, 0);
		symbol = fe_scope_lookup(&unit.ctx, "g");
		CHECK(symbol != NULL && symbol->function != NULL);
		if (symbol != NULL && symbol->function != NULL)
			CHECK_U64(symbol->function->calls_returns_twice, 1);

		symbol = fe_scope_lookup(&unit.ctx, "h");
		CHECK(symbol != NULL && symbol->function != NULL);
		if (symbol != NULL && symbol->function != NULL)
			CHECK_U64(symbol->function->calls_returns_twice, 1);

		symbol = fe_scope_lookup(&unit.ctx, "k");
		CHECK(symbol != NULL && symbol->function != NULL);
		if (symbol != NULL && symbol->function != NULL)
			CHECK_U64(symbol->function->calls_returns_twice, 0);

		fe_test_close(&unit);
	}
}

/* Checks conditional expressions: the common type and the pointer rules. */
static void
test_sema_conditional(void)
{
	struct fe_test_unit unit;
	const struct fe_expr *root;

	/* The type of every case and the mistakes that are reported. */
	check_typings("x86_64", "int *p; const int *cp; struct S { int a; } s, t; struct T { int b; } u; double d; char c; void *v; const void *cv; int (*fn)(void);", conditional_cases, ZC_COUNTOF(conditional_cases));

	/* Each result is converted to the common type. */
	root = open_expression(&unit, "x86_64", "int c; int i;", "c ? i : 2.0", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_COND);
		CHECK_U64(root->is_lvalue, 0);
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "double");
		CHECK_U64(root->third->kind, FE_E_FLOAT);
	}

	fe_test_close(&unit);

	/* A null pointer constant result becomes a null pointer of the other result's type. */
	root = open_expression(&unit, "x86_64", "int c; int *p;", "c ? 0 : p", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "pointer to int");
	}

	fe_test_close(&unit);

	/* Pointers with different qualifiers meet in a pointer to the type with both. */
	root = open_expression(&unit, "x86_64", "int c; const int *a; volatile int *b;", "c ? a : b", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL)
		CHECK_STR(type_text(root->type), "pointer to const volatile int");

	fe_test_close(&unit);
}

/* Checks the rules of assignment, and that a returned value is converted as a value. */
static void
test_sema_assign_rules(void)
{
	static const char return_source[] =
		"int r1(const int *p)\n"
		"{\n"
		"\treturn *p;\n"
		"}\n"
		"int *r2(void)\n"
		"{\n"
		"\tstatic int arr[2];\n"
		"\treturn arr;\n"
		"}\n"
		"double r3(int i)\n"
		"{\n"
		"\treturn i;\n"
		"}\n"
		"const char *r4(void)\n"
		"{\n"
		"\treturn \"abc\";\n"
		"}\n";
	struct fe_test_unit unit;
	const struct fe_expr *root;
	const struct fe_stmt *body;
	const struct fe_stmt *statement;
	int status;

	/* The conversion, the warning or the error of every pair of types. */
	check_typings("x86_64", "int *p; const int *cp; char *c; const char *cc; double d; struct S { int a; } s; struct T { int b; } t; int i; void *v; int (*fn)(void); _Bool bl; volatile int vi;", assign_cases, ZC_COUNTOF(assign_cases));

	/* A compound assignment keeps the type its operation is done in, and converts the right operand to it except for a shift count or a pointer step. */
	root = open_expression(&unit, "x86_64", "int i;", "i += 1.5", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->kind, FE_E_COMPOUND);
		CHECK_STR(type_text(root->type), "int");
		CHECK(root->type_operand != NULL);
		if (root->type_operand != NULL)
			CHECK_STR(type_text(root->type_operand), "double");

		CHECK_U64(root->right->kind, FE_E_FLOAT);
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "double d;", "d += 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "double");
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "char c;", "c += 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_STR(type_text(root->type), "char");
		CHECK(root->type_operand != NULL);
		if (root->type_operand != NULL)
			CHECK_STR(type_text(root->type_operand), "int");
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "int *p;", "p += 2", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK(root->type_operand != NULL);
		if (root->type_operand != NULL)
			CHECK_STR(type_text(root->type_operand), "pointer to int");

		CHECK_U64(root->right->kind, FE_E_INT);
		CHECK_STR(type_text(root->right->type), "int");
	}

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "short s;", "s <<= 2L", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK(root->type_operand != NULL);
		if (root->type_operand != NULL)
			CHECK_STR(type_text(root->type_operand), "int");

		CHECK_U64(root->right->kind, FE_E_INT);
		CHECK_STR(type_text(root->right->type), "long");
		CHECK_STR(type_text(root->type), "short");
	}

	fe_test_close(&unit);

	/* An assignment converts the right operand to the type of the left one. */
	root = open_expression(&unit, "x86_64", "double d;", "d = 1", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->right->kind, FE_E_CONVERT);
		CHECK_STR(type_text(root->right->type), "double");
	}

	fe_test_close(&unit);

	/* A returned lvalue is read as a value, so the qualifier of the object does not reach the result. */
	status = open_source(&unit, "x86_64", return_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);

	body = fe_test_function_body(&unit, "r1");
	CHECK(body != NULL);
	if (body != NULL) {
		statement = body->items[0];
		CHECK_U64(statement->kind, FE_S_RETURN);
		CHECK_U64(statement->expr->kind, FE_E_DEREF);
		CHECK_STR(type_text(statement->expr->type), "int");
	}

	/* A returned array is converted to a pointer by the conversion of the return itself. */
	body = fe_test_function_body(&unit, "r2");
	CHECK(body != NULL);
	if (body != NULL) {
		statement = body->items[body->item_count - 1];
		CHECK_U64(statement->kind, FE_S_RETURN);
		CHECK_U64(statement->expr->kind, FE_E_CONVERT);
		CHECK_STR(type_text(statement->expr->type), "pointer to int");
		CHECK_U64(statement->expr->left->kind, FE_E_IDENT);
		CHECK_U64(statement->expr->left->symbol->address_taken, 1);
	}

	/* A returned int becomes a double, and a string literal a pointer to char. */
	body = fe_test_function_body(&unit, "r3");
	CHECK(body != NULL);
	if (body != NULL) {
		statement = body->items[0];
		CHECK_U64(statement->expr->kind, FE_E_CONVERT);
		CHECK_STR(type_text(statement->expr->type), "double");
	}

	body = fe_test_function_body(&unit, "r4");
	CHECK(body != NULL);
	if (body != NULL) {
		statement = body->items[0];
		CHECK_U64(statement->expr->kind, FE_E_CONVERT);
		CHECK_STR(type_text(statement->expr->type), "pointer to const char");
	}

	fe_test_close(&unit);

	/* A returned structure of another type is refused. */
	status = open_source(&unit, "x86_64", "struct S { int a; }; struct T { int b; }; struct S r5(struct T t) { return t; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A returned pointer to int where a pointer to char is expected is warned about, as in an assignment. */
	status = open_source(&unit, "x86_64", "char *r6(int *p) { return p; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	fe_test_close(&unit);

	/* An argument is converted as an assignment too: a double argument to an int parameter needs only a conversion. */
	status = open_source(&unit, "x86_64", "int h(int); int u(void) { return h(2.5); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);
}

/*
 * Checks the qualifiers a pointer conversion may drop: those of the elements of an array count as the qualifiers of the array (C23 6.7.4.1p10), and _Atomic alone is not a loss when the target is a pointer to void.
 *
 * Each case is a program of declarations whose last call passes the argument to the parameter, the number of warnings the rules give (0 or 1, never an error), and the text of the warning when there is one.
 */
static void
test_sema_pointer_qualifier_conversions(void)
{
	static const struct {
		const char *source;
		unsigned warnings;
		const char *text;
	} cases[] = {
		/* An array of const elements takes an array of the same elements without the qualifier. */
		{ "void g(const int (*p)[3]); void f(int (*q)[3]) { g(q); }\n", 0, NULL },
		{ "void g(const int (*p)[2][3]); void f(int (*q)[2][3]) { g(q); }\n", 0, NULL },
		{ "void g(volatile int (*p)[3]); void f(int (*q)[3]) { g(q); }\n", 0, NULL },
		{ "void g(const volatile int (*p)[3]); void f(volatile int (*q)[3]) { g(q); }\n", 0, NULL },
		/* The reverse drops a qualifier. */
		{ "void g(int (*p)[3]); void f(const int (*q)[3]) { g(q); }\n", 1, "discards a qualifier" },
		{ "void g(const int (*p)[3]); void f(const volatile int (*q)[3]) { g(q); }\n", 1, "discards a qualifier" },
		/* Arrays of other lengths or other elements are still different types. */
		{ "void g(const int (*p)[3]); void f(int (*q)[4]) { g(q); }\n", 1, "incompatible pointer types" },
		{ "void g(const long (*p)[3]); void f(int (*q)[3]) { g(q); }\n", 1, "incompatible pointer types" },
		{ "void g(const int (*p)[3]); void f(int (*q)[2][3]) { g(q); }\n", 1, "incompatible pointer types" },
		/* A pointer to _Atomic loses nothing by becoming a pointer to void, and only then. */
		{ "void g(void *p); void f(_Atomic int *q) { g(q); }\n", 0, NULL },
		{ "void g(void *p); void f(_Atomic int (*q)[3]) { g(q); }\n", 0, NULL },
		{ "void g(int *p); void f(_Atomic int *q) { g(q); }\n", 1, "incompatible pointer types" },
		{ "void g(_Atomic int (*p)[3]); void f(int (*q)[3]) { g(q); }\n", 1, "incompatible pointer types" },
		{ "void g(int (*p)[3]); void f(_Atomic int (*q)[3]) { g(q); }\n", 1, "incompatible pointer types" },
		/* The qualifiers of the elements of an array count when it becomes a pointer to void. */
		{ "void g(void *p); void f(const int (*q)[3]) { g(q); }\n", 1, "discards a qualifier" },
		/* They count too when a pointer to void becomes a pointer to an array. */
		{ "void g(const int (*p)[3]); void f(const void *q) { g(q); }\n", 0, NULL },
		{ "void g(const int (*p)[2][3]); void f(const void *q) { g(q); }\n", 0, NULL },
		{ "void g(const int (*p)[3]); void f(void *q) { g(q); }\n", 0, NULL },
		{ "void g(int (*p)[3]); void f(const void *q) { g(q); }\n", 1, "discards a qualifier" },
		{ "void g(const int (*p)[3]); void f(volatile void *q) { g(q); }\n", 1, "discards a qualifier" },
		/* const, volatile and the rest of the pair are still reported, with _Atomic or not. */
		{ "void g(void *p); void f(const int *q) { g(q); }\n", 1, "discards a qualifier" },
		{ "void g(void *p); void f(volatile int *q) { g(q); }\n", 1, "discards a qualifier" },
		{ "void g(void *p); void f(const _Atomic int *q) { g(q); }\n", 1, "discards a qualifier" },
		/* A pointer to a function and a pointer to void convert to each other. */
		{ "void g(void *p); void f(void) { g(f); }\n", 0, NULL },
		{ "void g(const void *p); void f(void) { g(&f); }\n", 0, NULL },
		{ "void g(void (*p)(void)); void f(void *q) { g(q); }\n", 0, NULL },
		/* A pointer to a function is no pointer to another type or to another function. */
		{ "void g(int *p); void f(void) { g(f); }\n", 1, "incompatible pointer types" },
		{ "void g(int (*p)(int)); void f(void) { g(f); }\n", 1, "incompatible pointer types" }
	};
	struct fe_test_unit unit;
	size_t index;
	int status;

	/* Reads each program and compares the counts with the rules. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		status = fe_test_open(&unit, "x86_64", cases[index].source, FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		/* The unit is C17 (_Atomic is a keyword there), so the keyword table is built again after the options change. */
		unit.options.standard = FE_STD_C17;
		unit.pp_options.standard = PP_STD_C17;
		fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
		fe_test_parse(&unit);

		CHECK_U64(unit.diag.error_count, 0);
		CHECK_U64(unit.diag.warning_count, cases[index].warnings);
		if (cases[index].text != NULL)
			CHECK_I64(fe_test_diag_contains(&unit, cases[index].text), 1);

		fe_test_close(&unit);
	}

	/* Under -pedantic the conversions between a pointer to a function and a pointer to void are reported, each time. */
	status = fe_test_open(&unit, "x86_64", "void *g(void (*p)(void)) { return p; }\nvoid (*f(void *q))(void) { return q; }\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 2);
	CHECK_I64(fe_test_diag_contains(&unit, "incompatible pointer types"), 1);
	fe_test_close(&unit);
}

/*
 * Checks the pairs of pointers that a comparison and a conditional expression
 * take as an extension: a pointer to void with a pointer to a function is
 * reported by -pedantic only, a pair of unrelated types always, and
 * -pedantic-errors makes an error of both.
 */
static void
test_sema_pointer_pair_errors(void)
{
	static const struct {
		const char *source;
		unsigned long warnings;	/* without -pedantic */
	} cases[] = {
		{ "int f(void *p, int (*q)(void)) { return p == q; }\n", 0 },
		{ "int f(void *p, int (*q)(void)) { return q != p; }\n", 0 },
		{ "int f(int *p, char *q) { return p != q; }\n", 1 },
		{ "void *f(int c, void *p, int (*q)(void)) { return c ? p : q; }\n", 0 }
	};
	struct fe_test_unit unit;
	size_t index;
	unsigned long errors;
	unsigned long warnings;
	unsigned mode;
	int status;

	/* Each unit is read three times: as it is, with -pedantic and with -pedantic-errors. */
	for (index = 0; index < ZC_COUNTOF(cases) * 3; index++) {
		mode = (unsigned)(index % 3);
		status = fe_test_open(&unit, "x86_64", cases[index / 3].source, FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		errors = 0;
		warnings = cases[index / 3].warnings;
		if (mode == 1) {
			unit.options.pedantic = 1;
			warnings = 1;
		}

		if (mode == 2) {
			unit.options.pedantic = 1;
			unit.options.pedantic_errors = 1;
			errors = 1;
			warnings = 0;
		}

		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, errors);
		CHECK_U64(unit.diag.warning_count, warnings);
		fe_test_close(&unit);
	}
}

/* Checks which expressions are null pointer constants (6.2.2.3). */
static void
test_sema_null_pointer(void)
{
	static const char *const yes_cases[] = {
		"0",
		"0L",
		"'\\0'",
		"(char)0",
		"1 - 1",
		"(void *)0",
		"(void *)(1 - 1)",
		"(void *)0L",
		"1 ? 0 : 1",
		"0 * 5",
		"(0)"
	};
	static const char *const no_cases[] = {
		"1",
		"(int *)0",
		"(char *)0",
		"(void *)1",
		"x - x",
		"x",
		"p",
		"0.0",
		"(x, 0)",
		"x ? 0 : 0",
		"(void *)x",
		"&x",
		"-1"
	};
	struct fe_test_unit unit;
	const struct fe_expr *root;
	unsigned long before;
	size_t index;
	int is_null;

	/* An integral constant expression that is zero, or one cast to void *, is a null pointer constant. */
	for (index = 0; index < ZC_COUNTOF(yes_cases); index++) {
		before = check_failures;
		root = open_expression(&unit, "x86_64", "int x; int *p;", yes_cases[index], FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL) {
			is_null = fe_is_null_pointer_constant(&unit.ctx, root);
			CHECK_I64(is_null, 1);
		}

		if (check_failures != before)
			printf("  in the expression: %s\n", yes_cases[index]);

		fe_test_close(&unit);
	}

	/* Anything else is not one. */
	for (index = 0; index < ZC_COUNTOF(no_cases); index++) {
		before = check_failures;
		root = open_expression(&unit, "x86_64", "int x; int *p;", no_cases[index], FE_TEST_NO_CODEGEN);
		CHECK(root != NULL);
		if (root != NULL) {
			is_null = fe_is_null_pointer_constant(&unit.ctx, root);
			CHECK_I64(is_null, 0);
		}

		if (check_failures != before)
			printf("  in the expression: %s\n", no_cases[index]);

		fe_test_close(&unit);
	}
}

/* Checks an undeclared function that is called, which is declared as returning int, and an undeclared name that is not. */
static void
test_sema_implicit_decl(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *call;
	const struct fe_expr *callee;
	int status;

	/* The call is accepted, with a warning under -Wall, and the function is function() returning int. */
	status = open_source(&unit, "x86_64", "void h(void) { k2(1); }\n", FE_TEST_NO_CODEGEN | FE_TEST_WALL);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK(fe_test_diag_contains(&unit, "implicit declaration of function 'k2'") != 0);
	body = fe_test_function_body(&unit, "h");
	CHECK(body != NULL);
	if (body != NULL) {
		call = body->items[0]->expr;
		CHECK_U64(call->kind, FE_E_CALL);
		CHECK_STR(type_text(call->type), "int");
		callee = call->left;
		CHECK_U64(callee->kind, FE_E_CONVERT);
		CHECK_U64(callee->left->kind, FE_E_IDENT);
		CHECK(callee->left->symbol != NULL);
		if (callee->left->symbol != NULL) {
			CHECK_U64(callee->left->symbol->implicit, 1);
			CHECK_U64(callee->left->symbol->linkage, FE_LINK_EXTERNAL);
			CHECK_STR(type_text(callee->left->symbol->type), "function() returning int");
		}
	}

	fe_test_close(&unit);

	/* Without -Wall nothing is said. */
	status = open_source(&unit, "x86_64", "void h(void) { k2(1); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	/* The declaration is for the block: a second call in it needs none, and another function declares it again. */
	status = open_source(&unit, "x86_64", "void h(void) { k2(1); k2(2, 3); }\nvoid h2(void) { k2(4); }\n", FE_TEST_NO_CODEGEN | FE_TEST_WALL);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 2);
	fe_test_close(&unit);

	/* A name that is not called is not declared. */
	status = open_source(&unit, "x86_64", "void h3(void) { y2 = 1; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "undeclared identifier 'y2'") != 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "void h4(void) { (void)undeclared_name; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A type name is not a value. */
	status = open_source(&unit, "x86_64", "typedef int T; void h5(void) { int x; x = T; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A function that is declared later with a prototype agrees with the implicit declaration. */
	status = open_source(&unit, "x86_64", "void h6(void) { k3(1); }\nint k3(int);\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* An enumeration constant is an int constant, not an object. */
	status = open_source(&unit, "x86_64", "enum E { A = 5 }; int h7(void) { return A; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	body = fe_test_function_body(&unit, "h7");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK_U64(body->items[0]->expr->kind, FE_E_INT);
		CHECK_U64(body->items[0]->expr->int_value, 5);
	}

	fe_test_close(&unit);
}

/* Checks the va_ builtins on the three targets: where they may be used, the type they give, and the address they take. */
static void
test_sema_va(void)
{
	static const char *const targets[] = { "x86_64", "arm64", "riscv64" };
	static const char good_source[] =
		"#include <stdarg.h>\n"
		"int g(int last, ...)\n"
		"{\n"
		"\tva_list ap;\n"
		"\tint v;\n"
		"\tva_start(ap, last);\n"
		"\tv = va_arg(ap, int);\n"
		"\tva_end(ap);\n"
		"\treturn v;\n"
		"}\n";
	static const char copy_source[] =
		"#include <stdarg.h>\n"
		"int g(int last, ...)\n"
		"{\n"
		"\tva_list ap;\n"
		"\tva_list ap2;\n"
		"\tva_start(ap, last);\n"
		"\tva_copy(ap2, ap);\n"
		"\tva_end(ap2);\n"
		"\tva_end(ap);\n"
		"\treturn 0;\n"
		"}\n";
	struct fe_test_unit unit;
	const struct fe_expr *root;
	const struct fe_stmt *body;
	const struct fe_symbol *symbol;
	struct typing typing;
	size_t index;
	int status;

	/* A list is started, read and ended in a function with a variable argument list, on every target. */
	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		status = open_source(&unit, targets[index], good_source, FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		CHECK_U64(unit.diag.error_count, 0);
		CHECK_U64(unit.diag.warning_count, 0);
		body = fe_test_function_body(&unit, "g");
		CHECK(body != NULL);
		if (body != NULL) {
			/* The list has its address taken, which keeps it out of a register; the plain int does not. */
			symbol = declared_symbol(body, 0);
			CHECK(symbol != NULL);
			if (symbol != NULL) {
				CHECK_STR(symbol->name, "ap");
				CHECK_U64(symbol->address_taken, 1);
			}

			symbol = declared_symbol(body, 1);
			CHECK(symbol != NULL);
			if (symbol != NULL) {
				CHECK_STR(symbol->name, "v");
				CHECK_U64(symbol->address_taken, 0);
			}
		}

		fe_test_close(&unit);
	}

	/* va_copy takes both lists. */
	status = open_source(&unit, "x86_64", copy_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	body = fe_test_function_body(&unit, "g");
	CHECK(body != NULL);
	if (body != NULL) {
		symbol = declared_symbol(body, 1);
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_STR(symbol->name, "ap2");
			CHECK_U64(symbol->address_taken, 1);
		}
	}

	fe_test_close(&unit);

	/* va_start alone takes the address of the list, and so does the second list of va_copy. */
	status = open_source(&unit, "x86_64", "#include <stdarg.h>\nint h(int n, ...) { va_list ap; va_start(ap, n); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	body = fe_test_function_body(&unit, "h");
	symbol = declared_symbol(body, 0);
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->address_taken, 1);

	fe_test_close(&unit);

	root = open_expression(&unit, "x86_64", "#include <stdarg.h>\nva_list ap, bp;", "va_copy(ap, bp)", FE_TEST_NO_CODEGEN);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK_U64(root->left->symbol->address_taken, 1);
		CHECK_U64(root->right->symbol->address_taken, 1);
	}

	fe_test_close(&unit);

	/* va_start is refused in a function that has no variable argument list. */
	status = open_source(&unit, "x86_64", "#include <stdarg.h>\nint h(int last) { va_list ap; va_start(ap, last); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A second operand that is not the last named parameter is warned about. */
	status = open_source(&unit, "x86_64", "#include <stdarg.h>\nint h(int a, int b, ...) { va_list ap; va_start(ap, a); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "#include <stdarg.h>\nint h(int a, int b, ...) { va_list ap; va_start(ap, b); return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	/* A list passed as a parameter is the pointer the list decays to, and it is accepted. */
	status = open_source(&unit, "x86_64", "#include <stdarg.h>\nint h(int n, va_list ap) { return va_arg(ap, int); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* The type of va_arg is the type asked for. */
	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, int)", &typing);
	CHECK(typing.ok != 0);
	CHECK_STR(typing.type, "int");
	CHECK_U64(typing.errors, 0);
	CHECK_U64(typing.warnings, 0);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, const long)", &typing);
	CHECK_STR(typing.type, "long");
	CHECK_U64(typing.errors, 0);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, double)", &typing);
	CHECK_STR(typing.type, "double");
	CHECK_U64(typing.errors, 0);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, const char *)", &typing);
	CHECK_STR(typing.type, "pointer to const char");
	CHECK_U64(typing.errors, 0);

	/* A type that is promoted when passed through ... is warned about. */
	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, char)", &typing);
	CHECK_STR(typing.type, "char");
	CHECK_U64(typing.errors, 0);
	CHECK_U64(typing.warnings, 1);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, float)", &typing);
	CHECK_U64(typing.warnings, 1);

	/* va_end and va_copy have no value. */
	type_it("x86_64", "#include <stdarg.h>\nva_list ap, bp;", "va_end(ap)", &typing);
	CHECK_STR(typing.type, "void");
	CHECK_U64(typing.errors, 0);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap, bp;", "va_copy(ap, bp)", &typing);
	CHECK_STR(typing.type, "void");
	CHECK_U64(typing.errors, 0);

	/* A first operand that is not a list, a type that is not complete, and a second list that is not one are refused. */
	type_it("x86_64", "#include <stdarg.h>\nint x;", "va_end(x)", &typing);
	CHECK_U64(typing.errors, 1);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap;", "va_arg(ap, void)", &typing);
	CHECK_U64(typing.errors, 1);

	type_it("x86_64", "#include <stdarg.h>\nva_list ap; int x;", "va_copy(ap, x)", &typing);
	CHECK_U64(typing.errors, 1);
}

/* Checks that a mistake is reported once, and the mistakes the other checks leave: an unknown member, a wrong type of operand, a controlling expression that is not an integer. */
static void
test_sema_errors(void)
{
	static const struct typing_case once_cases[] = {
		{ "(1 + undefined_name) * 2", NULL, 1, 0 },
		{ "undefined_name", NULL, 1, 0 },
		{ "-undefined_name", NULL, 1, 0 },
		{ "undefined_name[1]", NULL, 1, 0 },
		{ "undefined_name = 1", NULL, 1, 0 },
		{ "x = undefined_name", NULL, 1, 0 },
		{ "1 ? undefined_name : 2", NULL, 1, 0 },
		{ "f(undefined_name, 1)", NULL, 1, 0 },
		{ "f(1, undefined_name)", NULL, 1, 0 },
		{ "f(undefined_name, undefined_name)", NULL, 2, 0 },
		{ "undefined_name(1)", "int", 0, 0 },
		{ "((1 + undefined_name) * 2) + (3 - undefined_name2)", NULL, 2, 0 },
		{ "undefined_name + undefined_name2", NULL, 2, 0 },
		{ "(char)undefined_name", NULL, 1, 0 },
		{ "sizeof(undefined_name)", NULL, 1, 0 },
		{ "s.nomember", NULL, 1, 0 },
		{ "s.m.x", NULL, 1, 0 },
		{ "sp->m.x", NULL, 1, 0 },
		{ "p->m", NULL, 1, 0 },
		{ "x->m", NULL, 1, 0 },
		{ "x.m", NULL, 1, 0 },
		{ "*x", NULL, 1, 0 },
		{ "x()", NULL, 1, 0 },
		{ "sizeof(struct Incomplete)", NULL, 1, 0 },
		{ "sizeof(struct Incomplete) + 1", NULL, 1, 0 },
		{ "sizeof(void)", NULL, 1, 0 },
		{ "ip->m", NULL, 1, 0 },
		{ "__builtin_offsetof(struct BF, f)", NULL, 1, 0 },
		{ "__builtin_offsetof(int, x)", NULL, 1, 0 },
		{ "__builtin_offsetof(struct S, nomember)", NULL, 1, 0 },
		{ "__builtin_offsetof(struct S, m[1])", NULL, 1, 0 },
		{ "__builtin_offsetof(struct S, m)", "unsigned long", 0, 0 },
		{ "sizeof(f)", NULL, 1, 0 },
		{ "(struct S)x", NULL, 1, 0 },
		{ "(int)s", NULL, 1, 0 },
		{ "(int *)1.5", NULL, 1, 0 },
		{ "(double)p", NULL, 1, 0 },
		{ "(const int)1", "int", 0, 0 },
	{ "(void)s", "void", 0, 0 },
		{ "(char)p", "char", 0, 0 },
		{ "(int *)x", "pointer to int", 0, 0 },
		{ "s + 1", NULL, 1, 0 },
		{ "s && 1", NULL, 1, 0 },
		{ "!s", NULL, 1, 0 },
		{ "~1.5f", NULL, 1, 0 },
		{ "x ? s : s", "struct S", 0, 0 },
		{ "x, s", "struct S", 0, 0 },
		{ "x++ + ++x", "int", 0, 0 }
	};
	static const char switch_source[] =
		"struct S { int a; };\n"
		"void f(double d, int *p, struct S s, int i)\n"
		"{\n"
		"\tswitch (d) { case 1: ; }\n"
		"\tswitch (p) { case 1: ; }\n"
		"\tswitch (s) { case 1: ; }\n"
		"\tswitch (i) { case 1: ; }\n"
		"}\n";
	struct fe_test_unit unit;
	int status;

	/* A mistake is reported once, by the check that finds it, whatever surrounds it. */
	check_typings("x86_64", "int x; int *p; struct S { int m; } s; struct S *sp; struct Inc *ip; struct BF { int f:3; } bf; int f(int, int);", once_cases, ZC_COUNTOF(once_cases));

	/* The controlling expression of a switch has to be an integer, and each mistake is reported once. */
	status = open_source(&unit, "x86_64", switch_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 3);
	fe_test_close(&unit);

	/* A condition that is not a scalar is refused, and one that is a pointer or a number is accepted. */
	status = open_source(&unit, "x86_64", "struct S { int a; }; void f(struct S s, int *p, double d) { if (s) ; if (p) ; if (d) ; while (s) ; for (;s;) ; do ; while (s); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 4);
	fe_test_close(&unit);

	/* An array or a function is a valid condition: it becomes a pointer. */
	status = open_source(&unit, "x86_64", "int f(void); void g(void) { int arr[2]; if (arr) ; while (f) ; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* A return that does not match the function is reported once, and the function is still read. */
	status = open_source(&unit, "x86_64", "struct S { int a; }; int f(struct S s) { return s; } int g(void) { return 1; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_function_body(&unit, "g") != NULL);
	fe_test_close(&unit);
}

/*
 * Reads prefix, count times repeat and suffix without code generation and
 * returns the errors reported; *has_message tells whether they say an
 * expression is nested too deeply.
 */
static unsigned long
repeat_errors(
	const char *prefix,
	const char *repeat,
	unsigned long count,
	const char *suffix,
	int *has_message)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	unsigned long index;
	unsigned long errors;
	int status;

	/* Builds the source text. */
	zc_buf_init(&source);
	zc_buf_puts(&source, prefix);
	for (index = 0; index < count; index++)
		zc_buf_puts(&source, repeat);

	zc_buf_puts(&source, suffix);
	zc_buf_putc(&source, 0);

	/* Reads and checks it. */
	status = open_source(&unit, "x86_64", (const char *)source.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&source);
	if (status != 0)
		return 999;

	errors = fe_test_error_count(&unit);
	*has_message = fe_test_diag_contains(&unit, "is nested too deeply");
	CHECK_U64(unit.ctx.nesting, 0);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/*
 * Checks the height limit of an expression tree: the statement around the
 * expression is one level, and so is every node from the root to the first
 * operand, so 1022 additions read and 1023 do not.  A tree far past the limit
 * is an error and not a crash, for every shape the parser reads in a loop.
 */
static void
test_sema_nesting_limit(void)
{
	unsigned long errors;
	int found;

	errors = repeat_errors("int f(int a){ return a", "+a", 1022, ";}\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	/* Both operands of the deepest addition are one level too deep, so each reports it. */
	errors = repeat_errors("int f(int a){ return a", "+a", 1023, ";}\n", &found);
	CHECK_U64(errors, 2);
	CHECK_I64(found, 1);

	/* Long left-leaning chains. */
	errors = repeat_errors("char *p; int f(void){ return p", "[0]", 2000, ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = repeat_errors("struct s { struct s *n; int v; }; int f(struct s *p){ return p", "->n", 2000, "->v;}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = repeat_errors("int f(int a){ return (a", ",a", 2000, ");}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = repeat_errors("int f(int a){ return a", "&&a", 100000, ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
}

/*
 * Checks that the address-of operator does not take a type past the depth
 * limit: each declaration takes the address of the one before it.
 */
static void
test_sema_address_chain(void)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	char line[64];
	unsigned long index;
	unsigned long errors;
	int status;

	/* A chain of 1100 declarations, each typed as the address of the previous one. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "int p0;\n");
	for (index = 0; index < 1100; index++) {
		sprintf(line, "extern typeof(&p%lu) p%lu;\n", index, index + 1);
		zc_buf_puts(&source, line);
	}

	zc_buf_putc(&source, 0);
	status = fe_test_open(&unit, "x86_64", (const char *)source.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&source);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* typeof needs C23; the unit is opened as C90, so the standard and the keyword table are changed before the first token. */
	unit.options.standard = FE_STD_C23;
	unit.pp_options.standard = PP_STD_C23;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
	fe_test_parse(&unit);

	/* The first address past the limit is reported, and so is every one after it, which cannot be typed either. */
	errors = fe_test_error_count(&unit);
	CHECK(errors >= 1);
	CHECK_I64(fe_test_diag_contains(&unit, "type is nested too deeply"), 1);
	CHECK_U64(unit.ctx.nesting, 0);
	fe_test_close(&unit);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_sema_constant_types();
	test_sema_arith_types();
	test_sema_pointer_ops();
	test_sema_lvalues();
	test_sema_calls();
	test_sema_conditional();
	test_sema_assign_rules();
	test_sema_pointer_qualifier_conversions();
	test_sema_pointer_pair_errors();
	test_sema_null_pointer();
	test_sema_implicit_decl();
	test_sema_va();
	test_sema_errors();
	test_sema_nesting_limit();
	test_sema_address_chain();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_sema");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

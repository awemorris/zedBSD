/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of expression and statement syntax.
 *
 * Each case puts source text in the body of a function, reads it in the
 * syntax-only mode, and compares the S-expression dump of the tree with a
 * text written by hand from the grammar of C90 6.3 (expressions) and 6.6
 * (statements): the precedence and associativity of the operators, which
 * decide where the parentheses go, and the nesting of the statements.  In
 * this mode a case value is known only when it is an integer literal.
 *
 * Values referenced: [C90] 6.3.1 to 6.3.17 (the expression grammar and the
 * order of the operators), 6.5.5 (type names), 6.6.1 to 6.6.6 (statements),
 * 6.1.3 (constants), 6.1.4 (string literals); every expected text is derived
 * by hand from those rules.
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
 * One source text and the dump of the tree the grammar gives it.
 */
struct dump_case {
	const char *source;
	const char *expected;
};

static int open_body(struct fe_test_unit *unit, const char *result, const char *body, unsigned flags);
static void check_expression(const char *expression, const char *expected);
static void check_body(const char *result, const char *body, const char *expected);
static void check_body_with_errors(const char *result, const char *body, const char *expected, unsigned long errors);
static int open_unit_source(struct fe_test_unit *unit, const char *source, unsigned flags);
static unsigned long body_errors(const char *result, const char *body);
static unsigned long body_warnings(const char *result, const char *body, unsigned flags);
static const struct fe_expr *first_expression(const struct fe_test_unit *unit, const struct fe_stmt *body);
static void check_dumps(const struct dump_case *cases, size_t count);
static unsigned long nesting_errors(const char *prefix, const char *open, unsigned long count, const char *middle, const char *close, const char *suffix, int *has_message);

/*
 * The expressions whose tree is decided by the precedence and the
 * associativity of the binary operators (6.3.5 to 6.3.17).
 */
static const struct dump_case precedence_cases[] = {
	{ "a + b * c", "(+ a (* b c))" },
	{ "a * b + c", "(+ (* a b) c)" },
	{ "a - b - c", "(- (- a b) c)" },
	{ "a = b = c", "(= a (= b c))" },
	{ "a < b == c < d", "(== (< a b) (< c d))" },
	{ "a & b ^ c | d", "(| (^ (& a b) c) d)" },
	{ "a | b ^ c & d", "(| a (^ b (& c d)))" },
	{ "a || b && c", "(|| a (&& b c))" },
	{ "a && b || c", "(|| (&& a b) c)" },
	{ "a << 1 >> 2", "(>> (<< a 1) 2)" },
	{ "a, b = c", "(, a (= b c))" },
	{ "a, b, c", "(, (, a b) c)" },
	{ "a * b / c % d", "(% (/ (* a b) c) d)" },
	{ "a + b << c", "(<< (+ a b) c)" },
	{ "a << b + c", "(<< a (+ b c))" },
	{ "a < b << c", "(< a (<< b c))" },
	{ "a == b != c", "(!= (== a b) c)" },
	{ "a == b & c", "(& (== a b) c)" },
	{ "a & b == c", "(& a (== b c))" },
	{ "a ^ b & c", "(^ a (& b c))" },
	{ "a < b > c <= d >= e", "(>= (<= (> (< a b) c) d) e)" },
	{ "a && b && c", "(&& (&& a b) c)" },
	{ "a || b || c", "(|| (|| a b) c)" },
	{ "(a + b) * c", "(* (+ a b) c)" },
	{ "a - (b - c)", "(- a (- b c))" },
	{ "a ? b : c || d", "(?: a b (|| c d))" },
	{ "a || b ? c : d", "(?: (|| a b) c d)" },
	{ "a = b || c", "(= a (|| b c))" },
	{ "a / b", "(/ a b)" },
	{ "a % b", "(% a b)" },
	{ "a >> b", "(>> a b)" },
	{ "a > b", "(> a b)" },
	{ "a <= b", "(<= a b)" }
};

/*
 * The unary, cast and sizeof expressions (6.3.3, 6.3.4).
 */
static const struct dump_case unary_cases[] = {
	{ "-x", "(neg x)" },
	{ "+x", "(pos x)" },
	{ "*p++", "(deref (post++ p))" },
	{ "&*p", "(addr (deref p))" },
	{ "(T)x", "(cast <int> x)" },
	{ "(a)", "a" },
	{ "sizeof (int)", "(sizeof-type <int>)" },
	{ "sizeof (x)", "(sizeof x)" },
	{ "sizeof x + 1", "(+ (sizeof x) 1)" },
	{ "- - x", "(neg (neg x))" },
	{ "!~x", "(! (~ x))" },
	{ "++x", "(pre++ x)" },
	{ "--x", "(pre-- x)" },
	{ "sizeof sizeof x", "(sizeof (sizeof x))" },
	{ "sizeof (T) + 1", "(+ (sizeof-type <int>) 1)" },
	{ "sizeof (int[10])", "(sizeof-type <array[10] of int>)" },
	{ "sizeof x[0]", "(sizeof (index x 0))" },
	{ "(char *) p", "(cast <pointer to char> p)" },
	{ "(T) -x", "(cast <int> (neg x))" },
	{ "(unsigned) x + y", "(+ (cast <unsigned int> x) y)" },
	{ "(int (*)(void)) p", "(cast <pointer to function(void) returning int> p)" },
	{ "(T)(x)", "(cast <int> x)" },
	{ "(T)(T)x", "(cast <int> (cast <int> x))" },
	{ "-x * y", "(* (neg x) y)" },
	{ "- ++x", "(neg (pre++ x))" },
	{ "++ -x", "(pre++ (neg x))" },
	{ "&a[1]", "(addr (index a 1))" },
	{ "*p.m", "(deref (. p m))" },
	{ "(const char *) &x", "(cast <pointer to const char> (addr x))" },
	{ "sizeof (struct S)", "(sizeof-type <struct S>)" },
	{ "(void) f()", "(cast <void> (call f))" },
	{ "(a) + b", "(+ a b)" },
	{ "-(T)x", "(neg (cast <int> x))" },
	{ "!(char)x", "(! (cast <char> x))" },
	{ "&(T)x", "(addr (cast <int> x))" }
};

/*
 * The postfix expressions (6.3.2).
 */
static const struct dump_case postfix_cases[] = {
	{ "a[i].m->n", "(-> (. (index a i) m) n)" },
	{ "f(a, (b, c))", "(call f a (, b c))" },
	{ "f()", "(call f)" },
	{ "p--", "(post-- p)" },
	{ "p++", "(post++ p)" },
	{ "a[1][2]", "(index (index a 1) 2)" },
	{ "f(1)(2)", "(call (call f 1) 2)" },
	{ "s.a.b", "(. (. s a) b)" },
	{ "p->q->r", "(-> (-> p q) r)" },
	{ "a[i]++", "(post++ (index a i))" },
	{ "f(x)->m", "(-> (call f x) m)" },
	{ "a[i, j]", "(index a (, i j))" },
	{ "f(a = 1, b)", "(call f (= a 1) b)" },
	{ "f(a ? b : c)", "(call f (?: a b c))" },
	{ "p->m++", "(post++ (-> p m))" },
	{ "(*p).m", "(. (deref p) m)" },
	{ "f(1, 2, 3)", "(call f 1 2 3)" },
	{ "a.b[3]", "(index (. a b) 3)" }
};

/*
 * The conditional and assignment expressions (6.3.15, 6.3.16).
 */
static const struct dump_case assign_cases[] = {
	{ "a ? b : c ? d : e", "(?: a b (?: c d e))" },
	{ "a ? b, c : d", "(?: a (, b c) d)" },
	{ "x += y *= 2", "(+= x (*= y 2))" },
	{ "a -= 1", "(-= a 1)" },
	{ "a /= 1", "(/= a 1)" },
	{ "a %= 1", "(%= a 1)" },
	{ "a <<= 1", "(<<= a 1)" },
	{ "a >>= 1", "(>>= a 1)" },
	{ "a &= 1", "(&= a 1)" },
	{ "a ^= 1", "(^= a 1)" },
	{ "a |= 1", "(|= a 1)" },
	{ "a = b ? c : d", "(= a (?: b c d))" },
	{ "a ? b : c = d", "(= (?: a b c) d)" },
	{ "a ? b ? c : d : e", "(?: a (?: b c d) e)" },
	{ "a = b, c = d", "(, (= a b) (= c d))" },
	{ "a = b += c", "(= a (+= b c))" },
	{ "a ? b : (c, d)", "(?: a b (, c d))" }
};

/*
 * The primary expressions: constants of every kind and the builtins.
 */
static const struct dump_case primary_cases[] = {
	{ "1", "1" },
	{ "0x10", "16" },
	{ "017", "15" },
	{ "4294967296", "4294967296" },
	{ "18446744073709551615", "18446744073709551615" },
	{ "'a'", "97" },
	{ "'\\377'", "-1" },
	{ "1.5", "f:3ff8000000000000" },
	{ "1.5f", "f:3fc00000" },
	{ "1.0L", "f:3fff0000000000000000000000000000" },
	{ "\"ab\"", "\"ab\"" },
	{ "\"a\" \"b\"", "\"ab\"" },
	{ "\"a\\\"b\\\\\"", "\"a\\\"b\\\\\"" },
	{ "\"a\\n\"", "\"a\\x0a\"" },
	{ "\"\"", "\"\"" },
	{ "L\"ab\"", "L\"ab\"" },
	{ "x", "x" },
	{ "__builtin_va_start(ap, last)", "(va_start ap last)" },
	{ "__builtin_va_arg(ap, int)", "(va_arg ap <int>)" },
	{ "__builtin_va_arg(ap, char *)", "(va_arg ap <pointer to char>)" },
	{ "__builtin_va_end(ap)", "(va_end ap)" },
	{ "__builtin_va_copy(d, s)", "(va_copy d s)" },
	{ "__builtin_offsetof(struct S, a)", "(offsetof <struct S> .a)" },
	{ "__builtin_offsetof(struct S, a.b[2].c)", "(offsetof <struct S> .a .b [2] .c)" },
	{ "__builtin_offsetof(T, a[1 + 2])", "(offsetof <int> .a [(+ 1 2)])" },
	{ "__builtin_va_arg(ap, int) + 1", "(+ (va_arg ap <int>) 1)" }
};

/* Checks parse precedence. */
static void
test_parse_precedence(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *expr;
	int status;

	/* Every case reads as the grammar says. */
	check_dumps(precedence_cases, ZC_COUNTOF(precedence_cases));

	/* A parenthesized expression is marked, for the warnings that ask for it. */
	status = open_body(&unit, "void", "{ (a + b) * c; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	expr = first_expression(&unit, body);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_U64(expr->kind, FE_E_BINARY);
		CHECK_U64(expr->op, FE_P_STAR);
		CHECK_U64(expr->parenthesized, 0);
		CHECK_U64(expr->loc.line, 4);
		CHECK_U64(expr->loc.column, 11);
		CHECK_U64(expr->left->parenthesized, 1);
		CHECK_U64(expr->right->parenthesized, 0);
		CHECK_U64(body->items[0]->loc.line, 4);
		CHECK_U64(body->items[0]->loc.column, 3);
	}

	fe_test_close(&unit);

	/* The shape of the nodes the dump hides: operators and their kinds. */
	status = open_body(&unit, "void", "{ a && b || c; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	body = fe_test_function_body(&unit, "f");
	expr = first_expression(&unit, body);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_U64(expr->kind, FE_E_OROR);
		CHECK_U64(expr->left->kind, FE_E_ANDAND);
		CHECK_U64(expr->right->kind, FE_E_IDENT);
		CHECK_STR(expr->right->name, "c");
	}

	fe_test_close(&unit);

	/* A compound assignment keeps the binary operator it applies. */
	status = open_body(&unit, "void", "{ a <<= 1; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	body = fe_test_function_body(&unit, "f");
	expr = first_expression(&unit, body);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_U64(expr->kind, FE_E_COMPOUND);
		CHECK_U64(expr->op, FE_P_SHL);
	}

	fe_test_close(&unit);

	/* Expressions with a missing operand are errors, one for each. */
	CHECK_U64(body_errors("void", "{ a + ; }"), 1);
	CHECK_U64(body_errors("void", "{ a * / b; }"), 1);
	CHECK_U64(body_errors("void", "{ ( a ; }"), 1);
	CHECK_U64(body_errors("void", "{ a ? b ; }"), 1);
	CHECK_U64(body_errors("void", "{ a +; b; }"), 1);
}

/* Checks parse unary cast sizeof. */
static void
test_parse_unary_cast_sizeof(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *expr;
	int status;

	/* Every case reads as the grammar says. */
	check_dumps(unary_cases, ZC_COUNTOF(unary_cases));

	/* A name that an inner declaration made an object is no longer a type name, so (T) * x is a product. */
	check_body("void", "{ int T; (T) * x; }", "(block <decl T : int> (expr (* T x)))");

	/* The cast keeps its type operand and sizeof of a type keeps its operand too. */
	status = open_body(&unit, "void", "{ (long) x; sizeof (short); }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK_U64(body->item_count, 2);
		expr = body->items[0]->expr;
		CHECK_U64(expr->kind, FE_E_CAST);
		CHECK_U64(expr->type_operand->kind, FE_TY_LONG);
		CHECK_STR(expr->left->name, "x");
		expr = body->items[1]->expr;
		CHECK_U64(expr->kind, FE_E_SIZEOF_TYPE);
		CHECK_U64(expr->type_operand->kind, FE_TY_SHORT);
	}

	fe_test_close(&unit);

	/* A constant keeps the type its suffix and its size gave it, and a character constant is marked. */
	status = open_body(&unit, "void", "{ 10u; 4294967296; 'a'; 1.5f; 2.5; 3.5L; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK_U64(body->item_count, 6);
		CHECK_U64(body->items[0]->expr->int_type, FE_ICT_UINT);
		CHECK_U64(body->items[0]->expr->is_char_constant, 0);
		CHECK_U64(body->items[1]->expr->int_type, FE_ICT_LONG);
		CHECK_U64(body->items[2]->expr->is_char_constant, 1);
		CHECK_U64(body->items[2]->expr->char_kind, FE_CHAR_PLAIN);
		CHECK_U64(body->items[3]->expr->float_type, FE_FCT_FLOAT);
		CHECK_U64(body->items[4]->expr->float_type, FE_FCT_DOUBLE);
		CHECK_U64(body->items[5]->expr->float_type, FE_FCT_LONG_DOUBLE);
	}

	fe_test_close(&unit);

	/* A string literal keeps its element bytes. */
	status = open_body(&unit, "void", "{ \"a\" \"bc\"; L\"x\"; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		expr = body->items[0]->expr;
		CHECK_U64(expr->kind, FE_E_STRING);
		CHECK_U64(expr->string->element_count, 4);
		CHECK_U64(expr->string->element_size, 1);
		CHECK_U64(expr->string->wide, 0);
		CHECK_MEM(expr->string->bytes, "abc", 4);
		expr = body->items[1]->expr;
		CHECK_U64(expr->string->wide, 1);
		CHECK_U64(expr->string->char_kind, FE_CHAR_WIDE);
		CHECK_U64(expr->string->element_count, 2);
		CHECK_U64(expr->string->element_size, 4);
	}

	fe_test_close(&unit);

	/* A type name that is not one, and a sizeof with nothing to size, are errors. */
	CHECK_U64(body_errors("void", "{ sizeof (int; }"), 1);
	CHECK_U64(body_errors("void", "{ (int) ; }"), 1);
	CHECK_U64(body_errors("void", "{ sizeof ; }"), 1);
	CHECK_U64(body_errors("void", "{ (struct) x; }"), 1);
}

/* Checks parse postfix. */
static void
test_parse_postfix(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *expr;
	int status;

	/* Every case reads as the grammar says. */
	check_dumps(postfix_cases, ZC_COUNTOF(postfix_cases));

	/* The arguments of a call are kept in order in the node. */
	status = open_body(&unit, "void", "{ f(a, b + 1, c); g(); }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		expr = body->items[0]->expr;
		CHECK_U64(expr->kind, FE_E_CALL);
		CHECK_U64(expr->arg_count, 3);
		CHECK_STR(expr->left->name, "f");
		CHECK_STR(expr->args[0]->name, "a");
		CHECK_U64(expr->args[1]->kind, FE_E_BINARY);
		CHECK_STR(expr->args[2]->name, "c");
		expr = body->items[1]->expr;
		CHECK_U64(expr->arg_count, 0);
		CHECK(expr->args == NULL);
	}

	fe_test_close(&unit);

	/* A member selection keeps the name of the member. */
	status = open_body(&unit, "void", "{ s.m; p->n; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK_U64(body->items[0]->expr->kind, FE_E_MEMBER);
		CHECK_STR(body->items[0]->expr->member_name, "m");
		CHECK_U64(body->items[1]->expr->kind, FE_E_ARROW);
		CHECK_STR(body->items[1]->expr->member_name, "n");
	}

	fe_test_close(&unit);

	/* The designator of offsetof keeps its steps. */
	status = open_body(&unit, "void", "{ __builtin_offsetof(struct S, a.b[2]); }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		expr = body->items[0]->expr;
		CHECK_U64(expr->kind, FE_E_OFFSETOF);
		CHECK_U64(expr->designator_count, 3);
		CHECK_STR(expr->designators[0].member, "a");
		CHECK_STR(expr->designators[1].member, "b");
		CHECK(expr->designators[2].member == NULL);
		CHECK_U64(expr->designators[2].index->int_value, 2);
	}

	fe_test_close(&unit);

	/* Broken suffixes are errors, one for each. */
	CHECK_U64(body_errors("void", "{ a.; }"), 1);
	CHECK_U64(body_errors("void", "{ a->1; }"), 1);
	CHECK_U64(body_errors("void", "{ a[; }"), 1);
	CHECK_U64(body_errors("void", "{ a[1; }"), 1);
	CHECK_U64(body_errors("void", "{ f(a b); }"), 1);
	CHECK_U64(body_errors("void", "{ f(a,); }"), 1);
	CHECK_U64(body_errors("void", "{ __builtin_va_arg(ap, 3); }"), 1);
	CHECK_U64(body_errors("void", "{ __builtin_offsetof(struct S, ); }"), 1);
}

/* Checks parse conditional assign. */
static void
test_parse_conditional_assign(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_expr *expr;
	int status;

	/* Every case reads as the grammar says. */
	check_dumps(assign_cases, ZC_COUNTOF(assign_cases));

	/* The constants and the builtins read as written. */
	check_dumps(primary_cases, ZC_COUNTOF(primary_cases));

	/* The parts of a conditional expression are kept in their fields. */
	status = open_body(&unit, "void", "{ a ? b : c; }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	body = fe_test_function_body(&unit, "f");
	expr = first_expression(&unit, body);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_U64(expr->kind, FE_E_COND);
		CHECK_STR(expr->left->name, "a");
		CHECK_STR(expr->right->name, "b");
		CHECK_STR(expr->third->name, "c");
	}

	fe_test_close(&unit);

	/* A constant expression is the syntax of a conditional expression; in this mode a case label that is not a literal is left unevaluated. */
	check_body("void", "{ switch (a) { case 1 ? 2 : 3: ; } }", "(block (switch a (block (case (?: 1 2 3) (null)))))");

	/* A conditional expression that is incomplete is an error, one for each. */
	CHECK_U64(body_errors("void", "{ a ? : c; }"), 1);
	CHECK_U64(body_errors("void", "{ a ? b : ; }"), 1);
	CHECK_U64(body_errors("void", "{ a = ; }"), 1);
	CHECK_U64(body_errors("void", "{ = a; }"), 1);
}

/* Checks parse statements. */
static void
test_parse_statements(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	int status;

	/* The else belongs to the nearest if. */
	check_body("void", "{ if (a) if (b) x; else y; }", "(block (if a (if b (expr x) (expr y))))");
	check_body("void", "{ if (a) x; else y; }", "(block (if a (expr x) (expr y)))");
	check_body("void", "{ if (a) x; }", "(block (if a (expr x)))");
	check_body("void", "{ if (a) { x; } else if (b) y; else z; }", "(block (if a (block (expr x)) (if b (expr y) (expr z))))");
	check_body("void", "{ if (a) { if (b) x; } else y; }", "(block (if a (block (if b (expr x))) (expr y)))");

	/* The loops. */
	check_body("void", "{ while (a) ; }", "(block (while a (null)))");
	check_body("void", "{ do x; while (a); }", "(block (do (expr x) a))");
	check_body("void", "{ for (;;) ; }", "(block (for - - - (null)))");
	check_body("void", "{ for (i = 0; i < n; i++) s; }", "(block (for (= i 0) (< i n) (post++ i) (expr s)))");
	check_body("void", "{ for (; i < n;) s; }", "(block (for - (< i n) - (expr s)))");
	check_body("void", "{ for (i = 0, j = 1; ; i++, j++) ; }", "(block (for (, (= i 0) (= j 1)) - (, (post++ i) (post++ j)) (null)))");
	check_body("void", "{ while (a) while (b) x; }", "(block (while a (while b (expr x))))");
	check_body("void", "{ do { x; } while (a || b); }", "(block (do (block (expr x)) (|| a b)))");

	/* Blocks and declarations: the objects of a declaration are kept in order. */
	check_body("void", "{ int x; x = 1; }", "(block <decl x : int> (expr (= x 1)))");
	check_body("void", "{ int x, y; x = 1; }", "(block <decl x : int> <decl y : int> (expr (= x 1)))");
	check_body("void", "{ int a[3]; char *p; }", "(block <decl a : array[3] of int> <decl p : pointer to char>)");
	check_body("void", "{ int x; int y; }", "(block <decl x : int> <decl y : int>)");
	check_body("void", "{ { int x; } { char y; } }", "(block (block <decl x : int>) (block <decl y : char>))");
	check_body("void", "{ static int s; extern int e; typedef int U; struct S { int a; }; }", "(block)");
	check_body("void", "{ T x; x = 0; }", "(block <decl x : int> (expr (= x 0)))");
	check_body("void", "{ { } }", "(block (block))");
	check_body("void", "{ }", "(block)");

	/* The null statement and the expression statement. */
	check_body("void", "{ ; }", "(block (null))");
	check_body("void", "{ x; ; y; }", "(block (expr x) (null) (expr y))");

	/* A nested block can hide a type name with an object, and the type name is back after the block. */
	check_body("void", "{ T x; { int T; T = 1; } }", "(block <decl x : int> (block <decl T : int> (expr (= T 1))))");
	check_body("void", "{ { int T; T = 1; } { T y; y = 2; } }", "(block (block <decl T : int> (expr (= T 1))) (block <decl y : int> (expr (= y 2))))");

	/* The scope record lists the objects of a block in order, and a static object is not among them. */
	status = open_body(&unit, "void", "{ int a; static int s; int d; { int b; int c; } }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK(body->scope != NULL);
		CHECK_U64(body->scope->count, 2);
		CHECK_STR(body->scope->symbols[0]->name, "a");
		CHECK_STR(body->scope->symbols[1]->name, "d");
		CHECK_U64(body->item_count, 3);
		CHECK_U64(body->items[0]->kind, FE_S_DECL);
		CHECK_U64(body->items[0]->decl_count, 1);
		CHECK_U64(body->items[2]->kind, FE_S_COMPOUND);
		CHECK_U64(body->items[2]->scope->count, 2);
		CHECK_STR(body->items[2]->scope->symbols[0]->name, "b");
		CHECK_STR(body->items[2]->scope->symbols[1]->name, "c");
		CHECK_U64(body->has_vla, 0);
	}

	fe_test_close(&unit);

	/* A statement that was damaged is dropped without a second report, and the next one is read. */
	check_body_with_errors("void", "{ x = ; y; }", "(block (expr (= x 0)) (expr y))", 1);
	check_body_with_errors("void", "{ x = 1 y = 2; }", "(block (expr (= x 1)) (expr (= y 2)))", 1);
	check_body_with_errors("void", "{ if (a x; y; }", "(block (if a (expr x)) (expr y))", 1);
	check_body_with_errors("void", "{ ) x; y; }", "(block (expr 0) (expr y))", 1);
	check_body_with_errors("void", "{ else x; y; }", "(block (expr 0) (expr y))", 1);
	check_body_with_errors("void", "{ do x; (a); y; }", "(block (do (expr x) (null)) (expr y))", 1);
	CHECK_U64(body_errors("void", "{ x;"), 1);
	CHECK_U64(body_errors("void", "{ if (a) L: }"), 1);
	CHECK_U64(body_errors("void", "{ while a) ; }"), 1);
}

/* Checks parse switch labels. */
static void
test_parse_switch_labels(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *stmt;
	const struct fe_switch_info *info;
	const struct fe_case *entry;
	int status;

	/* A switch with cases and a default, and labels with gotos. */
	check_body("void", "{ switch (a) { case 1: x; default: y; } }", "(block (switch a (block (case 1 (expr x)) (default (expr y)))))");
	check_body("void", "{ L: x; goto L; }", "(block (label L (expr x)) (goto L))");
	check_body("void", "{ goto L; L: x; }", "(block (goto L) (label L (expr x)))");
	check_body("void", "{ L: ; }", "(block (label L (null)))");
	check_body("void", "{ L: }", "(block (label L (null)))");
	check_body("void", "{ M: N: x; }", "(block (label M (null)) (label N (expr x)))");
	check_body("void", "{ switch (a) { case 'a': x; case 1 + 2: y; } }", "(block (switch a (block (case 97 (expr x)) (case (+ 1 2) (expr y)))))");
	check_body("void", "{ switch (a) { case 1: case 2: x; } }", "(block (switch a (block (case 1 (null)) (case 2 (expr x)))))");
	check_body("void", "{ switch (a) x; }", "(block (switch a (expr x)))");

	/* The case list holds the literal values in source order, with the default, and points back to its statements. */
	status = open_body(&unit, "void", "{ switch (a) { case 3: case 1: default: case 2: ; } }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		stmt = body->items[0];
		CHECK_U64(stmt->kind, FE_S_SWITCH);
		info = stmt->switch_info;
		CHECK(info != NULL);
		if (info != NULL) {
			CHECK_U64(info->cases.count, 4);
			CHECK_U64(info->has_default, 1);
			entry = zc_vec_at(&info->cases, 0);
			CHECK_U64(entry->value, 3);
			CHECK_U64(entry->is_default, 0);
			CHECK(entry->stmt->case_entry == entry);
			CHECK_U64(entry->stmt->kind, FE_S_CASE);
			entry = zc_vec_at(&info->cases, 1);
			CHECK_U64(entry->value, 1);
			entry = zc_vec_at(&info->cases, 2);
			CHECK_U64(entry->is_default, 1);
			CHECK(entry->stmt->case_entry == entry);
			CHECK_U64(entry->stmt->kind, FE_S_DEFAULT);
			entry = zc_vec_at(&info->cases, 3);
			CHECK_U64(entry->value, 2);
			CHECK(entry->stmt->case_entry == entry);
		}
	}

	fe_test_close(&unit);

	/* A nested switch has a list of its own, so the same value in each is not a duplicate. */
	status = open_body(&unit, "void", "{ switch (a) { case 1: switch (b) { case 1: ; default: ; } default: ; } }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* The tables of the parser are released with the body; the tree stays usable after the parse. */
	status = open_body(&unit, "void", "{ L: switch (a) { case 1: goto L; } }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		stmt = body->items[0];
		CHECK_U64(stmt->kind, FE_S_LABEL);
		CHECK_U64(stmt->label->label_defined, 1);
		CHECK(stmt->body->switch_info->cases.count == 1);
		CHECK_U64(stmt->body->body->items[0]->body->kind, FE_S_GOTO);
		CHECK(stmt->body->body->items[0]->body->label == stmt->label);
	}

	fe_test_close(&unit);

	/* A case or default outside a switch is an error, and so is the same value twice. */
	CHECK_U64(body_errors("void", "{ case 1: ; }"), 1);
	CHECK_U64(body_errors("void", "{ default: ; }"), 1);
	CHECK_U64(body_errors("void", "{ while (a) { case 1: ; } }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: case 1: ; } }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: case 2: case 1: ; } }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { case 0: default: ; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { } case 1: ; }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { } default: ; }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: case 2: case 1: case 1: ; } }"), 2);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: case 1: case 2: case 2: ; } }"), 2);
	CHECK_U64(body_errors("void", "{ switch (a) { default: ; default: ; } }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: switch (b) { case 1: ; } case 2: ; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1 + 1: case 1 + 1: ; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1: ; case 1: ; } }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { case 1 ; } }"), 1);

	/* A duplicate is reported at the later case, whatever the order of the values. */
	status = open_body(&unit, "void", "{\n switch (a) {\n case 1:\n case 2:\n case 1: ;\n case 1: ;\n } }", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 2);
	CHECK(fe_test_diag_contains(&unit, "test.c:8:2: error: duplicate case value") != 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:9:2: error: duplicate case value") != 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:6:2: error: duplicate case value") == 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:7:2: error: duplicate case value") == 0);
	fe_test_close(&unit);

	/* A label that is defined twice, a label that is used and not defined. */
	CHECK_U64(body_errors("void", "{ L: ; L: ; }"), 1);
	CHECK_U64(body_errors("void", "{ goto L; }"), 1);
	CHECK_U64(body_errors("void", "{ goto L; L: ; }"), 0);
	CHECK_U64(body_errors("void", "{ L: ; goto L; }"), 0);
	CHECK_U64(body_errors("void", "{ goto L; goto M; M: ; }"), 1);
	CHECK_U64(body_errors("void", "{ goto 1; }"), 1);
	CHECK_U64(body_errors("void", "{ goto L }"), 2);

	/* The same label name in two functions is two labels. */
	status = open_unit_source(&unit, "void g(void) { L: ; goto L; }\nvoid f(void) { goto L; L: ; }\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/* Checks parse jump checks. */
static void
test_parse_jump_checks(void)
{
	/* A break or a continue outside the statements it belongs to is an error. */
	CHECK_U64(body_errors("void", "{ break; }"), 1);
	CHECK_U64(body_errors("void", "{ continue; }"), 1);

	/* A break leaves a loop or a switch, a continue repeats a loop. */
	CHECK_U64(body_errors("void", "{ while (a) break; }"), 0);
	CHECK_U64(body_errors("void", "{ while (a) continue; }"), 0);
	CHECK_U64(body_errors("void", "{ for (;;) { break; } }"), 0);
	CHECK_U64(body_errors("void", "{ for (;;) { continue; } }"), 0);
	CHECK_U64(body_errors("void", "{ do break; while (a); }"), 0);
	CHECK_U64(body_errors("void", "{ do continue; while (a); }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { default: break; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { default: continue; } }"), 1);
	CHECK_U64(body_errors("void", "{ while (a) switch (b) { default: continue; } }"), 0);
	CHECK_U64(body_errors("void", "{ while (a) switch (b) { default: break; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { default: while (b) continue; } }"), 0);
	CHECK_U64(body_errors("void", "{ switch (a) { default: for (;;) break; break; } }"), 0);

	/* The counts return to zero when a loop or a switch ends. */
	CHECK_U64(body_errors("void", "{ while (a) ; break; }"), 1);
	CHECK_U64(body_errors("void", "{ while (a) ; continue; }"), 1);
	CHECK_U64(body_errors("void", "{ switch (a) { } break; }"), 1);
	CHECK_U64(body_errors("void", "{ for (;;) ; break; }"), 1);
	CHECK_U64(body_errors("void", "{ do ; while (a); break; }"), 1);
	CHECK_U64(body_errors("void", "{ while (a) { while (b) ; break; } }"), 0);
	CHECK_U64(body_errors("void", "{ if (a) break; }"), 1);

	/* A return with a value is an error in a function that returns void. */
	CHECK_U64(body_errors("void", "{ return; }"), 0);
	CHECK_U64(body_errors("void", "{ return 1; }"), 1);
	CHECK_U64(body_errors("int", "{ return 1; }"), 0);
	CHECK_U64(body_errors("int", "{ return; }"), 0);
	check_body("int", "{ return x + 1; }", "(block (return (+ x 1)))");
	check_body("int", "{ return; }", "(block (return))");
	check_body("int", "{ if (a) return 1; return 2; }", "(block (if a (return 1)) (return 2))");

	/* A return without a value in a function that returns a value is a warning under -Wall only. */
	CHECK_U64(body_warnings("int", "{ return; }", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(body_warnings("int", "{ return; }", FE_TEST_SYNTAX_ONLY | FE_TEST_WALL), 1);
	CHECK_U64(body_warnings("void", "{ return; }", FE_TEST_SYNTAX_ONLY | FE_TEST_WALL), 0);
	CHECK_U64(body_warnings("int", "{ return 1; }", FE_TEST_SYNTAX_ONLY | FE_TEST_WALL), 0);

	/* The jumps in the tree. */
	check_body("void", "{ while (a) { if (b) break; else continue; } }", "(block (while a (block (if b (break) (continue)))))");
	check_body("void", "{ for (;;) { break; } }", "(block (for - - - (block (break))))");

	/* A return in a function whose result is a pointer or a structure is checked like any other. */
	CHECK_U64(body_errors("void *", "{ return 0; }"), 0);
	CHECK_U64(body_errors("struct S", "{ return x; }"), 0);
	CHECK_U64(body_errors("void", "{ return (void) 0; }"), 1);
}

/* Checks parse decl after stmt. */
static void
test_parse_decl_after_stmt(void)
{
	/* A declaration after a statement is not C90. */
	CHECK_U64(body_errors("void", "{ x = 1; int y; }"), 1);
	CHECK_U64(body_errors("void", "{ ; int y; }"), 1);
	CHECK_U64(body_errors("void", "{ L: ; int y; }"), 1);
	CHECK_U64(body_errors("void", "{ { } int y; }"), 1);
	CHECK_U64(body_errors("void", "{ x = 1; int y; int z; }"), 2);
	CHECK_U64(body_errors("void", "{ x = 1; int y; x = 2; int z; }"), 2);

	/* Declarations before the statements are fine, in any number and in nested blocks. */
	CHECK_U64(body_errors("void", "{ int y; x = 1; }"), 0);
	CHECK_U64(body_errors("void", "{ int a; int b; x; }"), 0);
	CHECK_U64(body_errors("void", "{ x = 1; { int y; y = 2; } }"), 0);
	CHECK_U64(body_errors("void", "{ if (a) { int y; y = 1; } else { int z; z = 2; } }"), 0);
	CHECK_U64(body_errors("void", "{ x = 1; { int y; } { int z; } }"), 0);

	/* The declaration is still read, so the objects are known after the error. */
	check_body_with_errors("void", "{ x = 1; int y; y = 2; }", "(block (expr (= x 1)) <decl y : int> (expr (= y 2)))", 1);

	/* A declaration in the first part of a for statement is a feature of the later standards; the rest of the statement is still read. */
	CHECK_U64(body_errors("void", "{ for (int i = 0; ;) ; }"), 1);
	CHECK_U64(body_errors("void", "{ for (int i = 0; i < 2; i++) { x; } y; }"), 1);
	check_body_with_errors("void", "{ for (int i = 0; i < 2; i++) { x; } y; }", "(block (for - - - (block (expr x))) (expr y))", 1);
	CHECK_U64(body_errors("void", "{ for (i = 0; ;) ; }"), 0);

	/* A declaration where a statement is expected is an error, not a declaration. */
	CHECK_U64(body_errors("void", "{ if (a) int y; }"), 1);
}

/*
 * Opens a source text that is a whole translation unit: 0, or -1 after a
 * failed check.
 */
static int
open_unit_source(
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

/*
 * Opens a unit that defines a function f returning result whose body is body,
 * after a typedef T and the declarations the expressions use.
 */
static int
open_body(
	struct fe_test_unit *unit,
	const char *result,
	const char *body,
	unsigned flags)
{
	struct zc_buf source;
	int status;

	/* Builds the translation unit around the body. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "typedef int T;\nstruct S { int a; };\n");
	zc_buf_puts(&source, result);
	zc_buf_puts(&source, " f(void)\n");
	zc_buf_puts(&source, body);
	zc_buf_puts(&source, "\n");
	zc_buf_putc(&source, 0);

	/* Opens it. */
	status = open_unit_source(unit, (const char *)source.data, flags);
	zc_buf_free(&source);

	/* Succeeded when the unit is open. */
	return status;
}

/*
 * Returns the expression of the first statement of a body, or NULL.
 */
static const struct fe_expr *
first_expression(
	const struct fe_test_unit *unit,
	const struct fe_stmt *body)
{
	ZC_UNUSED_PARAMETER(unit);

	/* A body with a first expression statement. */
	if (body == NULL)
		return NULL;

	if (body->item_count == 0)
		return NULL;

	/* Succeeded: the first expression. */
	return body->items[0]->expr;
}

/*
 * Checks that the tree of an expression statement dumps as expected.
 */
static void
check_expression(
	const char *expression,
	const char *expected)
{
	struct zc_buf body;
	struct zc_buf wanted;

	/* The expected dump of the whole body around the expression. */
	zc_buf_init(&body);
	zc_buf_puts(&body, "{ ");
	zc_buf_puts(&body, expression);
	zc_buf_puts(&body, "; }");
	zc_buf_putc(&body, 0);

	zc_buf_init(&wanted);
	zc_buf_puts(&wanted, "(block (expr ");
	zc_buf_puts(&wanted, expected);
	zc_buf_puts(&wanted, "))");
	zc_buf_putc(&wanted, 0);

	check_body("void", (const char *)body.data, (const char *)wanted.data);
	zc_buf_free(&body);
	zc_buf_free(&wanted);
}

/*
 * Checks every case of a table.
 */
static void
check_dumps(
	const struct dump_case *cases,
	size_t count)
{
	size_t index;

	/* Reads each source and compares the dump. */
	for (index = 0; index < count; index++)
		check_expression(cases[index].source, cases[index].expected);
}

/*
 * Checks that a body is read without errors and dumps as expected.
 */
static void
check_body(
	const char *result,
	const char *body,
	const char *expected)
{
	/* The same check with no error allowed. */
	check_body_with_errors(result, body, expected, 0);
}

/*
 * Checks that a body is read with exactly the expected number of errors and
 * dumps as expected.
 */
static void
check_body_with_errors(
	const char *result,
	const char *body,
	const char *expected,
	unsigned long errors)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	const struct fe_stmt *stmt;
	int status;

	/* Opens and reads the unit. */
	status = open_body(&unit, result, body, FE_TEST_SYNTAX_ONLY);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), errors);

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
 * Reads a body and returns the number of errors it reported.
 */
static unsigned long
body_errors(
	const char *result,
	const char *body)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Opens and reads the unit. */
	status = open_body(&unit, result, body, FE_TEST_SYNTAX_ONLY);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/*
 * Reads a body and returns the number of warnings it reported.
 */
static unsigned long
body_warnings(
	const char *result,
	const char *body,
	unsigned flags)
{
	struct fe_test_unit unit;
	unsigned long warnings;
	int status;

	/* Opens and reads the unit. */
	status = open_body(&unit, result, body, flags);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	warnings = unit.diag.warning_count;
	fe_test_close(&unit);

	/* Reports the number of warnings. */
	return warnings;
}

/*
 * Checks that the dump of a wide string literal decodes its elements in the byte order of the target.
 */
static void
test_parse_wide_dump(void)
{
	static const char *const targets[] = { "x86_64", "i386", "ppc32", "ppc64", "m68k" };
	struct fe_test_unit unit;
	struct zc_buf text;
	const struct fe_stmt *stmt;
	unsigned index;
	int status;

	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		status = fe_test_open(&unit, targets[index], "void f(void) { L\"ab\"; }\n", FE_TEST_SYNTAX_ONLY);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		stmt = fe_test_function_body(&unit, "f");
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			zc_buf_init(&text);
			fe_stmt_dump(stmt, &text);
			zc_buf_putc(&text, 0);
			CHECK(strstr((const char *)text.data, "L\"ab\"") != NULL);
			zc_buf_free(&text);
		}

		fe_test_close(&unit);
	}
}

/*
 * Reads prefix, count times open, middle, count times close and suffix as one
 * unit in the syntax-only mode and returns the errors it reported.  *has_message
 * tells whether they say a construct is nested too deeply.  Every level the
 * parser opened is closed again when the unit ends.
 */
static unsigned long
nesting_errors(
	const char *prefix,
	const char *open,
	unsigned long count,
	const char *middle,
	const char *close,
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
		zc_buf_puts(&source, open);

	zc_buf_puts(&source, middle);
	for (index = 0; index < count; index++)
		zc_buf_puts(&source, close);

	zc_buf_puts(&source, suffix);
	zc_buf_putc(&source, 0);

	/* Opens and reads it. */
	status = open_unit_source(&unit, (const char *)source.data, FE_TEST_SYNTAX_ONLY);
	zc_buf_free(&source);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	*has_message = fe_test_diag_contains(&unit, "is nested too deeply");

	/* No level stays open after the unit. */
	CHECK_U64(unit.ctx.nesting, 0);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/*
 * Checks the nesting limit of the parser: the deepest nesting that reads
 * without an error and the first one that does not.  A level is one
 * statement, one parenthesized expression, a unary operator, a cast, the
 * right side of an assignment, an arm of ?: or a parenthesized declarator;
 * the expression and the statement around them count too.
 */
static void
test_parse_nesting_limit(void)
{
	unsigned long errors;
	int found;

	/* Parentheses: the return statement is a level, and so is the operand inside the innermost pair. */
	errors = nesting_errors("int f(void){ return ", "(", 1022, "1", ")", ";}\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	errors = nesting_errors("int f(void){ return ", "(", 1023, "1", ")", ";}\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* Blocks: the function body is not counted, so 1024 blocks fit and 1025 do not. */
	errors = nesting_errors("void f(void){", "{", 1024, "", "}", "}\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	errors = nesting_errors("void f(void){", "{", 1025, "", "}", "}\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A chain of if statements ends with the null statement, one more level; the condition of the innermost if is another. */
	errors = nesting_errors("void f(int a){", "if(a)", 1023, ";", "", "}\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	errors = nesting_errors("void f(int a){", "if(a)", 1024, ";", "", "}\n", &found);
	CHECK_U64(errors, 2);
	CHECK_I64(found, 1);

	/* Parenthesized declarators. */
	errors = nesting_errors("int ", "(", 1023, "y", ")", ";\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	errors = nesting_errors("int ", "(", 1024, "y", ")", ";\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* Structures defined inside each other: each one opens a type specifier, and the member int of the innermost is the last. */
	errors = nesting_errors("", "struct { ", 1023, "int x;", " } m;", "\n", &found);
	CHECK_U64(errors, 0);
	CHECK_I64(found, 0);
	errors = nesting_errors("", "struct { ", 1024, "int x;", " } m;", "\n", &found);
	CHECK_U64(errors, 2);
	CHECK_I64(found, 1);
}

/*
 * Checks that a nesting far past the limit is an error and not a crash: every
 * construct whose reading recurses.
 */
static void
test_parse_nesting_deep(void)
{
	unsigned long errors;
	int found;

	errors = nesting_errors("int f(void){ return ", "(", 100000, "1", ")", ";}\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = nesting_errors("int f(int a){ return ", "- ", 100000, "a", "", ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("int f(int a){ return ", "(int)", 100000, "a", "", ";}\n", &found);
	CHECK(errors >= 1 && errors <= 4);
	CHECK_I64(found, 1);
	errors = nesting_errors("int f(int a){ int b; ", "b=", 100000, "a", "", "; return b;}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("int f(int a){ return ", "a?a:", 100000, "a", "", ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("void f(int a){", "{", 100000, "", "}", "}\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	/* Statements that follow the one past the limit in its block are skipped with it, so they add no error. */
	errors = nesting_errors("void f(int a){", "{", 1024, "a;", "}", "}\n", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = nesting_errors("void f(int a){ if(a); ", "else if(a); ", 100000, "", "", "}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("void f(int a){", "while(a)", 100000, ";", "", "}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("int ", "(*", 100000, "p", ")(void)", ";\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("int f(int a){ return ", "sizeof ", 100000, "a", "", ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
	errors = nesting_errors("int g(int); int f(int a){ return ", "g(", 100000, "a", ")", ";}\n", &found);
	CHECK(errors >= 1 && errors <= 3);
	CHECK_I64(found, 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_parse_precedence();
	test_parse_unary_cast_sizeof();
	test_parse_postfix();
	test_parse_conditional_assign();
	test_parse_statements();
	test_parse_switch_labels();
	test_parse_jump_checks();
	test_parse_decl_after_stmt();
	test_parse_wide_dump();
	test_parse_nesting_limit();
	test_parse_nesting_deep();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_parse");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

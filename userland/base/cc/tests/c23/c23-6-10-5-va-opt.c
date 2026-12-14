/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the __VA_OPT__ construct of function-like macros.
 *
 * Clauses: 6.10.5.1, 6.10.5.2, 6.10.5.3.
 *
 * The macros are those of EXAMPLE 1 and EXAMPLE 2 of 6.10.5.1.  The result of
 * an invocation is turned into a string with the # operator and compared with
 * the expansion the standard gives; the white space between tokens is not
 * specified by the standard for the result, so the comparison skips it.
 */

#include "c23check.h"

/* Turns the tokens of its argument into a string literal after the argument is macro replaced. */
#define EXPAND_TO_STRING(...) STRINGIZE(__VA_ARGS__)

/* Turns the tokens of its argument into a string literal, without replacing them. */
#define STRINGIZE(...) #__VA_ARGS__

/* 6.10.5.1 EXAMPLE 1: a macro that makes a left parenthesis. */
#define LPAREN() (

/* 6.10.5.1 EXAMPLE 1: a macro that takes one argument and gives 42. */
#define G1(Q) 42

/* 6.10.5.1 EXAMPLE 1: a macro whose __VA_OPT__ forms the call of G1 with a left parenthesis from LPAREN. */
#define F1(R, X, ...) __VA_OPT__(G1 R X) )

/* 6.10.5.1 EXAMPLE 2: the comma is placed only when there are variable arguments. */
#define F(...) f(0 __VA_OPT__(,) __VA_ARGS__)

/* 6.10.5.1 EXAMPLE 2: the same with a named parameter. */
#define G(X, ...) f(0, X __VA_OPT__(,) __VA_ARGS__)

/* 6.10.5.1 EXAMPLE 2: an initializer given only when there are variable arguments. */
#define SDEF(sname, ...) S sname __VA_OPT__(= { __VA_ARGS__ })

/* 6.10.5.1 EXAMPLE 2: an argument that is a macro that expands to nothing. */
#define EMP

/* 6.10.5.1 EXAMPLE 2: the ## operator inside __VA_OPT__. */
#define H2(X, Y, ...) __VA_OPT__(X ## Y,) __VA_ARGS__

/* 6.10.5.1 EXAMPLE 2: the # operator before __VA_OPT__. */
#define H3(X, ...) #__VA_OPT__(X##X X##X)

/* 6.10.5.1 EXAMPLE 2: the ## operator after __VA_OPT__. */
#define H4(X, ...) __VA_OPT__(a X ## X) ## b

/* 6.10.5.1 EXAMPLE 2: two __VA_OPT__ that expand to nothing. */
#define H5A(...) __VA_OPT__()/**/__VA_OPT__()

/* 6.10.5.1 EXAMPLE 2: a concatenation of the argument with a and b. */
#define H5B(X) a ## X ## b

/* 6.10.5.1 EXAMPLE 2: the argument is replaced before the concatenation. */
#define H5C(X) H5B(X)

/* A macro with an operator that is placed only with variable arguments, to compute a value. */
#define SUM_WITH(x, ...) (x __VA_OPT__(+ __VA_ARGS__))

/* A macro with the only parameter the variable arguments. */
#define COUNT_SELECT(...) (0 __VA_OPT__(+ 1))

/* A macro that makes a call out of its first argument and the variable arguments. */
#define CALL(function, ...) function(__VA_OPT__(__VA_ARGS__))

/* The type of the structure of EXAMPLE 2 for SDEF. */
typedef struct {
	int a;
	int b;
} S;

/* An object defined by SDEF without an initializer. */
SDEF(foo_object);

/* An object defined by SDEF with an initializer. */
SDEF(bar_object, 1, 2);

/* The value of EXAMPLE 1: the invocation gives int x = 42. */
static int example_one = F1(LPAREN(), 0, <:-);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Returns the sum of its two arguments, to be called through the macro CALL. */
static int add_two(int left, int right);

/* Returns the constant 17, to be called through the macro CALL with no argument. */
static int seventeen(void);

/* Returns whether the two strings are equal when the white space is skipped. */
static int equal_without_spaces(const char *left, const char *right);

/* Checks the results of the invocations of the first example. */
static void check_example_one(void);

/* Checks the results of EXAMPLE 2 that are made with the comma and the initializer. */
static void check_optional_parts(void);

/* Checks the results of EXAMPLE 2 that are made with the # and ## operators. */
static void check_operators(void);

/* Checks the values that the macros give in expressions. */
static void check_values(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_example_one();
	check_optional_parts();
	check_operators();
	check_values();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-10-5-va-opt");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns the sum of its two arguments, to be called through the macro CALL. */
static int
add_two(int left, int right)
{
	/* The sum. */
	return left + right;
}

/* Returns the constant 17, to be called through the macro CALL with no argument. */
static int
seventeen(void)
{
	/* The value that identifies the function. */
	return 17;
}

/* Returns whether the two strings are equal when the white space is skipped. */
static int
equal_without_spaces(const char *left, const char *right)
{
	/* Compares the characters that are not blank, one by one. */
	for (;;) {
		while (*left == ' ') {
			left++;
		}
		while (*right == ' ') {
			right++;
		}
		if (*left != *right) {
			return 0;
		}
		if (*left == '\0') {
			return 1;
		}
		left++;
		right++;
	}
}

/* Checks the results of the invocations of the first example. */
static void
check_example_one(void)
{
	/* 6.10.5.1 EXAMPLE 1: the arguments are replaced before they are substituted, so F1 gives G1 ( ... ) which is 42. */
	C23_CHECK(example_one == 42);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the results of EXAMPLE 2 that are made with the comma and the initializer. */
static void
check_optional_parts(void)
{
	/* 6.10.5.1 EXAMPLE 2: F(a, b, c) is replaced by f(0, a, b, c). */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(F(a, b, c)), "f(0,a,b,c)"));

	/* 6.10.5.1 EXAMPLE 2: F() is replaced by f(0), because the variable arguments have no tokens. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(F()), "f(0)"));

	/* 6.10.5.1 EXAMPLE 2: F(EMP) is replaced by f(0), because EMP expands to no token. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(F(EMP)), "f(0)"));

	/* 6.10.5.1 EXAMPLE 2: G(a, b, c) is replaced by f(0, a, b, c). */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(G(a, b, c)), "f(0,a,b,c)"));

	/* 6.10.5.1 EXAMPLE 2: G(a, ) and G(a) are replaced by f(0, a). */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(G(a, )), "f(0,a)"));
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(G(a)), "f(0,a)"));

	/* 6.10.5.1 EXAMPLE 2: SDEF(foo) is replaced by S foo, and SDEF(bar, 1, 2) by S bar = { 1, 2 }. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(SDEF(foo)), "Sfoo"));
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(SDEF(bar, 1, 2)), "Sbar={1,2}"));

	/* 6.10.5.1 EXAMPLE 2: the object that SDEF defines is without an initializer, or with the values. */
	C23_CHECK(foo_object.a == 0);
	C23_CHECK(foo_object.b == 0);
	C23_CHECK(bar_object.a == 1);
	C23_CHECK(bar_object.b == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the results of EXAMPLE 2 that are made with the # and ## operators. */
static void
check_operators(void)
{
	/* 6.10.5.1 EXAMPLE 2: H2(a, b, c, d) is replaced by ab, c, d. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(H2(a, b, c, d)), "ab,c,d"));

	/* 6.10.5.1 EXAMPLE 2: H3(, 0) is replaced by "", the empty string literal, so its size is 1. */
	C23_CHECK(sizeof(H3(, 0)) == 1);
	C23_CHECK(H3(, 0)[0] == '\0');

	/* 6.10.5.1 EXAMPLE 2: H3 with a non-empty argument stringizes the tokens of the VA_OPT, which is aa aa. */
	C23_CHECK(equal_without_spaces(H3(a, 0), "aaaa"));

	/* 6.10.5.1 EXAMPLE 2: H4(, 1) is replaced by a b. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(H4(, 1)), "ab"));

	/* 6.10.5.1 EXAMPLE 2: H5C(H5A()) is replaced by ab, because both __VA_OPT__ give nothing. */
	C23_CHECK(equal_without_spaces(EXPAND_TO_STRING(H5C(H5A())), "ab"));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the values that the macros give in expressions. */
static void
check_values(void)
{
	/* 6.10.5.1p4: __VA_OPT__ gives its tokens only when the variable arguments have tokens. */
	C23_CHECK(SUM_WITH(5) == 5);
	C23_CHECK(SUM_WITH(5, 7) == 12);
	C23_CHECK(SUM_WITH(5, EMP) == 5);

	/* 6.10.5.1p7: the variable arguments are replaced first, so an argument that gives no token counts as absent. */
	C23_CHECK(COUNT_SELECT() == 0);
	C23_CHECK(COUNT_SELECT(EMP) == 0);
	C23_CHECK(COUNT_SELECT(x) == 1);
	C23_CHECK(COUNT_SELECT(1, 2, 3) == 1);

	/* 6.10.5.1p4: __VA_OPT__ also gives the argument list of a call, which may be empty. */
	C23_CHECK(CALL(add_two, 3, 4) == 7);
	C23_CHECK(CALL(seventeen) == 17);

	/* Records that this group of checks ran. */
	groups_run++;
}

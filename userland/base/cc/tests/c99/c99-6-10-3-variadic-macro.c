/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: variadic macros and empty arguments.
 *
 * Clauses: 6.10.3, 6.10.3.1.
 *
 * Procedure referenced: a function-like macro whose parameter list ends
 * with an ellipsis takes the arguments after the named ones as the
 * identifier __VA_ARGS__ in its replacement list; the commas between them
 * are part of it.  An argument may consist of no preprocessing tokens.  The
 * # operator turns the arguments into one string with a single space for
 * each white space between two tokens.
 */

#include <stdarg.h>

#include "c99check.h"

/* The number of elements of a list of integer expressions, by the size of an array made from the list. */
#define COUNT(...) ((int)(sizeof((int[]){ __VA_ARGS__ }) / sizeof(int)))

/* The sum of a list of integers, which gives the count and then the list to a function. */
#define SUM(...) sum_ints(COUNT(__VA_ARGS__), __VA_ARGS__)

/* A call of a function with the arguments that follow its name. */
#define CALL(function, ...) function(__VA_ARGS__)

/* The text of the arguments as a string literal, from 6.10.3.5 example 5. */
#define STR(...) #__VA_ARGS__

/* A parenthesized expression with a possibly empty continuation. */
#define WRAP(...) (0 __VA_ARGS__)

/* A first operand with a continuation that may be an empty argument. */
#define LEAD(first, ...) (first + 0 __VA_ARGS__)

/* The first argument, ignoring the others. */
#define FIRST(first, ...) first

/* A macro that passes its variable arguments to another macro which has two parameters. */
#define INNER(left, right) ((left) * (right))
#define OUTER(...) INNER(__VA_ARGS__)

/* The token pasting operator with the variable arguments as its right operand. */
#define PASTE(left, ...) left ## __VA_ARGS__

/* A macro that expands to two arguments, to pass through the other macros. */
#define PAIR 1, 2

/* A condition for a conditional inclusion that is made by a variadic macro. */
#define EQUAL(...) (__VA_ARGS__)

/* Checks the replacement of the variable arguments and the count of them. */
static void check_replacement(void);

/* Checks the arguments that consist of no tokens. */
static void check_empty_arguments(void);

/* Checks the stringizing operator applied to the variable arguments. */
static void check_stringizing(void);

/* Checks the macro expansion of the variable arguments and the token pasting. */
static void check_expansion(void);

/* Compares two texts and returns 1 when they are the same. */
static int same_text(const char *left, const char *right);

/* Returns the sum of count ints that follow the count. */
static int sum_ints(int count, ...);

/* Returns the sum of two ints. */
static int add2(int first, int second);

/* Returns the sum of three ints. */
static int add3(int first, int second, int third);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_replacement();
	check_empty_arguments();
	check_stringizing();
	check_expansion();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-10-3-variadic-macro");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the replacement of the variable arguments and the count of them. */
static void
check_replacement(void)
{
	/* 6.10.3p12: the identifier __VA_ARGS__ is replaced by all the arguments after the named ones, with their commas. */
	C99_CHECK(COUNT(1, 2, 3) == 3);
	C99_CHECK(COUNT(7) == 1);
	C99_CHECK(COUNT(1, 2, 3, 4, 5, 6, 7, 8) == 8);

	/* 6.10.3p11: a comma inside parentheses does not separate arguments, so a call counts as one element. */
	C99_CHECK(COUNT(add2(1, 2), 5) == 2);
	C99_CHECK(COUNT(1, 2 + 3, add3(4, 5, 6)) == 3);

	/* 6.10.3: the arguments reach a function that takes a variable number of them. */
	C99_CHECK(SUM(1, 2, 3, 4) == 10);
	C99_CHECK(SUM(5) == 5);
	C99_CHECK(SUM(10, 20, 30) == 60);

	/* 6.10.3: the named parameters are replaced as usual, and the others come after the function name. */
	C99_CHECK(CALL(add3, 1, 2, 3) == 6);
	C99_CHECK(CALL(add2, 4, 5) == 9);
	C99_CHECK(CALL(add2, (1 + 2), 3) == 6);

	/* 6.10.3: with the named parameter alone before them, the first argument is that parameter. */
	C99_CHECK(FIRST(1, 2, 3) == 1);
	C99_CHECK(FIRST(9, 8) == 9);
}

/* Checks the arguments that consist of no tokens. */
static void
check_empty_arguments(void)
{
	/* 6.10.3p4: an argument may consist of no preprocessing tokens, and then the replacement has nothing in its place. */
	C99_CHECK(WRAP() == 0);
	C99_CHECK(WRAP(+ 5) == 5);

	/* 6.10.3p4: the variable argument that follows a comma may be empty. */
	C99_CHECK(LEAD(4, ) == 4);
	C99_CHECK(LEAD(4, + 6) == 10);
	C99_CHECK(FIRST(7, ) == 7);
}

/* Checks the stringizing operator applied to the variable arguments. */
static void
check_stringizing(void)
{
	/* 6.10.3.5 example 5: the commas of the arguments are kept in the string. */
	C99_CHECK(same_text(STR(The first, second, and third items.), "The first, second, and third items."));

	/* 6.10.3.2p2: a white space between two tokens becomes one space, and no white space stays none. */
	C99_CHECK(same_text(STR(a,b), "a,b"));
	C99_CHECK(same_text(STR(a, b), "a, b"));
	C99_CHECK(same_text(STR(a ,b), "a ,b"));
	C99_CHECK(same_text(STR(a , b), "a , b"));
	C99_CHECK(same_text(STR(a   b), "a b"));
	C99_CHECK(same_text(STR(a,   b  ,c), "a, b ,c"));

	/* 6.10.3.2p2: the white space before the first token and after the last one is removed. */
	C99_CHECK(same_text(STR(  x   ), "x"));

	/* 6.10.3.2p2: no tokens at all give an empty string. */
	C99_CHECK(same_text(STR(), ""));
	C99_CHECK(sizeof(STR()) == 1);

	/* 6.10.3.2p2: a backslash and a double quote inside a string literal of the arguments are preceded by a backslash. */
	C99_CHECK(same_text(STR(1 + 2, "q\n"), "1 + 2, \"q\\n\""));
	C99_CHECK(same_text(STR('a', 'b'), "'a', 'b'"));
}

/* Checks the macro expansion of the variable arguments and the token pasting. */
static void
check_expansion(void)
{
	int x1;
	int xy;

	/* Gives the objects that the pasted names refer to a value. */
	x1 = 5;
	xy = 8;

	/* 6.10.3.1p1: the arguments are fully expanded before they replace the parameters, and the result is rescanned. */
	C99_CHECK(OUTER(3, 4) == 12);
	C99_CHECK(OUTER(2, 5) == 10);

	/* 6.10.3.1: a macro that expands to a list of arguments passes more than one argument on. */
	C99_CHECK(CALL(add2, PAIR) == 3);
	C99_CHECK(SUM(PAIR) == 3);
	C99_CHECK(COUNT(PAIR) == 2);

	/* 6.10.3.3p2: the operator ## joins the last token of the left side with the first one of the variable arguments. */
	C99_CHECK(PASTE(x, 1) == 5);

	/* 6.10.3.3p2: an empty argument is a placemarker, so pasting it leaves the other side as it is. */
	C99_CHECK(PASTE(xy, ) == 8);

	/* 6.10.1: a conditional inclusion can use a variadic macro in its expression. */
#if EQUAL(2 == 2)
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif
#if EQUAL(2 == 3)
	C99_CHECK(0);
#else
	C99_CHECK(1);
#endif
}

/* Compares two texts and returns 1 when they are the same. */
static int
same_text(
	const char *left,
	const char *right)
{
	/* Walks both texts while the characters agree. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* The texts are the same when both ended at the same place. */
	if (*left == *right)
		return 1;

	/* The texts differ. */
	return 0;
}

/* Returns the sum of count ints that follow the count. */
static int
sum_ints(
	int count,
	...)
{
	va_list list;
	int sum;
	int i;

	/* Adds up the arguments after the count. */
	va_start(list, count);
	sum = 0;
	for (i = 0; i < count; i++)
		sum += va_arg(list, int);
	va_end(list);

	/* Hands over the sum. */
	return sum;
}

/* Returns the sum of two ints. */
static int
add2(
	int first,
	int second)
{
	/* Adds the two. */
	return first + second;
}

/* Returns the sum of three ints. */
static int
add3(
	int first,
	int second,
	int third)
{
	/* Adds the three. */
	return first + second + third;
}

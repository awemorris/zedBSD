/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: conditional inclusion.
 *
 * Clauses: 6.8.1.
 *
 * Each check sets a variable in the group that is kept, and the program
 * reads the variable afterward, so that the groups that were skipped are
 * known by what they left unset.
 */

#include <limits.h>

#include "c90check.h"

/* A macro with a value that the conditions use. */
#define VALUE_TWO 2

/* A macro whose replacement is an expression with an operator, so that it is expanded before it is evaluated. */
#define EXPRESSION (VALUE_TWO * 3 + 1)

/* A macro with an empty replacement list, which is defined but has no value. */
#define EMPTY_DEFINED

/* A macro defined and then removed, which is undefined again. */
#define REMOVED_LATER 1
#undef REMOVED_LATER

/* A function-like macro that the conditions use. */
#define SQUARE(value) ((value) * (value))

/* Checks the conditions made of arithmetic on integer constants. */
static void check_arithmetic(void);

/* Checks the conditions that test whether a name is defined. */
static void check_defined(void);

/* Checks the groups of an if, elif and else chain and the nesting. */
static void check_chain_and_nesting(void);

/* Checks the types and the ranges the conditions evaluate in. */
static void check_types(void);

/* Checks the groups that are skipped, which are not translated. */
static void check_skipped(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arithmetic();
	check_defined();
	check_chain_and_nesting();
	check_types();
	check_skipped();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-1-conditional");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the conditions made of arithmetic on integer constants. */
static void
check_arithmetic(void)
{
	int addition;
	int precedence;
	int macros;
	int logical;
	int conditional;
	int shifts;
	int unary;
	int comparison;
	int character;
	int division;
	int remainder;
	int comma_free;

	/* Starts every variable at a value no group sets. */
	addition = 0;
	precedence = 0;
	macros = 0;
	logical = 0;
	conditional = 0;
	shifts = 0;
	unary = 0;
	comparison = 0;
	character = 0;
	division = 0;
	remainder = 0;
	comma_free = 0;

	/* 6.8.1: the controlling expression is an integer constant expression, evaluated on the preprocessing tokens. */
#if 1 + 2 == 3
	addition = 1;
#else
	addition = 2;
#endif
#if 2 + 3 * 4 == 14 && (2 + 3) * 4 == 20
	precedence = 1;
#endif
#if EXPRESSION == 7
	macros = 1;
#endif
#if SQUARE(VALUE_TWO) == 4 && SQUARE(3) + 1 == 10
	macros = macros + 10;
#endif
	C90_CHECK(addition == 1);
	C90_CHECK(precedence == 1);
	C90_CHECK(macros == 11);

	/* 6.8.1: the logical and conditional operators work, and the operators group as in an expression. */
#if (1 && 0) || (0 || 1) && !0
	logical = 1;
#endif
#if (3 > 2 ? 10 : 20) == 10 && (3 < 2 ? 10 : 20) == 20
	conditional = 1;
#endif
	C90_CHECK(logical == 1);
	C90_CHECK(conditional == 1);

	/* 6.8.1: the shifts, the bitwise operators and the unary operators are allowed. */
#if (1 << 10) == 1024 && (1024 >> 3) == 128 && (0xf0 & 0x3c) == 0x30 && (0xf0 | 0x0f) == 0xff && (5 ^ 3) == 6
	shifts = 1;
#endif
#if -3 + 5 == 2 && ~0 == -1 && !5 == 0 && +4 == 4 && -(-2) == 2
	unary = 1;
#endif
	C90_CHECK(shifts == 1);
	C90_CHECK(unary == 1);

	/* 6.8.1: the relational and equality operators give 1 or 0 in the condition too. */
#if (3 < 5) + (5 < 3) + (4 == 4) + (4 != 4) + (3 >= 3) + (3 <= 2) == 3
	comparison = 1;
#endif
	C90_CHECK(comparison == 1);

	/* 6.8.1: a character constant in a condition is its value. */
#if 'a' == 97 && '0' + 1 == '1' && '\n' == 10 && '\0' == 0
	character = 1;
#endif
	C90_CHECK(character == 1);

	/* 6.8.1: division and remainder follow the rules of the language, truncating toward zero in this implementation. */
#if 7 / 2 == 3 && -7 / 2 == -3 && 7 / -2 == -3
	division = 1;
#endif
#if 7 % 3 == 1 && -7 % 3 == -1 && 7 % -3 == 1
	remainder = 1;
#endif
	C90_CHECK(division == 1);
	C90_CHECK(remainder == 1);

	/* 6.8.1: an expression without a macro or a name is evaluated with the same result as the compiler would give. */
#if 100000 * 100000L == 10000000000L
	comma_free = 1;
#endif
	C90_CHECK(comma_free == 1);
}

/* Checks the conditions that test whether a name is defined. */
static void
check_defined(void)
{
	int defined_operator;
	int with_parentheses;
	int not_defined;
	int ifdef_result;
	int ifndef_result;
	int empty_result;
	int removed_result;
	int function_like;

	/* Starts every variable at a value no group sets. */
	defined_operator = 0;
	with_parentheses = 0;
	not_defined = 0;
	ifdef_result = 0;
	ifndef_result = 0;
	empty_result = 0;
	removed_result = 0;
	function_like = 0;

	/* 6.8.1: the operator defined gives 1 for a name that is a macro, with or without parentheses. */
#if defined VALUE_TWO
	defined_operator = 1;
#endif
#if defined(VALUE_TWO) && defined ( EXPRESSION )
	with_parentheses = 1;
#endif
	C90_CHECK(defined_operator == 1);
	C90_CHECK(with_parentheses == 1);

	/* 6.8.1: the operator defined gives 0 for a name that is not a macro, and the result can be negated. */
#if !defined(NEVER_DEFINED_NAME) && !defined NEVER_DEFINED_NAME && defined(VALUE_TWO) == 1
	not_defined = 1;
#endif
	C90_CHECK(not_defined == 1);

	/* 6.8.1: ifdef and ifndef test whether a name is a macro. */
#ifdef VALUE_TWO
	ifdef_result = 1;
#else
	ifdef_result = 2;
#endif
#ifndef NEVER_DEFINED_NAME
	ifndef_result = 1;
#else
	ifndef_result = 2;
#endif
	C90_CHECK(ifdef_result == 1);
	C90_CHECK(ifndef_result == 1);

	/* 6.8.1: a macro with an empty replacement list is defined, and a macro that was removed is not. */
#ifdef EMPTY_DEFINED
	empty_result = 1;
#endif
#ifndef REMOVED_LATER
	removed_result = 1;
#endif
#if defined(SQUARE)
	function_like = 1;
#endif
	C90_CHECK(empty_result == 1);
	C90_CHECK(removed_result == 1);
	C90_CHECK(function_like == 1);
}

/* Checks the groups of an if, elif and else chain and the nesting. */
static void
check_chain_and_nesting(void)
{
	int chain_first;
	int chain_second;
	int chain_third;
	int chain_last;
	int nested_both;
	int nested_outer_false;
	int nested_inner_false;
	int after_taken;

	/* Starts every variable at a value no group sets. */
	chain_first = 0;
	chain_second = 0;
	chain_third = 0;
	chain_last = 0;
	nested_both = 0;
	nested_outer_false = 0;
	nested_inner_false = 0;
	after_taken = 0;

	/* 6.8.1: the first group whose condition is nonzero is kept, and the later groups of the chain are skipped. */
#if VALUE_TWO == 1
	chain_first = 1;
#elif VALUE_TWO == 2
	chain_first = 2;
#elif VALUE_TWO == 2
	chain_first = 3;
#else
	chain_first = 4;
#endif
	C90_CHECK(chain_first == 2);

	/* 6.8.1: an elif group is kept when the earlier conditions are zero, and the else group when all are zero. */
#if 0
	chain_second = 1;
#elif 0
	chain_second = 2;
#elif 1
	chain_second = 3;
#endif
#if 0
	chain_third = 1;
#elif 0
	chain_third = 2;
#else
	chain_third = 3;
#endif
#if 1
	chain_last = 1;
#elif 1
	chain_last = 2;
#else
	chain_last = 3;
#endif
	C90_CHECK(chain_second == 3);
	C90_CHECK(chain_third == 3);
	C90_CHECK(chain_last == 1);

	/* 6.8.1: conditional directives nest, and an inner one in a skipped group is skipped with it. */
#if 1
#if 1
	nested_both = 1;
#endif
#endif
#if 0
#if 1
	nested_outer_false = 1;
#else
	nested_outer_false = 2;
#endif
#endif
#if 1
#if 0
	nested_inner_false = 1;
#else
	nested_inner_false = 2;
#endif
#endif
	C90_CHECK(nested_both == 1);
	C90_CHECK(nested_outer_false == 0);
	C90_CHECK(nested_inner_false == 2);

	/* 6.8.1: after a group is taken the elif conditions are not evaluated, so an undefined function-like use does not matter. */
#if 1
	after_taken = 1;
#elif UNDEFINED_FUNCTION_LIKE(1, 2)
	after_taken = 2;
#endif
	C90_CHECK(after_taken == 1);
}

/* Checks the types and the ranges the conditions evaluate in. */
static void
check_types(void)
{
	int undefined_zero;
	int long_range;
	int unsigned_range;
	int unsigned_compare;
	int limits;
	int wrap;

	/* Starts every variable at a value no group sets. */
	undefined_zero = 0;
	long_range = 0;
	unsigned_range = 0;
	unsigned_compare = 0;
	limits = 0;
	wrap = 0;

	/* 6.8.1: an identifier that is not a macro is replaced by the number zero. */
#if NEVER_DEFINED_NAME == 0 && !NEVER_DEFINED_NAME && NEVER_DEFINED_NAME + 1 == 1
	undefined_zero = 1;
#endif
	C90_CHECK(undefined_zero == 1);

	/* 6.8.1: the arithmetic uses the widest integer type, long, so values past the range of int are not wrapped. */
#if 2147483647 + 1 == 2147483648 && 65536 * 65536 == 4294967296 && 100000 * 100000 == 10000000000
	long_range = 1;
#endif
	C90_CHECK(long_range == 1);

	/* 6.8.1: a constant that does not fit long is unsigned long, and unsigned operands make the operation unsigned. */
#if 18446744073709551615UL > 0 && 0xffffffffffffffff > 0
	unsigned_range = 1;
#endif
#if -1 > 0U && -1 > 0UL && !(-1 > 0L) && -1 < 0
	unsigned_compare = 1;
#endif
	C90_CHECK(unsigned_range == 1);
	C90_CHECK(unsigned_compare == 1);

	/*
	 * 6.8.1: the macros of the limits header can be used and have the values
	 * of the compiler.  The arithmetic of a conditional is 64 bits on every
	 * target, so ULONG_MAX + 1 wraps to zero where unsigned long has 64 bits
	 * and is 2 to the 32nd where it has 32 bits.
	 */
#if ULONG_MAX > 0xffffffffUL
#if LONG_MAX == 9223372036854775807L && INT_MAX == 2147483647 && CHAR_BIT == 8 && SHRT_MAX == 32767
	limits = 1;
#endif
#if ULONG_MAX + 1 == 0 && UINT_MAX + 1 == 4294967296
	wrap = 1;
#endif
#else
#if LONG_MAX == 2147483647L && INT_MAX == 2147483647 && CHAR_BIT == 8 && SHRT_MAX == 32767
	limits = 1;
#endif
#if ULONG_MAX + 1 == 4294967296 && UINT_MAX + 1 == 4294967296
	wrap = 1;
#endif
#endif
	C90_CHECK(limits == 1);
	C90_CHECK(wrap == 1);
}

/* Checks the groups that are skipped, which are not translated. */
static void
check_skipped(void)
{
	int kept;

	/* Starts with a value that only the kept group sets. */
	kept = 0;

	/* 6.8.1: a skipped group is processed only for its conditional directives, so other directives in it have no effect. */
#if 0
#error this group is skipped, so this directive is not executed
#define SKIPPED_MACRO 1
#include "no-such-header-in-skipped-group.h"
#line 5000
#pragma anything at all
#endif
#ifdef SKIPPED_MACRO
	kept = 99;
#else
	kept = 1;
#endif
	C90_CHECK(kept == 1);

	/* 6.8.1: a skipped group may hold tokens that would be errors if translated, such as an undeclared name or an invalid syntax. */
#if 0
	this is not a valid statement at all !!! undeclared_name(1, 2;
#endif
	kept = kept + 10;
	C90_CHECK(kept == 11);

	/* 6.8.1: the else of a taken if, and the groups after a taken group, are skipped as well. */
#if 1
	kept = 2;
#else
#error the else of a taken group is skipped
#endif
	C90_CHECK(kept == 2);
}

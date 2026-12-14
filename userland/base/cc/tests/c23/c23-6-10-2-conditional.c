/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: conditional inclusion with #elifdef, #elifndef,
 * __has_include, the identifier true, and the constants of C23 in #if.
 *
 * Clauses: 6.10.2, 6.4.4.2, 6.4.4.5.
 *
 * Each directive selects one group that defines a macro to a number; the
 * program checks the number of the group that the standard says is selected.
 * A group that is skipped contains text that would be invalid if processed.
 */

#include <stddef.h>
#include "c23check.h"

/* Names defined for the selection by #ifdef, #ifndef, #elifdef and #elifndef. */
#define NAME_DEFINED 1
#define NAME_EMPTY

/* The name used by the directives, left undefined. */
#undef NAME_UNDEFINED

/* 6.10.2p16: #elifdef takes the first group whose name is defined. */
#ifdef NAME_UNDEFINED
#define SELECT_ELIFDEF 1
#elifdef NAME_DEFINED
#define SELECT_ELIFDEF 2
#elifdef NAME_EMPTY
#define SELECT_ELIFDEF 3
#else
#define SELECT_ELIFDEF 4
#endif

/* 6.10.2p16: #elifdef is not taken when no name is defined, and #else is selected. */
#ifdef NAME_UNDEFINED
#define SELECT_ELIFDEF_NONE 1
#elifdef NAME_UNDEFINED_TOO
#define SELECT_ELIFDEF_NONE 2
#else
#define SELECT_ELIFDEF_NONE 3
#endif

/* 6.10.2p16: #elifndef takes the first group whose name is not defined. */
#ifdef NAME_UNDEFINED
#define SELECT_ELIFNDEF 1
#elifndef NAME_DEFINED
#define SELECT_ELIFNDEF 2
#elifndef NAME_UNDEFINED
#define SELECT_ELIFNDEF 3
#else
#define SELECT_ELIFNDEF 4
#endif

/* 6.10.2p16: #elifndef after a group that was not taken, with the name defined. */
#ifdef NAME_UNDEFINED
#define SELECT_ELIFNDEF_SECOND 1
#elifndef NAME_DEFINED
#define SELECT_ELIFNDEF_SECOND 2
#elifndef NAME_EMPTY
#define SELECT_ELIFNDEF_SECOND 3
#else
#define SELECT_ELIFNDEF_SECOND 4
#endif

/* 6.10.2p17: only the first group that is true is processed, and the later conditions are not evaluated. */
#if 1
#define SELECT_FIRST_ONLY 1
#elifdef NAME_DEFINED
#define SELECT_FIRST_ONLY 2
#elif 1 / 0
#define SELECT_FIRST_ONLY 3
#else
#define SELECT_FIRST_ONLY 4
#endif

/* 6.10.2p12: the groups of #if and #elif are selected by the value of the expression. */
#if 0
#define SELECT_ELIF 1
#elif 0
#define SELECT_ELIF 2
#elif 5 - 5 + 1
#define SELECT_ELIF 3
#else
#define SELECT_ELIF 4
#endif

/* 6.10.2p13: the identifier true in #if is the number 1, and false is replaced with 0 like every other identifier. */
#if true
#define SELECT_TRUE 1
#else
#define SELECT_TRUE 2
#endif

/* 6.10.2p13: false is replaced with the pp-number 0. */
#if false
#define SELECT_FALSE 1
#else
#define SELECT_FALSE 2
#endif

/* 6.10.2p13: the identifiers true and false take part in an expression as the numbers 1 and 0. */
#if true + true == 2 && false == 0 && !false && true == 1
#define SELECT_TRUE_ARITHMETIC 1
#else
#define SELECT_TRUE_ARITHMETIC 2
#endif

/* 6.10.2p13: every other identifier, a keyword and an undefined macro included, is replaced with 0. */
#if no_such_identifier == 0 && int == 0 && bool == 0 && nullptr == 0 && sizeof == 0
#define SELECT_IDENTIFIER_ZERO 1
#else
#define SELECT_IDENTIFIER_ZERO 2
#endif

/* 6.10.2p6: __has_include is 1 for a header that is found and 0 for one that is not. */
#if __has_include(<stddef.h>)
#define SELECT_HAS_STDDEF 1
#else
#define SELECT_HAS_STDDEF 2
#endif

/* 6.10.2p6: a header that does not exist gives 0. */
#if __has_include(<no_such_header.h>)
#define SELECT_HAS_MISSING 1
#else
#define SELECT_HAS_MISSING 2
#endif

/* 6.10.2p6: the quoted form searches as an include with quotes does, so the header of the checks is found. */
#if __has_include("c23check.h")
#define SELECT_HAS_QUOTED 1
#else
#define SELECT_HAS_QUOTED 2
#endif

/* 6.10.2p6: the quoted form of a header that does not exist gives 0. */
#if __has_include("no_such_header_quoted.h")
#define SELECT_HAS_QUOTED_MISSING 1
#else
#define SELECT_HAS_QUOTED_MISSING 2
#endif

/* 6.10.2p3 and p11: has-include is a unary operator, so it takes part in an expression. */
#if __has_include(<stddef.h>) && !__has_include(<no_such_header.h>)
#define SELECT_HAS_COMBINED 1
#else
#define SELECT_HAS_COMBINED 2
#endif

/* 6.10.2p11: #ifdef treats __has_include, __has_embed and __has_c_attribute as defined macro names. */
#ifdef __has_include
#define SELECT_DEFINED_HAS_INCLUDE 1
#else
#define SELECT_DEFINED_HAS_INCLUDE 2
#endif
#ifdef __has_embed
#define SELECT_DEFINED_HAS_EMBED 1
#else
#define SELECT_DEFINED_HAS_EMBED 2
#endif
#ifdef __has_c_attribute
#define SELECT_DEFINED_HAS_ATTRIBUTE 1
#else
#define SELECT_DEFINED_HAS_ATTRIBUTE 2
#endif

/* 6.10.2p11: the defined operator treats the same names as defined, with and without the parentheses. */
#if defined(__has_include) && defined __has_embed && defined(__has_c_attribute)
#define SELECT_DEFINED_OPERATOR 1
#else
#define SELECT_DEFINED_OPERATOR 2
#endif

/* 6.10.2p4: the defined operator is 1 for a defined macro and 0 for one that is not. */
#if defined(NAME_DEFINED) && defined NAME_EMPTY && !defined(NAME_UNDEFINED)
#define SELECT_DEFINED 1
#else
#define SELECT_DEFINED 2
#endif

/* 6.4.4.2 and 6.10.2p13: binary constants and digit separators are valid in the expression. */
#if 0b1010 == 10 && 0B11 == 3 && 0b1'0'1 == 5 && 0b0 == 0
#define SELECT_BINARY 1
#else
#define SELECT_BINARY 2
#endif

/* 6.4.4.2 and 6.10.2p13: digit separators in decimal, octal and hexadecimal constants. */
#if 1'000'000 == 1000000 && 0xF'F == 255 && 0'7 == 7 && 0b11'10'11'01 == 237
#define SELECT_SEPARATORS 1
#else
#define SELECT_SEPARATORS 2
#endif

/* 6.10.2p13: the arithmetic of the expression is that of intmax_t and uintmax_t, so -1 is larger than 0u. */
#if -1 < 0u
#define SELECT_UNSIGNED_COMPARE 1
#else
#define SELECT_UNSIGNED_COMPARE 2
#endif

/* 6.10.2p13: the signed types act as intmax_t, so a value beyond 32 bits is not truncated. */
#if 0x100000000 > 0xFFFFFFFF && 0x7FFFFFFFFFFFFFFF > 0
#define SELECT_WIDE 1
#else
#define SELECT_WIDE 2
#endif

/* 6.10.2p13: a character constant is valid in the expression, with the UTF-8, UTF-16 and UTF-32 prefixes. */
#if 'a' == 97 && '\x41' == 65 && '\101' == 65 && u8'a' == 97 && u'a' == 97 && U'a' == 97 && u'é' == 0xE9
#define SELECT_CHARACTERS 1
#else
#define SELECT_CHARACTERS 2
#endif

/* 6.10.2p13: a macro is replaced before the evaluation. */
#define CONDITION_VALUE 7
#define CONDITION_EXPRESSION (CONDITION_VALUE * 2 == 14)
#if CONDITION_EXPRESSION
#define SELECT_MACRO 1
#else
#define SELECT_MACRO 2
#endif

/* 6.10.2 EXAMPLE 2: a macro that depends on the support for the attribute fallthrough. */
#ifndef __has_c_attribute
#define __has_c_attribute(x) 0
#endif
#if __has_c_attribute(fallthrough)
#define FALLTHROUGH [[fallthrough]]
#elif __has_c_attribute(vendor::fallthrough)
#define FALLTHROUGH [[vendor::fallthrough]]
#else
#define FALLTHROUGH
#endif

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Returns the sum of the cases that a switch falls through, with the macro of EXAMPLE 2. */
static int sum_with_fallthrough(int n);

/* Checks the directives #elifdef and #elifndef. */
static void check_elifdef(void);

/* Checks the groups that are skipped and the identifiers true and false. */
static void check_expression_rules(void);

/* Checks the __has_include expression and the defined operator. */
static void check_has_include(void);

/* Checks the constants of C23 in the expression. */
static void check_constants(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_elifdef();
	check_expression_rules();
	check_has_include();
	check_constants();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-10-2-conditional");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns the sum of the cases that a switch falls through, with the macro of EXAMPLE 2. */
static int
sum_with_fallthrough(int n)
{
	int total;

	/* Adds the cases from the selected one on. */
	total = 0;
	switch (n) {
	case 1:
		total += 1;
		FALLTHROUGH;
	case 2:
		total += 10;
		break;
	default:
		total += 100;
		break;
	}

	/* The sum. */
	return total;
}

/* Checks the directives #elifdef and #elifndef. */
static void
check_elifdef(void)
{
	/* 6.10.2p16: #elifdef is #elif defined, so the first defined name selects its group. */
	C23_CHECK(SELECT_ELIFDEF == 2);

	/* 6.10.2p16: when no name is defined, the #else group is selected. */
	C23_CHECK(SELECT_ELIFDEF_NONE == 3);

	/* 6.10.2p16: #elifndef is #elif !defined, so the first name that is not defined selects its group. */
	C23_CHECK(SELECT_ELIFNDEF == 3);

	/* 6.10.2p16: #elifndef of a name that is defined is not taken, and the next one is tried. */
	C23_CHECK(SELECT_ELIFNDEF_SECOND == 4);

	/* 6.10.2p17: only the first group that is true is processed. */
	C23_CHECK(SELECT_FIRST_ONLY == 1);

	/* 6.10.2p12: #if and #elif select the first group whose expression is not zero. */
	C23_CHECK(SELECT_ELIF == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the groups that are skipped and the identifiers true and false. */
static void
check_expression_rules(void)
{
	/* 6.10.2p13: true is the number 1 in the expression, and false is replaced with 0. */
	C23_CHECK(SELECT_TRUE == 1);
	C23_CHECK(SELECT_FALSE == 2);
	C23_CHECK(SELECT_TRUE_ARITHMETIC == 1);

	/* 6.10.2p13: every other identifier is the number 0. */
	C23_CHECK(SELECT_IDENTIFIER_ZERO == 1);

	/* 6.10.2p4: the defined operator is 1 for a defined macro and 0 for one that is not. */
	C23_CHECK(SELECT_DEFINED == 1);

	/* 6.10.2p13: a macro is replaced before the expression is evaluated. */
	C23_CHECK(SELECT_MACRO == 1);

	/* 6.10.2 EXAMPLE 2: the macro made with the attribute is usable in a switch. */
	C23_CHECK(sum_with_fallthrough(1) == 11);
	C23_CHECK(sum_with_fallthrough(2) == 10);
	C23_CHECK(sum_with_fallthrough(3) == 100);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the __has_include expression and the defined operator. */
static void
check_has_include(void)
{
	/* 6.10.2p6: a header that is found gives 1, and one that is not found gives 0. */
	C23_CHECK(SELECT_HAS_STDDEF == 1);
	C23_CHECK(SELECT_HAS_MISSING == 2);
	C23_CHECK(SELECT_HAS_QUOTED == 1);
	C23_CHECK(SELECT_HAS_QUOTED_MISSING == 2);

	/* 6.10.2p3: the expression takes part in a larger expression. */
	C23_CHECK(SELECT_HAS_COMBINED == 1);

	/* 6.10.2p11: the names of the three operators are defined for #ifdef and for defined. */
	C23_CHECK(SELECT_DEFINED_HAS_INCLUDE == 1);
	C23_CHECK(SELECT_DEFINED_HAS_EMBED == 1);
	C23_CHECK(SELECT_DEFINED_HAS_ATTRIBUTE == 1);
	C23_CHECK(SELECT_DEFINED_OPERATOR == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the constants of C23 in the expression. */
static void
check_constants(void)
{
	/* 6.4.4.2 and 6.10.2p13: binary constants and digit separators are valid in the expression. */
	C23_CHECK(SELECT_BINARY == 1);
	C23_CHECK(SELECT_SEPARATORS == 1);

	/* 6.10.2p13: the arithmetic is that of intmax_t and uintmax_t. */
	C23_CHECK(SELECT_UNSIGNED_COMPARE == 2);
	C23_CHECK(SELECT_WIDE == 1);

	/* 6.10.2p13: a character constant of each prefix is valid in the expression. */
	C23_CHECK(SELECT_CHARACTERS == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

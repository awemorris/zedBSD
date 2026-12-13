/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: the _Pragma operator.
 *
 * Clauses: 6.10.9.
 *
 * Procedure referenced: _Pragma ( string-literal ) is processed by
 * deleting any L prefix, deleting the leading and trailing double quotes,
 * replacing each \" by a double quote and each \\ by a backslash, and then
 * processing the result as if it were the text of a #pragma directive.  A
 * pragma that the implementation does not recognize is ignored, so each
 * operator below leaves the code around it as it was.  The operator can
 * come out of a macro, so the argument of a macro that is stringized and
 * given to it names the pragma.  The host compilers that build the program
 * may warn about the unrecognized pragmas, which is allowed.
 */

#include "c99check.h"

/* A pragma operator whose string is built from the tokens of the argument by the operator #. */
#define PRAGMA(text) _Pragma(#text)

/* A macro whose replacement list is the operator with a literal string. */
#define MARK _Pragma("zedbsd_unknown mark")

/* A macro that puts the pragma operator before the statement it is given. */
#define WITH_PRAGMA(statement) _Pragma("zedbsd_unknown before") statement

/* The standard pragma that sits outside every external declaration. */
_Pragma("STDC FP_CONTRACT ON")

/* An unrecognized pragma between two declarations at file scope. */
_Pragma("zedbsd_unknown file scope")

/* A variable declared after the pragma, which shows that the declaration is still read. */
static int after_pragma = 7;

/* Checks the operator as a statement and inside a macro. */
static void check_statements(void);

/* Checks the strings that need the replacement of the escapes and the prefix. */
static void check_destringizing(void);

/* Checks the operator next to the directive of the same meaning. */
static void check_with_directive(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_statements();
	check_destringizing();
	check_with_directive();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-10-9-pragma-op");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the operator as a statement and inside a macro. */
static void
check_statements(void)
{
	int value;

	/* 6.10.9p1: an unrecognized pragma is ignored, so the declaration after it at file scope is intact. */
	C99_CHECK(after_pragma == 7);

	/* 6.10.9p1: the operator between two statements changes nothing about them. */
	value = 1;
	_Pragma("zedbsd_unknown between")
	value++;
	C99_CHECK(value == 2);

	/* 6.10.9p1: the operator on the same line as the statement that follows it leaves that statement alone. */
	_Pragma("zedbsd_unknown same line") value++;
	C99_CHECK(value == 3);

	/* 6.10.9p1: two operators in a row are two pragmas, each ignored. */
	_Pragma("zedbsd_unknown first") _Pragma("zedbsd_unknown second")
	value += 10;
	C99_CHECK(value == 13);

	/* 6.10.9p1: the operator out of a macro. */
	MARK
	value *= 2;
	C99_CHECK(value == 26);

	/* 6.10.9p2: the operator with the string made by the # operator out of the tokens of a macro argument. */
	PRAGMA(zedbsd_unknown mark one)
	value -= 6;
	C99_CHECK(value == 20);

	/* 6.10.9p1: the operator in a macro that also holds the statement that follows it. */
	WITH_PRAGMA(value += 5;)
	C99_CHECK(value == 25);
}

/* Checks the strings that need the replacement of the escapes and the prefix. */
static void
check_destringizing(void)
{
	int value;

	/* 6.10.9p1: a double quote inside the string is written with a backslash and means a double quote in the pragma. */
	value = 4;
	_Pragma("zedbsd_unknown say \"hello\"")
	value++;
	C99_CHECK(value == 5);

	/* 6.10.9p1: a double backslash inside the string means one backslash in the pragma. */
	_Pragma("zedbsd_unknown path C:\\temp\\file")
	value++;
	C99_CHECK(value == 6);

	/* 6.10.9p1: a string literal of the argument of a macro is escaped by the # operator, and then unescaped here. */
	PRAGMA(zedbsd_unknown say "again")
	value++;
	C99_CHECK(value == 7);

	/* 6.10.9p1: the L prefix of the string is deleted before the string is processed. */
	_Pragma(L"zedbsd_unknown wide")
	value++;
	C99_CHECK(value == 8);

	/* 6.10.9p1: a pragma with no tokens after the name is also ignored. */
	_Pragma("zedbsd_unknown")
	value++;
	C99_CHECK(value == 9);
}

/* Checks the operator next to the directive of the same meaning. */
static void
check_with_directive(void)
{
	int value;

	/* 6.10.9p1: the operator has the effect of the directive, and the two may be mixed in one function. */
	value = 100;
#pragma zedbsd_unknown directive form
	_Pragma("zedbsd_unknown operator form")
	value++;
#pragma zedbsd_unknown directive again
	C99_CHECK(value == 101);

	/* 6.10.9p1: the operator in the body of a loop does not change the loop. */
	value = 0;
	for (; value < 3; value++) {
		_Pragma("zedbsd_unknown loop body")
	}
	C99_CHECK(value == 3);
}

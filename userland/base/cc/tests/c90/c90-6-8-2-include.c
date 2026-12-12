/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: source file inclusion.
 *
 * Clauses: 6.8.2.
 *
 * The headers read are c90-inc-1.h and c90-inc-2.h in the directory of this
 * file, and the freestanding headers of the implementation.
 */

#include "c90check.h"

/* A macro that expands to the name of a header in the quoted form. */
#define FIRST_HEADER "c90-inc-1.h"

/* A macro that expands to the name of a header in the angle bracket form. */
#define LIMITS_HEADER <limits.h>

/* A macro made of tokens that together spell a header name in the quoted form, through a second macro. */
#define SECOND_HEADER_NAME "c90-inc-2.h"
#define SECOND_HEADER SECOND_HEADER_NAME

/* 6.8.2: a quoted include reads the file, and its macros, enumerations and functions are visible after it. */
#include "c90-inc-1.h"

/* 6.8.2: the same header read again has no effect when it has a guard, so its enumeration is declared once. */
#include "c90-inc-1.h"

/* 6.8.2: a header read through a macro that expands to a quoted name has the same effect, still guarded. */
#include FIRST_HEADER

/* 6.8.2: a header read through a macro that expands to an angle bracket name finds the implementation's header. */
#include LIMITS_HEADER

/* 6.8.2: a header of the implementation read in the angle bracket form. */
#include <stddef.h>

/* The results of the includes of the header with no guard, which is read again with each mode. */
static int result_mode_one;
static int result_mode_two;
static int result_no_mode;
static int result_unknown_mode;

/* Reads the header that has no guard four times with four modes, keeping each result. */
static void read_unguarded_header(void);

/* Checks the macros, the enumerations and the functions that the guarded header defines. */
static void check_guarded(void);

/* Checks the header that has no guard, read once per mode. */
static void check_unguarded(void);

/* Checks the headers of the implementation read in the two forms. */
static void check_implementation_headers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Reads the unguarded header with each mode. */
	read_unguarded_header();

	/* Runs each group of checks. */
	check_guarded();
	check_unguarded();
	check_implementation_headers();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-2-include");

	/* Ends with the status of the checks. */
	return status;
}

/* Reads the header that has no guard four times with four modes, keeping each result. */
static void
read_unguarded_header(void)
{
	/* Starts with no mode, so the header sets its result to zero. */
#include SECOND_HEADER
	result_no_mode = C90_INC_TWO_RESULT;
#undef C90_INC_TWO_RESULT

	/* Reads the header with the first mode set. */
#define C90_INC_TWO_MODE 1
#include "c90-inc-2.h"
	result_mode_one = C90_INC_TWO_RESULT;
#undef C90_INC_TWO_RESULT
#undef C90_INC_TWO_MODE

	/* Reads the header with the second mode set. */
#define C90_INC_TWO_MODE 2
#include "c90-inc-2.h"
	result_mode_two = C90_INC_TWO_RESULT;
#undef C90_INC_TWO_RESULT
#undef C90_INC_TWO_MODE

	/* Reads the header with a mode the header does not know. */
#define C90_INC_TWO_MODE 9
#include SECOND_HEADER
	result_unknown_mode = C90_INC_TWO_RESULT;
#undef C90_INC_TWO_RESULT
#undef C90_INC_TWO_MODE
}

/* Checks the macros, the enumerations and the functions that the guarded header defines. */
static void
check_guarded(void)
{
	enum c90_inc_one_enum value;
	int returned;

	/* Reads the function and the enumeration the header defined. */
	value = C90_INC_ONE_ENUM;
	returned = c90_inc_one_function();

	/* 6.8.2: the included file is processed as if its text stood at the place of the directive. */
	C90_CHECK(C90_INC_ONE_VALUE == 11);
	C90_CHECK(value == 21);
	C90_CHECK(returned == 31);
	C90_CHECK(sizeof(enum c90_inc_one_enum) == sizeof(int));

	/* 6.8.2: the header read twice and through a macro compiles, since its guard keeps the second reading empty. */
	C90_CHECK(C90_INC_ONE_ENUM + C90_INC_ONE_VALUE == 32);

	/* 6.8.2: a header can include another one, with the macros defined at that point visible to it. */
	C90_CHECK(C90_INC_NESTED_ENUM == 100);
}

/* Checks the header that has no guard, read once per mode. */
static void
check_unguarded(void)
{
	/* 6.8.2: a header without a guard is read again each time, and sees the macros of that moment. */
	C90_CHECK(result_no_mode == 0);
	C90_CHECK(result_mode_one == 100);
	C90_CHECK(result_mode_two == 200);
	C90_CHECK(result_unknown_mode == -1);

	/* 6.8.2: the macros the include set are removable, since the directive was an ordinary processing of the text. */
	C90_CHECK(result_mode_one + result_mode_two == 300);
}

/* Checks the headers of the implementation read in the two forms. */
static void
check_implementation_headers(void)
{
	size_t size;

	/* Reads a type that the angle bracket header defines. */
	size = sizeof(int);

	/* 6.8.2: a header of the implementation found through the angle bracket form defines its macros and types. */
	C90_CHECK(CHAR_BIT == 8);
	C90_CHECK(INT_MAX == 2147483647);
	C90_CHECK(size == 4);
	C90_CHECK(NULL == 0);
	C90_CHECK(sizeof(ptrdiff_t) == sizeof(void *));

	/* 6.8.2: a macro that was defined as the name of a header is still a macro after being used in the directive. */
	C90_CHECK(sizeof FIRST_HEADER == 12);
	C90_CHECK(sizeof SECOND_HEADER == 12);
}

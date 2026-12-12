/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A header the include test reads (C90 6.8.2).
 *
 * It has a guard, so including it twice declares its enumeration and its
 * function once.  It includes the second header with a macro set, which
 * shows that an include may be nested.
 */

#ifndef ZCC_TESTS_C90_INC_1_H
#define ZCC_TESTS_C90_INC_1_H

/* A value the including file reads, to show the header was read. */
#define C90_INC_ONE_VALUE 11

/* A name that may be declared only once in a translation unit, so a missing guard is an error. */
enum c90_inc_one_enum {
	C90_INC_ONE_ENUM = 21
};

/* The mode the nested header reads. */
#define C90_INC_TWO_MODE 1

/* The nested include, which sets the macro C90_INC_TWO_RESULT from the mode. */
#include "c90-inc-2.h"

/* The result of the nested include, kept in an enumeration constant so that it survives the removal of the macros. */
enum {
	C90_INC_NESTED_ENUM = C90_INC_TWO_RESULT
};

/* The macros of the nested include are removed so that the including file can set its own mode. */
#undef C90_INC_TWO_RESULT
#undef C90_INC_TWO_MODE

/* A function defined in the header, which can be defined only once in a translation unit. */
static int
c90_inc_one_function(void)
{
	/* Reports a value the including file checks. */
	return 31;
}

#endif

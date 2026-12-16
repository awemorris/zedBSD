/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Check macros for the host tests of the ACE audio driver.
 *
 * A failed check prints the line and the values, counts a failure and goes
 * on, so one run shows every failure.  The count is the one fake-kern.c keeps,
 * so a failure found by a fake kernel rule and a failure found by a check are
 * reported together.
 */

#ifndef ACE_TEST_CHECK_H
#define ACE_TEST_CHECK_H

#include <stdio.h>
#include <stdint.h>

#include "fake-kern.h"

#define CHECK(cond)							\
	do {								\
		if (!(cond))						\
			fake_fail(__FILE__, __LINE__,			\
				  "check failed: %s", #cond);		\
	} while (0)

#define CHECK_EQ_U32(a, b)						\
	do {								\
		uint32_t check_a = (uint32_t)(a);			\
		uint32_t check_b = (uint32_t)(b);			\
		if (check_a != check_b)					\
			fake_fail(__FILE__, __LINE__,			\
				  "%s == %s: got 0x%x, want 0x%x",	\
				  #a, #b, (unsigned)check_a,		\
				  (unsigned)check_b);			\
	} while (0)

#define CHECK_EQ_INT(a, b)						\
	do {								\
		long check_a = (long)(a);				\
		long check_b = (long)(b);				\
		if (check_a != check_b)					\
			fake_fail(__FILE__, __LINE__,			\
				  "%s == %s: got %ld, want %ld",	\
				  #a, #b, check_a, check_b);		\
	} while (0)

#define CHECK_EQ_U64(a, b)						\
	do {								\
		uint64_t check_a = (uint64_t)(a);			\
		uint64_t check_b = (uint64_t)(b);			\
		if (check_a != check_b)					\
			fake_fail(__FILE__, __LINE__,			\
				  "%s == %s: got %lu, want %lu",	\
				  #a, #b,				\
				  (unsigned long)check_a,		\
				  (unsigned long)check_b);		\
	} while (0)

#endif

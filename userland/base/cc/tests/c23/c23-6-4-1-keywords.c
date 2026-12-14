/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the keywords bool, true, false, alignas, alignof,
 * static_assert and thread_local, and the older spellings that mean the same.
 *
 * Clauses: 6.4.1, 6.7.5, 6.7.12, 6.2.4, 6.5.4.
 *
 * Each check compares the new spelling with the alternative spelling the
 * standard lists, so the expected value is the equality the standard states.
 */

#include "c23check.h"

/*
 * The alternative spellings of the keywords.
 *
 * Values referenced: [C23] 6.4.1p3 (alignas is _Alignas, alignof is _Alignof,
 * bool is _Bool, static_assert is _Static_assert, thread_local is
 * _Thread_local).
 */
static_assert(1, "static_assert is a keyword");
_Static_assert(1, "_Static_assert is its alternative spelling");

/* An object with an alignment requirement written with the new keyword. */
static alignas(16) char aligned_new[16];

/* An object with the same requirement written with the old keyword. */
static _Alignas(16) char aligned_old[16];

/* An object with an alignment requirement written as a type. */
static alignas(double) char aligned_type[16];

/* An object with thread storage duration written with the new keyword. */
static thread_local int thread_new = 5;

/* An object with thread storage duration written with the old keyword. */
static _Thread_local int thread_old = 6;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the type bool and the constants true and false. */
static void check_bool(void);

/* Checks alignas and alignof against their old spellings. */
static void check_alignment(void);

/* Checks thread_local against its old spelling. */
static void check_thread_local(void);

/* Checks static_assert at block scope. */
static void check_static_assert(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_bool();
	check_alignment();
	check_thread_local();
	check_static_assert();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-1-keywords");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the type bool and the constants true and false. */
static void
check_bool(void)
{
	bool flag;
	_Bool old_flag;

	/* 6.4.4.6p1 and p2: true is the integer constant 1 and false is the integer constant 0. */
	C23_CHECK(true == 1);
	C23_CHECK(false == 0);

	/* 6.4.1p3: bool and _Bool are the same type. */
	C23_CHECK(_Generic((bool)0, _Bool: 1, default: 0) == 1);
	C23_CHECK(_Generic((_Bool)0, bool: 1, default: 0) == 1);
	C23_CHECK(sizeof(bool) == sizeof(_Bool));

	/* 6.3.1.2p1: a conversion to bool gives 0 for a zero value and 1 for any other. */
	flag = (bool)2;
	old_flag = (_Bool)2;
	C23_CHECK(flag == 1);
	C23_CHECK(old_flag == 1);
	flag = (bool)0.0;
	C23_CHECK(flag == 0);

	/* 6.4.1p3: bool can be used wherever the keyword _Bool can, in a new-style declaration too. */
	flag = true;
	C23_CHECK(flag);
	flag = false;
	C23_CHECK(!flag);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks alignas and alignof against their old spellings. */
static void
check_alignment(void)
{
	/* 6.5.3.6: alignof gives the same value as _Alignof. */
	C23_CHECK(alignof(int) == _Alignof(int));
	C23_CHECK(alignof(char) == 1);
	C23_CHECK(alignof(double) == _Alignof(double));

	/* 6.7.5p3: an alignment requirement of 16 gives an object at a multiple of 16. */
	C23_CHECK(((unsigned long)(void *)aligned_new % 16) == 0);
	C23_CHECK(((unsigned long)(void *)aligned_old % 16) == 0);

	/* 6.7.5p2: alignas with a type names the alignment of that type. */
	C23_CHECK(((unsigned long)(void *)aligned_type % alignof(double)) == 0);

	/* 6.5.3.6p3: the value of alignof is a power of two. */
	C23_CHECK((alignof(long) & (alignof(long) - 1)) == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks thread_local against its old spelling. */
static void
check_thread_local(void)
{
	/* 6.2.4p4: an object with thread storage duration keeps its initial value in this thread. */
	C23_CHECK(thread_new == 5);
	C23_CHECK(thread_old == 6);

	/* 6.2.4p4: each thread has its own object, and a write in this thread is seen here. */
	thread_new = 7;
	thread_old = 8;
	C23_CHECK(thread_new == 7);
	C23_CHECK(thread_old == 8);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks static_assert at block scope. */
static void
check_static_assert(void)
{
	/* 6.7.12: a declaration at block scope, with and without the message. */
	static_assert(sizeof(char) == 1, "the size of char is 1");
	static_assert(sizeof(char) == 1);
	_Static_assert(sizeof(char) == 1, "the old spelling");

	/* Records that this group of checks ran. */
	groups_run++;
}

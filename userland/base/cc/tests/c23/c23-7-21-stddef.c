/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the types and the macros of <stddef.h>, with nullptr_t
 * and unreachable.
 *
 * Clauses: 7.21, 7.21.1, 7.21.2.
 *
 * The program does not reach unreachable(): it appears only in the branch
 * that the standard's examples mark as never taken.
 */

#include <stddef.h>
#include "c23check.h"

/* 7.21.1 EXAMPLE 2: an enumeration whose values are the only ones the function is given. */
enum Colors { Red, Green, Blue };

/* A structure with members of different sizes, to check offsetof and the padding. */
struct layout {
	char first;
	int second;
	double third;
	char fourth[3];
};

/* A structure that contains a structure and an array, for member designators with more than one part. */
struct outer {
	char tag;
	struct layout inner;
	int array[4];
};

/* An object of each structure, used for the difference of the pointers. */
static struct outer outer_object;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* 7.21.1 EXAMPLE 2: returns the index of a color, and ends in unreachable() for a value that is not one. */
static int get_channel_index(enum Colors color);

/* Returns whether the flag is nonzero, with a branch that cannot be taken marked with unreachable. */
static int flag_is_set(int flag);

/* Checks the types of the header. */
static void check_types(void);

/* Checks NULL and the offsetof macro. */
static void check_macros(void);

/* Checks the macro unreachable in the branches that are not taken. */
static void check_unreachable(void);

/* Checks nullptr_t as a type of the header. */
static void check_nullptr_type(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_types();
	check_macros();
	check_unreachable();
	check_nullptr_type();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-7-21-stddef");

	/* Ends with the status of the checks. */
	return status;
}

/* 7.21.1 EXAMPLE 2: returns the index of a color, and ends in unreachable() for a value that is not one. */
static int
get_channel_index(enum Colors color)
{
	/* Returns the index of each of the three colors. */
	switch (color) {
	case Red:
		return 0;
	case Green:
		return 1;
	case Blue:
		return 2;
	}

	/* 7.21.1p2: the call states that this point is never reached. */
	unreachable();
}

/* Returns whether the flag is nonzero, with a branch that cannot be taken marked with unreachable. */
static int
flag_is_set(int flag)
{
	/* 7.21.1 EXAMPLE 1: the branch that is never taken holds the macro, the other branch returns. */
	if (flag < 0) {
		unreachable();
	} else {
		return flag != 0;
	}
}

/* Checks the types of the header. */
static void
check_types(void)
{
	size_t size;
	ptrdiff_t difference;
	wchar_t wide;
	max_align_t *aligned;

	/* 7.21p3: size_t is the unsigned integer type of the result of sizeof. */
	C23_CHECK(_Generic(sizeof(int), size_t: 1, default: 0) == 1);
	C23_CHECK((size_t)-1 > 0);
	size = sizeof(struct layout);
	C23_CHECK(size == sizeof(struct layout));

	/* 7.21p3: ptrdiff_t is the signed integer type of the result of subtracting two pointers. */
	C23_CHECK(_Generic(&outer_object.array[3] - &outer_object.array[0], ptrdiff_t: 1, default: 0) == 1);
	C23_CHECK((ptrdiff_t)-1 < 0);
	difference = &outer_object.array[3] - &outer_object.array[0];
	C23_CHECK(difference == 3);
	difference = &outer_object.array[0] - &outer_object.array[3];
	C23_CHECK(difference == -3);
	difference = (char *)&outer_object.array[2] - (char *)&outer_object.array[0];
	C23_CHECK(difference == 2 * (ptrdiff_t)sizeof(int));

	/* 7.21p3: wchar_t is an integer type and the null character has the code value zero. */
	wide = 0;
	C23_CHECK(wide == 0);
	C23_CHECK(sizeof(wchar_t) >= 1);
	C23_CHECK((wchar_t)1 + 1 == 2);

	/* 7.21p3: max_align_t has the greatest fundamental alignment, so no standard type is more aligned. */
	C23_CHECK(alignof(max_align_t) >= alignof(long long));
	C23_CHECK(alignof(max_align_t) >= alignof(double));
	C23_CHECK(alignof(max_align_t) >= alignof(long double));
	C23_CHECK(alignof(max_align_t) >= alignof(void *));
	C23_CHECK((alignof(max_align_t) & (alignof(max_align_t) - 1)) == 0);
	aligned = nullptr;
	C23_CHECK(aligned == nullptr);

	/* 7.21.2p1: the version macro of the header has the value 202311L. */
	C23_CHECK(__STDC_VERSION_STDDEF_H__ == 202311L);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks NULL and the offsetof macro. */
static void
check_macros(void)
{
	int *pointer;
	size_t array_offset;
	char buffer[offsetof(struct layout, third) + 1];

	/* 7.21p4: NULL is a null pointer constant, so a pointer takes it and compares equal to nullptr. */
	pointer = NULL;
	C23_CHECK(pointer == nullptr);
	C23_CHECK(NULL == nullptr);
	C23_CHECK(NULL == 0);
	C23_CHECK((void *)NULL == (void *)0);

	/* 7.21p4: offsetof of the first member is zero. */
	C23_CHECK(offsetof(struct layout, first) == 0);
	C23_CHECK(offsetof(struct outer, tag) == 0);

	/* 7.21p4: offsetof has the type size_t. */
	C23_CHECK(_Generic(offsetof(struct layout, second), size_t: 1, default: 0) == 1);

	/* 7.21p4: the offsets increase in the order of the members and keep the alignment of each. */
	C23_CHECK(offsetof(struct layout, second) >= 1);
	C23_CHECK(offsetof(struct layout, second) % alignof(int) == 0);
	C23_CHECK(offsetof(struct layout, third) >= offsetof(struct layout, second) + sizeof(int));
	C23_CHECK(offsetof(struct layout, third) % alignof(double) == 0);
	C23_CHECK(offsetof(struct layout, fourth) >= offsetof(struct layout, third) + sizeof(double));

	/* 7.21p4: the offset of the member is the distance from the start of the object to the member. */
	C23_CHECK((char *)&outer_object.inner.second - (char *)&outer_object.inner == (ptrdiff_t)offsetof(struct layout, second));
	C23_CHECK((char *)&outer_object.inner.third - (char *)&outer_object.inner == (ptrdiff_t)offsetof(struct layout, third));

	/* 7.21p4: a member designator may name a member of a member, and an element of an array. */
	C23_CHECK(offsetof(struct outer, inner.second) == offsetof(struct outer, inner) + offsetof(struct layout, second));
	C23_CHECK(offsetof(struct outer, inner.fourth[2]) == offsetof(struct outer, inner) + offsetof(struct layout, fourth) + 2);
	array_offset = offsetof(struct outer, array[2]);
	C23_CHECK(array_offset == offsetof(struct outer, array) + 2 * sizeof(int));

	/* 7.21p4: offsetof is an integer constant expression, so it is the size of an array. */
	C23_CHECK(sizeof(buffer) == offsetof(struct layout, third) + 1);
	static_assert(offsetof(struct layout, first) == 0);

	/* 7.21p4: the offset plus the size of the member is not larger than the size of the structure. */
	C23_CHECK(offsetof(struct layout, fourth) + sizeof(((struct layout *)0)->fourth) <= sizeof(struct layout));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macro unreachable in the branches that are not taken. */
static void
check_unreachable(void)
{
	/* 7.21.1p1: unreachable is defined as a function-like macro. */
#ifdef unreachable
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 7.21.1 EXAMPLE 2: for the three values of the enumeration, the switch returns before the macro. */
	C23_CHECK(get_channel_index(Red) == 0);
	C23_CHECK(get_channel_index(Green) == 1);
	C23_CHECK(get_channel_index(Blue) == 2);

	/* 7.21.1 EXAMPLE 1: the branch that holds the macro is not taken for a flag that is not negative. */
	C23_CHECK(flag_is_set(0) == 0);
	C23_CHECK(flag_is_set(1) == 1);
	C23_CHECK(flag_is_set(7) == 1);

	/* 7.21.1p2: the macro expands to a void expression, so it is valid where an expression statement is. */
	if (flag_is_set(0)) {
		unreachable();
	}

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks nullptr_t as a type of the header. */
static void
check_nullptr_type(void)
{
	nullptr_t null_value;
	int *pointer;

	/* 7.21.2p1: nullptr_t is the type of nullptr, defined by the header. */
	null_value = nullptr;
	C23_CHECK(_Generic(nullptr, nullptr_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(null_value, nullptr_t: 1, default: 0) == 1);
	C23_CHECK(null_value == nullptr);

	/* 7.21.2p3: the size and the alignment are those of a pointer to a character type. */
	C23_CHECK(sizeof(nullptr_t) == sizeof(char *));
	C23_CHECK(alignof(nullptr_t) == alignof(char *));

	/* 7.21.2p2: the value converts to a pointer type as a null pointer. */
	pointer = null_value;
	C23_CHECK(pointer == nullptr);

	/* 7.21.2p2: the type is not the type of NULL when NULL is an integer or a pointer. */
	C23_CHECK(_Generic(null_value, int: 1, void *: 2, nullptr_t: 3, default: 0) == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

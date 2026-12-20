/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the sizeof operator.
 *
 * Clauses: 6.3.3.4.
 *
 * The sizes of the structures follow the alignment rules of the processor
 * ABIs: the LP64 targets and ppc32 align int to 4 and double to 8, i386
 * aligns double to 4, and m68k aligns every type wider than a byte to 2.
 */

#include <stddef.h>
#include <limits.h>

#include "c90check.h"

/* The sizes of the structures below by the alignments of the target's ABI. */
#if defined(__m68k__)
#define SIZE_PADDED_INSIDE 6
#define SIZE_PADDED_AT_END 6
#define SIZE_WIDE_MEMBER 10
#define SIZE_NESTED 14
#define SIZE_OVERLAY 12
#elif defined(__i386__)
#define SIZE_PADDED_INSIDE 8
#define SIZE_PADDED_AT_END 8
#define SIZE_WIDE_MEMBER 12
#define SIZE_NESTED 16
#define SIZE_OVERLAY 12
#else
#define SIZE_PADDED_INSIDE 8
#define SIZE_PADDED_AT_END 8
#define SIZE_WIDE_MEMBER 16
#define SIZE_NESTED 16
#define SIZE_OVERLAY 16
#endif

/* A structure whose padding comes after the first member. */
struct padded_inside {
	char letter;
	int number;
};

/* A structure whose padding comes at the end, so that arrays of it keep every member aligned. */
struct padded_at_end {
	int number;
	char letter;
};

/* A structure whose strictest member is eight bytes wide. */
struct wide_member {
	char letter;
	double real;
};

/* A structure with no padding at all. */
struct packed_ints {
	int first;
	int second;
	int third;
};

/* A structure of a single byte. */
struct one_byte {
	char letter;
};

/* A structure with a nested structure and an array, to be measured as a whole. */
struct nested {
	struct padded_inside inner;
	char name[5];
	short tail;
};

/* A union whose size is that of its largest member, rounded to its alignment. */
union overlay {
	char letter;
	int number;
	double real;
	char text[11];
};

/* How many times the counting function was called. */
static int call_count;

/* Counts its call and returns a value, to show that sizeof does not make the call. */
static int counted(void);

/* Checks the type of the result of sizeof and the places it can be used. */
static void check_result_type(void);

/* Checks that the operand of sizeof is not evaluated. */
static void check_not_evaluated(void);

/* Checks the sizes of the basic types and arrays. */
static void check_basic_sizes(void);

/* Checks the sizes of structures and unions, with their padding. */
static void check_aggregate_sizes(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_result_type();
	check_not_evaluated();
	check_basic_sizes();
	check_aggregate_sizes();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-3-4-sizeof");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its call and returns a value, to show that sizeof does not make the call. */
static int
counted(void)
{
	/* Records the call. */
	call_count++;

	/* Reports a value of type int. */
	return 5;
}

/* Checks the type of the result of sizeof and the places it can be used. */
static void
check_result_type(void)
{
	char array[sizeof(int) * 2];
	int index;

	/* 6.3.3.4: the type of the result is size_t, which is an unsigned integer type. */
	C90_CHECK(sizeof(sizeof(int)) == sizeof(size_t));
	C90_CHECK(sizeof(char) - sizeof(int) > 0);
	C90_CHECK(sizeof(int) - 5 > 0);
	C90_CHECK((size_t)-1 > sizeof(int));
	C90_CHECK(sizeof(size_t) == sizeof(unsigned long));

	/* 6.3.3.4: the result is an integral constant, so it can size an array. */
	C90_CHECK(sizeof array == 8);

	/* 6.3.3.4: the result is an integral constant, so it can be a case label. */
	index = 0;
	switch (sizeof(int)) {
	case 4:
		index = 1;
		break;
	case 8:
		index = 2;
		break;
	default:
		index = 3;
		break;
	}
	C90_CHECK(index == 1);

	/* 6.3.3.4: the operator takes a parenthesized type or an expression, and binds tighter than the multiplication. */
	C90_CHECK(sizeof(int) * 2 == 8);
	C90_CHECK(sizeof (int) * 2 == 8);
	C90_CHECK(sizeof index * 2 == 8);
	C90_CHECK(sizeof(index) == sizeof(int));
	C90_CHECK(sizeof (char[10]) == 10);
	C90_CHECK(sizeof(int[3][4]) == 48);
}

/* Checks that the operand of sizeof is not evaluated. */
static void
check_not_evaluated(void)
{
	int counter;
	int *null_pointer;
	size_t size;

	/* Starts the counters and the pointer the unevaluated operands name. */
	counter = 0;
	call_count = 0;
	null_pointer = 0;

	/* 6.3.3.4: an operand with a side effect is not evaluated, so the side effect does not happen. */
	size = sizeof counter++;
	C90_CHECK(counter == 0);
	C90_CHECK(size == sizeof(int));
	size = sizeof(counter = 7);
	C90_CHECK(counter == 0);
	size = sizeof ++counter;
	C90_CHECK(counter == 0);

	/* 6.3.3.4: the operand of a function call is not called, only its type is used. */
	size = sizeof counted();
	C90_CHECK(call_count == 0);
	C90_CHECK(size == sizeof(int));

	/* 6.3.3.4: an indirection of a null pointer is not evaluated, so it does not fault. */
	size = sizeof *null_pointer;
	C90_CHECK(size == sizeof(int));
	size = sizeof null_pointer[3];
	C90_CHECK(size == sizeof(int));

	/* 6.3.3.4: the type of the operand is that of the expression, which the usual conversions determine. */
	C90_CHECK(sizeof(counter + 1L) == sizeof(long));
	C90_CHECK(sizeof(counter + 1.0) == sizeof(double));
	C90_CHECK(sizeof(counter + 1.0F) == sizeof(float));
	C90_CHECK(sizeof(counter > 0) == sizeof(int));
	C90_CHECK(sizeof(counter ? 1.0 : 2) == sizeof(double));
}

/* Checks the sizes of the basic types and arrays. */
static void
check_basic_sizes(void)
{
	int array[7];
	char text[] = "abcdef";
	double reals[3];
	int *pointers[5];
	int (*function)(void);
	int matrix[2][3];

	/* Gives the function pointer a value so that its type is used. */
	function = counted;

	/* 6.3.3.4: the size of a character type is one by definition. */
	C90_CHECK(sizeof(char) == 1);
	C90_CHECK(sizeof(signed char) == 1);
	C90_CHECK(sizeof(unsigned char) == 1);
	C90_CHECK(sizeof(char) < sizeof(short));

	/* 6.3.3.4: the sizes of the other types: long and pointers are 8 bytes on the LP64 targets and 4 on the ILP32 targets, and long double is binary64 on some targets. */
	C90_CHECK(sizeof(short) == 2);
	C90_CHECK(sizeof(int) == 4);
	C90_CHECK(sizeof(float) == 4);
	C90_CHECK(sizeof(double) == 8);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof(long) == 8);
	C90_CHECK(sizeof(char *) == 8);
	C90_CHECK(sizeof(void *) == 8);
	C90_CHECK(sizeof(function) == 8);
#else
	C90_CHECK(sizeof(long) == 4);
	C90_CHECK(sizeof(char *) == 4);
	C90_CHECK(sizeof(void *) == 4);
	C90_CHECK(sizeof(function) == 4);
#endif
#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv)
	C90_CHECK(sizeof(long double) == 16);
#else
	C90_CHECK(sizeof(long double) == 8);
#endif
	C90_CHECK(sizeof(enum { SIZEOF_ONE = 1 }) == sizeof(int));

	/* 6.3.3.4: the size of an array is the size of an element times the number of elements. */
	C90_CHECK(sizeof array == 7 * sizeof(int));
	C90_CHECK(sizeof array / sizeof array[0] == 7);
	C90_CHECK(sizeof text == 7);
	C90_CHECK(sizeof reals == 24);
	C90_CHECK(sizeof pointers == 5 * sizeof(int *));
	C90_CHECK(sizeof matrix == 6 * sizeof(int));
	C90_CHECK(sizeof matrix[0] == 3 * sizeof(int));
	C90_CHECK(sizeof matrix[0][0] == sizeof(int));

	/* 6.3.3.4: the size of a string literal includes the terminating null character. */
	C90_CHECK(sizeof "four" == 5);
	C90_CHECK(sizeof "" == 1);

	/* 6.3.3.4: the size of a pointer to an array is that of a pointer, not of the array. */
	C90_CHECK(sizeof(&array) == sizeof(void *));
	C90_CHECK(sizeof(*&array) == sizeof array);
	C90_CHECK(sizeof(array + 0) == sizeof(int *));
}

/* Checks the sizes of structures and unions, with their padding. */
static void
check_aggregate_sizes(void)
{
	struct padded_at_end elements[3];

	/* 6.3.3.4: a structure includes the padding the alignment of its members needs. */
	C90_CHECK(sizeof(struct padded_inside) == SIZE_PADDED_INSIDE);
	C90_CHECK(sizeof(struct padded_at_end) == SIZE_PADDED_AT_END);
	C90_CHECK(sizeof(struct wide_member) == SIZE_WIDE_MEMBER);
	C90_CHECK(sizeof(struct packed_ints) == 12);
	C90_CHECK(sizeof(struct one_byte) == 1);
	C90_CHECK(sizeof(struct nested) == SIZE_NESTED);

	/* 6.3.3.4: the size of a structure is at least the sum of the sizes of its members. */
	C90_CHECK(sizeof(struct padded_inside) >= sizeof(char) + sizeof(int));
	C90_CHECK(sizeof(struct padded_at_end) >= sizeof(int) + sizeof(char));

	/* 6.3.3.4: the size of an array of structures is a multiple of the size of the structure. */
	C90_CHECK(sizeof elements == 3 * sizeof(struct padded_at_end));
	C90_CHECK(sizeof elements / sizeof elements[0] == 3);

	/* 6.3.3.4: a union is as big as its largest member, rounded up to the strictest alignment. */
	C90_CHECK(sizeof(union overlay) == SIZE_OVERLAY);
	C90_CHECK(sizeof(union overlay) >= sizeof(double));
	C90_CHECK(sizeof(union overlay) >= 11);
}

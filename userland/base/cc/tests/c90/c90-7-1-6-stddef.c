/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the common definitions of the header stddef.h.
 *
 * Clauses: 7.1.6.
 *
 * The widths of size_t and ptrdiff_t are those of a pointer: 64 bits on
 * the LP64 targets and 32 bits on the ILP32 targets.  The signedness
 * of wchar_t differs between the targets, so it is not assumed.
 */

#include <stddef.h>
#include <stddef.h>

#include <limits.h>

#include "c90check.h"

/* The offsets of struct located by the target's ABI: i386 aligns double to 4, and m68k aligns every type wider than a byte to 2. */
#if defined(__m68k__)
#define LOCATED_SECOND 2
#define LOCATED_THIRD 6
#define LOCATED_FOURTH 8
#define LOCATED_FIFTH 16
#define LOCATED_SIXTH 20
#elif defined(__i386__)
#define LOCATED_SECOND 4
#define LOCATED_THIRD 8
#define LOCATED_FOURTH 12
#define LOCATED_FIFTH 20
#define LOCATED_SIXTH 24
#else
#define LOCATED_SECOND 4
#define LOCATED_THIRD 8
#define LOCATED_FOURTH 16
#define LOCATED_FIFTH 24
#define LOCATED_SIXTH 28
#endif

/* The width of size_t and ptrdiff_t: that of a pointer and of long, 8 bytes on the LP64 targets and 4 on the ILP32 targets. */
#if ULONG_MAX > 0xffffffffUL
#define POINTER_BYTES 8
#else
#define POINTER_BYTES 4
#endif

/* A structure whose members are located with offsetof. */
struct located {
	char first;
	int second;
	char third;
	double fourth;
	char fifth[3];
	short sixth;
};

/* A buffer whose size is an offsetof expression, which shows that the macro is a constant expression. */
static char buffer[offsetof(struct located, fourth)];

/* A function pointer set to the null pointer constant from the header. */
static int (*function_pointer)(void) = NULL;

/* A data pointer set to the null pointer constant from the header, at file scope. */
static char *data_pointer = NULL;

/* Checks the null pointer constant. */
static void check_null(void);

/* Checks the offsets of the members of a structure. */
static void check_offsetof(void);

/* Checks the types size_t, ptrdiff_t and wchar_t. */
static void check_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_null();
	check_offsetof();
	check_types();

	/* Reports the checks of this program. */
	status = c90_finish("c90-7-1-6-stddef");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the null pointer constant. */
static void
check_null(void)
{
	int object;
	int *pointer;
	char *text;
	void *anything;
	int selected;

	/* Gives the pointers the null pointer constant and an address. */
	object = 1;
	pointer = NULL;
	text = NULL;
	anything = NULL;
	selected = 0;

	/* 7.1.6: NULL is a null pointer constant, so it converts to a null pointer of every pointer type. */
	C90_CHECK(pointer == 0);
	C90_CHECK(text == 0);
	C90_CHECK(anything == 0);
	C90_CHECK(function_pointer == 0);
	C90_CHECK(data_pointer == 0);
	C90_CHECK((void *)pointer == (void *)text);

	/* 7.1.6: it compares equal to a null pointer and unequal to the address of an object. */
	C90_CHECK(pointer == NULL);
	C90_CHECK(NULL == pointer);
	pointer = &object;
	C90_CHECK(pointer != NULL);
	C90_CHECK(NULL != pointer);

	/* 7.1.6: it is false in a condition, and a pointer to an object is true. */
	if (NULL)
		selected = 1;
	C90_CHECK(selected == 0);
	if (pointer != NULL)
		selected = 2;
	C90_CHECK(selected == 2);
	C90_CHECK((!NULL) == 1);
}

/* Checks the offsets of the members of a structure. */
static void
check_offsetof(void)
{
	struct located value;
	char *base;

	/* Takes the addresses of the members of an object, to compare with the offsets. */
	base = (char *)&value;

	/* 7.1.6: the offset of the first member is zero. */
	C90_CHECK(offsetof(struct located, first) == 0);

	/* 7.1.6: the offset of a member is the number of bytes from the start of the structure to the member. */
	C90_CHECK((char *)&value.second - base == (long)offsetof(struct located, second));
	C90_CHECK((char *)&value.third - base == (long)offsetof(struct located, third));
	C90_CHECK((char *)&value.fourth - base == (long)offsetof(struct located, fourth));
	C90_CHECK((char *)&value.fifth - base == (long)offsetof(struct located, fifth));
	C90_CHECK((char *)&value.sixth - base == (long)offsetof(struct located, sixth));

	/* 7.1.6: the offsets increase with the order of the members, and the members do not overlap. */
	C90_CHECK(offsetof(struct located, second) >= offsetof(struct located, first) + sizeof(char));
	C90_CHECK(offsetof(struct located, third) >= offsetof(struct located, second) + sizeof(int));
	C90_CHECK(offsetof(struct located, fourth) >= offsetof(struct located, third) + sizeof(char));
	C90_CHECK(offsetof(struct located, fifth) >= offsetof(struct located, fourth) + sizeof(double));
	C90_CHECK(offsetof(struct located, sixth) >= offsetof(struct located, fifth) + 3);
	C90_CHECK(sizeof(struct located) >= offsetof(struct located, sixth) + sizeof(short));

	/* 7.1.6: the offsets follow the alignment of each member in the target's ABI. */
	C90_CHECK(offsetof(struct located, second) == LOCATED_SECOND);
	C90_CHECK(offsetof(struct located, third) == LOCATED_THIRD);
	C90_CHECK(offsetof(struct located, fourth) == LOCATED_FOURTH);
	C90_CHECK(offsetof(struct located, fifth) == LOCATED_FIFTH);
	C90_CHECK(offsetof(struct located, sixth) == LOCATED_SIXTH);

	/* 7.1.6: the result is a constant expression, here the size of an array, and has type size_t. */
	C90_CHECK(sizeof buffer == LOCATED_FOURTH);
	C90_CHECK(sizeof(offsetof(struct located, second)) == sizeof(size_t));
	C90_CHECK(offsetof(struct located, second) - 5 > 0);
}

/* Checks the types size_t, ptrdiff_t and wchar_t. */
static void
check_types(void)
{
	int array[10];
	ptrdiff_t difference;
	size_t size;
	wchar_t wide;
	wchar_t text[3];

	/* Gives the objects values of the types. */
	difference = &array[9] - &array[2];
	size = sizeof array;
	wide = L'x';
	text[0] = L'a';
	text[1] = L'b';
	text[2] = 0;

	/* 7.1.6: size_t is the unsigned integer type of the result of sizeof. */
	C90_CHECK(sizeof(size_t) == sizeof(sizeof(int)));
	C90_CHECK((size_t)-1 > 0);
	C90_CHECK((size_t)0 - 1 > 0);
	C90_CHECK(size == 10 * sizeof(int));
	C90_CHECK(sizeof(size_t) == POINTER_BYTES);

	/* 7.1.6: ptrdiff_t is the signed integer type of the difference of two pointers. */
	C90_CHECK(sizeof(ptrdiff_t) == sizeof(&array[1] - &array[0]));
	C90_CHECK((ptrdiff_t)-1 < 0);
	C90_CHECK(difference == 7);
	C90_CHECK(&array[2] - &array[9] == -7);
	C90_CHECK(sizeof(ptrdiff_t) == POINTER_BYTES);

	/* 7.1.6: wchar_t is an integer type that holds the value of each wide character, so the character constants fit. */
	C90_CHECK(wide == L'x');
	C90_CHECK(wide == 120);
	C90_CHECK(sizeof(wchar_t) == sizeof(L'a'));
	C90_CHECK(sizeof(wchar_t) >= sizeof(char));
	C90_CHECK(text[1] == L'b');
	C90_CHECK(text[2] == 0);
	C90_CHECK((wchar_t)65 == L'A');
	C90_CHECK(sizeof(wchar_t) == 4);
}

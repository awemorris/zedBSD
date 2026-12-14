/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: flexible array members.
 *
 * Clauses: 6.7.2.1.
 *
 * Values referenced: 6.7.2.1p16 says the size of a structure with a
 * flexible array member is as if the member were omitted, except that it
 * may have more trailing padding, and the offset of the member is not
 * smaller than the size of the structure without it.  The exact sizes and
 * offsets below are the ones of the target's layout (int on 4 bytes, double on
 * 8, or on 4 and 2 on i386 and m68k); the checks of that kind say so.
 */

#include <stddef.h>

#include "c99check.h"

/* Allocates storage that the program frees itself, which is declared here without a header. */
void *malloc(size_t size);

/* Gives back storage that malloc returned. */
void free(void *pointer);

/*
 * Where the array of double of struct wide begins, and the size of the
 * structure, in bytes: after the int, at the next multiple of the alignment of a
 * double.  The default is 8, the alignment of a double on the LP64 targets and
 * ppc32; i386 and m68k align a double to 4 and 2 bytes, so the array follows the
 * 4-byte int at once.
 */
#if defined(__i386__) || defined(__m68k__)
#define WIDE_VALUES_OFFSET 4
#else
#define WIDE_VALUES_OFFSET 8
#endif

/* A structure whose last member is an array of int without a length. */
struct flex {
	int count;
	int data[];
};

/* The structure of the example of the standard, with an array of double. */
struct wide {
	int count;
	double values[];
};

/* A structure whose flexible member has no alignment of its own beyond one byte. */
struct bytes {
	int count;
	char tail[];
};

/* A structure that is the same as struct wide without its flexible member. */
struct without_member {
	int count;
};

/* An element of the flexible array of the structure below. */
struct item {
	int id;
	char tag;
};

/* A structure whose flexible member is an array of structures. */
struct list {
	int count;
	struct item items[];
};

/* A structure with a flexible member that is defined with static storage duration and no elements. */
static struct flex static_flex;

/* Checks the size of the structures and the offset of the flexible member. */
static void check_layout(void);

/* Checks the use of the flexible member with the storage allocated for it. */
static void check_use(void);

/* Checks the examples of the standard, with the sizes that 6.7.2.1 example 20 and 21 use. */
static void check_standard_example(void);

/* Checks the assignment of a structure with a flexible member and the objects without storage for the array. */
static void check_assignment_and_objects(void);

/* Checks that the flexible member can be an array of structures. */
static void check_array_of_structures(void);

/* Returns the sum of the elements of a flexible member that holds the count of elements. */
static int sum_flex(const struct flex *object);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_layout();
	check_use();
	check_standard_example();
	check_assignment_and_objects();
	check_array_of_structures();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-7-2-1-flexible");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the size of the structures and the offset of the flexible member. */
static void
check_layout(void)
{
	/* 6.7.2.1p19: the size is at least that of the structure without the member, and at least the offset of the member. */
	C99_CHECK(sizeof(struct wide) >= sizeof(struct without_member));
	C99_CHECK(sizeof(struct wide) >= offsetof(struct wide, values));
	C99_CHECK(sizeof(struct flex) >= offsetof(struct flex, data));
	C99_CHECK(sizeof(struct bytes) >= offsetof(struct bytes, tail));
	C99_CHECK(sizeof(struct list) >= offsetof(struct list, items));

	/* 6.7.2.1p16: the member does not overlap the members before it. */
	C99_CHECK(offsetof(struct flex, data) >= sizeof(int));
	C99_CHECK(offsetof(struct wide, values) >= sizeof(int));
	C99_CHECK(offsetof(struct bytes, tail) >= sizeof(int));

	/* Implementation: the member begins at the next multiple of its alignment, and the size of the structure includes no more. */
	C99_CHECK(offsetof(struct flex, data) == 4);
	C99_CHECK(sizeof(struct flex) == 4);
	C99_CHECK(offsetof(struct wide, values) == WIDE_VALUES_OFFSET);
	C99_CHECK(sizeof(struct wide) == WIDE_VALUES_OFFSET);
	C99_CHECK(offsetof(struct bytes, tail) == 4);
	C99_CHECK(sizeof(struct bytes) == 4);
}

/* Checks the use of the flexible member with the storage allocated for it. */
static void
check_use(void)
{
	struct flex *object;
	struct bytes *text;
	int i;
	int expected;
	int bad;

	/* 6.7.2.1p17: the storage for the member is allocated together with the structure, after its size. */
	object = malloc(sizeof(struct flex) + 5 * sizeof(int));
	C99_CHECK(object != 0);
	if (object == 0)
		return;
	object->count = 5;
	for (i = 0; i < object->count; i++)
		object->data[i] = i * 3;

	/* 6.7.2.1p16: the elements are read back, and the member behaves as an array of the length that fits. */
	bad = 0;
	for (i = 0; i < object->count; i++) {
		expected = i * 3;
		if (object->data[i] != expected)
			bad++;
	}
	C99_CHECK(bad == 0);
	C99_CHECK(object->data[4] == 12);
	C99_CHECK(sum_flex(object) == 0 + 3 + 6 + 9 + 12);

	/* 6.7.2.1p16: the offset of the array remains the offset of the flexible member. */
	C99_CHECK((char *)object->data == (char *)object + offsetof(struct flex, data));
	C99_CHECK(&object->data[2] == object->data + 2);

	/* Implementation: the member begins where the structure ends. */
	C99_CHECK(object->data == (int *)(object + 1));
	free(object);

	/* 6.7.2.1p16: an array of char as the flexible member can hold a string that is as long as the storage. */
	text = malloc(sizeof(struct bytes) + 6);
	C99_CHECK(text != 0);
	if (text == 0)
		return;
	text->count = 5;
	text->tail[0] = 'h';
	text->tail[1] = 'e';
	text->tail[2] = 'l';
	text->tail[3] = 'l';
	text->tail[4] = 'o';
	text->tail[5] = '\0';
	C99_CHECK(text->tail[0] == 'h');
	C99_CHECK(text->tail[4] == 'o');
	C99_CHECK(text->tail[5] == '\0');
	free(text);
}

/* Checks the examples of the standard, with the sizes that 6.7.2.1 example 20 and 21 use. */
static void
check_standard_example(void)
{
	struct wide *large;
	struct wide *small;
	struct wide *tiny;
	double *element;
	double sum;
	int i;

	/* 6.7.2.1p20: with 64 bytes after the structure, the member behaves as an array of eight doubles. */
	large = malloc(sizeof(struct wide) + 64);
	C99_CHECK(large != 0);
	if (large == 0)
		return;
	large->count = 8;
	for (i = 0; i < 8; i++)
		large->values[i] = i + 0.5;
	sum = 0.0;
	for (i = 0; i < 8; i++)
		sum += large->values[i];
	C99_CHECK(sum == 32.0);
	C99_CHECK(large->values[7] == 7.5);
	C99_CHECK(large->count == 8);

	/* 6.7.2.1p20: with 46 bytes after the structure, the member behaves as an array of five doubles. */
	small = malloc(sizeof(struct wide) + 46);
	C99_CHECK(small != 0);
	if (small == 0) {
		free(large);
		return;
	}
	small->count = 5;
	for (i = 0; i < 5; i++)
		small->values[i] = i * 2.0;
	sum = 0.0;
	for (i = 0; i < 5; i++)
		sum += small->values[i];
	C99_CHECK(sum == 20.0);
	C99_CHECK(small->values[4] == 8.0);

	/* 6.7.2.1p17: the member before the flexible array member is a separate object that the stores to the elements do not change. */
	C99_CHECK(small->count == 5);

	/* 6.7.2.1p21: with 10 bytes after the structure, the member behaves as an array of one double, which can be stored to. */
	tiny = malloc(sizeof(struct wide) + 10);
	C99_CHECK(tiny != 0);
	if (tiny == 0) {
		free(large);
		free(small);
		return;
	}
	element = &(tiny->values[0]);
	*element = 42;
	C99_CHECK(tiny->values[0] == 42.0);

	/* Gives the storage back. */
	free(large);
	free(small);
	free(tiny);
}

/* Checks the assignment of a structure with a flexible member and the objects without storage for the array. */
static void
check_assignment_and_objects(void)
{
	struct flex t1 = { 0 };
	struct wide *first;
	struct wide *second;
	int element_is_copied;

	/* 6.7.2.1p18: an object with no storage for the array can be initialized with a list for the other members. */
	C99_CHECK(t1.count == 0);

	/* 6.7.2.1p18: the other members of such an object can be assigned to. */
	t1.count = 4;
	C99_CHECK(t1.count == 4);

	/* 6.7.8p10: an object of static storage duration that has no initializer is zero, including the count. */
	C99_CHECK(static_flex.count == 0);

	/* 6.7.2.1p22: the assignment of the whole structure copies only the member n. */
	first = malloc(sizeof(struct wide) + 16);
	second = malloc(sizeof(struct wide) + 16);
	C99_CHECK(first != 0);
	C99_CHECK(second != 0);
	if (first == 0 || second == 0) {
		free(first);
		free(second);
		return;
	}
	first->count = 1;
	first->values[0] = 1.5;
	second->count = 2;
	second->values[0] = 2.5;
	*first = *second;
	C99_CHECK(first->count == 2);
	C99_CHECK(second->count == 2);

	/* 6.7.2.1p22: an element within the first size bytes of the structure might be copied, and any other element is untouched. */
	element_is_copied = offsetof(struct wide, values) < sizeof(struct wide);
	if (element_is_copied == 0) {
		C99_CHECK(first->values[0] == 1.5);
		C99_CHECK(second->values[0] == 2.5);
	}

	/* Gives the storage back. */
	free(first);
	free(second);
}

/* Checks that the flexible member can be an array of structures. */
static void
check_array_of_structures(void)
{
	struct list *list;
	int i;

	/* 6.7.2.1p16: the element type of the flexible member may be a structure. */
	list = malloc(sizeof(struct list) + 3 * sizeof(struct item));
	C99_CHECK(list != 0);
	if (list == 0)
		return;
	list->count = 3;
	for (i = 0; i < 3; i++) {
		list->items[i].id = 100 + i;
		list->items[i].tag = (char)('a' + i);
	}
	C99_CHECK(list->count == 3);
	C99_CHECK(list->items[0].id == 100);
	C99_CHECK(list->items[2].id == 102);
	C99_CHECK(list->items[1].tag == 'b');
	C99_CHECK(list->items[2].tag == 'c');
	C99_CHECK((char *)&list->items[1] - (char *)&list->items[0] == (long)sizeof(struct item));
	free(list);
}

/* Returns the sum of the elements of a flexible member that holds the count of elements. */
static int
sum_flex(
	const struct flex *object)
{
	int sum;
	int i;

	/* Adds up the elements the count names. */
	sum = 0;
	for (i = 0; i < object->count; i++)
		sum += object->data[i];

	/* Hands over the sum. */
	return sum;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: restrict.
 *
 * Clauses: 6.7.3.
 *
 * The qualifier restrict only promises that the objects reached through
 * the pointer are not reached any other way while the pointer is in use;
 * it changes no value.  Every call below passes objects that do not
 * overlap, as the promise requires, and the checks look at the values and
 * at the types that the declarations have.
 */

#include "c99check.h"

/*
 * A structure with a pointer member that is restrict-qualified.
 *
 * The qualifier on a member is part of the type of the member and nothing
 * else.
 */
struct buffer_view {
	int *restrict data;
	const int *restrict limit;
};

/* A type name for a restrict-qualified pointer to int. */
typedef int *restrict restricted_pointer;

/* A restrict-qualified pointer with static storage duration, left null. */
static int *restrict file_pointer;

/* An object that the restrict-qualified file pointer can point to. */
static int file_target = 11;

/* Checks the functions that take restrict-qualified pointers to separate objects. */
static void check_parameters(void);

/* Checks the declarations that hold a restrict-qualified pointer: locals, members and typedef names. */
static void check_objects(void);

/* Checks the types: the qualifier is on the pointer, it combines with const, and conversions drop and gain it. */
static void check_types(void);

/* Copies count ints from source to destination, as the example of 6.7.3.1 does. */
static void copy_ints(int count, int *restrict destination, const int *restrict source);

/* Adds two arrays element by element into a third one. */
static void add_arrays(int count, int *restrict result, const int *restrict left, const int *restrict right);

/* Returns the sum of an array whose parameter is written with the qualifier inside the brackets. */
static int sum_bracket(int count, const int values[restrict]);

/* Returns the sum of an array whose parameter has both the qualifier and a size in the brackets. */
static int sum_bracket_sized(const int values[restrict 3]);

/* Copies one int through restrict-qualified pointers to pointers. */
static void copy_through_pointers(int *restrict *restrict destination, int *restrict *restrict source);

/* Returns how many elements lie between the two pointers of a view. */
static int view_span(const struct buffer_view *view);

/* A function with unqualified parameters, whose address is also taken with qualified ones. */
static int plain_sum(const int *first, const int *second);

/* A function whose parameters are qualified, which is compatible with the plain function type. */
static int restricted_sum(const int *restrict first, const int *restrict second);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_parameters();
	check_objects();
	check_types();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-7-3-restrict");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the functions that take restrict-qualified pointers to separate objects. */
static void
check_parameters(void)
{
	int source[5];
	int destination[5];
	int left[3];
	int right[3];
	int result[3];
	int i;

	/* Gives the arrays known contents. */
	for (i = 0; i < 5; i++) {
		source[i] = 10 + i;
		destination[i] = 0;
	}
	for (i = 0; i < 3; i++) {
		left[i] = i + 1;
		right[i] = (i + 1) * 100;
		result[i] = 0;
	}

	/* 6.7.3.1 example: a function whose pointer parameters are restricted works as an ordinary copy when the objects are separate. */
	copy_ints(5, destination, source);
	C99_CHECK(destination[0] == 10);
	C99_CHECK(destination[4] == 14);

	/* 6.7.3p4: a pointer that is restrict-qualified can name the elements of one array while another names a different array. */
	add_arrays(3, result, left, right);
	C99_CHECK(result[0] == 101);
	C99_CHECK(result[1] == 202);
	C99_CHECK(result[2] == 303);

	/* 6.7.3.1: the qualifier is also allowed on a pointer that names the same object more than once, when it is only read. */
	add_arrays(3, result, left, left);
	C99_CHECK(result[0] == 2);
	C99_CHECK(result[1] == 4);
	C99_CHECK(result[2] == 6);

	/* 6.7.5.3p7 and 6.7.3: the qualifier inside the brackets of a parameter qualifies the pointer. */
	C99_CHECK(sum_bracket(5, source) == 10 + 11 + 12 + 13 + 14);
	C99_CHECK(sum_bracket_sized(left) == 6);
}

/* Checks the declarations that hold a restrict-qualified pointer: locals, members and typedef names. */
static void
check_objects(void)
{
	int values[4];
	int *restrict local;
	int *restrict const fixed = values;
	int *const restrict fixed_other_order = values + 1;
	restricted_pointer by_typedef;
	struct buffer_view view;
	int first;
	int second;
	int *pointer_one;
	int *pointer_two;

	/* Gives the objects known contents. */
	values[0] = 1;
	values[1] = 2;
	values[2] = 3;
	values[3] = 4;
	first = 5;
	second = 6;
	pointer_one = &first;
	pointer_two = &second;

	/* 6.7.3p2: the qualifier is allowed on a pointer object in a block, and the object it names is reached only through it while it is modified. */
	local = values;
	local[2] = 30;
	C99_CHECK(local[2] == 30);
	C99_CHECK(*local == 1);

	/* 6.7.3p4: the qualifier and const may be written in either order after the star, and the pointers are set by their initializers. */
	C99_CHECK(fixed[0] == 1);
	C99_CHECK(fixed_other_order[0] == 2);

	/* 6.7.3 and 6.7.7: a typedef name keeps the qualifier on the pointer. */
	by_typedef = values + 3;
	C99_CHECK(*by_typedef == 4);
	*by_typedef = 40;
	C99_CHECK(*by_typedef == 40);

	/* 6.7.3p2 and 6.7.2.1: a member of a structure may be restrict-qualified. */
	view.data = values;
	view.limit = values + 4;
	C99_CHECK(view_span(&view) == 4);
	C99_CHECK(view.data[0] == 1);

	/* 6.7.3: a pointer with static storage duration may be restrict-qualified, and it is null before it is set. */
	C99_CHECK(file_pointer == 0);
	file_pointer = &file_target;
	C99_CHECK(*file_pointer == 11);

	/* 6.7.3.1: a pointer to a pointer may be qualified at both levels. */
	copy_through_pointers(&pointer_one, &pointer_two);
	C99_CHECK(pointer_one == &second);
	C99_CHECK(*pointer_one == 6);
}

/* Checks the types: the qualifier is on the pointer, it combines with const, and conversions drop and gain it. */
static void
check_types(void)
{
	int value;
	int *restrict qualified;
	int *plain;
	const int *restrict const_qualified;
	int (*plain_function)(const int *, const int *);
	int (*restricted_function)(const int *restrict, const int *restrict);

	/* Gives the objects known contents. */
	value = 7;

	/* 6.7.3p4: the qualifier does not change the size of the pointer. */
	C99_CHECK(sizeof(int *restrict) == sizeof(int *));
	C99_CHECK(sizeof(const int *restrict) == sizeof(const int *));

	/* 6.5.16.1: a restrict-qualified pointer can be assigned to an unqualified one, and an unqualified one to a restrict-qualified one. */
	qualified = &value;
	plain = qualified;
	C99_CHECK(plain == &value);
	qualified = plain;
	C99_CHECK(*qualified == 7);

	/* 6.7.3p4: the qualifier is on the pointer and const on the pointed-to type, so both can be present. */
	const_qualified = &value;
	C99_CHECK(*const_qualified == 7);

	/* 6.7.5.3p15: the qualifiers of the parameters are not part of the type of the function, so the pointers convert. */
	plain_function = restricted_sum;
	restricted_function = plain_sum;
	C99_CHECK(plain_function(&value, &value) == 14);
	C99_CHECK(restricted_function(&value, &value) == 14);
}

/* Copies count ints from source to destination, as the example of 6.7.3.1 does. */
static void
copy_ints(
	int count,
	int *restrict destination,
	const int *restrict source)
{
	/* Copies the elements in order. */
	while (count-- > 0)
		*destination++ = *source++;
}

/* Adds two arrays element by element into a third one. */
static void
add_arrays(
	int count,
	int *restrict result,
	const int *restrict left,
	const int *restrict right)
{
	int i;

	/* Adds the elements pairwise. */
	for (i = 0; i < count; i++)
		result[i] = left[i] + right[i];
}

/* Returns the sum of an array whose parameter is written with the qualifier inside the brackets. */
static int
sum_bracket(
	int count,
	const int values[restrict])
{
	int sum;
	int i;

	/* Adds up every element. */
	sum = 0;
	for (i = 0; i < count; i++)
		sum += values[i];

	/* Hands over the sum. */
	return sum;
}

/* Returns the sum of an array whose parameter has both the qualifier and a size in the brackets. */
static int
sum_bracket_sized(
	const int values[restrict 3])
{
	/* Adds the three elements that the size names. */
	return values[0] + values[1] + values[2];
}

/* Copies one int through restrict-qualified pointers to pointers. */
static void
copy_through_pointers(
	int *restrict *restrict destination,
	int *restrict *restrict source)
{
	/* Makes the destination pointer name what the source pointer names. */
	*destination = *source;
}

/* Returns how many elements lie between the two pointers of a view. */
static int
view_span(
	const struct buffer_view *view)
{
	/* The distance between the pointers is the count of elements. */
	return (int)(view->limit - view->data);
}

/* A function with unqualified parameters, whose address is also taken with qualified ones. */
static int
plain_sum(
	const int *first,
	const int *second)
{
	/* Adds the two values. */
	return *first + *second;
}

/* A function whose parameters are qualified, which is compatible with the plain function type. */
static int
restricted_sum(
	const int *restrict first,
	const int *restrict second)
{
	/* Adds the two values. */
	return *first + *second;
}

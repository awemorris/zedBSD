/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: type inference with the auto storage-class specifier.
 *
 * Clauses: 6.7.10, 6.2.1, 6.7.2.
 *
 * The inferred type of an object is the type of the initializer after the
 * lvalue, array-to-pointer and function-to-pointer conversions, so each check
 * compares the inferred type with the type the standard derives by hand.
 */

#include <stddef.h>
#include "c23check.h"

/* EXAMPLE 1: a file-scope object whose type is inferred as double. */
static auto a = 3.5;

/* EXAMPLE 1: a file-scope pointer whose type is inferred as pointer to double. */
auto p = &a;

/* EXAMPLE 3: an array of three doubles. */
double A[3] = { 0 };

/* EXAMPLE 3: the type of A after array-to-pointer conversion is a pointer to double. */
auto pA = A;

/* EXAMPLE 3: the type of &A is a pointer to an array of three doubles. */
auto qA = &A;

/* A function whose address is the initializer of an inferred object. */
static int square(int value);

/* A structure used as the type of an inferred object. */
struct point {
	int x;
	int y;
};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks EXAMPLE 1 and EXAMPLE 3. */
static void check_file_scope(void);

/* Checks EXAMPLE 2: the scope of the identifier starts after the initializer. */
static void check_scope(void);

/* Checks the type of the object for each kind of initializer. */
static void check_inferred_types(void);

/* Checks the qualifiers and the conversions of the initializer. */
static void check_qualifiers(void);

/* Checks EXAMPLE 6: the controlling expression of a for loop and the other contexts. */
static void check_contexts(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_file_scope();
	check_scope();
	check_inferred_types();
	check_qualifiers();
	check_contexts();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-10-auto");

	/* Ends with the status of the checks. */
	return status;
}

/* A function whose address is the initializer of an inferred object. */
static int
square(int value)
{
	/* The square of the argument. */
	return value * value;
}

/* Checks EXAMPLE 1 and EXAMPLE 3. */
static void
check_file_scope(void)
{
	/* 6.7.10 EXAMPLE 1: the object a is a double and has the value 3.5. */
	C23_CHECK(a == 3.5);
	C23_CHECK(_Generic(a, double: 1, default: 0) == 1);
	C23_CHECK(sizeof(a) == sizeof(double));

	/* 6.7.10 EXAMPLE 1: the object p is a double *, and holds the address of a. */
	C23_CHECK(p == &a);
	C23_CHECK(_Generic(p, double *: 1, default: 0) == 1);
	C23_CHECK(*p == 3.5);

	/* 6.7.10 EXAMPLE 3: pA is a pointer to double, which is the type of A after array-to-pointer conversion. */
	C23_CHECK(_Generic(pA, double *: 1, default: 0) == 1);
	C23_CHECK(pA == &A[0]);

	/* 6.7.10 EXAMPLE 3: qA is a pointer to an array of three doubles. */
	C23_CHECK(_Generic(qA, double (*)[3]: 1, default: 0) == 1);
	C23_CHECK(sizeof(*qA) == 3 * sizeof(double));
	C23_CHECK((*qA)[0] == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks EXAMPLE 2: the scope of the identifier starts after the initializer. */
static void
check_scope(void)
{
	double outer_a;
	double outer_b;

	/* 6.7.10 EXAMPLE 2: the outer objects. */
	outer_a = 7;
	outer_b = 9;
	C23_CHECK(outer_a == 7);
	C23_CHECK(outer_b == 9);

	/* 6.7.10 EXAMPLE 2: in the inner block, b is made with the a of the outer scope: 7 * 7 = 49. */
	{
		auto b = outer_a * outer_a;
		auto outer_a = b;

		C23_CHECK(b == 49);
		C23_CHECK(outer_a == 49);
		C23_CHECK(_Generic(b, double: 1, default: 0) == 1);
	}

	/* 6.7.10 EXAMPLE 2: after the inner block the a of the outer scope is visible again with its value. */
	C23_CHECK(outer_a == 7);
	C23_CHECK(outer_b == 9);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the type of the object for each kind of initializer. */
static void
check_inferred_types(void)
{
	auto integer = 3;
	auto unsigned_value = 3u;
	auto long_value = 3L;
	auto long_long_value = 3LL;
	auto unsigned_long_value = 3UL;
	auto single = 1.5f;
	auto real = 1.5;
	auto long_real = 1.5L;
	auto character = 'x';
	auto text = "abc";
	auto flag = true;
	auto null_value = nullptr;
	auto function_pointer = square;
	auto size = sizeof(int);
	auto record = (struct point){ 3, 4 };
	auto sum = 1 + 2L;
	auto result = 1 ? 2 : 3.0;
	auto bit_value = 5wb;
	auto promoted = (short)1 + (short)1;

	/* 6.7.10p2: the type is the type of the initializer, so a constant of a suffix keeps its type. */
	C23_CHECK(_Generic(integer, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(unsigned_value, unsigned int: 1, default: 0) == 1);
	C23_CHECK(_Generic(long_value, long: 1, default: 0) == 1);
	C23_CHECK(_Generic(long_long_value, long long: 1, default: 0) == 1);
	C23_CHECK(_Generic(unsigned_long_value, unsigned long: 1, default: 0) == 1);
	C23_CHECK(_Generic(single, float: 1, default: 0) == 1);
	C23_CHECK(_Generic(real, double: 1, default: 0) == 1);
	C23_CHECK(_Generic(long_real, long double: 1, default: 0) == 1);

	/* 6.4.4.5p11: a character constant has the type int, so the object is an int. */
	C23_CHECK(_Generic(character, int: 1, default: 0) == 1);
	C23_CHECK(character == 'x');

	/* 6.3.2.1p3: the string literal is converted to a pointer to char, so the object is a pointer. */
	C23_CHECK(_Generic(text, char *: 1, default: 0) == 1);
	C23_CHECK(sizeof(text) == sizeof(char *));
	C23_CHECK(text[1] == 'b');

	/* 6.4.4.6p3: true is a constant of type bool, and nullptr has the type nullptr_t. */
	C23_CHECK(_Generic(flag, bool: 1, default: 0) == 1);
	C23_CHECK(_Generic(null_value, nullptr_t: 1, default: 0) == 1);
	C23_CHECK(null_value == nullptr);

	/* 6.3.2.1p4: a function designator is converted to a pointer to the function. */
	C23_CHECK(_Generic(function_pointer, int (*)(int): 1, default: 0) == 1);
	C23_CHECK(function_pointer(6) == 36);

	/* 6.5.4.4p5: the value of sizeof has the type size_t. */
	C23_CHECK(_Generic(size, size_t: 1, default: 0) == 1);
	C23_CHECK(size == sizeof(int));

	/* 6.5.3.6: a compound literal of a structure type gives an object of that structure type. */
	C23_CHECK(_Generic(record, struct point: 1, default: 0) == 1);
	C23_CHECK(record.x == 3);
	C23_CHECK(record.y == 4);

	/* 6.3.1.8: the inferred type of an arithmetic expression is the type after the usual arithmetic conversions. */
	C23_CHECK(_Generic(sum, long: 1, default: 0) == 1);
	C23_CHECK(sum == 3);
	C23_CHECK(_Generic(result, double: 1, default: 0) == 1);
	C23_CHECK(_Generic(promoted, int: 1, default: 0) == 1);

	/* 6.4.4.2p6: the suffix wb gives a bit-precise integer type, which the object has. */
	C23_CHECK(_Generic(bit_value, _BitInt(4): 1, default: 0) == 1);
	C23_CHECK(bit_value == 5);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the qualifiers and the conversions of the initializer. */
static void
check_qualifiers(void)
{
	const int constant_value = 5;
	volatile int volatile_value = 6;
	int array[4] = { 1, 2, 3, 4 };
	const char *const pointer_to_constant = "xyz";
	auto copy = constant_value;
	auto volatile_copy = volatile_value;
	auto array_pointer = array;
	const auto qualified = 8;
	auto (parenthesized) = 9;
	auto pointer_copy = pointer_to_constant;
	static auto static_value = 10;
	register auto register_value = 11;

	/* 6.7.10p2: the lvalue conversion drops the qualifiers of the initializer, so the copy can be assigned. */
	C23_CHECK(_Generic(&copy, int *: 1, default: 0) == 1);
	copy = 6;
	C23_CHECK(copy == 6);
	C23_CHECK(_Generic(&volatile_copy, int *: 1, default: 0) == 1);

	/* 6.7.10p2: the qualifier of the pointed-to type stays, and the qualifier of the pointer itself is dropped. */
	C23_CHECK(_Generic(&pointer_copy, const char **: 1, default: 0) == 1);
	pointer_copy = "other";
	C23_CHECK(pointer_copy[0] == 'o');

	/* 6.7.10p2: an array is converted to a pointer to its first element. */
	C23_CHECK(_Generic(array_pointer, int *: 1, default: 0) == 1);
	C23_CHECK(array_pointer == &array[0]);
	C23_CHECK(array_pointer[2] == 3);

	/* 6.7.10p2: the type is additionally qualified by the qualifiers of the declaration specifiers. */
	C23_CHECK(_Generic(&qualified, const int *: 1, default: 0) == 1);
	C23_CHECK(qualified == 8);

	/* 6.7.10p2: the direct declarator may be an identifier in balanced parentheses. */
	C23_CHECK(parenthesized == 9);
	C23_CHECK(_Generic(parenthesized, int: 1, default: 0) == 1);

	/* 6.7.2p2: auto may appear with the other storage-class specifiers when the type is inferred. */
	C23_CHECK(static_value == 10);
	static_value++;
	C23_CHECK(static_value == 11);
	C23_CHECK(register_value == 11);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks EXAMPLE 6: the controlling expression of a for loop and the other contexts. */
static void
check_contexts(void)
{
	unsigned long limit;
	unsigned long count;
	int total;
	auto start = 3U;

	/* 6.7.10 EXAMPLE 6: the type of the loop object follows the type of the initializer, even with an unsigned limit. */
	limit = 6;
	count = 0;
	for (auto i = limit; i < 2 * limit; ++i) {
		count++;
		C23_CHECK(_Generic(i, unsigned long: 1, default: 0) == 1);
	}
	C23_CHECK(count == 6);

	/* 6.7.10 EXAMPLE 6: the loop object takes the type of its initializer for a smaller type. */
	total = 0;
	for (auto j = start; j < 6; j++) {
		total += (int)j;
		C23_CHECK(_Generic(j, unsigned int: 1, default: 0) == 1);
	}
	C23_CHECK(total == 12);

	/* 6.7.10p2: a declaration in a for loop is valid because the initializer syntax is valid there. */
	total = 0;
	for (auto k = 0; k < 4; k++) {
		total += k;
	}
	C23_CHECK(total == 6);

	/* Records that this group of checks ran. */
	groups_run++;
}

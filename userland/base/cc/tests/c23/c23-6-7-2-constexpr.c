/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the constexpr storage-class specifier.
 *
 * Clauses: 6.7.2, 6.6, 6.7.1.
 *
 * The program follows the examples of 6.7.2 and the notes after them, and
 * checks the implicit const qualification and the address of a block-scope
 * constexpr object.
 */

#include <limits.h>
#include <uchar.h>
#include "c23check.h"

/* The structure of EXAMPLE 1. */
struct s {
	void *p;
};

/* EXAMPLE 1: a structure constant with a null pointer member. */
constexpr struct s A = { nullptr };

/* EXAMPLE 1: the member-wise initialization of B with A is valid. */
constexpr struct s B = A;

/* EXAMPLE 2: a default initialization with a null pointer. */
constexpr int *p = {};

/* EXAMPLE 4: the value of K is used in constant expressions. */
constexpr int K = 47;

/* EXAMPLE 4: an enumeration constant made of K. */
enum {
	A_ENUM = K,
};

/* EXAMPLE 4: a constexpr initialization with a constexpr value. */
constexpr int L = K;

/* EXAMPLE 4: a static initialization with an expression of K. */
static int b = K + 1;

/* EXAMPLE 4: an array whose size is K is not a variable length array. */
int array[K];

/* NOTE 2: a value that is exactly representable. */
constexpr unsigned int uint_max = -1U;

/* NOTE 2: an explicit conversion makes the initial value exactly representable. */
constexpr double onethirdtrunc = (double)(1.0 / 3.0);

/* NOTE 3: a string literal initializer of an array of char8_t. */
constexpr char8_t u8string[] = { u8"\xFF", };

/* A constexpr array of constants. */
constexpr int table[3] = { 11, 22, 33 };

/* A structure with an array member to show that every member is constant. */
struct record {
	int number;
	int numbers[2];
};

/* A constexpr structure constant with members. */
constexpr struct record the_record = { 7, { 8, 9 } };

/* The addresses of the constexpr objects of the two levels of the recursion. */
static const int *recursion_addresses[2];

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Records the address of the constexpr object of each level of a recursion, and compares the inner with the outer. */
static void recursive_address(int depth);

/* Checks EXAMPLE 1 and EXAMPLE 2: the pointers and the structures. */
static void check_pointer_examples(void);

/* Checks EXAMPLE 4: the constants in constant expressions. */
static void check_constant_uses(void);

/* Checks that the object is const and that its value is fixed. */
static void check_implicit_const(void);

/* Checks the notes: the exact conversions and the string literal initializers. */
static void check_conversion_notes(void);

/* Checks the constexpr object at block scope and its address. */
static void check_block_scope(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_pointer_examples();
	check_constant_uses();
	check_implicit_const();
	check_conversion_notes();
	check_block_scope();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-2-constexpr");

	/* Ends with the status of the checks. */
	return status;
}

/* Records the address of the constexpr object of each level of a recursion, and compares the inner with the outer. */
static void
recursive_address(int depth)
{
	constexpr int local = 5;

	/* Keeps the address of this level, which is alive until the call returns. */
	recursion_addresses[depth] = &local;

	/* Goes one level deeper, where the object of the outer level is still alive. */
	if (depth > 0) {
		recursive_address(depth - 1);
		return;
	}

	/* 6.7.2 NOTE 1: each instance of the object has a unique address. */
	C23_CHECK(recursion_addresses[1] != recursion_addresses[0]);
	C23_CHECK(recursion_addresses[0] == &local);
}

/* Checks EXAMPLE 1 and EXAMPLE 2: the pointers and the structures. */
static void
check_pointer_examples(void)
{
	/* 6.7.2 EXAMPLE 1: A.p is a null pointer, and B is initialized member by member from A. */
	C23_CHECK(A.p == nullptr);
	C23_CHECK(B.p == nullptr);
	C23_CHECK(B.p == A.p);

	/* 6.7.2 EXAMPLE 2: a default initialization with {} gives a null pointer. */
	C23_CHECK(p == nullptr);
	C23_CHECK(p == 0);

	/* 6.7.2p5: a structure constant is a constant of structure type with the value it was given. */
	C23_CHECK(the_record.number == 7);
	C23_CHECK(the_record.numbers[0] == 8);
	C23_CHECK(the_record.numbers[1] == 9);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks EXAMPLE 4: the constants in constant expressions. */
static void
check_constant_uses(void)
{
	int i;

	/* 6.7.2 EXAMPLE 4: a constexpr name is valid as the value of an enumeration constant. */
	C23_CHECK(A_ENUM == 47);

	/* 6.7.2 EXAMPLE 4: a constexpr initialization with a constexpr name. */
	C23_CHECK(L == 47);

	/* 6.7.2 EXAMPLE 4: a static initialization uses the value of the constant. */
	C23_CHECK(b == 48);

	/* 6.7.2 EXAMPLE 4: the array whose size is K is not a variable length array, so its size is a constant. */
	C23_CHECK(sizeof(array) == 47 * sizeof(int));
	for (i = 0; i < K; i++) {
		array[i] = i;
	}
	C23_CHECK(array[46] == 46);

	/* 6.6p8: the constant is valid in an integer constant expression. */
	static_assert(K == 47);
	static_assert(K + L == 94);
	static_assert(the_record.number == 7);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the object is const and that its value is fixed. */
static void
check_implicit_const(void)
{
	/* 6.7.2p16: a const qualification is implicitly added to the type of the object. */
	C23_CHECK(_Generic(&K, const int *: 1, default: 0) == 1);
	C23_CHECK(_Generic(&table[0], const int *: 1, default: 0) == 1);
	C23_CHECK(_Generic(&the_record.number, const int *: 1, default: 0) == 1);
	C23_CHECK(_Generic(&A, const struct s *: 1, default: 0) == 1);

	/* 6.7.2p16: the value of the object is fixed at translation time, and the elements are read as they were set. */
	C23_CHECK(table[0] == 11);
	C23_CHECK(table[1] == 22);
	C23_CHECK(table[2] == 33);

	/* 6.7.2p16: the type of the expression that names the object, after the lvalue conversion, is unqualified. */
	C23_CHECK(_Generic(K, int: 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the notes: the exact conversions and the string literal initializers. */
static void
check_conversion_notes(void)
{
	/* 6.7.2 NOTE 2: -1U is exactly representable in unsigned int, and its value is the maximum. */
	C23_CHECK(uint_max == UINT_MAX);

	/* 6.7.2 NOTE 2: the explicit conversion gives the value of the quotient as a double. */
	C23_CHECK(onethirdtrunc == (double)(1.0 / 3.0));
	C23_CHECK(onethirdtrunc > 0.333 && onethirdtrunc < 0.334);

	/* 6.7.2 NOTE 3: the hexadecimal escape sequence in a UTF-8 string literal gives the value 255. */
	C23_CHECK(sizeof(u8string) == 2);
	C23_CHECK(u8string[0] == 255);
	C23_CHECK(u8string[1] == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the constexpr object at block scope and its address. */
static void
check_block_scope(void)
{
	constexpr int local = 12;
	constexpr static int static_local = 13;
	static constexpr int other_static = 14;
	constexpr register int register_local = 15;
	constexpr struct record local_record = { 1, { 2, 3 } };
	const int *first;

	/* 6.7.2 NOTE 1: an object in block scope without static has automatic storage and an address of its own. */
	first = &local;
	C23_CHECK(first == &local);
	C23_CHECK(*first == 12);

	/* 6.7.2p2: constexpr may appear with static, in either order. */
	C23_CHECK(static_local == 13);
	C23_CHECK(other_static == 14);
	C23_CHECK(&static_local != &other_static);

	/* 6.7.2p2: constexpr may appear with register. */
	C23_CHECK(register_local == 15);

	/* 6.7.2 NOTE 1: each instance of the object has a unique address, so two calls of a recursion differ. */
	recursive_address(1);
	C23_CHECK(recursion_addresses[1] != nullptr);

	/* 6.7.2p14: the properties of the storage-class specifier apply to the members of an aggregate. */
	C23_CHECK(local_record.number == 1);
	C23_CHECK(local_record.numbers[1] == 3);
	static_assert(local == 12);
	static_assert(local_record.number == 1);

	/* 6.7.2 NOTE 1: an object in file scope has static storage and internal linkage, so its address is the same each time. */
	C23_CHECK(&K == &K);

	/* Records that this group of checks ran. */
	groups_run++;
}

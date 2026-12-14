/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Alignas, _Alignof and <stdalign.h>.
 *
 * Clauses: 6.7.5, 6.5.3.4, 6.2.8, 7.15, 7.19.
 *
 * The alignment of a basic type is implementation-defined (6.2.8p1), so a check
 * of such a value takes the value of the target the program is built for: the
 * LP64 targets (x86_64, arm64 and riscv64) are the default, and i386, ppc32,
 * ppc64 and m68k have a block of their own below; the checks that follow from
 * the wording of the standard hold on every implementation and say so.
 */

#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>

#include "c17check.h"

/* An enumeration constant used as the alignment of an object, to show the specifier takes a constant expression. */
enum alignment_values {
	ALIGNMENT_EIGHT = 8
};

/*
 * The macros of the header stdalign.h that a conditional directive can use.
 *
 * Values referenced: [C17] 7.15p3 (the macros __alignas_is_defined and
 * __alignof_is_defined are suitable for use in #if and expand to 1).
 */
#if defined(__alignas_is_defined) && defined(__alignof_is_defined) && __alignas_is_defined == 1 && __alignof_is_defined == 1
#define STDALIGN_MACROS_USABLE 1
#else
#define STDALIGN_MACROS_USABLE 0
#endif

/*
 * The alignment, in bytes, of each basic type that differs between the targets.
 *
 * The default is the LP64 data model.  i386 aligns a double, a long double and
 * a long long to 4 bytes, ppc32 and ppc64 use the size of a double and of a
 * long double (binary64 here), ppc32 has a 4-byte long and pointer, and m68k
 * aligns every type wider than a byte to 2 bytes at most.
 */
#if defined(__i386__)
#define ALIGN_INT 4
#define ALIGN_LONG 4
#define ALIGN_LONG_LONG 4
#define ALIGN_FLOAT 4
#define ALIGN_DOUBLE 4
#define ALIGN_LONG_DOUBLE 4
#define ALIGN_POINTER 4
#elif defined(__powerpc64__)
#define ALIGN_INT 4
#define ALIGN_LONG 8
#define ALIGN_LONG_LONG 8
#define ALIGN_FLOAT 4
#define ALIGN_DOUBLE 8
#define ALIGN_LONG_DOUBLE 8
#define ALIGN_POINTER 8
#elif defined(__powerpc__)
#define ALIGN_INT 4
#define ALIGN_LONG 4
#define ALIGN_LONG_LONG 8
#define ALIGN_FLOAT 4
#define ALIGN_DOUBLE 8
#define ALIGN_LONG_DOUBLE 8
#define ALIGN_POINTER 4
#elif defined(__m68k__)
#define ALIGN_INT 2
#define ALIGN_LONG 2
#define ALIGN_LONG_LONG 2
#define ALIGN_FLOAT 2
#define ALIGN_DOUBLE 2
#define ALIGN_LONG_DOUBLE 2
#define ALIGN_POINTER 2
#else
#define ALIGN_INT 4
#define ALIGN_LONG 8
#define ALIGN_LONG_LONG 8
#define ALIGN_FLOAT 4
#define ALIGN_DOUBLE 8
#define ALIGN_LONG_DOUBLE 16
#define ALIGN_POINTER 8
#endif

/*
 * A structure whose members ask for stronger alignment than their types need.
 *
 * Values referenced: [C17] 6.7.5p7 (the alignment requirement of a member is the
 * specified alignment) and 6.7.2.1p14 (each member is aligned in an
 * implementation-defined manner appropriate to its type).
 */
struct aligned_members {
	char first;
	_Alignas(8) char second;
	char third;
	_Alignas(16) char fourth;
};

/* A structure whose only member asks for an alignment beyond the fundamental ones. */
struct over_aligned {
	_Alignas(32) char byte;
};

/* A structure that has no member of stronger alignment than a double. */
struct plain_members {
	char first;
	double second;
};

/* An object whose alignment is given by the type name form of the specifier. */
static _Alignas(double) char aligned_by_type;

/* An object whose alignment is given by the equivalent constant expression form of the specifier. */
static _Alignas(_Alignof(double)) char aligned_by_expression;

/* An object whose alignment is 16, a fundamental alignment of the 64-bit targets. */
static alignas(16) int aligned_sixteen;

/* An object whose alignment is 64, stronger than the fundamental alignments. */
static alignas(64) char aligned_sixty_four[8];

/* An object whose specifier is the enumeration constant above. */
static _Alignas(ALIGNMENT_EIGHT) char aligned_by_enumeration;

/* An object whose specifier is a constant expression made with operators. */
static _Alignas(4 << 2) char aligned_by_operators;

/* An object whose alignment specifier of zero has no effect. */
static _Alignas(0) int aligned_zero;

/* An object that carries two specifiers; the stricter one is its alignment. */
static _Alignas(4) _Alignas(32) char aligned_strictest;

/* The same two specifiers in the reverse order; the stricter one still wins. */
static _Alignas(32) _Alignas(4) char aligned_strictest_reversed;

/* An object of the structure type that holds an over-aligned member. */
static struct over_aligned aligned_structure;

/* An array sized by an _Alignof expression, which is a constant. */
static char alignof_sized_array[_Alignof(double)];

_Static_assert(sizeof(alignof_sized_array) == _Alignof(double), "_Alignof is an integer constant expression");

/* Reports whether an address is a multiple of an alignment. */
static int is_aligned(const void *address, size_t alignment);

/* Reports whether a number is a power of two that is at least one. */
static int is_power_of_two(size_t value);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the alignment each basic type has on the target. */
static void check_basic_alignments(void);

/* Checks the rules the standard gives for alignments, which hold on every implementation. */
static void check_alignment_rules(void);

/* Checks _Alignof applied to arrays and to structures. */
static void check_alignof_operand(void);

/* Checks the alignment of objects with static storage duration. */
static void check_static_objects(void);

/* Checks the alignment of objects with automatic storage duration. */
static void check_automatic_objects(void);

/* Checks the alignment of the members of a structure. */
static void check_members(void);

/* Checks the macros of the header stdalign.h. */
static void check_header_macros(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_basic_alignments();
	check_alignment_rules();
	check_alignof_operand();
	check_static_objects();
	check_automatic_objects();
	check_members();
	check_header_macros();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 7);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-5-alignas");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports whether an address is a multiple of an alignment. */
static int
is_aligned(
	const void *address,
	size_t alignment)
{
	uintptr_t number;

	/* Takes the address as an integer, so the remainder can be taken. */
	number = (uintptr_t)address;

	/* An address is aligned when the alignment divides it. */
	if (number % alignment == 0) {
		return 1;
	}

	/* The address has a remainder, so it is not aligned. */
	return 0;
}

/* Reports whether a number is a power of two that is at least one. */
static int
is_power_of_two(
	size_t value)
{
	/* Zero is no power of two. */
	if (value == 0) {
		return 0;
	}

	/* A power of two has a single bit, so clearing its lowest bit leaves zero. */
	if ((value & (value - 1)) == 0) {
		return 1;
	}

	/* A number with more than one bit is no power of two. */
	return 0;
}

/* Checks the alignment each basic type has on the target. */
static void
check_basic_alignments(void)
{
	/*
	 * 6.2.8p1 (implementation-defined): the alignment of each basic type on the
	 * target; on the LP64 targets it is the type's size for the types up to eight bytes.
	 */
	C17_CHECK(_Alignof(char) == 1);
	C17_CHECK(_Alignof(signed char) == 1);
	C17_CHECK(_Alignof(unsigned char) == 1);
	C17_CHECK(_Alignof(_Bool) == 1);
	C17_CHECK(_Alignof(short) == 2);
	C17_CHECK(_Alignof(int) == ALIGN_INT);
	C17_CHECK(_Alignof(long) == ALIGN_LONG);
	C17_CHECK(_Alignof(long long) == ALIGN_LONG_LONG);
	C17_CHECK(_Alignof(float) == ALIGN_FLOAT);
	C17_CHECK(_Alignof(double) == ALIGN_DOUBLE);
	C17_CHECK(_Alignof(long double) == ALIGN_LONG_DOUBLE);
	C17_CHECK(_Alignof(void *) == ALIGN_POINTER);
	C17_CHECK(_Alignof(int *) == ALIGN_POINTER);
	C17_CHECK(_Alignof(char *) == ALIGN_POINTER);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the rules the standard gives for alignments, which hold on every implementation. */
static void
check_alignment_rules(void)
{
	size_t result;

	/* 6.5.3.4p5: the result of _Alignof has the type size_t. */
	C17_CHECK(_Generic(_Alignof(int), size_t: 1, default: 0) == 1);

	/* 6.2.8p6: char, signed char and unsigned char have the weakest alignment, so they are equal and weakest. */
	C17_CHECK(_Alignof(char) == _Alignof(signed char));
	C17_CHECK(_Alignof(char) == _Alignof(unsigned char));
	C17_CHECK(_Alignof(char) <= _Alignof(short));
	C17_CHECK(_Alignof(char) <= _Alignof(int));
	C17_CHECK(_Alignof(char) <= _Alignof(long double));

	/* 6.2.8p4: every valid alignment is a nonnegative integral power of two. */
	C17_CHECK(is_power_of_two(_Alignof(char)));
	C17_CHECK(is_power_of_two(_Alignof(short)));
	C17_CHECK(is_power_of_two(_Alignof(int)));
	C17_CHECK(is_power_of_two(_Alignof(long)));
	C17_CHECK(is_power_of_two(_Alignof(long long)));
	C17_CHECK(is_power_of_two(_Alignof(float)));
	C17_CHECK(is_power_of_two(_Alignof(double)));
	C17_CHECK(is_power_of_two(_Alignof(long double)));
	C17_CHECK(is_power_of_two(_Alignof(void *)));
	C17_CHECK(is_power_of_two(_Alignof(max_align_t)));

	/* 6.2.8p2 and 7.19p2: the alignment of every basic type is a fundamental alignment, at most that of max_align_t. */
	C17_CHECK(_Alignof(short) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(int) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(long long) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(float) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(double) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(long double) <= _Alignof(max_align_t));
	C17_CHECK(_Alignof(void *) <= _Alignof(max_align_t));

	/* 6.2.8p5: a stronger alignment satisfies the weaker ones, so a multiple of 64 is a multiple of 16. */
	C17_CHECK(is_aligned(aligned_sixty_four, 64));
	C17_CHECK(is_aligned(aligned_sixty_four, 32));
	C17_CHECK(is_aligned(aligned_sixty_four, 16));
	C17_CHECK(is_aligned(aligned_sixty_four, 1));

	/* 6.5.3.4p3: _Alignof does not evaluate its operand and its result is an integer constant. */
	result = _Alignof(int);
	C17_CHECK(result == _Alignof(int));
	C17_CHECK(sizeof(alignof_sized_array) == _Alignof(double));

	/* 6.7.9p10: the array of static storage duration that _Alignof sized starts as zeros. */
	C17_CHECK(alignof_sized_array[0] == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks _Alignof applied to arrays and to structures. */
static void
check_alignof_operand(void)
{
	/* 6.5.3.4p3: applied to an array type, the result is the alignment of the element type. */
	C17_CHECK(_Alignof(int[10]) == _Alignof(int));
	C17_CHECK(_Alignof(double[3]) == _Alignof(double));
	C17_CHECK(_Alignof(char[7]) == _Alignof(char));
	C17_CHECK(_Alignof(int[2][3]) == _Alignof(int));
	C17_CHECK(_Alignof(long double[2]) == _Alignof(long double));

	/* 6.2.8p2: a structure is aligned at least as strictly as each of its members. */
	C17_CHECK(_Alignof(struct plain_members) >= _Alignof(char));
	C17_CHECK(_Alignof(struct plain_members) >= _Alignof(double));

	/* 6.2.8p1 (implementation-defined): the structure of a char and a double is aligned as a double. */
	C17_CHECK(_Alignof(struct plain_members) == ALIGN_DOUBLE);

	/* 6.7.5p7: a structure that holds an aligned member is aligned at least as strictly as the member. */
	C17_CHECK(_Alignof(struct aligned_members) >= 16);
	C17_CHECK(_Alignof(struct over_aligned) >= 32);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the alignment of objects with static storage duration. */
static void
check_static_objects(void)
{
	static _Alignas(32) char block_static[3];

	/* 6.7.5p6: the first form is equivalent to the second, so both give the alignment of a double. */
	C17_CHECK(is_aligned(&aligned_by_type, _Alignof(double)));
	C17_CHECK(is_aligned(&aligned_by_expression, _Alignof(double)));

	/* 6.7.5p7: the alignment requirement of the object is the specified alignment. */
	C17_CHECK(is_aligned(&aligned_sixteen, 16));
	C17_CHECK(is_aligned(aligned_sixty_four, 64));
	C17_CHECK(is_aligned(block_static, 32));

	/* 6.7.5p3: the specifier takes any integer constant expression with a valid value. */
	C17_CHECK(is_aligned(&aligned_by_enumeration, 8));
	C17_CHECK(is_aligned(&aligned_by_operators, 16));

	/* 6.7.5p7: an alignment specification of zero has no effect, so the object keeps the alignment of its type. */
	C17_CHECK(is_aligned(&aligned_zero, _Alignof(int)));

	/* 6.7.5p7: when several specifiers occur, the effective alignment is the strictest, in either order. */
	C17_CHECK(is_aligned(&aligned_strictest, 32));
	C17_CHECK(is_aligned(&aligned_strictest_reversed, 32));

	/* 6.7.5p7: the specifier changes the alignment of the object and leaves its size alone. */
	C17_CHECK(sizeof(aligned_sixty_four) == 8);
	C17_CHECK(sizeof(block_static) == 3);
	C17_CHECK(sizeof(aligned_sixteen) == sizeof(int));

	/* 6.7.5p7: the alignment of a member sets the alignment of the whole object that holds it. */
	C17_CHECK(is_aligned(&aligned_structure, 32));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the alignment of objects with automatic storage duration. */
static void
check_automatic_objects(void)
{
	_Alignas(16) int sixteen_int;
	alignas(8) char eight_char;
	_Alignas(long double) char long_double_char;
	_Alignas(0) short zero_short;
	alignas(_Alignof(int)) alignas(16) char strictest_char;

	/* Gives the objects a value, so that their addresses are used. */
	sixteen_int = 1;
	eight_char = 2;
	long_double_char = 3;
	zero_short = 4;
	strictest_char = 5;

	/* 6.7.5p7: the alignment requirement of an automatic object is the specified alignment. */
	C17_CHECK(is_aligned(&sixteen_int, 16));
	C17_CHECK(is_aligned(&eight_char, 8));
	C17_CHECK(is_aligned(&long_double_char, _Alignof(long double)));

	/* 6.7.5p7: zero has no effect, so the short keeps the alignment of its type. */
	C17_CHECK(is_aligned(&zero_short, _Alignof(short)));

	/* 6.7.5p7: the strictest of several specifiers is the alignment. */
	C17_CHECK(is_aligned(&strictest_char, 16));

	/* The objects keep the values stored in them. */
	C17_CHECK(sixteen_int == 1);
	C17_CHECK(eight_char == 2);
	C17_CHECK(long_double_char == 3);
	C17_CHECK(zero_short == 4);
	C17_CHECK(strictest_char == 5);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the alignment of the members of a structure. */
static void
check_members(void)
{
	struct aligned_members value;

	/* Stores into every member, so that the members are used. */
	value.first = 1;
	value.second = 2;
	value.third = 3;
	value.fourth = 4;

	/* 6.7.5p7: the offset of a member that asks for an alignment is a multiple of it. */
	C17_CHECK(offsetof(struct aligned_members, first) == 0);
	C17_CHECK(offsetof(struct aligned_members, second) % 8 == 0);
	C17_CHECK(offsetof(struct aligned_members, fourth) % 16 == 0);

	/* 6.7.2.1p15: the members of a structure are allocated in the order of their declaration. */
	C17_CHECK(offsetof(struct aligned_members, second) > offsetof(struct aligned_members, first));
	C17_CHECK(offsetof(struct aligned_members, third) > offsetof(struct aligned_members, second));
	C17_CHECK(offsetof(struct aligned_members, fourth) > offsetof(struct aligned_members, third));

	/* 6.7.2.1p14 (implementation-defined): the layout the 64-bit targets give, first at 0, second at 8, third at 9, fourth at 16. */
	C17_CHECK(offsetof(struct aligned_members, second) == 8);
	C17_CHECK(offsetof(struct aligned_members, third) == 9);
	C17_CHECK(offsetof(struct aligned_members, fourth) == 16);

	/* 6.2.8p2 and 6.5.3.4p4: the size is a multiple of the alignment of the structure, 16, so the 17 bytes use 32. */
	C17_CHECK(sizeof(struct aligned_members) % _Alignof(struct aligned_members) == 0);
	C17_CHECK(sizeof(struct aligned_members) == 32);

	/* 6.7.5p7: the structure with one over-aligned member is aligned and sized as that member. */
	C17_CHECK(sizeof(struct over_aligned) % 32 == 0);
	C17_CHECK(sizeof(struct over_aligned) == 32);

	/* The members keep the values stored in them. */
	C17_CHECK(value.first == 1);
	C17_CHECK(value.second == 2);
	C17_CHECK(value.third == 3);
	C17_CHECK(value.fourth == 4);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macros of the header stdalign.h. */
static void
check_header_macros(void)
{
	/* 7.15p3: the two feature macros expand to 1 and can be used in a conditional directive. */
	C17_CHECK(STDALIGN_MACROS_USABLE == 1);
	C17_CHECK(__alignas_is_defined == 1);
	C17_CHECK(__alignof_is_defined == 1);

	/* 7.15p2: alignof expands to _Alignof, so it takes a type name and gives the same value. */
	C17_CHECK(alignof(char) == _Alignof(char));
	C17_CHECK(alignof(double) == _Alignof(double));
	C17_CHECK(alignof(struct aligned_members) == _Alignof(struct aligned_members));
	C17_CHECK(alignof(int[4]) == _Alignof(int));

	/* 7.15p2: alignas expands to _Alignas, so the object it declares is aligned as it asks. */
	C17_CHECK(is_aligned(&aligned_sixteen, 16));

	/* Records that this group of checks ran. */
	groups_run++;
}

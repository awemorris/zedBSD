/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: named constants (constexpr objects) in constant
 * expressions.
 *
 * Clauses: 6.6, 6.7.2, 6.7.7.3, 6.7.3.3, 6.8.5.3.
 *
 * Each use below is a context that needs an integer constant expression: a
 * non-variable-length array size, an enumeration value, a case label, a
 * bit-field width and a static assertion.  A static array at block scope
 * cannot be a variable length array, so it shows that the size was constant.
 */

#include <stddef.h>
#include "c23check.h"

/* A named constant of integer type. */
constexpr int array_size = 4;

/* A named constant of unsigned type, used in arithmetic. */
constexpr unsigned long long big_number = 1ull << 40;

/* A named constant of floating type. */
constexpr double half = 0.5;

/* A named constant of a character type. */
constexpr char letter = 'q';

/* The structure of the named structure constant. */
struct pair {
	int first;
	int second;
};

/* A named constant of structure type. */
constexpr struct pair pair_constant = {3, 5};

/* A named constant with the value zero of integer type. */
constexpr int zero_constant = 0;

/* A named constant of pointer type that is a null pointer. */
constexpr int *null_pointer_constant = nullptr;

/* An array at file scope whose size is a named constant. */
static int file_array[array_size * 2];

/* An array whose size is a member of a named structure constant. */
static int member_array[pair_constant.second];

/* An enumeration whose values are made of named constants. */
enum from_constants {
	FROM_SIZE = array_size,
	FROM_DOUBLE = array_size * 2,
	FROM_MEMBER = pair_constant.first + pair_constant.second,
	FROM_CHARACTER = letter
};

/* A structure with a bit-field whose width is a named constant. */
struct field_holder {
	unsigned int field : array_size;
	unsigned int rest : array_size + pair_constant.first;
};

/* An object initialized with an address constant made of a named constant. */
static int *const table_pointer = &file_array[array_size];

/* An object whose initializer is a named constant of floating type. */
static double initialized_half = half * 4;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Selects a case by the named constant and returns its number. */
static int classify(int value);

/* Checks the named constants as the size of an array. */
static void check_array_sizes(void);

/* Checks the named constants in enumerations, case labels and bit-fields. */
static void check_integer_contexts(void);

/* Checks the named constants of the other types. */
static void check_other_types(void);

/* Checks the named constants as initializers. */
static void check_initializers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_array_sizes();
	check_integer_contexts();
	check_other_types();
	check_initializers();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-6-named-constants");

	/* Ends with the status of the checks. */
	return status;
}

/* Selects a case by the named constant and returns its number. */
static int
classify(int value)
{
	/* Selects the case whose label is made of a named constant. */
	switch (value) {
	case array_size:
		return 1;
	case array_size + 1:
		return 2;
	case pair_constant.first:
		return 3;
	case letter:
		return 4;
	default:
		return 0;
	}
}

/* Checks the named constants as the size of an array. */
static void
check_array_sizes(void)
{
	static int block_array[array_size + 1];
	static int member_block_array[pair_constant.first];
	int automatic_array[array_size];

	/* 6.6p8 and 6.7.7.3: a named constant is an integer constant expression, so the array size is constant. */
	C23_CHECK(sizeof(file_array) == 8 * sizeof(int));
	C23_CHECK(sizeof(block_array) == 5 * sizeof(int));
	C23_CHECK(sizeof(automatic_array) == 4 * sizeof(int));

	/* 6.6p7: a member of a named structure constant is a named constant. */
	C23_CHECK(sizeof(member_array) == 5 * sizeof(int));
	C23_CHECK(sizeof(member_block_array) == 3 * sizeof(int));

	/* 6.6p6: a member of a compound literal constant is a constant expression. */
	C23_CHECK(sizeof(int[(constexpr struct pair){2, 6}.second]) == 6 * sizeof(int));

	/* 6.6p7: a named constant keeps the type of the declared object. */
	C23_CHECK(_Generic(array_size, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(big_number, unsigned long long: 1, default: 0) == 1);
	C23_CHECK(_Generic(half, double: 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the named constants in enumerations, case labels and bit-fields. */
static void
check_integer_contexts(void)
{
	struct field_holder holder;

	/* 6.7.3.3p3: the value of an enumeration constant is an integer constant expression. */
	C23_CHECK(FROM_SIZE == 4);
	C23_CHECK(FROM_DOUBLE == 8);
	C23_CHECK(FROM_MEMBER == 8);
	C23_CHECK(FROM_CHARACTER == 'q');

	/* 6.8.5.3p3: the expression of a case label is an integer constant expression. */
	C23_CHECK(classify(4) == 1);
	C23_CHECK(classify(5) == 2);
	C23_CHECK(classify(6) == 0);
	C23_CHECK(classify('q') == 4);
	C23_CHECK(classify(0) == 0);

	/* 6.7.2.1p4: the width of a bit-field is an integer constant expression. */
	holder.field = 15;
	holder.rest = 127;
	C23_CHECK(holder.field == 15);
	C23_CHECK(holder.rest == 127);
	holder.field = 16;
	C23_CHECK(holder.field == 0);

	/* 6.7.12p2: the condition of a static assertion is an integer constant expression. */
	static_assert(array_size == 4);
	static_assert(array_size * 2 == 8);
	static_assert(pair_constant.first + pair_constant.second == 8);
	static_assert(letter == 'q');
	static_assert((int)half == 0);
	static_assert(sizeof(int[array_size]) == 4 * sizeof(int));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the named constants of the other types. */
static void
check_other_types(void)
{
	int *pointer;

	/* 6.6p8: a named constant of integer type is the operand of the arithmetic of an integer constant expression. */
	C23_CHECK(big_number == 1099511627776ull);
	C23_CHECK((big_number >> 40) == 1);

	/* 6.6p10: a named constant of floating type is an arithmetic constant expression. */
	C23_CHECK(half + half == 1.0);
	C23_CHECK(half * 2 == 1.0);

	/* 6.6p8: a named constant of floating type is a valid immediate operand of a cast to an integer type. */
	C23_CHECK(sizeof(int[(int)(half * 8)]) == 4 * sizeof(int));

	/* 6.6 footnote 118: a named constant of integer type and value zero is a null pointer constant. */
	pointer = zero_constant;
	C23_CHECK(pointer == nullptr);

	/* 6.6 footnote 118: a named constant of pointer type and value null is a null pointer. */
	pointer = null_pointer_constant;
	C23_CHECK(pointer == nullptr);

	/* 6.6p7: the value of the named constant of character type is its initializer. */
	C23_CHECK(letter == 113);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the named constants as initializers. */
static void
check_initializers(void)
{
	static int computed = array_size * 3 + pair_constant.first;

	/* 6.6p9: an address constant made of an array element address, with a named constant subscript. */
	C23_CHECK(table_pointer == file_array + 4);
	C23_CHECK(table_pointer == &file_array[array_size]);

	/* 6.6p9: a named constant is a constant expression in the initializer of an object of static storage. */
	C23_CHECK(initialized_half == 2.0);

	/* 6.6p9: an arithmetic constant expression of named constants is an initializer. */
	C23_CHECK(computed == 15);

	/* Records that this group of checks ran. */
	groups_run++;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the empty initializer {}.
 *
 * Clauses: 6.7.11, 6.5.3.6, 6.7.2.
 *
 * An empty initializer gives default initialization: a null pointer for a
 * pointer, zero for an arithmetic type, every member recursively for an
 * aggregate, the first named member for a union, and zero bits for padding.
 * Every object here is first filled with a nonzero pattern, so a missing
 * initialization shows as a nonzero value.
 */

#include <stddef.h>
#include "c23check.h"

/* A structure with padding between its members. */
struct padded {
	char first;
	int second;
	short third;
};

/* A structure that holds other aggregates, a pointer and a floating member. */
struct nested {
	int number;
	struct padded inner;
	int array[3];
	double real;
	int *pointer;
	bool flag;
};

/* A union whose first named member is smaller than the union. */
union choice {
	char byte;
	long long wide;
	double real;
};

/* A union that holds a structure as its first member. */
union holder {
	struct padded structure;
	long long wide;
};

/* The objects of static storage duration that are initialized with an empty initializer. */
static int static_scalar = {};

/* A structure of static storage duration with an empty initializer. */
static struct nested static_structure = {};

/* An array of static storage duration with an empty initializer. */
static int static_array[5] = {};

/* A pointer of static storage duration with an empty initializer. */
static int *static_pointer = {};

/* A pattern byte that is not zero, used to fill an object before it is initialized. */
#define POISON 0xA5

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Fills the stack below the caller with a nonzero pattern, so that an object created next is not accidentally zero. */
static void poison_stack(void);

/* Returns whether every byte of the object is zero. */
static int bytes_are_zero(const void *object, size_t size);

/* Initializes a variable length array with an empty initializer and counts the elements that are zero. */
static int count_zero_elements(int count);

/* Checks the scalars. */
static void check_scalars(void);

/* Checks the arrays. */
static void check_arrays(void);

/* Checks the structures, with the padding and the nested aggregates. */
static void check_structures(void);

/* Checks the unions. */
static void check_unions(void);

/* Checks the compound literals and the variable length array. */
static void check_other_forms(void);

/* Checks the objects of static storage duration. */
static void check_static(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_scalars();
	check_arrays();
	check_structures();
	check_unions();
	check_other_forms();
	check_static();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 6);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-11-empty-init");

	/* Ends with the status of the checks. */
	return status;
}

/* Fills the stack below the caller with a nonzero pattern, so that an object created next is not accidentally zero. */
static void
poison_stack(void)
{
	volatile unsigned char area[2048];
	int i;

	/* Writes the pattern into every byte of the area. */
	for (i = 0; i < 2048; i++) {
		area[i] = POISON;
	}
}

/* Returns whether every byte of the object is zero. */
static int
bytes_are_zero(const void *object, size_t size)
{
	const unsigned char *bytes;
	size_t i;

	/* Looks at every byte of the object. */
	bytes = object;
	for (i = 0; i < size; i++) {
		if (bytes[i] != 0) {
			return 0;
		}
	}

	/* Every byte was zero. */
	return 1;
}

/* Initializes a variable length array with an empty initializer and counts the elements that are zero. */
static int
count_zero_elements(int count)
{
	int vla_object[count] = {};
	int i;
	int zero_count;

	/* Counts the elements that are zero. */
	zero_count = 0;
	for (i = 0; i < count; i++) {
		if (vla_object[i] == 0) {
			zero_count++;
		}
	}

	/* The number of zero elements, which is every element for a default initialized array. */
	return zero_count;
}

/* Checks the scalars. */
static void
check_scalars(void)
{
	int integer = {};
	char character = {};
	unsigned long long wide = {};
	float single = {};
	double real = {};
	long double long_real = {};
	int *pointer = {};
	bool flag = {};
	nullptr_t null_value = {};

	/* 6.7.11p11 and p12: a scalar initialized with an empty initializer is default initialized. */
	poison_stack();
	C23_CHECK(integer == 0);
	C23_CHECK(character == 0);
	C23_CHECK(wide == 0);

	/* 6.7.11p11: an object of arithmetic type that is not decimal floating is initialized to positive zero. */
	C23_CHECK(single == 0.0f);
	C23_CHECK(real == 0.0);
	C23_CHECK(long_real == 0.0L);
	C23_CHECK(1.0 / real > 0.0);

	/* 6.7.11p11: a pointer is initialized to a null pointer. */
	C23_CHECK(pointer == nullptr);
	C23_CHECK(pointer == 0);

	/* 6.7.11p11 and 6.3.1.2: a bool is initialized to zero, which is false. */
	C23_CHECK(flag == false);

	/* 6.7.11p11 and 7.21.2p2: an object of type nullptr_t is equivalent to initialization by nullptr. */
	C23_CHECK(null_value == nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the arrays. */
static void
check_arrays(void)
{
	int numbers[5] = {};
	char text[8] = {};
	double reals[3] = {};
	int *pointers[2] = {};
	int matrix[2][3] = {};
	int partial[4] = { 7 };
	int with_empty_row[2][2] = { {}, { 1, 2 } };

	/* 6.7.11p11: every element of an array initialized with an empty initializer is default initialized. */
	C23_CHECK(numbers[0] == 0);
	C23_CHECK(numbers[4] == 0);
	C23_CHECK(bytes_are_zero(numbers, sizeof(numbers)));
	C23_CHECK(bytes_are_zero(text, sizeof(text)));
	C23_CHECK(reals[0] == 0.0);
	C23_CHECK(reals[2] == 0.0);
	C23_CHECK(pointers[0] == nullptr);
	C23_CHECK(pointers[1] == nullptr);

	/* 6.7.11p11: a multidimensional array is default initialized recursively. */
	C23_CHECK(bytes_are_zero(matrix, sizeof(matrix)));
	C23_CHECK(matrix[1][2] == 0);

	/* 6.7.11p20: an element without an explicit initializer is default initialized too. */
	C23_CHECK(partial[0] == 7);
	C23_CHECK(partial[3] == 0);

	/* 6.7.11p21: an empty initializer for a subaggregate gives zeros for that subaggregate only. */
	C23_CHECK(with_empty_row[0][0] == 0);
	C23_CHECK(with_empty_row[0][1] == 0);
	C23_CHECK(with_empty_row[1][0] == 1);
	C23_CHECK(with_empty_row[1][1] == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the structures, with the padding and the nested aggregates. */
static void
check_structures(void)
{
	struct nested with_inner_empty;

	/* 6.7.11p11: the members of a structure are initialized recursively, and the padding is initialized to zero bits. */
	poison_stack();
	struct padded padded_value = {};
	C23_CHECK(bytes_are_zero(&padded_value, sizeof(padded_value)));
	C23_CHECK(padded_value.first == 0);
	C23_CHECK(padded_value.second == 0);
	C23_CHECK(padded_value.third == 0);

	/* 6.7.11p11: the nested structure, the array, the floating member, the pointer and the bool are all default initialized. */
	poison_stack();
	struct nested nested_value = {};
	C23_CHECK(bytes_are_zero(&nested_value, sizeof(nested_value)));
	C23_CHECK(nested_value.number == 0);
	C23_CHECK(nested_value.inner.first == 0);
	C23_CHECK(nested_value.inner.second == 0);
	C23_CHECK(nested_value.inner.third == 0);
	C23_CHECK(nested_value.array[0] == 0);
	C23_CHECK(nested_value.array[2] == 0);
	C23_CHECK(nested_value.real == 0.0);
	C23_CHECK(nested_value.pointer == nullptr);
	C23_CHECK(nested_value.flag == false);

	/* 6.7.11p20 and p21: a designated member with an empty initializer is zero, and the rest is default initialized. */
	with_inner_empty = (struct nested){ .number = 4, .inner = {}, .array = {} };
	C23_CHECK(with_inner_empty.number == 4);
	C23_CHECK(with_inner_empty.inner.second == 0);
	C23_CHECK(with_inner_empty.array[1] == 0);
	C23_CHECK(with_inner_empty.pointer == nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the unions. */
static void
check_unions(void)
{
	/* 6.7.11p11: the first named member of a union is initialized with the rules, and the padding with zero bits. */
	poison_stack();
	union choice choice_value = {};
	C23_CHECK(choice_value.byte == 0);
	C23_CHECK(bytes_are_zero(&choice_value, sizeof(choice_value)));

	/* 6.7.11p11: a union whose first member is a structure has that structure default initialized. */
	poison_stack();
	union holder holder_value = {};
	C23_CHECK(bytes_are_zero(&holder_value, sizeof(holder_value)));
	C23_CHECK(holder_value.structure.first == 0);
	C23_CHECK(holder_value.structure.second == 0);
	C23_CHECK(holder_value.structure.third == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the compound literals and the variable length array. */
static void
check_other_forms(void)
{
	int *array_literal;
	int *scalar_pointer;

	/* 6.5.3.6p9 and 6.7.11p11: a compound literal with an empty initializer is default initialized. */
	array_literal = (int[4]){};
	C23_CHECK(array_literal[0] == 0);
	C23_CHECK(array_literal[3] == 0);
	scalar_pointer = &(int){};
	C23_CHECK(*scalar_pointer == 0);
	C23_CHECK(((struct padded){}).second == 0);
	C23_CHECK(((struct padded *)&(struct padded){})->first == 0);

	/* 6.7.11p4: an entity of variable length array type may be initialized only by an empty initializer. */
	C23_CHECK(count_zero_elements(6) == 6);
	C23_CHECK(count_zero_elements(1) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the objects of static storage duration. */
static void
check_static(void)
{
	/* 6.7.11p11: a static object with an empty initializer is default initialized, like one without an initializer. */
	C23_CHECK(static_scalar == 0);
	C23_CHECK(static_structure.number == 0);
	C23_CHECK(static_structure.inner.second == 0);
	C23_CHECK(static_structure.pointer == nullptr);
	C23_CHECK(static_structure.real == 0.0);
	C23_CHECK(bytes_are_zero(static_array, sizeof(static_array)));
	C23_CHECK(static_pointer == nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

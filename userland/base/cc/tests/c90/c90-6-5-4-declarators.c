/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: declarators and abstract declarators.
 *
 * Clauses: 6.5.4, 6.5.5.
 */

#include "c90check.h"

/* Adds one to its argument. */
static int add_one(int value);

/* Doubles its argument. */
static int twice(int value);

/* Squares its argument. */
static int square(int value);

/* Returns a pointer to the static integer it owns. */
static int *address_of_owned(void);

/* Returns a pointer to the function that adds one or the function that doubles, chosen by the argument. */
static int (*select_function(int which))(int);

/* Returns a pointer to a function that returns a pointer to an array of three integers. */
static int (*(*array_maker(void))(int))[3];

/* Returns a pointer to the array of three integers that the third level of declarators describes. */
static int (*make_array(int base))[3];

/* Applies a function given by a parameter of function pointer type to a value. */
static int apply(int (*function)(int), int value);

/* Applies a function given by a parameter written as a function type, which is adjusted to a pointer. */
static int apply_adjusted(int function(int), int value);

/* Sums an array parameter written with brackets and no size, which is adjusted to a pointer. */
static int sum_open(int values[], int count);

/* Sums an array parameter written with brackets and a size, which is adjusted to a pointer too. */
static int sum_sized(int values[4], int count);

/* Sums the rows of an array of arrays parameter, which is adjusted to a pointer to an array. */
static int sum_rows(int rows[][3], int count);

/* Returns the sum of three integers reached through a pointer to pointer. */
static int sum_pointer_pointer(int **cells, int count);

/* Checks the declarators that combine pointers and arrays. */
static void check_pointers_and_arrays(void);

/* Checks the declarators that combine functions with pointers and arrays. */
static void check_functions(void);

/* Checks the adjustment of parameter types and the abstract declarators. */
static void check_parameters_and_abstract(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_pointers_and_arrays();
	check_functions();
	check_parameters_and_abstract();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-4-declarators");

	/* Ends with the status of the checks. */
	return status;
}

/* Adds one to its argument. */
static int
add_one(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Doubles its argument. */
static int
twice(
	int value)
{
	/* Reports the argument doubled. */
	return value * 2;
}

/* Squares its argument. */
static int
square(
	int value)
{
	/* Reports the argument squared. */
	return value * value;
}

/* Returns a pointer to the static integer it owns. */
static int *
address_of_owned(void)
{
	static int owned = 77;

	/* Reports the address of the owned object. */
	return &owned;
}

/* Returns a pointer to the function that adds one or the function that doubles, chosen by the argument. */
static int (*select_function(int which))(int)
{
	/* Reports the adding function for zero. */
	if (which == 0)
		return add_one;

	/* Reports the doubling function for the other values. */
	return twice;
}

/* Returns a pointer to the array of three integers that the third level of declarators describes. */
static int (*make_array(int base))[3]
{
	static int storage[3];

	/* Fills the static array from the base and reports its address. */
	storage[0] = base;
	storage[1] = base + 1;
	storage[2] = base + 2;
	return &storage;
}

/* Returns a pointer to a function that returns a pointer to an array of three integers. */
static int (*(*array_maker(void))(int))[3]
{
	/* Reports the function that makes the array. */
	return make_array;
}

/* Applies a function given by a parameter of function pointer type to a value. */
static int
apply(
	int (*function)(int),
	int value)
{
	/* Reports the result of the call through the pointer. */
	return function(value);
}

/* Applies a function given by a parameter written as a function type, which is adjusted to a pointer. */
static int
apply_adjusted(
	int function(int),
	int value)
{
	/* Reports the result of the call through the adjusted pointer. */
	return (*function)(value);
}

/* Sums an array parameter written with brackets and no size, which is adjusted to a pointer. */
static int
sum_open(
	int values[],
	int count)
{
	int index;
	int total;

	/* Adds the elements through the pointer the parameter is. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + values[index];

	/* Reports the sum. */
	return total;
}

/* Sums an array parameter written with brackets and a size, which is adjusted to a pointer too. */
static int
sum_sized(
	int values[4],
	int count)
{
	int index;
	int total;

	/* Adds the elements through the pointer the parameter is, whatever the size written. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + values[index];

	/* Reports the sum. */
	return total;
}

/* Sums the rows of an array of arrays parameter, which is adjusted to a pointer to an array. */
static int
sum_rows(
	int rows[][3],
	int count)
{
	int line;
	int column;
	int total;

	/* Adds every element of every row. */
	total = 0;
	for (line = 0; line < count; line++) {
		for (column = 0; column < 3; column++)
			total = total + rows[line][column];
	}

	/* Reports the sum. */
	return total;
}

/* Returns the sum of three integers reached through a pointer to pointer. */
static int
sum_pointer_pointer(
	int **cells,
	int count)
{
	int index;
	int total;

	/* Adds the integers the pointers point to. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + *cells[index];

	/* Reports the sum. */
	return total;
}

/* Checks the declarators that combine pointers and arrays. */
static void
check_pointers_and_arrays(void)
{
	int array[4];
	int matrix[2][3];
	int *pointer_array[3];
	int (*array_pointer)[4];
	int (*matrix_pointer)[3];
	int **pointer_to_pointer;
	int *const *pointer_to_constant_pointer;
	const char *const names[2];
	int x;
	int y;
	int z;

	/* Gives the objects values and points the pointers at them. */
	array[0] = 10;
	array[1] = 20;
	array[2] = 30;
	array[3] = 40;
	matrix[0][0] = 1;
	matrix[0][1] = 2;
	matrix[0][2] = 3;
	matrix[1][0] = 4;
	matrix[1][1] = 5;
	matrix[1][2] = 6;
	x = 100;
	y = 200;
	z = 300;
	pointer_array[0] = &x;
	pointer_array[1] = &y;
	pointer_array[2] = &z;
	array_pointer = &array;
	matrix_pointer = matrix;
	pointer_to_pointer = pointer_array;
	pointer_to_constant_pointer = pointer_array;

	/* 6.5.4: an array of pointers is a different type from a pointer to an array, in size and in use. */
	C90_CHECK(sizeof(pointer_array) == 3 * sizeof(int *));
	C90_CHECK(sizeof(array_pointer) == sizeof(int *));
	C90_CHECK(sizeof(*array_pointer) == 4 * sizeof(int));
	C90_CHECK(*pointer_array[1] == 200);
	C90_CHECK((*array_pointer)[2] == 30);
	C90_CHECK(array_pointer[0][3] == 40);

	/* 6.5.4: a pointer to an array of three integers steps by whole rows of a two-dimensional array. */
	C90_CHECK(matrix_pointer[0][1] == 2);
	C90_CHECK(matrix_pointer[1][2] == 6);
	C90_CHECK((*(matrix_pointer + 1))[0] == 4);
	C90_CHECK((char *)(matrix_pointer + 1) - (char *)matrix_pointer == 3 * (long)sizeof(int));

	/* 6.5.4: a pointer to pointer reaches the integers through two indirections. */
	C90_CHECK(**pointer_to_pointer == 100);
	C90_CHECK(*pointer_to_pointer[2] == 300);
	C90_CHECK(**(pointer_to_pointer + 1) == 200);
	C90_CHECK(sum_pointer_pointer(pointer_to_pointer, 3) == 600);
	C90_CHECK(sum_pointer_pointer(pointer_array, 2) == 300);

	/* 6.5.4: a pointer to a constant pointer to an int reads through both levels. */
	C90_CHECK(**pointer_to_constant_pointer == 100);
	C90_CHECK(sizeof(pointer_to_constant_pointer) == sizeof(int **));

	/* 6.5.4: an array of constant pointers to constant characters is read through its elements. */
	C90_CHECK(sizeof(names) == 2 * sizeof(char *));
}

/* Checks the declarators that combine functions with pointers and arrays. */
static void
check_functions(void)
{
	int (*function)(int);
	int (*functions[3])(int);
	int *(*pointer_function)(void);
	int (*(*maker)(int))(int);
	int (*(*array_function)(int))[3];
	int (*(*(*maker_function)(void))(int))[3];
	int (*created)[3];
	int index;
	int total;

	/* Assigns functions to the pointers and the array of pointers. */
	function = add_one;
	functions[0] = add_one;
	functions[1] = twice;
	functions[2] = square;
	pointer_function = address_of_owned;
	maker = select_function;
	array_function = make_array;
	maker_function = array_maker;
	total = 0;

	/* 6.5.4: a pointer to a function is called through the pointer, with the indirection or without. */
	C90_CHECK(function(4) == 5);
	C90_CHECK((*function)(4) == 5);
	C90_CHECK(sizeof(function) == sizeof(void *));

	/* 6.5.4: an array of pointers to functions can be called element by element. */
	for (index = 0; index < 3; index++)
		total = total + functions[index](5);
	C90_CHECK(total == 6 + 10 + 25);
	C90_CHECK(functions[2](7) == 49);
	C90_CHECK((*functions[1])(7) == 14);
	C90_CHECK(sizeof(functions) == 3 * sizeof(void *));

	/* 6.5.4: a function returning a pointer to an integer is called and its result dereferenced. */
	C90_CHECK(*pointer_function() == 77);
	C90_CHECK(pointer_function() == address_of_owned());

	/* 6.5.4: a function that returns a pointer to a function is called, and then the result is called. */
	C90_CHECK(select_function(0)(5) == 6);
	C90_CHECK(select_function(1)(5) == 10);
	C90_CHECK(maker != 0);
	C90_CHECK(maker(0)(5) == 6);
	C90_CHECK(maker(1)(5) == 10);

	/* 6.5.4: a function that returns a pointer to an array is called, and the array is indexed. */
	created = array_function(40);
	C90_CHECK((*created)[0] == 40);
	C90_CHECK((*created)[2] == 42);
	C90_CHECK(sizeof(*created) == 3 * sizeof(int));

	/* 6.5.4: a function that returns a pointer to a function returning a pointer to an array chains all three calls. */
	C90_CHECK((*maker_function()(7))[1] == 8);
	C90_CHECK((*maker_function()(10))[2] == 12);
	C90_CHECK(sizeof(array_function) == sizeof(void *));
}

/* Checks the adjustment of parameter types and the abstract declarators. */
static void
check_parameters_and_abstract(void)
{
	int array[4];
	int matrix[2][3];
	int function_value;
	void *anything;
	int (*function)(int);
	int index;

	/* Gives the objects values and takes the pointers the abstract declarators convert to. */
	for (index = 0; index < 4; index++)
		array[index] = index + 1;
	matrix[0][0] = 1;
	matrix[0][1] = 2;
	matrix[0][2] = 3;
	matrix[1][0] = 4;
	matrix[1][1] = 5;
	matrix[1][2] = 6;
	function = square;
	anything = function ? (void *)&array : 0;

	/* 6.5.4: an array parameter with or without a size is a pointer to the first element, so any array argument fits. */
	C90_CHECK(sum_open(array, 4) == 10);
	C90_CHECK(sum_sized(array, 4) == 10);
	C90_CHECK(sum_open(&array[2], 2) == 7);
	C90_CHECK(sum_sized(array, 2) == 3);

	/* 6.5.4: an array of arrays parameter without the first size is a pointer to an array, so rows are summed. */
	C90_CHECK(sum_rows(matrix, 2) == 21);
	C90_CHECK(sum_rows(&matrix[1], 1) == 15);

	/* 6.5.4: a parameter of function type is a pointer to a function, so a function or a pointer is accepted. */
	C90_CHECK(apply(add_one, 5) == 6);
	C90_CHECK(apply(function, 5) == 25);
	C90_CHECK(apply_adjusted(twice, 5) == 10);
	C90_CHECK(apply_adjusted(function, 6) == 36);
	function_value = apply(&twice, 9);
	C90_CHECK(function_value == 18);

	/* 6.5.4: abstract declarators in sizeof name the types of pointers, arrays and functions pointers by their shape. */
	C90_CHECK(sizeof(int *) == sizeof(void *));
	C90_CHECK(sizeof(int *[3]) == 3 * sizeof(void *));
	C90_CHECK(sizeof(int (*)[3]) == sizeof(void *));
	C90_CHECK(sizeof(int[3]) == 3 * sizeof(int));
	C90_CHECK(sizeof(int (*)(int)) == sizeof(void *));
	C90_CHECK(sizeof(int (*[3])(int)) == 3 * sizeof(void *));
	C90_CHECK(sizeof(int (*(*)(int))[3]) == sizeof(void *));
	C90_CHECK(sizeof(char **) == sizeof(void *));
	C90_CHECK(sizeof(int [2][3]) == 6 * sizeof(int));

	/* 6.5.4: abstract declarators in casts convert a pointer to the shape named, and the conversion keeps the address. */
	C90_CHECK((int (*)[4])anything == &array);
	C90_CHECK((*(int (*)[4])anything)[1] == 2);
	C90_CHECK(((int (*)(int))function)(3) == 9);
	C90_CHECK(((int (*)[3])matrix)[1][1] == 5);
	C90_CHECK((int (*)(int))0 == 0);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: array subscripting.
 *
 * Clauses: 6.3.2.1.
 */

#include "c90check.h"

/* A structure stored in an array that is subscripted. */
struct entry {
	int key;
	char letter;
};

/* A table of structures with a known size, subscripted and then selected from. */
static struct entry entries[3] = { { 1, 'a' }, { 2, 'b' }, { 3, 'c' } };

/* Checks the meaning of the subscript operator as an indirection of a sum. */
static void check_equivalence(void);

/* Checks multidimensional arrays and their rows. */
static void check_multidimensional(void);

/* Checks subscripts of different kinds of arrays and pointers. */
static void check_kinds(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_equivalence();
	check_multidimensional();
	check_kinds();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-2-1-subscript");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the meaning of the subscript operator as an indirection of a sum. */
static void
check_equivalence(void)
{
	int array[5];
	int *pointer;
	int index;

	/* Fills the array with values that tell the elements apart. */
	for (index = 0; index < 5; index++)
		array[index] = (index + 1) * 10;
	pointer = array;
	index = 3;

	/* 6.3.2.1: a subscript expression is the same as the indirection of the sum of its operands. */
	C90_CHECK(array[index] == *(array + index));
	C90_CHECK(array[index] == 40);
	C90_CHECK(pointer[index] == *(pointer + index));

	/* 6.3.2.1: the sum is commutative, so the integer may come first. */
	C90_CHECK(index[array] == array[index]);
	C90_CHECK(2[array] == 30);
	C90_CHECK(index[pointer] == 40);
	C90_CHECK(*(index + array) == 40);

	/* 6.3.2.1: the address of a subscripted element is the pointer sum. */
	C90_CHECK(&array[index] == array + index);
	C90_CHECK(&array[0] == array);
	C90_CHECK(&index[array] == &array[index]);

	/* 6.3.2.1: an element is an lvalue, so it can be assigned and changed through the subscript. */
	array[1] = 99;
	C90_CHECK(array[1] == 99);
	array[1]++;
	C90_CHECK(*(array + 1) == 100);
	index[array] = 7;
	C90_CHECK(array[3] == 7);

	/* 6.3.2.1: a subscript on a pointer into the middle of an array may be negative while it stays inside. */
	pointer = &array[3];
	C90_CHECK(pointer[0] == 7);
	C90_CHECK(pointer[-1] == 30);
	C90_CHECK(pointer[-3] == 10);
	C90_CHECK(pointer[1] == 50);
}

/* Checks multidimensional arrays and their rows. */
static void
check_multidimensional(void)
{
	int matrix[3][4];
	int (*row)[4];
	int *cell;
	int line;
	int column;

	/* Fills the matrix with the row number times ten plus the column number. */
	for (line = 0; line < 3; line++) {
		for (column = 0; column < 4; column++)
			matrix[line][column] = line * 10 + column;
	}

	/* 6.3.2.1: a two-index subscript selects a row first, then an element of that row. */
	C90_CHECK(matrix[0][0] == 0);
	C90_CHECK(matrix[1][2] == 12);
	C90_CHECK(matrix[2][3] == 23);
	C90_CHECK(*(*(matrix + 1) + 2) == 12);
	C90_CHECK((*(matrix + 2))[3] == 23);
	C90_CHECK(2[matrix][1] == 21);

	/* 6.3.2.1: the first subscript gives an array of four ints, whose size is the row size. */
	C90_CHECK(sizeof matrix[0] == 4 * sizeof(int));
	C90_CHECK(sizeof matrix == 12 * sizeof(int));
	C90_CHECK(sizeof matrix / sizeof matrix[0] == 3);

	/* 6.3.2.1: a row becomes a pointer to its first element when it is used as a value. */
	cell = matrix[1];
	C90_CHECK(cell[3] == 13);
	C90_CHECK(cell == &matrix[1][0]);
	row = matrix + 2;
	C90_CHECK((*row)[0] == 20);
	C90_CHECK(row[0][1] == 21);
	C90_CHECK(row[-1][1] == 11);

	/* 6.3.2.1: the elements of an array of arrays are stored in order, row after row. */
	cell = &matrix[0][0];
	C90_CHECK(cell[4] == 10);
	C90_CHECK(cell[11] == 23);
	C90_CHECK(&matrix[1][0] == &matrix[0][0] + 4);
}

/* Checks subscripts of different kinds of arrays and pointers. */
static void
check_kinds(void)
{
	static char letters[] = "hello";
	char *text;
	int *pointers_target[2];
	int *pointers[2];
	int first;
	int second;
	unsigned char small_index;
	long long_index;

	/* Gives the pointers and the narrow indices values. */
	text = letters;
	first = 5;
	second = 6;
	pointers_target[0] = &first;
	pointers_target[1] = &second;
	pointers[0] = &first;
	pointers[1] = &second;
	small_index = 2;
	long_index = 4;

	/* 6.3.2.1: an index may have any integer type. */
	C90_CHECK(letters[small_index] == 'l');
	C90_CHECK(letters[long_index] == 'o');
	C90_CHECK(text[small_index + 1] == 'l');
	C90_CHECK(small_index[letters] == 'l');

	/* 6.3.2.1: a string literal is an array, so it can be subscripted directly. */
	C90_CHECK("abc"[1] == 'b');
	C90_CHECK(3["abc"] == '\0');

	/* 6.3.2.1: an array of pointers is subscripted to a pointer, which is dereferenced for the object. */
	C90_CHECK(*pointers[0] == 5);
	C90_CHECK(*pointers[1] == 6);
	C90_CHECK(pointers[1] == pointers_target[1]);
	*pointers[0] = 50;
	C90_CHECK(first == 50);

	/* 6.3.2.1: an array of structures is subscripted to a structure, whose members are then selected. */
	C90_CHECK(entries[0].key == 1);
	C90_CHECK(entries[2].letter == 'c');
	C90_CHECK(entries[1].key + entries[1].letter == 2 + 'b');
	C90_CHECK(&entries[2] - &entries[0] == 2);
	C90_CHECK(sizeof entries / sizeof entries[0] == 3);
	entries[0].key = 9;
	C90_CHECK(entries[0].key == 9);
	entries[0].key = 1;
}

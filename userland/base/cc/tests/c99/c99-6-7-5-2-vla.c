/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: variable length arrays.
 *
 * Clauses: 6.7.5.2, 6.5.3.4.
 *
 * Procedure referenced: the size expression of an array that is not an
 * integer constant expression is evaluated each time the declaration is
 * reached, and the size of that instance of the array never changes.  An
 * array whose element type is itself a variable length array is a variable
 * length array, even when its own length is a constant (6.7.5.2p4).  The
 * operand of sizeof is evaluated when its type is a variable length array
 * (6.5.3.4p2).  Leaving the scope of a variable length array, by any jump
 * or by the end of the block, releases it.
 */

#include <stddef.h>

#include "c99check.h"

/* Checks the size and the elements of one-dimensional arrays and the evaluation of sizeof. */
static void check_one_dimension(void);

/* Checks arrays of arrays, and the array whose element type is a variable length array. */
static void check_two_dimensions(void);

/* Checks the sizes that are fixed when the declaration is reached. */
static void check_size_fixed_at_declaration(void);

/* Checks pointers to variable length arrays, typedef names and the static pointer of the standard. */
static void check_pointers_and_typedefs(void);

/* Checks arrays that are parameters, with the size parameters, the star and the other bracket forms. */
static void check_parameters(void);

/* Checks arrays in blocks that are entered more than once. */
static void check_blocks(void);

/* Checks that leaving the scope of the arrays by a jump gives the storage back, 100000 times. */
static void check_release(void);

/* Returns the size of the array of the example of 6.5.3.4, which is known at run time. */
static size_t fsize3(int n);

/* Returns the sum of an array parameter whose size is another parameter. */
static int total(int n, int values[n]);

/* Returns the sum of an array parameter that was first declared with a star. */
static int star_sum(int n, int values[*]);

/* Returns the sum of a matrix whose row length is a parameter, and checks the adjusted types. */
static int matrix_sum(int rows, int cols, int m[rows][cols]);

/* Returns the sum of rows passed as a pointer to arrays of a run time length. */
static int pointer_matrix_sum(int cols, int (*rows)[cols], int count);

/* Returns the sum of the three elements that the call must provide. */
static int first_three(int values[static 3]);

/* Returns the elements of a parameter whose brackets hold a qualifier. */
static int qualified(int values[const 2]);

/* Returns the size of an array parameter, which is the size of a pointer. */
static size_t parameter_size(int n, int values[n]);

/* Returns a sum that needs a variable length array of the size asked. */
static int fill_and_sum(int count);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_one_dimension();
	check_two_dimensions();
	check_size_fixed_at_declaration();
	check_pointers_and_typedefs();
	check_parameters();
	check_blocks();
	check_release();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-7-5-2-vla");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the size and the elements of one-dimensional arrays and the evaluation of sizeof. */
static void
check_one_dimension(void)
{
	int n;
	int i;
	int sum;
	size_t size;
	size_t length;

	/* 6.7.5.2: the length is a value known at run time, and the elements can be written and read. */
	n = 5;
	int a[n];
	sum = 0;
	for (i = 0; i < n; i++)
		a[i] = i * i;
	for (i = 0; i < n; i++)
		sum += a[i];
	C99_CHECK(sum == 0 + 1 + 4 + 9 + 16);

	/* 6.5.3.4p2: the size of a variable length array is computed at run time. */
	C99_CHECK(sizeof a == 5 * sizeof(int));
	C99_CHECK(sizeof(a) / sizeof(a[0]) == 5);
	C99_CHECK(&a[3] == a + 3);

	/* 6.5.3.4 example 3: the size depends on the argument of the call, and it is 13 for 10 and 3. */
	C99_CHECK(fsize3(10) == 13);
	C99_CHECK(fsize3(0) == 3);

	/* 6.5.3.4p2: the size of a type name that names a variable length array is computed at run time as well. */
	n = 7;
	C99_CHECK(sizeof(int[n]) == 7 * sizeof(int));
	C99_CHECK(sizeof(char[n + 1]) == 8);

	/* 6.5.3.4p2: when the type is a variable length array the operand is evaluated, so the side effect happens. */
	n = 3;
	size = sizeof(char[n++]);
	C99_CHECK(size == 3);
	C99_CHECK(n == 4);

	/* 6.7.5.2p5: the size expression of a declaration is evaluated when the declaration is reached, once. */
	n = 3;
	int counted[n++];
	length = sizeof counted / sizeof counted[0];
	C99_CHECK(length == 3);
	C99_CHECK(n == 4);

	/* 6.7.5.2p1: the elements of two arrays declared one after the other are separate objects. */
	n = 4;
	int first[n];
	int second[n];
	for (i = 0; i < n; i++) {
		first[i] = 100 + i;
		second[i] = 200 + i;
	}
	C99_CHECK(first[0] == 100);
	C99_CHECK(first[3] == 103);
	C99_CHECK(second[0] == 200);
	C99_CHECK(second[3] == 203);
	C99_CHECK(first != second);

	/* 6.7.5.2p1: the length can be given by an expression, and the type of the length can be any integer type. */
	size_t unsigned_length = 6;
	char text[unsigned_length + 2];
	C99_CHECK(sizeof text == 8);
}

/* Checks arrays of arrays, and the array whose element type is a variable length array. */
static void
check_two_dimensions(void)
{
	int rows;
	int cols;
	int i;
	int j;
	int bad;
	size_t whole;

	/* 6.7.5.2: both lengths may be run time values. */
	rows = 3;
	cols = 4;
	int m[rows][cols];
	bad = 0;
	for (i = 0; i < rows; i++)
		for (j = 0; j < cols; j++)
			m[i][j] = i * 10 + j;
	for (i = 0; i < rows; i++)
		for (j = 0; j < cols; j++)
			if (m[i][j] != i * 10 + j)
				bad++;
	C99_CHECK(bad == 0);
	C99_CHECK(m[2][3] == 23);

	/* 6.5.3.4p2: the size of the whole array is the product of the lengths, and the size of a row is one length. */
	C99_CHECK(sizeof m == 3 * 4 * sizeof(int));
	C99_CHECK(sizeof m[0] == 4 * sizeof(int));
	C99_CHECK(sizeof m[1][1] == sizeof(int));

	/* 6.5.2.1: the rows follow each other, so a row starts one row length after the previous one. */
	C99_CHECK(&m[1][0] - &m[0][0] == 4);
	C99_CHECK((char *)m[2] - (char *)m[0] == 2 * 4 * (long)sizeof(int));
	C99_CHECK(&m[2][1] == &m[0][0] + 9);

	/* 6.7.5.2p4: a row length that is a constant is not a variable length array, but the array of rows is. */
	int part[rows][4];
	C99_CHECK(sizeof part == 3 * 4 * sizeof(int));
	C99_CHECK(sizeof part[0] == 4 * sizeof(int));
	part[2][3] = 8;
	C99_CHECK(part[2][3] == 8);

	/* 6.7.5.2p4: an array with a constant length of elements that are variable length arrays is a variable length array. */
	cols = 4;
	int w[3][cols];
	cols = 9;
	C99_CHECK(sizeof w == 3 * 4 * sizeof(int));
	C99_CHECK(sizeof w[0] == 4 * sizeof(int));
	w[2][3] = 5;
	C99_CHECK(w[2][3] == 5);
	C99_CHECK(&w[1][0] - &w[0][0] == 4);

	/* 6.5.3.4p2: the operand is evaluated, so the side effect in the length of the elements happens. */
	cols = 2;
	whole = sizeof(int[3][cols++]);
	C99_CHECK(whole == 3 * 2 * sizeof(int));
	C99_CHECK(cols == 3);

	/* 6.5.3.4p2: with a constant size and a constant element size the operand is not evaluated. */
	cols = 5;
	whole = sizeof(int[3][4]);
	C99_CHECK(whole == 3 * 4 * sizeof(int));
	C99_CHECK(cols == 5);
}

/* Checks the sizes that are fixed when the declaration is reached. */
static void
check_size_fixed_at_declaration(void)
{
	int n;
	int saved;

	/* 6.7.5.2p5: the size of an instance does not change during its lifetime, even when the length variable does. */
	n = 5;
	saved = n;
	int a[n];
	n = 9;
	C99_CHECK(sizeof a == (size_t)saved * sizeof(int));
	C99_CHECK(sizeof a / sizeof a[0] == 5);

	/* 6.7.5.2p5: the next declaration that is reached uses the value of the length variable at that time. */
	int b[n];
	C99_CHECK(sizeof b / sizeof b[0] == 9);
	a[4] = 1;
	b[8] = 2;
	C99_CHECK(a[4] == 1);
	C99_CHECK(b[8] == 2);

	/* 6.7.5.2p5: a variable length array of structures has the size of the structures times the length. */
	n = 3;
	struct item {
		int id;
		char tag;
	} items[n];
	items[0].id = 10;
	items[2].id = 30;
	items[2].tag = 'z';
	C99_CHECK(sizeof items == 3 * sizeof(struct item));
	C99_CHECK(items[0].id == 10);
	C99_CHECK(items[2].id == 30);
	C99_CHECK(items[2].tag == 'z');
}

/* Checks pointers to variable length arrays, typedef names and the static pointer of the standard. */
static void
check_pointers_and_typedefs(void)
{
	int n;
	int fixed[5];

	/* 6.7.5.2: a pointer to a variable length array steps by the whole array. */
	n = 5;
	int row_array[n];
	int (*row_pointer)[n] = &row_array;
	(*row_pointer)[1] = 3;
	C99_CHECK(row_array[1] == 3);
	C99_CHECK(sizeof(*row_pointer) == 5 * sizeof(int));
	C99_CHECK((char *)(row_pointer + 1) - (char *)row_pointer == 5 * (long)sizeof(int));

	/* 6.7.5.2p6: an array of a run time length is compatible with the array of a constant length of the same value. */
	int (*fixed_view)[n] = &fixed;
	(*fixed_view)[2] = 9;
	C99_CHECK(fixed[2] == 9);

	/* 6.7.5.2 example 4: a static object may be a pointer to a variable length array, but not the array itself. */
	n = 5;
	static int (*static_row)[n];
	int (*auto_pointer)[n] = &fixed;
	static_row = &fixed;
	C99_CHECK(auto_pointer == static_row);
	C99_CHECK(sizeof(*static_row) == 5 * sizeof(int));

	/* 6.7.5.2 example 4: the typedef name of a variable length array is allowed at block scope. */
	n = 3;
	typedef int row_type[n];
	n = 10;
	row_type r;
	r[2] = 7;
	C99_CHECK(sizeof r == 3 * sizeof(int));
	C99_CHECK(sizeof(row_type) == 3 * sizeof(int));
	C99_CHECK(r[2] == 7);

	/* 6.7.5.2p5: the size of the typedef name is fixed at its declaration, and two objects of it have the same size. */
	row_type s;
	C99_CHECK(sizeof s == sizeof r);
}

/* Checks arrays that are parameters, with the size parameters, the star and the other bracket forms. */
static void
check_parameters(void)
{
	int values[4];
	int grid[2][3];
	int longer[5];
	int i;
	int j;

	/* Gives the arrays known contents. */
	for (i = 0; i < 4; i++)
		values[i] = i + 1;
	for (i = 0; i < 2; i++)
		for (j = 0; j < 3; j++)
			grid[i][j] = i * 3 + j + 1;
	for (i = 0; i < 5; i++)
		longer[i] = 1 << i;

	/* 6.7.5.3p7: a parameter with a length is adjusted to a pointer, and the length is used for nothing but the type. */
	C99_CHECK(total(4, values) == 10);
	C99_CHECK(parameter_size(4, values) == sizeof(int *));

	/* 6.7.5.2p4: a star in the declaration that is not a definition stands for a length that is not known. */
	C99_CHECK(star_sum(4, values) == 10);

	/* 6.7.5.3p7: a matrix parameter is adjusted to a pointer to an array of the run time row length. */
	C99_CHECK(matrix_sum(2, 3, grid) == 21);
	C99_CHECK(pointer_matrix_sum(3, grid, 2) == 21);

	/* 6.7.5.3p7: the keyword static promises that the argument has at least that many elements. */
	C99_CHECK(first_three(values) == 6);
	C99_CHECK(first_three(longer) == 7);

	/* 6.7.5.3p7: a qualifier in the brackets qualifies the pointer that the parameter is adjusted to. */
	C99_CHECK(qualified(values) == 3);
}

/* Checks arrays in blocks that are entered more than once. */
static void
check_blocks(void)
{
	int i;
	int bytes;
	int combined;
	int k;
	int n;

	/* 6.7.5.2p5: each time the block is entered the length is evaluated again, so each pass has its own size. */
	bytes = 0;
	for (i = 1; i <= 5; i++) {
		int triangle[i];

		triangle[i - 1] = i;
		bytes += (int)sizeof triangle;
	}
	C99_CHECK(bytes == (1 + 2 + 3 + 4 + 5) * (int)sizeof(int));

	/* 6.8.4.2: an array declared in a block inside a case is allowed, because the jump does not enter its scope. */
	combined = 0;
	n = 4;
	for (k = 0; k < 3; k++) {
		switch (k) {
		case 0: {
			int zero_case[n];

			zero_case[0] = 1;
			combined += zero_case[0];
			break;
		}
		case 1: {
			int one_case[n * 2];

			one_case[7] = 20;
			combined += one_case[7];
			break;
		}
		default:
			combined += 300;
			break;
		}
	}
	C99_CHECK(combined == 321);

	/* 6.2.4: the function that declares the array returns the result and the array does not outlive the call. */
	C99_CHECK(fill_and_sum(4) == 0 + 1 + 2 + 3);
	C99_CHECK(fill_and_sum(1) == 0);
	C99_CHECK(fill_and_sum(100) == 4950);

	/* 6.7.5.2p1: a large array of bytes can be used from its first to its last element. */
	n = 65536;
	unsigned char big[n];
	big[0] = 1;
	big[n - 1] = 2;
	C99_CHECK(big[0] == 1);
	C99_CHECK(big[65535] == 2);
	C99_CHECK(sizeof big == 65536);
}

/* Checks that leaving the scope of the arrays by a jump gives the storage back, 100000 times. */
static void
check_release(void)
{
	int iteration;
	int total_ones;
	int size;

	/*
	 * 6.8.6.1p1: a jump out of the scope of a variable length array releases it.  Every pass makes an
	 * array of more than four thousand bytes, so 100000 passes need hundreds of megabytes unless the
	 * storage is given back at each jump.
	 */
	iteration = 0;
	total_ones = 0;
again:
	{
		size = 1024 + (iteration & 7);
		int vla[size];

		vla[0] = iteration;
		vla[size - 1] = 1;
		total_ones += vla[size - 1];
		iteration++;
		if (iteration < 100000)
			goto again;
	}
	C99_CHECK(iteration == 100000);
	C99_CHECK(total_ones == 100000);

	/* 6.8.6.1p1: a forward jump out of the scope releases it as well. */
	total_ones = 0;
	for (iteration = 0; iteration < 100000; iteration++) {
		{
			size = 1024 + (iteration & 15);
			int vla[size];

			vla[size - 1] = 2;
			total_ones += vla[size - 1];
			goto leave;
		}
leave:
		;
	}
	C99_CHECK(total_ones == 200000);

	/* 6.8.6.2 and 6.8.6.3: continue and break leave the scope of the array of the loop body too. */
	total_ones = 0;
	for (iteration = 0; iteration < 100000; iteration++) {
		size = 1024 + (iteration & 3);
		int vla[size];

		vla[0] = 1;
		if (iteration & 1)
			continue;
		total_ones += vla[0];
	}
	C99_CHECK(total_ones == 50000);
	iteration = 0;
	while (1) {
		size = 2048;
		int vla[size];

		vla[0] = iteration;
		if (++iteration == 100000)
			break;
	}
	C99_CHECK(iteration == 100000);
}

/* Returns the size of the array of the example of 6.5.3.4, which is known at run time. */
static size_t
fsize3(
	int n)
{
	/* The array has a length that depends on the argument. */
	char b[n + 3];

	/* The sizeof operator is evaluated at run time. */
	return sizeof b;
}

/* Returns the sum of an array parameter whose size is another parameter. */
static int
total(
	int n,
	int values[n])
{
	int sum;
	int i;

	/* Adds up every element. */
	sum = 0;
	for (i = 0; i < n; i++)
		sum += values[i];

	/* Hands over the sum. */
	return sum;
}

/* Returns the sum of an array parameter that was first declared with a star. */
static int
star_sum(
	int n,
	int values[n])
{
	/* The star of the declaration and the length of the definition declare the same function. */
	return total(n, values);
}

/* Returns the sum of a matrix whose row length is a parameter, and checks the adjusted types. */
static int
matrix_sum(
	int rows,
	int cols,
	int m[rows][cols])
{
	int sum;
	int i;
	int j;

	/* The parameter is a pointer, so its size is the size of a pointer, and an element of it is a whole row. */
	sum = 0;
	if (sizeof m != sizeof(int *))
		return -1;
	if (sizeof m[0] != (size_t)cols * sizeof(int))
		return -2;

	/* Adds up every element. */
	for (i = 0; i < rows; i++)
		for (j = 0; j < cols; j++)
			sum += m[i][j];

	/* Hands over the sum. */
	return sum;
}

/* Returns the sum of rows passed as a pointer to arrays of a run time length. */
static int
pointer_matrix_sum(
	int cols,
	int (*rows)[cols],
	int count)
{
	int sum;
	int i;
	int j;

	/* Adds up every element, stepping by whole rows. */
	sum = 0;
	for (i = 0; i < count; i++)
		for (j = 0; j < cols; j++)
			sum += rows[i][j];

	/* Hands over the sum. */
	return sum;
}

/* Returns the sum of the three elements that the call must provide. */
static int
first_three(
	int values[static 3])
{
	/* Reads the three elements that the caller promised. */
	return values[0] + values[1] + values[2];
}

/* Returns the elements of a parameter whose brackets hold a qualifier. */
static int
qualified(
	int values[const 2])
{
	/* The qualifier makes the pointer const, and the elements are read through it. */
	return values[0] + values[1];
}

/* Returns the size of an array parameter, which is the size of a pointer. */
static size_t
parameter_size(
	int n,
	int values[n])
{
	/* The array parameter was adjusted to a pointer. */
	return sizeof values;
}

/* Returns a sum that needs a variable length array of the size asked. */
static int
fill_and_sum(
	int count)
{
	int sum;
	int i;

	/* Makes the array of the length asked, and fills it with its own indexes. */
	int indexes[count];

	for (i = 0; i < count; i++)
		indexes[i] = i;

	/* Adds up every element. */
	sum = 0;
	for (i = 0; i < count; i++)
		sum += indexes[i];

	/* Hands over the sum. */
	return sum;
}

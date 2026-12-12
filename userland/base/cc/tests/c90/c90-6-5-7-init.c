/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: initialization.
 *
 * Clauses: 6.5.7.
 */

#include <stddef.h>

#include "c90check.h"

/* A structure initialized member by member in several ways. */
struct point {
	int x;
	int y;
};

/* A structure with an array, a nested structure and a pointer, to show the elision of braces. */
struct shape {
	int id;
	int corners[3];
	struct point origin;
	const char *label;
	double scale;
};

/* A union whose first member is the one an initializer sets. */
union choice {
	int integer;
	char bytes[8];
	double real;
};

/* A structure that holds a union as a member, with its own initializer inside. */
struct tagged {
	int kind;
	union choice value;
};

/* An array of structures with initializers of partial and full forms, at file scope. */
static struct point points[4] = { { 1, 2 }, { 3 }, 5, 6 };

/* A two-dimensional array fully braced, at file scope. */
static int braced[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };

/* The same two-dimensional array with no inner braces, at file scope. */
static int flat[2][3] = { 1, 2, 3, 4, 5, 6 };

/* A two-dimensional array of which only the start of each row is given. */
static int partial[3][3] = { { 1 }, { 2, 3 }, { 4 } };

/* An object of static duration with no initializer, so zero. */
static struct shape zero_shape;

/* An array whose size comes from the initializer. */
static int sized_by_initializer[] = { 7, 8, 9, 10, 11 };

/* A character array whose size comes from the string that initializes it. */
static char text[] = "hello";

/* A character array exactly the size of its string, with no room for the terminating null. */
static char exact[5] = "abcde";

/* A character array larger than its string, so the rest is zero. */
static char padded[8] = "abc";

/* An array of character arrays, each initialized by a string. */
static char words[3][5] = { "one", "two", "four" };

/* A wide character array whose size comes from its wide string. */
static wchar_t wide[] = L"wide";

/* A pointer to a string, initialized with the literal. */
static const char *pointer_text = "pointer";

/* A structure with every kind of member initialized at file scope. */
static struct shape shapes[2] = {
	{ 1, { 10, 20, 30 }, { 100, 200 }, "first", 1.5 },
	{ 2, { 40 }, { 300 }, "second" }
};

/* A union initialized through its first member. */
static union choice choice = { 77 };

/* A structure with a union member, whose union is initialized through its first member too. */
static struct tagged tagged = { 5, { 88 } };

/* A structure initialized with a trailing comma, which the grammar allows. */
static struct point trailing = { 1, 2, };

/* A scalar initialized with braces around its initializer. */
static int braced_scalar = { 42 };

/* An array of pointers and doubles initialized partially, with the rest null and zero. */
static const char *names[3] = { "a", "b" };

/* An array of doubles initialized partially, with the rest zero. */
static double reals[4] = { 1.5, 2.5 };

/* Checks the initializers of arrays and the elision of braces. */
static void check_arrays(void);

/* Checks the initializers of structures and unions. */
static void check_aggregates(void);

/* Checks the initializers of character arrays and strings. */
static void check_strings(void);

/* Checks the initializers of objects with static storage duration that are not given one. */
static void check_defaults(void);

/* Checks the initializers of automatic objects, which may use any expression for a scalar. */
static void check_automatic(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arrays();
	check_aggregates();
	check_strings();
	check_defaults();
	check_automatic();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-7-init");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the initializers of arrays and the elision of braces. */
static void
check_arrays(void)
{
	int index;
	int line;
	int column;

	/* 6.5.7: the initializers of a braced two-dimensional array fill the rows in order. */
	C90_CHECK(braced[0][0] == 1);
	C90_CHECK(braced[0][2] == 3);
	C90_CHECK(braced[1][0] == 4);
	C90_CHECK(braced[1][2] == 6);

	/* 6.5.7: with the inner braces left out the initializers fill the elements in memory order, the same result. */
	for (line = 0; line < 2; line++) {
		for (column = 0; column < 3; column++)
			C90_CHECK(flat[line][column] == braced[line][column]);
	}

	/* 6.5.7: an element that has no initializer in a braced list is zero, even when the later rows have some. */
	C90_CHECK(partial[0][0] == 1);
	C90_CHECK(partial[0][1] == 0);
	C90_CHECK(partial[0][2] == 0);
	C90_CHECK(partial[1][1] == 3);
	C90_CHECK(partial[1][2] == 0);
	C90_CHECK(partial[2][0] == 4);
	C90_CHECK(partial[2][2] == 0);

	/* 6.5.7: an array of unknown size takes the number of initializers as its size. */
	C90_CHECK(sizeof sized_by_initializer == 5 * sizeof(int));
	C90_CHECK(sized_by_initializer[4] == 11);

	/* 6.5.7: an array of structures can use full braces, partial braces and flat values together. */
	C90_CHECK(points[0].x == 1);
	C90_CHECK(points[0].y == 2);
	C90_CHECK(points[1].x == 3);
	C90_CHECK(points[1].y == 0);
	C90_CHECK(points[2].x == 5);
	C90_CHECK(points[2].y == 6);
	C90_CHECK(points[3].x == 0);
	C90_CHECK(points[3].y == 0);

	/* 6.5.7: an array of doubles and an array of pointers have the rest set to zero and to the null pointer. */
	C90_CHECK(reals[1] == 2.5);
	C90_CHECK(reals[2] == 0.0);
	C90_CHECK(reals[3] == 0.0);
	C90_CHECK(names[1][0] == 'b');
	C90_CHECK(names[2] == 0);

	/* 6.5.7: the initializers of an array may end with a comma, and an initializer of a scalar may be in braces. */
	index = braced_scalar;
	C90_CHECK(index == 42);
	C90_CHECK(trailing.x == 1);
	C90_CHECK(trailing.y == 2);
}

/* Checks the initializers of structures and unions. */
static void
check_aggregates(void)
{
	/* 6.5.7: the members of a structure are initialized in order, with nested braces for arrays and structures. */
	C90_CHECK(shapes[0].id == 1);
	C90_CHECK(shapes[0].corners[0] == 10);
	C90_CHECK(shapes[0].corners[2] == 30);
	C90_CHECK(shapes[0].origin.x == 100);
	C90_CHECK(shapes[0].origin.y == 200);
	C90_CHECK(shapes[0].label[0] == 'f');
	C90_CHECK(shapes[0].scale == 1.5);

	/* 6.5.7: the members after the last initializer, down to nested ones, are set to zero. */
	C90_CHECK(shapes[1].id == 2);
	C90_CHECK(shapes[1].corners[0] == 40);
	C90_CHECK(shapes[1].corners[1] == 0);
	C90_CHECK(shapes[1].corners[2] == 0);
	C90_CHECK(shapes[1].origin.x == 300);
	C90_CHECK(shapes[1].origin.y == 0);
	C90_CHECK(shapes[1].label[0] == 's');
	C90_CHECK(shapes[1].scale == 0.0);

	/* 6.5.7: a union is initialized through its first member, and a union member of a structure the same way. */
	C90_CHECK(choice.integer == 77);
	C90_CHECK(tagged.kind == 5);
	C90_CHECK(tagged.value.integer == 88);

	/* 6.5.7: the other bytes of a union initialized through its first member, an int, do not matter for that member. */
	C90_CHECK(sizeof(choice) == 8);
}

/* Checks the initializers of character arrays and strings. */
static void
check_strings(void)
{
	/* 6.5.7: a character array with no size takes the size of the string, with the terminating null. */
	C90_CHECK(sizeof text == 6);
	C90_CHECK(text[0] == 'h');
	C90_CHECK(text[4] == 'o');
	C90_CHECK(text[5] == '\0');

	/* 6.5.7: a character array exactly the size of the string has no terminating null. */
	C90_CHECK(sizeof exact == 5);
	C90_CHECK(exact[0] == 'a');
	C90_CHECK(exact[4] == 'e');

	/* 6.5.7: a character array larger than the string has the rest set to zero. */
	C90_CHECK(sizeof padded == 8);
	C90_CHECK(padded[2] == 'c');
	C90_CHECK(padded[3] == '\0');
	C90_CHECK(padded[7] == '\0');

	/* 6.5.7: an array of character arrays takes one string for each, the rest of each array being zero. */
	C90_CHECK(words[0][0] == 'o');
	C90_CHECK(words[0][3] == '\0');
	C90_CHECK(words[0][4] == '\0');
	C90_CHECK(words[1][2] == 'o');
	C90_CHECK(words[2][3] == 'r');
	C90_CHECK(words[2][4] == '\0');
	C90_CHECK(sizeof words == 15);

	/* 6.5.7: a wide character array takes its size and its values from a wide string. */
	C90_CHECK(sizeof wide == 5 * sizeof(wchar_t));
	C90_CHECK(wide[0] == L'w');
	C90_CHECK(wide[3] == L'e');
	C90_CHECK(wide[4] == 0);

	/* 6.5.7: a pointer to char initialized with a string points at its first character. */
	C90_CHECK(pointer_text[0] == 'p');
	C90_CHECK(pointer_text[6] == 'r');
	C90_CHECK(pointer_text[7] == '\0');
}

/* Checks the initializers of objects with static storage duration that are not given one. */
static void
check_defaults(void)
{
	static int block_scalar;
	static double block_real;
	static char block_array[3];
	static struct shape block_shape;
	static int *block_pointer;

	/* 6.5.7: an object of static storage duration without an initializer is zero in every member. */
	C90_CHECK(zero_shape.id == 0);
	C90_CHECK(zero_shape.corners[2] == 0);
	C90_CHECK(zero_shape.origin.y == 0);
	C90_CHECK(zero_shape.label == 0);
	C90_CHECK(zero_shape.scale == 0.0);

	/* 6.5.7: the same holds for static objects declared in a block, scalar and aggregate alike. */
	C90_CHECK(block_scalar == 0);
	C90_CHECK(block_real == 0.0);
	C90_CHECK(block_array[0] == 0);
	C90_CHECK(block_array[2] == 0);
	C90_CHECK(block_shape.id == 0);
	C90_CHECK(block_shape.label == 0);
	C90_CHECK(block_pointer == 0);
}

/* Checks the initializers of automatic objects, which may use any expression for a scalar. */
static void
check_automatic(void)
{
	int base = 10;
	int derived = base * 2 + 1;
	double real = derived / 2.0;
	int *pointer = &base;
	char letter = (char)('a' + 2);
	int array[4] = { 1, 2 };
	struct point point = { 3, 4 };
	struct point points_local[2] = { { 5, 6 } };
	char local_text[] = "local";
	char buffer[6] = "ab";
	struct shape shape = { 9, { 1, 2, 3 }, { 7, 8 }, "auto", 2.0 };
	union choice local_choice = { 31 };
	int matrix[2][2] = { { 1, 2 }, { 3, 4 } };

	/* 6.5.7: an automatic scalar may be initialized with any expression, including earlier objects. */
	C90_CHECK(base == 10);
	C90_CHECK(derived == 21);
	C90_CHECK(real == 10.5);
	C90_CHECK(*pointer == 10);
	C90_CHECK(letter == 'c');

	/* 6.5.7: an automatic aggregate takes a list of constant initializers, with the rest set to zero. */
	C90_CHECK(array[0] == 1);
	C90_CHECK(array[1] == 2);
	C90_CHECK(array[2] == 0);
	C90_CHECK(array[3] == 0);
	C90_CHECK(point.x == 3);
	C90_CHECK(point.y == 4);
	C90_CHECK(points_local[0].x == 5);
	C90_CHECK(points_local[1].x == 0);
	C90_CHECK(points_local[1].y == 0);
	C90_CHECK(matrix[1][0] == 3);

	/* 6.5.7: an automatic character array is initialized by a string, with the size and the zero padding. */
	C90_CHECK(sizeof local_text == 6);
	C90_CHECK(local_text[4] == 'l');
	C90_CHECK(buffer[0] == 'a');
	C90_CHECK(buffer[1] == 'b');
	C90_CHECK(buffer[2] == '\0');
	C90_CHECK(buffer[5] == '\0');

	/* 6.5.7: an automatic structure and union are initialized the same way as the static ones. */
	C90_CHECK(shape.id == 9);
	C90_CHECK(shape.corners[2] == 3);
	C90_CHECK(shape.origin.y == 8);
	C90_CHECK(shape.label[0] == 'a');
	C90_CHECK(shape.scale == 2.0);
	C90_CHECK(local_choice.integer == 31);
}

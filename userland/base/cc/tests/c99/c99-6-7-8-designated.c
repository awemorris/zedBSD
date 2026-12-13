/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: designated initializers.
 *
 * Clauses: 6.7.8.
 *
 * Procedure referenced: a designation makes the next initializer begin
 * with the subobject it names, and initialization then continues in order
 * with the subobject after it; an initializer for a subobject that was
 * initialized earlier overrides the earlier one; every subobject without an
 * initializer is initialized as an object of static storage duration.
 */

#include "c99check.h"

/* Names the indexes of the array of texts that the checks designate by an enumeration constant. */
enum color { RED, GREEN, BLUE };

/* A point in space whose members are initialized by name. */
struct point {
	int x;
	int y;
	int z;
};

/* A line between two points, which nests one aggregate in another. */
struct line {
	struct point from;
	struct point to;
};

/* A structure that holds an array and a scalar. */
struct pair_array {
	int a[3];
	int b;
};

/* A union whose members are initialized by name. */
union number {
	int i;
	float f;
	char c;
};

/* A structure that holds a union and a scalar around it. */
struct holder {
	int tag;
	union number value;
	int after;
};

/* A structure with bit-fields. */
struct bits {
	int low : 3;
	int high : 5;
};

/* A structure with a character array member. */
struct label {
	char text[6];
	int number;
};

/* The object whose address the static array of pointers holds. */
static int global_value;

/* A static array of pointers initialized by designators, which are address constants. */
static int *static_pointers[3] = { [2] = &global_value };

/* A static structure initialized by a designator, so the other members are zero. */
static struct point static_point = { .z = 3 };

/* Checks designators in arrays. */
static void check_arrays(void);

/* Checks the examples of the standard that use a designator to fill an array from both ends. */
static void check_both_ends(void);

/* Checks designators in arrays of arrays and in arrays of characters. */
static void check_nested_arrays(void);

/* Checks designators in structures. */
static void check_structures(void);

/* Checks designators in structures that nest other aggregates. */
static void check_nested_structures(void);

/* Checks designators in unions and in structures that hold unions. */
static void check_unions(void);

/* Checks the initializers that are not constants, the static initializers and the other members. */
static void check_other_members(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arrays();
	check_both_ends();
	check_nested_arrays();
	check_structures();
	check_nested_structures();
	check_unions();
	check_other_members();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-7-8-designated");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks designators in arrays. */
static void
check_arrays(void)
{
	int a[6] = { [4] = 29, [2] = 15 };
	int sparse[] = { [10] = 1 };
	int tail[] = { [5] = 1, 2, 3 };
	int back[] = { [2] = 1, [0] = 5, 6 };
	int over[3] = { 1, 2, 3, [1] = 20 };
	int again[2] = { [0] = 7, [0] = 8 };
	int computed[] = { [1 + 1] = 4, [2 * 2] = 9 };
	int trailing[3] = { [1] = 6, };
	const char *names[] = { [BLUE] = "blue", [RED] = "red", [GREEN] = "green" };

	/* 6.7.8p17: a designation starts the next initializer at the named element, and the others are zero. */
	C99_CHECK(sizeof(a) == 6 * sizeof(int));
	C99_CHECK(a[0] == 0);
	C99_CHECK(a[1] == 0);
	C99_CHECK(a[2] == 15);
	C99_CHECK(a[3] == 0);
	C99_CHECK(a[4] == 29);
	C99_CHECK(a[5] == 0);

	/* 6.7.8p22: the size of an array of unknown size is the largest designated index plus one. */
	C99_CHECK(sizeof(sparse) == 11 * sizeof(int));
	C99_CHECK(sparse[10] == 1);
	C99_CHECK(sparse[9] == 0);
	C99_CHECK(sparse[0] == 0);

	/* 6.7.8p17: the initializers after a designation continue with the following elements. */
	C99_CHECK(sizeof(tail) / sizeof(tail[0]) == 8);
	C99_CHECK(tail[4] == 0);
	C99_CHECK(tail[5] == 1);
	C99_CHECK(tail[6] == 2);
	C99_CHECK(tail[7] == 3);

	/* 6.7.8p22: the largest index decides the size, whatever the order of the designators. */
	C99_CHECK(sizeof(back) / sizeof(back[0]) == 3);
	C99_CHECK(back[0] == 5);
	C99_CHECK(back[1] == 6);
	C99_CHECK(back[2] == 1);

	/* 6.7.8p19: a later initializer for the same element overrides the earlier one. */
	C99_CHECK(sizeof(over) == 3 * sizeof(int));
	C99_CHECK(sizeof(again) == 2 * sizeof(int));
	C99_CHECK(over[0] == 1);
	C99_CHECK(over[1] == 20);
	C99_CHECK(over[2] == 3);
	C99_CHECK(again[0] == 8);
	C99_CHECK(again[1] == 0);

	/* 6.7.8p6: the index is an integer constant expression. */
	C99_CHECK(sizeof(computed) / sizeof(computed[0]) == 5);
	C99_CHECK(computed[2] == 4);
	C99_CHECK(computed[4] == 9);
	C99_CHECK(computed[3] == 0);

	/* 6.7.8p1: the list may end with a comma after a designated initializer. */
	C99_CHECK(sizeof(trailing) == 3 * sizeof(int));
	C99_CHECK(trailing[0] == 0);
	C99_CHECK(trailing[1] == 6);
	C99_CHECK(trailing[2] == 0);

	/* 6.7.8 example 9: an enumeration constant is an integer constant expression, so it designates an element. */
	C99_CHECK(sizeof(names) / sizeof(names[0]) == 3);
	C99_CHECK(names[RED][0] == 'r');
	C99_CHECK(names[GREEN][0] == 'g');
	C99_CHECK(names[BLUE][0] == 'b');
}

/* Checks the examples of the standard that use a designator to fill an array from both ends. */
static void
check_both_ends(void)
{
	int wide[12] = { 1, 3, 5, 7, 9, [12 - 5] = 8, 6, 4, 2, 0 };
	int exact[10] = { 1, 3, 5, 7, 9, [10 - 5] = 8, 6, 4, 2, 0 };
	int narrow[8] = { 1, 3, 5, 7, 9, [8 - 5] = 8, 6, 4, 2, 0 };

	/* 6.7.8 example 12: the sizes are the ones declared. */
	C99_CHECK(sizeof(wide) == 12 * sizeof(int));
	C99_CHECK(sizeof(exact) == 10 * sizeof(int));
	C99_CHECK(sizeof(narrow) == 8 * sizeof(int));

	/* 6.7.8 example 12: when the array is longer than ten, there are zero-valued elements in the middle. */
	C99_CHECK(wide[0] == 1);
	C99_CHECK(wide[4] == 9);
	C99_CHECK(wide[5] == 0);
	C99_CHECK(wide[6] == 0);
	C99_CHECK(wide[7] == 8);
	C99_CHECK(wide[8] == 6);
	C99_CHECK(wide[9] == 4);
	C99_CHECK(wide[10] == 2);
	C99_CHECK(wide[11] == 0);

	/* 6.7.8 example 12: when the array has ten elements, the two groups follow each other. */
	C99_CHECK(exact[4] == 9);
	C99_CHECK(exact[5] == 8);
	C99_CHECK(exact[6] == 6);
	C99_CHECK(exact[9] == 0);

	/* 6.7.8 example 12: when the array is shorter than ten, the second five override part of the first five. */
	C99_CHECK(narrow[0] == 1);
	C99_CHECK(narrow[1] == 3);
	C99_CHECK(narrow[2] == 5);
	C99_CHECK(narrow[3] == 8);
	C99_CHECK(narrow[4] == 6);
	C99_CHECK(narrow[5] == 4);
	C99_CHECK(narrow[6] == 2);
	C99_CHECK(narrow[7] == 0);
}

/* Checks designators in arrays of arrays and in arrays of characters. */
static void
check_nested_arrays(void)
{
	int m[2][3] = { [1] = { 7, 8 }, [0][2] = 4 };
	int m2[2][2] = { [0][1] = 5, 6 };
	char text[8] = { [1] = 'a', [3] = 'b' };
	char words[3][4] = { [1] = "ab", [2] = "cd" };
	struct point points[] = { [2].x = 5 };

	/* 6.7.8p18: a designator list may name an element of an element, and a braced list fills a whole row. */
	C99_CHECK(sizeof(m) == 2 * 3 * sizeof(int));
	C99_CHECK(sizeof(m2) == 2 * 2 * sizeof(int));
	C99_CHECK(sizeof(text) == 8);
	C99_CHECK(sizeof(words) == 3 * 4);
	C99_CHECK(m[0][0] == 0);
	C99_CHECK(m[0][1] == 0);
	C99_CHECK(m[0][2] == 4);
	C99_CHECK(m[1][0] == 7);
	C99_CHECK(m[1][1] == 8);
	C99_CHECK(m[1][2] == 0);

	/* 6.7.8p17: after a designated scalar the next initializer is for the next subobject, which is in the next row. */
	C99_CHECK(m2[0][0] == 0);
	C99_CHECK(m2[0][1] == 5);
	C99_CHECK(m2[1][0] == 6);
	C99_CHECK(m2[1][1] == 0);

	/* 6.7.8p17: a designator in an array of characters leaves the other characters zero. */
	C99_CHECK(text[0] == 0);
	C99_CHECK(text[1] == 'a');
	C99_CHECK(text[2] == 0);
	C99_CHECK(text[3] == 'b');
	C99_CHECK(text[7] == 0);

	/* 6.7.8p14: a string literal initializes a row of characters, and the rest of the row is zero. */
	C99_CHECK(words[0][0] == 0);
	C99_CHECK(words[0][3] == 0);
	C99_CHECK(words[1][0] == 'a');
	C99_CHECK(words[1][1] == 'b');
	C99_CHECK(words[1][2] == 0);
	C99_CHECK(words[1][3] == 0);
	C99_CHECK(words[2][0] == 'c');
	C99_CHECK(words[2][1] == 'd');

	/* 6.7.8p22: a designator may name a member of an element, and then the array has elements up to it. */
	C99_CHECK(sizeof(points) / sizeof(points[0]) == 3);
	C99_CHECK(points[2].x == 5);
	C99_CHECK(points[2].y == 0);
	C99_CHECK(points[0].x == 0);
	C99_CHECK(points[1].z == 0);
}

/* Checks designators in structures. */
static void
check_structures(void)
{
	struct point by_name = { .y = 2, .x = 1 };
	struct point following = { .y = 5, 6 };
	struct point overridden = { .x = 1, .x = 2 };
	struct point positional_then_named = { 1, 2, 3, .y = 20 };
	struct point only_last = { .z = 9 };
	struct label labelled = { .text = "hi", .number = 2 };
	struct pair_array pair = { .a = { 1, 2 }, .b = 9 };
	struct bits fields = { .high = 7 };

	/* 6.7.8p17: the order of the designators does not matter, and the member that is not named is zero. */
	C99_CHECK(by_name.x == 1);
	C99_CHECK(by_name.y == 2);
	C99_CHECK(by_name.z == 0);

	/* 6.7.8p17: the initializer after a designation is for the member that follows the designated one. */
	C99_CHECK(following.x == 0);
	C99_CHECK(following.y == 5);
	C99_CHECK(following.z == 6);

	/* 6.7.8p19: a later designator for the same member overrides the earlier initializer. */
	C99_CHECK(overridden.x == 2);
	C99_CHECK(overridden.y == 0);
	C99_CHECK(positional_then_named.x == 1);
	C99_CHECK(positional_then_named.y == 20);
	C99_CHECK(positional_then_named.z == 3);

	/* 6.7.8p21: the members before the designated one are zero as well. */
	C99_CHECK(only_last.x == 0);
	C99_CHECK(only_last.y == 0);
	C99_CHECK(only_last.z == 9);

	/* 6.7.8p14: a member of an array of characters may be designated and initialized by a string. */
	C99_CHECK(labelled.text[0] == 'h');
	C99_CHECK(labelled.text[1] == 'i');
	C99_CHECK(labelled.text[2] == 0);
	C99_CHECK(labelled.text[5] == 0);
	C99_CHECK(labelled.number == 2);

	/* 6.7.8p20: a member that is an array takes a braced list, and the elements that are left are zero. */
	C99_CHECK(pair.a[0] == 1);
	C99_CHECK(pair.a[1] == 2);
	C99_CHECK(pair.a[2] == 0);
	C99_CHECK(pair.b == 9);

	/* 6.7.8p17: a bit-field member can be designated, and the other bit-field is zero. */
	C99_CHECK(fields.high == 7);
	C99_CHECK(fields.low == 0);
}

/* Checks designators in structures that nest other aggregates. */
static void
check_nested_structures(void)
{
	struct line first = { .to.y = 9, .from = { .x = 3 } };
	struct line second = { .from.y = 2, 3, 4, 5, 6 };
	struct pair_array example_11[] = { [0].a = { 1 }, [1].a[0] = 2 };
	struct pair_array example_5[] = { { 1 }, 2 };

	/* 6.7.8p18: a designator list descends through the members, and a braced designation fills one member. */
	C99_CHECK(first.from.x == 3);
	C99_CHECK(first.from.y == 0);
	C99_CHECK(first.from.z == 0);
	C99_CHECK(first.to.x == 0);
	C99_CHECK(first.to.y == 9);
	C99_CHECK(first.to.z == 0);

	/* 6.7.8p17: after a designated member, the following initializers fill the next members, across the nested aggregates. */
	C99_CHECK(second.from.x == 0);
	C99_CHECK(second.from.y == 2);
	C99_CHECK(second.from.z == 3);
	C99_CHECK(second.to.x == 4);
	C99_CHECK(second.to.y == 5);
	C99_CHECK(second.to.z == 6);

	/* 6.7.8 example 11: designators give explicit initialization of the first element of an array member. */
	C99_CHECK(sizeof(example_11) / sizeof(example_11[0]) == 2);
	C99_CHECK(example_11[0].a[0] == 1);
	C99_CHECK(example_11[0].a[1] == 0);
	C99_CHECK(example_11[0].a[2] == 0);
	C99_CHECK(example_11[0].b == 0);
	C99_CHECK(example_11[1].a[0] == 2);
	C99_CHECK(example_11[1].a[1] == 0);
	C99_CHECK(example_11[1].a[2] == 0);
	C99_CHECK(example_11[1].b == 0);

	/* 6.7.8 example 5: the same array with an inconsistently bracketed list has the same two elements. */
	C99_CHECK(sizeof(example_5) / sizeof(example_5[0]) == 2);
	C99_CHECK(example_5[0].a[0] == 1);
	C99_CHECK(example_5[0].a[1] == 0);
	C99_CHECK(example_5[0].b == 0);
	C99_CHECK(example_5[1].a[0] == 2);
	C99_CHECK(example_5[1].a[1] == 0);
	C99_CHECK(example_5[1].b == 0);
}

/* Checks designators in unions and in structures that hold unions. */
static void
check_unions(void)
{
	union number as_float = { .f = 1.5f };
	union number as_char = { .c = 'x' };
	union number as_int = { .i = 42 };
	union number first_member = { 17 };
	struct holder held = { .value.f = 2.5f, .tag = 1 };
	struct holder following_union = { .value.c = 'q', 8 };

	/* 6.7.8 example 13: any member of a union can be initialized by a designator. */
	C99_CHECK(as_float.f == 1.5f);
	C99_CHECK(as_char.c == 'x');
	C99_CHECK(as_int.i == 42);

	/* 6.7.8p17: without a designator, the first named member of a union is initialized. */
	C99_CHECK(first_member.i == 17);

	/* 6.7.8p18: a designator list may go through a union member to one of its members. */
	C99_CHECK(held.value.f == 2.5f);
	C99_CHECK(held.tag == 1);
	C99_CHECK(held.after == 0);

	/* 6.7.8 footnote 130: after a union member is initialized the next object is the next member of the structure. */
	C99_CHECK(following_union.value.c == 'q');
	C99_CHECK(following_union.tag == 0);
	C99_CHECK(following_union.after == 8);
}

/* Checks the initializers that are not constants, the static initializers and the other members. */
static void
check_other_members(void)
{
	int base = 10;
	int built[3] = { [1] = base, [0] = base + 1 };
	struct point moved = { .y = base * 2, .x = base - 1 };

	/* 6.7.8p4 and p23: an object of automatic storage may take initializers that are not constants. */
	C99_CHECK(built[0] == 11);
	C99_CHECK(built[1] == 10);
	C99_CHECK(built[2] == 0);
	C99_CHECK(moved.x == 9);
	C99_CHECK(moved.y == 20);
	C99_CHECK(moved.z == 0);

	/* 6.7.8p4: the initializers of an object of static storage duration are constant, and an address is one. */
	C99_CHECK(static_pointers[0] == 0);
	C99_CHECK(static_pointers[1] == 0);
	C99_CHECK(static_pointers[2] == &global_value);
	C99_CHECK(static_point.x == 0);
	C99_CHECK(static_point.y == 0);
	C99_CHECK(static_point.z == 3);
}

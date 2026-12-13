/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: compound literals.
 *
 * Clauses: 6.5.2.5.
 *
 * A compound literal outside every function body has static storage
 * duration and constant initializers; inside a function body it has
 * automatic storage duration associated with the enclosing block, and its
 * initializers need not be constant.  The result is an lvalue.
 *
 * The braces of a compound literal do not protect the commas inside them
 * when the literal is an argument of a macro, so the checks that hold such
 * commas put their whole condition in one more pair of parentheses.
 */

#include "c99check.h"

/* A point in space whose members are written by position or by name. */
struct point {
	int x;
	int y;
	int z;
};

/* A line between two points. */
struct line {
	struct point from;
	struct point to;
};

/* A union whose member is chosen by a designator in the literal. */
union number {
	int i;
	float f;
};

/* A structure that holds one integer, used by the example of the single object in a scope. */
struct single {
	int i;
};

/* An array type given a name, so a compound literal can name its type with a typedef name. */
typedef int triple[3];

/* Points to the first element of an array that is a compound literal at file scope, which has static storage. */
static int *file_pointer = (int []){ 2, 4 };

/* Points to a read-only compound literal at file scope. */
static const float *file_floats = (const float []){ 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6 };

/* Points to a structure that is a compound literal at file scope. */
static struct point *file_point = &(struct point){ 4, 5, 6 };

/* Checks the literals at file scope. */
static void check_file_scope(void);

/* Checks the type, the size and the value of literals of the scalar, the array and the structure kinds. */
static void check_kinds(void);

/* Checks that the result of a compound literal is an lvalue and that the objects are modifiable. */
static void check_lvalue(void);

/* Checks the literals as arguments, as results and on the right of an assignment. */
static void check_use(void);

/* Checks the lifetime rules, with the example of the standard. */
static void check_lifetime(void);

/* Checks the character array literals of the example of the standard. */
static void check_strings(void);

/* Returns the sum of the squares of the differences, as the example of the standard passes two points. */
static int distance_squared(struct point from, struct point to);

/* Returns the same value from points passed by address. */
static int distance_squared_by_address(const struct point *from, const struct point *to);

/* Returns the sum of an array of integers. */
static int sum_ints(const int *values, int count);

/* Returns a structure that is made by a compound literal. */
static struct point make_point(void);

/* Returns 1 when the single object of the example is the one the pointers name. */
static int single_object_in_scope(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_file_scope();
	check_kinds();
	check_lvalue();
	check_use();
	check_lifetime();
	check_strings();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-5-2-5-compound");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the literals at file scope. */
static void
check_file_scope(void)
{
	/* 6.5.2.5 example 1: the pointer holds the address of the first of the two ints, whose values are 2 and 4. */
	C99_CHECK(file_pointer[0] == 2);
	C99_CHECK(file_pointer[1] == 4);

	/* 6.5.2.5p6: a literal outside a function has static storage duration, and it is not read-only. */
	file_pointer[0] = 20;
	C99_CHECK(file_pointer[0] == 20);
	file_pointer[0] = 2;
	C99_CHECK(file_pointer[0] == 2);

	/* 6.5.2.5 example 4: a read-only literal has the elements in the list. */
	C99_CHECK(file_floats[0] == 1.0f);
	C99_CHECK(file_floats[3] == 1000.0f);
	C99_CHECK(file_floats[6] == 1000000.0f);

	/* 6.5.2.5p6: the literal of a structure at file scope has the values of its list. */
	C99_CHECK(file_point->x == 4);
	C99_CHECK(file_point->y == 5);
	C99_CHECK(file_point->z == 6);
}

/* Checks the type, the size and the value of literals of the scalar, the array and the structure kinds. */
static void
check_kinds(void)
{
	int n;
	int a;
	int b;

	/* Gives the initializers values that are known only at run time. */
	n = 6;
	a = 1;
	b = 2;

	/* 6.5.2.5p4: a scalar type name with a braced initializer gives an unnamed object of that type. */
	C99_CHECK((int){5} == 5);
	C99_CHECK((double){1.5} == 1.5);
	C99_CHECK((char){'x'} == 'x');

	/* 6.5.2.5p5: an array of unknown size is completed by the list, and the literal has the completed type. */
	C99_CHECK((sizeof((int[]){1, 2, 3}) == 3 * sizeof(int)));
	C99_CHECK((sizeof((int[]){1, 2, 3, 4, 5}) == 5 * sizeof(int)));
	C99_CHECK(sizeof((int[5]){1}) == 5 * sizeof(int));

	/* 6.5.2.5p7: the rules for initializers apply, so the elements without an initializer are zero. */
	C99_CHECK((int[5]){1}[0] == 1);
	C99_CHECK((int[5]){1}[4] == 0);
	C99_CHECK((struct point){.y = 3}.x == 0);
	C99_CHECK((struct point){.y = 3}.y == 3);
	C99_CHECK((struct point){.y = 3}.z == 0);

	/* 6.5.2.5p4: the elements of an array literal can be indexed, and the literal decays to a pointer. */
	C99_CHECK(((int[]){1, 2, 3}[1] == 2));
	C99_CHECK((*((int[]){1, 2, 3} + 2) == 3));
	C99_CHECK(((triple){1, 2, 3}[2] == 3));
	C99_CHECK((sizeof((triple){1, 2, 3}) == 3 * sizeof(int)));

	/* 6.5.2.5p4: the members of a structure literal can be selected, by position or by designator. */
	C99_CHECK(((struct point){1, 2, 3}.y == 2));
	C99_CHECK(((struct point){.z = 9, .x = 1}.z == 9));
	C99_CHECK(((struct point){.z = 9, .x = 1}.x == 1));
	C99_CHECK(sizeof((struct point){0}) == sizeof(struct point));
	C99_CHECK(sizeof(struct point){0} == sizeof(struct point));

	/* 6.5.2.5p4: the aggregates can nest, and the nested ones follow the rules of 6.7.8. */
	C99_CHECK(((struct line){{1, 2, 3}, {.x = 4}}.to.x == 4));
	C99_CHECK(((struct line){{1, 2, 3}, {.x = 4}}.to.y == 0));
	C99_CHECK(((struct line){{1, 2, 3}, {.x = 4}}.from.z == 3));
	C99_CHECK(((struct point[]){{1, 2, 3}, {4, 5, 6}}[1].z == 6));
	C99_CHECK((sizeof((struct point[]){{1, 2, 3}, {4, 5, 6}}) == 2 * sizeof(struct point)));

	/* 6.5.2.5p4: a union literal is initialized by its designator. */
	C99_CHECK((union number){.f = 2.0f}.f == 2.0f);
	C99_CHECK((union number){7}.i == 7);

	/* 6.5.2.5p3: inside a function the initializers need not be constants. */
	C99_CHECK(((int[]){n, n + 1}[1] == 7));
	C99_CHECK(((struct point){a, b, a + b}.z == 3));
	C99_CHECK(((int *[]){&a, &b}[1] == &b));
}

/* Checks that the result of a compound literal is an lvalue and that the objects are modifiable. */
static void
check_lvalue(void)
{
	int *int_pointer;
	struct point *point_pointer;
	struct point copy;

	/* 6.5.2.5p5: the result is an lvalue, so its address can be taken and the object stored to. */
	int_pointer = &(int){5};
	C99_CHECK(*int_pointer == 5);
	*int_pointer = 6;
	C99_CHECK(*int_pointer == 6);

	/* 6.5.2.5p5: the structure literal is an lvalue too, and its members are modifiable. */
	point_pointer = &(struct point){1, 2, 3};
	point_pointer->y = 20;
	C99_CHECK(point_pointer->x == 1);
	C99_CHECK(point_pointer->y == 20);
	C99_CHECK(point_pointer->z == 3);

	/* 6.5.2.5p5: the member of a literal is an lvalue as well. */
	(struct point){0, 0, 0}.y = 1;

	/* 6.5.16: the literal can be assigned to, as a whole. */
	copy = (struct point){7, 8, 9};
	C99_CHECK(copy.x == 7);
	C99_CHECK(copy.z == 9);

	/* 6.5.2.5p6: the literal is built before the assignment, so it can use the old value of the object assigned. */
	copy = (struct point){copy.y, copy.x, copy.z};
	C99_CHECK(copy.x == 8);
	C99_CHECK(copy.y == 7);
	C99_CHECK(copy.z == 9);
}

/* Checks the literals as arguments, as results and on the right of an assignment. */
static void
check_use(void)
{
	struct point made;

	/* 6.5.2.5 example 3: a structure made by a literal can be passed by value without depending on the member order. */
	C99_CHECK((distance_squared((struct point){.x = 1, .y = 1}, (struct point){.x = 3, .y = 4}) == 13));

	/* 6.5.2.5 example 3: the addresses of the literals can be passed too. */
	C99_CHECK((distance_squared_by_address(&(struct point){.x = 1, .y = 1}, &(struct point){.x = 3, .y = 4}) == 13));

	/* 6.5.2.5p4: an array literal can be passed as a pointer to its first element. */
	C99_CHECK((sum_ints((int[]){1, 2, 3, 4}, 4) == 10));
	C99_CHECK((sum_ints((const int[]){10, 20}, 2) == 30));

	/* 6.8.6.4: a function can return a structure that a literal made. */
	made = make_point();
	C99_CHECK(made.x == 4);
	C99_CHECK(made.y == 5);
	C99_CHECK(made.z == 6);
}

/* Checks the lifetime rules, with the example of the standard. */
static void
check_lifetime(void)
{
	int total;
	int i;
	int *array_pointer;

	/* 6.5.2.5 example 8: each literal creates only one object in its scope, so the second pass reuses the object. */
	C99_CHECK(single_object_in_scope() == 1);

	/* 6.5.2.5 example 2: the literal in a function body has automatic storage, and its elements are initialized each time. */
	array_pointer = (int [2]){5};
	C99_CHECK(array_pointer[0] == 5);
	C99_CHECK(array_pointer[1] == 0);
	array_pointer = (int [2]){array_pointer[0] + 1};
	C99_CHECK(array_pointer[0] == 6);
	C99_CHECK(array_pointer[1] == 0);

	/* 6.5.2.5p6: the literal of a loop body is made each time the body is entered, with the value of that pass. */
	total = 0;
	for (i = 0; i < 4; i++) {
		int *pass = (int[]){i, i * 2};

		total += pass[1];
	}
	C99_CHECK(total == 12);
}

/* Checks the character array literals of the example of the standard. */
static void
check_strings(void)
{
	char *name;
	char *other;
	const char *read_only;

	/* 6.5.2.5 example 5: the literal of a char array with a string is an array of 16 chars. */
	C99_CHECK(sizeof((char []){"/tmp/fileXXXXXX"}) == 16);
	C99_CHECK(sizeof("/tmp/fileXXXXXX") == 16);

	/* 6.5.2.5 example 5: it has automatic storage and it is modifiable, unlike a string literal. */
	name = (char []){"/tmp/fileXXXXXX"};
	C99_CHECK(name[0] == '/');
	C99_CHECK(name[14] == 'X');
	C99_CHECK(name[15] == '\0');
	name[0] = 'Z';
	name[14] = 'Q';
	C99_CHECK(name[0] == 'Z');
	C99_CHECK(name[14] == 'Q');

	/* 6.5.2.5p8: literals that are not const-qualified are distinct objects. */
	other = (char []){"abc"};
	C99_CHECK(other != (char []){"abc"});
	C99_CHECK(other[0] == 'a');
	C99_CHECK(other[3] == '\0');

	/* 6.5.2.5 example 5: the const-qualified literal holds the characters of the string. */
	read_only = (const char []){"abc"};
	C99_CHECK(read_only[1] == 'b');
	C99_CHECK(read_only[3] == '\0');
	C99_CHECK(sizeof((const char []){"abc"}) == 4);
}

/* Returns the sum of the squares of the differences, as the example of the standard passes two points. */
static int
distance_squared(
	struct point from,
	struct point to)
{
	int dx;
	int dy;
	int dz;

	/* Computes the difference on each axis. */
	dx = to.x - from.x;
	dy = to.y - from.y;
	dz = to.z - from.z;

	/* Hands over the sum of the squares. */
	return dx * dx + dy * dy + dz * dz;
}

/* Returns the same value from points passed by address. */
static int
distance_squared_by_address(
	const struct point *from,
	const struct point *to)
{
	/* Reuses the version that takes the points by value. */
	return distance_squared(*from, *to);
}

/* Returns the sum of an array of integers. */
static int
sum_ints(
	const int *values,
	int count)
{
	int sum;
	int i;

	/* Adds up every element. */
	sum = 0;
	for (i = 0; i < count; i++)
		sum += values[i];

	/* Hands over the sum. */
	return sum;
}

/* Returns a structure that is made by a compound literal. */
static struct point
make_point(void)
{
	/* The literal is the value returned. */
	return (struct point){4, 5, 6};
}

/* Returns 1 when the single object of the example is the one the pointers name. */
static int
single_object_in_scope(void)
{
	struct single *p = 0;
	struct single *q;
	int j = 0;

again:
	q = p, p = &((struct single){ j++ });
	if (j < 2)
		goto again;

	/* Both passes named the same object, and the second pass stored 1 into it. */
	return p == q && q->i == 1;
}

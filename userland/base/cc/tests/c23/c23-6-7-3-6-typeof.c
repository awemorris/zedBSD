/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the typeof and typeof_unqual specifiers.
 *
 * Clauses: 6.7.3.6, 6.5.4.4, 6.7.4.
 *
 * The program follows EXAMPLE 1 to EXAMPLE 7 of 6.7.3.6.  A qualifier is
 * checked by the type of a pointer to the object, since the controlling
 * expression of a generic selection loses its top-level qualifiers.
 */

#include <stddef.h>
#include "c23check.h"

/* EXAMPLE 2: an object that is const and atomic. */
const _Atomic int purr = 0;

/* EXAMPLE 2: an object that is const. */
const int meow = 1;

/* EXAMPLE 2: an array of const pointers to const char. */
const char *const animals[] = {
	"aardvark",
	"bluejay",
	"catte",
};

/* EXAMPLE 7: a function whose result type is made with typeof. */
void f(int);

/* EXAMPLE 7: a function taking an argument and returning void. */
typeof(f(5)) g(double x);

/* EXAMPLE 7: a pointer to the function g. */
typeof(g) *h;

/* EXAMPLE 7: the conditional expression with a function and nullptr has a pointer type. */
typeof(true ? g : nullptr) k;

/* EXAMPLE 7: a function with a parameter declared with the type of an earlier parameter. */
void j(double A[5], typeof(A) *B);

/* EXAMPLE 7: an array of unknown size, completed later. */
extern typeof(double[]) D;

/* EXAMPLE 7: an array whose size comes from the initializer. */
typeof(D) C = { 0.7, 99 };

/* EXAMPLE 7: the completion of D. */
typeof(D) D = { 5, 8.9, 0.1, 99 };

/* EXAMPLE 7: an array that takes the completed type of D. */
typeof(D) E;

/* How many times g was called, to show that the operand of typeof is not evaluated. */
static int g_calls;

/* The value that g was last called with. */
static double g_last;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* EXAMPLE 5: returns the execution-time size of a variable length array type. */
static size_t vla_size(int n);

/* EXAMPLE 3: checks the sizes of the types of expressions with the arguments of main. */
static void check_main_sizes(int argc, char **argv);

/* EXAMPLE 4: returns a float value converted through the nested typeof specifiers. */
static int nested_cast(int argc);

/* Counts a call to an expression that appears only as the operand of typeof. */
static int counted(void);

/* Checks the examples with the type of an expression. */
static void check_expressions(void);

/* Checks the qualifiers kept by typeof and removed by typeof_unqual. */
static void check_qualifiers(void);

/* Checks that the operand is evaluated only for a variably modified type. */
static void check_evaluation(void);

/* Checks the types of arrays, functions and pointers named with typeof. */
static void check_derived_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;
	char *arguments[2];

	/* Runs each group of checks. */
	arguments[0] = nullptr;
	arguments[1] = nullptr;
	check_expressions();
	check_main_sizes(2, arguments);
	check_qualifiers();
	check_evaluation();
	check_derived_types();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-3-6-typeof");

	/* Ends with the status of the checks. */
	return status;
}

/* EXAMPLE 7: the function whose type is void(double). */
typeof(f(5)) g(double x)
{
	/* Records the call. */
	g_calls++;
	g_last = x;
}

/* The function f declared above, with the body that the program links. */
void f(int value)
{
	/* The value is not used. */
	(void)value;
}

/* EXAMPLE 7: the parameters of j are made with typeof. */
void j(double A[5], typeof(A) *B)
{
	/* The parameters are not used. */
	(void)A;
	(void)B;
}

/* EXAMPLE 5: returns the execution-time size of a variable length array type. */
static size_t
vla_size(int n)
{
	typedef char vla_type[n + 3];
	vla_type b;

	/* 6.7.3.6 EXAMPLE 5: the sizeof of the typeof is evaluated at execution time. */
	return sizeof(typeof_unqual(b));
}

/* EXAMPLE 4: returns a float value converted through the nested typeof specifiers. */
static int
nested_cast(int argc)
{
	float val;

	/* 6.7.3.6 EXAMPLE 4: the nested typeof specifiers name int, so the cast truncates. */
	val = 6.5f;
	return (typeof(typeof_unqual(typeof(argc))))val;
}

/* Counts a call to an expression that appears only as the operand of typeof. */
static int
counted(void)
{
	/* Counts the evaluation. */
	g_calls++;
	return 1;
}

/* Checks the examples with the type of an expression. */
static void
check_expressions(void)
{
	typeof(1 + 1) sum;
	typeof('p') character;
	typeof((char)'p') narrow;
	typeof("meow") text;
	typeof(2.5f) single;

	/* 6.7.3.6 EXAMPLE 1: typeof(1+1) is equivalent to int. */
	sum = 3;
	C23_CHECK(sum == 3);
	C23_CHECK(_Generic(sum, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(character, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(narrow, char: 1, default: 0) == 1);
	C23_CHECK(_Generic(single, float: 1, default: 0) == 1);

	/* 6.7.3.6 EXAMPLE 3: the sizeof of the typeof of a string literal is the size of the array. */
	C23_CHECK(sizeof(text) == sizeof(char[5]));
	C23_CHECK(sizeof(typeof("meow")) == sizeof("meow"));
	C23_CHECK(sizeof(typeof('p')) == sizeof(int));
	C23_CHECK(sizeof(typeof((char)'p')) == sizeof(char));

	/* 6.7.3.6 EXAMPLE 4: the cast through nested typeof specifiers is a cast to int. */
	C23_CHECK(nested_cast(1) == 6);

	/* 6.7.3.6 EXAMPLE 5: the sizeof is evaluated at execution time, so it follows the argument. */
	C23_CHECK(vla_size(10) == 13);
	C23_CHECK(vla_size(0) == 3);
	C23_CHECK(vla_size(97) == 100);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* EXAMPLE 3: checks the sizes of the types of expressions with the arguments of main. */
static void
check_main_sizes(int argc, char **argv)
{
	/* 6.7.3.6 EXAMPLE 3: typeof(argc) is int, and typeof(argv) is a pointer to a pointer to char. */
	C23_CHECK(sizeof(typeof(argc)) == sizeof(int));
	C23_CHECK(sizeof(typeof(argc)) == sizeof(argc));
	C23_CHECK(sizeof(typeof(argv)) == sizeof(char **));
	C23_CHECK(sizeof(typeof(argv)) == sizeof(argv));

	/* 6.7.3.6 EXAMPLE 3: the same for typeof_unqual. */
	C23_CHECK(sizeof(typeof_unqual('p')) == sizeof(int));
	C23_CHECK(sizeof(typeof_unqual((char)'p')) == sizeof(char));
	C23_CHECK(sizeof(typeof_unqual("meow")) == sizeof(char[5]));
	C23_CHECK(sizeof(typeof_unqual(argc)) == sizeof(argc));
	C23_CHECK(sizeof(typeof_unqual(argv)) == sizeof(argv));

	/* 6.7.3.6 footnote 145: a parameter declared as an array has the adjusted pointer type. */
	C23_CHECK(sizeof(typeof(argv)) == sizeof(void *));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the qualifiers kept by typeof and removed by typeof_unqual. */
static void
check_qualifiers(void)
{
	typeof_unqual(purr) plain_purr;
	typeof(_Atomic typeof(meow)) atomic_meow;
	typeof(animals) animals_array;
	typeof_unqual(animals) animals2_array;
	typeof_unqual(meow) plain_meow;
	typeof(meow) *meow_pointer;

	/* 6.7.3.6 EXAMPLE 2: typeof_unqual(purr) is int, with neither const nor _Atomic. */
	plain_purr = 4;
	plain_purr = plain_purr + 1;
	C23_CHECK(plain_purr == 5);
	C23_CHECK(_Generic(&plain_purr, int *: 1, default: 0) == 1);

	/* 6.7.3.6 EXAMPLE 2: typeof(_Atomic typeof(meow)) is const _Atomic int. */
	C23_CHECK(_Generic(&atomic_meow, const _Atomic int *: 1, default: 0) == 1);

	/* 6.7.3.6p5: the typeof operator preserves all qualifiers. */
	C23_CHECK(_Generic(&meow, const int *: 1, default: 0) == 1);
	meow_pointer = &meow;
	C23_CHECK(*meow_pointer == 1);
	C23_CHECK(_Generic(meow_pointer, const int *: 1, default: 0) == 1);

	/* 6.7.3.6 EXAMPLE 2: typeof(animals) is const char *const[3], and typeof_unqual(animals) is const char *[3]. */
	C23_CHECK(sizeof(animals_array) == 3 * sizeof(char *));
	C23_CHECK(sizeof(animals2_array) == 3 * sizeof(char *));
	C23_CHECK(_Generic(&animals_array[0], const char *const *: 1, default: 0) == 1);
	C23_CHECK(_Generic(&animals2_array[0], const char **: 1, default: 0) == 1);

	/* 6.7.3.6p5: the unqualified type can be assigned, which shows that the const qualifier is gone. */
	plain_meow = 9;
	plain_meow = plain_meow + 1;
	C23_CHECK(plain_meow == 10);
	animals2_array[0] = animals[0];
	animals2_array[1] = animals[1];
	animals2_array[2] = animals[2];
	C23_CHECK(animals2_array[2] == animals[2]);
	C23_CHECK(animals2_array[0][0] == 'a');
	C23_CHECK(animals2_array[1][0] == 'b');
	C23_CHECK(animals2_array[2][0] == 'c');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the operand is evaluated only for a variably modified type. */
static void
check_evaluation(void)
{
	int before;
	int count;
	size_t size;

	/* 6.7.3.6p4: when the type of the operand is not variably modified, the operand is not evaluated. */
	before = g_calls;
	size = sizeof(typeof(counted()));
	C23_CHECK(size == sizeof(int));
	C23_CHECK(g_calls == before);

	/* 6.7.3.6p4: the operand of typeof_unqual is not evaluated either. */
	size = sizeof(typeof_unqual(counted()));
	C23_CHECK(size == sizeof(int));
	C23_CHECK(g_calls == before);

	/* 6.7.3.6 EXAMPLE 7: g(5.0) in the operand is not called; calling g runs it once. */
	count = g_calls;
	g(2.5);
	C23_CHECK(g_calls == count + 1);
	C23_CHECK(g_last == 2.5);

	/* 6.7.3.6p4: a variably modified type makes the operand evaluated. */
	count = 3;
	before = g_calls;
	size = sizeof(typeof(int[count + counted()]));
	C23_CHECK(g_calls == before + 1);
	C23_CHECK(size == 4 * sizeof(int));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the types of arrays, functions and pointers named with typeof. */
static void
check_derived_types(void)
{
	typeof(typeof(const char *)[4]) y;
	typeof(g) *function_pointer;
	typeof(true ? g : nullptr) conditional_pointer;
	double array_five[5];
	typeof(array_five) *array_pointer;
	typeof(&array_five[0]) element_pointer;

	/* 6.7.3.6 EXAMPLE 6: typeof(const char *)[4] is an array of four pointers to const char, without array decay. */
	y[0] = "a";
	y[1] = "b";
	y[2] = "c";
	y[3] = "d";
	C23_CHECK(sizeof(y) == 4 * sizeof(const char *));
	C23_CHECK(y[3][0] == 'd');

	/* 6.7.3.6 EXAMPLE 7: g has the type void(double), h is a pointer to it, and so is k. */
	function_pointer = g;
	function_pointer(7.5);
	C23_CHECK(g_last == 7.5);
	h = g;
	h(8.5);
	C23_CHECK(g_last == 8.5);
	conditional_pointer = g;
	conditional_pointer(9.5);
	C23_CHECK(g_last == 9.5);
	k = nullptr;
	C23_CHECK(k == nullptr);
	C23_CHECK(_Generic(h, void (*)(double): 1, default: 0) == 1);
	C23_CHECK(_Generic(k, void (*)(double): 1, default: 0) == 1);

	/* 6.7.3.6 EXAMPLE 7: the parameter of j declared with typeof(A) has the type pointer to pointer to double. */
	element_pointer = array_five;
	j(array_five, &element_pointer);
	C23_CHECK(element_pointer == array_five);
	C23_CHECK(_Generic(j, void (*)(double *, double **): 1, default: 0) == 1);

	/* 6.7.3.6 EXAMPLE 7: C is double[2], D is completed to double[4], and E takes the completed type. */
	C23_CHECK(sizeof(C) == 2 * sizeof(double));
	C23_CHECK(C[0] == 0.7);
	C23_CHECK(C[1] == 99);
	C23_CHECK(sizeof(D) == 4 * sizeof(double));
	C23_CHECK(D[1] == 8.9);
	C23_CHECK(D[3] == 99);
	C23_CHECK(sizeof(E) == 4 * sizeof(double));
	array_pointer = &array_five;
	C23_CHECK(sizeof(*array_pointer) == 5 * sizeof(double));

	/* Records that this group of checks ran. */
	groups_run++;
}

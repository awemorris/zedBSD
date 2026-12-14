/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: storage-class specifiers in compound literals.
 *
 * Clauses: 6.5.3.6, 6.7.2.
 *
 * The expected values follow the standard's rule that a compound literal
 * with a storage-class specifier behaves as if the object were declared with
 * that specifier in the same scope.
 */

#include "c23check.h"

/* A structure used as the type of compound literals. */
struct point {
	int x;
	int y;
};

/* The file-scope pointer to a compound literal that has static storage duration. */
static int *file_scope_pointer = (int[]){2, 4};

/* The file-scope pointer to a compound literal that names static explicitly. */
static const int *file_scope_static = (static const int[]){7, 8, 9};

/* The file-scope pointer to a constexpr compound literal. */
static const struct point *file_scope_constexpr = &(constexpr struct point){5, 6};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Counts its calls through the static compound literal that holds the count. */
static int count_calls(void);

/* Returns the address of the static compound literal of the function. */
static int *address_of_static(void);

/* Checks the compound literals of file scope. */
static void check_file_scope(void);

/* Checks that the object of a static compound literal is created once. */
static void check_static(void);

/* Checks that the object of an automatic compound literal is created at each evaluation. */
static void check_automatic(void);

/* Checks the constexpr compound literal. */
static void check_constexpr(void);

/* Checks the thread_local and register compound literals. */
static void check_other_specifiers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_file_scope();
	check_static();
	check_automatic();
	check_constexpr();
	check_other_specifiers();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-5-3-6-compound-literal-storage");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its calls through the static compound literal that holds the count. */
static int
count_calls(void)
{
	int *count;

	/* 6.5.3.6p7: the static object is initialized once, so its value survives between the calls. */
	count = &(static int){0};
	(*count)++;
	return *count;
}

/* Returns the address of the static compound literal of the function. */
static int *
address_of_static(void)
{
	/* 6.5.3.6p7: the address of a static compound literal is the same at each evaluation. */
	return (static int[2]){10, 20};
}

/* Checks the compound literals of file scope. */
static void
check_file_scope(void)
{
	/* 6.5.3.6 EXAMPLE 2: a compound literal at file scope has static storage duration. */
	C23_CHECK(file_scope_pointer[0] == 2);
	C23_CHECK(file_scope_pointer[1] == 4);

	/* 6.5.3.6p8: the value is an lvalue, so the unnamed object can be changed. */
	file_scope_pointer[0] = 3;
	C23_CHECK(file_scope_pointer[0] == 3);

	/* 6.5.3.6p4: a file-scope compound literal with the static specifier is valid. */
	C23_CHECK(file_scope_static[0] == 7);
	C23_CHECK(file_scope_static[2] == 9);

	/* 6.5.3.6p7: a constexpr compound literal at file scope holds the values it was written with. */
	C23_CHECK(file_scope_constexpr->x == 5);
	C23_CHECK(file_scope_constexpr->y == 6);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the object of a static compound literal is created once. */
static void
check_static(void)
{
	int *first_address;
	int *second_address;

	/* 6.5.3.6p7: the initializer of a static compound literal is evaluated once, so the count goes up. */
	C23_CHECK(count_calls() == 1);
	C23_CHECK(count_calls() == 2);
	C23_CHECK(count_calls() == 3);

	/* 6.5.3.6p7: the static unnamed object is one object for every call. */
	first_address = address_of_static();
	second_address = address_of_static();
	C23_CHECK(first_address == second_address);
	C23_CHECK(first_address[0] == 10);
	C23_CHECK(first_address[1] == 20);

	/* 6.5.3.6p8: a change through the first address is seen through the second. */
	first_address[1] = 21;
	C23_CHECK(second_address[1] == 21);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the object of an automatic compound literal is created at each evaluation. */
static void
check_automatic(void)
{
	int i;
	int j;
	int *pointer;
	int sum;
	struct point *previous;
	struct point *current;

	/* 6.5.3.6p7: the initializer of an automatic compound literal is evaluated at each evaluation. */
	sum = 0;
	for (i = 0; i < 3; i++) {
		pointer = (int[2]){i, i + 10};
		sum += pointer[0] + pointer[1];
	}
	C23_CHECK(sum == 0 + 10 + 1 + 11 + 2 + 12);

	/* 6.5.3.6p6: with no specifier the object is automatic, and the subobjects without an initializer are zero. */
	pointer = (int[4]){5};
	C23_CHECK(pointer[0] == 5);
	C23_CHECK(pointer[1] == 0);
	C23_CHECK(pointer[3] == 0);

	/* 6.5.3.6 EXAMPLE 9: a compound literal creates only a single object in a given scope. */
	previous = 0;
	current = 0;
	j = 0;
again:
	previous = current;
	current = &((struct point){j++, 0});
	if (j < 2) {
		goto again;
	}
	C23_CHECK(current == previous);
	C23_CHECK(previous->x == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the constexpr compound literal. */
static void
check_constexpr(void)
{
	const struct point *pointer;
	const int *array;

	/* 6.5.3.6p7: a constexpr compound literal is initialized at translation time with its values. */
	pointer = &(constexpr struct point){3, 4};
	C23_CHECK(pointer->x == 3);
	C23_CHECK(pointer->y == 4);

	/* 6.5.3.6p7: its type is const-qualified, so an array of it has const elements. */
	array = (constexpr int[3]){1, 2, 3};
	C23_CHECK(array[0] == 1);
	C23_CHECK(array[2] == 3);
	C23_CHECK(_Generic(&(constexpr int){4}, const int *: 1, default: 0) == 1);

	/* 6.5.3.6p10: the value of a constexpr scalar compound literal is its initializer. */
	C23_CHECK((constexpr int){9} == 9);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the thread_local and register compound literals. */
static void
check_other_specifiers(void)
{
	int *thread_pointer;
	int *second_pointer;
	int register_value;

	/* 6.5.3.6p7: a thread_local compound literal behaves as an object declared thread_local at file scope. */
	thread_pointer = (static thread_local int[2]){30, 31};
	second_pointer = (static thread_local int[2]){30, 31};
	C23_CHECK(thread_pointer[0] == 30);
	C23_CHECK(thread_pointer[1] == 31);
	C23_CHECK(thread_pointer != second_pointer);

	/* 6.5.3.6p7: a register compound literal behaves as an object declared register; its value is read. */
	register_value = (register int){12};
	C23_CHECK(register_value == 12);
	register_value = (register struct point){13, 14}.y;
	C23_CHECK(register_value == 14);

	/* Records that this group of checks ran. */
	groups_run++;
}

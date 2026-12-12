/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: lvalues, void and pointer conversions.
 *
 * Clauses: 6.2.2.1, 6.2.2.2, 6.2.2.3.
 */

#include <stddef.h>

#include "c90check.h"

/* A structure whose members are modified through lvalues. */
struct pair {
	int first;
	int second;
};

/* Adds the integers of an array whose argument arrived as a pointer. */
static int sum_elements(int *elements, int count);

/* Returns its argument plus one; used through function designators and pointers. */
static int increment(int value);

/* A function that returns no value, to be called as a statement and cast to void. */
static void set_flag(int *flag);

/* Checks the conversion of arrays and functions to pointers, and the exceptions to it. */
static void check_decay(void);

/* Checks what makes a modifiable lvalue and what an lvalue can name. */
static void check_lvalues(void);

/* Checks the use of void as a type and in a cast. */
static void check_void(void);

/* Checks null pointers and the conversions of pointers to void and back. */
static void check_pointers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_decay();
	check_lvalues();
	check_void();
	check_pointers();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-2-2-other");

	/* Ends with the status of the checks. */
	return status;
}

/* Adds the integers of an array whose argument arrived as a pointer. */
static int
sum_elements(
	int *elements,
	int count)
{
	int index;
	int total;

	/* Adds the elements through the pointer the array became. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + elements[index];

	/* Reports the sum of the elements. */
	return total;
}

/* Returns its argument plus one; used through function designators and pointers. */
static int
increment(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* A function that returns no value, to be called as a statement and cast to void. */
static void
set_flag(
	int *flag)
{
	/* Stores the mark the caller looks for. */
	*flag = 1;
}

/* Checks the conversion of arrays and functions to pointers, and the exceptions to it. */
static void
check_decay(void)
{
	int array[4];
	int *first;
	int (*array_pointer)[4];
	int (*function)(int);
	int index;
	long difference;

	/* Fills the array and takes its address in the ways the conversions allow. */
	for (index = 0; index < 4; index++)
		array[index] = index + 1;
	first = array;
	array_pointer = &array;
	function = increment;

	/* 6.2.2.1: an array in an expression is converted to a pointer to its first element. */
	C90_CHECK(first == &array[0]);
	C90_CHECK(*first == 1);
	C90_CHECK(*(array + 2) == 3);
	C90_CHECK(sum_elements(array, 4) == 10);

	/* 6.2.2.1: the operand of sizeof is not converted, so it measures the whole array. */
	C90_CHECK(sizeof array == 4 * sizeof(int));
	C90_CHECK(sizeof array != sizeof first);

	/* 6.2.2.1: the operand of the unary & is not converted, so its address is the pointer to the array. */
	C90_CHECK((void *)array_pointer == (void *)array);
	C90_CHECK((*array_pointer)[3] == 4);
	difference = (char *)(array_pointer + 1) - (char *)array_pointer;
	C90_CHECK(difference == (long)sizeof array);

	/* 6.2.2.1: a string literal that is not an array initializer is converted to a pointer. */
	C90_CHECK(*"xyz" == 'x');
	C90_CHECK(*&"xyz"[1] == 'y');

	/* 6.2.2.1: a function designator is converted to a pointer to the function. */
	C90_CHECK(function == increment);
	C90_CHECK(function == &increment);
	C90_CHECK(function(4) == 5);
	C90_CHECK((*function)(4) == 5);
	C90_CHECK(increment(4) == 5);
	C90_CHECK((*increment)(4) == 5);
	C90_CHECK((&increment)(4) == 5);
}

/* Checks what makes a modifiable lvalue and what an lvalue can name. */
static void
check_lvalues(void)
{
	int value;
	int *pointer;
	int array[3];
	struct pair pair;
	struct pair *pair_pointer;
	char text[4];

	/* Gives the objects the lvalues below name. */
	value = 1;
	pointer = &value;
	array[0] = 0;
	pair_pointer = &pair;
	pair.first = 0;
	pair.second = 0;
	text[0] = 'a';
	text[1] = 'b';
	text[2] = 'c';
	text[3] = '\0';

	/* 6.2.2.1: an identifier, a dereference, a subscript and a member are lvalues that can be assigned. */
	value = 2;
	C90_CHECK(value == 2);
	*pointer = 3;
	C90_CHECK(value == 3);
	array[1] = 4;
	C90_CHECK(array[1] == 4);
	pair.first = 5;
	pair_pointer->second = 6;
	C90_CHECK(pair.first + pair.second == 11);

	/* 6.2.2.1: a parenthesized lvalue is an lvalue, and the address of a dereference is the pointer itself. */
	(value) = 7;
	C90_CHECK(value == 7);
	(*pointer) = 8;
	C90_CHECK(value == 8);
	C90_CHECK(&*pointer == pointer);
	C90_CHECK(&(value) == pointer);
	C90_CHECK(&array[1] == array + 1);
	C90_CHECK(&pair.second == &pair_pointer->second);

	/* 6.2.2.1: an lvalue that is a member of an aggregate can have its address taken. */
	C90_CHECK((char *)&pair.second - (char *)&pair >= (long)sizeof(int));

	/* 6.2.2.1: an array initialized from a string literal is not converted, so it holds its own copy. */
	C90_CHECK(sizeof text == 4);
	C90_CHECK(text[1] == 'b');
	text[1] = 'X';
	C90_CHECK(text[1] == 'X');

	/* 6.2.2.1: the value of an assignment expression is the value stored, and it is not an lvalue. */
	C90_CHECK((value = 9) == 9);
	C90_CHECK(value == 9);
}

/* Checks the use of void as a type and in a cast. */
static void
check_void(void)
{
	int flag;
	int target;
	int result;

	/* Starts with the values the void expressions leave alone or change. */
	flag = 0;
	target = 0;
	result = 0;

	/* 6.2.2.2: a function returning void is called as a statement and has no value. */
	set_flag(&flag);
	C90_CHECK(flag == 1);

	/* 6.2.2.2: a cast to void discards the value of an expression but keeps its side effects. */
	(void)(target = 5);
	C90_CHECK(target == 5);
	(void)increment(3);
	(void)target;
	C90_CHECK(target == 5);

	/* 6.2.2.2: a void expression can be an operand of the comma operator and of the conditional with void arms. */
	result = ((void)(target = 6), target + 1);
	C90_CHECK(result == 7);
	flag ? (void)(target = 10) : (void)(target = 20);
	C90_CHECK(target == 10);
	flag = 0;
	flag ? (void)(target = 10) : (void)(target = 20);
	C90_CHECK(target == 20);

	/* 6.2.2.2: a function designator cast to void is evaluated for nothing and changes nothing. */
	(void)set_flag;
	C90_CHECK(flag == 0);
}

/* Checks null pointers and the conversions of pointers to void and back. */
static void
check_pointers(void)
{
	int value;
	int *integer_pointer;
	char *character_pointer;
	void *void_pointer;
	struct pair pair;
	struct pair *pair_pointer;
	int (*function)(int);
	int (*target_function)(int);
	int *null_pointer;

	/* Gives the pointers targets and null values. */
	value = 12;
	integer_pointer = &value;
	void_pointer = &value;
	pair_pointer = (struct pair *)0;
	function = 0;
	target_function = increment;
	null_pointer = 0;
	pair.first = 1;
	character_pointer = (char *)&pair;

	/* 6.2.2.3: an integer constant expression with the value 0 or such an expression cast to void * is a null pointer constant. */
	C90_CHECK(null_pointer == 0);
	C90_CHECK(null_pointer == (void *)0);
	C90_CHECK(null_pointer == NULL);
	C90_CHECK(function == 0);
	C90_CHECK(pair_pointer == NULL);
	C90_CHECK(0 == NULL);

	/* 6.2.2.3: a null pointer converted to another pointer type is still null, and equal to every other null pointer. */
	C90_CHECK((char *)null_pointer == NULL);
	C90_CHECK((struct pair *)null_pointer == pair_pointer);
	C90_CHECK((int *)(char *)0 == null_pointer);

	/* 6.2.2.3: the address of an object or of a function is not equal to a null pointer. */
	C90_CHECK(integer_pointer != 0);
	C90_CHECK(&value != NULL);
	C90_CHECK(target_function != 0);
	C90_CHECK(&pair != NULL);

	/* 6.2.2.3: a pointer to void converts to a pointer to any object type and back, unchanged. */
	C90_CHECK((int *)void_pointer == integer_pointer);
	integer_pointer = void_pointer;
	C90_CHECK(*integer_pointer == 12);
	void_pointer = character_pointer;
	pair_pointer = void_pointer;
	C90_CHECK(pair_pointer->first == 1);
	C90_CHECK((void *)pair_pointer == (void *)&pair);

	/* 6.2.2.3: a pointer converted to another object pointer type and back compares equal to the original. */
	C90_CHECK((int *)(char *)integer_pointer == integer_pointer);
	C90_CHECK((struct pair *)(void *)(char *)&pair == &pair);

	/* 6.2.2.3: a pointer to a function converted to another function pointer type and back is the same. */
	function = increment;
	C90_CHECK((int (*)(int))(void (*)(void))function == function);
	C90_CHECK(function(0) == 1);
}

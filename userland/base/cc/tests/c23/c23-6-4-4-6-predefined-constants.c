/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the predefined constants true, false and nullptr.
 *
 * Clauses: 6.4.4.6, 6.3.2.3, 6.3.2.4, 6.5.10, 6.5.16, 7.21.2, 7.16.1.1.
 */

#include <stdarg.h>
#include <stddef.h>
#include "c23check.h"

/* The object that pointers in the checks designate. */
static int target_object;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Takes a pointer to int, to show that nullptr converts to a pointer parameter. */
static int pointer_is_null(int *pointer);

/* Takes a nullptr_t parameter and returns whether it equals nullptr. */
static int null_value_is_null(nullptr_t value);

/* Reads the first variable argument as a void pointer and returns whether it is null. */
static int first_variable_is_null(int count, ...);

/* Checks the type and value of true and false. */
static void check_true_false(void);

/* Checks that nullptr is a null pointer constant and converts to pointer types. */
static void check_nullptr_conversions(void);

/* Checks the comparisons, the conditional operator and the contexts of nullptr. */
static void check_nullptr_operators(void);

/* Checks the type nullptr_t and the size of its value. */
static void check_nullptr_type(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_true_false();
	check_nullptr_conversions();
	check_nullptr_operators();
	check_nullptr_type();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-4-6-predefined-constants");

	/* Ends with the status of the checks. */
	return status;
}

/* Takes a pointer to int, to show that nullptr converts to a pointer parameter. */
static int
pointer_is_null(int *pointer)
{
	/* Answers 1 for a null pointer. */
	if (pointer == 0) {
		return 1;
	}

	/* A non-null pointer. */
	return 0;
}

/* Takes a nullptr_t parameter and returns whether it equals nullptr. */
static int
null_value_is_null(nullptr_t value)
{
	/* Answers 1 when the value compares equal to nullptr. */
	if (value == nullptr) {
		return 1;
	}

	/* Not equal to nullptr. */
	return 0;
}

/* Reads the first variable argument as a void pointer and returns whether it is null. */
static int
first_variable_is_null(int count, ...)
{
	va_list arguments;
	void *pointer;

	/* Reads the first variable argument as a pointer. */
	(void)count;
	va_start(arguments, count);
	pointer = va_arg(arguments, void *);
	va_end(arguments);

	/* Answers 1 when the argument read is a null pointer. */
	if (pointer == 0) {
		return 1;
	}

	/* A non-null pointer. */
	return 0;
}

/* Checks the type and value of true and false. */
static void
check_true_false(void)
{
	bool flag;

	/* 6.4.4.6p3: false is a constant of type bool with the value 0, and true one with the value 1. */
	C23_CHECK(_Generic(true, bool: 1, default: 0) == 1);
	C23_CHECK(_Generic(false, bool: 1, default: 0) == 1);
	C23_CHECK(false == 0);
	C23_CHECK(true == 1);

	/* 6.4.4.6 footnote 74: the constants promote to int. */
	C23_CHECK(_Generic(+true, int: 1, default: 0) == 1);
	C23_CHECK(_Generic(true + false, int: 1, default: 0) == 1);
	C23_CHECK(true + true == 2);
	C23_CHECK(-true == -1);
	C23_CHECK((true << 3) == 8);

	/* 6.4.4.6p3: a bool object holds true or false, and the constants behave in conditions. */
	flag = true;
	C23_CHECK(flag == true);
	flag = false;
	C23_CHECK(flag == false);
	C23_CHECK(true ? 1 : 2);
	C23_CHECK(false ? 2 : 1);
	C23_CHECK(!true == false);
	C23_CHECK(!false == true);

	/* 6.4.4.6p3: the constants are a constant expression, usable as an array size. */
	{
		char array[true + 1];

		C23_CHECK(sizeof(array) == 2);
	}

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that nullptr is a null pointer constant and converts to pointer types. */
static void
check_nullptr_conversions(void)
{
	int *int_pointer;
	char *char_pointer;
	void *void_pointer;
	void (*function_pointer)(void);
	const int *constant_pointer;
	bool flag;

	/* 6.3.2.3p3: nullptr converts to a pointer type and gives a null pointer. */
	int_pointer = nullptr;
	char_pointer = nullptr;
	void_pointer = nullptr;
	function_pointer = nullptr;
	constant_pointer = nullptr;
	C23_CHECK(int_pointer == 0);
	C23_CHECK(char_pointer == 0);
	C23_CHECK(void_pointer == 0);
	C23_CHECK(function_pointer == 0);
	C23_CHECK(constant_pointer == 0);

	/* 6.3.2.3p3: a null pointer compares unequal to a pointer to any object. */
	C23_CHECK(int_pointer != &target_object);

	/* 6.3.2.3p4: any two null pointers compare equal, whatever the type they came from. */
	C23_CHECK(int_pointer == (void *)char_pointer);
	C23_CHECK((void *)nullptr == (void *)0);
	C23_CHECK((char *)nullptr == (char *)0);

	/* 6.3.2.4p1: nullptr converts to bool as false. */
	flag = nullptr;
	C23_CHECK(flag == false);
	flag = (bool)nullptr;
	C23_CHECK(flag == false);

	/* 6.3.2.4p1: nullptr converts to void. */
	(void)nullptr;

	/* 6.3.2.3p3: nullptr as an argument converts to the pointer parameter. */
	C23_CHECK(pointer_is_null(nullptr) == 1);
	C23_CHECK(pointer_is_null(&target_object) == 0);

	/* 7.16.1.1p2: a nullptr_t argument in a variable argument list is read as a void pointer. */
	C23_CHECK(first_variable_is_null(1, nullptr) == 1);
	C23_CHECK(first_variable_is_null(1, (void *)0) == 1);

	/* 6.3.2.3p3: a pointer holding the address of an object is not null. */
	int_pointer = &target_object;
	C23_CHECK(int_pointer != nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the comparisons, the conditional operator and the contexts of nullptr. */
static void
check_nullptr_operators(void)
{
	int *int_pointer;
	int *chosen_pointer;
	nullptr_t null_object;
	int count;

	/* 6.5.10p2 and p3: nullptr compares equal to itself and to a null pointer. */
	int_pointer = nullptr;
	C23_CHECK(nullptr == nullptr);
	C23_CHECK(!(nullptr != nullptr));
	C23_CHECK(int_pointer == nullptr);
	C23_CHECK(nullptr == int_pointer);
	C23_CHECK(!(int_pointer != nullptr));

	/* 6.5.10p3: nullptr compares equal to a null pointer constant of an integer. */
	C23_CHECK(nullptr == 0);
	C23_CHECK(nullptr == (void *)0);

	/* 6.5.13 to 6.5.15: nullptr is a scalar operand of !, && and ||, and is false. */
	C23_CHECK(!nullptr);
	C23_CHECK(!(nullptr && 1));
	C23_CHECK(1 && !nullptr);
	C23_CHECK(!(nullptr || 0));
	C23_CHECK((nullptr || 1) == 1);

	/* 6.5.16p6 and p7: the conditional operator with nullptr and a pointer has the pointer type. */
	chosen_pointer = true ? &target_object : nullptr;
	C23_CHECK(chosen_pointer == &target_object);
	chosen_pointer = false ? &target_object : nullptr;
	C23_CHECK(chosen_pointer == nullptr);
	C23_CHECK(_Generic(true ? &target_object : nullptr, int *: 1, default: 0) == 1);

	/* 6.5.16p7: the conditional operator with two nullptr_t operands has the type nullptr_t. */
	C23_CHECK(_Generic(true ? nullptr : nullptr, nullptr_t: 1, default: 0) == 1);

	/* 7.21.2p4: nullptr is the controlling expression of an if and an iteration statement. */
	count = 0;
	if (nullptr) {
		count = 1;
	}
	while (nullptr) {
		count = 2;
	}
	C23_CHECK(count == 0);

	/* 7.21.2p2: an object of type nullptr_t evaluates to nullptr, whatever it was initialized with. */
	null_object = nullptr;
	C23_CHECK(null_object == nullptr);
	C23_CHECK(null_value_is_null(null_object) == 1);
	C23_CHECK(null_value_is_null(nullptr) == 1);

	/* 6.3.2.4p2 and 6.5.5p4: a value of type nullptr_t converts to nullptr_t in a cast. */
	null_object = (nullptr_t)nullptr;
	C23_CHECK(null_object == nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the type nullptr_t and the size of its value. */
static void
check_nullptr_type(void)
{
	nullptr_t default_object = {};
	int *pointer_from_default;

	/* 7.21.2p2: nullptr has the type nullptr_t, which is not a pointer or arithmetic type. */
	C23_CHECK(_Generic(nullptr, nullptr_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(nullptr, void *: 1, default: 0) == 0);
	C23_CHECK(_Generic(nullptr, int: 1, default: 0) == 0);

	/* 7.21.2p3: the size and alignment of nullptr_t are those of a pointer to character type. */
	C23_CHECK(sizeof(nullptr_t) == sizeof(char *));
	C23_CHECK(sizeof(nullptr) == sizeof(char *));
	C23_CHECK(alignof(nullptr_t) == alignof(char *));

	/* 7.21.2p2: default and empty initialization of the type is equivalent to initialization by nullptr. */
	C23_CHECK(default_object == nullptr);
	pointer_from_default = default_object;
	C23_CHECK(pointer_from_default == nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

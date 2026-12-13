/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: __func__.
 *
 * Clauses: 6.4.2.2.
 *
 * The translator behaves as if, immediately after the opening brace of each
 * function body, there were the declaration
 *
 *     static const char __func__[] = "function-name";
 */

#include "c99check.h"

/* Checks the name and the size of the identifier in the function main. */
static void check_in_main(void);

/* Checks the identifier in functions of the other kinds and in nested blocks. */
static void check_in_other_functions(void);

/* Checks that the identifier names one object with static storage duration. */
static void check_static_storage(void);

/* Compares two texts and returns 1 when they are the same. */
static int same_text(const char *left, const char *right);

/* Returns the name of the function that this function is. */
static const char *probe(void);

/* Returns the name of the function that this function is, from a nested block. */
static const char *nested_probe(void);

/* Returns the name of a function that has internal linkage and the inline specifier. */
static inline const char *inline_probe(void);

/* Returns the size of the identifier in a function with a longer name. */
static unsigned long size_in_longer_function_name(void);

/* Returns the address of the identifier of the function each time it is called. */
static const char *address_of_name(void);

/* Holds the name that the function main saw, kept after main reaches the checks. */
static const char *main_name;

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Saves the identifier of this function for the checks that run elsewhere. */
	main_name = __func__;

	/* Runs each group of checks. */
	check_in_main();
	check_in_other_functions();
	check_static_storage();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-4-2-2-func");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the name and the size of the identifier in the function main. */
static void
check_in_main(void)
{
	/* 6.4.2.2: the identifier of a function is the name of the function, here the function main. */
	C99_CHECK(same_text(main_name, "main"));

	/* 6.4.2.2: this function has a name of its own. */
	C99_CHECK(same_text(__func__, "check_in_main"));

	/* 6.4.2.2: the identifier is an array of char, so its size is the length of the name and one more. */
	C99_CHECK(sizeof(__func__) == sizeof("check_in_main"));
	C99_CHECK(sizeof(__func__) == 14);

	/* 6.4.2.2: the array ends with the terminating null character. */
	C99_CHECK(__func__[13] == '\0');
	C99_CHECK(__func__[0] == 'c');
	C99_CHECK(__func__[12] == 'n');

	/* 6.4.2.2: the identifier is a predefined identifier and not a macro. */
#ifdef __func__
	C99_CHECK(0);
#else
	C99_CHECK(1);
#endif
}

/* Checks the identifier in functions of the other kinds and in nested blocks. */
static void
check_in_other_functions(void)
{
	const char *from_probe;
	const char *from_nested;
	const char *from_inline;

	/* Calls the functions that report their own names. */
	from_probe = probe();
	from_nested = nested_probe();
	from_inline = inline_probe();

	/* 6.4.2.2: each function has its own identifier with its own name. */
	C99_CHECK(same_text(from_probe, "probe"));
	C99_CHECK(same_text(from_nested, "nested_probe"));
	C99_CHECK(same_text(from_inline, "inline_probe"));

	/* 6.4.2.2: the names of two functions differ. */
	C99_CHECK(!same_text(from_probe, from_nested));
	C99_CHECK(!same_text(from_probe, main_name));

	/* 6.4.2.2: the size of the identifier follows the length of the name of the function. */
	C99_CHECK(size_in_longer_function_name() == sizeof("size_in_longer_function_name"));
	C99_CHECK(size_in_longer_function_name() == 29);
}

/* Checks that the identifier names one object with static storage duration. */
static void
check_static_storage(void)
{
	const char *first;
	const char *second;

	/* Takes the address twice, from two calls of the same function. */
	first = address_of_name();
	second = address_of_name();

	/* 6.4.2.2: the declaration is static, so every call of the function sees the same object. */
	C99_CHECK(first == second);
	C99_CHECK(same_text(first, "address_of_name"));

	/* 6.4.2.2: the object of one function is not the object of another function. */
	C99_CHECK(first != probe());
	C99_CHECK(first != __func__);

	/* 6.4.2.2: the object stays valid after the function returned, which only a static object does. */
	C99_CHECK(first[0] == 'a');
	C99_CHECK(first[14] == 'e');
}

/* Compares two texts and returns 1 when they are the same. */
static int
same_text(
	const char *left,
	const char *right)
{
	/* Walks both texts while the characters agree. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* The texts are the same when both ended at the same place. */
	if (*left == *right)
		return 1;

	/* The texts differ. */
	return 0;
}

/* Returns the name of the function that this function is. */
static const char *
probe(void)
{
	/* Hands over the predefined identifier. */
	return __func__;
}

/* Returns the name of the function that this function is, from a nested block. */
static const char *
nested_probe(void)
{
	const char *name;

	/* The identifier of the function is visible in an inner block and in the initializer of a local. */
	name = 0;
	if (name == 0) {
		const char *inner = __func__;

		name = inner;
	}

	/* Hands over the name found in the inner block. */
	return name;
}

/* Returns the name of a function that has internal linkage and the inline specifier. */
static inline const char *
inline_probe(void)
{
	/* Hands over the predefined identifier. */
	return __func__;
}

/* Returns the size of the identifier in a function with a longer name. */
static unsigned long
size_in_longer_function_name(void)
{
	/* The size of the array includes the terminating null character. */
	return sizeof(__func__);
}

/* Returns the address of the identifier of the function each time it is called. */
static const char *
address_of_name(void)
{
	/* Hands over the address of the first character. */
	return &__func__[0];
}

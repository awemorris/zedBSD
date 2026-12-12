/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the scopes of identifiers.
 *
 * Clauses: 6.1.2.1.
 */

#include "c90check.h"

/* An object with file scope that blocks, parameters and prototypes hide. */
static int shared_name = 100;

/* An object with file scope used before the block that hides it is entered. */
static int outer_total = 7;

/* A type name with file scope that a block redeclares as an object. */
typedef int scope_type;

/* A function prototype whose parameter name is also the name of a file scope object. */
static int prototype_hides(int shared_name, int other);

/* A function prototype whose array parameter uses an earlier parameter name in a constant. */
static int prototype_sizes(int count, char text[sizeof(int) * 2]);

/* A function whose labels have the same names as the labels of another function. */
static int label_first(int start);

/* A function whose labels have the same names as the labels of the first function. */
static int label_second(int start);

/* A function whose parameter is hidden by a block and restored after it. */
static int parameter_hidden(int value);

/* Checks that an inner declaration hides an outer one until the end of its block. */
static void check_block_hiding(void);

/* Checks that the scope of an identifier begins after its declarator. */
static void check_declarator_scope(void);

/* Checks the scope of tags, enumeration constants and type names. */
static void check_other_names(void);

/* Checks the scope of function prototypes and of labels. */
static void check_prototype_and_labels(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_block_hiding();
	check_declarator_scope();
	check_other_names();
	check_prototype_and_labels();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-2-1-scope");

	/* Ends with the status of the checks. */
	return status;
}

/* A function prototype whose parameter name is also the name of a file scope object. */
static int
prototype_hides(
	int shared_name,
	int other)
{
	/* 6.1.2.1: the parameter hides the file scope object inside the function body. */
	return shared_name * 10 + other;
}

/* A function prototype whose array parameter uses an earlier parameter name in a constant. */
static int
prototype_sizes(
	int count,
	char text[sizeof(int) * 2])
{
	/* 6.1.2.1: the parameters have block scope in the body of the function. */
	text[0] = 'x';
	return count + (int)sizeof(int);
}

/* A function whose labels have the same names as the labels of another function. */
static int
label_first(
	int start)
{
	int result;

	/* 6.1.2.1: a label is visible in the whole function, so a forward goto reaches it. */
	result = start;
	goto forward;
	result = -1;
forward:
	result = result + 1;
	if (result < 3)
		goto forward;

	/* Reports the count the backward jump produced. */
	return result;
}

/* A function whose labels have the same names as the labels of the first function. */
static int
label_second(
	int start)
{
	int result;

	/* 6.1.2.1: the label has function scope, so the same name in another function is another label. */
	result = start;
	goto forward;
	result = -1;
forward:
	result = result + 100;

	/* Reports the value after the jump over the assignment. */
	return result;
}

/* A function whose parameter is hidden by a block and restored after it. */
static int
parameter_hidden(
	int value)
{
	int inside;

	/* Starts with the value the inner block must not change. */
	inside = 0;

	/* 6.1.2.1: a nested block can hide a parameter with its own object. */
	{
		int value = 5;

		inside = value;
	}

	/* Reports the parameter, which the block did not touch, with the inner value. */
	return value * 100 + inside;
}

/* Checks that an inner declaration hides an outer one until the end of its block. */
static void
check_block_hiding(void)
{
	int x;
	int seen_inner;
	int seen_deepest;
	int seen_after_inner;
	int seen_after_deepest;

	/* Starts with a value for the outermost declaration. */
	x = 1;
	seen_inner = 0;
	seen_deepest = 0;

	/* 6.1.2.1: a declaration in a block hides the outer one, and a deeper block hides it again. */
	{
		int x = 2;

		seen_inner = x;
		{
			int x = 3;

			seen_deepest = x;
		}
		seen_after_deepest = x;
	}
	seen_after_inner = x;

	/* 6.1.2.1: the value read in each block is that of the declaration visible there, and the outer one is back after each block. */
	C90_CHECK(seen_inner == 2);
	C90_CHECK(seen_deepest == 3);
	C90_CHECK(seen_after_deepest == 2);
	C90_CHECK(seen_after_inner == 1);

	/* 6.1.2.1: an object of file scope is visible in a function that does not hide it. */
	C90_CHECK(shared_name == 100);

	/* 6.1.2.1: a block can hide a file scope object, which comes back at the end of the block. */
	{
		int shared_name = 3;

		/* 6.1.2.1: inside the block the inner object is seen, and other file scope objects stay visible. */
		C90_CHECK(shared_name == 3);
		C90_CHECK(outer_total == 7);
	}

	/* 6.1.2.1: after the block the file scope object is visible again. */
	C90_CHECK(shared_name == 100);

	/* 6.1.2.1: a parameter hides the file scope object of the same name. */
	C90_CHECK(prototype_hides(4, 5) == 45);
	C90_CHECK(parameter_hidden(2) == 205);
}

/* Checks that the scope of an identifier begins after its declarator. */
static void
check_declarator_scope(void)
{
	char x = 'a';
	int seen;
	int after;

	/* Starts the values the inner declarations fill. */
	seen = 0;
	after = 0;

	/* 6.1.2.1: the scope of x begins at the end of its declarator, so its own initializer sees it. */
	{
		int x = sizeof x;

		seen = x;
	}

	/* 6.1.2.1: the inner object is an int, and the outer char is back after the block. */
	C90_CHECK(seen == sizeof(int));
	C90_CHECK(sizeof x == 1);

	/* 6.1.2.1: the initializer of a second declarator sees the first declarator of the same declaration. */
	{
		int first = 4, second = first + 1;

		after = second;
	}

	/* 6.1.2.1: the second declarator saw the first one at once, so its initializer used the value four. */
	C90_CHECK(after == 5);
}

/* Checks the scope of tags, enumeration constants and type names. */
static void
check_other_names(void)
{
	scope_type as_type;
	int as_object;
	struct tagged {
		int outer_member;
	} outer_value;
	int tag_inner_size;
	int tag_outer_size;

	/* Gives the objects values the later blocks compare with. */
	as_type = 3;
	as_object = 0;
	outer_value.outer_member = 1;
	tag_inner_size = 0;
	tag_outer_size = (int)sizeof(struct tagged);

	/* 6.1.2.1: a typedef name is an ordinary identifier, a block can hide it with an object. */
	{
		int scope_type = 8;

		as_object = scope_type;
	}

	/* 6.1.2.1: the object of the block held its value, and the type name is a type again after the block. */
	C90_CHECK(as_object == 8);
	C90_CHECK(sizeof(scope_type) == sizeof(int));
	C90_CHECK(as_type == 3);

	/* 6.1.2.1: a tag declared in an inner block hides the tag of an outer block. */
	{
		struct tagged {
			char first;
			char second;
			char third;
		} inner_value;

		inner_value.first = 'a';
		tag_inner_size = (int)sizeof(struct tagged);
		as_object = inner_value.first;
	}

	/* 6.1.2.1: the inner structure had its own members and size, and the outer one kept its size. */
	C90_CHECK(tag_inner_size == 3);
	C90_CHECK(as_object == 'a');
	C90_CHECK(tag_outer_size == (int)sizeof(int));

	/* 6.1.2.1: the outer tag is back after the block. */
	C90_CHECK(sizeof(struct tagged) == sizeof(int));
	C90_CHECK(outer_value.outer_member == 1);

	/* 6.1.2.1: an enumeration constant has the scope of its enclosing block. */
	{
		enum { BLOCK_ONLY = 12 };

		as_object = BLOCK_ONLY;
	}

	/* 6.1.2.1: the constant was usable in its block, and the value it gave was kept. */
	C90_CHECK(as_object == 12);
}

/* Checks the scope of function prototypes and of labels. */
static void
check_prototype_and_labels(void)
{
	char text[sizeof(int) * 2];
	int result;

	/* Calls the function whose prototype names a parameter like a file scope object. */
	result = prototype_sizes(1, text);

	/* 6.1.2.1: the names in a prototype end at the end of the declarator, so shared_name is still 100. */
	C90_CHECK(shared_name == 100);
	C90_CHECK(text[0] == 'x');
	C90_CHECK(result == 1 + (int)sizeof(int));

	/* 6.1.2.1: two functions can use the same label names. */
	C90_CHECK(label_first(0) == 3);
	C90_CHECK(label_second(1) == 101);
}

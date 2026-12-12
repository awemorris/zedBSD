/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: type definitions.
 *
 * Clauses: 6.5.6.
 */

#include "c90check.h"

/* A synonym for an integer type, and a synonym for a pointer to the same type declared in the same declaration. */
typedef int count_type, *count_pointer;

/* A synonym for an unsigned type of a specific size. */
typedef unsigned short half_type;

/* A synonym for an array of four integers. */
typedef int quad[4];

/* A synonym for an array with no size, which each object declared with it completes by its initializer. */
typedef int open_array[];

/* A synonym for a pointer to a function taking and returning an integer. */
typedef int (*operation)(int);

/* A synonym for a structure type with its own tag, and a synonym for a pointer to it. */
typedef struct pair_tag {
	int left;
	int right;
} pair, *pair_pointer;

/* A synonym for a structure with no tag. */
typedef struct {
	char first;
	char second;
} anonymous_pair;

/* A synonym for an enumerated type. */
typedef enum { COLOR_RED, COLOR_GREEN = 4, COLOR_BLUE } color;

/* A synonym for a qualified type. */
typedef const int constant_int;

/* A synonym for a pointer type that is itself the type of a synonym. */
typedef count_pointer *count_pointer_pointer;

/* A synonym whose spelling is also used as the tag of a structure, which is a different name space. */
typedef int shared_name;

/* A structure whose tag has the spelling of the typedef name above. */
struct shared_name {
	char letter;
};

/* A synonym that a block hides and the surrounding scope sees again. */
typedef long hidden_type;

/* Doubles its argument, whose type is named by a synonym. */
static count_type twice(count_type value);

/* Doubles its argument; its parameter has the spelling of a type, which hides the type in the function. */
static int parameter_named_like_type(int hidden_type);

/* Checks that a name made by typedef is the same type as the one it names. */
static void check_synonyms(void);

/* Checks the synonyms of arrays, pointers, functions and aggregates. */
static void check_derived_synonyms(void);

/* Checks the synonyms that are hidden by an object of the same name in an inner scope. */
static void check_hiding(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_synonyms();
	check_derived_synonyms();
	check_hiding();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-6-typedef");

	/* Ends with the status of the checks. */
	return status;
}

/* Doubles its argument, whose type is named by a synonym. */
static count_type
twice(
	count_type value)
{
	/* Reports the argument doubled. */
	return value * 2;
}

/* Doubles its argument; its parameter has the spelling of a type, which hides the type in the function. */
static int
parameter_named_like_type(
	int hidden_type)
{
	/* 6.5.6: inside the function the parameter hides the type name, so the name is an ordinary object here. */
	return hidden_type * 2;
}

/* Checks that a name made by typedef is the same type as the one it names. */
static void
check_synonyms(void)
{
	count_type number;
	int plain;
	count_pointer pointer;
	int *plain_pointer;
	half_type half;
	unsigned short short_plain;
	constant_int constant = 6;

	/* Gives the objects values through the synonyms and the types they stand for. */
	number = 7;
	plain = 8;
	pointer = &plain;
	plain_pointer = pointer;
	half = 65535;
	short_plain = half;

	/* 6.5.6: a typedef name does not make a new type, only a synonym, so objects mix freely with the type they name. */
	C90_CHECK(sizeof(count_type) == sizeof(int));
	C90_CHECK(sizeof(half_type) == sizeof(unsigned short));
	C90_CHECK(sizeof(count_pointer) == sizeof(int *));
	C90_CHECK(number + plain == 15);
	C90_CHECK(*pointer == 8);
	C90_CHECK(plain_pointer == pointer);
	C90_CHECK(short_plain == 65535);
	C90_CHECK(half + 1 == 65536);

	/* 6.5.6: a synonym can be used in a cast, in sizeof and in a function with its type in the prototype. */
	C90_CHECK((count_type)3.9 == 3);
	C90_CHECK((half_type)70000L == 4464);
	C90_CHECK(twice(4) == 8);
	C90_CHECK(twice(number) == 14);

	/* 6.5.6: a qualified synonym gives an object that is qualified, readable like any other. */
	C90_CHECK(constant == 6);
	C90_CHECK(sizeof(constant_int) == sizeof(int));
}

/* Checks the synonyms of arrays, pointers, functions and aggregates. */
static void
check_derived_synonyms(void)
{
	quad four;
	open_array two = { 10, 20 };
	open_array three = { 1, 2, 3 };
	operation function;
	operation table[2];
	pair first;
	pair_pointer pointer;
	struct pair_tag second;
	anonymous_pair letters;
	color shade;
	count_type value;
	count_pointer inner;
	count_pointer_pointer outer;
	struct shared_name tagged;
	shared_name number;

	/* Gives the objects values through the synonyms. */
	four[0] = 1;
	four[3] = 4;
	function = twice;
	table[0] = twice;
	table[1] = twice;
	first.left = 3;
	first.right = 4;
	pointer = &first;
	second = first;
	letters.first = 'a';
	letters.second = 'b';
	shade = COLOR_BLUE;
	value = 9;
	inner = &value;
	outer = &inner;
	tagged.letter = 'q';
	number = 12;

	/* 6.5.6: a synonym for an array type gives an array of that type, with its size. */
	C90_CHECK(sizeof(quad) == 4 * sizeof(int));
	C90_CHECK(sizeof four == 4 * sizeof(int));
	C90_CHECK(four[3] == 4);

	/* 6.5.6: a synonym for an array with no size takes the size from the initializer of each object. */
	C90_CHECK(sizeof two == 2 * sizeof(int));
	C90_CHECK(sizeof three == 3 * sizeof(int));
	C90_CHECK(two[1] == 20);
	C90_CHECK(three[2] == 3);

	/* 6.5.6: a synonym for a pointer to a function gives pointers that can be called, and arrays of them. */
	C90_CHECK(function(5) == 10);
	C90_CHECK(table[1](6) == 12);
	C90_CHECK(sizeof(operation) == sizeof(void *));
	C90_CHECK(sizeof table == 2 * sizeof(operation));

	/* 6.5.6: a synonym for a structure and for a pointer to it, declared together, are the type with its tag. */
	C90_CHECK(first.left == 3);
	C90_CHECK(pointer->right == 4);
	C90_CHECK(second.left == 3);
	C90_CHECK(sizeof(pair) == sizeof(struct pair_tag));
	C90_CHECK(sizeof(pair_pointer) == sizeof(struct pair_tag *));

	/* 6.5.6: a synonym for a structure with no tag and a synonym for an enumeration name their types. */
	C90_CHECK(letters.second == 'b');
	C90_CHECK(sizeof(anonymous_pair) == 2);
	C90_CHECK(shade == 5);
	C90_CHECK(COLOR_GREEN == 4);
	C90_CHECK(sizeof(color) == sizeof(int));

	/* 6.5.6: a synonym can be built from another synonym, adding a level of pointer. */
	C90_CHECK(**outer == 9);
	C90_CHECK(sizeof(count_pointer_pointer) == sizeof(int **));

	/* 6.5.6: a typedef name and a tag with the same spelling are in different name spaces. */
	C90_CHECK(tagged.letter == 'q');
	C90_CHECK(number == 12);
	C90_CHECK(sizeof(shared_name) == sizeof(int));
	C90_CHECK(sizeof(struct shared_name) == 1);
}

/* Checks the synonyms that are hidden by an object of the same name in an inner scope. */
static void
check_hiding(void)
{
	hidden_type before;
	int inside;
	int after;

	/* Starts the objects and reads the type before the block that hides it. */
	before = 5;
	inside = 0;
	after = 0;

	/* 6.5.6: before any hiding the name is the type it was made a synonym for. */
	C90_CHECK(sizeof(hidden_type) == sizeof(long));

	/* 6.5.6: a name declared as an object in an inner scope is an ordinary identifier there and hides the synonym. */
	{
		int hidden_type = 3;

		inside = hidden_type * 4;
	}

	/* 6.5.6: the object in the block was used as an ordinary integer, so the product is kept. */
	C90_CHECK(inside == 12);

	/* 6.5.6: a parameter with the spelling of the type hides the type in the function body. */
	after = parameter_named_like_type(21);
	C90_CHECK(after == 42);

	/* 6.5.6: after the scope that hid the name ends the typedef name is a type again. */
	C90_CHECK(sizeof(hidden_type) == sizeof(long));
	C90_CHECK(before == 5);
	{
		hidden_type inner = 99L;

		/* 6.5.6: the name is usable again to declare an object of the long type. */
		C90_CHECK(inner == 99L);
		C90_CHECK(sizeof inner == sizeof(long));
	}
}

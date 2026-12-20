/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: tags and incomplete types.
 *
 * Clauses: 6.5.2.3.
 */

#include <limits.h>

#include "c90check.h"

/* The sizes of the structures below: a pointer is as wide as long, 8 bytes on the LP64 targets and 4 on the ILP32 targets, and m68k aligns int to 2. */
#if defined(__m68k__)
#define SIZE_EARLY 6
#else
#define SIZE_EARLY 8
#endif
#if ULONG_MAX > 0xffffffffUL
#define SIZE_TREE_NODE 24
#else
#define SIZE_TREE_NODE 12
#endif

/* A tag declared with no members, completed later; a pointer to it can be declared before then. */
struct early;

/* A pointer to the incomplete structure above, declared before the structure is completed. */
static struct early *early_pointer;

/* A structure that has the same tag as one declared inside a function, to be hidden there. */
struct shadowed {
	int outer_member;
};

/* Two structures that refer to each other through pointers, the first named before it is defined. */
struct first_of_pair;

/* The second structure of the pair, which points at the first one. */
struct second_of_pair {
	struct first_of_pair *to_first;
	int second_value;
};

/* The first structure of the pair, which points at the second one. */
struct first_of_pair {
	struct second_of_pair *to_second;
	int first_value;
};

/* A type name for a structure introduced before the structure is defined. */
typedef struct tree_node tree_node;

/* A structure that points to itself through the type name above. */
struct tree_node {
	tree_node *left;
	tree_node *right;
	int key;
};

/* A tag declared together with objects of the type, an array of the type and a pointer to it. */
struct combined {
	int number;
} combined_one, combined_array[2], *combined_pointer;

/* A union and an enumeration with tags, used in the checks. */
union tagged_union {
	int integer;
	char character;
};

/* An enumeration with a tag used to declare an object. */
enum tagged_enum {
	TAGGED_ZERO,
	TAGGED_ONE
};

/* The completion of the structure that was incomplete above. */
struct early {
	char letter;
	int number;
};

/* Reports the size of a structure that is the inner one of the function's tag. */
static int inner_size(void);

/* Checks that a pointer to an incomplete type can be declared and used once the type is complete. */
static void check_incomplete_types(void);

/* Checks the structures that refer to each other and to themselves. */
static void check_mutual_references(void);

/* Checks that a tag declared in an inner scope hides the one of the outer scope. */
static void check_tag_scope(void);

/* Checks tags of unions and enumerations and objects declared with the tag. */
static void check_other_tags(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_incomplete_types();
	check_mutual_references();
	check_tag_scope();
	check_other_tags();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-2-3-tags");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports the size of a structure that is the inner one of the function's tag. */
static int
inner_size(void)
{
	/* Declares a new incomplete type with the same tag as the file scope structure. */
	struct shadowed;
	struct shadowed *pointer;

	/* Takes the pointer in the inner scope, whose type has not been completed yet. */
	pointer = 0;

	/* 6.5.2.3: a pointer to the incomplete inner type can be declared, and holds the null pointer. */
	C90_CHECK(pointer == 0);

	/* Completes the inner structure with different members, so its size differs from the outer one. */
	{
		struct shadowed {
			char first;
			char second;
		} inner;

		inner.first = 'a';
		inner.second = 'b';
		pointer = 0;
		return (int)sizeof(struct shadowed) + (inner.second - inner.first);
	}
}

/* Checks that a pointer to an incomplete type can be declared and used once the type is complete. */
static void
check_incomplete_types(void)
{
	struct early object;

	/* Points the file scope pointer at an object of the completed type. */
	object.letter = 'e';
	object.number = 17;
	early_pointer = &object;

	/* 6.5.2.3: a pointer to an incomplete structure is declared and later used when the structure is complete. */
	C90_CHECK(early_pointer->letter == 'e');
	C90_CHECK(early_pointer->number == 17);
	C90_CHECK(early_pointer == &object);

	/* 6.5.2.3: the size of the structure is known after its completion. */
	C90_CHECK(sizeof(struct early) == SIZE_EARLY);
	C90_CHECK(sizeof *early_pointer == sizeof(struct early));
}

/* Checks the structures that refer to each other and to themselves. */
static void
check_mutual_references(void)
{
	struct first_of_pair first;
	struct second_of_pair second;
	tree_node root;
	tree_node left;
	tree_node right;
	int keys;

	/* Links the two structures to each other and builds a small tree. */
	first.first_value = 1;
	first.to_second = &second;
	second.second_value = 2;
	second.to_first = &first;
	left.key = 10;
	left.left = 0;
	left.right = 0;
	right.key = 30;
	right.left = 0;
	right.right = 0;
	root.key = 20;
	root.left = &left;
	root.right = &right;

	/* 6.5.2.3: two structures can refer to each other through pointers when one is named before the other is defined. */
	C90_CHECK(first.to_second->second_value == 2);
	C90_CHECK(second.to_first->first_value == 1);
	C90_CHECK(first.to_second->to_first == &first);
	C90_CHECK(second.to_first->to_second == &second);

	/* 6.5.2.3: a structure can point to its own type, named through a typedef introduced before the definition. */
	keys = root.left->key + root.key + root.right->key;
	C90_CHECK(keys == 60);
	C90_CHECK(root.left->left == 0);
	C90_CHECK(sizeof(tree_node) == sizeof(struct tree_node));
	C90_CHECK(sizeof(tree_node) == SIZE_TREE_NODE);
}

/* Checks that a tag declared in an inner scope hides the one of the outer scope. */
static void
check_tag_scope(void)
{
	struct shadowed outer;
	int inner_result;

	/* Uses the outer structure and the function that declares an inner one of the same tag. */
	outer.outer_member = 5;
	inner_result = inner_size();

	/* 6.5.2.3: a structure tag declared in an inner scope is a new type there, so the inner size is not the outer one. */
	C90_CHECK(inner_result == 2 + 1);
	C90_CHECK(sizeof(struct shadowed) == sizeof(int));
	C90_CHECK(outer.outer_member == 5);

	/* 6.5.2.3: a block can declare a new type of the same tag with different members and the outer one is back after it. */
	{
		struct shadowed {
			double real;
			double imaginary;
		} complex;

		complex.real = 1.0;
		complex.imaginary = 2.0;

		/* 6.5.2.3: inside the block the tag names the new structure of two doubles. */
		C90_CHECK(sizeof(struct shadowed) == 16);
		C90_CHECK(complex.real + complex.imaginary == 3.0);
	}

	/* 6.5.2.3: after the block the tag names the outer structure again. */
	C90_CHECK(sizeof(struct shadowed) == sizeof(int));
}

/* Checks tags of unions and enumerations and objects declared with the tag. */
static void
check_other_tags(void)
{
	struct combined local;
	union tagged_union either;
	enum tagged_enum choice;

	/* Gives the objects values through the types the tags name. */
	combined_one.number = 1;
	combined_array[0].number = 2;
	combined_array[1].number = 3;
	combined_pointer = &combined_array[1];
	local = combined_one;
	either.integer = 65;
	choice = TAGGED_ONE;

	/* 6.5.2.3: a tag declared with objects names the type, so later declarations can use the tag alone. */
	C90_CHECK(combined_one.number == 1);
	C90_CHECK(combined_array[1].number == 3);
	C90_CHECK(combined_pointer->number == 3);
	C90_CHECK(local.number == 1);
	C90_CHECK(sizeof combined_array == 2 * sizeof(struct combined));

	/* 6.5.2.3: a union tag and an enumeration tag declare objects of those types. */
	C90_CHECK(either.integer == 65);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	C90_CHECK(either.character == 0);
#else
	C90_CHECK(either.character == 'A');
#endif
	C90_CHECK(choice == TAGGED_ONE);
	C90_CHECK(sizeof(union tagged_union) == sizeof(int));
	C90_CHECK(sizeof(enum tagged_enum) == sizeof(int));
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: redeclaration of a structure, union or enumerated type
 * with the same tag and content, and the compatibility of such types.
 *
 * Clauses: 6.7.3.4, 6.2.7.
 *
 * The redeclarations are those of EXAMPLE 1 of 6.7.3.4; the invalid ones of
 * EXAMPLE 2 are not written, since they are constraint violations.
 */

#include "c23check.h"

/* EXAMPLE 1: a structure with an anonymous structure member, declared twice. */
struct foo { struct { int x; }; };
struct foo { struct { int x; }; };

/* EXAMPLE 1: a union declared twice. */
union bar { int x; float y; };
union bar { int x; float y; };

/* EXAMPLE 1: a typedef name defined twice for the same structure content. */
typedef struct q { int x; } q_t;
typedef struct q { int x; } q_t;

/* EXAMPLE 1: an enumeration declared twice with the constants in a different order. */
enum X { A = 1, B = 1 + 1 };
enum X { B = 2, A = 1 };

/* EXAMPLE 1: an enumeration whose second declaration uses the constant of the first. */
enum Q { C = 1 };
enum Q { C = C };

/* A structure of two members, used for the redeclaration in a block. */
struct point { int x; int y; };

/* A structure that holds a pointer to a structure of the same tag. */
struct tnode {
	int count;
	struct tnode *left;
	struct tnode *right;
};

/* A typedef name of a structure that is completed after the name. */
typedef struct linked LINKED;

/* The structure completed with a member that uses the typedef name. */
struct linked {
	int count;
	LINKED *next;
};

/* A structure with a member of a structure type, for the redeclaration in a block. */
struct outer_pair { struct point corner; int extra; };

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Takes a pointer to a structure and returns the sum of its members. */
static int sum_point(const struct point *point);

/* Checks the redeclarations at file scope. */
static void check_file_scope(void);

/* Checks the redeclarations in a block and the compatibility with the type of the outer scope. */
static void check_block_scope(void);

/* Checks the self-referential and mutually referential structures. */
static void check_references(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_file_scope();
	check_block_scope();
	check_references();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 3);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-3-4-tags");

	/* Ends with the status of the checks. */
	return status;
}

/* Takes a pointer to a structure and returns the sum of its members. */
static int
sum_point(const struct point *point)
{
	/* Adds the two members. */
	return point->x + point->y;
}

/* Checks the redeclarations at file scope. */
static void
check_file_scope(void)
{
	struct foo foo_value;
	union bar bar_value;
	q_t q_value;
	struct q tagged_q;
	enum X x_value;

	/* 6.7.3.4p4: the two declarations of struct foo declare the same type, whose member is reached through the anonymous structure. */
	foo_value.x = 5;
	C23_CHECK(foo_value.x == 5);
	C23_CHECK(sizeof(struct foo) == sizeof(int));

	/* 6.7.3.4p4: the two declarations of union bar declare the same type, which holds the larger member. */
	bar_value.x = 3;
	C23_CHECK(bar_value.x == 3);
	bar_value.y = 2.5f;
	C23_CHECK(bar_value.y == 2.5f);
	C23_CHECK(sizeof(union bar) == sizeof(int));

	/* 6.7.3.4p4 and 6.7.9p3: the typedef name defined twice names the one type of struct q. */
	q_value.x = 7;
	tagged_q = q_value;
	C23_CHECK(tagged_q.x == 7);
	C23_CHECK(_Generic(q_value, struct q: 1, default: 0) == 1);

	/* 6.7.3.4 EXAMPLE 1: the enumeration X has the constants A = 1 and B = 2, in whatever order they are listed. */
	x_value = A;
	C23_CHECK(x_value == 1);
	C23_CHECK(A == 1);
	C23_CHECK(B == 2);
	C23_CHECK(_Generic(x_value, enum X: 1, default: 0) == 1);

	/* 6.7.3.4 EXAMPLE 1: in the second declaration of Q, the constant C on the right names the constant of the first. */
	C23_CHECK(C == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the redeclarations in a block and the compatibility with the type of the outer scope. */
static void
check_block_scope(void)
{
	struct point file_point;
	struct point *file_pointer;
	struct outer_pair file_pair;

	/* 6.7.3.4 EXAMPLE 1: in a block, structures declared twice with the same content declare the same type. */
	struct S { int x; };
	struct T { struct S s; };
	struct S { int x; };
	struct T { struct S s; };
	struct T block_value;

	/* 6.7.3.4p9: a structure declared in a block with the tag of an outer type declares a distinct type of the same content. */
	struct point { int x; int y; };
	struct point block_point;
	struct point *block_pointer;

	/* 6.7.3.4 EXAMPLE 1: the member of the structure declared twice is the same type. */
	block_value.s.x = 9;
	C23_CHECK(block_value.s.x == 9);
	C23_CHECK(sizeof(struct T) == sizeof(int));

	/* 6.2.7p1: the two structure types of the same tag and content are compatible, so a pointer converts without a cast. */
	file_point.x = 3;
	file_point.y = 4;
	file_pointer = &file_point;
	block_pointer = file_pointer;
	C23_CHECK(block_pointer->x == 3);
	C23_CHECK(block_pointer->y == 4);

	/* 6.2.7p1: the compatible types are interchangeable in an assignment of the whole structure. */
	block_point = file_point;
	C23_CHECK(block_point.x == 3);
	C23_CHECK(block_point.y == 4);
	file_point = block_point;
	C23_CHECK(file_point.y == 4);

	/* 6.2.7p1: a pointer to the type of the block is accepted where the function expects the outer one. */
	block_point.x = 10;
	block_point.y = 20;
	C23_CHECK(sum_point(&block_point) == 30);

	/* 6.7.3.4p9 and 6.2.7p1: the compatibility is by content, so the sizes are the same. */
	C23_CHECK(sizeof(struct point) == 2 * sizeof(int));
	C23_CHECK(sizeof(file_pair) == sizeof(struct outer_pair));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the self-referential and mutually referential structures. */
static void
check_references(void)
{
	struct tnode root;
	struct tnode child;
	LINKED first;
	LINKED second;

	/* 6.7.3.4 EXAMPLE 3: a structure that holds pointers to its own type. */
	child.count = 2;
	child.left = nullptr;
	child.right = nullptr;
	root.count = 1;
	root.left = &child;
	root.right = nullptr;
	C23_CHECK(root.left->count == 2);
	C23_CHECK(root.left->left == nullptr);

	/* 6.7.3.4 EXAMPLE 3: the alternative formulation with a typedef name. */
	second.count = 20;
	second.next = nullptr;
	first.count = 10;
	first.next = &second;
	C23_CHECK(first.next->count == 20);
	C23_CHECK(_Generic(first.next, struct linked *: 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

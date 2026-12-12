/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the name spaces of identifiers.
 *
 * Clauses: 6.1.2.3.
 */

#include "c90check.h"

/* A structure whose tag, whose member and whose enclosing ordinary identifier share one spelling. */
struct name {
	int name;
};

/* A second structure with a member of the same spelling and another type. */
struct other {
	char pad;
	long name;
};

/* A union whose member has the same spelling as the tag of the structure above. */
union either {
	int name;
	char text[4];
};

/* An enumeration whose tag has the spelling of the constants' names in a different name space. */
enum color {
	color = 4
};

/* An ordinary identifier at file scope with the same spelling as a tag. */
static int other = 12;

/* Checks that tags, members, labels and ordinary identifiers use separate name spaces. */
static void check_spellings(void);

/* Checks that each structure and union has its own name space for members. */
static void check_members(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_spellings();
	check_members();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-2-3-namespaces");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks that tags, members, labels and ordinary identifiers use separate name spaces. */
static void
check_spellings(void)
{
	int name;
	struct name object;
	int visited;

	/* Gives the ordinary identifier and the member the same spelling and different values. */
	name = 3;
	object.name = 5;
	visited = 0;

	/* 6.1.2.3: the ordinary identifier, the tag and the member of one spelling do not clash. */
	C90_CHECK(name == 3);
	C90_CHECK(object.name == 5);
	C90_CHECK(sizeof(struct name) == sizeof(int));

	/* 6.1.2.3: an ordinary identifier and a structure tag of one spelling at file scope do not clash. */
	C90_CHECK(other == 12);
	C90_CHECK(sizeof(struct other) >= sizeof(long));

	/* 6.1.2.3: a label has its own name space, so it can have the spelling of an object. */
	goto name;
	visited = -1;
name:
	visited = visited + 1;
	C90_CHECK(visited == 1);

	/* 6.1.2.3: an enumeration constant is an ordinary identifier and a tag may have the same spelling. */
	C90_CHECK(color == 4);
	C90_CHECK(sizeof(enum color) == sizeof(int));
}

/* Checks that each structure and union has its own name space for members. */
static void
check_members(void)
{
	struct name first;
	struct other second;
	union either third;
	long difference;

	/* Gives the members of the same spelling in the three types different values. */
	first.name = 1;
	second.pad = 2;
	second.name = 3L;
	third.name = 4;

	/* 6.1.2.3: the members of the same spelling in different types are different objects. */
	C90_CHECK(first.name == 1);
	C90_CHECK(second.name == 3L);
	C90_CHECK(third.name == 4);
	C90_CHECK(second.pad == 2);

	/* 6.1.2.3: the member name selects the member of the type of the left operand, so offsets can differ. */
	difference = (char *)&second.name - (char *)&second;
	C90_CHECK(difference > 0);
	C90_CHECK((char *)&first.name == (char *)&first);
	C90_CHECK((char *)&third.name == (char *)&third);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: structure and union members.
 *
 * Clauses: 6.3.2.3.
 *
 * Reading a union member other than the one last stored reads the stored
 * bytes as the other type, in the byte order of the processor ABI: little
 * endian on x86_64, arm64, riscv64 and i386, big endian on ppc32, ppc64 and
 * m68k.
 */

#include "c90check.h"

/* The inner structure of a nested structure. */
struct inner {
	int low;
	int high;
};

/* A structure with a nested structure, an array and a pointer as members. */
struct outer {
	char tag;
	struct inner pair;
	int values[3];
	struct outer *next;
};

/* Three structures that share the same first two members. */
struct shape_one {
	int kind;
	int size;
	char extra_one;
};

/* The second structure with the same initial members and another tail. */
struct shape_two {
	int kind;
	int size;
	long extra_two;
};

/* The third structure with the same initial members and another tail. */
struct shape_three {
	int kind;
	int size;
	double extra_three;
};

/* A union of the three structures, whose common initial part may be inspected whichever member holds a value. */
union shapes {
	struct shape_one one;
	struct shape_two two;
	struct shape_three three;
};

/* A union that shows the bytes of an integer and an integer as the same storage. */
union bytes {
	unsigned int word;
	unsigned char byte[4];
	int signed_word;
};

/* A function that is given a union and reads the initial members. */
static int read_kind_and_size(union shapes *shape);

/* Checks the member selection of structures with the dot operator. */
static void check_dot(void);

/* Checks the member selection through pointers with the arrow operator. */
static void check_arrow(void);

/* Checks the union members that share storage and the common initial sequence. */
static void check_unions(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_dot();
	check_arrow();
	check_unions();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-2-3-members");

	/* Ends with the status of the checks. */
	return status;
}

/* A function that is given a union and reads the initial members. */
static int
read_kind_and_size(
	union shapes *shape)
{
	/* Reports the first two members through a member that was not the one stored last. */
	return shape->one.kind * 100 + shape->one.size;
}

/* Checks the member selection of structures with the dot operator. */
static void
check_dot(void)
{
	struct outer outer;
	struct inner copy;
	int index;

	/* Gives every member of the structure a value. */
	outer.tag = 't';
	outer.pair.low = 1;
	outer.pair.high = 2;
	for (index = 0; index < 3; index++)
		outer.values[index] = 10 + index;
	outer.next = &outer;

	/* 6.3.2.3: a member of a structure object is selected with a dot, and has the value stored there. */
	C90_CHECK(outer.tag == 't');
	C90_CHECK(outer.pair.low == 1);
	C90_CHECK(outer.pair.high == 2);
	C90_CHECK(outer.values[2] == 12);
	C90_CHECK(outer.next == &outer);

	/* 6.3.2.3: the member of a nested structure is selected by a chain of dots, and is an lvalue. */
	outer.pair.low = 5;
	C90_CHECK(outer.pair.low == 5);
	outer.pair.high++;
	C90_CHECK(outer.pair.high == 3);
	outer.values[1] = 77;
	C90_CHECK(outer.values[1] == 77);

	/* 6.3.2.3: a member that is a structure can be copied whole, and the copy is independent. */
	copy = outer.pair;
	copy.low = 99;
	C90_CHECK(copy.low == 99);
	C90_CHECK(outer.pair.low == 5);
	C90_CHECK(copy.high == 3);

	/* 6.3.2.3: the address of a member is in the structure, past the address of the structure for a later member. */
	C90_CHECK((char *)&outer.tag == (char *)&outer);
	C90_CHECK((char *)&outer.pair > (char *)&outer);
	C90_CHECK((char *)&outer.values[0] > (char *)&outer.pair);
	C90_CHECK(&outer.pair.high == &outer.pair.low + 1);
	C90_CHECK((char *)&outer.next > (char *)&outer.values[2]);
}

/* Checks the member selection through pointers with the arrow operator. */
static void
check_arrow(void)
{
	struct outer first;
	struct outer second;
	struct outer *pointer;

	/* Links two structures into a chain and gives them values. */
	first.tag = 'a';
	first.pair.low = 1;
	first.pair.high = 2;
	first.values[0] = 3;
	first.next = &second;
	second.tag = 'b';
	second.pair.low = 4;
	second.pair.high = 5;
	second.values[0] = 6;
	second.next = 0;
	pointer = &first;

	/* 6.3.2.3: the arrow selects a member of the object a pointer points to. */
	C90_CHECK(pointer->tag == 'a');
	C90_CHECK(pointer->pair.high == 2);
	C90_CHECK(pointer->values[0] == 3);
	C90_CHECK(pointer->next == &second);

	/* 6.3.2.3: the arrow is the same as the dot applied to the indirection. */
	C90_CHECK(pointer->tag == (*pointer).tag);
	C90_CHECK(&pointer->pair == &(*pointer).pair);

	/* 6.3.2.3: a chain of arrows follows a chain of pointers. */
	C90_CHECK(pointer->next->tag == 'b');
	C90_CHECK(pointer->next->pair.low == 4);
	C90_CHECK(pointer->next->next == 0);

	/* 6.3.2.3: a member selected through a pointer is an lvalue, so it can be changed. */
	pointer->pair.low = 100;
	C90_CHECK(first.pair.low == 100);
	pointer->next->values[0] = 60;
	C90_CHECK(second.values[0] == 60);
	pointer = pointer->next;
	C90_CHECK(pointer->tag == 'b');
	pointer->tag++;
	C90_CHECK(second.tag == 'c');
}

/* Checks the union members that share storage and the common initial sequence. */
static void
check_unions(void)
{
	union shapes shape;
	union bytes bytes;
	unsigned int rebuilt;
	int read_back;

	/* Stores through the first structure of the union. */
	shape.one.kind = 3;
	shape.one.size = 4;
	shape.one.extra_one = 'x';
	read_back = read_kind_and_size(&shape);

	/* 6.3.2.3: the members of a union overlap, so every member structure starts at the same address. */
	C90_CHECK((char *)&shape.one == (char *)&shape.two);
	C90_CHECK((char *)&shape.two == (char *)&shape.three);
	C90_CHECK(sizeof shape >= sizeof(struct shape_three));

	/* 6.3.2.3: the common initial part of structures in a union can be inspected through any of them. */
	C90_CHECK(shape.one.kind == 3);
	C90_CHECK(shape.two.kind == 3);
	C90_CHECK(shape.three.size == 4);
	C90_CHECK(read_back == 304);

	/* 6.3.2.3: after a store through another structure of the union the common part changes for all. */
	shape.three.kind = 8;
	shape.three.size = 9;
	shape.three.extra_three = 2.5;
	C90_CHECK(shape.one.kind == 8);
	C90_CHECK(shape.two.size == 9);
	C90_CHECK(read_kind_and_size(&shape) == 809);
	C90_CHECK(shape.three.extra_three == 2.5);

	/* 6.3.2.3: an integer member and a byte array member share storage, so the bytes are the ones of the target's byte order. */
	bytes.word = 0x01020304U;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	C90_CHECK(bytes.byte[0] == 1);
	C90_CHECK(bytes.byte[1] == 2);
	C90_CHECK(bytes.byte[2] == 3);
	C90_CHECK(bytes.byte[3] == 4);
	rebuilt = ((unsigned int)bytes.byte[0] << 24) | ((unsigned int)bytes.byte[1] << 16) |
		  ((unsigned int)bytes.byte[2] << 8) | (unsigned int)bytes.byte[3];
#else
	C90_CHECK(bytes.byte[0] == 4);
	C90_CHECK(bytes.byte[1] == 3);
	C90_CHECK(bytes.byte[2] == 2);
	C90_CHECK(bytes.byte[3] == 1);
	rebuilt = (unsigned int)bytes.byte[0] | ((unsigned int)bytes.byte[1] << 8) |
		  ((unsigned int)bytes.byte[2] << 16) | ((unsigned int)bytes.byte[3] << 24);
#endif
	C90_CHECK(rebuilt == 0x01020304U);

	/* 6.3.2.3: reading the other integer member of a union reads the same bits with the other signedness. */
	bytes.word = 0xffffffffU;
	C90_CHECK(bytes.signed_word == -1);
	bytes.signed_word = -2;
	C90_CHECK(bytes.word == 0xfffffffeU);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	bytes.byte[3] = 7;
#else
	bytes.byte[0] = 7;
#endif
	C90_CHECK((bytes.word & 0xffU) == 7U);
}

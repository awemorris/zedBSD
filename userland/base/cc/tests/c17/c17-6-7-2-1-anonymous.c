/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: anonymous structures and unions.
 *
 * Clauses: 6.7.2.1.
 *
 * The checks that follow from the wording of the standard hold on every
 * implementation.  The offsets and sizes the checks name exactly are the layout
 * of the 64-bit targets, which all use the LP64 data model, and are marked as
 * implementation-defined.
 */

#include <stddef.h>

#include "c17check.h"

/*
 * The structure of the example of the standard.
 *
 * Values referenced: [C17] 6.7.2.1p19 (EXAMPLE 1, the anonymous union holds an
 * anonymous structure and a named structure).
 */
struct standard_example {
	union {
		struct {
			int i, j;
		};
		struct {
			long k, l;
		} w;
	};
	int m;
};

/* A structure whose anonymous union tells how to read the value that follows the kind. */
struct variant {
	int kind;
	union {
		int number;
		double real;
		char letter;
	};
};

/* A union whose anonymous structure names the bytes of one word. */
union packed_color {
	struct {
		unsigned char red;
		unsigned char green;
		unsigned char blue;
		unsigned char alpha;
	};
	unsigned int word;
};

/* A structure that nests an anonymous union, an anonymous structure and another anonymous union. */
struct three_levels {
	union {
		struct {
			int head;
			union {
				int number;
				unsigned int bits;
			};
		};
		long wide[2];
	};
	int tail;
};

/*
 * A structure with a flexible array member that follows an anonymous structure.
 *
 * Values referenced: [C17] 6.7.2.1p26 (EXAMPLE 3, the members of an anonymous
 * structure count as members of the containing structure, so the flexible array
 * member is valid beside them).
 */
struct flexible {
	struct {
		int i;
	};
	int a[];
};

/* An object of the structure with the flexible array member; it holds no array element. */
static struct flexible flexible_header;

/*
 * The layout of the structures above on the target, in bytes: where the member
 * after the anonymous union of standard_example starts and the size of it, where
 * the anonymous union of variant starts and the size of variant, and where the
 * member after the outer union of three_levels starts and the size of it.
 *
 * The default is the LP64 data model, in which a long is 8 bytes, the union of
 * standard_example is 16 bytes and a double is aligned to 8.  The 32-bit
 * targets make a long 4 bytes, which shrinks standard_example and three_levels
 * to 12; i386 and m68k align a double to 4 and 2, so the union of variant
 * follows the int at 4; ppc32 aligns a double to 8, as the LP64 targets do.
 */
#if defined(__i386__) || defined(__m68k__)
#define STANDARD_EXAMPLE_M 8
#define STANDARD_EXAMPLE_SIZE 12
#define VARIANT_UNION 4
#define VARIANT_SIZE 12
#define THREE_LEVELS_TAIL 8
#define THREE_LEVELS_SIZE 12
#elif defined(__powerpc__) && !defined(__powerpc64__)
#define STANDARD_EXAMPLE_M 8
#define STANDARD_EXAMPLE_SIZE 12
#define VARIANT_UNION 8
#define VARIANT_SIZE 16
#define THREE_LEVELS_TAIL 8
#define THREE_LEVELS_SIZE 12
#else
#define STANDARD_EXAMPLE_M 16
#define STANDARD_EXAMPLE_SIZE 24
#define VARIANT_UNION 8
#define VARIANT_SIZE 16
#define THREE_LEVELS_TAIL 16
#define THREE_LEVELS_SIZE 24
#endif

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the members of the anonymous union and structures of the standard's example. */
static void check_standard_example(void);

/* Checks that the members of an anonymous union overlay each other. */
static void check_union_overlay(void);

/* Checks that the members of an anonymous structure follow each other. */
static void check_structure_order(void);

/* Checks anonymous members that are nested in each other. */
static void check_nesting(void);

/* Checks an anonymous structure in a union and the use of a member through a pointer and a copy. */
static void check_access_paths(void);

/* Checks the structure whose flexible array member follows an anonymous structure. */
static void check_flexible_array(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_standard_example();
	check_union_overlay();
	check_structure_order();
	check_nesting();
	check_access_paths();
	check_flexible_array();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 6);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-2-1-anonymous");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the members of the anonymous union and structures of the standard's example. */
static void
check_standard_example(void)
{
	struct standard_example value;

	/* 6.7.2.1p19: v1.i = 2 is valid, since the members of an anonymous structure belong to the containing structure. */
	value.i = 2;
	value.j = 3;
	value.m = 4;
	C17_CHECK(value.i == 2);
	C17_CHECK(value.j == 3);
	C17_CHECK(value.m == 4);

	/* 6.7.2.1p19: v1.w.k = 5 is valid, since w is a named member of the anonymous union. */
	value.w.k = 5;
	value.w.l = 6;
	C17_CHECK(value.w.k == 5);
	C17_CHECK(value.w.l == 6);

	/* 6.7.2.1p13: the members of the anonymous union are members of the containing structure, so offsetof names them. */
	C17_CHECK(offsetof(struct standard_example, i) == offsetof(struct standard_example, w));
	C17_CHECK(offsetof(struct standard_example, j) > offsetof(struct standard_example, i));
	C17_CHECK(offsetof(struct standard_example, m) >= offsetof(struct standard_example, w) + sizeof(value.w));

	/* 6.7.2.1p13 (implementation-defined layout): i at 0, j at 4, w at 0, m after the union (16 bytes of w with an 8-byte long, 8 with a 4-byte long). */
	C17_CHECK(offsetof(struct standard_example, i) == 0);
	C17_CHECK(offsetof(struct standard_example, j) == 4);
	C17_CHECK(offsetof(struct standard_example, w) == 0);
	C17_CHECK(offsetof(struct standard_example, m) == STANDARD_EXAMPLE_M);
	C17_CHECK(sizeof(struct standard_example) == STANDARD_EXAMPLE_SIZE);

	/* 6.7.2.1p13: the member keeps the type it was declared with. */
	C17_CHECK(sizeof(value.i) == sizeof(int));
	C17_CHECK(sizeof(value.w.k) == sizeof(long));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the members of an anonymous union overlay each other. */
static void
check_union_overlay(void)
{
	struct standard_example value;
	struct variant variant_value;

	/* 6.7.2.1p16: a pointer to a union, suitably converted, points to each member, so all members share one address. */
	C17_CHECK((void *)&value.i == (void *)&value.w);

	/* 6.7.2.1p16: the members of an anonymous union of a structure start at one address, whichever member is named. */
	C17_CHECK((void *)&variant_value.number == (void *)&variant_value.real);
	C17_CHECK((void *)&variant_value.real == (void *)&variant_value.letter);
	C17_CHECK(offsetof(struct variant, number) == offsetof(struct variant, real));
	C17_CHECK(offsetof(struct variant, real) == offsetof(struct variant, letter));

	/* 6.7.2.1p16: the union holds the value of the member stored last, whichever it is. */
	variant_value.kind = 1;
	variant_value.number = 42;
	C17_CHECK(variant_value.number == 42);
	variant_value.kind = 2;
	variant_value.real = 2.5;
	C17_CHECK(variant_value.real == 2.5);
	variant_value.kind = 3;
	variant_value.letter = 'q';
	C17_CHECK(variant_value.letter == 'q');

	/* 6.7.2.1p14 (implementation-defined layout): kind at 0, the union after the gap the alignment of a double leaves (none on i386 and m68k). */
	C17_CHECK(offsetof(struct variant, kind) == 0);
	C17_CHECK(offsetof(struct variant, number) == VARIANT_UNION);
	C17_CHECK(sizeof(struct variant) == VARIANT_SIZE);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the members of an anonymous structure follow each other. */
static void
check_structure_order(void)
{
	union packed_color color;
	struct standard_example value;

	/* 6.7.2.1p15: the members of a structure are allocated in the order of declaration, with increasing addresses. */
	C17_CHECK(offsetof(union packed_color, green) > offsetof(union packed_color, red));
	C17_CHECK(offsetof(union packed_color, blue) > offsetof(union packed_color, green));
	C17_CHECK(offsetof(union packed_color, alpha) > offsetof(union packed_color, blue));
	C17_CHECK((char *)&value.j > (char *)&value.i);

	/* 6.7.2.1p15: a pointer to a structure points to its first member, so the first member of the anonymous structure and the union share an address. */
	C17_CHECK((void *)&color.red == (void *)&color.word);
	C17_CHECK((void *)&color == (void *)&color.red);

	/* 6.7.2.1p13: each member of the anonymous structure is a member of the union and holds its own value. */
	color.red = 10;
	color.green = 20;
	color.blue = 30;
	color.alpha = 40;
	C17_CHECK(color.red == 10);
	C17_CHECK(color.green == 20);
	C17_CHECK(color.blue == 30);
	C17_CHECK(color.alpha == 40);

	/* 6.7.2.1p14 (implementation-defined layout): four bytes with no padding, one after the other, 4 in all. */
	C17_CHECK(offsetof(union packed_color, red) == 0);
	C17_CHECK(offsetof(union packed_color, green) == 1);
	C17_CHECK(offsetof(union packed_color, blue) == 2);
	C17_CHECK(offsetof(union packed_color, alpha) == 3);
	C17_CHECK(sizeof(union packed_color) == 4);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks anonymous members that are nested in each other. */
static void
check_nesting(void)
{
	struct three_levels value;

	/* 6.7.2.1p13: the rule applies recursively, so a member three levels down is a member of the outer structure. */
	value.head = 11;
	value.number = 7;
	value.tail = 13;
	C17_CHECK(value.head == 11);
	C17_CHECK(value.number == 7);
	C17_CHECK(value.tail == 13);

	/* 6.2.5p9: a nonnegative value has the same representation in the signed and the unsigned type, so the other member reads it. */
	C17_CHECK(value.bits == 7U);
	value.bits = 9U;
	C17_CHECK(value.number == 9);

	/* 6.7.2.1p16: the members of the innermost union share an address, and so do the members of the outer union. */
	C17_CHECK((void *)&value.number == (void *)&value.bits);
	C17_CHECK((void *)&value.head == (void *)value.wide);
	C17_CHECK(offsetof(struct three_levels, head) == offsetof(struct three_levels, wide));
	C17_CHECK(offsetof(struct three_levels, number) > offsetof(struct three_levels, head));

	/* 6.7.2.1p16: the outer union is at least as large as its largest member, so the member that follows it comes after. */
	C17_CHECK(offsetof(struct three_levels, tail) >= sizeof(value.wide));

	/* 6.7.2.1p14 (implementation-defined layout): head at 0, the inner union at 4, wide at 0, tail after the outer union. */
	C17_CHECK(offsetof(struct three_levels, head) == 0);
	C17_CHECK(offsetof(struct three_levels, number) == 4);
	C17_CHECK(offsetof(struct three_levels, bits) == 4);
	C17_CHECK(offsetof(struct three_levels, wide) == 0);
	C17_CHECK(offsetof(struct three_levels, tail) == THREE_LEVELS_TAIL);
	C17_CHECK(sizeof(struct three_levels) == THREE_LEVELS_SIZE);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks an anonymous structure in a union and the use of a member through a pointer and a copy. */
static void
check_access_paths(void)
{
	struct three_levels original;
	struct three_levels copy;
	struct three_levels *pointer;
	struct variant list[3];
	int index;

	/* 6.7.2.1p13: a member of an anonymous union is reached through a pointer to the containing structure. */
	pointer = &original;
	pointer->head = 21;
	pointer->number = 22;
	pointer->tail = 23;
	C17_CHECK(original.head == 21);
	C17_CHECK(original.number == 22);
	C17_CHECK(original.tail == 23);

	/* 6.7.2.1p13: copying the structure copies the anonymous members too. */
	copy = original;
	C17_CHECK(copy.head == 21);
	C17_CHECK(copy.number == 22);
	C17_CHECK(copy.tail == 23);

	/* The copy is a separate object, so a store into it leaves the original alone. */
	copy.number = 99;
	C17_CHECK(original.number == 22);
	C17_CHECK(copy.number == 99);

	/* 6.7.2.1p13: the members work as array elements of the containing structure too. */
	for (index = 0; index < 3; index++) {
		list[index].kind = index;
		list[index].number = index * 10;
	}
	C17_CHECK(list[0].kind == 0);
	C17_CHECK(list[1].kind == 1);
	C17_CHECK(list[2].kind == 2);
	C17_CHECK(list[0].number == 0);
	C17_CHECK(list[1].number == 10);
	C17_CHECK(list[2].number == 20);
	list[1].real = 3.25;
	C17_CHECK(list[1].real == 3.25);
	C17_CHECK(list[2].number == 20);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the structure whose flexible array member follows an anonymous structure. */
static void
check_flexible_array(void)
{
	/* 6.7.2.1p26: the named member of the anonymous structure is usable like a member of the containing structure. */
	flexible_header.i = 8;
	C17_CHECK(flexible_header.i == 8);

	/* 6.7.2.1p18: the flexible array member adds no size to the structure, and it follows the member before it. */
	C17_CHECK(offsetof(struct flexible, i) == 0);
	C17_CHECK(offsetof(struct flexible, a) >= sizeof(int));
	C17_CHECK(sizeof(struct flexible) >= sizeof(int));

	/* 6.7.2.1p14 (implementation-defined layout): i at 0, the array at 4, 4 in all. */
	C17_CHECK(offsetof(struct flexible, a) == 4);
	C17_CHECK(sizeof(struct flexible) == 4);

	/* Records that this group of checks ran. */
	groups_run++;
}

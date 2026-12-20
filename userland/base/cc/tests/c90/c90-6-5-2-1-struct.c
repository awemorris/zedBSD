/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: structure and union specifiers, and bit-fields.
 *
 * Clauses: 6.5.2.1.
 *
 * The bit-fields are laid out as the processor ABIs lay them out: within a
 * storage unit the first field takes the low-order bits on the little-endian
 * targets and the high-order bits on the big-endian ones (ppc32, ppc64,
 * m68k), a field does not cross the boundary of its declared type (on m68k
 * it only has to lie in a window of the type's size that starts at a
 * multiple of 2 bytes, so it may continue across a unit), and a plain int
 * bit-field is signed.  These are implementation-defined in the standard.  The members are aligned as the ABIs say: i386 aligns double to
 * 4, and m68k aligns every type wider than a byte to 2.
 */

#include <stddef.h>

#include "c90check.h"

/* The offsets and the size of struct layout, and the alignments of int and double in it, by the target's ABI. */
#if defined(__m68k__)
#define LAYOUT_NUMBER 2
#define LAYOUT_SMALL 6
#define LAYOUT_REAL 8
#define LAYOUT_TAIL 16
#define LAYOUT_SIZE 18
#define ALIGN_INT 2
#define ALIGN_DOUBLE 2
#elif defined(__i386__)
#define LAYOUT_NUMBER 4
#define LAYOUT_SMALL 8
#define LAYOUT_REAL 12
#define LAYOUT_TAIL 20
#define LAYOUT_SIZE 24
#define ALIGN_INT 4
#define ALIGN_DOUBLE 4
#else
#define LAYOUT_NUMBER 4
#define LAYOUT_SMALL 8
#define LAYOUT_REAL 16
#define LAYOUT_TAIL 24
#define LAYOUT_SIZE 32
#define ALIGN_INT 4
#define ALIGN_DOUBLE 8
#endif

/*
 * The bit-field layouts by byte order and by the m68k rule that a bit-field
 * only has to lie in a window of its type's size at a multiple of 2: the
 * values of the overlaid unsigned int, and the sizes of the structures whose
 * fields need a second unit.
 */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define NIBBLES_WHOLE 0x12000000U
#define GAP_WHOLE 0xa0b00000U
#else
#define NIBBLES_WHOLE 0x21U
#define GAP_WHOLE 0xb0aU
#endif
#if defined(__m68k__)
#define SIZE_CROSSING 6
#define SIZE_ZERO_WIDTH 4
#else
#define SIZE_CROSSING 8
#define SIZE_ZERO_WIDTH 8
#endif

/* A structure of members of different sizes, whose addresses and offsets are compared. */
struct layout {
	char letter;
	int number;
	short small;
	double real;
	char tail;
};

/* A structure that holds structures and arrays, which keep their own layout inside. */
struct nested {
	struct layout inner;
	int values[3];
	char name[5];
};

/* A structure that points at its own type. */
struct node {
	int value;
	struct node *next;
};

/* A structure of bit-fields of the three signedness spellings. */
struct fields {
	unsigned int unsigned_field : 3;
	signed int signed_field : 4;
	int plain_field : 5;
	unsigned int top : 20;
};

/* A union that overlays a structure of bit-fields with an integer to show their positions. */
union two_nibbles {
	struct {
		unsigned int low : 4;
		unsigned int high : 4;
	} parts;
	unsigned int whole;
};

/* A union with an unnamed bit-field between two named ones, overlaid with an integer. */
union with_gap {
	struct {
		unsigned int first : 4;
		unsigned int : 4;
		unsigned int second : 4;
	} parts;
	unsigned int whole;
};

/* A structure whose second field does not fit in the rest of the unit of the first. */
struct crossing {
	unsigned int first : 30;
	unsigned int second : 6;
};

#if defined(__m68k__)
/* The crossing structure overlaid with its bytes, to show where its fields are placed. */
union crossing_bytes {
	struct crossing fields;
	unsigned char bytes[6];
};
#endif

/* A structure with a zero-width bit-field that forces the next field to the next unit. */
struct zero_width {
	unsigned int first : 3;
	unsigned int : 0;
	unsigned int second : 3;
};

/* A union of an integer, a double and an array, whose members share one address. */
union overlay {
	int number;
	double real;
	char bytes[5];
};

/* Checks the order and the addresses of the members of a structure. */
static void check_member_order(void);

/* Checks nested structures and structures that point to themselves. */
static void check_nested_and_linked(void);

/* Checks the unions. */
static void check_unions(void);

/* Checks the value ranges and the signedness of bit-fields. */
static void check_bit_field_values(void);

/* Checks the positions of bit-fields in their storage units. */
static void check_bit_field_layout(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_member_order();
	check_nested_and_linked();
	check_unions();
	check_bit_field_values();
	check_bit_field_layout();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-2-1-struct");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the order and the addresses of the members of a structure. */
static void
check_member_order(void)
{
	struct layout layout;

	/* Gives every member a value so that the members can be read back. */
	layout.letter = 'L';
	layout.number = 1234;
	layout.small = -5;
	layout.real = 0.125;
	layout.tail = 'T';

	/* 6.5.2.1: the members are stored in the order they are declared, so their addresses increase. */
	C90_CHECK((char *)&layout.letter < (char *)&layout.number);
	C90_CHECK((char *)&layout.number < (char *)&layout.small);
	C90_CHECK((char *)&layout.small < (char *)&layout.real);
	C90_CHECK((char *)&layout.real < (char *)&layout.tail);

	/* 6.5.2.1: the address of the first member is the address of the structure itself. */
	C90_CHECK((char *)&layout.letter == (char *)&layout);
	C90_CHECK((void *)&layout == (void *)&layout.letter);
	C90_CHECK(offsetof(struct layout, letter) == 0);

	/* 6.5.2.1: the members do not overlap, so the difference of addresses is at least the size of the earlier member. */
	C90_CHECK(offsetof(struct layout, number) >= sizeof(char));
	C90_CHECK(offsetof(struct layout, small) >= offsetof(struct layout, number) + sizeof(int));
	C90_CHECK(offsetof(struct layout, real) >= offsetof(struct layout, small) + sizeof(short));
	C90_CHECK(offsetof(struct layout, tail) >= offsetof(struct layout, real) + sizeof(double));

	/* 6.5.2.1: padding is added so that each member is suitably aligned, in the way of the processor ABI. */
	C90_CHECK(offsetof(struct layout, number) == LAYOUT_NUMBER);
	C90_CHECK(offsetof(struct layout, small) == LAYOUT_SMALL);
	C90_CHECK(offsetof(struct layout, real) == LAYOUT_REAL);
	C90_CHECK(offsetof(struct layout, tail) == LAYOUT_TAIL);
	C90_CHECK(sizeof(struct layout) == LAYOUT_SIZE);
	C90_CHECK(offsetof(struct layout, number) % ALIGN_INT == 0);
	C90_CHECK(offsetof(struct layout, real) % ALIGN_DOUBLE == 0);

	/* 6.5.2.1: the members keep their values and can be changed independently. */
	layout.number = 99;
	C90_CHECK(layout.letter == 'L');
	C90_CHECK(layout.small == -5);
	C90_CHECK(layout.real == 0.125);
	C90_CHECK(layout.tail == 'T');
	C90_CHECK(layout.number == 99);
}

/* Checks nested structures and structures that point to themselves. */
static void
check_nested_and_linked(void)
{
	struct nested nested;
	struct node first;
	struct node second;
	struct node third;
	struct node *cursor;
	int total;

	/* Gives the nested structure values and links three nodes in a list. */
	nested.inner.letter = 'n';
	nested.inner.number = 42;
	nested.values[0] = 1;
	nested.values[1] = 2;
	nested.values[2] = 3;
	nested.name[0] = 'x';
	first.value = 1;
	first.next = &second;
	second.value = 2;
	second.next = &third;
	third.value = 3;
	third.next = 0;
	total = 0;

	/* 6.5.2.1: a member that is a structure or an array keeps its own layout inside the enclosing structure. */
	C90_CHECK(nested.inner.letter == 'n');
	C90_CHECK(nested.inner.number == 42);
	C90_CHECK(nested.values[2] == 3);
	C90_CHECK((char *)&nested.inner == (char *)&nested);
	C90_CHECK((char *)&nested.values[0] >= (char *)&nested + sizeof(struct layout));
	C90_CHECK(sizeof nested.values == 3 * sizeof(int));
	C90_CHECK(sizeof nested.inner == sizeof(struct layout));

	/* 6.5.2.1: a structure can contain a pointer to its own type, which links objects together. */
	C90_CHECK(first.next == &second);
	C90_CHECK(first.next->next == &third);
	C90_CHECK(first.next->next->next == 0);
	for (cursor = &first; cursor != 0; cursor = cursor->next)
		total = total + cursor->value;
	C90_CHECK(total == 6);
}

/* Checks the unions. */
static void
check_unions(void)
{
	union overlay overlay;
	union overlay copy;

	/* Stores through the double member. */
	overlay.real = 1.0;

	/* 6.5.2.1: the members of a union are at the same address, so storing one changes the bytes of the others. */
	C90_CHECK((char *)&overlay.number == (char *)&overlay.real);
	C90_CHECK((char *)&overlay.bytes[0] == (char *)&overlay.real);
	C90_CHECK((void *)&overlay == (void *)&overlay.number);

	/* 6.5.2.1: the size of a union is at least the size of its largest member and a multiple of its alignment. */
	C90_CHECK(sizeof overlay >= sizeof(double));
	C90_CHECK(sizeof overlay >= sizeof overlay.bytes);
	C90_CHECK(sizeof overlay == 8);

	/* 6.5.2.1: a store into one member and a read of the same member returns the value stored. */
	overlay.number = 77;
	C90_CHECK(overlay.number == 77);
	overlay.bytes[0] = 'z';
	C90_CHECK(overlay.bytes[0] == 'z');
	overlay.real = 4.5;
	C90_CHECK(overlay.real == 4.5);

	/* 6.5.2.1: a union can be copied as a whole, which copies all of its bytes. */
	copy = overlay;
	C90_CHECK(copy.real == 4.5);
}

/* Checks the value ranges and the signedness of bit-fields. */
static void
check_bit_field_values(void)
{
	struct fields fields;

	/* Starts the fields at zero. */
	fields.unsigned_field = 0;
	fields.signed_field = 0;
	fields.plain_field = 0;
	fields.top = 0;

	/* 6.5.2.1: an unsigned bit-field holds the values from zero to two to its width minus one. */
	fields.unsigned_field = 7;
	C90_CHECK(fields.unsigned_field == 7);
	fields.unsigned_field = 0;
	C90_CHECK(fields.unsigned_field == 0);
	fields.top = 1048575;
	C90_CHECK(fields.top == 1048575);

	/* 6.5.2.1: an unsigned bit-field wraps modulo two to its width when a larger value is assigned. */
	fields.unsigned_field = 9;
	C90_CHECK(fields.unsigned_field == 1);
	fields.unsigned_field = 8;
	C90_CHECK(fields.unsigned_field == 0);

	/* 6.5.2.1: a signed bit-field of width four holds the values from -8 to 7, as two's complement does. */
	fields.signed_field = 7;
	C90_CHECK(fields.signed_field == 7);
	fields.signed_field = -8;
	C90_CHECK(fields.signed_field == -8);
	fields.signed_field = -1;
	C90_CHECK(fields.signed_field == -1);

	/* 6.5.2.1: a plain int bit-field is signed in this implementation, and wraps like the signed one. */
	fields.plain_field = 15;
	C90_CHECK(fields.plain_field == 15);
	fields.plain_field = -16;
	C90_CHECK(fields.plain_field == -16);
	fields.plain_field = 16;
	C90_CHECK(fields.plain_field == -16);
	fields.plain_field = 31;
	C90_CHECK(fields.plain_field == -1);

	/* 6.5.2.1: the fields are independent, so changing one leaves the others as they were. */
	fields.unsigned_field = 5;
	fields.signed_field = -3;
	fields.plain_field = 9;
	fields.top = 123456;
	C90_CHECK(fields.unsigned_field == 5);
	C90_CHECK(fields.signed_field == -3);
	C90_CHECK(fields.plain_field == 9);
	C90_CHECK(fields.top == 123456);

	/* 6.5.2.1: the fields take part in expressions as the integers they hold, including compound assignments. */
	fields.unsigned_field += 2;
	C90_CHECK(fields.unsigned_field == 7);
	fields.unsigned_field++;
	C90_CHECK(fields.unsigned_field == 0);
	fields.signed_field *= 2;
	C90_CHECK(fields.signed_field == -6);
	C90_CHECK(fields.signed_field + fields.plain_field == 3);
}

/* Checks the positions of bit-fields in their storage units. */
static void
check_bit_field_layout(void)
{
	union two_nibbles nibbles;
	union with_gap gap;
	struct crossing crossing;
	struct zero_width zero_width;
#if defined(__m68k__)
	union crossing_bytes crossing_bytes;
	int index;
#endif

	/* Fills the overlay unions through their bit-fields. */
	nibbles.whole = 0;
	nibbles.parts.low = 1;
	nibbles.parts.high = 2;
	gap.whole = 0;
	gap.parts.first = 0xa;
	gap.parts.second = 0xb;
	crossing.first = 1;
	crossing.second = 2;
	zero_width.first = 3;
	zero_width.second = 4;

	/* 6.5.2.1: the first field of a storage unit takes the low-order bits on the little-endian targets and the high-order bits on the big-endian ones. */
	C90_CHECK(nibbles.whole == NIBBLES_WHOLE);
	C90_CHECK(sizeof nibbles == 4);

	/* 6.5.2.1: an unnamed bit-field skips its bits, and the following field starts after them. */
	C90_CHECK(gap.whole == GAP_WHOLE);
	C90_CHECK(gap.parts.first == 0xa);
	C90_CHECK(gap.parts.second == 0xb);

	/* 6.5.2.1: a bit-field that does not fit in the rest of the unit goes to the next unit, so the two units give eight bytes. */
	/* On m68k it needs only a window of four bytes that starts at a multiple of two, so it continues across the unit and the structure takes six bytes. */
	C90_CHECK(crossing.first == 1);
	C90_CHECK(crossing.second == 2);
	C90_CHECK(sizeof(struct crossing) == SIZE_CROSSING);
#if defined(__m68k__)
	/* The first field is bits 0 to 29 from the high end and the second bits 30 to 35, so the second one lies across the fourth and the fifth byte. */
	for (index = 0; index < 6; index++)
		crossing_bytes.bytes[index] = 0;
	crossing_bytes.fields.first = 1;
	crossing_bytes.fields.second = 2;
	C90_CHECK(crossing_bytes.bytes[0] == 0x00);
	C90_CHECK(crossing_bytes.bytes[1] == 0x00);
	C90_CHECK(crossing_bytes.bytes[2] == 0x00);
	C90_CHECK(crossing_bytes.bytes[3] == 0x04);
	C90_CHECK(crossing_bytes.bytes[4] == 0x20);
	C90_CHECK(crossing_bytes.bytes[5] == 0x00);
#endif

	/* 6.5.2.1: a bit-field of width zero ends the current unit, so the next field starts a new one (at the next multiple of the alignment of int, two bytes on m68k). */
	C90_CHECK(zero_width.first == 3);
	C90_CHECK(zero_width.second == 4);
	C90_CHECK(sizeof(struct zero_width) == SIZE_ZERO_WIDTH);

	/* 6.5.2.1: bit-fields that together fill exactly one unit take the size of that unit. */
	C90_CHECK(sizeof(struct fields) == 4);
}

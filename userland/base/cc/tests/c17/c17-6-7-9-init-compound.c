/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: designated initializers of anonymous members and compound literals.
 *
 * Clauses: 6.7.9, 6.7.2.1, 6.5.2.5.
 *
 * A designator names a member of the object being initialized, and the members
 * of an anonymous structure or union are members of the containing structure
 * (6.7.2.1p13).  The checks hold only designators, never a positional
 * initializer for an anonymous member, whose order the text leaves open.  The
 * members that no initializer reaches are zero (6.7.9p19 and p21).
 */

#include <stddef.h>

#include "c17check.h"

/*
 * Some checks name a subobject twice on purpose, to see the later initializer
 * win (6.7.9p19); the host compiler that warns about such an override is told
 * the program means it.
 */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Winitializer-overrides"
#endif

/* A structure with an anonymous union followed by an anonymous structure. */
struct anon_record {
	int tag;
	union {
		int whole;
		float real;
	};
	struct {
		short low;
		short high;
	};
};

/* A structure with an anonymous structure and an array inside one anonymous union. */
struct nested_record {
	char kind;
	union {
		struct {
			int x;
			int y;
		};
		long pair[2];
	};
	int last;
};

/* A structure used by the example of the standard that shows one object per compound literal. */
struct single_object {
	int i;
};

/*
 * The objects of static storage duration with designated initializers.
 *
 * Values referenced: [C17] 6.7.9p10 and p19 (an object of static storage duration
 * that is not initialized explicitly is zero, and a union takes zero in its first
 * named member) and 6.7.9p4 (the initializers are constant expressions).
 */
static struct anon_record file_whole = { .tag = 1, .whole = 7, .low = 3, .high = 4 };
static struct anon_record file_real = { .real = 2.5f };
static struct anon_record file_low_only = { .low = 9 };
static struct anon_record file_zero;
static struct anon_record file_list[3] = {
	[1] = { .low = 7 },
	[2] = { .tag = 4, .real = 0.5f }
};
static struct nested_record file_nested = { .kind = 'k', .x = 10, .y = 20, .last = 30 };

/*
 * The compound literals of the file scope.
 *
 * Values referenced: [C17] 6.5.2.5p5 and p8 (a compound literal outside a function
 * has static storage duration, and its initializers are constant), EXAMPLE 1.
 */
static int *file_array = (int[]){ 2, 4 };
static struct anon_record *file_record = &(struct anon_record){ .tag = 9, .whole = 8 };

/* Returns the sum of the two members of the anonymous structure of a record, taken by value. */
static int sum_halves(struct anon_record record);

/* Returns the member of the anonymous union of a record, taken through a pointer. */
static int read_whole(const struct anon_record *record);

/* Returns whether each compound literal created a single object in its scope; the example of the standard. */
static int single_object_per_scope(void);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the initialization of objects of static storage duration. */
static void check_static_initializers(void);

/* Checks the initialization of objects of automatic storage duration. */
static void check_automatic_initializers(void);

/* Checks the rules for a designator: continuation, overriding and paths into arrays. */
static void check_designator_rules(void);

/* Checks designators that reach through anonymous members that are nested. */
static void check_nested_designators(void);

/* Checks compound literals of the file scope and of a block. */
static void check_compound_literals(void);

/* Checks compound literals that hold designators of anonymous members. */
static void check_compound_designators(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_static_initializers();
	check_automatic_initializers();
	check_designator_rules();
	check_nested_designators();
	check_compound_literals();
	check_compound_designators();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 6);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-9-init-compound");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns the sum of the two members of the anonymous structure of a record, taken by value. */
static int
sum_halves(
	struct anon_record record)
{
	int sum;

	/* Adds the two members of the anonymous structure, which belong to the record. */
	sum = record.low + record.high;

	/* Returns the sum. */
	return sum;
}

/* Returns the member of the anonymous union of a record, taken through a pointer. */
static int
read_whole(
	const struct anon_record *record)
{
	/* Reads the member of the anonymous union through the pointer. */
	return record->whole;
}

/* Returns whether each compound literal created a single object in its scope; the example of the standard. */
static int
single_object_per_scope(void)
{
	struct single_object *current;
	struct single_object *previous;
	int counter;

	/* Starts with no object and a counter that the literal's initializer takes values from. */
	current = 0;
	counter = 0;

	/*
	 * 6.5.2.5p15 EXAMPLE 8: the label and the jump keep both passes in one block, so the
	 * compound literal is one object in that block, and the second pass stores into it.
	 */
again:
	previous = current;
	current = &((struct single_object){ counter++ });
	if (counter < 2) {
		goto again;
	}

	/* The same object both times, holding the value of the second pass. */
	if (current == previous && previous->i == 1) {
		return 1;
	}

	/* Two objects were made, or the value is wrong. */
	return 0;
}

/* Checks the initialization of objects of static storage duration. */
static void
check_static_initializers(void)
{
	/* 6.7.9p17: a designator names a member of an anonymous structure or union as it names a member of the containing structure. */
	C17_CHECK(file_whole.tag == 1);
	C17_CHECK(file_whole.whole == 7);
	C17_CHECK(file_whole.low == 3);
	C17_CHECK(file_whole.high == 4);

	/* 6.7.9p19: a designator of the second member of the union initializes that member; the others are zero. */
	C17_CHECK(file_real.real == 2.5f);
	C17_CHECK(file_real.tag == 0);
	C17_CHECK(file_real.low == 0);
	C17_CHECK(file_real.high == 0);

	/* 6.7.9p10 and p19: the union that no designator reaches holds zero in its first named member, and the other members are zero. */
	C17_CHECK(file_low_only.low == 9);
	C17_CHECK(file_low_only.high == 0);
	C17_CHECK(file_low_only.tag == 0);
	C17_CHECK(file_low_only.whole == 0);

	/* 6.7.9p10: an object that has no initializer is zero in every member. */
	C17_CHECK(file_zero.tag == 0);
	C17_CHECK(file_zero.whole == 0);
	C17_CHECK(file_zero.low == 0);
	C17_CHECK(file_zero.high == 0);

	/* 6.7.9p17 and p19: a designator of an array element starts that element, and the elements it skips are zero. */
	C17_CHECK(file_list[0].tag == 0);
	C17_CHECK(file_list[0].low == 0);
	C17_CHECK(file_list[1].low == 7);
	C17_CHECK(file_list[1].high == 0);
	C17_CHECK(file_list[2].tag == 4);
	C17_CHECK(file_list[2].real == 0.5f);
	C17_CHECK(file_list[2].low == 0);

	/* 6.7.9p17: the designators reach members two levels down, in an anonymous structure inside an anonymous union. */
	C17_CHECK(file_nested.kind == 'k');
	C17_CHECK(file_nested.x == 10);
	C17_CHECK(file_nested.y == 20);
	C17_CHECK(file_nested.last == 30);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the initialization of objects of automatic storage duration. */
static void
check_automatic_initializers(void)
{
	int base = 20;
	struct anon_record computed = { .tag = base + 1, .whole = base * 2, .low = (short)(base / 4), .high = (short)(base / 5) };
	struct anon_record partial = { .tag = 3 };
	struct anon_record real_first = { .real = 6.5f, .high = 2 };

	/* 6.7.9p4: only an object of static or thread storage duration needs constant initializers; base is 20, so 21, 40, 5 and 4. */
	C17_CHECK(computed.tag == 21);
	C17_CHECK(computed.whole == 40);
	C17_CHECK(computed.low == 5);
	C17_CHECK(computed.high == 4);

	/* 6.7.9p19 and p21: the members that no designator reaches are zero, for an automatic object too. */
	C17_CHECK(partial.tag == 3);
	C17_CHECK(partial.whole == 0);
	C17_CHECK(partial.low == 0);
	C17_CHECK(partial.high == 0);

	/* 6.7.9p19: a designator of the other union member initializes that member. */
	C17_CHECK(real_first.real == 6.5f);
	C17_CHECK(real_first.high == 2);
	C17_CHECK(real_first.low == 0);
	C17_CHECK(real_first.tag == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the rules for a designator: continuation, overriding and paths into arrays. */
static void
check_designator_rules(void)
{
	struct anon_record continued = { .low = 5, 6 };
	struct anon_record overridden = { .tag = 1, .tag = 2, .whole = 3, .real = 4.5f };
	struct anon_record list[2] = { [1].high = 5 };
	struct anon_record from_value = { .tag = 8, .whole = 9 };
	struct anon_record copy = from_value;

	/* 6.7.9p17: after a designator, initialization continues with the next subobject, so 6 goes to the member after low. */
	C17_CHECK(continued.low == 5);
	C17_CHECK(continued.high == 6);
	C17_CHECK(continued.tag == 0);

	/* 6.7.9p19: an initializer that comes later overrides an earlier one for the same subobject, also across union members. */
	C17_CHECK(overridden.tag == 2);
	C17_CHECK(overridden.real == 4.5f);

	/* 6.7.9p17 and p18: a designator list names a member of an element of the array, [1].high, and the rest is zero. */
	C17_CHECK(list[0].tag == 0);
	C17_CHECK(list[0].high == 0);
	C17_CHECK(list[1].high == 5);
	C17_CHECK(list[1].low == 0);
	C17_CHECK(list[1].whole == 0);

	/* 6.7.9p13: an object of automatic storage duration is also initialized by a single expression of the same structure type. */
	C17_CHECK(copy.tag == 8);
	C17_CHECK(copy.whole == 9);
	C17_CHECK(copy.low == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks designators that reach through anonymous members that are nested. */
static void
check_nested_designators(void)
{
	struct nested_record by_member = { .kind = 'a', .y = 2, .last = 3 };
	struct nested_record by_array = { .kind = 'b', .pair = { 5, 6 }, .last = 7 };
	struct nested_record later_member = { .pair = { 1, 2 }, .x = 9 };

	/* 6.7.9p17: a designator of a member of the inner structure starts that structure; the member before it is zero. */
	C17_CHECK(by_member.kind == 'a');
	C17_CHECK(by_member.x == 0);
	C17_CHECK(by_member.y == 2);
	C17_CHECK(by_member.last == 3);

	/* 6.7.9p17: a designator of the other member of the outer union initializes the array. */
	C17_CHECK(by_array.kind == 'b');
	C17_CHECK(by_array.pair[0] == 5);
	C17_CHECK(by_array.pair[1] == 6);
	C17_CHECK(by_array.last == 7);

	/* 6.7.9p19: a later designator of the structure member overrides the array that came first in the union. */
	C17_CHECK(later_member.x == 9);
	C17_CHECK(later_member.kind == 0);
	C17_CHECK(later_member.last == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks compound literals of the file scope and of a block. */
static void
check_compound_literals(void)
{
	int *numbers;
	const int *constants;
	char *text;
	int sum;
	int index;
	int *each;
	size_t size;
	int *zero_filled;

	/* 6.5.2.5p8 EXAMPLE 1: a compound literal of the file scope is an object of static storage duration. */
	C17_CHECK(file_array[0] == 2);
	C17_CHECK(file_array[1] == 4);
	C17_CHECK(file_record->tag == 9);
	C17_CHECK(file_record->whole == 8);
	C17_CHECK(file_record->low == 0);

	/* 6.5.2.5p4: the size of an array of unknown size is made by the initializer list. */
	size = sizeof((int[]){ 1, 2, 3 });
	C17_CHECK(size == 3 * sizeof(int));

	/* 6.5.2.5p4: the result is an lvalue, so the elements can be changed through a pointer. */
	numbers = (int[]){ 10, 20, 30 };
	C17_CHECK(numbers[0] == 10);
	numbers[1] = 25;
	C17_CHECK(numbers[1] == 25);
	C17_CHECK(numbers[2] == 30);

	/* 6.5.2.5p11 EXAMPLE 4: a compound literal with const-qualified elements is read only. */
	constants = (const int[]){ 5, 6 };
	C17_CHECK(constants[0] == 5);
	C17_CHECK(constants[1] == 6);

	/* 6.5.2.5p6 and footnote 104: the subobjects without an initializer are zero. */
	zero_filled = (int[5]){ 1 };
	C17_CHECK(zero_filled[0] == 1);
	C17_CHECK(zero_filled[1] == 0);
	C17_CHECK(zero_filled[4] == 0);

	/* 6.5.2.5p12 EXAMPLE 5: a compound literal made from a string literal is a modifiable array of char. */
	text = (char[]){ "abc" };
	C17_CHECK(sizeof((char[]){ "abc" }) == 4);
	C17_CHECK(text[0] == 'a');
	text[0] = 'x';
	C17_CHECK(text[0] == 'x');
	C17_CHECK(text[3] == '\0');

	/* 6.2.4p6 and 6.5.2.5p5: a compound literal in a block is initialized each time it is reached, so each pass makes (i, 2i). */
	sum = 0;
	for (index = 0; index < 4; index++) {
		each = (int[2]){ index, index * 2 };
		sum += each[0] + each[1];
	}

	/* 0 + (1 + 2) + (2 + 4) + (3 + 6) = 18. */
	C17_CHECK(sum == 18);

	/* 6.5.2.5p15 EXAMPLE 8: a compound literal creates a single object in its block, so the jump back gives the same object. */
	C17_CHECK(single_object_per_scope() == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks compound literals that hold designators of anonymous members. */
static void
check_compound_designators(void)
{
	struct anon_record *record;
	struct anon_record *real_record;
	struct nested_record *nested;
	int sum;
	int whole;

	/* 6.5.2.5p6: all the rules of initializer lists apply, so a designator of an anonymous member works in a compound literal. */
	record = &(struct anon_record){ .tag = 1, .low = 2, .whole = 6 };
	C17_CHECK(record->tag == 1);
	C17_CHECK(record->low == 2);
	C17_CHECK(record->whole == 6);
	C17_CHECK(record->high == 0);

	/* 6.5.2.5p6: a designator of the other union member, and the members that are not named are zero. */
	real_record = &(struct anon_record){ .real = 1.25f };
	C17_CHECK(real_record->real == 1.25f);
	C17_CHECK(real_record->tag == 0);
	C17_CHECK(real_record->low == 0);
	C17_CHECK(real_record->high == 0);

	/* 6.5.2.5p10 EXAMPLE 3: a structure made by a compound literal is passed by value: 3 + 4 = 7. */
	sum = sum_halves((struct anon_record){ .low = 3, .high = 4 });
	C17_CHECK(sum == 7);

	/* 6.5.2.5p10 EXAMPLE 3: and a pointer to one is passed to a function that takes a pointer. */
	whole = read_whole(&(struct anon_record){ .whole = 12 });
	C17_CHECK(whole == 12);

	/* 6.5.2.5p6: the designators reach the members of nested anonymous members of a compound literal too. */
	nested = &(struct nested_record){ .kind = 'n', .y = 4, .last = 5 };
	C17_CHECK(nested->kind == 'n');
	C17_CHECK(nested->x == 0);
	C17_CHECK(nested->y == 4);
	C17_CHECK(nested->last == 5);

	/* 6.5.2.5p4: the compound literal is an lvalue, so its anonymous members can be changed. */
	record->high = 7;
	record->whole = 10;
	C17_CHECK(record->high == 7);
	C17_CHECK(record->whole == 10);
	C17_CHECK(record->low == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}

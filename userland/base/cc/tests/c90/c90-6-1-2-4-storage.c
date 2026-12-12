/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: storage durations.
 *
 * Clauses: 6.1.2.4.
 */

#include "c90check.h"

/* An object of static storage duration at file scope with no initializer, so zero at the start. */
static int file_counter;

/* An array of static storage duration at file scope with no initializer. */
static char file_buffer[5];

/* The addresses of the automatic objects of the recursive calls, indexed by the depth. */
static int *frame_addresses[4];

/* How many pairs of the addresses above differ, counted while every level is still alive. */
static int distinct_pairs;

/* The values the recursive calls read back from their automatic objects after the deeper calls. */
static int frame_values[4];

/* Increments a counter that lives in a static local object and reports it. */
static int next_count(void);

/* Gives the address of a static local object, which stays valid after the call. */
static int *static_local_address(void);

/* Recurses to the given depth while each level keeps its own automatic object. */
static void descend(int depth);

/* Gives the address of a string literal, which has static storage duration. */
static const char *literal_address(void);

/* Checks the objects of static storage duration. */
static void check_static_duration(void);

/* Checks the objects of automatic storage duration. */
static void check_automatic_duration(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_static_duration();
	check_automatic_duration();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-2-4-storage");

	/* Ends with the status of the checks. */
	return status;
}

/* Increments a counter that lives in a static local object and reports it. */
static int
next_count(void)
{
	static int count = 10;

	/* Advances the object that keeps its value between calls. */
	count = count + 1;

	/* Reports the value after the advance. */
	return count;
}

/* Gives the address of a static local object, which stays valid after the call. */
static int *
static_local_address(void)
{
	static int kept = 33;

	/* Reports the address of the object that outlives the call. */
	return &kept;
}

/* Recurses to the given depth while each level keeps its own automatic object. */
static void
descend(
	int depth)
{
	int local;
	int first;
	int second;

	/* Gives this level's automatic object a value that depends on the depth. */
	local = depth * 10 + 1;
	frame_addresses[depth] = &local;

	/* Counts the pairs of different objects at the deepest level, where all the levels are alive. */
	if (depth == 3) {
		for (first = 0; first < 4; first++) {
			for (second = first + 1; second < 4; second++) {
				if (frame_addresses[first] != frame_addresses[second])
					distinct_pairs++;
			}
		}
	}

	/* Calls the next level, which must not change this level's object. */
	if (depth < 3)
		descend(depth + 1);

	/* Reads the object back after the deeper levels ran. */
	frame_values[depth] = local;
}

/* Gives the address of a string literal, which has static storage duration. */
static const char *
literal_address(void)
{
	/* Reports the address of a literal that outlives the call. */
	return "kept text";
}

/* Checks the objects of static storage duration. */
static void
check_static_duration(void)
{
	int *address;
	const char *text;
	int first;
	int second;
	int third;

	/* Calls the function with the static local three times. */
	first = next_count();
	second = next_count();
	third = next_count();

	/* Takes the address of the static local and reads it after the call returned. */
	address = static_local_address();
	text = literal_address();

	/* 6.1.2.4: an object of static duration with no initializer holds zero, as the standard demands in 6.5.7. */
	C90_CHECK(file_counter == 0);
	C90_CHECK(file_buffer[0] == 0 && file_buffer[4] == 0);

	/* 6.1.2.4: a static object declared in a block keeps its value from call to call. */
	C90_CHECK(first == 11);
	C90_CHECK(second == 12);
	C90_CHECK(third == 13);

	/* 6.1.2.4: the object of a static local lives for the whole program, so its address stays valid. */
	C90_CHECK(*address == 33);
	*address = 34;
	C90_CHECK(*static_local_address() == 34);

	/* 6.1.2.4: a string literal has static storage duration, so its address stays valid after the return. */
	C90_CHECK(text[0] == 'k');
	C90_CHECK(text[8] == 't');
}

/* Checks the objects of automatic storage duration. */
static void
check_automatic_duration(void)
{
	int index;
	int total;

	/* Runs the recursion and compares what each level saw. */
	descend(0);

	/* 6.1.2.4: each level of a recursion has a separate automatic object with its own value. */
	C90_CHECK(frame_values[0] == 1);
	C90_CHECK(frame_values[1] == 11);
	C90_CHECK(frame_values[2] == 21);
	C90_CHECK(frame_values[3] == 31);

	/* 6.1.2.4: the objects of the different levels are different objects with different addresses, which were compared while all of them were alive. */
	C90_CHECK(distinct_pairs == 6);

	/* 6.1.2.4: an automatic object with an initializer is initialized again on every entry of its block. */
	total = 0;
	for (index = 0; index < 3; index++) {
		int fresh = 0;

		fresh = fresh + 1;
		total = total + fresh;
	}

	/* 6.1.2.4: each entry of the block restarted the object at zero, so each pass added one. */
	C90_CHECK(total == 3);

	/* 6.1.2.4: a static object in a loop body is initialized once and keeps its updates. */
	total = 0;
	for (index = 0; index < 3; index++) {
		static int kept = 0;

		kept = kept + 1;
		total = total + kept;
	}

	/* 6.1.2.4: the static object kept its value between the passes, so the passes added one, two and three. */
	C90_CHECK(total == 1 + 2 + 3);
}

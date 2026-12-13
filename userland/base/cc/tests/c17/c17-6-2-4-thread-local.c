/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Thread_local.
 *
 * Clauses: 6.2.4, 6.7.1, 6.7.9, 7.26.1.
 *
 * The first groups of checks run in one thread and look at the storage class
 * itself.  The last group starts two threads with thrd_create and checks that
 * each thread has its own object, initialized when the thread starts, so that
 * the program needs a guest or a machine that runs threads.
 */

#include <stddef.h>
#include <stdint.h>
#include <threads.h>

#include "c17check.h"

/* A structure initialized as the value of a thread-local object. */
struct tls_pair {
	int left;
	int right;
};

/*
 * The thread-local objects of the program, one of each kind of declaration.
 *
 * Values referenced: [C17] 6.2.4p4 (an object declared with _Thread_local has
 * thread storage duration, one distinct object per thread, initialized when the
 * thread is started), 6.7.1p2 (_Thread_local may appear with static or extern),
 * 6.7.9p4 (the initializer of an object with thread storage duration is made of
 * constant expressions or string literals) and 6.7.9p10 (such an object that is
 * not initialized explicitly is zero).
 */
_Thread_local int tls_initialized = 5;
static _Thread_local int tls_static = 6;
_Thread_local int tls_zero;
extern _Thread_local int tls_extern;
_Thread_local int tls_extern = 11;
thread_local int tls_macro = 8;
static _Thread_local long tls_array[4] = { 1, 2, 3, 4 };
static _Thread_local struct tls_pair tls_structure = { 7, 8 };
static _Thread_local const char *tls_text = "tls";
static _Thread_local _Alignas(16) char tls_aligned[4];

/* An object of static storage duration that a thread-local pointer is initialized to point at. */
static int shared_value = 40;

/* A thread-local pointer whose initializer is the address of an object of static storage duration. */
static _Thread_local int *tls_pointer = &shared_value;

/*
 * What a thread found in its own objects, written by the thread and read by the
 * thread that started it.
 */
struct thread_report {
	int identifier;
	const int *main_address;
	int initial_value;
	int initial_static;
	int initial_zero;
	int initial_extern;
	int array_sum;
	int own_after_barrier;
	int counted_value;
	int address_differs;
	int pointer_value;
};

/* The mutex of the barrier the two threads meet at. */
static mtx_t barrier_mutex;

/* The condition the threads of the barrier wait on. */
static cnd_t barrier_condition;

/* How many threads reached the barrier; it is only changed with the mutex held. */
static int barrier_arrived;

/* Counts the calls of the calling thread, in an object of thread storage duration of its own. */
static int count_calls(void);

/* Makes the calling thread wait until both threads have reached this point. */
static void wait_at_barrier(void);

/* Runs in each new thread: reads the initial values and the state the starter left. */
static int thread_start(void *argument);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the initial values of the thread-local objects. */
static void check_initial_values(void);

/* Checks that stores to the objects stay and that the objects have stable, different addresses. */
static void check_storage(void);

/* Checks a thread-local object declared in a block. */
static void check_block_scope(void);

/* Checks the thread-local objects of two threads that run at the same time. */
static void check_two_threads(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_initial_values();
	check_storage();
	check_block_scope();
	check_two_threads();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-2-4-thread-local");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts the calls of the calling thread, in an object of thread storage duration of its own. */
static int
count_calls(void)
{
	static _Thread_local int calls;

	/* 6.7.1p3: a block scope object may be thread-local when it also has static; it keeps its value between calls. */
	calls++;

	/* Returns how many calls this thread made so far. */
	return calls;
}

/* Makes the calling thread wait until both threads have reached this point. */
static void
wait_at_barrier(void)
{
	/* Takes the mutex of the barrier, so that the count is changed by one thread at a time. */
	mtx_lock(&barrier_mutex);

	/* Counts the thread in, and wakes the other one when this is the second to arrive. */
	barrier_arrived++;
	if (barrier_arrived >= 2) {
		cnd_broadcast(&barrier_condition);
	}

	/* Waits for the second thread to arrive. */
	while (barrier_arrived < 2) {
		cnd_wait(&barrier_condition, &barrier_mutex);
	}

	/* Lets go of the mutex. */
	mtx_unlock(&barrier_mutex);
}

/* Runs in each new thread: reads the initial values and the state the starter left. */
static int
thread_start(
	void *argument)
{
	struct thread_report *report;
	int index;

	/* Takes the report this thread fills. */
	report = argument;

	/* 6.2.4p4: the thread's objects were initialized when the thread started, whatever the starter stored in its own. */
	report->initial_value = tls_initialized;
	report->initial_static = tls_static;
	report->initial_zero = tls_zero;
	report->initial_extern = tls_extern;
	report->pointer_value = *tls_pointer;

	/* Adds up the array the thread started with: 1 + 2 + 3 + 4. */
	report->array_sum = 0;
	for (index = 0; index < 4; index++) {
		report->array_sum += (int)tls_array[index];
	}

	/* 6.2.4p4: this thread's object is a distinct object, so its address differs from the starter's. */
	report->address_differs = &tls_initialized != report->main_address;

	/* Stores a value that names this thread into its own objects, then waits until the other thread did the same. */
	tls_zero = report->identifier * 100;
	tls_initialized = report->identifier;
	wait_at_barrier();

	/* 6.2.4p4: each thread still sees the value it stored, not the other thread's value. */
	report->own_after_barrier = tls_zero + tls_initialized;

	/* 6.7.1p3: the call count of this thread starts from zero, whatever the starter counted. */
	count_calls();
	count_calls();
	report->counted_value = count_calls();

	/* Ends the thread with its identifier as the result. */
	return report->identifier;
}

/* Checks the initial values of the thread-local objects. */
static void
check_initial_values(void)
{
	/* 6.7.9p4 and 6.2.4p4: an explicit initializer gives the first value in the thread, for each way of writing the declaration. */
	C17_CHECK(tls_initialized == 5);
	C17_CHECK(tls_static == 6);
	C17_CHECK(tls_extern == 11);
	C17_CHECK(tls_macro == 8);

	/* 6.7.9p10: an object that has thread storage duration and no initializer is zero. */
	C17_CHECK(tls_zero == 0);
	C17_CHECK(tls_aligned[0] == 0);
	C17_CHECK(tls_aligned[3] == 0);

	/* 6.7.9p17: the elements of a thread-local array and the members of a structure take the values in order. */
	C17_CHECK(tls_array[0] == 1);
	C17_CHECK(tls_array[3] == 4);
	C17_CHECK(tls_structure.left == 7);
	C17_CHECK(tls_structure.right == 8);

	/* 6.7.9p4: the initializer may be a string literal or the address of an object of static storage duration. */
	C17_CHECK(tls_text[0] == 't');
	C17_CHECK(tls_text[2] == 's');
	C17_CHECK(tls_text[3] == '\0');
	C17_CHECK(tls_pointer == &shared_value);
	C17_CHECK(*tls_pointer == 40);

	/* 7.26.1p2: the macro thread_local of the header threads.h is defined. */
#ifdef thread_local
	C17_CHECK(1);
#else
	C17_CHECK(0);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that stores to the objects stay and that the objects have stable, different addresses. */
static void
check_storage(void)
{
	long sum;
	int index;

	/* 6.2.4p2: an object retains its last stored value throughout its lifetime, which here is the whole thread. */
	tls_initialized = 100;
	tls_zero = 77;
	tls_array[2] = 30;
	tls_structure.right = 80;
	C17_CHECK(tls_initialized == 100);
	C17_CHECK(tls_zero == 77);
	C17_CHECK(tls_array[2] == 30);
	C17_CHECK(tls_structure.right == 80);

	/* The other members are untouched by those stores. */
	C17_CHECK(tls_static == 6);
	C17_CHECK(tls_structure.left == 7);

	/* 6.5.16.2: the compound assignment operators work on the objects as on any other. */
	tls_static += 4;
	tls_static *= 3;
	C17_CHECK(tls_static == 30);

	/* Adds up the array: 1 + 2 + 30 + 4. */
	sum = 0;
	for (index = 0; index < 4; index++) {
		sum += tls_array[index];
	}
	C17_CHECK(sum == 37);

	/* 6.2.4p2: an object has a constant address, so two pointers taken at different times are equal. */
	C17_CHECK(&tls_initialized == &tls_initialized);
	C17_CHECK(&tls_array[1] == &tls_array[0] + 1);

	/* 6.2.4p2: different objects have different addresses. */
	C17_CHECK((void *)&tls_initialized != (void *)&tls_static);
	C17_CHECK((void *)&tls_initialized != (void *)&tls_zero);
	C17_CHECK((void *)&tls_initialized != (void *)&shared_value);

	/* 6.7.5p7: a thread-local object takes the alignment that was asked for. */
	C17_CHECK((uintptr_t)tls_aligned % 16 == 0);

	/* A store through a pointer to the object reaches the object, in this thread. */
	*&tls_zero = 5;
	C17_CHECK(tls_zero == 5);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks a thread-local object declared in a block. */
static void
check_block_scope(void)
{
	extern _Thread_local int tls_extern;
	int first;
	int second;
	int third;

	/* 6.7.1p3: a block scope declaration with extern names the thread-local object of the file scope. */
	C17_CHECK(tls_extern == 11);
	tls_extern = 12;
	C17_CHECK(tls_extern == 12);

	/* 6.7.1p3: the block scope static thread-local counter keeps its value from call to call: 1, 2, 3. */
	first = count_calls();
	second = count_calls();
	third = count_calls();
	C17_CHECK(first == 1);
	C17_CHECK(second == 2);
	C17_CHECK(third == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the thread-local objects of two threads that run at the same time. */
static void
check_two_threads(void)
{
	struct thread_report reports[2];
	thrd_t threads[2];
	int results[2];
	int started;
	int joined;
	int index;
	int calls_after;

	/* Sets up the mutex and the condition the threads wait at. */
	started = mtx_init(&barrier_mutex, mtx_plain);
	C17_CHECK(started == thrd_success);
	started = cnd_init(&barrier_condition);
	C17_CHECK(started == thrd_success);
	barrier_arrived = 0;

	/* Leaves values in this thread's own objects, which a thread started now must not see. */
	tls_initialized = 100;
	tls_zero = 77;
	tls_extern = 12;
	tls_static = 66;
	tls_array[0] = 1000;

	/* Starts two threads, each with a report of its own. */
	for (index = 0; index < 2; index++) {
		reports[index].identifier = index + 1;
		reports[index].main_address = &tls_initialized;
		reports[index].initial_value = -1;
		reports[index].own_after_barrier = -1;
		reports[index].counted_value = -1;
		started = thrd_create(&threads[index], thread_start, &reports[index]);
		C17_CHECK(started == thrd_success);
	}

	/* Waits for both threads to end and takes their results. */
	for (index = 0; index < 2; index++) {
		results[index] = -1;
		joined = thrd_join(threads[index], &results[index]);
		C17_CHECK(joined == thrd_success);
	}

	/* 6.2.4p4: each thread ended with its own identifier as the result. */
	C17_CHECK(results[0] == 1);
	C17_CHECK(results[1] == 2);

	/* 6.2.4p4: the initial values of the thread are the initializers, not what the starting thread had stored. */
	for (index = 0; index < 2; index++) {
		C17_CHECK(reports[index].initial_value == 5);
		C17_CHECK(reports[index].initial_static == 6);
		C17_CHECK(reports[index].initial_zero == 0);
		C17_CHECK(reports[index].initial_extern == 11);
		C17_CHECK(reports[index].array_sum == 10);
		C17_CHECK(reports[index].pointer_value == 40);
	}

	/* 6.2.4p4: each thread has a distinct object, so the address differs from the starting thread's. */
	C17_CHECK(reports[0].address_differs == 1);
	C17_CHECK(reports[1].address_differs == 1);

	/* 6.2.4p4: a store in one thread does not reach the other: thread 1 sees 100 + 1, thread 2 sees 200 + 2. */
	C17_CHECK(reports[0].own_after_barrier == 101);
	C17_CHECK(reports[1].own_after_barrier == 202);

	/* 6.7.1p3: the call counter of a thread starts at zero in each thread, so three calls give 3. */
	C17_CHECK(reports[0].counted_value == 3);
	C17_CHECK(reports[1].counted_value == 3);

	/* 6.2.4p4: the threads left the objects of this thread as they were. */
	C17_CHECK(tls_initialized == 100);
	C17_CHECK(tls_zero == 77);
	C17_CHECK(tls_extern == 12);
	C17_CHECK(tls_static == 66);
	C17_CHECK(tls_array[0] == 1000);

	/* 6.7.1p3: this thread's call counter kept its own count of 3 so far, so the next call gives 4. */
	calls_after = count_calls();
	C17_CHECK(calls_after == 4);

	/* Releases the mutex and the condition. */
	mtx_destroy(&barrier_mutex);
	cnd_destroy(&barrier_condition);

	/* Records that this group of checks ran. */
	groups_run++;
}

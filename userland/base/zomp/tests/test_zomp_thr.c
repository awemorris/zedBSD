/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of threads, teams, fork and join (zomp_thr.h, __zomp_fork).
 *
 * Cases, each with its expected values derived from the specification or
 * by hand.  A case that needs other environment variables, or a process
 * whose runtime has never been used, runs the program again: fork(), then
 * in the child only execve(argv[0]) with a mode argument and the
 * environment of the case; the parent reads the child's status (and its
 * standard error through a pipe).
 *  0. The setup ran at load: before any OpenMP call in main,
 *    zomp_global.num_procs is 1 or more and levels_supported is 1.
 *  1. Teams of 1 to 4, 10^4 forks: body called size times, each number once,
 *    the primary is 0, writes of the bodies visible after the return.
 *  2. Two program pthreads forking at once; a program pthread made and ended
 *    100 times, each with a region (no descriptor leaked); a program
 *    pthread whose own thread-specific-data destructor calls
 *    __zomp_thread_num after its region (no use after free).
 *  3. Nested serialized regions: barriers inside, numbers restored
 *    outside; 40 serialized levels with a team of 2 innermost; an if clause
 *    that is false.
 *  4. OMP_WAIT_POLICY=passive (run again), 10^5 forks of 2 to 4.
 *  5. Worker creation failures (zomp_test_set_create_fail 0, 1, 2) with
 *    dyn-var true (smaller teams, busy and active back to 1 and 0) and false
 *    (run again: SIGABRT, the one stderr line, no body ran).
 *  6. dyn-var true: the pool's active count while a team runs, and while it
 *    exceeds the processors: with zomp_global.num_procs set to 2 by the
 *    test, a program pthread holds a dyn-var false team of 4 (active 3)
 *    while the main thread opens a dyn-var true region of 4, which gets 1
 *    thread.
 *  7. The nthreads list inheritance (run again with OMP_NUM_THREADS).
 *  8. fork() of the process: after a region, the child opens a region; from
 *    a thread that never used OpenMP, 100 times, the child exits at once or
 *    opens a region; racing a region of another thread, the grandchild
 *    opens a region (run again, from a runtime never used).  Every child's
 *    and grandchild's end is checked.
 */

#define _GNU_SOURCE
#define CHECK_IMPLEMENTATION
#include "check.h"

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The seconds the watchdog allows the whole program, and the same under
 * ThreadSanitizer, which runs several times slower.
 */
#if defined(__SANITIZE_THREAD__)
#define WATCHDOG_SECONDS 300
#define TEST_UNDER_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WATCHDOG_SECONDS 300
#define TEST_UNDER_TSAN 1
#endif
#endif
#ifndef WATCHDOG_SECONDS
#define WATCHDOG_SECONDS 60
#endif

/*
 * Whether the grandchild of case 8's race opens a region.
 *
 * GCC's AddressSanitizer runtime does not wrap fork(): a thread of the
 * parent that is inside the allocator at that moment leaves the
 * allocator's lock held in the child, and the child's first allocation
 * (the runtime's descriptor, a new worker's first malloc) blocks for ever.
 * That is the sanitizer's own limit and has nothing to do with the
 * runtime, so under it the grandchild ends right after the fork() handlers
 * have run (which is what the race is about); every other build lets it
 * open a region.
 */
#if defined(__SANITIZE_ADDRESS__) && !defined(__clang__)
#define RACE_GRANDCHILD_REGION 0
#else
#define RACE_GRANDCHILD_REGION 1
#endif

/*
 * The seconds the watchdog allows a child that runs the program again.
 */
#define CHILD_WATCHDOG_SECONDS (WATCHDOG_SECONDS * 2)

/*
 * The most threads of a team of this test; the arrays of struct region
 * have this many slots.
 */
#define SLOTS 8

/*
 * The forks of case 1 for each team size.
 */
#define FORKS_SIZES 10000

/*
 * The forks of each program pthread of case 2.
 */
#define FORKS_THREADS 1000

/*
 * The program pthreads case 2 makes one after another.
 */
#define THREADS_SEQUENTIAL 100

/*
 * The forks of case 4.
 */
#define FORKS_PASSIVE 100000

/*
 * The fork() calls of case 8 from a thread that never used OpenMP.
 */
#define FORKS_IDLE_THREAD 100

/*
 * The races of case 8 in one run of the program, and the runs.
 */
#define RACES_PER_RUN 100
#define RACE_RUNS 10

/*
 * What a team's threads record, and what the test checks after the join.
 *
 * Each thread writes only its own slot (plain stores, so that the join's
 * ordering is part of what is tested); calls counts the body calls.
 *   hits: how many times the body ran with this number.
 *   team_size, thread_num: what __zomp_team_size and __zomp_thread_num
 *     reported inside.
 *   thread: the pthread that ran the body.
 *   level, active_level, nthreads0: the thread's ICVs inside.
 *   parent_size, parent_num: the enclosing team's size and the primary
 *     thread's number in it, as the team records them.
 *   primary_ok: the team names the thread that forked as its primary
 *     (thread 0 is it, the others are not).
 *   active: zomp_test_pool_active seen by thread 0.
 */
struct region {
	atomic_int calls;
	int hits[SLOTS];
	int team_size[SLOTS];
	int thread_num[SLOTS];
	pthread_t thread[SLOTS];
	int level[SLOTS];
	int active_level[SLOTS];
	int nthreads0[SLOTS];
	int parent_size[SLOTS];
	int parent_num[SLOTS];
	int primary_ok[SLOTS];
	uint32_t active;
};

/*
 * The shared state of the nested cases: what each thread of the outer team
 * saw at each depth (the arrays are indexed by the outer thread's number).
 */
struct nest {
	atomic_int calls;
	int outer_num[SLOTS];
	int after_num[SLOTS];
	int after_size[SLOTS];
	int seen_after_barrier[SLOTS];
	int cell[SLOTS];
	int inner_size[SLOTS];
	int inner_num[SLOTS];
	int inner_level[SLOTS];
	int inner_active_level[SLOTS];
	int inner_parent_size[SLOTS];
	int inner_parent_num[SLOTS];
	int level1_nthreads0[SLOTS];
	int level2_nthreads0[SLOTS];
	int level3_nthreads0[SLOTS];
	int level1_size[SLOTS];
	int level2_size[SLOTS];
	int level3_size[SLOTS];
	int level1_level[SLOTS];
	int level2_level[SLOTS];
	int level3_level[SLOTS];
	int level1_active[SLOTS];
	int level2_active[SLOTS];
	int level3_active[SLOTS];
};

/*
 * What one outer thread passes to the regions nested inside it.
 */
struct nest_slot {
	struct nest *nest;
	int outer_num;
};

/*
 * The state of the 40-deep serialized recursion.
 */
struct deep {
	int depth;
	struct region inner;
};

/*
 * What the threads of the stack-size case record: how many ran and the
 * size of each one's stack.
 */
struct stack {
	atomic_int calls;
	size_t size[SLOTS];
};

/*
 * The state of the odd-barrier rounds: each thread's cell for the round,
 * the round number, and the reads that came out wrong.
 */
struct odd {
	int round;
	int cell[SLOTS];
	atomic_int failures;
};

/*
 * The shared state of case 2's two forking threads.
 */
struct forker {
	atomic_int *ready;
	int team_size;
	int rounds;
	atomic_int failures;
};

/*
 * The state of case 6's holding thread.
 */
struct holder {
	atomic_int in_region;
	atomic_int release;
	atomic_int failures;
};

/*
 * The state of case 8's racing threads.
 */
struct race {
	atomic_int go;
	atomic_int failures;
};

/*
 * Where the program was started from, to run it again.
 */
static const char *program_path;

/*
 * The key whose destructor calls __zomp_thread_num (case 2).
 */
static pthread_key_t destructor_key;

/*
 * What that destructor reported (-1 until it ran).
 */
static atomic_int destructor_result;

/* Forward declarations of the static functions. */
static void region_body(void *ctx, int32_t num);
static int region_ok(const struct region *region, int size, pthread_t primary);
static int region_run(int size, int32_t num_threads, uint32_t flags);
static void child_expect(int ok, const char *text);
static int run_mode(const char *mode, const char *argument, char *const environment[], char *output, size_t size, int *status);
static void child_mode(const char *mode, const char *argument);
static void *forker_main(void *argument);
static void *sequential_main(void *argument);
static void key_destructor(void *value);
static void *destructor_main(void *argument);
static void nest_inner_body(void *ctx, int32_t num);
static void nest_outer_body(void *ctx, int32_t num);
static void deep_body(void *ctx, int32_t num);
static void odd_body(void *ctx, int32_t num);
static void stack_body(void *ctx, int32_t num);
static void level_inner_body(void *ctx, int32_t num);
static void level_mid_body(void *ctx, int32_t num);
static void level_outer_body(void *ctx, int32_t num);
static void exit_body(void *ctx, int32_t num);
static void *holder_main(void *argument);
static void holder_body(void *ctx, int32_t num);
static void *idle_thread_main(void *argument);
static void *race_a_main(void *argument);
static void *race_b_main(void *argument);
static void case_setup(void);
static void case_sizes(void);
static void case_threads(void);
static void case_nested(void);
static void case_passive(void);
static void case_create_fail(void);
static void case_dyn(void);
static void case_nthreads(void);
static void case_fork(void);
static int pool_after_fork_ok(void);
static void child_passive(void);
static void child_create_fail(int dyn, int successes);
static void child_nthreads(int variant);
static void child_limit(int expected);
static void child_stack(void);
static void child_race(int iterations);

#ifdef TEST_UNDER_TSAN
/*
 * Tells ThreadSanitizer to go on when a child of fork() starts threads
 * (the runtime's pool does), which it refuses by default.
 */
const char *
__tsan_default_options(void)
{
	/* Reports the option string. */
	return "die_after_fork=0";
}
#endif

/*
 * Runs the cases and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	const char *argument;
	int status;

	/* Remembers the path to start this program again. */
	program_path = argv[0];

	/* Runs as a child that was started again with a mode: runs that mode only and ends. */
	if (argc >= 2) {
		check_watchdog(CHILD_WATCHDOG_SECONDS);
		argument = "0";
		if (argc >= 3)
			argument = argv[2];
		child_mode(argv[1], argument);
		_exit(0);
	}

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Runs each case; case 0 comes first, before any OpenMP call. */
	case_setup();
	case_sizes();
	case_threads();
	case_nested();
	case_passive();
	case_create_fail();
	case_dyn();
	case_nthreads();
	case_fork();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_thr");
	return status;
}

/*
 * The body of a region the cases check: records what the thread saw.
 */
static void
region_body(
	void *ctx,
	int32_t num)
{
	struct region *region;
	struct zomp_thread *self;

	region = ctx;

	/* Counts the call, even when the number is out of range. */
	atomic_fetch_add(&region->calls, 1);
	if (num < 0 || num >= SLOTS)
		return;

	/* Writes this thread's own slot. */
	self = zomp_self_get();
	region->hits[num]++;
	region->team_size[num] = __zomp_team_size();
	region->thread_num[num] = __zomp_thread_num();
	region->thread[num] = pthread_self();
	region->level[num] = self->cur.icv.level;
	region->active_level[num] = self->cur.icv.active_level;
	region->nthreads0[num] = self->cur.icv.nthreads[0];
	region->parent_size[num] = -1;
	region->parent_num[num] = -1;
	if (self->cur.team->parent != NULL) {
		region->parent_size[num] = (int)self->cur.team->parent->size;
		region->parent_num[num] = self->cur.team->parent_num;
	}
	region->primary_ok[num] = 0;
	if (num == 0 && self->cur.team->primary == self)
		region->primary_ok[num] = 1;
	if (num != 0 && self->cur.team->primary != NULL && self->cur.team->primary != self)
		region->primary_ok[num] = 1;

	/* Thread 0 also reads the pool's active count. */
	if (num == 0)
		region->active = zomp_test_pool_active();
}

/*
 * Checks a region after the join: reports 1 when the body ran exactly
 * size times, once for each number below size, with the numbers, the team
 * size and the primary thread as expected.
 */
static int
region_ok(
	const struct region *region,
	int size,
	pthread_t primary)
{
	int index;
	int calls;

	/* The body ran size times. */
	calls = atomic_load(&region->calls);
	if (calls != size) {
		fprintf(stderr, "calls %d, expected %d\n", calls, size);
		return 0;
	}

	/* Each number below size ran once and saw its own number and the team's size. */
	for (index = 0;
	     index < SLOTS;
	     index++) {
		if (index >= size) {
			if (region->hits[index] != 0) {
				fprintf(stderr, "slot %d ran, size %d\n", index, size);
				return 0;
			}
			continue;
		}

		if (region->hits[index] != 1) {
			fprintf(stderr, "slot %d hits %d, size %d\n", index, region->hits[index], size);
			return 0;
		}
		if (region->team_size[index] != size) {
			fprintf(stderr, "slot %d team size %d, expected %d\n", index, region->team_size[index], size);
			return 0;
		}
		if (region->thread_num[index] != index) {
			fprintf(stderr, "slot %d thread num %d\n", index, region->thread_num[index]);
			return 0;
		}
		if (region->parent_size[index] != 1 || region->parent_num[index] != 0) {
			fprintf(stderr, "slot %d parent size %d num %d\n", index, region->parent_size[index], region->parent_num[index]);
			return 0;
		}
		if (region->primary_ok[index] != 1) {
			fprintf(stderr, "slot %d primary is wrong\n", index);
			return 0;
		}
	}

	/* Number 0 ran on the thread that forked. */
	if (pthread_equal(region->thread[0], primary) == 0) {
		fprintf(stderr, "thread 0 did not run on the primary thread\n");
		return 0;
	}

	/* Succeeded: the region is as expected. */
	return 1;
}

/*
 * Runs one region of num_threads and checks it came out with size threads.
 */
static int
region_run(
	int size,
	int32_t num_threads,
	uint32_t flags)
{
	struct region region;
	int ok;

	/* Starts from an empty record. */
	memset(&region, 0, sizeof(region));

	/* Runs the region and checks the record. */
	__zomp_fork(region_body, &region, num_threads, flags);
	ok = region_ok(&region, size, pthread_self());

	/* Reports whether the region was as expected. */
	return ok;
}

/*
 * Ends a child process that found a failure, with its standard error as
 * the reason; does nothing when ok.
 */
static void
child_expect(
	int ok,
	const char *text)
{
	static const char prefix[] = "child check failed: ";
	ssize_t written;

	/* Goes on when the check passed. */
	if (ok != 0)
		return;

	/* Writes the reason with write(2) and ends at once. */
	written = write(2, prefix, sizeof(prefix) - 1);
	(void)written;
	written = write(2, text, strlen(text));
	(void)written;
	written = write(2, "\n", 1);
	(void)written;
	_exit(1);
}

/*
 * Starts this program again with a mode, an argument and an environment,
 * and collects the child's standard error and its wait status.
 *
 * Between fork() and execve() the child calls only the few functions that
 * are safe there.  Reports 0, or -1 when the child could not be run.
 */
static int
run_mode(
	const char *mode,
	const char *argument,
	char *const environment[],
	char *output,
	size_t size,
	int *status)
{
	char *arguments[4];
	int channel[2];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	int wait_status;
	int error;

	/* Makes the pipe that carries the child's standard error. */
	error = pipe(channel);
	if (error != 0)
		return -1;

	/* Starts the child: it only redirects its standard error and starts the program again. */
	arguments[0] = (char *)program_path;
	arguments[1] = (char *)mode;
	arguments[2] = (char *)argument;
	arguments[3] = NULL;
	child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		check_child_no_core();
		dup2(channel[1], 2);
		close(channel[0]);
		close(channel[1]);
		execve(program_path, arguments, environment);
		_exit(127);
	}

	/* Reads what the child writes until it ends. */
	close(channel[1]);
	used = 0;
	for (;;) {
		count = read(channel[0], output + used, size - 1 - used);
		if (count <= 0)
			break;

		used += (size_t)count;
		if (used >= size - 1)
			break;
	}
	output[used] = '\0';
	close(channel[0]);

	/* Collects the child's wait status. */
	waited = waitpid(child, &wait_status, 0);
	if (waited < 0)
		return -1;
	*status = wait_status;

	/* Succeeded: the child ran. */
	return 0;
}

/*
 * Runs one mode of a child process; the caller ends the process.
 */
static void
child_mode(
	const char *mode,
	const char *argument)
{
	/* Chooses the mode by its name. */
	if (strcmp(mode, "passive") == 0) {
		child_passive();
	} else if (strcmp(mode, "createfail1") == 0) {
		child_create_fail(1, atoi(argument));
	} else if (strcmp(mode, "createfail0") == 0) {
		child_create_fail(0, atoi(argument));
	} else if (strcmp(mode, "nthreads1") == 0) {
		child_nthreads(1);
	} else if (strcmp(mode, "nthreads2") == 0) {
		child_nthreads(2);
	} else if (strcmp(mode, "limit") == 0) {
		child_limit(atoi(argument));
	} else if (strcmp(mode, "stack") == 0) {
		child_stack();
	} else if (strcmp(mode, "race") == 0) {
		child_race(atoi(argument));
	} else {
		child_expect(0, "unknown mode");
	}
}

/*
 * Case 0: the setup ran at load.
 */
static void
case_setup(void)
{
	/* No OpenMP call has been made yet: what the library's constructor set up is all there is. */
	CHECK(zomp_global.num_procs >= 1);
	CHECK_I64(zomp_global.levels_supported, 1);
}

/*
 * Case 1: teams of 1 to 4, many times.
 */
static void
case_sizes(void)
{
	int size;
	int round;
	int failed;
	int ok;

	/* Each size 10^4 times: body called size times, numbers once, the primary is 0, writes visible. */
	for (size = 1;
	     size <= 4;
	     size++) {
		failed = 0;
		for (round = 0;
		     round < FORKS_SIZES;
		     round++) {
			ok = region_run(size, size, 0);
			if (ok == 0)
				failed++;
		}
		CHECK_I64(failed, 0);
	}
}

/*
 * The main function of one of case 2's two forking threads.
 */
static void *
forker_main(
	void *argument)
{
	struct forker *forker;
	int round;
	int ok;

	forker = argument;

	/* Waits until both threads are ready, so the two start together. */
	atomic_fetch_add(forker->ready, 1);
	while (atomic_load(forker->ready) < 2)
		sched_yield();

	/* Forks teams of its own size again and again. */
	for (round = 0;
	     round < forker->rounds;
	     round++) {
		ok = region_run(forker->team_size, forker->team_size, 0);
		if (ok == 0)
			atomic_fetch_add(&forker->failures, 1);
	}

	/* Ends the thread. */
	return NULL;
}

/*
 * The main function of one of the program pthreads made one after another:
 * a region of 2 and a region of 4.
 */
static void *
sequential_main(
	void *argument)
{
	atomic_int *failures;
	int ok;

	failures = argument;

	/* Runs two regions, so the thread owns teams when it ends. */
	ok = region_run(2, 2, 0);
	if (ok == 0)
		atomic_fetch_add(failures, 1);
	ok = region_run(4, 4, 0);
	if (ok == 0)
		atomic_fetch_add(failures, 1);

	/* Ends the thread. */
	return NULL;
}

/*
 * The destructor of case 2's key: calls the runtime while the thread exits.
 */
static void
key_destructor(
	void *value)
{
	int num;

	UNUSED_PARAMETER(value);

	/* The thread is outside every region here: its number is 0, whichever of the destructors runs first. */
	num = __zomp_thread_num();
	atomic_store(&destructor_result, num);
}

/*
 * The main function of the thread whose own destructor calls the runtime.
 */
static void *
destructor_main(
	void *argument)
{
	atomic_int *failures;
	int ok;

	failures = argument;

	/* Runs a region, so the thread has a descriptor and a team. */
	ok = region_run(2, 2, 0);
	if (ok == 0)
		atomic_fetch_add(failures, 1);

	/* Arms the destructor, which runs when the thread ends. */
	pthread_setspecific(destructor_key, (void *)1);

	/* Ends the thread. */
	return NULL;
}

/*
 * Case 2: program threads.
 */
static void
case_threads(void)
{
	struct forker first;
	struct forker second;
	atomic_int ready;
	atomic_int failures;
	pthread_t thread_first;
	pthread_t thread_second;
	pthread_t thread;
	int index;
	int error;

	/* Two program pthreads fork at once, 10^3 times each, teams of 2 and of 3. */
	atomic_init(&ready, 0);
	atomic_init(&first.failures, 0);
	atomic_init(&second.failures, 0);
	first.ready = &ready;
	first.team_size = 2;
	first.rounds = FORKS_THREADS;
	second.ready = &ready;
	second.team_size = 3;
	second.rounds = FORKS_THREADS;
	error = pthread_create(&thread_first, NULL, forker_main, &first);
	CHECK_I64(error, 0);
	error = pthread_create(&thread_second, NULL, forker_main, &second);
	CHECK_I64(error, 0);
	pthread_join(thread_first, NULL);
	pthread_join(thread_second, NULL);
	CHECK_I64(atomic_load(&first.failures), 0);
	CHECK_I64(atomic_load(&second.failures), 0);

	/* A program pthread is made 100 times, one after another, each with regions; the leak check sees a descriptor that is not freed. */
	atomic_init(&failures, 0);
	for (index = 0;
	     index < THREADS_SEQUENTIAL;
	     index++) {
		error = pthread_create(&thread, NULL, sequential_main, &failures);
		CHECK_I64(error, 0);
		if (error != 0)
			break;
		pthread_join(thread, NULL);
	}
	CHECK_I64(atomic_load(&failures), 0);

	/*
	 * A program pthread's own destructor calls __zomp_thread_num while
	 * the thread ends: 0 every time, no use of a freed descriptor.
	 */
	error = pthread_key_create(&destructor_key, key_destructor);
	CHECK_I64(error, 0);
	atomic_init(&failures, 0);
	for (index = 0;
	     index < 20;
	     index++) {
		atomic_store(&destructor_result, -1);
		error = pthread_create(&thread, NULL, destructor_main, &failures);
		CHECK_I64(error, 0);
		if (error != 0)
			break;
		pthread_join(thread, NULL);
		CHECK_I64(atomic_load(&destructor_result), 0);
	}
	CHECK_I64(atomic_load(&failures), 0);
}

/*
 * The innermost region of the nested case: runs on a team of one inside a
 * thread of the outer team, and passes a barrier there.
 */
static void
nest_inner_body(
	void *ctx,
	int32_t num)
{
	struct nest_slot *slot;
	struct nest *nest;
	struct zomp_thread *self;

	slot = ctx;
	nest = slot->nest;

	/* Records what the single thread of the inner team sees. */
	self = zomp_self_get();
	nest->inner_size[slot->outer_num] = __zomp_team_size();
	nest->inner_num[slot->outer_num] = num;
	nest->inner_level[slot->outer_num] = self->cur.icv.level;
	nest->inner_active_level[slot->outer_num] = self->cur.icv.active_level;
	nest->inner_parent_size[slot->outer_num] = -1;
	nest->inner_parent_num[slot->outer_num] = -1;
	if (self->cur.team->parent != NULL) {
		nest->inner_parent_size[slot->outer_num] = (int)self->cur.team->parent->size;
		nest->inner_parent_num[slot->outer_num] = self->cur.team->parent_num;
	}

	/* A barrier of a team of one returns at once; the outer team's state is not touched. */
	__zomp_barrier();
}

/*
 * The body of the outer team of the nested case: forks an inner region,
 * then uses the outer barrier.
 */
static void
nest_outer_body(
	void *ctx,
	int32_t num)
{
	struct nest *nest;
	struct nest_slot slot;
	int index;
	int sum;

	nest = ctx;
	slot.nest = nest;
	slot.outer_num = num;
	nest->outer_num[num] = __zomp_thread_num();

	/* A region nested in the outer one: inactive (max-active-levels 1), run by this thread alone. */
	__zomp_fork(nest_inner_body, &slot, 2, 0);

	/* Back outside: this thread's number and the team's size are the outer ones again. */
	nest->after_num[num] = __zomp_thread_num();
	nest->after_size[num] = __zomp_team_size();

	/* The outer barrier still holds all the threads: every write before it is visible after it. */
	nest->cell[num] = num + 100;
	__zomp_barrier();
	sum = 0;
	for (index = 0;
	     index < 3;
	     index++)
		sum += nest->cell[index];
	nest->seen_after_barrier[num] = sum;
	__zomp_barrier();
	atomic_fetch_add(&nest->calls, 1);
}

/*
 * The body of every serialized level of the deep recursion.
 */
static void
deep_body(
	void *ctx,
	int32_t num)
{
	struct deep *deep;

	UNUSED_PARAMETER(num);

	deep = ctx;

	/* Goes one level deeper through a region whose if clause is false. */
	if (deep->depth < 40) {
		deep->depth++;
		__zomp_fork(deep_body, deep, 0, ZOMP_FORK_SERIAL);
		deep->depth--;
		return;
	}

	/* At the bottom, 40 levels deep with no active level so far: opens a real team of 2. */
	__zomp_fork(region_body, &deep->inner, 2, 0);
}

/*
 * The body of the odd-barrier rounds: writes the thread's cell, passes one
 * barrier (so the team's sense is the other one when the region ends), then
 * reads every cell.
 */
static void
odd_body(
	void *ctx,
	int32_t num)
{
	struct odd *odd;
	int index;
	int size;

	odd = ctx;
	size = __zomp_team_size();

	/* Writes this thread's cell, passes the barrier, and reads the whole team's cells: all hold the round. */
	odd->cell[num] = odd->round;
	__zomp_barrier();
	for (index = 0;
	     index < size;
	     index++) {
		if (odd->cell[index] != odd->round)
			atomic_fetch_add(&odd->failures, 1);
	}
}

/*
 * Case 3: serialized nested regions.
 */
static void
case_nested(void)
{
	struct nest nest;
	struct deep deep;
	struct odd odd;
	struct region serial;
	int index;
	int ok;

	/* An outer team of 3 whose threads each fork an inner region: it runs on one thread, in the outer thread's number. */
	memset(&nest, 0, sizeof(nest));
	__zomp_fork(nest_outer_body, &nest, 3, 0);
	CHECK_I64(atomic_load(&nest.calls), 3);
	for (index = 0;
	     index < 3;
	     index++) {
		CHECK_I64(nest.outer_num[index], index);
		CHECK_I64(nest.after_num[index], index);
		CHECK_I64(nest.after_size[index], 3);
		CHECK_I64(nest.seen_after_barrier[index], 100 + 101 + 102);
		CHECK_I64(nest.inner_size[index], 1);
		CHECK_I64(nest.inner_num[index], 0);
		CHECK_I64(nest.inner_level[index], 2);
		CHECK_I64(nest.inner_active_level[index], 1);
		CHECK_I64(nest.inner_parent_size[index], 3);
		CHECK_I64(nest.inner_parent_num[index], index);
	}

	/*
	 * Regions that pass one barrier each, 2000 times, in the same team
	 * object: every round starts with the barrier in the other sense than
	 * the one before, and no thread may be released early.
	 */
	memset(&odd, 0, sizeof(odd));
	for (index = 0;
	     index < 2000;
	     index++) {
		odd.round = index + 1;
		__zomp_fork(odd_body, &odd, 3, 0);
	}
	CHECK_I64(atomic_load(&odd.failures), 0);

	/* A barrier outside every region has nobody to wait for, however often it is called. */
	__zomp_barrier();
	__zomp_barrier();
	__zomp_barrier();

	/* Back on the main thread: number 0 of a team of 1, level 0. */
	CHECK_I64(__zomp_thread_num(), 0);
	CHECK_I64(__zomp_team_size(), 1);
	CHECK_I64(zomp_self_get()->cur.icv.level, 0);
	CHECK_I64(zomp_self_get()->cur.icv.active_level, 0);

	/*
	 * 40 serialized levels (the first region here is level 1, the body
	 * of level 40 opens the team) and a team of 2 innermost: the body
	 * runs twice at level 41, active level 1.
	 */
	memset(&deep, 0, sizeof(deep));
	deep.depth = 1;
	__zomp_fork(deep_body, &deep, 0, ZOMP_FORK_SERIAL);
	ok = region_ok(&deep.inner, 2, pthread_self());
	CHECK_I64(ok, 1);
	CHECK_I64(deep.inner.level[0], 41);
	CHECK_I64(deep.inner.level[1], 41);
	CHECK_I64(deep.inner.active_level[0], 1);
	CHECK_I64(deep.inner.active_level[1], 1);
	CHECK_I64(deep.depth, 1);
	CHECK_I64(zomp_self_get()->cur.icv.level, 0);

	/* An if clause that is false gives a team of one whatever num_threads says. */
	memset(&serial, 0, sizeof(serial));
	__zomp_fork(region_body, &serial, 4, ZOMP_FORK_SERIAL);
	ok = region_ok(&serial, 1, pthread_self());
	CHECK_I64(ok, 1);
	CHECK_I64(serial.level[0], 1);
	CHECK_I64(serial.active_level[0], 0);
}

/*
 * Case 4: the passive wait policy (run again).
 */
static void
case_passive(void)
{
	char *environment[] = { "OMP_WAIT_POLICY=passive", NULL };
	char output[1024];
	int status;
	int error;

	/* A child with the passive policy forks 10^5 times and ends with status 0 and nothing on its standard error. */
	error = run_mode("passive", "0", environment, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");
}

/*
 * The part of case 4 that runs in the child.
 */
static void
child_passive(void)
{
	int round;
	int size;
	int ok;

	/* The passive policy was read: waiting threads block at once. */
	child_expect(zomp_global.spin_limit == ZOMP_SPIN_PASSIVE, "spin limit is not passive");
	child_expect(zomp_global.wait_policy == ZOMP_WAIT_PASSIVE, "wait policy is not passive");

	/* Forks teams of 2, 3 and 4 in turn. */
	for (round = 0;
	     round < FORKS_PASSIVE;
	     round++) {
		size = 2 + round % 3;
		ok = region_run(size, size, 0);
		child_expect(ok, "a passive region came out wrong");
	}
}

/*
 * Case 5: worker creation failures.
 */
static void
case_create_fail(void)
{
	char *environment[] = { NULL };
	char argument[16];
	char output[1024];
	char *newline;
	int status;
	int error;
	int successes;

	/* With dyn-var true a child gets smaller teams (1, 2, 3 threads), and the counts return. */
	for (successes = 0;
	     successes <= 2;
	     successes++) {
		snprintf(argument, sizeof(argument), "%d", successes);
		error = run_mode("createfail1", argument, environment, output, sizeof(output), &status);
		CHECK_I64(error, 0);
		CHECK(WIFEXITED(status));
		CHECK_I64(WEXITSTATUS(status), 0);
		CHECK_STR(output, "");
	}

	/* With dyn-var false a child aborts with one line, and no body ran (a body would end the child with status 3). */
	for (successes = 0;
	     successes <= 2;
	     successes++) {
		snprintf(argument, sizeof(argument), "%d", successes);
		error = run_mode("createfail0", argument, environment, output, sizeof(output), &status);
		CHECK_I64(error, 0);
		CHECK(WIFSIGNALED(status));
		CHECK_I64(WTERMSIG(status), SIGABRT);
		CHECK(strncmp(output, "libzomp: cannot create the 4 threads", 36) == 0);
		newline = strchr(output, '\n');
		CHECK(newline != NULL);
		if (newline != NULL)
			CHECK_STR(newline, "\n");
	}
}

/*
 * The body that ends the process: a region that should not have run.
 */
static void
exit_body(
	void *ctx,
	int32_t num)
{
	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(num);

	/* Ends with a status no other path uses. */
	_exit(3);
}

/*
 * The part of case 5 that runs in the child: a pool that is empty, four
 * threads asked for, and creations that fail after successes of them.
 */
static void
child_create_fail(
	int dyn,
	int successes)
{
	struct region region;
	struct zomp_thread *self;
	int expected;
	int ok;

	/* The processors do not bound the team here, only the failing creations do. */
	zomp_global.num_procs = 64;
	self = zomp_self_get();
	self->cur.icv.dyn = dyn;
	zomp_test_set_create_fail(successes);
	memset(&region, 0, sizeof(region));

	/* With dyn-var false: aborts before any body runs; a body ends the child with status 3. */
	if (dyn == 0) {
		__zomp_fork(exit_body, NULL, 4, 0);
		_exit(0);
	}

	/* With dyn-var true: the team is the primary plus the workers that were made. */
	__zomp_fork(region_body, &region, 4, 0);
	expected = successes + 1;
	ok = region_ok(&region, expected, pthread_self());
	child_expect(ok, "the shrunk team came out wrong");

	/* The workers of the shrunk team were counted while it ran. */
	child_expect(region.active == (uint32_t)(expected - 1), "active inside the region");

	/* The reservations came back: the group has only the thread itself, and no worker is counted in a team. */
	child_expect(zomp_test_cg_busy() == 1, "busy is not back to 1");
	child_expect(zomp_test_pool_active() == 0, "active is not back to 0");

	/* With creation working again the next region gets all four threads. */
	zomp_test_set_create_fail(-1);
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 4, 0);
	ok = region_ok(&region, 4, pthread_self());
	child_expect(ok, "the region after the failures came out wrong");
	child_expect(zomp_test_cg_busy() == 1, "busy is not back to 1 after the second region");
	child_expect(zomp_test_pool_active() == 0, "active is not back to 0 after the second region");
}

/*
 * The body of the holder's region: thread 0 holds the team until released.
 */
static void
holder_body(
	void *ctx,
	int32_t num)
{
	struct holder *holder;

	holder = ctx;

	/* The workers have no work of their own, they return at once. */
	if (num != 0)
		return;

	/* Thread 0 says the team runs and waits for the release. */
	if (__zomp_team_size() != 4)
		atomic_fetch_add(&holder->failures, 1);
	atomic_store(&holder->in_region, 1);
	while (atomic_load(&holder->release) == 0)
		sched_yield();
}

/*
 * The main function of case 6's holding thread: a region of 4 with dyn-var
 * false, thread 0 of which waits until it is released.
 */
static void *
holder_main(
	void *argument)
{
	struct holder *holder;
	struct zomp_thread *self;

	holder = argument;

	/* dyn-var false: the team is exactly 4 whatever the processors are. */
	self = zomp_self_get();
	self->cur.icv.dyn = 0;
	__zomp_fork(holder_body, holder, 4, 0);

	/* Ends the thread. */
	return NULL;
}

/*
 * Case 6: dyn-var true and the pool's active count.
 */
static void
case_dyn(void)
{
	struct holder holder;
	struct region region;
	struct zomp_thread *self;
	int32_t saved_procs;
	pthread_t thread;
	int ok;
	int error;

	/* Gives the runtime many processors for the first part, and restores them at the end. */
	saved_procs = zomp_global.num_procs;
	zomp_global.num_procs = 64;
	self = zomp_self_get();
	self->cur.icv.dyn = 1;

	/* dyn-var true, 4 asked, 64 processors free: 4 threads; inside, 3 workers are counted; after the join none. */
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 4, 0);
	ok = region_ok(&region, 4, pthread_self());
	CHECK_I64(ok, 1);
	CHECK_I64(region.active, 3);
	CHECK_I64(zomp_test_pool_active(), 0);
	CHECK_I64(zomp_test_cg_busy(), 1);

	/* With 2 processors and nobody else running, max(1, 2 - 0) = 2 threads (a hand computation). */
	zomp_global.num_procs = 2;
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 4, 0);
	ok = region_ok(&region, 2, pthread_self());
	CHECK_I64(ok, 1);
	CHECK_I64(region.active, 1);
	CHECK_I64(zomp_test_pool_active(), 0);

	/* A program pthread holds a dyn-var false team of 4: its 3 workers are counted although there are 2 processors. */
	atomic_init(&holder.in_region, 0);
	atomic_init(&holder.release, 0);
	atomic_init(&holder.failures, 0);
	error = pthread_create(&thread, NULL, holder_main, &holder);
	CHECK_I64(error, 0);
	while (atomic_load(&holder.in_region) == 0)
		sched_yield();
	CHECK_I64(zomp_test_pool_active(), 3);

	/* The main thread's dyn-var true region of 4 sees max(1, 2 - 3) = 1 free processors: a team of 1. */
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 4, 0);
	ok = region_ok(&region, 1, pthread_self());
	CHECK_I64(ok, 1);
	CHECK_I64(zomp_test_pool_active(), 3);

	/* Releases the holder and waits for its region to end: nothing is counted any more. */
	atomic_store(&holder.release, 1);
	pthread_join(thread, NULL);
	CHECK_I64(atomic_load(&holder.failures), 0);
	CHECK_I64(zomp_test_pool_active(), 0);

	/* Puts the main thread and the processors back as they were. */
	zomp_global.num_procs = saved_procs;
	self->cur.icv.dyn = 0;
}

/*
 * Case 7: the nthreads list.
 */
static void
case_nthreads(void)
{
	char *single[] = { "OMP_NUM_THREADS=4", NULL };
	char *list[] = { "OMP_NUM_THREADS=4,3,2", "OMP_MAX_ACTIVE_LEVELS=1", NULL };
	char *limit_three[] = { "OMP_THREAD_LIMIT=3", NULL };
	char *limit_one[] = { "OMP_THREAD_LIMIT=1", NULL };
	char *stack[] = { "OMP_STACKSIZE=256", NULL };
	char output[1024];
	int status;
	int error;

	/* OMP_NUM_THREADS=4: a region without num_threads has 4 threads, each with nthreads 4. */
	error = run_mode("nthreads1", "0", single, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");

	/* "4,3,2": 4 outside, 3 in a region of level 1, 2 in the levels 2 and 3. */
	error = run_mode("nthreads2", "0", list, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");

	/* thread-limit-var 3: a region of 8 asked for gets min(8, 3 - 1 + 1) = 3 threads; with 1 it gets 1. */
	error = run_mode("limit", "3", limit_three, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");
	error = run_mode("limit", "1", limit_one, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");

	/* stacksize-var 256 K: the workers are made with that stack size and run. */
	error = run_mode("stack", "0", stack, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
	CHECK_STR(output, "");
}

/*
 * The part of case 7 that checks thread-limit-var, in the child.
 */
static void
child_limit(
	int expected)
{
	struct region region;
	int ok;

	/* dyn-var false and 8 asked: the limit bounds the team (the choice the interface documents). */
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 8, 0);
	ok = region_ok(&region, expected, pthread_self());
	child_expect(ok, "the team bounded by thread-limit-var came out wrong");
	child_expect(zomp_test_cg_busy() == 1, "busy is not back to 1");
	child_expect(zomp_test_pool_active() == 0, "active is not back to 0");

	/* The limit holds again for the next region. */
	memset(&region, 0, sizeof(region));
	__zomp_fork(region_body, &region, 8, 0);
	ok = region_ok(&region, expected, pthread_self());
	child_expect(ok, "the second team bounded by thread-limit-var came out wrong");
}

/*
 * The body that reads the size of the stack of the thread it runs on.
 */
static void
stack_body(
	void *ctx,
	int32_t num)
{
	struct stack *stack;
	pthread_attr_t attr;
	size_t size;
	int error;

	stack = ctx;
	atomic_fetch_add(&stack->calls, 1);

	/* Reads the size the C library reports for this thread's stack. */
	size = 0;
	error = pthread_getattr_np(pthread_self(), &attr);
	if (error == 0) {
		pthread_attr_getstacksize(&attr, &size);
		pthread_attr_destroy(&attr);
	}
	stack->size[num] = size;
}

/*
 * The part of case 7 that checks stacksize-var, in the child.
 */
static void
child_stack(void)
{
	struct stack stack;
	int ok;
	int index;

	/* 256 with no unit is 256 K. */
	child_expect(zomp_global.stacksize == (size_t)256 * 1024, "stacksize is not 256 K");

	/* Workers made with that stack size run a region, and see a stack of about that size (the default is 8 M). */
	memset(&stack, 0, sizeof(stack));
	__zomp_fork(stack_body, &stack, 3, 0);
	child_expect(atomic_load(&stack.calls) == 3, "the region with a set stack size did not run 3 threads");
	for (index = 1;
	     index < 3;
	     index++) {
		child_expect(stack.size[index] != 0, "a worker's stack size was not read");
		child_expect(stack.size[index] <= (size_t)512 * 1024, "a worker's stack is larger than set");
	}
	ok = region_run(3, 3, 0);
	child_expect(ok, "a second region with a set stack size came out wrong");
}

/*
 * The innermost region of the child of case 7 (level 3).
 */
static void
level_inner_body(
	void *ctx,
	int32_t num)
{
	struct nest_slot *slot;
	struct zomp_thread *self;

	UNUSED_PARAMETER(num);

	slot = ctx;
	self = zomp_self_get();
	slot->nest->level3_nthreads0[slot->outer_num] = self->cur.icv.nthreads[0];
	slot->nest->level3_size[slot->outer_num] = __zomp_team_size();
	slot->nest->level3_level[slot->outer_num] = self->cur.icv.level;
	slot->nest->level3_active[slot->outer_num] = self->cur.icv.active_level;
}

/*
 * The middle region of the child of case 7 (level 2).
 */
static void
level_mid_body(
	void *ctx,
	int32_t num)
{
	struct nest_slot *slot;
	struct zomp_thread *self;

	UNUSED_PARAMETER(num);

	slot = ctx;
	self = zomp_self_get();
	slot->nest->level2_nthreads0[slot->outer_num] = self->cur.icv.nthreads[0];
	slot->nest->level2_size[slot->outer_num] = __zomp_team_size();
	slot->nest->level2_level[slot->outer_num] = self->cur.icv.level;
	slot->nest->level2_active[slot->outer_num] = self->cur.icv.active_level;

	/* Asks for no number: nthreads-var decides, which is 2 here too. */
	__zomp_fork(level_inner_body, slot, 0, 0);
}

/*
 * The outer region of the child of case 7 (level 1).
 */
static void
level_outer_body(
	void *ctx,
	int32_t num)
{
	struct nest *nest;
	struct nest_slot slot;
	struct zomp_thread *self;

	nest = ctx;
	slot.nest = nest;
	slot.outer_num = num;
	self = zomp_self_get();
	nest->level1_nthreads0[num] = self->cur.icv.nthreads[0];
	nest->level1_size[num] = __zomp_team_size();
	nest->level1_level[num] = self->cur.icv.level;
	nest->level1_active[num] = self->cur.icv.active_level;

	/* Asks for no number: nthreads-var decides. */
	__zomp_fork(level_mid_body, &slot, 0, 0);
}

/*
 * The part of case 7 that runs in the child.
 */
static void
child_nthreads(
	int variant)
{
	struct region region;
	struct nest nest;
	int index;
	int ok;

	/* One value: the region has that many threads and each sees it as nthreads-var's first element. */
	if (variant == 1) {
		memset(&region, 0, sizeof(region));
		__zomp_fork(region_body, &region, 0, 0);
		ok = region_ok(&region, 4, pthread_self());
		child_expect(ok, "the region of OMP_NUM_THREADS=4 came out wrong");
		for (index = 0;
		     index < 4;
		     index++)
			child_expect(region.nthreads0[index] == 4, "nthreads inside is not 4");
		return;
	}

	/* A list: each level takes the next element, and the last one stays. */
	memset(&nest, 0, sizeof(nest));
	__zomp_fork(level_outer_body, &nest, 0, 0);
	for (index = 0;
	     index < 4;
	     index++) {
		child_expect(nest.level1_size[index] == 4, "the outer team is not 4");
		child_expect(nest.level1_level[index] == 1, "the outer level is not 1");
		child_expect(nest.level1_active[index] == 1, "the outer active level is not 1");
		child_expect(nest.level1_nthreads0[index] == 3, "nthreads in level 1 is not 3");
		child_expect(nest.level2_nthreads0[index] == 2, "nthreads in level 2 is not 2");
		child_expect(nest.level3_nthreads0[index] == 2, "nthreads in level 3 is not 2");
		child_expect(nest.level2_size[index] == 1, "level 2 is not a team of 1");
		child_expect(nest.level3_size[index] == 1, "level 3 is not a team of 1");
		child_expect(nest.level2_level[index] == 2, "level 2 has another level");
		child_expect(nest.level3_level[index] == 3, "level 3 has another level");
		child_expect(nest.level2_active[index] == 1, "level 2 has another active level");
		child_expect(nest.level3_active[index] == 1, "level 3 has another active level");
	}
}

/*
 * The main function of case 8's thread that never uses OpenMP itself: forks
 * 100 times; the child ends at once or opens a region of 2.
 */
static void *
idle_thread_main(
	void *argument)
{
	atomic_int *failures;
	int index;
	int ok;
	int status;
	pid_t child;
	pid_t waited;

	failures = argument;

	/* Forks again and again from a thread that has no descriptor. */
	for (index = 0;
	     index < FORKS_IDLE_THREAD;
	     index++) {
		child = fork();
		if (child < 0) {
			atomic_fetch_add(failures, 1);
			continue;
		}

		/* The child of an even fork ends at once; that of an odd one opens a region of 2 first. */
		if (child == 0) {
			if (index % 2 == 0)
				_exit(0);
			ok = region_run(2, 2, 0);
			if (ok == 0)
				_exit(1);
			_exit(0);
		}

		/* Collects the child's end. */
		waited = waitpid(child, &status, 0);
		if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			atomic_fetch_add(failures, 1);
	}

	/* Ends the thread. */
	return NULL;
}

/*
 * Checks, in a child of fork(), that the runtime's state was made over:
 * the pool is empty, nothing is counted, the forking thread caches no
 * team, and the pool's wake-up mutex (locked by the parent across the
 * fork()) can be taken.  Reports 1 when all of it holds.
 */
static int
pool_after_fork_ok(void)
{
	uint32_t sleepers;
	uint32_t active;
	int error;

	/* The pool has no worker and no free team object: the workers do not exist in the child. */
	if (zomp_pool.idle != NULL)
		return 0;
	if (zomp_pool.team_free != NULL)
		return 0;

	/* Nothing is counted as sleeping or as in a team. */
	sleepers = atomic_load(&zomp_pool.sleepers);
	if (sleepers != 0)
		return 0;
	active = atomic_load(&zomp_pool.active);
	if (active != 0)
		return 0;

	/* The forking thread's cache of team objects is empty. */
	if (zomp_self_get()->team_cache[1] != NULL)
		return 0;

	/* The wake-up mutex is usable (and is released again for the workers the child makes). */
	error = pthread_mutex_trylock(&zomp_pool.wake_mutex);
	if (error != 0)
		return 0;
	pthread_mutex_unlock(&zomp_pool.wake_mutex);

	/* Succeeded: the state is as expected. */
	return 1;
}

/*
 * Case 8: fork() of the process.
 */
static void
case_fork(void)
{
	char *environment[] = { NULL };
	char *passive_environment[] = { "OMP_WAIT_POLICY=passive", NULL };
	char argument[16];
	char output[1024];
	atomic_int failures;
	pthread_t thread;
	pid_t child;
	pid_t waited;
	int status;
	int ok;
	int index;
	int error;

	/*
	 * After regions (the pool has workers, the main thread caches a team),
	 * a child opens regions of 2 and of 3.  The parent holds the pool's
	 * wake-up mutex across the fork() (as a worker going to sleep would),
	 * and the child finds the pool empty, the mutex usable and the forking
	 * thread's cache of teams empty.
	 */
	ok = region_run(4, 4, 0);
	CHECK_I64(ok, 1);
	CHECK(zomp_self_get()->team_cache[1] != NULL);
	for (index = 0;
	     index < 20;
	     index++) {
		pthread_mutex_lock(&zomp_pool.wake_mutex);
		child = fork();
		CHECK(child >= 0);
		if (child != 0)
			pthread_mutex_unlock(&zomp_pool.wake_mutex);
		if (child == 0) {
			ok = pool_after_fork_ok();
			if (ok == 0)
				_exit(2);
			ok = region_run(2, 2, 0);
			if (ok == 0)
				_exit(1);
			ok = region_run(3, 3, 0);
			if (ok == 0)
				_exit(1);
			_exit(0);
		}
		waited = waitpid(child, &status, 0);
		CHECK(waited == child);
		CHECK(WIFEXITED(status));
		CHECK_I64(WEXITSTATUS(status), 0);
	}

	/* The parent is as it was: a region still works. */
	ok = region_run(4, 4, 0);
	CHECK_I64(ok, 1);

	/* A thread that never used OpenMP forks 100 times. */
	atomic_init(&failures, 0);
	error = pthread_create(&thread, NULL, idle_thread_main, &failures);
	CHECK_I64(error, 0);
	pthread_join(thread, NULL);
	CHECK_I64(atomic_load(&failures), 0);

	/* A thread's first region of 4 races a fork() of another thread, in processes whose runtime was never used. */
	snprintf(argument, sizeof(argument), "%d", RACES_PER_RUN);
	for (index = 0;
	     index < RACE_RUNS;
	     index++) {
		error = run_mode("race", argument, environment, output, sizeof(output), &status);
		CHECK_I64(error, 0);
		CHECK(WIFEXITED(status));
		CHECK_I64(WEXITSTATUS(status), 0);
		CHECK_STR(output, "");
	}

	/* The same with the passive policy, where the workers take the pool's wake-up mutex after every region. */
	for (index = 0;
	     index < 3;
	     index++) {
		error = run_mode("race", argument, passive_environment, output, sizeof(output), &status);
		CHECK_I64(error, 0);
		CHECK(WIFEXITED(status));
		CHECK_I64(WEXITSTATUS(status), 0);
		CHECK_STR(output, "");
	}
}

/*
 * The main function of the racing thread that opens a region of 4 as its
 * first use of OpenMP.
 */
static void *
race_a_main(
	void *argument)
{
	struct race *race;
	int ok;

	race = argument;

	/* Waits for the start signal, so the two threads race. */
	while (atomic_load(&race->go) == 0)
		sched_yield();

	/* Opens a region of 4. */
	ok = region_run(4, 4, 0);
	if (ok == 0)
		atomic_fetch_add(&race->failures, 1);

	/* Ends the thread. */
	return NULL;
}

/*
 * The main function of the racing thread that forks: the grandchild opens
 * a region of 2.
 */
static void *
race_b_main(
	void *argument)
{
	struct race *race;
	pid_t child;
	pid_t waited;
	int status;
	int ok;

	race = argument;

	/* Waits for the start signal, so the two threads race. */
	while (atomic_load(&race->go) == 0)
		sched_yield();

	/* Forks; the grandchild opens a region of 2 and checks it. */
	child = fork();
	if (child < 0) {
		atomic_fetch_add(&race->failures, 1);
		return NULL;
	}
	if (child == 0) {
		if (RACE_GRANDCHILD_REGION == 0)
			_exit(0);
		ok = region_run(2, 2, 0);
		if (ok == 0)
			_exit(1);
		_exit(0);
	}

	/* Checks how the grandchild ended. */
	waited = waitpid(child, &status, 0);
	if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		atomic_fetch_add(&race->failures, 1);

	/* Ends the thread. */
	return NULL;
}

/*
 * The part of case 8 that runs in the child: the first iteration finds the
 * pool empty and the runtime unused.
 */
static void
child_race(
	int iterations)
{
	struct race race;
	pthread_t thread_a;
	pthread_t thread_b;
	int index;
	int error;

	/* Each iteration makes two new program threads: one opens a region, the other forks. */
	atomic_init(&race.failures, 0);
	for (index = 0;
	     index < iterations;
	     index++) {
		atomic_init(&race.go, 0);
		error = pthread_create(&thread_a, NULL, race_a_main, &race);
		child_expect(error == 0, "pthread_create of the region thread failed");
		error = pthread_create(&thread_b, NULL, race_b_main, &race);
		child_expect(error == 0, "pthread_create of the fork thread failed");
		atomic_store(&race.go, 1);
		pthread_join(thread_a, NULL);
		pthread_join(thread_b, NULL);
	}

	/* Every region and every grandchild came out right. */
	child_expect(atomic_load(&race.failures) == 0, "a race iteration failed");
}

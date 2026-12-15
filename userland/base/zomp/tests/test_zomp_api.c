/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the <omp.h> routines of thread teams, devices, affinity,
 * teams, tasking, pause, interoperability, memory management, tool control
 * and display.
 *
 * Every expected value is derived from the specification or by hand.  A case
 * that needs the default environment, or a process that never ran a region,
 * runs the program again: fork(), then in the child only execve(argv[0])
 * with a mode argument and the environment of the case; the parent reads the
 * child's status and its output (standard output and error through a pipe).
 *  0. The thread team routines outside a region, in an environment with no
 *    OMP_ variable (a child): defaults, then omp_set_* and omp_get_*
 *    (schedule kinds with and without omp_sched_monotonic, chunk below 1, an
 *    unknown kind; omp_set_nested and omp_get_nested, also with more than
 *    one supported active level); the affinity format and its fields.
 *  1. The same routines inside regions (a child): a team of 3, a serialized
 *    region, three nested regions, the ancestors and the team sizes.
 *  2. Devices: numbers, omp_target_alloc, omp_target_memcpy, and the
 *    rectangular copy of 1, 2 and 3 dimensions against a hand-made copy.
 *  3. Allocators: predefined ones, omp_init_allocator accepted and refused
 *    traits, alignment, calloc overflow, realloc, the fallbacks (one of
 *    them aborts, in a child); four threads making and destroying
 *    allocators at once while a fifth calls fork() (the child uses every
 *    handle made before).
 *  4. The device ICVs: one thread sets the affinity format, the number of
 *    teams and the teams thread limit over and over while others read them
 *    (whole strings only; no data race under ThreadSanitizer).
 *  5. Interoperability, events, tool control, pause, places, teams and
 *    tasking routines.
 *  6. omp_display_env (a child with OMP_ variables) still shows the initial
 *    values after routines set others; omp_display_affinity.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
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
 * Whether AddressSanitizer is on.  It then has to return NULL from an
 * allocation that is too large, as the allocator tests ask for one.
 */
#if defined(__SANITIZE_ADDRESS__)
#define TEST_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_UNDER_ASAN 1
#endif
#endif

/*
 * Whether a child of fork() may allocate in the fork race of case 3.
 *
 * GCC's AddressSanitizer runtime does not wrap fork(): a thread of the
 * parent that is inside the allocator at that moment leaves the allocator's
 * lock held in the child, and the child's first allocation blocks for ever.
 * That is the sanitizer's own limit; under it the child ends right after
 * fork().  Every other build lets the child use the allocators.
 */
#if defined(__SANITIZE_ADDRESS__) && !defined(__clang__)
#define FORK_CHILD_ALLOCATES 0
#else
#define FORK_CHILD_ALLOCATES 1
#endif

/* The seconds the watchdog allows a child that runs the program again. */
#define CHILD_WATCHDOG_SECONDS (WATCHDOG_SECONDS * 2)

/* The size of the buffer that holds a child's output. */
#define OUTPUT_SIZE 16384

/* The threads of a team of this test; the slot arrays have this many. */
#define SLOTS 4

/* The levels the slots record (0 to 4; the level -1 is recorded apart). */
#define LEVELS 5

/* The threads that make and destroy allocators at once, and the allocators each makes. */
#define ALLOCATOR_THREADS 4
#define ALLOCATOR_ROUNDS 1000

/* The most fork() calls the allocator race makes. */
#define ALLOCATOR_FORKS_MAX 200

/* The writes of the device ICV race, and its readers. */
#define ICV_WRITES 10000
#define ICV_READERS 3

/* The longest affinity format of the race, with its NUL. */
#define ICV_FORMAT_MAX 512

/*
 * An alignment no allocation can have: the highest power of two of the
 * address space's size.  Every allocation that asks for it fails.
 */
#define ALIGNMENT_HUGE ((size_t)1 << (sizeof(size_t) * 8 - 2))

/*
 * What a thread records about the routines it calls, in one region.
 *   ran: how many times the body ran with this slot.
 *   size, num, level, active, in_parallel: omp_get_num_threads,
 *     omp_get_thread_num, omp_get_level, omp_get_active_level and
 *     omp_in_parallel.
 *   ancestor, team_size: omp_get_ancestor_thread_num and
 *     omp_get_team_size for the levels 0 to LEVELS - 1.
 *   ancestor_below, team_size_below: the same for the level -1.
 *   max_before, max_after: omp_get_max_threads before and after the thread
 *     set it to its own value.
 *   text: omp_capture_affinity with the format "%L %n %N %a".
 */
struct slot {
	int ran;
	int size;
	int num;
	int level;
	int active;
	int in_parallel;
	int ancestor[LEVELS];
	int team_size[LEVELS];
	int ancestor_below;
	int team_size_below;
	int max_before;
	int max_after;
	char text[64];
};

/*
 * The slots of the three nested regions of case 1, by the outer thread's
 * number, and the number of times a body ran.
 */
struct nest {
	atomic_int calls;
	struct slot outer[SLOTS];
	struct slot mid[SLOTS];
	struct slot inner[SLOTS];
};

/*
 * What an outer thread passes to the regions nested inside it.
 */
struct nest_slot {
	struct nest *nest;
	int outer_num;
};

/*
 * The shared state of the allocator race: the handles each thread made, how
 * many it has published, and the threads that have ended.
 *   failures: checks the threads found wrong.
 */
struct allocator_race {
	atomic_int published[ALLOCATOR_THREADS];
	omp_allocator_handle_t handles[ALLOCATOR_THREADS][ALLOCATOR_ROUNDS];
	atomic_int finished;
	atomic_int failures;
};

/*
 * The shared state of the device ICV race.
 *   done: the writer has made all its writes.
 *   failures, reads: the wrong values the readers saw and the reads made.
 *   formats, lengths: the strings that may be read: the one in force at
 *     the start and the three the writer sets.
 *   initial_teams, initial_limit: the values before the writer started.
 */
struct icv_race {
	atomic_int done;
	atomic_int failures;
	atomic_int reads;
	const char *formats[4];
	size_t lengths[4];
	int initial_teams;
	int initial_limit;
};

/*
 * Where the program was started from, to run it again.
 */
static const char *program_path;

/*
 * What the bodies of case 1's regions record, and how many times they ran.
 */
static struct slot region_slots[SLOTS];
static atomic_int region_calls;

/*
 * The shared state of the allocator race and of the device ICV race.
 */
static struct allocator_race allocator_state;
static struct icv_race icv_state;

/*
 * The strings the writer of the device ICV race sets (short, medium and
 * long) and the format in force when the race starts.
 */
static char format_short[2];
static char format_medium[41];
static char format_long[301];
static char format_initial[ICV_FORMAT_MAX];

/* Forward declarations of the static functions. */
static int run_mode(const char *mode, char *const environment[], char *output, size_t size, int *status);
static void child_mode(const char *mode);
static void child_end(void);
static void expect_child_ok(const char *label, const char *mode, char *const environment[]);
static omp_alloctrait_t trait(omp_alloctrait_key_t key, omp_uintptr_t value);
static void record_slot(struct slot *slot);
static void region_body(void *context, int32_t num);
static void inner_body(void *context, int32_t num);
static void mid_body(void *context, int32_t num);
static void outer_body(void *context, int32_t num);
static void check_slot_basic(const struct slot *slot, int size, int num, int level, int active, int max_before);
static void *allocator_thread_main(void *argument);
static void *icv_writer_main(void *argument);
static void *icv_reader_main(void *argument);
static void check_defaults(void);
static void check_affinity_format(void);
static void check_settings(void);
static void check_nested_levels(void);
static void check_team(void);
static void check_display_affinity(void);
static void check_abort_fallback(void);
static void check_exhaustion(void);
static void case_defaults(void);
static void case_team(void);
static void case_devices(void);
static void case_memcpy(void);
static void case_rect(void);
static void case_allocators(void);
static void case_allocator_traits(void);
static void case_allocator_fallbacks(void);
static void case_allocator_abort(void);
static void case_allocator_exhaustion(void);
static void case_allocator_race(void);
static void case_icv_race(void);
static void case_misc(void);
static void case_display(void);

#ifdef TEST_UNDER_TSAN
/*
 * Tells ThreadSanitizer to go on when a child of fork() starts threads
 * (the runtime's pool does), which it refuses by default, and to return
 * NULL from an allocation that is too large.
 */
const char *
__tsan_default_options(void)
{
	/* Reports the option string. */
	return "die_after_fork=0:allocator_may_return_null=1";
}
#endif

#ifdef TEST_UNDER_ASAN
/*
 * Tells AddressSanitizer to return NULL from an allocation that is too
 * large, the way an allocator that fails does.
 */
const char *
__asan_default_options(void)
{
	/* Reports the option string. */
	return "allocator_may_return_null=1";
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
	int status;

	/* Remembers the path to start this program again. */
	program_path = argv[0];

	/* Runs as a child that was started again with a mode: runs that mode only and ends. */
	if (argc >= 2) {
		check_watchdog(CHILD_WATCHDOG_SECONDS);
		child_mode(argv[1]);
		child_end();
	}

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Runs each case. */
	case_defaults();
	case_team();
	case_devices();
	case_memcpy();
	case_rect();
	case_allocators();
	case_allocator_traits();
	case_allocator_fallbacks();
	case_allocator_abort();
	case_allocator_exhaustion();
	case_allocator_race();
	case_icv_race();
	case_misc();
	case_display();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_api");
	return status;
}

/*
 * Starts this program again with a mode and an environment, and collects
 * the child's output (standard output and error together) and its wait
 * status.
 *
 * Between fork() and execve() the child calls only the few functions that
 * are safe there.  Reports 0, or -1 when the child could not be run.
 */
static int
run_mode(
	const char *mode,
	char *const environment[],
	char *output,
	size_t size,
	int *status)
{
	char *arguments[3];
	int channel[2];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	int wait_status;
	int error;

	/* Makes the pipe that carries the child's output. */
	error = pipe(channel);
	if (error != 0)
		return -1;

	/* Starts the child: it only redirects its output and starts the program again. */
	arguments[0] = (char *)program_path;
	arguments[1] = (char *)mode;
	arguments[2] = NULL;
	child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		check_child_no_core();
		dup2(channel[1], 1);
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
	const char *mode)
{
	/* Chooses the mode by its name. */
	if (strcmp(mode, "defaults") == 0) {
		check_defaults();
	} else if (strcmp(mode, "team") == 0) {
		check_team();
	} else if (strcmp(mode, "affinity") == 0) {
		check_display_affinity();
	} else if (strcmp(mode, "display") == 0) {
		omp_set_num_threads(7);
		omp_set_affinity_format("new%L");
		omp_set_nested(1);
		omp_display_env(0);
		omp_display_env(1);
	} else if (strcmp(mode, "abort") == 0) {
		check_abort_fallback();
	} else if (strcmp(mode, "exhaust") == 0) {
		check_exhaustion();
	} else {
		CHECK(0);
	}
}

/*
 * Ends a child process: with the failures of its checks as the status.
 */
static void
child_end(void)
{
	/* Writes what the checks printed, since the process ends without flushing. */
	fflush(stdout);
	fflush(stderr);
	if (check_failures != 0)
		_exit(1);
	_exit(0);
}

/*
 * Runs a mode in a child and checks that it ended with status 0; shows the
 * child's output when it did not.
 */
static void
expect_child_ok(
	const char *label,
	const char *mode,
	char *const environment[])
{
	char output[OUTPUT_SIZE];
	int status;
	int error;
	int ended_well;

	/* Runs the mode. */
	status = 0;
	error = run_mode(mode, environment, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	if (error != 0)
		return;

	/* The child must have ended by itself with status 0. */
	ended_well = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		ended_well = 1;
	CHECK_I64(ended_well, 1);
	if (ended_well == 0)
		printf("child %s ended with status 0x%x:\n%s\n", label, (unsigned)status, output);
}

/*
 * Makes an allocator trait.
 */
static omp_alloctrait_t
trait(
	omp_alloctrait_key_t key,
	omp_uintptr_t value)
{
	omp_alloctrait_t made;

	/* Fills the trait. */
	made.key = key;
	made.value = value;

	/* Reports it. */
	return made;
}

/*
 * Records what the routines report to the calling thread.
 */
static void
record_slot(
	struct slot *slot)
{
	int level;

	/* Reads the routines of the team and the nesting. */
	slot->ran++;
	slot->size = omp_get_num_threads();
	slot->num = omp_get_thread_num();
	slot->level = omp_get_level();
	slot->active = omp_get_active_level();
	slot->in_parallel = omp_in_parallel();

	/* Reads the ancestors and the team sizes of the levels 0 to LEVELS - 1, and of the level below 0. */
	for (level = 0;
	     level < LEVELS;
	     level++) {
		slot->ancestor[level] = omp_get_ancestor_thread_num(level);
		slot->team_size[level] = omp_get_team_size(level);
	}
	slot->ancestor_below = omp_get_ancestor_thread_num(-1);
	slot->team_size_below = omp_get_team_size(-1);

	/* Reads the affinity line, and sets the number of threads of this thread's own task. */
	omp_capture_affinity(slot->text, sizeof(slot->text), "%L %n %N %a");
	slot->max_before = omp_get_max_threads();
	omp_set_num_threads(slot->num + 2);
	slot->max_after = omp_get_max_threads();
}

/*
 * The body of the region of three threads of case 1.
 */
static void
region_body(
	void *context,
	int32_t num)
{
	UNUSED_PARAMETER(context);

	/* Counts the call and records in the slot of the thread's number. */
	atomic_fetch_add(&region_calls, 1);
	if (num < 0 || num >= SLOTS)
		return;
	record_slot(&region_slots[num]);
}

/*
 * The body of the innermost, serialized region of the nested case.
 */
static void
inner_body(
	void *context,
	int32_t num)
{
	struct nest_slot *slot;

	UNUSED_PARAMETER(num);

	/* Records in the slot of the outer thread. */
	slot = context;
	atomic_fetch_add(&slot->nest->calls, 1);
	record_slot(&slot->nest->inner[slot->outer_num]);
}

/*
 * The body of the middle region of the nested case, which has no room for
 * another active level.
 */
static void
mid_body(
	void *context,
	int32_t num)
{
	struct nest_slot *slot;

	UNUSED_PARAMETER(num);

	/* Records in the slot of the outer thread. */
	slot = context;
	atomic_fetch_add(&slot->nest->calls, 1);
	record_slot(&slot->nest->mid[slot->outer_num]);

	/* Opens the innermost region with an if clause that is false. */
	__zomp_fork(inner_body, slot, 3, ZOMP_FORK_SERIAL);
}

/*
 * The body of the outer region of the nested case.
 */
static void
outer_body(
	void *context,
	int32_t num)
{
	struct nest *nest;
	struct nest_slot slot;

	/* Records in the slot of the thread's number. */
	nest = context;
	atomic_fetch_add(&nest->calls, 1);
	if (num < 0 || num >= SLOTS)
		return;
	record_slot(&nest->outer[num]);

	/* Opens the middle region, asking for two threads. */
	slot.nest = nest;
	slot.outer_num = num;
	__zomp_fork(mid_body, &slot, 2, 0);
}

/*
 * Checks the numbers every region's slot has in common.
 */
static void
check_slot_basic(
	const struct slot *slot,
	int size,
	int num,
	int level,
	int active,
	int max_before)
{
	int in_parallel;

	/* The routines report the team and the nesting the region has. */
	CHECK_I64(slot->ran, 1);
	CHECK_I64(slot->size, size);
	CHECK_I64(slot->num, num);
	CHECK_I64(slot->level, level);
	CHECK_I64(slot->active, active);

	/* A region is parallel when it is active. */
	in_parallel = 0;
	if (active > 0)
		in_parallel = 1;
	CHECK_I64(slot->in_parallel, in_parallel);

	/* The level below 0 has no ancestor and no team. */
	CHECK_I64(slot->ancestor_below, -1);
	CHECK_I64(slot->team_size_below, -1);

	/* The thread's own number-setting changes only its own task. */
	CHECK_I64(slot->max_before, max_before);
	CHECK_I64(slot->max_after, num + 2);
}

/*
 * Case 0 body: the defaults of the routines of the thread team, the
 * affinity format and the settings, in an environment with no OMP_ variable.
 */
static void
check_defaults(void)
{
	omp_sched_t kind;
	long procs;
	int chunk;
	int supported;

	/* The affinity format at its default comes first, before anything sets it. */
	check_affinity_format();

	/* Reads what the specification defines as the defaults. */
	procs = sysconf(_SC_NPROCESSORS_ONLN);
	if (procs < 1)
		procs = 1;
	supported = omp_get_supported_active_levels();

	/* Outside every region the thread is alone in its team. */
	CHECK_I64(omp_get_num_threads(), 1);
	CHECK_I64(omp_get_thread_num(), 0);
	CHECK_I64(omp_get_max_threads(), procs);
	CHECK_I64(omp_in_parallel(), 0);
	CHECK_I64(omp_get_dynamic(), 0);
	CHECK_I64(omp_get_cancellation(), 0);
	CHECK_I64(omp_get_nested(), 0);
	CHECK_I64(omp_get_thread_limit(), 1024);
	CHECK_I64(omp_get_max_active_levels(), 1);
	CHECK_I64(omp_get_level(), 0);
	CHECK_I64(omp_get_active_level(), 0);
	CHECK(supported >= 1 && supported <= 8);

	/* Level 0 is the initial thread in a team of one; other levels are not there. */
	CHECK_I64(omp_get_ancestor_thread_num(0), 0);
	CHECK_I64(omp_get_ancestor_thread_num(1), -1);
	CHECK_I64(omp_get_ancestor_thread_num(-1), -1);
	CHECK_I64(omp_get_team_size(0), 1);
	CHECK_I64(omp_get_team_size(1), -1);
	CHECK_I64(omp_get_team_size(-1), -1);

	/* The schedule is static with the default chunk. */
	kind = omp_sched_auto;
	chunk = -1;
	omp_get_schedule(&kind, &chunk);
	CHECK_I64((int)kind, (int)omp_sched_static);
	CHECK_I64(chunk, 0);

	/* The other defaults: no affinity, the host as the default device, the default allocator. */
	CHECK_I64(omp_get_proc_bind(), omp_proc_bind_false);
	CHECK_I64(omp_get_default_device(), 0);
	CHECK_I64(omp_get_default_allocator(), omp_default_mem_alloc);
	CHECK_I64(omp_get_max_task_priority(), 0);
	CHECK_I64(omp_get_max_teams(), 0);
	CHECK_I64(omp_get_teams_thread_limit(), 0);
	CHECK_I64(omp_get_num_teams(), 1);
	CHECK_I64(omp_get_team_num(), 0);

	/* The settings and the nesting switch. */
	check_settings();
	check_nested_levels();
}

/*
 * Checks affinity-format-var at its default and the fields of a format.
 */
static void
check_affinity_format(void)
{
	char buffer[128];
	char expected[128];
	char host[128];
	size_t length;
	unsigned long thread_id;
	int digits;
	int index;

	/* The default format, its length, and the truncation to a buffer of 4 characters. */
	length = omp_get_affinity_format(buffer, sizeof(buffer));
	CHECK_U64(length, 38);
	CHECK_STR(buffer, "level %L thread %n of %N pid %P tid %i");
	memset(buffer, 'x', sizeof(buffer));
	length = omp_get_affinity_format(buffer, 4);
	CHECK_U64(length, 38);
	CHECK_STR(buffer, "lev");
	CHECK(buffer[4] == 'x');
	length = omp_get_affinity_format(NULL, 0);
	CHECK_U64(length, 38);

	/* A format set is read back; NULL leaves it as it is. */
	omp_set_affinity_format("abc");
	length = omp_get_affinity_format(buffer, sizeof(buffer));
	CHECK_U64(length, 3);
	CHECK_STR(buffer, "abc");
	omp_set_affinity_format(NULL);
	length = omp_get_affinity_format(buffer, sizeof(buffer));
	CHECK_U64(length, 3);

	/* The fields outside every region: the team and the thread are the initial ones. */
	length = omp_capture_affinity(buffer, sizeof(buffer), "%L,%n,%N,%a,%t,%T");
	CHECK_U64(length, 12);
	CHECK_STR(buffer, "0,0,1,-1,0,1");
	length = omp_capture_affinity(buffer, sizeof(buffer), "%{nesting_level}/%{thread_num}/%{num_threads}/%{ancestor_tnum}/%{team_num}/%{num_teams}");
	CHECK_STR(buffer, "0/0/1/-1/0/1");

	/* Widths: leading zeros with a dot, spaces on the left with a dot, spaces after without one. */
	length = omp_capture_affinity(buffer, sizeof(buffer), "%0.3L|%.5n|%5N|%0.3a|%2L");
	CHECK_STR(buffer, "000|    0|1    |-01|0 ");
	length = omp_capture_affinity(buffer, sizeof(buffer), "[%.4A][%4A][%A]");
	CHECK_STR(buffer, "[    ][    ][]");

	/* Widths of more than one digit, with the digits 0 and 9, are read in full. */
	length = omp_capture_affinity(NULL, 0, "%.9L");
	CHECK_U64(length, 9);
	length = omp_capture_affinity(NULL, 0, "%.10L");
	CHECK_U64(length, 10);
	length = omp_capture_affinity(NULL, 0, "%.12L");
	CHECK_U64(length, 12);
	length = omp_capture_affinity(NULL, 0, "%.90L");
	CHECK_U64(length, 90);
	length = omp_capture_affinity(NULL, 0, "%.65535L");
	CHECK_U64(length, 65535);
	length = omp_capture_affinity(NULL, 0, "%.65536L");
	CHECK_U64(length, 65535);
	length = omp_capture_affinity(NULL, 0, "%.99999999999999999999L");
	CHECK_U64(length, 65535);

	/* Leading zeros apply to numbers only: text is padded with spaces. */
	length = omp_capture_affinity(buffer, sizeof(buffer), "%0.12z");
	CHECK_U64(length, 12);
	CHECK_STR(buffer, "   undefined");
	length = omp_capture_affinity(buffer, sizeof(buffer), "%{}|");
	CHECK_U64(length, 10);
	CHECK_STR(buffer, "undefined|");

	/* A literal percent, an unknown field and unknown long name, and specifiers that end too early. */
	length = omp_capture_affinity(buffer, sizeof(buffer), "100%%");
	CHECK_U64(length, 4);
	CHECK_STR(buffer, "100%");
	length = omp_capture_affinity(buffer, sizeof(buffer), "%z|%{bogus}|%.6z");
	CHECK_STR(buffer, "undefined|undefined|undefined");
	length = omp_capture_affinity(buffer, sizeof(buffer), "abc%");
	CHECK_U64(length, 4);
	CHECK_STR(buffer, "abc%");
	length = omp_capture_affinity(buffer, sizeof(buffer), "abc%.5");
	CHECK_U64(length, 6);
	CHECK_STR(buffer, "abc%.5");
	length = omp_capture_affinity(buffer, sizeof(buffer), "abc%{thread_num");
	CHECK_U64(length, 15);
	CHECK_STR(buffer, "abc%{thread_num");

	/* The host's name, the process number and the thread number. */
	gethostname(host, sizeof(host));
	host[sizeof(host) - 1] = '\0';
	length = omp_capture_affinity(buffer, sizeof(buffer), "%H");
	CHECK_STR(buffer, host);
	length = omp_capture_affinity(buffer, sizeof(buffer), "%{host}");
	CHECK_STR(buffer, host);
	sprintf(expected, "%lu", (unsigned long)getpid());
	length = omp_capture_affinity(buffer, sizeof(buffer), "%P");
	CHECK_STR(buffer, expected);
	length = omp_capture_affinity(buffer, sizeof(buffer), "%{process_id}");
	CHECK_STR(buffer, expected);
	thread_id = (unsigned long)(uintptr_t)pthread_self();
	sprintf(expected, "%lu", thread_id);
	length = omp_capture_affinity(buffer, sizeof(buffer), "%i");
	CHECK_STR(buffer, expected);
	length = omp_capture_affinity(buffer, sizeof(buffer), "%{native_thread_id}");
	CHECK_STR(buffer, expected);
	digits = 0;
	for (index = 0;
	     buffer[index] != '\0';
	     index++) {
		if (buffer[index] >= '0' && buffer[index] <= '9')
			digits++;
	}
	CHECK(digits > 0);

	/* A buffer that is too small: the length is the whole line, the buffer holds the start and a NUL. */
	length = omp_capture_affinity(buffer, 4, "0123456789");
	CHECK_U64(length, 10);
	CHECK_STR(buffer, "012");
	length = omp_capture_affinity(NULL, 0, "0123456789");
	CHECK_U64(length, 10);
	memset(buffer, 'x', sizeof(buffer));
	length = omp_capture_affinity(buffer, 0, "0123456789");
	CHECK_U64(length, 10);
	CHECK(buffer[0] == 'x');
	length = omp_capture_affinity(buffer, 10, "0123456789");
	CHECK_U64(length, 10);
	CHECK_STR(buffer, "012345678");
	length = omp_capture_affinity(buffer, 11, "0123456789");
	CHECK_U64(length, 10);
	CHECK_STR(buffer, "0123456789");

	/* A format that is NULL or empty is affinity-format-var. */
	omp_set_affinity_format("x%nx");
	length = omp_capture_affinity(buffer, sizeof(buffer), NULL);
	CHECK_STR(buffer, "x0x");
	CHECK_U64(length, 3);
	length = omp_capture_affinity(buffer, sizeof(buffer), "");
	CHECK_STR(buffer, "x0x");
	CHECK_U64(length, 3);

	/* Puts the format back to the default. */
	omp_set_affinity_format("level %L thread %n of %N pid %P tid %i");
}

/*
 * Checks the omp_set_* routines against the omp_get_* routines.
 */
static void
check_settings(void)
{
	omp_sched_t kind;
	omp_sched_t kinds[3];
	int chunk;
	int index;

	/* A number of threads is kept; 0 and a negative number leave it. */
	omp_set_num_threads(5);
	CHECK_I64(omp_get_max_threads(), 5);
	omp_set_num_threads(0);
	CHECK_I64(omp_get_max_threads(), 5);
	omp_set_num_threads(-3);
	CHECK_I64(omp_get_max_threads(), 5);

	/* Any value but 0 turns dyn-var on. */
	omp_set_dynamic(7);
	CHECK_I64(omp_get_dynamic(), 1);
	omp_set_dynamic(0);
	CHECK_I64(omp_get_dynamic(), 0);

	/* The three kinds with a chunk, with and without the monotonic modifier. */
	kinds[0] = omp_sched_static;
	kinds[1] = omp_sched_dynamic;
	kinds[2] = omp_sched_guided;
	for (index = 0;
	     index < 3;
	     index++) {
		omp_set_schedule(kinds[index], 7);
		omp_get_schedule(&kind, &chunk);
		CHECK_I64((int)kind, (int)kinds[index]);
		CHECK_I64(chunk, 7);
		omp_set_schedule((omp_sched_t)((int)kinds[index] | (int)omp_sched_monotonic), 11);
		omp_get_schedule(&kind, &chunk);
		CHECK_I64((int)kind, (int)kinds[index] | (int)omp_sched_monotonic);
		CHECK_I64(chunk, 11);
	}

	/* The auto kind ignores its chunk; with the modifier it is kept. */
	omp_set_schedule(omp_sched_auto, 9);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64((int)kind, (int)omp_sched_auto);
	CHECK_I64(chunk, 0);
	omp_set_schedule((omp_sched_t)((int)omp_sched_auto | (int)omp_sched_monotonic), 9);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64((int)kind, (int)omp_sched_auto | (int)omp_sched_monotonic);
	CHECK_I64(chunk, 0);

	/* A chunk of 0 or below is the default chunk, reported as 0. */
	omp_set_schedule(omp_sched_dynamic, 0);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64(chunk, 0);
	omp_set_schedule(omp_sched_guided, -5);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64((int)kind, (int)omp_sched_guided);
	CHECK_I64(chunk, 0);
	omp_set_schedule(omp_sched_dynamic, 1);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64(chunk, 1);

	/* An unknown kind, and the modifier alone, leave the schedule as it is. */
	omp_set_schedule(omp_sched_dynamic, 3);
	omp_set_schedule((omp_sched_t)0, 1);
	omp_set_schedule((omp_sched_t)5, 1);
	omp_set_schedule((omp_sched_t)99, 1);
	omp_set_schedule(omp_sched_monotonic, 1);
	omp_get_schedule(&kind, &chunk);
	CHECK_I64((int)kind, (int)omp_sched_dynamic);
	CHECK_I64(chunk, 3);

	/* A caller that wants only one of the two values passes NULL for the other. */
	omp_get_schedule(&kind, NULL);
	omp_get_schedule(NULL, &chunk);
	CHECK_I64(chunk, 3);

	/* The default device and the default allocator are kept. */
	omp_set_default_device(3);
	CHECK_I64(omp_get_default_device(), 3);
	omp_set_default_device(0);
	omp_set_default_allocator(omp_high_bw_mem_alloc);
	CHECK_I64(omp_get_default_allocator(), omp_high_bw_mem_alloc);
	omp_set_default_allocator(omp_default_mem_alloc);

	/* A number of teams and a teams thread limit are kept; 0 and below leave them. */
	omp_set_num_teams(4);
	CHECK_I64(omp_get_max_teams(), 4);
	omp_set_num_teams(0);
	CHECK_I64(omp_get_max_teams(), 4);
	omp_set_num_teams(-1);
	CHECK_I64(omp_get_max_teams(), 4);
	omp_set_teams_thread_limit(6);
	CHECK_I64(omp_get_teams_thread_limit(), 6);
	omp_set_teams_thread_limit(0);
	CHECK_I64(omp_get_teams_thread_limit(), 6);
	omp_set_teams_thread_limit(-9);
	CHECK_I64(omp_get_teams_thread_limit(), 6);
}

/*
 * Checks max-active-levels-var and the nesting switch, with the supported
 * levels the runtime has and with more than it has now.
 */
static void
check_nested_levels(void)
{
	struct zomp_thread *self;
	int32_t saved_supported;
	int supported;

	/* With the supported levels there are: 0 stays 0 when nesting is switched off, which then reports 0. */
	supported = omp_get_supported_active_levels();
	omp_set_max_active_levels(0);
	CHECK_I64(omp_get_max_active_levels(), 0);
	omp_set_nested(0);
	CHECK_I64(omp_get_max_active_levels(), 0);
	CHECK_I64(omp_get_nested(), 0);

	/* Switching nesting on gives the supported levels; a negative value leaves them; a large one is cut. */
	omp_set_nested(1);
	CHECK_I64(omp_get_max_active_levels(), supported);
	omp_set_max_active_levels(-1);
	CHECK_I64(omp_get_max_active_levels(), supported);
	omp_set_max_active_levels(1000);
	CHECK_I64(omp_get_max_active_levels(), supported);
	omp_set_max_active_levels(0);
	omp_set_max_active_levels(1);
	CHECK_I64(omp_get_max_active_levels(), 1);

	/* With one supported level nesting is never on. */
	if (supported == 1) {
		omp_set_nested(1);
		CHECK_I64(omp_get_nested(), 0);
	}
	omp_set_max_active_levels(1);

	/* Pretends the runtime builds four active levels, to reach what one level hides. */
	self = zomp_self_get();
	saved_supported = zomp_global.levels_supported;
	zomp_global.levels_supported = 4;
	CHECK_I64(omp_get_supported_active_levels(), 4);

	/* Nesting is on when max-active-levels-var is above 1 and above active-levels-var. */
	self->cur.icv.max_active_levels = 3;
	self->cur.icv.active_level = 0;
	CHECK_I64(omp_get_nested(), 1);
	self->cur.icv.active_level = 2;
	CHECK_I64(omp_get_nested(), 1);
	self->cur.icv.active_level = 3;
	CHECK_I64(omp_get_nested(), 0);
	self->cur.icv.active_level = 0;
	self->cur.icv.max_active_levels = 1;
	CHECK_I64(omp_get_nested(), 0);
	self->cur.icv.max_active_levels = 0;
	CHECK_I64(omp_get_nested(), 0);

	/* Switching nesting on gives the four levels, off gives 1, and a larger request is cut to 4. */
	omp_set_nested(1);
	CHECK_I64(omp_get_max_active_levels(), 4);
	CHECK_I64(omp_get_nested(), 1);
	omp_set_nested(0);
	CHECK_I64(omp_get_max_active_levels(), 1);
	CHECK_I64(omp_get_nested(), 0);
	omp_set_max_active_levels(100);
	CHECK_I64(omp_get_max_active_levels(), 4);
	omp_set_max_active_levels(3);
	CHECK_I64(omp_get_max_active_levels(), 3);
	omp_set_nested(0);
	CHECK_I64(omp_get_max_active_levels(), 1);
	omp_set_max_active_levels(0);
	omp_set_nested(0);
	CHECK_I64(omp_get_max_active_levels(), 0);

	/* Puts the state back. */
	zomp_global.levels_supported = saved_supported;
	self->cur.icv.max_active_levels = 1;
}

/*
 * Case 1 body: the routines inside regions (a child with no OMP_ variable).
 */
static void
check_team(void)
{
	static const char *const outer_text[3] = { "1 0 3 0", "1 1 3 0", "1 2 3 0" };
	struct nest nest;
	char expected[32];
	int num;
	int max_before;

	/* A region of three threads: every body ran once and saw the team of three. */
	max_before = omp_get_max_threads();
	memset(region_slots, 0, sizeof(region_slots));
	__zomp_fork(region_body, NULL, 3, 0);
	CHECK_I64(atomic_load(&region_calls), 3);
	for (num = 0;
	     num < 3;
	     num++) {
		check_slot_basic(&region_slots[num], 3, num, 1, 1, max_before);
		CHECK_I64(region_slots[num].ancestor[0], 0);
		CHECK_I64(region_slots[num].ancestor[1], num);
		CHECK_I64(region_slots[num].ancestor[2], -1);
		CHECK_I64(region_slots[num].ancestor[3], -1);
		CHECK_I64(region_slots[num].ancestor[4], -1);
		CHECK_I64(region_slots[num].team_size[0], 1);
		CHECK_I64(region_slots[num].team_size[1], 3);
		CHECK_I64(region_slots[num].team_size[2], -1);
		CHECK_I64(region_slots[num].team_size[4], -1);
		CHECK_STR(region_slots[num].text, outer_text[num]);
	}

	/* What the threads set for their own tasks does not reach the encountering task. */
	CHECK_I64(omp_get_max_threads(), max_before);
	CHECK_I64(omp_get_level(), 0);
	CHECK_I64(omp_get_active_level(), 0);
	CHECK_I64(omp_in_parallel(), 0);
	CHECK_I64(omp_get_num_threads(), 1);

	/* A region whose if clause is false: a team of one, one level, no active level. */
	memset(region_slots, 0, sizeof(region_slots));
	__zomp_fork(region_body, NULL, 4, ZOMP_FORK_SERIAL);
	check_slot_basic(&region_slots[0], 1, 0, 1, 0, max_before);
	CHECK_I64(region_slots[0].ancestor[0], 0);
	CHECK_I64(region_slots[0].ancestor[1], 0);
	CHECK_I64(region_slots[0].ancestor[2], -1);
	CHECK_I64(region_slots[0].team_size[0], 1);
	CHECK_I64(region_slots[0].team_size[1], 1);
	CHECK_I64(region_slots[0].team_size[2], -1);
	CHECK_STR(region_slots[0].text, "1 0 1 0");

	/* Three nested regions: the outer of three threads, the other two of one thread each. */
	memset(&nest, 0, sizeof(nest));
	__zomp_fork(outer_body, &nest, 3, 0);
	CHECK_I64(atomic_load(&nest.calls), 3 + 3 + 3);
	for (num = 0;
	     num < 3;
	     num++) {
		/* The outer region. */
		check_slot_basic(&nest.outer[num], 3, num, 1, 1, max_before);

		/* The middle region: a team of one inside the outer thread, one more level, still one active. */
		CHECK_I64(nest.mid[num].ran, 1);
		CHECK_I64(nest.mid[num].size, 1);
		CHECK_I64(nest.mid[num].num, 0);
		CHECK_I64(nest.mid[num].level, 2);
		CHECK_I64(nest.mid[num].active, 1);
		CHECK_I64(nest.mid[num].in_parallel, 1);
		CHECK_I64(nest.mid[num].ancestor[0], 0);
		CHECK_I64(nest.mid[num].ancestor[1], num);
		CHECK_I64(nest.mid[num].ancestor[2], 0);
		CHECK_I64(nest.mid[num].ancestor[3], -1);
		CHECK_I64(nest.mid[num].team_size[0], 1);
		CHECK_I64(nest.mid[num].team_size[1], 3);
		CHECK_I64(nest.mid[num].team_size[2], 1);
		CHECK_I64(nest.mid[num].team_size[3], -1);
		sprintf(expected, "2 0 1 %d", num);
		CHECK_STR(nest.mid[num].text, expected);

		/* The innermost region: three levels, still one active. */
		CHECK_I64(nest.inner[num].ran, 1);
		CHECK_I64(nest.inner[num].size, 1);
		CHECK_I64(nest.inner[num].num, 0);
		CHECK_I64(nest.inner[num].level, 3);
		CHECK_I64(nest.inner[num].active, 1);
		CHECK_I64(nest.inner[num].in_parallel, 1);
		CHECK_I64(nest.inner[num].ancestor[0], 0);
		CHECK_I64(nest.inner[num].ancestor[1], num);
		CHECK_I64(nest.inner[num].ancestor[2], 0);
		CHECK_I64(nest.inner[num].ancestor[3], 0);
		CHECK_I64(nest.inner[num].ancestor[4], -1);
		CHECK_I64(nest.inner[num].team_size[0], 1);
		CHECK_I64(nest.inner[num].team_size[1], 3);
		CHECK_I64(nest.inner[num].team_size[2], 1);
		CHECK_I64(nest.inner[num].team_size[3], 1);
		CHECK_I64(nest.inner[num].team_size[4], -1);
		CHECK_STR(nest.inner[num].text, "3 0 1 0");
	}

	/* The encountering thread is back in its initial state. */
	CHECK_I64(omp_get_level(), 0);
	CHECK_I64(omp_get_ancestor_thread_num(1), -1);
	CHECK_I64(omp_get_team_size(1), -1);
}

/*
 * Case 6 body of the child that displays affinity lines.
 */
static void
check_display_affinity(void)
{
	/* Writes three lines: the format in force, an explicit format, and an empty format. */
	omp_set_affinity_format("x%nx");
	omp_display_affinity(NULL);
	omp_display_affinity("%L-%N");
	omp_display_affinity("");
	fflush(stdout);
}

/*
 * The body of the child that makes allocators until none is left.
 */
static void
check_exhaustion(void)
{
	omp_allocator_handle_t handle;
	omp_allocator_handle_t last;
	void *memory;
	size_t count;
	int more;

	/* Makes allocators until one fails: the table holds 65536 of them, never reused. */
	count = 0;
	last = omp_null_allocator;
	for (more = 1;
	     more != 0 && count < (size_t)ZOMP_ALLOCATORS_MAX + 10;
	     ) {
		handle = omp_init_allocator(omp_default_mem_space, 0, NULL);
		if (handle == omp_null_allocator) {
			more = 0;
		} else {
			last = handle;
			count++;
		}
	}
	CHECK_U64(count, 65536);

	/* The handles are numbered from 256, so the last one is 256 + 65535 and it works. */
	CHECK_I64(last, 256 + 65535);
	memory = omp_alloc(32, last);
	CHECK(memory != NULL);
	omp_free(memory, last);

	/* The handle after the last one was never made, and is not an allocator. */
	CHECK(omp_alloc(8, (omp_allocator_handle_t)(256 + 65536)) == NULL);

	/* Destroying an allocator does not make room, and another request fails still. */
	omp_destroy_allocator(last);
	CHECK(omp_init_allocator(omp_default_mem_space, 0, NULL) == omp_null_allocator);
}

/*
 * The body of the child whose allocator aborts.
 */
static void
check_abort_fallback(void)
{
	omp_alloctrait_t traits[2];
	omp_allocator_handle_t handle;
	void *memory;

	/* Makes an allocator that can never allocate and aborts when it fails. */
	traits[0] = trait(omp_atk_alignment, ALIGNMENT_HUGE);
	traits[1] = trait(omp_atk_fallback, omp_atv_abort_fb);
	handle = omp_init_allocator(omp_default_mem_space, 2, traits);
	CHECK(handle >= 256);

	/* The allocation fails, and the fallback ends the process. */
	memory = omp_alloc(16, handle);
	CHECK(memory == NULL);
}

/*
 * Case 0: the thread team routines in the default environment.
 */
static void
case_defaults(void)
{
	char *const environment[] = { NULL };

	/* Runs the checks in a child with no OMP_ variable. */
	expect_child_ok("defaults", "defaults", environment);
}

/*
 * Case 1: the routines inside regions.
 */
static void
case_team(void)
{
	char *const environment[] = { NULL };

	/* Runs the checks in a child with no OMP_ variable. */
	expect_child_ok("team", "team", environment);
}

/*
 * Case 2: the device routines.
 */
static void
case_devices(void)
{
	void *memory;
	long procs;
	int index;
	int devices[4];

	/* The host is the only device. */
	CHECK_I64(omp_get_num_devices(), 0);
	CHECK_I64(omp_get_initial_device(), 0);
	CHECK_I64(omp_get_device_num(), 0);
	CHECK_I64(omp_is_initial_device(), 1);
	CHECK_I64(omp_initial_device, -1);
	CHECK_I64(omp_invalid_device, -2);

	/* The processors online are what the system says, at least 1. */
	procs = sysconf(_SC_NPROCESSORS_ONLN);
	if (procs < 1)
		procs = 1;
	CHECK_I64(omp_get_num_procs(), procs);
	CHECK(omp_get_num_procs() >= 1);

	/* Memory of the host device (0 and omp_initial_device); none for another device or for no size. */
	memory = omp_target_alloc(16, 0);
	CHECK(memory != NULL);
	if (memory != NULL)
		memset(memory, 0x5a, 16);
	omp_target_free(memory, 0);
	memory = omp_target_alloc(16, omp_initial_device);
	CHECK(memory != NULL);
	omp_target_free(memory, omp_initial_device);
	CHECK(omp_target_alloc(16, 1) == NULL);
	CHECK(omp_target_alloc(16, -2) == NULL);
	CHECK(omp_target_alloc(0, 0) == NULL);
	omp_target_free(NULL, 0);
	omp_target_free(NULL, 3);

	/* Freeing for a device that does not exist does nothing, so the memory is still ours. */
	memory = omp_target_alloc(16, 0);
	CHECK(memory != NULL);
	omp_target_free(memory, 1);
	if (memory != NULL)
		memset(memory, 1, 16);
	omp_target_free(memory, 0);

	/* Presence, accessibility, mapped pointers and pausing, by device. */
	devices[0] = 0;
	devices[1] = omp_initial_device;
	devices[2] = 1;
	devices[3] = omp_invalid_device;
	memory = &index;
	for (index = 0;
	     index < 4;
	     index++) {
		if (index < 2) {
			CHECK_I64(omp_target_is_present(memory, devices[index]), 1);
			CHECK_I64(omp_target_is_accessible(memory, 4, devices[index]), 1);
			CHECK(omp_get_mapped_ptr(memory, devices[index]) == memory);
			CHECK_I64(omp_pause_resource(omp_pause_soft, devices[index]), 0);
		} else {
			CHECK_I64(omp_target_is_present(memory, devices[index]), 0);
			CHECK_I64(omp_target_is_accessible(memory, 4, devices[index]), 0);
			CHECK(omp_get_mapped_ptr(memory, devices[index]) == NULL);
			CHECK_I64(omp_pause_resource(omp_pause_soft, devices[index]), -1);
		}
	}

	/* No device memory to associate. */
	CHECK_I64(omp_target_associate_ptr(memory, memory, 4, 0, 0), -1);
	CHECK_I64(omp_target_disassociate_ptr(memory, 0), -1);
}

/*
 * Case 2: omp_target_memcpy and its asynchronous form.
 */
static void
case_memcpy(void)
{
	unsigned char source[64];
	unsigned char destination[64];
	unsigned char expected[64];
	unsigned char overlap[32];
	int index;
	int error;

	/* Fills the source with a pattern and the destination with another. */
	for (index = 0;
	     index < 64;
	     index++) {
		source[index] = (unsigned char)(index + 1);
		destination[index] = 0xee;
		expected[index] = 0xee;
	}

	/* Copies 10 bytes from source + 20 to destination + 5, with the host's two names. */
	error = omp_target_memcpy(destination, source, 10, 5, 20, 0, omp_initial_device);
	CHECK_I64(error, 0);
	for (index = 0;
	     index < 10;
	     index++)
		expected[5 + index] = (unsigned char)(20 + index + 1);
	CHECK_MEM(destination, expected, 64);

	/* A device that does not exist is refused and nothing is copied. */
	error = omp_target_memcpy(destination, source, 10, 0, 0, 1, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy(destination, source, 10, 0, 0, 0, omp_invalid_device);
	CHECK_I64(error, -1);
	CHECK_MEM(destination, expected, 64);

	/* A length of 0 copies nothing, with any pointers; a missing buffer is refused. */
	error = omp_target_memcpy(NULL, NULL, 0, 0, 0, 0, 0);
	CHECK_I64(error, 0);
	error = omp_target_memcpy(NULL, source, 4, 0, 0, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy(destination, NULL, 4, 0, 0, 0, 0);
	CHECK_I64(error, -1);

	/* An offset and a length whose end does not fit in an address are refused. */
	error = omp_target_memcpy(destination, source, 16, SIZE_MAX - 8, 0, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy(destination, source, 16, 0, SIZE_MAX - 8, 0, 0);
	CHECK_I64(error, -1);
	CHECK_MEM(destination, expected, 64);

	/* Ranges that overlap in one buffer are copied as if through a temporary. */
	for (index = 0;
	     index < 32;
	     index++)
		overlap[index] = (unsigned char)index;
	error = omp_target_memcpy(overlap, overlap, 8, 4, 0, 0, 0);
	CHECK_I64(error, 0);
	for (index = 0;
	     index < 8;
	     index++)
		CHECK_I64(overlap[4 + index], index);
	CHECK_I64(overlap[12], 12);

	/* The asynchronous form copies at once and reports the same. */
	memset(destination, 0, sizeof(destination));
	error = omp_target_memcpy_async(destination, source, 8, 1, 2, 0, 0, 0, NULL);
	CHECK_I64(error, 0);
	CHECK_I64(destination[0], 0);
	CHECK_I64(destination[1], 3);
	CHECK_I64(destination[8], 10);
	CHECK_I64(destination[9], 0);
	error = omp_target_memcpy_async(destination, source, 8, 1, 2, 3, 0, 0, NULL);
	CHECK_I64(error, -1);
}

/*
 * Case 2: omp_target_memcpy_rect of 1, 2 and 3 dimensions.
 */
static void
case_rect(void)
{
	int source1[10];
	int destination1[10];
	int source2[4][6];
	int destination2[5][7];
	int expected2[5][7];
	int source3[3][4][5];
	int destination3[4][5][6];
	int expected3[4][5][6];
	size_t volume[3];
	size_t dst_offsets[3];
	size_t src_offsets[3];
	size_t dst_dimensions[3];
	size_t src_dimensions[3];
	int i;
	int j;
	int k;
	int error;

	/* One dimension: 5 elements from source1[1..5] to destination1[2..6]. */
	for (i = 0;
	     i < 10;
	     i++) {
		source1[i] = 100 + i;
		destination1[i] = 0;
	}
	volume[0] = 5;
	dst_offsets[0] = 2;
	src_offsets[0] = 1;
	dst_dimensions[0] = 10;
	src_dimensions[0] = 10;
	error = omp_target_memcpy_rect(destination1, source1, sizeof(int), 1, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, 0);
	for (i = 0;
	     i < 10;
	     i++) {
		if (i >= 2 && i < 7)
			CHECK_I64(destination1[i], 100 + (i - 2) + 1);
		else
			CHECK_I64(destination1[i], 0);
	}

	/* Two dimensions: a 2 x 3 block of a 4 x 6 array, from row 2 column 1 to row 1 column 2 of a 5 x 7 array. */
	for (i = 0;
	     i < 4;
	     i++) {
		for (j = 0;
		     j < 6;
		     j++)
			source2[i][j] = i * 10 + j + 1;
	}
	memset(destination2, 0, sizeof(destination2));
	memset(expected2, 0, sizeof(expected2));
	for (i = 0;
	     i < 2;
	     i++) {
		for (j = 0;
		     j < 3;
		     j++)
			expected2[1 + i][2 + j] = source2[2 + i][1 + j];
	}
	volume[0] = 2;
	volume[1] = 3;
	dst_offsets[0] = 1;
	dst_offsets[1] = 2;
	src_offsets[0] = 2;
	src_offsets[1] = 1;
	dst_dimensions[0] = 5;
	dst_dimensions[1] = 7;
	src_dimensions[0] = 4;
	src_dimensions[1] = 6;
	error = omp_target_memcpy_rect(destination2, source2, sizeof(int), 2, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, omp_initial_device, 0);
	CHECK_I64(error, 0);
	CHECK_MEM(destination2, expected2, sizeof(expected2));

	/* Three dimensions: a 2 x 2 x 3 block of a 3 x 4 x 5 array into a 4 x 5 x 6 array. */
	for (i = 0;
	     i < 3;
	     i++) {
		for (j = 0;
		     j < 4;
		     j++) {
			for (k = 0;
			     k < 5;
			     k++)
				source3[i][j][k] = i * 100 + j * 10 + k + 1;
		}
	}
	memset(destination3, 0, sizeof(destination3));
	memset(expected3, 0, sizeof(expected3));
	for (i = 0;
	     i < 2;
	     i++) {
		for (j = 0;
		     j < 2;
		     j++) {
			for (k = 0;
			     k < 3;
			     k++)
				expected3[1 + i][2 + j][1 + k] = source3[1 + i][0 + j][2 + k];
		}
	}
	volume[0] = 2;
	volume[1] = 2;
	volume[2] = 3;
	dst_offsets[0] = 1;
	dst_offsets[1] = 2;
	dst_offsets[2] = 1;
	src_offsets[0] = 1;
	src_offsets[1] = 0;
	src_offsets[2] = 2;
	dst_dimensions[0] = 4;
	dst_dimensions[1] = 5;
	dst_dimensions[2] = 6;
	src_dimensions[0] = 3;
	src_dimensions[1] = 4;
	src_dimensions[2] = 5;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, 0);
	CHECK_MEM(destination3, expected3, sizeof(expected3));

	/* The asynchronous form does the same copy. */
	memset(destination3, 0, sizeof(destination3));
	error = omp_target_memcpy_rect_async(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0, 0, NULL);
	CHECK_I64(error, 0);
	CHECK_MEM(destination3, expected3, sizeof(expected3));

	/* The refusals leave the destination alone. */
	memset(destination3, 0, sizeof(destination3));
	memset(expected3, 0, sizeof(expected3));
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 0, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), -1, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 4, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 1, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, omp_invalid_device);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, NULL, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(NULL, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, NULL, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, NULL, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	CHECK_MEM(destination3, expected3, sizeof(expected3));

	/* A volume that leaves the source (offset 2 + 4 > 5) or the destination (offset 4 + 3 > 6) is refused. */
	volume[2] = 4;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	volume[2] = 3;
	dst_offsets[2] = 4;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);

	/* An offset past the end of a dimension is refused even for a volume with no element. */
	dst_offsets[2] = 7;
	volume[2] = 0;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);
	dst_offsets[2] = 1;
	CHECK_MEM(destination3, expected3, sizeof(expected3));

	/* An array too large for the address space is refused. */
	dst_dimensions[0] = SIZE_MAX / 2;
	dst_dimensions[1] = 4;
	dst_dimensions[2] = 4;
	volume[0] = 1;
	volume[1] = 1;
	volume[2] = 1;
	dst_offsets[0] = 0;
	dst_offsets[1] = 0;
	dst_offsets[2] = 0;
	src_offsets[0] = 0;
	src_offsets[1] = 0;
	src_offsets[2] = 0;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, -1);

	/* A volume of no element succeeds and copies nothing. */
	dst_dimensions[0] = 4;
	dst_dimensions[1] = 5;
	dst_dimensions[2] = 6;
	volume[1] = 0;
	error = omp_target_memcpy_rect(destination3, source3, sizeof(int), 3, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, 0, 0);
	CHECK_I64(error, 0);
	CHECK_MEM(destination3, expected3, sizeof(expected3));

	/* Both pointers NULL asks for the most dimensions supported, 3; a device that does not exist is refused. */
	error = omp_target_memcpy_rect(NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, 0, 0);
	CHECK_I64(error, 3);
	error = omp_target_memcpy_rect(NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, 0, omp_initial_device);
	CHECK_I64(error, 3);
	error = omp_target_memcpy_rect(NULL, NULL, 0, 0, NULL, NULL, NULL, NULL, NULL, 2, 0);
	CHECK_I64(error, -1);
}

/*
 * Case 3: the predefined allocators and the memory routines.
 */
static void
case_allocators(void)
{
	unsigned char *bytes;
	unsigned char *moved;
	omp_alloctrait_t traits[1];
	omp_allocator_handle_t made;
	void *memory;
	size_t alignment;
	size_t index;
	int handle;
	int round;
	int zero;

	/* Every predefined allocator allocates, fully writable, aligned for any object, and frees. */
	for (handle = (int)omp_default_mem_alloc;
	     handle <= (int)omp_thread_mem_alloc;
	     handle++) {
		bytes = omp_alloc(100, (omp_allocator_handle_t)handle);
		CHECK(bytes != NULL);
		if (bytes != NULL) {
			memset(bytes, 0x77, 100);
			CHECK_I64((uintptr_t)bytes % 16, 0);
		}
		omp_free(bytes, (omp_allocator_handle_t)handle);
	}

	/* Aligned allocation: every power of two up to 4096, with alloc and calloc. */
	for (alignment = 1;
	     alignment <= 4096;
	     alignment *= 2) {
		bytes = omp_aligned_alloc(alignment, 100, omp_default_mem_alloc);
		CHECK(bytes != NULL);
		if (bytes != NULL) {
			CHECK_I64((uintptr_t)bytes % alignment, 0);
			memset(bytes, 0x11, 100);
		}
		omp_free(bytes, omp_default_mem_alloc);
		bytes = omp_aligned_calloc(alignment, 5, 20, omp_large_cap_mem_alloc);
		CHECK(bytes != NULL);
		if (bytes != NULL) {
			CHECK_I64((uintptr_t)bytes % alignment, 0);
			zero = 1;
			for (index = 0;
			     index < 100;
			     index++) {
				if (bytes[index] != 0)
					zero = 0;
			}
			CHECK_I64(zero, 1);
		}
		omp_free(bytes, omp_large_cap_mem_alloc);
	}

	/* An alignment that is not a power of two fails, as do size 0 and a size nothing can meet. */
	CHECK(omp_aligned_alloc(3, 16, omp_default_mem_alloc) == NULL);
	CHECK(omp_aligned_alloc(0, 16, omp_default_mem_alloc) == NULL);
	CHECK(omp_aligned_alloc(24, 16, omp_default_mem_alloc) == NULL);
	CHECK(omp_alloc(0, omp_default_mem_alloc) == NULL);
	CHECK(omp_aligned_alloc(16, 0, omp_default_mem_alloc) == NULL);
	CHECK(omp_calloc(0, 8, omp_default_mem_alloc) == NULL);
	CHECK(omp_calloc(8, 0, omp_default_mem_alloc) == NULL);
	CHECK(omp_alloc(SIZE_MAX, omp_default_mem_alloc) == NULL);
	CHECK(omp_alloc(SIZE_MAX - 8, omp_large_cap_mem_alloc) == NULL);

	/* Memory dirtied and freed comes back cleared from calloc. */
	for (round = 0;
	     round < 20;
	     round++) {
		bytes = omp_alloc(256, omp_default_mem_alloc);
		CHECK(bytes != NULL);
		if (bytes != NULL)
			memset(bytes, 0xaa, 256);
		omp_free(bytes, omp_default_mem_alloc);
		bytes = omp_calloc(32, 8, omp_default_mem_alloc);
		CHECK(bytes != NULL);
		zero = 1;
		for (index = 0;
		     bytes != NULL && index < 256;
		     index++) {
			if (bytes[index] != 0)
				zero = 0;
		}
		CHECK_I64(zero, 1);
		omp_free(bytes, omp_default_mem_alloc);
	}

	/* A product that overflows fails like an allocation that cannot be met. */
	CHECK(omp_calloc(SIZE_MAX / 2 + 1, 2, omp_default_mem_alloc) == NULL);
	CHECK(omp_calloc(2, SIZE_MAX / 2 + 1, omp_large_cap_mem_alloc) == NULL);
	CHECK(omp_aligned_calloc(16, SIZE_MAX, SIZE_MAX, omp_default_mem_alloc) == NULL);

	/* realloc keeps the smaller of the two sizes, and the old memory when it fails. */
	bytes = omp_alloc(10, omp_default_mem_alloc);
	CHECK(bytes != NULL);
	for (index = 0;
	     bytes != NULL && index < 10;
	     index++)
		bytes[index] = (unsigned char)(index + 1);
	moved = omp_realloc(bytes, 100, omp_default_mem_alloc, omp_default_mem_alloc);
	CHECK(moved != NULL);
	for (index = 0;
	     moved != NULL && index < 10;
	     index++)
		CHECK_I64(moved[index], (int)index + 1);
	if (moved != NULL)
		memset(moved, 0x33, 100);
	for (index = 0;
	     moved != NULL && index < 10;
	     index++)
		moved[index] = (unsigned char)(index + 1);
	bytes = omp_realloc(moved, 4, omp_default_mem_alloc, omp_default_mem_alloc);
	CHECK(bytes != NULL);
	for (index = 0;
	     bytes != NULL && index < 4;
	     index++)
		CHECK_I64(bytes[index], (int)index + 1);
	moved = omp_realloc(bytes, SIZE_MAX / 2, omp_default_mem_alloc, omp_default_mem_alloc);
	CHECK(moved == NULL);
	for (index = 0;
	     bytes != NULL && index < 4;
	     index++)
		CHECK_I64(bytes[index], (int)index + 1);
	omp_free(bytes, omp_default_mem_alloc);

	/* realloc of NULL allocates, and of size 0 frees. */
	bytes = omp_realloc(NULL, 24, omp_default_mem_alloc, omp_null_allocator);
	CHECK(bytes != NULL);
	if (bytes != NULL)
		memset(bytes, 0x44, 24);
	CHECK(omp_realloc(bytes, 0, omp_default_mem_alloc, omp_default_mem_alloc) == NULL);
	CHECK(omp_realloc(NULL, 0, omp_default_mem_alloc, omp_default_mem_alloc) == NULL);

	/* Freeing NULL does nothing. */
	omp_free(NULL, omp_default_mem_alloc);
	omp_free(NULL, omp_null_allocator);

	/* An allocator that does not exist gives nothing. */
	CHECK(omp_alloc(16, (omp_allocator_handle_t)9) == NULL);
	CHECK(omp_alloc(16, (omp_allocator_handle_t)255) == NULL);
	CHECK(omp_alloc(16, (omp_allocator_handle_t)70000) == NULL);
	CHECK(omp_alloc(16, (omp_allocator_handle_t)-5) == NULL);

	/* omp_null_allocator stands for the default allocator of the task, which can be changed. */
	CHECK_I64(omp_get_default_allocator(), omp_default_mem_alloc);
	memory = omp_alloc(16, omp_null_allocator);
	CHECK(memory != NULL);
	omp_free(memory, omp_null_allocator);
	traits[0] = trait(omp_atk_alignment, 128);
	made = omp_init_allocator(omp_default_mem_space, 1, traits);
	CHECK(made >= 256);
	omp_set_default_allocator(made);
	CHECK_I64(omp_get_default_allocator(), made);
	memory = omp_alloc(16, omp_null_allocator);
	CHECK(memory != NULL);
	CHECK_I64((uintptr_t)memory % 128, 0);
	omp_free(memory, omp_null_allocator);
	memory = omp_calloc(2, 8, omp_null_allocator);
	CHECK(memory != NULL);
	CHECK_I64((uintptr_t)memory % 128, 0);
	omp_free(memory, made);
	omp_set_default_allocator(omp_default_mem_alloc);
	CHECK_I64(omp_get_default_allocator(), omp_default_mem_alloc);
	omp_destroy_allocator(made);
}

/*
 * Case 3: omp_init_allocator with accepted and refused traits.
 */
static void
case_allocator_traits(void)
{
	omp_alloctrait_t traits[3];
	omp_allocator_handle_t first;
	omp_allocator_handle_t second;
	omp_allocator_handle_t handle;
	void *memory;

	/* No traits in the default memory space always works, and every allocator is a new handle. */
	first = omp_init_allocator(omp_default_mem_space, 0, NULL);
	second = omp_init_allocator(omp_default_mem_space, 0, NULL);
	CHECK(first >= 256);
	CHECK(second >= 256);
	CHECK(first != second);
	memory = omp_alloc(40, first);
	CHECK(memory != NULL);
	if (memory != NULL)
		memset(memory, 1, 40);
	omp_free(memory, first);

	/* A destroyed allocator gives nothing and leaves the other one alone. */
	omp_destroy_allocator(first);
	CHECK(omp_alloc(40, first) == NULL);
	memory = omp_alloc(40, second);
	CHECK(memory != NULL);
	omp_free(memory, second);
	omp_destroy_allocator(first);

	/* Destroying the null allocator, a predefined one or a handle never made does nothing. */
	omp_destroy_allocator(omp_null_allocator);
	omp_destroy_allocator(omp_default_mem_alloc);
	omp_destroy_allocator((omp_allocator_handle_t)60000);
	omp_destroy_allocator((omp_allocator_handle_t)70000);
	memory = omp_alloc(8, omp_default_mem_alloc);
	CHECK(memory != NULL);
	omp_free(memory, omp_default_mem_alloc);

	/* Another memory space, a negative count, and a missing array are refused. */
	CHECK(omp_init_allocator(omp_large_cap_mem_space, 0, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator(omp_const_mem_space, 0, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator(omp_high_bw_mem_space, 0, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator(omp_low_lat_mem_space, 0, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator((omp_memspace_handle_t)9, 0, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator(omp_default_mem_space, -1, NULL) == omp_null_allocator);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, NULL) == omp_null_allocator);

	/* The alignment trait: a power of two works, anything else (and 0) is refused, the default is 1. */
	traits[0] = trait(omp_atk_alignment, 64);
	handle = omp_init_allocator(omp_default_mem_space, 1, traits);
	CHECK(handle >= 256);
	memory = omp_alloc(10, handle);
	CHECK(memory != NULL);
	CHECK_I64((uintptr_t)memory % 64, 0);
	omp_free(memory, handle);
	memory = omp_aligned_alloc(256, 10, handle);
	CHECK(memory != NULL);
	CHECK_I64((uintptr_t)memory % 256, 0);
	omp_free(memory, handle);
	traits[0] = trait(omp_atk_alignment, 3);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_alignment, 0);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_alignment, omp_atv_default);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);

	/* Traits that are accepted and change nothing. */
	traits[0] = trait(omp_atk_sync_hint, omp_atv_contended);
	traits[1] = trait(omp_atk_access, omp_atv_cgroup);
	traits[2] = trait(omp_atk_pool_size, 4096);
	handle = omp_init_allocator(omp_default_mem_space, 3, traits);
	CHECK(handle >= 256);
	memory = omp_alloc(10000, handle);
	CHECK(memory != NULL);
	omp_free(memory, handle);

	/* Pinned memory and a partition other than the environment's are refused, their defaults are not. */
	traits[0] = trait(omp_atk_pinned, omp_atv_true);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_pinned, omp_atv_false);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_pinned, omp_atv_default);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_partition, omp_atv_interleaved);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_partition, omp_atv_blocked);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_partition, omp_atv_nearest);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_partition, omp_atv_environment);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_partition, omp_atv_default);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);

	/* A fallback that does not exist, and a key that does not exist, are refused. */
	traits[0] = trait(omp_atk_fallback, 99);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait((omp_alloctrait_key_t)99, 1);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[0] = trait((omp_alloctrait_key_t)0, 1);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);

	/* The four fallbacks are accepted; allocator_fb needs an allocator that exists in fb_data. */
	traits[0] = trait(omp_atk_fallback, omp_atv_default_mem_fb);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_fallback, omp_atv_null_fb);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_fallback, omp_atv_abort_fb);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_fallback, omp_atv_default);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) >= 256);
	traits[0] = trait(omp_atk_fallback, omp_atv_allocator_fb);
	CHECK(omp_init_allocator(omp_default_mem_space, 1, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, omp_null_allocator);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, 9);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, 60000);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, (omp_uintptr_t)-2);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, omp_default_mem_alloc);
	handle = omp_init_allocator(omp_default_mem_space, 2, traits);
	CHECK(handle >= 256);

	/* A handle that does not fit in an int is refused as fb_data; the largest one that fits is kept. */
	traits[0] = trait(omp_atk_fallback, omp_atv_null_fb);
	traits[1] = trait(omp_atk_fb_data, (omp_uintptr_t)INT_MAX);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) >= 256);
	traits[1] = trait(omp_atk_fb_data, (omp_uintptr_t)INT_MAX + 1);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[0] = trait(omp_atk_fallback, omp_atv_allocator_fb);

	/* An allocator that falls back to a destroyed allocator is refused at its making. */
	traits[1] = trait(omp_atk_fb_data, first);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) == omp_null_allocator);
	traits[1] = trait(omp_atk_fb_data, second);
	CHECK(omp_init_allocator(omp_default_mem_space, 2, traits) >= 256);
}

/*
 * Case 3: allocation failures and the fallbacks.
 */
static void
case_allocator_fallbacks(void)
{
	omp_alloctrait_t traits[3];
	omp_allocator_handle_t null_fb;
	omp_allocator_handle_t default_fb;
	omp_allocator_handle_t no_fb;
	omp_allocator_handle_t chained;
	omp_allocator_handle_t abort_fb;
	omp_allocator_handle_t target;
	omp_allocator_handle_t to_default;
	void *memory;

	/* An allocator that cannot allocate, with the null fallback: NULL. */
	traits[0] = trait(omp_atk_alignment, ALIGNMENT_HUGE);
	traits[1] = trait(omp_atk_fallback, omp_atv_null_fb);
	null_fb = omp_init_allocator(omp_default_mem_space, 2, traits);
	CHECK(null_fb >= 256);
	CHECK(omp_alloc(16, null_fb) == NULL);
	CHECK(omp_calloc(2, 8, null_fb) == NULL);

	/* The same with the default memory fallback: the default space's allocation succeeds. */
	traits[1] = trait(omp_atk_fallback, omp_atv_default_mem_fb);
	default_fb = omp_init_allocator(omp_default_mem_space, 2, traits);
	CHECK(default_fb >= 256);
	memory = omp_alloc(16, default_fb);
	CHECK(memory != NULL);
	omp_free(memory, default_fb);
	memory = omp_calloc(4, 8, default_fb);
	CHECK(memory != NULL);
	if (memory != NULL)
		CHECK_I64(((unsigned char *)memory)[31], 0);
	omp_free(memory, default_fb);

	/* No fallback trait is the default memory fallback. */
	traits[1] = trait(omp_atk_pool_size, 100);
	no_fb = omp_init_allocator(omp_default_mem_space, 2, traits);
	CHECK(no_fb >= 256);
	memory = omp_alloc(16, no_fb);
	CHECK(memory != NULL);
	omp_free(memory, no_fb);

	/* The fallback to another allocator: the one that can allocate gives the memory, aligned as it is. */
	traits[0] = trait(omp_atk_alignment, 64);
	target = omp_init_allocator(omp_default_mem_space, 1, traits);
	CHECK(target >= 256);
	traits[0] = trait(omp_atk_alignment, ALIGNMENT_HUGE);
	traits[1] = trait(omp_atk_fallback, omp_atv_allocator_fb);
	traits[2] = trait(omp_atk_fb_data, target);
	chained = omp_init_allocator(omp_default_mem_space, 3, traits);
	CHECK(chained >= 256);
	memory = omp_alloc(16, chained);
	CHECK(memory != NULL);
	CHECK_I64((uintptr_t)memory % 64, 0);
	omp_free(memory, chained);

	/* A fallback to a predefined allocator. */
	traits[2] = trait(omp_atk_fb_data, omp_default_mem_alloc);
	to_default = omp_init_allocator(omp_default_mem_space, 3, traits);
	CHECK(to_default >= 256);
	memory = omp_alloc(16, to_default);
	CHECK(memory != NULL);
	omp_free(memory, to_default);

	/* A chain whose last allocator cannot allocate gives NULL. */
	traits[2] = trait(omp_atk_fb_data, null_fb);
	chained = omp_init_allocator(omp_default_mem_space, 3, traits);
	CHECK(chained >= 256);
	CHECK(omp_alloc(16, chained) == NULL);

	/* A chain to an allocator that is destroyed later gives NULL. */
	traits[2] = trait(omp_atk_fb_data, target);
	chained = omp_init_allocator(omp_default_mem_space, 3, traits);
	CHECK(chained >= 256);
	omp_destroy_allocator(target);
	CHECK(omp_alloc(16, chained) == NULL);

	/* The predefined allocators: the default one has no fallback, the others try the default space once. */
	CHECK(omp_aligned_alloc(ALIGNMENT_HUGE, 16, omp_default_mem_alloc) == NULL);
	CHECK(omp_aligned_alloc(ALIGNMENT_HUGE, 16, omp_large_cap_mem_alloc) == NULL);
	CHECK(omp_aligned_alloc(3, 16, omp_high_bw_mem_alloc) == NULL);

	/* An allocator with the abort fallback does not abort when its allocation succeeds. */
	traits[0] = trait(omp_atk_fallback, omp_atv_abort_fb);
	abort_fb = omp_init_allocator(omp_default_mem_space, 1, traits);
	CHECK(abort_fb >= 256);
	memory = omp_alloc(64, abort_fb);
	CHECK(memory != NULL);
	omp_free(memory, abort_fb);
	CHECK(omp_alloc(0, abort_fb) == NULL);
}

/*
 * Case 3: the abort fallback ends the process with one line.
 */
static void
case_allocator_abort(void)
{
	char output[OUTPUT_SIZE];
	char *const environment[] = { NULL };
	const char *line;
	int status;
	int error;
	int aborted;

	/* Runs the child whose allocator aborts. */
	status = 0;
	error = run_mode("abort", environment, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	if (error != 0)
		return;

	/* It was stopped by SIGABRT and wrote one line that says why. */
	aborted = 0;
	if (WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT)
		aborted = 1;
	CHECK_I64(aborted, 1);
	line = strstr(output, "libzomp: ");
	CHECK(line != NULL);
	if (line != NULL) {
		CHECK(strncmp(line, "libzomp: cannot allocate 16 bytes from allocator ", 49) == 0);
		CHECK(strchr(line, '\n') == strrchr(line, '\n'));
		CHECK(strstr(line + 1, "libzomp: ") == NULL);
	}
}

/*
 * Case 3b: the table of allocators fills up in a child process.
 */
static void
case_allocator_exhaustion(void)
{
	char *const environment[] = { NULL };

	/* Runs the child that makes every allocator the table holds. */
	expect_child_ok("exhaust", "exhaust", environment);
}

/*
 * One of the threads that make and destroy allocators.
 */
static void *
allocator_thread_main(
	void *argument)
{
	omp_allocator_handle_t handle;
	void *memory;
	int thread;
	int round;

	/* Makes the allocators one after another; every second one is destroyed at once. */
	thread = (int)(intptr_t)argument;
	for (round = 0;
	     round < ALLOCATOR_ROUNDS;
	     round++) {
		handle = omp_init_allocator(omp_default_mem_space, 0, NULL);
		if (handle < 256)
			atomic_fetch_add(&allocator_state.failures, 1);
		allocator_state.handles[thread][round] = handle;
		atomic_store_explicit(&allocator_state.published[thread], round + 1, memory_order_release);

		/* The allocator works before it is destroyed. */
		memory = omp_alloc(24, handle);
		if (memory == NULL)
			atomic_fetch_add(&allocator_state.failures, 1);
		omp_free(memory, handle);
		if (round % 2 == 0)
			omp_destroy_allocator(handle);
	}

	/* Tells the forking thread this one is done. */
	atomic_fetch_add(&allocator_state.finished, 1);

	/* Ends the thread. */
	return NULL;
}

/*
 * Case 3: four threads make and destroy allocators while another forks.
 */
static void
case_allocator_race(void)
{
	pthread_t threads[ALLOCATOR_THREADS];
	pid_t child;
	pid_t waited;
	void *memory;
	int status;
	int forks;
	int thread;
	int round;
	int published;
	int ended_well;
	int error;

	/* Starts the threads that make allocators. */
	atomic_store(&allocator_state.finished, 0);
	atomic_store(&allocator_state.failures, 0);
	for (thread = 0;
	     thread < ALLOCATOR_THREADS;
	     thread++) {
		error = pthread_create(&threads[thread], NULL, allocator_thread_main, (void *)(intptr_t)thread);
		CHECK_I64(error, 0);
	}

	/* Forks over and over meanwhile; the child allocates from every allocator made before that is never destroyed. */
	forks = 0;
	do {
		child = fork();
		if (child == 0) {
			check_child_no_core();
			if (FORK_CHILD_ALLOCATES == 0)
				_exit(0);
			for (thread = 0;
			     thread < ALLOCATOR_THREADS;
			     thread++) {
				published = atomic_load_explicit(&allocator_state.published[thread], memory_order_acquire);
				for (round = 1;
				     round < published;
				     round += 2) {
					memory = omp_alloc(16, allocator_state.handles[thread][round]);
					if (memory == NULL)
						_exit(1);
					omp_free(memory, allocator_state.handles[thread][round]);
				}
			}
			_exit(0);
		}
		CHECK(child > 0);
		if (child < 0)
			break;
		forks++;
		status = 0;
		waited = waitpid(child, &status, 0);
		CHECK(waited == child);
		ended_well = 0;
		if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
			ended_well = 1;
		CHECK_I64(ended_well, 1);
	} while (atomic_load(&allocator_state.finished) < ALLOCATOR_THREADS && forks < ALLOCATOR_FORKS_MAX);

	/* Waits for the threads. */
	for (thread = 0;
	     thread < ALLOCATOR_THREADS;
	     thread++)
		pthread_join(threads[thread], NULL);
	CHECK_I64(atomic_load(&allocator_state.failures), 0);
	CHECK(forks >= 1);

	/* Every allocator kept works and every one destroyed does not; all handles are different. */
	for (thread = 0;
	     thread < ALLOCATOR_THREADS;
	     thread++) {
		for (round = 0;
		     round < ALLOCATOR_ROUNDS;
		     round++) {
			memory = omp_alloc(16, allocator_state.handles[thread][round]);
			if (round % 2 == 0) {
				CHECK(memory == NULL);
			} else {
				CHECK(memory != NULL);
			}
			omp_free(memory, allocator_state.handles[thread][round]);
		}
	}
	CHECK(allocator_state.handles[0][1] != allocator_state.handles[1][1]);
	CHECK(allocator_state.handles[0][1] != allocator_state.handles[0][3]);
}

/*
 * The thread that sets the device ICVs over and over.
 */
static void *
icv_writer_main(
	void *argument)
{
	int index;

	UNUSED_PARAMETER(argument);

	/* Sets the affinity format to one of three strings, and the two counts, many times. */
	for (index = 0;
	     index < ICV_WRITES;
	     index++) {
		omp_set_affinity_format(icv_state.formats[index % 3 + 1]);
		omp_set_num_teams(1 + index % 7);
		omp_set_teams_thread_limit(10 + index % 7);
	}

	/* Tells the readers it is done. */
	atomic_store(&icv_state.done, 1);

	/* Ends the thread. */
	return NULL;
}

/*
 * One of the threads that read the device ICVs meanwhile.
 */
static void *
icv_reader_main(
	void *argument)
{
	char buffer[ICV_FORMAT_MAX];
	size_t length;
	int teams;
	int limit;
	int finished;
	int whole;
	int index;

	UNUSED_PARAMETER(argument);

	/* Reads until the writer is done, and once more after. */
	do {
		finished = atomic_load(&icv_state.done);

		/* The string read is one of those set, whole, with the length the routine reported. */
		length = omp_get_affinity_format(buffer, sizeof(buffer));
		whole = 0;
		for (index = 0;
		     index < 4;
		     index++) {
			if (length == icv_state.lengths[index] && strcmp(buffer, icv_state.formats[index]) == 0)
				whole = 1;
		}
		if (whole == 0)
			atomic_fetch_add(&icv_state.failures, 1);

		/* The numbers read are the first value or one of those set. */
		teams = omp_get_max_teams();
		if (teams != icv_state.initial_teams && (teams < 1 || teams > 7))
			atomic_fetch_add(&icv_state.failures, 1);
		limit = omp_get_teams_thread_limit();
		if (limit != icv_state.initial_limit && (limit < 10 || limit > 16))
			atomic_fetch_add(&icv_state.failures, 1);

		atomic_fetch_add(&icv_state.reads, 1);
	} while (finished == 0);

	/* Ends the thread. */
	return NULL;
}

/*
 * Case 4: the device ICVs set by one thread while others read them.
 */
static void
case_icv_race(void)
{
	pthread_t writer;
	pthread_t readers[ICV_READERS];
	char buffer[ICV_FORMAT_MAX];
	int index;
	int error;

	/* Makes the three strings the writer sets, and keeps the one in force now as the fourth. */
	format_short[0] = 'A';
	format_short[1] = '\0';
	memset(format_medium, 'B', sizeof(format_medium) - 1);
	format_medium[sizeof(format_medium) - 1] = '\0';
	memset(format_long, 'C', sizeof(format_long) - 1);
	format_long[sizeof(format_long) - 1] = '\0';
	omp_get_affinity_format(format_initial, sizeof(format_initial));
	icv_state.formats[0] = format_initial;
	icv_state.formats[1] = format_short;
	icv_state.formats[2] = format_medium;
	icv_state.formats[3] = format_long;
	for (index = 0;
	     index < 4;
	     index++)
		icv_state.lengths[index] = strlen(icv_state.formats[index]);
	icv_state.initial_teams = omp_get_max_teams();
	icv_state.initial_limit = omp_get_teams_thread_limit();

	/* Starts the readers, then the writer. */
	atomic_store(&icv_state.done, 0);
	atomic_store(&icv_state.failures, 0);
	atomic_store(&icv_state.reads, 0);
	for (index = 0;
	     index < ICV_READERS;
	     index++) {
		error = pthread_create(&readers[index], NULL, icv_reader_main, NULL);
		CHECK_I64(error, 0);
	}
	error = pthread_create(&writer, NULL, icv_writer_main, NULL);
	CHECK_I64(error, 0);

	/* Waits for all of them. */
	pthread_join(writer, NULL);
	for (index = 0;
	     index < ICV_READERS;
	     index++)
		pthread_join(readers[index], NULL);
	CHECK_I64(atomic_load(&icv_state.failures), 0);
	CHECK(atomic_load(&icv_state.reads) >= ICV_READERS);

	/* What the writer set last is what every thread reads after. */
	omp_get_affinity_format(buffer, sizeof(buffer));
	CHECK_STR(buffer, icv_state.formats[(ICV_WRITES - 1) % 3 + 1]);
	CHECK_I64(omp_get_max_teams(), 1 + (ICV_WRITES - 1) % 7);
	CHECK_I64(omp_get_teams_thread_limit(), 10 + (ICV_WRITES - 1) % 7);
}

/*
 * Case 5: interoperability, events, tool control, pause, places, teams and
 * tasking routines.
 */
static void
case_misc(void)
{
	static const char *const names[] = {
		"fr_id", "fr_name", "vendor", "vendor_name", "device_num",
		"platform", "device", "device_context", "targetsync"
	};
	static const omp_interop_rc_t codes[] = {
		omp_irc_no_value, omp_irc_success, omp_irc_empty,
		omp_irc_out_of_range, omp_irc_type_int, omp_irc_type_ptr,
		omp_irc_type_str, omp_irc_other
	};
	int ids[3];
	int property;
	int code;
	int index;
	int other;
	const char *text;
	const char *other_text;
	double first;
	double second;

	/* The foreign runtime and property numbers. */
	CHECK_I64(omp_ifr_last, 7);
	CHECK_I64(omp_ifr_cuda, 1);
	CHECK_I64(omp_ifr_level_zero, 6);
	CHECK_I64(omp_ipr_first, -9);
	CHECK_I64(omp_irc_empty, -1);

	/* The only interoperability object has no property of its own, and every getter says it is empty. */
	CHECK_I64(omp_get_num_interop_properties(omp_interop_none), 0);
	code = 99;
	CHECK_I64(omp_get_interop_int(omp_interop_none, omp_ipr_fr_id, &code), 0);
	CHECK_I64(code, omp_irc_empty);
	code = 99;
	CHECK(omp_get_interop_ptr(omp_interop_none, omp_ipr_device, &code) == NULL);
	CHECK_I64(code, omp_irc_empty);
	code = 99;
	CHECK(omp_get_interop_str(omp_interop_none, omp_ipr_fr_name, &code) == NULL);
	CHECK_I64(code, omp_irc_empty);
	CHECK_I64(omp_get_interop_int(omp_interop_none, omp_ipr_fr_id, NULL), 0);
	CHECK(omp_get_interop_ptr(omp_interop_none, omp_ipr_device, NULL) == NULL);
	CHECK(omp_get_interop_str(omp_interop_none, omp_ipr_fr_name, NULL) == NULL);

	/* The names of the nine properties of the specification; nothing for any other number. */
	for (index = 0;
	     index < 9;
	     index++) {
		property = -1 - index;
		text = omp_get_interop_name(omp_interop_none, (omp_interop_property_t)property);
		CHECK_STR(text, names[index]);
		CHECK(omp_get_interop_type_desc(omp_interop_none, (omp_interop_property_t)property) == NULL);
	}
	CHECK(omp_get_interop_name(omp_interop_none, (omp_interop_property_t)0) == NULL);
	CHECK(omp_get_interop_name(omp_interop_none, (omp_interop_property_t)1) == NULL);
	CHECK(omp_get_interop_name(omp_interop_none, (omp_interop_property_t)-10) == NULL);

	/* The descriptions of the return codes: one for each, all different, none for another value. */
	for (index = 0;
	     index < 8;
	     index++) {
		text = omp_get_interop_rc_desc(omp_interop_none, codes[index]);
		CHECK(text != NULL);
		if (text == NULL)
			continue;
		CHECK(text[0] != '\0');
		for (other = 0;
		     other < index;
		     other++) {
			other_text = omp_get_interop_rc_desc(omp_interop_none, codes[other]);
			CHECK(other_text != NULL && strcmp(text, other_text) != 0);
		}
	}
	CHECK(omp_get_interop_rc_desc(omp_interop_none, (omp_interop_rc_t)99) == NULL);
	CHECK(omp_get_interop_rc_desc(omp_interop_none, (omp_interop_rc_t)2) == NULL);

	/* No event can be fulfilled, and no tool is active. */
	omp_fulfill_event((omp_event_handle_t)0);
	CHECK_I64(omp_control_tool(omp_control_tool_start, 0, NULL), omp_control_tool_notool);
	CHECK_I64(omp_control_tool(omp_control_tool_pause, 1, NULL), omp_control_tool_notool);
	CHECK_I64(omp_control_tool(omp_control_tool_flush, 0, NULL), omp_control_tool_notool);
	CHECK_I64(omp_control_tool(omp_control_tool_end, 0, NULL), omp_control_tool_notool);
	CHECK_I64(omp_control_tool(77, 0, NULL), omp_control_tool_notool);

	/* Pausing succeeds on the host and for all devices, and fails for another device. */
	CHECK_I64(omp_pause_resource(omp_pause_soft, 0), 0);
	CHECK_I64(omp_pause_resource(omp_pause_hard, omp_initial_device), 0);
	CHECK_I64(omp_pause_resource(omp_pause_hard, 1), -1);
	CHECK_I64(omp_pause_resource(omp_pause_soft, omp_invalid_device), -1);
	CHECK_I64(omp_pause_resource_all(omp_pause_soft), 0);
	CHECK_I64(omp_pause_resource_all(omp_pause_hard), 0);

	/* There is no thread affinity: no place, no partition, nothing written. */
	ids[0] = 1234;
	ids[1] = 1234;
	ids[2] = 1234;
	CHECK_I64(omp_get_proc_bind(), omp_proc_bind_false);
	CHECK_I64(omp_get_num_places(), 0);
	CHECK_I64(omp_get_place_num_procs(0), 0);
	CHECK_I64(omp_get_place_num_procs(5), 0);
	omp_get_place_proc_ids(0, ids);
	omp_get_partition_place_nums(ids);
	CHECK_I64(ids[0], 1234);
	CHECK_I64(ids[1], 1234);
	CHECK_I64(omp_get_place_num(), -1);
	CHECK_I64(omp_get_partition_num_places(), 0);

	/* There is no teams construct and no tasking yet. */
	CHECK_I64(omp_get_num_teams(), 1);
	CHECK_I64(omp_get_team_num(), 0);
	CHECK_I64(omp_in_explicit_task(), 0);
	CHECK_I64(omp_in_final(), 0);
	CHECK_I64(omp_get_max_task_priority(), zomp_global.max_task_priority);
	CHECK_I64(omp_get_cancellation(), 0);

	/* The clock does not go back and has a resolution. */
	first = omp_get_wtime();
	second = omp_get_wtime();
	CHECK(second >= first);
	CHECK(omp_get_wtick() > 0.0);
}

/*
 * Case 6: the display of the environment and of the affinity.
 */
static void
case_display(void)
{
	char output[OUTPUT_SIZE];
	char first[OUTPUT_SIZE];
	char *const environment[] = { (char *)"OMP_NUM_THREADS=3", (char *)"OMP_AFFINITY_FORMAT=%n!", NULL };
	char *const clean[] = { NULL };
	const char *second;
	const char *cursor;
	size_t count;
	size_t first_length;
	int status;
	int error;
	int ended_well;

	/* Runs the child that sets other values and shows the environment twice. */
	status = 0;
	error = run_mode("display", environment, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	if (error != 0)
		return;
	ended_well = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		ended_well = 1;
	CHECK_I64(ended_well, 1);

	/* Two displays, each from BEGIN to END, with the version of the specification. */
	count = 0;
	cursor = strstr(output, "OPENMP DISPLAY ENVIRONMENT BEGIN\n");
	while (cursor != NULL) {
		count++;
		cursor = strstr(cursor + 1, "OPENMP DISPLAY ENVIRONMENT BEGIN\n");
	}
	CHECK_U64(count, 2);
	count = 0;
	cursor = strstr(output, "OPENMP DISPLAY ENVIRONMENT END\n");
	while (cursor != NULL) {
		count++;
		cursor = strstr(cursor + 1, "OPENMP DISPLAY ENVIRONMENT END\n");
	}
	CHECK_U64(count, 2);
	CHECK(strstr(output, "  _OPENMP = '200505'\n") != NULL);

	/* They show the initial values, not those the routines set since. */
	CHECK(strstr(output, "  [host] OMP_NUM_THREADS = '3'\n") != NULL);
	CHECK(strstr(output, "  [host] OMP_NUM_THREADS = '7'\n") == NULL);
	CHECK(strstr(output, "  [host] OMP_AFFINITY_FORMAT = '%n!'\n") != NULL);
	CHECK(strstr(output, "new%L") == NULL);
	CHECK(strstr(output, "  [host] OMP_NESTED = 'false'\n") != NULL);
	CHECK(strstr(output, "  [host] OMP_NESTED = 'true'\n") == NULL);

	/* Only the second display, which asked for more, has the implementation's own values. */
	second = strstr(output, "OPENMP DISPLAY ENVIRONMENT END\n");
	if (second != NULL)
		second = strstr(second, "OPENMP DISPLAY ENVIRONMENT BEGIN\n");
	CHECK(second != NULL);
	first_length = 0;
	if (second != NULL)
		first_length = (size_t)(second - output);
	CHECK(first_length > 0);
	if (first_length > 0 && first_length < sizeof(first)) {
		memcpy(first, output, first_length);
		first[first_length] = '\0';
		CHECK(strstr(first, "ZOMP_") == NULL);
	}
	if (second != NULL) {
		CHECK(strstr(second, "  [host] ZOMP_NUM_PROCS = '") != NULL);
		CHECK(strstr(second, "  [host] ZOMP_LEVELS_SUPPORTED = '") != NULL);
		CHECK(strstr(second, "  [host] ZOMP_SPIN_LIMIT = '") != NULL);
	}

	/* The affinity lines: the format in force, an explicit format, and an empty one. */
	status = 0;
	error = run_mode("affinity", clean, output, sizeof(output), &status);
	CHECK_I64(error, 0);
	if (error != 0)
		return;
	ended_well = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		ended_well = 1;
	CHECK_I64(ended_well, 1);
	CHECK_STR(output, "x0x\n0-1\nx0x\n");
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the ICVs and the environment variables (zomp_icv.h),
 * and of the timing routines of <omp.h>.
 *
 * Cases, each with its expected values derived from the specification or
 * by hand ([OMP52] 21 for the syntax of each variable, 2.4 for the
 * inheritance, 18.10 for the timing routines):
 *  1. zomp_icv_load with a table lookup: the defaults with nothing set.
 *  2. Each variable of [OMP52] 21 with good values (keywords in any case,
 *    blanks around).
 *  3. Every malformed form of the table: the default stays, the return
 *    value counts it, one line goes to the standard error.
 *  3b. The order that decides max_active_levels: OMP_MAX_ACTIVE_LEVELS,
 *    then OMP_NESTED, then a list in OMP_NUM_THREADS or OMP_PROC_BIND,
 *    then 1 (a malformed one counts as unset).
 *  4. zomp_icv_child: level and active_level by team size, the nthreads
 *    list rule (two or more elements drop the first, one element is kept).
 *  5. zomp_icv_display: the whole text, by hand.
 *  5b. zomp_icv_init: the device ICVs, and that a second call does nothing.
 *  5c. zomp_icv_init in a process started with OMP_DISPLAY_ENV (and a
 *    malformed variable) in its environment: what it writes to the
 *    standard error.
 *  6. omp_get_wtime increases; omp_get_wtick is above 0.
 *  7. Values of any length; random strings in every variable: no crash, no
 *    hang, the ICVs stay in range, a malformed variable leaves the default.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The most variables one table holds.
 */
#define TABLE_MAX 16

/*
 * A set of environment variables a test gives zomp_icv_load.
 *
 * names[i] is set to values[i] for i below count; every other variable is
 * unset.
 */
struct table {
	const char *names[TABLE_MAX];
	const char *values[TABLE_MAX];
	int count;
};

/*
 * The descriptor that holds the real standard error while a capture runs.
 */
static int saved_stderr;

/*
 * The pipe that receives what the runtime writes to the standard error
 * while a capture runs: the read end and the write end.
 */
static int capture_pipe[2];

/*
 * What the last load wrote to the standard error.
 */
static char last_stderr[4096];

/*
 * Every variable the runtime reads, for the random-string case.
 */
static const char *const variable_names[] = {
	"OMP_DYNAMIC",
	"OMP_NUM_THREADS",
	"OMP_THREAD_LIMIT",
	"OMP_MAX_ACTIVE_LEVELS",
	"OMP_NESTED",
	"OMP_PLACES",
	"OMP_PROC_BIND",
	"OMP_SCHEDULE",
	"OMP_STACKSIZE",
	"OMP_WAIT_POLICY",
	"OMP_DISPLAY_AFFINITY",
	"OMP_AFFINITY_FORMAT",
	"OMP_CANCELLATION",
	"OMP_DEFAULT_DEVICE",
	"OMP_TARGET_OFFLOAD",
	"OMP_MAX_TASK_PRIORITY",
	"OMP_ALLOCATOR",
	"OMP_NUM_TEAMS",
	"OMP_TEAMS_THREAD_LIMIT",
	"OMP_DISPLAY_ENV"
};

/*
 * The characters the random strings are made of: digits, the punctuation
 * of the grammars, blanks and the letters of the keywords.
 */
static const char random_alphabet[] = "0123456789,:{}!()+- \tabcdefghijklmnopqrstuvwxyz_ABGKMT";

/*
 * The program's own path, which the test starts again to give it an
 * environment (case 5c).
 */
static const char *program_path;

/*
 * The state of the pseudo-random generator (xorshift32, fixed seed).
 */
static uint32_t random_state = 2463534242u;

/* Gives the next pseudo-random number. */
static uint32_t random_next(void);

/* Looks a name up in a table. */
static const char *table_lookup(const char *name, void *arg);

/* Empties a table. */
static void table_clear(struct table *table);

/* Sets one variable of a table. */
static void table_set(struct table *table, const char *name, const char *value);

/* Starts routing the standard error into a pipe. */
static void capture_begin(void);

/* Stops the capture and keeps what was written in last_stderr. */
static void capture_end(void);

/* Loads a table with the standard error captured. */
static int load_table(struct zomp_global_icv *global, struct table *table, int32_t num_procs, int32_t levels_supported);

/* Loads one variable. */
static int load_one(struct zomp_global_icv *global, const char *name, const char *value, int32_t levels_supported);

/* Tells whether two loads gave the same ICVs. */
static int same_icvs(const struct zomp_global_icv *left, const struct zomp_global_icv *right);

/* Checks that a variable's good value loads without a warning. */
static void good_load(struct zomp_global_icv *global, const char *name, const char *value, int32_t levels_supported);

/* Checks a malformed value: default kept, one warning line, one error counted. */
static void expect_malformed(const char *name, const char *value);

/* Checks the defaults of a load. */
static void check_defaults(const struct zomp_global_icv *global, int32_t num_procs, int32_t levels_supported);

/* Checks that the ICVs of a load are in their ranges. */
static void check_ranges(const struct zomp_global_icv *global, const char *name);

/* Writes a display into memory and returns it (the caller frees it), or NULL. */
static char *display_to_string(const struct zomp_global_icv *global, const struct zomp_task_icv *task, int verbose);

/* Case 1: the defaults. */
static void test_defaults(void);

/* Case 2: good values. */
static void test_good_values(void);

/* Case 3: malformed values. */
static void test_malformed_values(void);

/* Case 3b: how max_active_levels is decided. */
static void test_levels_order(void);

/* Case 4: the ICVs a new team's implicit task gets. */
static void test_child(void);

/* Case 5: the environment display. */
static void test_display(void);

/* Case 5b: zomp_icv_init and the device ICVs. */
static void test_init(void);

/* Starts this program again as the init child with an environment; keeps its standard error. */
static int run_init_child(char *const environment[], char *output, size_t size);

/* Case 5c: zomp_icv_init's display and warnings in a fresh process. */
static void test_init_environment(void);

/* Case 6: omp_get_wtime and omp_get_wtick. */
static void test_timing(void);

/* Case 7: values of any length and random strings. */
static void test_random(void);

/*
 * Runs the cases and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/*
	 * Runs as the child of case 5c: the library's constructor has already
	 * read the environment it was given (with 1 level); the call here
	 * with another value must change and show nothing more.
	 */
	if (argc >= 2 && strcmp(argv[1], "init-child") == 0) {
		zomp_icv_init(3);
		return 0;
	}

	/* Remembers the path to start this program again. */
	program_path = argv[0];

	/* Stops the program if a case hangs. */
	check_watchdog(60);

	/* Runs each case. */
	test_defaults();
	test_good_values();
	test_malformed_values();
	test_levels_order();
	test_child();
	test_display();
	test_init();
	test_init_environment();
	test_timing();
	test_random();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_icv");
	return status;
}

/*
 * Gives the next pseudo-random number.
 */
static uint32_t
random_next(void)
{
	/* Advances the xorshift32 generator. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;

	/* Reports the new state. */
	return random_state;
}

/*
 * Looks a name up in a table.
 */
static const char *
table_lookup(
	const char *name,
	void *arg)
{
	const struct table *table;
	int index;

	table = arg;

	/* Finds the variable among the ones that are set. */
	for (index = 0;
	     index < table->count;
	     index++) {
		if (strcmp(table->names[index], name) == 0)
			return table->values[index];
	}

	/* Reports a variable that is not set. */
	return NULL;
}

/*
 * Empties a table.
 */
static void
table_clear(
	struct table *table)
{
	/* Leaves no variable set. */
	table->count = 0;
}

/*
 * Sets one variable of a table.
 */
static void
table_set(
	struct table *table,
	const char *name,
	const char *value)
{
	/* Adds the variable at the end. */
	table->names[table->count] = name;
	table->values[table->count] = value;
	table->count++;
}

/*
 * Starts routing the standard error into a pipe.
 */
static void
capture_begin(void)
{
	int flags;

	/* Makes the pipe, and lets the read end return at once when it is empty. */
	fflush(stderr);
	if (pipe(capture_pipe) != 0)
		abort();
	flags = fcntl(capture_pipe[0], F_GETFL);
	fcntl(capture_pipe[0], F_SETFL, flags | O_NONBLOCK);

	/* Points descriptor 2 at the pipe. */
	saved_stderr = dup(2);
	dup2(capture_pipe[1], 2);
}

/*
 * Stops the capture and keeps what was written in last_stderr.
 */
static void
capture_end(void)
{
	ssize_t count;

	/* Puts the real standard error back. */
	fflush(stderr);
	dup2(saved_stderr, 2);
	close(saved_stderr);
	close(capture_pipe[1]);

	/* Reads what the runtime wrote. */
	count = read(capture_pipe[0], last_stderr, sizeof(last_stderr) - 1);
	if (count < 0)
		count = 0;
	last_stderr[count] = '\0';
	close(capture_pipe[0]);
}

/*
 * Loads a table with the standard error captured.
 */
static int
load_table(
	struct zomp_global_icv *global,
	struct table *table,
	int32_t num_procs,
	int32_t levels_supported)
{
	int errors;

	/* Runs the load and keeps its warnings. */
	capture_begin();
	errors = zomp_icv_load(global, table_lookup, table, num_procs, levels_supported);
	capture_end();

	/* Reports how many variables were malformed. */
	return errors;
}

/*
 * Loads one variable, with four processors.
 */
static int
load_one(
	struct zomp_global_icv *global,
	const char *name,
	const char *value,
	int32_t levels_supported)
{
	struct table table;
	int errors;

	/* Makes a table of the one variable and loads it. */
	table_clear(&table);
	table_set(&table, name, value);
	errors = load_table(global, &table, 4, levels_supported);

	/* Reports how many variables were malformed. */
	return errors;
}

/*
 * Tells whether two loads gave the same ICVs.
 */
static int
same_icvs(
	const struct zomp_global_icv *left,
	const struct zomp_global_icv *right)
{
	uint32_t index;

	/* Compares the fields of global scope. */
	if (left->stacksize != right->stacksize)
		return 0;
	if (left->wait_policy != right->wait_policy)
		return 0;
	if (left->spin_limit != right->spin_limit)
		return 0;
	if (left->display_env != right->display_env)
		return 0;
	if (left->display_affinity != right->display_affinity)
		return 0;
	if (strcmp(left->affinity_format, right->affinity_format) != 0)
		return 0;
	if (left->num_procs != right->num_procs)
		return 0;
	if (left->levels_supported != right->levels_supported)
		return 0;
	if (left->max_task_priority != right->max_task_priority)
		return 0;
	if (left->nteams != right->nteams)
		return 0;
	if (left->teams_thread_limit != right->teams_thread_limit)
		return 0;

	/* Compares the fields of the initial task. */
	if (left->initial.nthreads_count != right->initial.nthreads_count)
		return 0;
	for (index = 0;
	     index < left->initial.nthreads_count;
	     index++) {
		if (left->initial.nthreads[index] != right->initial.nthreads[index])
			return 0;
	}
	if (left->initial.run_sched != right->initial.run_sched)
		return 0;
	if (left->initial.run_chunk != right->initial.run_chunk)
		return 0;
	if (left->initial.dyn != right->initial.dyn)
		return 0;
	if (left->initial.level != right->initial.level)
		return 0;
	if (left->initial.active_level != right->initial.active_level)
		return 0;
	if (left->initial.max_active_levels != right->initial.max_active_levels)
		return 0;
	if (left->initial.thread_limit != right->initial.thread_limit)
		return 0;
	if (left->initial.default_device != right->initial.default_device)
		return 0;
	if (left->initial.def_allocator != right->initial.def_allocator)
		return 0;
	if (left->initial.bind != right->initial.bind)
		return 0;

	/* Succeeded: every compared field is equal. */
	return 1;
}

/*
 * Checks that a variable's good value loads without a warning.
 */
static void
good_load(
	struct zomp_global_icv *global,
	const char *name,
	const char *value,
	int32_t levels_supported)
{
	int errors;

	/* Loads it and checks that nothing was reported. */
	errors = load_one(global, name, value, levels_supported);
	CHECK_I64(errors, 0);
	CHECK_STR(last_stderr, "");
}

/*
 * Checks a malformed value: default kept, one warning line, one error
 * counted.
 */
static void
expect_malformed(
	const char *name,
	const char *value)
{
	struct zomp_global_icv defaults;
	struct zomp_global_icv loaded;
	struct table table;
	char expected_start[256];
	size_t length;
	size_t newlines;
	size_t index;
	int errors;

	/* Loads the defaults, and then the malformed value. */
	table_clear(&table);
	load_table(&defaults, &table, 4, 8);
	errors = load_one(&loaded, name, value, 8);

	/* The variable counts as one error and leaves every ICV at its default. */
	CHECK_I64(errors, 1);
	CHECK(same_icvs(&loaded, &defaults));

	/* One line names the variable and shows its value. */
	snprintf(expected_start, sizeof(expected_start), "libzomp: ignoring %s=%s: ", name, value);
	CHECK(strncmp(last_stderr, expected_start, strlen(expected_start)) == 0);
	length = strlen(last_stderr);
	newlines = 0;
	for (index = 0;
	     index < length;
	     index++) {
		if (last_stderr[index] == '\n')
			newlines++;
	}
	CHECK_U64(newlines, 1);
	CHECK(length > 0 && last_stderr[length - 1] == '\n');
}

/*
 * Checks the defaults of a load.
 */
static void
check_defaults(
	const struct zomp_global_icv *global,
	int32_t num_procs,
	int32_t levels_supported)
{
	/* The processors and levels the caller gave. */
	CHECK_I64(global->num_procs, num_procs);
	CHECK_I64(global->levels_supported, levels_supported);

	/* nthreads-var is the number of processors. */
	CHECK_U64(global->initial.nthreads_count, 1);
	CHECK_I64(global->initial.nthreads[0], num_procs);

	/* The other ICVs of the initial task. */
	CHECK_U64(global->initial.run_sched, ZOMP_SCHED_STATIC);
	CHECK_U64(global->initial.run_chunk, 0);
	CHECK_I64(global->initial.dyn, 0);
	CHECK_I64(global->initial.level, 0);
	CHECK_I64(global->initial.active_level, 0);
	CHECK_I64(global->initial.max_active_levels, 1);
	CHECK_I64(global->initial.thread_limit, 1024);
	CHECK_I64(global->initial.default_device, 0);
	CHECK_I64(global->initial.def_allocator, 1);
	CHECK_U64(global->initial.bind, 0);

	/* The ICVs of global scope. */
	CHECK_U64(global->stacksize, 0);
	CHECK_U64(global->wait_policy, ZOMP_WAIT_DEFAULT);
	CHECK_U64(global->spin_limit, ZOMP_SPIN_DEFAULT);
	CHECK_I64(global->display_env, ZOMP_DISPLAY_ENV_FALSE);
	CHECK_I64(global->display_affinity, 0);
	CHECK_STR(global->affinity_format, "level %L thread %n of %N pid %P tid %i");
	CHECK_I64(global->max_task_priority, 0);
	CHECK_I64(global->nteams, 0);
	CHECK_I64(global->teams_thread_limit, 0);
}

/*
 * Checks that the ICVs of a load are in their ranges.
 */
static void
check_ranges(
	const struct zomp_global_icv *global,
	const char *name)
{
	uint32_t index;
	uint32_t kind;
	int ok;

	/* nthreads-var: one to eight elements, each at least 1. */
	ok = 0;
	if (global->initial.nthreads_count >= 1 && global->initial.nthreads_count <= ZOMP_NTHREADS_LIST_MAX)
		ok = 1;
	if (ok == 0)
		printf("range: %s: nthreads_count %u\n", name, (unsigned)global->initial.nthreads_count);
	CHECK(ok != 0);
	for (index = 0;
	     index < global->initial.nthreads_count && index < ZOMP_NTHREADS_LIST_MAX;
	     index++)
		CHECK(global->initial.nthreads[index] >= 1);

	/* run-sched-var: a kind of static to auto. */
	kind = global->initial.run_sched & ZOMP_SCHED_KIND_MASK;
	CHECK(kind >= ZOMP_SCHED_STATIC && kind <= ZOMP_SCHED_AUTO);

	/* The numbers that must be positive or non-negative. */
	CHECK(global->initial.thread_limit >= 1);
	CHECK(global->initial.max_active_levels >= 0);
	CHECK(global->initial.max_active_levels <= global->levels_supported);
	CHECK(global->initial.default_device >= 0);
	CHECK(global->initial.def_allocator >= 1 && global->initial.def_allocator <= 8);
	CHECK(global->max_task_priority >= 0);
	CHECK(global->nteams >= 0);
	CHECK(global->teams_thread_limit >= 0);
	CHECK(global->num_procs >= 1);
	CHECK(strlen(global->affinity_format) < ZOMP_AFFINITY_FORMAT_MAX);
}

/*
 * Writes a display into memory and returns it.
 */
static char *
display_to_string(
	const struct zomp_global_icv *global,
	const struct zomp_task_icv *task,
	int verbose)
{
	char *buffer;
	size_t size;
	FILE *out;

	/* Opens a stream that grows in memory. */
	buffer = NULL;
	size = 0;
	out = open_memstream(&buffer, &size);
	if (out == NULL)
		return NULL;

	/* Writes the display and closes the stream, which makes the string whole. */
	zomp_icv_display(global, task, verbose, out);
	fclose(out);

	/* Hands the string to the caller, who frees it. */
	return buffer;
}

/*
 * Case 1: the defaults.
 */
static void
test_defaults(void)
{
	struct zomp_global_icv global;
	struct table table;
	int errors;

	/* Nothing set: the defaults of [OMP52] Table 2.1 and zomp_icv.h. */
	table_clear(&table);
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_STR(last_stderr, "");
	check_defaults(&global, 4, 8);

	/* A count of processors below 1 is taken as 1. */
	errors = load_table(&global, &table, 0, 1);
	CHECK_I64(errors, 0);
	check_defaults(&global, 1, 1);
	errors = load_table(&global, &table, -7, 1);
	CHECK_I64(errors, 0);
	check_defaults(&global, 1, 1);

	/* The levels the runtime builds are clamped to 1 to 8. */
	errors = load_table(&global, &table, 2, 0);
	CHECK_I64(errors, 0);
	check_defaults(&global, 2, 1);
	errors = load_table(&global, &table, 2, 9);
	CHECK_I64(errors, 0);
	check_defaults(&global, 2, 8);
	errors = load_table(&global, &table, 2, -1);
	CHECK_I64(errors, 0);
	check_defaults(&global, 2, 1);
}

/*
 * Case 2: good values.
 */
static void
test_good_values(void)
{
	struct zomp_global_icv global;
	struct table table;
	char format[ZOMP_AFFINITY_FORMAT_MAX];
	int errors;

	/* OMP_NUM_THREADS ([OMP52] 21.1.2): a list, blanks allowed. */
	good_load(&global, "OMP_NUM_THREADS", "4", 8);
	CHECK_U64(global.initial.nthreads_count, 1);
	CHECK_I64(global.initial.nthreads[0], 4);
	CHECK_I64(global.initial.max_active_levels, 1);

	good_load(&global, "OMP_NUM_THREADS", "4,3,2", 8);
	CHECK_U64(global.initial.nthreads_count, 3);
	CHECK_I64(global.initial.nthreads[0], 4);
	CHECK_I64(global.initial.nthreads[1], 3);
	CHECK_I64(global.initial.nthreads[2], 2);
	CHECK_I64(global.initial.max_active_levels, 8);

	good_load(&global, "OMP_NUM_THREADS", " 4 , 3 ", 8);
	CHECK_U64(global.initial.nthreads_count, 2);
	CHECK_I64(global.initial.nthreads[0], 4);
	CHECK_I64(global.initial.nthreads[1], 3);

	good_load(&global, "OMP_NUM_THREADS", "1,2,3,4,5,6,7,8", 8);
	CHECK_U64(global.initial.nthreads_count, 8);
	CHECK_I64(global.initial.nthreads[7], 8);

	good_load(&global, "OMP_NUM_THREADS", "2147483647", 8);
	CHECK_I64(global.initial.nthreads[0], 2147483647);

	/* Every kind of white space of the C locale surrounds a number: blank, tab, newline, \v, \f, \r. */
	good_load(&global, "OMP_NUM_THREADS", " \t\n\v\f\r5\r\f\v\n\t ", 8);
	CHECK_U64(global.initial.nthreads_count, 1);
	CHECK_I64(global.initial.nthreads[0], 5);
	good_load(&global, "OMP_THREAD_LIMIT", "\v3", 8);
	CHECK_I64(global.initial.thread_limit, 3);
	good_load(&global, "OMP_THREAD_LIMIT", "4\f", 8);
	CHECK_I64(global.initial.thread_limit, 4);
	good_load(&global, "OMP_THREAD_LIMIT", "\r6", 8);
	CHECK_I64(global.initial.thread_limit, 6);

	/* OMP_SCHEDULE (21.2.1): [modifier:]kind[, chunk]. */
	good_load(&global, "OMP_SCHEDULE", "dynamic,3", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_DYNAMIC);
	CHECK_U64(global.initial.run_chunk, 3);

	good_load(&global, "OMP_SCHEDULE", "guided", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_GUIDED);
	CHECK_U64(global.initial.run_chunk, 0);

	good_load(&global, "OMP_SCHEDULE", "monotonic:static,5", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_STATIC | ZOMP_SCHED_MONOTONIC);
	CHECK_U64(global.initial.run_chunk, 5);

	good_load(&global, "OMP_SCHEDULE", "AUTO", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_AUTO);
	CHECK_U64(global.initial.run_chunk, 0);

	good_load(&global, "OMP_SCHEDULE", "nonmonotonic:dynamic", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_DYNAMIC | ZOMP_SCHED_NONMONOTONIC);

	good_load(&global, "OMP_SCHEDULE", " Guided , 4 ", 8);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_GUIDED);
	CHECK_U64(global.initial.run_chunk, 4);

	good_load(&global, "OMP_SCHEDULE", "static,18446744073709551615", 8);
	CHECK_U64(global.initial.run_chunk, UINT64_MAX);

	/* OMP_DYNAMIC (21.1.1). */
	good_load(&global, "OMP_DYNAMIC", "TRUE", 8);
	CHECK_I64(global.initial.dyn, 1);
	good_load(&global, "OMP_DYNAMIC", "false", 8);
	CHECK_I64(global.initial.dyn, 0);

	/* OMP_STACKSIZE (21.2.2): 2000 K, 10 M, 1 G, 512 bytes. */
	good_load(&global, "OMP_STACKSIZE", "2000", 8);
	CHECK_U64(global.stacksize, 2000 * 1024);
	good_load(&global, "OMP_STACKSIZE", "10M", 8);
	CHECK_U64(global.stacksize, 10 * 1024 * 1024);
	good_load(&global, "OMP_STACKSIZE", "1g", 8);
	CHECK_U64(global.stacksize, 1024 * 1024 * 1024);
	good_load(&global, "OMP_STACKSIZE", "512B", 8);
	CHECK_U64(global.stacksize, 512);
	good_load(&global, "OMP_STACKSIZE", "3000 k ", 8);
	CHECK_U64(global.stacksize, 3000 * 1024);
	good_load(&global, "OMP_STACKSIZE", " 10 M ", 8);
	CHECK_U64(global.stacksize, 10 * 1024 * 1024);
	if (SIZE_MAX == UINT64_MAX) {
		/* The largest sizes that still fit: 2^64 - 1 bytes, and (2^64 - 1) / 1024 kilobytes. */
		good_load(&global, "OMP_STACKSIZE", "18446744073709551615B", 8);
		CHECK_U64(global.stacksize, UINT64_MAX);
		good_load(&global, "OMP_STACKSIZE", "18014398509481983K", 8);
		CHECK_U64(global.stacksize, UINT64_C(18014398509481983) * 1024);
	}

	/* OMP_WAIT_POLICY (21.2.3): the number of polls follows. */
	good_load(&global, "OMP_WAIT_POLICY", "passive", 8);
	CHECK_U64(global.wait_policy, ZOMP_WAIT_PASSIVE);
	CHECK_U64(global.spin_limit, 0);
	good_load(&global, "OMP_WAIT_POLICY", "ACTIVE", 8);
	CHECK_U64(global.wait_policy, ZOMP_WAIT_ACTIVE);
	CHECK_U64(global.spin_limit, 1048576);

	/* OMP_MAX_ACTIVE_LEVELS (21.1.4): clamped to the levels supported. */
	good_load(&global, "OMP_MAX_ACTIVE_LEVELS", "3", 8);
	CHECK_I64(global.initial.max_active_levels, 3);
	good_load(&global, "OMP_MAX_ACTIVE_LEVELS", "3", 1);
	CHECK_I64(global.initial.max_active_levels, 1);
	good_load(&global, "OMP_MAX_ACTIVE_LEVELS", "0", 8);
	CHECK_I64(global.initial.max_active_levels, 0);

	/* OMP_NESTED (21.1.5): true is the levels supported, false is 1. */
	good_load(&global, "OMP_NESTED", "true", 8);
	CHECK_I64(global.initial.max_active_levels, 8);
	good_load(&global, "OMP_NESTED", "true", 1);
	CHECK_I64(global.initial.max_active_levels, 1);
	good_load(&global, "OMP_NESTED", "FALSE", 8);
	CHECK_I64(global.initial.max_active_levels, 1);

	/* OMP_THREAD_LIMIT (21.1.3), OMP_DISPLAY_ENV (21.7). */
	good_load(&global, "OMP_THREAD_LIMIT", "8", 8);
	CHECK_I64(global.initial.thread_limit, 8);
	good_load(&global, "OMP_DISPLAY_ENV", "verbose", 8);
	CHECK_I64(global.display_env, ZOMP_DISPLAY_ENV_VERBOSE);
	good_load(&global, "OMP_DISPLAY_ENV", "True", 8);
	CHECK_I64(global.display_env, ZOMP_DISPLAY_ENV_TRUE);
	good_load(&global, "OMP_DISPLAY_ENV", "false", 8);
	CHECK_I64(global.display_env, ZOMP_DISPLAY_ENV_FALSE);

	/* OMP_DEFAULT_DEVICE (21.2.7), OMP_MAX_TASK_PRIORITY (21.2.9). */
	good_load(&global, "OMP_DEFAULT_DEVICE", "0", 8);
	CHECK_I64(global.initial.default_device, 0);
	good_load(&global, "OMP_DEFAULT_DEVICE", "2", 8);
	CHECK_I64(global.initial.default_device, 2);
	good_load(&global, "OMP_MAX_TASK_PRIORITY", "5", 8);
	CHECK_I64(global.max_task_priority, 5);

	/* OMP_ALLOCATOR (21.5.1): a predefined allocator, any case. */
	good_load(&global, "OMP_ALLOCATOR", "omp_high_bw_mem_alloc", 8);
	CHECK_I64(global.initial.def_allocator, 4);
	good_load(&global, "OMP_ALLOCATOR", "OMP_THREAD_MEM_ALLOC", 8);
	CHECK_I64(global.initial.def_allocator, 8);

	/* OMP_PROC_BIND (21.1.7): the first element is kept. */
	good_load(&global, "OMP_PROC_BIND", "spread,close", 8);
	CHECK_U64(global.initial.bind, 4);
	good_load(&global, "OMP_PROC_BIND", "true", 8);
	CHECK_U64(global.initial.bind, 1);
	good_load(&global, "OMP_PROC_BIND", "false", 8);
	CHECK_U64(global.initial.bind, 0);
	good_load(&global, "OMP_PROC_BIND", "master", 8);
	CHECK_U64(global.initial.bind, 2);
	good_load(&global, "OMP_PROC_BIND", " primary ", 8);
	CHECK_U64(global.initial.bind, 2);
	good_load(&global, "OMP_PROC_BIND", "close", 8);
	CHECK_U64(global.initial.bind, 3);

	/* OMP_PLACES (21.1.6): the syntax only; the ICVs stay at their defaults. */
	good_load(&global, "OMP_PLACES", "cores", 8);
	good_load(&global, "OMP_PLACES", "threads(4)", 8);
	good_load(&global, "OMP_PLACES", " SOCKETS ", 8);
	good_load(&global, "OMP_PLACES", "ll_caches(2)", 8);
	good_load(&global, "OMP_PLACES", "numa_domains", 8);
	good_load(&global, "OMP_PLACES", "{0,1},{2,3}", 8);
	good_load(&global, "OMP_PLACES", "{0,1,2,3},{4,5,6,7},{8,9,10,11},{12,13,14,15}", 8);
	good_load(&global, "OMP_PLACES", "{0:4},{4:4},{8:4},{12:4}", 8);
	good_load(&global, "OMP_PLACES", "{0:4}:4:4", 8);
	good_load(&global, "OMP_PLACES", "{0:4}:4:-2", 8);
	good_load(&global, "OMP_PLACES", "!{0}", 8);
	good_load(&global, "OMP_PLACES", "{0,!1,2:2:3}", 8);
	good_load(&global, "OMP_PLACES", "3", 8);
	good_load(&global, "OMP_PLACES", "0, 1 , 2:3", 8);
	good_load(&global, "OMP_PLACES", "{18446744073709551615}", 8);
	good_load(&global, "OMP_PLACES", "{0:4:18446744073709551615}", 8);
	good_load(&global, "OMP_PLACES", "{ 0 : 4 : 2 } , { 8 }", 8);
	check_defaults(&global, 4, 8);

	/* OMP_AFFINITY_FORMAT (21.2.5): kept as it is, blanks and case significant. */
	good_load(&global, "OMP_AFFINITY_FORMAT", " Thread %n %0.3L ", 8);
	CHECK_STR(global.affinity_format, " Thread %n %0.3L ");
	memset(format, 'x', sizeof(format) - 1);
	format[sizeof(format) - 1] = '\0';
	good_load(&global, "OMP_AFFINITY_FORMAT", format, 8);
	CHECK_STR(global.affinity_format, format);

	/* OMP_NUM_TEAMS and OMP_TEAMS_THREAD_LIMIT (21.6). */
	good_load(&global, "OMP_NUM_TEAMS", "2", 8);
	CHECK_I64(global.nteams, 2);
	good_load(&global, "OMP_TEAMS_THREAD_LIMIT", "7", 8);
	CHECK_I64(global.teams_thread_limit, 7);

	/* OMP_DISPLAY_AFFINITY (21.2.4); OMP_CANCELLATION and OMP_TARGET_OFFLOAD are syntax only. */
	good_load(&global, "OMP_DISPLAY_AFFINITY", "true", 8);
	CHECK_I64(global.display_affinity, 1);
	good_load(&global, "OMP_CANCELLATION", "true", 8);
	good_load(&global, "OMP_TARGET_OFFLOAD", "mandatory", 8);
	good_load(&global, "OMP_TARGET_OFFLOAD", "DISABLED", 8);
	good_load(&global, "OMP_TARGET_OFFLOAD", "default", 8);
	check_defaults(&global, 4, 8);

	/* Several variables at once. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "3");
	table_set(&table, "OMP_DYNAMIC", "true");
	table_set(&table, "OMP_THREAD_LIMIT", "9");
	table_set(&table, "OMP_SCHEDULE", "guided,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.nthreads[0], 3);
	CHECK_I64(global.initial.dyn, 1);
	CHECK_I64(global.initial.thread_limit, 9);
	CHECK_U64(global.initial.run_sched, ZOMP_SCHED_GUIDED);
	CHECK_U64(global.initial.run_chunk, 2);
}

/*
 * Case 3: malformed values.
 */
static void
test_malformed_values(void)
{
	struct zomp_global_icv global;
	struct table table;
	char *long_value;
	char format[ZOMP_AFFINITY_FORMAT_MAX + 1];
	int errors;

	/* OMP_NUM_THREADS: empty, zero, signs, an empty element, nine elements, overflow, junk. */
	expect_malformed("OMP_NUM_THREADS", "");
	expect_malformed("OMP_NUM_THREADS", "   ");
	expect_malformed("OMP_NUM_THREADS", "0");
	expect_malformed("OMP_NUM_THREADS", "-1");
	expect_malformed("OMP_NUM_THREADS", "+3");
	expect_malformed("OMP_NUM_THREADS", "4,,2");
	expect_malformed("OMP_NUM_THREADS", "4,");
	expect_malformed("OMP_NUM_THREADS", ",4");
	expect_malformed("OMP_NUM_THREADS", "1,2,3,4,5,6,7,8,9");
	expect_malformed("OMP_NUM_THREADS", "99999999999");
	expect_malformed("OMP_NUM_THREADS", "2147483648");
	expect_malformed("OMP_NUM_THREADS", "4x");
	expect_malformed("OMP_NUM_THREADS", "4 3");
	expect_malformed("OMP_NUM_THREADS", "4,0");

	/* The other numbers. */
	expect_malformed("OMP_THREAD_LIMIT", "");
	expect_malformed("OMP_THREAD_LIMIT", "0");
	expect_malformed("OMP_THREAD_LIMIT", "-1");
	expect_malformed("OMP_THREAD_LIMIT", "9999999999999999999999");
	expect_malformed("OMP_MAX_ACTIVE_LEVELS", "");
	expect_malformed("OMP_MAX_ACTIVE_LEVELS", "-1");
	expect_malformed("OMP_MAX_ACTIVE_LEVELS", "x");
	expect_malformed("OMP_DEFAULT_DEVICE", "-1");
	expect_malformed("OMP_DEFAULT_DEVICE", "99999999999999999999999");
	expect_malformed("OMP_DEFAULT_DEVICE", "18446744073709551616");
	expect_malformed("OMP_MAX_ACTIVE_LEVELS", "18446744073709551616");
	expect_malformed("OMP_MAX_TASK_PRIORITY", "2147483648");
	expect_malformed("OMP_DEFAULT_DEVICE", "x");
	expect_malformed("OMP_MAX_TASK_PRIORITY", "-1");
	expect_malformed("OMP_NUM_TEAMS", "0");
	expect_malformed("OMP_TEAMS_THREAD_LIMIT", "0");

	/* The booleans. */
	expect_malformed("OMP_DYNAMIC", "yes");
	expect_malformed("OMP_DYNAMIC", "1");
	expect_malformed("OMP_DYNAMIC", "");
	expect_malformed("OMP_NESTED", "yes");
	expect_malformed("OMP_DISPLAY_AFFINITY", "x");
	expect_malformed("OMP_CANCELLATION", "x");

	/* OMP_SCHEDULE. */
	expect_malformed("OMP_SCHEDULE", "fast");
	expect_malformed("OMP_SCHEDULE", "");
	expect_malformed("OMP_SCHEDULE", "dynamic,");
	expect_malformed("OMP_SCHEDULE", "dynamic,0");
	expect_malformed("OMP_SCHEDULE", "static,-1");
	expect_malformed("OMP_SCHEDULE", "static,1,2");
	expect_malformed("OMP_SCHEDULE", "monotonic:");
	expect_malformed("OMP_SCHEDULE", "bogus:static");
	expect_malformed("OMP_SCHEDULE", ":static");
	expect_malformed("OMP_SCHEDULE", "runtime");
	expect_malformed("OMP_SCHEDULE", "static,18446744073709551616");

	/* OMP_STACKSIZE. */
	expect_malformed("OMP_STACKSIZE", "10Q");
	expect_malformed("OMP_STACKSIZE", "18446744073709551616K");
	expect_malformed("OMP_STACKSIZE", "17179869184G");
	expect_malformed("OMP_STACKSIZE", "");
	expect_malformed("OMP_STACKSIZE", "0");
	expect_malformed("OMP_STACKSIZE", "K");
	expect_malformed("OMP_STACKSIZE", "10 MB");
	expect_malformed("OMP_STACKSIZE", "-5");

	/* The keywords. */
	expect_malformed("OMP_WAIT_POLICY", "busy");
	expect_malformed("OMP_WAIT_POLICY", "");
	expect_malformed("OMP_DISPLAY_ENV", "maybe");
	expect_malformed("OMP_DISPLAY_ENV", "");
	expect_malformed("OMP_TARGET_OFFLOAD", "x");
	expect_malformed("OMP_ALLOCATOR", "malloc");
	expect_malformed("OMP_ALLOCATOR", "omp_null_allocator");
	expect_malformed("OMP_ALLOCATOR", "");
	expect_malformed("OMP_PROC_BIND", "tight");
	expect_malformed("OMP_PROC_BIND", "");
	expect_malformed("OMP_PROC_BIND", "spread,");
	expect_malformed("OMP_PROC_BIND", "true,close");

	/* OMP_PLACES. */
	expect_malformed("OMP_PLACES", "{0,1");
	expect_malformed("OMP_PLACES", "");
	expect_malformed("OMP_PLACES", "{0,1}}");
	expect_malformed("OMP_PLACES", "foo");
	expect_malformed("OMP_PLACES", "cores(0)");
	expect_malformed("OMP_PLACES", "cores(");
	expect_malformed("OMP_PLACES", "{0}:0");
	expect_malformed("OMP_PLACES", "{}");
	expect_malformed("OMP_PLACES", "{0,}");
	expect_malformed("OMP_PLACES", "{0},");
	expect_malformed("OMP_PLACES", "{0}{1}");
	expect_malformed("OMP_PLACES", "-1");
	expect_malformed("OMP_PLACES", "{0:}");
	expect_malformed("OMP_PLACES", "{0:4:}");
	expect_malformed("OMP_PLACES", "{0:4:x}");
	expect_malformed("OMP_PLACES", "1:2:x");
	expect_malformed("OMP_PLACES", "{,0}");
	expect_malformed("OMP_PLACES", "{!}");
	expect_malformed("OMP_PLACES", "{0,!}");
	expect_malformed("OMP_PLACES", "{0 1}");
	expect_malformed("OMP_PLACES", "cores x");
	expect_malformed("OMP_PLACES", "threads(4) x");
	expect_malformed("OMP_PLACES", "threads(4");
	expect_malformed("OMP_PLACES", "threads(4x)");
	expect_malformed("OMP_PLACES", "{18446744073709551616}");
	expect_malformed("OMP_PLACES", "{0:4:18446744073709551616}");
	expect_malformed("OMP_PLACES", "18446744073709551616");
	expect_malformed("OMP_PLACES", "!");
	expect_malformed("OMP_STACKSIZE", "18446744073709551616B");
	expect_malformed("OMP_STACKSIZE", "18014398509481984K");
	expect_malformed("OMP_STACKSIZE", "10 K x");

	/* OMP_AFFINITY_FORMAT longer than the buffer: 256 characters. */
	memset(format, 'y', ZOMP_AFFINITY_FORMAT_MAX);
	format[ZOMP_AFFINITY_FORMAT_MAX] = '\0';
	errors = load_one(&global, "OMP_AFFINITY_FORMAT", format, 8);
	CHECK_I64(errors, 1);
	CHECK_STR(global.affinity_format, "level %L thread %n of %N pid %P tid %i");
	CHECK(strncmp(last_stderr, "libzomp: ignoring OMP_AFFINITY_FORMAT=", 38) == 0);
	CHECK(strstr(last_stderr, "...") != NULL);

	/* Three variables malformed at once give 3, and each leaves its default. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "0");
	table_set(&table, "OMP_DYNAMIC", "yes");
	table_set(&table, "OMP_SCHEDULE", "fast");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 3);
	check_defaults(&global, 4, 8);

	/* A good variable next to a malformed one is still read. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "x");
	table_set(&table, "OMP_THREAD_LIMIT", "5");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 1);
	CHECK_I64(global.initial.nthreads[0], 4);
	CHECK_I64(global.initial.thread_limit, 5);

	/* A value of a hundred thousand characters is read without overrun. */
	long_value = malloc(100001);
	CHECK(long_value != NULL);
	if (long_value != NULL) {
		memset(long_value, '7', 100000);
		long_value[100000] = '\0';
		errors = load_one(&global, "OMP_NUM_THREADS", long_value, 8);
		CHECK_I64(errors, 1);
		CHECK(strlen(last_stderr) < 200);
		CHECK(strchr(last_stderr, '\n') == last_stderr + strlen(last_stderr) - 1);

		memset(long_value, 'a', 100000);
		errors = load_one(&global, "OMP_SCHEDULE", long_value, 8);
		CHECK_I64(errors, 1);
		errors = load_one(&global, "OMP_PLACES", long_value, 8);
		CHECK_I64(errors, 1);
		errors = load_one(&global, "OMP_AFFINITY_FORMAT", long_value, 8);
		CHECK_I64(errors, 1);

		/* A hundred thousand blanks before a good number are still blanks. */
		memset(long_value, ' ', 100000);
		long_value[99999] = '4';
		errors = load_one(&global, "OMP_NUM_THREADS", long_value, 8);
		CHECK_I64(errors, 0);
		CHECK_I64(global.initial.nthreads[0], 4);

		/* A hundred thousand zeros before a number are still that number. */
		memset(long_value, '0', 100000);
		long_value[99999] = '6';
		errors = load_one(&global, "OMP_NUM_THREADS", long_value, 8);
		CHECK_I64(errors, 0);
		CHECK_I64(global.initial.nthreads[0], 6);

		free(long_value);
	}

	/* The reason names the kind of number that was expected. */
	load_one(&global, "OMP_THREAD_LIMIT", "0", 8);
	CHECK(strstr(last_stderr, "expected a positive integer") != NULL);
	load_one(&global, "OMP_DEFAULT_DEVICE", "-1", 8);
	CHECK(strstr(last_stderr, "expected a non-negative integer") != NULL);

	/* A control character in a malformed value does not break the warning into lines. */
	errors = load_one(&global, "OMP_NUM_THREADS", "4\n5", 8);
	CHECK_I64(errors, 1);
	CHECK_STR(last_stderr, "libzomp: ignoring OMP_NUM_THREADS=4?5: expected a list of at most 8 positive integers\n");
}

/*
 * Case 3b: how max_active_levels is decided.
 */
static void
test_levels_order(void)
{
	struct zomp_global_icv global;
	struct table table;
	int errors;

	/* OMP_MAX_ACTIVE_LEVELS wins over OMP_NESTED=false. */
	table_clear(&table);
	table_set(&table, "OMP_MAX_ACTIVE_LEVELS", "3");
	table_set(&table, "OMP_NESTED", "false");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 3);

	/* OMP_NESTED=false wins over a list in OMP_NUM_THREADS. */
	table_clear(&table);
	table_set(&table, "OMP_NESTED", "false");
	table_set(&table, "OMP_NUM_THREADS", "4,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 1);

	/* OMP_NESTED=true with one thread count gives the supported levels. */
	table_clear(&table);
	table_set(&table, "OMP_NESTED", "true");
	table_set(&table, "OMP_NUM_THREADS", "4");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 8);

	/* A list of two in OMP_NUM_THREADS alone gives the supported levels. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "4,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 8);

	/* A malformed OMP_MAX_ACTIVE_LEVELS counts as unset, so OMP_NESTED decides. */
	table_clear(&table);
	table_set(&table, "OMP_MAX_ACTIVE_LEVELS", "x");
	table_set(&table, "OMP_NESTED", "true");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 1);
	CHECK_I64(global.initial.max_active_levels, 8);

	/* A malformed OMP_NESTED counts as unset, so the list decides. */
	table_clear(&table);
	table_set(&table, "OMP_NESTED", "maybe");
	table_set(&table, "OMP_NUM_THREADS", "4,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 1);
	CHECK_I64(global.initial.max_active_levels, 8);

	/* A malformed list is no list: the default 1 stays. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "4,,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 1);
	CHECK_I64(global.initial.max_active_levels, 1);

	/* Nothing set: 1. */
	table_clear(&table);
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 1);

	/* A list in OMP_PROC_BIND ([OMP52] 21.1.7) gives the supported levels too. */
	table_clear(&table);
	table_set(&table, "OMP_PROC_BIND", "spread,close");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 8);
	CHECK_U64(global.initial.bind, 4);

	/* One element in OMP_PROC_BIND is no list. */
	table_clear(&table);
	table_set(&table, "OMP_PROC_BIND", "spread");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 1);

	/* OMP_NESTED=false and OMP_MAX_ACTIVE_LEVELS still win over that list. */
	table_clear(&table);
	table_set(&table, "OMP_PROC_BIND", "spread,close");
	table_set(&table, "OMP_NESTED", "false");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 1);
	table_clear(&table);
	table_set(&table, "OMP_PROC_BIND", "spread,close");
	table_set(&table, "OMP_MAX_ACTIVE_LEVELS", "2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 2);

	/* Either list is enough. */
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "4");
	table_set(&table, "OMP_PROC_BIND", "close,spread");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 8);

	/* OMP_MAX_ACTIVE_LEVELS=0 stays 0 under a list. */
	table_clear(&table);
	table_set(&table, "OMP_MAX_ACTIVE_LEVELS", "0");
	table_set(&table, "OMP_NUM_THREADS", "4,2");
	errors = load_table(&global, &table, 4, 8);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 0);

	/* The value is clamped to the levels the runtime builds. */
	table_clear(&table);
	table_set(&table, "OMP_MAX_ACTIVE_LEVELS", "3");
	errors = load_table(&global, &table, 4, 2);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 2);
	table_clear(&table);
	table_set(&table, "OMP_NUM_THREADS", "4,2");
	errors = load_table(&global, &table, 4, 1);
	CHECK_I64(errors, 0);
	CHECK_I64(global.initial.max_active_levels, 1);
}

/*
 * Case 4: the ICVs a new team's implicit task gets.
 */
static void
test_child(void)
{
	struct zomp_task_icv parent;
	struct zomp_task_icv child;

	/* Starts from a task with a list of three and some other ICVs. */
	memset(&parent, 0, sizeof(parent));
	parent.nthreads[0] = 4;
	parent.nthreads[1] = 3;
	parent.nthreads[2] = 2;
	parent.nthreads_count = 3;
	parent.run_sched = ZOMP_SCHED_GUIDED;
	parent.run_chunk = 9;
	parent.dyn = 1;
	parent.level = 0;
	parent.active_level = 0;
	parent.max_active_levels = 3;
	parent.thread_limit = 77;
	parent.default_device = 1;
	parent.def_allocator = 4;
	parent.bind = 4;

	/* A team of one adds a level but no active level; the list loses its first element. */
	zomp_icv_child(&child, &parent, 1);
	CHECK_I64(child.level, 1);
	CHECK_I64(child.active_level, 0);
	CHECK_U64(child.nthreads_count, 2);
	CHECK_I64(child.nthreads[0], 3);
	CHECK_I64(child.nthreads[1], 2);

	/* A team of four adds both. */
	zomp_icv_child(&child, &parent, 4);
	CHECK_I64(child.level, 1);
	CHECK_I64(child.active_level, 1);
	CHECK_U64(child.nthreads_count, 2);
	CHECK_I64(child.nthreads[0], 3);

	/* The other ICVs are inherited as they are. */
	CHECK_U64(child.run_sched, ZOMP_SCHED_GUIDED);
	CHECK_U64(child.run_chunk, 9);
	CHECK_I64(child.dyn, 1);
	CHECK_I64(child.max_active_levels, 3);
	CHECK_I64(child.thread_limit, 77);
	CHECK_I64(child.default_device, 1);
	CHECK_I64(child.def_allocator, 4);
	CHECK_U64(child.bind, 4);

	/* A team of two is active. */
	zomp_icv_child(&child, &parent, 2);
	CHECK_I64(child.active_level, 1);

	/* The next level takes the next element, and the last one stays. */
	parent = child;
	zomp_icv_child(&child, &parent, 3);
	CHECK_I64(child.level, 2);
	CHECK_I64(child.active_level, 2);
	CHECK_U64(child.nthreads_count, 1);
	CHECK_I64(child.nthreads[0], 2);
	parent = child;
	zomp_icv_child(&child, &parent, 3);
	CHECK_I64(child.level, 3);
	CHECK_I64(child.active_level, 3);
	CHECK_U64(child.nthreads_count, 1);
	CHECK_I64(child.nthreads[0], 2);

	/* A list of one element is kept ([OMP52] 2.4). */
	memset(&parent, 0, sizeof(parent));
	parent.nthreads[0] = 2;
	parent.nthreads_count = 1;
	zomp_icv_child(&child, &parent, 2);
	CHECK_U64(child.nthreads_count, 1);
	CHECK_I64(child.nthreads[0], 2);
	CHECK_I64(child.level, 1);

	/* A list of eight loses its first and keeps seven. */
	memset(&parent, 0, sizeof(parent));
	parent.nthreads[0] = 1;
	parent.nthreads[1] = 2;
	parent.nthreads[2] = 3;
	parent.nthreads[3] = 4;
	parent.nthreads[4] = 5;
	parent.nthreads[5] = 6;
	parent.nthreads[6] = 7;
	parent.nthreads[7] = 8;
	parent.nthreads_count = 8;
	zomp_icv_child(&child, &parent, 1);
	CHECK_U64(child.nthreads_count, 7);
	CHECK_I64(child.nthreads[0], 2);
	CHECK_I64(child.nthreads[6], 8);
}

/*
 * Case 5: the environment display.
 */
static void
test_display(void)
{
	static const char default_text[] =
	    "OPENMP DISPLAY ENVIRONMENT BEGIN\n"
	    "  _OPENMP = '200505'\n"
	    "  [host] OMP_DYNAMIC = 'false'\n"
	    "  [host] OMP_NUM_THREADS = '4'\n"
	    "  [host] OMP_THREAD_LIMIT = '1024'\n"
	    "  [host] OMP_MAX_ACTIVE_LEVELS = '1'\n"
	    "  [host] OMP_NESTED = 'false'\n"
	    "  [host] OMP_SCHEDULE = 'STATIC'\n"
	    "  [host] OMP_STACKSIZE = 'default'\n"
	    "  [host] OMP_WAIT_POLICY = 'DEFAULT'\n"
	    "  [host] OMP_PROC_BIND = 'FALSE'\n"
	    "  [host] OMP_PLACES = ''\n"
	    "  [host] OMP_CANCELLATION = 'false'\n"
	    "  [host] OMP_DEFAULT_DEVICE = '0'\n"
	    "  [host] OMP_MAX_TASK_PRIORITY = '0'\n"
	    "  [host] OMP_DISPLAY_AFFINITY = 'false'\n"
	    "  [host] OMP_AFFINITY_FORMAT = 'level %L thread %n of %N pid %P tid %i'\n"
	    "  [host] OMP_ALLOCATOR = 'omp_default_mem_alloc'\n"
	    "  [host] OMP_TARGET_OFFLOAD = 'DEFAULT'\n"
	    "  [host] OMP_NUM_TEAMS = '0'\n"
	    "  [host] OMP_TEAMS_THREAD_LIMIT = '0'\n"
	    "OPENMP DISPLAY ENVIRONMENT END\n";
	static const char set_text[] =
	    "OPENMP DISPLAY ENVIRONMENT BEGIN\n"
	    "  _OPENMP = '200505'\n"
	    "  [host] OMP_DYNAMIC = 'true'\n"
	    "  [host] OMP_NUM_THREADS = '4,3'\n"
	    "  [host] OMP_THREAD_LIMIT = '16'\n"
	    "  [host] OMP_MAX_ACTIVE_LEVELS = '4'\n"
	    "  [host] OMP_NESTED = 'true'\n"
	    "  [host] OMP_SCHEDULE = 'GUIDED,4'\n"
	    "  [host] OMP_STACKSIZE = '10485760B'\n"
	    "  [host] OMP_WAIT_POLICY = 'ACTIVE'\n"
	    "  [host] OMP_PROC_BIND = 'SPREAD'\n"
	    "  [host] OMP_PLACES = ''\n"
	    "  [host] OMP_CANCELLATION = 'false'\n"
	    "  [host] OMP_DEFAULT_DEVICE = '0'\n"
	    "  [host] OMP_MAX_TASK_PRIORITY = '5'\n"
	    "  [host] OMP_DISPLAY_AFFINITY = 'true'\n"
	    "  [host] OMP_AFFINITY_FORMAT = 'x %n'\n"
	    "  [host] OMP_ALLOCATOR = 'omp_high_bw_mem_alloc'\n"
	    "  [host] OMP_TARGET_OFFLOAD = 'DEFAULT'\n"
	    "  [host] OMP_NUM_TEAMS = '2'\n"
	    "  [host] OMP_TEAMS_THREAD_LIMIT = '7'\n";
	static const char verbose_text[] =
	    "  [host] ZOMP_LEVELS_SUPPORTED = '4'\n"
	    "  [host] ZOMP_NUM_PROCS = '8'\n"
	    "  [host] ZOMP_SPIN_LIMIT = '1048576'\n"
	    "OPENMP DISPLAY ENVIRONMENT END\n";
	struct zomp_global_icv global;
	struct zomp_task_icv task;
	struct table table;
	char *buffer;
	char expected[2048];
	int errors;

	/* The defaults: the whole text, by hand. */
	table_clear(&table);
	errors = load_table(&global, &table, 4, 1);
	CHECK_I64(errors, 0);
	buffer = display_to_string(&global, &global.initial, 0);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		CHECK_STR(buffer, default_text);
		free(buffer);
	}

	/* The defaults with verbose: the same lines and three of the runtime's own. */
	buffer = display_to_string(&global, &global.initial, 1);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		CHECK(strstr(buffer, "  [host] ZOMP_LEVELS_SUPPORTED = '1'\n  [host] ZOMP_NUM_PROCS = '4'\n  [host] ZOMP_SPIN_LIMIT = '4096'\nOPENMP DISPLAY ENVIRONMENT END\n") != NULL);
		free(buffer);
	}

	/* Variables set: every one shows its value; OMP_NESTED follows max-active-levels-var. */
	table_clear(&table);
	table_set(&table, "OMP_DYNAMIC", "true");
	table_set(&table, "OMP_NUM_THREADS", "4,3");
	table_set(&table, "OMP_THREAD_LIMIT", "16");
	table_set(&table, "OMP_SCHEDULE", "guided,4");
	table_set(&table, "OMP_STACKSIZE", "10M");
	table_set(&table, "OMP_WAIT_POLICY", "active");
	table_set(&table, "OMP_PROC_BIND", "spread,close");
	table_set(&table, "OMP_MAX_TASK_PRIORITY", "5");
	table_set(&table, "OMP_DISPLAY_AFFINITY", "true");
	table_set(&table, "OMP_AFFINITY_FORMAT", "x %n");
	table_set(&table, "OMP_ALLOCATOR", "omp_high_bw_mem_alloc");
	table_set(&table, "OMP_NUM_TEAMS", "2");
	table_set(&table, "OMP_TEAMS_THREAD_LIMIT", "7");
	errors = load_table(&global, &table, 8, 4);
	CHECK_I64(errors, 0);
	buffer = display_to_string(&global, &global.initial, 1);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		snprintf(expected, sizeof(expected), "%s%s", set_text, verbose_text);
		CHECK_STR(buffer, expected);
		free(buffer);
	}

	/* Without verbose the runtime's own lines are absent. */
	buffer = display_to_string(&global, &global.initial, 0);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		snprintf(expected, sizeof(expected), "%sOPENMP DISPLAY ENVIRONMENT END\n", set_text);
		CHECK_STR(buffer, expected);
		free(buffer);
	}

	/* The data-environment values come from the task argument, the others from global. */
	task = global.initial;
	task.dyn = 0;
	task.nthreads[0] = 9;
	task.nthreads_count = 1;
	task.max_active_levels = 1;
	buffer = display_to_string(&global, &task, 0);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		CHECK(strstr(buffer, "  [host] OMP_DYNAMIC = 'false'\n") != NULL);
		CHECK(strstr(buffer, "  [host] OMP_NUM_THREADS = '9'\n") != NULL);
		CHECK(strstr(buffer, "  [host] OMP_NESTED = 'false'\n") != NULL);
		CHECK(strstr(buffer, "  [host] OMP_STACKSIZE = '10485760B'\n") != NULL);
		free(buffer);
	}

	/* A level of 2 shows OMP_NESTED true. */
	task.max_active_levels = 2;
	buffer = display_to_string(&global, &task, 0);
	CHECK(buffer != NULL);
	if (buffer != NULL) {
		CHECK(strstr(buffer, "  [host] OMP_NESTED = 'true'\n") != NULL);
		free(buffer);
	}
}

/*
 * Case 5b: zomp_icv_init and the device ICVs.
 */
static void
test_init(void)
{
	struct zomp_task_icv task;
	const char *format;

	/*
	 * The library's constructor made the first call at load, with the
	 * levels the runtime builds (1), so zomp_global and the device ICVs
	 * are filled and a call with another value changes nothing.
	 */
	zomp_icv_init(2);
	CHECK_I64(zomp_global.levels_supported, 1);
	CHECK(zomp_global.num_procs >= 1);
	CHECK_I64(atomic_load_explicit(&zomp_device.nteams, memory_order_relaxed), zomp_global.nteams);
	CHECK_I64(atomic_load_explicit(&zomp_device.teams_thread_limit, memory_order_relaxed), zomp_global.teams_thread_limit);
	format = atomic_load_explicit(&zomp_device.affinity_format, memory_order_acquire);
	CHECK(format == zomp_global.affinity_format);

	/* The initial task's ICVs are those of zomp_global. */
	zomp_icv_initial_task(&task);
	CHECK_U64(task.nthreads_count, zomp_global.initial.nthreads_count);
	CHECK_I64(task.nthreads[0], zomp_global.initial.nthreads[0]);
	CHECK_I64(task.thread_limit, zomp_global.initial.thread_limit);
	CHECK_I64(task.level, 0);

	/* A second call does nothing: neither the levels nor a changed device ICV. */
	atomic_store_explicit(&zomp_device.nteams, 77, memory_order_relaxed);
	zomp_icv_init(5);
	CHECK_I64(zomp_global.levels_supported, 1);
	CHECK_I64(atomic_load_explicit(&zomp_device.nteams, memory_order_relaxed), 77);
}

/*
 * Starts this program again as the init child with an environment; keeps
 * its standard error.
 */
static int
run_init_child(
	char *const environment[],
	char *output,
	size_t size)
{
	char *arguments[3];
	int channel[2];
	int status;
	pid_t child;
	ssize_t count;
	size_t used;

	/* Makes the pipe that carries the child's standard error. */
	if (pipe(channel) != 0)
		abort();

	/* Starts the child: it only redirects its standard error and starts the program again. */
	arguments[0] = (char *)program_path;
	arguments[1] = (char *)"init-child";
	arguments[2] = NULL;
	child = fork();
	if (child < 0)
		abort();
	if (child == 0) {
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

	/* Reports how the child ended: its exit status, or -1 for a signal. */
	if (waitpid(child, &status, 0) < 0)
		return -1;
	if (!WIFEXITED(status))
		return -1;

	/* Succeeded: the child exited. */
	return WEXITSTATUS(status);
}

/*
 * Case 5c: zomp_icv_init's display and warnings in a fresh process.
 */
static void
test_init_environment(void)
{
	char *verbose_environment[] = { "OMP_DISPLAY_ENV=verbose", "OMP_NUM_THREADS=2,1", "OMP_MAX_ACTIVE_LEVELS=3", NULL };
	char *true_environment[] = { "OMP_DISPLAY_ENV=TRUE", "OMP_DYNAMIC=true", NULL };
	char *false_environment[] = { "OMP_DISPLAY_ENV=false", "OMP_NUM_THREADS=3", NULL };
	char *empty_environment[] = { NULL };
	char *bad_environment[] = { "OMP_DYNAMIC=maybe", "OMP_THREAD_LIMIT=5", NULL };
	char output[8192];
	int status;

	/*
	 * verbose: the display with the runtime's own lines.  The constructor
	 * made the first call with the 1 level the runtime builds, so the
	 * requested 3 active levels are clamped to 1 and nested is false; the
	 * child's own call with 3 changes nothing and shows nothing again.
	 */
	status = run_init_child(verbose_environment, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strncmp(output, "OPENMP DISPLAY ENVIRONMENT BEGIN\n  _OPENMP = '200505'\n", 54) == 0);
	CHECK(strstr(output, "  [host] OMP_NUM_THREADS = '2,1'\n") != NULL);
	CHECK(strstr(output, "  [host] OMP_MAX_ACTIVE_LEVELS = '1'\n") != NULL);
	CHECK(strstr(output, "  [host] OMP_NESTED = 'false'\n") != NULL);
	CHECK(strstr(output, "  [host] ZOMP_LEVELS_SUPPORTED = '1'\n") != NULL);
	CHECK(strstr(output, "OPENMP DISPLAY ENVIRONMENT BEGIN\n") == output);
	CHECK(strstr(output + 1, "OPENMP DISPLAY ENVIRONMENT BEGIN\n") == NULL);
	CHECK(strstr(output, "  [host] ZOMP_NUM_PROCS = '") != NULL);
	CHECK(strstr(output, "OPENMP DISPLAY ENVIRONMENT END\n") != NULL);

	/* true: the display without the runtime's own lines. */
	status = run_init_child(true_environment, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strncmp(output, "OPENMP DISPLAY ENVIRONMENT BEGIN\n", 33) == 0);
	CHECK(strstr(output, "  [host] OMP_DYNAMIC = 'true'\n") != NULL);
	CHECK(strstr(output, "ZOMP_") == NULL);
	CHECK(strstr(output, "OPENMP DISPLAY ENVIRONMENT END\n") != NULL);

	/* false and unset: nothing is written. */
	status = run_init_child(false_environment, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK_STR(output, "");
	status = run_init_child(empty_environment, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK_STR(output, "");

	/* A malformed variable gives one warning line and no display. */
	status = run_init_child(bad_environment, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK_STR(output, "libzomp: ignoring OMP_DYNAMIC=maybe: expected true or false\n");
}

/*
 * Case 6: omp_get_wtime and omp_get_wtick.
 */
static void
test_timing(void)
{
	struct timespec before;
	struct timespec after;
	struct timespec resolution;
	double first;
	double second;
	double tick;
	double low;
	double high;
	int round;

	/* The time is the monotonic clock's, in seconds: between two readings of it. */
	clock_gettime(CLOCK_MONOTONIC, &before);
	first = omp_get_wtime();
	clock_gettime(CLOCK_MONOTONIC, &after);
	low = (double)before.tv_sec + (double)before.tv_nsec / 1000000000.0;
	high = (double)after.tv_sec + (double)after.tv_nsec / 1000000000.0;
	CHECK(first >= low);
	CHECK(first <= high);

	/* The clock never goes back, and it moves on. */
	first = omp_get_wtime();
	second = first;
	for (round = 0;
	     round < 100000000 && second <= first;
	     round++)
		second = omp_get_wtime();
	CHECK(second > first);
	CHECK(first >= 0.0);

	/* The resolution is positive, finer than a second, and the clock's own. */
	tick = omp_get_wtick();
	CHECK(tick > 0.0);
	CHECK(tick < 1.0);
	clock_getres(CLOCK_MONOTONIC, &resolution);
	low = (double)resolution.tv_sec + (double)resolution.tv_nsec / 1000000000.0;
	CHECK(tick >= low * 0.999999);
	CHECK(tick <= low * 1.000001);
}

/*
 * Case 7: values of any length and random strings.
 */
static void
test_random(void)
{
	struct zomp_global_icv defaults;
	struct zomp_global_icv global;
	struct table table;
	char value[320];
	size_t length;
	size_t index;
	size_t variable;
	int round;
	int errors;
	int null_error;
	int saved;

	/* Keeps the warnings away from the output: descriptor 2 goes to /dev/null. */
	fflush(stderr);
	saved = dup(2);
	null_error = open("/dev/null", O_WRONLY);
	CHECK(null_error >= 0);
	if (null_error < 0)
		return;
	dup2(null_error, 2);
	close(null_error);

	/* Loads the defaults once to compare with. */
	table_clear(&table);
	zomp_icv_load(&defaults, table_lookup, &table, 4, 8);

	/* Gives each variable ten thousand random strings. */
	for (variable = 0;
	     variable < sizeof(variable_names) / sizeof(variable_names[0]);
	     variable++) {
		for (round = 0;
		     round < 10000;
		     round++) {
			/* Makes a string of 0 to 40 characters, now and then up to 300. */
			length = random_next() % 41;
			if (random_next() % 50 == 0)
				length = random_next() % 301;
			for (index = 0;
			     index < length;
			     index++)
				value[index] = random_alphabet[random_next() % (sizeof(random_alphabet) - 1)];
			value[length] = '\0';

			/* Loads it: it must return, stay in range, and leave a rejected variable's default. */
			table_clear(&table);
			table_set(&table, variable_names[variable], value);
			errors = zomp_icv_load(&global, table_lookup, &table, 4, 8);
			if (errors != 0 && errors != 1) {
				CHECK_I64(errors, 0);
				break;
			}
			check_ranges(&global, variable_names[variable]);
			if (errors == 1 && !same_icvs(&global, &defaults)) {
				printf("random: %s=\"%s\" was rejected but changed an ICV\n", variable_names[variable], value);
				CHECK(same_icvs(&global, &defaults));
				break;
			}
		}
	}

	/* Gives the real standard error back. */
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
}

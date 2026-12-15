/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ICVs of the OpenMP runtime: the environment variables, the initial
 * data environment, the inheritance by a new team, the environment display,
 * and the helpers every module shares.
 */

#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "omp.h"
#include "zomp.h"
#include "zomp_icv.h"

/*
 * The value of the _OPENMP macro the environment display shows.
 */
#define ZOMP_OPENMP_VERSION "200505"

/*
 * How many characters of a malformed value the warning line shows; a
 * longer value is cut and ends with "...".
 */
#define WARNING_VALUE_MAX 64

/*
 * The number of elements of an array whose size the compiler knows.
 */
#define ARRAY_LENGTH(array) (sizeof(array) / sizeof((array)[0]))

/*
 * How one environment variable turned out when it was read.
 *
 * LOAD_UNSET: the variable is not in the environment.  LOAD_SET: it is
 * well-formed and its value was stored.  LOAD_BAD: it is malformed; the
 * default stays and a warning was written.
 */
enum load_result {
	LOAD_UNSET = 0,
	LOAD_SET = 1,
	LOAD_BAD = 2
};

/*
 * One word of a variable's vocabulary and the value it stands for.
 *
 * The tables of words below are constant; a word is matched without
 * regard to case and surrounding blanks.
 */
struct keyword {
	const char *name;
	uint32_t value;
};

/*
 * The source of the values one zomp_icv_load call reads, and what it
 * remembers between the variables.
 *
 * max_active_levels is decided after every variable is read, because three
 * of them take part; this keeps what each said (only well-formed ones
 * count).  One instance lives on the stack of zomp_icv_load.
 */
struct load_state {
	zomp_env_lookup lookup;
	void *arg;
	struct zomp_global_icv *global;
	int max_active_set;
	int32_t max_active_value;
	int nested_set;
	int nested_value;
	int list_many;
};

/*
 * The position a parser has reached in a variable's value (the OMP_PLACES
 * parser): the next character and the end of the value.
 */
struct cursor {
	const char *position;
	const char *end;
};

/*
 * The booleans true and false (OMP_DYNAMIC, OMP_NESTED, OMP_CANCELLATION,
 * OMP_DISPLAY_AFFINITY, and OMP_PROC_BIND's single words).
 */
static const struct keyword boolean_words[] = {
	{ "true", 1 },
	{ "false", 0 }
};

/*
 * The modifiers of OMP_SCHEDULE ([OMP52] 21.2.1).
 */
static const struct keyword schedule_modifier_words[] = {
	{ "monotonic", ZOMP_SCHED_MONOTONIC },
	{ "nonmonotonic", ZOMP_SCHED_NONMONOTONIC }
};

/*
 * The kinds of OMP_SCHEDULE ([OMP52] 21.2.1); runtime is not one.
 */
static const struct keyword schedule_kind_words[] = {
	{ "static", ZOMP_SCHED_STATIC },
	{ "dynamic", ZOMP_SCHED_DYNAMIC },
	{ "guided", ZOMP_SCHED_GUIDED },
	{ "auto", ZOMP_SCHED_AUTO }
};

/*
 * The elements of an OMP_PROC_BIND list ([OMP52] 21.1.7) and the
 * omp_proc_bind_t value of each.
 */
static const struct keyword proc_bind_element_words[] = {
	{ "primary", omp_proc_bind_primary },
	{ "master", omp_proc_bind_master },
	{ "close", omp_proc_bind_close },
	{ "spread", omp_proc_bind_spread }
};

/*
 * The values of OMP_WAIT_POLICY ([OMP52] 21.2.3).
 */
static const struct keyword wait_policy_words[] = {
	{ "active", ZOMP_WAIT_ACTIVE },
	{ "passive", ZOMP_WAIT_PASSIVE }
};

/*
 * The values of OMP_DISPLAY_ENV ([OMP52] 21.7).
 */
static const struct keyword display_env_words[] = {
	{ "false", ZOMP_DISPLAY_ENV_FALSE },
	{ "true", ZOMP_DISPLAY_ENV_TRUE },
	{ "verbose", ZOMP_DISPLAY_ENV_VERBOSE }
};

/*
 * The values of OMP_TARGET_OFFLOAD ([OMP52] 21.2.8); only the syntax is
 * checked, so no value matters.
 */
static const struct keyword offload_words[] = {
	{ "mandatory", 0 },
	{ "disabled", 0 },
	{ "default", 0 }
};

/*
 * The abstract names of OMP_PLACES ([OMP52] Table 21.1); only the syntax is
 * checked, so no value matters.
 */
static const struct keyword places_words[] = {
	{ "sockets", 0 },
	{ "cores", 0 },
	{ "ll_caches", 0 },
	{ "numa_domains", 0 },
	{ "threads", 0 }
};

/*
 * The predefined allocators OMP_ALLOCATOR accepts ([OMP52] Table 6.3) by
 * name, with their omp_allocator_handle_t values; the display names the
 * initial def-allocator-var from here too.
 */
static const struct keyword allocator_words[] = {
	{ "omp_default_mem_alloc", omp_default_mem_alloc },
	{ "omp_large_cap_mem_alloc", omp_large_cap_mem_alloc },
	{ "omp_const_mem_alloc", omp_const_mem_alloc },
	{ "omp_high_bw_mem_alloc", omp_high_bw_mem_alloc },
	{ "omp_low_lat_mem_alloc", omp_low_lat_mem_alloc },
	{ "omp_cgroup_mem_alloc", omp_cgroup_mem_alloc },
	{ "omp_pteam_mem_alloc", omp_pteam_mem_alloc },
	{ "omp_thread_mem_alloc", omp_thread_mem_alloc }
};

/*
 * The initial affinity-format-var, which [OMP52] 21.2.5 leaves to the
 * implementation; the fields are those of [OMP52] Table 21.2.
 */
static const char default_affinity_format[] = "level %L thread %n of %N pid %P tid %i";

/*
 * The process's global ICVs.
 *
 * Written once by zomp_icv_init under pthread_once, read-only afterwards;
 * all zero before.
 */
struct zomp_global_icv zomp_global;

/*
 * The process's device ICVs that routines set.
 *
 * Set by zomp_icv_init, then read and written atomically; all zero before.
 */
struct zomp_device_icv zomp_device;

/*
 * The active levels the first caller of zomp_icv_init asked for; 0 until
 * then.  The first caller wins (compare-and-swap), and the once routine
 * reads it.
 */
static _Atomic int32_t init_levels_supported;

/*
 * Guards the one-time work of zomp_icv_init.
 */
static pthread_once_t init_once = PTHREAD_ONCE_INIT;

/* Looks up a variable in the process environment. */
static const char *env_getenv(const char *name, void *arg);

/* Does the one-time work of zomp_icv_init. */
static void init_once_routine(void);

/* Fills global with the defaults. */
static void set_defaults(struct zomp_global_icv *global, int32_t num_procs, int32_t levels_supported);

/* Decides max-active-levels-var after every variable was read. */
static void decide_max_active_levels(struct load_state *state);

/* Writes the one warning line of a malformed variable. */
static void warn_ignored(const char *name, const char *value, const char *why);

/* Tells whether a character is white space of the C locale. */
static int is_blank(char c);

/* Tells whether a character is an ASCII letter. */
static int is_letter(char c);

/* Turns an ASCII upper case letter into lower case. */
static char lower_ascii(char c);

/* Narrows a range of characters to the part without surrounding white space. */
static void trim_span(const char **begin, const char **end);

/* Finds the first occurrence of a character in a range, or the end. */
static const char *find_char(const char *begin, const char *end, char c);

/* Reads an unsigned decimal number made of digits only. */
static int parse_unsigned(const char *begin, const char *end, uint64_t *value);

/* Reads a number of at least minimum that fits in int32_t. */
static int parse_int32(const char *begin, const char *end, uint64_t minimum, int32_t *value);

/* Compares a range, without regard to case and surrounding blanks, with a lower case word. */
static int keyword_equal(const char *begin, const char *end, const char *word);

/* Finds the word of a table that a range equals. */
static int keyword_find(const char *begin, const char *end, const struct keyword *words, size_t count, uint32_t *value);

/* Reads the list of OMP_NUM_THREADS. */
static int parse_thread_list(const char *text, int32_t *list, uint32_t *count);

/* Reads the value of OMP_SCHEDULE. */
static int parse_schedule(const char *text, uint32_t *schedule, uint64_t *chunk);

/* Reads the value of OMP_STACKSIZE. */
static int parse_stacksize(const char *text, size_t *bytes);

/* Reads the value of OMP_PROC_BIND. */
static int parse_proc_bind(const char *text, uint32_t *bind, int *many);

/* Checks the syntax of the value of OMP_PLACES. */
static int check_places(const char *text);

/* Moves the cursor over white space. */
static void cursor_skip_blanks(struct cursor *cursor);

/* Reads a decimal number, with a sign when allowed, at the cursor. */
static int cursor_number(struct cursor *cursor, int allow_sign, uint64_t *magnitude);

/* Reads one item of a place's list of resources. */
static int places_resource_interval(struct cursor *cursor);

/* Reads one place, either a braced list of resources or one resource. */
static int places_place(struct cursor *cursor, int *exclusion);

/* Reads the optional ":length[:stride]" after a place or a resource. */
static int places_interval_tail(struct cursor *cursor);

/* Reads an abstract name of OMP_PLACES. */
static int places_abstract_name(struct cursor *cursor);

/* Reads a boolean variable. */
static int load_boolean(struct load_state *state, const char *name, int *value);

/* Reads a variable that is a number of at least minimum. */
static int load_int32(struct load_state *state, const char *name, uint64_t minimum, int32_t *value);

/* Reads OMP_DYNAMIC. */
static int load_dynamic(struct load_state *state);

/* Reads OMP_NUM_THREADS. */
static int load_num_threads(struct load_state *state);

/* Reads OMP_THREAD_LIMIT. */
static int load_thread_limit(struct load_state *state);

/* Reads OMP_MAX_ACTIVE_LEVELS and OMP_NESTED. */
static int load_levels(struct load_state *state);

/* Reads OMP_PLACES and OMP_PROC_BIND. */
static int load_affinity(struct load_state *state);

/* Reads OMP_SCHEDULE. */
static int load_schedule(struct load_state *state);

/* Reads OMP_STACKSIZE and OMP_WAIT_POLICY. */
static int load_stack_and_wait(struct load_state *state);

/* Reads OMP_DISPLAY_AFFINITY and OMP_AFFINITY_FORMAT. */
static int load_display_affinity(struct load_state *state);

/* Reads OMP_CANCELLATION, OMP_DEFAULT_DEVICE and OMP_TARGET_OFFLOAD. */
static int load_device_variables(struct load_state *state);

/* Reads OMP_MAX_TASK_PRIORITY and OMP_ALLOCATOR. */
static int load_task_variables(struct load_state *state);

/* Reads OMP_NUM_TEAMS, OMP_TEAMS_THREAD_LIMIT and OMP_DISPLAY_ENV. */
static int load_teams_and_display(struct load_state *state);

/* Writes one display line whose value is text. */
static void display_text(FILE *out, const char *name, const char *text);

/* Writes one display line whose value is a number. */
static void display_number(FILE *out, const char *name, long number);

/*
 * Fills global with the defaults and the environment's values.
 *
 * Procedure referenced: [OMP52] 21 (each variable's syntax), 21.1.2,
 * 21.1.4, 21.1.5 and 21.1.7 (the variables that decide
 * max-active-levels-var).
 */
int
zomp_icv_load(
	struct zomp_global_icv *global,
	zomp_env_lookup lookup,
	void *arg,
	int32_t num_procs,
	int32_t levels_supported)
{
	struct load_state state;
	int errors;

	/* Starts from the defaults of every ICV. */
	set_defaults(global, num_procs, levels_supported);

	/* Prepares to read the variables from the caller's source. */
	memset(&state, 0, sizeof(state));
	state.lookup = lookup;
	state.arg = arg;
	state.global = global;

	/* Reads each variable; a malformed one keeps its default and counts. */
	errors = 0;
	errors += load_dynamic(&state);
	errors += load_num_threads(&state);
	errors += load_thread_limit(&state);
	errors += load_levels(&state);
	errors += load_affinity(&state);
	errors += load_schedule(&state);
	errors += load_stack_and_wait(&state);
	errors += load_display_affinity(&state);
	errors += load_device_variables(&state);
	errors += load_task_variables(&state);
	errors += load_teams_and_display(&state);

	/* Decides max-active-levels-var from the variables that were read. */
	decide_max_active_levels(&state);

	/* Reports how many variables were malformed. */
	return errors;
}

/*
 * Fills zomp_global and zomp_device from the process environment, once.
 */
void
zomp_icv_init(
	int32_t levels_supported)
{
	int32_t expected;

	/* Lets the first caller's number of levels win. */
	expected = 0;
	atomic_compare_exchange_strong_explicit(&init_levels_supported,
						&expected,
						levels_supported,
						memory_order_relaxed,
						memory_order_relaxed);

	/* Runs the one-time work once, whichever thread comes first. */
	pthread_once(&init_once, init_once_routine);
}

/*
 * Copies the initial task's ICVs.
 */
void
zomp_icv_initial_task(
	struct zomp_task_icv *icv)
{
	/* Starts the task from the ICVs the environment described. */
	*icv = zomp_global.initial;
}

/*
 * Makes the ICVs of an implicit task of a new team.
 *
 * Procedure referenced: [OMP52] 2.4 (how the per-data environment ICVs
 * work: an nthreads-var list of two or more elements loses its first).
 */
void
zomp_icv_child(
	struct zomp_task_icv *child,
	const struct zomp_task_icv *parent,
	uint32_t team_size)
{
	uint32_t index;

	/* Inherits every ICV of the encountering task. */
	*child = *parent;

	/* Counts the new parallel region in levels-var. */
	child->level = parent->level + 1;

	/* Counts it in active-levels-var only when it has more than one thread. */
	if (team_size >= 2)
		child->active_level = parent->active_level + 1;

	/* Keeps a list of one element; a longer list gives the next level its element. */
	if (parent->nthreads_count >= 2) {
		for (index = 0;
		     index + 1 < parent->nthreads_count;
		     index++)
			child->nthreads[index] = parent->nthreads[index + 1];

		child->nthreads[parent->nthreads_count - 1] = 0;
		child->nthreads_count = parent->nthreads_count - 1;
	}
}

/*
 * Writes the OpenMP environment display.
 *
 * Procedure referenced: [OMP52] 18.15 (the BEGIN and END lines, the
 * _OPENMP line and the NAME = 'VALUE' lines) and 21.7.
 */
void
zomp_icv_display(
	const struct zomp_global_icv *global,
	const struct zomp_task_icv *task,
	int verbose,
	FILE *out)
{
	char text[64];
	char schedule_text[96];
	char list_text[ZOMP_NTHREADS_LIST_MAX * 12 + 1];
	const char *kind_text;
	const char *modifier_text;
	const char *wait_text;
	const char *bind_text;
	const char *allocator_text;
	size_t used;
	size_t index;
	uint32_t kind;

	/* Begins the display and shows the version of the specification. */
	fprintf(out, "OPENMP DISPLAY ENVIRONMENT BEGIN\n");
	fprintf(out, "  _OPENMP = '%s'\n", ZOMP_OPENMP_VERSION);

	/* Shows dyn-var. */
	if (task->dyn != 0)
		display_text(out, "OMP_DYNAMIC", "true");
	else
		display_text(out, "OMP_DYNAMIC", "false");

	/* Shows nthreads-var as its comma separated list. */
	list_text[0] = '\0';
	used = 0;
	for (index = 0;
	     index < task->nthreads_count;
	     index++) {
		if (index == 0)
			used += (size_t)snprintf(list_text + used, sizeof(list_text) - used, "%ld", (long)task->nthreads[index]);
		else
			used += (size_t)snprintf(list_text + used, sizeof(list_text) - used, ",%ld", (long)task->nthreads[index]);
	}
	display_text(out, "OMP_NUM_THREADS", list_text);

	/* Shows thread-limit-var and max-active-levels-var. */
	display_number(out, "OMP_THREAD_LIMIT", (long)task->thread_limit);
	display_number(out, "OMP_MAX_ACTIVE_LEVELS", (long)task->max_active_levels);

	/* Shows OMP_NESTED: true when max-active-levels-var is above 1 ([OMP52] 18.15). */
	if (task->max_active_levels > 1)
		display_text(out, "OMP_NESTED", "true");
	else
		display_text(out, "OMP_NESTED", "false");

	/* Names the kind of run-sched-var and its modifier. */
	kind = task->run_sched & ZOMP_SCHED_KIND_MASK;
	if (kind == ZOMP_SCHED_DYNAMIC)
		kind_text = "DYNAMIC";
	else if (kind == ZOMP_SCHED_GUIDED)
		kind_text = "GUIDED";
	else if (kind == ZOMP_SCHED_AUTO)
		kind_text = "AUTO";
	else
		kind_text = "STATIC";
	if ((task->run_sched & ZOMP_SCHED_MONOTONIC) != 0)
		modifier_text = "MONOTONIC:";
	else if ((task->run_sched & ZOMP_SCHED_NONMONOTONIC) != 0)
		modifier_text = "NONMONOTONIC:";
	else
		modifier_text = "";

	/* Shows run-sched-var with its chunk when it has one. */
	if (task->run_chunk != 0)
		snprintf(schedule_text, sizeof(schedule_text), "%s%s,%llu", modifier_text, kind_text, (unsigned long long)task->run_chunk);
	else
		snprintf(schedule_text, sizeof(schedule_text), "%s%s", modifier_text, kind_text);
	display_text(out, "OMP_SCHEDULE", schedule_text);

	/* Shows stacksize-var in bytes, or says that the library default is used. */
	if (global->stacksize == 0) {
		display_text(out, "OMP_STACKSIZE", "default");
	} else {
		snprintf(text, sizeof(text), "%lluB", (unsigned long long)global->stacksize);
		display_text(out, "OMP_STACKSIZE", text);
	}

	/* Shows wait-policy-var. */
	if (global->wait_policy == ZOMP_WAIT_ACTIVE)
		wait_text = "ACTIVE";
	else if (global->wait_policy == ZOMP_WAIT_PASSIVE)
		wait_text = "PASSIVE";
	else
		wait_text = "DEFAULT";
	display_text(out, "OMP_WAIT_POLICY", wait_text);

	/* Shows bind-var; the places are not kept (there is no affinity). */
	if (task->bind == (uint32_t)omp_proc_bind_true)
		bind_text = "TRUE";
	else if (task->bind == (uint32_t)omp_proc_bind_primary)
		bind_text = "PRIMARY";
	else if (task->bind == (uint32_t)omp_proc_bind_close)
		bind_text = "CLOSE";
	else if (task->bind == (uint32_t)omp_proc_bind_spread)
		bind_text = "SPREAD";
	else
		bind_text = "FALSE";
	display_text(out, "OMP_PROC_BIND", bind_text);
	display_text(out, "OMP_PLACES", "");

	/* Shows cancel-var, which stays false: the runtime has no cancellation. */
	display_text(out, "OMP_CANCELLATION", "false");

	/* Shows default-device-var and max-task-priority-var. */
	display_number(out, "OMP_DEFAULT_DEVICE", (long)task->default_device);
	display_number(out, "OMP_MAX_TASK_PRIORITY", (long)global->max_task_priority);

	/* Shows display-affinity-var and affinity-format-var. */
	if (global->display_affinity != 0)
		display_text(out, "OMP_DISPLAY_AFFINITY", "true");
	else
		display_text(out, "OMP_DISPLAY_AFFINITY", "false");
	display_text(out, "OMP_AFFINITY_FORMAT", global->affinity_format);

	/* Shows def-allocator-var by the name of its predefined allocator. */
	allocator_text = allocator_words[0].name;
	for (index = 0;
	     index < ARRAY_LENGTH(allocator_words);
	     index++) {
		if ((int32_t)allocator_words[index].value == task->def_allocator)
			allocator_text = allocator_words[index].name;
	}
	display_text(out, "OMP_ALLOCATOR", allocator_text);

	/* Shows target-offload-var, which stays default: there is no device. */
	display_text(out, "OMP_TARGET_OFFLOAD", "DEFAULT");

	/* Shows nteams-var and teams-thread-limit-var as the environment gave them. */
	display_number(out, "OMP_NUM_TEAMS", (long)global->nteams);
	display_number(out, "OMP_TEAMS_THREAD_LIMIT", (long)global->teams_thread_limit);

	/* Shows the implementation-defined values only when asked to. */
	if (verbose != 0) {
		display_number(out, "ZOMP_LEVELS_SUPPORTED", (long)global->levels_supported);
		display_number(out, "ZOMP_NUM_PROCS", (long)global->num_procs);
		display_number(out, "ZOMP_SPIN_LIMIT", (long)global->spin_limit);
	}

	/* Ends the display. */
	fprintf(out, "OPENMP DISPLAY ENVIRONMENT END\n");
}

/*
 * Reports a fatal condition of the runtime on the standard error and aborts.
 */
void
zomp_fatal(
	const char *format,
	...)
{
	static const char prefix[] = "libzomp: ";
	char line[512];
	va_list arguments;
	size_t length;
	size_t room;
	ssize_t written;
	int formatted;

	/*
	 * Formats the line on the stack with no stdio lock; room keeps one byte
	 * for the newline, and a longer message is cut.
	 */
	memcpy(line, prefix, sizeof(prefix) - 1);
	length = sizeof(prefix) - 1;
	room = sizeof(line) - length - 1;
	va_start(arguments, format);
	formatted = vsnprintf(line + length, room, format, arguments);
	va_end(arguments);
	if (formatted > 0)
		length += (size_t)formatted < room ? (size_t)formatted : room - 1;
	line[length] = '\n';
	length++;

	/* Writes it in one call; nothing can be done when the write fails. */
	written = write(2, line, length);
	(void)written;

	/* Stops the program: the runtime cannot go on correctly. */
	abort();
}

/*
 * Lets a polling thread give way to others now and then.
 */
void
zomp_spin_hint(
	uint32_t iteration)
{
	uint32_t polls_made;
	uint32_t rest;

	/* Counts this poll too: the first poll is number 1. */
	polls_made = iteration + 1;

	/* Yields only once in ZOMP_SPIN_YIELD_INTERVAL polls; the others return at once. */
	rest = polls_made % ZOMP_SPIN_YIELD_INTERVAL;
	if (rest != 0)
		return;

	/* Gives the processor to a thread that may be the one being waited for. */
	sched_yield();
}

/*
 * Looks up a variable in the process environment.
 */
static const char *
env_getenv(
	const char *name,
	void *arg)
{
	const char *value;

	UNUSED_PARAMETER(arg);

	/* Asks the C library for the variable. */
	value = getenv(name);

	/* Reports the value, or NULL when the variable is not set. */
	return value;
}

/*
 * Does the one-time work of zomp_icv_init.
 *
 * Reads the environment into zomp_global, makes the device ICVs from it
 * and shows the environment when OMP_DISPLAY_ENV asks.  It takes no
 * runtime lock.
 */
static void
init_once_routine(void)
{
	long online;
	int32_t num_procs;
	int32_t levels_supported;
	int verbose;

	/* Counts the processors online, at least one. */
	online = sysconf(_SC_NPROCESSORS_ONLN);
	num_procs = 1;
	if (online >= 1 && online <= INT32_MAX)
		num_procs = (int32_t)online;

	/* Reads the number of levels the first caller of zomp_icv_init gave. */
	levels_supported = atomic_load_explicit(&init_levels_supported, memory_order_relaxed);

	/* Fills the global ICVs from the process environment. */
	zomp_icv_load(&zomp_global, env_getenv, NULL, num_procs, levels_supported);

	/*
	 * Makes the device ICVs from the initial values; they are atomic so a
	 * routine may change them while another thread reads.
	 */
	atomic_store_explicit(&zomp_device.nteams, zomp_global.nteams, memory_order_relaxed);
	atomic_store_explicit(&zomp_device.teams_thread_limit, zomp_global.teams_thread_limit, memory_order_relaxed);
	atomic_store_explicit(&zomp_device.affinity_format, zomp_global.affinity_format, memory_order_release);

	/* Shows the environment at the start of the program when asked to. */
	if (zomp_global.display_env != ZOMP_DISPLAY_ENV_FALSE) {
		verbose = 0;
		if (zomp_global.display_env == ZOMP_DISPLAY_ENV_VERBOSE)
			verbose = 1;
		zomp_icv_display(&zomp_global, &zomp_global.initial, verbose, stderr);
	}
}

/*
 * Fills global with the defaults.
 *
 * Procedure referenced: [OMP52] 2.2 Table 2.1 (the ICVs and their initial
 * values; those the specification leaves to the implementation are in
 * zomp_icv.h).
 */
static void
set_defaults(
	struct zomp_global_icv *global,
	int32_t num_procs,
	int32_t levels_supported)
{
	struct zomp_task_icv *initial;

	/* Clears every field, so none is left from an earlier use. */
	memset(global, 0, sizeof(*global));

	/* Takes the processors and levels the caller reports, within range. */
	if (num_procs < 1)
		num_procs = 1;
	if (levels_supported < 1)
		levels_supported = 1;
	if (levels_supported > ZOMP_LEVELS_SUPPORTED_MAX)
		levels_supported = ZOMP_LEVELS_SUPPORTED_MAX;
	global->num_procs = num_procs;
	global->levels_supported = levels_supported;

	/* Sets the ICVs of global scope. */
	global->stacksize = 0;
	global->wait_policy = ZOMP_WAIT_DEFAULT;
	global->spin_limit = ZOMP_SPIN_DEFAULT;
	global->display_env = ZOMP_DISPLAY_ENV_FALSE;
	global->display_affinity = 0;
	memcpy(global->affinity_format, default_affinity_format, sizeof(default_affinity_format));
	global->max_task_priority = 0;
	global->nteams = 0;
	global->teams_thread_limit = 0;

	/* Sets the ICVs of the initial task. */
	initial = &global->initial;
	initial->nthreads[0] = num_procs;
	initial->nthreads_count = 1;
	initial->run_sched = ZOMP_SCHED_STATIC;
	initial->run_chunk = 0;
	initial->dyn = 0;
	initial->level = 0;
	initial->active_level = 0;
	initial->max_active_levels = 1;
	initial->thread_limit = ZOMP_THREAD_LIMIT_DEFAULT;
	initial->default_device = 0;
	initial->def_allocator = omp_default_mem_alloc;
	initial->bind = (uint32_t)omp_proc_bind_false;
}

/*
 * Decides max-active-levels-var after every variable was read.
 *
 * Procedure referenced: [OMP52] 21.1.2 and 21.1.7 (a list of more than one
 * element gives the supported levels), 21.1.4 and 21.1.5 (OMP_MAX_ACTIVE_LEVELS
 * and OMP_NESTED override them).
 */
static void
decide_max_active_levels(
	struct load_state *state)
{
	struct zomp_global_icv *global;
	int32_t levels;

	global = state->global;

	/* Takes the first variable that applies, in the order of zomp_icv_load's comment. */
	if (state->max_active_set != 0) {
		levels = state->max_active_value;
		if (levels > global->levels_supported)
			levels = global->levels_supported;
	} else if (state->nested_set != 0) {
		levels = 1;
		if (state->nested_value != 0)
			levels = global->levels_supported;
	} else if (global->initial.nthreads_count >= 2 || state->list_many != 0) {
		levels = global->levels_supported;
	} else {
		levels = 1;
	}

	/* Stores it in the initial task. */
	global->initial.max_active_levels = levels;
}

/*
 * Writes the one warning line of a malformed variable.
 */
static void
warn_ignored(
	const char *name,
	const char *value,
	const char *why)
{
	char shown[WARNING_VALUE_MAX + 4];
	size_t index;

	/*
	 * Copies the start of the value for the warning, with any character
	 * that is not printable replaced, so the warning stays one line.
	 */
	for (index = 0;
	     index < WARNING_VALUE_MAX && value[index] != '\0';
	     index++) {
		shown[index] = value[index];
		if ((unsigned char)value[index] < 0x20 || (unsigned char)value[index] == 0x7f)
			shown[index] = '?';
	}
	shown[index] = '\0';

	/* Marks a value that was cut. */
	if (value[index] != '\0')
		strcat(shown, "...");

	/* Writes the line in one call. */
	fprintf(stderr, "libzomp: ignoring %s=%s: %s\n", name, shown, why);
}

/*
 * Tells whether a character is white space of the C locale.
 */
static int
is_blank(
	char c)
{
	/* The characters isspace accepts in the C locale. */
	if (c == ' ' || c == '\t' || c == '\n')
		return 1;
	if (c == '\v' || c == '\f' || c == '\r')
		return 1;

	/* Any other character is not white space. */
	return 0;
}

/*
 * Tells whether a character is an ASCII letter.
 */
static int
is_letter(
	char c)
{
	/* Accepts a to z and A to Z, independent of the locale. */
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= 'A' && c <= 'Z')
		return 1;

	/* Any other character is not a letter. */
	return 0;
}

/*
 * Turns an ASCII upper case letter into lower case.
 */
static char
lower_ascii(
	char c)
{
	/* Changes only A to Z, independent of the locale. */
	if (c >= 'A' && c <= 'Z')
		return (char)(c + ('a' - 'A'));

	/* Leaves every other character as it is. */
	return c;
}

/*
 * Narrows a range of characters to the part without surrounding white space.
 */
static void
trim_span(
	const char **begin,
	const char **end)
{
	const char *start;
	const char *stop;
	int blank;

	start = *begin;
	stop = *end;

	/* Drops leading white space. */
	while (start < stop) {
		blank = is_blank(*start);
		if (blank == 0)
			break;

		start++;
	}

	/* Drops trailing white space. */
	while (stop > start) {
		blank = is_blank(stop[-1]);
		if (blank == 0)
			break;

		stop--;
	}

	/* Hands the narrowed range back. */
	*begin = start;
	*end = stop;
}

/*
 * Finds the first occurrence of a character in a range, or the end.
 */
static const char *
find_char(
	const char *begin,
	const char *end,
	char c)
{
	const char *cursor;

	/* Scans for the character. */
	for (cursor = begin;
	     cursor < end;
	     cursor++) {
		if (*cursor == c)
			return cursor;
	}

	/* Reports the end of the range when the character is not in it. */
	return end;
}

/*
 * Reads an unsigned decimal number made of digits only.
 *
 * No sign, no blank inside; the number must fit in 64 bits.
 */
static int
parse_unsigned(
	const char *begin,
	const char *end,
	uint64_t *value)
{
	const char *cursor;
	uint64_t number;
	uint64_t digit;

	trim_span(&begin, &end);

	/* Refuses an empty value. */
	if (begin == end)
		return 0;

	/* Accumulates the digits, refusing a character that is not one and an overflow. */
	number = 0;
	for (cursor = begin;
	     cursor < end;
	     cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return 0;

		digit = (uint64_t)(*cursor - '0');
		if (number > (UINT64_MAX - digit) / 10)
			return 0;

		number = number * 10 + digit;
	}

	/* Succeeded: the number is in range. */
	*value = number;
	return 1;
}

/*
 * Reads a number of at least minimum that fits in int32_t.
 */
static int
parse_int32(
	const char *begin,
	const char *end,
	uint64_t minimum,
	int32_t *value)
{
	uint64_t number;
	int ok;

	/* Reads the digits. */
	number = 0;
	ok = parse_unsigned(begin, end, &number);
	if (ok == 0)
		return 0;

	/* Refuses a number outside the range. */
	if (number < minimum || number > (uint64_t)INT32_MAX)
		return 0;

	/* Succeeded: the number fits. */
	*value = (int32_t)number;
	return 1;
}

/*
 * Compares a range, without regard to case and surrounding blanks, with a
 * lower case word.
 */
static int
keyword_equal(
	const char *begin,
	const char *end,
	const char *word)
{
	size_t length;
	size_t index;
	char lower;

	trim_span(&begin, &end);

	/* Refuses a range of another length. */
	length = strlen(word);
	if ((size_t)(end - begin) != length)
		return 0;

	/* Compares the characters one by one. */
	for (index = 0;
	     index < length;
	     index++) {
		lower = lower_ascii(begin[index]);
		if (lower != word[index])
			return 0;
	}

	/* Succeeded: the range is the word. */
	return 1;
}

/*
 * Finds the word of a table that a range equals.
 */
static int
keyword_find(
	const char *begin,
	const char *end,
	const struct keyword *words,
	size_t count,
	uint32_t *value)
{
	size_t index;
	int matches;

	/* Compares the range with each word of the table. */
	for (index = 0;
	     index < count;
	     index++) {
		matches = keyword_equal(begin, end, words[index].name);
		if (matches != 0) {
			*value = words[index].value;
			return 1;
		}
	}

	/* Refuses a range that is none of the words. */
	return 0;
}

/*
 * Reads the list of OMP_NUM_THREADS.
 *
 * Procedure referenced: [OMP52] 21.1.2 (a comma separated list of positive
 * integers).
 */
static int
parse_thread_list(
	const char *text,
	int32_t *list,
	uint32_t *count)
{
	const char *start;
	const char *end;
	const char *comma;
	int32_t number;
	uint32_t used;
	int ok;

	start = text;
	end = text + strlen(text);

	/* Reads one element at a time; an empty element or a ninth one is malformed. */
	used = 0;
	for (;;) {
		comma = find_char(start, end, ',');

		ok = parse_int32(start, comma, 1, &number);
		if (ok == 0)
			return 0;

		if (used >= ZOMP_NTHREADS_LIST_MAX)
			return 0;

		list[used] = number;
		used++;

		if (comma == end)
			break;

		start = comma + 1;
	}

	/* Succeeded: the list is stored. */
	*count = used;
	return 1;
}

/*
 * Reads the value of OMP_SCHEDULE.
 *
 * Procedure referenced: [OMP52] 21.2.1 ([modifier:]kind[, chunk]).
 */
static int
parse_schedule(
	const char *text,
	uint32_t *schedule,
	uint64_t *chunk)
{
	const char *begin;
	const char *end;
	const char *colon;
	const char *comma;
	const char *kind_begin;
	const char *kind_end;
	uint32_t modifier;
	uint32_t kind;
	uint64_t chunk_value;
	int ok;

	begin = text;
	end = text + strlen(text);
	trim_span(&begin, &end);

	/* Takes the optional modifier before a colon that comes before any comma. */
	modifier = 0;
	kind_begin = begin;
	colon = find_char(begin, end, ':');
	comma = find_char(begin, end, ',');
	if (colon < comma) {
		ok = keyword_find(begin, colon, schedule_modifier_words, ARRAY_LENGTH(schedule_modifier_words), &modifier);
		if (ok == 0)
			return 0;

		kind_begin = colon + 1;
	}

	/* Takes the kind, which ends at the comma of the chunk. */
	kind_end = find_char(kind_begin, end, ',');
	kind = 0;
	ok = keyword_find(kind_begin, kind_end, schedule_kind_words, ARRAY_LENGTH(schedule_kind_words), &kind);
	if (ok == 0)
		return 0;

	/* Takes the chunk when there is one: a positive number. */
	chunk_value = 0;
	if (kind_end != end) {
		ok = parse_unsigned(kind_end + 1, end, &chunk_value);
		if (ok == 0)
			return 0;

		if (chunk_value == 0)
			return 0;
	}

	/* Succeeded: the schedule is stored. */
	*schedule = kind | modifier;
	*chunk = chunk_value;
	return 1;
}

/*
 * Reads the value of OMP_STACKSIZE.
 *
 * Procedure referenced: [OMP52] 21.2.2 (size[unit], unit B, K, M or G, K
 * when there is none, white space allowed between size and unit).
 */
static int
parse_stacksize(
	const char *text,
	size_t *bytes)
{
	const char *begin;
	const char *end;
	const char *cursor;
	uint64_t number;
	uint64_t multiplier;
	uint64_t total;
	char unit;
	int blank;
	int ok;

	begin = text;
	end = text + strlen(text);
	trim_span(&begin, &end);

	/* Takes the digits of the size. */
	cursor = begin;
	while (cursor < end && *cursor >= '0' && *cursor <= '9')
		cursor++;
	number = 0;
	ok = parse_unsigned(begin, cursor, &number);
	if (ok == 0)
		return 0;

	/* Refuses a size of zero: the size is positive. */
	if (number == 0)
		return 0;

	/* Takes the unit after optional blanks; none means kilobytes. */
	while (cursor < end) {
		blank = is_blank(*cursor);
		if (blank == 0)
			break;

		cursor++;
	}
	multiplier = 1024;
	if (cursor < end) {
		unit = lower_ascii(*cursor);
		if (unit == 'b')
			multiplier = 1;
		else if (unit == 'k')
			multiplier = 1024;
		else if (unit == 'm')
			multiplier = 1024 * 1024;
		else if (unit == 'g')
			multiplier = 1024 * 1024 * 1024;
		else
			return 0;

		/* Refuses anything after the unit. */
		cursor++;
		if (cursor != end)
			return 0;
	}

	/* Refuses a size in bytes that overflows. */
	if (number > UINT64_MAX / multiplier)
		return 0;
	total = number * multiplier;
	if (total > (uint64_t)SIZE_MAX)
		return 0;

	/* Succeeded: the size is stored. */
	*bytes = (size_t)total;
	return 1;
}

/*
 * Reads the value of OMP_PROC_BIND.
 *
 * Procedure referenced: [OMP52] 21.1.7 (true, false, or a comma separated
 * list of primary, master, close and spread).
 */
static int
parse_proc_bind(
	const char *text,
	uint32_t *bind,
	int *many)
{
	const char *start;
	const char *end;
	const char *comma;
	uint32_t first;
	uint32_t element;
	uint32_t single;
	size_t count;
	int ok;

	start = text;
	end = text + strlen(text);

	/* Takes the single words true and false. */
	ok = keyword_find(start, end, boolean_words, ARRAY_LENGTH(boolean_words), &single);
	if (ok != 0) {
		*bind = (uint32_t)omp_proc_bind_false;
		if (single != 0)
			*bind = (uint32_t)omp_proc_bind_true;
		*many = 0;
		return 1;
	}

	/* Reads the list; the first element is the policy of the outermost level. */
	first = 0;
	count = 0;
	for (;;) {
		comma = find_char(start, end, ',');

		ok = keyword_find(start, comma, proc_bind_element_words, ARRAY_LENGTH(proc_bind_element_words), &element);
		if (ok == 0)
			return 0;

		if (count == 0)
			first = element;
		count++;

		if (comma == end)
			break;

		start = comma + 1;
	}

	/* Succeeded: the policy and whether the list has two elements or more are stored. */
	*bind = first;
	*many = 0;
	if (count >= 2)
		*many = 1;
	return 1;
}

/*
 * Checks the syntax of the value of OMP_PLACES.
 *
 * Procedure referenced: [OMP52] 21.1.6 (the grammar of the value; the
 * places themselves are not used, there is no affinity).
 */
static int
check_places(
	const char *text)
{
	struct cursor cursor;
	int exclusion;
	int letter;
	int ok;

	cursor.position = text;
	cursor.end = text + strlen(text);
	cursor_skip_blanks(&cursor);

	/* Refuses an empty value. */
	if (cursor.position == cursor.end)
		return 0;

	/* Takes an abstract name when the value starts with a letter. */
	letter = is_letter(*cursor.position);
	if (letter != 0) {
		ok = places_abstract_name(&cursor);
		if (ok == 0)
			return 0;

		cursor_skip_blanks(&cursor);
		if (cursor.position != cursor.end)
			return 0;

		return 1;
	}

	/* Otherwise reads the comma separated list of places and intervals. */
	for (;;) {
		exclusion = 0;
		ok = places_place(&cursor, &exclusion);
		if (ok == 0)
			return 0;

		/* An excluded place has no interval. */
		if (exclusion == 0) {
			ok = places_interval_tail(&cursor);
			if (ok == 0)
				return 0;
		}

		cursor_skip_blanks(&cursor);
		if (cursor.position == cursor.end)
			break;

		if (*cursor.position != ',')
			return 0;

		cursor.position++;
	}

	/* Succeeded: the value follows the grammar. */
	return 1;
}

/*
 * Moves the cursor over white space.
 */
static void
cursor_skip_blanks(
	struct cursor *cursor)
{
	int blank;

	/* Skips the blanks that may stand between the tokens. */
	while (cursor->position < cursor->end) {
		blank = is_blank(*cursor->position);
		if (blank == 0)
			break;

		cursor->position++;
	}
}

/*
 * Reads a decimal number, with a sign when allowed, at the cursor.
 */
static int
cursor_number(
	struct cursor *cursor,
	int allow_sign,
	uint64_t *magnitude)
{
	const char *start;
	uint64_t number;
	uint64_t digit;

	cursor_skip_blanks(cursor);

	/* Takes a sign when the number may be signed. */
	if (allow_sign != 0 && cursor->position < cursor->end) {
		if (*cursor->position == '-' || *cursor->position == '+')
			cursor->position++;
	}

	/* Reads the digits, refusing an overflow. */
	start = cursor->position;
	number = 0;
	while (cursor->position < cursor->end &&
	       *cursor->position >= '0' &&
	       *cursor->position <= '9') {
		digit = (uint64_t)(*cursor->position - '0');
		if (number > (UINT64_MAX - digit) / 10)
			return 0;

		number = number * 10 + digit;
		cursor->position++;
	}

	/* Refuses a number without a digit. */
	if (cursor->position == start)
		return 0;

	/* Succeeded: the magnitude of the number is stored. */
	*magnitude = number;
	return 1;
}

/*
 * Reads one item of a place's list of resources.
 *
 * An item is "!" resource, or resource with an optional ":count[:stride]".
 */
static int
places_resource_interval(
	struct cursor *cursor)
{
	uint64_t number;
	int ok;

	cursor_skip_blanks(cursor);

	/* Takes an exclusion, which has no interval. */
	if (cursor->position < cursor->end && *cursor->position == '!') {
		cursor->position++;
		ok = cursor_number(cursor, 0, &number);
		if (ok == 0)
			return 0;

		return 1;
	}

	/* Takes the resource and its optional count and stride. */
	ok = cursor_number(cursor, 0, &number);
	if (ok == 0)
		return 0;

	ok = places_interval_tail(cursor);
	if (ok == 0)
		return 0;

	/* Succeeded: one item was read. */
	return 1;
}

/*
 * Reads one place, either a braced list of resources or one resource.
 *
 * A leading "!" excludes the place; exclusion tells the caller so (an
 * excluded place has no interval).
 */
static int
places_place(
	struct cursor *cursor,
	int *exclusion)
{
	uint64_t number;
	int ok;

	cursor_skip_blanks(cursor);

	/* Takes the exclusion operator. */
	if (cursor->position < cursor->end && *cursor->position == '!') {
		*exclusion = 1;
		cursor->position++;
		cursor_skip_blanks(cursor);
	}

	/* Takes a single resource. */
	if (cursor->position == cursor->end || *cursor->position != '{') {
		ok = cursor_number(cursor, 0, &number);
		if (ok == 0)
			return 0;

		return 1;
	}

	/* Takes a braced list of resources. */
	cursor->position++;
	for (;;) {
		ok = places_resource_interval(cursor);
		if (ok == 0)
			return 0;

		cursor_skip_blanks(cursor);
		if (cursor->position == cursor->end)
			return 0;

		if (*cursor->position == '}') {
			cursor->position++;
			break;
		}

		if (*cursor->position != ',')
			return 0;

		cursor->position++;
	}

	/* Succeeded: one place was read. */
	return 1;
}

/*
 * Reads the optional ":length[:stride]" after a place or a resource.
 *
 * The length is positive; the stride is an integer.
 */
static int
places_interval_tail(
	struct cursor *cursor)
{
	uint64_t number;
	int ok;

	cursor_skip_blanks(cursor);

	/* Accepts no tail. */
	if (cursor->position == cursor->end || *cursor->position != ':')
		return 1;

	/* Reads the length, which is positive. */
	cursor->position++;
	ok = cursor_number(cursor, 0, &number);
	if (ok == 0)
		return 0;

	if (number == 0)
		return 0;

	/* Reads the stride when there is one. */
	cursor_skip_blanks(cursor);
	if (cursor->position < cursor->end && *cursor->position == ':') {
		cursor->position++;
		ok = cursor_number(cursor, 1, &number);
		if (ok == 0)
			return 0;
	}

	/* Succeeded: the tail follows the grammar. */
	return 1;
}

/*
 * Reads an abstract name of OMP_PLACES.
 *
 * One of sockets, cores, ll_caches, numa_domains and threads, with an
 * optional positive number of places in parentheses.
 */
static int
places_abstract_name(
	struct cursor *cursor)
{
	const char *start;
	const char *name_end;
	uint32_t ignored;
	uint64_t number;
	int letter;
	int ok;

	/* Takes the word: letters and underscores. */
	start = cursor->position;
	name_end = start;
	while (name_end < cursor->end) {
		letter = is_letter(*name_end);
		if (letter == 0 && *name_end != '_')
			break;

		name_end++;
	}

	/* Refuses a word that is not one of the predefined names. */
	ok = keyword_find(start, name_end, places_words, ARRAY_LENGTH(places_words), &ignored);
	if (ok == 0)
		return 0;

	/* Takes the optional "(" positive number ")". */
	cursor->position = name_end;
	cursor_skip_blanks(cursor);
	if (cursor->position < cursor->end && *cursor->position == '(') {
		cursor->position++;
		ok = cursor_number(cursor, 0, &number);
		if (ok == 0)
			return 0;

		if (number == 0)
			return 0;

		cursor_skip_blanks(cursor);
		if (cursor->position == cursor->end || *cursor->position != ')')
			return 0;

		cursor->position++;
	}

	/* Succeeded: the name follows the grammar. */
	return 1;
}

/*
 * Reads a boolean variable.
 */
static int
load_boolean(
	struct load_state *state,
	const char *name,
	int *value)
{
	const char *text;
	uint32_t parsed;
	int ok;

	/* Looks the variable up. */
	text = state->lookup(name, state->arg);
	if (text == NULL)
		return LOAD_UNSET;

	/* Refuses a value that is neither true nor false. */
	ok = keyword_find(text, text + strlen(text), boolean_words, ARRAY_LENGTH(boolean_words), &parsed);
	if (ok == 0) {
		warn_ignored(name, text, "expected true or false");
		return LOAD_BAD;
	}

	/* Succeeded: the value is stored. */
	*value = (int)parsed;
	return LOAD_SET;
}

/*
 * Reads a variable that is a number of at least minimum.
 */
static int
load_int32(
	struct load_state *state,
	const char *name,
	uint64_t minimum,
	int32_t *value)
{
	const char *text;
	int32_t parsed;
	int ok;

	/* Looks the variable up. */
	text = state->lookup(name, state->arg);
	if (text == NULL)
		return LOAD_UNSET;

	/* Refuses a value that is not a number in range. */
	ok = parse_int32(text, text + strlen(text), minimum, &parsed);
	if (ok == 0) {
		if (minimum == 0)
			warn_ignored(name, text, "expected a non-negative integer that fits in 31 bits");
		else
			warn_ignored(name, text, "expected a positive integer that fits in 31 bits");
		return LOAD_BAD;
	}

	/* Succeeded: the value is stored. */
	*value = parsed;
	return LOAD_SET;
}

/*
 * Reads OMP_DYNAMIC.
 */
static int
load_dynamic(
	struct load_state *state)
{
	int value;
	int result;

	/* Reads dyn-var's initial value. */
	value = 0;
	result = load_boolean(state, "OMP_DYNAMIC", &value);
	if (result == LOAD_BAD)
		return 1;

	if (result == LOAD_SET)
		state->global->initial.dyn = value;

	/* Succeeded: no malformed variable. */
	return 0;
}

/*
 * Reads OMP_NUM_THREADS.
 */
static int
load_num_threads(
	struct load_state *state)
{
	const char *text;
	int32_t list[ZOMP_NTHREADS_LIST_MAX];
	uint32_t count;
	uint32_t index;
	int ok;

	/* Looks the variable up. */
	text = state->lookup("OMP_NUM_THREADS", state->arg);
	if (text == NULL)
		return 0;

	/* Refuses a value that is not a list of positive numbers. */
	count = 0;
	ok = parse_thread_list(text, list, &count);
	if (ok == 0) {
		warn_ignored("OMP_NUM_THREADS", text, "expected a list of at most 8 positive integers");
		return 1;
	}

	/* Stores the list as nthreads-var. */
	for (index = 0;
	     index < count;
	     index++)
		state->global->initial.nthreads[index] = list[index];
	state->global->initial.nthreads_count = count;

	/* Succeeded: no malformed variable. */
	return 0;
}

/*
 * Reads OMP_THREAD_LIMIT.
 */
static int
load_thread_limit(
	struct load_state *state)
{
	int32_t value;
	int result;

	/* Reads thread-limit-var's initial value. */
	value = 0;
	result = load_int32(state, "OMP_THREAD_LIMIT", 1, &value);
	if (result == LOAD_BAD)
		return 1;

	if (result == LOAD_SET)
		state->global->initial.thread_limit = value;

	/* Succeeded: no malformed variable. */
	return 0;
}

/*
 * Reads OMP_MAX_ACTIVE_LEVELS and OMP_NESTED.
 *
 * Only remembers what they said; decide_max_active_levels uses it.
 */
static int
load_levels(
	struct load_state *state)
{
	int32_t levels;
	int nested;
	int result;
	int errors;

	errors = 0;

	/* Reads OMP_MAX_ACTIVE_LEVELS, a non-negative number. */
	levels = 0;
	result = load_int32(state, "OMP_MAX_ACTIVE_LEVELS", 0, &levels);
	if (result == LOAD_BAD) {
		errors++;
	} else if (result == LOAD_SET) {
		state->max_active_set = 1;
		state->max_active_value = levels;
	}

	/* Reads OMP_NESTED, true or false. */
	nested = 0;
	result = load_boolean(state, "OMP_NESTED", &nested);
	if (result == LOAD_BAD) {
		errors++;
	} else if (result == LOAD_SET) {
		state->nested_set = 1;
		state->nested_value = nested;
	}

	/* Reports how many of the two were malformed. */
	return errors;
}

/*
 * Reads OMP_PLACES and OMP_PROC_BIND.
 */
static int
load_affinity(
	struct load_state *state)
{
	const char *text;
	uint32_t bind;
	int many;
	int ok;
	int errors;

	errors = 0;

	/* Checks the syntax of OMP_PLACES; the value is not used. */
	text = state->lookup("OMP_PLACES", state->arg);
	if (text != NULL) {
		ok = check_places(text);
		if (ok == 0) {
			warn_ignored("OMP_PLACES", text, "not a list of places or an abstract name");
			errors++;
		}
	}

	/* Reads bind-var, and remembers whether the list has two elements or more. */
	text = state->lookup("OMP_PROC_BIND", state->arg);
	if (text != NULL) {
		bind = 0;
		many = 0;
		ok = parse_proc_bind(text, &bind, &many);
		if (ok == 0) {
			warn_ignored("OMP_PROC_BIND", text, "expected true, false or a list of primary, master, close and spread");
			errors++;
		} else {
			state->global->initial.bind = bind;
			state->list_many = many;
		}
	}

	/* Reports how many of the two were malformed. */
	return errors;
}

/*
 * Reads OMP_SCHEDULE.
 */
static int
load_schedule(
	struct load_state *state)
{
	const char *text;
	uint32_t schedule;
	uint64_t chunk;
	int ok;

	/* Looks the variable up. */
	text = state->lookup("OMP_SCHEDULE", state->arg);
	if (text == NULL)
		return 0;

	/* Refuses a value that is not [modifier:]kind[,chunk]. */
	schedule = 0;
	chunk = 0;
	ok = parse_schedule(text, &schedule, &chunk);
	if (ok == 0) {
		warn_ignored("OMP_SCHEDULE", text, "expected [monotonic:|nonmonotonic:]static|dynamic|guided|auto[,positive chunk]");
		return 1;
	}

	/* Stores run-sched-var. */
	state->global->initial.run_sched = schedule;
	state->global->initial.run_chunk = chunk;

	/* Succeeded: no malformed variable. */
	return 0;
}

/*
 * Reads OMP_STACKSIZE and OMP_WAIT_POLICY.
 */
static int
load_stack_and_wait(
	struct load_state *state)
{
	const char *text;
	size_t bytes;
	uint32_t policy;
	int ok;
	int errors;

	errors = 0;

	/* Reads stacksize-var. */
	text = state->lookup("OMP_STACKSIZE", state->arg);
	if (text != NULL) {
		bytes = 0;
		ok = parse_stacksize(text, &bytes);
		if (ok == 0) {
			warn_ignored("OMP_STACKSIZE", text, "expected a positive size with the unit B, K, M or G");
			errors++;
		} else {
			state->global->stacksize = bytes;
		}
	}

	/* Reads wait-policy-var and the number of polls it means. */
	text = state->lookup("OMP_WAIT_POLICY", state->arg);
	if (text != NULL) {
		policy = 0;
		ok = keyword_find(text, text + strlen(text), wait_policy_words, ARRAY_LENGTH(wait_policy_words), &policy);
		if (ok == 0) {
			warn_ignored("OMP_WAIT_POLICY", text, "expected active or passive");
			errors++;
		} else if (policy == ZOMP_WAIT_ACTIVE) {
			state->global->wait_policy = ZOMP_WAIT_ACTIVE;
			state->global->spin_limit = ZOMP_SPIN_ACTIVE;
		} else {
			state->global->wait_policy = ZOMP_WAIT_PASSIVE;
			state->global->spin_limit = ZOMP_SPIN_PASSIVE;
		}
	}

	/* Reports how many of the two were malformed. */
	return errors;
}

/*
 * Reads OMP_DISPLAY_AFFINITY and OMP_AFFINITY_FORMAT.
 */
static int
load_display_affinity(
	struct load_state *state)
{
	const char *text;
	size_t length;
	int value;
	int result;
	int errors;

	errors = 0;

	/* Reads display-affinity-var. */
	value = 0;
	result = load_boolean(state, "OMP_DISPLAY_AFFINITY", &value);
	if (result == LOAD_BAD)
		errors++;
	else if (result == LOAD_SET)
		state->global->display_affinity = value;

	/* Reads affinity-format-var, whose blanks and case are significant. */
	text = state->lookup("OMP_AFFINITY_FORMAT", state->arg);
	if (text != NULL) {
		length = strlen(text);
		if (length >= ZOMP_AFFINITY_FORMAT_MAX) {
			warn_ignored("OMP_AFFINITY_FORMAT", text, "longer than the 255 characters kept");
			errors++;
		} else {
			memcpy(state->global->affinity_format, text, length + 1);
		}
	}

	/* Reports how many of the two were malformed. */
	return errors;
}

/*
 * Reads OMP_CANCELLATION, OMP_DEFAULT_DEVICE and OMP_TARGET_OFFLOAD.
 */
static int
load_device_variables(
	struct load_state *state)
{
	const char *text;
	uint32_t ignored;
	int value;
	int32_t device;
	int result;
	int ok;
	int errors;

	errors = 0;

	/* Checks OMP_CANCELLATION's syntax; cancellation stays off. */
	value = 0;
	result = load_boolean(state, "OMP_CANCELLATION", &value);
	if (result == LOAD_BAD)
		errors++;

	/* Reads default-device-var. */
	device = 0;
	result = load_int32(state, "OMP_DEFAULT_DEVICE", 0, &device);
	if (result == LOAD_BAD)
		errors++;
	else if (result == LOAD_SET)
		state->global->initial.default_device = device;

	/* Checks OMP_TARGET_OFFLOAD's syntax; there is no device. */
	text = state->lookup("OMP_TARGET_OFFLOAD", state->arg);
	if (text != NULL) {
		ok = keyword_find(text, text + strlen(text), offload_words, ARRAY_LENGTH(offload_words), &ignored);
		if (ok == 0) {
			warn_ignored("OMP_TARGET_OFFLOAD", text, "expected mandatory, disabled or default");
			errors++;
		}
	}

	/* Reports how many of the three were malformed. */
	return errors;
}

/*
 * Reads OMP_MAX_TASK_PRIORITY and OMP_ALLOCATOR.
 *
 * Procedure referenced: [OMP52] 21.2.9 and 21.5.1 (only the name of a
 * predefined allocator; the forms that make a new allocator are not
 * supported and count as malformed).
 */
static int
load_task_variables(
	struct load_state *state)
{
	const char *text;
	int32_t priority;
	uint32_t handle;
	int result;
	int ok;
	int errors;

	errors = 0;

	/* Reads max-task-priority-var. */
	priority = 0;
	result = load_int32(state, "OMP_MAX_TASK_PRIORITY", 0, &priority);
	if (result == LOAD_BAD)
		errors++;
	else if (result == LOAD_SET)
		state->global->max_task_priority = priority;

	/* Reads def-allocator-var, the name of a predefined allocator. */
	text = state->lookup("OMP_ALLOCATOR", state->arg);
	if (text != NULL) {
		handle = 0;
		ok = keyword_find(text, text + strlen(text), allocator_words, ARRAY_LENGTH(allocator_words), &handle);
		if (ok == 0) {
			warn_ignored("OMP_ALLOCATOR", text, "expected the name of a predefined allocator");
			errors++;
		} else {
			state->global->initial.def_allocator = (int32_t)handle;
		}
	}

	/* Reports how many of the two were malformed. */
	return errors;
}

/*
 * Reads OMP_NUM_TEAMS, OMP_TEAMS_THREAD_LIMIT and OMP_DISPLAY_ENV.
 */
static int
load_teams_and_display(
	struct load_state *state)
{
	const char *text;
	int32_t value;
	uint32_t display;
	int result;
	int ok;
	int errors;

	errors = 0;

	/* Reads nteams-var. */
	value = 0;
	result = load_int32(state, "OMP_NUM_TEAMS", 1, &value);
	if (result == LOAD_BAD)
		errors++;
	else if (result == LOAD_SET)
		state->global->nteams = value;

	/* Reads teams-thread-limit-var. */
	value = 0;
	result = load_int32(state, "OMP_TEAMS_THREAD_LIMIT", 1, &value);
	if (result == LOAD_BAD)
		errors++;
	else if (result == LOAD_SET)
		state->global->teams_thread_limit = value;

	/* Reads what OMP_DISPLAY_ENV asks for at the start. */
	text = state->lookup("OMP_DISPLAY_ENV", state->arg);
	if (text != NULL) {
		display = 0;
		ok = keyword_find(text, text + strlen(text), display_env_words, ARRAY_LENGTH(display_env_words), &display);
		if (ok == 0) {
			warn_ignored("OMP_DISPLAY_ENV", text, "expected true, false or verbose");
			errors++;
		} else {
			state->global->display_env = (int)display;
		}
	}

	/* Reports how many of the three were malformed. */
	return errors;
}

/*
 * Writes one display line whose value is text.
 */
static void
display_text(
	FILE *out,
	const char *name,
	const char *text)
{
	/* Writes "  [host] NAME = 'VALUE'". */
	fprintf(out, "  [host] %s = '%s'\n", name, text);
}

/*
 * Writes one display line whose value is a number.
 */
static void
display_number(
	FILE *out,
	const char *name,
	long number)
{
	/* Writes "  [host] NAME = 'VALUE'". */
	fprintf(out, "  [host] %s = '%ld'\n", name, number);
}

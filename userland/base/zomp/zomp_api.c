/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP API routines other than the locks: ICV queries and
 * settings, device, affinity, teams, timing, interoperability, memory
 * management, tool control and the environment display.
 */

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "omp.h"
#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_thr.h"

/*
 * The first handle omp_init_allocator makes; handles below it are the
 * predefined allocators and omp_null_allocator.
 */
#define ALLOCATOR_HANDLE_FIRST 256

/* The last predefined allocator handle (omp_thread_mem_alloc). */
#define ALLOCATOR_PREDEFINED_LAST 8

/* How many allocator entries one chunk of the allocator table holds. */
#define ALLOCATOR_CHUNK_ENTRIES 256

/*
 * The smallest alignment of memory the allocators return: the alignment
 * malloc gives, so that every allocation suits any object.
 */
#define ALLOCATION_ALIGNMENT_MIN 16

/* The most dimensions omp_target_memcpy_rect copies. */
#define RECT_DIMS_MAX 3

/* The widest field of an affinity format; a wider request is cut to it. */
#define AFFINITY_WIDTH_MAX 65535

/*
 * The room for the text of one affinity field: a number with its sign, or
 * a host name (a longer one is cut).
 */
#define AFFINITY_FIELD_MAX 256

/*
 * What the runtime records in front of each allocation it returns, so that
 * omp_free releases it and omp_realloc knows how much to copy.
 *   raw: the block malloc returned, of which the allocation is a part.
 *   size: the size the program asked for.
 */
struct allocation_header {
	void *raw;
	size_t size;
};

/*
 * One allocator made by omp_init_allocator.
 *
 * Made and filled before it is published and never changed afterwards,
 * except for destroyed; never freed (the table's readers may use it at any
 * moment, also in a child of fork()).
 *   alignment: the alignment trait, 1 or more, a power of two.
 *   fallback: the fallback trait, an omp_atv_*_fb value.
 *   fb_handle: the fb_data trait, an allocator handle (only used with
 *     omp_atv_allocator_fb).
 *   destroyed: 1 once omp_destroy_allocator named it (relaxed: nothing
 *     else depends on it).
 */
struct allocator_entry {
	size_t alignment;
	int fallback;
	int fb_handle;
	_Atomic int destroyed;
};

/*
 * The traits an allocation request follows, from a predefined allocator or
 * an entry of the table.
 */
struct allocator_traits {
	size_t alignment;
	int fallback;
	int fb_handle;
};

/*
 * The place an expanded affinity line goes to.
 *   buffer, size: the caller's buffer and its size with the terminating NUL
 *     (nothing is written when buffer is NULL or size is 0).
 *   length: the characters the line has so far, written or not.
 */
struct affinity_output {
	char *buffer;
	size_t size;
	size_t length;
};

/*
 * The names of one field of an affinity format ([OMP52] Table 21.2).
 */
struct affinity_field_name {
	char short_name;
	const char *long_name;
};

/*
 * One copy of an affinity format made by omp_set_affinity_format.
 *   next: the copy made before this one.
 *   text: the NUL-terminated format.
 */
struct affinity_copy {
	struct affinity_copy *next;
	char text[];
};

/*
 * The copies of the affinity format omp_set_affinity_format made, newest
 * first.  A copy is never freed, because a reader may still be reading it;
 * linking them here keeps every one reachable for the life of the process.
 * Pushed with a compare-and-swap, so no lock is taken.
 */
static _Atomic(struct affinity_copy *) affinity_copies;

/*
 * The table of the allocators omp_init_allocator makes.
 *
 * ZOMP_ALLOCATORS_MAX entries in chunks of ALLOCATOR_CHUNK_ENTRIES: this is
 * the array of the chunks.  A chunk is made with calloc and published with a
 * compare-and-swap, so a slot is NULL until the first allocator of its
 * range is made.  Read with acquire loads, written without any lock, so a
 * fork() at any moment leaves the child a consistent table.  Lives as long
 * as the process.
 */
static _Atomic(struct allocator_entry *) *_Atomic allocator_chunks[ZOMP_ALLOCATORS_MAX / ALLOCATOR_CHUNK_ENTRIES];

/*
 * The number of the next allocator entry.  It only grows, up to
 * ZOMP_ALLOCATORS_MAX, after which omp_init_allocator reports
 * omp_null_allocator.
 */
static _Atomic uint32_t allocator_next;

/*
 * The fields of an affinity format, which the format names by the short or
 * the long name.
 */
static const struct affinity_field_name affinity_field_names[] = {
	{ 't', "team_num" },
	{ 'T', "num_teams" },
	{ 'L', "nesting_level" },
	{ 'n', "thread_num" },
	{ 'N', "num_threads" },
	{ 'a', "ancestor_tnum" },
	{ 'H', "host" },
	{ 'P', "process_id" },
	{ 'i', "native_thread_id" },
	{ 'A', "thread_affinity" }
};

/*
 * The mark of version 1 of the compiler's binary interface (zomp.h).
 */
const char __zomp_abi_v1[] = "zomp abi 1";

/* Forward declarations of the static functions. */
static int device_valid(int device_num);
static int multiply_overflows(size_t first, size_t second, size_t *product);
static int add_overflows(size_t first, size_t second, size_t *sum);
static void rect_copy(char *dst, const char *src, int dims, int dim, const size_t *volume, const size_t *dst_stride, const size_t *src_stride, size_t row_bytes);
static int power_of_two(size_t value);
static struct allocator_entry *allocator_find(int handle);
static int allocator_valid(int handle);
static int allocator_traits_get(int handle, struct allocator_traits *traits);
static void *block_allocate(size_t alignment, size_t size);
static void *allocate(omp_allocator_handle_t allocator, size_t alignment, size_t nmemb, size_t size, int zero);
static int allocator_trait_apply(struct allocator_entry *entry, omp_alloctrait_key_t key, omp_uintptr_t value);
static int allocator_publish(struct allocator_entry *entry, omp_allocator_handle_t *handle);
static void affinity_put(struct affinity_output *output, const char *text, size_t count);
static void affinity_pad(struct affinity_output *output, char fill, size_t count);
static void affinity_emit(struct affinity_output *output, const char *text, int numeric, int zero, int right, size_t width);
static const char *affinity_field_value(char short_name, char *scratch, size_t scratch_size, int *numeric);
static char affinity_field_find(char short_name, const char *long_name, size_t long_length);
static size_t affinity_expand(const char *format, char *buffer, size_t size);
static const char *affinity_format_current(void);

/*
 * Sets the first element of nthreads-var of the current task.
 */
void
omp_set_num_threads(
	int num_threads)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Leaves nthreads-var alone for a value below 1. */
	if (num_threads < 1)
		return;

	/* Records the number of threads a region without num_threads asks for. */
	self->cur.icv.nthreads[0] = num_threads;
}

/*
 * Reports the size of the current team.
 */
int
omp_get_num_threads(void)
{
	int32_t size;

	/* Reads the size of the calling thread's current team. */
	size = __zomp_team_size();

	/* Reports the size. */
	return (int)size;
}

/*
 * Reports the first element of nthreads-var of the current task.
 */
int
omp_get_max_threads(void)
{
	struct zomp_thread *self;
	int count;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads the number of threads a region without num_threads asks for. */
	count = (int)self->cur.icv.nthreads[0];

	/* Reports the number. */
	return count;
}

/*
 * Reports the calling thread's number in the current team.
 */
int
omp_get_thread_num(void)
{
	int32_t num;

	/* Reads the number of the calling thread in its current team. */
	num = __zomp_thread_num();

	/* Reports the number. */
	return (int)num;
}

/*
 * Reports whether an active parallel region encloses the caller.
 */
int
omp_in_parallel(void)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* An active region encloses the caller when active-levels-var is above 0. */
	if (self->cur.icv.active_level > 0)
		return 1;

	/* No active region encloses the caller. */
	return 0;
}

/*
 * Sets dyn-var of the current task.
 */
void
omp_set_dynamic(
	int dynamic_threads)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Any value but 0 turns the adjustment of the team size on. */
	if (dynamic_threads != 0)
		self->cur.icv.dyn = 1;
	else
		self->cur.icv.dyn = 0;
}

/*
 * Reports dyn-var of the current task.
 */
int
omp_get_dynamic(void)
{
	struct zomp_thread *self;
	int dynamic;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads dyn-var as 1 or 0. */
	dynamic = 0;
	if (self->cur.icv.dyn != 0)
		dynamic = 1;

	/* Reports it. */
	return dynamic;
}

/*
 * Reports cancel-var, which is always false.
 */
int
omp_get_cancellation(void)
{
	/* Cancellation is not supported. */
	return 0;
}

/*
 * Sets max-active-levels-var as the deprecated nesting switch asks.
 */
void
omp_set_nested(
	int nested)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Turns nesting on: as many active levels as the runtime builds. */
	if (nested != 0) {
		self->cur.icv.max_active_levels = zomp_global.levels_supported;
		return;
	}

	/* Turns nesting off: one active level, but never raises a smaller value. */
	if (self->cur.icv.max_active_levels > 1)
		self->cur.icv.max_active_levels = 1;
}

/*
 * Reports whether nested parallel regions may be active.
 */
int
omp_get_nested(void)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Nesting needs more than one supported active level. */
	if (zomp_global.levels_supported <= 1)
		return 0;

	/* Nesting needs max-active-levels-var above 1. */
	if (self->cur.icv.max_active_levels <= 1)
		return 0;

	/* Nesting is on while the active levels have not reached the maximum. */
	if (self->cur.icv.max_active_levels <= self->cur.icv.active_level)
		return 0;

	/* Nested active regions may be made. */
	return 1;
}

/*
 * Sets run-sched-var of the current task.
 */
void
omp_set_schedule(
	omp_sched_t kind,
	int chunk_size)
{
	struct zomp_thread *self;
	int bits;
	int base;
	uint32_t stored;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Splits the kind from the monotonic modifier it may carry. */
	bits = (int)kind;
	base = bits & ~(int)omp_sched_monotonic;

	/* Leaves run-sched-var alone for a kind the runtime does not know. */
	if (base < (int)omp_sched_static || base > (int)omp_sched_auto)
		return;

	/* Makes the kind and its modifier. */
	stored = (uint32_t)base;
	if ((bits & (int)omp_sched_monotonic) != 0)
		stored |= ZOMP_SCHED_MONOTONIC;

	/* Stores the kind, and the chunk unless it is below 1 or the kind is auto. */
	self->cur.icv.run_sched = stored;
	if (base == (int)omp_sched_auto || chunk_size < 1)
		self->cur.icv.run_chunk = 0;
	else
		self->cur.icv.run_chunk = (uint64_t)chunk_size;
}

/*
 * Reports run-sched-var of the current task.
 */
void
omp_get_schedule(
	omp_sched_t *kind,
	int *chunk_size)
{
	struct zomp_thread *self;
	int value;
	uint32_t stored;
	uint64_t chunk;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Makes the kind of the specification, with the monotonic modifier when it is set. */
	stored = self->cur.icv.run_sched;
	value = (int)(stored & ZOMP_SCHED_KIND_MASK);
	if ((stored & ZOMP_SCHED_MONOTONIC) != 0)
		value |= (int)omp_sched_monotonic;

	/* Reports the kind. */
	if (kind != NULL)
		*kind = (omp_sched_t)value;

	/* Reports the chunk, 0 for the default chunk. */
	chunk = self->cur.icv.run_chunk;
	if (chunk > (uint64_t)INT_MAX)
		chunk = (uint64_t)INT_MAX;
	if (chunk_size != NULL)
		*chunk_size = (int)chunk;
}

/*
 * Reports thread-limit-var of the current task.
 */
int
omp_get_thread_limit(void)
{
	struct zomp_thread *self;
	int limit;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads thread-limit-var. */
	limit = (int)self->cur.icv.thread_limit;

	/* Reports it. */
	return limit;
}

/*
 * Reports the nested active parallel regions the runtime builds.
 */
int
omp_get_supported_active_levels(void)
{
	int levels;

	/* Reads the number the runtime was set up with. */
	levels = (int)zomp_global.levels_supported;

	/* Reports it. */
	return levels;
}

/*
 * Sets max-active-levels-var of the current task.
 */
void
omp_set_max_active_levels(
	int max_levels)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Leaves the variable alone for a negative value. */
	if (max_levels < 0)
		return;

	/* Never keeps more levels than the runtime builds. */
	if (max_levels > zomp_global.levels_supported)
		max_levels = zomp_global.levels_supported;

	/* Records the number of nested active regions that may be made. */
	self->cur.icv.max_active_levels = max_levels;
}

/*
 * Reports max-active-levels-var of the current task.
 */
int
omp_get_max_active_levels(void)
{
	struct zomp_thread *self;
	int levels;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads max-active-levels-var. */
	levels = (int)self->cur.icv.max_active_levels;

	/* Reports it. */
	return levels;
}

/*
 * Reports the parallel regions that enclose the caller.
 */
int
omp_get_level(void)
{
	struct zomp_thread *self;
	int level;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads levels-var. */
	level = (int)self->cur.icv.level;

	/* Reports it. */
	return level;
}

/*
 * Reports the number of the caller's ancestor thread at a nesting level.
 */
int
omp_get_ancestor_thread_num(
	int level)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	int current_level;
	int hops;
	int number;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Refuses a level the caller is not nested in. */
	current_level = (int)self->cur.icv.level;
	if (level < 0 || level > current_level)
		return -1;

	/* The ancestor at the caller's own level is the caller. */
	if (level == current_level) {
		number = (int)self->cur.num;
		return number;
	}

	/* Climbs to the team of level + 1, whose primary thread is the ancestor. */
	team = self->cur.team;
	hops = current_level - level - 1;
	while (hops > 0 && team != NULL) {
		team = team->parent;
		hops--;
	}
	if (team == NULL)
		return -1;

	/* Reads the number of that primary thread in the team that encloses it. */
	number = (int)team->parent_num;

	/* Reports the ancestor's number. */
	return number;
}

/*
 * Reports the size of the team at a nesting level.
 */
int
omp_get_team_size(
	int level)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	int current_level;
	int hops;
	int size;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Refuses a level the caller is not nested in. */
	current_level = (int)self->cur.icv.level;
	if (level < 0 || level > current_level)
		return -1;

	/* Climbs to the team of the level, level 0 being the initial team. */
	team = self->cur.team;
	hops = current_level - level;
	while (hops > 0 && team != NULL) {
		team = team->parent;
		hops--;
	}
	if (team == NULL)
		return -1;

	/* Reads the team's actual size. */
	size = (int)team->size;

	/* Reports it. */
	return size;
}

/*
 * Reports the active parallel regions that enclose the caller.
 */
int
omp_get_active_level(void)
{
	struct zomp_thread *self;
	int level;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads active-levels-var. */
	level = (int)self->cur.icv.active_level;

	/* Reports it. */
	return level;
}

/*
 * Reports the thread affinity policy, which is always false.
 */
omp_proc_bind_t
omp_get_proc_bind(void)
{
	/* Thread affinity is not supported. */
	return omp_proc_bind_false;
}

/*
 * Reports the places, of which there are none.
 */
int
omp_get_num_places(void)
{
	/* There are no places. */
	return 0;
}

/*
 * Reports the processors of a place, of which there are none.
 */
int
omp_get_place_num_procs(
	int place_num)
{
	UNUSED_PARAMETER(place_num);

	/* A place that does not exist has no processors. */
	return 0;
}

/*
 * Writes the processor numbers of a place, of which there are none.
 */
void
omp_get_place_proc_ids(
	int place_num,
	int *ids)
{
	UNUSED_PARAMETER(place_num);
	UNUSED_PARAMETER(ids);

	/* There is no processor number to write. */
}

/*
 * Reports the caller's place, which does not exist.
 */
int
omp_get_place_num(void)
{
	/* The caller is bound to no place. */
	return -1;
}

/*
 * Reports the places of the caller's partition, of which there are none.
 */
int
omp_get_partition_num_places(void)
{
	/* The partition is empty. */
	return 0;
}

/*
 * Writes the place numbers of the caller's partition, of which there are none.
 */
void
omp_get_partition_place_nums(
	int *place_nums)
{
	UNUSED_PARAMETER(place_nums);

	/* There is no place number to write. */
}

/*
 * Sets affinity-format-var.
 */
void
omp_set_affinity_format(
	const char *format)
{
	struct affinity_copy *copy;
	struct affinity_copy *head;
	size_t length;
	int pushed;

	/* Leaves the variable alone when no format is given. */
	if (format == NULL)
		return;

	/* Makes a copy of the format that is never freed, because a reader may still read the old one. */
	length = strlen(format);
	copy = malloc(sizeof(*copy) + length + 1);
	if (copy == NULL)
		zomp_fatal("cannot keep the affinity format of %zu characters", length);
	memcpy(copy->text, format, length + 1);

	/* Links the copy into the list of all copies. */
	head = atomic_load_explicit(&affinity_copies, memory_order_relaxed);
	do {
		copy->next = head;
		pushed = atomic_compare_exchange_weak_explicit(&affinity_copies, &head, copy, memory_order_release, memory_order_relaxed);
	} while (pushed == 0);

	/* Publishes the copy to every thread. */
	atomic_store_explicit(&zomp_device.affinity_format, copy->text, memory_order_release);
}

/*
 * Copies affinity-format-var into the caller's buffer.
 */
__SIZE_TYPE__
omp_get_affinity_format(
	char *buffer,
	__SIZE_TYPE__ size)
{
	const char *format;
	size_t length;
	size_t count;

	/* Reads the format in force. */
	format = affinity_format_current();
	length = strlen(format);

	/* Copies as much as fits and ends it with a NUL, when there is room for one. */
	if (size != 0 && buffer != NULL) {
		count = length;
		if (count > size - 1)
			count = size - 1;
		memcpy(buffer, format, count);
		buffer[count] = '\0';
	}

	/* Reports the length of the whole format. */
	return length;
}

/*
 * Writes the caller's affinity line to the standard output.
 */
void
omp_display_affinity(
	const char *format)
{
	const char *used;
	char *line;
	size_t length;

	/* Finds the format: the caller's, or affinity-format-var when none is given. */
	used = format;
	if (used == NULL || used[0] == '\0')
		used = affinity_format_current();

	/* Measures the line, then makes room for it and its newline. */
	length = affinity_expand(used, NULL, 0);
	line = malloc(length + 2);
	if (line == NULL)
		zomp_fatal("cannot build an affinity line of %zu characters", length);

	/* Builds the line and ends it with a newline. */
	affinity_expand(used, line, length + 1);
	line[length] = '\n';

	/* Writes the line to the standard output. */
	fwrite(line, 1, length + 1, stdout);
	free(line);
}

/*
 * Builds the caller's affinity line in the caller's buffer.
 */
__SIZE_TYPE__
omp_capture_affinity(
	char *buffer,
	__SIZE_TYPE__ size,
	const char *format)
{
	const char *used;
	size_t length;
	size_t end;

	/* Finds the format: the caller's, or affinity-format-var when none is given. */
	used = format;
	if (used == NULL || used[0] == '\0')
		used = affinity_format_current();

	/* Builds the line as far as the buffer holds it; with no room nothing is written. */
	if (size == 0)
		buffer = NULL;
	length = affinity_expand(used, buffer, size);

	/* Ends the line with a NUL, inside the buffer even when the line was cut. */
	if (size != 0 && buffer != NULL) {
		end = length;
		if (end > size - 1)
			end = size - 1;
		buffer[end] = '\0';
	}

	/* Reports the length of the whole line. */
	return length;
}

/*
 * Reports the teams of the current teams region, which is one.
 */
int
omp_get_num_teams(void)
{
	/* There is no teams construct: the program runs in one team. */
	return 1;
}

/*
 * Reports the caller's team number, which is 0.
 */
int
omp_get_team_num(void)
{
	/* The only team is team 0. */
	return 0;
}

/*
 * Sets nteams-var.
 */
void
omp_set_num_teams(
	int num_teams)
{
	/* Leaves the variable alone for a value below 1. */
	if (num_teams < 1)
		return;

	/* Records the value for every thread. */
	atomic_store_explicit(&zomp_device.nteams, (int32_t)num_teams, memory_order_relaxed);
}

/*
 * Reports nteams-var.
 */
int
omp_get_max_teams(void)
{
	int32_t teams;

	/* Reads the value any thread set last. */
	teams = atomic_load_explicit(&zomp_device.nteams, memory_order_relaxed);

	/* Reports it. */
	return (int)teams;
}

/*
 * Sets teams-thread-limit-var.
 */
void
omp_set_teams_thread_limit(
	int thread_limit)
{
	/* Leaves the variable alone for a value below 1. */
	if (thread_limit < 1)
		return;

	/* Records the value for every thread. */
	atomic_store_explicit(&zomp_device.teams_thread_limit, (int32_t)thread_limit, memory_order_relaxed);
}

/*
 * Reports teams-thread-limit-var.
 */
int
omp_get_teams_thread_limit(void)
{
	int32_t limit;

	/* Reads the value any thread set last. */
	limit = atomic_load_explicit(&zomp_device.teams_thread_limit, memory_order_relaxed);

	/* Reports it. */
	return (int)limit;
}

/*
 * Reports max-task-priority-var.
 */
int
omp_get_max_task_priority(void)
{
	int priority;

	/* Reads the value OMP_MAX_TASK_PRIORITY gave. */
	priority = (int)zomp_global.max_task_priority;

	/* Reports it. */
	return priority;
}

/*
 * Reports whether the caller runs an explicit task.
 */
int
omp_in_explicit_task(void)
{
	/* The runtime has no explicit task yet. */
	return 0;
}

/*
 * Reports whether the caller runs a final task.
 */
int
omp_in_final(void)
{
	/* The runtime has no final task yet. */
	return 0;
}

/*
 * Lets the runtime release the resources of a device.
 */
int
omp_pause_resource(
	omp_pause_resource_t kind,
	int device_num)
{
	int valid;

	UNUSED_PARAMETER(kind);

	/* Only the host is a device; pausing it releases nothing and succeeds. */
	valid = device_valid(device_num);
	if (valid == 0)
		return -1;

	/* Succeeded: nothing to release on the host. */
	return 0;
}

/*
 * Lets the runtime release the resources of every device.
 */
int
omp_pause_resource_all(
	omp_pause_resource_t kind)
{
	UNUSED_PARAMETER(kind);

	/* Succeeded: nothing to release. */
	return 0;
}

/*
 * Reports the processors online.
 */
int
omp_get_num_procs(void)
{
	long count;

	/* Reads the processors online now. */
	count = sysconf(_SC_NPROCESSORS_ONLN);

	/* A failure or an empty answer still leaves the caller itself. */
	if (count < 1)
		count = 1;
	if (count > (long)INT_MAX)
		count = (long)INT_MAX;

	/* Reports the number. */
	return (int)count;
}

/*
 * Sets default-device-var of the current task.
 */
void
omp_set_default_device(
	int device_num)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Records the device target constructs use when none is named. */
	self->cur.icv.default_device = device_num;
}

/*
 * Reports default-device-var of the current task.
 */
int
omp_get_default_device(void)
{
	struct zomp_thread *self;
	int device;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads default-device-var. */
	device = (int)self->cur.icv.default_device;

	/* Reports it. */
	return device;
}

/*
 * Reports the target devices, of which there are none.
 */
int
omp_get_num_devices(void)
{
	/* The host is the only device and is not counted. */
	return 0;
}

/*
 * Reports the device the caller runs on, the host.
 */
int
omp_get_device_num(void)
{
	/* The host has the number 0. */
	return 0;
}

/*
 * Reports that the caller runs on the host.
 */
int
omp_is_initial_device(void)
{
	/* Every thread runs on the host. */
	return 1;
}

/*
 * Reports the device number of the host.
 */
int
omp_get_initial_device(void)
{
	/* The host has the number 0. */
	return 0;
}

/*
 * Allocates device memory, which is host memory.
 */
void *
omp_target_alloc(
	__SIZE_TYPE__ size,
	int device_num)
{
	void *memory;
	int valid;

	/* Refuses a device that does not exist. */
	valid = device_valid(device_num);
	if (valid == 0)
		return NULL;

	/* Allocating nothing gives nothing. */
	if (size == 0)
		return NULL;

	/* Allocates from the C library's heap. */
	memory = malloc(size);

	/* Reports the memory, NULL when there is no more. */
	return memory;
}

/*
 * Frees memory omp_target_alloc returned.
 */
void
omp_target_free(
	void *device_ptr,
	int device_num)
{
	int valid;

	/* Leaves memory of a device that does not exist alone. */
	valid = device_valid(device_num);
	if (valid == 0)
		return;

	/* Gives the memory back to the C library's heap (NULL is allowed). */
	free(device_ptr);
}

/*
 * Reports whether host memory is present on a device.
 */
int
omp_target_is_present(
	const void *ptr,
	int device_num)
{
	int valid;

	UNUSED_PARAMETER(ptr);

	/* Host memory is always present on the host. */
	valid = device_valid(device_num);

	/* Reports 1 for the host and 0 for a device that does not exist. */
	return valid;
}

/*
 * Reports whether host memory is accessible from a device.
 */
int
omp_target_is_accessible(
	const void *ptr,
	__SIZE_TYPE__ size,
	int device_num)
{
	int valid;

	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(size);

	/* Host memory is always accessible from the host. */
	valid = device_valid(device_num);

	/* Reports 1 for the host and 0 for a device that does not exist. */
	return valid;
}

/*
 * Copies memory between devices, which are all the host.
 */
int
omp_target_memcpy(
	void *dst,
	const void *src,
	__SIZE_TYPE__ length,
	__SIZE_TYPE__ dst_offset,
	__SIZE_TYPE__ src_offset,
	int dst_device_num,
	int src_device_num)
{
	size_t end;
	int dst_valid;
	int src_valid;
	int overflow;

	/* Refuses a device that does not exist. */
	dst_valid = device_valid(dst_device_num);
	src_valid = device_valid(src_device_num);
	if (dst_valid == 0 || src_valid == 0)
		return -1;

	/* Copying nothing succeeds, whatever the pointers are. */
	if (length == 0)
		return 0;

	/* Refuses a missing buffer. */
	if (dst == NULL || src == NULL)
		return -1;

	/* Refuses a range whose end does not fit in an address. */
	overflow = add_overflows(dst_offset, length, &end);
	if (overflow != 0)
		return -1;
	overflow = add_overflows(src_offset, length, &end);
	if (overflow != 0)
		return -1;

	/* Copies the bytes; the ranges may overlap. */
	memmove((char *)dst + dst_offset, (const char *)src + src_offset, length);

	/* Succeeded: the bytes are copied. */
	return 0;
}

/*
 * Copies a rectangular part of an array between devices.
 */
int
omp_target_memcpy_rect(
	void *dst,
	const void *src,
	__SIZE_TYPE__ element_size,
	int num_dims,
	const __SIZE_TYPE__ *volume,
	const __SIZE_TYPE__ *dst_offsets,
	const __SIZE_TYPE__ *src_offsets,
	const __SIZE_TYPE__ *dst_dimensions,
	const __SIZE_TYPE__ *src_dimensions,
	int dst_device_num,
	int src_device_num)
{
	size_t dst_stride[RECT_DIMS_MAX];
	size_t src_stride[RECT_DIMS_MAX];
	size_t row_bytes;
	size_t dst_base;
	size_t src_base;
	size_t span;
	size_t term;
	int dst_valid;
	int src_valid;
	int overflow;
	int dim;
	int empty;

	/* Refuses a device that does not exist. */
	dst_valid = device_valid(dst_device_num);
	src_valid = device_valid(src_device_num);
	if (dst_valid == 0 || src_valid == 0)
		return -1;

	/* Tells the most dimensions the routine copies when both pointers are NULL. */
	if (dst == NULL && src == NULL)
		return RECT_DIMS_MAX;

	/* Refuses a missing buffer, a missing array and a number of dimensions the routine does not copy. */
	if (dst == NULL || src == NULL)
		return -1;
	if (num_dims < 1 || num_dims > RECT_DIMS_MAX)
		return -1;
	if (volume == NULL || dst_offsets == NULL || src_offsets == NULL)
		return -1;
	if (dst_dimensions == NULL || src_dimensions == NULL)
		return -1;

	/* Refuses a volume that does not lie inside both arrays. */
	empty = 0;
	for (dim = 0;
	     dim < num_dims;
	     dim++) {
		if (dst_offsets[dim] > dst_dimensions[dim])
			return -1;
		if (volume[dim] > dst_dimensions[dim] - dst_offsets[dim])
			return -1;
		if (src_offsets[dim] > src_dimensions[dim])
			return -1;
		if (volume[dim] > src_dimensions[dim] - src_offsets[dim])
			return -1;
		if (volume[dim] == 0)
			empty = 1;
	}

	/* Makes the byte distance between two neighbours of each dimension, row-major. */
	dst_stride[num_dims - 1] = element_size;
	src_stride[num_dims - 1] = element_size;
	for (dim = num_dims - 2;
	     dim >= 0;
	     dim--) {
		overflow = multiply_overflows(dst_stride[dim + 1], dst_dimensions[dim + 1], &dst_stride[dim]);
		if (overflow != 0)
			return -1;
		overflow = multiply_overflows(src_stride[dim + 1], src_dimensions[dim + 1], &src_stride[dim]);
		if (overflow != 0)
			return -1;
	}

	/* Refuses an array whose size does not fit in an address. */
	overflow = multiply_overflows(dst_stride[0], dst_dimensions[0], &span);
	if (overflow != 0)
		return -1;
	overflow = multiply_overflows(src_stride[0], src_dimensions[0], &span);
	if (overflow != 0)
		return -1;

	/* A volume of no element copies nothing. */
	if (empty != 0)
		return 0;

	/* Finds where the volume starts in each array. */
	dst_base = 0;
	src_base = 0;
	for (dim = 0;
	     dim < num_dims;
	     dim++) {
		overflow = multiply_overflows(dst_offsets[dim], dst_stride[dim], &term);
		if (overflow != 0)
			return -1;
		overflow = add_overflows(dst_base, term, &dst_base);
		if (overflow != 0)
			return -1;
		overflow = multiply_overflows(src_offsets[dim], src_stride[dim], &term);
		if (overflow != 0)
			return -1;
		overflow = add_overflows(src_base, term, &src_base);
		if (overflow != 0)
			return -1;
	}

	/* Finds the bytes of one row, the run the last dimension copies at once. */
	row_bytes = volume[num_dims - 1] * element_size;

	/* Copies the volume row by row. */
	rect_copy((char *)dst + dst_base, (const char *)src + src_base, num_dims, 0, volume, dst_stride, src_stride, row_bytes);

	/* Succeeded: the volume is copied. */
	return 0;
}

/*
 * Copies memory between devices at once.
 */
int
omp_target_memcpy_async(
	void *dst,
	const void *src,
	__SIZE_TYPE__ length,
	__SIZE_TYPE__ dst_offset,
	__SIZE_TYPE__ src_offset,
	int dst_device_num,
	int src_device_num,
	int depobj_count,
	omp_depend_t *depobj_list)
{
	int error;

	UNUSED_PARAMETER(depobj_count);
	UNUSED_PARAMETER(depobj_list);

	/* Does the copy at once. */
	error = omp_target_memcpy(dst, src, length, dst_offset, src_offset, dst_device_num, src_device_num);

	/* Reports whether the copy was done. */
	return error;
}

/*
 * Copies a rectangular part of an array between devices at once.
 */
int
omp_target_memcpy_rect_async(
	void *dst,
	const void *src,
	__SIZE_TYPE__ element_size,
	int num_dims,
	const __SIZE_TYPE__ *volume,
	const __SIZE_TYPE__ *dst_offsets,
	const __SIZE_TYPE__ *src_offsets,
	const __SIZE_TYPE__ *dst_dimensions,
	const __SIZE_TYPE__ *src_dimensions,
	int dst_device_num,
	int src_device_num,
	int depobj_count,
	omp_depend_t *depobj_list)
{
	int error;

	UNUSED_PARAMETER(depobj_count);
	UNUSED_PARAMETER(depobj_list);

	/* Does the copy at once. */
	error = omp_target_memcpy_rect(dst, src, element_size, num_dims, volume, dst_offsets, src_offsets, dst_dimensions, src_dimensions, dst_device_num, src_device_num);

	/* Reports whether the copy was done. */
	return error;
}

/*
 * Refuses to associate device memory, of which there is none.
 */
int
omp_target_associate_ptr(
	const void *host_ptr,
	const void *device_ptr,
	__SIZE_TYPE__ size,
	__SIZE_TYPE__ device_offset,
	int device_num)
{
	UNUSED_PARAMETER(host_ptr);
	UNUSED_PARAMETER(device_ptr);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(device_offset);
	UNUSED_PARAMETER(device_num);

	/* The host has no separate device memory to associate. */
	return -1;
}

/*
 * Refuses to disassociate device memory, of which there is none.
 */
int
omp_target_disassociate_ptr(
	const void *ptr,
	int device_num)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(device_num);

	/* Nothing was associated. */
	return -1;
}

/*
 * Reports the device address of host memory, which is the same address.
 */
void *
omp_get_mapped_ptr(
	const void *ptr,
	int device_num)
{
	int valid;

	/* Refuses a device that does not exist. */
	valid = device_valid(device_num);
	if (valid == 0)
		return NULL;

	/* The host's memory has the same address on the host. */
	return (void *)ptr;
}

/*
 * Reports the elapsed wall clock time in seconds.
 *
 * Procedure referenced: [OMP52] 18.10.1 (seconds from an arbitrary
 * origin in the past that stays the same for the thread and, here, the
 * process; CLOCK_MONOTONIC does not go back).
 */
double
omp_get_wtime(void)
{
	struct timespec now;
	int error;

	/* Reads the monotonic clock. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		zomp_fatal("cannot read the monotonic clock");

	/* Reports the time in seconds. */
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/*
 * Reports the resolution of omp_get_wtime in seconds.
 *
 * Procedure referenced: [OMP52] 18.10.2 (the number of seconds between
 * two successive clock ticks).
 */
double
omp_get_wtick(void)
{
	struct timespec resolution;
	int error;

	/* Reads the resolution of the monotonic clock. */
	error = clock_getres(CLOCK_MONOTONIC, &resolution);
	if (error != 0)
		zomp_fatal("cannot read the resolution of the monotonic clock");

	/* Reports the resolution in seconds. */
	return (double)resolution.tv_sec + (double)resolution.tv_nsec * 1e-9;
}

/*
 * Fulfills an event, of which there are none.
 */
void
omp_fulfill_event(
	omp_event_handle_t event)
{
	UNUSED_PARAMETER(event);

	/* No detachable task exists, so no event waits to be fulfilled. */
}

/*
 * Reports the implementation-defined interoperability properties, of which there are none.
 */
int
omp_get_num_interop_properties(
	const omp_interop_t interop)
{
	UNUSED_PARAMETER(interop);

	/* The only object is omp_interop_none, which has none. */
	return 0;
}

/*
 * Reports an integer property of an interoperability object.
 */
omp_intptr_t
omp_get_interop_int(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	/* The object is omp_interop_none: it is empty. */
	if (ret_code != NULL)
		*ret_code = omp_irc_empty;

	/* There is no value. */
	return 0;
}

/*
 * Reports a pointer property of an interoperability object.
 */
void *
omp_get_interop_ptr(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	/* The object is omp_interop_none: it is empty. */
	if (ret_code != NULL)
		*ret_code = omp_irc_empty;

	/* There is no value. */
	return NULL;
}

/*
 * Reports a string property of an interoperability object.
 */
const char *
omp_get_interop_str(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	/* The object is omp_interop_none: it is empty. */
	if (ret_code != NULL)
		*ret_code = omp_irc_empty;

	/* There is no value. */
	return NULL;
}

/*
 * Reports the name of an interoperability property.
 */
const char *
omp_get_interop_name(
	const omp_interop_t interop,
	omp_interop_property_t property_id)
{
	UNUSED_PARAMETER(interop);

	/* Names the property by its row of the specification's table. */
	switch (property_id) {
	case omp_ipr_fr_id:
		return "fr_id";
	case omp_ipr_fr_name:
		return "fr_name";
	case omp_ipr_vendor:
		return "vendor";
	case omp_ipr_vendor_name:
		return "vendor_name";
	case omp_ipr_device_num:
		return "device_num";
	case omp_ipr_platform:
		return "platform";
	case omp_ipr_device:
		return "device";
	case omp_ipr_device_context:
		return "device_context";
	case omp_ipr_targetsync:
		return "targetsync";
	default:
		break;
	}

	/* The property is not one of the specification's. */
	return NULL;
}

/*
 * Reports the type description of an interoperability property.
 */
const char *
omp_get_interop_type_desc(
	const omp_interop_t interop,
	omp_interop_property_t property_id)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	/* The object is omp_interop_none: it describes nothing. */
	return NULL;
}

/*
 * Reports the description of an interoperability return code.
 */
const char *
omp_get_interop_rc_desc(
	const omp_interop_t interop,
	omp_interop_rc_t ret_code)
{
	UNUSED_PARAMETER(interop);

	/* Describes the code by its row of the specification's table. */
	switch (ret_code) {
	case omp_irc_no_value:
		return "parameters valid, no meaningful value available";
	case omp_irc_success:
		return "successful, value is usable";
	case omp_irc_empty:
		return "the object provided is equal to omp_interop_none";
	case omp_irc_out_of_range:
		return "property ID is out of range";
	case omp_irc_type_int:
		return "property type is int; use omp_get_interop_int";
	case omp_irc_type_ptr:
		return "property type is pointer; use omp_get_interop_ptr";
	case omp_irc_type_str:
		return "property type is string; use omp_get_interop_str";
	case omp_irc_other:
		return "other error";
	default:
		break;
	}

	/* The code is not one of the specification's. */
	return NULL;
}

/*
 * Makes a memory allocator with the given traits.
 */
omp_allocator_handle_t
omp_init_allocator(
	omp_memspace_handle_t memspace,
	int ntraits,
	const omp_alloctrait_t traits[])
{
	struct allocator_entry *entry;
	omp_allocator_handle_t handle;
	int index;
	int accepted;
	int valid;

	/* Only the default memory space has an allocator. */
	if (memspace != omp_default_mem_space)
		return omp_null_allocator;

	/* Refuses a count that cannot be right. */
	if (ntraits < 0)
		return omp_null_allocator;
	if (ntraits > 0 && traits == NULL)
		return omp_null_allocator;

	/* Makes the entry with the traits' defaults. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL)
		return omp_null_allocator;
	entry->alignment = 1;
	entry->fallback = (int)omp_atv_default_mem_fb;
	entry->fb_handle = 0;
	atomic_init(&entry->destroyed, 0);

	/* Applies the traits the program asked for. */
	for (index = 0;
	     index < ntraits;
	     index++) {
		accepted = allocator_trait_apply(entry, traits[index].key, traits[index].value);
		if (accepted == 0) {
			free(entry);
			return omp_null_allocator;
		}
	}

	/* Refuses a fallback to an allocator that does not exist. */
	if (entry->fallback == (int)omp_atv_allocator_fb) {
		valid = allocator_valid(entry->fb_handle);
		if (valid == 0) {
			free(entry);
			return omp_null_allocator;
		}
	}

	/* Records the entry in the table. */
	handle = omp_null_allocator;
	accepted = allocator_publish(entry, &handle);
	if (accepted == 0) {
		free(entry);
		return omp_null_allocator;
	}

	/* Succeeded: reports the handle. */
	return handle;
}

/*
 * Forgets a memory allocator omp_init_allocator made.
 */
void
omp_destroy_allocator(
	omp_allocator_handle_t allocator)
{
	struct allocator_entry *entry;

	/* Looks for the entry; a predefined allocator and a handle that was never made have none. */
	entry = allocator_find((int)allocator);
	if (entry == NULL)
		return;

	/* Marks the entry as gone; it stays in the table for any thread still reading it. */
	atomic_store_explicit(&entry->destroyed, 1, memory_order_relaxed);
}

/*
 * Sets def-allocator-var of the current task.
 */
void
omp_set_default_allocator(
	omp_allocator_handle_t allocator)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Records the allocator omp_null_allocator stands for. */
	self->cur.icv.def_allocator = (int32_t)allocator;
}

/*
 * Reports def-allocator-var of the current task.
 */
omp_allocator_handle_t
omp_get_default_allocator(void)
{
	struct zomp_thread *self;
	omp_allocator_handle_t allocator;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads def-allocator-var. */
	allocator = (omp_allocator_handle_t)self->cur.icv.def_allocator;

	/* Reports it. */
	return allocator;
}

/*
 * Allocates memory from an allocator.
 */
void *
omp_alloc(
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	void *memory;

	/* Allocates one object of the size with the allocator's alignment. */
	memory = allocate(allocator, 1, 1, size, 0);

	/* Reports the memory, NULL when there is none. */
	return memory;
}

/*
 * Allocates aligned memory from an allocator.
 */
void *
omp_aligned_alloc(
	__SIZE_TYPE__ alignment,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	void *memory;

	/* Allocates one object of the size at the alignment. */
	memory = allocate(allocator, alignment, 1, size, 0);

	/* Reports the memory, NULL when there is none. */
	return memory;
}

/*
 * Frees memory an allocator returned.
 */
void
omp_free(
	void *ptr,
	omp_allocator_handle_t allocator)
{
	struct allocation_header *header;

	UNUSED_PARAMETER(allocator);

	/* Freeing nothing is allowed. */
	if (ptr == NULL)
		return;

	/* Finds the block the allocation is part of from the header in front of it. */
	header = (struct allocation_header *)((char *)ptr - sizeof(*header));

	/* Gives the block back to the C library's heap. */
	free(header->raw);
}

/*
 * Allocates zeroed memory for an array from an allocator.
 */
void *
omp_calloc(
	__SIZE_TYPE__ nmemb,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	void *memory;

	/* Allocates the array and clears it. */
	memory = allocate(allocator, 1, nmemb, size, 1);

	/* Reports the memory, NULL when there is none. */
	return memory;
}

/*
 * Allocates aligned zeroed memory for an array from an allocator.
 */
void *
omp_aligned_calloc(
	__SIZE_TYPE__ alignment,
	__SIZE_TYPE__ nmemb,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	void *memory;

	/* Allocates the array at the alignment and clears it. */
	memory = allocate(allocator, alignment, nmemb, size, 1);

	/* Reports the memory, NULL when there is none. */
	return memory;
}

/*
 * Moves an allocation to new memory of another size.
 */
void *
omp_realloc(
	void *ptr,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator,
	omp_allocator_handle_t free_allocator)
{
	struct allocation_header *header;
	void *memory;
	size_t count;

	/* Allocates anew when there is nothing to move. */
	if (ptr == NULL) {
		memory = allocate(allocator, 1, 1, size, 0);
		return memory;
	}

	/* Frees the allocation when the new size is 0. */
	if (size == 0) {
		omp_free(ptr, free_allocator);
		return NULL;
	}

	/* Allocates the new memory; the old allocation stays when that fails. */
	memory = allocate(allocator, 1, 1, size, 0);
	if (memory == NULL)
		return NULL;

	/* Copies the smaller of the two sizes. */
	header = (struct allocation_header *)((char *)ptr - sizeof(*header));
	count = header->size;
	if (count > size)
		count = size;
	memcpy(memory, ptr, count);

	/* Frees the old allocation. */
	omp_free(ptr, free_allocator);

	/* Succeeded: reports the new memory. */
	return memory;
}

/*
 * Reports that no tool is active.
 */
int
omp_control_tool(
	int command,
	int modifier,
	void *arg)
{
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(modifier);
	UNUSED_PARAMETER(arg);

	/* No tool is ever active. */
	return (int)omp_control_tool_notool;
}

/*
 * Writes the OpenMP environment display to the standard error.
 */
void
omp_display_env(
	int verbose)
{
	/* Makes sure the runtime's setup has run, so that the initial ICVs are filled. */
	zomp_self_get();

	/* Shows the initial values the environment gave, not those routines set since. */
	zomp_icv_display(&zomp_global, &zomp_global.initial, verbose, stderr);
}

/*
 * Tells whether a device number names the host, the only device.
 */
static int
device_valid(
	int device_num)
{
	/* The host is device 0, and omp_initial_device names it too. */
	if (device_num == 0)
		return 1;
	if (device_num == (int)omp_initial_device)
		return 1;

	/* There is no other device. */
	return 0;
}

/*
 * Multiplies two sizes and tells whether the product does not fit.
 */
static int
multiply_overflows(
	size_t first,
	size_t second,
	size_t *product)
{
	/* A product that does not fit in a size is refused. */
	if (first != 0 && second > SIZE_MAX / first)
		return 1;

	/* Stores the product. */
	*product = first * second;

	/* The product fits. */
	return 0;
}

/*
 * Adds two sizes and tells whether the sum does not fit.
 */
static int
add_overflows(
	size_t first,
	size_t second,
	size_t *sum)
{
	/* A sum that does not fit in a size is refused. */
	if (second > SIZE_MAX - first)
		return 1;

	/* Stores the sum. */
	*sum = first + second;

	/* The sum fits. */
	return 0;
}

/*
 * Copies the rows of the rectangular volume below one index of a dimension.
 *
 * dim is the dimension being walked; the last dimension is one row of
 * row_bytes bytes, copied at once.
 */
static void
rect_copy(
	char *dst,
	const char *src,
	int dims,
	int dim,
	const size_t *volume,
	const size_t *dst_stride,
	const size_t *src_stride,
	size_t row_bytes)
{
	size_t index;

	/* The last dimension is a run of bytes; the arrays may overlap. */
	if (dim == dims - 1) {
		memmove(dst, src, row_bytes);
		return;
	}

	/* Copies each slice of this dimension by walking the next one. */
	for (index = 0;
	     index < volume[dim];
	     index++) {
		rect_copy(dst + index * dst_stride[dim], src + index * src_stride[dim], dims, dim + 1, volume, dst_stride, src_stride, row_bytes);
	}
}

/*
 * Tells whether a value is a positive power of two.
 */
static int
power_of_two(
	size_t value)
{
	/* Zero is not a power of two. */
	if (value == 0)
		return 0;

	/* A power of two has no bit in common with the value below it. */
	if ((value & (value - 1)) != 0)
		return 0;

	/* The value is a power of two. */
	return 1;
}

/*
 * Finds the entry of an allocator handle that omp_init_allocator made,
 * or NULL when the handle names none (a destroyed one is found).
 */
static struct allocator_entry *
allocator_find(
	int handle)
{
	_Atomic(struct allocator_entry *) *chunk;
	struct allocator_entry *entry;
	uint32_t index;

	/* A handle below the first one is predefined or null, and has no entry. */
	if (handle < ALLOCATOR_HANDLE_FIRST)
		return NULL;

	/* A handle past the table's end was never made. */
	index = (uint32_t)handle - ALLOCATOR_HANDLE_FIRST;
	if (index >= ZOMP_ALLOCATORS_MAX)
		return NULL;

	/* Finds the chunk, which exists once an allocator of its range was made. */
	chunk = atomic_load_explicit(&allocator_chunks[index / ALLOCATOR_CHUNK_ENTRIES], memory_order_acquire);
	if (chunk == NULL)
		return NULL;

	/* Finds the entry, which is complete once it is published. */
	entry = atomic_load_explicit(&chunk[index % ALLOCATOR_CHUNK_ENTRIES], memory_order_acquire);

	/* Reports the entry, NULL when the slot is still empty. */
	return entry;
}

/*
 * Tells whether a handle names an allocator that can be used: a predefined
 * one, or one omp_init_allocator made that is not destroyed.
 */
static int
allocator_valid(
	int handle)
{
	struct allocator_entry *entry;
	int destroyed;

	/* The predefined allocators are always valid. */
	if (handle >= (int)omp_default_mem_alloc && handle <= ALLOCATOR_PREDEFINED_LAST)
		return 1;

	/* Looks for the entry of a made allocator. */
	entry = allocator_find(handle);
	if (entry == NULL)
		return 0;

	/* A destroyed allocator is no longer valid. */
	destroyed = atomic_load_explicit(&entry->destroyed, memory_order_relaxed);
	if (destroyed != 0)
		return 0;

	/* The allocator can be used. */
	return 1;
}

/*
 * Fills the traits of an allocator handle and tells whether the handle can
 * be used.
 */
static int
allocator_traits_get(
	int handle,
	struct allocator_traits *traits)
{
	struct allocator_entry *entry;
	int destroyed;

	/* The predefined allocators have the traits of the specification's table. */
	if (handle >= (int)omp_default_mem_alloc && handle <= ALLOCATOR_PREDEFINED_LAST) {
		traits->alignment = 1;
		traits->fb_handle = 0;
		if (handle == (int)omp_default_mem_alloc)
			traits->fallback = (int)omp_atv_null_fb;
		else
			traits->fallback = (int)omp_atv_default_mem_fb;
		return 1;
	}

	/* Looks for the entry of a made allocator. */
	entry = allocator_find(handle);
	if (entry == NULL)
		return 0;

	/* A destroyed allocator cannot be used. */
	destroyed = atomic_load_explicit(&entry->destroyed, memory_order_relaxed);
	if (destroyed != 0)
		return 0;

	/* Copies the traits the entry was made with. */
	traits->alignment = entry->alignment;
	traits->fallback = entry->fallback;
	traits->fb_handle = entry->fb_handle;

	/* The allocator can be used. */
	return 1;
}

/*
 * Makes one block from the C library's heap and returns the part of it the
 * program gets: aligned, with a header in front.  NULL when the block
 * cannot be made.
 */
static void *
block_allocate(
	size_t alignment,
	size_t size)
{
	struct allocation_header *header;
	size_t effective;
	size_t overhead;
	size_t total;
	char *raw;
	uintptr_t address;
	uintptr_t aligned;
	int valid;

	/* Refuses an alignment that is not a power of two. */
	valid = power_of_two(alignment);
	if (valid == 0)
		return NULL;

	/* Never aligns less than the C library's own allocations are. */
	effective = alignment;
	if (effective < ALLOCATION_ALIGNMENT_MIN)
		effective = ALLOCATION_ALIGNMENT_MIN;

	/* Adds room for the header and for moving the start to the alignment; refuses a size that does not fit. */
	if (effective > SIZE_MAX - sizeof(*header))
		return NULL;
	overhead = sizeof(*header) + effective;
	if (size > SIZE_MAX - overhead)
		return NULL;
	total = size + overhead;

	/* Allocates the block. */
	raw = malloc(total);
	if (raw == NULL)
		return NULL;

	/* Moves the start past the header up to the alignment. */
	address = (uintptr_t)raw + sizeof(*header);
	aligned = (address + (uintptr_t)effective - 1) & ~((uintptr_t)effective - 1);

	/* Records the block and the size in front of the memory the program gets. */
	header = (struct allocation_header *)(aligned - sizeof(*header));
	header->raw = raw;
	header->size = size;

	/* Succeeded: the program gets the aligned memory. */
	return (void *)aligned;
}

/*
 * Allocates nmemb objects of size bytes from an allocator, at an alignment,
 * and follows the allocator's fallback when it cannot.
 */
static void *
allocate(
	omp_allocator_handle_t allocator,
	size_t alignment,
	size_t nmemb,
	size_t size,
	int zero)
{
	struct allocator_traits traits;
	struct zomp_thread *self;
	size_t total;
	size_t wanted;
	void *memory;
	int handle;
	int valid;

	/* Allocating nothing gives nothing. */
	if (nmemb == 0 || size == 0)
		return NULL;

	/* Makes the total; a total that does not fit fails like any allocation that cannot be met. */
	if (size > SIZE_MAX / nmemb)
		total = SIZE_MAX;
	else
		total = nmemb * size;

	/* omp_null_allocator stands for def-allocator-var of the current task. */
	handle = (int)allocator;
	if (allocator == omp_null_allocator) {
		self = zomp_self_get();
		handle = (int)self->cur.icv.def_allocator;
	}

	/* Tries the allocator, then the allocators its fallback leads to. */
	for (;;) {
		/* An allocator that does not exist gives nothing. */
		valid = allocator_traits_get(handle, &traits);
		if (valid == 0)
			return NULL;

		/* Aligns to the larger of the program's alignment and the allocator's. */
		wanted = alignment;
		if (traits.alignment > wanted)
			wanted = traits.alignment;

		/* An alignment of the program that is not a power of two fails like any allocation that cannot be met. */
		memory = NULL;
		valid = power_of_two(alignment);
		if (valid != 0)
			memory = block_allocate(wanted, total);

		/* Clears the memory when asked to. */
		if (memory != NULL) {
			if (zero != 0)
				memset(memory, 0, total);
			return memory;
		}

		/* The allocator cannot meet the request: follows its fallback. */
		if (traits.fallback == (int)omp_atv_abort_fb)
			zomp_fatal("cannot allocate %zu bytes from allocator %d", total, handle);
		if (traits.fallback == (int)omp_atv_allocator_fb) {
			handle = traits.fb_handle;
			continue;
		}
		if (traits.fallback == (int)omp_atv_default_mem_fb) {
			/* Tries once more in the default memory space, with the program's alignment only. */
			memory = block_allocate(alignment, total);
			if (memory != NULL && zero != 0)
				memset(memory, 0, total);
			return memory;
		}

		/* The null fallback gives NULL. */
		return NULL;
	}
}

/*
 * Applies one trait to an allocator entry and tells whether the runtime can
 * honour it.
 */
static int
allocator_trait_apply(
	struct allocator_entry *entry,
	omp_alloctrait_key_t key,
	omp_uintptr_t value)
{
	int valid;

	/* Reads the trait by its key. */
	switch (key) {
	case omp_atk_sync_hint:
		/* Any hint is accepted and changes nothing. */
		return 1;
	case omp_atk_alignment:
		/* The default is 1 byte; otherwise a power of two. */
		if (value == omp_atv_default) {
			entry->alignment = 1;
			return 1;
		}
		valid = power_of_two((size_t)value);
		if (valid == 0)
			return 0;
		entry->alignment = (size_t)value;
		return 1;
	case omp_atk_access:
		/* Any access is accepted: the memory is accessible by every thread. */
		return 1;
	case omp_atk_pool_size:
		/* The size of the pool is not limited. */
		return 1;
	case omp_atk_fallback:
		/* The default is default_mem_fb; otherwise one of the four fallbacks. */
		if (value == omp_atv_default) {
			entry->fallback = (int)omp_atv_default_mem_fb;
			return 1;
		}
		if (value == (omp_uintptr_t)omp_atv_default_mem_fb ||
		    value == (omp_uintptr_t)omp_atv_null_fb ||
		    value == (omp_uintptr_t)omp_atv_abort_fb ||
		    value == (omp_uintptr_t)omp_atv_allocator_fb) {
			entry->fallback = (int)value;
			return 1;
		}
		return 0;
	case omp_atk_fb_data:
		/* The handle of the allocator to fall back to must fit in a handle. */
		if (value > (omp_uintptr_t)INT_MAX)
			return 0;
		entry->fb_handle = (int)value;
		return 1;
	case omp_atk_pinned:
		/* Memory cannot be pinned. */
		if (value == omp_atv_default || value == (omp_uintptr_t)omp_atv_false)
			return 1;
		return 0;
	case omp_atk_partition:
		/* Only the partition the environment decides exists. */
		if (value == omp_atv_default || value == (omp_uintptr_t)omp_atv_environment)
			return 1;
		return 0;
	default:
		break;
	}

	/* A key the specification does not have is refused. */
	return 0;
}

/*
 * Records an entry in the table of allocators and reports its handle.
 * Tells whether it could (not with the table full or no memory).
 */
static int
allocator_publish(
	struct allocator_entry *entry,
	omp_allocator_handle_t *handle)
{
	_Atomic(struct allocator_entry *) *chunk;
	_Atomic(struct allocator_entry *) *made;
	uint32_t index;
	int taken;

	/* Takes the next number, never past the table's end. */
	index = atomic_load_explicit(&allocator_next, memory_order_relaxed);
	do {
		if (index >= ZOMP_ALLOCATORS_MAX)
			return 0;
		taken = atomic_compare_exchange_weak_explicit(&allocator_next, &index, index + 1, memory_order_relaxed, memory_order_relaxed);
	} while (taken == 0);

	/* Finds the chunk of the number, making it when it is the first of its range. */
	chunk = atomic_load_explicit(&allocator_chunks[index / ALLOCATOR_CHUNK_ENTRIES], memory_order_acquire);
	if (chunk == NULL) {
		made = calloc(ALLOCATOR_CHUNK_ENTRIES, sizeof(*made));
		if (made == NULL)
			return 0;

		/* Publishes the chunk; a thread that lost the race frees its own and uses the winner's. */
		chunk = NULL;
		taken = atomic_compare_exchange_strong_explicit(&allocator_chunks[index / ALLOCATOR_CHUNK_ENTRIES], &chunk, made, memory_order_acq_rel, memory_order_acquire);
		if (taken != 0)
			chunk = made;
		else
			free(made);
	}

	/* Publishes the entry, complete, to every thread. */
	atomic_store_explicit(&chunk[index % ALLOCATOR_CHUNK_ENTRIES], entry, memory_order_release);

	/* Reports the handle of the entry. */
	*handle = (omp_allocator_handle_t)(index + ALLOCATOR_HANDLE_FIRST);

	/* Succeeded: the allocator is recorded. */
	return 1;
}

/*
 * Appends characters to an affinity line, counting those past the buffer.
 */
static void
affinity_put(
	struct affinity_output *output,
	const char *text,
	size_t count)
{
	size_t index;

	/* Writes each character that fits and counts every one. */
	for (index = 0;
	     index < count;
	     index++) {
		if (output->buffer != NULL && output->size != 0 && output->length < output->size - 1)
			output->buffer[output->length] = text[index];
		output->length++;
	}
}

/*
 * Appends a run of one character to an affinity line.
 */
static void
affinity_pad(
	struct affinity_output *output,
	char fill,
	size_t count)
{
	size_t index;

	/* Appends the character count times. */
	for (index = 0;
	     index < count;
	     index++)
		affinity_put(output, &fill, 1);
}

/*
 * Appends one field to an affinity line, padded to its width.
 *
 * A number with the zero modifier gets leading zeros after its sign; any
 * other field gets spaces, in front when right is set and after otherwise.
 */
static void
affinity_emit(
	struct affinity_output *output,
	const char *text,
	int numeric,
	int zero,
	int right,
	size_t width)
{
	size_t length;
	size_t padding;

	/* Finds how many characters the padding adds. */
	length = strlen(text);
	padding = 0;
	if (width > length)
		padding = width - length;

	/* A number with leading zeros: the sign first, then the zeros, then the digits. */
	if (numeric != 0 && zero != 0) {
		if (text[0] == '-') {
			affinity_put(output, text, 1);
			text++;
			length--;
		}
		affinity_pad(output, '0', padding);
		affinity_put(output, text, length);
		return;
	}

	/* A right-justified field: the spaces, then the text. */
	if (right != 0) {
		affinity_pad(output, ' ', padding);
		affinity_put(output, text, length);
		return;
	}

	/* A left-justified field: the text, then the spaces. */
	affinity_put(output, text, length);
	affinity_pad(output, ' ', padding);
}

/*
 * Finds the value of an affinity field by its short name, in scratch when
 * it is made on the spot, and tells whether it is a number.
 */
static const char *
affinity_field_value(
	char short_name,
	char *scratch,
	size_t scratch_size,
	int *numeric)
{
	struct zomp_thread *self;
	int level;
	int error;

	/* Most fields are numbers. */
	*numeric = 1;

	/* Chooses the value by the field. */
	switch (short_name) {
	case 't':
		snprintf(scratch, scratch_size, "%d", omp_get_team_num());
		return scratch;
	case 'T':
		snprintf(scratch, scratch_size, "%d", omp_get_num_teams());
		return scratch;
	case 'L':
		snprintf(scratch, scratch_size, "%d", omp_get_level());
		return scratch;
	case 'n':
		snprintf(scratch, scratch_size, "%d", omp_get_thread_num());
		return scratch;
	case 'N':
		snprintf(scratch, scratch_size, "%d", omp_get_num_threads());
		return scratch;
	case 'a':
		/* The ancestor thread one level up, -1 outside every region. */
		self = zomp_self_get();
		level = (int)self->cur.icv.level;
		snprintf(scratch, scratch_size, "%d", omp_get_ancestor_thread_num(level - 1));
		return scratch;
	case 'P':
		snprintf(scratch, scratch_size, "%lu", (unsigned long)getpid());
		return scratch;
	case 'i':
		snprintf(scratch, scratch_size, "%lu", (unsigned long)(uintptr_t)pthread_self());
		return scratch;
	case 'H':
		/* The host's name, text and not a number. */
		*numeric = 0;
		error = gethostname(scratch, scratch_size);
		if (error != 0)
			return "undefined";
		scratch[scratch_size - 1] = '\0';
		return scratch;
	case 'A':
		/* Thread affinity is not supported: the list of processors is empty. */
		*numeric = 0;
		return "";
	default:
		break;
	}

	/* A field the runtime has no information for. */
	*numeric = 0;
	return "undefined";
}

/*
 * Finds the field a type names, by its short name or, when short_name is 0,
 * by its long name of long_length characters; reports its short name, or 0
 * when it is not a field.
 */
static char
affinity_field_find(
	char short_name,
	const char *long_name,
	size_t long_length)
{
	size_t index;
	size_t name_length;
	int different;

	/* Looks for the name in the table of the fields. */
	for (index = 0;
	     index < sizeof(affinity_field_names) / sizeof(affinity_field_names[0]);
	     index++) {
		/* A short name is one character. */
		if (short_name != '\0') {
			if (affinity_field_names[index].short_name == short_name)
				return short_name;
			continue;
		}

		/* A long name must match all its characters. */
		name_length = strlen(affinity_field_names[index].long_name);
		if (name_length != long_length)
			continue;
		different = strncmp(affinity_field_names[index].long_name, long_name, long_length);
		if (different == 0)
			return affinity_field_names[index].short_name;
	}

	/* The name is not a field. */
	return '\0';
}

/*
 * Expands an affinity format of the calling thread into at most size - 1
 * characters of buffer (nothing when buffer is NULL or size is 0) and
 * reports the length the whole line has.
 *
 * Procedure referenced: [OMP52] 21.2.5 (field specifiers %[[[0].] size ]
 * type, Table 21.2; "undefined" for a field it has no information for).
 * A specifier that ends before its type, or whose brace is not closed, is
 * copied as it is.
 */
static size_t
affinity_expand(
	const char *format,
	char *buffer,
	size_t size)
{
	struct affinity_output output;
	char scratch[AFFINITY_FIELD_MAX];
	const char *text;
	const char *name;
	size_t index;
	size_t start;
	size_t width;
	size_t name_length;
	int zero;
	int right;
	int numeric;
	char field;

	/* Starts with an empty line. */
	output.buffer = buffer;
	output.size = size;
	output.length = 0;

	/* Copies the format, replacing each field specifier. */
	index = 0;
	while (format[index] != '\0') {
		/* An ordinary character stands for itself. */
		if (format[index] != '%') {
			affinity_put(&output, &format[index], 1);
			index++;
			continue;
		}

		/* A doubled percent is a percent. */
		start = index;
		index++;
		if (format[index] == '%') {
			affinity_put(&output, &format[index], 1);
			index++;
			continue;
		}

		/* Reads the modifiers: leading zeros, right justification, and the width. */
		zero = 0;
		right = 0;
		width = 0;
		if (format[index] == '0') {
			zero = 1;
			index++;
		}
		if (format[index] == '.') {
			right = 1;
			index++;
		}
		while (format[index] >= '0' && format[index] <= '9') {
			width = width * 10 + (size_t)(format[index] - '0');
			if (width > AFFINITY_WIDTH_MAX)
				width = AFFINITY_WIDTH_MAX;
			index++;
		}

		/* A specifier that ends before its type is copied as it is. */
		if (format[index] == '\0') {
			affinity_put(&output, &format[start], index - start);
			break;
		}

		/* Reads the type: one character, or a long name in braces. */
		if (format[index] == '{') {
			name = &format[index + 1];
			name_length = 0;
			while (name[name_length] != '\0' && name[name_length] != '}')
				name_length++;

			/* A brace that is not closed is copied as it is. */
			if (name[name_length] == '\0') {
				affinity_put(&output, &format[start], index + 1 + name_length - start);
				index = index + 1 + name_length;
				continue;
			}
			field = affinity_field_find('\0', name, name_length);
			index = index + 1 + name_length + 1;
		} else {
			field = affinity_field_find(format[index], NULL, 0);
			index++;
		}

		/* Finds the value of the field; an unknown field is "undefined". */
		numeric = 0;
		text = "undefined";
		if (field != '\0')
			text = affinity_field_value(field, scratch, sizeof(scratch), &numeric);

		/* Appends the value in its width. */
		affinity_emit(&output, text, numeric, zero, right, width);
	}

	/* Reports the length of the whole line. */
	return output.length;
}

/*
 * Reads the affinity format in force.
 */
static const char *
affinity_format_current(void)
{
	const char *format;

	/* Reads the format any thread published last. */
	format = atomic_load_explicit(&zomp_device.affinity_format, memory_order_acquire);

	/* Reports it; it is never changed or freed. */
	return format;
}

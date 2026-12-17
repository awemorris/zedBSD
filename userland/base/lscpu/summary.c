/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure calculations of lscpu: the topology summary, the caches' names
 * and instances, and CPU lists (lscpu.h is the specification).
 */

#include "userland/base/lscpu/lscpu.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The size of the buffer a number of a CPU list is written to: ten digits and a NUL. */
#define RANGE_NUMBER_MAX	16U

/* The forward declarations of the static functions. */
static int cpu_place_known(const struct lscpu_cpu *cpu);
static int first_of_package(const struct lscpu_cpu *cpus, size_t index);
static int first_of_core(const struct lscpu_cpu *cpus, size_t index);
static int range_append(char *text, size_t size, size_t *used, const char *piece);
static int range_append_run(char *text, size_t size, size_t *used, unsigned int first, unsigned int last);
static int mask_bit_set(const uint64_t *mask, unsigned int bit);

/*
 * Summarizes the CPU records into the counts of lscpu's summary.
 *
 * The counts come from comparing records with one another, so no memory is
 * allocated and the work grows with the square of the records.
 */
int
lscpu_topology_summarize(
	const struct lscpu_cpu *cpus,
	size_t count,
	struct lscpu_topology *out)
{
	size_t index;
	size_t other;
	size_t cores;
	unsigned int threads;
	unsigned int core_class;
	unsigned int performance;
	unsigned int efficiency;
	int placed;
	int unplaced;
	int first;

	/* Refuses a missing result, and records that are missing while the count says there are some. */
	if (out == NULL)
		return EINVAL;
	if (cpus == NULL && count != 0U)
		return EINVAL;

	/* Starts with every count unknown. */
	memset(out, 0, sizeof(*out));

	/* Counts the records, the online ones and the rates. */
	out->cpus = (unsigned int)count;
	for (index = 0U; index < count; index++) {
		if (cpus[index].online != 0)
			out->online++;

		/* The largest of the highest rates is the maximum. */
		if (cpus[index].highest_mhz > out->max_mhz)
			out->max_mhz = cpus[index].highest_mhz;

		/* The smallest lowest rate that is known is the minimum; 0 means not known. */
		if (cpus[index].lowest_mhz == 0U)
			continue;
		if (out->min_mhz == 0U || cpus[index].lowest_mhz < out->min_mhz)
			out->min_mhz = cpus[index].lowest_mhz;
	}

	/* Counts the records whose package and core are known and those whose are not. */
	placed = 0;
	unplaced = 0;
	for (index = 0U; index < count; index++) {
		if (cpu_place_known(&cpus[index]) != 0)
			placed++;
		else
			unplaced++;
	}

	/* Without any place, or with some missing, the topology stays unknown. */
	if (placed == 0 || unplaced != 0)
		return 0;

	/* Counts the distinct packages, and the distinct (package, core) pairs with their classes. */
	cores = 0U;
	performance = 0U;
	efficiency = 0U;
	for (index = 0U; index < count; index++) {
		if (cpu_place_known(&cpus[index]) == 0)
			continue;

		/* A package is counted at its first record. */
		first = first_of_package(cpus, index);
		if (first != 0)
			out->sockets++;

		/* A core is counted at its first record. */
		first = first_of_core(cpus, index);
		if (first == 0)
			continue;
		cores++;

		/* Counts the threads of the core, and finds its class from the first record that has one. */
		threads = 0U;
		core_class = LSCPU_CORE_UNKNOWN;
		for (other = 0U; other < count; other++) {
			if (cpu_place_known(&cpus[other]) == 0)
				continue;
			if (cpus[other].package != cpus[index].package)
				continue;
			if (cpus[other].core != cpus[index].core)
				continue;
			threads++;
			if (core_class == LSCPU_CORE_UNKNOWN)
				core_class = cpus[other].core_class;
		}

		/* The most threads any core has is the threads per core. */
		if (threads > out->threads_per_core)
			out->threads_per_core = threads;

		/* Counts the core in its class. */
		if (core_class == LSCPU_CORE_PERFORMANCE)
			performance++;
		else if (core_class == LSCPU_CORE_EFFICIENCY)
			efficiency++;
	}

	/* The cores per socket is the cores divided by the sockets, rounded up. */
	out->cores_per_socket = (unsigned int)((cores + out->sockets - 1U) / out->sockets);
	out->performance_cores = performance;
	out->efficiency_cores = efficiency;

	/* Succeeded: the counts are in out. */
	return 0;
}

/*
 * Writes a cache's name: "L", the level, and "d" or "i" for a data or
 * instruction cache.
 */
int
lscpu_cache_name(
	const struct lscpu_cache *cache,
	char *text,
	size_t size)
{
	char name[LSCPU_CACHE_NAME_MAX + 8U];
	const char *suffix;
	int length;

	/* Refuses a missing cache, text or room, and a level no cache has. */
	if (cache == NULL || text == NULL || size == 0U)
		return EINVAL;
	if (cache->level == 0U)
		return EINVAL;

	/* A data cache is "d", an instruction cache "i", a unified one has no letter. */
	suffix = "";
	if (cache->type == LSCPU_CACHE_DATA)
		suffix = "d";
	else if (cache->type == LSCPU_CACHE_INSTRUCTION)
		suffix = "i";

	/* Makes the name in a buffer of its own so that a short text is never half written. */
	length = snprintf(name, sizeof(name), "L%u%s", cache->level, suffix);
	if (length < 0 || (size_t)length >= sizeof(name)) {
		text[0] = '\0';
		return ENOBUFS;
	}

	/* Refuses a name that does not fit the caller's text. */
	if ((size_t)length >= size) {
		text[0] = '\0';
		return ENOBUFS;
	}

	/* Copies the name with its NUL. */
	memcpy(text, name, (size_t)length + 1U);

	/* Succeeded: the name is in text. */
	return 0;
}

/*
 * Tells how many instances of a cache the machine has: the online CPUs
 * divided by the CPUs that share one, rounded up.
 */
unsigned int
lscpu_cache_instances(
	const struct lscpu_cache *cache,
	unsigned int online)
{
	unsigned int instances;

	/* Not knowing the sharing or the online CPUs gives no count. */
	if (cache == NULL || cache->sharing == 0U || online == 0U)
		return 0U;

	/* Divides, rounding up, without overflowing at the top of the range. */
	instances = online / cache->sharing;
	if (online % cache->sharing != 0U)
		instances++;

	/* Reports at least one instance: a cache shared by more CPUs than there are is one. */
	if (instances == 0U)
		instances = 1U;
	return instances;
}

/*
 * Writes the CPUs whose bits are set as ranges ("0-3,5,7-8").
 */
int
lscpu_range_text(
	const uint64_t *mask,
	unsigned int bits,
	char *text,
	size_t size)
{
	size_t used;
	unsigned int index;
	unsigned int last;
	int error;

	/* Refuses a missing mask where there are bits to read, and a text with no room. */
	if (text == NULL || size == 0U)
		return EINVAL;
	if (mask == NULL && bits != 0U)
		return EINVAL;

	/* Starts with an empty list. */
	text[0] = '\0';
	used = 0U;

	/* Walks the bits, writing each run of set bits as one piece. */
	index = 0U;
	while (index < bits) {
		if (mask_bit_set(mask, index) == 0) {
			index++;
			continue;
		}

		/* Finds the last bit of the run. */
		last = index;
		while (last + 1U < bits && mask_bit_set(mask, last + 1U) != 0)
			last++;

		/* Writes the run; a list that does not fit is given up whole. */
		error = range_append_run(text, size, &used, index, last);
		if (error != 0) {
			text[0] = '\0';
			return error;
		}

		/* Goes on after the run. */
		index = last + 1U;
	}

	/* Succeeded: the list is in text. */
	return 0;
}

/*
 * Tells whether a record knows both its package and its core.
 */
static int
cpu_place_known(
	const struct lscpu_cpu *cpu)
{
	/* A record without a package has no place. */
	if (cpu->package == LSCPU_UNKNOWN)
		return 0;

	/* A record without a core has no place. */
	if (cpu->core == LSCPU_UNKNOWN)
		return 0;

	/* Both are known. */
	return 1;
}

/*
 * Tells whether no earlier record with a known place is in the same
 * package as the record at index.
 */
static int
first_of_package(
	const struct lscpu_cpu *cpus,
	size_t index)
{
	size_t other;

	/* Looks for an earlier record of the package. */
	for (other = 0U; other < index; other++) {
		if (cpu_place_known(&cpus[other]) == 0)
			continue;
		if (cpus[other].package == cpus[index].package)
			return 0;
	}

	/* The record is the package's first. */
	return 1;
}

/*
 * Tells whether no earlier record is in the same package and core as the
 * record at index.
 */
static int
first_of_core(
	const struct lscpu_cpu *cpus,
	size_t index)
{
	size_t other;

	/* Looks for an earlier record of the core. */
	for (other = 0U; other < index; other++) {
		if (cpu_place_known(&cpus[other]) == 0)
			continue;
		if (cpus[other].package != cpus[index].package)
			continue;
		if (cpus[other].core == cpus[index].core)
			return 0;
	}

	/* The record is the core's first. */
	return 1;
}

/*
 * Tells whether a bit of a mask is set.
 */
static int
mask_bit_set(
	const uint64_t *mask,
	unsigned int bit)
{
	uint64_t word;

	/* Takes the word the bit is in and tests the bit. */
	word = mask[bit / 64U];
	if (((word >> (bit % 64U)) & 1U) != 0U)
		return 1;

	/* The bit is clear. */
	return 0;
}

/*
 * Appends a piece of text to the list, with the NUL after it.
 *
 * Returns 0, or ENOBUFS when the piece does not fit.
 */
static int
range_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* Leaves room for the NUL. */
	length = strlen(piece);
	if (*used + length + 1U > size)
		return ENOBUFS;

	/* Copies the piece with its NUL. */
	memcpy(text + *used, piece, length + 1U);
	*used += length;

	/* Succeeded: the piece is in the list. */
	return 0;
}

/*
 * Appends one run of CPUs: a comma when the list is not empty, then "a" for
 * one CPU or "a-b" for two or more.
 */
static int
range_append_run(
	char *text,
	size_t size,
	size_t *used,
	unsigned int first,
	unsigned int last)
{
	char number[RANGE_NUMBER_MAX];
	int error;

	/* Separates the run from the one before it. */
	if (*used != 0U) {
		error = range_append(text, size, used, ",");
		if (error != 0)
			return error;
	}

	/* Writes the first CPU of the run. */
	(void)snprintf(number, sizeof(number), "%u", first);
	error = range_append(text, size, used, number);
	if (error != 0)
		return error;

	/* A run of one CPU is only that CPU. */
	if (last == first)
		return 0;

	/* Writes the dash and the last CPU. */
	error = range_append(text, size, used, "-");
	if (error != 0)
		return error;
	(void)snprintf(number, sizeof(number), "%u", last);
	error = range_append(text, size, used, number);
	if (error != 0)
		return error;

	/* Succeeded: the run is in the list. */
	return 0;
}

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

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Summarizes the CPU records into the counts of lscpu's summary.
 */
int
lscpu_topology_summarize(
	const struct lscpu_cpu *cpus,
	size_t count,
	struct lscpu_topology *out)
{
	UNUSED_PARAMETER(cpus);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Writes a cache's name as lscpu shows it.
 */
int
lscpu_cache_name(
	const struct lscpu_cache *cache,
	char *text,
	size_t size)
{
	UNUSED_PARAMETER(cache);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells how many instances of a cache the machine has.
 */
unsigned int
lscpu_cache_instances(
	const struct lscpu_cache *cache,
	unsigned int online)
{
	UNUSED_PARAMETER(cache);
	UNUSED_PARAMETER(online);

	/* Not implemented yet: not known. */
	return 0;
}

/*
 * Writes the list of CPUs whose bits are set, as ranges.
 */
int
lscpu_range_text(
	const uint64_t *mask,
	unsigned int bits,
	char *text,
	size_t size)
{
	UNUSED_PARAMETER(mask);
	UNUSED_PARAMETER(bits);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

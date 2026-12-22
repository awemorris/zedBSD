/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The processors this process may run on, on the POSIX systems: Linux tells them by the process's affinity; the others
 * tell the processors online, as wb_os_processor_count does.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "base/os-system.h"

#include <errno.h>

#if defined(__linux__)
#include <sched.h>
#endif

/*
 * Reports the processors this process may run on.
 */
int
wb_os_processor_usable(
	unsigned *count)
{
#if defined(__linux__) && defined(CPU_COUNT)
	cpu_set_t set;
	int usable;

	/* Refuses a call that names no place for the answer. */
	if (count == NULL)
		return EINVAL;

	/* The processors the affinity allows, when the system tells them. */
	CPU_ZERO(&set);
	if (sched_getaffinity(0, sizeof(set), &set) == 0) {
		usable = CPU_COUNT(&set);
		if (usable > 0) {
			*count = usable > 65535 ? 65535U : (unsigned)usable;
			return 0;
		}
	}
#endif

	/* The processors online. */
	return wb_os_processor_count(count);
}

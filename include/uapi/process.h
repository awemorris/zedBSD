/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_PROCESS_H
#define KERN_UAPI_PROCESS_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

/*
 * exec argument and environment strings plus their pointer tables share this
 * byte budget.  The vector bound is derived from the budget, so an otherwise
 * valid small-string invocation is not rejected by an unrelated item count.
 */
#define KERN_ARG_MAX	(256U * 1024U)
#define KERN_EXEC_VECTOR_MAX	(KERN_ARG_MAX / sizeof(uintptr_t))
#define KERN_SPAWN_ARG_MAX	KERN_EXEC_VECTOR_MAX
#define KERN_SPAWN_ENV_MAX	KERN_EXEC_VECTOR_MAX
#define KERN_SPAWN_STRING_MAX	KERN_ARG_MAX

/*
 * The unit of every field of process_times_record: 1/KERN_PROCESS_TIMES_HZ
 * of a second.  It is fixed by the ABI and does not follow the kernel's
 * tick, which differs by architecture; the kernel converts.  libc reports it
 * as sysconf(_SC_CLK_TCK).
 */
#define KERN_PROCESS_TIMES_HZ	100U

struct process_times_record {
	uint64_t self_ticks;
	uint64_t child_ticks;
	uint64_t elapsed_ticks;
	/*
	 * Appended fields keep the original three-field record available to old
	 * binaries while allowing libc times() to report system CPU time.
	 */
	uint64_t system_ticks;
	uint64_t child_system_ticks;
};

#define KERN_PROCESS_TIMES_V1_SIZE	(3U * sizeof(uint64_t))

#endif

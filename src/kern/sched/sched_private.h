/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scheduler's own checks against the machine layer (HAL) and its test
 * hooks.  Only the files of this directory include this header; the rest
 * of the kernel and the drivers use <kern/sched.h>.
 */

#ifndef KERN_KERN_SCHED_PRIVATE_H
#define KERN_KERN_SCHED_PRIVATE_H

#include <hal/hal.h>
#include <kern/sched.h>
#include <kern/types.h>

/* The kernel's CPU number and thread handle are the HAL's. */
_Static_assert(__builtin_types_compatible_p(kern_cpu_id_t, hal_cpu_id_t),
	       "kern_cpu_id_t is not hal_cpu_id_t");
_Static_assert(__builtin_types_compatible_p(kern_task_handle_t, hal_task_t),
	       "kern_task_handle_t is not hal_task_t");

/* The kernel's limit on CPUs is the HAL's. */
_Static_assert(KERN_CPU_MAX == HAL_CPU_MAX, "KERN_CPU_MAX is not HAL_CPU_MAX");

#ifdef KERN_SCHED_TEST
int
sched_test_cpu_online(
	hal_cpu_id_t,
	struct thread *);
#endif

#endif

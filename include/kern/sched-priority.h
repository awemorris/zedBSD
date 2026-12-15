/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scheduler's priority levels, which a thread is created with.
 *
 * They are kept apart from the scheduler's own header so that code outside
 * the scheduler can name a level without seeing anything of the scheduler.
 */

#ifndef KERN_KERN_SCHED_PRIORITY_H
#define KERN_KERN_SCHED_PRIORITY_H

/*
 * How many priority levels a thread can have.  Levels are numbered from
 * SCHED_PRIOR_HIGH to SCHED_PRIOR_LOW, and a smaller number runs first.
 */
#define SCHED_PRIOR_LEVELS	16

/* The level that runs before every other. */
#define SCHED_PRIOR_HIGH	0

/* The level that runs after every other. */
#define SCHED_PRIOR_LOW		15

/* The level of an ordinary thread, which a thread is created with unless it asks otherwise. */
#define SCHED_PRIORITY_DEFAULT	8

#endif

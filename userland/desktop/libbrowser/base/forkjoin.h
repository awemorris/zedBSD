/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A pool of threads that run the tasks of groups, which the callers of the
 * groups wait for (fork and join).
 *
 * There is one pool in the process.  A caller hands a group of tasks to
 * wb_fork_run, which runs them on the caller and on the pool's threads and
 * returns once every task ended; a task may itself run a group (groups
 * nest), and any number of callers may run groups at the same time.  The
 * pool's threads are made the first time a group has more tasks than idle
 * threads, one for each task more, up to the number the program configured;
 * a thread that cannot be made is done without, and with no thread at all
 * the caller runs every task itself, in order.
 *
 * A caller that waits for its group runs tasks of that group only, never of
 * another group: the work on one thread's stack is always one part of one
 * tree, so the stack a task needs is bounded by the depth of the tree.  A
 * group is always finished by its own caller if no thread helps, so no wait
 * can be a deadlock.
 *
 * A task gets a lane, a number that names the thread it runs on: the lane
 * its caller gave for the tasks the caller runs, and 1 to the number of
 * threads for a pool thread (the same number for the thread's whole life).
 * Tasks keep their per-thread state by lane.
 */

#ifndef KEILAND_BROWSER_BASE_FORKJOIN_H
#define KEILAND_BROWSER_BASE_FORKJOIN_H

#include <stddef.h>
#include <stdint.h>

/*
 * A task of a group: the group's context, the index of the task and the lane
 * of the thread that runs it.  Returns 0 or an error; after an error the
 * tasks of the group that did not begin are not run.
 */
typedef int (*wb_fork_task)(void *context, size_t index, unsigned lane);

/*
 * Configures the process's pool, once (the first call wins; a later one
 * reports EBUSY): the stack of the pool's threads (0 for the system's), how
 * many threads there may be at most (0: none, every group runs on its
 * caller) and a call each thread makes first on itself (may be NULL).
 * Reports 0, ENOTSUP (the program gave no threads yet), ENOMEM or EBUSY.
 */
int wb_fork_configure(size_t stack_size, unsigned most, void (*enter)(void));

/*
 * Reports how many lanes a task may run on at most: 1 plus the pool's
 * threads that may be made (1 when none can run).  The number never grows
 * once it was read.
 */
unsigned wb_fork_lanes(void);

/*
 * Runs count tasks, in the order the order array gives (NULL: 0 to
 * count - 1), on the caller (whose lane is caller_lane) and on the pool's
 * idle threads.  Returns once every task ended or was passed over, with the
 * error of the task of the lowest index that failed (0: none).
 */
int wb_fork_run(size_t count, const uint32_t *order, wb_fork_task task, void *context, unsigned caller_lane);

/*
 * Reports how many threads could take a task of a new group now: the ones
 * waiting for a task and the ones that may still be made.
 */
unsigned wb_fork_idle(void);

/*
 * Reports the nanoseconds from handing a group to the pool until a thread
 * of it runs a task, measured on the first call (a few empty groups) and
 * kept.  Reports 0 when the pool has no thread.
 */
uint64_t wb_fork_wake_cost(void);

/*
 * Turns the short wait of an idle thread on (on is not 0) or off (the
 * default): a thread that found no task polls a little while for one before
 * it sleeps, which spares the wake of the system when groups follow each
 * other quickly.
 */
void wb_fork_spin(int on);

/*
 * Ends the pool's threads and forgets the configuration (the next
 * wb_fork_configure makes a new pool).  Called when no group runs, by a
 * program that wants the threads gone or by a test.
 */
void wb_fork_shutdown(void);

#endif

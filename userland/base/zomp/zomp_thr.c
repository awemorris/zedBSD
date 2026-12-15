/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Thread descriptors, the worker pool, the fork and join of a parallel
 * region, and the runtime's fork() handlers.
 *
 * The one-time setup passes zomp_icv_init the active levels the runtime
 * builds: 1 while a nested parallel region always runs on a team of one.
 */

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "zomp.h"
#include "zomp_bar.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_test.h"
#include "zomp_thr.h"
#include "zomp_ws.h"

/*
 * The calling thread's descriptor, NULL until its first use of the
 * runtime.  Set by zomp_self_get; read by the fork() prepare handler
 * without making one.
 */
_Thread_local struct zomp_thread *zomp_self;

/*
 * The process's worker pool, set up by the runtime's one-time setup.
 */
struct zomp_pool zomp_pool;

/*
 * Reports the calling thread's descriptor, making it on first use.
 */
struct zomp_thread *
zomp_self_get(void)
{
	ZOMP_STUB();
}

/*
 * Decides the size of a new team and reserves its workers.
 */
uint32_t
zomp_team_size_reserve(
	struct zomp_thread *self,
	int32_t requested,
	int if_false)
{
	UNUSED_PARAMETER(self);
	UNUSED_PARAMETER(requested);
	UNUSED_PARAMETER(if_false);

	ZOMP_STUB();
}

/*
 * Runs a parallel region on a new team.
 */
void
__zomp_fork(
	zomp_body_fn body,
	void *ctx,
	int32_t num_threads,
	uint32_t flags)
{
	UNUSED_PARAMETER(body);
	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(num_threads);
	UNUSED_PARAMETER(flags);

	ZOMP_STUB();
}

/*
 * Reports the calling thread's number in its current team.
 */
int32_t
__zomp_thread_num(void)
{
	ZOMP_STUB();
}

/*
 * Reports the size of the calling thread's current team.
 */
int32_t
__zomp_team_size(void)
{
	ZOMP_STUB();
}

/*
 * Waits at the current team's barrier.
 */
void
__zomp_barrier(void)
{
	ZOMP_STUB();
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worksharing constructs of a team: loops and sections, single,
 * ordered and copyprivate.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_test.h"
#include "zomp_thr.h"
#include "zomp_ws.h"

/*
 * Resolves a loop's schedule argument into the kind and the chunk it runs with.
 */
void
zomp_ws_resolve(
	const struct zomp_task_icv *icv,
	uint32_t schedule,
	uint64_t chunk,
	uint32_t *kind,
	uint64_t *chunk_out)
{
	UNUSED_PARAMETER(icv);
	UNUSED_PARAMETER(schedule);
	UNUSED_PARAMETER(chunk);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(chunk_out);

	ZOMP_STUB();
}

/*
 * Computes a thread's block of a static schedule without a chunk.
 */
int
zomp_ws_static_block(
	uint64_t count,
	uint32_t threads,
	uint32_t thread,
	uint64_t *begin,
	uint64_t *end)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(threads);
	UNUSED_PARAMETER(thread);
	UNUSED_PARAMETER(begin);
	UNUSED_PARAMETER(end);

	ZOMP_STUB();
}

/*
 * Computes a thread's chunk of a round of a static schedule with a chunk.
 */
int
zomp_ws_static_chunk(
	uint64_t count,
	uint64_t chunk,
	uint32_t threads,
	uint32_t thread,
	uint64_t round,
	uint64_t *begin,
	uint64_t *end)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(chunk);
	UNUSED_PARAMETER(threads);
	UNUSED_PARAMETER(thread);
	UNUSED_PARAMETER(round);
	UNUSED_PARAMETER(begin);
	UNUSED_PARAMETER(end);

	ZOMP_STUB();
}

/*
 * Reports the size of the next guided chunk.
 */
uint64_t
zomp_ws_guided_take(
	uint64_t remaining,
	uint32_t threads,
	uint64_t chunk)
{
	UNUSED_PARAMETER(remaining);
	UNUSED_PARAMETER(threads);
	UNUSED_PARAMETER(chunk);

	ZOMP_STUB();
}

/*
 * Attaches the calling thread to its next worksharing region's descriptor.
 */
int
zomp_ws_attach(
	struct zomp_thread *thr,
	uint32_t kind,
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk)
{
	UNUSED_PARAMETER(thr);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(schedule);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(chunk);

	ZOMP_STUB();
}

/*
 * Detaches the calling thread from its current worksharing descriptor.
 */
void
zomp_ws_detach(
	struct zomp_thread *thr)
{
	UNUSED_PARAMETER(thr);

	ZOMP_STUB();
}

/*
 * Starts a worksharing loop on the current team.
 */
void
__zomp_ws_loop(
	uint64_t count,
	uint32_t schedule,
	uint64_t chunk)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(schedule);
	UNUSED_PARAMETER(chunk);

	ZOMP_STUB();
}

/*
 * Hands the calling thread its next chunk of the current loop.
 */
int
__zomp_ws_next(
	uint64_t *begin,
	uint64_t *end)
{
	UNUSED_PARAMETER(begin);
	UNUSED_PARAMETER(end);

	ZOMP_STUB();
}

/*
 * Starts a single construct and elects the thread that runs it.
 */
int32_t
__zomp_ws_single(void)
{
	ZOMP_STUB();
}

/*
 * Ends the current worksharing construct.
 */
void
__zomp_ws_end(
	uint32_t flags)
{
	UNUSED_PARAMETER(flags);

	ZOMP_STUB();
}

/*
 * Waits for an iteration's turn to run its ordered region.
 */
void
__zomp_ordered_enter(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Lets the iteration after i run its ordered region.
 */
void
__zomp_ordered_exit(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Passes an iteration that did not run its ordered region.
 */
void
__zomp_ordered_skip(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Broadcasts the copyprivate data of a single construct.
 */
void *
__zomp_copyprivate(
	void *own,
	int32_t executed)
{
	UNUSED_PARAMETER(own);
	UNUSED_PARAMETER(executed);

	ZOMP_STUB();
}

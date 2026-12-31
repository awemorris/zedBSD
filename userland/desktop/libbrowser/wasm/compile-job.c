/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiling of a module on a parse thread (wasm/compile-job.h).
 *
 * The job reads the module from the copy of the bytes, which the module then
 * owns, checks it and numbers its types.  It touches no heap and no realm.  A
 * compiling that is dropped while it runs is checked no further and is freed
 * by the thread that ran it.
 */

#include "wasm/compile-job.h"
#include "wasm/validate.h"
#include "base/job.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * A module being compiled: the job, then what it works on and what it came
 * to.  The maker writes everything before the job is queued; the job writes
 * what it came to, and then done, with release, so that the maker reads it
 * after it reads done.
 */
struct wasm_compiling {
	struct wb_job job;			/* first: the queue's part */
	uint8_t *bytes;				/* the copy, until the module takes it */
	size_t length;
	struct wasm_shared_module *shared;	/* the module it came to, until it is taken */
	struct wasm_error error;
	int status;
	void (*wake)(void *host);		/* told when the job is done; NULL for none */
	void *host;
	uint64_t done;				/* the place of the end among all, 0 while it goes on */
	int queued;				/* the queue has the job */
};

/* How many bytes the compilings of the process hold; it falls when one is freed. */
static size_t compiling_bytes;

/* The number given to the last compiling of the process that ended; 0 stands for none. */
static uint64_t compiling_ends;

static void compiling_work(struct wb_job *job);
static int compiling_dropped(void *context);
static void compiling_ended(void *context);
static void compiling_free(struct wb_job *job);

/*
 * Makes the compiling of a module from a copy of bytes, which counts against
 * the bytes that may wait until the compiling is freed.
 */
int
wasm_compiling_new(
	const uint8_t *bytes,
	size_t length,
	struct wasm_compiling **compiling)
{
	struct wasm_compiling *made;
	size_t limit;
	size_t before;
	size_t room;

	/* Less may wait where the address space is small. */
	limit = WASM_COMPILING_MAX_64;
	if (sizeof(void *) < 8U)
		limit = WASM_COMPILING_MAX_32;
	if (length > limit)
		return E2BIG;

	/* The bytes are counted first, so that two threads cannot both pass the limit. */
	before = portable_atomic_fetch_add(&compiling_bytes, length, PORTABLE_RELAXED);
	if (before > limit - length) {
		portable_atomic_fetch_sub(&compiling_bytes, length, PORTABLE_RELAXED);
		return E2BIG;
	}

	/* The compiling and its copy of the bytes. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL) {
		portable_atomic_fetch_sub(&compiling_bytes, length, PORTABLE_RELAXED);
		return ENOMEM;
	}
	room = length;
	if (room == 0U)
		room = 1U;
	made->bytes = malloc(room);
	if (made->bytes == NULL) {
		free(made);
		portable_atomic_fetch_sub(&compiling_bytes, length, PORTABLE_RELAXED);
		return ENOMEM;
	}
	if (length != 0U)
		memcpy(made->bytes, bytes, length);
	made->length = length;

	/* What the queue calls. */
	made->job.work = compiling_work;
	made->job.free = compiling_free;
	made->job.ended = compiling_ended;
	made->job.ended_context = made;

	/* Succeeded: the caller has it, to start or to drop. */
	*compiling = made;
	return 0;
}

/*
 * Starts a compiling: queues it for the parse threads, or does it here when
 * none takes it.  wake is told with host once it is done.
 */
void
wasm_compiling_start(
	struct wasm_compiling *compiling,
	void (*wake)(void *host),
	void *host)
{
	int error;

	/* Whom the end tells. */
	compiling->wake = wake;
	compiling->host = host;

	/* The threads take it; with none to take it, it is done here. */
	compiling->queued = 1;
	error = wb_job_queue(&compiling->job);
	if (error != 0) {
		compiling->queued = 0;
		compiling_work(&compiling->job);
		compiling_ended(compiling);
	}
}

/*
 * Reports the place of the end of a compiling among the ends of all, counted
 * from 1, or 0 while it goes on.
 */
uint64_t
wasm_compiling_done(
	const struct wasm_compiling *compiling)
{
	uint64_t done;

	/* The release of the job's end pairs with this. */
	done = portable_atomic_load(&compiling->done, PORTABLE_ACQUIRE);

	/* Reports what was read. */
	return done;
}

/*
 * Takes what a done compiling came to: 0 with a use of the module, which the
 * caller releases; EINVAL with the error of bytes that are no module; or an
 * errno value.
 */
int
wasm_compiling_take(
	struct wasm_compiling *compiling,
	struct wasm_shared_module **shared,
	struct wasm_error *error)
{
	/* The use passes to the caller, so the compiling no longer releases it. */
	*shared = compiling->shared;
	compiling->shared = NULL;
	*error = compiling->error;

	/* Reports how the job ended. */
	return compiling->status;
}

/*
 * Lets go of a compiling, done or not, without a wait: one that runs is
 * freed by its thread and tells nobody.
 */
void
wasm_compiling_drop(
	struct wasm_compiling *compiling)
{
	/* One the queue has is the queue's to free. */
	if (compiling->queued)
		wb_job_drop(&compiling->job);
	else
		compiling_free(&compiling->job);
}

/* Reads, checks and numbers the module of a compiling, on a parse thread. */
static void
compiling_work(
	struct wb_job *job)
{
	struct wasm_compiling *compiling;
	struct wasm_module *module;
	wasm_check_stop stop;
	int status;

	/* The module, which takes the copy of the bytes. */
	compiling = (struct wasm_compiling *)(void *)job;
	module = NULL;
	status = wasm_module_read_own(compiling->bytes, compiling->length, &module, &compiling->error);
	if (status == 0)
		compiling->bytes = NULL;

	/* Its functions, checked no further once nothing wants it; only a queued job can be dropped meanwhile. */
	stop = NULL;
	if (compiling->queued)
		stop = compiling_dropped;
	if (status == 0)
		status = wasm_module_check_until(module, stop, compiling, &compiling->error);

	/* The module, shared, with its first use. */
	if (status == 0)
		status = wasm_module_share(module, &compiling->shared);
	if (status != 0)
		wasm_module_free(module);

	/* A copy no module took is not needed any more. */
	free(compiling->bytes);
	compiling->bytes = NULL;
	compiling->status = status;
}

/* Tells the check whether the compiling was dropped, so that its functions need not be checked. */
static int
compiling_dropped(
	void *context)
{
	struct wasm_compiling *compiling;
	int dropped;

	/* The queue knows. */
	compiling = context;
	dropped = wb_job_dropped(&compiling->job);

	/* Reports what was read. */
	return dropped;
}

/*
 * Gives a compiling its place among the ends and wakes its host.  On a parse
 * thread the lock of the jobs is held, so it only wakes.
 */
static void
compiling_ended(
	void *context)
{
	struct wasm_compiling *compiling;
	uint64_t before;

	/* The place, which the host reads with acquire. */
	compiling = context;
	before = portable_atomic_fetch_add(&compiling_ends, 1U, PORTABLE_RELAXED);
	portable_atomic_store(&compiling->done, before + 1U, PORTABLE_RELEASE);

	/* The host's thread. */
	if (compiling->wake != NULL)
		compiling->wake(compiling->host);
}

/* Frees a compiling and what it holds, and gives back its bytes. */
static void
compiling_free(
	struct wb_job *job)
{
	struct wasm_compiling *compiling;

	/* The bytes may wait again. */
	compiling = (struct wasm_compiling *)(void *)job;
	portable_atomic_fetch_sub(&compiling_bytes, compiling->length, PORTABLE_RELAXED);

	/* The use of a module nobody took, and the copy. */
	wasm_shared_module_release(compiling->shared);
	free(compiling->bytes);
	free(compiling);
}

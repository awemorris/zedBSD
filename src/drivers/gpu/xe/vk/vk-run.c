/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running the executor's batches (see vk-batch.h).
 *
 * The executor is synchronous: a batch is a job of the session's render
 * context (a video decode's, of its video context), submitted and waited
 * for before the stream's next command is decoded.  Every job of a context runs in submission order, so the
 * markers and supervised jobs the session submits later come after it.
 */

#include "vk-batch.h"
#include "vk-internal.h"
#include "../session.h"

#include <kern/klog.h>
#include <uapi/errno.h>
#include <stdint.h>

/*
 * How long a batch may take, in milliseconds, before the executor stops
 * waiting.  The GT's own hang detection resets a context whose job keeps
 * others from the engine; one that only runs on is ended at this bound, and
 * the session's context with it.
 */
#define XE_VK_BATCH_WAIT_MS		10000U

/*
 * Runs a finished batch on the session's render context and waits for it.
 */
int
drv_xe_gfx_batch_run(
	struct xe_vk_session *session,
	uint64_t batch_address)
{
	/* The executor's 3D, compute and copy work runs on the render engine. */
	return drv_xe_gfx_batch_run_on(session, XE_SESSION_RENDER, batch_address);
}

/*
 * Runs a finished batch on one of the session's contexts and waits for it.
 */
int
drv_xe_gfx_batch_run_on(
	struct xe_vk_session *session,
	unsigned which,
	uint64_t batch_address)
{
	struct xe_session *gpu;
	struct xe_context *context;
	uint32_t seqno;
	unsigned slot;
	int error;

	gpu = session->gpu;

	/* A stopping session or a failed device runs nothing new. */
	if (gpu->stopping != 0U)
		return gpu->stop_error != 0 ? gpu->stop_error : EIO;
	if (gpu->device->recovery.failed != 0U)
		return ENODEV;

	/* The context, made at the session's first job on its engine. */
	error = drv_xe_session_context(gpu, which, &context);
	if (error != 0)
		return error;

	/* A GT under reset or a failed device takes no work. */
	error = drv_xe_submission_admit(context->engine->gt);
	if (error != 0)
		return error;

	/* A slot, then the job that starts the batch. */
	error = drv_xe_context_reserve(context, &slot);
	if (error != 0)
		return error;

	error = drv_xe_context_submit(context, slot, NULL, 0U, batch_address, NULL, &seqno);
	if (error != 0) {
		drv_xe_context_unreserve(context, slot);
		return error;
	}

	/* Counts the batch handed to the GPU. */
	session->gpu_sends++;

	/* Waits for the job. */
	error = drv_xe_context_wait(context, seqno, XE_VK_BATCH_WAIT_MS);

	/*
	 * A batch past its time still runs: its context is ended first, since
	 * the caller writes the batch's room again once this returns.  The
	 * session's later batches fail with EIO, a lost device.
	 */
	if (error == ETIMEDOUT) {
		kern_logf("xe: vk: a batch ran past %u ms; its context is ended\n", XE_VK_BATCH_WAIT_MS);
		(void)drv_xe_context_end(context, EIO);
	}

	/* A context that failed reports its error, never EINVAL or ENOTSUP, which a caller takes for a draw's refusal. */
	if (error == EINVAL || error == ENOTSUP)
		error = EIO;
	if (error != 0)
		return error;

	/* Succeeded: the batch's work is done and visible. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects a session's GPU operations share, and the batch of a
 * submission (see vk-session.h).
 *
 * The three objects are user objects of the session below 4 GiB, cached
 * and coherent, so the CPU's writes reach the GPU without a flush.  An
 * operation takes a slot and room in the batch; when either runs out, or
 * the instruction windows do, what the batch holds runs first and
 * everything is free again.
 */

#include "vk-session.h"
#include "vk-batch.h"
#include "vk-genxml.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "../session.h"

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static void xe_gfx_batch_reset(struct xe_gfx_session *work);
static void xe_gfx_note_lost(struct xe_vk_session *session, struct xe_gfx_session *work);

/*
 * Returns the objects the session's operations share, making them on first
 * use.
 *
 * Returns NULL when an object cannot be made; the callers report it as the
 * GPU's memory run out (ENOSPC).
 */
struct xe_gfx_session *
drv_xe_gfx_session_get(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;
	int error;

	/* Reuses the objects made by an earlier operation. */
	if (session->gfx != NULL)
		return session->gfx;

	/* Allocates the record of the objects. */
	work = kern_calloc(1U, sizeof(*work));
	if (work == NULL)
		return NULL;

	/* Makes the state object of the slots. */
	error = drv_xe_gfx_object_create(session, XE_GFX_STATE_BYTES, &work->state);
	if (error != 0) {
		kern_free(work);
		return NULL;
	}

	/* Makes the batch object. */
	error = drv_xe_gfx_object_create(session, XE_GFX_BATCH_BYTES, &work->batch);
	if (error != 0) {
		drv_xe_gfx_object_destroy(session, work->state);
		kern_free(work);
		return NULL;
	}

	/* Makes the kernel object of the instruction windows. */
	error = drv_xe_gfx_object_create(session, XE_GFX_KERNEL_BYTES, &work->kernels);
	if (error != 0) {
		drv_xe_gfx_object_destroy(session, work->batch);
		drv_xe_gfx_object_destroy(session, work->state);
		kern_free(work);
		return NULL;
	}

	/* Starts with an empty batch over the batch object and the first generation of windows. */
	work->cursor.cmds = work->batch->address;
	work->cursor.capacity = XE_GFX_BATCH_BYTES / 4U;

	/* Writes the batch for the device's generation. */
	work->cursor.gen = session->vk->gen;
	xe_gfx_batch_reset(work);
	work->window_generation = 1U;

	/* Keeps the objects with the session until it closes. */
	session->gfx = work;

	/* Succeeded: the session has its state, batch and kernel objects. */
	return work;
}

/*
 * Releases what the session's operations kept: the state, batch and
 * kernel objects.  The GPU may still read them after a lost run; their
 * destroy keeps what no GT is shown to have let go of until its reset.
 */
void
drv_xe_gfx_session_close(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;

	/* A session that never ran an operation keeps nothing. */
	work = session->gfx;
	if (work == NULL)
		return;

	/* Destroys the three objects. */
	drv_xe_gfx_object_destroy(session, work->kernels);
	drv_xe_gfx_object_destroy(session, work->batch);
	drv_xe_gfx_object_destroy(session, work->state);

	/* Forgets the record, so a later operation makes new objects. */
	kern_free(work);
	session->gfx = NULL;
}

/*
 * Opens the batch a submission's operations are recorded into.
 *
 * Returns ENOSPC when the session's objects cannot be made, or EIO when a
 * run lost them.
 */
int
drv_xe_gfx_submit_begin(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;

	/* Takes the session's objects, making them for its first submission. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* A lost session records nothing more. */
	if (work->lost != 0)
		return EIO;

	/* From here every operation is appended to the batch, which starts empty with every slot free. */
	xe_gfx_batch_reset(work);
	work->open = 1;

	/* Succeeded: the batch is open. */
	return 0;
}

/*
 * Runs what a submission recorded and closes its batch.
 *
 * Returns 0, or the error of the GPU run.
 */
int
drv_xe_gfx_submit_end(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;
	int error;

	/* A session with no objects recorded nothing. */
	work = session->gfx;
	if (work == NULL)
		return 0;

	/* Runs the operations that have not run yet, then closes the batch. */
	error = drv_xe_gfx_flush(session, work);
	work->open = 0;

	/* Reports a batch that failed on the GPU. */
	if (error != 0)
		return error;

	/* Succeeded: every operation of the submission has run to its end. */
	return 0;
}

/*
 * Finds the instruction window of a vertex, a pixel and a geometry kernel,
 * or of a compute kernel alone (NULL for a kernel the window does not hold),
 * placing them in a new window when they are not in one of the current
 * generation.
 *
 * `owner`, `window` and `generation` are where the caller keeps the place
 * (owner NULL for kernels that belong to the session record itself); a
 * window is known by its offset in the kernel object.  When the object has
 * no room for a new window, what the batch holds runs and a new generation
 * starts from the object's start.  Returns 0 with the window in `space`,
 * E2BIG for kernels larger than one set may be, EIO in a lost session, or
 * the error of that run.
 */
int
drv_xe_gfx_window(
	struct xe_vk_session *session,
	struct xe_gfx_session *work,
	const void **owner,
	uint32_t *window,
	uint32_t *generation,
	const uint32_t *vs_code,
	uint32_t vs_bytes,
	const uint32_t *ps_code,
	uint32_t ps_bytes,
	const uint32_t *gs_code,
	uint32_t gs_bytes,
	struct xe_gfx_op_space *space)
{
	struct xe_gfx_kernel_layout layout;
	uint8_t *address;
	uint32_t room;
	int placed;
	int fits;
	int error;

	/* The GPU may still run the windows of a lost session. */
	if (work->lost != 0)
		return EIO;

	/*
	 * Lays the kernels out by their sizes; the same sizes give the same
	 * offsets, so kernels placed earlier are found where this puts them.
	 */
	fits = xe_gfx_kernel_layout(vs_bytes, ps_bytes, gs_bytes, &layout);
	if (!fits)
		return E2BIG;

	/* The kernels are in place when the record, the window and the generation still match. */
	placed = 0;
	if (*generation == work->window_generation && *window < work->window_next) {
		placed = 1;
		if (owner != NULL && *owner != (const void *)work)
			placed = 0;
	}

	/* Places the kernels in the next window when they are not in place. */
	if (!placed) {
		/*
		 * The object has no room left for the window: the recorded
		 * operations still name the ones in it, so they run before
		 * the object is filled again from its start.
		 */
		room = xe_gfx_window_bytes(&layout);
		if (room > XE_GFX_KERNEL_BYTES - work->window_next) {
			error = drv_xe_gfx_flush(session, work);
			if (error != 0)
				return error;

			work->window_generation++;
			work->window_next = 0U;
		}

		/* Copies the kernels into the window. */
		address = (uint8_t *)work->kernels->address + work->window_next;
		if (vs_code != NULL)
			kern_memcpy(address + layout.vs_offset, vs_code, vs_bytes);
		if (ps_code != NULL)
			kern_memcpy(address + layout.ps_offset, ps_code, ps_bytes);
		if (gs_code != NULL)
			kern_memcpy(address + layout.gs_offset, gs_code, gs_bytes);

		/* Remembers where the kernels are, for every later operation that runs them. */
		*window = work->window_next;
		*generation = work->window_generation;
		if (owner != NULL)
			*owner = work;
		work->window_next += room;
	}

	/* Hands the window to the operation. */
	space->window = (uint8_t *)work->kernels->address + *window;
	space->window_va = work->kernels->gpu_address + *window;
	space->instruction_va = work->kernels->gpu_address;
	space->kernels = layout;

	/* Succeeded: the kernels are in the window. */
	return 0;
}

/*
 * Takes a slot and batch room for one operation.
 *
 * Inside a submission, what the batch holds runs first when no slot or not
 * enough room for one operation is left; outside one, the operation starts
 * an empty batch of its own.  Returns 0 with the slot and the batch in
 * `space`, EIO in a lost session, or the error of that run.
 */
int
drv_xe_gfx_op_begin(
	struct xe_vk_session *session,
	struct xe_gfx_session *work,
	struct xe_gfx_op_space *space)
{
	int full;
	int error;

	/* The GPU may still read the slots and the batch of a lost session. */
	if (work->lost != 0)
		return EIO;

	/* Notes whether a slot and the room of one operation are left. */
	full = 0;
	if (work->slot_next >= XE_GFX_SLOTS) {
		full = 1;
	} else if (work->cursor.capacity - work->cursor.count < XE_GFX_OP_MAX_DWORDS) {
		full = 1;
	}

	/* Runs what the batch holds when the operation does not fit, or outside a submission. */
	if (full || !work->open) {
		error = drv_xe_gfx_flush(session, work);
		if (error != 0)
			return error;
	}

	/* Hands the next slot, cleared, and the batch to the operation, which starts here. */
	space->slot = (uint8_t *)work->state->address + (uint64_t)work->slot_next * XE_GFX_SLOT_BYTES;
	space->slot_va = work->state->gpu_address + (uint64_t)work->slot_next * XE_GFX_SLOT_BYTES;
	space->instruction_va = work->kernels->gpu_address;
	space->batch = &work->cursor;
	kern_memset(space->slot, 0, XE_GFX_SLOT_BYTES);
	work->op_start = work->cursor.count;

	/* Succeeded: the operation may write its slot and its commands. */
	return 0;
}

/*
 * Completes one operation begun by drv_xe_gfx_op_begin().
 *
 * `error` is how writing the operation ended.  A failed operation, or one
 * that did not fit the batch, is taken back out of the batch and its error
 * returned (ENOSPC for one that did not fit).  A written operation keeps its
 * slot; outside a submission it runs at once and the run's error is
 * returned.
 */
int
drv_xe_gfx_op_end(
	struct xe_vk_session *session,
	struct xe_gfx_session *work,
	int error)
{
	int run_error;

	/* An operation that did not fit its room fails as a batch that did not fit. */
	if (error == 0 && work->cursor.overflow != 0)
		error = ENOSPC;

	/* Takes a failed operation back out of the batch. */
	if (error != 0) {
		work->cursor.count = work->op_start;
		work->cursor.overflow = 0;

		/* The pipeline the batch is in is not known after the take-back; it is taken as 3D. */
		work->cursor.gpgpu = 0;
		return error;
	}

	/* The operation keeps its slot and waits in the batch. */
	work->slot_next++;
	work->ops_pending++;
	work->ops_total++;

	/* Outside a submission the operation runs at once. */
	if (!work->open) {
		run_error = drv_xe_gfx_flush(session, work);
		if (run_error != 0)
			return run_error;
	}

	/* Succeeded: the operation is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Runs what the batch holds to its end and empties it.
 *
 * The batch's last writes are flushed out of the caches, the batch is
 * ended and run on the session's render context; every slot is free again
 * afterwards, whatever the outcome.  Returns 0 (also for an empty batch),
 * or the error of the run.
 */
int
drv_xe_gfx_flush(
	struct xe_vk_session *session,
	struct xe_gfx_session *work)
{
	int error;

	/* An empty batch has nothing to run. */
	if (work->ops_pending == 0U) {
		xe_gfx_batch_reset(work);
		return 0;
	}

	/*
	 * Flushes what every operation wrote out of the render, depth and data
	 * caches, so the CPU and the next batch see it, and ends the batch.
	 */
	drv_xe_batch_pipe_control(&work->cursor,
				  XE2_PIPE_CONTROL_HDC_PIPELINE_FLUSH | XE2_PIPE_CONTROL_UNTYPED_DATAPORT_FLUSH,
				  XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
				  XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH | XE2_PIPE_CONTROL_DC_FLUSH);
	drv_xe_batch_end(&work->cursor);

	/* Runs the batch to its end on the session's render context, unless it did not fit. */
	error = ENOSPC;
	if (work->cursor.overflow == 0)
		error = drv_xe_gfx_batch_run(session, work->batch->gpu_address);
	work->runs_total++;

	/* Empties the batch: its operations have run, or failed, and every slot is free. */
	xe_gfx_batch_reset(work);

	/* Reports a batch that failed on the GPU, whose objects may not be written again. */
	if (error != 0) {
		xe_gfx_note_lost(session, work);
		kern_logf("xe: vk: batch failed on the GPU: error %d\n", error);
		return error;
	}

	/* Succeeded: the batch has run to its end. */
	return 0;
}

/*
 * Orders what the recorded operations wrote before what the next ones
 * read: the render, depth and data caches flushed, the texture and
 * constant caches invalidated.  Nothing is needed with no operation
 * recorded: a batch starts with clean caches.
 */
void
drv_xe_gfx_pass_barrier(
	struct xe_gfx_session *work)
{
	/* No operation waits in the batch. */
	if (work == NULL || work->ops_pending == 0U)
		return;

	/* Flushes the writers, then invalidates the readers. */
	drv_xe_batch_pipe_control(&work->cursor,
				  XE2_PIPE_CONTROL_HDC_PIPELINE_FLUSH | XE2_PIPE_CONTROL_UNTYPED_DATAPORT_FLUSH,
				  XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
				  XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH | XE2_PIPE_CONTROL_DC_FLUSH);
	drv_xe_batch_pipe_control(&work->cursor, 0U,
				  XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_CONSTANT_CACHE_INVALIDATE | XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE);
}

/*
 * Reports a kernel's offset from the instruction base: its window's place
 * in the kernel object plus its offset in the window.
 */
uint32_t
drv_xe_gfx_kernel_offset(
	const struct xe_gfx_op_space *space,
	uint32_t offset)
{
	/* Succeeded: the window's distance from the kernel object's start, and the kernel's in it. */
	return (uint32_t)(space->window_va - space->instruction_va) + offset;
}

/*
 * Makes one object of the session's memory below 4 GiB, cached and
 * coherent: the session's own objects, and a query pool's counters.
 * Returns the object creation's error.
 */
int
drv_xe_gfx_object_create(
	struct xe_vk_session *session,
	uint64_t bytes,
	struct xe_user_object **result)
{
	struct xe_session *gpu;
	int error;

	/* Makes the object under the session's lock. */
	gpu = session->gpu;
	mutex_lock(&gpu->lock);

	error = drv_xe_user_object_create(gpu, bytes, 1U, 0U, result);

	mutex_unlock(&gpu->lock);

	/* Reports an object that could not be made. */
	if (error != 0) {
		kern_logf("xe: vk: an object of %llu bytes for the session's operations could not be made: error %d\n",
			  (unsigned long long)bytes,
			  error);
		return error;
	}

	/* Succeeded: the object is mapped below 4 GiB. */
	return 0;
}

/*
 * Destroys one object drv_xe_gfx_object_create() made.
 */
void
drv_xe_gfx_object_destroy(
	struct xe_vk_session *session,
	struct xe_user_object *object)
{
	struct xe_session *gpu;

	/* Destroys the object under the session's lock. */
	gpu = session->gpu;
	mutex_lock(&gpu->lock);

	drv_xe_user_object_destroy(object);

	mutex_unlock(&gpu->lock);
}

/* Empties the batch: no dword written, no operation pending, every slot free. */
static void
xe_gfx_batch_reset(
	struct xe_gfx_session *work)
{
	/* The cursor starts over at the batch object's start. */
	work->cursor.count = 0U;
	work->cursor.overflow = 0;

	/* A new batch starts in a pipeline that is not known, which is taken as 3D, with no flush put off. */
	work->cursor.gpgpu = 0;
	work->cursor.deferred_flush = 0U;
	work->slot_next = 0U;
	work->ops_pending = 0U;
	work->transfer_pending = 0;
	work->op_start = 0U;
}

/*
 * Marks the session's objects lost when its render context has failed.
 *
 * A context's failure is never taken back, so nothing of the session could
 * run any more.  A batch refused before it reached the context (a GT under
 * reset, no free job slot) leaves the context and the objects as they were.
 */
static void
xe_gfx_note_lost(
	struct xe_vk_session *session,
	struct xe_gfx_session *work)
{
	const struct xe_context *context;

	/* No context was made, so the GPU was never given the objects. */
	context = session->gpu->contexts[XE_SESSION_RENDER];
	if (context == NULL)
		return;

	/* A failure of the run was set before it returned; without one the context takes the next batch. */
	if (context->error == 0)
		return;

	/* The GPU may still read the objects. */
	work->lost = 1;
}

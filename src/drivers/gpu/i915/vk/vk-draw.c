/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recorded draws on the GPU, and the batch of a submission (see vk-draw.h).
 *
 * The pipeline's kernels come from the executor's own compiler and are
 * placed once in an instruction window.  A draw writes its heaps into a
 * slot of the state object and appends its commands to the batch; the batch
 * runs synchronously on the session's render context when the submission
 * ends, or at once for a draw outside a submission.
 */

#include "vk-draw.h"
#include "vk-batch.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "vk-state.h"
#include <drivers/kapi/kcrt.h>

#include "../i915.h"
#include "../memory.h"
#include "../perf.h"
#include "../session.h"
#include "../worker.h"
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
#include "../compiler/compiler.h"
#endif

#include <drivers/kapi/device-io.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../intel/commands.h"
#include "../intel/genxml.h"
#include "../intel/genxml-gen9.h"

/*
 * The draw checkpoint.
 *
 * The test build defines it to look at what the first draws of a session
 * left in their render target (the pixel census and the image dump the
 * oracle test rebuilds).  It is weak so that a production kernel links
 * without it and the call site is a null test.
 */
extern void drv_i915_gfx_draw_checkpoint(const struct i915_gfx_image *target, unsigned draw) __attribute__((weak));

/* The stages of the scratch buffer's parts, as the index of struct i915_gfx_session's scratch arrays. */
#define I915_DRAW_SCRATCH_VERTEX	0U
#define I915_DRAW_SCRATCH_PIXEL		1U
#define I915_DRAW_SCRATCH_COMPUTE	2U
#define I915_DRAW_SCRATCH_GEOMETRY	3U

static int i915_draw_object_create(struct i915_render_session *session, uint64_t bytes, struct i915_gem_object **result);
static int i915_draw_scratch(struct i915_render_session *session, struct i915_gfx_session *work, struct i915_gfx_kernels *kernels);
static int i915_draw_writes_storage(const struct i915_gfx_kernels *kernels);
static int i915_draw_geometry_check(const struct i915_gfx_pipeline *pipeline, const struct i915_gfx_kernels *kernels);
static int i915_draw_scratch_grow(struct i915_render_session *session, struct i915_gfx_session *work, const struct i915_gfx_kernels *kernels);
static void i915_draw_object_destroy(struct i915_render_session *session, struct i915_gem_object *object);
static int i915_draw_build_batch(struct i915_gfx_session *work, struct i915_gfx_batch *batch, const struct i915_gfx_op_space *space, const struct i915_gfx_draw_state *state, const struct i915_gfx_kernels *kernels, const struct i915_gfx_image *target, const struct i915_gfx_image *depth, uint32_t mocs, const struct i915_gfx_draw_args *args);
static void i915_draw_log_batch(const struct i915_gfx_session *work, uint32_t dwords);
static void i915_gfx_frame_stat(struct i915_render_session *session, struct i915_gfx_session *work);

/*
 * Returns the objects the session's draws and rectangles share, making them
 * on first use.
 *
 * Returns NULL when an object cannot be made; the callers report it as the
 * GPU's memory run out (ENOSPC), which the three objects are made of.
 */
struct i915_gfx_session *
drv_i915_gfx_session_get(
	struct i915_render_session *session)
{
	struct i915_gfx_session *work;
	int error;

	/* Reuses the objects made by an earlier draw or rectangle. */
	if (session->gfx != NULL)
		return session->gfx;

	/* Allocates the record of the objects. */
	work = kern_calloc(1U, sizeof(*work));
	if (work == NULL)
		return NULL;

	/* Makes the state object of the slots. */
	error = i915_draw_object_create(session, I915_GFX_STATE_BYTES, &work->state);
	if (error != 0) {
		kern_free(work);
		return NULL;
	}

	/* Makes the batch object. */
	error = i915_draw_object_create(session, I915_GFX_BATCH_BYTES, &work->batch);
	if (error != 0) {
		i915_draw_object_destroy(session, work->state);
		kern_free(work);
		return NULL;
	}

	/* Makes the kernel object of the instruction windows. */
	error = i915_draw_object_create(session, I915_GFX_KERNEL_BYTES, &work->kernels);
	if (error != 0) {
		i915_draw_object_destroy(session, work->batch);
		i915_draw_object_destroy(session, work->state);
		kern_free(work);
		return NULL;
	}

	/*
	 * Starts with an empty batch over the batch object, built for the GT's
	 * graphics version, and the first generation of windows.
	 */
	work->cursor.cmds = work->batch->address;
	work->cursor.count = 0U;
	work->cursor.capacity = I915_GFX_BATCH_BYTES / 4U;
	work->cursor.overflow = 0;
	work->cursor.graphics_ver = session->vk->i915->gt.graphics_ver;
	work->window_generation = 1U;

	/* Keeps the objects with the session until it closes. */
	session->gfx = work;

	/* Succeeded: the session has its state, batch and kernel objects. */
	return work;
}

/*
 * Releases what the session's draws and rectangles kept: the state, batch
 * and kernel objects.
 */
void
drv_i915_gfx_session_close(
	struct i915_render_session *session)
{
	struct i915_gfx_session *work;
	struct i915_device *device;

	/* A session that never drew keeps nothing. */
	work = session->gfx;
	if (work == NULL)
		return;

	/* Unbinds and destroys the three objects. */
	device = session->vk->i915;
	mutex_lock(&device->mutex);

	drv_i915_gem_unbind_vm(work->state);
	drv_i915_gem_destroy(&device->gem, work->state);
	drv_i915_gem_unbind_vm(work->batch);
	drv_i915_gem_destroy(&device->gem, work->batch);
	drv_i915_gem_unbind_vm(work->kernels);
	drv_i915_gem_destroy(&device->gem, work->kernels);

	mutex_unlock(&device->mutex);

	/* Destroys the scratch buffer the spilling kernels had. */
	if (work->scratch != NULL)
		i915_draw_object_destroy(session, work->scratch);

#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	/* Frees the cached compute state-reset kernel binary, if built. */
	if (work->native_clear_binary != NULL)
		drv_i915_shader_binary_free(work->native_clear_binary);
#endif

	/* Forgets the record, so a later draw makes new objects. */
	kern_free(work);
	session->gfx = NULL;
}

/*
 * Opens the batch a submission's operations are recorded into.
 *
 * Returns ENOSPC when the session's objects cannot be made.
 */
int
drv_i915_gfx_submit_begin(
	struct i915_render_session *session)
{
	struct i915_gfx_session *work;

	/* Takes the session's objects, making them for its first submission. */
	work = drv_i915_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/*
	 * From here every draw and rectangle is appended to the batch, which
	 * starts empty with every slot free.
	 */
	work->open = 1;
	work->slot_next = 0U;
	work->cursor.count = 0U;
	work->cursor.overflow = 0;
	work->ops_pending = 0U;
	work->transfer_pending = 0;

	/* Notes when the submission started, for the frame timing. */
	work->submit_start = drv_i915_perf_now();

	/* Succeeded: the batch is open. */
	return 0;
}

/*
 * Runs what a submission recorded and closes its batch.
 *
 * Returns 0, or the error of the GPU run.
 */
int
drv_i915_gfx_submit_end(
	struct i915_render_session *session)
{
	struct i915_gfx_session *work;
	struct i915_device *device;
	int error;

	/* A session with no objects recorded nothing. */
	work = session->gfx;
	if (work == NULL)
		return 0;

	/* Runs the operations that have not run yet, then closes the batch. */
	error = drv_i915_gfx_flush(session, work);
	work->open = 0;

	/* Counts the submission in the session's frame timing, logged every five seconds. */
	i915_gfx_frame_stat(session, work);

	/* Counts the submission's time and logs the timing once a window is over. */
	device = session->vk->i915;
	drv_i915_perf_add(&device->perf, I915_PERF_SUBMIT, work->submit_start);
	drv_i915_perf_report(&device->perf, 0);

	/* Reports a batch that failed on the GPU. */
	if (error != 0)
		return error;

	/* Succeeded: every operation of the submission has run to its end. */
	return 0;
}

/*
 * Finds the instruction window of a set of kernels (vertex, geometry,
 * pixel; NULL for a stage the window does not hold), placing them in a new
 * window when they are not in one of the current generation.
 *
 * `owner`, `window` and `generation` are where the caller keeps the place
 * (owner NULL for kernels that belong to the session record itself); a
 * window is known by its offset in the kernel object.  A new window is
 * filled with threads that only end themselves before the kernels are copied
 * in; when the object has no room for it, what the batch holds runs and a
 * new generation starts from the object's start.  Returns 0 with the window
 * in `space`, E2BIG for kernels larger than one set may be, or the error of
 * that run.
 */
int
drv_i915_gfx_window(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	const void **owner,
	uint32_t *window,
	uint32_t *generation,
	const uint32_t *vs_code,
	uint32_t vs_bytes,
	const uint32_t *gs_code,
	uint32_t gs_bytes,
	const uint32_t *ps_code,
	uint32_t ps_bytes,
	struct i915_gfx_op_space *space)
{
	struct i915_gfx_kernel_layout layout;
	uint8_t *address;
	uint32_t room;
	int placed;
	int fits;
	int error;

	/*
	 * Lays the kernels out by their sizes; the same sizes give the same
	 * offsets, so kernels placed earlier are found where this puts them.
	 * A pipeline's kernels were checked to fit when it was made.
	 */
	fits = i915_gfx_kernel_layout(vs_bytes, gs_bytes, ps_bytes, &layout);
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
		room = i915_gfx_window_bytes(&layout);
		if (room > I915_GFX_KERNEL_BYTES - work->window_next) {
			error = drv_i915_gfx_flush(session, work);
			if (error != 0)
				return error;

			work->window_generation++;
			work->window_next = 0U;
		}

		/* Fills the window with threads that end at once, then copies the kernels in. */
		address = (uint8_t *)work->kernels->address + work->window_next;
		drv_i915_gfx_instruction_fill(address, room, work->cursor.graphics_ver);
		if (vs_code != NULL)
			kern_memcpy(address + layout.vs_offset, vs_code, vs_bytes);
		if (gs_code != NULL)
			kern_memcpy(address + layout.gs_offset, gs_code, gs_bytes);
		if (ps_code != NULL)
			kern_memcpy(address + layout.ps_offset, ps_code, ps_bytes);

		/* Remembers where the kernels are, for every later operation that runs them. */
		*window = work->window_next;
		*generation = work->window_generation;
		if (owner != NULL)
			*owner = work;
		work->window_next += room;
	}

	/* Hands the window to the operation. */
	space->window = (uint8_t *)work->kernels->address + *window;
	space->window_va = work->kernels->va + *window;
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
 * `space`, or the error of that run.
 */
int
drv_i915_gfx_op_begin(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	struct i915_gfx_op_space *space)
{
	int full;
	int error;

	/* Notes whether a slot and the room of one operation are left. */
	full = 0;
	if (work->slot_next >= I915_GFX_SLOTS) {
		full = 1;
	} else if (work->cursor.capacity - work->cursor.count < I915_GFX_OP_MAX_DWORDS) {
		full = 1;
	}

	/* A submission's batch that is full runs before its end (the frame timing counts it). */
	if (full && work->open)
		work->stat_full++;

	/* Runs what the batch holds when the operation does not fit, or outside a submission. */
	if (full || !work->open) {
		error = drv_i915_gfx_flush(session, work);
		if (error != 0)
			return error;
	}

	/* Hands the next slot and the batch to the operation, which starts here. */
	space->slot = (uint8_t *)work->state->address + (uint64_t)work->slot_next * I915_GFX_SLOT_BYTES;
	space->slot_va = work->state->va + (uint64_t)work->slot_next * I915_GFX_SLOT_BYTES;
	space->surf_base_va = space->slot_va + I915_GFX_SURFACE_HEAP;
	space->dyn_base_va = space->slot_va + I915_GFX_DYNAMIC_HEAP;
	space->vs_push_va = space->slot_va + I915_GFX_PUSH_BUFFER;
	space->ps_push_va = space->slot_va + I915_GFX_PS_PUSH_BUFFER;
	space->gs_push_va = space->slot_va + I915_GFX_GS_PUSH_BUFFER;
	space->scratch_va = space->slot_va + I915_GFX_SCRATCH;
	space->surf_rel = 0U;
	space->dyn_rel = 0U;
	space->packed = 0;
	space->surf_dyn_cached = 0;
	space->batch = &work->cursor;
	work->op_start = work->cursor.count;
	work->op_urb_vs_size = work->cursor.urb_vs_size;
	work->op_urb_gs_size = work->cursor.urb_gs_size;
	work->op_is_packed = 0;
	work->last_surf_base = 0U;
	work->last_dyn_base = 0U;
	work->last_pipeline = NULL;
	work->last_depth = NULL;
	work->last_framebuffer = NULL;
	work->last_urb_entry_size = 0U;
	work->last_width = 0U;
	work->last_height = 0U;
	work->last_target = NULL;
	work->last_vb_valid = 0;
	work->last_ib_valid = 0;
	work->last_surf_valid = 0;
	work->last_dyn_valid = 0;

	/* Succeeded: the operation may write its slot and its commands. */
	return 0;
}

static int
i915_draw_packed_begin(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	const struct i915_gfx_kernels *kernels,
	int want_reuse,
	struct i915_gfx_op_space *space,
	uint32_t **surface_out,
	uint32_t **dynamic_out,
	uint8_t **vs_push_out,
	uint8_t **ps_push_out,
	uint8_t **gs_push_out)
{
	uint32_t vs_sz;
	uint32_t ps_sz;
	uint32_t gs_sz;
	uint32_t push_total;
	uint32_t surf_win;
	uint32_t surf_rel;
	uint32_t dyn_win;
	uint32_t dyn_rel;
	uint32_t surf_off;
	uint32_t dyn_off;
	uint32_t push_off;
	uint8_t *base_ptr;
	int reuse;
	int full;
	int error;

	vs_sz = (kernels->vs_push.regs * 32U + 63U) & ~63U;
	ps_sz = (kernels->ps_push.regs * 32U + 63U) & ~63U;
	gs_sz = (kernels->gs_code != NULL) ? ((kernels->gs_push.regs * 32U + 63U) & ~63U) : 0U;
	if (vs_sz == 0U)
		vs_sz = 64U;
	if (ps_sz == 0U)
		ps_sz = 64U;
	if (kernels->gs_code != NULL && gs_sz == 0U)
		gs_sz = 64U;
	push_total = vs_sz + ps_sz + gs_sz;

	reuse = want_reuse && work->open && work->last_surf_valid && work->last_dyn_valid;

	surf_win = work->surf_win;
	surf_rel = work->surf_rel;
	dyn_win = work->dyn_win;
	dyn_rel = work->dyn_rel;
	if (!reuse) {
		if (surf_rel + I915_GFX_SURF_STRIDE > I915_GFX_PACK_WINDOW_BYTES) {
			surf_win++;
			surf_rel = 0U;
		}
		if (dyn_rel + I915_GFX_DYN_STRIDE > I915_GFX_PACK_WINDOW_BYTES) {
			dyn_win++;
			dyn_rel = 0U;
		}
	}

	full = 0;
	if ((!reuse && (uint64_t)(surf_win + 1U) * I915_GFX_PACK_WINDOW_BYTES > I915_GFX_SURF_ARENA_BYTES) ||
	    (!reuse && (uint64_t)(dyn_win + 1U) * I915_GFX_PACK_WINDOW_BYTES > I915_GFX_DYN_ARENA_BYTES) ||
	    work->push_off + push_total > I915_GFX_PUSH_ARENA_BYTES ||
	    work->cursor.capacity - work->cursor.count < I915_GFX_OP_MAX_DWORDS) {
		full = 1;
	}

	if (full && work->open)
		work->stat_full++;

	if (full || !work->open) {
		error = drv_i915_gfx_flush(session, work);
		if (error != 0)
			return error;
		surf_win = 0U;
		surf_rel = 0U;
		dyn_win = 0U;
		dyn_rel = 0U;
		reuse = 0;
	}

	push_off = I915_GFX_PUSH_ARENA_OFFSET + work->push_off;
	base_ptr = (uint8_t *)work->state->address;
	*vs_push_out = base_ptr + push_off;
	*ps_push_out = base_ptr + push_off + vs_sz;
	*gs_push_out = (gs_sz != 0U) ? (base_ptr + push_off + vs_sz + ps_sz) : NULL;

	space->slot = base_ptr;
	space->slot_va = work->state->va;
	space->vs_push_va = work->state->va + push_off;
	space->ps_push_va = work->state->va + push_off + vs_sz;
	space->gs_push_va = (gs_sz != 0U) ? (work->state->va + push_off + vs_sz + ps_sz) : 0U;
	space->scratch_va = work->state->va + I915_GFX_SCRATCH;
	space->packed = 1;
	space->surf_dyn_cached = reuse;
	space->batch = &work->cursor;

	if (reuse) {
		*surface_out = NULL;
		*dynamic_out = NULL;
		space->surf_base_va = work->cur_surf_base_va;
		space->dyn_base_va = work->cur_dyn_base_va;
		space->surf_rel = work->cur_surf_rel;
		space->dyn_rel = work->cur_dyn_rel;
		work->op_surf_advance = 0U;
		work->op_dyn_advance = 0U;
	} else {
		surf_off = I915_GFX_SURF_ARENA_OFFSET + surf_win * I915_GFX_PACK_WINDOW_BYTES + surf_rel;
		dyn_off = I915_GFX_DYN_ARENA_OFFSET + dyn_win * I915_GFX_PACK_WINDOW_BYTES + dyn_rel;
		*surface_out = (uint32_t *)(void *)(base_ptr + surf_off);
		*dynamic_out = (uint32_t *)(void *)(base_ptr + dyn_off);
		space->surf_base_va = work->state->va + I915_GFX_SURF_ARENA_OFFSET + (uint64_t)surf_win * I915_GFX_PACK_WINDOW_BYTES;
		space->dyn_base_va = work->state->va + I915_GFX_DYN_ARENA_OFFSET + (uint64_t)dyn_win * I915_GFX_PACK_WINDOW_BYTES;
		space->surf_rel = surf_rel;
		space->dyn_rel = dyn_rel;
		work->surf_win = surf_win;
		work->surf_rel = surf_rel;
		work->dyn_win = dyn_win;
		work->dyn_rel = dyn_rel;
		work->op_surf_advance = I915_GFX_SURF_STRIDE;
		work->op_dyn_advance = I915_GFX_DYN_STRIDE;
	}
	work->op_push_advance = push_total;
	work->op_is_packed = 1;
	work->op_start = work->cursor.count;
	work->op_urb_vs_size = work->cursor.urb_vs_size;
	work->op_urb_gs_size = work->cursor.urb_gs_size;

	return 0;
}

/*
 * Completes one operation begun by drv_i915_gfx_op_begin().
 *
 * `error` is how writing the operation ended.  A failed operation, or one
 * that did not fit the batch, is taken back out of the batch and its error
 * returned (ENOSPC for one that did not fit).  A written operation keeps its
 * slot; outside a submission it runs at once and the run's error is
 * returned.
 */
int
drv_i915_gfx_op_end(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	int error)
{
	int run_error;

	/* An operation that did not fit its room fails as a batch that did not fit. */
	if (error == 0 && work->cursor.overflow != 0)
		error = ENOSPC;

	/* Takes a failed operation back out of the batch; the state it set there is set again by the next one. */
	if (error != 0) {
		work->cursor.count = work->op_start;
		work->cursor.urb_vs_size = work->op_urb_vs_size;
		work->cursor.urb_gs_size = work->op_urb_gs_size;
		work->cursor.overflow = 0;
		work->last_pipeline = NULL;
		work->last_framebuffer = NULL;
		work->last_surf_base = 0U;
		work->last_dyn_base = 0U;
		work->last_urb_entry_size = 0U;
		work->last_width = 0U;
		work->last_height = 0U;
		work->last_vb_valid = 0;
		work->last_ib_valid = 0;
		work->last_surf_valid = 0;
		work->last_dyn_valid = 0;
		return error;
	}

	/* The operation keeps its slot/arena space and waits in the batch. */
	if (work->op_is_packed != 0) {
		work->surf_rel += work->op_surf_advance;
		work->dyn_rel += work->op_dyn_advance;
		work->push_off += work->op_push_advance;
	} else {
		work->slot_next++;
	}
	work->ops_pending++;

	/* Outside a submission the operation runs at once. */
	if (!work->open) {
		run_error = drv_i915_gfx_flush(session, work);
		if (run_error != 0)
			return run_error;
	}

	/* Succeeded: the operation is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Runs what the batch holds to its end and empties it.
 *
 * The batch is ended, made visible to the GPU and run on the session's
 * render context; every slot is free again afterwards, whatever the
 * outcome.  Returns 0 (also for an empty batch), or the error of the run.
 */
int
drv_i915_gfx_flush(
	struct i915_render_session *session,
	struct i915_gfx_session *work)
{
	uint64_t start;
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	int native_batch;
#endif
	uint32_t dwords;
	int error;

	/* An empty batch has nothing to run. */
	if (work->ops_pending == 0U) {
		work->cursor.count = 0U;
		work->slot_next = 0U;
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
		work->native_batch = 0;
#endif
		return 0;
	}

	/* Flushes all draws in the batch before ending it. */
	drv_i915_gfx_emit_flush(&work->cursor);

	/* Runs the batch to its end on the session's render context, timing it for the frame timing. */
	start = drv_i915_perf_now();
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	native_batch = work->native_batch;
	work->native_batch = 0;
	if (native_batch != 0) {
		drv_i915_gfx_emit_batch_end(&work->cursor);
		kern_io_write_barrier();
		session->gpu_sends++;
		error = drv_i915_worker_run_sync_native(session->vk->i915, session->gpu, &session->gpu->contexts[I915_ENGINE_RCS0], work->batch->va);
	} else {
		error = drv_i915_gfx_batch_run(session, &work->cursor, work->batch->va, I915_ENGINE_RCS0);
	}
#else
	error = drv_i915_gfx_batch_run(session, &work->cursor, work->batch->va, I915_ENGINE_RCS0);
#endif
	work->stat_run_ns += drv_i915_perf_now() - start;
	work->stat_runs++;
	work->stat_ops += work->ops_pending;
	work->stat_ops_now += work->ops_pending;

	/* Says what a batch that failed on the GPU held, while it is still there. */
	dwords = work->cursor.count;
	if (error != 0)
		i915_draw_log_batch(work, dwords);

	/* Empties the batch: its operations have run, or failed, and every slot is free. */
	work->cursor.count = 0U;
	work->cursor.overflow = 0;
	work->slot_next = 0U;
	work->ops_pending = 0U;
	work->transfer_pending = 0;
	work->last_pipeline = NULL;
	work->last_depth = NULL;
	work->last_framebuffer = NULL;
	work->last_window_va = 0U;
	work->last_urb_entry_size = 0U;
	work->last_width = 0U;
	work->last_height = 0U;
	work->last_target = NULL;
	work->last_vb_valid = 0;
	work->last_ib_valid = 0;
	work->last_surf_valid = 0;
	work->last_dyn_valid = 0;
	work->last_gs_urb_entry_size = 0U;
	work->last_ps_has_uav = 0U;
	work->last_width = 0U;
	work->last_height = 0U;
	work->last_target = NULL;
	work->last_vb_valid = 0;
	work->last_ib_valid = 0;
	work->last_surf_valid = 0;
	work->last_dyn_valid = 0;
	work->surf_win = 0U;
	work->surf_rel = 0U;
	work->dyn_win = 0U;
	work->dyn_rel = 0U;
	work->push_off = 0U;
	work->last_surf_base = 0U;
	work->last_dyn_base = 0U;
	work->last_inst_base = 0U;
	work->last_gen_base = 0U;

	/* Reports a batch that failed on the GPU, never as EINVAL or ENOTSUP, which a caller takes for a draw's refusal. */
	if (error != 0) {
		kern_logf("i915: vk: batch failed on the GPU: error %d\n", error);
		if (error == EINVAL || error == ENOTSUP)
			error = EIO;
		return error;
	}

	/* Succeeded: the batch has run to its end. */
	return 0;
}

/*
 * Logs where the operations of a failed batch are, one line for each
 * 3DPRIMITIVE: its offset in bytes and those of the last STATE_BASE_ADDRESS,
 * URB allocation and PIPE_CONTROL since the one before it (0 for none), then
 * a line for what follows the last.  ACTHD minus the batch's address falls
 * into one of them, which is the operation the engine had reached.
 */
static void
i915_draw_log_batch(
	const struct i915_gfx_session *work,
	uint32_t dwords)
{
	const uint32_t *cmds;
	uint32_t at;
	uint32_t header;
	uint32_t opcode;
	uint32_t length;
	uint32_t bases;
	uint32_t urb;
	uint32_t flush;

	cmds = work->cursor.cmds;
	bases = 0U;
	urb = 0U;
	flush = 0U;
	kern_logf("i915: vk: batch 0x%llx holds 0x%x bytes, %u operations\n",
		  (unsigned long long)work->batch->va, dwords * 4U, work->ops_pending);

	/* Walks the packets by the length each header has. */
	for (at = 0U; at < dwords; at += length) {
		header = cmds[at];
		opcode = header >> 16;
		length = 1U;

		/* PIPELINE_SELECT and 3DSTATE_VF_STATISTICS are packets of one dword. */
		if ((header >> 29) == 3U && opcode != GEN12_CMD_PIPELINE_SELECT && opcode != GEN12_CMD_3DSTATE_VF_STATISTICS)
			length = (header & 0xffU) + 2U;
		else if ((header >> 29) == 0U && ((header >> 23) & 0x3fU) >= 0x10U)
			length = (header & 0x3fU) + 2U;

		/* Notes the packets that matter, and logs them at the primitive they lead to. */
		if (opcode == GEN12_CMD_STATE_BASE_ADDRESS)
			bases = at * 4U;
		else if (opcode == GEN12_CMD_3DSTATE_URB_ALLOC_VS)
			urb = at * 4U;
		else if (opcode == (uint32_t)I915_CMD_GFX_OP_PIPE_CONTROL(6) >> 16)
			flush = at * 4U;
		if (opcode == GEN12_CMD_3DPRIMITIVE) {
			kern_logf("i915: vk: primitive at 0x%x: bases 0x%x urb 0x%x flush 0x%x\n", at * 4U, bases, urb, flush);
			bases = 0U;
			urb = 0U;
			flush = 0U;
		}
	}
	kern_logf("i915: vk: tail: bases 0x%x urb 0x%x flush 0x%x\n", bases, urb, flush);
}

void
drv_i915_gfx_pass_barrier(
	struct i915_gfx_session *work)
{
	if (work == NULL || work->ops_pending == 0U)
		return;
	drv_i915_gfx_emit_pass_barrier(&work->cursor);
	work->last_surf_valid = 0;
	work->last_dyn_valid = 0;
}

/*
 * Ends a batch and runs it to its end on one of the session's engine contexts.
 */
int
drv_i915_gfx_batch_run(
	struct i915_render_session *session,
	struct i915_gfx_batch *batch,
	uint64_t batch_va,
	unsigned engine)
{
	int error;

	/* Ends the batch and makes the CPU writes visible before the GPU reads them. */
	drv_i915_gfx_emit_batch_end(batch);
	kern_io_write_barrier();

	/* Runs it in the session's context of the engine, to its end; it counts as sent even when it fails. */
	session->gpu_sends++;
	error = drv_i915_worker_run_sync(session->vk->i915, &session->gpu->contexts[engine], batch_va);
	if (error != 0)
		return error;

	/* Succeeded: the batch has run to its end. */
	return 0;
}

/*
 * Records one draw or indexed draw into the submission's batch, or runs it
 * to its end outside a submission.
 *
 * The draw needs a prepared pipeline, a render pass and a framebuffer;
 * its attachments are optional (a pass without any draws over the
 * framebuffer's extent into null targets, for its shaders' stores and its
 * occlusion queries), and an indexed draw needs an index buffer.  Returns EINVAL or ENOTSUP for a draw the path refuses,
 * ENOSPC when the session's objects cannot be made or the draw does not
 * fit a batch, or the error of a GPU run.
 */
int
drv_i915_gfx_draw(
	struct i915_render_session *session,
	const struct i915_gfx_draw_state *state,
	const struct i915_gfx_draw_args *args)
{
	struct i915_gfx_session *work;
	struct i915_gfx_op_space space;
	struct i915_gfx_kernels kernels;
	const struct i915_gfx_image *target;
	const struct i915_gfx_image *depth;
	const struct i915_gfx_view *extent;
	const char *counted;
	uint64_t target_va;
	uint32_t mocs;
	uint32_t window_offset;
	unsigned dwords;
	int writes;
	int refused;
	int error;

	/* Refuses a draw with no prepared pipeline, render pass or framebuffer bound, or a framebuffer of no extent. */
	refused = 0;
	extent = NULL;
	if (state->pipeline == NULL) {
		refused = 1;
	} else if (state->pipeline->kernels_ready == 0) {
		refused = 1;
	} else if (state->pass == NULL) {
		refused = 1;
	} else if (state->framebuffer == NULL) {
		refused = 1;
	} else {
		extent = drv_i915_gfx_draw_extent_view(state);
		if (extent == NULL && (state->framebuffer->width == 0U || state->framebuffer->height == 0U))
			refused = 1;
	}

	/* Says why the draw is refused. */
	if (refused != 0) {
		kern_logf("i915: vk: draw refused: no pipeline, render pass or framebuffer is bound\n");
		return EINVAL;
	}

	/*
	 * Takes the image whose extent the draw covers (the first colour
	 * attachment, or the depth attachment of a pass without colour; none
	 * for a pass without attachments, which covers the framebuffer's
	 * extent), and the depth target when the pass has one.
	 */
	target = NULL;
	if (extent != NULL)
		target = extent->image;
	depth = NULL;
	if (state->pass->depth_attachment < state->framebuffer->view_count &&
	    state->framebuffer->views[state->pass->depth_attachment] != NULL)
		depth = state->framebuffer->views[state->pass->depth_attachment]->image;

	/* Takes the session's objects, making them on the first draw. */
	work = drv_i915_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* A draw's inputs, depth and state are cached (its colour targets take the display's entry). */
	mocs = drv_i915_gfx_mocs_cached(work->cursor.graphics_ver);

	/* Takes the pipeline's kernels and their push data layouts. */
	drv_i915_gfx_pipeline_kernels(state->pipeline, &kernels);

	/* A draw while an occlusion query is active has its pixel stage declare a UAV. */
	if (work->occlusion_queries != 0U)
		kernels.ps_has_uav = 1U;

	/* Refuses a geometry stage the draw cannot run: its input primitive. */
	if (kernels.gs_code != NULL) {
		error = i915_draw_geometry_check(state->pipeline, &kernels);
		if (error != 0)
			return error;
	}

	/*
	 * Uniform data is copied into the push data by the CPU now, so a
	 * rectangle recorded before the draw, which may have written the
	 * buffer, runs first.
	 */
	if (work->transfer_pending != 0) {
		if (kernels.vs_push.block_count != 0U ||
		    kernels.gs_push.block_count != 0U ||
		    kernels.ps_push.block_count != 0U) {
			error = drv_i915_gfx_flush(session, work);
			if (error != 0)
				return error;
		}
	}

	/* Gives kernels that spill their part of the scratch buffer. */
	error = i915_draw_scratch(session, work, &kernels);
	if (error != 0)
		return error;

	/* Finds the pipeline's instruction window, placing its kernels the first time. */
	error = drv_i915_gfx_window(session,
				    work,
				    &state->pipeline->kernel_owner,
				    &state->pipeline->kernel_window,
				    &state->pipeline->kernel_generation,
				    kernels.vs_code,
				    kernels.vs_bytes,
				    kernels.gs_code,
				    kernels.gs_bytes,
				    kernels.ps_code,
				    kernels.ps_bytes,
				    &space);
	if (error != 0)
		return error;

	/* Points the stages at where the window has the kernels. */
	kernels.offsets = space.kernels;

	/*
	 * Counts them from the kernel object, which is the instruction base of
	 * every draw: another pipeline then needs no other state bases.
	 */
	window_offset = (uint32_t)(space.window_va - work->kernels->va);
	kernels.offsets.vs_offset += window_offset;
	kernels.offsets.gs_offset += window_offset;
	kernels.offsets.ps_offset += window_offset;

	/* Takes the draw's state space (packed arena in the common case) and its room in the batch. */
	if (kernels.vs_samplers == 0U && kernels.gs_samplers == 0U && kernels.ps_samplers <= 4U) {
		uint32_t *surface_ptr;
		uint32_t *dynamic_ptr;
		uint8_t *vs_push_ptr;
		uint8_t *ps_push_ptr;
		uint8_t *gs_push_ptr;
		int want_reuse;

		want_reuse = (work->cursor.count != 0U &&
			      work->last_pipeline == state->pipeline &&
			      work->last_window_va == space.window_va &&
			      work->last_ps_has_uav == kernels.ps_has_uav &&
			      work->last_dset_gen == state->dset_gen &&
			      work->last_dyn_gen == state->dyn_gen &&
			      work->last_framebuffer == state->framebuffer &&
			      work->last_target == target);

		error = i915_draw_packed_begin(session, work, &kernels, want_reuse, &space,
					       &surface_ptr, &dynamic_ptr,
					       &vs_push_ptr, &ps_push_ptr, &gs_push_ptr);
		if (error != 0)
			return error;

		if (space.surf_dyn_cached != 0) {
			error = drv_i915_gfx_write_push(vs_push_ptr, state, &kernels.vs_push);
			if (error == 0)
				error = drv_i915_gfx_write_push(ps_push_ptr, state, &kernels.ps_push);
			if (error == 0 && gs_push_ptr != NULL)
				error = drv_i915_gfx_write_push(gs_push_ptr, state, &kernels.gs_push);
		} else {
			error = drv_i915_gfx_write_state_packed(surface_ptr, space.surf_rel,
								dynamic_ptr, space.dyn_rel,
								vs_push_ptr, ps_push_ptr, gs_push_ptr,
								state, &kernels, target, mocs, work->cursor.graphics_ver);
			if (error == 0) {
				work->cur_surf_base_va = space.surf_base_va;
				work->cur_dyn_base_va = space.dyn_base_va;
				work->cur_surf_rel = space.surf_rel;
				work->cur_dyn_rel = space.dyn_rel;
				work->last_dset_gen = state->dset_gen;
				work->last_dyn_gen = state->dyn_gen;
				work->last_target = target;
				work->last_surf_valid = 1;
				work->last_dyn_valid = 1;
			}
		}
	} else {
		error = drv_i915_gfx_op_begin(session, work, &space);
		if (error != 0)
			return error;

		error = drv_i915_gfx_write_state_gen(space.slot, state, &kernels, target, mocs, work->cursor.graphics_ver);
	}
	if (error == 0) {
		error = i915_draw_build_batch(work,
					      space.batch,
					      &space,
					      state,
					      &kernels,
					      target,
					      depth,
					      mocs,
					      args);
	}

	/* The draw's size in the batch, for the log of the first draw. */
	dwords = work->cursor.count - work->op_start;

	/* Keeps the draw in the batch, or takes it back; outside a submission it runs now. */
	error = drv_i915_gfx_op_end(session, work, error);
	if (error != 0) {
		kern_logf("i915: vk: draw %u failed: error %d\n", work->draws + 1U, error);
		return error;
	}

	/*
	 * A draw whose kernels have storage buffers may write them, and a later
	 * operation that copies uniform data on the CPU must wait for it to run,
	 * as after a rectangle.
	 */
	writes = i915_draw_writes_storage(&kernels);
	if (writes != 0)
		work->transfer_pending = 1;

	/* An indexed draw counts indices, a draw vertices. */
	counted = "vertices";
	if (args->indexed != 0)
		counted = "indices";

	/* Counts the draw; the first one of the session is logged with its layout. */
	work->draws++;
	if (work->draws == 1U && target != NULL) {
		target_va = drv_i915_gfx_memory_va(target->memory, target->offset);
		kern_logf_debug(KERN_LOG_CLASS_I915,
				"i915: vk: first draw: batch %u dwords at 0x%llx, state at 0x%llx, target %ux%u at 0x%llx, "
				"depth %s, %u %s\n",
				dwords,
				(unsigned long long)work->batch->va,
				(unsigned long long)space.slot_va,
				target->width,
				target->height,
				(unsigned long long)target_va,
				depth != NULL ? "yes" : "no",
				args->count,
				counted);
	}

	/* Lets the test build look at what the first three draws left in the target, which needs them run. */
	if (work->draws <= 3U && target != NULL) {
		if (drv_i915_gfx_draw_checkpoint != NULL) {
			error = drv_i915_gfx_flush(session, work);
			if (error != 0)
				return error;

			drv_i915_gfx_draw_checkpoint(target, work->draws);
		}
	}

	/* Succeeded: the draw is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Gives the kernels of an operation that spill their parts of the session's
 * scratch buffer, growing it when it has too little room.
 *
 * A dispatch takes its compute kernel's part with it, as a draw
 * takes its vertex and pixel kernels' parts.  Returns 0 or the error of the
 * buffer's growth.
 */
int
drv_i915_gfx_scratch(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	struct i915_gfx_kernels *kernels)
{
	int error;

	/* Gives the parts as a draw's kernels get theirs. */
	error = i915_draw_scratch(session, work, kernels);
	if (error != 0)
		return error;

	/* Succeeded: every spilling kernel has its part. */
	return 0;
}

/*
 * Reports whether a draw's kernels name a storage buffer, which they may
 * write: 1 when a stage's push data carries a storage buffer's address (a
 * pulled uniform block's address is only read).
 */
static int
i915_draw_writes_storage(
	const struct i915_gfx_kernels *kernels)
{
	uint32_t index;

	/* The vertex stage's blocks. */
	for (index = 0U; index < kernels->vs_push.block_count; index++) {
		if (kernels->vs_push.blocks[index].address != 0U && kernels->vs_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* The geometry stage's blocks. */
	for (index = 0U; index < kernels->gs_push.block_count; index++) {
		if (kernels->gs_push.blocks[index].address != 0U && kernels->gs_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* The pixel stage's blocks. */
	for (index = 0U; index < kernels->ps_push.block_count; index++) {
		if (kernels->ps_push.blocks[index].address != 0U && kernels->ps_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* Succeeded: no storage buffer. */
	return 0;
}

/*
 * Checks that a draw can run its pipeline's geometry kernel: the primitives
 * of the draw's topology must have the vertices the kernel expects of its
 * input primitive.  Returns 0, or ENOTSUP with the reason logged.
 */
static int
i915_draw_geometry_check(
	const struct i915_gfx_pipeline *pipeline,
	const struct i915_gfx_kernels *kernels)
{
	uint32_t topology;
	uint32_t vertices;

	/* The vertices of one of the draw's primitives (0 for a topology the vertex input refuses). */
	topology = drv_i915_gfx_topology(pipeline);
	vertices = drv_i915_gfx_topology_vertices(topology);

	/* A primitive of other vertices than the kernel's input primitive is refused. */
	if (vertices != kernels->gs_vertices_in) {
		kern_logf("i915: vk: draw refused: primitive topology %u gives %u vertices a primitive, the geometry shader takes %u\n",
			  pipeline->topology,
			  vertices,
			  kernels->gs_vertices_in);
		return ENOTSUP;
	}

	/* Succeeded: the draw can run the geometry kernel. */
	return 0;
}

/* Makes one session object bound into the session's address space. */
static int
i915_draw_object_create(
	struct i915_render_session *session,
	uint64_t bytes,
	struct i915_gem_object **result)
{
	struct i915_device *device;
	int error;

	/* Creates the object and binds it, destroying it again when the binding fails. */
	device = session->vk->i915;
	mutex_lock(&device->mutex);

	error = drv_i915_gem_create(&device->gem, bytes, result);
	if (error == 0) {
		error = drv_i915_gem_bind_vm(session->gpu->vm, *result);
		if (error != 0)
			drv_i915_gem_destroy(&device->gem, *result);
	}

	mutex_unlock(&device->mutex);

	/* Reports why the object could not be made, with no object. */
	if (error != 0) {
		*result = NULL;
		return error;
	}

	/* Succeeded: the object is bound and ready. */
	return 0;
}

/* Unbinds and destroys one session object. */
static void
i915_draw_object_destroy(
	struct i915_render_session *session,
	struct i915_gem_object *object)
{
	struct i915_device *device;

	/* Unbinds, then destroys, under the device lock. */
	device = session->vk->i915;
	mutex_lock(&device->mutex);

	drv_i915_gem_unbind_vm(object);
	drv_i915_gem_destroy(&device->gem, object);

	mutex_unlock(&device->mutex);
}

/*
 * Gives a draw's kernels that spill their part of the session's scratch
 * buffer, which the draw makes the general state base.
 *
 * Returns 0 with the buffer and the parts' offsets in `kernels`, or the
 * error that kept the buffer from growing.
 */
static int
i915_draw_scratch(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	struct i915_gfx_kernels *kernels)
{
	int error;
	int roomy;

	/* Kernels that spill nothing need no buffer, and the general state base stays zero. */
	if (kernels->vs_scratch_bytes == 0U &&
	    kernels->gs_scratch_bytes == 0U &&
	    kernels->ps_scratch_bytes == 0U &&
	    kernels->cs_scratch_bytes == 0U)
		return 0;

	/* Notes whether the buffer has room for every kernel's per-thread space. */
	roomy = 0;
	if (work->scratch != NULL &&
	    kernels->vs_scratch_bytes <= work->scratch_per_thread[I915_DRAW_SCRATCH_VERTEX] &&
	    kernels->gs_scratch_bytes <= work->scratch_per_thread[I915_DRAW_SCRATCH_GEOMETRY] &&
	    kernels->ps_scratch_bytes <= work->scratch_per_thread[I915_DRAW_SCRATCH_PIXEL] &&
	    kernels->cs_scratch_bytes <= work->scratch_per_thread[I915_DRAW_SCRATCH_COMPUTE])
		roomy = 1;

	/* Grows the buffer when it has not. */
	if (roomy == 0) {
		error = i915_draw_scratch_grow(session, work, kernels);
		if (error != 0)
			return error;
	}

	/* Points the kernels at the buffer and their parts of it. */
	kernels->scratch_base = work->scratch->va;
	kernels->vs_scratch_offset = work->scratch_offset[I915_DRAW_SCRATCH_VERTEX];
	kernels->gs_scratch_offset = work->scratch_offset[I915_DRAW_SCRATCH_GEOMETRY];
	kernels->ps_scratch_offset = work->scratch_offset[I915_DRAW_SCRATCH_PIXEL];
	kernels->cs_scratch_offset = work->scratch_offset[I915_DRAW_SCRATCH_COMPUTE];

	/* Succeeded: every spilling kernel has its part. */
	return 0;
}

/*
 * Replaces the scratch buffer with one whose parts have room for the
 * kernels' per-thread spaces (and for what the old one had room for) for
 * every thread id of their stages.
 *
 * The vertex stage uses 546 thread ids, the pixel stage 1024 for every
 * slice present, the compute stage 768 and the geometry stage 336
 * (vk-heap.h).  The operations recorded so far may still point
 * at the old buffer, so they run first.  Returns 0, the error of that run,
 * the object's creation error, or ENOTSUP for a buffer larger than the
 * general state.
 */
static int
i915_draw_scratch_grow(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	const struct i915_gfx_kernels *kernels)
{
	struct i915_device *device;
	struct i915_gem_object *object;
	uint32_t vertex_bytes;
	uint32_t pixel_bytes;
	uint32_t compute_bytes;
	uint32_t geometry_bytes;
	uint32_t slice_mask;
	uint32_t slices;
	uint64_t pixel_ids;
	uint64_t pixel_offset;
	uint64_t compute_offset;
	uint64_t geometry_offset;
	uint64_t bytes;
	int error;

	/* The recorded operations run before the old buffer goes. */
	if (work->scratch != NULL) {
		error = drv_i915_gfx_flush(session, work);
		if (error != 0)
			return error;

		/* Then the old buffer goes, and the session holds none until the new one is made. */
		i915_draw_object_destroy(session, work->scratch);
		work->scratch = NULL;
	}

	/* Each part keeps the room it had and takes what the kernel needs. */
	vertex_bytes = work->scratch_per_thread[I915_DRAW_SCRATCH_VERTEX];
	if (kernels->vs_scratch_bytes > vertex_bytes)
		vertex_bytes = kernels->vs_scratch_bytes;
	pixel_bytes = work->scratch_per_thread[I915_DRAW_SCRATCH_PIXEL];
	if (kernels->ps_scratch_bytes > pixel_bytes)
		pixel_bytes = kernels->ps_scratch_bytes;
	compute_bytes = work->scratch_per_thread[I915_DRAW_SCRATCH_COMPUTE];
	if (kernels->cs_scratch_bytes > compute_bytes)
		compute_bytes = kernels->cs_scratch_bytes;
	geometry_bytes = work->scratch_per_thread[I915_DRAW_SCRATCH_GEOMETRY];
	if (kernels->gs_scratch_bytes > geometry_bytes)
		geometry_bytes = kernels->gs_scratch_bytes;

	/* Counts the slices the fuses left: the pixel stage's thread ids grow with them. */
	device = session->vk->i915;
	slices = 0U;
	for (slice_mask = device->gt.info.sseu.slice_mask;
	     slice_mask != 0U;
	     slice_mask &= slice_mask - 1U)
		slices++;
	if (slices == 0U)
		slices = 1U;
	pixel_ids = (uint64_t)I915_GFX_PS_SCRATCH_IDS_PER_SLICE * slices;

	/* Lays the buffer out: the guard page, the vertex, pixel, compute and geometry parts, each page-aligned. */
	pixel_offset = I915_GFX_SCRATCH_GUARD + (uint64_t)vertex_bytes * I915_GFX_VS_SCRATCH_IDS;
	pixel_offset = (pixel_offset + I915_GFX_SCRATCH_ALIGN - 1U) & ~(uint64_t)(I915_GFX_SCRATCH_ALIGN - 1U);
	compute_offset = pixel_offset + (uint64_t)pixel_bytes * pixel_ids;
	compute_offset = (compute_offset + I915_GFX_SCRATCH_ALIGN - 1U) & ~(uint64_t)(I915_GFX_SCRATCH_ALIGN - 1U);
	geometry_offset = compute_offset + (uint64_t)compute_bytes * I915_GFX_CS_SCRATCH_IDS;
	geometry_offset = (geometry_offset + I915_GFX_SCRATCH_ALIGN - 1U) & ~(uint64_t)(I915_GFX_SCRATCH_ALIGN - 1U);
	bytes = geometry_offset + (uint64_t)geometry_bytes * I915_GFX_GS_SCRATCH_IDS;

	/* A buffer beyond the general state's size cannot be addressed. */
	if (bytes > I915_GFX_GENERAL_STATE_BYTES) {
		kern_logf("i915: vk: XXX unimplemented path: a scratch buffer of %llu bytes\n", (unsigned long long)bytes);
		return ENOTSUP;
	}

	/* Makes the buffer. */
	error = i915_draw_object_create(session, bytes, &object);
	if (error != 0) {
		kern_logf("i915: vk: a scratch buffer of %llu bytes cannot be made: error %d\n", (unsigned long long)bytes, error);
		return error;
	}

	/* Keeps the buffer with the session, with the room of each part and where it starts. */
	work->scratch = object;
	work->scratch_per_thread[I915_DRAW_SCRATCH_VERTEX] = vertex_bytes;
	work->scratch_per_thread[I915_DRAW_SCRATCH_PIXEL] = pixel_bytes;
	work->scratch_offset[I915_DRAW_SCRATCH_VERTEX] = I915_GFX_SCRATCH_GUARD;
	work->scratch_offset[I915_DRAW_SCRATCH_PIXEL] = pixel_offset;
	work->scratch_per_thread[I915_DRAW_SCRATCH_COMPUTE] = compute_bytes;
	work->scratch_offset[I915_DRAW_SCRATCH_COMPUTE] = compute_offset;
	work->scratch_per_thread[I915_DRAW_SCRATCH_GEOMETRY] = geometry_bytes;
	work->scratch_offset[I915_DRAW_SCRATCH_GEOMETRY] = geometry_offset;
	kern_logf_debug(KERN_LOG_CLASS_I915,
			"i915: vk: scratch: %llu bytes at 0x%llx: vertex %u bytes a thread for %u ids at +0x%x, pixel %u for %llu ids at +0x%llx, "
			"compute %u for %u ids at +0x%llx, geometry %u for %u ids at +0x%llx\n",
			(unsigned long long)bytes,
			(unsigned long long)object->va,
			vertex_bytes,
			I915_GFX_VS_SCRATCH_IDS,
			I915_GFX_SCRATCH_GUARD,
			pixel_bytes,
			(unsigned long long)pixel_ids,
			(unsigned long long)pixel_offset,
			compute_bytes,
			I915_GFX_CS_SCRATCH_IDS,
			(unsigned long long)compute_offset,
			geometry_bytes,
			I915_GFX_GS_SCRATCH_IDS,
			(unsigned long long)geometry_offset);

	/* Succeeded: the buffer has room for every kernel. */
	return 0;
}

/*
 * Appends the commands of one draw to the batch.
 *
 * The order is the fixture draw's: the context setup at the draw's slot and
 * instruction window, the vertex fetcher (with the index buffer of an
 * indexed draw), the URB and push constants, the state pointers, the
 * vertex and the geometry stage (no tessellation), the rasterizer, the
 * pixel stage, the depth state, and the primitive with its closing flush.
 */
static int
i915_draw_build_batch(
	struct i915_gfx_session *work,
	struct i915_gfx_batch *batch,
	const struct i915_gfx_op_space *space,
	const struct i915_gfx_draw_state *state,
	const struct i915_gfx_kernels *kernels,
	const struct i915_gfx_image *target,
	const struct i915_gfx_image *depth,
	uint32_t mocs,
	const struct i915_gfx_draw_args *args)
{
	struct i915_gfx_primitive primitive;
	uint64_t state_va;
	uint64_t instruction_va;
	uint32_t slots;
	uint32_t entry_size;
	uint32_t level;
	uint32_t width;
	uint32_t height;
	uint32_t samples;
	uint32_t sample_mask;
	uint32_t streamout;
	int first_in_batch;
	int same_pipeline;
	int error;

	first_in_batch = (batch->count == 0U);
	same_pipeline = (!first_in_batch &&
			 work->last_pipeline == state->pipeline &&
			 work->last_window_va == space->window_va &&
			 work->last_ps_has_uav == kernels->ps_has_uav);

	/* Switches to 3D and programs the once-per-context state on the first op, or updates state bases when needed. */
	state_va = space->slot_va;
	instruction_va = work->kernels->va;
	if (first_in_batch) {
		drv_i915_gfx_emit_context_setup(batch, state_va, instruction_va, kernels->scratch_base, mocs);
		if (space->packed != 0) {
			drv_i915_gfx_emit_state_base_address_ex(batch,
								space->surf_base_va,
								space->dyn_base_va,
								instruction_va,
								kernels->scratch_base,
								mocs);
		}
		work->last_surf_base = space->surf_base_va;
		work->last_dyn_base = space->dyn_base_va;
		work->last_inst_base = instruction_va;
		work->last_gen_base = kernels->scratch_base;
	} else if (space->surf_base_va != work->last_surf_base ||
		   space->dyn_base_va != work->last_dyn_base ||
		   instruction_va != work->last_inst_base ||
		   kernels->scratch_base != work->last_gen_base) {
		/* The draws before it finish with the old bases, and the caches drop what they read through them. */
		drv_i915_batch_pipe_control(batch,
					    I915_CMD_PIPE_CONTROL_CS_STALL |
					    I915_CMD_PIPE_CONTROL_RENDER_TARGET_CACHE_FLUSH);
		drv_i915_gfx_emit_state_base_address_ex(batch,
							space->surf_base_va,
							space->dyn_base_va,
							instruction_va,
							kernels->scratch_base,
							mocs);
		drv_i915_batch_pipe_control(batch,
					    I915_CMD_PIPE_CONTROL_CS_STALL |
					    I915_CMD_PIPE_CONTROL_STATE_CACHE_INVALIDATE |
					    I915_CMD_PIPE_CONTROL_CONST_CACHE_INVALIDATE |
					    I915_CMD_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
					    I915_CMD_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE);
		work->last_surf_base = space->surf_base_va;
		work->last_dyn_base = space->dyn_base_va;
		work->last_inst_base = instruction_va;
		work->last_gen_base = kernels->scratch_base;
	}

	/* Programs the vertex buffers and elements only when VB bindings, pipeline, or indexed mode change. */
	if (first_in_batch ||
	    !work->last_vb_valid ||
	    work->last_vb_gen != state->vb_gen ||
	    !same_pipeline ||
	    work->last_indexed != args->indexed) {
		error = drv_i915_gfx_emit_vertex_input(batch, state, kernels, mocs);
		if (error != 0)
			return error;
		work->last_vb_gen = state->vb_gen;
		work->last_indexed = args->indexed;
		work->last_vb_valid = 1;
	}

	/* Programs the index buffer only when IB binding changes. */
	if (args->indexed != 0 &&
	    (first_in_batch || !work->last_ib_valid || work->last_ib_gen != state->ib_gen)) {
		error = drv_i915_gfx_emit_index_buffer(batch, state, mocs);
		if (error != 0)
			return error;
		work->last_ib_gen = state->ib_gen;
		work->last_ib_valid = 1;
	}

	/*
	 * Sizes a VUE entry, in 64-byte units of four 16-byte slots: the
	 * vertex fetcher writes the attributes into the entry the vertex
	 * shader then overwrites with the header, the position and the
	 * varyings, so it holds the larger of the two.  With a geometry kernel
	 * the varyings are the vertex kernel's own, not the geometry kernel's
	 * the setup reads.
	 *
	 * Procedure referenced: Mesa 25.0.7
	 * src/intel/compiler/brw_compile_vs.cpp (urb_entry_size).
	 */
	slots = 2U + kernels->varyings;
	if (kernels->gs_code != NULL)
		slots = 2U + kernels->vs_varyings;
	if (kernels->vs_input_count > slots)
		slots = kernels->vs_input_count;
	entry_size = (slots + 3U) / 4U;

	/* Allocates the push constants and the URB only when entry sizes change. */
	if (first_in_batch ||
	    entry_size != work->last_urb_entry_size ||
	    kernels->gs_urb_entry_size != work->last_gs_urb_entry_size) {
		error = drv_i915_gfx_emit_urb(batch, entry_size, kernels->gs_urb_entry_size);
		if (error != 0) {
			kern_logf("i915: vk: draw refused: the geometry stage's URB entries (%u x 64 bytes) leave room for fewer than two\n",
				  kernels->gs_urb_entry_size);
			return error;
		}
		work->last_urb_entry_size = entry_size;
		work->last_gs_urb_entry_size = kernels->gs_urb_entry_size;
	}

	/* Points the vertex, the geometry and the pixel stage at their push data. */
	drv_i915_gfx_emit_constants(batch,
				    space->vs_push_va,
				    kernels->vs_push_regs,
				    space->gs_push_va,
				    kernels->gs_push_regs,
				    space->ps_push_va,
				    kernels->ps_push_regs,
				    mocs);

	/* Points the pipeline at the colour calc, blend, viewport and scissor state when dynamic heap changed. */
	if (space->surf_dyn_cached == 0) {
		drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_CC_STATE_POINTERS, (space->dyn_rel + I915_GFX_DYN_COLOR_CALC) | 1U);
		drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_BLEND_STATE_POINTERS, (space->dyn_rel + I915_GFX_DYN_BLEND) | 1U);
		drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_VIEWPORT_STATE_POINTERS_CC, space->dyn_rel + I915_GFX_DYN_CC_VIEWPORT);
		drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP, space->dyn_rel + I915_GFX_DYN_SF_CLIP_VIEWPORT);
		drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_SCISSOR_STATE_POINTERS, space->dyn_rel + I915_GFX_DYN_SCISSOR);

		/* Points it at the coarse pixel state, which only Gen12 has. */
		if (batch->graphics_ver >= 12U)
			drv_i915_batch_pointer(batch, GEN12_CMD_3DSTATE_CPS_POINTERS, space->dyn_rel + I915_GFX_DYN_CPS);
	}

	/*
	 * Disables the binding table pool and tessellation once per batch, and
	 * programs pipeline-invariant stage state only when the pipeline changes.
	 */
	if (first_in_batch) {
		drv_i915_batch_emit(batch, GEN12_CMD_HEADER(GEN12_CMD_3DSTATE_BINDING_TABLE_POOL_ALLOC, GEN12_3DSTATE_BINDING_TABLE_POOL_ALLOC_DWORDS));
		drv_i915_batch_emit(batch, mocs);
		drv_i915_batch_emit(batch, 0U);
		drv_i915_batch_emit(batch, 0U);
		drv_i915_batch_zero(batch, GEN12_CMD_3DSTATE_HS, GEN12_3DSTATE_HS_DWORDS);
		drv_i915_batch_zero(batch, GEN12_CMD_3DSTATE_TE, GEN12_3DSTATE_TE_DWORDS);
		drv_i915_batch_zero(batch, GEN12_CMD_3DSTATE_DS, GEN12_3DSTATE_DS_DWORDS);
		if (batch->graphics_ver >= 12U)
			drv_i915_batch_zero(batch, GEN12_CMD_3DSTATE_PRIMITIVE_REPLICATION, GEN12_3DSTATE_PRIMITIVE_REPLICATION_DWORDS);
	}

	if (!same_pipeline) {
		samples = state->pipeline->samples;
		sample_mask = state->pipeline->sample_mask;
		if (samples == 0U) {
			samples = 1U;
			sample_mask = 1U;
		}

		drv_i915_batch_emit(batch, GEN12_CMD_HEADER(GEN12_CMD_3DSTATE_MULTISAMPLE, GEN12_3DSTATE_MULTISAMPLE_DWORDS));
		drv_i915_batch_emit(batch, drv_i915_gfx_samples_log2(samples) << GEN12_MULTISAMPLE_COUNT_SHIFT);
		drv_i915_batch_emit(batch, GEN12_CMD_HEADER(GEN12_CMD_3DSTATE_SAMPLE_MASK, GEN12_3DSTATE_SAMPLE_MASK_DWORDS));
		drv_i915_batch_emit(batch, sample_mask & ((1U << samples) - 1U));

		drv_i915_gfx_emit_vertex_shader(batch, kernels);

		streamout = 0U;
		if (state->pipeline->rasterizer_discard != 0U)
			streamout = GEN12_STREAMOUT_RENDERING_DISABLE;
		drv_i915_batch_emit(batch, GEN12_CMD_HEADER(GEN12_CMD_3DSTATE_STREAMOUT, GEN12_3DSTATE_STREAMOUT_DWORDS));
		drv_i915_batch_emit(batch, streamout);
		drv_i915_batch_emit(batch, 0U);
		drv_i915_batch_emit(batch, 0U);
		drv_i915_batch_emit(batch, 0U);

		drv_i915_gfx_emit_geometry_shader(batch, kernels);
		drv_i915_gfx_emit_raster(batch, state, kernels);
		drv_i915_gfx_emit_pixel_shader(batch, kernels);
		drv_i915_gfx_emit_ps_blend(batch, state->pipeline);

		work->last_pipeline = state->pipeline;
		work->last_window_va = space->window_va;
		work->last_ps_has_uav = kernels->ps_has_uav;
	} else if (state->pipeline->dynamic_depth_bias != 0) {
		drv_i915_gfx_emit_raster(batch, state, kernels);
	}

	/* Programs the depth test and buffer only when depth/pipeline/framebuffer changes. */
	if (first_in_batch ||
	    !same_pipeline ||
	    depth != work->last_depth ||
	    state->framebuffer != work->last_framebuffer ||
	    state->pipeline->stencil_test != 0U) {
		error = drv_i915_gfx_emit_depth(batch, state, depth, space->scratch_va, mocs);
		if (error != 0)
			return error;
		work->last_depth = depth;
		work->last_framebuffer = state->framebuffer;
	}

	/*
	 * Describes the primitives of the pipeline's topology (the vertex input
	 * refused any other): an indexed draw reads its vertices at random from
	 * the first index on, each index moved by the vertex offset.
	 */
	kern_memset(&primitive, 0, sizeof(primitive));
	primitive.topology = drv_i915_gfx_topology(state->pipeline);
	primitive.random_access = args->indexed;
	primitive.vertex_count = args->count;
	primitive.start_vertex = args->first;
	primitive.instance_count = args->instance_count;
	primitive.start_instance = args->first_instance;
	primitive.base_vertex = args->vertex_offset;
	primitive.indirect_va = args->indirect_va;

	/*
	 * Draws the triangle list over the level of the target its view
	 * writes (over the framebuffer's extent for a pass without
	 * attachments) and flushes what it wrote.
	 */
	if (target != NULL) {
		level = drv_i915_gfx_draw_extent_view(state)->base_level;
		width = target->width >> level;
		height = target->height >> level;
	} else {
		width = state->framebuffer->width;
		height = state->framebuffer->height;
	}
	if (width == 0U)
		width = 1U;
	if (height == 0U)
		height = 1U;
	drv_i915_gfx_emit_draw_pipelined_rel(batch, width, height, &primitive,
					    space->surf_rel, space->dyn_rel,
					    !space->packed,
					    first_in_batch || width != work->last_width || height != work->last_height,
					    space->surf_dyn_cached == 0);
	work->last_width = width;
	work->last_height = height;

	/* Succeeded: the draw's commands are in the batch. */
	return 0;
}

/*
 * Finds the view whose level a draw covers: the first colour slot that has
 * a view, or the depth attachment's view for a pass that draws no colour;
 * NULL when the framebuffer has neither.
 */
const struct i915_gfx_view *
drv_i915_gfx_draw_extent_view(
	const struct i915_gfx_draw_state *state)
{
	uint32_t attachment;
	uint32_t slot;

	/* The first colour slot with a view. */
	for (slot = 0U; slot < I915_GFX_MAX_COLOR_ATTACHMENTS; slot++) {
		attachment = drv_i915_gfx_pass_color(state->pass, slot);
		if (attachment < state->framebuffer->view_count && state->framebuffer->views[attachment] != NULL)
			return state->framebuffer->views[attachment];
	}

	/* Else the depth attachment. */
	attachment = state->pass->depth_attachment;
	if (attachment < state->framebuffer->view_count)
		return state->framebuffer->views[attachment];

	/* Succeeded: the pass has no attachment to draw. */
	return NULL;
}

/* Makes a GPU object of `bytes` bound into the session's address space (a query pool's counters). */
int
drv_i915_gfx_object_create(
	struct i915_render_session *session,
	uint64_t bytes,
	struct i915_gem_object **result)
{
	int error;

	/* As the session's own objects are made. */
	error = i915_draw_object_create(session, bytes, result);
	return error;
}

/* Unbinds and destroys an object drv_i915_gfx_object_create() made. */
void
drv_i915_gfx_object_destroy(
	struct i915_render_session *session,
	struct i915_gem_object *object)
{
	/* As the session's own objects are destroyed. */
	i915_draw_object_destroy(session, object);
}

/*
 * Counts one ended submission in the session's frame timing and logs the
 * window once five seconds have passed: per submission, the
 * runs and operations, the time inside the submission and in its runs
 * (the rest of it is the executor recording the operations on the CPU),
 * and the time between submissions (the application's own work and
 * waits).  Only a session that submits at least ten times a second is
 * logged.
 */
static void
i915_gfx_frame_stat(
	struct i915_render_session *session,
	struct i915_gfx_session *work)
{
	uint64_t now;
	uint64_t window;
	uint64_t per;

	/* The submission's time, from its start to now. */
	now = drv_i915_perf_now();
	if (work->stat_start == 0U)
		work->stat_start = work->submit_start;
	work->stat_submits++;
	work->stat_submit_ns += now - work->submit_start;
	if (work->stat_ops_now > work->stat_ops_max)
		work->stat_ops_max = work->stat_ops_now;
	work->stat_ops_now = 0U;

	/* A window shorter than five seconds is not logged yet. */
	window = now - work->stat_start;
	if (window < 5000000000ULL)
		return;

	/* The busy sessions' line: per submission, in microseconds. */
	if (work->stat_submits >= 50U) {
		per = work->stat_submits;
		kern_logf_debug(KERN_LOG_CLASS_I915,
				"i915: vk: session %u: frames %u in %u ms: per submit %u runs (%u full) %u ops (most %u), in submit %u us (runs %u, record %u), between %u us\n",
				session->gpu->identifier,
				work->stat_submits,
				(unsigned)(window / 1000000U),
				(unsigned)((work->stat_runs + per / 2U) / per),
				work->stat_full,
				(unsigned)(work->stat_ops / per),
				work->stat_ops_max,
				(unsigned)(work->stat_submit_ns / per / 1000U),
				(unsigned)(work->stat_run_ns / per / 1000U),
				(unsigned)((work->stat_submit_ns - work->stat_run_ns) / per / 1000U),
				(unsigned)((window - work->stat_submit_ns) / per / 1000U));
	}

	/* A new window starts. */
	work->stat_start = now;
	work->stat_submits = 0U;
	work->stat_runs = 0U;
	work->stat_ops = 0U;
	work->stat_full = 0U;
	work->stat_ops_max = 0U;
	work->stat_submit_ns = 0U;
	work->stat_run_ns = 0U;
}

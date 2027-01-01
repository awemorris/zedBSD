/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Contexts and their jobs, submitted through a GT's GuC.
 *
 * A context is one object: its image (the per-process status page and the
 * engine state) and then its ring.  It takes a GuC ID when it is made and
 * is registered with the GuC at its first job; the job's commands are
 * written into the ring, the ring's new tail into the image, and the GuC
 * is told to schedule the context (the first time by turning its
 * scheduling on).  Each job ends by writing its seqno into the status page
 * and raising the engine's user interrupt, which retires every job whose
 * seqno was written and finishes its completion.
 *
 * Every message that moves a context is posted: the GuC answers the
 * scheduling changes and the deregistration with events, which the GT's
 * receiver thread hands to this file.  The receiver and the interrupt
 * only change states and slots under the state lock and wake the state
 * queue; a sender that needs an answer waits there, without holding the
 * submission lock, so the receiver never waits for a sender.  The states
 * follow context-state.h's table.
 */

#include "xe.h"
#include "regs.h"
#include <drivers/gpu/gpu.h>
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>

/*
 * How long a sender waits for the GuC to answer a scheduling change or a
 * deregistration before it gives the context up as lost.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (enable_scheduling(), disable_scheduling_deregister(): HZ * 5).
 */
#define XE_CONTEXT_ANSWER_MS		5000U

/* How long a wait for a stopping context sleeps before it looks again, in milliseconds. */
#define XE_CONTEXT_POLL_MS		10U

static int xe_context_move(struct xe_context *context, enum xe_context_event event);
static int xe_context_register(struct xe_context *context);
static int xe_context_schedule(struct xe_context *context);
static int xe_context_wait_state(struct xe_context *context, enum xe_context_state wanted, enum xe_context_state passing);
static unsigned xe_context_retire_locked(struct xe_context *context, struct drv_gpu_completion **finished, int *errors, unsigned capacity, int failure);
static void xe_context_finish(struct drv_gpu_completion **finished, const int *errors, unsigned count);
static struct xe_context *xe_context_lookup_locked(struct xe_gt *gt, uint32_t id);
static void xe_context_scheduling_done(struct xe_gt *gt, const uint32_t *payload, unsigned words);
static void xe_context_deregister_done(struct xe_gt *gt, const uint32_t *payload, unsigned words);
static void xe_context_reset(struct xe_gt *gt, const uint32_t *payload, unsigned words);
static void xe_context_memory_error(struct xe_gt *gt, const uint32_t *payload, unsigned words);
static void xe_context_report_fault(struct xe_gt *gt, struct xe_engine *engine, uint32_t id, uint32_t type);
static void xe_context_unlink_locked(struct xe_context *context);
static void xe_context_wait_awake_locked(struct xe_context *context);
static void xe_submission_prove(struct xe_gt *gt);

/*
 * Prepares a GT's submission state.
 */
void
drv_xe_submission_init(
	struct xe_gt *gt)
{
	struct xe_submission *submission;

	submission = &gt->submission;

	/* A submission prepared by an earlier start is kept. */
	if (submission->initialized != 0U)
		return;

	/* The locks, the queue waiters sleep on, and no ID taken. */
	(void)mutex_init(&submission->lock, LOCK_RANK_DEVICE, "xe submit");
	spin_init(&submission->state_lock, LOCK_RANK_DEVICE, "xe submit state");
	waitq_init(&submission->state_queue, "xe submit state");
	kern_memset(submission->id_bitmap, 0, sizeof(submission->id_bitmap));
	submission->id_hint = 0U;

	/* TLB invalidations count from 1. */
	submission->tlb_next = 1U;
	submission->tlb_done = 0U;

	/* Nothing of a GT that was never started holds a translation. */
	submission->stopped = 1U;

	submission->initialized = 1U;
}

/*
 * Turns a GT's submission on: the render and compute engines of a GT with
 * compute engines yield to each other, when the GuC's interface knows the
 * policy.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_submit_enable(), guc_init_global_schedule_policy()).
 */
int
drv_xe_submission_enable(
	struct xe_gt *gt)
{
	const struct xe_guc_image_info *info;
	uint32_t interface;
	uint32_t payload[3];
	uint32_t data;
	uint64_t compute;
	int error;

	info = &gt->device->guc_image.info;
	interface = ((uint32_t)info->interface_major << 16) | ((uint32_t)info->interface_minor << 8) | info->interface_patch;
	compute = (((uint64_t)XE_ENGINE_BIT(XE_ENGINE_COMPUTE_COUNT) - 1U) << XE_ENGINE_COMPUTE0) & gt->engine_mask;

	/* A GT with compute engines asks for the yield, when the interface has it. */
	if (compute != 0U && interface >= XE_GUC_YIELD_INTERFACE) {
		payload[0] = (XE_GUC_POLICY_YIELD << XE_KLV_KEY_SHIFT) | 2U;
		payload[1] = XE_GUC_YIELD_PERIOD_MS;
		payload[2] = XE_GUC_YIELD_PERCENT;
		error = drv_xe_ct_request(gt, XE_GUC_ACTION_GLOBAL_POLICIES, payload, 3U, &data);
		if (error != 0) {
			kern_logf("xe: %s GT: the GuC's scheduling policies were not set: %d\n", gt->name, error);
			return error;
		}
	}

	/* From here on the GuC also does the GGTT invalidations. */
	gt->submission.enabled = 1U;

	/* Succeeded: the GT takes work. */
	return 0;
}

/*
 * Records that a GT's GuC is about to run.
 */
void
drv_xe_submission_starting(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &gt->submission;

	/* From here on the GT may hold translations, and a silent GuC before is forgotten. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	submission->stopped = 0U;
	submission->tlb_silent = 0U;

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/*
 * Makes a context on an engine.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_lrc_init(): the image from the golden one with a clean status page,
 * or a new one before the golden one exists) and
 * drivers/gpu/drm/xe/xe_guc_submit.c (alloc_guc_id()).
 */
int
drv_xe_context_create(
	struct xe_engine *engine,
	uint64_t root,
	uint32_t address_space,
	struct xe_context **result)
{
	const struct xe_context_layout *layout;
	struct xe_submission *submission;
	struct xe_context *context;
	struct xe_gt *gt;
	uint32_t image_bytes;
	unsigned hw_class;
	unsigned long enabled;
	int error;

	gt = engine->gt;
	submission = &gt->submission;
	layout = gt->device->gts[XE_GT_PRIMARY].graphics->contexts;
	hw_class = engine->info->hw_class;
	image_bytes = layout->image_bytes[hw_class];

	/* The context's bookkeeping, zeroed: unregistered, no job. */
	context = kern_calloc(1U, sizeof(*context));
	if (context == NULL)
		return ENOMEM;

	context->engine = engine;
	context->state = XE_CONTEXT_UNREGISTERED;
	context->next_seqno = 1U;

	/* The image and the ring, in one object the GuC and the engine reach through the GGTT. */
	error = drv_xe_object_create(gt->device, (uint64_t)image_bytes + XE_CONTEXT_RING_BYTES, &context->object);
	if (error != 0) {
		kern_free(context);
		return error;
	}

	error = drv_xe_object_bind(gt->device, &context->object, gt->device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0) {
		drv_xe_object_destroy(gt->device, &context->object);
		kern_free(context);
		return error;
	}

	context->image = context->object.buffer.address;
	context->ring = context->image + image_bytes / 4U;

	/* The class's golden image with a clean status page, or a new image before the golden one exists. */
	if (submission->golden[hw_class] != NULL) {
		kern_memcpy(context->image + XE_LRC_STATUS_BYTES / 4U,
			    submission->golden[hw_class] + XE_LRC_STATUS_BYTES / 4U,
			    image_bytes - XE_LRC_STATUS_BYTES);
	} else {
		error = drv_xe_lrc_build_default(layout, hw_class, engine->info->mmio_base, context->image, image_bytes / 4U);
		if (error != 0) {
			drv_xe_object_destroy(gt->device, &context->object);
			kern_free(context);
			return error;
		}
	}

	/* The ring, empty, and the page tables the context runs in. */
	drv_xe_lrc_set_ring(layout,
			    context->image,
			    (uint32_t)context->object.ggtt_address + image_bytes,
			    XE_CONTEXT_RING_BYTES,
			    0U,
			    0U);
	if (root != 0U) {
		drv_xe_lrc_set_page_tables(layout, context->image, root, address_space);
		context->page_tables = 1U;
	}

	/* Takes an ID and links the context where the GuC's events and the engine's interrupt find it. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = drv_xe_context_id_take(submission->id_bitmap, XE_CONTEXT_IDS, &submission->id_hint, &context->id);
	if (error == 0) {
		submission->contexts[context->id] = context;
		context->next = engine->contexts;
		engine->contexts = context;
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Every ID of the GT is taken. */
	if (error != 0) {
		drv_xe_object_destroy(gt->device, &context->object);
		kern_free(context);
		return error;
	}

	*result = context;

	/* Succeeded: the context is ready for its first job. */
	return 0;
}

/*
 * Takes a context down.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (disable_scheduling_deregister(), handle_sched_done(),
 * deregister_exec_queue(), handle_deregister_done(), release_guc_id()).
 */
int
drv_xe_context_destroy(
	struct xe_context *context)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_gt *gt;
	uint32_t message[2];
	enum xe_context_state state;
	unsigned count;
	const char *name;
	unsigned long enabled;
	unsigned id;
	int error;

	gt = context->engine->gt;
	submission = &gt->submission;

	/* An enable still awaiting its answer must be answered before the disable. */
	(void)xe_context_wait_state(context, XE_CONTEXT_ENABLED, XE_CONTEXT_ENABLING);

	/* Turns scheduling off and waits for the answer. */
	mutex_lock(&submission->lock);

	error = xe_context_move(context, XE_CONTEXT_SEND_DISABLE);
	if (error == 0) {
		message[0] = context->id;
		message[1] = XE_GUC_SCHEDULING_OFF;
		error = drv_xe_ct_post(gt, XE_GUC_ACTION_SCHEDULING, message, 2U);
		if (error != 0)
			(void)xe_context_move(context, XE_CONTEXT_TIMEOUT);
	}

	mutex_unlock(&submission->lock);

	(void)xe_context_wait_state(context, XE_CONTEXT_REGISTERED, XE_CONTEXT_DISABLING);

	/* Deregisters the context and waits for the answer. */
	mutex_lock(&submission->lock);

	error = xe_context_move(context, XE_CONTEXT_SEND_DEREGISTER);
	if (error == 0) {
		message[0] = context->id;
		error = drv_xe_ct_post(gt, XE_GUC_ACTION_DEREGISTER, message, 1U);
		if (error != 0)
			(void)xe_context_move(context, XE_CONTEXT_TIMEOUT);
	}

	mutex_unlock(&submission->lock);

	(void)xe_context_wait_state(context, XE_CONTEXT_UNREGISTERED, XE_CONTEXT_DEREGISTERING);

	/* A context the GuC still holds keeps its ID and memory; the next GT reset forgets it. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	state = context->state;
	id = context->id;
	name = context->engine->info->name;
	count = 0U;
	if (state == XE_CONTEXT_UNREGISTERED) {
		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, ECANCELED);
		xe_context_unlink_locked(context);
		(void)drv_xe_context_id_give(submission->id_bitmap, XE_CONTEXT_IDS, context->id);
		submission->contexts[context->id] = NULL;
	} else {
		/* The GT's next reset forgets the context and gives what it keeps back: not to be read after the lock. */
		context->abandoned = 1U;
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	if (state != XE_CONTEXT_UNREGISTERED) {
		kern_logf("xe: %s GT: context %u on %s was not taken down by the GuC (state %u); its memory is kept\n",
		    gt->name,
		    id,
		    name,
		    (unsigned)state);
		drv_xe_gt_reset_request(gt, "a context the GuC did not take down");
		return EBUSY;
	}

	/* Finishes what never ran, then gives the memory back. */
	xe_context_finish(finished, errors, count);
	drv_xe_object_destroy(gt->device, &context->object);
	kern_free(context);

	/* Succeeded: nothing of the context is left. */
	return 0;
}

/*
 * Reserves a job slot of a context.
 */
int
drv_xe_context_reserve(
	struct xe_context *context,
	unsigned *slot)
{
	struct xe_submission *submission;
	unsigned index;
	unsigned long enabled;
	int error;

	submission = &context->engine->gt->submission;

	/* Takes the first free slot of a context that has not failed, once the GT is not asleep. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	xe_context_wait_awake_locked(context);

	error = context->error;
	if (error == 0) {
		error = EAGAIN;
		for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
			if (context->slots[index].state == XE_JOB_FREE) {
				context->slots[index].state = XE_JOB_RESERVED;
				*slot = index;
				error = 0;
				break;
			}
		}
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Every slot is taken, or the context failed. */
	if (error != 0)
		return error;

	/* Succeeded: the slot is the caller's until it submits or gives it back. */
	return 0;
}

/*
 * Gives a reserved slot back unused.
 */
void
drv_xe_context_unreserve(
	struct xe_context *context,
	unsigned slot)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &context->engine->gt->submission;

	/* Only a reserved slot goes back; a running one finishes by its seqno. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	if (slot < XE_CONTEXT_JOBS && context->slots[slot].state == XE_JOB_RESERVED)
		context->slots[slot].state = XE_JOB_FREE;

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/*
 * Reports how many job slots of a context are free.
 */
unsigned
drv_xe_context_capacity(
	struct xe_context *context)
{
	struct xe_submission *submission;
	unsigned count;
	unsigned index;
	unsigned long enabled;

	submission = &context->engine->gt->submission;

	/* Counts the free slots; a failed context has none. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	count = 0U;
	for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
		if (context->error == 0 && context->slots[index].state == XE_JOB_FREE)
			count++;
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The count. */
	return count;
}

/*
 * Writes a job into a reserved slot and has the GuC schedule it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (guc_exec_queue_run_job(), submit_exec_queue()) and
 * drivers/gpu/drm/xe/xe_lrc.c (xe_lrc_write_ring(), xe_lrc_ring_space()).
 */
int
drv_xe_context_submit(
	struct xe_context *context,
	unsigned slot,
	const uint32_t *inline_words,
	unsigned inline_count,
	uint64_t batch_address,
	struct drv_gpu_completion *completion,
	uint32_t *seqno)
{
	const struct xe_graphics_ip *graphics;
	struct xe_submission *submission;
	struct xe_ring_job job;
	struct xe_gt *gt;
	uint32_t free_bytes;
	unsigned count;
	unsigned long enabled;
	int error;

	gt = context->engine->gt;
	submission = &gt->submission;

	/* The slot must be one the caller reserved, and the inline commands must fit the buffer. */
	if (slot >= XE_CONTEXT_JOBS || inline_count > XE_SUBMIT_WORDS_MAX)
		return EINVAL;

	/*
	 * The job keeps the device awake until it is retired (the put in the
	 * retirement) or refused (the puts below).  The caller's own entry
	 * into the driver holds the device awake already, so this takes no
	 * lock of the driver and does not sleep.
	 */
	error = drv_xe_rpm_get(&gt->device->rpm);
	if (error != 0)
		return error;

	for (;;) {
		/*
		 * Waits out a sleep without the submission lock, which the sleep's
		 * own steps may need while it lasts.
		 */
		enabled = spin_lock_irqsave(&submission->state_lock);

		xe_context_wait_awake_locked(context);

		spin_unlock_irqrestore(&submission->state_lock, enabled);

		mutex_lock(&submission->lock);

		/* Builds the job's commands: the work, then the seqno into the status page. */
		kern_memset(&job, 0, sizeof(job));
		job.hw_class = context->engine->info->hw_class;
		job.inline_words = inline_words;
		job.inline_count = inline_count;
		job.batch_address = batch_address;
		job.batch_in_page_tables = context->page_tables;
		job.seqno_address = (uint32_t)context->object.ggtt_address + XE_LRC_SEQNO_OFFSET;
		job.seqno = context->next_seqno;

		/* The closing flush's untyped cache and the depth-only flush before it, as the primary GT's IP asks. */
		graphics = gt->device->gts[XE_GT_PRIMARY].graphics;
		if (graphics->no_untyped_flush == 0U)
			job.untyped_flush = 1U;
		job.depth_flush_first = graphics->render_flush_depth_first;

		count = drv_xe_ring_job(&job, submission->words, XE_SUBMIT_WORDS_MAX + XE_RING_JOB_WORDS_MAX);

		/*
		 * The slot is marked running in the same hold of the state lock that
		 * looks at the sleep: a sleep that began while the job was built
		 * either finds the job running and waits for it, or sends the
		 * submit back to wait.
		 */
		enabled = spin_lock_irqsave(&submission->state_lock);

		if (submission->asleep == 0U || context->error != 0)
			break;

		spin_unlock_irqrestore(&submission->state_lock, enabled);
		mutex_unlock(&submission->lock);
	}

	/* The ring must hold the job ahead of the oldest unfinished one, keeping a word pair free. */
	error = context->error;
	if (error == 0 && context->slots[slot].state != XE_JOB_RESERVED)
		error = EINVAL;
	if (error == 0 && count == 0U)
		error = EINVAL;

	free_bytes = (context->ring_head - context->ring_tail - 8U) & (XE_CONTEXT_RING_BYTES - 1U);
	if (error == 0 && count * 4U > free_bytes)
		error = ENOSPC;

	/* The slot now waits for the job's seqno; the ring's head reaches its end once it is done. */
	if (error == 0) {
		context->slots[slot].state = XE_JOB_RUNNING;
		context->slots[slot].seqno = job.seqno;
		context->slots[slot].ring_end = (context->ring_tail + count * 4U) & (XE_CONTEXT_RING_BYTES - 1U);
		context->slots[slot].completion = completion;
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	if (error != 0) {
		mutex_unlock(&submission->lock);
		drv_xe_rpm_put(&gt->device->rpm);
		return error;
	}

	/* Writes the commands, then the new tail once they are in memory. */
	context->ring_tail = drv_xe_ring_copy(context->ring, XE_CONTEXT_RING_BYTES, context->ring_tail, submission->words, count);
	kern_io_write_barrier();
	drv_xe_lrc_set_tail(context->image, context->ring_tail);
	kern_io_write_barrier();

	*seqno = job.seqno;
	context->next_seqno++;

	/* Registers a new context, then turns its scheduling on or schedules the new work. */
	error = xe_context_register(context);
	if (error == 0)
		error = xe_context_schedule(context);

	/*
	 * A context the GuC was not told about fails: the job's slot goes
	 * back without its completion, which the caller still owns, and the
	 * context takes no more work.
	 */
	if (error != 0) {
		enabled = spin_lock_irqsave(&submission->state_lock);

		if (context->error == 0)
			context->error = EIO;

		/* The slot is still the job's unless a retirement took it and gave the user back. */
		if (context->slots[slot].state == XE_JOB_RUNNING) {
			/* The ring's tail holds the job, which the engine may still reach. */
			context->unproven = 1U;
			context->slots[slot].state = XE_JOB_FREE;
			context->slots[slot].completion = NULL;
			drv_xe_rpm_put(&gt->device->rpm);
		}

		spin_unlock_irqrestore(&submission->state_lock, enabled);
	}

	mutex_unlock(&submission->lock);

	/* Reports the job the GuC was not told of. */
	if (error != 0) {
		kern_logf("xe: %s GT: context %u on %s: the GuC was not told of a job: %d\n",
		    gt->name,
		    context->id,
		    context->engine->info->name,
		    error);
		return error;
	}

	/* Succeeded: the GuC schedules the job. */
	return 0;
}

/*
 * Waits for a context's job to finish.
 */
int
drv_xe_context_wait(
	struct xe_context *context,
	uint32_t seqno,
	unsigned timeout_ms)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	volatile uint32_t *written;
	uint64_t observed;
	uint64_t deadline;
	unsigned count;
	unsigned long enabled;
	int error;

	submission = &context->engine->gt->submission;
	written = context->image + XE_LRC_SEQNO_OFFSET / 4U;
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);

	/* Retires what finished and sleeps until the interrupt, a failure or the deadline. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = ETIMEDOUT;
	for (;;) {
		/* Retires every job whose seqno was written, whether or not its interrupt came. */
		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, 0);
		if (count != 0U) {
			spin_unlock_irqrestore(&submission->state_lock, enabled);
			xe_context_finish(finished, errors, count);
			enabled = spin_lock_irqsave(&submission->state_lock);
		}

		/* The job's seqno was written. */
		if (drv_xe_seqno_passed(*written, seqno) != 0) {
			error = 0;
			break;
		}

		/* A failed context's jobs never finish. */
		if (context->error != 0) {
			error = context->error;
			break;
		}

		/* The deadline passed. */
		if (clock_ticks() >= deadline)
			break;

		/* Sleeps, looking again at least every tick of the deadline. */
		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The job did not finish. */
	if (error != 0)
		return error;

	/* Succeeded: the job is done. */
	return 0;
}

/*
 * Waits up to timeout_ms until no job of a context runs.  Jobs end by
 * their seqno, or with an error when the context fails or stops.
 */
int
drv_xe_context_drain(
	struct xe_context *context,
	unsigned timeout_ms)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	uint64_t observed;
	uint64_t deadline;
	unsigned count;
	unsigned running;
	unsigned index;
	unsigned long enabled;
	int error;

	submission = &context->engine->gt->submission;
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);

	/* Retires what finished and sleeps until the interrupt, a failure or the deadline. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = ETIMEDOUT;
	for (;;) {
		/* Retires every job whose seqno was written. */
		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, 0);
		if (count != 0U) {
			spin_unlock_irqrestore(&submission->state_lock, enabled);
			xe_context_finish(finished, errors, count);
			enabled = spin_lock_irqsave(&submission->state_lock);
		}

		/* No job runs any more. */
		running = 0U;
		for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
			if (context->slots[index].state == XE_JOB_RUNNING)
				running++;
		}
		if (running == 0U) {
			error = 0;
			break;
		}

		/* The deadline passed. */
		if (clock_ticks() >= deadline)
			break;

		/* Sleeps, looking again at least every tick of the deadline. */
		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Jobs still run. */
	if (error != 0)
		return error;

	/* Succeeded: every job of the context finished. */
	return 0;
}

/*
 * Retires the finished jobs of every context of an engine.
 */
void
drv_xe_engine_interrupt(
	struct xe_engine *engine)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_context *context;
	unsigned count;
	unsigned long enabled;

	submission = &engine->gt->submission;

	/*
	 * Retires the engine's contexts while the collected completions fit;
	 * the rest are retired by the next interrupt or a waiter.  The list
	 * is walked under the lock, so no context leaves it meanwhile.
	 */
	enabled = spin_lock_irqsave(&submission->state_lock);

	engine->interrupts++;
	count = 0U;
	for (context = engine->contexts; context != NULL; context = context->next)
		count += xe_context_retire_locked(context, finished + count, errors + count, XE_CONTEXT_JOBS - count, 0);

	/* Whoever waits for a seqno looks again. */
	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Finishes the jobs with the lock dropped. */
	xe_context_finish(finished, errors, count);
}

/*
 * Acts on an event the GuC sent about contexts, an engine or a TLB
 * invalidation.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (process_g2h_msg()).
 */
int
drv_xe_submission_event(
	struct xe_gt *gt,
	unsigned action,
	const uint32_t *payload,
	unsigned words)
{
	/* Hands the event on by its action. */
	switch (action) {
	case XE_GUC_EVENT_SCHEDULING_DONE:
		/* A context's scheduling is on or off. */
		xe_context_scheduling_done(gt, payload, words);
		break;
	case XE_GUC_EVENT_DEREGISTER_DONE:
		/* A context is deregistered. */
		xe_context_deregister_done(gt, payload, words);
		break;
	case XE_GUC_EVENT_CONTEXT_RESET:
		/* The GuC reset an engine under a context. */
		xe_context_reset(gt, payload, words);
		break;
	case XE_GUC_EVENT_MEMORY_CAT_ERROR:
		/* The hardware faulted on memory under a context. */
		xe_context_memory_error(gt, payload, words);
		break;
	case XE_GUC_EVENT_STATE_CAPTURE:
		/* The GuC captured an engine's registers; no capture list is read, so it is only counted. */
		gt->submission.state_captures++;
		break;
	case XE_GUC_EVENT_ENGINE_FAILURE:
		/* The GuC could not reset an engine; only a GT reset recovers. */
		if (words >= 3U) {
			kern_logf("xe: %s GT: the GuC failed to reset engine class %u instance %u: 0x%08x\n",
			    gt->name,
			    (unsigned)payload[0],
			    (unsigned)payload[1],
			    (unsigned)payload[2]);
		}
		drv_xe_gt_reset_request(gt, "the GuC failed to reset an engine");
		break;
	case XE_GUC_EVENT_TLB_DONE:
		/* A TLB invalidation is done. */
		if (words >= 1U)
			drv_xe_tlb_done(gt, payload[0]);
		break;
	default:
		/* Not an event of the submission's. */
		return 0;
	}

	gt->submission.events++;

	/* The event was the submission's. */
	return 1;
}

/*
 * Reports whether a GT takes new work.
 */
int
drv_xe_submission_admit(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned long enabled;
	int blocked;

	submission = &gt->submission;

	/* A GT whose submission was never prepared takes no work. */
	if (submission->initialized == 0U)
		return EAGAIN;

	/* Reads why work is refused, if it is. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	blocked = submission->blocked;

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Work is refused while the GT is reset or after the device failed. */
	if (blocked != 0)
		return blocked;

	/* Succeeded: the GT takes work. */
	return 0;
}

/*
 * Sets whether a GT takes new work; a failed device's refusal stays unless
 * the caller clears it.
 */
void
drv_xe_submission_block(
	struct xe_gt *gt,
	int reason,
	unsigned clear_failure)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has nothing to refuse. */
	if (submission->initialized == 0U)
		return;

	/* Records the reason, unless the device failed and the failure stays. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	if (submission->blocked != EIO || clear_failure != 0U)
		submission->blocked = reason;

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/*
 * Fails every context of a GT and finishes its jobs; with forget, the GuC
 * forgot every context (the whole GT was reset), the abandoned ones go and
 * so does the memory kept for the GT.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_submit_stop(), guc_exec_queue_stop(): every queue banned and
 * its jobs ended, and the queues that were being destroyed released).
 */
void
drv_xe_submission_fail(
	struct xe_gt *gt,
	int error,
	unsigned forget)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_context *context;
	struct xe_context *gone;
	enum xe_context_state next;
	unsigned id;
	unsigned count;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has no context. */
	if (submission->initialized == 0U)
		return;

	/*
	 * Fails each context by its ID and finishes its jobs with the lock
	 * dropped; a forgotten context the owner abandoned leaves the table
	 * and is given back after.
	 */
	for (id = 0U; id < XE_CONTEXT_IDS; id++) {
		gone = NULL;

		enabled = spin_lock_irqsave(&submission->state_lock);

		count = 0U;
		context = submission->contexts[id];
		if (context != NULL) {
			if (context->error == 0)
				context->error = error;

			count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, context->error);

			/* The GuC forgot the context: it is unregistered (every state takes the event), and an abandoned one goes. */
			if (forget != 0U) {
				(void)drv_xe_context_transition(context->state, XE_CONTEXT_FORGOTTEN, &next);
				context->state = next;
				context->unproven = 0U;
			}

			if (forget != 0U && context->abandoned != 0U) {
				xe_context_unlink_locked(context);
				(void)drv_xe_context_id_give(submission->id_bitmap, XE_CONTEXT_IDS, id);
				submission->contexts[id] = NULL;
				gone = context;
			}
		}

		spin_unlock_irqrestore(&submission->state_lock, enabled);

		xe_context_finish(finished, errors, count);

		/* The abandoned context's memory, which nothing reaches any more. */
		if (gone != NULL) {
			drv_xe_object_destroy(gt->device, &gone->object);
			kern_free(gone);
		}
	}

	/* The reset emptied the TLBs: that is recorded before anything waits on it again. */
	if (forget != 0U)
		xe_submission_prove(gt);

	/* Whoever waits on the contexts looks again. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/*
 * Asks a context to stop: it fails with the error, takes no more work, and
 * its scheduling is turned off now or, when an enable still awaits its
 * answer, by the next poll.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (guc_exec_queue_timedout_job(): the queue banned and its scheduling
 * disabled, then the answer awaited).
 */
void
drv_xe_context_stop(
	struct xe_context *context,
	int error)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &context->engine->gt->submission;

	/* Marks the stop; the scheduling is turned off by the next step. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	if (context->error == 0)
		context->error = error;

	if (context->stopping == 0U) {
		context->stopping = 1U;
		context->disable_wanted = 1U;
		context->stop_deadline = clock_ticks() + kern_ms_to_ticks(XE_CONTEXT_ANSWER_MS);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Turns the scheduling off now, if the context is scheduled and nothing awaits an answer. */
	(void)drv_xe_context_stop_poll(context);
}

/*
 * Reports whether a stopping context has stopped, turning its scheduling
 * off once it can and finishing its jobs once it is off.
 */
int
drv_xe_context_stop_poll(
	struct xe_context *context)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_gt *gt;
	uint32_t message[2];
	enum xe_context_state state;
	enum xe_context_state next;
	uint64_t now;
	unsigned send;
	unsigned late;
	unsigned running;
	unsigned count;
	unsigned index;
	unsigned long enabled;
	int error;

	gt = context->engine->gt;
	submission = &gt->submission;

	/* A context never asked to stop is not polled. */
	if (context->stopping == 0U)
		return EINVAL;

	/* Turns the scheduling off once the context is scheduled with no answer awaited. */
	mutex_lock(&submission->lock);

	enabled = spin_lock_irqsave(&submission->state_lock);

	send = 0U;
	if (context->disable_wanted != 0U && context->state == XE_CONTEXT_ENABLED) {
		context->disable_wanted = 0U;
		send = 1U;
	}

	/* A context that is not scheduled needs no disable. */
	if (context->state == XE_CONTEXT_UNREGISTERED || context->state == XE_CONTEXT_REGISTERED)
		context->disable_wanted = 0U;

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	error = 0;
	if (send != 0U) {
		error = xe_context_move(context, XE_CONTEXT_SEND_DISABLE);
		if (error == 0) {
			message[0] = context->id;
			message[1] = XE_GUC_SCHEDULING_OFF;
			error = drv_xe_ct_post(gt, XE_GUC_ACTION_SCHEDULING, message, 2U);
			if (error != 0)
				(void)xe_context_move(context, XE_CONTEXT_TIMEOUT);
		}
	}

	mutex_unlock(&submission->lock);

	/*
	 * Looks at where the context stands: off (its jobs end), still
	 * awaiting an answer (past the deadline it is lost), or lost (the GT
	 * is reset, which forgets it and ends its jobs).
	 */
	now = clock_ticks();
	enabled = spin_lock_irqsave(&submission->state_lock);

	state = context->state;
	late = 0U;
	if ((state == XE_CONTEXT_ENABLING || state == XE_CONTEXT_DISABLING) && now >= context->stop_deadline) {
		/* Both awaiting states take the timeout to the lost state. */
		(void)drv_xe_context_transition(state, XE_CONTEXT_TIMEOUT, &next);
		context->state = next;
		state = next;
		late = 1U;
	}

	count = 0U;
	if (state == XE_CONTEXT_UNREGISTERED || state == XE_CONTEXT_REGISTERED) {
		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, context->error);

		/* The GuC turned the scheduling off, so the engine runs nothing of it. */
		context->unproven = 0U;
	}

	/* Counts the jobs still running, which a later poll finishes. */
	running = 0U;
	for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
		if (context->slots[index].state == XE_JOB_RUNNING)
			running++;
	}

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	xe_context_finish(finished, errors, count);

	/* A GuC that does not answer has its GT reset; the reset ends the context. */
	if (state == XE_CONTEXT_LOST) {
		if (late != 0U) {
			kern_logf("xe: %s GT: context %u on %s: the GuC did not turn its scheduling off\n",
			    gt->name,
			    context->id,
			    context->engine->info->name);
		}
		drv_xe_gt_reset_request(gt, "a stopping context the GuC did not answer for");
		return EAGAIN;
	}

	/* A context still scheduled, or with jobs not yet finished, has not stopped. */
	if (state != XE_CONTEXT_UNREGISTERED && state != XE_CONTEXT_REGISTERED)
		return EAGAIN;
	if (running != 0U)
		return EAGAIN;

	/* Succeeded: nothing of the context runs, and every job is finished. */
	return 0;
}

/*
 * Stops a context and waits until the engine runs nothing of it.
 */
int
drv_xe_context_end(
	struct xe_context *context,
	int error)
{
	struct xe_submission *submission;
	uint64_t observed;
	uint64_t deadline;
	uint64_t step;
	unsigned long enabled;
	int pending;

	/* Fails the context and turns its scheduling off. */
	drv_xe_context_stop(context, error);

	/* A GuC that does not answer has its GT reset, which takes time of its own. */
	submission = &context->engine->gt->submission;
	deadline = clock_ticks() + kern_ms_to_ticks(2U * XE_CONTEXT_ANSWER_MS);

	/* Looks again until the context has stopped; a poll itself wakes the queue, so the sleeps are short. */
	for (;;) {
		pending = drv_xe_context_stop_poll(context);
		if (pending == 0)
			break;

		/* The deadline passed. */
		if (clock_ticks() >= deadline)
			return ETIMEDOUT;

		/* Sleeps until something of the GT's contexts changes, or for a moment. */
		enabled = spin_lock_irqsave(&submission->state_lock);

		step = clock_ticks() + kern_ms_to_ticks(XE_CONTEXT_POLL_MS);
		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, step, 0U);

		spin_unlock_irqrestore(&submission->state_lock, enabled);
	}

	/* Succeeded: nothing of the context runs, and its jobs ended with the error. */
	return 0;
}

/*
 * Fills a GT's contexts into a report's records.
 */
unsigned
drv_xe_submission_contexts(
	struct xe_gt *gt,
	unsigned first,
	struct xe_diagnose_context *records,
	unsigned capacity)
{
	struct xe_submission *submission;
	struct xe_context *context;
	struct xe_diagnose_context *record;
	unsigned id;
	unsigned found;
	unsigned index;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has no context. */
	if (submission->initialized == 0U)
		return 0U;

	/* Walks the IDs in order, filling the records from the first-th context on. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	found = 0U;
	for (id = 0U; id < XE_CONTEXT_IDS; id++) {
		context = submission->contexts[id];
		if (context == NULL)
			continue;

		/* A context before the first or past the room is only counted. */
		if (found >= first && found - first < capacity) {
			record = &records[found - first];
			kern_memset(record, 0, sizeof(*record));
			record->id = id;
			record->engine = context->engine->number;
			record->state = (uint32_t)context->state;
			record->error = context->error;
			record->next_seqno = context->next_seqno;
			record->written_seqno = context->image[XE_LRC_SEQNO_OFFSET / 4U];
			record->ring_head = context->ring_head;
			record->ring_tail = context->ring_tail;
			if (context->stopping != 0U)
				record->flags |= XE_DIAGNOSE_CONTEXT_STOPPING;
			if (context->abandoned != 0U)
				record->flags |= XE_DIAGNOSE_CONTEXT_ABANDONED;

			/* The jobs written and not finished. */
			for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
				if (context->slots[index].state == XE_JOB_RUNNING)
					record->running++;
			}
		}

		found++;
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The number of contexts the GT has. */
	return found;
}

/*
 * Moves a context by an event under the state lock and wakes its waiters.
 * Returns 0, or EPROTO for an event its state does not take.
 */
static int
xe_context_move(
	struct xe_context *context,
	enum xe_context_event event)
{
	struct xe_submission *submission;
	enum xe_context_state next;
	unsigned long enabled;
	int error;

	submission = &context->engine->gt->submission;

	/* Looks the transition up and takes it; a lost context also fails. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = drv_xe_context_transition(context->state, event, &next);
	if (error == 0) {
		context->state = next;
		if (next == XE_CONTEXT_LOST && context->error == 0)
			context->error = ETIMEDOUT;

		waitq_wake_all(&submission->state_queue);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The state does not take the event. */
	if (error != 0)
		return error;

	/* Succeeded: the context moved. */
	return 0;
}

/*
 * Registers a context the GuC does not know yet, with its policies.  The
 * caller holds the submission lock.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (register_exec_queue(), init_policies()).
 */
static int
xe_context_register(
	struct xe_context *context)
{
	struct xe_gt *gt;
	uint32_t message[XE_GUC_REGISTER_WORDS];
	uint64_t descriptor;
	int error;

	gt = context->engine->gt;

	/* A context the GuC knows needs nothing. */
	error = xe_context_move(context, XE_CONTEXT_SEND_REGISTER);
	if (error != 0)
		return 0;

	/* The registration: the kernel's context on the engine's logical instance, at its image. */
	descriptor = drv_xe_lrc_descriptor((uint32_t)context->object.ggtt_address, context->page_tables);
	drv_xe_guc_register_message(message, context->id, context->engine->guc_class, 1U << context->engine->logical, descriptor);
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_REGISTER, message + 1, XE_GUC_REGISTER_WORDS - 1U);
	if (error != 0) {
		(void)xe_context_move(context, XE_CONTEXT_FORGOTTEN);
		return error;
	}

	/* Its policies: the kernel's priority, a time slice and a preemption timeout. */
	drv_xe_guc_policies_message(message,
				    context->id,
				    XE_GUC_QUANTUM_US,
				    XE_GUC_PREEMPT_TIMEOUT_US,
				    XE_GUC_PRIORITY_KERNEL_HIGH);
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_CONTEXT_POLICIES, message + 1, XE_GUC_POLICY_WORDS - 1U);
	if (error != 0)
		return error;

	/* Succeeded: the GuC knows the context. */
	return 0;
}

/*
 * Has the GuC schedule a context's new work: the first time by turning
 * its scheduling on, which also runs the work, afterwards by scheduling
 * it.  The caller holds the submission lock.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (submit_exec_queue()).
 */
static int
xe_context_schedule(
	struct xe_context *context)
{
	struct xe_gt *gt;
	uint32_t message[2];
	enum xe_context_state state;
	unsigned long enabled;
	int error;

	gt = context->engine->gt;

	/* A registered context is turned on, and the answer comes as an event. */
	error = xe_context_move(context, XE_CONTEXT_SEND_ENABLE);
	if (error == 0) {
		message[0] = context->id;
		message[1] = XE_GUC_SCHEDULING_ON;
		error = drv_xe_ct_post(gt, XE_GUC_ACTION_SCHEDULING, message, 2U);
		if (error != 0)
			(void)xe_context_move(context, XE_CONTEXT_TIMEOUT);
		return error;
	}

	/* A context being turned on, or on, is scheduled; one in any other state takes no work. */
	enabled = spin_lock_irqsave(&gt->submission.state_lock);
	state = context->state;
	spin_unlock_irqrestore(&gt->submission.state_lock, enabled);

	if (drv_xe_context_runnable(state) == 0)
		return EIO;

	message[0] = context->id;
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_SCHEDULE, message, 1U);
	if (error != 0)
		return error;

	/* Succeeded: the GuC schedules the work. */
	return 0;
}

/*
 * Waits until a context leaves a passing state for the wanted one, a lost
 * one, or the answer's time runs out (the context is then lost).
 * Returns 0 once the context is not in the passing state.
 */
static int
xe_context_wait_state(
	struct xe_context *context,
	enum xe_context_state wanted,
	enum xe_context_state passing)
{
	struct xe_submission *submission;
	uint64_t observed;
	uint64_t deadline;
	enum xe_context_state state;
	unsigned long enabled;
	int error;

	submission = &context->engine->gt->submission;
	deadline = clock_ticks() + kern_ms_to_ticks(XE_CONTEXT_ANSWER_MS);

	/* Sleeps while the context is in the passing state. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = 0;
	for (;;) {
		state = context->state;
		if (state != passing)
			break;

		/* The deadline passed. */
		if (clock_ticks() >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* An answer that never came loses the context. */
	if (error != 0) {
		kern_logf("xe: %s GT: context %u: no answer from the GuC (waiting for state %u)\n",
		    context->engine->gt->name,
		    context->id,
		    (unsigned)wanted);
		(void)xe_context_move(context, XE_CONTEXT_TIMEOUT);
		drv_xe_gt_reset_request(context->engine->gt, "the GuC did not answer for a context");
		return error;
	}

	/* Succeeded: the context left the passing state. */
	return 0;
}

/*
 * Retires a context's running jobs whose seqno was written, or, with a
 * failure, every running job.  The caller holds the state lock.  Collects
 * up to capacity completions to finish and returns their count.
 */
static unsigned
xe_context_retire_locked(
	struct xe_context *context,
	struct drv_gpu_completion **finished,
	int *errors,
	unsigned capacity,
	int failure)
{
	struct xe_job_slot *job;
	volatile uint32_t *written;
	uint32_t seqno;
	uint32_t newest;
	uint32_t newest_end;
	unsigned found;
	unsigned count;
	unsigned index;

	written = context->image + XE_LRC_SEQNO_OFFSET / 4U;
	seqno = *written;

	/*
	 * Frees each running job that is done, or that a failure ends, while
	 * there is room to collect its completion; a job left for lack of room
	 * is retired by the next call.  The newest job done gives the ring's
	 * head.
	 */
	count = 0U;
	found = 0U;
	newest = 0U;
	newest_end = 0U;
	for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
		job = &context->slots[index];
		if (job->state != XE_JOB_RUNNING)
			continue;

		if (drv_xe_seqno_passed(seqno, job->seqno) == 0 && failure == 0)
			continue;

		if (job->completion != NULL && count >= capacity)
			continue;

		/* A job ended before its seqno may still run on the engine. */
		if (drv_xe_seqno_passed(seqno, job->seqno) == 0)
			context->unproven = 1U;

		/* The newest job done moves the ring's head furthest. */
		if (drv_xe_seqno_passed(seqno, job->seqno) != 0 &&
		    (found == 0U || drv_xe_seqno_passed(job->seqno, newest) != 0)) {
			newest = job->seqno;
			newest_end = job->ring_end;
			found = 1U;
		}

		/* The job's completion is finished once the lock is dropped, with the failure if it never ran. */
		if (job->completion != NULL) {
			finished[count] = job->completion;
			errors[count] = 0;
			if (drv_xe_seqno_passed(seqno, job->seqno) == 0)
				errors[count] = failure;
			count++;
		}

		job->state = XE_JOB_FREE;
		job->completion = NULL;

		/* The one place a running job gives its user of the device back: done, canceled, failed or forgotten. */
		drv_xe_rpm_put(&context->engine->gt->device->rpm);
	}

	/* The ring's room grows up to the newest job done. */
	if (found != 0U)
		context->ring_head = newest_end;

	/* The completions to finish. */
	return count;
}

/* Finishes the collected completions, with the state lock not held. */
static void
xe_context_finish(
	struct drv_gpu_completion **finished,
	const int *errors,
	unsigned count)
{
	unsigned index;

	/* Each job's result goes to the GPU framework. */
	for (index = 0U; index < count; index++)
		drv_gpu_complete(finished[index], errors[index]);
}

/* Finds the context of a GuC ID; the caller holds the state lock. */
static struct xe_context *
xe_context_lookup_locked(
	struct xe_gt *gt,
	uint32_t id)
{
	/* An ID past the table names no context. */
	if (id >= XE_CONTEXT_IDS)
		return NULL;

	/* The context, or NULL for a free ID. */
	return gt->submission.contexts[id];
}

/*
 * Moves a context whose scheduling the GuC turned on or off.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_sched_done_handler(), handle_sched_done()).
 */
static void
xe_context_scheduling_done(
	struct xe_gt *gt,
	const uint32_t *payload,
	unsigned words)
{
	struct xe_submission *submission;
	struct xe_context *context;
	enum xe_context_state next;
	enum xe_context_event event;
	unsigned long enabled;
	int error;

	submission = &gt->submission;

	/* The answer names the context and whether its scheduling is on. */
	if (words < 2U) {
		submission->strays++;
		kern_logf("xe: %s GT: scheduling answer of %u words\n", gt->name, words);
		return;
	}

	event = XE_CONTEXT_DONE_OFF;
	if (payload[1] == XE_GUC_SCHEDULING_ON)
		event = XE_CONTEXT_DONE_ON;

	/* Moves the context and wakes whoever waits for the answer. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = EPROTO;
	context = xe_context_lookup_locked(gt, payload[0]);
	if (context != NULL) {
		error = drv_xe_context_transition(context->state, event, &next);
		if (error == 0)
			context->state = next;
	}

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* An answer for no context, or out of order. */
	if (error != 0) {
		submission->strays++;
		kern_logf("xe: %s GT: unexpected scheduling answer for context %u (%u)\n",
		    gt->name,
		    (unsigned)payload[0],
		    (unsigned)payload[1]);
	}
}

/*
 * Moves a context the GuC deregistered.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_deregister_done_handler()).
 */
static void
xe_context_deregister_done(
	struct xe_gt *gt,
	const uint32_t *payload,
	unsigned words)
{
	struct xe_submission *submission;
	struct xe_context *context;
	enum xe_context_state next;
	unsigned long enabled;
	int error;

	submission = &gt->submission;

	/* The answer names the context. */
	if (words < 1U) {
		submission->strays++;
		kern_logf("xe: %s GT: empty deregistration answer\n", gt->name);
		return;
	}

	/* Moves the context and wakes whoever waits for the answer. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	error = EPROTO;
	context = xe_context_lookup_locked(gt, payload[0]);
	if (context != NULL) {
		error = drv_xe_context_transition(context->state, XE_CONTEXT_DONE_DEREGISTER, &next);
		if (error == 0)
			context->state = next;
	}

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* An answer for no context, or out of order. */
	if (error != 0) {
		submission->strays++;
		kern_logf("xe: %s GT: unexpected deregistration answer for context %u\n", gt->name, (unsigned)payload[0]);
	}
}

/*
 * Fails a context the GuC reset an engine under: its unfinished jobs end
 * with EIO and it takes no more work; it stays registered until it is
 * taken down.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_exec_queue_reset_handler()).
 */
static void
xe_context_reset(
	struct xe_gt *gt,
	const uint32_t *payload,
	unsigned words)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_context *context;
	unsigned count;
	unsigned faults;
	unsigned long enabled;

	submission = &gt->submission;

	/* The report names the context. */
	if (words < 1U) {
		submission->strays++;
		kern_logf("xe: %s GT: empty context reset report\n", gt->name);
		return;
	}

	/* Fails the context and ends its jobs. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	count = 0U;
	faults = 0U;
	context = xe_context_lookup_locked(gt, payload[0]);
	if (context != NULL) {
		if (context->error == 0)
			context->error = EIO;

		faults = context->memory_errors;
		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, EIO);

		/* The GuC reset the engine, so it runs nothing of the context. */
		context->unproven = 0U;
	}

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* A report for no context. */
	if (context == NULL) {
		submission->strays++;
		kern_logf("xe: %s GT: reset reported for unknown context %u\n", gt->name, (unsigned)payload[0]);
		return;
	}

	kern_logf("xe: %s GT: the GuC reset %s under context %u (%u memory faults)\n",
	    gt->name,
	    context->engine->info->name,
	    (unsigned)payload[0],
	    faults);
	xe_context_finish(finished, errors, count);
}

/*
 * Fails a context the hardware faulted on memory under, as a reset does:
 * its unfinished jobs end with EIO and it takes no more work.  The first
 * fault of a context also logs the engine's registers, which say what the
 * engine fetched or touched; later faults of the same context are only
 * counted, as the hardware repeats the fault until the context is gone.
 * A report that names no known context is logged once and counted.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_exec_queue_memory_cat_error_handler()).
 */
static void
xe_context_memory_error(
	struct xe_gt *gt,
	const uint32_t *payload,
	unsigned words)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_context *context;
	struct xe_engine *engine;
	uint32_t type;
	unsigned count;
	unsigned first;
	unsigned long enabled;

	submission = &gt->submission;

	/* The report names the context, and may give the fault's type. */
	if (words == 0U || words > 2U) {
		submission->strays++;
		kern_logf("xe: %s GT: memory fault report of %u words\n", gt->name, words);
		return;
	}

	type = XE_GUC_CAT_ERR_TYPE_INVALID;
	if (words == 2U)
		type = payload[1];

	/* The GuC could not tell which context faulted: counted, and logged once. */
	if (payload[0] == XE_GUC_ID_UNKNOWN) {
		enabled = spin_lock_irqsave(&submission->state_lock);

		first = (submission->memory_unknown == 0U);
		submission->memory_unknown++;

		spin_unlock_irqrestore(&submission->state_lock, enabled);

		if (first != 0U)
			kern_logf("xe: %s GT: the GPU faulted on memory under no known context (type 0x%x)\n", gt->name, (unsigned)type);
		return;
	}

	/* Counts the fault against its context. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	engine = NULL;
	first = 0U;
	context = xe_context_lookup_locked(gt, payload[0]);
	if (context != NULL) {
		engine = context->engine;
		context->memory_errors++;
		first = (context->memory_errors == 1U);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* A report for no context. */
	if (context == NULL) {
		submission->strays++;
		kern_logf("xe: %s GT: memory fault reported for unknown context %u\n", gt->name, (unsigned)payload[0]);
		return;
	}

	/* Later faults of the context are only counted; the first failed it. */
	if (first == 0U)
		return;

	/* The first fault of the context leaves the engine's registers in the log. */
	xe_context_report_fault(gt, engine, payload[0], type);

	/* Fails the context if it is still the one the report named, and ends its jobs. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	count = 0U;
	if (xe_context_lookup_locked(gt, payload[0]) == context) {
		if (context->error == 0)
			context->error = EIO;

		count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, EIO);
	}

	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	xe_context_finish(finished, errors, count);
}

/*
 * Logs one line of an engine's registers after a memory fault: where the
 * engine was (the active head, the batch buffer's address), the address
 * its command streamer faulted on, the instruction it stopped at, which
 * units were done, the engine's error identity and status, and the ring's
 * head and tail.  The engine's domain is woken to read them.
 */
static void
xe_context_report_fault(
	struct xe_gt *gt,
	struct xe_engine *engine,
	uint32_t id,
	uint32_t type)
{
	uint32_t base;
	uint64_t acthd;
	uint64_t bbaddr;
	uint64_t fadd;
	uint32_t ipehr;
	uint32_t instdone;
	uint32_t eir;
	uint32_t esr;
	uint32_t head;
	uint32_t tail;
	int error;

	base = engine->info->mmio_base;

	/* The registers are read with the engine's domain awake. */
	error = drv_xe_gt_wake(gt, engine->domain);
	if (error != 0) {
		kern_logf("xe: %s GT: memory fault under context %u on %s (type 0x%x): the engine's registers were not read: %d\n",
		    gt->name,
		    (unsigned)id,
		    engine->info->name,
		    (unsigned)type,
		    error);
		return;
	}

	acthd = ((uint64_t)drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_ACTHD_HIGH) << 32) |
		drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_ACTHD);
	bbaddr = ((uint64_t)drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_BBADDR_HIGH) << 32) |
		drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_BBADDR);
	fadd = ((uint64_t)drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_DMA_FADD_HIGH) << 32) |
		drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_DMA_FADD);
	ipehr = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_IPEHR);
	instdone = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_INSTDONE);
	eir = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_EIR);
	esr = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_ESR);
	head = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_HEAD);
	tail = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_TAIL);

	drv_xe_gt_sleep(gt, engine->domain);

	kern_logf("xe: %s GT: memory fault under context %u on %s (type 0x%x): acthd 0x%llx bbaddr 0x%llx fadd 0x%llx ipehr 0x%08x instdone 0x%08x eir 0x%08x esr 0x%08x head 0x%x tail 0x%x\n",
	    gt->name,
	    (unsigned)id,
	    engine->info->name,
	    (unsigned)type,
	    (unsigned long long)acthd,
	    (unsigned long long)bbaddr,
	    (unsigned long long)fadd,
	    (unsigned)ipehr,
	    (unsigned)instdone,
	    (unsigned)eir,
	    (unsigned)esr,
	    (unsigned)head,
	    (unsigned)tail);
}

/* Takes a context off its engine's list; the caller holds the state lock. */
static void
xe_context_unlink_locked(
	struct xe_context *context)
{
	struct xe_context **link;

	/* Finds the link that names the context and skips it. */
	for (link = &context->engine->contexts;
	     *link != NULL;
	     link = &(*link)->next) {
		if (*link == context) {
			*link = context->next;
			break;
		}
	}
}

/*
 * Waits, with the state lock held, until a context's GT is not asleep.  A
 * context that failed does not wait: its caller reports the failure.  The
 * wait has no deadline: the GT wakes, or the context fails.
 */
static void
xe_context_wait_awake_locked(
	struct xe_context *context)
{
	struct xe_submission *submission;
	uint64_t observed;

	submission = &context->engine->gt->submission;

	/* Sleeps on the state queue, which the wake and a failure both wake. */
	while (submission->asleep != 0U && context->error == 0) {
		observed = waitq_sequence(&submission->state_queue);
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, 0U, 0U);
	}
}

/*
 * ==== The sleep ====
 */

/*
 * Stops a GT's submission for a sleep and waits for its work to end.
 */
int
drv_xe_submission_quiesce(
	struct xe_gt *gt,
	uint32_t timeout_ms)
{
	struct drv_gpu_completion *finished[XE_CONTEXT_JOBS];
	int errors[XE_CONTEXT_JOBS];
	struct xe_submission *submission;
	struct xe_context *context;
	uint64_t observed;
	uint64_t deadline;
	unsigned running;
	unsigned count;
	unsigned index;
	unsigned id;
	unsigned long enabled;
	int error;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has no work. */
	if (submission->initialized == 0U)
		return 0;

	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);

	/* From here on a reserve or a submit waits; the jobs running now are the last ones. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	submission->asleep = 1U;

	error = EBUSY;
	for (;;) {
		/* Read before the pass, so a retire during it is not slept through. */
		observed = waitq_sequence(&submission->state_queue);

		/* Retires every job whose seqno was written, and counts the ones still running. */
		running = 0U;
		for (id = 0U; id < XE_CONTEXT_IDS; id++) {
			context = submission->contexts[id];
			if (context == NULL)
				continue;

			count = xe_context_retire_locked(context, finished, errors, XE_CONTEXT_JOBS, 0);

			for (index = 0U; index < XE_CONTEXT_JOBS; index++) {
				if (context->slots[index].state == XE_JOB_RUNNING)
					running++;
			}

			/* The completions finish with the lock dropped; the context is not used after. */
			if (count != 0U) {
				spin_unlock_irqrestore(&submission->state_lock, enabled);
				xe_context_finish(finished, errors, count);
				enabled = spin_lock_irqsave(&submission->state_lock);
			}
		}

		/* No job runs any more. */
		if (running == 0U) {
			error = 0;
			break;
		}

		/* The deadline passed. */
		if (clock_ticks() >= deadline)
			break;

		/* Sleeps until a retire, a failure or the deadline. */
		(void)waitq_sleep(&submission->state_queue, &submission->state_lock, observed, deadline, 0U);
	}

	/* The work did not end in time: the GT takes work again, and what waited goes on. */
	if (error != 0) {
		submission->asleep = 0U;
		waitq_wake_all(&submission->state_queue);
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The jobs still running. */
	if (error != 0)
		return error;

	/* Succeeded: no job runs, and a new one waits for the wake. */
	return 0;
}

/*
 * Makes a quiesced GT's contexts forgotten by the GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (xe_guc_submit_stop(): every queue's state reset once the GuC is gone, and
 * the queues that were being destroyed released).
 */
void
drv_xe_submission_forget(
	struct xe_gt *gt,
	unsigned reset)
{
	struct xe_submission *submission;
	struct xe_context *context;
	struct xe_context *gone;
	enum xe_context_state next;
	unsigned lost;
	unsigned id;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has no context. */
	if (submission->initialized == 0U)
		return;

	/*
	 * Every context becomes unregistered, keeping its ID, its ring and its
	 * image, or, when nothing showed the engine let it go, lost.  After a
	 * reset an abandoned one goes, as nothing reaches it any more.
	 */
	for (id = 0U; id < XE_CONTEXT_IDS; id++) {
		gone = NULL;

		enabled = spin_lock_irqsave(&submission->state_lock);

		context = submission->contexts[id];
		if (context != NULL) {
			/* Without a reset, a GuC that did not stop may still run any registered context. */
			lost = 0U;
			if (reset == 0U && (context->unproven != 0U || context->abandoned != 0U))
				lost = 1U;
			if (reset == 0U && gt->guc.loaded != 0U && context->state != XE_CONTEXT_UNREGISTERED)
				lost = 1U;

			if (lost != 0U) {
				context->state = XE_CONTEXT_LOST;
				if (context->error == 0)
					context->error = EIO;
			} else {
				(void)drv_xe_context_transition(context->state, XE_CONTEXT_FORGOTTEN, &next);
				context->state = next;
			}

			if (reset != 0U) {
				context->unproven = 0U;
				if (context->abandoned != 0U) {
					xe_context_unlink_locked(context);
					(void)drv_xe_context_id_give(submission->id_bitmap, XE_CONTEXT_IDS, id);
					submission->contexts[id] = NULL;
					gone = context;
				}
			}
		}

		spin_unlock_irqrestore(&submission->state_lock, enabled);

		/* The abandoned context's memory. */
		if (gone != NULL) {
			drv_xe_object_destroy(gt->device, &gone->object);
			kern_free(gone);
		}
	}

	/* The reset is recorded once the contexts gave their memory back. */
	if (reset != 0U)
		xe_submission_prove(gt);
}

/*
 * Reports whether a sleep leaves a GT with work or memory not shown let go.
 */
int
drv_xe_submission_unsettled(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	struct xe_context *context;
	unsigned id;
	unsigned long enabled;
	int found;

	submission = &gt->submission;

	/* A GT whose submission was never prepared has neither. */
	if (submission->initialized == 0U)
		return 0;

	/* A context whose engine may still run it. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	found = 0;
	for (id = 0U; id < XE_CONTEXT_IDS; id++) {
		context = submission->contexts[id];
		if (context != NULL && (context->unproven != 0U || context->abandoned != 0U)) {
			found = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* Else memory that waits for the GT's reset. */
	if (found == 0)
		found = drv_xe_kept_waits(gt->device, gt->index);

	/* Nonzero when a reset is wanted. */
	return found;
}

/*
 * Ends a GT's sleep.
 */
void
drv_xe_submission_wake(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &gt->submission;

	/* A GT whose submission was never prepared never slept. */
	if (submission->initialized == 0U)
		return;

	/* Work waits no more; every reserve and submit that waited looks again. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	submission->asleep = 0U;
	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);
}

/* Records a reset GT: it holds no translation, no invalidation is waited for, and its kept memory goes back. */
static void
xe_submission_prove(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned long enabled;

	submission = &gt->submission;

	/* A reset GT answers none of the invalidations sent before, so their waits end as done. */
	enabled = spin_lock_irqsave(&submission->state_lock);

	submission->tlb_done = submission->tlb_next - 1U;
	submission->tlb_silent = 0U;
	submission->stopped = 1U;
	submission->proofs++;
	waitq_wake_all(&submission->state_queue);

	spin_unlock_irqrestore(&submission->state_lock, enabled);

	/* The memory that waited for this reset. */
	drv_xe_kept_release(gt->device);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node's sessions (see session.h).
 *
 * Open gives the session its address space and an address space ID no
 * live session has; its contexts are made at their first job.  Close
 * ends the session's display lease, then takes the contexts down (which
 * waits for the GuC to let them go), then the memory, then has the GTs drop
 * every translation of the address space, and then the address space goes.
 * The framework drained the session's callbacks before close, so no job of
 * it still runs unless the GPU stopped answering.  A context the GuC does
 * not let go keeps its memory, and the tables and memory a GT did not drop
 * the translations of wait for that GT's reset.
 */

#include "session.h"
#include "display/bootfb.h"
#include "vk/vk.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static int xe_open(void *opaque, void **result);
static void xe_close(void *opaque, void *private_session);
static void xe_memory_account(void *opaque, void *private_session, struct drv_gpu_memory_account *account);
static int xe_get_info(void *opaque, void *private_session, struct gpu_info *info);
static uint32_t xe_address_space_take_locked(struct xe_node *node);
static void xe_session_unlink_locked(struct xe_node *node, struct xe_session *session);
static void xe_session_drop_tables(struct xe_session *session, struct xe_gt *gt);
static void xe_session_free(void *holder);

/*
 * Binds the session operations into the node's table.
 */
void
drv_xe_session_bind_ops(
	struct drv_gpu_ops *ops)
{
	/* Opening, closing and describing the node. */
	ops->open = xe_open;
	ops->close = xe_close;
	ops->get_info = xe_get_info;
	ops->memory_account = xe_memory_account;
}

/*
 * Reports a session's context on one of its engines, making it the first
 * time: on the primary GT's render or first copy engine, or the media GT's
 * first video decoder, in the session's address space.
 */
int
drv_xe_session_context(
	struct xe_session *session,
	unsigned which,
	struct xe_context **result)
{
	struct xe_engine *engine;
	struct xe_gt *gt;
	unsigned hw_class;
	int error;

	*result = NULL;
	if (which >= XE_SESSION_ENGINES)
		return EINVAL;

	mutex_lock(&session->lock);

	/* A context already made is the answer. */
	if (session->contexts[which] != NULL) {
		*result = session->contexts[which];
		mutex_unlock(&session->lock);
		return 0;
	}

	/* A stopping session makes no new context. */
	if (session->stopping != 0U) {
		mutex_unlock(&session->lock);
		return session->stop_error != 0 ? session->stop_error : EIO;
	}

	/* The engine: the render engine, the first copy engine, or the media GT's first video decoder. */
	hw_class = XE_HW_CLASS_RENDER;
	gt = &session->device->gts[XE_GT_PRIMARY];
	if (which == XE_SESSION_COPY)
		hw_class = XE_HW_CLASS_COPY;
	if (which == XE_SESSION_VIDEO) {
		hw_class = XE_HW_CLASS_VIDEO;
		gt = &session->device->gts[XE_GT_MEDIA];
		if (gt->present == 0U) {
			mutex_unlock(&session->lock);
			return ENODEV;
		}
	}

	engine = drv_xe_engine_find(gt, hw_class, 0U);
	if (engine == NULL) {
		mutex_unlock(&session->lock);
		return ENODEV;
	}

	/* The context runs in the session's page tables, under its address space ID. */
	error = drv_xe_context_create(engine,
				      session->ppgtt.root->page.buffer.device_address,
				      session->address_space,
				      &session->contexts[which]);
	if (error != 0) {
		mutex_unlock(&session->lock);
		return error;
	}

	*result = session->contexts[which];
	if (which == XE_SESSION_VIDEO)
		session->media_translations = 1U;

	mutex_unlock(&session->lock);

	/* Succeeded: the context takes the session's first job on the engine. */
	return 0;
}

/* Opens one session with its own address space. */
static int
xe_open(
	void *opaque,
	void **result)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_node *node;
	int error;

	device = opaque;
	node = device->node;
	*result = NULL;

	/* A failed device opens nothing until it is reset. */
	if (device->recovery.failed != 0U)
		return EIO;

	session = kern_calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;

	session->device = device;
	session->next_low = XE_SESSION_LOW_FIRST;
	session->next_high = XE_SESSION_HIGH_FIRST;
	session->next_slot = 1U;
	(void)mutex_init(&session->lock, LOCK_RANK_DEVICE, "xe session");
	spin_init(&session->reservation_lock, LOCK_RANK_DEVICE, "xe session jobs");

	/* The empty address space every object of the session is mapped into. */
	error = drv_xe_ppgtt_create(device, &session->ppgtt);
	if (error != 0) {
		kern_free(session);
		return error;
	}

	/* Numbers the session and gives it an address space ID no live session has. */
	mutex_lock(&node->lock);

	if (node->next_session == 0U) {
		mutex_unlock(&node->lock);
		drv_xe_ppgtt_destroy(&session->ppgtt);
		kern_free(session);
		return EOVERFLOW;
	}

	session->identifier = node->next_session;
	node->next_session++;
	session->address_space = xe_address_space_take_locked(node);
	session->next = node->sessions;
	node->sessions = session;

	mutex_unlock(&node->lock);

	/* The executor's side of the session, which decodes its streams. */
	error = drv_xe_vk_open(node->vk, session, &session->vk);
	if (error != 0) {
		mutex_lock(&node->lock);
		xe_session_unlink_locked(node, session);
		mutex_unlock(&node->lock);
		drv_xe_ppgtt_destroy(&session->ppgtt);
		kern_free(session);
		return error;
	}

	*result = session;

	/* Succeeded: the framework owns the session until close. */
	return 0;
}

/* Closes a session after the framework drained its callbacks and destroyed its resources. */
static void
xe_close(
	void *opaque,
	void *private_session)
{
	struct xe_device *device;
	struct xe_session *session;
	struct xe_node *node;
	struct xe_gt *gt;
	uint32_t proof;
	unsigned made;
	unsigned index;
	int error;
	int busy;

	device = opaque;
	node = device->node;
	session = private_session;

	/*
	 * The close reaches the GuC, the GGTT and the GPU's translations, and
	 * ends the display lease, so the device is awake until it is through.
	 * A device that cannot wake is closed all the same: what no GT shows
	 * to have dropped waits for a reset.
	 */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0) {
		kern_logf("xe: session %u is closed on a device that could not be woken: %d\n",
		    session->identifier,
		    error);
	}

	/* A display lease the session still holds ends; the plane shows the firmware's framebuffer again. */
	drv_xe_bootfb_session_close(device, session);

	/* A completion a fault cancel left with the driver ends now. */
	drv_xe_job_release_retained(session, ENODEV);

	/* The executor's side, with the objects it made in the session's memory. */
	drv_xe_vk_close(session->vk);
	session->vk = NULL;

	/* The contexts: the GuC lets each go, or a context it no longer answers for keeps its memory. */
	made = 0U;
	for (index = 0U; index < XE_SESSION_ENGINES; index++) {
		if (session->contexts[index] == NULL)
			continue;

		/* A context the GuC keeps may walk the tables until a reset after this count. */
		gt = session->contexts[index]->engine->gt;
		proof = drv_xe_submission_proofs(gt);
		busy = drv_xe_context_destroy(session->contexts[index]);
		if (busy != 0)
			drv_xe_kept_note(device, &session->kept, gt->index, proof);

		session->contexts[index] = NULL;
		made = 1U;
	}

	/* The memory the framework did not destroy (the executor's own was destroyed by its close). */
	mutex_lock(&session->lock);

	while (session->objects != NULL)
		drv_xe_user_object_destroy(session->objects);

	mutex_unlock(&session->lock);

	/*
	 * A drop of a range does not show that cached entries of the tables
	 * went, so every translation of the address space is dropped before the
	 * tables go.  A session that made no context gave no GT its tables.
	 */
	if (made != 0U)
		xe_session_drop_tables(session, &device->gts[XE_GT_PRIMARY]);
	if (session->media_translations != 0U)
		xe_session_drop_tables(session, &device->gts[XE_GT_MEDIA]);

	/* The ID of the address space is free again once the session leaves the list. */
	mutex_lock(&node->lock);
	xe_session_unlink_locked(node, session);
	mutex_unlock(&node->lock);

	/* The hardware is not reached again; a user taken is given back. */
	if (error == 0)
		drv_xe_rpm_put(&device->rpm);

	/* The account goes with the session; the address space may outlive both. */
	session->ppgtt.account = NULL;

	/* The address space goes now, or once each GT that may still walk its tables was reset. */
	if (session->kept.gts != 0U) {
		kern_logf("xe: session %u: its address space is kept until the GT is reset\n", session->identifier);
		drv_xe_keep(device, &session->kept, session, xe_session_free);
		return;
	}

	xe_session_free(session);
}

/* Starts counting a new session's memory, with the tables its address space was made with. */
static void
xe_memory_account(
	void *opaque,
	void *private_session,
	struct drv_gpu_memory_account *account)
{
	struct xe_session *session;
	uint64_t tables;
	unsigned level;

	(void)opaque;
	session = private_session;

	/* The root and the scratch tables are there from the create on. */
	mutex_lock(&session->lock);

	session->ppgtt.account = account;
	tables = 1U;
	for (level = 0U; level < XE_PT_LEVELS_MAX; level++) {
		if (session->ppgtt.scratch[level].allocated != 0U)
			tables++;
	}
	drv_gpu_account_system(account, tables * XE_PAGE_BYTES, 1);

	mutex_unlock(&session->lock);
}

/* Describes the node to the program. */
static int
xe_get_info(
	void *opaque,
	void *private_session,
	struct gpu_info *info)
{
	struct xe_device *device;

	UNUSED_PARAMETER(private_session);

	device = opaque;

	/* The capabilities the node registered with, and the memory it gives. */
	info->capabilities = device->node->ops.capabilities;
	info->max_resources = UINT32_MAX;
	info->max_resource_bytes = XE_MAX_RESOURCE_BYTES;

	/* The driver's name, with its terminating NUL. */
	kern_memset(info->driver_name, 0, sizeof(info->driver_name));
	kern_memcpy(info->driver_name, "xe", 3U);

	/* Succeeded. */
	return 0;
}

/* Takes the next address space ID no live session has; the caller holds the node's lock. */
static uint32_t
xe_address_space_take_locked(
	struct xe_node *node)
{
	struct xe_session *other;
	uint32_t candidate;
	unsigned taken;

	/*
	 * Two live address spaces never share an ID, as the GPU's
	 * translations are tagged by it.  The sessions are few, so the list
	 * is searched for each candidate.
	 */
	for (;;) {
		candidate = node->next_address_space;
		node->next_address_space++;
		if (node->next_address_space >= XE_ADDRESS_SPACE_LIMIT)
			node->next_address_space = 1U;

		taken = 0U;
		for (other = node->sessions; other != NULL; other = other->next) {
			if (other->address_space == candidate) {
				taken = 1U;
				break;
			}
		}

		if (taken == 0U)
			return candidate;
	}
}

/* Takes a session off the node's list; the caller holds the node's lock. */
static void
xe_session_unlink_locked(
	struct xe_node *node,
	struct xe_session *session)
{
	struct xe_session **link;

	for (link = &node->sessions; *link != NULL; link = &(*link)->next) {
		if (*link == session) {
			*link = session->next;
			break;
		}
	}
}

/* Has a GT drop every translation of a closing session's address space; notes it for the tables when it does not. */
static void
xe_session_drop_tables(
	struct xe_session *session,
	struct xe_gt *gt)
{
	uint32_t proof;
	int error;

	/* The count of resets is read first, so a later reset proves the translations gone. */
	proof = drv_xe_submission_proofs(gt);
	error = drv_xe_tlb_invalidate_range(gt, session->address_space, 0U, 0U);
	if (error != 0)
		drv_xe_kept_note(session->device, &session->kept, gt->index, proof);
}

/* Gives back a closed session's address space, which no GT reaches any more, and the session. */
static void
xe_session_free(
	void *holder)
{
	struct xe_session *session;

	session = holder;

	drv_xe_ppgtt_destroy(&session->ppgtt);
	kern_free(session);
}

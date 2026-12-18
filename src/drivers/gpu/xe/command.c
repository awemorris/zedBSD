/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node's command streams (see session.h).
 *
 * A stream is a Vulkan command stream for the executor, which decodes and
 * runs it at once on the caller's thread: its work has finished on the
 * GPU when the executor returns, so a submitted stream's completion is
 * delivered then.  An empty submission is a marker: a job of the
 * session's render context that only writes its seqno, so its completion
 * comes after every earlier job of the context.  There is no stream of
 * the driver's own format.  The capset is the executor's.
 */

#include "session.h"
#include "vk/vk.h"
#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The one capset the node has: libvulkan's Vulkan record, id 4 version 0. */
#define XE_CAPSET_ID		4U
#define XE_CAPSET_VERSION	0U

/* How long a drain looks again at a context with jobs still running, in milliseconds. */
#define XE_DRAIN_LOOK_MS	1000U

static int xe_command(void *opaque, void *private_session, const void *buffer, uint32_t bytes);
static int xe_command_submit(void *opaque, void *private_session, const void *buffer, uint32_t bytes, uint32_t flags, uint32_t timeline, struct drv_gpu_completion *completion);
static void xe_command_drain(void *opaque, void *private_session);
static int xe_get_capset(void *opaque, void *private_session, struct gpu_capset *capset);
static int xe_command_render(struct xe_session *session, const void *buffer, uint32_t bytes);
static int xe_submit_marker(struct xe_session *session, uint32_t timeline, struct drv_gpu_completion *completion);

/* The queued-command operations: submission with a completion, and the drain. */
static const struct drv_gpu_command_ops xe_command_ops = {
	xe_command_submit,
	xe_command_drain
};

/*
 * Binds the command, capset and queued-command operations into the node's table.
 */
void
drv_xe_command_bind_ops(
	struct drv_gpu_ops *ops)
{
	ops->command = xe_command;
	ops->get_capset = xe_get_capset;
	ops->commands = &xe_command_ops;
}

/* Runs a stream at once, with no completion. */
static int
xe_command(
	void *opaque,
	void *private_session,
	const void *buffer,
	uint32_t bytes)
{
	struct xe_device *device;
	struct xe_session *session;
	int error;

	device = opaque;
	session = private_session;

	/* The stream's jobs reach the GPU, so the device is awake until the stream is through. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	/* The executor decodes and runs the stream. */
	error = xe_command_render(session, buffer, bytes);

	drv_xe_rpm_put(&device->rpm);

	/* The stream's result. */
	return error;
}

/* Accepts a stream or an empty marker with a completion. */
static int
xe_command_submit(
	void *opaque,
	void *private_session,
	const void *buffer,
	uint32_t bytes,
	uint32_t flags,
	uint32_t timeline,
	struct drv_gpu_completion *completion)
{
	struct xe_device *device;
	struct xe_session *session;
	int error;

	UNUSED_PARAMETER(flags);

	device = opaque;
	session = private_session;

	/* Every accepted submission owes exactly one completion. */
	if (completion == NULL)
		return EINVAL;

	/* The marker's job and the stream's jobs reach the GPU, so the device is awake until the submission is through. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	/* An empty submission is a marker on the timeline; a stream runs at once. */
	if (bytes == 0U) {
		error = xe_submit_marker(session, timeline, completion);
	} else {
		error = xe_command_render(session, buffer, bytes);
	}

	drv_xe_rpm_put(&device->rpm);

	/* A refused submission keeps no completion. */
	if (error != 0)
		return error;

	/* A marker's completion comes with its job. */
	if (bytes == 0U)
		return 0;

	/* Succeeded: the stream ran, and its completion is delivered now. */
	drv_gpu_complete(completion, 0);
	return 0;
}

/* Waits until every job of the session finished and delivered its completion. */
static void
xe_command_drain(
	void *opaque,
	void *private_session)
{
	struct xe_session *session;
	struct xe_context *context;
	unsigned index;
	int error;

	UNUSED_PARAMETER(opaque);

	session = private_session;

	/*
	 * A completion a fault cancel left with the driver never reached the
	 * GPU, so it ends now.
	 */
	drv_xe_job_release_retained(session, EIO);

	/*
	 * Each context's jobs finish by their seqno, or by the recovery that
	 * fails the context: the drain waits for either, looking again every
	 * second.
	 */
	for (index = 0U; index < XE_SESSION_ENGINES; index++) {
		context = session->contexts[index];
		if (context == NULL)
			continue;

		for (;;) {
			error = drv_xe_context_drain(context, XE_DRAIN_LOOK_MS);
			if (error != ETIMEDOUT)
				break;
		}
	}
}

/* Reports the executor's capset, so libvulkan takes the node as a Vulkan device. */
static int
xe_get_capset(
	void *opaque,
	void *private_session,
	struct gpu_capset *capset)
{
	struct xe_device *device;

	UNUSED_PARAMETER(private_session);

	device = opaque;

	/* Only the protocol's capset. */
	if (capset->capset_id != XE_CAPSET_ID || capset->capset_version != XE_CAPSET_VERSION)
		return ENOTSUP;

	/* The executor's capset; it must fit the requested capacity. */
	return drv_xe_vk_get_capset(device->node->vk, capset);
}

/*
 * Hands a stream to the session's executor.
 *
 * The replies go to the session blob the stream selects up front; a
 * stream that selects none replies nowhere.
 */
static int
xe_command_render(
	struct xe_session *session,
	const void *buffer,
	uint32_t bytes)
{
	size_t reply_bytes;
	size_t *reply_capacity;
	void *reply;

	/* A stopping session or a failed device runs nothing new. */
	if (session->stopping != 0U)
		return session->stop_error != 0 ? session->stop_error : EIO;
	if (session->device->recovery.failed != 0U)
		return ENODEV;

	/* The reply region the stream selects, if any. */
	reply = drv_xe_vk_transport_reply(session, buffer, bytes, &reply_bytes);
	reply_capacity = NULL;
	if (reply != NULL)
		reply_capacity = &reply_bytes;

	/* Decodes and executes the stream; its work has finished when it returns. */
	return drv_xe_vk_execute(session->vk, buffer, bytes, reply, reply_capacity);
}

/* Submits a marker: a job of the render context with no work. */
static int
xe_submit_marker(
	struct xe_session *session,
	uint32_t timeline,
	struct drv_gpu_completion *completion)
{
	struct xe_context *context;
	uint32_t seqno;
	unsigned slot;
	int error;

	/* Timelines the capset does not name are refused. */
	if (timeline >= XE_TIMELINE_LIMIT)
		return EINVAL;

	/* A stopping session or a failed device runs nothing new. */
	if (session->stopping != 0U)
		return session->stop_error != 0 ? session->stop_error : EIO;
	if (session->device->recovery.failed != 0U)
		return ENODEV;

	error = drv_xe_session_context(session, XE_SESSION_RENDER, &context);
	if (error != 0)
		return error;

	/* A GT under reset or a failed device takes no work. */
	error = drv_xe_submission_admit(context->engine->gt);
	if (error != 0)
		return error;

	/* A slot, then the job: the marker's completion follows every earlier job of the context. */
	error = drv_xe_context_reserve(context, &slot);
	if (error != 0)
		return error;

	error = drv_xe_context_submit(context, slot, NULL, 0U, 0U, completion, &seqno);
	if (error != 0) {
		drv_xe_context_unreserve(context, slot);
		return error;
	}

	/* Succeeded: the completion is delivered when the seqno is written, or the context fails. */
	return 0;
}

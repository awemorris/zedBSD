/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node's registration with the GPU framework, and its recovery and
 * service operations (see session.h).
 *
 * The recovery operations stop a session's contexts through the GuC
 * (their scheduling turned off, their jobs ended), fail the device, and
 * reset it at root's request; the service operations reset it and fill
 * the driver's reports (uapi/xe.h).  A context whose stop the GuC does
 * not confirm has its GT reset, which ends it; there is no isolation of
 * one context, so a stop the framework cannot wait out fails the device.
 */

#include "session.h"
#include "display/bootfb.h"
#include "display/native.h"
#include "display/outputs.h"
#include "display/overlay.h"
#include "vk/vk.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static int xe_stop_begin(void *opaque, void *private_session, int error);
static int xe_stop_poll(void *opaque, void *private_session);
static int xe_stop_poll_contexts(struct xe_session *session);
static void xe_fault(void *opaque, int error);
static int xe_reset(void *opaque);
static int xe_diagnose(void *opaque, struct drv_gpu_report *report);

/* The recovery operations; no isolation of one context. */
static const struct drv_gpu_recovery_ops xe_recovery_ops = {
	xe_stop_begin,
	xe_stop_poll,
	xe_fault,
	xe_reset,
	NULL
};

/* The service operations: root's reset and the driver's reports. */
static const struct drv_gpu_service_ops xe_service_ops = {
	xe_reset,
	xe_diagnose
};

/*
 * Publishes a device's node: binds every operation and registers it with
 * the GPU framework.
 */
int
drv_xe_node_publish(
	struct xe_device *device)
{
	struct xe_node *node;
	struct xe_object *scratch;
	const char *display;
	int native;
	int error;

	/* A node already there is the answer. */
	if (device->node != NULL)
		return 0;

	/*
	 * The sessions' memory is given to the GPU at its physical address,
	 * which needs a bus that maps memory one to one: the GGTT's scratch
	 * page tells.
	 */
	scratch = &device->memory.scratch;
	if (scratch->allocated == 0U ||
	    scratch->buffer.device_address != drv_dma_buffer_physical(&scratch->buffer)) {
		kern_logf("xe: device 8086:%04x: the bus does not map memory one to one; no node\n",
		    (unsigned)device->product);
		return ENOTSUP;
	}

	node = kern_calloc(1U, sizeof(*node));
	if (node == NULL)
		return ENOMEM;

	(void)mutex_init(&node->lock, LOCK_RANK_DEVICE, "xe node");
	node->initialized = 1U;
	node->next_session = 1U;
	node->next_address_space = 1U;

	/* The Vulkan executor the sessions' streams go to; without it the node has no use. */
	error = drv_xe_vk_attach(device, &node->vk);
	if (error != 0) {
		kern_free(node);
		kern_logf("xe: device 8086:%04x: the Vulkan executor did not attach: %d\n",
		    (unsigned)device->product,
		    error);
		return error;
	}

	/* Describes the node: its interface, its capabilities and every operation. */
	node->ops.version = DRV_GPU_INTERFACE_VERSION;
	node->ops.size = sizeof(struct drv_gpu_ops);
	node->ops.capabilities = XE_CAPABILITIES;
	node->ops.reserved = 0U;

	drv_xe_session_bind_ops(&node->ops);
	drv_xe_resource_bind_ops(&node->ops);
	drv_xe_command_bind_ops(&node->ops);
	drv_xe_job_bind_ops(&node->ops);
	node->ops.recovery = &xe_recovery_ops;
	node->ops.service = &xe_service_ops;

	/* The image layouts besides linear rows: Tile4 for what the node shares and its display scans out. */
	node->ops.layouts = &drv_xe_layout_ops;

	/* The display on the firmware's framebuffer, when the device has it. */
	drv_xe_bootfb_bind_ops(device, &node->ops);

	/* The operations reach the node through the device from the first open on. */
	device->node = node;

	/* Registers the node; the framework borrows the table and the device until unregister. */
	error = drv_gpu_register(&node->ops, device, &node->gpu);
	if (error != 0) {
		device->node = NULL;
		drv_xe_vk_detach(node->vk);
		kern_free(node);
		kern_logf("xe: device 8086:%04x: the GPU node was not registered: %d\n",
		    (unsigned)device->product,
		    error);
		return error;
	}

	/* The external outputs' hotplug changes are told through the node from here on; the overlay tells lost pictures through the same handle. */
	drv_xe_outputs_publish(device, node->gpu);
	drv_xe_overlay_publish(device, node->gpu);

	/* Says how the node's display shows frames: flipped natively, copied onto the firmware's framebuffer, or not at all. */
	display = "no display";
	if (node->ops.display != NULL) {
		display = "display copied onto the firmware's framebuffer";
		native = drv_xe_native_ready(device);
		if (native)
			display = "display flipped natively, Tile4 scanout";
	}
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: device 8086:%04x: GPU node registered (Vulkan, jobs, Tile4 sharing; %s)\n",
			(unsigned)device->product,
			display);

	/* Succeeded: the node takes opens. */
	return 0;
}

/*
 * Withdraws a device's node.
 */
int
drv_xe_node_unpublish(
	struct xe_device *device)
{
	struct xe_node *node;
	int error;

	/* A node never published has nothing to withdraw. */
	node = device->node;
	if (node == NULL)
		return 0;

	/* The external outputs and the overlay stop telling changes through the handle the unregistration frees. */
	drv_xe_outputs_publish(device, NULL);
	drv_xe_overlay_publish(device, NULL);

	/* Open sessions keep the registration, and the outputs and the overlay tell through it again. */
	error = drv_gpu_unregister(node->gpu);
	if (error != 0) {
		drv_xe_outputs_publish(device, node->gpu);
		drv_xe_overlay_publish(device, node->gpu);
		return error;
	}

	device->node = NULL;
	drv_xe_vk_detach(node->vk);
	kern_free(node);

	/* Succeeded: no operation reaches the device any more. */
	return 0;
}

/*
 * Tells the GPU framework that the device failed.
 */
void
drv_xe_node_report_failure(
	struct xe_device *device,
	int error)
{
	struct xe_node *node;

	/* Before the node, nobody is told. */
	node = device->node;
	if (node == NULL || node->gpu == NULL)
		return;

	/* The device refuses new work and keeps what the GPU may reach, so the loss can be published. */
	drv_gpu_report_error(node->gpu, error);
}

/* Asks every context of a session to stop: its scheduling off, its jobs ended with the error. */
static int
xe_stop_begin(
	void *opaque,
	void *private_session,
	int error)
{
	struct xe_device *device;
	struct xe_session *session;
	unsigned index;
	int wake_error;

	device = opaque;
	session = private_session;

	/*
	 * The stop turns each context's scheduling off through the GuC, so
	 * the device is awake until the stop is asked for.  A device that
	 * cannot wake has no GuC to ask: the session still stops, and the
	 * polls report what the contexts did.
	 */
	wake_error = drv_xe_rpm_get(&device->rpm);

	/* The session takes no more work. */
	mutex_lock(&session->lock);

	if (session->stopping == 0U) {
		session->stopping = 1U;
		session->stop_error = error != 0 ? error : EIO;
	}

	mutex_unlock(&session->lock);

	/* A completion a fault cancel left with the driver never reached the GPU: it ends now. */
	drv_xe_job_release_retained(session, session->stop_error);

	/* Each context made so far stops; the polls see it through. */
	for (index = 0U; index < XE_SESSION_ENGINES; index++) {
		if (session->contexts[index] != NULL)
			drv_xe_context_stop(session->contexts[index], session->stop_error);
	}

	/* A user taken is given back. */
	if (wake_error == 0)
		drv_xe_rpm_put(&device->rpm);

	/* Succeeded: the stops are asked for. */
	return 0;
}

/* Reports whether every context of a stopping session has stopped. */
static int
xe_stop_poll(
	void *opaque,
	void *private_session)
{
	struct xe_device *device;
	struct xe_session *session;
	int error;

	device = opaque;
	session = private_session;

	/* A poll may turn a context's scheduling off through the GuC, so the device is awake until it is through. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	error = xe_stop_poll_contexts(session);

	drv_xe_rpm_put(&device->rpm);

	/* Whether the session has stopped. */
	return error;
}

/* Polls each context of a stopping session; EAGAIN while any is still stopping. */
static int
xe_stop_poll_contexts(
	struct xe_session *session)
{
	unsigned index;
	unsigned pending;
	int error;

	pending = 0U;

	for (index = 0U; index < XE_SESSION_ENGINES; index++) {
		if (session->contexts[index] == NULL)
			continue;

		/* Still waiting for the GuC, or for the context's jobs to end. */
		error = drv_xe_context_stop_poll(session->contexts[index]);
		if (error == EAGAIN) {
			pending++;
			continue;
		}

		/* Anything else fails the device. */
		if (error != 0)
			return error;
	}

	if (pending != 0U)
		return EAGAIN;

	/* Succeeded: nothing of the session runs, and every job of it ended. */
	return 0;
}

/* Fails the device: no new work, every context failed, the GPU's memory kept. */
static void
xe_fault(
	void *opaque,
	int error)
{
	struct xe_device *device;

	device = opaque;

	drv_xe_device_fault(device, error != 0 ? error : EIO);
}

/* Resets the device at root's request, or for the first open of a failed device. */
static int
xe_reset(
	void *opaque)
{
	struct xe_device *device;
	int error;

	device = opaque;

	/* The reset runs the GTs' registers and the GuCs' loads, so the device is awake until it is through. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	error = drv_xe_device_reset(device);

	drv_xe_rpm_put(&device->rpm);

	/* The reset's result. */
	return error;
}

/* Fills one piece of one of the driver's reports. */
static int
xe_diagnose(
	void *opaque,
	struct drv_gpu_report *report)
{
	struct xe_device *device;
	int error;

	device = opaque;

	/* The GuC's log and the contexts are read from memory; only the status reads the GuCs' registers. */
	if (report->kind != XE_DIAGNOSE_STATUS)
		return drv_xe_device_diagnose(device, report);

	/* The status reads registers, so the device is awake until it is read. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0)
		return error;

	error = drv_xe_device_diagnose(device, report);

	drv_xe_rpm_put(&device->rpm);

	/* The report's result. */
	return error;
}

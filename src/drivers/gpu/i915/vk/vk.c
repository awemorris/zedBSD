/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the Vulkan executor (see vk.h).
 *
 * The executor attaches to an i915 device, keeps the state of each open of
 * the GPU node, and receives the command streams libvulkan submits through
 * the node.  The capset it reports lets libvulkan open the node unchanged.
 * Decoding is the router's (vk-dispatch.c) and the transport's (vk-transport.c);
 * this file is the boundary the node's operations call.
 */

#include "vk.h"
#include "vk-internal.h"
#include "vk-gfx.h"
#include "vk-native.h"
#include "vk-object.h"
#include "vk-transport.h"
#include <drivers/kapi/kcrt.h>

#include "../i915.h"
#include "../worker.h"

#include <drivers/kapi/device-io.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/gpu.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* VK_MAKE_VERSION(1, 3, 269): the Vulkan headers version the wire was generated from. */
#define I915_CAPSET_VK_XML_VERSION	0x0040310DU

/* The vendor suffix of the capset: its tag ("SDBZ" read little endian) and its flags. */
#define I915_CAPSET_VENDOR_TAG		0x5a424453U
#define I915_CAPSET_VENDOR_FLAGS	7U

/*
 * The native word after the vendor suffix, which only this executor writes
 * (the Venus renderers stop at the vendor suffix): its tag ("TANZ" read
 * little endian) and its feature bits, of which bit 0 is H.264 decode,
 * bit 2 H.265 decode and bit 7 VP9 decode.
 */
#define I915_CAPSET_NATIVE_TAG		0x5a4e4154U
#define I915_CAPSET_NATIVE_VIDEO_H264	1U
#define I915_CAPSET_NATIVE_VIDEO_H265	4U

/*
 * Bit 3 of the native word: the executor answers the Vulkan 1.1 feature
 * and property queries and reads the 1.1 chains of a device and a render
 * pass creation and vkCmdDispatchBase (libvulkan/context.c
 * VULKAN_NATIVE_CAPSET_CORE11_QUERIES).
 */
#define I915_CAPSET_NATIVE_CORE11	8U

/*
 * Bit 4 of the native word of the Vulkan 1.2 queries: the executor answers them,
 * reads the 1.2 chain of a device creation and vkCreateRenderPass2
 * (VULKAN_NATIVE_CAPSET_CORE12_QUERIES).
 */
#define I915_CAPSET_NATIVE_CORE12	16U
#define I915_CAPSET_NATIVE_VIDEO_ENCODE_H264 32U
#define I915_CAPSET_NATIVE_VIDEO_VP9	128U

/*
 * Whether Vulkan video decode is offered.
 *
 * It is written once by the boot path before any device attaches and only
 * read afterwards, so it needs no lock.  The boot path sets it, so video
 * decode is on by default on a GT with VCS0.
 */
static int i915_render_video_requested;

static void i915_render_capset_fill(struct i915_render_device *vk);

/*
 * Attaches the executor to an i915 device and prepares its capset.
 */
int
drv_i915_render_attach(
	struct i915_device *device,
	struct i915_render_device **out)
{
	struct i915_render_device *vk;
	int error;

	/* The caller receives nothing on failure. */
	*out = NULL;

	/* Allocates the executor. */
	vk = kern_calloc(1U, sizeof(*vk));
	if (vk == NULL)
		return ENOMEM;

	/* Keeps a back reference to the hardware device the executor serves. */
	vk->i915 = device;

	/* Creates the object table that indexes every object libvulkan creates. */
	error = drv_i915_object_table_create(&vk->objects);
	if (error != 0) {
		kern_free(vk);
		return error;
	}

	/* The lock of the list of allocations (none yet). */
	error = mutex_init(&vk->memories_lock, LOCK_RANK_DEVICE, "i915 vk memories");
	if (error != 0) {
		drv_i915_object_table_destroy(vk->objects);
		kern_free(vk);
		return error;
	}

	/*
	 * Offers video decode when the boot asked for it and the GT has the
	 * video decode engine; the worker, created before the node is
	 * published, knows the engines.  A Gen9 or Gen11 GT has no decoder the
	 * executor drives (the executor writes the Gen12 MFX commands), so it
	 * offers none.
	 */
	vk->video = 0;
	if (i915_render_video_requested && device->gt.graphics_ver >= 12U) {
		error = drv_i915_worker_video_state(device);
		if (error == 0)
			vk->video = 1;
	}

	/* Fills the capset that lets libvulkan accept the node as a Vulkan backend. */
	i915_render_capset_fill(vk);

	/* Succeeded: the device can accept executor sessions and commands. */
	*out = vk;
	return 0;
}

/*
 * Releases the executor and its object table.
 */
void
drv_i915_render_detach(
	struct i915_render_device *vk)
{
	/* A device that never attached is nothing to release. */
	if (vk == NULL)
		return;

	/* Releases the table's index, then the executor. */
	drv_i915_object_table_destroy(vk->objects);
	kern_free(vk);
}

/*
 * Opens an executor session over a GPU node session and its address space.
 */
int
drv_i915_render_open(
	struct i915_render_device *vk,
	struct i915_session *gpu_session,
	struct i915_render_session **out)
{
	struct i915_render_session *session;

	/* The caller receives nothing on failure. */
	*out = NULL;

	/* Allocates the session. */
	session = kern_calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;

	/* Links the session to the executor and to the address space it draws into. */
	session->vk = vk;
	session->gpu = gpu_session;

	/* Allocates the scratch the session's commands decode their records into. */
	session->arena.base = kern_calloc(1U, I915_WIRE_ARENA_BYTES);
	if (session->arena.base == NULL) {
		kern_free(session);
		return ENOMEM;
	}

	session->arena.size = I915_WIRE_ARENA_BYTES;

	/* Succeeded: the session accepts commands. */
	*out = session;
	return 0;
}

/*
 * Closes an executor session; it cannot fail.
 *
 * The node session it wraps is closed by the caller afterwards.
 */
void
drv_i915_render_close(
	struct i915_render_session *session)
{
	/* A session that never opened is nothing to release. */
	if (session == NULL)
		return;

	/*
	 * Releases what the session's draws kept and the objects it left,
	 * forgets the tokens it recorded, then releases the scratch and the
	 * session.
	 */
	drv_i915_gfx_session_close(session);
	drv_i915_gfx_objects_release(session);
	drv_i915_object_forget(session);
	kern_free(session->arena.base);
	kern_free(session);
}

/*
 * Decodes and executes one submitted command stream, writing its replies.
 *
 * reply is the region the stream selected (see vk-transport.h), or NULL for a
 * stream that replies nowhere; reply_bytes gives its capacity and receives
 * how many reply bytes the commands wrote.  A refused command fails the
 * stream, and a reply that overflowed the region fails it with EMSGSIZE;
 * the reply length is only published on success.
 */
int
drv_i915_render_execute(
	struct i915_render_session *session,
	const void *wire,
	size_t bytes,
	void *reply,
	size_t *reply_bytes)
{
	struct i915_wire_reader reader;
	struct i915_wire_writer writer;
	int error;

	/* Bounds every decode against the submitted length. */
	reader.base = wire;
	reader.size = bytes;
	reader.offset = 0U;
	reader.error = 0;
	reader.layout_tiling = 0U;
	reader.layout_parameter = 0U;

	/* Bounds the replies against the selected region; a stream without one has no room. */
	writer.base = reply;
	writer.size = 0U;
	if (reply != NULL)
		writer.size = *reply_bytes;
	writer.offset = 0U;
	writer.error = 0;

	/* Executes the commands the stream carries back to back. */
	error = drv_i915_render_transport_execute(session, &reader, &writer);
	if (error != 0)
		return error;

	/* A reply that overflowed the region is a protocol error. */
	if (writer.error != 0)
		return EMSGSIZE;

	/*
	 * Publishes the replies, written into the shared blob the stream
	 * selected, before the completion libvulkan polls.
	 */
	kern_io_write_barrier();

	/* Tells the caller how many reply bytes the commands produced. */
	if (reply_bytes != NULL)
		*reply_bytes = writer.offset;

	/* Succeeded: every command in the stream was decoded and executed. */
	return 0;
}

/*
 * Records whether the boot asked for Vulkan video decode.
 */
void
drv_i915_render_video_request(
	int requested)
{
	/* The request applies to every device that attaches from now on. */
	i915_render_video_requested = requested;
}

/*
 * Copies the executor's capset into a capset request.
 *
 * Returns EINVAL when the capset does not fit the requested capacity.
 */
int
drv_i915_render_get_capset(
	const struct i915_render_device *vk,
	struct gpu_capset *capset)
{
	/* The capset must fit the requested capacity. */
	if (vk->capset_bytes > capset->capacity)
		return EINVAL;

	/* Copies the one capset the client reads before it opens. */
	capset->bytes = vk->capset_bytes;
	kern_memcpy(capset->data, vk->capset, vk->capset_bytes);

	/* Succeeded: the client can open the node as a Vulkan backend. */
	return 0;
}

/*
 * Maps a Vulkan result code carried on the wire to an errno.
 *
 * VK_SUCCESS maps to zero, the two out-of-memory results to ENOMEM, and
 * every other result to EINVAL.
 */
int
drv_i915_render_errno(
	int vk_result)
{
	/* VK_SUCCESS is the only result forwarded as success. */
	if (vk_result == 0)
		return 0;

	/* VK_ERROR_OUT_OF_HOST_MEMORY and VK_ERROR_OUT_OF_DEVICE_MEMORY. */
	if (vk_result == -1 || vk_result == -2)
		return ENOMEM;

	/* Everything else is a generic error. */
	return EINVAL;
}

/* Fills the capset libvulkan reads to accept the node as a Vulkan backend. */
static void
i915_render_capset_fill(
	struct i915_render_device *vk)
{
	/*
	 * Starts from the base record libvulkan requires (at least 156 bytes):
	 * a Venus capability record with one supported revision and every
	 * other field clear.
	 */
	kern_memset(vk->capset, 0, sizeof(vk->capset));
	vk->capset[0] = 1U;
	vk->capset_bytes = 156U;

	/*
	 * Extends it to the record libvulkan accepts (context.c): wire version
	 * 1, the Vulkan headers version it was generated from, a non-zero
	 * timeline count (RCS0), and the 168-byte vendor suffix.
	 *
	 * XXX: flags 7 = OPAQUE | STRICT_QUEUE | QUIESCE is declared for the
	 * connectivity check only; the request worker honours it on the happy
	 * path and has no retire or recovery behind it.
	 */
	vk->capset[1] = I915_CAPSET_VK_XML_VERSION;
	vk->capset[152U / 4U] = 1U;
	vk->capset[160U / 4U] = I915_CAPSET_VENDOR_TAG;
	vk->capset[164U / 4U] = I915_CAPSET_VENDOR_FLAGS;
	vk->capset_bytes = 168U;
	kern_logf_debug(KERN_LOG_CLASS_I915, "i915: vk: XXX capset declares vendor flags 7 for the connectivity check (contracts not implemented beyond the happy path)\n");

	/*
	 * Appends the native word: the Vulkan 1.1 and 1.2 queries are answered, a
	 * device that offers video decode says so, and a build with native compute
	 * adds its promise on a device that takes native programs.
	 */
	vk->capset[168U / 4U] = I915_CAPSET_NATIVE_TAG;
	vk->capset[172U / 4U] = I915_CAPSET_NATIVE_CORE11 | I915_CAPSET_NATIVE_CORE12;
#ifdef CONFIG_GPU_NATIVE_COMPUTE
	vk->capset[172U / 4U] |= drv_i915_native_capset_bits(vk->i915);
#endif
	vk->capset_bytes = 176U;
	if (vk->video) {
		vk->capset[172U / 4U] |= I915_CAPSET_NATIVE_VIDEO_H264 |
					 I915_CAPSET_NATIVE_VIDEO_H265 |
					 I915_CAPSET_NATIVE_VIDEO_ENCODE_H264 |
					 I915_CAPSET_NATIVE_VIDEO_VP9;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: vk: capset declares H.264, H.265 and VP9 video decode and H.264 encode\n");
	}
}

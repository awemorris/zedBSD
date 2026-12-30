/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the Vulkan executor (see vk.h).
 *
 * The executor attaches to an xe device, keeps the state of each open of
 * the GPU node, and receives the command streams libvulkan submits through
 * the node.  The capset it reports lets libvulkan open the node unchanged.
 * Decoding is the router's (vk-dispatch.c) and the transport's
 * (vk-transport.c); this file is the boundary the node's operations call.
 *
 * The executor is synchronous: the work a stream asks for has finished on
 * the GPU when the stream's execution returns.
 */

#include "vk.h"
#include "vk-internal.h"
#include "vk-gen.h"
#include "vk-gfx.h"
#include "vk-genxml-3d.h"
#include "vk-object.h"
#include "vk-transport.h"
#include "../compiler/compiler.h"
#include "../xe.h"

#include <kern/device-io.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <uapi/gpu.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* VK_MAKE_VERSION(1, 3, 269): the Vulkan headers version the wire was generated from. */
#define XE_VK_CAPSET_XML_VERSION	0x0040310DU

/*
 * The vendor suffix of the capset: its tag ("SDBZ" read little endian) and
 * its flags, 7 = opaque, strict queue and quiesce: every stream's work has
 * finished when its completion is delivered, so the queue order is the
 * submission order and nothing is left to quiesce.
 */
#define XE_VK_CAPSET_VENDOR_TAG		0x5a424453U
#define XE_VK_CAPSET_VENDOR_FLAGS	7U

/*
 * The native word after the vendor suffix, which only the zedBSD executors
 * write: its tag ("TANZ" read little endian) and its feature bits.  Bit 3:
 * the executor answers the Vulkan 1.1 feature and property queries and
 * reads the 1.1 chains of a device and a render pass creation and
 * vkCmdDispatchBase (libvulkan/context.c VULKAN_NATIVE_CAPSET_CORE11_QUERIES).
 * Bit 4: the same for the Vulkan 1.2 queries, the 1.2 chain of a device
 * creation and vkCreateRenderPass2 (VULKAN_NATIVE_CAPSET_CORE12_QUERIES).
 */
#define XE_VK_CAPSET_NATIVE_TAG		0x5a4e4154U
#define XE_VK_CAPSET_NATIVE_CORE11	8U
#define XE_VK_CAPSET_NATIVE_CORE12	16U

/*
 * The bits of the native word's feature field that tell what video decode the
 * executor answers: H.264 and H.265 decode and H.264 encode (libvulkan/context.c
 * VULKAN_NATIVE_CAPSET_VIDEO_DECODE_H264, _H265 and VULKAN_NATIVE_CAPSET_VIDEO_ENCODE_H264).
 */
#define XE_VK_CAPSET_NATIVE_VIDEO_H264	1U
#define XE_VK_CAPSET_NATIVE_VIDEO_H265	4U
#define XE_VK_CAPSET_NATIVE_VIDEO_ENCODE_H264	32U

static void xe_vk_capset_fill(struct xe_vk_device *vk);

/*
 * Attaches the executor to an xe device and prepares its capset.
 */
int
drv_xe_vk_attach(
	struct xe_device *device,
	struct xe_vk_device **out)
{
	struct xe_vk_device *vk;
	const struct xe_graphics_ip *graphics;
	unsigned graphics_version;
	int urb_error;
	int error;

	/* The caller receives nothing on failure. */
	*out = NULL;

	vk = kern_calloc(1U, sizeof(*vk));
	if (vk == NULL)
		return ENOMEM;

	/* Keeps a back reference to the hardware device the executor serves. */
	vk->xe = device;

	/* Creates the object table that indexes every object libvulkan creates. */
	error = drv_xe_vk_object_table_create(&vk->objects);
	if (error != 0) {
		kern_free(vk);
		return error;
	}

	/* The lock of the list of allocations (none yet). */
	error = mutex_init(&vk->memories_lock, LOCK_RANK_DEVICE, "xe vk memories");
	if (error != 0) {
		drv_xe_vk_object_table_destroy(vk->objects);
		kern_free(vk);
		return error;
	}

	/* Starts with no generation: a device the executor has no tables for keeps these. */
	vk->gen = NULL;
	vk->shader_target = NULL;
	vk->mocs_internal = 0U;
	vk->mocs_external = 0U;
	vk->mocs_uncached = 0U;
	graphics_version = 0U;

	/* Takes the graphics IP the primary GT was found to have; a device without one has no generation. */
	graphics = device->gts[XE_GT_PRIMARY].graphics;
	if (graphics != NULL) {
		graphics_version = graphics->version_x100;

		/* Chooses the table of the generation, and the compiler's target for it. */
		vk->gen = drv_xe_vk_gen(graphics_version);
		if (vk->gen != NULL)
			vk->shader_target = drv_xe_shader_target(graphics_version);

		/* A generation with a table but no compiler target is not served. */
		if (vk->shader_target == NULL)
			vk->gen = NULL;

		/* Takes the MOCS field values (the index shifted left by one) from the IP's description. */
		vk->mocs_internal = (uint32_t)graphics->mocs_internal << 1;
		vk->mocs_external = (uint32_t)graphics->mocs_external << 1;
		vk->mocs_uncached = (uint32_t)graphics->mocs_executor_uncached << 1;
	}

	/* Says why a device has no Vulkan; the node still serves its display. */
	if (vk->gen == NULL) {
		kern_logf("xe: vk: graphics %u.%02u has no command tables; Vulkan is not offered\n",
			  graphics_version / 100U, graphics_version % 100U);
	}

	/*
	 * Offers video decode when the generation writes video commands and
	 * the device has a media GT whose first video decoder the fuses left;
	 * the capset says so, so this comes first.
	 */
	vk->video = 0;
	if (vk->gen != NULL && vk->gen->video != 0 &&
	    device->gts[XE_GT_MEDIA].present != 0U &&
	    (device->gts[XE_GT_MEDIA].engine_mask & XE_ENGINE_BIT(XE_ENGINE_VIDEO0)) != 0U)
		vk->video = 1;

	/* Fills the capset that lets libvulkan accept the node as a Vulkan backend. */
	xe_vk_capset_fill(vk);

	/* Takes the URB's size the draws divide; a GuC that does not give it leaves zero. */
	urb_error = drv_xe_guc_hwconfig_value(device, XE2_HWCONFIG_URB_KB, &vk->urb_kb);
	if (urb_error != 0) {
		kern_logf("xe: vk: the GuC gives no URB size (error %d); draws take the fallback size\n", urb_error);
		vk->urb_kb = 0U;
	}

	/* Succeeded: the device can accept executor sessions and commands. */
	*out = vk;
	return 0;
}

/*
 * Releases the executor and its object table.
 */
void
drv_xe_vk_detach(
	struct xe_vk_device *vk)
{
	/* A device that never attached is nothing to release. */
	if (vk == NULL)
		return;

	drv_xe_vk_object_table_destroy(vk->objects);
	kern_free(vk);
}

/*
 * Opens an executor session over a GPU node session and its address space.
 */
int
drv_xe_vk_open(
	struct xe_vk_device *vk,
	struct xe_session *gpu_session,
	struct xe_vk_session **out)
{
	struct xe_vk_session *session;

	/* The caller receives nothing on failure. */
	*out = NULL;

	session = kern_calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;

	/* Links the session to the executor and to the address space it draws into. */
	session->vk = vk;
	session->gpu = gpu_session;

	/* Allocates the scratch the session's commands decode their records into. */
	session->arena.base = kern_calloc(1U, XE_VK_ARENA_BYTES);
	if (session->arena.base == NULL) {
		kern_free(session);
		return ENOMEM;
	}

	session->arena.size = XE_VK_ARENA_BYTES;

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
drv_xe_vk_close(
	struct xe_vk_session *session)
{
	/* A session that never opened is nothing to release. */
	if (session == NULL)
		return;

	/*
	 * Releases the objects the session's operations shared (every batch
	 * has run to its end) and the objects it left, forgets the tokens it
	 * recorded, then releases the scratch and the session.
	 */
	drv_xe_gfx_session_close(session);
	drv_xe_gfx_objects_release(session);
	drv_xe_vk_object_forget(session);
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
 * the reply length is only published on success.  Returns ENOTSUP when the
 * device's generation has no command tables.
 */
int
drv_xe_vk_execute(
	struct xe_vk_session *session,
	const void *wire,
	size_t bytes,
	void *reply,
	size_t *reply_bytes)
{
	struct i915_wire_reader reader;
	struct i915_wire_writer writer;
	int error;

	/* Refuses a device whose generation has no command tables. */
	if (session->vk->gen == NULL)
		return ENOTSUP;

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
	error = drv_xe_vk_transport_execute(session, &reader, &writer);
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
 * Copies the executor's capset into a capset request.
 *
 * Returns EINVAL when the capset does not fit the requested capacity, and
 * ENOTSUP when the device's generation has no command tables.
 */
int
drv_xe_vk_get_capset(
	const struct xe_vk_device *vk,
	struct gpu_capset *capset)
{
	/* Refuses a device whose generation has no executor: libvulkan does not take the node as a Vulkan backend. */
	if (vk->gen == NULL)
		return ENOTSUP;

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
drv_xe_vk_errno(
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
xe_vk_capset_fill(
	struct xe_vk_device *vk)
{
	/*
	 * Starts from the base record libvulkan requires (at least 156 bytes):
	 * a Venus capability record with one supported revision and every
	 * other field clear.
	 */
	kern_memset(vk->capset, 0, sizeof(vk->capset));
	vk->capset[0] = 1U;

	/*
	 * Extends it to the record libvulkan accepts (context.c): wire version
	 * 1, the Vulkan headers version it was generated from, a non-zero
	 * timeline count (the render engine), and the 168-byte vendor suffix.
	 */
	vk->capset[1] = XE_VK_CAPSET_XML_VERSION;
	vk->capset[152U / 4U] = 1U;
	vk->capset[160U / 4U] = XE_VK_CAPSET_VENDOR_TAG;
	vk->capset[164U / 4U] = XE_VK_CAPSET_VENDOR_FLAGS;

	/* Appends the native word: the Vulkan 1.1 and 1.2 queries are answered. */
	vk->capset[168U / 4U] = XE_VK_CAPSET_NATIVE_TAG;
	vk->capset[172U / 4U] = XE_VK_CAPSET_NATIVE_CORE11 | XE_VK_CAPSET_NATIVE_CORE12;

	/* A device that offers video says so: H.264 and H.265 decode and H.264 encode. */
	if (vk->video != 0) {
		vk->capset[172U / 4U] |= XE_VK_CAPSET_NATIVE_VIDEO_H264 |
					 XE_VK_CAPSET_NATIVE_VIDEO_H265 |
					 XE_VK_CAPSET_NATIVE_VIDEO_ENCODE_H264;
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: vk: capset declares H.264 and H.265 video decode and H.264 encode\n");
	}
	vk->capset_bytes = 176U;
}

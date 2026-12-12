/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the Vulkan executor, as the GPU node's operations use it.
 *
 * The executor attaches to a device before its node is published, opens a
 * session for each open of the node, executes the Vulkan command streams
 * the sessions submit, reports the capset, and learns which blob is the
 * storage of which device memory allocation.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_H
#define DRIVERS_GPU_XE_VK_VK_H

#include <stddef.h>
#include <stdint.h>

struct gpu_capset;
struct xe_device;
struct xe_session;
struct xe_user_object;
struct xe_vk_device;
struct xe_vk_session;

int drv_xe_vk_attach(struct xe_device *device, struct xe_vk_device **out);
void drv_xe_vk_detach(struct xe_vk_device *vk);
int drv_xe_vk_open(struct xe_vk_device *vk, struct xe_session *gpu_session, struct xe_vk_session **out);
void drv_xe_vk_close(struct xe_vk_session *session);
int drv_xe_vk_execute(struct xe_vk_session *session, const void *wire, size_t bytes, void *reply, size_t *reply_bytes);
int drv_xe_vk_get_capset(const struct xe_vk_device *vk, struct gpu_capset *capset);

/*
 * Resolves the reply region a command stream selects up front (see
 * vk-transport.h): the CPU view of a session blob from the selected
 * offset, with its room in capacity, or NULL.
 */
void *drv_xe_vk_transport_reply(struct xe_session *session, const void *wire, uint32_t bytes, size_t *capacity);

/*
 * The blob libvulkan exports for a device memory allocation names it by
 * blob_id, and that blob is the allocation's storage; attach reports
 * ENOENT when no allocation has that identity.  Before the blob is made,
 * write_combine tells whether the allocation is of the uncached memory
 * type (0 for any other, and for a blob_id no allocation has), so the
 * blob is mapped as the type says.  The memory part of the executor
 * defines all three.
 */
void drv_xe_vk_blob_write_combine(struct xe_vk_device *vk, struct xe_session *gpu, uint64_t blob_id, unsigned *write_combine);
int drv_xe_vk_blob_attach(struct xe_vk_device *vk, struct xe_session *gpu, uint64_t blob_id, struct xe_user_object *object);
void drv_xe_vk_blob_detach(struct xe_vk_device *vk, struct xe_user_object *object);

/*
 * Describes an exported NV12 picture by the picture the executor bound to
 * the allocation whose storage the blob is: Tile4 or linear rows, its
 * pitch, offset and CbCr offset (vk-memory.c).  ENOENT without such a
 * picture, EINVAL when it is not the one described or there are several.
 */
struct gpu_image_descriptor;
int drv_xe_render_describe_nv12(struct xe_vk_device *vk, struct xe_user_object *object, struct gpu_image_descriptor *image);

#endif

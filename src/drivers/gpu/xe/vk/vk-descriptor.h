/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's descriptor set layouts, pools and sets.
 *
 * A set is a small host object that records, per binding and array element,
 * the image view and the sampler a draw samples or the buffer range it
 * reads.  A pool bounds nothing.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_DESCRIPTOR_H
#define DRIVERS_GPU_XE_VK_VK_DESCRIPTOR_H

struct xe_vk_session;
struct i915_wire_reader;
struct i915_wire_writer;

int drv_xe_gfx_create_dsl(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_create_dpool(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_allocate_dsets(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);

/* Destroys a descriptor pool with its sets (vkDestroyDescriptorPool), or frees one whose identity is withdrawn. */
int drv_xe_gfx_destroy_dpool(struct xe_vk_session *session, struct i915_wire_reader *reader);
void drv_xe_gfx_dpool_free(struct xe_vk_session *session, void *pool);
int drv_xe_gfx_reset_dpool(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_free_dsets(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_update_dsets(struct xe_vk_session *session, struct i915_wire_reader *reader);

#endif

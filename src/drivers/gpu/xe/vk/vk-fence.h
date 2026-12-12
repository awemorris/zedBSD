/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Vulkan fences (see vk-fence.c).
 */

#ifndef DRIVERS_GPU_XE_VK_VK_FENCE_H
#define DRIVERS_GPU_XE_VK_VK_FENCE_H

#include <stdint.h>

struct xe_vk_session;
struct xe_vk_fence;
struct i915_wire_reader;
struct i915_wire_writer;

int drv_xe_vk_fence_dispatch(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
void drv_xe_fence_signal(struct xe_vk_fence *fence);
void drv_xe_fence_free(struct xe_vk_fence *fence);

#endif

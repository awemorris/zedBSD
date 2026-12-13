/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instance, physical-device, device and queue commands of the Vulkan
 * executor.
 *
 * What is reported is one Xe2 device: two memory types that are both
 * device-local and host-coherent (the GPU shares the system's memory), one
 * cached and one uncached on the CPU, and one queue family of one graphics
 * queue on the render engine.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_INSTANCE_H
#define DRIVERS_GPU_XE_VK_VK_INSTANCE_H

#include "vk-internal.h"

#include <stdint.h>

uint32_t drv_xe_vk_queue_family(struct xe_vk_session *session, uint64_t identity);
int drv_xe_vk_instance_dispatch(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct i915_wire_writer *reply, int *handled);

#endif

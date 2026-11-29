/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a session's objects let go of when one of them is destroyed.
 *
 * The executor's objects name each other by pointer: a view its image, a
 * buffer view its buffer, a descriptor set its views, samplers, buffers and
 * buffer views, a framebuffer its views, and a command buffer's recorded
 * operations their buffers, images, sets, pipelines, passes, framebuffers
 * and query pools.  Vulkan lets an application destroy an object that a
 * set, a framebuffer or a command buffer not pending still names (the
 * holder becomes invalid), and the kernel must not read a freed record
 * through such a holder: before an object is freed, what names it lets go
 * of it.  A view whose image is destroyed keeps no image and is
 * let go of as if it were destroyed too; a command buffer that recorded the
 * object loses its operations and is not run (vk-forget.c, vk-command.c).
 */

#ifndef DRIVERS_GPU_I915_VK_VK_FORGET_H
#define DRIVERS_GPU_I915_VK_VK_FORGET_H

#include "vk-gfx.h"
#include "vk-internal.h"

void drv_i915_gfx_forget(struct i915_render_session *session, enum i915_vk_object_kind kind, void *object);
int drv_i915_gfx_op_names(const struct i915_gfx_op *op, const void *object);
unsigned drv_i915_gfx_command_forget(struct i915_render_session *session, const void *object);
struct i915_gfx_view *drv_i915_gfx_view_lookup(struct i915_render_session *session, uint64_t identity);

#endif

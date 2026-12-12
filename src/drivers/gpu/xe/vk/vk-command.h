/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Command pools, command buffers, recording and vkQueueSubmit of the
 * executor's graphics path.
 *
 * A recording command arrives as [opcode][0][command buffer][arguments]
 * (libvulkan commands.c command_record_begin); what it says is kept as one
 * entry of the command buffer's operation list (vk-gfx.h).
 *
 * vkQueueSubmit walks the operation lists in order and appends every
 * operation to the submission's batch, which runs to its end before it
 * replies; the operations of images, passes, draws and queries are
 * vk-command-gfx.c's.  The fence of the submission is signalled when
 * vkQueueSubmit replies.
 * XXX: a synchronous submit: no overlap between the CPU and the GPU.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_COMMAND_H
#define DRIVERS_GPU_XE_VK_VK_COMMAND_H

#include <stdint.h>

struct xe_gfx_cmdpool;
struct xe_gfx_draw_state;
struct xe_gfx_op;
struct xe_vk_session;
struct i915_wire_reader;
struct i915_wire_writer;

int drv_xe_gfx_rec_dispatch(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct i915_wire_writer *reply, int *handled);

/* Runs a recorded operation of an image, a render pass, a draw or a query (vk-command-gfx.c). */
int drv_xe_gfx_command_graphics(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);

/* Frees a command pool whose identity is withdrawn, with its buffers. */
void drv_xe_gfx_command_pool_free(struct xe_vk_session *session, struct xe_gfx_cmdpool *pool);

#endif

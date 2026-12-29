/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute kernels (VK_ZEDBSD_native_compute): programs that are
 * already Gen12 machine code, made into compute pipelines and dispatched
 * without being compiled or read.  The records are those of
 * <uapi/gpu-native.h>; a build with CONFIG_GPU_NATIVE_COMPUTE has this
 * part, and a device it does not support refuses every command of it.
 */

#ifndef DRIVERS_GPU_I915_VK_VK_NATIVE_H
#define DRIVERS_GPU_I915_VK_VK_NATIVE_H

#include <stdint.h>

struct i915_device;
struct i915_gfx_draw_state;
struct i915_gfx_op;
struct i915_render_session;
struct i915_wire_reader;
struct i915_wire_writer;

/* The bits of the capset's native word a device adds for native programs: none when it takes none. */
uint32_t drv_i915_native_capset_bits(const struct i915_device *device);

/* The queries and the pipeline creation of native programs; `handled` is cleared for any other opcode. */
int drv_i915_native_obj_dispatch(struct i915_render_session *session, uint32_t opcode, struct i915_wire_reader *reader, struct i915_wire_writer *reply, int *handled);

struct i915_shader_binary;

/* Reads a recorded native dispatch into an operation, and runs one (vk-command.c). */
int drv_i915_native_record(struct i915_render_session *session, struct i915_wire_reader *reader, struct i915_gfx_op *op);
int drv_i915_native_execute(struct i915_render_session *session, const struct i915_gfx_draw_state *state, const struct i915_gfx_op *op);

/* Builds the Gen12 compute kernel that zeroes shared local memory and thread registers. */
int drv_i915_native_build_clear_kernel(struct i915_shader_binary **result);

#endif

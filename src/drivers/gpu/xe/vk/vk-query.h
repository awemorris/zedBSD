/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Occlusion and timestamp query pools.
 *
 * A pool is a session object of counters the GPU writes with post-sync
 * PIPE_CONTROLs and the CPU reads once the batch has run (the executor is
 * synchronous, so a submission has run before its reply).
 */

#ifndef DRIVERS_GPU_XE_VK_VK_QUERY_H
#define DRIVERS_GPU_XE_VK_VK_QUERY_H

#include <stdint.h>

struct i915_wire_reader;
struct i915_wire_writer;
struct xe_gfx_op;
struct xe_gfx_query_pool;
struct xe_vk_session;

int drv_xe_gfx_query_pool_create(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_query_pool_destroy(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int drv_xe_gfx_query_pool_results(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
void drv_xe_gfx_query_pool_free(struct xe_vk_session *session, struct xe_gfx_query_pool *pool);
int drv_xe_gfx_query_execute(struct xe_vk_session *session, const struct xe_gfx_op *op);
int drv_xe_gfx_query_copy(struct xe_vk_session *session, const struct xe_gfx_op *op);

#endif

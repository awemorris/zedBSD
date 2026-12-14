/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Occlusion, timestamp, result status and encode feedback query pools.
 *
 * A pool is a session object of counters the GPU writes with post-sync
 * PIPE_CONTROLs and the CPU reads once the batch has run (the executor is
 * synchronous, so a submission has run before its reply).  A result status
 * pool, offered on a device with video decode, holds the status the video
 * commands end their queries with.  An encode feedback pool
 * (XE_VIDEO_QUERY_ENCODE_FEEDBACK of vk-video-wire.h), offered on the same
 * device, holds what an encode wrote: for each query the values its
 * create's VkQueryPoolVideoEncodeFeedbackCreateInfoKHR asked for, in the
 * order of their flag bits (the bitstream offset, the bytes written,
 * whether the encoder overrode a parameter), written on the CPU when the
 * encode has run.  Its create without that structure, or with no flag,
 * is refused as a pool of a type the device does not offer.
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

/*
 * Finds a result status pool by its wire identity: 0 and the pool in
 * `*out`, EINVAL for a pool of another type, ENOENT for none (`*out` is
 * NULL unless 0 is returned).
 */
int drv_xe_gfx_query_status_pool(struct xe_vk_session *session, uint64_t pool, struct xe_gfx_query_pool **out);

/*
 * Tells whether `count` queries from `first` lie within a pool: 0 when
 * they do, EINVAL when they run past it or the pool is NULL.  (Zero is
 * the inside, unlike a Boolean "in range".)
 */
int drv_xe_gfx_query_in_range(const struct xe_gfx_query_pool *pool, uint32_t first, uint32_t count);

/*
 * Ends one result status query on the CPU with `status`
 * (VkQueryResultStatusKHR) and makes it available.  A pool that is not a
 * result status pool, or a query past it, is left as it is.
 */
void drv_xe_gfx_query_status_end(struct xe_gfx_query_pool *pool, uint32_t query, int32_t status);

/*
 * Tells whether a pool a recorded query operation names is a result status
 * pool (VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR), for a video submission,
 * which holds the pool by pointer, not by identity.
 *
 * Input: `pool` is the pool of a query operation, or NULL.
 * Output: 1 for a result status pool, 0 for any other pool or NULL.
 * Preconditions: the pool is live: a pool's destroy forgets every
 * command buffer that names it, and the submission refuses a forgotten
 * command buffer before it runs.  It reads only the pool's type.
 */
int drv_xe_gfx_query_pool_is_status(const struct xe_gfx_query_pool *pool);

/*
 * Tells whether a pool a recorded query operation names is an encode
 * feedback pool (VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR), for a video
 * submission.
 *
 * Input: `pool` is the pool of a query operation, or NULL.
 * Output: 1 for an encode feedback pool, 0 for any other pool or NULL.
 * Preconditions: as drv_xe_gfx_query_pool_is_status().  It reads only the
 * pool's type.
 * Errors: none.
 * References: Vulkan 1.3 specification with VK_KHR_video_encode_queue,
 * Video Encode Feedback Queries.
 * Untrusted input: none (the pool is the executor's).
 */
int drv_xe_gfx_query_pool_is_feedback(const struct xe_gfx_query_pool *pool);

/*
 * Ends one encode feedback query on the CPU and makes it available.
 *
 * Input: `pool` is an encode feedback pool, or any pool or NULL (then
 * nothing is done); `query` the query; `offset` the bitstream's offset
 * from the encode's dstBufferOffset (0: the encoder writes from the
 * start of the range); `bytes` the bytes the encode wrote; `overrides` 1
 * when the encoder overrode a parameter, else 0.
 *
 * Output: the query's values, each as the pool's results give it, are
 * those of the flags the pool was created with, in the order of the flag
 * bits; the query is available.  A query past the pool, or a pool of
 * another type, is left as it is.
 *
 * Preconditions: the pool is live (as drv_xe_gfx_query_pool_is_status()
 * says) and the encode it ends has run.
 *
 * Errors: none.
 *
 * References: Vulkan 1.3 specification with VK_KHR_video_encode_queue,
 * VkVideoEncodeFeedbackFlagBitsKHR and vkGetQueryPoolResults.
 *
 * Untrusted input: `query` comes from the program's recording and is
 * checked against the pool's count.
 */
void drv_xe_gfx_query_feedback_end(struct xe_gfx_query_pool *pool, uint32_t query, uint64_t offset, uint64_t bytes, uint32_t overrides);

#endif

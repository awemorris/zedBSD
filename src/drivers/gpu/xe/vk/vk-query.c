/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Occlusion, timestamp, result status and encode feedback query pools (see
 * vk-query.h).
 *
 * A pool is a session object of its queries' counters: query q has the
 * pixel pipe's depth count at its begin at byte 16 q and at its end at
 * 16 q + 8, and its availability word at 16 count + 8 q.  vkCmdBeginQuery
 * and vkCmdEndQuery write the depth count with a post-sync PIPE_CONTROL;
 * the end then writes the availability, and vkCmdResetQueryPool clears
 * it.  A timestamp pool has the same layout: vkCmdWriteTimestamp writes
 * the GPU's timestamp at 16 q + 8 once what came before it has run, the
 * word at 16 q stays zero, and the availability follows.  A submission has
 * run to its end before vkQueueSubmit replies, so vkGetQueryPoolResults
 * reads the counters on the CPU; vkCmdCopyQueryPoolResults runs what the
 * batch holds, then copies the results into the buffer on the CPU.  The
 * counters' object is cached and coherent, so the CPU reads what the GPU
 * wrote without a flush.  A result status pool of a device with video
 * decode has the same layout: the status of a query is written on the CPU
 * as the end's word (the begin's stays zero), then the availability, and a
 * reset clears both on the CPU.  An encode feedback pool of such a device
 * holds, for each query, four words: the bitstream offset, the bytes
 * written, whether the encoder overrode a parameter and the availability,
 * all written on the CPU when the encode has run; a reset clears them on
 * the CPU.  Its results are the words of the feedback its create asked for,
 * in the order of the flag bits, then the availability and the result
 * status when the call asks for them.  XXX: pipeline statistics pools are
 * refused.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_query.c
 * (emit_ps_depth_count(), emit_query_pc_availability(), the timestamp
 * write of genX(CmdWriteTimestamp2)).
 */

#include "vk-query.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-batch.h"
#include "vk-forget.h"
#include "vk-genxml.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk-session.h"
#include "vk-video-wire.h"
#include "../session.h"

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* VK_QUERY_TYPE_OCCLUSION, VK_QUERY_TYPE_TIMESTAMP and VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR. */
#define XE_VK_QUERY_TYPE_OCCLUSION	0U
#define XE_VK_QUERY_TYPE_TIMESTAMP	2U
#define XE_VK_QUERY_TYPE_RESULT_STATUS	1000023000U

/* VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR. */
#define XE_VK_QUERY_TYPE_ENCODE_FEEDBACK	XE_VIDEO_QUERY_ENCODE_FEEDBACK

/*
 * The result flags vkGetQueryPoolResults and vkCmdCopyQueryPoolResults take:
 * 64-bit words, with availability, partial, and with the result status.
 */
#define XE_VK_QUERY_RESULT_64		1U
#define XE_VK_QUERY_RESULT_AVAILABILITY	4U
#define XE_VK_QUERY_RESULT_PARTIAL	8U
#define XE_VK_QUERY_RESULT_WITH_STATUS	0x10U

/* The feedback flags an encode feedback pool may ask for, and the ones a pool must have one of. */
#define XE_VK_QUERY_FEEDBACK_ALL	(XE_VIDEO_FEEDBACK_OFFSET | XE_VIDEO_FEEDBACK_BYTES | XE_VIDEO_FEEDBACK_OVERRIDES)
#define XE_VK_QUERY_FEEDBACK_NEEDED	(XE_VIDEO_FEEDBACK_OFFSET | XE_VIDEO_FEEDBACK_BYTES)

/* The bytes of one encode feedback query's words, and the most bytes one result record takes (3 values, availability, status). */
#define XE_VK_QUERY_FEEDBACK_BYTES	32U
#define XE_VK_QUERY_RECORD_MAX		40U

/* VK_SUCCESS, VK_NOT_READY and VK_ERROR_INITIALIZATION_FAILED on the wire. */
#define XE_VK_QUERY_VK_SUCCESS		0U
#define XE_VK_QUERY_VK_NOT_READY	1U
#define XE_VK_QUERY_VK_FAILED		((uint32_t)-3)

/* The most queries one pool holds, and the most bytes one vkGetQueryPoolResults replies. */
#define XE_VK_QUERY_MAX			4096U
#define XE_VK_QUERY_REPLY_MAX		65536U

/* The bytes of one query's counters: the begin and end words, and the availability word. */
#define XE_VK_QUERY_BYTES		24U

/*
 * One occlusion, timestamp or result status query pool.
 *
 * The object table owns it from vkCreateQueryPool to vkDestroyQueryPool.
 */
struct xe_gfx_query_pool {
	/* The session object of the counters, how many queries it holds, and its type (XE_VK_QUERY_TYPE_*). */
	struct xe_user_object *object;
	uint32_t count;
	uint32_t type;

	/* An encode feedback pool's feedback flags (XE_VIDEO_FEEDBACK_*), 0 for any other. */
	uint32_t feedback_flags;
};

static void xe_query_status_reset(struct xe_gfx_query_pool *pool, uint32_t first, uint32_t count);
static void xe_query_feedback_reset(struct xe_gfx_query_pool *pool, uint32_t first, uint32_t count);
static void xe_query_feedback_record(const struct xe_gfx_query_pool *pool, uint32_t query, uint32_t flags, uint32_t width, uint8_t *data);
static uint32_t xe_query_bits(uint32_t value);
static int xe_query_check_kind(const struct xe_gfx_query_pool *pool, const struct xe_gfx_op *op);
static void xe_query_emit(struct xe_gfx_batch *batch, uint32_t flags, uint64_t address, uint64_t data);
static void xe_query_reply_zeros(struct i915_wire_writer *reply, const uint8_t *zeros, uint64_t bytes);

/*
 * vkCreateQueryPool: [device][present][sType][pNext]{[sType][pNext][flags]}
 * [flags][queryType][queryCount][pipelineStatistics][pAllocator][present]
 * [wire_id] -> [result]{[present][identity]}.
 *
 * Only an occlusion or a timestamp pool, or a result status pool or an
 * encode feedback pool (whose create chains the feedback flags) of a device
 * with video, of 1 to XE_VK_QUERY_MAX queries is made; any other is answered
 * with a failed result.
 */
int
drv_xe_gfx_query_pool_create(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_query_pool *pool;
	i915_vk_handle handle;
	uint64_t next_present;
	uint64_t nested_present;
	uint64_t bytes;
	uint32_t type;
	uint32_t count;
	uint32_t chain_type;
	uint32_t feedback_flags;
	int supported;
	int error;

	/* Decodes the type, the count and the identity; a chained structure is read, and its flags kept when it is the feedback's. */
	(void)drv_i915_wire_read_handle(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	next_present = drv_i915_wire_read_u64(reader);
	chain_type = 0U;
	nested_present = 0U;
	feedback_flags = 0U;
	if (next_present != 0U) {
		chain_type = drv_i915_wire_read_u32(reader);
		nested_present = drv_i915_wire_read_u64(reader);
		feedback_flags = drv_i915_wire_read_u32(reader);
	}
	(void)drv_i915_wire_read_u32(reader);
	type = drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	handle = drv_i915_wire_read_handle(reader);
	if (reader->error != 0)
		return EINVAL;

	/* A feedback pool's chained structure ends the chain; one that goes on has bytes this reader cannot walk. */
	if (type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK && nested_present != 0U) {
		reader->error = 1;
		return EINVAL;
	}

	/* Only the feedback structure's flags count, and only when they are ones the encoder can fill. */
	if (type != XE_VK_QUERY_TYPE_ENCODE_FEEDBACK ||
	    chain_type != XE_VIDEO_TYPE_ENCODE_FEEDBACK_POOL ||
	    (feedback_flags & ~XE_VK_QUERY_FEEDBACK_ALL) != 0U ||
	    (feedback_flags & XE_VK_QUERY_FEEDBACK_NEEDED) == 0U)
		feedback_flags = 0U;

	/* Refuses a pool of another type (a result status pool without video decode too), and one of no or too many queries. */
	error = 0;
	supported = 0;
	if (type == XE_VK_QUERY_TYPE_OCCLUSION || type == XE_VK_QUERY_TYPE_TIMESTAMP)
		supported = 1;
	if (type == XE_VK_QUERY_TYPE_RESULT_STATUS && session->vk->video != 0)
		supported = 1;
	if (type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK && session->vk->video != 0 && feedback_flags != 0U)
		supported = 1;
	if (supported == 0) {
		error = ENOTSUP;
	} else if (count == 0U || count > XE_VK_QUERY_MAX) {
		error = ENOTSUP;
	}

	/* Says which pool was refused. */
	if (error != 0) {
		kern_logf("xe: vk: XXX vkCreateQueryPool refused: type %u, %u queries\n", type, count);
		drv_i915_wire_reply_u32(reply, XE_VK_QUERY_VK_FAILED);
		return 0;
	}

	/* Allocates the pool's record. */
	pool = kern_calloc(1U, sizeof(*pool));
	if (pool == NULL) {
		drv_i915_wire_reply_u32(reply, XE_VK_QUERY_VK_FAILED);
		return 0;
	}

	/* Makes the counters' object, which starts zero: every query unavailable. */
	pool->count = count;
	pool->type = type;
	pool->feedback_flags = feedback_flags;
	bytes = (uint64_t)count * XE_VK_QUERY_BYTES;
	if (type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK)
		bytes = (uint64_t)count * XE_VK_QUERY_FEEDBACK_BYTES;
	bytes = (bytes + 4095U) & ~(uint64_t)4095U;
	error = drv_xe_gfx_object_create(session, bytes, &pool->object);
	if (error == 0)
		error = drv_xe_vk_object_insert(session, XE_VK_OBJ_QUERY_POOL, handle, pool);

	/* A failed create frees what it made and is reported on the wire. */
	if (error != 0) {
		drv_xe_gfx_query_pool_free(session, pool);
		drv_i915_wire_reply_u32(reply, XE_VK_QUERY_VK_FAILED);
		return 0;
	}

	/* Replies with success, the present flag and the identity. */
	drv_i915_wire_reply_u32(reply, XE_VK_QUERY_VK_SUCCESS);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, handle);

	/* Succeeded: the pool exists. */
	return 0;
}

/*
 * vkDestroyQueryPool: [device][pool][pAllocator present]; the reply is the
 * echoed opcode alone.  An unknown pool is ignored.
 */
int
drv_xe_gfx_query_pool_destroy(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_query_pool *pool;
	i915_vk_handle handle;

	UNUSED_PARAMETER(reply);

	/* Decodes the pool identity. */
	(void)drv_i915_wire_read_handle(reader);
	handle = drv_i915_wire_read_handle(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Unpublishes the pool, lets the command buffers that recorded it go of it, and frees it. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, handle);
	if (pool != NULL) {
		drv_xe_vk_object_remove(session, XE_VK_OBJ_QUERY_POOL, handle);
		drv_xe_gfx_forget(session, XE_VK_OBJ_QUERY_POOL, pool);
		drv_xe_gfx_query_pool_free(session, pool);
	}

	/* Succeeded: the pool is gone. */
	return 0;
}

/*
 * vkGetQueryPoolResults: [device][pool][first][count][dataSize][bytes]
 * [stride][flags] -> [result][bytes]{bytes}.
 *
 * Each query's record is its value (end less begin) and, with
 * WITH_AVAILABILITY, its availability, in words of 4 or 8 bytes
 * (RESULT_64), `stride` apart.  The result is VK_NOT_READY when a query of
 * the range is not available.  An encode feedback pool's record is its
 * feedback words in the order of their flag bits, then the availability when
 * asked for, then, when WITH_STATUS is asked for, the result status
 * (VkQueryResultStatusKHR): 0 for a query not available, ERROR for one that
 * ended with no bytes written (an encode that was skipped) and COMPLETE for
 * the others.
 */
int
drv_xe_gfx_query_pool_results(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_query_pool *pool;
	const uint64_t *counters;
	i915_vk_handle handle;
	uint64_t bytes;
	uint64_t stride;
	uint64_t record;
	uint64_t value;
	uint64_t available;
	uint64_t written;
	uint64_t end;
	uint32_t first;
	uint32_t count;
	uint32_t flags;
	uint32_t width;
	uint32_t query;
	uint32_t result;
	int refused;
	int feedback;
	uint8_t data[XE_VK_QUERY_RECORD_MAX];
	uint8_t zeros[64];

	/* Decodes the range, the size, the stride and the flags. */
	(void)drv_i915_wire_read_handle(reader);
	handle = drv_i915_wire_read_handle(reader);
	first = drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	bytes = drv_i915_wire_read_u64(reader);
	stride = drv_i915_wire_read_u64(reader);
	flags = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* A record is one word, and the availability with it, of four or eight bytes. */
	width = 4U;
	if ((flags & XE_VK_QUERY_RESULT_64) != 0U)
		width = 8U;
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, handle);
	record = width;
	if (pool != NULL && pool->type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK) {
		record = (uint64_t)width * xe_query_bits(pool->feedback_flags);
		if ((flags & XE_VK_QUERY_RESULT_WITH_STATUS) != 0U)
			record += width;
	}
	if ((flags & XE_VK_QUERY_RESULT_AVAILABILITY) != 0U)
		record += width;

	/*
	 * Refuses an unknown pool, a range past it, and records that do not fit
	 * the reply.  A stride past the data with a second record is refused
	 * before the product below, which such a stride would wrap.
	 */
	refused = 0;
	if (pool == NULL) {
		refused = 1;
	} else if (first > pool->count || count > pool->count - first) {
		refused = 1;
	} else if (bytes > XE_VK_QUERY_REPLY_MAX || stride < record) {
		refused = 1;
	} else if (count > 1U && stride > bytes) {
		refused = 1;
	} else if (count != 0U && (uint64_t)(count - 1U) * stride + record > bytes) {
		refused = 1;
	}

	/* Answers a refused read with a failed result and no bytes. */
	if (refused != 0) {
		drv_i915_wire_reply_u32(reply, XE_VK_QUERY_VK_FAILED);
		drv_i915_wire_reply_u64(reply, 0U);
		return 0;
	}

	/* The result: NOT_READY when any query of the range is unavailable. */
	counters = pool->object->address;
	feedback = pool->type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK;
	result = XE_VK_QUERY_VK_SUCCESS;
	for (query = first; query < first + count; query++) {
		if (feedback != 0 && counters[4U * query + 3U] == 0U)
			result = XE_VK_QUERY_VK_NOT_READY;
		if (feedback == 0 && counters[2U * pool->count + query] == 0U)
			result = XE_VK_QUERY_VK_NOT_READY;
	}
	drv_i915_wire_reply_u32(reply, result);
	drv_i915_wire_reply_u64(reply, bytes);

	/* Each record at its stride, then zeros to the end of its stride and of the reply. */
	written = 0U;
	kern_memset(zeros, 0, sizeof(zeros));
	for (query = 0U; query < count; query++) {
		/* The record's words, little-endian: the value and the availability, or the feedback's. */
		kern_memset(data, 0, sizeof(data));
		if (feedback != 0) {
			xe_query_feedback_record(pool, first + query, flags, width, data);
		} else {
			value = counters[2U * (first + query) + 1U] - counters[2U * (first + query)];
			available = counters[2U * pool->count + first + query];
			kern_memcpy(data, &value, width);
			kern_memcpy(data + width, &available, width);
		}
		drv_i915_wire_reply_bytes(reply, data, (size_t)record);
		written += record;

		/* The padding up to the next record, or to the end of the reply. */
		end = written - record + stride;
		if (end > bytes)
			end = bytes;
		xe_query_reply_zeros(reply, zeros, end - written);
		written = end;
	}

	/* Anything past the last record is zeros. */
	xe_query_reply_zeros(reply, zeros, bytes - written);

	/* Succeeded: the records are written. */
	return 0;
}

/*
 * Frees a query pool and its counters' object.
 */
void
drv_xe_gfx_query_pool_free(
	struct xe_vk_session *session,
	struct xe_gfx_query_pool *pool)
{
	/* A missing pool has nothing to free. */
	if (pool == NULL)
		return;

	/* The counters' object, then the record. */
	if (pool->object != NULL)
		drv_xe_gfx_object_destroy(session, pool->object);
	kern_free(pool);
}

/*
 * Writes one recorded query command into the batch.
 *
 * A begin or an end writes the depth count after the draws before it; a
 * timestamp write writes the timestamp once everything before it has run;
 * an end or a timestamp then makes the query available, and a reset makes
 * each query of its range unavailable.  Returns EINVAL for a query past
 * its pool or a command of the wrong kind for the pool, or what taking the
 * batch reports.  A result status or an encode feedback pool is reset on the
 * CPU and takes no other command.
 */
int
drv_xe_gfx_query_execute(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_query_pool *pool;
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	uint64_t va;
	uint32_t query;
	uint32_t available;
	int error;

	/* Refuses a query past its pool. */
	pool = op->u.query.pool;
	if (pool == NULL)
		return EINVAL;
	if (op->u.query.first > pool->count || op->u.query.count > pool->count - op->u.query.first)
		return EINVAL;

	/*
	 * A result status pool and an encode feedback pool are reset on the
	 * CPU, in the order of the operations; their begin, end and timestamp
	 * write break the API's rules (the submission is lost).
	 */
	if (pool->type == XE_VK_QUERY_TYPE_RESULT_STATUS || pool->type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK) {
		if (op->kind != XE_GFX_OP_QUERY_RESET) {
			kern_logf("xe: vk: result status or encode feedback query begun, ended or timestamped\n");
			return EIO;
		}
		if (pool->type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK)
			xe_query_feedback_reset(pool, op->u.query.first, op->u.query.count);
		else
			xe_query_status_reset(pool, op->u.query.first, op->u.query.count);
		return 0;
	}

	/* Refuses a timestamp into an occlusion pool, and a begin or an end into a timestamp pool. */
	error = xe_query_check_kind(pool, op);
	if (error != 0)
		return error;

	/* Takes the session's objects and room in the batch. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	error = drv_xe_gfx_op_begin(session, work, &space);
	if (error != 0)
		return error;

	/* A timestamp is written once everything before it has run, where an end's count goes. */
	query = op->u.query.first;
	if (op->kind == XE_GFX_OP_WRITE_TIMESTAMP) {
		va = pool->object->gpu_address + 16U * (uint64_t)query + 8U;
		xe_query_emit(space.batch, XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_WRITE_TIMESTAMP, va, 0U);
	}

	/* A begin or an end writes the depth count once the draws before it are past depth. */
	if (op->kind == XE_GFX_OP_QUERY_BEGIN || op->kind == XE_GFX_OP_QUERY_END) {
		va = pool->object->gpu_address + 16U * (uint64_t)query;
		if (op->kind == XE_GFX_OP_QUERY_END)
			va += 8U;
		xe_query_emit(space.batch, XE2_PIPE_CONTROL_DEPTH_STALL | XE2_PIPE_CONTROL_WRITE_DEPTH_COUNT, va, 0U);

		/*
		 * The count of active occlusion queries tells the draws recorded
		 * after it to have their pixel stage declare a UAV, so each
		 * pixel counts once.
		 */
		if (op->kind == XE_GFX_OP_QUERY_BEGIN) {
			work->occlusion_queries++;
		} else if (work->occlusion_queries != 0U) {
			work->occlusion_queries--;
		}
	}

	/* An end or a timestamp makes the query available; a reset makes each of its range unavailable. */
	available = 0U;
	if (op->kind == XE_GFX_OP_QUERY_END || op->kind == XE_GFX_OP_WRITE_TIMESTAMP)
		available = 1U;
	if (op->kind != XE_GFX_OP_QUERY_BEGIN) {
		for (query = op->u.query.first; query < op->u.query.first + op->u.query.count; query++) {
			va = pool->object->gpu_address + 16U * (uint64_t)pool->count + 8U * (uint64_t)query;
			xe_query_emit(space.batch, XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_WRITE_IMMEDIATE, va, available);
		}
	}

	/* Keeps the commands in the batch; outside a submission they run now. */
	error = drv_xe_gfx_op_end(session, work, 0);
	if (error != 0)
		return error;

	/* Succeeded: the query command is recorded. */
	return 0;
}

/*
 * Runs a recorded vkCmdCopyQueryPoolResults.
 *
 * The operations recorded before it run first (they write the queries),
 * then each query's record -- its value (end less begin) and, with
 * WITH_AVAILABILITY, its availability, in words of 4 or 8 bytes
 * (RESULT_64) -- is written into the buffer on the CPU, `stride` apart, as
 * vkGetQueryPoolResults gives them.  A query not available leaves its
 * value unwritten unless PARTIAL is asked for.  Returns EINVAL for a range
 * past the pool or records past the buffer, or the error of the run.
 */
int
drv_xe_gfx_query_copy(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const struct xe_gfx_query_pool *pool;
	const struct xe_gfx_buffer *buffer;
	struct xe_gfx_session *work;
	const uint64_t *counters;
	uint8_t *bytes;
	uint64_t record;
	uint64_t value;
	uint64_t available;
	uint64_t span;
	uint32_t width;
	uint32_t query;
	uint32_t first;
	int error;

	/* Refuses an unknown pool or buffer, and a range past the pool. */
	pool = op->u.query_copy.pool;
	buffer = op->u.query_copy.buffer;
	if (pool == NULL || buffer == NULL || buffer->memory == NULL)
		return EINVAL;
	if (op->u.query_copy.first > pool->count || op->u.query_copy.count > pool->count - op->u.query_copy.first)
		return EINVAL;

	/* An encode feedback pool's records are not copied by the GPU path (its words are not counters). */
	if (pool->type == XE_VK_QUERY_TYPE_ENCODE_FEEDBACK)
		return EINVAL;

	/* An empty range copies nothing. */
	if (op->u.query_copy.count == 0U)
		return 0;

	/* A record is one or two words of four or eight bytes. */
	width = 4U;
	if ((op->u.query_copy.flags & XE_VK_QUERY_RESULT_64) != 0U)
		width = 8U;
	record = width;
	if ((op->u.query_copy.flags & XE_VK_QUERY_RESULT_AVAILABILITY) != 0U)
		record += width;

	/*
	 * Refuses records that overlap, or run past the buffer.  The stride is
	 * divided out of the room rather than multiplied by the records, so no
	 * stride wraps the span of the records past the check.
	 */
	if (op->u.query_copy.stride < record ||
	    op->u.query_copy.offset > buffer->size ||
	    record > buffer->size - op->u.query_copy.offset)
		return EINVAL;
	if (op->u.query_copy.count > 1U &&
	    op->u.query_copy.stride > (buffer->size - op->u.query_copy.offset - record) / (op->u.query_copy.count - 1U))
		return EINVAL;
	span = (uint64_t)(op->u.query_copy.count - 1U) * op->u.query_copy.stride + record;

	/* Runs what the batch holds, which writes the queries. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;
	if (work->ops_pending != 0U) {
		error = drv_xe_gfx_flush(session, work);
		if (error != 0)
			return error;
	}

	/* The buffer's bytes the records go to. */
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + op->u.query_copy.offset, span);
	if (bytes == NULL)
		return EINVAL;

	/* Each query's record at its stride, little-endian. */
	counters = pool->object->address;
	first = op->u.query_copy.first;
	for (query = 0U; query < op->u.query_copy.count; query++) {
		/* The value, unless the query is unavailable and no partial value is asked for. */
		value = counters[2U * (first + query) + 1U] - counters[2U * (first + query)];
		available = counters[2U * pool->count + first + query];
		if (available != 0U || (op->u.query_copy.flags & XE_VK_QUERY_RESULT_PARTIAL) != 0U)
			kern_memcpy(bytes + (uint64_t)query * op->u.query_copy.stride, &value, width);

		/* The availability after it, when asked for. */
		if ((op->u.query_copy.flags & XE_VK_QUERY_RESULT_AVAILABILITY) != 0U)
			kern_memcpy(bytes + (uint64_t)query * op->u.query_copy.stride + width, &available, width);
	}

	/* Makes the records visible to the GPU when the buffer's memory is not coherent. */
	drv_xe_gfx_memory_flush(buffer->memory, bytes, span);

	/* Succeeded: the records are in the buffer. */
	return 0;
}

/*
 * Finds a result status pool by its identity: 0 and the pool, EINVAL for a
 * pool of another type, ENOENT for none.  The pool is NULL unless 0 is
 * returned.
 */
int
drv_xe_gfx_query_status_pool(
	struct xe_vk_session *session,
	uint64_t pool,
	struct xe_gfx_query_pool **out)
{
	struct xe_gfx_query_pool *found;

	/* The pool of that identity. */
	*out = NULL;
	found = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, pool);
	if (found == NULL)
		return ENOENT;

	/* Only a result status pool is one. */
	if (found->type != XE_VK_QUERY_TYPE_RESULT_STATUS)
		return EINVAL;

	/* Succeeded: the result status pool. */
	*out = found;
	return 0;
}

/*
 * Tells whether a range of queries lies within the pool: 0 when it does,
 * EINVAL when it runs past the pool.
 */
int
drv_xe_gfx_query_in_range(
	const struct xe_gfx_query_pool *pool,
	uint32_t first,
	uint32_t count)
{
	/* A pool that went has no range. */
	if (pool == NULL)
		return EINVAL;

	/* The range must lie within the pool's queries. */
	if (first > pool->count || count > pool->count - first)
		return EINVAL;

	/* Succeeded: the range is the pool's. */
	return 0;
}

/*
 * Ends a result status query with its status (VkQueryResultStatusKHR): the
 * status, then the availability, written on the CPU.  The caller has found
 * the pool (drv_xe_gfx_query_status_pool); a query past it is ignored.
 */
void
drv_xe_gfx_query_status_end(
	struct xe_gfx_query_pool *pool,
	uint32_t query,
	int32_t status)
{
	uint64_t *counters;

	/* Only a query of a result status pool has a status. */
	if (pool == NULL || pool->type != XE_VK_QUERY_TYPE_RESULT_STATUS || query >= pool->count)
		return;

	/* The begin's word is zero and the end's the status, so their difference is the status. */
	counters = pool->object->address;
	counters[2U * query] = 0U;
	counters[2U * query + 1U] = (uint64_t)(int64_t)status;

	/* Available from now. */
	counters[2U * pool->count + query] = 1U;
}

/*
 * Tells whether a query operation's pool is a result status pool.
 */
int
drv_xe_gfx_query_pool_is_status(
	const struct xe_gfx_query_pool *pool)
{
	/* A pool is a result status pool by its type; no pool is none. */
	if (pool == NULL)
		return 0;
	if (pool->type != XE_VK_QUERY_TYPE_RESULT_STATUS)
		return 0;

	/* Succeeded: the pool is a result status pool. */
	return 1;
}

/* Makes a range of a result status pool's queries unavailable with no status, on the CPU. */
static void
xe_query_status_reset(
	struct xe_gfx_query_pool *pool,
	uint32_t first,
	uint32_t count)
{
	uint64_t *counters;
	uint32_t query;

	/* Each query of the range: its two words and its availability. */
	counters = pool->object->address;
	for (query = first; query < first + count; query++) {
		counters[2U * query] = 0U;
		counters[2U * query + 1U] = 0U;
		counters[2U * pool->count + query] = 0U;
	}
}

/*
 * Checks that a query command fits its pool: a timestamp write goes into a
 * timestamp pool, a begin or an end into an occlusion pool; a reset into
 * either.  Returns 0, or EINVAL with the mismatch logged.
 */
static int
xe_query_check_kind(
	const struct xe_gfx_query_pool *pool,
	const struct xe_gfx_op *op)
{
	int wrong;

	/* Finds a command of the wrong kind for the pool. */
	wrong = 0;
	if (op->kind == XE_GFX_OP_WRITE_TIMESTAMP && pool->type != XE_VK_QUERY_TYPE_TIMESTAMP) {
		wrong = 1;
	} else if (op->kind != XE_GFX_OP_WRITE_TIMESTAMP &&
		   op->kind != XE_GFX_OP_QUERY_RESET &&
		   pool->type == XE_VK_QUERY_TYPE_TIMESTAMP) {
		wrong = 1;
	}

	/* Says which. */
	if (wrong != 0) {
		kern_logf("xe: vk: query command %u of the wrong kind for a pool of type %u\n", (unsigned)op->kind, pool->type);
		return EINVAL;
	}

	/* Succeeded: the command fits the pool. */
	return 0;
}

/* Appends a PIPE_CONTROL with a post-sync write of `data`, the depth count or the timestamp at `address`. */
static void
xe_query_emit(
	struct xe_gfx_batch *batch,
	uint32_t flags,
	uint64_t address,
	uint64_t data)
{
	/* Packs the command, fitted to the generation and the pipeline, and appends it. */
	drv_xe_batch_pipe_control_write(batch, 0U, flags, address, data);
}

/* Writes `bytes` zero bytes to a reply, a block of `zeros` at a time. */
static void
xe_query_reply_zeros(
	struct i915_wire_writer *reply,
	const uint8_t *zeros,
	uint64_t bytes)
{
	uint64_t chunk;

	/* Up to 64 bytes at a time. */
	while (bytes != 0U) {
		chunk = bytes;
		if (chunk > 64U)
			chunk = 64U;
		drv_i915_wire_reply_bytes(reply, zeros, (size_t)chunk);
		bytes -= chunk;
	}
}

/*
 * Tells whether a pool is an encode feedback pool.
 */
int
drv_xe_gfx_query_pool_is_feedback(
	const struct xe_gfx_query_pool *pool)
{
	/* A pool is an encode feedback pool by its type; no pool is none. */
	if (pool == NULL)
		return 0;
	if (pool->type != XE_VK_QUERY_TYPE_ENCODE_FEEDBACK)
		return 0;

	/* Succeeded: the pool is an encode feedback pool. */
	return 1;
}

/*
 * Ends one encode feedback query on the CPU: the values of the flags the
 * pool asked for, then the availability.
 */
void
drv_xe_gfx_query_feedback_end(
	struct xe_gfx_query_pool *pool,
	uint32_t query,
	uint64_t offset,
	uint64_t bytes,
	uint32_t overrides)
{
	uint64_t *counters;

	/* Only a query of an encode feedback pool has feedback. */
	if (pool == NULL || pool->type != XE_VK_QUERY_TYPE_ENCODE_FEEDBACK || query >= pool->count)
		return;

	/* The words the pool asked for; the others stay zero. */
	counters = pool->object->address;
	counters[4U * query] = 0U;
	counters[4U * query + 1U] = 0U;
	counters[4U * query + 2U] = 0U;
	if ((pool->feedback_flags & XE_VIDEO_FEEDBACK_OFFSET) != 0U)
		counters[4U * query] = offset;
	if ((pool->feedback_flags & XE_VIDEO_FEEDBACK_BYTES) != 0U)
		counters[4U * query + 1U] = bytes;
	if ((pool->feedback_flags & XE_VIDEO_FEEDBACK_OVERRIDES) != 0U)
		counters[4U * query + 2U] = overrides != 0U ? 1U : 0U;

	/* Available from now; the availability word tells an encode that wrote nothing (2, the status ERROR) from one that ran (1, COMPLETE). */
	counters[4U * query + 3U] = 1U;
	if (bytes == 0U)
		counters[4U * query + 3U] = 2U;
}

/* Makes a range of an encode feedback pool's queries unavailable with no values, on the CPU. */
static void
xe_query_feedback_reset(
	struct xe_gfx_query_pool *pool,
	uint32_t first,
	uint32_t count)
{
	uint64_t *counters;
	uint32_t query;

	/* Each query of the range: its three values and its availability. */
	counters = pool->object->address;
	for (query = first; query < first + count; query++) {
		counters[4U * query] = 0U;
		counters[4U * query + 1U] = 0U;
		counters[4U * query + 2U] = 0U;
		counters[4U * query + 3U] = 0U;
	}
}

/*
 * Writes one encode feedback query's result record into `data`: the words of
 * the pool's flags in the order of the flag bits, then the availability when
 * the call asks for it and the result status when it asks for that.
 */
static void
xe_query_feedback_record(
	const struct xe_gfx_query_pool *pool,
	uint32_t query,
	uint32_t flags,
	uint32_t width,
	uint8_t *data)
{
	const uint64_t *counters;
	uint64_t value;
	uint32_t bit;
	uint32_t length;

	/* The values of the flags the pool asked for, in the order of the bits. */
	counters = pool->object->address;
	length = 0U;
	for (bit = 0U; bit < 3U; bit++) {
		if ((pool->feedback_flags & (1U << bit)) == 0U)
			continue;
		value = counters[4U * query + bit];
		kern_memcpy(data + length, &value, width);
		length += width;
	}

	/* The availability. */
	if ((flags & XE_VK_QUERY_RESULT_AVAILABILITY) != 0U) {
		value = counters[4U * query + 3U] != 0U ? 1U : 0U;
		kern_memcpy(data + length, &value, width);
		length += width;
	}

	/* The result status: 0 for a query not available, ERROR for one that wrote nothing, COMPLETE for the others. */
	if ((flags & XE_VK_QUERY_RESULT_WITH_STATUS) != 0U) {
		value = 0U;
		if (counters[4U * query + 3U] == 1U)
			value = (uint64_t)(int64_t)XE_VIDEO_STATUS_COMPLETE;
		else if (counters[4U * query + 3U] == 2U)
			value = (uint64_t)(int64_t)XE_VIDEO_STATUS_ERROR;
		kern_memcpy(data + length, &value, width);
	}
}

/* The number of bits set in a word. */
static uint32_t
xe_query_bits(
	uint32_t value)
{
	uint32_t count;

	/* Clears the lowest set bit until none is left. */
	count = 0U;
	while (value != 0U) {
		value &= value - 1U;
		count++;
	}

	/* Succeeded: the count. */
	return count;
}

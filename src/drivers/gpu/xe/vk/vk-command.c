/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Command pools, command buffers, recording and vkQueueSubmit (see
 * vk-command.h).
 *
 * Every command is decoded exactly as libvulkan encodes it: the records
 * through the generated codec, the framing around them as read from the
 * library's own senders.  A recording is decoded to its end even when the
 * command buffer it names does not exist, so the stream stays in step.
 */

#include "vk-command.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-compute.h"
#include "vk-fence.h"
#include "vk-forget.h"
#include "vk-gfx.h"
#include "vk-instance.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk-reply.h"
#include "vk-session.h"
#include "vk-video.h"
#include <kern/kcrt.h>

#include <kern/klog.h>
#include <kern/kmem.h>

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../i915/vk/vk-codec.inc"

/*
 * How many operations one command buffer records at most.
 *
 * The list grows as the recording needs it, from the first allocation on;
 * the bound only keeps a runaway recording from taking the kernel's memory
 * (one operation is a few hundred bytes).
 */
#define XE_GFX_MAX_OPS	524288U
#define XE_GFX_WIRE_FIRST	16384U
#define XE_GFX_WIRE_MAX	(64U * 1024U * 1024U)
#define XE_GFX_REFS_FIRST	32U
#define XE_GFX_REFS_MAX	(1024U * 1024U)
#define XE_GFX_MRU_SIZE	8U

/* The most queries one recorded reset clears (six dwords each, within one operation's room). */
#define XE_VK_QUERY_RESET_CHUNK	64U

/* How many operations the list of a command buffer holds when it is first allocated. */
#define XE_GFX_FIRST_OPS	64U

/* How many command buffers one vkAllocateCommandBuffers creates, and one vkQueueSubmit runs on the video family. */
#define XE_GFX_MAX_ALLOCATE	16U
#define XE_GFX_MAX_SUBMITTED	32U

/* How many regions one image copy, clear or blit records. */
#define XE_GFX_MAX_REGIONS	16U

/* How many descriptor sets one command buffer binds. */
#define XE_GFX_MAX_SETS	XE_GFX_BOUND_SETS

/* How many dynamic offsets one vkCmdBindDescriptorSets carries. */
#define XE_GFX_MAX_DYNAMIC_OFFSETS	64U


struct xe_gfx_cmdpool;
struct xe_vk_fence;

/*
 * One VkCommandBuffer: its recorded operation list.
 *
 * It belongs to its pool from vkAllocateCommandBuffers to vkFreeCommandBuffers
 * or the pool's destruction, and is published in the object table under its
 * identity for that whole time.  Begin and a pool reset empty the list but
 * keep its storage, which is freed with the buffer.
 */
struct xe_gfx_cmdbuf {
	/* The next buffer of the same pool. */
	struct xe_gfx_cmdbuf *next;

	/* The pool the buffer was allocated from. */
	struct xe_gfx_cmdpool *pool;

	/* The wire identity the buffer is published under. */
	uint64_t identity;

	/* How many operations are recorded. */
	uint32_t op_count;

	/* How many operations the list has room for; zero until the first operation. */
	uint32_t op_capacity;

	/*
	 * Nonzero once an operation did not fit: the list reached its bound or
	 * could not grow.  vkEndCommandBuffer then fails, and a begin or a reset
	 * clears it.
	 */
	int overflow;

	/*
	 * Nonzero once an object an operation named was destroyed before the
	 * buffer: the operations are gone, and a submission does not
	 * run the buffer.  A begin or a reset clears it.
	 */
	int stale;

	/* The recorded operations, in recording order; NULL until the first operation. */
	struct xe_gfx_op *ops;

	/* Raw wire stream for graphics/compute commands, decoded at submit time. */
	uint8_t *wire;
	uint32_t wire_used;
	uint32_t wire_capacity;

	/* Deduplicated object pointers referenced by the wire stream (for forget). */
	void **refs;
	uint32_t ref_count;
	uint32_t ref_capacity;
	void *mru_ref[XE_GFX_MRU_SIZE];
	uint32_t mru_ref_next;

	/*
	 * The objects looked up last, each under its kind and identity: the
	 * identity alone does not name an object, because objects of two
	 * kinds may carry the same one.
	 */
	enum xe_vk_object_kind mru_kind[XE_GFX_MRU_SIZE];
	uint64_t mru_id[XE_GFX_MRU_SIZE];
	void *mru_obj[XE_GFX_MRU_SIZE];
	uint32_t mru_next;

	/* Nonzero when ops points to a stack scratch array. */
	int is_scratch;
};

/*
 * One VkCommandPool: the buffers allocated from it.
 *
 * It is published in the object table from its creation to its destruction,
 * which frees every buffer still on the list.
 */
struct xe_gfx_cmdpool {
	/* The pool's buffers, newest first. */
	struct xe_gfx_cmdbuf *buffers;
};

/*
 * An object being destroyed and how many command buffers lost their
 * operations for it, for one walk of the session's command
 * buffers.  It lives on the stack of the destroy.
 */
struct xe_command_forget {
	const void *object;
	unsigned count;
};

/* What one walk of a vkQueueSubmit's command buffers does with each (xe_queue_submit_walk). */
enum xe_submit_walk_pass {
	XE_VK_SUBMIT_WALK_CHECK = 0,
	XE_VK_SUBMIT_WALK_LIST,
	XE_VK_SUBMIT_WALK_EXECUTE
};

/*
 * The walks of one vkQueueSubmit's command buffers: what the check found
 * and the first failure of the execution.  It lives on the stack of the
 * submission.
 */
struct xe_submit_walk {
	struct xe_vk_session *session;
	enum xe_submit_walk_pass pass;

	/* The queue's family: 1 is the video decode family. */
	uint32_t family;

	/* The command buffers named, and those unknown, invalid or overflowed. */
	uint32_t total;
	uint32_t unknown;
	uint32_t stale;
	uint32_t overflow;

	/* How many command buffers of the graphics family hold a video command. */
	uint32_t video;

	/* A video submission's operation lists. */
	const struct xe_gfx_op *lists[XE_GFX_MAX_SUBMITTED];
	uint32_t counts[XE_GFX_MAX_SUBMITTED];
	uint32_t listed;

	/* The execution's first failure. */
	int error;
};

/*
 * The operation a recording writes into when it has nowhere else to go.
 *
 * A recording for a command buffer that does not exist, or one that is full,
 * still has to be decoded to its end; its operation is written here and
 * discarded.  It is cleared each time it is handed out and read by nobody.
 * XXX: one operation is shared by every session; it is only ever written.
 */
static struct xe_gfx_op xe_command_discard_op;

static uint32_t xe_command_result(int error);
static int xe_command_pool_create(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_command_buffer_release(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf);
static int xe_command_pool_destroy(struct xe_vk_session *session, struct i915_wire_reader *reader);
static int xe_command_pool_reset(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_command_buffers_allocate(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_command_buffers_free(struct xe_vk_session *session, struct i915_wire_reader *reader);
static int xe_command_buffer_begin(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_command_buffer_reset(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_command_buffer_end(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static struct xe_gfx_op *xe_command_op(struct xe_gfx_cmdbuf *cmdbuf, enum xe_gfx_op_kind kind);
static void xe_command_ops_clear(struct xe_gfx_cmdbuf *cmdbuf);
static void xe_command_forget_one(void *object, void *argument);
static uint32_t xe_command_op_mark(const struct xe_gfx_cmdbuf *cmdbuf);
static struct xe_gfx_op *xe_command_op_at(struct xe_gfx_cmdbuf *cmdbuf, uint32_t place);
static int xe_command_grow(struct xe_gfx_cmdbuf *cmdbuf);
static int xe_record_image_copy(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader, enum xe_gfx_op_kind kind);
static int xe_record_clear_image(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_barrier(struct xe_vk_session *session, struct i915_wire_reader *reader);
static int xe_record_buffer_image_copy(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader, int to_image);
static int xe_record_set_stencil(struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader, uint32_t which);
static int xe_record_set_depth_bias(struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_clear_depth_image(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_draw_indirect(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader, uint32_t indexed);
static int xe_record_fill_buffer(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_update_buffer(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_write_timestamp(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_copy_query_results(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_query(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader, uint32_t opcode);
static int xe_record_begin_pass(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_clear_attachments(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_bind_vertex(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_bind_descriptor_sets(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static void xe_command_unknown_set(uint32_t set, uint64_t identity);
static int xe_record_dynamic_offsets(struct xe_gfx_cmdbuf *cmdbuf, uint32_t first_op, uint32_t set_count, const uint32_t *offsets, uint32_t offset_count);
static int xe_record_set_blend_constants(struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_set_unused(uint32_t opcode, struct i915_wire_reader *reader);
static int xe_record_push_constants(struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_bind_index(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_set_viewport(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_set_scissor(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_record_copy_buffer(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, struct i915_wire_reader *reader);
static int xe_command_wire_room(struct xe_gfx_cmdbuf *cmdbuf, size_t bytes);
static void xe_cmdbuf_ref_add(struct xe_gfx_cmdbuf *cmdbuf, void *object);
static void xe_cmdbuf_ref_op(struct xe_gfx_cmdbuf *cmdbuf, const struct xe_gfx_op *op);
static int xe_record_skip_bytes(struct i915_wire_reader *reader, size_t bytes);
static void *xe_lookup_mru(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, enum xe_vk_object_kind kind, uint64_t identity);
static int xe_record_skip_hot(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, uint32_t opcode, struct i915_wire_reader *reader, int *skipped);
static int xe_record_decode_ops(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, uint32_t opcode, struct i915_wire_reader *reader);
static int xe_record_command(struct xe_vk_session *session, uint32_t opcode, struct i915_wire_reader *reader);
static int xe_record_video(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf, uint32_t opcode, struct i915_wire_reader *reader);
static int xe_command_has_video(const struct xe_gfx_cmdbuf *cmdbuf);
static int xe_execute_buffer_copy(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_fill_buffer(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_execute_update_buffer(struct xe_vk_session *session, const struct xe_gfx_op *op);
static int xe_command_settle(struct xe_vk_session *session);
static int xe_command_run_op(struct xe_vk_session *session, struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_command_buffer_execute(struct xe_vk_session *session, struct xe_gfx_cmdbuf *cmdbuf);
static int xe_queue_submit(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_queue_submit_walk(struct i915_wire_reader *reader, uint64_t submits, struct xe_submit_walk *walk);
static void xe_queue_submit_visit(struct xe_submit_walk *walk, struct xe_gfx_cmdbuf *cmdbuf);
static void xe_execute_set_stencil(struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static void xe_execute_bind_pipeline(struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static void xe_execute_bind_set(struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_dispatch(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_execute_dispatch_indirect(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_op *op);
static int xe_dispatch_ready(const struct xe_gfx_draw_state *state);

/*
 * Routes a command pool, command buffer, recording or queue submission
 * command.
 *
 * `handled` is cleared for an opcode the module does not own; every opcode
 * from 93 to 136 is a vkCmd* and is owned here (92 is vkResetCommandBuffer).  A recording opcode the
 * module does not implement is refused with ENOTSUP and fails the stream.
 */
int
drv_xe_gfx_rec_dispatch(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int routed;
	int error;

	/* Routes the commands that are not recordings. */
	*handled = 1;
	routed = 1;
	error = 0;
	switch (opcode) {
	case GPU_OP_QUEUE_SUBMIT:
		/* vkQueueSubmit */
		error = xe_queue_submit(session, reader, reply);
		break;
	case GPU_OP_CREATE_COMMAND_POOL:
		/* vkCreateCommandPool */
		error = xe_command_pool_create(session, reader, reply);
		break;
	case GPU_OP_DESTROY_COMMAND_POOL:
		/* vkDestroyCommandPool */
		error = xe_command_pool_destroy(session, reader);
		break;
	case GPU_OP_RESET_COMMAND_POOL:
		/* vkResetCommandPool */
		error = xe_command_pool_reset(session, reader, reply);
		break;
	case GPU_OP_ALLOCATE_COMMAND_BUFFERS:
		/* vkAllocateCommandBuffers */
		error = xe_command_buffers_allocate(session, reader, reply);
		break;
	case GPU_OP_FREE_COMMAND_BUFFERS:
		/* vkFreeCommandBuffers */
		error = xe_command_buffers_free(session, reader);
		break;
	case GPU_OP_BEGIN_COMMAND_BUFFER:
		/* vkBeginCommandBuffer */
		error = xe_command_buffer_begin(session, reader, reply);
		break;
	case GPU_OP_END_COMMAND_BUFFER:
		/* vkEndCommandBuffer */
		error = xe_command_buffer_end(session, reader, reply);
		break;
	case GPU_OP_RESET_COMMAND_BUFFER:
		/* vkResetCommandBuffer */
		error = xe_command_buffer_reset(session, reader, reply);
		break;
	default:
		/* A recording, or an opcode of another module. */
		routed = 0;
		break;
	}

	/* Reports the outcome of a command that is not a recording. */
	if (routed != 0) {
		/* Reports why the command was refused. */
		if (error != 0)
			return error;

		/* Succeeded: the command was decoded and executed. */
		return 0;
	}

	/*
	 * Leaves an opcode outside the recording ranges to its own module: the
	 * vkCmd* of the protocol, vkCmdDispatchBase of Vulkan 1.1, and zedBSD's
	 * video coding commands.
	 */
	if ((opcode < GPU_OP_RESET_COMMAND_BUFFER || opcode > GPU_OP_CMD_EXECUTE_COMMANDS) &&
	    opcode != GPU_OP_CMD_DISPATCH_BASE &&
	    (opcode < GPU_OP_CMD_BEGIN_VIDEO_CODING || opcode > GPU_OP_CMD_DECODE_VIDEO) &&
	    opcode != GPU_OP_CMD_ENCODE_VIDEO) {
		*handled = 0;
		return 0;
	}

	/* Records the vkCmd*; an unimplemented one fails the stream. */
	error = xe_record_command(session, opcode, reader);
	if (error == ENOTSUP) {
		kern_logf("xe: vk: XXX unimplemented opcode %u (recording)\n", opcode);
		reader->error = 1;
	} else if (error != 0) {
		kern_logf("xe: vk: recording refused at opcode %u: error %d\n", opcode, error);
	}

	/* Reports why the recording was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the operation is recorded. */
	return 0;
}

/*
 * Translates an errno into the VkResult a command buffer or submission
 * reply carries.
 *
 * A GPU that timed out or failed is a lost device; any other errno is
 * answered as a create's reply answers it (drv_xe_gfx_result).
 */
static uint32_t
xe_command_result(
	int error)
{
	/* Success is VK_SUCCESS. */
	if (error == 0)
		return 0U;

	/* A GPU run that timed out or failed lost the device. */
	if (error == ETIMEDOUT || error == EIO)
		return (uint32_t)VK_ERROR_DEVICE_LOST;

	/* Anything else as a create's reply. */
	return drv_xe_gfx_result(error);
}

/*
 * vkCreateCommandPool: [device][present][VkCommandPoolCreateInfo]
 * [pAllocator][present][identity] -> [result][present][identity].
 */
static int
xe_command_pool_create(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkCommandPoolCreateInfo info;
	struct xe_gfx_cmdpool *pool;
	uint64_t identity;
	uint32_t result;
	int error;

	/* Decodes the create info and the identity; the flags are not acted on. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkCommandPoolCreateInfo(reader, &session->arena, &info);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Allocates the pool and publishes it under its identity. */
	pool = kern_calloc(1U, sizeof(*pool));
	if (pool == NULL) {
		error = ENOMEM;
	} else {
		error = drv_xe_vk_object_insert(session, XE_VK_OBJ_COMMAND_POOL, identity, pool);
		if (error != 0)
			kern_free(pool);
	}

	/* Replies with the result, and the identity on success. */
	result = xe_command_result(error);
	drv_i915_wire_reply_u32(reply, result);
	if (error == 0) {
		drv_i915_wire_reply_u64(reply, 1U);
		drv_i915_wire_reply_u64(reply, identity);
	}

	/* Succeeded: the command was decoded; the reply carries the create's result. */
	return 0;
}

/* Unlinks a command buffer from its pool, withdraws its identity and frees it. */
static void
xe_command_buffer_release(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf)
{
	struct xe_gfx_cmdbuf **link;

	/* Finds the buffer's link in its pool and takes the buffer out of the list. */
	for (link = &cmdbuf->pool->buffers;
	     *link != NULL;
	     link = &(*link)->next) {
		if (*link == cmdbuf) {
			*link = cmdbuf->next;
			break;
		}
	}

	/* Withdraws the identity, then frees the operations' records, the operation list and the buffer. */
	drv_xe_vk_object_remove(session, XE_VK_OBJ_COMMAND_BUFFER, cmdbuf->identity);
	xe_command_ops_clear(cmdbuf);
	if (cmdbuf->ops != NULL && !cmdbuf->is_scratch)
		kern_free(cmdbuf->ops);
	if (cmdbuf->wire != NULL)
		kern_free(cmdbuf->wire);
	if (cmdbuf->refs != NULL)
		kern_free(cmdbuf->refs);
	kern_free(cmdbuf);
}

/* vkDestroyCommandPool: [device][pool][pAllocator]; the pool's buffers go with it. */
static int
xe_command_pool_destroy(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_cmdpool *pool;
	uint64_t identity;

	/* Decodes the pool's identity. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* An unknown pool has nothing to destroy. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_POOL, identity);
	if (pool == NULL)
		return 0;

	/* Withdraws the pool's identity, then frees it with its buffers. */
	drv_xe_vk_object_remove(session, XE_VK_OBJ_COMMAND_POOL, identity);
	drv_xe_gfx_command_pool_free(session, pool);

	/* Succeeded: the pool and its buffers are gone. */
	return 0;
}

/*
 * Empties every command buffer of the session that recorded an object
 * being destroyed and marks it stale, so that none of its operations
 * names the freed object and a submission does not run it.
 * Reports how many buffers were emptied.
 */
unsigned
drv_xe_gfx_command_forget(
	struct xe_vk_session *session,
	const void *object)
{
	struct xe_command_forget forget;

	/* Each buffer of the session, under the table's lock. */
	forget.object = object;
	forget.count = 0U;
	drv_xe_vk_object_each(session, XE_VK_OBJ_COMMAND_BUFFER, xe_command_forget_one, &forget);

	/* Succeeded: how many buffers lost their operations. */
	return forget.count;
}

/*
 * Frees a command pool whose identity is already withdrawn, with every
 * buffer still allocated from it (their identities are withdrawn here).
 */
void
drv_xe_gfx_command_pool_free(
	struct xe_vk_session *session,
	struct xe_gfx_cmdpool *pool)
{
	/* Frees every buffer still allocated from the pool. */
	while (pool->buffers != NULL)
		xe_command_buffer_release(session, pool->buffers);

	/* Frees the pool itself. */
	kern_free(pool);
}

/* vkResetCommandPool: [device][pool][flags] -> [result]; every buffer of the pool is emptied. */
static int
xe_command_pool_reset(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_cmdpool *pool;
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint32_t result;

	/* Decodes the pool's identity; the flags are not acted on. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Empties the recording of every buffer of the pool. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_POOL, identity);
	cmdbuf = NULL;
	if (pool != NULL)
		cmdbuf = pool->buffers;
	for (;
	     cmdbuf != NULL;
	     cmdbuf = cmdbuf->next) {
		xe_command_ops_clear(cmdbuf);
		cmdbuf->overflow = 0;
		cmdbuf->stale = 0;
	}

	/* Replies success for a known pool and failure for an unknown one. */
	result = 0U;
	if (pool == NULL)
		result = xe_command_result(EINVAL);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the command was decoded; the reply carries the reset's result. */
	return 0;
}

/*
 * vkAllocateCommandBuffers: [device][present][VkCommandBufferAllocateInfo]
 * [count][identities] -> [result][count][identities].
 *
 * Only primary command buffers are implemented.
 * XXX: an allocation that fails part-way keeps its earlier buffers.
 */
static int
xe_command_buffers_allocate(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkCommandBufferAllocateInfo info;
	struct xe_gfx_cmdpool *pool;
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identities[XE_GFX_MAX_ALLOCATE];
	uint64_t count;
	uint64_t index;
	uint32_t result;
	int error;

	/* Decodes the allocate info and the number of buffers, at most sixteen. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkCommandBufferAllocateInfo(reader, &session->arena, &info);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_ALLOCATE)
		return EINVAL;

	/* Decodes the identity of every buffer. */
	for (index = 0U; index < count; index++)
		identities[index] = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Finds the pool, and refuses secondary command buffers. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_POOL, (uint64_t)(uintptr_t)info.commandPool);
	error = 0;
	if (pool == NULL) {
		error = EINVAL;
	} else if (info.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
		kern_logf("xe: vk: XXX secondary command buffers are not implemented\n");
		error = ENOTSUP;
	}

	/* Allocates, publishes and links every buffer, stopping at the first failure. */
	for (index = 0U; index < count && error == 0; index++) {
		/* Allocates the buffer. */
		cmdbuf = kern_calloc(1U, sizeof(*cmdbuf));
		if (cmdbuf == NULL) {
			error = ENOMEM;
			break;
		}

		/* Publishes it under its identity. */
		cmdbuf->pool = pool;
		cmdbuf->identity = identities[index];
		error = drv_xe_vk_object_insert(session, XE_VK_OBJ_COMMAND_BUFFER, identities[index], cmdbuf);
		if (error != 0) {
			kern_free(cmdbuf);
			break;
		}

		/* Links it into the pool. */
		cmdbuf->next = pool->buffers;
		pool->buffers = cmdbuf;
	}

	/* Replies with the result, and the identities on success. */
	result = xe_command_result(error);
	drv_i915_wire_reply_u32(reply, result);
	if (error == 0) {
		drv_i915_wire_reply_u64(reply, count);
		for (index = 0U; index < count; index++)
			drv_i915_wire_reply_u64(reply, identities[index]);
	}

	/* Succeeded: the command was decoded; the reply carries the allocation's result. */
	return 0;
}

/* vkFreeCommandBuffers: [device][pool][present][count][identities]. */
static int
xe_command_buffers_free(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint64_t count;
	uint64_t index;

	/* Decodes the number of buffers, at most sixty-four. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > 64U)
		return EINVAL;

	/* Frees every named buffer that exists. */
	for (index = 0U; index < count; index++) {
		identity = drv_i915_wire_read_u64(reader);
		cmdbuf = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_BUFFER, identity);
		if (reader->error == 0 && cmdbuf != NULL)
			xe_command_buffer_release(session, cmdbuf);
	}

	/* Refuses a stream that ended inside the identities. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the named buffers are freed. */
	return 0;
}

/* vkBeginCommandBuffer: [command buffer][present][VkCommandBufferBeginInfo] -> [result]. */
static int
xe_command_buffer_begin(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkCommandBufferBeginInfo info;
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint64_t present;
	uint32_t result;

	/* Decodes the buffer and the begin info; the begin info is not acted on. */
	kern_memset(&info, 0, sizeof(info));
	identity = drv_i915_wire_read_u64(reader);
	cmdbuf = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_BUFFER, identity);
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		i915_vkc_dec_VkCommandBufferBeginInfo(reader, &session->arena, &info);
	if (reader->error != 0)
		return EINVAL;

	/* Starts the recording afresh. */
	if (cmdbuf != NULL) {
		xe_command_ops_clear(cmdbuf);
		cmdbuf->overflow = 0;
		cmdbuf->stale = 0;
	}

	/* Replies success for a known buffer and failure for an unknown one. */
	result = 0U;
	if (cmdbuf == NULL)
		result = xe_command_result(EINVAL);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the command was decoded; the reply carries the begin's result. */
	return 0;
}

/* vkResetCommandBuffer: [command buffer][flags] -> [result]; the recording is emptied. */
static int
xe_command_buffer_reset(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint32_t result;

	/* Decodes the buffer; the flags are not acted on (nothing is held beyond the list). */
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	cmdbuf = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_BUFFER, identity);
	if (reader->error != 0)
		return EINVAL;

	/* Empties the recording, as a begin does. */
	if (cmdbuf != NULL) {
		xe_command_ops_clear(cmdbuf);
		cmdbuf->overflow = 0;
		cmdbuf->stale = 0;
	}

	/* Replies success for a known buffer and failure for an unknown one. */
	result = 0U;
	if (cmdbuf == NULL)
		result = xe_command_result(EINVAL);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the command was decoded; the reply carries the reset's result. */
	return 0;
}

/* vkEndCommandBuffer: [command buffer] -> [result]; a recording that overflowed fails. */
static int
xe_command_buffer_end(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint32_t result;

	/* Decodes the buffer. */
	identity = drv_i915_wire_read_u64(reader);
	cmdbuf = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_BUFFER, identity);
	if (reader->error != 0)
		return EINVAL;

	/* Says why a recording that did not fit is refused. */
	if (cmdbuf != NULL && cmdbuf->overflow != 0) {
		kern_logf("xe: vk: command buffer recording refused: it needs more than %u operations or its operation list could not grow\n",
			  cmdbuf->op_capacity);
	}

	/* Replies success only for a known buffer whose recording fit. */
	result = (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY;
	if (cmdbuf != NULL && cmdbuf->overflow == 0)
		result = 0U;
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the command was decoded; the reply carries the end's result. */
	return 0;
}

/*
 * Returns the next free operation of a command buffer, zeroed and of the
 * given kind.
 *
 * The list grows when it is full.  A buffer that does not exist, that has
 * already overflowed, or whose list cannot grow gets the discarded operation
 * instead; such a buffer is marked overflowed so that its end fails.
 */
static struct xe_gfx_op *
xe_command_op(
	struct xe_gfx_cmdbuf *cmdbuf,
	enum xe_gfx_op_kind kind)
{
	struct xe_gfx_op *op;
	int error;

	/*
	 * Grows a full list of a recording that still fits.  A list that
	 * cannot grow overflows the recording: every later operation of it is
	 * discarded and its end fails.
	 */
	if (cmdbuf != NULL &&
	    cmdbuf->overflow == 0 &&
	    cmdbuf->op_count >= cmdbuf->op_capacity) {
		error = xe_command_grow(cmdbuf);
		if (error != 0)
			cmdbuf->overflow = 1;
	}

	/* Hands a recording with nowhere to go the discarded operation. */
	if (cmdbuf == NULL || cmdbuf->overflow != 0) {
		kern_memset(&xe_command_discard_op, 0, sizeof(xe_command_discard_op));
		return &xe_command_discard_op;
	}

	/* Takes the next operation of the list. */
	op = &cmdbuf->ops[cmdbuf->op_count];
	cmdbuf->op_count++;

	/* Starts it empty, of the given kind. */
	kern_memset(op, 0, sizeof(*op));
	op->kind = kind;

	/* Succeeded: the operation is the buffer's newest. */
	return op;
}

/* Empties a command buffer's operation list and its recorded stream, freeing the video records its operations hold. */
static void
xe_command_ops_clear(
	struct xe_gfx_cmdbuf *cmdbuf)
{
	struct xe_gfx_op *op;
	uint32_t index;

	/* Frees the record of every video operation. */
	for (index = 0U; index < cmdbuf->op_count; index++) {
		op = &cmdbuf->ops[index];
		if (op->kind == XE_GFX_OP_VIDEO_BEGIN ||
		    op->kind == XE_GFX_OP_VIDEO_CONTROL ||
		    op->kind == XE_GFX_OP_VIDEO_DECODE ||
		    op->kind == XE_GFX_OP_VIDEO_ENCODE ||
		    op->kind == XE_GFX_OP_VIDEO_END) {
			drv_xe_video_command_free(op->u.video);
			op->u.video = NULL;
		}
	}

	/* The list and wire stream are empty. */
	cmdbuf->op_count = 0U;
	cmdbuf->wire_used = 0U;
	cmdbuf->ref_count = 0U;
	kern_memset(cmdbuf->mru_ref, 0, sizeof(cmdbuf->mru_ref));
	cmdbuf->mru_ref_next = 0U;
	kern_memset(cmdbuf->mru_id, 0, sizeof(cmdbuf->mru_id));
	kern_memset(cmdbuf->mru_obj, 0, sizeof(cmdbuf->mru_obj));
	cmdbuf->mru_next = 0U;
}

/* Empties a command buffer one of whose operations names the object being destroyed (a visit of drv_xe_vk_object_each). */
static void
xe_command_forget_one(
	void *object,
	void *argument)
{
	struct xe_gfx_cmdbuf *cmdbuf;
	struct xe_command_forget *forget;
	uint32_t index;
	int names;

	/* Whether one of its referenced objects or operations names it. */
	cmdbuf = object;
	forget = argument;
	names = 0;
	for (index = 0U; index < cmdbuf->ref_count && !names; index++) {
		if (cmdbuf->refs[index] == forget->object)
			names = 1;
	}
	for (index = 0U; index < cmdbuf->op_count && !names; index++)
		names = drv_xe_gfx_op_names(&cmdbuf->ops[index], forget->object);
	if (!names)
		return;

	/* Its operations go, and it does not run until it is recorded again. */
	xe_command_ops_clear(cmdbuf);
	cmdbuf->stale = 1;
	forget->count++;
}

/*
 * Returns the place in a command buffer's operation list that the next
 * operation takes (0 for a buffer that does not exist).
 *
 * A recorder that comes back to operations it recorded keeps their places,
 * not pointers: the list may grow, and move, while it records more.
 */
static uint32_t
xe_command_op_mark(
	const struct xe_gfx_cmdbuf *cmdbuf)
{
	/* A missing buffer records nothing. */
	if (cmdbuf == NULL)
		return 0U;

	/* Succeeded: the next operation's place. */
	return cmdbuf->op_count;
}

/*
 * Returns the operation recorded at a place of a command buffer's list, or
 * the discarded operation for a place the list does not hold (an operation
 * discarded when the recording overflowed).
 */
static struct xe_gfx_op *
xe_command_op_at(
	struct xe_gfx_cmdbuf *cmdbuf,
	uint32_t place)
{
	/* A place outside the list was discarded. */
	if (cmdbuf == NULL || place >= cmdbuf->op_count)
		return &xe_command_discard_op;

	/* Succeeded: the operation at the place. */
	return &cmdbuf->ops[place];
}

/*
 * Doubles the room of a command buffer's operation list, keeping what is
 * recorded.
 *
 * Returns ENOSPC when the list already holds the most operations a buffer
 * records, and ENOMEM when the larger list cannot be allocated; the list is
 * then left as it was.
 */
static int
xe_command_grow(
	struct xe_gfx_cmdbuf *cmdbuf)
{
	struct xe_gfx_op *ops;
	uint32_t capacity;

	/* Refuses to grow past the bound of a recording. */
	if (cmdbuf->op_capacity >= XE_GFX_MAX_OPS)
		return ENOSPC;

	/* Starts with a small list and doubles it after that, never past the bound. */
	capacity = XE_GFX_FIRST_OPS;
	if (cmdbuf->op_capacity != 0U)
		capacity = cmdbuf->op_capacity * 2U;
	if (capacity > XE_GFX_MAX_OPS)
		capacity = XE_GFX_MAX_OPS;

	/* Allocates the larger list. */
	ops = kern_malloc((size_t)capacity * sizeof(*ops));
	if (ops == NULL) {
		kern_logf("xe: vk: the operation list of a command buffer cannot grow to %u operations\n", capacity);
		return ENOMEM;
	}

	/* Moves the recorded operations over and frees the old list if heap-allocated. */
	if (cmdbuf->op_count != 0U)
		kern_memcpy(ops, cmdbuf->ops, (size_t)cmdbuf->op_count * sizeof(*ops));
	if (!cmdbuf->is_scratch)
		kern_free(cmdbuf->ops);

	/* The buffer records into the larger list from now on. */
	cmdbuf->ops = ops;
	cmdbuf->op_capacity = capacity;
	cmdbuf->is_scratch = 0;

	/* Succeeded: the list has room for more operations. */
	return 0;
}

/*
 * vkCmdCopyImage: [src][layout][dst][layout][present][count]{VkImageCopy};
 * vkCmdBlitImage: the same with VkImageBlit, followed by [filter];
 * vkCmdResolveImage: the same with VkImageResolve, whose record is
 * VkImageCopy's field for field and is kept as one.  `kind` is the
 * operation (XE_GFX_OP_COPY_IMAGE, _BLIT_IMAGE or _RESOLVE_IMAGE).
 *
 * Every region is one operation.
 */
static int
xe_record_image_copy(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader,
	enum xe_gfx_op_kind kind)
{
	struct xe_gfx_image *src;
	struct xe_gfx_image *dst;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t count;
	uint64_t index;
	uint32_t filter;
	uint32_t first_op;
	int blit;

	/* Decodes the two images and the number of regions, at most sixteen. */
	identity = drv_i915_wire_read_u64(reader);
	src = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, identity);
	(void)drv_i915_wire_read_u32(reader);
	identity = drv_i915_wire_read_u64(reader);
	dst = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, identity);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_REGIONS)
		return EINVAL;

	/* A blit has its own region record and a filter; a copy and a resolve share theirs. */
	blit = 0;
	if (kind == XE_GFX_OP_BLIT_IMAGE)
		blit = 1;

	/* Records one operation for each region, the first at first_op. */
	first_op = xe_command_op_mark(cmdbuf);
	for (index = 0U; index < count; index++) {
		op = xe_command_op(cmdbuf, kind);
		if (blit) {
			op->u.blit.src = src;
			op->u.blit.dst = dst;
			i915_vkc_dec_VkImageBlit(reader, &session->arena, &op->u.blit.region);
		} else {
			op->u.image_copy.src = src;
			op->u.image_copy.dst = dst;
			i915_vkc_dec_VkImageCopy(reader, &session->arena, &op->u.image_copy.region);
		}
	}

	/* Gives every region of a blit the filter that follows them, found by its place (the list may have moved). */
	if (blit) {
		filter = drv_i915_wire_read_u32(reader);
		for (index = 0U; index < count; index++) {
			op = xe_command_op_at(cmdbuf, first_op + (uint32_t)index);
			op->u.blit.filter = filter;
		}
	}

	/* Refuses a stream that ended inside the regions. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the regions are recorded. */
	return 0;
}

/*
 * vkCmdClearColorImage: [image][layout][present]{[tag][4][4 words]}
 * [present][count]{VkImageSubresourceRange}.
 *
 * Every range is one operation over its levels and layers.
 */
static int
xe_record_clear_image(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	VkImageSubresourceRange range;
	struct xe_gfx_image *image;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t present;
	uint64_t words;
	uint64_t count;
	uint64_t index;
	uint32_t colour[4];

	/* Decodes the image. */
	identity = drv_i915_wire_read_u64(reader);
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, identity);
	(void)drv_i915_wire_read_u32(reader);

	/* Decodes the four words of the clear colour: the union's tag, then an array of four. */
	kern_memset(colour, 0, sizeof(colour));
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		(void)drv_i915_wire_read_u32(reader);
		words = drv_i915_wire_read_u64(reader);
		if (words != 4U)
			reader->error = 1;
		for (index = 0U; index < 4U; index++)
			colour[index] = drv_i915_wire_read_u32(reader);
	}

	/* Decodes the number of ranges, at most sixteen. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_REGIONS)
		return EINVAL;

	/* Records one clear for each range, with the levels it names. */
	for (index = 0U; index < count; index++) {
		/* A range the stream ends inside of reads as zeros; the recording is then refused below. */
		kern_memset(&range, 0, sizeof(range));
		i915_vkc_dec_VkImageSubresourceRange(reader, &session->arena, &range);
		op = xe_command_op(cmdbuf, XE_GFX_OP_CLEAR_IMAGE);
		op->u.clear_image.image = image;
		kern_memcpy(op->u.clear_image.words, colour, sizeof(colour));
		op->u.clear_image.base_level = range.baseMipLevel;
		op->u.clear_image.level_count = range.levelCount;
		op->u.clear_image.base_layer = range.baseArrayLayer;
		op->u.clear_image.layer_count = range.layerCount;
	}

	/* Refuses a stream that ended inside the ranges. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the clear is recorded. */
	return 0;
}

/*
 * vkCmdPipelineBarrier: decoded to its end and not acted on.
 *
 * Every operation finishes on the GPU before the next starts (vk-command.h),
 * so there is nothing for a barrier to order.
 */
static int
xe_record_barrier(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	VkMemoryBarrier memory;
	VkBufferMemoryBarrier buffer;
	VkImageMemoryBarrier image;
	uint64_t count;
	uint64_t index;

	/* Decodes the stage masks and the dependency flags. */
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);

	/* Decodes the memory barriers. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	for (index = 0U; reader->error == 0 && index < count; index++)
		i915_vkc_dec_VkMemoryBarrier(reader, &session->arena, &memory);

	/* Decodes the buffer barriers. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	for (index = 0U; reader->error == 0 && index < count; index++)
		i915_vkc_dec_VkBufferMemoryBarrier(reader, &session->arena, &buffer);

	/* Decodes the image barriers. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	for (index = 0U; reader->error == 0 && index < count; index++)
		i915_vkc_dec_VkImageMemoryBarrier(reader, &session->arena, &image);

	/* Refuses a stream that ended inside the barriers. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the barrier is decoded. */
	return 0;
}

/*
 * vkCmdCopyBufferToImage: [buffer][image][layout][present][count]{region};
 * vkCmdCopyImageToBuffer: [image][layout][buffer][present][count]{region}.
 *
 * Every region is one operation.
 */
static int
xe_record_buffer_image_copy(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader,
	int to_image)
{
	struct xe_gfx_buffer *buffer;
	struct xe_gfx_image *image;
	struct xe_gfx_op *op;
	uint64_t buffer_id;
	uint64_t image_id;
	uint64_t count;
	uint64_t index;
	enum xe_gfx_op_kind kind;

	/* Decodes the buffer and the image in the order of the direction. */
	if (to_image != 0) {
		buffer_id = drv_i915_wire_read_u64(reader);
		image_id = drv_i915_wire_read_u64(reader);
		(void)drv_i915_wire_read_u32(reader);
	} else {
		image_id = drv_i915_wire_read_u64(reader);
		(void)drv_i915_wire_read_u32(reader);
		buffer_id = drv_i915_wire_read_u64(reader);
	}

	/* Decodes the number of regions, at most as many as a buffer records. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_OPS)
		return EINVAL;

	/* Resolves the two objects. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, buffer_id);
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, image_id);

	/* The direction decides the operation. */
	kind = XE_GFX_OP_COPY_IMAGE_TO_BUFFER;
	if (to_image != 0)
		kind = XE_GFX_OP_COPY_BUFFER_TO_IMAGE;

	/* Records one operation for each region. */
	for (index = 0U; index < count; index++) {
		op = xe_command_op(cmdbuf, kind);
		op->u.copy.buffer = buffer;
		op->u.copy.image = image;
		i915_vkc_dec_VkBufferImageCopy(reader, &session->arena, &op->u.copy.region);
	}

	/* Refuses a stream that ended inside the regions. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the regions are recorded. */
	return 0;
}

/*
 * vkCmdSetStencilCompareMask, WriteMask and Reference: [faceMask][value];
 * `which` is 0, 1 or 2 in that order.
 */
static int
xe_record_set_stencil(
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader,
	uint32_t which)
{
	struct xe_gfx_op *op;
	uint32_t faces;
	uint32_t value;

	/* Decodes the faces and the value. */
	faces = drv_i915_wire_read_u32(reader);
	value = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Records them. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_SET_STENCIL);
	op->u.stencil.which = which;
	op->u.stencil.faces = faces;
	op->u.stencil.value = value;

	/* Succeeded: the value is recorded. */
	return 0;
}

/* vkCmdSetDepthBias: [constant factor][clamp][slope factor], floats as their bits. */
static int
xe_record_set_depth_bias(
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint32_t values[3];
	uint32_t index;

	/* Decodes the three values. */
	for (index = 0U; index < 3U; index++)
		values[index] = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Records them. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_SET_DEPTH_BIAS);
	kern_memcpy(op->u.depth_bias, values, sizeof(op->u.depth_bias));

	/* Succeeded: the depth bias is recorded. */
	return 0;
}

/*
 * vkCmdClearDepthStencilImage: [image][layout][present]{[depth][stencil]}
 * [count][count]{VkImageSubresourceRange}, one clear recorded for each
 * range (libvulkan commands.c command_encode_depth_ranges: the depth and
 * the stencil of the aspects no range names are zero).
 */
static int
xe_record_clear_depth_image(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	VkImageSubresourceRange range;
	struct xe_gfx_image *image;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t present;
	uint64_t count;
	uint64_t index;
	uint32_t depth;
	uint32_t stencil;

	/* Decodes the image, past its layout. */
	identity = drv_i915_wire_read_u64(reader);
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, identity);
	(void)drv_i915_wire_read_u32(reader);

	/* Decodes the depth (its float bits) and the stencil value. */
	depth = 0U;
	stencil = 0U;
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U) {
		depth = drv_i915_wire_read_u32(reader);
		stencil = drv_i915_wire_read_u32(reader);
	}

	/* Decodes the number of ranges, at most sixteen. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_REGIONS)
		return EINVAL;

	/* Records one clear for each range, with the aspects and the layers it names. */
	for (index = 0U; index < count; index++) {
		/* A range the stream ends inside of reads as zeros; the recording is then refused below. */
		kern_memset(&range, 0, sizeof(range));
		i915_vkc_dec_VkImageSubresourceRange(reader, &session->arena, &range);
		op = xe_command_op(cmdbuf, XE_GFX_OP_CLEAR_DEPTH_IMAGE);
		op->u.clear_depth.image = image;
		op->u.clear_depth.aspects = range.aspectMask;
		op->u.clear_depth.depth = depth;
		op->u.clear_depth.stencil = stencil;
		op->u.clear_depth.base_level = range.baseMipLevel;
		op->u.clear_depth.level_count = range.levelCount;
		op->u.clear_depth.base_layer = range.baseArrayLayer;
		op->u.clear_depth.layer_count = range.layerCount;
	}

	/* Refuses a stream that ended inside the ranges. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the clears are recorded. */
	return 0;
}

/*
 * vkCmdDrawIndirect and vkCmdDrawIndexedIndirect: [buffer][offset][draw
 * count][stride].
 */
static int
xe_record_draw_indirect(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader,
	uint32_t indexed)
{
	struct xe_gfx_op *op;
	uint64_t identity;

	/* Decodes the buffer, the offset, the count and the stride into one operation. */
	identity = drv_i915_wire_read_u64(reader);
	op = xe_command_op(cmdbuf, XE_GFX_OP_DRAW_INDIRECT);
	op->u.draw_indirect.buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
	op->u.draw_indirect.offset = drv_i915_wire_read_u64(reader);
	op->u.draw_indirect.count = drv_i915_wire_read_u32(reader);
	op->u.draw_indirect.stride = drv_i915_wire_read_u32(reader);
	op->u.draw_indirect.indexed = indexed;
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the draws are recorded. */
	return 0;
}

/* vkCmdFillBuffer: [buffer][offset][size][word]. */
static int
xe_record_fill_buffer(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t identity;

	/* Decodes the buffer, the range and the word into one operation. */
	identity = drv_i915_wire_read_u64(reader);
	op = xe_command_op(cmdbuf, XE_GFX_OP_FILL_BUFFER);
	op->u.fill.buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
	op->u.fill.offset = drv_i915_wire_read_u64(reader);
	op->u.fill.size = drv_i915_wire_read_u64(reader);
	op->u.fill.word = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the fill is recorded. */
	return 0;
}

/*
 * vkCmdUpdateBuffer: [buffer][offset][size][count]{bytes}, recorded as one
 * operation for every XE_GFX_UPDATE_BYTES bytes.  Vulkan bounds the
 * bytes at 65536, a multiple of four.
 */
static int
xe_record_update_buffer(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_buffer *buffer;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t offset;
	uint64_t size;
	uint64_t count;
	uint64_t chunk;

	/* Decodes the buffer, the range and how many bytes follow. */
	identity = drv_i915_wire_read_u64(reader);
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
	offset = drv_i915_wire_read_u64(reader);
	size = drv_i915_wire_read_u64(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses bytes that do not match the size, or more than Vulkan allows. */
	if (count != size || size > 65536U)
		return EINVAL;

	/* Records the bytes a piece at a time, each piece at its own offset. */
	while (count != 0U) {
		chunk = count;
		if (chunk > XE_GFX_UPDATE_BYTES)
			chunk = XE_GFX_UPDATE_BYTES;
		op = xe_command_op(cmdbuf, XE_GFX_OP_UPDATE_BUFFER);
		op->u.fill.buffer = buffer;
		op->u.fill.offset = offset;
		op->u.fill.size = chunk;
		i915_vkc_read_bytes(reader, op->u.fill.bytes, (size_t)chunk);
		if (reader->error != 0)
			return EINVAL;
		offset += chunk;
		count -= chunk;
	}

	/* Succeeded: the update is recorded. */
	return 0;
}

/* vkCmdWriteTimestamp: [stage][pool][query]. */
static int
xe_record_write_timestamp(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_query_pool *pool;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint32_t query;

	/* Decodes the pool and the query, past the stage (every timestamp is taken once what came before has run). */
	(void)drv_i915_wire_read_u32(reader);
	identity = drv_i915_wire_read_u64(reader);
	query = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses an unknown pool. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, identity);
	if (pool == NULL)
		return EINVAL;

	/* Records the write. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_WRITE_TIMESTAMP);
	op->u.query.pool = pool;
	op->u.query.first = query;
	op->u.query.count = 1U;

	/* Succeeded: the timestamp is recorded. */
	return 0;
}

/* vkCmdCopyQueryPoolResults: [pool][first][count][buffer][offset][stride][flags]. */
static int
xe_record_copy_query_results(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_query_pool *pool;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t buffer_id;
	uint32_t first;
	uint32_t count;

	/* Decodes the pool and the range. */
	identity = drv_i915_wire_read_u64(reader);
	first = drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u32(reader);
	buffer_id = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses an unknown pool. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, identity);
	if (pool == NULL)
		return EINVAL;

	/* Records the copy with the buffer, the offset, the stride and the flags. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_COPY_QUERY_RESULTS);
	op->u.query_copy.pool = pool;
	op->u.query_copy.first = first;
	op->u.query_copy.count = count;
	op->u.query_copy.buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, buffer_id);
	op->u.query_copy.offset = drv_i915_wire_read_u64(reader);
	op->u.query_copy.stride = drv_i915_wire_read_u64(reader);
	op->u.query_copy.flags = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the copy is recorded. */
	return 0;
}

/*
 * vkCmdBeginQuery: [pool][query][flags]; vkCmdEndQuery: [pool][query];
 * vkCmdResetQueryPool: [pool][first][count].
 *
 * A begin and an end are one operation each; a reset is one operation for
 * every XE_VK_QUERY_RESET_CHUNK queries.  The control flags (precise) are
 * not acted on: the count is exact.
 */
static int
xe_record_query(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader,
	uint32_t opcode)
{
	struct xe_gfx_query_pool *pool;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint32_t first;
	uint32_t count;
	uint32_t chunk;

	/* Decodes the pool and the query, or the range of a reset. */
	identity = drv_i915_wire_read_u64(reader);
	first = drv_i915_wire_read_u32(reader);
	count = 1U;
	if (opcode == GPU_OP_CMD_BEGIN_QUERY || opcode == GPU_OP_CMD_RESET_QUERY_POOL)
		count = drv_i915_wire_read_u32(reader);
	if (opcode == GPU_OP_CMD_BEGIN_QUERY)
		count = 1U;
	if (reader->error != 0)
		return EINVAL;

	/* Refuses an unknown pool. */
	pool = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUERY_POOL, identity);
	if (pool == NULL)
		return EINVAL;

	/* A begin or an end. */
	if (opcode != GPU_OP_CMD_RESET_QUERY_POOL) {
		op = xe_command_op(cmdbuf, XE_GFX_OP_QUERY_BEGIN);
		if (opcode == GPU_OP_CMD_END_QUERY)
			op->kind = XE_GFX_OP_QUERY_END;
		op->u.query.pool = pool;
		op->u.query.first = first;
		op->u.query.count = 1U;
		return 0;
	}

	/* A reset, in chunks that fit one operation's room of the batch. */
	while (count != 0U) {
		chunk = count;
		if (chunk > XE_VK_QUERY_RESET_CHUNK)
			chunk = XE_VK_QUERY_RESET_CHUNK;
		op = xe_command_op(cmdbuf, XE_GFX_OP_QUERY_RESET);
		op->u.query.pool = pool;
		op->u.query.first = first;
		op->u.query.count = chunk;
		first += chunk;
		count -= chunk;
	}

	/* Succeeded: the query commands are recorded. */
	return 0;
}

/*
 * vkCmdBeginRenderPass (libvulkan commands.c command_encode_render_begin):
 * [present][sType][pNext][renderPass][framebuffer][VkRect2D][present][count]
 * {clear}[contents].  A clear is [0][tag][4][4 words] for a colour and
 * [1][depth bits][stencil] for a depth / stencil attachment.
 *
 * XXX: the whole attachment is cleared, not the render area.
 */
static int
xe_record_begin_pass(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	VkRect2D area;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t present;
	uint64_t length;
	uint64_t count;
	uint64_t index;
	uint32_t words[4];
	uint32_t is_depth;
	uint32_t word;

	/* Refuses a begin without its begin info. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_BEGIN_PASS);
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U) {
		(void)drv_i915_wire_read_u32(reader);
		return EINVAL;
	}

	/* Records the render pass, the framebuffer and the render area. */
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	op->u.begin.pass = drv_xe_vk_object_lookup(session, XE_VK_OBJ_RENDER_PASS, identity);
	identity = drv_i915_wire_read_u64(reader);
	op->u.begin.framebuffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_FRAMEBUFFER, identity);
	i915_vkc_dec_VkRect2D(reader, &session->arena, &area);
	op->u.begin.area.x = area.offset.x;
	op->u.begin.area.y = area.offset.y;
	op->u.begin.area.w = area.extent.width;
	op->u.begin.area.h = area.extent.height;

	/* Decodes the number of clear values, at most sixty-four. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > 64U)
		return EINVAL;

	/* Records the clear value of every attachment the operation has room for. */
	for (index = 0U; index < count; index++) {
		/* Decodes one clear value: a depth and stencil pair, or four colour words. */
		kern_memset(words, 0, sizeof(words));
		is_depth = drv_i915_wire_read_u32(reader);
		if (is_depth != 0U) {
			words[0] = drv_i915_wire_read_u32(reader);
			words[1] = drv_i915_wire_read_u32(reader);
		} else {
			(void)drv_i915_wire_read_u32(reader);
			length = drv_i915_wire_read_u64(reader);
			if (length != 4U)
				reader->error = 1;
			for (word = 0U; word < 4U; word++)
				words[word] = drv_i915_wire_read_u32(reader);
		}

		/* Keeps the value of an attachment the pass can have. */
		if (index < XE_GFX_MAX_ATTACHMENTS) {
			op->u.begin.clear_is_depth[index] = is_depth;
			kern_memcpy(op->u.begin.clear_words[index], words, sizeof(words));
			op->u.begin.clear_count = (uint32_t)index + 1U;
		}
	}

	/* Decodes the subpass contents. */
	(void)drv_i915_wire_read_u32(reader);

	/* Refuses a stream that ended inside the begin. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the begin and its clears are recorded. */
	return 0;
}

/*
 * vkCmdClearAttachments: [count][count]{aspect, colour index, is depth,
 * value}[count][count]{VkClearRect}.
 *
 * Every attachment and rectangle pair is one operation.  The pass has one
 * subpass, so a colour clear names one of the subpass's colour attachments
 * and a depth clear its depth attachment.  The rectangle's layers are
 * kept and cleared one by one.
 */
static int
xe_record_clear_attachments(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	VkClearRect rects[XE_GFX_MAX_CLEAR_RECTS];
	uint32_t is_depth[XE_GFX_MAX_ATTACHMENTS];
	uint32_t color_index[XE_GFX_MAX_ATTACHMENTS];
	uint32_t aspects[XE_GFX_MAX_ATTACHMENTS];
	uint32_t words[XE_GFX_MAX_ATTACHMENTS][4];
	uint64_t attachments;
	uint64_t count;
	uint64_t length;
	uint64_t index;
	uint64_t rect;
	uint32_t word;

	/* Decodes the number of attachments. */
	(void)drv_i915_wire_read_u32(reader);
	attachments = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || attachments > XE_GFX_MAX_ATTACHMENTS)
		return EINVAL;

	/* Decodes every attachment's aspects, colour index and value: a depth and stencil pair, or four colour words. */
	for (index = 0U; index < attachments; index++) {
		kern_memset(words[index], 0, sizeof(words[index]));
		aspects[index] = drv_i915_wire_read_u32(reader);
		color_index[index] = drv_i915_wire_read_u32(reader);
		is_depth[index] = drv_i915_wire_read_u32(reader);
		if (is_depth[index] != 0U) {
			words[index][0] = drv_i915_wire_read_u32(reader);
			words[index][1] = drv_i915_wire_read_u32(reader);
		} else {
			(void)drv_i915_wire_read_u32(reader);
			length = drv_i915_wire_read_u64(reader);
			if (length != 4U)
				reader->error = 1;
			for (word = 0U; word < 4U; word++)
				words[index][word] = drv_i915_wire_read_u32(reader);
		}
	}

	/* Decodes the rectangles. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_CLEAR_RECTS)
		return EINVAL;
	for (rect = 0U; rect < count; rect++)
		i915_vkc_dec_VkClearRect(reader, &session->arena, &rects[rect]);
	if (reader->error != 0)
		return EINVAL;

	/* Records one clear for every attachment and rectangle. */
	for (index = 0U; index < attachments; index++) {
		for (rect = 0U; rect < count; rect++) {
			op = xe_command_op(cmdbuf, XE_GFX_OP_CLEAR_ATTACHMENT);
			op->u.clear_attachment.is_depth = is_depth[index];
			op->u.clear_attachment.color_index = color_index[index];
			op->u.clear_attachment.aspects = aspects[index];
			kern_memcpy(op->u.clear_attachment.words, words[index], sizeof(words[index]));
			op->u.clear_attachment.rect.x = rects[rect].rect.offset.x;
			op->u.clear_attachment.rect.y = rects[rect].rect.offset.y;
			op->u.clear_attachment.rect.w = rects[rect].rect.extent.width;
			op->u.clear_attachment.rect.h = rects[rect].rect.extent.height;
			op->u.clear_attachment.base_layer = rects[rect].baseArrayLayer;
			op->u.clear_attachment.layer_count = rects[rect].layerCount;
		}
	}

	/* Succeeded: every clear is recorded. */
	return 0;
}

/*
 * vkCmdBindVertexBuffers: [first][present][count]{buffer}[count]{offset}.
 *
 * Every binding is one operation.
 */
static int
xe_record_bind_vertex(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t offsets;
	uint64_t count;
	uint64_t index;
	uint32_t first;
	uint32_t first_op;

	/* Decodes the first binding and the number of buffers. */
	first = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_VERTEX_BINDINGS)
		return EINVAL;

	/* Records the buffer of every binding, the first at first_op. */
	first_op = xe_command_op_mark(cmdbuf);
	for (index = 0U; index < count; index++) {
		op = xe_command_op(cmdbuf, XE_GFX_OP_BIND_VERTEX_BUFFER);
		op->u.vertex.binding = first + (uint32_t)index;
		identity = drv_i915_wire_read_u64(reader);
		op->u.vertex.buffer = xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_BUFFER, identity);
	}

	/* Refuses an offset array of another length. */
	offsets = drv_i915_wire_read_u64(reader);
	if (offsets != count)
		reader->error = 1;

	/* Records the offset of every binding, each found by its place (the list may have moved). */
	for (index = 0U; reader->error == 0 && index < count; index++) {
		op = xe_command_op_at(cmdbuf, first_op + (uint32_t)index);
		op->u.vertex.offset = drv_i915_wire_read_u64(reader);
	}

	/* Refuses a stream that ended inside the bindings. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the bindings are recorded. */
	return 0;
}

/*
 * vkCmdBindDescriptorSets: [bind point][layout][first][present][count]{set}
 * [present][count]{dynamic offset}.
 *
 * Every set is one operation, which keeps the dynamic offsets of its
 * dynamic uniform buffers (see xe_record_dynamic_offsets()).
 */
static int
xe_record_bind_descriptor_sets(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	uint32_t offsets[XE_GFX_MAX_DYNAMIC_OFFSETS];
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t count;
	uint64_t set_count;
	uint64_t index;
	uint32_t first;
	uint32_t first_op;
	uint32_t bind_point;
	int error;

	/* Decodes the bind point, the layout, the first set and the number of sets, at most four. */
	bind_point = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	first = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	set_count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || set_count > XE_GFX_MAX_SETS)
		return EINVAL;

	/* Records every set, the first at first_op. */
	first_op = xe_command_op_mark(cmdbuf);
	for (index = 0U; index < set_count; index++) {
		op = xe_command_op(cmdbuf, XE_GFX_OP_BIND_DESCRIPTOR_SET);
		op->u.descriptor.bind_point = bind_point;
		op->u.descriptor.set = first + (uint32_t)index;
		identity = drv_i915_wire_read_u64(reader);
		op->u.descriptor.dset = xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_DESCRIPTOR_SET, identity);

		/* Says so when the identity names no set of the session: the draws that sample it are refused. */
		if (op->u.descriptor.dset == NULL)
			xe_command_unknown_set(first + (uint32_t)index, identity);
	}

	/* Decodes the number of dynamic offsets, at most sixty-four. */
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_DYNAMIC_OFFSETS)
		return EINVAL;

	/* Decodes the dynamic offsets. */
	for (index = 0U; index < count; index++)
		offsets[index] = drv_i915_wire_read_u32(reader);

	/* Refuses a stream that ended inside the offsets. */
	if (reader->error != 0)
		return EINVAL;

	/* Hands the offsets to the dynamic uniform buffers of the sets. */
	error = xe_record_dynamic_offsets(cmdbuf, first_op, (uint32_t)set_count, offsets, (uint32_t)count);
	if (error != 0)
		return error;

	/* Succeeded: the sets and their dynamic offsets are recorded. */
	return 0;
}


/* Logs a bind of an identity that names no descriptor set of the session, the first 16 of them. */
static void
xe_command_unknown_set(
	uint32_t set,
	uint64_t identity)
{
	static unsigned said;

	/* Only the first ones. */
	if (said >= 16U)
		return;
	said++;
	kern_logf("xe: vk: vkCmdBindDescriptorSets: set %u is 0x%llx, not a descriptor set of the session\n",
		  set,
		  (unsigned long long)identity);
}
/*
 * Gives each dynamic uniform or storage buffer of the bound sets its dynamic
 * offset.
 *
 * Vulkan takes the offsets in the order of the sets, and within a set in the
 * order of the binding numbers, uniform and storage buffers alike.  The sets'
 * operations are the set_count ones from place first_op of the command
 * buffer's list.  Returns EINVAL when the offsets and the dynamic buffers do
 * not pair up.  An array of dynamic buffers takes an offset for each of its
 * elements, in order.
 */
static int
xe_record_dynamic_offsets(
	struct xe_gfx_cmdbuf *cmdbuf,
	uint32_t first_op,
	uint32_t set_count,
	const uint32_t *offsets,
	uint32_t offset_count)
{
	const struct xe_gfx_dsl *layout;
	struct xe_gfx_op *op;
	uint32_t set;
	uint32_t entry;
	uint32_t next;
	uint32_t count;

	/* Walks the sets in order using precomputed dynamic bindings on each layout. */
	next = 0U;
	for (set = 0U; set < set_count; set++) {
		op = xe_command_op_at(cmdbuf, first_op + set);
		layout = (op->u.descriptor.dset != NULL) ? op->u.descriptor.dset->layout : NULL;
		if (layout == NULL)
			continue;
		if (layout->dynamic_overflow != 0U) {
			kern_logf("xe: vk: XXX vkCmdBindDescriptorSets: more than %u dynamic buffers in one set\n",
				  XE_GFX_MAX_DYNAMIC_BUFFERS);
			return ENOTSUP;
		}
		count = layout->dynamic_count;
		if (count > offset_count - next) {
			kern_logf("xe: vk: vkCmdBindDescriptorSets: %u dynamic offsets for more dynamic buffers\n", offset_count);
			return EINVAL;
		}
		for (entry = 0U; entry < count; entry++) {
			op->u.descriptor.dynamic_bindings[entry] = layout->dynamic_bindings[entry];
			op->u.descriptor.dynamic_offsets[entry] = offsets[next++];
		}
		op->u.descriptor.dynamic_count = count;
	}

	/* Refuses a bind with more offsets than dynamic buffers. */
	if (next != offset_count) {
		kern_logf("xe: vk: vkCmdBindDescriptorSets: %u dynamic offsets for %u dynamic buffers\n", offset_count, next);
		return EINVAL;
	}

	/* Succeeded: every dynamic buffer has its offset. */
	return 0;
}

/*
 * vkCmdSetBlendConstants: [count]{float}, four floats.
 */
static int
xe_record_set_blend_constants(
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t count;
	uint32_t index;

	/* Decodes the count, which is four. */
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count != 4U)
		return EINVAL;

	/* Records the four constants as float bits. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_SET_BLEND_CONSTANTS);
	for (index = 0U; index < 4U; index++)
		op->u.blend_constants[index] = drv_i915_wire_read_u32(reader);

	/* Refuses a stream that ended inside the constants. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the blend constants are recorded. */
	return 0;
}

/*
 * vkCmdSetLineWidth: [width].  The value is decoded and dropped (OpenGL ES
 * sets it with every pipeline): lines are drawn one pixel wide, the one
 * width the device reports (lineWidthRange); a width other than 1 is said
 * once.
 */
static int
xe_record_set_unused(
	uint32_t opcode,
	struct i915_wire_reader *reader)
{
	static int wide_said;
	uint32_t words;
	uint32_t first;
	uint32_t index;

	/* The words the command carries (floats as their bits). */
	words = 1U;
	first = drv_i915_wire_read_u32(reader);
	for (index = 1U; index < words; index++)
		(void)drv_i915_wire_read_u32(reader);

	/* Refuses a stream that ended inside the values. */
	if (reader->error != 0)
		return EINVAL;

	/* A line width other than 1.0 (0x3f800000) is not drawn as asked. */
	if (opcode == GPU_OP_CMD_SET_LINE_WIDTH && first != 0x3f800000U && !wide_said) {
		kern_logf("xe: vk: XXX unimplemented path: lines of a width other than 1 (drawn one pixel wide)\n");
		wide_said = 1;
	}

	/* Succeeded: the values are decoded. */
	return 0;
}

/*
 * vkCmdPushConstants: [layout][stages][offset][size][count]{bytes}.
 *
 * XXX: one block is shared by every stage; the stages are not kept.
 */
static int
xe_record_push_constants(
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t count;

	/* Decodes the range of the update. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_PUSH_CONSTANTS);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	op->u.push.offset = drv_i915_wire_read_u32(reader);
	op->u.push.size = drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);

	/* Refuses a stream that ended inside the range. */
	if (reader->error != 0)
		return EINVAL;

	/* Refuses bytes that do not match the declared size. */
	if (count != op->u.push.size)
		return EINVAL;

	/* Refuses a range that starts past the push constant block. */
	if (op->u.push.offset > XE_GFX_PUSH_BYTES)
		return EINVAL;

	/* Refuses a range that runs past the end of the block. */
	if (count > XE_GFX_PUSH_BYTES - op->u.push.offset)
		return EINVAL;

	/* Records the bytes. */
	i915_vkc_read_bytes(reader, op->u.push.bytes, (size_t)count);
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the update is recorded. */
	return 0;
}

/* vkCmdBindIndexBuffer: [buffer][offset][index type]. */
static int
xe_record_bind_index(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t identity;

	/* Records the buffer, the offset and the index type. */
	op = xe_command_op(cmdbuf, XE_GFX_OP_BIND_INDEX_BUFFER);
	identity = drv_i915_wire_read_u64(reader);
	op->u.index.buffer = xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_BUFFER, identity);
	op->u.index.offset = drv_i915_wire_read_u64(reader);
	op->u.index.type = drv_i915_wire_read_u32(reader);

	/* Refuses a stream that ended inside the bind. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the bind is recorded. */
	return 0;
}

/*
 * vkCmdSetViewport: [first][count][count]{VkViewport}.
 *
 * A pipeline has one viewport, so only viewport 0 is recorded; the others
 * are decoded and not kept.
 */
static int
xe_record_set_viewport(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	VkViewport viewport;
	struct xe_gfx_op *op;
	uint64_t count;
	uint64_t index;
	uint32_t first;

	/* Decodes the first viewport and the number of viewports, at most sixteen. */
	first = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_REGIONS)
		return EINVAL;

	/* Decodes every viewport and records the one that lands on viewport 0. */
	for (index = 0U; index < count; index++) {
		kern_memset(&viewport, 0, sizeof(viewport));
		i915_vkc_dec_VkViewport(reader, &session->arena, &viewport);
		if (reader->error != 0)
			return EINVAL;

		/* Keeps viewport 0 as float bits; the others have no place in the pipeline. */
		if ((uint64_t)first + index == 0U) {
			op = xe_command_op(cmdbuf, XE_GFX_OP_SET_VIEWPORT);
			kern_memcpy(&op->u.viewport[0], &viewport.x, sizeof(op->u.viewport[0]));
			kern_memcpy(&op->u.viewport[1], &viewport.y, sizeof(op->u.viewport[1]));
			kern_memcpy(&op->u.viewport[2], &viewport.width, sizeof(op->u.viewport[2]));
			kern_memcpy(&op->u.viewport[3], &viewport.height, sizeof(op->u.viewport[3]));
			kern_memcpy(&op->u.viewport[4], &viewport.minDepth, sizeof(op->u.viewport[4]));
			kern_memcpy(&op->u.viewport[5], &viewport.maxDepth, sizeof(op->u.viewport[5]));
		}
	}

	/* Succeeded: viewport 0, when it was set, is recorded. */
	return 0;
}

/*
 * vkCmdSetScissor: [first][count][count]{VkRect2D}.
 *
 * A pipeline has one scissor, so only scissor 0 is recorded; the others are
 * decoded and not kept.
 */
static int
xe_record_set_scissor(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	VkRect2D scissor;
	struct xe_gfx_op *op;
	uint64_t count;
	uint64_t index;
	uint32_t first;

	/* Decodes the first scissor and the number of scissors, at most sixteen. */
	first = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_REGIONS)
		return EINVAL;

	/* Decodes every scissor and records the one that lands on scissor 0. */
	for (index = 0U; index < count; index++) {
		kern_memset(&scissor, 0, sizeof(scissor));
		i915_vkc_dec_VkRect2D(reader, &session->arena, &scissor);
		if (reader->error != 0)
			return EINVAL;

		/* Keeps scissor 0; the others have no place in the pipeline. */
		if ((uint64_t)first + index == 0U) {
			op = xe_command_op(cmdbuf, XE_GFX_OP_SET_SCISSOR);
			op->u.scissor = scissor;
		}
	}

	/* Succeeded: scissor 0, when it was set, is recorded. */
	return 0;
}

/*
 * vkCmdCopyBuffer: [src][dst][region count][count]{VkBufferCopy}.
 *
 * Every region is one operation.
 */
static int
xe_record_copy_buffer(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_buffer *src;
	struct xe_gfx_buffer *dst;
	struct xe_gfx_op *op;
	uint64_t identity;
	uint64_t count;
	uint64_t index;

	/* Decodes the two buffers and the number of regions, at most as many as a buffer records. */
	identity = drv_i915_wire_read_u64(reader);
	src = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
	identity = drv_i915_wire_read_u64(reader);
	dst = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
	(void)drv_i915_wire_read_u32(reader);
	count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || count > XE_GFX_MAX_OPS)
		return EINVAL;

	/* Records one operation for each region. */
	for (index = 0U; index < count; index++) {
		op = xe_command_op(cmdbuf, XE_GFX_OP_COPY_BUFFER);
		op->u.buffer_copy.src = src;
		op->u.buffer_copy.dst = dst;
		i915_vkc_dec_VkBufferCopy(reader, &session->arena, &op->u.buffer_copy.region);
	}

	/* Refuses a stream that ended inside the regions. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the regions are recorded. */
	return 0;
}

/*
 * Records one vkCmd* into the command buffer it names.
 *
 * Returns ENOTSUP for a recording the module does not implement.
 */
static int
xe_command_wire_room(
	struct xe_gfx_cmdbuf *cmdbuf,
	size_t bytes)
{
	uint8_t *grown;
	size_t need;
	uint32_t capacity;

	if (bytes > XE_GFX_WIRE_MAX || (size_t)cmdbuf->wire_used > XE_GFX_WIRE_MAX - bytes)
		return ENOMEM;
	need = (size_t)cmdbuf->wire_used + bytes;
	if (need <= cmdbuf->wire_capacity)
		return 0;

	capacity = cmdbuf->wire_capacity != 0U ? cmdbuf->wire_capacity : XE_GFX_WIRE_FIRST;
	while ((size_t)capacity < need) {
		if (capacity >= XE_GFX_WIRE_MAX)
			return ENOMEM;
		capacity = (capacity <= XE_GFX_WIRE_MAX / 2U) ? (capacity * 2U) : XE_GFX_WIRE_MAX;
	}
	grown = kern_malloc(capacity);
	if (grown == NULL)
		return ENOMEM;
	if (cmdbuf->wire_used != 0U)
		kern_memcpy(grown, cmdbuf->wire, cmdbuf->wire_used);
	if (cmdbuf->wire != NULL)
		kern_free(cmdbuf->wire);
	cmdbuf->wire = grown;
	cmdbuf->wire_capacity = capacity;
	return 0;
}

static void
xe_cmdbuf_ref_add(
	struct xe_gfx_cmdbuf *cmdbuf,
	void *object)
{
	void **grown;
	uint32_t capacity;
	uint32_t idx;

	if (cmdbuf == NULL || object == NULL || cmdbuf->is_scratch)
		return;
	for (idx = 0U; idx < XE_GFX_MRU_SIZE; idx++) {
		if (cmdbuf->mru_ref[idx] == object)
			return;
	}
	if (cmdbuf->ref_count == cmdbuf->ref_capacity) {
		if (cmdbuf->ref_capacity >= XE_GFX_REFS_MAX) {
			cmdbuf->overflow = 1;
			return;
		}
		capacity = cmdbuf->ref_capacity != 0U ? cmdbuf->ref_capacity * 2U : XE_GFX_REFS_FIRST;
		grown = kern_malloc((size_t)capacity * sizeof(*grown));
		if (grown == NULL) {
			cmdbuf->overflow = 1;
			return;
		}
		if (cmdbuf->ref_count != 0U)
			kern_memcpy(grown, cmdbuf->refs, (size_t)cmdbuf->ref_count * sizeof(*grown));
		if (cmdbuf->refs != NULL)
			kern_free(cmdbuf->refs);
		cmdbuf->refs = grown;
		cmdbuf->ref_capacity = capacity;
	}
	cmdbuf->refs[cmdbuf->ref_count++] = object;
	cmdbuf->mru_ref[cmdbuf->mru_ref_next] = object;
	cmdbuf->mru_ref_next = (cmdbuf->mru_ref_next + 1U) % XE_GFX_MRU_SIZE;
}

static void
xe_cmdbuf_ref_op(
	struct xe_gfx_cmdbuf *cmdbuf,
	const struct xe_gfx_op *op)
{
	switch (op->kind) {
	case XE_GFX_OP_QUERY_BEGIN:
	case XE_GFX_OP_QUERY_END:
	case XE_GFX_OP_QUERY_RESET:
	case XE_GFX_OP_WRITE_TIMESTAMP:
		xe_cmdbuf_ref_add(cmdbuf, op->u.query.pool);
		break;
	case XE_GFX_OP_COPY_BUFFER_TO_IMAGE:
	case XE_GFX_OP_COPY_IMAGE_TO_BUFFER:
		xe_cmdbuf_ref_add(cmdbuf, op->u.copy.buffer);
		xe_cmdbuf_ref_add(cmdbuf, op->u.copy.image);
		break;
	case XE_GFX_OP_COPY_IMAGE:
	case XE_GFX_OP_BLIT_IMAGE:
	case XE_GFX_OP_RESOLVE_IMAGE:
		xe_cmdbuf_ref_add(cmdbuf, op->u.image_copy.src);
		xe_cmdbuf_ref_add(cmdbuf, op->u.image_copy.dst);
		break;
	case XE_GFX_OP_CLEAR_IMAGE:
		xe_cmdbuf_ref_add(cmdbuf, op->u.clear_image.image);
		break;
	case XE_GFX_OP_CLEAR_DEPTH_IMAGE:
		xe_cmdbuf_ref_add(cmdbuf, op->u.clear_depth.image);
		break;
	case XE_GFX_OP_BEGIN_PASS:
		xe_cmdbuf_ref_add(cmdbuf, op->u.begin.pass);
		xe_cmdbuf_ref_add(cmdbuf, op->u.begin.framebuffer);
		break;
	case XE_GFX_OP_BIND_PIPELINE:
		xe_cmdbuf_ref_add(cmdbuf, op->u.pipeline);
		break;
	case XE_GFX_OP_BIND_VERTEX_BUFFER:
		xe_cmdbuf_ref_add(cmdbuf, op->u.vertex.buffer);
		break;
	case XE_GFX_OP_BIND_INDEX_BUFFER:
		xe_cmdbuf_ref_add(cmdbuf, op->u.index.buffer);
		break;
	case XE_GFX_OP_BIND_DESCRIPTOR_SET:
		xe_cmdbuf_ref_add(cmdbuf, op->u.descriptor.dset);
		break;
	case XE_GFX_OP_COPY_BUFFER:
		xe_cmdbuf_ref_add(cmdbuf, op->u.buffer_copy.src);
		xe_cmdbuf_ref_add(cmdbuf, op->u.buffer_copy.dst);
		break;
	case XE_GFX_OP_FILL_BUFFER:
	case XE_GFX_OP_UPDATE_BUFFER:
		xe_cmdbuf_ref_add(cmdbuf, op->u.fill.buffer);
		break;
	case XE_GFX_OP_COPY_QUERY_RESULTS:
		xe_cmdbuf_ref_add(cmdbuf, op->u.query_copy.pool);
		xe_cmdbuf_ref_add(cmdbuf, op->u.query_copy.buffer);
		break;
	case XE_GFX_OP_DRAW_INDIRECT:
		xe_cmdbuf_ref_add(cmdbuf, op->u.draw_indirect.buffer);
		break;
	case XE_GFX_OP_DISPATCH_INDIRECT:
		xe_cmdbuf_ref_add(cmdbuf, op->u.dispatch_indirect.buffer);
		break;
	default:
		break;
	}
}

static int
xe_record_skip_bytes(
	struct i915_wire_reader *reader,
	size_t bytes)
{
	if (bytes > reader->size - reader->offset) {
		reader->error = EINVAL;
		return EINVAL;
	}
	reader->offset += bytes;
	return 0;
}

static void *
xe_lookup_mru(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	enum xe_vk_object_kind kind,
	uint64_t identity)
{
	void *object;
	uint32_t idx;

	if (identity == 0ULL)
		return NULL;
	if (cmdbuf != NULL) {
		for (idx = 0U; idx < XE_GFX_MRU_SIZE; idx++) {
			if (cmdbuf->mru_id[idx] == identity && cmdbuf->mru_kind[idx] == kind)
				return cmdbuf->mru_obj[idx];
		}
	}
	object = drv_xe_vk_object_lookup(session, kind, identity);
	if (cmdbuf != NULL && object != NULL) {
		cmdbuf->mru_kind[cmdbuf->mru_next] = kind;
		cmdbuf->mru_id[cmdbuf->mru_next] = identity;
		cmdbuf->mru_obj[cmdbuf->mru_next] = object;
		cmdbuf->mru_next = (cmdbuf->mru_next + 1U) % XE_GFX_MRU_SIZE;
	}
	return object;
}

static int
xe_record_skip_hot(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	int *skipped)
{
	uint64_t count;
	uint64_t extra;
	uint64_t index;
	uint64_t identity;
	uint32_t size;

	*skipped = 1;
	switch (opcode) {
	case GPU_OP_CMD_DRAW:
		return xe_record_skip_bytes(reader, 16U);
	case GPU_OP_CMD_DRAW_INDEXED:
		return xe_record_skip_bytes(reader, 20U);
	case GPU_OP_CMD_BIND_PIPELINE:
		(void)drv_i915_wire_read_u32(reader);
		identity = drv_i915_wire_read_u64(reader);
		if (reader->error != 0)
			return EINVAL;
		xe_cmdbuf_ref_add(cmdbuf, xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_PIPELINE, identity));
		return 0;
	case GPU_OP_CMD_BIND_DESCRIPTOR_SETS:
		(void)drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u64(reader);
		(void)drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || count > XE_GFX_MAX_SETS)
			return EINVAL;
		for (index = 0U; index < count; index++) {
			identity = drv_i915_wire_read_u64(reader);
			xe_cmdbuf_ref_add(cmdbuf, xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_DESCRIPTOR_SET, identity));
		}
		(void)drv_i915_wire_read_u32(reader);
		extra = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || extra > XE_GFX_MAX_DYNAMIC_OFFSETS)
			return EINVAL;
		return xe_record_skip_bytes(reader, (size_t)extra * 4U);
	case GPU_OP_CMD_PUSH_CONSTANTS:
		(void)drv_i915_wire_read_u64(reader);
		(void)drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u32(reader);
		size = drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || count != size || size > 128U)
			return EINVAL;
		return xe_record_skip_bytes(reader, size);
	case GPU_OP_CMD_BIND_VERTEX_BUFFERS:
		(void)drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || count > 64U)
			return EINVAL;
		for (index = 0U; index < count; index++) {
			identity = drv_i915_wire_read_u64(reader);
			xe_cmdbuf_ref_add(cmdbuf, xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_BUFFER, identity));
		}
		extra = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || extra > 64U)
			return EINVAL;
		return xe_record_skip_bytes(reader, (size_t)extra * 8U);
	case GPU_OP_CMD_BIND_INDEX_BUFFER:
		identity = drv_i915_wire_read_u64(reader);
		if (xe_record_skip_bytes(reader, 12U) != 0)
			return EINVAL;
		xe_cmdbuf_ref_add(cmdbuf, xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_BUFFER, identity));
		return 0;
	default:
		*skipped = 0;
		return 0;
	}
}

static int
xe_record_decode_ops(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	uint32_t opcode,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op *op;
	uint64_t identity;
	int error;

	/* Records the operation the opcode names. */
	switch (opcode) {
	case GPU_OP_CMD_BIND_PIPELINE:
		/* vkCmdBindPipeline: [bind point][pipeline]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_BIND_PIPELINE);
		(void)drv_i915_wire_read_u32(reader);
		identity = drv_i915_wire_read_u64(reader);
		op->u.pipeline = xe_lookup_mru(session, cmdbuf, XE_VK_OBJ_PIPELINE, identity);
		break;
	case GPU_OP_CMD_SET_VIEWPORT:
		/* vkCmdSetViewport */
		error = xe_record_set_viewport(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_SET_SCISSOR:
		/* vkCmdSetScissor */
		error = xe_record_set_scissor(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_SET_LINE_WIDTH:
		/* vkCmdSetLineWidth: the draws draw lines one pixel wide, the one width offered. */
		error = xe_record_set_unused(opcode, reader);
		return error;
	case GPU_OP_CMD_SET_DEPTH_BIAS:
		/* vkCmdSetDepthBias */
		error = xe_record_set_depth_bias(cmdbuf, reader);
		return error;
	case GPU_OP_CMD_DRAW_INDIRECT:
		/* vkCmdDrawIndirect */
		error = xe_record_draw_indirect(session, cmdbuf, reader, 0U);
		return error;
	case GPU_OP_CMD_DRAW_INDEXED_INDIRECT:
		/* vkCmdDrawIndexedIndirect */
		error = xe_record_draw_indirect(session, cmdbuf, reader, 1U);
		return error;
	case GPU_OP_CMD_CLEAR_DEPTH_STENCIL_IMAGE:
		/* vkCmdClearDepthStencilImage */
		error = xe_record_clear_depth_image(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_FILL_BUFFER:
		/* vkCmdFillBuffer */
		error = xe_record_fill_buffer(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_UPDATE_BUFFER:
		/* vkCmdUpdateBuffer */
		error = xe_record_update_buffer(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_WRITE_TIMESTAMP:
		/* vkCmdWriteTimestamp */
		error = xe_record_write_timestamp(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_COPY_QUERY_POOL_RESULTS:
		/* vkCmdCopyQueryPoolResults */
		error = xe_record_copy_query_results(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_SET_BLEND_CONSTANTS:
		/* vkCmdSetBlendConstants */
		error = xe_record_set_blend_constants(cmdbuf, reader);
		return error;
	case GPU_OP_CMD_BIND_DESCRIPTOR_SETS:
		/* vkCmdBindDescriptorSets */
		error = xe_record_bind_descriptor_sets(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_BIND_INDEX_BUFFER:
		/* vkCmdBindIndexBuffer */
		error = xe_record_bind_index(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_BIND_VERTEX_BUFFERS:
		/* vkCmdBindVertexBuffers */
		error = xe_record_bind_vertex(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_DRAW:
		/* vkCmdDraw: [vertices][instances][first vertex][first instance]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_DRAW);
		op->u.draw.vertex_count = drv_i915_wire_read_u32(reader);
		op->u.draw.instance_count = drv_i915_wire_read_u32(reader);
		op->u.draw.first_vertex = drv_i915_wire_read_u32(reader);
		op->u.draw.first_instance = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_DISPATCH:
		/* vkCmdDispatch: [groups x][groups y][groups z]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_DISPATCH);
		op->u.dispatch.groups[0] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.groups[1] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.groups[2] = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_DISPATCH_BASE:
		/* vkCmdDispatchBase: [base x][base y][base z][groups x][groups y][groups z]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_DISPATCH);
		op->u.dispatch.base[0] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.base[1] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.base[2] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.groups[0] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.groups[1] = drv_i915_wire_read_u32(reader);
		op->u.dispatch.groups[2] = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_DISPATCH_INDIRECT:
		/* vkCmdDispatchIndirect: [buffer][offset]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_DISPATCH_INDIRECT);
		identity = drv_i915_wire_read_u64(reader);
		op->u.dispatch_indirect.buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, identity);
		op->u.dispatch_indirect.offset = drv_i915_wire_read_u64(reader);
		break;
	case GPU_OP_CMD_DRAW_INDEXED:
		/* vkCmdDrawIndexed: [indices][instances][first index][vertex offset][first instance]. */
		op = xe_command_op(cmdbuf, XE_GFX_OP_DRAW_INDEXED);
		op->u.draw_indexed.index_count = drv_i915_wire_read_u32(reader);
		op->u.draw_indexed.instance_count = drv_i915_wire_read_u32(reader);
		op->u.draw_indexed.first_index = drv_i915_wire_read_u32(reader);
		op->u.draw_indexed.vertex_offset = (int32_t)drv_i915_wire_read_u32(reader);
		op->u.draw_indexed.first_instance = drv_i915_wire_read_u32(reader);
		break;
	case GPU_OP_CMD_COPY_BUFFER:
		/* vkCmdCopyBuffer */
		error = xe_record_copy_buffer(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_COPY_IMAGE:
		/* vkCmdCopyImage */
		error = xe_record_image_copy(session, cmdbuf, reader, XE_GFX_OP_COPY_IMAGE);
		return error;
	case GPU_OP_CMD_BLIT_IMAGE:
		/* vkCmdBlitImage */
		error = xe_record_image_copy(session, cmdbuf, reader, XE_GFX_OP_BLIT_IMAGE);
		return error;
	case GPU_OP_CMD_RESOLVE_IMAGE:
		/* vkCmdResolveImage */
		error = xe_record_image_copy(session, cmdbuf, reader, XE_GFX_OP_RESOLVE_IMAGE);
		return error;
	case GPU_OP_CMD_CLEAR_COLOR_IMAGE:
		/* vkCmdClearColorImage */
		error = xe_record_clear_image(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_CLEAR_ATTACHMENTS:
		/* vkCmdClearAttachments */
		error = xe_record_clear_attachments(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_COPY_BUFFER_TO_IMAGE:
		/* vkCmdCopyBufferToImage */
		error = xe_record_buffer_image_copy(session, cmdbuf, reader, 1);
		return error;
	case GPU_OP_CMD_COPY_IMAGE_TO_BUFFER:
		/* vkCmdCopyImageToBuffer */
		error = xe_record_buffer_image_copy(session, cmdbuf, reader, 0);
		return error;
	case GPU_OP_CMD_SET_STENCIL_COMPARE_MASK:
	case GPU_OP_CMD_SET_STENCIL_WRITE_MASK:
	case GPU_OP_CMD_SET_STENCIL_REFERENCE:
		/* vkCmdSetStencilCompareMask, vkCmdSetStencilWriteMask, vkCmdSetStencilReference */
		error = xe_record_set_stencil(cmdbuf, reader, opcode - 100U);
		return error;
	case GPU_OP_CMD_PIPELINE_BARRIER:
		/* vkCmdPipelineBarrier */
		error = xe_record_barrier(session, reader);
		return error;
	case GPU_OP_CMD_BEGIN_QUERY:
	case GPU_OP_CMD_END_QUERY:
	case GPU_OP_CMD_RESET_QUERY_POOL:
		/* vkCmdBeginQuery, vkCmdEndQuery, vkCmdResetQueryPool */
		error = xe_record_query(session, cmdbuf, reader, opcode);
		return error;
	case GPU_OP_CMD_PUSH_CONSTANTS:
		/* vkCmdPushConstants */
		error = xe_record_push_constants(cmdbuf, reader);
		return error;
	case GPU_OP_CMD_BEGIN_RENDER_PASS:
		/* vkCmdBeginRenderPass */
		error = xe_record_begin_pass(session, cmdbuf, reader);
		return error;
	case GPU_OP_CMD_END_RENDER_PASS:
		/* vkCmdEndRenderPass */
		(void)xe_command_op(cmdbuf, XE_GFX_OP_END_PASS);
		break;
	default:
		return ENOTSUP;
	}

	/* Refuses a stream that ended inside the recording. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the operation is decoded. */
	return 0;
}

/*
 * Records a video coding command into an operation holding its record.
 *
 * A record that cannot be made overflows the recording, so its end fails;
 * a recording with nowhere to go drops the record.
 */
static int
xe_record_video(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf,
	uint32_t opcode,
	struct i915_wire_reader *reader)
{
	struct xe_video_command *command;
	enum xe_gfx_op_kind kind;
	struct xe_gfx_op *op;
	int error;

	/* The operation kind of the command. */
	kind = XE_GFX_OP_VIDEO_DECODE;
	if (opcode == GPU_OP_CMD_ENCODE_VIDEO)
		kind = XE_GFX_OP_VIDEO_ENCODE;
	else if (opcode == GPU_OP_CMD_BEGIN_VIDEO_CODING)
		kind = XE_GFX_OP_VIDEO_BEGIN;
	else if (opcode == GPU_OP_CMD_END_VIDEO_CODING)
		kind = XE_GFX_OP_VIDEO_END;
	else if (opcode == GPU_OP_CMD_CONTROL_VIDEO_CODING)
		kind = XE_GFX_OP_VIDEO_CONTROL;

	/* Decodes the command into its record. */
	command = NULL;
	error = drv_xe_video_record(session, opcode, reader, &command);
	if (error == ENOMEM) {
		if (cmdbuf != NULL)
			cmdbuf->overflow = 1;
		return 0;
	}
	if (error != 0)
		return error;

	/* Hands the record to the operation; a discarded operation drops it. */
	op = xe_command_op(cmdbuf, kind);
	if (op == &xe_command_discard_op) {
		drv_xe_video_command_free(command);
		kern_memset(&xe_command_discard_op, 0, sizeof(xe_command_discard_op));
		return 0;
	}
	op->u.video = command;

	/* Succeeded: the command is recorded. */
	return 0;
}

/* Whether a command buffer holds a video coding command. */
static int
xe_command_has_video(
	const struct xe_gfx_cmdbuf *cmdbuf)
{
	uint32_t index;

	/* Looks for the first video operation. */
	for (index = 0U; index < cmdbuf->op_count; index++) {
		if (cmdbuf->ops[index].kind == XE_GFX_OP_VIDEO_BEGIN ||
		    cmdbuf->ops[index].kind == XE_GFX_OP_VIDEO_CONTROL ||
		    cmdbuf->ops[index].kind == XE_GFX_OP_VIDEO_DECODE ||
		    cmdbuf->ops[index].kind == XE_GFX_OP_VIDEO_ENCODE ||
		    cmdbuf->ops[index].kind == XE_GFX_OP_VIDEO_END)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Records one vkCmd* into the command buffer's wire stream (the video
 * coding commands keep their own operations).  Returns ENOTSUP for an
 * unknown opcode.
 */
static int
xe_record_command(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_op scratch_ops[8];
	struct xe_gfx_cmdbuf scratch;
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	size_t start;
	size_t body;
	size_t total;
	uint32_t idx;
	int skipped;
	int error;

	/* Decodes the command buffer the recording names. */
	identity = drv_i915_wire_read_u64(reader);
	cmdbuf = drv_xe_vk_object_lookup(session, XE_VK_OBJ_COMMAND_BUFFER, identity);
	if (reader->error != 0)
		return EINVAL;

	/* The video coding commands (vk-video.c) keep their own operations, not the wire stream. */
	if (opcode >= GPU_OP_CMD_BEGIN_VIDEO_CODING && opcode <= GPU_OP_CMD_ENCODE_VIDEO)
		return xe_record_video(session, cmdbuf, opcode, reader);

	start = reader->offset;
	skipped = 0;
	error = xe_record_skip_hot(session, cmdbuf, opcode, reader, &skipped);
	if (error != 0)
		return error;

	if (!skipped) {
		kern_memset(&scratch, 0, sizeof(scratch));
		scratch.ops = scratch_ops;
		scratch.op_capacity = 8U;
		scratch.is_scratch = 1;
		error = xe_record_decode_ops(session, &scratch, opcode, reader);
		if (cmdbuf != NULL) {
			if (scratch.overflow != 0)
				cmdbuf->overflow = 1;
			for (idx = 0U; idx < scratch.op_count; idx++) {
				xe_cmdbuf_ref_op(cmdbuf, &scratch.ops[idx]);
				if (opcode == GPU_OP_CMD_BEGIN_QUERY ||
				    opcode == GPU_OP_CMD_END_QUERY ||
				    opcode == GPU_OP_CMD_RESET_QUERY_POOL) {
					struct xe_gfx_op *dst_op = xe_command_op(cmdbuf, scratch.ops[idx].kind);
					if (cmdbuf->overflow == 0)
						*dst_op = scratch.ops[idx];
				}
			}
		}
		if (!scratch.is_scratch && scratch.ops != NULL)
			kern_free(scratch.ops);
		if (error != 0)
			return error;
	}

	if (cmdbuf == NULL || cmdbuf->overflow != 0 ||
	    opcode == GPU_OP_CMD_SET_LINE_WIDTH || opcode == GPU_OP_CMD_SET_DEPTH_BOUNDS)
		return 0;

	body = reader->offset - start;
	total = sizeof(uint32_t) + body;
	if (xe_command_wire_room(cmdbuf, total) != 0) {
		cmdbuf->overflow = 1;
		return 0;
	}
	kern_memcpy(cmdbuf->wire + cmdbuf->wire_used, &opcode, sizeof(uint32_t));
	if (body != 0U)
		kern_memcpy(cmdbuf->wire + cmdbuf->wire_used + sizeof(uint32_t), reader->base + start, body);
	cmdbuf->wire_used += (uint32_t)total;
	return 0;
}

/*
 * Runs a recorded vkCmdCopyBuffer region on the CPU, in order with what is
 * recorded around it: the operations recorded before it run first (they
 * may write the source or read the destination), then the bytes are
 * copied, which the operations after it see.  The regions of one command
 * may not overlap (the API's rule), but the source and the destination
 * may be the same buffer, so the copy moves the bytes as memmove does.
 */
static int
xe_execute_buffer_copy(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	const VkBufferCopy *region;
	struct xe_gfx_buffer *src;
	struct xe_gfx_buffer *dst;
	uint8_t *from;
	uint8_t *to;
	int error;

	/* Refuses a copy whose buffers do not exist. */
	src = op->u.buffer_copy.src;
	dst = op->u.buffer_copy.dst;
	region = &op->u.buffer_copy.region;
	if (src == NULL || dst == NULL)
		return EINVAL;

	/* An empty region copies nothing. */
	if (region->size == 0U)
		return 0;

	/* Refuses a region that starts past the end of the source or runs past it. */
	if (region->srcOffset > src->size || region->size > src->size - region->srcOffset)
		return EINVAL;

	/* Refuses a region that starts past the end of the destination or runs past it. */
	if (region->dstOffset > dst->size || region->size > dst->size - region->dstOffset)
		return EINVAL;

	/* Runs what the batch holds, so that the copy sees what it wrote. */
	error = xe_command_settle(session);
	if (error != 0)
		return error;

	/* Finds both ranges in the buffers' storage. */
	from = drv_xe_gfx_memory_cpu(src->memory, src->offset + region->srcOffset, region->size);
	to = drv_xe_gfx_memory_cpu(dst->memory, dst->offset + region->dstOffset, region->size);
	if (from == NULL || to == NULL)
		return EINVAL;

	/* Copies the bytes, through the CPU's caches made to meet the GPU's on both sides. */
	drv_xe_gfx_memory_flush(src->memory, from, region->size);
	kern_memmove(to, from, (size_t)region->size);
	drv_xe_gfx_memory_flush(dst->memory, to, region->size);

	/* Succeeded: the region is copied. */
	return 0;
}

/*
 * Runs a recorded vkCmdFillBuffer on the CPU, in order with what is
 * recorded around it: the operations recorded before it run first, then
 * the range (VK_WHOLE_SIZE to the buffer's end, whole words) is filled
 * with the word, which the operations after it see.
 */
static int
xe_execute_fill_buffer(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_buffer *buffer;
	uint8_t *bytes;
	uint64_t size;
	uint64_t index;
	uint32_t word;
	int error;

	/* Refuses a fill whose buffer does not exist, or that starts past its end or not at a word. */
	buffer = op->u.fill.buffer;
	if (buffer == NULL || op->u.fill.offset > buffer->size || (op->u.fill.offset % 4U) != 0U)
		return EINVAL;

	/* The bytes filled: to the buffer's end, whole words, for VK_WHOLE_SIZE; a range past the end is refused. */
	size = op->u.fill.size;
	if (size == VK_WHOLE_SIZE)
		size = (buffer->size - op->u.fill.offset) & ~(uint64_t)3U;
	if (size > buffer->size - op->u.fill.offset || (size % 4U) != 0U)
		return EINVAL;

	/* An empty range fills nothing. */
	if (size == 0U)
		return 0;

	/* Runs what the batch holds, so that the fill comes after it. */
	error = xe_command_settle(session);
	if (error != 0)
		return error;

	/* Finds the range in the buffer's storage. */
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + op->u.fill.offset, size);
	if (bytes == NULL)
		return EINVAL;

	/* Stores the word in every word of the range, then makes the stores meet the GPU. */
	word = op->u.fill.word;
	for (index = 0U; index < size; index += 4U)
		kern_memcpy(bytes + index, &word, sizeof(word));
	drv_xe_gfx_memory_flush(buffer->memory, bytes, size);

	/* Succeeded: the range is filled. */
	return 0;
}

/*
 * Runs one piece of a recorded vkCmdUpdateBuffer: the operations recorded
 * before it run first (they may read or write the range), then the CPU
 * writes the bytes, which the operations after it read.
 */
static int
xe_execute_update_buffer(
	struct xe_vk_session *session,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_buffer *buffer;
	uint8_t *bytes;
	int error;

	/* Refuses an update whose buffer does not exist, or that runs past its end. */
	buffer = op->u.fill.buffer;
	if (buffer == NULL || op->u.fill.offset > buffer->size || op->u.fill.size > buffer->size - op->u.fill.offset)
		return EINVAL;

	/* Runs what the batch holds, so that it does not see the bytes it came before. */
	error = xe_command_settle(session);
	if (error != 0)
		return error;

	/* Writes the bytes into the buffer's storage. */
	bytes = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + op->u.fill.offset, op->u.fill.size);
	if (bytes == NULL)
		return EINVAL;
	kern_memcpy(bytes, op->u.fill.bytes, (size_t)op->u.fill.size);
	drv_xe_gfx_memory_flush(buffer->memory, bytes, op->u.fill.size);

	/* Succeeded: the bytes are in the buffer. */
	return 0;
}

/*
 * Runs what the submission's batch holds to its end, so that an operation
 * the CPU runs comes after it.  Returns 0 (also with nothing recorded), or
 * the error of the run.
 */
static int
xe_command_settle(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;
	int error;

	/* A session with no objects has recorded nothing. */
	work = session->gfx;
	if (work == NULL || work->ops_pending == 0U)
		return 0;

	/* Runs the batch. */
	error = drv_xe_gfx_flush(session, work);
	if (error != 0)
		return error;

	/* Succeeded: every recorded operation has run. */
	return 0;
}

/*
 * Runs one decoded operation of a command buffer: appends its work to the
 * submission's batch, or keeps what it binds in the draw state.
 */
static int
xe_command_run_op(
	struct xe_vk_session *session,
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	int error;

	error = 0;

	/* Runs or tracks the operation by its kind. */
	switch (op->kind) {
	case XE_GFX_OP_COPY_BUFFER_TO_IMAGE:
	case XE_GFX_OP_COPY_IMAGE_TO_BUFFER:
	case XE_GFX_OP_BEGIN_PASS:
	case XE_GFX_OP_COPY_IMAGE:
	case XE_GFX_OP_BLIT_IMAGE:
	case XE_GFX_OP_RESOLVE_IMAGE:
	case XE_GFX_OP_CLEAR_IMAGE:
	case XE_GFX_OP_END_PASS:
	case XE_GFX_OP_CLEAR_ATTACHMENT:
	case XE_GFX_OP_DRAW:
	case XE_GFX_OP_DRAW_INDEXED:
	case XE_GFX_OP_DRAW_INDIRECT:
	case XE_GFX_OP_CLEAR_DEPTH_IMAGE:
	case XE_GFX_OP_QUERY_BEGIN:
	case XE_GFX_OP_QUERY_RESET:
	case XE_GFX_OP_QUERY_END:
	case XE_GFX_OP_WRITE_TIMESTAMP:
	case XE_GFX_OP_COPY_QUERY_RESULTS:
		error = drv_xe_gfx_command_graphics(session, state, op);
		break;
	case XE_GFX_OP_BIND_PIPELINE:
		xe_execute_bind_pipeline(state, op);
		break;
	case XE_GFX_OP_BIND_VERTEX_BUFFER:
		/* A binding past the tracked ones is ignored. */
		if (op->u.vertex.binding < XE_GFX_MAX_VERTEX_BINDINGS) {
			state->vertex[op->u.vertex.binding].buffer = op->u.vertex.buffer;
			state->vertex[op->u.vertex.binding].offset = op->u.vertex.offset;
			state->vb_gen++;
		}
		break;
	case XE_GFX_OP_BIND_DESCRIPTOR_SET:
		xe_execute_bind_set(state, op);
		break;
	case XE_GFX_OP_PUSH_CONSTANTS:
		kern_memcpy(state->push + op->u.push.offset, op->u.push.bytes, op->u.push.size);
		break;
	case XE_GFX_OP_BIND_INDEX_BUFFER:
		state->index.buffer = op->u.index.buffer;
		state->index.offset = op->u.index.offset;
		state->index.type = op->u.index.type;
		state->ib_gen++;
		break;
	case XE_GFX_OP_SET_VIEWPORT:
		kern_memcpy(state->viewport, op->u.viewport, sizeof(state->viewport));
		state->viewport_set = 1;
		state->dyn_gen++;
		break;
	case XE_GFX_OP_SET_SCISSOR:
		state->scissor = op->u.scissor;
		state->scissor_set = 1;
		state->dyn_gen++;
		break;
	case XE_GFX_OP_SET_BLEND_CONSTANTS:
		kern_memcpy(state->blend_constants, op->u.blend_constants, sizeof(state->blend_constants));
		state->blend_constants_set = 1;
		state->dyn_gen++;
		break;
	case XE_GFX_OP_COPY_BUFFER:
		error = xe_execute_buffer_copy(session, op);
		break;
	case XE_GFX_OP_SET_STENCIL:
		xe_execute_set_stencil(state, op);
		break;
	case XE_GFX_OP_SET_DEPTH_BIAS:
		kern_memcpy(state->depth_bias, op->u.depth_bias, sizeof(state->depth_bias));
		state->depth_bias_set = 1;
		break;
	case XE_GFX_OP_FILL_BUFFER:
		error = xe_execute_fill_buffer(session, op);
		break;
	case XE_GFX_OP_UPDATE_BUFFER:
		error = xe_execute_update_buffer(session, op);
		break;
	case XE_GFX_OP_DISPATCH:
		error = xe_execute_dispatch(session, state, op);
		break;
	case XE_GFX_OP_DISPATCH_INDIRECT:
		error = xe_execute_dispatch_indirect(session, state, op);
		break;
	default:
		error = EINVAL;
		break;
	}

	return error;
}

/*
 * Records the operation list of one command buffer, in order, into the
 * submission's batch.
 *
 * The recorded stream is decoded again one command at a time; binds are
 * tracked in a draw state that lives for this execution, and work is
 * appended to the batch, which runs when the submission ends (or earlier,
 * when it is full).  The first failure stops the list and is logged with
 * where it stopped.
 */
static int
xe_command_buffer_execute(
	struct xe_vk_session *session,
	struct xe_gfx_cmdbuf *cmdbuf)
{
	struct xe_gfx_draw_state state;
	struct xe_gfx_op scratch_ops[8];
	struct xe_gfx_cmdbuf scratch;
	struct i915_wire_reader wire;
	uint32_t opcode;
	uint32_t index;
	unsigned kind;
	int error;

	if (cmdbuf->wire_used == 0U)
		return 0;

	/* Starts with nothing bound. */
	kern_memset(&state, 0, sizeof(state));
	kern_memset(&scratch, 0, sizeof(scratch));
	scratch.ops = scratch_ops;
	scratch.op_capacity = 8U;
	scratch.is_scratch = 1;

	wire.base = cmdbuf->wire;
	wire.size = cmdbuf->wire_used;
	wire.offset = 0U;
	wire.error = 0;

	error = 0;
	while (error == 0 && wire.offset < wire.size) {
		opcode = drv_i915_wire_read_u32(&wire);
		if (wire.error != 0) {
			error = EINVAL;
			break;
		}
		if (opcode == GPU_OP_CMD_PIPELINE_BARRIER) {
			drv_xe_gfx_pass_barrier(session->gfx);
			/* Skip barrier payload via xe_record_decode_ops below. */
		}
		if (opcode == GPU_OP_CMD_BIND_DESCRIPTOR_SETS) {
			uint32_t bind_point = drv_i915_wire_read_u32(&wire);
			uint64_t set_count;
			uint32_t first;
			uint64_t dyn_count;
			uint32_t s;
			uint32_t next_off = 0U;
			struct xe_gfx_dset *bound_sets[XE_GFX_MAX_SETS];
			uint32_t dyn_offsets[XE_GFX_MAX_DYNAMIC_OFFSETS];

			(void)drv_i915_wire_read_u64(&wire);
			first = drv_i915_wire_read_u32(&wire);
			(void)drv_i915_wire_read_u32(&wire);
			set_count = drv_i915_wire_read_u64(&wire);
			if (wire.error != 0 || set_count > XE_GFX_MAX_SETS) {
				error = EINVAL;
				break;
			}
			for (s = 0U; s < (uint32_t)set_count; s++) {
				uint64_t sid = drv_i915_wire_read_u64(&wire);
				bound_sets[s] = xe_lookup_mru(session, &scratch, XE_VK_OBJ_DESCRIPTOR_SET, sid);
				if (bound_sets[s] == NULL)
					xe_command_unknown_set(first + s, sid);
			}
			(void)drv_i915_wire_read_u32(&wire);
			dyn_count = drv_i915_wire_read_u64(&wire);
			if (wire.error != 0 || dyn_count > XE_GFX_MAX_DYNAMIC_OFFSETS) {
				error = EINVAL;
				break;
			}
			for (s = 0U; s < (uint32_t)dyn_count; s++)
				dyn_offsets[s] = drv_i915_wire_read_u32(&wire);
			if (wire.error != 0) {
				error = EINVAL;
				break;
			}
			for (s = 0U; s < (uint32_t)set_count; s++) {
				uint32_t dst_set = first + s;
				struct xe_gfx_dset *dset = bound_sets[s];
				const struct xe_gfx_dsl *layout = (dset != NULL) ? dset->layout : NULL;
				uint32_t dcount = (layout != NULL) ? layout->dynamic_count : 0U;
				uint32_t d;

				if (layout != NULL && layout->dynamic_overflow != 0U) {
					error = ENOTSUP;
					break;
				}
				if (dcount > (uint32_t)dyn_count - next_off) {
					error = EINVAL;
					break;
				}
				if (dst_set < XE_GFX_MAX_SETS) {
					if (bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
						state.compute_dset[dst_set] = dset;
						state.compute_dynamic_count[dst_set] = dcount;
						for (d = 0U; d < dcount; d++) {
							state.compute_dynamic_bindings[dst_set][d] = layout->dynamic_bindings[d];
							state.compute_dynamic_offsets[dst_set][d] = dyn_offsets[next_off + d];
						}
					} else {
						if (state.dset[dst_set] != dset) {
							state.dset[dst_set] = dset;
							state.dset_gen++;
						}
						state.dynamic_count[dst_set] = dcount;
						for (d = 0U; d < dcount; d++) {
							state.dynamic_bindings[dst_set][d] = layout->dynamic_bindings[d];
							state.dynamic_offsets[dst_set][d] = dyn_offsets[next_off + d];
						}
					}
				}
				next_off += dcount;
			}
			if (error == 0 && next_off != (uint32_t)dyn_count)
				error = EINVAL;
			continue;
		}
		scratch.op_count = 0U;
		scratch.overflow = 0;
		error = xe_record_decode_ops(session, &scratch, opcode, &wire);
		if (error == 0 && scratch.overflow != 0)
			error = ENOMEM;
		for (index = 0U; error == 0 && index < scratch.op_count; index++)
			error = xe_command_run_op(session, &state, &scratch.ops[index]);
		if (error != 0) {
			kind = (scratch.op_count != 0U && index > 0U) ? (unsigned)scratch.ops[index - 1U].kind : 0U;
			kern_logf("xe: vk: command buffer stopped at opcode %u op %u of %u (kind %u): error %d\n",
				  (unsigned)opcode,
				  index,
				  scratch.op_count,
				  kind,
				  error);
		}
		if (!scratch.is_scratch && scratch.ops != NULL) {
			kern_free(scratch.ops);
			scratch.ops = scratch_ops;
			scratch.op_capacity = 8U;
			scratch.is_scratch = 1;
		}
	}

	return error;
}

/*
 * vkQueueSubmit (libvulkan queue.c queue_write_submit): [queue][present]
 * [count]{[sType][pNext][present][count]{wait}[count]{stage}[present]
 * [count]{buffer}[present][count]{signal}}[fence] -> [result].
 *
 * The submissions are decoded twice: the first walk checks every command
 * buffer, the second records them in submission order into one batch,
 * which runs to its end before the reply; the fence is signalled once all
 * of them succeeded.  A command buffer that is unknown, or whose objects
 * were destroyed (it is invalid), loses the device before anything runs:
 * its work cannot be done, and a reply of success would hide that.
 * XXX: the waits and signals are decoded and not acted on: every earlier
 * submission has finished, so there is nothing to wait for.
 */
static int
xe_queue_submit(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_submit_walk walk;
	struct i915_wire_reader start;
	struct xe_vk_fence *fence;
	uint64_t identity;
	uint64_t sends;
	uint64_t submits;
	uint32_t result;
	int end_error;
	int error;

	/* Decodes the queue, whose family decides where the submission runs, and the number of submissions. */
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	submits = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Checks every command buffer of every submission, keeping where they start for the second walk. */
	start = *reader;
	kern_memset(&walk, 0, sizeof(walk));
	walk.session = session;
	walk.family = drv_xe_vk_queue_family(session, identity);
	xe_queue_submit_walk(reader, submits, &walk);

	/* Decodes the fence. */
	identity = drv_i915_wire_read_u64(reader);
	fence = drv_xe_vk_object_lookup(session, XE_VK_OBJ_FENCE, identity);
	if (reader->error != 0)
		return EINVAL;

	/*
	 * A command buffer the session does not know, or one whose objects
	 * were destroyed, cannot run: the device is lost before anything runs.
	 */
	if (walk.unknown != 0U || walk.stale != 0U) {
		kern_logf("xe: vk: vkQueueSubmit: %u unknown command buffers and %u whose objects were destroyed: the device is lost\n",
			  walk.unknown,
			  walk.stale);
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_DEVICE_LOST);
		return 0;
	}

	/*
	 * A command buffer whose recording did not fit, whose End answered out
	 * of host memory, turns the submission down with the same result
	 * before anything runs.
	 */
	if (walk.overflow != 0U) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
		return 0;
	}

	/* A video command on the graphics family breaks the API's rules: the submission is lost before anything runs. */
	if (walk.video != 0U) {
		kern_logf("xe: vk: vkQueueSubmit: %u command buffers with video commands submitted on the graphics queue family\n",
			  walk.video);
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_DEVICE_LOST);
		return 0;
	}

	/*
	 * A submission on the video decode family runs in the video part, with
	 * the batch open for its query resets; its command buffers are checked
	 * together before any runs, so they are listed first.
	 * XXX: at most thirty-two command buffers; more turn it down.
	 */
	sends = session->gpu_sends;
	if (walk.family == 1U) {
		if (walk.total > XE_GFX_MAX_SUBMITTED) {
			kern_logf("xe: vk: vkQueueSubmit: %u video command buffers, more than %u\n",
				  walk.total,
				  XE_GFX_MAX_SUBMITTED);
			drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
			return 0;
		}
		walk.pass = XE_VK_SUBMIT_WALK_LIST;
		xe_queue_submit_walk(&start, submits, &walk);
		error = drv_xe_gfx_submit_begin(session);
		result = xe_command_result(error);
		if (error == 0)
			result = drv_xe_video_submit(session, walk.lists, walk.counts, walk.listed);
		end_error = drv_xe_gfx_submit_end(session);
		if (result == 0U && end_error != 0)
			result = xe_command_result(end_error);
		if (result != 0U && session->gpu_sends != sends)
			result = (uint32_t)VK_ERROR_DEVICE_LOST;
		if (result == 0U && fence != NULL)
			drv_xe_fence_signal(fence);
		drv_i915_wire_reply_u32(reply, result);
		return 0;
	}

	/* Opens the batch the command buffers are recorded into. */
	error = drv_xe_gfx_submit_begin(session);

	/* Records the command buffers in order, walking the submissions again, until one fails. */
	walk.pass = XE_VK_SUBMIT_WALK_EXECUTE;
	walk.error = error;
	xe_queue_submit_walk(&start, submits, &walk);
	error = walk.error;

	/*
	 * Runs what was recorded, also after a failure, so every operation
	 * before the failed one has run, as it would have alone; the first
	 * failure is the submission's.
	 */
	end_error = drv_xe_gfx_submit_end(session);
	if (error == 0)
		error = end_error;

	/*
	 * A failure once a batch of this submission went to the GPU (a full
	 * batch or window run early, or what was recorded before the failure)
	 * is a lost submission, never a refusal: a caller that took it for
	 * one would cancel a job part of which ran.
	 */
	if (error != 0 && session->gpu_sends != sends)
		error = EIO;

	/* Signals the fence: everything the submission asked for has been done by now. */
	if (error == 0 && fence != NULL) {
		drv_xe_fence_signal(fence);
	}

	/* Replies with the submission's result. */
	result = xe_command_result(error);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the command was decoded; the reply carries the submission's result. */
	return 0;
}

/*
 * Decodes the submissions of a vkQueueSubmit up to its fence and hands
 * each command buffer to the walk's pass: the check counts what cannot
 * run, and the execution records each into the batch until one fails.  A decode failure is left in the
 * reader.
 */
static void
xe_queue_submit_walk(
	struct i915_wire_reader *reader,
	uint64_t submits,
	struct xe_submit_walk *walk)
{
	struct xe_gfx_cmdbuf *cmdbuf;
	uint64_t identity;
	uint64_t submit;
	uint64_t count;
	uint64_t item;

	/* Each submission in order. */
	for (submit = 0U; reader->error == 0 && submit < submits; submit++) {
		/* Decodes the submission's sType and pNext. */
		(void)drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u64(reader);

		/* Decodes the wait semaphores. */
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		for (item = 0U; reader->error == 0 && item < count; item++)
			(void)drv_i915_wire_read_u64(reader);

		/* Decodes their stages. */
		count = drv_i915_wire_read_u64(reader);
		for (item = 0U; reader->error == 0 && item < count; item++)
			(void)drv_i915_wire_read_u32(reader);

		/* Hands each command buffer to the pass. */
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		for (item = 0U; reader->error == 0 && item < count; item++) {
			identity = drv_i915_wire_read_u64(reader);
			if (reader->error != 0)
				break;
			cmdbuf = drv_xe_vk_object_lookup(walk->session, XE_VK_OBJ_COMMAND_BUFFER, identity);
			xe_queue_submit_visit(walk, cmdbuf);
		}

		/* Decodes the signal semaphores. */
		(void)drv_i915_wire_read_u32(reader);
		count = drv_i915_wire_read_u64(reader);
		for (item = 0U; reader->error == 0 && item < count; item++)
			(void)drv_i915_wire_read_u64(reader);
	}
}

/* Hands one command buffer of a submission to the walk's pass (xe_queue_submit_walk). */
static void
xe_queue_submit_visit(
	struct xe_submit_walk *walk,
	struct xe_gfx_cmdbuf *cmdbuf)
{
	/* The check: counts it, and what keeps it from running. */
	if (walk->pass == XE_VK_SUBMIT_WALK_CHECK) {
		if (walk->total < UINT32_MAX)
			walk->total++;
		if (cmdbuf == NULL) {
			walk->unknown++;
			return;
		}
		if (cmdbuf->stale)
			walk->stale++;
		if (cmdbuf->overflow != 0)
			walk->overflow++;
		if (walk->family != 1U && xe_command_has_video(cmdbuf))
			walk->video++;
		return;
	}

	/* The list: keeps its operations (the check found every buffer known, and room for all). */
	if (walk->pass == XE_VK_SUBMIT_WALK_LIST) {
		if (walk->listed < XE_GFX_MAX_SUBMITTED) {
			walk->lists[walk->listed] = cmdbuf->ops;
			walk->counts[walk->listed] = cmdbuf->op_count;
			walk->listed++;
		}
		return;
	}

	/* The execution: records it into the batch, unless an earlier one failed. */
	if (walk->error == 0)
		walk->error = xe_command_buffer_execute(walk->session, cmdbuf);
}

/* Keeps a dynamic stencil mask or reference for the faces it names (bit 0 front, bit 1 back). */
static void
xe_execute_set_stencil(
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	uint32_t *values;
	uint32_t face;

	/* The array the value goes into. */
	values = state->stencil_compare_mask;
	if (op->u.stencil.which == 1U)
		values = state->stencil_write_mask;
	if (op->u.stencil.which == 2U)
		values = state->stencil_reference;

	/* Each face named. */
	for (face = 0U; face < 2U; face++) {
		if ((op->u.stencil.faces & (1U << face)) != 0U)
			values[face] = op->u.stencil.value;
	}
}

/*
 * Binds a pipeline at its own bind point: a compute pipeline replaces the
 * bound compute pipeline and leaves the graphics one bound, as Vulkan keeps
 * the two apart.
 */
static void
xe_execute_bind_pipeline(
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	/* A compute pipeline goes to the compute bind point. */
	if (op->u.pipeline != NULL && op->u.pipeline->bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
		state->compute_pipeline = op->u.pipeline;
		return;
	}

	/* A graphics pipeline, or an unknown one, which unbinds the graphics pipeline as it always has. */
	state->pipeline = op->u.pipeline;
}

/*
 * Binds a descriptor set at the bind point of its recording, with the
 * dynamic offsets of its buffers; a set past the tracked ones is ignored.
 */
static void
xe_execute_bind_set(
	struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	uint32_t set;

	/* A set past the tracked ones is ignored. */
	set = op->u.descriptor.set;
	if (set >= XE_GFX_MAX_SETS)
		return;

	/* The compute bind point has its own sets. */
	if (op->u.descriptor.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE) {
		state->compute_dset[set] = op->u.descriptor.dset;
		state->compute_dynamic_count[set] = op->u.descriptor.dynamic_count;
		kern_memcpy(state->compute_dynamic_bindings[set],
			    op->u.descriptor.dynamic_bindings,
			    sizeof(state->compute_dynamic_bindings[set]));
		kern_memcpy(state->compute_dynamic_offsets[set],
			    op->u.descriptor.dynamic_offsets,
			    sizeof(state->compute_dynamic_offsets[set]));
		return;
	}

	/* Any other bind point is the graphics one; a bound set brings its dynamic offsets. */
	if (state->dset[set] != op->u.descriptor.dset) {
		state->dset[set] = op->u.descriptor.dset;
		state->dset_gen++;
	}
	state->dynamic_count[set] = op->u.descriptor.dynamic_count;
	kern_memcpy(state->dynamic_bindings[set],
		    op->u.descriptor.dynamic_bindings,
		    sizeof(state->dynamic_bindings[set]));
	kern_memcpy(state->dynamic_offsets[set],
		    op->u.descriptor.dynamic_offsets,
		    sizeof(state->dynamic_offsets[set]));
}

/*
 * Runs a recorded vkCmdDispatch: the bound compute pipeline over the
 * groups.
 *
 * A dispatch needs a prepared compute pipeline; a dispatch of no group does
 * nothing.  Returns EINVAL for a dispatch without a pipeline or past the
 * device's group counts, or the error of recording or running it.
 */
static int
xe_execute_dispatch(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_grid grid;
	const uint32_t *groups;
	int error;

	/* Refuses a dispatch with no prepared compute pipeline bound. */
	error = xe_dispatch_ready(state);
	if (error != 0)
		return error;

	/* Refuses group counts past the device's (maxComputeWorkGroupCount). */
	groups = op->u.dispatch.groups;
	if (groups[0] > XE_GFX_MAX_GROUP_COUNT ||
	    groups[1] > XE_GFX_MAX_GROUP_COUNT ||
	    groups[2] > XE_GFX_MAX_GROUP_COUNT)
		return EINVAL;

	/* A dispatch of no group runs nothing. */
	if (groups[0] == 0U || groups[1] == 0U || groups[2] == 0U)
		return 0;

	/*
	 * Refuses a dispatch from a base other than zero with a pipeline that
	 * was not made for one (the API's rule), whose groups would count from
	 * zero.
	 */
	if (state->compute_pipeline->dispatch_base == 0U &&
	    (op->u.dispatch.base[0] != 0U ||
	     op->u.dispatch.base[1] != 0U ||
	     op->u.dispatch.base[2] != 0U))
		return EINVAL;

	/* Records the dispatch of the counts from the base into the submission's batch. */
	kern_memset(&grid, 0, sizeof(grid));
	kern_memcpy(grid.groups, groups, sizeof(grid.groups));
	kern_memcpy(grid.base, op->u.dispatch.base, sizeof(grid.base));
	error = drv_xe_gfx_dispatch(session, state, &grid);
	if (error != 0)
		return error;

	/* Succeeded: the dispatch is recorded. */
	return 0;
}

/*
 * Runs a recorded vkCmdDispatchIndirect: the bound compute
 * pipeline over the three group counts the buffer holds at the offset,
 * which the GPU reads when the dispatch runs (an earlier operation of the
 * submission may write them).
 *
 * Counts of zero run nothing and counts past the device's are the
 * application's error (Vulkan leaves them undefined); neither is known
 * here.  Returns EINVAL for a dispatch without a pipeline, or of a buffer
 * that is not bound, an offset that is not a word's or three counts that
 * do not fit the buffer, or the error of recording or running it.
 */
static int
xe_execute_dispatch_indirect(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_op *op)
{
	struct xe_gfx_buffer *buffer;
	struct xe_gfx_grid grid;
	uint64_t offset;
	int error;

	/* Refuses a dispatch with no prepared compute pipeline bound. */
	error = xe_dispatch_ready(state);
	if (error != 0)
		return error;

	/* Refuses a buffer that is not bound to memory. */
	buffer = op->u.dispatch_indirect.buffer;
	offset = op->u.dispatch_indirect.offset;
	if (buffer == NULL || buffer->memory == NULL) {
		kern_logf("xe: vk: indirect dispatch refused: no bound buffer\n");
		return EINVAL;
	}

	/* Refuses an offset that is not a word's, or counts past the buffer's end. */
	if ((offset % 4U) != 0U || offset > buffer->size || buffer->size - offset < 12U) {
		kern_logf("xe: vk: indirect dispatch refused: offset %u in a buffer of %u bytes\n",
			  (unsigned)offset,
			  (unsigned)buffer->size);
		return EINVAL;
	}

	/* Resolves the counts to their GPU address. */
	kern_memset(&grid, 0, sizeof(grid));
	grid.indirect_va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + offset);
	if (grid.indirect_va == 0U)
		return EINVAL;

	/* Records the dispatch of the buffer's counts into the submission's batch. */
	error = drv_xe_gfx_dispatch(session, state, &grid);
	if (error != 0)
		return error;

	/* Succeeded: the dispatch is recorded. */
	return 0;
}

/* Reports whether a prepared compute pipeline is bound: 0, or EINVAL (logged) when none is. */
static int
xe_dispatch_ready(
	const struct xe_gfx_draw_state *state)
{
	/* A pipeline whose kernel was compiled. */
	if (state->compute_pipeline == NULL || state->compute_pipeline->kernels_ready == 0) {
		kern_logf("xe: vk: dispatch refused: no compute pipeline is bound\n");
		return EINVAL;
	}

	/* Succeeded: the dispatch can run. */
	return 0;
}

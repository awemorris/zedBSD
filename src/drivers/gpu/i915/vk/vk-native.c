/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute kernels (VK_ZEDBSD_native_compute) of the i915 executor.
 *
 * A program blob (struct gpu_native_program of <uapi/gpu-native.h>) holds
 * Gen12 EU code a compiler on the user side made.  Making a pipeline of it
 * checks the header and copies the code into an ordinary compiled binary of
 * a compute pipeline, which is bound, destroyed and forgotten as any other.
 * A native dispatch is recorded as its group sizes and counts and the place
 * of its argument bytes in the recorded stream; running it writes the
 * arguments and the threads' IDs straight into the dispatch's slot.
 *
 * The code is never read.  What keeps another process's memory safe is the
 * session's page tables: the code reaches the session's own memory alone.
 * What the kernel checks is every size it reads, copies or programs from
 * the blob and from a dispatch, on the kernel's copy of them.
 *
 * Each native dispatch runs as a request of its own, so that the time one
 * request may take bounds one dispatch.
 *
 * Only Gen12 offers this; every other device refuses the commands with
 * ENOTSUP.
 */

#include "vk-native.h"

#include "vk-codec.h"
#include "vk-compute.h"
#include "vk-draw.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk-reply.h"
#include "vk-state.h"

#include "../compiler/compiler.h"
#include "../compiler/eu.h"
#include "../i915.h"
#include "../perf.h"
#include "../intel/eu-encoding-gen12.h"
#include "../session.h"
#include "../worker.h"
#include "../../compiler/spirv.h"

#include <drivers/gpu/gpu.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>

#include <uapi/errno.h>
#include <uapi/gpu-native.h>
#include <stddef.h>
#include <stdint.h>

extern int drv_gpu_other_user_open(struct drv_gpu_device *device, const void *backend) __attribute__((weak));
extern int drv_i915_worker_native_disabled(struct i915_device *device) __attribute__((weak));
extern int drv_i915_worker_render_dirty(struct i915_device *device) __attribute__((weak));
extern void drv_i915_worker_render_mark_clean(struct i915_device *device) __attribute__((weak));

/* The graphics version that takes native programs, its isa_version and the version of its argument layout. */
#define I915_NATIVE_GRAPHICS_VER		12U
#define I915_NATIVE_ISA_VERSION			1200U
#define I915_NATIVE_ABI_VERSION			1U

/* The bit of the capset's native word that promises native programs. */
#define I915_CAPSET_NATIVE_COMPUTE		64U

/* The registers of one thread, the one SIMD width taken, and the address bits of the code's pointers. */
#define I915_NATIVE_MAX_REGISTERS		128U
#define I915_NATIVE_LANES			8U
#define I915_NATIVE_ADDRESS_BITS		64U

/* The largest side of a workgroup along x, y and z. */
#define I915_NATIVE_MAX_SIZE_X			128U
#define I915_NATIVE_MAX_SIZE_Y			128U
#define I915_NATIVE_MAX_SIZE_Z			64U

/* The largest shared local memory of a group. */
#define I915_NATIVE_MAX_SHARED_BYTES		16384U

/* The largest scratch space of one thread, and the smallest the hardware programs. */
#define I915_NATIVE_MAX_SCRATCH_BYTES		65536U
#define I915_NATIVE_MIN_SCRATCH_BYTES		1024U

/* The largest code of one program. */
#define I915_NATIVE_MAX_CODE_BYTES		0x20000U

/* How long one request may run before the worker takes it for a hang. */
#define I915_NATIVE_WATCHDOG_MS			2000U

/* Cumulative native dispatch time ceiling across one submission (2000 ms). */
#define I915_NATIVE_SUBMIT_BUDGET_NS		((uint64_t)I915_NATIVE_WATCHDOG_MS * 1000000ULL)

/* The extended message length shift in Gen12 SEND ex_desc. */
#define I915_NATIVE_EX_MLEN_SHIFT		6U

/* The threads and stride (128 invocations * 4 bytes) of the SLM/GRF clear kernel. */
#define I915_NATIVE_CLEAR_THREADS		128U
#define I915_NATIVE_CLEAR_STRIDE		(I915_NATIVE_CLEAR_THREADS * 4U)
#define I915_NATIVE_END_GRF			127U

/* Where the code of a program may start: a multiple of this past the header. */
#define I915_NATIVE_CODE_ALIGN			64U

/* The bytes of a register of push data. */
#define I915_NATIVE_REGISTER_BYTES		32U

/* The axes of a workgroup and of a dispatch's group counts. */
#define I915_NATIVE_AXES			3U

static int i915_native_supported(const struct i915_device *device);
static int i915_native_properties(struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int i915_native_create(struct i915_render_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int i915_native_address(struct i915_render_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int i915_native_read_program(const uint8_t *blob, uint64_t blob_bytes, struct gpu_native_program *program);
static int i915_native_check_size(const uint32_t local_size[3]);
static int i915_native_build(struct i915_render_session *session, const struct gpu_native_program *program, const uint8_t *blob, struct i915_gfx_pipeline **result);
static int i915_native_reserve_scratch(struct i915_render_session *session, uint32_t scratch_bytes);
static int i915_native_check_dispatch(const struct i915_gfx_pipeline *pipeline, const struct i915_gfx_op *op);
static int i915_native_clear_run(struct i915_render_session *session, struct i915_gfx_session *work);
static int i915_native_run(struct i915_render_session *session, const struct i915_gfx_draw_state *state, const struct i915_gfx_op *op);

/*
 * Gives the bits of the capset's native word a device adds for native
 * programs: the native compute bit on a device that takes them, none on
 * another.
 */
uint32_t
drv_i915_native_capset_bits(
	const struct i915_device *device)
{
	int supported;

	/* A device that takes no native programs promises none. */
	supported = i915_native_supported(device);
	if (supported == 0)
		return 0U;

	/* Succeeded: the promise of native compute. */
	return I915_CAPSET_NATIVE_COMPUTE;
}

/*
 * Runs the queries and the pipeline creation of native programs.
 *
 * `handled` is cleared for an opcode that is not one of them.  A device that
 * takes no native programs refuses them with ENOTSUP and fails the stream.
 */
int
drv_i915_native_obj_dispatch(
	struct i915_render_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int supported;
	int error;

	/* Leaves every other opcode to its own part. */
	*handled = 0;
	if (opcode != GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES &&
	    opcode != GPU_OP_CREATE_NATIVE_PIPELINE &&
	    opcode != GPU_OP_GET_NATIVE_BUFFER_ADDRESS)
		return 0;
	*handled = 1;

	/* Refuses them on a device that made no promise. */
	supported = i915_native_supported(session->vk->i915);
	if (supported == 0) {
		reader->error = 1;
		return ENOTSUP;
	}

	/* Runs the command the opcode names. */
	switch (opcode) {
	case GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES:
		error = i915_native_properties(reader, reply);
		break;
	case GPU_OP_CREATE_NATIVE_PIPELINE:
		error = i915_native_create(session, reader, reply);
		break;
	default:
		error = i915_native_address(session, reader, reply);
		break;
	}

	/* Reports why the command was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the command was decoded and answered. */
	return 0;
}

/*
 * Reads a recorded native dispatch into an operation: its sizes and counts
 * and where its argument bytes lie in the recorded stream.
 *
 * Only the shape of the record is checked here; what depends on the bound
 * program is checked when it runs.  Nothing is allocated.  Returns ENOTSUP on
 * a device that takes no native programs, or EINVAL for a record that is
 * short, larger than the device's limits or has a reserved word set.
 */
int
drv_i915_native_record(
	struct i915_render_session *session,
	struct i915_wire_reader *reader,
	struct i915_gfx_op *op)
{
	struct gpu_native_dispatch record;
	const uint8_t *push;
	uint64_t push_bytes;
	uint32_t axis;
	int supported;
	int error;

	/* A device that made no promise takes no native dispatch. */
	supported = i915_native_supported(session->vk->i915);
	if (supported == 0)
		return ENOTSUP;

	/* Reads the eight words of the record, then the argument block's length. */
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++)
		record.local_size[axis] = drv_i915_wire_read_u32(reader);
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++)
		record.groups[axis] = drv_i915_wire_read_u32(reader);
	record.shared_bytes = drv_i915_wire_read_u32(reader);
	record.reserved = drv_i915_wire_read_u32(reader);
	push_bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses an argument block that is not whole words or larger than the device takes. */
	if (push_bytes % 4U != 0U ||
	    push_bytes > I915_GFX_PUSH_DATA_BYTES)
		return EINVAL;

	/* Takes the argument bytes where they lie; a multiple of 4 needs no padding. */
	push = drv_i915_wire_read_array(reader, (size_t)push_bytes, 1U);
	if (push == NULL)
		return EINVAL;

	/* Refuses a reserved word that is set. */
	if (record.reserved != 0U)
		return EINVAL;

	/* Refuses a workgroup of no invocation or larger than the device's. */
	error = i915_native_check_size(record.local_size);
	if (error != 0)
		return error;

	/* Refuses group counts past the device's. */
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++) {
		if (record.groups[axis] > I915_GFX_MAX_GROUP_COUNT)
			return EINVAL;
	}

	/* The operation holds the record and the place of the argument bytes. */
	op->u.native.record = record;
	op->u.native.push = push;
	op->u.native.push_bytes = (uint32_t)push_bytes;

	/* Succeeded: the dispatch is read. */
	return 0;
}

/*
 * Runs a recorded native dispatch: the bound native program over the
 * groups, as a request of its own that has run to its end on return.
 *
 * Returns EINVAL when no native pipeline is bound or the dispatch does not
 * suit its program, in which case nothing of it reaches the GPU, or the
 * error of recording or running it.  A dispatch of no group does nothing.
 */
int
drv_i915_native_execute(
	struct i915_render_session *session,
	const struct i915_gfx_draw_state *state,
	const struct i915_gfx_op *op)
{
	const struct i915_gfx_pipeline *pipeline;
	const uint32_t *groups;
	int error;

	/* Refuses execution if the session is stopping, quarantined or lost. */
	if (session->gpu != NULL &&
	    (session->gpu->stopping != 0U ||
	     session->gpu->quarantined != 0U ||
	     session->gpu->native_lost != 0U))
		return EIO;

	/* Refuses execution if native compute was closed on this device. */
	if (drv_i915_worker_native_disabled != NULL &&
	    drv_i915_worker_native_disabled(session->vk->i915) != 0)
		return EIO;

	/* Refuses native compute when another user holds an open session on this device. */
	if (drv_gpu_other_user_open != NULL &&
	    session->vk->i915->gpu != NULL &&
	    drv_gpu_other_user_open(session->vk->i915->gpu, session->gpu) != 0)
		return EPERM;

	/* Refuses a dispatch without a native program bound. */
	pipeline = state->compute_pipeline;
	if (pipeline == NULL ||
	    pipeline->kernels_ready == 0 ||
	    pipeline->native.present == 0U) {
		kern_logf("i915: vk: native dispatch refused: no native pipeline is bound\n");
		return EINVAL;
	}

	/* Refuses a dispatch the bound program does not take. */
	error = i915_native_check_dispatch(pipeline, op);
	if (error != 0)
		return error;

	/* Refuses starting another native dispatch once this submission's native budget is spent. */
	if (session->native_submit_ns >= I915_NATIVE_SUBMIT_BUDGET_NS) {
		kern_logf("i915: vk: native dispatch refused: submission native time budget exceeded\n");
		return ETIMEDOUT;
	}

	/* A dispatch of no group runs nothing. */
	groups = op->u.native.record.groups;
	if (groups[0] == 0U || groups[1] == 0U || groups[2] == 0U)
		return 0;

	/* Runs it as a request of its own. */
	error = i915_native_run(session, state, op);
	if (error != 0)
		return error;

	/* Succeeded: the dispatch has run. */
	return 0;
}

/*
 * Tells whether the device takes native programs: Gen12 alone, the one
 * generation whose conditions for it are met.
 */
static int
i915_native_supported(
	const struct i915_device *device)
{
	/* Any other generation is refused. */
	if (device->gt.graphics_ver != I915_NATIVE_GRAPHICS_VER)
		return 0;

	/* Succeeded: the device takes them. */
	return 1;
}

/*
 * Answers what the device takes of native programs.
 * Request: [physical device].  Reply: [VkResult][struct gpu_native_properties].
 */
static int
i915_native_properties(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct gpu_native_properties properties;

	/* Reads the physical device, of which there is one. */
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* The instruction set and the argument layout a program is made for. */
	kern_memset(&properties, 0, sizeof(properties));
	properties.version = GPU_NATIVE_VERSION;
	properties.isa_family = GPU_NATIVE_ISA_INTEL_EU;
	properties.isa_version = I915_NATIVE_ISA_VERSION;
	properties.abi_version = I915_NATIVE_ABI_VERSION;
	properties.address_bits = I915_NATIVE_ADDRESS_BITS;

	/* The limits of a program and of a dispatch. */
	properties.max_registers = I915_NATIVE_MAX_REGISTERS;
	properties.lane_widths = I915_NATIVE_LANES;
	properties.hardware_lanes = 0U;
	properties.max_local_invocations = DRV_GPU_SPIRV_MAX_GROUP_INVOCATIONS;
	properties.max_local_size[0] = I915_NATIVE_MAX_SIZE_X;
	properties.max_local_size[1] = I915_NATIVE_MAX_SIZE_Y;
	properties.max_local_size[2] = I915_NATIVE_MAX_SIZE_Z;
	properties.max_group_count[0] = I915_GFX_MAX_GROUP_COUNT;
	properties.max_group_count[1] = I915_GFX_MAX_GROUP_COUNT;
	properties.max_group_count[2] = I915_GFX_MAX_GROUP_COUNT;
	properties.max_shared_bytes = I915_NATIVE_MAX_SHARED_BYTES;
	properties.max_push_bytes = I915_GFX_PUSH_DATA_BYTES;
	properties.max_code_bytes = I915_NATIVE_MAX_CODE_BYTES;
	properties.max_scratch_bytes = I915_NATIVE_MAX_SCRATCH_BYTES;
	properties.features = 0U;
	properties.watchdog_ms = I915_NATIVE_WATCHDOG_MS;

	/* Answers success and the report. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_bytes(reply, &properties, sizeof(properties));

	/* Succeeded: the report is in the reply. */
	return 0;
}

/*
 * Makes a compute pipeline of one program blob.
 * Request: [device][u64 blob bytes][blob, padded to 4][u64 1][pipeline].
 * Reply: [VkResult], and [u64 1][pipeline] on success.
 */
static int
i915_native_create(
	struct i915_render_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct gpu_native_program program;
	struct i915_gfx_pipeline *pipeline;
	const uint8_t *blob;
	uint64_t blob_bytes;
	uint64_t padded_bytes;
	uint64_t identity;
	uint32_t result;
	int error;

	/* Reads the device and the length of the blob, which must lie inside the command. */
	(void)drv_i915_wire_read_u64(reader);
	blob_bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;
	if (blob_bytes > reader->size - reader->offset) {
		reader->error = 1;
		return EINVAL;
	}

	/* Takes the blob where it lies in the kernel's copy of the stream, with its padding. */
	padded_bytes = (blob_bytes + 3U) & ~(uint64_t)3U;
	blob = drv_i915_wire_read_array(reader, (size_t)padded_bytes, 1U);

	/* Reads the identity behind its presence marker. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses null pipeline identity, lost session, closed entry, or concurrent other user. */
	pipeline = NULL;
	error = 0;
	if (identity == 0U) {
		error = EINVAL;
	} else if (session->gpu != NULL && session->gpu->native_lost != 0U) {
		error = EIO;
	} else if (drv_i915_worker_native_disabled != NULL &&
		   drv_i915_worker_native_disabled(session->vk->i915) != 0) {
		error = ENOTSUP;
	} else if (drv_gpu_other_user_open != NULL &&
		   session->vk->i915->gpu != NULL &&
		   drv_gpu_other_user_open(session->vk->i915->gpu, session->gpu) != 0) {
		error = ENOTSUP;
	}

	/* Checks the header, then makes the pipeline. */
	if (error == 0)
		error = i915_native_read_program(blob, blob_bytes, &program);
	if (error == 0)
		error = i915_native_build(session, &program, blob, &pipeline);

	/* Publishes the pipeline; one that cannot be published is released. */
	if (error == 0) {
		error = drv_i915_object_insert(session, I915_VK_OBJ_PIPELINE, identity, pipeline);
		if (error != 0) {
			drv_i915_gfx_pipeline_release(pipeline);
			kern_free(pipeline);
		}
	}

	/* Logs why a create was refused. */
	if (error != 0)
		kern_logf("i915: vk: vkCreateNativePipelineZEDBSD refused: error %d\n", error);

	/* Answers the result, and the identity of the pipeline on success. */
	result = drv_i915_gfx_result(error);
	drv_i915_wire_reply_u32(reply, result);
	if (error == 0) {
		drv_i915_wire_reply_u64(reply, 1U);
		drv_i915_wire_reply_u64(reply, identity);
	}

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/*
 * Answers the address of the first byte of a buffer bound to memory.
 * Request: [device][buffer].  Reply: [VkResult], and [u64 address] on success.
 */
static int
i915_native_address(
	struct i915_render_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct i915_gfx_buffer *buffer;
	uint64_t identity;
	uint64_t address;
	uint32_t result;
	int error;

	/* Reads the device and the buffer. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Finds the buffer's address; an unknown or unbound one has none. */
	address = 0U;
	buffer = drv_i915_object_lookup(session, I915_VK_OBJ_BUFFER, identity);
	if (buffer != NULL && buffer->memory != NULL)
		address = drv_i915_gfx_memory_va(buffer->memory, buffer->offset);
	error = 0;
	if (address == 0U)
		error = EINVAL;

	/* Answers the result, and the address on success. */
	result = drv_i915_gfx_result(error);
	drv_i915_wire_reply_u32(reply, result);
	if (error == 0)
		drv_i915_wire_reply_u64(reply, address);

	/* Succeeded: the reply carries the address or why there is none. */
	return 0;
}

/*
 * Copies a blob's header out and checks every field of it.
 *
 * Returns 0, EINVAL for a malformed header, ENOTSUP for a program of another
 * instruction set, layout or width, or E2BIG for one that asks more than the
 * device holds.
 */
static int
i915_native_read_program(
	const uint8_t *blob,
	uint64_t blob_bytes,
	struct gpu_native_program *program)
{
	uint64_t code_end;
	uint32_t index;
	uint32_t required;
	int error;

	/* Refuses a blob too short for its header. */
	if (blob_bytes < sizeof(*program))
		return EINVAL;

	/* Copies the header, which the blob may hold at any alignment. */
	kern_memcpy(program, blob, sizeof(*program));

	/* Refuses another format or version of the records. */
	if (program->magic != GPU_NATIVE_MAGIC)
		return EINVAL;
	if (program->version != GPU_NATIVE_VERSION)
		return EINVAL;

	/* Refuses a reserved word that is set. */
	for (index = 0U; index < sizeof(program->reserved) / sizeof(program->reserved[0]); index++) {
		if (program->reserved[index] != 0U)
			return EINVAL;
	}

	/* Refuses a flag the records do not define. */
	if ((program->flags & ~(GPU_NATIVE_PROGRAM_BARRIER | GPU_NATIVE_PROGRAM_SHARED)) != 0U)
		return EINVAL;

	/* Refuses a program made for another device's instructions or argument layout. */
	if (program->isa_family != GPU_NATIVE_ISA_INTEL_EU)
		return ENOTSUP;
	if (program->isa_version != I915_NATIVE_ISA_VERSION)
		return ENOTSUP;
	if (program->abi_version != I915_NATIVE_ABI_VERSION)
		return ENOTSUP;

	/* Refuses a length that is not the blob's. */
	if ((uint64_t)program->total_bytes != blob_bytes)
		return EINVAL;

	/* The code is past the header, aligned, not empty, within the largest code and inside the blob. */
	if (program->code_offset < sizeof(*program))
		return EINVAL;
	if (program->code_offset % I915_NATIVE_CODE_ALIGN != 0U)
		return EINVAL;
	if (program->code_bytes == 0U)
		return EINVAL;
	if (program->code_bytes > I915_NATIVE_MAX_CODE_BYTES)
		return E2BIG;
	code_end = (uint64_t)program->code_offset + (uint64_t)program->code_bytes;
	if (code_end > (uint64_t)program->total_bytes)
		return EINVAL;

	/* The registers a thread has and the one width its walker takes. */
	if (program->registers == 0U)
		return EINVAL;
	if (program->registers > I915_NATIVE_MAX_REGISTERS)
		return E2BIG;
	if (program->lanes != I915_NATIVE_LANES)
		return ENOTSUP;

	/* The scratch is none or a power of two the device can give every thread. */
	if (program->scratch_bytes > I915_NATIVE_MAX_SCRATCH_BYTES)
		return E2BIG;
	if ((program->scratch_bytes & (program->scratch_bytes - 1U)) != 0U)
		return EINVAL;

	/* The argument block is whole words the CURBE holds. */
	if (program->push_bytes % 4U != 0U)
		return EINVAL;
	if (program->push_bytes > I915_GFX_PUSH_DATA_BYTES)
		return E2BIG;

	/* Local memory belongs to a program that uses it, and no more than a group has. */
	if ((program->flags & GPU_NATIVE_PROGRAM_SHARED) == 0U && program->shared_bytes != 0U)
		return EINVAL;
	if (program->shared_bytes > I915_NATIVE_MAX_SHARED_BYTES)
		return E2BIG;

	/* The workgroup the code requires is none (all 0) or one the device takes (all nonzero). */
	required = 0U;
	for (index = 0U; index < I915_NATIVE_AXES; index++)
		required |= program->required_local_size[index];
	if (required != 0U) {
		for (index = 0U; index < I915_NATIVE_AXES; index++) {
			if (program->required_local_size[index] == 0U)
				return EINVAL;
		}

		/* With no side 0, only a limit of the device can refuse the group. */
		error = i915_native_check_size(program->required_local_size);
		if (error != 0)
			return E2BIG;
	}

	/* Succeeded: the header can be trusted to size what is made of it. */
	return 0;
}

/*
 * Checks that each side of a workgroup is from 1 to the device's and that
 * the group is within the device's invocations.
 */
static int
i915_native_check_size(
	const uint32_t local_size[3])
{
	static const uint32_t limits[3] = {
		I915_NATIVE_MAX_SIZE_X,
		I915_NATIVE_MAX_SIZE_Y,
		I915_NATIVE_MAX_SIZE_Z
	};
	uint64_t invocations;
	uint32_t axis;

	/* Multiplies the sides one at a time, each within its limit, so the product cannot overflow. */
	invocations = 1U;
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++) {
		if (local_size[axis] == 0U)
			return EINVAL;
		if (local_size[axis] > limits[axis])
			return EINVAL;
		invocations *= local_size[axis];
		if (invocations > DRV_GPU_SPIRV_MAX_GROUP_INVOCATIONS)
			return EINVAL;
	}

	/* Succeeded: the group runs in the threads of one walker. */
	return 0;
}

/*
 * Makes the pipeline of a checked program: a compiled binary of its code,
 * whose cross-thread data is the argument block, in a compute pipeline that
 * keeps what a dispatch is checked against.  A program that spills has the
 * session's scratch made now.  A failure leaves nothing behind.
 */
static int
i915_native_build(
	struct i915_render_session *session,
	const struct gpu_native_program *program,
	const uint8_t *blob,
	struct i915_gfx_pipeline **result)
{
	struct i915_shader_binary *binary;
	struct i915_gfx_pipeline *pipeline;
	uint32_t scratch_bytes;
	uint32_t axis;
	int error;

	/* Allocates the binary and its code. */
	binary = kern_calloc(1U, sizeof(*binary));
	if (binary == NULL)
		return ENOMEM;
	binary->code = kern_malloc(program->code_bytes);
	if (binary->code == NULL) {
		kern_free(binary);
		return ENOMEM;
	}

	/* Copies the code out of the blob. */
	kern_memcpy(binary->code, blob + program->code_offset, program->code_bytes);
	binary->code_bytes = program->code_bytes;

	/* Space below the smallest the hardware programs is given that much. */
	scratch_bytes = program->scratch_bytes;
	if (scratch_bytes != 0U && scratch_bytes < I915_NATIVE_MIN_SCRATCH_BYTES)
		scratch_bytes = I915_NATIVE_MIN_SCRATCH_BYTES;

	/*
	 * What a dispatch programs around the code: the argument block in whole
	 * cross-thread registers, the IDs' registers of every thread, the
	 * barrier and the scratch.
	 */
	binary->stage = DRV_GPU_STAGE_COMPUTE;
	binary->simd = I915_NATIVE_LANES;
	binary->cross_thread_regs = (program->push_bytes + I915_NATIVE_REGISTER_BYTES - 1U) / I915_NATIVE_REGISTER_BYTES;
	binary->per_thread_regs = I915_SHADER_PER_THREAD_REGS;
	binary->scratch_bytes = scratch_bytes;
	binary->shared_bytes = program->shared_bytes;
	if ((program->flags & GPU_NATIVE_PROGRAM_BARRIER) != 0U)
		binary->uses_barrier = 1U;

	/* Allocates the pipeline, which owns the binary from here on. */
	pipeline = kern_calloc(1U, sizeof(*pipeline));
	if (pipeline == NULL) {
		drv_i915_shader_binary_free(binary);
		return ENOMEM;
	}

	/* An ordinary compute pipeline whose kernel needs no compiling. */
	pipeline->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
	pipeline->cs_binary = binary;
	pipeline->kernels_ready = 1;

	/* What a dispatch of the program is checked against. */
	pipeline->native.present = 1U;
	pipeline->native.flags = program->flags;
	pipeline->native.shared_bytes = program->shared_bytes;
	pipeline->native.push_bytes = program->push_bytes;
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++)
		pipeline->native.required_local_size[axis] = program->required_local_size[axis];

	/* Gives a program that spills its scratch now, so a dispatch does not run out of it. */
	error = i915_native_reserve_scratch(session, scratch_bytes);
	if (error != 0) {
		drv_i915_gfx_pipeline_release(pipeline);
		kern_free(pipeline);
		return error;
	}

	/* Succeeded: the pipeline is ready to publish. */
	*result = pipeline;
	return 0;
}

/*
 * Makes the session's compute scratch hold a program's per-thread space for
 * every thread.
 */
static int
i915_native_reserve_scratch(
	struct i915_render_session *session,
	uint32_t scratch_bytes)
{
	struct i915_gfx_session *work;
	struct i915_gfx_kernels kernels;
	int error;

	/* A program that spills nothing needs none. */
	if (scratch_bytes == 0U)
		return 0;

	/* Takes the session's objects, making them on the first use. */
	work = drv_i915_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* Grows the compute part of the scratch buffer. */
	kern_memset(&kernels, 0, sizeof(kernels));
	kernels.cs_scratch_bytes = scratch_bytes;
	error = drv_i915_gfx_scratch(session, work, &kernels);
	if (error != 0)
		return error;

	/* Succeeded: the scratch is there. */
	return 0;
}

/*
 * Checks a recorded dispatch against the program of the bound pipeline: the
 * argument block is exactly the program's, the workgroup is the one it
 * requires, and local memory is given only to a program that uses it, at
 * least its fixed part.  Returns 0 or EINVAL (logged).
 */
static int
i915_native_check_dispatch(
	const struct i915_gfx_pipeline *pipeline,
	const struct i915_gfx_op *op)
{
	const struct gpu_native_dispatch *record;
	uint32_t required;
	uint32_t axis;

	/* The dispatch's sizes. */
	record = &op->u.native.record;

	/* Refuses an argument block of another size than the program reads. */
	if (op->u.native.push_bytes != pipeline->native.push_bytes) {
		kern_logf("i915: vk: native dispatch refused: %u argument bytes, the program reads %u\n",
			  op->u.native.push_bytes,
			  pipeline->native.push_bytes);
		return EINVAL;
	}

	/* Refuses another workgroup than the one a program made for one size requires. */
	required = 0U;
	for (axis = 0U; axis < I915_NATIVE_AXES; axis++)
		required |= pipeline->native.required_local_size[axis];
	if (required != 0U) {
		for (axis = 0U; axis < I915_NATIVE_AXES; axis++) {
			if (record->local_size[axis] != pipeline->native.required_local_size[axis]) {
				kern_logf("i915: vk: native dispatch refused: the program requires another workgroup size\n");
				return EINVAL;
			}
		}
	}

	/*
	 * Refuses local memory for a program that uses none, and none, less
	 * than the fixed part or more than a group has for one that does.
	 */
	if ((pipeline->native.flags & GPU_NATIVE_PROGRAM_SHARED) != 0U) {
		if (record->shared_bytes == 0U ||
		    record->shared_bytes < pipeline->native.shared_bytes ||
		    record->shared_bytes > I915_NATIVE_MAX_SHARED_BYTES) {
			kern_logf("i915: vk: native dispatch refused: %u bytes of local memory\n", record->shared_bytes);
			return EINVAL;
		}
	} else if (record->shared_bytes != 0U) {
		kern_logf("i915: vk: native dispatch refused: local memory for a program that uses none\n");
		return EINVAL;
	}

	/* Succeeded: the program takes the dispatch. */
	return 0;
}

/*
 * Builds a Gen12 SIMD8 compute kernel that zeroes the full 16 KiB of shared
 * local memory and registers r1..r126 before retiring.
 *
 * With cross_thread_regs == 0 and per_thread_regs == 4, r4 holds each lane's
 * linear local ID in [0, 127].  128 invocations step by 512 bytes across the
 * 16 KiB SLM using untyped surface writes on BTI 254, wait for write
 * completion with sync.allwr, zero r1..r126 without masking, copy r0 to r127
 * and send EOT to the thread spawner.
 */
int
drv_i915_native_build_clear_kernel(
	struct i915_shader_binary **result)
{
	struct i915_eu_buf code;
	struct i915_eu_reg null_ud;
	struct i915_shader_binary *binary;
	const uint32_t *words;
	size_t bytes;
	uint32_t loop_pos;
	uint32_t control;
	uint32_t descriptor;
	uint32_t ex_descriptor;
	uint32_t reg;

	drv_i915_eu_init_gen(&code, I915_NATIVE_GRAPHICS_VER);

	/* r5 = linear_id * 4; r6 = 0. */
	drv_i915_eu_alu2(&code,
			 I915_EU_SHL,
			 drv_i915_eu_grf_ud(5U),
			 drv_i915_eu_grf_ud(4U),
			 drv_i915_eu_imm_ud(2U));
	drv_i915_eu_mov(&code, drv_i915_eu_grf_ud(6U), drv_i915_eu_imm_ud(0U));

	/* Loops over all 16 KiB of SLM in 512-byte strides across 128 lanes. */
	control = EU_DP_UNTYPED_ONE_CHANNEL | EU_DP_UNTYPED_SIMD8;
	descriptor = (1U << EU_DESC_MLEN_SHIFT) |
		     (control << EU_DP_CONTROL_SHIFT) |
		     (EU_DP_UNTYPED_WRITE << EU_DP_TYPE_SHIFT) |
		     EU_BTI_SLM;
	ex_descriptor = 1U << I915_NATIVE_EX_MLEN_SHIFT;
	null_ud = drv_i915_eu_null();
	null_ud.type = EU_TYPE_UD;

	loop_pos = drv_i915_eu_position(&code);
	drv_i915_eu_send(&code,
			 drv_i915_eu_null(),
			 drv_i915_eu_grf(5U),
			 drv_i915_eu_grf(6U),
			 EU_SFID_DATA_CACHE_1,
			 descriptor,
			 ex_descriptor,
			 0,
			 0);
	drv_i915_eu_alu2(&code,
			 I915_EU_ADD,
			 drv_i915_eu_grf_ud(5U),
			 drv_i915_eu_grf_ud(5U),
			 drv_i915_eu_imm_ud(I915_NATIVE_CLEAR_STRIDE));
	drv_i915_eu_cmp(&code,
			I915_EU_COND_LT,
			I915_EU_FLAG_F0_0,
			0,
			null_ud,
			drv_i915_eu_grf_ud(5U),
			drv_i915_eu_imm_ud(I915_NATIVE_MAX_SHARED_BYTES));
	drv_i915_eu_while(&code, I915_EU_FLAG_F0_0, loop_pos);

	/* Waits for all SLM writes to finish, then zeroes r1..r126. */
	drv_i915_eu_sync_function(&code, EU_SYNC_ALLWR);
	for (reg = 1U; reg < I915_NATIVE_END_GRF; reg++)
		drv_i915_eu_mov_all(&code, drv_i915_eu_grf_ud(reg), drv_i915_eu_imm_ud(0U));

	/* Copies r0 into r127 and retires the thread. */
	drv_i915_eu_mov_all(&code, drv_i915_eu_grf_ud(I915_NATIVE_END_GRF), drv_i915_eu_grf_ud(0U));
	drv_i915_eu_send_all_end(&code, drv_i915_eu_grf(I915_NATIVE_END_GRF), EU_SFID_THREAD_SPAWNER, EU_DESC_TERMINATE);

	if (code.error != 0) {
		drv_i915_eu_free(&code);
		return ENOMEM;
	}

	words = drv_i915_eu_data(&code, &bytes);
	binary = kern_calloc(1U, sizeof(*binary));
	if (binary == NULL) {
		drv_i915_eu_free(&code);
		return ENOMEM;
	}
	binary->code = kern_malloc(bytes);
	if (binary->code == NULL) {
		kern_free(binary);
		drv_i915_eu_free(&code);
		return ENOMEM;
	}

	kern_memcpy(binary->code, words, bytes);
	drv_i915_eu_free(&code);
	binary->code_bytes = (uint32_t)bytes;
	binary->stage = DRV_GPU_STAGE_COMPUTE;
	binary->simd = I915_NATIVE_LANES;
	binary->cross_thread_regs = 0U;
	binary->per_thread_regs = I915_SHADER_PER_THREAD_REGS;
	binary->shared_bytes = I915_NATIVE_MAX_SHARED_BYTES;
	*result = binary;
	return 0;
}

/*
 * Dispatches the compute state-reset kernel across all subslices in its own
 * batch to clear SLM and EU registers at session boundaries.
 */
static int
i915_native_clear_run(
	struct i915_render_session *session,
	struct i915_gfx_session *work)
{
	static const uint32_t local[3] = { I915_NATIVE_CLEAR_THREADS, 1U, 1U };
	struct i915_gfx_pipeline clear_pipe;
	struct i915_gfx_draw_state clear_state;
	struct i915_gfx_op_space space;
	struct i915_gfx_kernels kernels;
	struct i915_gfx_grid grid;
	struct i915_gfx_group group;
	uint8_t *curbe;
	uint32_t *table;
	uint32_t threads;
	uint32_t right_mask;
	uint32_t dss_count;
	uint32_t mocs;
	int error;

	/* Builds the clear kernel once per session. */
	if (work->native_clear_binary == NULL) {
		error = drv_i915_native_build_clear_kernel(&work->native_clear_binary);
		if (error != 0)
			return error;
	}

	/* Prepares a minimal compute pipeline and state wrapping the clear binary. */
	kern_memset(&clear_pipe, 0, sizeof(clear_pipe));
	clear_pipe.bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
	clear_pipe.cs_binary = work->native_clear_binary;
	clear_pipe.kernels_ready = 1;
	kern_memset(&clear_state, 0, sizeof(clear_state));
	clear_state.compute_pipeline = &clear_pipe;

	/* Places the clear kernel into an instruction window. */
	error = drv_i915_gfx_window(session,
				    work,
				    NULL,
				    &work->native_clear_window,
				    &work->native_clear_generation,
				    work->native_clear_binary->code,
				    work->native_clear_binary->code_bytes,
				    NULL,
				    0U,
				    NULL,
				    0U,
				    &space);
	if (error != 0)
		return error;

	error = drv_i915_gfx_op_begin(session, work, &space);
	if (error != 0)
		return error;

	/* One workgroup of 128 threads and 16 KiB SLM per subslice. */
	dss_count = drv_i915_gfx_dss_count(session);
	if (dss_count == 0U)
		dss_count = 1U;
	kern_memset(&kernels, 0, sizeof(kernels));
	kern_memset(&grid, 0, sizeof(grid));
	grid.groups[0] = dss_count;
	grid.groups[1] = 1U;
	grid.groups[2] = 1U;
	drv_i915_gfx_thread_ids(local, NULL, &group.threads, &group.right_mask);
	group.shared_bytes = I915_NATIVE_MAX_SHARED_BYTES;
	group.uses_barrier = 0U;
	group.thread_ids = NULL;
	mocs = drv_i915_gfx_mocs_uncached(work->cursor.graphics_ver);

	error = drv_i915_gfx_dispatch_write_group(space.slot, space.slot_va, &clear_state, &group, &grid, work->cursor.graphics_ver);
	if (error == 0) {
		curbe = space.slot + I915_GFX_DYNAMIC_HEAP + I915_GFX_DYN_CURBE;
		table = (uint32_t *)(void *)curbe;
		drv_i915_gfx_thread_ids(local, table, &threads, &right_mask);
		drv_i915_gfx_dispatch_build_group(space.batch, &space, &clear_pipe, &group, &kernels, &grid, dss_count, mocs);
	}

	error = drv_i915_gfx_op_end(session, work, error);
	if (error != 0)
		return error;

	/* Runs the clear dispatch as its own ordinary kernel request. */
	work->native_batch = 0;
	return drv_i915_gfx_flush(session, work);
}

/*
 * Writes and runs a checked dispatch as a request of its own: what the
 * submission recorded before runs first, then a batch of this dispatch
 * alone, to its end.
 */
static int
i915_native_run(
	struct i915_render_session *session,
	const struct i915_gfx_draw_state *state,
	const struct i915_gfx_op *op)
{
	struct i915_gfx_pipeline *pipeline;
	const struct i915_shader_binary *binary;
	const struct gpu_native_dispatch *record;
	struct i915_gfx_session *work;
	struct i915_gfx_op_space space;
	struct i915_gfx_kernels kernels;
	struct i915_gfx_grid grid;
	struct i915_gfx_group group;
	uint8_t *curbe;
	uint32_t *table;
	uint32_t threads;
	uint32_t right_mask;
	uint32_t mocs;
	uint32_t dss_count;
	uint64_t dispatch_start;
	uint64_t dispatch_end;
	uint64_t elapsed;
	int error;

	/* The program the dispatch runs. */
	pipeline = state->compute_pipeline;
	binary = pipeline->cs_binary;
	record = &op->u.native.record;

	/* Takes the session's objects, making them on the first use. */
	work = drv_i915_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* What the submission recorded before runs as its own request. */
	error = drv_i915_gfx_flush(session, work);
	if (error != 0)
		return error;

	/* Times this native dispatch against the submission's cumulative native budget. */
	dispatch_start = drv_i915_perf_now();

	/* Clears residual SLM and EU registers before a native dispatch when prior RCS0 state exists. */
	if (drv_i915_worker_render_dirty != NULL &&
	    drv_i915_worker_render_dirty(session->vk->i915) != 0) {
		error = i915_native_clear_run(session, work);
		if (error != 0)
			return error;
		if (drv_i915_worker_render_mark_clean != NULL)
			drv_i915_worker_render_mark_clean(session->vk->i915);
	}

	/* The workgroup's shape; the threads' IDs are written into the slot below. */
	drv_i915_gfx_thread_ids(record->local_size, NULL, &group.threads, &group.right_mask);
	group.shared_bytes = record->shared_bytes;
	group.uses_barrier = binary->uses_barrier;
	group.thread_ids = NULL;

	/* Every buffer and state of a dispatch is uncached, as a draw's. */
	mocs = drv_i915_gfx_mocs_uncached(work->cursor.graphics_ver);

	/* Gives a program that spills its part of the scratch buffer. */
	kern_memset(&kernels, 0, sizeof(kernels));
	kernels.cs_scratch_bytes = binary->scratch_bytes;
	error = drv_i915_gfx_scratch(session, work, &kernels);
	if (error != 0)
		return error;

	/* Finds the pipeline's instruction window, placing its code the first time. */
	error = drv_i915_gfx_window(session,
				    work,
				    &pipeline->kernel_owner,
				    &pipeline->kernel_window,
				    &pipeline->kernel_generation,
				    binary->code,
				    binary->code_bytes,
				    NULL,
				    0U,
				    NULL,
				    0U,
				    &space);
	if (error != 0)
		return error;

	/* Takes the dispatch's slot and its room in the batch. */
	error = drv_i915_gfx_op_begin(session, work, &space);
	if (error != 0)
		return error;

	/* The record's group counts, from the group of zeros. */
	kern_memset(&grid, 0, sizeof(grid));
	kern_memcpy(grid.groups, record->groups, sizeof(grid.groups));

	/* Writes the interface descriptor and the group counts into the slot. */
	error = drv_i915_gfx_dispatch_write_group(space.slot, space.slot_va, state, &group, &grid, work->cursor.graphics_ver);

	/* Writes the argument block and each thread's IDs after it, then the dispatch's commands. */
	if (error == 0) {
		curbe = space.slot + I915_GFX_DYNAMIC_HEAP + I915_GFX_DYN_CURBE;
		kern_memcpy(curbe, op->u.native.push, op->u.native.push_bytes);
		table = (uint32_t *)(void *)(curbe + binary->cross_thread_regs * I915_NATIVE_REGISTER_BYTES);
		drv_i915_gfx_thread_ids(record->local_size, table, &threads, &right_mask);
		dss_count = drv_i915_gfx_dss_count(session);
		drv_i915_gfx_dispatch_build_group(space.batch, &space, pipeline, &group, &kernels, &grid, dss_count, mocs);
	}

	/* Keeps the dispatch in the batch, or takes it back. */
	error = drv_i915_gfx_op_end(session, work, error);
	if (error != 0) {
		kern_logf("i915: vk: native dispatch of %u x %u x %u groups failed: error %d\n",
			  record->groups[0],
			  record->groups[1],
			  record->groups[2],
			  error);
		return error;
	}

	/* Runs it now, alone, under native compute timeout and hang accounting. */
	work->native_batch = 1;
	error = drv_i915_gfx_flush(session, work);
	if (error != 0)
		return error;

	/* Clears SLM and EU registers after the native dispatch before returning RCS0 to other sessions. */
	if (session->vk->i915->worker != NULL) {
		error = i915_native_clear_run(session, work);
		if (error != 0)
			return error;
		if (drv_i915_worker_render_mark_clean != NULL)
			drv_i915_worker_render_mark_clean(session->vk->i915);
	}

	/*
	 * Marked as after an ordinary dispatch that may write storage: the next
	 * CPU copy of uniform data ends the open batch before it.  This
	 * dispatch's own writes are already done.
	 */
	work->transfer_pending = 1;

	/* Adds this dispatch's elapsed time to the submission's native budget. */
	dispatch_end = drv_i915_perf_now();
	if (dispatch_end >= dispatch_start) {
		elapsed = dispatch_end - dispatch_start;
		if (elapsed > UINT64_MAX - session->native_submit_ns)
			session->native_submit_ns = UINT64_MAX;
		else
			session->native_submit_ns += elapsed;
	}

	/* Succeeded: the dispatch has run. */
	return 0;
}

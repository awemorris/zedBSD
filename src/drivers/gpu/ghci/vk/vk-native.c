/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute kernels (VK_ZEDBSD_native_compute) of the GHCI Vulkan
 * executor.
 *
 * A program blob (struct gpu_native_program of <uapi/gpu-native.h>) holds
 * GSI1 machine instructions compiled on the user side.  Creation checks
 * every header field, places the instructions in the device's read-only
 * executable code heap, and allocates any scratch memory in the data heap.
 * Each native dispatch builds a 128-byte pipeline state record in temporary
 * code-heap memory, loads c0-c3 (scratch base and runtime workgroup size)
 * and the argument block from c4, and emits CMD_DISPATCH flanked by
 * compute-state reset passes so session transitions start from clean
 * local and register state.
 *
 * Only devices with a hardware page-table walker and shader units offer
 * this extension; other devices refuse the commands with ENOTSUP.
 */

#include "vk-native.h"

#include "../compiler/gsi1-abi.h"
#include "../compiler/gsi1-encode.h"
#include "../compiler/gsi1_isa.h"

#include <drivers/gpu/gpu.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>
#include <uapi/gpu-native.h>
#include <uapi/gpu-op.h>

#include <stddef.h>
#include <stdint.h>

/* The argument layout version, lane width, address width and register ceiling of GSI1. */
#define GHCI_NATIVE_ABI_VERSION		1U
#define GHCI_NATIVE_LANES		32U
#define GHCI_NATIVE_ADDRESS_BITS	32U
#define GHCI_NATIVE_MAX_REGISTERS	GSI1_REGISTERS_MAX
#define GHCI_NATIVE_MAX_DEPTH		64U
#define GHCI_NATIVE_MAX_INVOCATIONS	256U
#define GHCI_NATIVE_MAX_GROUPS		65535U
#define GHCI_NATIVE_MAX_SCRATCH_BYTES	65536U
#define GHCI_NATIVE_MAX_INSTRUCTIONS	65536U
#define GHCI_NATIVE_CODE_ALIGN		64U
#define GHCI_NATIVE_PSO_ALIGN		128U
#define GHCI_NATIVE_TAIL_NOPS		8U
#define GHCI_NATIVE_AXES		3U

/*
 * Optional check in the GPU core for other users' open sessions.  Weak so
 * host tests that link the GHCI executor without gpu.c still link cleanly.
 */
extern int drv_gpu_other_user_open(struct drv_gpu_device *device, const void *backend) __attribute__((weak));

static int native_supported(const struct ghci_device *device);
static int native_other_user(const struct ghci_vk_session *session);
static uint32_t native_hardware_lanes(const struct ghci_caps *caps);
static uint32_t native_max_registers(const struct ghci_caps *caps);
static uint32_t native_max_shared(const struct ghci_caps *caps);
static uint32_t native_max_code_bytes(void);
static uint32_t native_isa_version(const struct ghci_caps *caps);
static int native_check_size(const struct ghci_caps *caps, const uint32_t local_size[3]);
static int native_factor_group(uint32_t need, uint32_t unit, uint32_t size[3]);
static int native_properties(struct ghci_vk_session *session, uint32_t requested, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int native_create(struct ghci_vk_session *session, uint32_t requested, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int native_address(struct ghci_vk_session *session, uint32_t requested, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int native_read_program(const struct ghci_caps *caps, const uint8_t *blob, uint64_t blob_bytes, struct gpu_native_program *program);
static int native_ensure_clear(struct ghci_vk_session *session, struct ghci_vk_device *device);
static void native_emit_clear(struct ghci_vk_session *session, struct ghci_vk_device *device, const struct ghci_vk_native_exec *ops);
static void native_load_const(const struct ghci_vk_native_exec *ops, uint32_t first, uint32_t count, const uint32_t *words);

/*
 * Handles the native compute queries and pipeline creation; leaves other
 * opcodes to the remaining routes.
 */
int
ghci_vk_native_route(
	struct ghci_vk_session *session,
	uint32_t opcode,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int supported;
	int error;

	/* Only the three non-recorded native compute commands belong here. */
	*handled = 0;
	if (opcode != GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES &&
	    opcode != GPU_OP_CREATE_NATIVE_PIPELINE &&
	    opcode != GPU_OP_GET_NATIVE_BUFFER_ADDRESS)
		return 0;
	*handled = 1;

	/* Refuses every command on a device that does not offer native compute. */
	supported = native_supported(session->device);
	if (supported == 0) {
		reader->error = 1;
		return ENOTSUP;
	}

	/* Dispatches to the command's own handler. */
	switch (opcode) {
	case GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES:
		error = native_properties(session, requested, reader, reply);
		break;
	case GPU_OP_CREATE_NATIVE_PIPELINE:
		error = native_create(session, requested, reader, reply);
		break;
	default:
		error = native_address(session, requested, reader, reply);
		break;
	}

	/* Reports a wire or device error. */
	if (error != 0)
		return error;

	/* Succeeded: the command ran. */
	return 0;
}

/*
 * Validates and skips the arguments of a recorded GPU_OP_CMD_DISPATCH_NATIVE
 * command as it enters a command buffer's recording.
 */
void
ghci_vk_native_record_check(
	struct ghci_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct gpu_native_dispatch record;
	uint64_t push_bytes;
	uint32_t axis;
	int supported;
	int error;

	/* Refuses recording on a device that does not offer native compute. */
	supported = native_supported(session->device);
	if (supported == 0) {
		reader->error = 1;
		return;
	}

	/* Reads the dispatch record and argument length. */
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++)
		record.local_size[axis] = drv_i915_wire_read_u32(reader);
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++)
		record.groups[axis] = drv_i915_wire_read_u32(reader);
	record.shared_bytes = drv_i915_wire_read_u32(reader);
	record.reserved = drv_i915_wire_read_u32(reader);
	push_bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return;

	/* Checks alignment, argument bound, reserved word and workgroup limits. */
	if ((push_bytes & 3U) != 0U || push_bytes > GSI1_ABI_NATIVE_PUSH_BYTES) {
		reader->error = 1;
		return;
	}
	if (record.reserved != 0U) {
		reader->error = 1;
		return;
	}
	error = native_check_size(&session->device->caps, record.local_size);
	if (error != 0) {
		reader->error = 1;
		return;
	}
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++) {
		if (record.groups[axis] > GHCI_NATIVE_MAX_GROUPS) {
			reader->error = 1;
			return;
		}
	}

	/* Skips the argument payload bytes (already a multiple of four). */
	ghci_vk_skip(reader, push_bytes);
}

/*
 * Converts one recorded GPU_OP_CMD_DISPATCH_NATIVE into ring packets:
 * checks the bound native pipeline and limits, builds a dynamic PSO in
 * temporary code-heap storage, loads c0..c3 and the push block, and emits
 * the dispatch flanked by compute-state reset dispatches.
 */
void
ghci_vk_native_dispatch(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	struct ghci_vk_pipeline *pipeline,
	int in_pass,
	const struct ghci_vk_native_exec *ops,
	struct i915_wire_reader *reader)
{
	struct gpu_native_dispatch record;
	struct ghci_pso pso;
	uint32_t header_words[4];
	uint32_t push_words[GSI1_ABI_NATIVE_PUSH_BYTES / 4U];
	uint32_t words[GHCI_DW_DISPATCH];
	uint32_t hw_size[3];
	uint32_t required;
	uint32_t axis;
	uint32_t invocations;
	uint32_t hw_lanes;
	uint32_t lds;
	uint32_t need;
	uint64_t push_bytes;
	uint64_t scratch_va;
	uint64_t pso_va;
	const uint8_t *push_ptr;
	uint8_t *pso_view;
	int supported;
	int other;
	int error;

	/* Refuses on a device without native compute support. */
	supported = native_supported(session->device);
	if (supported == 0) {
		ops->refuse(ops->context, ENOTSUP, "native compute is not supported on this device");
		return;
	}

	/* Reads the recorded dispatch parameters and argument block. */
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++)
		record.local_size[axis] = drv_i915_wire_read_u32(reader);
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++)
		record.groups[axis] = drv_i915_wire_read_u32(reader);
	record.shared_bytes = drv_i915_wire_read_u32(reader);
	record.reserved = drv_i915_wire_read_u32(reader);
	push_bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0) {
		ops->refuse(ops->context, EINVAL, "a malformed native dispatch record");
		return;
	}
	if ((push_bytes & 3U) != 0U || push_bytes > GSI1_ABI_NATIVE_PUSH_BYTES) {
		ops->refuse(ops->context, EINVAL, "native dispatch push bytes out of bounds");
		return;
	}
	push_ptr = drv_i915_wire_read_array(reader, (size_t)push_bytes, 1U);
	if (push_ptr == NULL) {
		ops->refuse(ops->context, EINVAL, "native dispatch push data past command end");
		return;
	}

	/* Native dispatches run only outside render passes and with a native pipeline bound. */
	if (in_pass != 0) {
		ops->refuse(ops->context, EINVAL, "a native dispatch inside a render pass");
		return;
	}
	if (pipeline == NULL || pipeline->native == 0U) {
		ops->refuse(ops->context, EINVAL, "a native dispatch without a native pipeline bound");
		return;
	}

	/* Refuses execution while another user holds an open session on this device. */
	other = native_other_user(session);
	if (other != 0) {
		ops->refuse(ops->context, EPERM, "native dispatch refused while another user has an open session");
		return;
	}

	/* Checks the dispatch record against the device and bound pipeline limits. */
	if (record.reserved != 0U) {
		ops->refuse(ops->context, EINVAL, "a native dispatch with a reserved word set");
		return;
	}
	error = native_check_size(&session->device->caps, record.local_size);
	if (error != 0) {
		ops->refuse(ops->context, EINVAL, "a native dispatch workgroup past the device's limits");
		return;
	}
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++) {
		if (record.groups[axis] > GHCI_NATIVE_MAX_GROUPS) {
			ops->refuse(ops->context, EINVAL, "a native dispatch group count past 65535");
			return;
		}
	}
	if (push_bytes != pipeline->native_push_bytes) {
		ops->refuse(ops->context, EINVAL, "native dispatch argument size disagrees with the program");
		return;
	}
	required = pipeline->native_required_local_size[0] |
	    pipeline->native_required_local_size[1] |
	    pipeline->native_required_local_size[2];
	if (required != 0U) {
		for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++) {
			if (record.local_size[axis] != pipeline->native_required_local_size[axis]) {
				ops->refuse(ops->context, EINVAL, "native dispatch local size disagrees with the program");
				return;
			}
		}
	}
	if ((pipeline->native_flags & GPU_NATIVE_PROGRAM_SHARED) != 0U) {
		if (record.shared_bytes == 0U ||
		    record.shared_bytes < pipeline->native_shared_bytes ||
		    record.shared_bytes > native_max_shared(&session->device->caps)) {
			ops->refuse(ops->context, EINVAL, "native dispatch local memory out of range");
			return;
		}
	} else if (record.shared_bytes != 0U) {
		ops->refuse(ops->context, EINVAL, "local memory given to a native program without shared flag");
		return;
	}

	/* A zero-group dispatch runs nothing. */
	if (record.groups[0] == 0U || record.groups[1] == 0U || record.groups[2] == 0U)
		return;

	/* Computes the hardware workgroup shape, padding a shared-memory group to fill the shader unit. */
	invocations = record.local_size[0] * record.local_size[1] * record.local_size[2];
	hw_lanes = native_hardware_lanes(&session->device->caps);
	hw_size[0] = record.local_size[0];
	hw_size[1] = record.local_size[1];
	hw_size[2] = record.local_size[2];
	if ((pipeline->native_flags & GPU_NATIVE_PROGRAM_SHARED) != 0U &&
	    hw_lanes > GHCI_NATIVE_LANES &&
	    invocations <= hw_lanes - GHCI_NATIVE_LANES) {
		need = hw_lanes - GHCI_NATIVE_LANES + 1U;
		error = native_factor_group(need, hw_lanes, hw_size);
		if (error != 0) {
			ops->refuse(ops->context, EINVAL, "a padded native workgroup that does not factor");
			return;
		}
	}

	/* Rounds shared memory up to a power of two for the PSO field. */
	lds = record.shared_bytes;
	if (lds != 0U) {
		uint32_t p2;

		p2 = 1U;
		while (p2 < lds && p2 < (1U << 31))
			p2 <<= 1;
		lds = p2;
	}

	/* Builds the dynamic 128-byte compute PSO in read-only temporary code-heap memory. */
	error = ops->code_temp(ops->context, GHCI_PSO_BYTES, GHCI_NATIVE_PSO_ALIGN, &pso_va, &pso_view);
	if (error != 0)
		return;
	kern_memset(&pso, 0, sizeof(pso));
	pso.cs_code = pipeline->code_va[0];
	pso.regs_cs = pipeline->native_registers;
	pso.local_size[0] = hw_size[0];
	pso.local_size[1] = hw_size[1];
	pso.local_size[2] = hw_size[2];
	pso.lds_bytes = lds;
	error = ghci_pso_encode(pso_view, &pso);
	if (error != 0) {
		ops->refuse(ops->context, EINVAL, "a native pipeline state the record cannot hold");
		return;
	}

	/* Ensures the device's compute-state reset program is ready in the code heap. */
	error = native_ensure_clear(session, device);
	if (error != 0) {
		ops->refuse(ops->context, error, "no room for native compute reset state");
		return;
	}

	/* Resets compute local and register state after waiting for prior work. */
	native_emit_clear(session, device, ops);

	/* Binds the dynamic PSO. */
	ops->put(ops->context, words, ghci_cmd_bind_pipeline(words, pso_va));

	/* Loads c0-c3 (scratch base address and runtime local workgroup dimensions). */
	scratch_va = 0U;
	if (pipeline->scratch_block != NULL)
		scratch_va = pipeline->scratch_block->mapping->va + pipeline->scratch_offset;
	header_words[0] = (uint32_t)(scratch_va & 0xffffffffU);
	header_words[1] = (uint32_t)(scratch_va >> 32);
	header_words[2] = record.local_size[0] | (record.local_size[1] << 16);
	header_words[3] = record.local_size[2] | (invocations << 16);
	native_load_const(ops, GSI1_ABI_NATIVE_SCRATCH_LO, 4U, header_words);

	/* Loads the argument block into c4..c259. */
	if (push_bytes != 0U) {
		kern_memcpy(push_words, push_ptr, (size_t)push_bytes);
		native_load_const(ops, GSI1_ABI_NATIVE_PUSH_BASE, (uint32_t)(push_bytes / 4U), push_words);
	}

	/* Dispatches the native compute workgroups. */
	ops->put(ops->context, words, ghci_cmd_dispatch(words, record.groups[0], record.groups[1], record.groups[2]));

	/* Waits for the native dispatch and resets compute local and register state. */
	native_emit_clear(session, device, ops);
}

/* Reports whether the device has both a hardware page-table walker and shader units. */
static int
native_supported(
	const struct ghci_device *device)
{
	/* A walker keeps sessions in distinct address spaces, and shader units run GSI1. */
	if (device == NULL)
		return 0;
	if (!ghci_caps_has(&device->caps, GHCI_HAS_HW_WALKER))
		return 0;
	if (!ghci_caps_has(&device->caps, GHCI_HAS_SHADER_UNITS))
		return 0;

	/* Succeeded: native compute is offered on this device. */
	return 1;
}

/* Reports whether another user currently holds an open session on this device. */
static int
native_other_user(
	const struct ghci_vk_session *session)
{
	int other;

	/* Host tests without gpu.c have a NULL gpu pointer or unresolved weak symbol. */
	if (session->device->gpu == NULL || drv_gpu_other_user_open == NULL)
		return 0;

	/* Queries the GPU core's open-session list. */
	other = drv_gpu_other_user_open(session->device->gpu, session->owner);
	return other;
}

/* Computes the lanes of one shader unit (capped at the hardware group limit). */
static uint32_t
native_hardware_lanes(
	const struct ghci_caps *caps)
{
	uint32_t lanes;

	/* group_warps warps of 32 lanes each, defaulting to 128 when unreported. */
	if (caps->group_warps == 0U)
		return 128U;
	lanes = caps->group_warps * GHCI_NATIVE_LANES;
	if (lanes > GHCI_NATIVE_MAX_INVOCATIONS)
		lanes = GHCI_NATIVE_MAX_INVOCATIONS;
	return lanes;
}

/* Reports the lane register ceiling the hardware and GSI1 encoding allow. */
static uint32_t
native_max_registers(
	const struct ghci_caps *caps)
{
	uint32_t regs;

	/* Defaults to 63 when unreported, and never exceeds GSI1_REGISTERS_MAX. */
	regs = caps->lane_registers;
	if (regs == 0U || regs > GHCI_NATIVE_MAX_REGISTERS)
		regs = GHCI_NATIVE_MAX_REGISTERS;
	return regs;
}

/* Reports the workgroup local memory ceiling, capped at GSI1's 16 KiB limit. */
static uint32_t
native_max_shared(
	const struct ghci_caps *caps)
{
	uint32_t shared;

	/* Clamps to GSI1_ABI_LDS_BYTES. */
	shared = caps->lds_bytes;
	if (shared > GSI1_ABI_LDS_BYTES)
		shared = GSI1_ABI_LDS_BYTES;
	return shared;
}

/* Reports the largest native code section that fits inside one code heap block with its trailing nops. */
static uint32_t
native_max_code_bytes(void)
{
	uint32_t limit;
	uint32_t block_room;

	/* At most 65,536 instructions (512 KiB), and within one executor heap block minus padding. */
	limit = GHCI_NATIVE_MAX_INSTRUCTIONS * 8U;
	block_room = GHCI_VK_HEAP_BLOCK_MAX - GHCI_NATIVE_PSO_ALIGN - GHCI_NATIVE_TAIL_NOPS * 8U;
	if (limit > block_room)
		limit = block_room;
	return limit;
}

/* Reports the GSI1 ISA version word the device advertises. */
static uint32_t
native_isa_version(
	const struct ghci_caps *caps)
{
	/* Uses the capability block's native_isa word, or 1 when left zero. */
	if (caps->native_isa != 0U)
		return caps->native_isa;
	return 1U;
}

/* Checks that a workgroup's dimensions fit within the device's per-axis and total limits. */
static int
native_check_size(
	const struct ghci_caps *caps,
	const uint32_t local_size[3])
{
	uint32_t max_inv;
	uint32_t limits[3];
	uint64_t total;
	uint32_t axis;

	/* Derives per-axis ceilings from the shader unit's invocation count. */
	max_inv = native_hardware_lanes(caps);
	limits[0] = max_inv;
	limits[1] = max_inv;
	limits[2] = max_inv < GHCI_NATIVE_MAX_DEPTH ? max_inv : GHCI_NATIVE_MAX_DEPTH;

	/* Multiplies one side at a time without overflow. */
	total = 1U;
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++) {
		if (local_size[axis] == 0U || local_size[axis] > limits[axis])
			return EINVAL;
		total *= local_size[axis];
		if (total > max_inv)
			return EINVAL;
	}

	/* Succeeded: the workgroup fits. */
	return 0;
}

/* Factors a padded invocation count in [need, unit] into PSO local_size[0..2]. */
static int
native_factor_group(
	uint32_t need,
	uint32_t unit,
	uint32_t size[3])
{
	uint64_t lanes;
	uint32_t rest;
	uint32_t axis;
	uint32_t factor;

	/* A count that fits along X alone. */
	if (need <= GHCI_NATIVE_MAX_INVOCATIONS) {
		size[0] = need;
		size[1] = 1U;
		size[2] = 1U;
		return 0;
	}

	/* Factors across X, Y, Z. */
	for (lanes = need; lanes <= unit; lanes++) {
		rest = (uint32_t)lanes;
		for (axis = 0U; axis < 2U; axis++) {
			factor = rest;
			if (factor > GHCI_NATIVE_MAX_INVOCATIONS)
				factor = GHCI_NATIVE_MAX_INVOCATIONS;
			while (rest % factor != 0U)
				factor--;
			size[axis] = factor;
			rest /= factor;
		}
		if (rest <= GHCI_NATIVE_MAX_DEPTH) {
			size[2] = rest;
			return 0;
		}
	}

	/* No count in the range factored within the PSO fields. */
	return ENOTSUP;
}

/* Answers GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES. */
static int
native_properties(
	struct ghci_vk_session *session,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct gpu_native_properties properties;
	const struct ghci_caps *caps;
	uint32_t hw_lanes;

	/* Consumes the physical device identity. */
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Fills the native compute limits from the device's capability block. */
	caps = &session->device->caps;
	hw_lanes = native_hardware_lanes(caps);
	kern_memset(&properties, 0, sizeof(properties));
	properties.version = GPU_NATIVE_VERSION;
	properties.isa_family = GPU_NATIVE_ISA_GSI1;
	properties.isa_version = native_isa_version(caps);
	properties.abi_version = GHCI_NATIVE_ABI_VERSION;
	properties.address_bits = GHCI_NATIVE_ADDRESS_BITS;
	properties.max_registers = native_max_registers(caps);
	properties.lane_widths = GHCI_NATIVE_LANES;
	properties.hardware_lanes = hw_lanes;
	properties.max_local_invocations = hw_lanes;
	properties.max_local_size[0] = hw_lanes;
	properties.max_local_size[1] = hw_lanes;
	properties.max_local_size[2] = hw_lanes < GHCI_NATIVE_MAX_DEPTH ? hw_lanes : GHCI_NATIVE_MAX_DEPTH;
	properties.max_group_count[0] = GHCI_NATIVE_MAX_GROUPS;
	properties.max_group_count[1] = GHCI_NATIVE_MAX_GROUPS;
	properties.max_group_count[2] = GHCI_NATIVE_MAX_GROUPS;
	properties.max_shared_bytes = native_max_shared(caps);
	properties.max_push_bytes = GSI1_ABI_NATIVE_PUSH_BYTES;
	properties.max_code_bytes = native_max_code_bytes();
	properties.max_scratch_bytes = GHCI_NATIVE_MAX_SCRATCH_BYTES;
	properties.features = 0U;
	properties.watchdog_ms = GHCI_WATCHDOG_MS;

	/* Writes VK_SUCCESS and the properties record when a reply was requested. */
	if (requested != 0U) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_SUCCESS);
		drv_i915_wire_reply_bytes(reply, &properties, sizeof(properties));
	}

	/* Succeeded: the properties are in the reply. */
	return 0;
}

/* Answers GPU_OP_CREATE_NATIVE_PIPELINE. */
static int
native_create(
	struct ghci_vk_session *session,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct gpu_native_program program;
	struct ghci_vk_object *device_obj;
	struct ghci_vk_object *object;
	struct ghci_vk_device *device;
	struct ghci_vk_pipeline *pipeline;
	struct gsi1_extra extra;
	const uint8_t *blob;
	uint8_t *view;
	uint64_t device_id;
	uint64_t blob_bytes;
	uint64_t padded_bytes;
	uint64_t present;
	uint64_t identity;
	uint64_t scratch_total;
	uint64_t charged;
	uint64_t nop;
	uint32_t code_bytes;
	uint32_t warps;
	uint32_t index;
	uint32_t axis;
	uint32_t result;
	int other;
	int error;

	/* Reads [device][u64 blob_bytes][blob padded to 4][u64 present][identity]. */
	device_id = drv_i915_wire_read_u64(reader);
	blob_bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;
	if (blob_bytes > (uint64_t)(reader->size - reader->offset)) {
		reader->error = 1;
		return EINVAL;
	}
	padded_bytes = (blob_bytes + 3U) & ~(uint64_t)3U;
	blob = drv_i915_wire_read_array(reader, (size_t)padded_bytes, 1U);
	present = drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || blob == NULL || present != 1U || identity == 0U) {
		reader->error = 1;
		return EINVAL;
	}

	/* Resolves the logical device. */
	device_obj = ghci_vk_object_find(session, GHCI_VK_DEVICE, device_id);
	if (device_obj == NULL || device_obj->device == NULL) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_INITIALIZATION_FAILED, 0U);
		return 0;
	}
	device = device_obj->device;

	/* Refuses creation while another user holds an open session on this device. */
	other = native_other_user(session);
	if (other != 0) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT, 0U);
		return 0;
	}

	/* Refuses a duplicate pipeline identity before allocating GPU memory. */
	if (ghci_vk_object_find(session, GHCI_VK_PIPELINE, identity) != NULL) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_INITIALIZATION_FAILED, 0U);
		return 0;
	}

	/* Checks the blob header completely before allocating anything. */
	error = native_read_program(&session->device->caps, blob, blob_bytes, &program);
	if (error != 0) {
		result = ghci_vk_result(error);
		ghci_vk_reply_created(reply, requested, result, 0U);
		return 0;
	}

	/* Computes the code-heap allocation (code plus 8 trailing nops) and total scratch bytes. */
	code_bytes = program.code_bytes + GHCI_NATIVE_TAIL_NOPS * 8U;
	warps = session->device->caps.resident_warps & 0xffffU;
	if (program.scratch_bytes != 0U && warps == 0U) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT, 0U);
		return 0;
	}
	scratch_total = (uint64_t)program.scratch_bytes * (uint64_t)warps;
	if (scratch_total > GHCI_VK_HEAP_BLOCK_MAX) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY, 0U);
		return 0;
	}

	/* Accounts the pipeline's host and heap bytes against the session budget. */
	charged = sizeof(*pipeline) + (uint64_t)code_bytes + scratch_total;
	error = ghci_vk_budget_take(session, charged);
	if (error != 0) {
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY, 0U);
		return 0;
	}

	/* Allocates the pipeline record. */
	pipeline = kern_calloc(1U, sizeof(*pipeline));
	if (pipeline == NULL) {
		ghci_vk_budget_give(session, charged);
		ghci_vk_reply_created(reply, requested, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY, 0U);
		return 0;
	}
	pipeline->bind_point = (uint32_t)VK_PIPELINE_BIND_POINT_COMPUTE;
	pipeline->native = 1U;
	pipeline->native_registers = program.registers;
	pipeline->native_flags = program.flags;
	pipeline->native_shared_bytes = program.shared_bytes;
	pipeline->native_push_bytes = program.push_bytes;
	for (axis = 0U; axis < GHCI_NATIVE_AXES; axis++)
		pipeline->native_required_local_size[axis] = program.required_local_size[axis];
	pipeline->charged = charged;

	/* Places the native instructions in the read-only executable code heap with 8 trailing nops. */
	error = ghci_vk_heap_take(session, device, GHCI_VK_HEAP_CODE, code_bytes, GHCI_NATIVE_CODE_ALIGN, &pipeline->block, &pipeline->offset);
	if (error != 0) {
		kern_free(pipeline);
		ghci_vk_budget_give(session, charged);
		ghci_vk_reply_created(reply, requested, ghci_vk_result(error), 0U);
		return 0;
	}
	view = pipeline->block->allocation->view + pipeline->offset;
	kern_memcpy(view, blob + program.code_offset, program.code_bytes);
	kern_memset(&extra, 0, sizeof(extra));
	nop = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_NOP, 0U, 0U, 0U, 0U, &extra);
	for (index = 0U; index < GHCI_NATIVE_TAIL_NOPS; index++) {
		uint32_t lo;
		uint32_t hi;

		lo = (uint32_t)nop;
		hi = (uint32_t)(nop >> 32);
		kern_memcpy(view + program.code_bytes + index * 8U, &lo, 4U);
		kern_memcpy(view + program.code_bytes + index * 8U + 4U, &hi, 4U);
	}
	pipeline->code_va[0] = pipeline->block->mapping->va + pipeline->offset;

	/* Allocates scratch memory in the data heap when the program spills. */
	if (scratch_total != 0U) {
		error = ghci_vk_heap_take(session, device, GHCI_VK_HEAP_DATA, (uint32_t)scratch_total, GHCI_NATIVE_CODE_ALIGN, &pipeline->scratch_block, &pipeline->scratch_offset);
		if (error != 0) {
			ghci_vk_heap_give(pipeline->block, pipeline->offset);
			kern_free(pipeline);
			ghci_vk_budget_give(session, charged);
			ghci_vk_reply_created(reply, requested, ghci_vk_result(error), 0U);
			return 0;
		}
	}

	/* Publishes the pipeline object under its wire identity. */
	object = NULL;
	error = ghci_vk_object_add(session, GHCI_VK_PIPELINE, identity, device, &object);
	if (error != 0) {
		if (pipeline->scratch_block != NULL)
			ghci_vk_heap_give(pipeline->scratch_block, pipeline->scratch_offset);
		ghci_vk_heap_give(pipeline->block, pipeline->offset);
		kern_free(pipeline);
		ghci_vk_budget_give(session, charged);
		ghci_vk_reply_created(reply, requested, ghci_vk_result(error), 0U);
		return 0;
	}
	object->as.pipeline = pipeline;
	object->charged = charged;

	/* Succeeded: replies with the new pipeline's identity. */
	ghci_vk_reply_created(reply, requested, (uint32_t)VK_SUCCESS, identity);
	return 0;
}

/* Answers GPU_OP_GET_NATIVE_BUFFER_ADDRESS. */
static int
native_address(
	struct ghci_vk_session *session,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct ghci_vk_object *device_obj;
	struct ghci_vk_object *buffer_obj;
	uint64_t device_id;
	uint64_t buffer_id;
	uint64_t address;
	int error;

	/* Reads the device and buffer identities. */
	device_id = drv_i915_wire_read_u64(reader);
	buffer_id = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Resolves the buffer and its bound GPU virtual address. */
	address = 0U;
	error = EINVAL;
	device_obj = ghci_vk_object_find(session, GHCI_VK_DEVICE, device_id);
	buffer_obj = ghci_vk_object_find(session, GHCI_VK_BUFFER, buffer_id);
	if (device_obj != NULL &&
	    buffer_obj != NULL &&
	    buffer_obj->device == device_obj->device &&
	    buffer_obj->as.buffer.memory != 0U) {
		error = ghci_vk_bound_va(session, buffer_obj->as.buffer.memory, buffer_obj->as.buffer.offset, &address);
		if (error == 0 && address == 0U)
			error = EINVAL;
	}

	/* Replies with VK_SUCCESS and the address, or INITIALIZATION_FAILED. */
	if (requested != 0U) {
		drv_i915_wire_reply_u32(reply, ghci_vk_result(error));
		if (error == 0)
			drv_i915_wire_reply_u64(reply, address);
	}

	/* Succeeded: the reply is written. */
	return 0;
}

/* Validates every field of a GSI1 native program blob header. */
static int
native_read_program(
	const struct ghci_caps *caps,
	const uint8_t *blob,
	uint64_t blob_bytes,
	struct gpu_native_program *program)
{
	uint64_t code_end;
	uint32_t index;
	uint32_t required;
	int error;

	/* Refuses a blob shorter than the header. */
	if (blob_bytes < sizeof(*program))
		return EINVAL;
	kern_memcpy(program, blob, sizeof(*program));

	/* Checks format magic, version, reserved words and known flags. */
	if (program->magic != GPU_NATIVE_MAGIC)
		return EINVAL;
	if (program->version != GPU_NATIVE_VERSION)
		return EINVAL;
	for (index = 0U; index < sizeof(program->reserved) / sizeof(program->reserved[0]); index++) {
		if (program->reserved[index] != 0U)
			return EINVAL;
	}
	if ((program->flags & ~(GPU_NATIVE_PROGRAM_BARRIER | GPU_NATIVE_PROGRAM_SHARED)) != 0U)
		return EINVAL;

	/* Checks ISA family, version and ABI version. */
	if (program->isa_family != GPU_NATIVE_ISA_GSI1)
		return ENOTSUP;
	if (program->isa_version != native_isa_version(caps))
		return ENOTSUP;
	if (program->abi_version != GHCI_NATIVE_ABI_VERSION)
		return ENOTSUP;

	/* Checks blob length and code section alignment, size and bounds. */
	if ((uint64_t)program->total_bytes != blob_bytes)
		return EINVAL;
	if (program->code_offset < sizeof(*program))
		return EINVAL;
	if ((program->code_offset % GHCI_NATIVE_CODE_ALIGN) != 0U)
		return EINVAL;
	if (program->code_bytes == 0U || (program->code_bytes & 7U) != 0U)
		return EINVAL;
	if (program->code_bytes > native_max_code_bytes())
		return E2BIG;
	code_end = (uint64_t)program->code_offset + (uint64_t)program->code_bytes;
	if (code_end > (uint64_t)program->total_bytes)
		return EINVAL;

	/* Checks registers, lane width and per-warp scratch size. */
	if (program->registers == 0U)
		return EINVAL;
	if (program->registers > native_max_registers(caps))
		return E2BIG;
	if (program->lanes != GHCI_NATIVE_LANES)
		return ENOTSUP;
	if (program->scratch_bytes > GHCI_NATIVE_MAX_SCRATCH_BYTES)
		return E2BIG;
	if ((program->scratch_bytes & (program->scratch_bytes - 1U)) != 0U)
		return EINVAL;

	/* Checks argument block size and local memory fields. */
	if ((program->push_bytes & 3U) != 0U)
		return EINVAL;
	if (program->push_bytes > GSI1_ABI_NATIVE_PUSH_BYTES)
		return E2BIG;
	if ((program->flags & GPU_NATIVE_PROGRAM_SHARED) == 0U && program->shared_bytes != 0U)
		return EINVAL;
	if (program->shared_bytes > native_max_shared(caps))
		return E2BIG;

	/* Checks required_local_size: either all zero or all nonzero within limits. */
	required = 0U;
	for (index = 0U; index < GHCI_NATIVE_AXES; index++)
		required |= program->required_local_size[index];
	if (required != 0U) {
		for (index = 0U; index < GHCI_NATIVE_AXES; index++) {
			if (program->required_local_size[index] == 0U)
				return EINVAL;
		}
		error = native_check_size(caps, program->required_local_size);
		if (error != 0)
			return E2BIG;
	}

	/* Succeeded: header fields are valid. */
	return 0;
}

/*
 * Builds and places the device's internal compute-state reset program in the
 * read-only code heap on first use: zeroes local shared memory (when present)
 * and every lane register up to the device's register ceiling.
 */
static int
native_ensure_clear(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device)
{
	struct ghci_pso pso;
	struct gsi1_extra extra;
	uint64_t code[96];
	uint32_t hw_size[3];
	uint32_t count;
	uint32_t regs;
	uint32_t lds;
	uint32_t hw_lanes;
	uint32_t loop_pc;
	uint32_t done_pc;
	uint32_t reg;
	uint32_t bytes;
	uint32_t offset;
	struct ghci_vk_heap_block *block;
	uint8_t *view;
	uint64_t base;
	int error;

	/* Already built and placed in this device's code heap. */
	if (device->native_clear.block != NULL)
		return 0;

	/* Sizes the reset workgroup to cover the shader unit's lanes and LDS. */
	regs = native_max_registers(&session->device->caps);
	if (regs < 5U)
		regs = 5U;
	lds = native_max_shared(&session->device->caps);
	hw_lanes = native_hardware_lanes(&session->device->caps);
	error = native_factor_group(hw_lanes, hw_lanes, hw_size);
	if (error != 0) {
		hw_size[0] = GHCI_NATIVE_LANES;
		hw_size[1] = 1U;
		hw_size[2] = 1U;
		hw_lanes = GHCI_NATIVE_LANES;
	}

	/* Encodes the reset loop over local memory when the unit has LDS. */
	count = 0U;
	kern_memset(&extra, 0, sizeof(extra));
	if (lds != 0U) {
		/* r0 = lidn * 4, r1 = hw_lanes * 4, r2 = lds_bytes. */
		code[count++] = gsi1_encode_shift(GSI1_F3_SLL, GSI1_F7_BASE, 0U, GSI1_LIDN, 2U);
		code[count++] = gsi1_encode_movi(1U, hw_lanes * 4U);
		code[count++] = gsi1_encode_movi(2U, lds);
		loop_pc = count;
		/* r3 = (r0 < r2); if none, leave loop. */
		code[count++] = gsi1_encode_r(GSI1_OP_OP, GSI1_F3_SLTU, GSI1_F7_BASE, 3U, 0U, 2U, &extra);
		done_pc = count;
		code[count++] = 0U; /* patched below */
		/* Narrow EXEC to lanes with r0 < lds, store zero, restore EXEC. */
		extra.sub = GSI1_EXEC_SAVE;
		code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_EXEC, 0U, 4U, 0U, 0U, &extra);
		extra.sub = GSI1_EXEC_AND;
		code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_EXEC, 0U, 0U, 3U, 0U, &extra);
		code[count++] = gsi1_encode_s(GSI1_OP_CUSTOM0, GSI1_F3_STS, 0U, GSI1_ZERO, 0);
		extra.sub = GSI1_EXEC_SET;
		code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_EXEC, 0U, 0U, 4U, 0U, &extra);
		kern_memset(&extra, 0, sizeof(extra));
		code[count++] = gsi1_encode_r(GSI1_OP_OP, GSI1_F3_ADD, GSI1_F7_BASE, 0U, 0U, 1U, &extra);
		code[count] = gsi1_encode_b(GSI1_F3_J, 0U, (int32_t)loop_pc - (int32_t)count);
		count++;
		code[done_pc] = gsi1_encode_b(GSI1_F3_BNONE, 3U, (int32_t)count - (int32_t)done_pc);
		code[count++] = gsi1_encode_i(GSI1_OP_CUSTOM0, GSI1_F3_FENCE, 0U, 0U, (int32_t)GSI1_FENCE_SHARED, 0U);
		code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM0, GSI1_F3_BAR, 0U, 0U, 0U, 0U, &extra);
	}

	/* Zeroes every lane register up to regs, then ends with 8 trailing nops. */
	for (reg = 0U; reg < regs; reg++)
		code[count++] = gsi1_encode_movi(reg, 0U);
	code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM0, GSI1_F3_END, 0U, 0U, 0U, 0U, &extra);
	for (reg = 0U; reg < GHCI_NATIVE_TAIL_NOPS; reg++)
		code[count++] = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_NOP, 0U, 0U, 0U, 0U, &extra);

	/* Allocates 128-byte PSO + code in the code heap. */
	bytes = GHCI_PSO_BYTES + count * 8U;
	error = ghci_vk_heap_take(session, device, GHCI_VK_HEAP_CODE, bytes, GHCI_NATIVE_PSO_ALIGN, &block, &offset);
	if (error != 0)
		return error;
	view = block->allocation->view + offset;
	base = block->mapping->va + offset;
	kern_memset(view, 0, bytes);

	/* Writes the code instructions word0 then word1. */
	for (reg = 0U; reg < count; reg++) {
		uint32_t lo;
		uint32_t hi;

		lo = (uint32_t)code[reg];
		hi = (uint32_t)(code[reg] >> 32);
		kern_memcpy(view + GHCI_PSO_BYTES + reg * 8U, &lo, 4U);
		kern_memcpy(view + GHCI_PSO_BYTES + reg * 8U + 4U, &hi, 4U);
	}

	/* Rounds LDS to a power of two for the PSO and encodes the PSO at offset 0. */
	if (lds != 0U) {
		uint32_t p2;

		p2 = 1U;
		while (p2 < lds && p2 < (1U << 31))
			p2 <<= 1;
		lds = p2;
	}
	kern_memset(&pso, 0, sizeof(pso));
	pso.cs_code = base + GHCI_PSO_BYTES;
	pso.regs_cs = regs;
	pso.local_size[0] = hw_size[0];
	pso.local_size[1] = hw_size[1];
	pso.local_size[2] = hw_size[2];
	pso.lds_bytes = lds;
	error = ghci_pso_encode(view, &pso);
	if (error != 0) {
		ghci_vk_heap_give(block, offset);
		return error;
	}

	/* Records the placed reset pipeline on the device. */
	device->native_clear.block = block;
	device->native_clear.offset = offset;
	device->native_clear.pso_va = base;

	/* Succeeded: the compute-state reset pipeline is ready. */
	return 0;
}

/* Emits a wait-idle barrier, one reset workgroup per shader unit, and a second wait-idle barrier. */
static void
native_emit_clear(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	const struct ghci_vk_native_exec *ops)
{
	uint32_t words[GHCI_DW_BARRIER];
	uint32_t units;

	/* Dispatches at least one reset workgroup per shader unit. */
	units = session->device->caps.num_su;
	if (units == 0U)
		units = 1U;

	/* Waits for prior work, runs the reset dispatch, then waits for completion. */
	ops->put(ops->context, words, ghci_cmd_barrier(words, 0U, 0U, GHCI_BARRIER_WAIT_IDLE));
	ops->put(ops->context, words, ghci_cmd_bind_pipeline(words, device->native_clear.pso_va));
	ops->put(ops->context, words, ghci_cmd_dispatch(words, units, 1U, 1U));
	ops->put(ops->context, words, ghci_cmd_barrier(words, 0U, 0U, GHCI_BARRIER_WAIT_IDLE));
}

/* Emits CMD_LOAD_CONST packets in chunks of at most GHCI_CONST_LOAD_MAX (32) words. */
static void
native_load_const(
	const struct ghci_vk_native_exec *ops,
	uint32_t first,
	uint32_t count,
	const uint32_t *words)
{
	uint32_t packet[3U + GHCI_CONST_LOAD_MAX];
	uint32_t piece;
	uint32_t done;

	/* Splits ranges longer than 32 words into sequential LOAD_CONST packets. */
	done = 0U;
	while (done < count) {
		piece = count - done;
		if (piece > GHCI_CONST_LOAD_MAX)
			piece = GHCI_CONST_LOAD_MAX;
		ops->put(ops->context, packet, ghci_cmd_load_const(packet, first + done, piece, words + done));
		done += piece;
	}
}

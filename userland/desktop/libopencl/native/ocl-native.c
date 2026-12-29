/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute program blob builder.
 *
 * Compiles the shared scalar compute IR with the GPU backend named by
 * struct gpu_native_properties (Intel Gen12 EU or GHCI GSI1) and packs the
 * machine code behind a 128-byte struct gpu_native_program header.
 */

#include "ocl-native.h"

#include "drivers/gpu/compiler/optimize.h"
#include "drivers/gpu/ghci/compiler/gsi1-compile.h"
#include "drivers/gpu/i915/compiler/compiler.h"

#include <kern/kmem.h>
#include <uapi/errno.h>

#include <stdlib.h>
#include <string.h>

/* Fixed header layout, ABI version and ISA-specific constants. */
#define OCL_NATIVE_ABI_VERSION		1U
#define OCL_NATIVE_CODE_OFFSET		128U
#define OCL_NATIVE_I915_GEN12_VER	1200U
#define OCL_NATIVE_I915_REGISTERS	128U
#define OCL_NATIVE_I915_LANES		8U
#define OCL_NATIVE_I915_INST_ALIGN	16U
#define OCL_NATIVE_GSI1_LANES		32U
#define OCL_NATIVE_GSI1_INST_ALIGN	8U
#define OCL_NATIVE_AXES			3U

/* Forward declarations of internal blob builder helpers. */
static void set_error_message(char *errbuf, size_t errbuf_size, const char *message);
static int round_up_pow2_u32(uint32_t value, uint32_t *out_value);
static int ir_uses_shared(const struct drv_gpu_shader_ir *ir);
static int validate_common(const struct drv_gpu_shader_ir *ir, const struct ocl_front_kernel_info *info, const struct gpu_native_properties *props, char *errbuf, size_t errbuf_size);
static int pack_blob(const struct gpu_native_program *header, const void *code, uint32_t code_bytes, uint8_t **out_blob, size_t *out_bytes, char *errbuf, size_t errbuf_size);
static int build_i915_blob(const struct drv_gpu_shader_ir *ir, const struct ocl_front_kernel_info *info, const struct gpu_native_properties *props, uint8_t **out_blob, size_t *out_bytes, char *errbuf, size_t errbuf_size);
static int build_gsi1_blob(const struct drv_gpu_shader_ir *ir, const struct ocl_front_kernel_info *info, const struct gpu_native_properties *props, uint8_t **out_blob, size_t *out_bytes, char *errbuf, size_t errbuf_size);

/*
 * Compiles a native compute scalar IR into a target-specific program blob.
 *
 * Selects the backend from props->isa_family, checks all resource limits
 * against props, and returns a newly allocated blob buffer in *out_blob
 * (length in *out_bytes) that the caller releases with free().
 */
int
ocl_native_build_blob(
	const struct drv_gpu_shader_ir *ir,
	const struct ocl_front_kernel_info *info,
	const struct gpu_native_properties *props,
	uint8_t **out_blob,
	size_t *out_bytes,
	char *errbuf,
	size_t errbuf_size)
{
	int error;

	/* Clears the optional error message buffer before validation begins. */
	set_error_message(errbuf, errbuf_size, "");

	/* Rejects null output pointers before modifying caller outputs. */
	if (out_blob == NULL || out_bytes == NULL) {
		set_error_message(errbuf, errbuf_size, "output blob pointers must not be null");
		return EINVAL;
	}

	/* Initializes outputs to empty before attempting compilation. */
	*out_blob = NULL;
	*out_bytes = 0;

	/* Checks required inputs and target-independent program limits. */
	error = validate_common(ir, info, props, errbuf, errbuf_size);
	if (error != 0)
		return error;

	/* Dispatches code generation to the target instruction set backend. */
	switch (props->isa_family) {
	case GPU_NATIVE_ISA_INTEL_EU:
		error = build_i915_blob(ir, info, props, out_blob, out_bytes, errbuf, errbuf_size);
		break;
	case GPU_NATIVE_ISA_GSI1:
		error = build_gsi1_blob(ir, info, props, out_blob, out_bytes, errbuf, errbuf_size);
		break;
	default:
		set_error_message(errbuf, errbuf_size, "unsupported native ISA family");
		return ENOTSUP;
	}

	/* Reports any backend refusal or allocation failure. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns the packed program blob in *out_blob. */
	return 0;
}

/*
 * Lowers, optimizes and compiles an OpenCL Kernel SPIR-V module into a
 * native program blob for the target described by props.
 *
 * Populates *out_info with the push-data argument layout and returns the
 * compiled blob in *out_blob (freed by the caller with free()).
 */
int
ocl_native_compile_spirv(
	const uint32_t *words,
	size_t word_count,
	const char *kernel_name,
	const struct gpu_native_properties *props,
	struct ocl_front_kernel_info *out_info,
	uint8_t **out_blob,
	size_t *out_bytes,
	char *errbuf,
	size_t errbuf_size)
{
	struct ocl_front_limits limits;
	struct ocl_front_kernel_info info;
	struct ocl_front_diagnostic diag;
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_shader_ir optimized;
	struct drv_gpu_shader_optimize_options opt_options;
	const struct drv_gpu_shader_ir *active_ir;
	int error;

	/* Clears the optional error buffer before validation begins. */
	set_error_message(errbuf, errbuf_size, "");

	/* Rejects null output pointers and target properties. */
	if (out_blob == NULL || out_bytes == NULL || out_info == NULL || props == NULL) {
		set_error_message(errbuf, errbuf_size, "null argument to ocl_native_compile_spirv");
		return EINVAL;
	}

	/* Initializes outputs to empty before starting the pipeline. */
	*out_blob = NULL;
	*out_bytes = 0;
	memset(out_info, 0, sizeof(*out_info));

	/* Checks the properties version and ABI before lowering SPIR-V. */
	if (props->version != GPU_NATIVE_VERSION) {
		set_error_message(errbuf, errbuf_size, "unsupported native properties version");
		return ENOTSUP;
	}

	if (props->abi_version != OCL_NATIVE_ABI_VERSION) {
		set_error_message(errbuf, errbuf_size, "unsupported native ABI version");
		return ENOTSUP;
	}

	/* Lowers the requested SPIR-V kernel entry point into scalar compute IR. */
	limits.address_bits = props->address_bits;
	limits.max_push_bytes = props->max_push_bytes;
	ir = NULL;
	memset(&info, 0, sizeof(info));
	memset(&diag, 0, sizeof(diag));

	error = ocl_front_lower(words,
				word_count,
				kernel_name,
				&limits,
				&ir,
				&info,
				&diag);
	if (error != 0) {
		if (diag.message[0] != '\0')
			set_error_message(errbuf, errbuf_size, diag.message);
		else
			set_error_message(errbuf, errbuf_size, "OpenCL SPIR-V lowering failed");
		return error;
	}

	/* Runs the target-independent scalar IR optimizer when applicable. */
	memset(&opt_options, 0, sizeof(opt_options));
	opt_options.runs_every_block = 1U;
	opt_options.simplify = 1U;
	opt_options.extended_operations = 1U;
	memset(&optimized, 0, sizeof(optimized));

	error = drv_gpu_shader_optimize(ir, &opt_options, &optimized);
	if (error != 0) {
		drv_gpu_shader_ir_free(ir);
		set_error_message(errbuf, errbuf_size, "out of memory optimizing shader IR");
		return error;
	}

	/* Uses the rewritten instruction list when the optimizer produced one. */
	active_ir = ir;
	if (optimized.instructions != NULL)
		active_ir = &optimized;

	/* Compiles the IR with the selected GPU backend and packs the native blob. */
	error = ocl_native_build_blob(active_ir,
				      &info,
				      props,
				      out_blob,
				      out_bytes,
				      errbuf,
				      errbuf_size);

	/* Releases the optimizer copy and parsed IR before returning. */
	if (optimized.instructions != NULL)
		kern_free(optimized.instructions);
	drv_gpu_shader_ir_free(ir);

	/* Reports any backend compilation or packaging error. */
	if (error != 0)
		return error;

	/* Publishes the kernel push-data layout metadata alongside the blob. */
	*out_info = info;

	/* Succeeded: SPIR-V compiled and packed into a native program blob. */
	return 0;
}

/* Copies a diagnostic string safely into a caller-supplied error buffer. */
static void
set_error_message(
	char *errbuf,
	size_t errbuf_size,
	const char *message)
{
	size_t idx;

	/* Skips writing when no diagnostic buffer was provided. */
	if (errbuf == NULL || errbuf_size == 0)
		return;

	/* Treats a null message pointer as an empty string. */
	if (message == NULL) {
		errbuf[0] = '\0';
		return;
	}

	/* Copies bytes up to one slot before the terminating NUL. */
	idx = 0;
	while (idx + 1 < errbuf_size && message[idx] != '\0') {
		errbuf[idx] = message[idx];
		idx++;
	}
	errbuf[idx] = '\0';
}

/* Rounds a nonzero 32-bit size up to the next power of two, rejecting overflow. */
static int
round_up_pow2_u32(
	uint32_t value,
	uint32_t *out_value)
{
	uint32_t pow2;

	/* Preserves zero unchanged because zero means no scratch space. */
	if (value == 0U) {
		*out_value = 0U;
		return 0;
	}

	/* Refuses values above 2^31 that cannot round up inside uint32_t. */
	if (value > 0x80000000U)
		return E2BIG;

	/* Doubles from 1 until reaching at least value. */
	pow2 = 1U;
	while (pow2 < value)
		pow2 <<= 1;

	/* Succeeded: returns the power-of-two ceiling. */
	*out_value = pow2;
	return 0;
}

/* Reports whether a compute IR uses fixed or dynamic workgroup shared memory. */
static int
ir_uses_shared(
	const struct drv_gpu_shader_ir *ir)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;

	/* Fixed local memory requires shared-memory dispatch handling. */
	if (ir->shared_bytes != 0U)
		return 1;

	/* Scans instructions for any access targeting workgroup shared memory. */
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];
		if (inst->op == DRV_GPU_IR_LOAD_SHARED ||
		    inst->op == DRV_GPU_IR_STORE_SHARED)
			return 1;
		if (inst->op == DRV_GPU_IR_ATOMIC &&
		    inst->location == DRV_GPU_IR_LOCATION_SHARED)
			return 1;
		if ((inst->op == DRV_GPU_IR_LOAD_RAW ||
		     inst->op == DRV_GPU_IR_STORE_RAW ||
		     inst->op == DRV_GPU_IR_ATOMIC_RAW) &&
		    inst->location == DRV_GPU_IR_SPACE_SHARED)
			return 1;
	}

	/* No fixed shared bytes and no shared-memory instructions. */
	return 0;
}

/* Validates inputs and target-independent limits shared by every ISA backend. */
static int
validate_common(
	const struct drv_gpu_shader_ir *ir,
	const struct ocl_front_kernel_info *info,
	const struct gpu_native_properties *props,
	char *errbuf,
	size_t errbuf_size)
{
	uint64_t invocations;
	uint32_t required;
	uint32_t axis;

	/* Rejects null input structures. */
	if (ir == NULL || info == NULL || props == NULL) {
		set_error_message(errbuf, errbuf_size, "null input to ocl_native_build_blob");
		return EINVAL;
	}

	/* Verifies the properties record version and native ABI version. */
	if (props->version != GPU_NATIVE_VERSION) {
		set_error_message(errbuf, errbuf_size, "unsupported native properties version");
		return ENOTSUP;
	}

	if (props->abi_version != OCL_NATIVE_ABI_VERSION) {
		set_error_message(errbuf, errbuf_size, "unsupported native ABI version");
		return ENOTSUP;
	}

	/* Requires a native compute IR matching ABI version 1. */
	if (ir->stage != DRV_GPU_STAGE_COMPUTE || ir->native_abi != OCL_NATIVE_ABI_VERSION) {
		set_error_message(errbuf, errbuf_size, "shader IR is not a native compute kernel");
		return EINVAL;
	}

	/* Verifies push-data alignment, consistency and device ceiling. */
	if (info->push_bytes != ir->push_bytes) {
		set_error_message(errbuf, errbuf_size, "push data size mismatch between IR and kernel info");
		return EINVAL;
	}

	if ((info->push_bytes & 3U) != 0U) {
		set_error_message(errbuf, errbuf_size, "push data size must be a multiple of 4 bytes");
		return EINVAL;
	}

	if (info->push_bytes > props->max_push_bytes) {
		set_error_message(errbuf, errbuf_size, "kernel push data exceeds device limit");
		return E2BIG;
	}

	/* Verifies fixed local memory consistency and device shared memory limit. */
	if (info->shared_bytes != ir->shared_bytes) {
		set_error_message(errbuf, errbuf_size, "local memory size mismatch between IR and kernel info");
		return EINVAL;
	}

	if (info->shared_bytes > props->max_shared_bytes) {
		set_error_message(errbuf, errbuf_size, "kernel local memory exceeds device limit");
		return E2BIG;
	}

	/* Verifies required_local_size is either all zero or within device workgroup limits. */
	required = info->required_local_size[0] |
		   info->required_local_size[1] |
		   info->required_local_size[2];
	if (required != 0U) {
		invocations = 1U;
		for (axis = 0U; axis < OCL_NATIVE_AXES; axis++) {
			if (info->required_local_size[axis] == 0U) {
				set_error_message(errbuf, errbuf_size, "required local size must be all zero or all nonzero");
				return EINVAL;
			}
			if (props->max_local_size[axis] != 0U &&
			    info->required_local_size[axis] > props->max_local_size[axis]) {
				set_error_message(errbuf, errbuf_size, "required local size exceeds device axis limit");
				return E2BIG;
			}
			invocations *= info->required_local_size[axis];
			if (props->max_local_invocations != 0U &&
			    invocations > props->max_local_invocations) {
				set_error_message(errbuf, errbuf_size, "required local size exceeds device invocation limit");
				return E2BIG;
			}
		}
	}

	/* Succeeded: common IR and properties checks passed. */
	return 0;
}

/* Allocates and writes a struct gpu_native_program header followed by code bytes. */
static int
pack_blob(
	const struct gpu_native_program *header,
	const void *code,
	uint32_t code_bytes,
	uint8_t **out_blob,
	size_t *out_bytes,
	char *errbuf,
	size_t errbuf_size)
{
	uint8_t *blob;
	size_t total_bytes;

	/* Verifies the header fits cleanly ahead of the 64-byte-aligned code section. */
	if (sizeof(*header) > OCL_NATIVE_CODE_OFFSET) {
		set_error_message(errbuf, errbuf_size, "native program header exceeds code offset");
		return EINVAL;
	}

	/* Allocates zero-filled storage so padding and reserved fields remain zero. */
	total_bytes = (size_t)OCL_NATIVE_CODE_OFFSET + (size_t)code_bytes;
	blob = (uint8_t *)calloc(1, total_bytes);
	if (blob == NULL) {
		set_error_message(errbuf, errbuf_size, "out of memory allocating native program blob");
		return ENOMEM;
	}

	/* Copies the header at offset 0 and the machine code at offset 128. */
	memcpy(blob, header, sizeof(*header));
	memcpy(blob + OCL_NATIVE_CODE_OFFSET, code, code_bytes);

	/* Succeeded: transfers ownership of the packed blob to the caller. */
	*out_blob = blob;
	*out_bytes = total_bytes;
	return 0;
}

/* Compiles a native compute IR for Intel Gen12 EU and packs its program blob. */
static int
build_i915_blob(
	const struct drv_gpu_shader_ir *ir,
	const struct ocl_front_kernel_info *info,
	const struct gpu_native_properties *props,
	uint8_t **out_blob,
	size_t *out_bytes,
	char *errbuf,
	size_t errbuf_size)
{
	struct i915_shader_binary *binary;
	struct gpu_native_program header;
	uint32_t scratch_bytes;
	uint32_t flags;
	uint32_t axis;
	int uses_shared;
	int error;

	/* Verifies Gen12.0 ISA version, 64-bit addressing, SIMD8 lane support and GRF ceiling. */
	if (props->isa_version != OCL_NATIVE_I915_GEN12_VER) {
		set_error_message(errbuf, errbuf_size, "unsupported Intel EU ISA version");
		return ENOTSUP;
	}

	if ((props->lane_widths & OCL_NATIVE_I915_LANES) == 0U) {
		set_error_message(errbuf, errbuf_size, "device does not support SIMD8 EU kernels");
		return ENOTSUP;
	}

	if (props->address_bits != 64U) {
		set_error_message(errbuf, errbuf_size, "Intel EU target requires 64-bit device addresses");
		return EINVAL;
	}

	if (props->max_registers < OCL_NATIVE_I915_REGISTERS) {
		set_error_message(errbuf, errbuf_size, "device register ceiling below 128 GRFs");
		return E2BIG;
	}

	/* Invokes the Gen12 EU backend on the scalar IR. */
	binary = NULL;
	error = drv_i915_shader_compile(ir, &binary);
	if (error != 0 || binary == NULL) {
		if (binary != NULL)
			drv_i915_shader_binary_free(binary);
		set_error_message(errbuf, errbuf_size, "Intel EU backend failed to compile kernel");
		if (error == 0)
			return EINVAL;
		return error;
	}

	/* Checks the encoded EU binary size against alignment and device code limits. */
	if (binary->code == NULL ||
	    binary->code_bytes == 0U ||
	    (binary->code_bytes & (OCL_NATIVE_I915_INST_ALIGN - 1U)) != 0U) {
		drv_i915_shader_binary_free(binary);
		set_error_message(errbuf, errbuf_size, "Intel EU backend produced invalid code size");
		return EINVAL;
	}

	if (props->max_code_bytes != 0U && binary->code_bytes > props->max_code_bytes) {
		drv_i915_shader_binary_free(binary);
		set_error_message(errbuf, errbuf_size, "compiled EU code exceeds device limit");
		return E2BIG;
	}

	if (binary->code_bytes > UINT32_MAX - OCL_NATIVE_CODE_OFFSET) {
		drv_i915_shader_binary_free(binary);
		set_error_message(errbuf, errbuf_size, "compiled EU code length overflows header");
		return E2BIG;
	}

	/* Rounds any nonzero scratch requirement to a power of two and checks the device limit. */
	scratch_bytes = 0U;
	error = round_up_pow2_u32(binary->scratch_bytes, &scratch_bytes);
	if (error != 0 || scratch_bytes > props->max_scratch_bytes) {
		drv_i915_shader_binary_free(binary);
		set_error_message(errbuf, errbuf_size, "compiled EU scratch memory exceeds device limit");
		return E2BIG;
	}

	/* Sets barrier and local-memory capability flags required by the kernel driver. */
	flags = 0U;
	if (binary->uses_barrier != 0U || info->uses_barrier != 0U || ir->uses_barrier != 0U)
		flags |= GPU_NATIVE_PROGRAM_BARRIER;
	uses_shared = ir_uses_shared(ir);
	if (uses_shared != 0)
		flags |= GPU_NATIVE_PROGRAM_SHARED;

	/* Populates the 128-byte native program header with zeroed reserved fields. */
	memset(&header, 0, sizeof(header));
	header.magic = GPU_NATIVE_MAGIC;
	header.version = GPU_NATIVE_VERSION;
	header.total_bytes = OCL_NATIVE_CODE_OFFSET + binary->code_bytes;
	header.isa_family = GPU_NATIVE_ISA_INTEL_EU;
	header.isa_version = props->isa_version;
	header.abi_version = OCL_NATIVE_ABI_VERSION;
	header.code_offset = OCL_NATIVE_CODE_OFFSET;
	header.code_bytes = binary->code_bytes;
	header.registers = OCL_NATIVE_I915_REGISTERS;
	header.lanes = OCL_NATIVE_I915_LANES;
	header.scratch_bytes = scratch_bytes;
	header.shared_bytes = info->shared_bytes;
	header.push_bytes = info->push_bytes;
	for (axis = 0U; axis < OCL_NATIVE_AXES; axis++)
		header.required_local_size[axis] = info->required_local_size[axis];
	header.flags = flags;

	/* Copies header and EU machine code into the output blob and frees the backend binary. */
	error = pack_blob(&header, binary->code, binary->code_bytes, out_blob, out_bytes, errbuf, errbuf_size);
	drv_i915_shader_binary_free(binary);
	if (error != 0)
		return error;

	/* Succeeded: packed Gen12 EU program blob. */
	return 0;
}

/* Compiles a native compute IR for GHCI GSI1 and packs its program blob. */
static int
build_gsi1_blob(
	const struct drv_gpu_shader_ir *ir,
	const struct ocl_front_kernel_info *info,
	const struct gpu_native_properties *props,
	uint8_t **out_blob,
	size_t *out_bytes,
	char *errbuf,
	size_t errbuf_size)
{
	struct ghci_gsi1_options options;
	struct ghci_gsi1_program *prog;
	struct ghci_gsi1_diagnostic diag;
	struct gpu_native_program header;
	uint32_t code_bytes;
	uint32_t registers;
	uint32_t scratch_bytes;
	uint32_t flags;
	uint32_t axis;
	int error;

	/* Verifies 32-lane warp support, 32-bit addressing and nonzero ISA/register metadata. */
	if (props->isa_version == 0U) {
		set_error_message(errbuf, errbuf_size, "GSI1 ISA version must be nonzero");
		return EINVAL;
	}

	if ((props->lane_widths & OCL_NATIVE_GSI1_LANES) == 0U) {
		set_error_message(errbuf, errbuf_size, "device does not support 32-lane GSI1 kernels");
		return ENOTSUP;
	}

	if (props->address_bits != 32U) {
		set_error_message(errbuf, errbuf_size, "GSI1 target requires 32-bit device addresses");
		return EINVAL;
	}

	if (props->max_registers == 0U) {
		set_error_message(errbuf, errbuf_size, "GSI1 device register ceiling must be nonzero");
		return EINVAL;
	}

	/* Configures GSI1 compilation limits from the device properties. */
	memset(&options, 0, sizeof(options));
	options.registers = props->max_registers;
	options.unit_lanes = props->hardware_lanes;

	/* Compiles the scalar IR into GSI1 instruction words. */
	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	error = ghci_gsi1_compile_ir(ir, &options, &prog, &diag);
	if (error != 0 || prog == NULL) {
		if (prog != NULL)
			ghci_gsi1_program_free(prog);
		if (diag.reason != NULL && diag.reason[0] != '\0')
			set_error_message(errbuf, errbuf_size, diag.reason);
		else
			set_error_message(errbuf, errbuf_size, "GSI1 backend failed to compile kernel");
		if (error == 0)
			return EINVAL;
		return error;
	}

	/* Verifies instruction word pairs and derives byte length (two 32-bit words per 8-byte instruction). */
	if (prog->words == NULL ||
	    prog->word_count == 0U ||
	    (prog->word_count & 1U) != 0U ||
	    prog->word_count > (UINT32_MAX - OCL_NATIVE_CODE_OFFSET) / 4U) {
		ghci_gsi1_program_free(prog);
		set_error_message(errbuf, errbuf_size, "GSI1 backend produced invalid instruction stream");
		return EINVAL;
	}

	code_bytes = prog->word_count * 4U;
	if ((code_bytes & (OCL_NATIVE_GSI1_INST_ALIGN - 1U)) != 0U) {
		ghci_gsi1_program_free(prog);
		set_error_message(errbuf, errbuf_size, "compiled GSI1 code size is not 8-byte aligned");
		return EINVAL;
	}

	if (props->max_code_bytes != 0U && code_bytes > props->max_code_bytes) {
		ghci_gsi1_program_free(prog);
		set_error_message(errbuf, errbuf_size, "compiled GSI1 code exceeds device limit");
		return E2BIG;
	}

	/* Validates lane register usage against the device ceiling. */
	registers = prog->used_regs;
	if (registers == 0U)
		registers = 1U;
	if (registers > props->max_registers) {
		ghci_gsi1_program_free(prog);
		set_error_message(errbuf, errbuf_size, "compiled GSI1 register usage exceeds device limit");
		return E2BIG;
	}

	/* Rounds any nonzero per-warp scratch size up to a power of two and checks the device ceiling. */
	scratch_bytes = 0U;
	error = round_up_pow2_u32(prog->scratch_bytes, &scratch_bytes);
	if (error != 0 || scratch_bytes > props->max_scratch_bytes) {
		ghci_gsi1_program_free(prog);
		set_error_message(errbuf, errbuf_size, "compiled GSI1 scratch memory exceeds device limit");
		return E2BIG;
	}

	/* Sets barrier and local-memory flags matching the GSI1 backend's decision. */
	flags = 0U;
	if (info->uses_barrier != 0U || ir->uses_barrier != 0U)
		flags |= GPU_NATIVE_PROGRAM_BARRIER;
	if ((prog->flags & GHCI_GSI1_FLAG_NATIVE_SHARED) != 0U)
		flags |= GPU_NATIVE_PROGRAM_SHARED;

	/* Populates the 128-byte native program header with zeroed reserved fields. */
	memset(&header, 0, sizeof(header));
	header.magic = GPU_NATIVE_MAGIC;
	header.version = GPU_NATIVE_VERSION;
	header.total_bytes = OCL_NATIVE_CODE_OFFSET + code_bytes;
	header.isa_family = GPU_NATIVE_ISA_GSI1;
	header.isa_version = props->isa_version;
	header.abi_version = OCL_NATIVE_ABI_VERSION;
	header.code_offset = OCL_NATIVE_CODE_OFFSET;
	header.code_bytes = code_bytes;
	header.registers = registers;
	header.lanes = OCL_NATIVE_GSI1_LANES;
	header.scratch_bytes = scratch_bytes;
	header.shared_bytes = info->shared_bytes;
	header.push_bytes = info->push_bytes;
	for (axis = 0U; axis < OCL_NATIVE_AXES; axis++)
		header.required_local_size[axis] = info->required_local_size[axis];
	header.flags = flags;

	/* Copies header and GSI1 32-bit word pairs (word0, word1) into the blob and frees prog. */
	error = pack_blob(&header, prog->words, code_bytes, out_blob, out_bytes, errbuf, errbuf_size);
	ghci_gsi1_program_free(prog);
	if (error != 0)
		return error;

	/* Succeeded: packed GSI1 program blob. */
	return 0;
}

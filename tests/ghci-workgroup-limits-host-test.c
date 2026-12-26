/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the GHCI compute workgroup limits across the shader
 * compiler (src/drivers/gpu/ghci/compiler/gsi1-compile.c), the PSO encoder
 * (src/drivers/gpu/ghci/cmd.c), and the Vulkan capability limits
 * (src/drivers/gpu/ghci/vk/vk-caps.c):
 *   - GSI1_GROUP_AXIS_MAX and LOCAL_SIZE_XY_MAX are both 256;
 *   - PSO validation accepts axis 256, rejects 257 and any zero axis when
 *     cs_code is set, and rejects non-zero axes when cs_code is 0;
 *   - factor_group() never produces an axis above 256 and returns ENOTSUP
 *     for non-divisible counts above 256;
 *   - vk-caps.c never reports maxComputeWorkGroupSize or
 *     maxComputeWorkGroupInvocations above 256 or inconsistent with the
 *     compiler and PSO constants across all shader-unit configurations.
 *
 * Build and run it with tests/ghci-workgroup-limits-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/ghci/vk/vk.h"
#include "uapi/errno.h"

/* Pull in cmd.c and gsi1-compile.c directly so their constants and factor_group() can be verified. */
#include "drivers/gpu/ghci/cmd.c"
#include "drivers/gpu/ghci/compiler/gsi1-compile.c"

/* The register window size for decoding capability blocks. */
#define WINDOW_WORDS		64U

/* The hardware/firmware workgroup axis and invocation ceiling. */
#define HW_WORKGROUP_MAX	256U
#define HW_WORKGROUP_Z_MAX	64U

/* How many checks failed and ran. */
static int failures;
static int checks;

static void expect(const char *name, uint64_t got, uint64_t want);
static int encode_pso(uint64_t cs_code, uint32_t x, uint32_t y, uint32_t z);
static int decode_caps(uint32_t num_su, uint32_t resident, struct ghci_caps *caps);
static void check_constants(void);
static void check_pso_axes(void);
static void check_factor_group(void);
static void check_padded_compile(void);
static void check_vk_caps_case(const char *name, uint32_t num_su, uint32_t resident);
static void check_vk_caps_all(void);

/* Gives the compiler its zeroed memory on the host. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	/* Delegates to the host allocator. */
	return calloc(count, bytes);
}

/* Gives the compiler its memory on the host. */
void *
kern_malloc(
	size_t bytes)
{
	/* Delegates to the host allocator. */
	return malloc(bytes);
}

/* Releases the compiler's memory on the host. */
void
kern_free(
	void *pointer)
{
	/* Delegates to the host allocator. */
	free(pointer);
}

/* Stubs the float ratio helper called by vk-caps.c. */
uint32_t
ghci_vk_float_ratio(
	uint64_t numerator,
	uint64_t denominator)
{
	(void)numerator;
	(void)denominator;

	/* Not exercised by workgroup limit checks. */
	return 0U;
}

/* Stubs the float bit writer called by vk-caps.c. */
void
ghci_vk_set_float(
	float *destination,
	uint32_t bits)
{
	/* Writes the raw IEEE 754 bits. */
	memcpy(destination, &bits, sizeof(bits));
}

/* Counts a check, and reports one whose value is not the one wanted. */
static void
expect(
	const char *name,
	uint64_t got,
	uint64_t want)
{
	checks++;

	/* Reports a mismatch. */
	if (got != want) {
		printf("FAIL %s: got %llu, want %llu\n", name, (unsigned long long)got, (unsigned long long)want);
		failures++;
	}
}

/* Encodes a pipeline state with the given compute entry point and workgroup axes. */
static int
encode_pso(
	uint64_t cs_code,
	uint32_t x,
	uint32_t y,
	uint32_t z)
{
	struct ghci_pso pso;
	uint8_t record[GHCI_PSO_BYTES];
	int error;

	/* Populates the minimal PSO fields. */
	memset(&pso, 0, sizeof(pso));
	pso.cs_code = cs_code;
	if (cs_code != 0U)
		pso.regs_cs = 1U;
	pso.local_size[0] = x;
	pso.local_size[1] = y;
	pso.local_size[2] = z;

	/* Encodes the PSO record. */
	error = ghci_pso_encode(record, &pso);
	return error;
}

/* Decodes a synthetic capability block for the given shader-unit and warp counts. */
static int
decode_caps(
	uint32_t num_su,
	uint32_t resident,
	struct ghci_caps *caps)
{
	uint32_t window[WINDOW_WORDS];
	uint32_t words[GHCI_CAPS_HEADER_DWORDS];
	int error;

	/* Builds the boot register window. */
	memset(window, 0, sizeof(window));
	memset(words, 0, sizeof(words));
	window[GHCI_REG_MAGIC / 4U] = GHCI_MAGIC_VALUE;
	window[GHCI_REG_VERSION / 4U] = GHCI_VERSION_MAJOR << GHCI_VERSION_MAJOR_SHIFT;
	window[GHCI_REG_BOOT_CAPS / 4U] = (GHCI_VA_ENC_32 << GHCI_BOOT_VA_BITS_SHIFT) | (GHCI_PA_ENC_40 << GHCI_BOOT_PA_BITS_SHIFT);

	/* Builds the capability block header. */
	words[GHCI_CAPS_WORD_ID] = GHCI_CAPS_ID_VALUE;
	words[GHCI_CAPS_WORD_INFO] = 1U | (GHCI_CAPS_HEADER_DWORDS << GHCI_CAPS_DWORDS_SHIFT);
	words[GHCI_CAPS_WORD_DEVICE_CAPS] = num_su << GHCI_CAP_NUM_SU_SHIFT;
	words[GHCI_CAPS_WORD_FEATURE] = GHCI_VA_ENC_32 | (GHCI_PA_ENC_40 << GHCI_FEATURE_PA_BITS_SHIFT) | (1U << GHCI_FEATURE_LDS_KB_SHIFT);
	words[GHCI_CAPS_WORD_RESIDENT_WARPS] = resident | (32U << 16);
	words[GHCI_CAPS_WORD_FMT_FIRST] = GHCI_CAPS_HEADER_DWORDS;
	words[GHCI_CAPS_WORD_FMT_COUNT] = 0U;

	/* Decodes boot registers and capability block. */
	error = ghci_caps_boot(window, caps);
	if (error != 0)
		return error;

	error = ghci_caps_block(words, GHCI_CAPS_HEADER_DWORDS, caps);
	if (error != 0)
		return error;

	/* Succeeded: decoded capability block. */
	return 0;
}

/* Pins the compiler and PSO axis limit constants to 256. */
static void
check_constants(void)
{
	/* Both axis constants must equal 256 and match each other. */
	expect("GSI1_GROUP_AXIS_MAX == 256", GSI1_GROUP_AXIS_MAX, HW_WORKGROUP_MAX);
	expect("LOCAL_SIZE_XY_MAX == 256", LOCAL_SIZE_XY_MAX, HW_WORKGROUP_MAX);
	expect("GSI1_GROUP_AXIS_MAX == LOCAL_SIZE_XY_MAX", GSI1_GROUP_AXIS_MAX, LOCAL_SIZE_XY_MAX);
	expect("GSI1_GROUP_INVOCATIONS_MAX == 256", GSI1_GROUP_INVOCATIONS_MAX, HW_WORKGROUP_MAX);
	expect("LOCAL_INVOCATIONS_MAX == 256", LOCAL_INVOCATIONS_MAX, HW_WORKGROUP_MAX);
	expect("GSI1_GROUP_DEPTH_MAX == 64", GSI1_GROUP_DEPTH_MAX, HW_WORKGROUP_Z_MAX);
	expect("LOCAL_SIZE_Z_MAX == 64", LOCAL_SIZE_Z_MAX, HW_WORKGROUP_Z_MAX);
}

/* Checks PSO encoding for axis values 256, 257, 0, and non-compute pipelines. */
static void
check_pso_axes(void)
{
	int error;

	/* Compute PSO: boundary 256 accepted on x and y, 64 on z. */
	error = encode_pso(0x10000U, 256U, 1U, 1U);
	expect("pso compute: (256, 1, 1)", (uint64_t)error, 0U);
	error = encode_pso(0x10000U, 1U, 256U, 1U);
	expect("pso compute: (1, 256, 1)", (uint64_t)error, 0U);
	error = encode_pso(0x10000U, 1U, 1U, 64U);
	expect("pso compute: (1, 1, 64)", (uint64_t)error, 0U);

	/* Compute PSO: 257 rejected on x and y, 65 rejected on z. */
	error = encode_pso(0x10000U, 257U, 1U, 1U);
	expect("pso compute: (257, 1, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 1U, 257U, 1U);
	expect("pso compute: (1, 257, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 1U, 1U, 65U);
	expect("pso compute: (1, 1, 65)", (uint64_t)error, (uint64_t)EINVAL);

	/* Compute PSO: any zero axis rejected, including with large other axes. */
	error = encode_pso(0x10000U, 0U, 1U, 1U);
	expect("pso compute: (0, 1, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 1U, 0U, 1U);
	expect("pso compute: (1, 0, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 1U, 1U, 0U);
	expect("pso compute: (1, 1, 0)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 0U, 0U, 0U);
	expect("pso compute: (0, 0, 0)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 257U, 0U, 1U);
	expect("pso compute: (257, 0, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0x10000U, 512U, 0U, 1U);
	expect("pso compute: (512, 0, 1)", (uint64_t)error, (uint64_t)EINVAL);

	/* Non-compute PSO: (0, 0, 0) accepted, any non-zero axis rejected. */
	error = encode_pso(0U, 0U, 0U, 0U);
	expect("pso graphics: (0, 0, 0)", (uint64_t)error, 0U);
	error = encode_pso(0U, 1U, 0U, 0U);
	expect("pso graphics: (1, 0, 0)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0U, 0U, 1U, 0U);
	expect("pso graphics: (0, 1, 0)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0U, 0U, 0U, 1U);
	expect("pso graphics: (0, 0, 1)", (uint64_t)error, (uint64_t)EINVAL);
	error = encode_pso(0U, 1U, 1U, 1U);
	expect("pso graphics: (1, 1, 1)", (uint64_t)error, (uint64_t)EINVAL);
}

/* Checks factor_group() keeps every axis <= 256 and handles non-divisible counts. */
static void
check_factor_group(void)
{
	uint32_t size[3];
	uint64_t product;
	int error;

	/* Standard padded unit sizes: 2, 4, 8 warps and exact 256. */
	error = factor_group(33U, 64U, size);
	expect("factor_group(33, 64): ok", (uint64_t)error, 0U);
	expect("factor_group(33, 64): x", size[0], 33U);
	expect("factor_group(33, 64): y", size[1], 1U);
	expect("factor_group(33, 64): z", size[2], 1U);

	error = factor_group(97U, 128U, size);
	expect("factor_group(97, 128): ok", (uint64_t)error, 0U);
	expect("factor_group(97, 128): x", size[0], 97U);

	error = factor_group(225U, 256U, size);
	expect("factor_group(225, 256): ok", (uint64_t)error, 0U);
	expect("factor_group(225, 256): x", size[0], 225U);

	error = factor_group(256U, 256U, size);
	expect("factor_group(256, 256): ok", (uint64_t)error, 0U);
	expect("factor_group(256, 256): x", size[0], 256U);
	expect("factor_group(256, 256): y", size[1], 1U);
	expect("factor_group(256, 256): z", size[2], 1U);

	/* Non-divisible prime count above 256 alone cannot factor within axis <= 256. */
	error = factor_group(257U, 257U, size);
	expect("factor_group(257, 257): prime refused", (uint64_t)error, (uint64_t)ENOTSUP);

	error = factor_group(263U, 263U, size);
	expect("factor_group(263, 263): prime refused", (uint64_t)error, (uint64_t)ENOTSUP);

	/* Range starting at prime 257 skips 257 and factors 258 into axes <= 256. */
	memset(size, 0, sizeof(size));
	error = factor_group(257U, 258U, size);
	expect("factor_group(257, 258): ok", (uint64_t)error, 0U);
	expect("factor_group(257, 258): x <= 256", size[0] <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
	expect("factor_group(257, 258): y <= 256", size[1] <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
	expect("factor_group(257, 258): z <= 64", size[2] <= HW_WORKGROUP_Z_MAX ? 1U : 0U, 1U);
	product = (uint64_t)size[0] * size[1] * size[2];
	expect("factor_group(257, 258): product == 258", product, 258U);
}

/* Checks padded compute compilation produces valid hardware_size <= 256 and rejects > 256. */
static void
check_padded_compile(void)
{
	struct drv_gpu_shader_ir ir;
	struct ghci_gsi1_options options;
	struct ghci_gsi1_program *program;
	struct ghci_gsi1_diagnostic diagnostic;
	static const uint32_t valid_units[3] = { 64U, 128U, 256U };
	uint32_t index;
	char label[96];
	int error;

	/* Minimal compute shader with shared memory so group_is_padded() activates. */
	memset(&ir, 0, sizeof(ir));
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.local_size[0] = 1U;
	ir.local_size[1] = 1U;
	ir.local_size[2] = 1U;
	ir.shared_bytes = 64U;

	/* Valid shader units (2, 4, 8 warps) produce padded hardware_size accepted by PSO. */
	for (index = 0U; index < 3U; index++) {
		memset(&options, 0, sizeof(options));
		memset(&diagnostic, 0, sizeof(diagnostic));
		options.unit_lanes = valid_units[index];
		program = NULL;
		error = ghci_gsi1_compile_ir(&ir, &options, &program, &diagnostic);
		snprintf(label, sizeof(label), "padded compile unit=%u: ok", valid_units[index]);
		expect(label, (uint64_t)error, 0U);
		if (error == 0) {
			snprintf(label, sizeof(label), "padded compile unit=%u: x <= 256", valid_units[index]);
			expect(label, program->hardware_size[0] <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
			snprintf(label, sizeof(label), "padded compile unit=%u: pso accepts", valid_units[index]);
			error = encode_pso(0x10000U, program->hardware_size[0], program->hardware_size[1], program->hardware_size[2]);
			expect(label, (uint64_t)error, 0U);
			ghci_gsi1_program_free(program);
		}
	}

	/* Unit with 10 warps (320 lanes -> need 289 > 256) is refused with ENOTSUP. */
	memset(&options, 0, sizeof(options));
	memset(&diagnostic, 0, sizeof(diagnostic));
	options.unit_lanes = 320U;
	program = NULL;
	error = ghci_gsi1_compile_ir(&ir, &options, &program, &diagnostic);
	expect("padded compile unit=320: refused", (uint64_t)error, (uint64_t)ENOTSUP);
}

/* Checks one vk-caps.c configuration against 256 and the compiler/PSO constants. */
static void
check_vk_caps_case(
	const char *name,
	uint32_t num_su,
	uint32_t resident)
{
	struct ghci_caps caps;
	VkPhysicalDeviceLimits limits;
	char label[128];
	int error;

	/* Decodes the capability block. */
	memset(&limits, 0, sizeof(limits));
	error = decode_caps(num_su, resident, &caps);
	snprintf(label, sizeof(label), "%s: decode", name);
	expect(label, (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* Computes Vulkan limits and checks they stay within 256 and both constants. */
	ghci_vk_caps_limits(&caps, &limits);
	snprintf(label, sizeof(label), "%s: invocations <= 256", name);
	expect(label, limits.maxComputeWorkGroupInvocations <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: invocations <= GSI1_GROUP_INVOCATIONS_MAX", name);
	expect(label, limits.maxComputeWorkGroupInvocations <= GSI1_GROUP_INVOCATIONS_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: invocations <= LOCAL_INVOCATIONS_MAX", name);
	expect(label, limits.maxComputeWorkGroupInvocations <= LOCAL_INVOCATIONS_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[0] <= GSI1_GROUP_AXIS_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[0] <= GSI1_GROUP_AXIS_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[0] <= LOCAL_SIZE_XY_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[0] <= LOCAL_SIZE_XY_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[1] <= GSI1_GROUP_AXIS_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[1] <= GSI1_GROUP_AXIS_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[1] <= LOCAL_SIZE_XY_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[1] <= LOCAL_SIZE_XY_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[2] <= GSI1_GROUP_DEPTH_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[2] <= GSI1_GROUP_DEPTH_MAX ? 1U : 0U, 1U);
	snprintf(label, sizeof(label), "%s: size[2] <= LOCAL_SIZE_Z_MAX", name);
	expect(label, limits.maxComputeWorkGroupSize[2] <= LOCAL_SIZE_Z_MAX ? 1U : 0U, 1U);

	/* PSO encoder must accept every reported single-axis maximum. */
	error = encode_pso(0x10000U, limits.maxComputeWorkGroupSize[0], 1U, 1U);
	snprintf(label, sizeof(label), "%s: pso accepts size[0]", name);
	expect(label, (uint64_t)error, 0U);
	error = encode_pso(0x10000U, 1U, limits.maxComputeWorkGroupSize[1], 1U);
	snprintf(label, sizeof(label), "%s: pso accepts size[1]", name);
	expect(label, (uint64_t)error, 0U);
	error = encode_pso(0x10000U, 1U, 1U, limits.maxComputeWorkGroupSize[2]);
	snprintf(label, sizeof(label), "%s: pso accepts size[2]", name);
	expect(label, (uint64_t)error, 0U);
}

/* Sweeps all relevant shader-unit and warp configurations for vk-caps.c. */
static void
check_vk_caps_all(void)
{
	struct ghci_caps caps;
	VkPhysicalDeviceLimits limits;
	uint32_t window[WINDOW_WORDS];
	int error;

	/* Standard and oversized SU/warp configurations. */
	check_vk_caps_case("1 su 1 warp", 1U, 1U);
	check_vk_caps_case("1 su 2 warps", 1U, 2U);
	check_vk_caps_case("1 su 4 warps", 1U, 4U);
	check_vk_caps_case("1 su 8 warps", 1U, 8U);
	check_vk_caps_case("1 su 16 warps", 1U, 16U);
	check_vk_caps_case("1 su 64 warps", 1U, 64U);
	check_vk_caps_case("2 su 4 warps", 2U, 4U);
	check_vk_caps_case("2 su 16 warps", 2U, 16U);
	check_vk_caps_case("3 su 7 warps", 3U, 7U);
	check_vk_caps_case("4 su 32 warps", 4U, 32U);
	check_vk_caps_case("4 su 64 warps", 4U, 64U);
	check_vk_caps_case("8 su 128 warps", 8U, 128U);
	check_vk_caps_case("0 su 4 warps", 0U, 4U);
	check_vk_caps_case("1 su 0 warps", 1U, 0U);

	/* Booted-only device without a capability block. */
	memset(window, 0, sizeof(window));
	memset(&limits, 0, sizeof(limits));
	window[GHCI_REG_MAGIC / 4U] = GHCI_MAGIC_VALUE;
	window[GHCI_REG_VERSION / 4U] = GHCI_VERSION_MAJOR << GHCI_VERSION_MAJOR_SHIFT;
	window[GHCI_REG_BOOT_CAPS / 4U] = GHCI_VA_ENC_32 << GHCI_BOOT_VA_BITS_SHIFT;
	error = ghci_caps_boot(window, &caps);
	expect("booted only: decode", (uint64_t)error, 0U);
	if (error == 0) {
		ghci_vk_caps_limits(&caps, &limits);
		expect("booted only: invocations <= 256", limits.maxComputeWorkGroupInvocations <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
		expect("booted only: size[0] <= 256", limits.maxComputeWorkGroupSize[0] <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
		expect("booted only: size[1] <= 256", limits.maxComputeWorkGroupSize[1] <= HW_WORKGROUP_MAX ? 1U : 0U, 1U);
		expect("booted only: size[2] <= 64", limits.maxComputeWorkGroupSize[2] <= HW_WORKGROUP_Z_MAX ? 1U : 0U, 1U);
	}
}

/* Runs the checks and reports the count. */
int
main(void)
{
	/* Checks constants, PSO validation, factor_group(), padded compilation, and vk-caps consistency. */
	check_constants();
	check_pso_axes();
	check_factor_group();
	check_padded_compile();
	check_vk_caps_all();

	/* Reports the pass/fail count. */
	printf("ghci-workgroup-limits-host-test: %d passed, %d failed\n", checks - failures, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

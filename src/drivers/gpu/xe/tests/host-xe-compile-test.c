/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's Xe2 code generator (compiler/compile.c):
 * compiles one compute, vertex or fragment SPIR-V module, checks the
 * kernel's shape and writes its EU code for a disassembler; or checks the
 * integer division's arithmetic on the host.
 *
 *   host-xe-compile-test [-vertex|-fragment] FILE.spv OUT.bin
 *                                             compiles, checks and writes the kernel
 *   host-xe-compile-test -refuse [-vertex|-fragment] FILE.spv
 *                                             expects the module to be refused
 *   host-xe-compile-test -divide              runs the division's steps in C over many operands
 *
 * The checks of a kernel, each printed as a line the script reads:
 *   - every instruction is whole (sixteen bytes) and the last one is the
 *     end of the thread: a compute thread's sent to the message gateway
 *     outside the mask, a vertex thread's to the URB, a fragment thread's
 *     render-target write to the render cache;
 *   - no SEND but the last ends the thread;
 *   - a compute binary describes the workgroup: sixteen channels to a
 *     thread, the threads of a group, the push data and the thread's own
 *     data; a vertex or fragment binary its push data's register.
 *
 * Nothing in this file is evidence about GPU execution: the encoding is
 * judged by Mesa's Xe2 disassembler and assembler (the script), and the
 * division only as arithmetic.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The kernel's allocator, on the host. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

#include "../../compiler/spirv.c"
#include "../compiler/eu.c"
#include "../compiler/compile.c"

/* The SEND opcode, its end-of-thread bit, and the message gateway. */
#define TEST_OP_SEND		0x31U
#define TEST_OP_SENDC		0x32U
#define TEST_EOT_BIT		34U
#define TEST_NO_MASK_BIT	31U
#define TEST_SFID_GATEWAY	3U
#define TEST_SFID_RENDER_CACHE	5U
#define TEST_SFID_URB		6U

static uint32_t *test_read(const char *path, size_t *words);
static uint32_t test_bit(const uint32_t *inst, unsigned bit);
static int test_check_kernel(const char *path, const struct xe_shader_binary *binary);
static int test_divide(void);
static uint32_t test_divide_one(uint32_t dividend, uint32_t divisor, int remainder);
static uint32_t test_multiply_high(uint32_t left, uint32_t right);

/* Runs the mode the arguments name. */
int
main(
	int argc,
	char **argv)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	struct xe_shader_binary *binary;
	const char *path;
	uint32_t *code;
	size_t words;
	enum drv_gpu_shader_stage stage;
	int refuse;
	int error;
	int arg;
	FILE *file;

	/* The division's arithmetic needs no module. */
	if (argc == 2 && strcmp(argv[1], "-divide") == 0)
		return test_divide();

	/* The mode, the stage, the module and the output. */
	refuse = 0;
	arg = 1;
	if (arg < argc && strcmp(argv[arg], "-refuse") == 0) {
		refuse = 1;
		arg++;
	}
	stage = DRV_GPU_STAGE_COMPUTE;
	if (arg < argc && strcmp(argv[arg], "-vertex") == 0) {
		stage = DRV_GPU_STAGE_VERTEX;
		arg++;
	} else if (arg < argc && strcmp(argv[arg], "-fragment") == 0) {
		stage = DRV_GPU_STAGE_FRAGMENT;
		arg++;
	}
	if (arg + 2 - refuse != argc) {
		fprintf(stderr, "usage: host-xe-compile-test [-vertex|-fragment] FILE.spv OUT.bin | -refuse [-vertex|-fragment] FILE.spv | -divide\n");
		return 2;
	}
	path = argv[arg];

	/* Reads the module. */
	code = test_read(path, &words);
	if (code == NULL) {
		fprintf(stderr, "%s: cannot be read\n", path);
		return 1;
	}

	/* Parses it as a shader of the stage with the backend's features. */
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(code, words, stage, XE_SHADER_SPIRV_FEATURES, &ir, &diagnostic);

	/* A module that must be refused passes when the parser or the compiler refuses it. */
	if (refuse != 0) {
		if (error != 0) {
			printf("%s: refused as expected by the parser: %d (%s)\n", path, error, diagnostic.reason != NULL ? diagnostic.reason : "?");
			return 0;
		}
		error = drv_xe_shader_compile(ir, &binary);
		if (error != 0) {
			printf("%s: refused as expected by the compiler: %d\n", path, error);
			return 0;
		}
		printf("%s: FAIL accepted, but must be refused\n", path);
		return 1;
	}

	/* Any other module must parse and compile. */
	if (error != 0) {
		printf("%s: FAIL refused by the parser: %d (%s, opcode %u)\n", path, error,
		       diagnostic.reason != NULL ? diagnostic.reason : "?", diagnostic.opcode);
		return 1;
	}
	error = drv_xe_shader_compile(ir, &binary);
	if (error != 0) {
		printf("%s: FAIL refused by the compiler: %d\n", path, error);
		return 1;
	}

	/* The kernel's shape. */
	if (test_check_kernel(path, binary) != 0)
		return 1;

	/* Writes the kernel for the disassembler. */
	file = fopen(argv[arg + 1], "wb");
	if (file == NULL)
		return 1;
	fwrite(binary->code, 1U, binary->code_bytes, file);
	fclose(file);

	/* Reports the layout. */
	if (stage != DRV_GPU_STAGE_COMPUTE) {
		printf("%s: %u instructions; push %u registers from r%u (constants %u bytes, %u blocks), %u inputs, %u varyings, %u samplers, kill %u, dual %u, depth %u, omask %u\n",
		       path, binary->code_bytes / 16U, binary->push_regs, binary->dispatch_grf_start, binary->push_constant_bytes,
		       binary->block_count, binary->input_count, binary->varying_count, binary->sampler_count, binary->uses_kill,
		       binary->dual_source, binary->writes_depth, binary->writes_sample_mask);
		drv_xe_shader_binary_free(binary);
		drv_gpu_shader_ir_free(ir);
		free(code);
		return 0;
	}
	printf("%s: %u instructions; push %u registers (constants %u bytes, %u blocks), per-thread %u, %u threads of %u, grf %u, shared %u, barrier %u\n",
	       path, binary->code_bytes / 16U, binary->push_regs, binary->push_constant_bytes, binary->block_count,
	       binary->per_thread_regs, binary->group_threads, binary->simd, binary->grf_used, binary->shared_bytes,
	       binary->uses_barrier);
	drv_xe_shader_binary_free(binary);
	drv_gpu_shader_ir_free(ir);
	free(code);
	return 0;
}

/* Reads a SPIR-V module whole; NULL when it cannot be read. */
static uint32_t *
test_read(
	const char *path,
	size_t *words)
{
	uint32_t *code;
	FILE *file;
	long size;
	size_t got;

	/* Opens the module and measures it. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);

	/* Reads it whole. */
	code = malloc((size_t)size + 4U);
	if (code == NULL) {
		fclose(file);
		return NULL;
	}
	got = fread(code, 1U, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size) {
		free(code);
		return NULL;
	}

	/* Succeeded: the module's words. */
	*words = (size_t)size / 4U;
	return code;
}

/* Returns one bit of a 128-bit instruction. */
static uint32_t
test_bit(
	const uint32_t *inst,
	unsigned bit)
{
	return (inst[bit / 32U] >> (bit % 32U)) & 1U;
}

/*
 * Checks a compute kernel's shape: whole instructions, one end of the thread
 * at the end, sent to the gateway outside the mask, and a workgroup the
 * binary describes.  Returns 0, or 1 after printing the failure.
 */
static int
test_check_kernel(
	const char *path,
	const struct xe_shader_binary *binary)
{
	const uint32_t *inst;
	uint32_t count;
	uint32_t index;
	uint32_t invocations;

	/* Whole instructions, at least the end. */
	if (binary->code_bytes == 0U || binary->code_bytes % 16U != 0U) {
		printf("%s: FAIL %u bytes of code\n", path, binary->code_bytes);
		return 1;
	}
	count = binary->code_bytes / 16U;

	/* Only the last instruction ends the thread. */
	for (index = 0U; index + 1U < count; index++) {
		inst = binary->code + 4U * index;
		if (((inst[0] & 0x7fU) == TEST_OP_SEND || (inst[0] & 0x7fU) == TEST_OP_SENDC) && test_bit(inst, TEST_EOT_BIT) != 0U) {
			printf("%s: FAIL instruction %u ends the thread early\n", path, index);
			return 1;
		}
	}

	/* A vertex thread ends with a URB write, a fragment thread with a render-target write. */
	inst = binary->code + 4U * (count - 1U);
	if (binary->stage != DRV_GPU_STAGE_COMPUTE) {
		if (((inst[0] & 0x7fU) != TEST_OP_SEND && (inst[0] & 0x7fU) != TEST_OP_SENDC) || test_bit(inst, TEST_EOT_BIT) == 0U ||
		    ((inst[2] >> 28) & 0xfU) != (binary->stage == DRV_GPU_STAGE_VERTEX ? TEST_SFID_URB : TEST_SFID_RENDER_CACHE) ||
		    binary->simd != 16U || binary->dispatch_grf_start == 0U) {
			printf("%s: FAIL the kernel does not end with its output message\n", path);
			return 1;
		}
		printf("%s: ends with its output message\n", path);
		return 0;
	}

	/* The last one is the end, to the gateway, outside the mask. */
	if ((inst[0] & 0x7fU) != TEST_OP_SEND ||
	    test_bit(inst, TEST_EOT_BIT) == 0U ||
	    test_bit(inst, TEST_NO_MASK_BIT) == 0U ||
	    ((inst[2] >> 28) & 0xfU) != TEST_SFID_GATEWAY) {
		printf("%s: FAIL the kernel does not end at the gateway\n", path);
		return 1;
	}

	/* The workgroup: sixteen channels to a thread, the group's threads covering its invocations. */
	invocations = binary->local_size[0] * binary->local_size[1] * binary->local_size[2];
	if (binary->simd != 16U ||
	    binary->group_threads != (invocations + 15U) / 16U ||
	    binary->cross_thread_regs != binary->push_regs ||
	    (binary->per_thread_regs != 0U && binary->per_thread_regs != XE_SHADER_PER_THREAD_REGS)) {
		printf("%s: FAIL the workgroup is described wrong\n", path);
		return 1;
	}

	/* Succeeded. */
	printf("%s: ends at the gateway; workgroup %ux%ux%u described\n", path,
	       binary->local_size[0], binary->local_size[1], binary->local_size[2]);
	return 0;
}

/*
 * Runs the division's steps (xe_compile_divide_unsigned()) in C over edge
 * operands and pseudo-random ones, the float reciprocal rounded as IEEE
 * single precision; every quotient and remainder must be exact.  Returns 0,
 * or 1 after printing the first wrong one.
 */
static int
test_divide(
	void)
{
	static const uint32_t edges[] = {
		1U, 2U, 3U, 5U, 7U, 10U, 255U, 256U, 257U, 65535U, 65536U, 65537U, 0x7FFFFFFFU, 0x80000000U,
		0x80000001U, 0xFFFFFFFEU, 0xFFFFFFFFU, 12345U, 1000000007U, 0xDEADBEEFU,
	};
	uint64_t state;
	uint32_t dividend;
	uint32_t divisor;
	uint32_t got;
	unsigned count;
	unsigned left;
	unsigned right;
	unsigned trial;

	/* Every pair of edge operands. */
	count = 0U;
	for (left = 0U; left < sizeof(edges) / sizeof(edges[0]); left++) {
		for (right = 0U; right < sizeof(edges) / sizeof(edges[0]); right++) {
			dividend = edges[left];
			divisor = edges[right];
			got = test_divide_one(dividend, divisor, 0);
			if (got != dividend / divisor) {
				printf("divide: FAIL %u / %u gave %u\n", dividend, divisor, got);
				return 1;
			}
			got = test_divide_one(dividend, divisor, 1);
			if (got != dividend % divisor) {
				printf("divide: FAIL %u %% %u gave %u\n", dividend, divisor, got);
				return 1;
			}
			count++;
		}
	}

	/* Pseudo-random pairs, small and large divisors alike. */
	state = 0x9E3779B97F4A7C15ULL;
	for (trial = 0U; trial < 4000000U; trial++) {
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		dividend = (uint32_t)(state >> 32);
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		divisor = (uint32_t)(state >> 32) >> ((uint32_t)state & 31U);
		if (divisor == 0U)
			divisor = 1U;
		got = test_divide_one(dividend, divisor, trial & 1U);
		if (got != ((trial & 1U) != 0U ? dividend % divisor : dividend / divisor)) {
			printf("divide: FAIL %u, %u (%s) gave %u\n", dividend, divisor, (trial & 1U) != 0U ? "remainder" : "quotient", got);
			return 1;
		}
		count++;
	}

	/* Succeeded. */
	printf("divide: %u pairs exact\n", count);
	return 0;
}

/* Divides as the emitted steps do: the scaled float reciprocal, one refinement, two corrections. */
static uint32_t
test_divide_one(
	uint32_t dividend,
	uint32_t divisor,
	int remainder)
{
	float scaled;
	uint32_t reciprocal;
	uint32_t product;
	uint32_t quotient;
	uint32_t rest;
	unsigned step;

	/* The first estimate. */
	scaled = 1.0f / (float)divisor;
	scaled = scaled * 4294966784.0f;
	reciprocal = (uint32_t)scaled;

	/* The refinement. */
	product = reciprocal * (0U - divisor);
	reciprocal += test_multiply_high(reciprocal, product);

	/* The estimate of the quotient and the rest. */
	quotient = test_multiply_high(dividend, reciprocal);
	rest = dividend - quotient * divisor;

	/* The two corrections. */
	for (step = 0U; step < 2U; step++) {
		if (rest >= divisor) {
			quotient++;
			rest -= divisor;
		}
	}

	/* The result asked for. */
	if (remainder)
		return rest;
	return quotient;
}

/* The high word of an unsigned product from the halves' products, as xe_compile_multiply_high() emits it. */
static uint32_t
test_multiply_high(
	uint32_t left,
	uint32_t right)
{
	uint32_t low;
	uint32_t cross1;
	uint32_t cross2;
	uint32_t high;

	/* The four products of the halves. */
	low = (left & 0xFFFFU) * (right & 0xFFFFU);
	cross1 = (left >> 16) * (right & 0xFFFFU);
	cross2 = (left & 0xFFFFU) * (right >> 16);
	high = (left >> 16) * (right >> 16);

	/* The middle column and the carries. */
	low = (low >> 16) + (cross1 & 0xFFFFU) + (cross2 & 0xFFFFU);
	high += (cross1 >> 16) + (cross2 >> 16) + (low >> 16);
	return high;
}

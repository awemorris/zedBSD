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
 * Build and run from the top of the tree (with no argument it runs the
 * division's check, the one that needs no module):
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I . -DHAL_ARCH_AMD64 \
 *      src/drivers/gpu/xe/tests/host-xe-compile-test.c -lm -o <out> && <out>
 *
 *   host-xe-compile-test [-gen125] [-vertex|-fragment] FILE.spv OUT.bin
 *                                             compiles, checks and writes the kernel
 *   host-xe-compile-test [-gen125] -refuse [-vertex|-fragment] FILE.spv
 *                                             expects the module to be refused (for Gen12.5, with ENOTSUP)
 *   host-xe-compile-test -divide              runs the division's steps in C over many operands
 *   host-xe-compile-test -xe2-for [-vertex|-fragment] FILE.spv
 *                                             compiles the module with drv_xe_shader_compile() and with
 *                                             drv_xe_shader_compile_for() for Xe2, and expects the same
 *                                             result (or the same refusal) and the same binary
 *   host-xe-compile-test -contract COMPUTE.spv VERTEX.spv FRAGMENT.spv GEOMETRY.spv [OPEN_STAGE...]
 *                                             checks the promises of drv_xe_shader_target() and
 *                                             drv_xe_shader_compile_for(); OPEN_STAGE names (compute, vertex,
 *                                             fragment, geometry) the stages Gen12.5 lowers
 *   host-xe-compile-test [-gen125] -chain OUT VS.spv GS.spv|- FS.spv [VERTICES_IN TOPOLOGY VERTEX_HWORDS CONTROL_HWORDS ENTRY_SIZE
 *                                                           INVOCATIONS VARYINGS STORES LOADED_DWORDS HANDLES
 *                                                           CONTROL_STORES CUT_ADDS PRIMITIVE_ID LAYER]
 *                                             compiles a pipeline's stages one against the one before, checks the
 *                                             geometry binary and its URB messages against the numbers given, writes OUT.vs.bin,
 *                                             OUT.gs.bin and OUT.fs.bin
 *   host-xe-compile-test [-gen125] -chain-refuse VS.spv GS.spv
 *                                             expects the geometry shader to be refused (ENOTSUP) against the vertex shader
 *   host-xe-compile-test [-gen125] -chain-fragment-refuse OUT VS.spv FS.spv
 *                                             expects the vertex shader to compile and the fragment shader to be
 *                                             refused (ENOTSUP) against it; writes OUT.vs.bin
 *
 * The checks of a kernel, each printed as a line the script reads:
 *   - every instruction is whole (sixteen bytes) and the last one is the
 *     end of the thread: a compute thread's sent to the message gateway
 *     outside the mask, a vertex thread's to the URB, a geometry thread's
 *     store of the vertex count to the URB, a fragment thread's
 *     render-target write to the render cache (the same shared functions
 *     on both targets);
 *   - no SEND but the last ends the thread;
 *   - a binary carries its target's register size and channel count; a
 *     compute binary describes the workgroup: the threads of a group at
 *     the target's channels to a thread, the push data and the thread's
 *     own data; a vertex or fragment binary its push data's register;
 *   - a Gen12.5 vertex binary: its end of the thread is a SIMD8 write to
 *     the URB sent from registers the end of a thread may send from, its
 *     push data starts at r2 and takes whole registers of 32 bytes, and
 *     the rest of its description is that of the same module compiled for
 *     Xe2;
 *   - a Gen12.5 fragment binary: the rest of its description is that of the
 *     same module compiled for Xe2, its push data starts after the payload
 *     of four registers and what the kernel reads, and each of its
 *     render-target writes is the SIMD8 form of the one Xe2 makes (control,
 *     entry, payload length, last-target bit, and an extended descriptor of
 *     the render target index at bit 12 and nothing else).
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

void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

#include "../../compiler/spirv.c"
#include "../../compiler/skip.c"
#include "../compiler/eu.c"
#include "../compiler/compile.c"

/* The SEND opcode, its end-of-thread bit, and the message gateway. */
#define TEST_OP_SEND		0x31U
#define TEST_OP_SENDC		0x32U
#define TEST_EOT_BIT		34U
#define TEST_NO_MASK_BIT	31U
#define TEST_SFID_GATEWAY	3U
#define TEST_SFID_RENDER_CACHE	5U
#define TEST_SFID_SAMPLER	2U
#define TEST_SFID_URB		6U

/* The LSC operation of a store, in the descriptor's low six bits, and where those bits are in a SEND. */
#define TEST_OP_ADD		64U
#define TEST_OP_AND		101U
#define TEST_OP_CMP		112U
#define TEST_HANDLE_MASK	0xFFFFFFU
#define TEST_HANDLE_MASK_GEN125	0xFFFFU
#define TEST_VERTEX_COUNT_BYTES	0x20U
#define TEST_ADDRESS_BYTES	16U
#define TEST_LSC_OP_STORE	4U
#define TEST_LSC_OP_MASK	0x3FU

/* The URB's SIMD8 write message: its type in the descriptor's low four bits, and the first register an end of the thread may send from. */
#define TEST_URB_SIMD8_WRITE	7U
#define TEST_URB_SIMD8_READ	8U
#define TEST_URB_TYPE_MASK	0xFU
#define TEST_EOT_GRF		112U
#define TEST_VERTEX_PUSH_GRF	2U

/*
 * The sampler's sample count query (sampleinfo): the message type in the descriptor's bits 16:12, the header-present bit
 * (19), and the message length (28:25), one register that is the header and nothing else.
 */
#define TEST_SAMPLER_TYPE_SHIFT	12U
#define TEST_SAMPLER_TYPE_MASK	0x1FU
#define TEST_SAMPLER_SAMPLEINFO	11U
#define TEST_DESC_HEADER	(1U << 19)
#define TEST_DESC_MLEN_SHIFT	25U
#define TEST_DESC_MLEN_MASK	0xFU

static uint32_t *test_read(const char *path, size_t *words);
static uint32_t test_bit(const uint32_t *inst, unsigned bit);
static int test_check_kernel(const struct xe_eu_target *target, const char *path, const struct xe_shader_binary *binary);
static int test_check_sampleinfo(const char *path, const struct xe_shader_binary *binary);
static uint32_t test_send_descriptor(const uint32_t *inst);
static int test_same_binary(const char *path, const struct xe_shader_binary *left, const struct xe_shader_binary *right);
static int test_xe2_for(int argc, char **argv);
static int test_contract(int argc, char **argv);
static int test_contract_target(void);
static int test_stage_open(const char *name, int argc, char **argv);

static uint32_t test_field(const uint32_t *inst, unsigned high, unsigned low);
static int test_load(const char *path, enum drv_gpu_shader_stage stage, struct drv_gpu_shader_ir **ir, uint32_t **code);
static int test_write(const char *path, const struct xe_shader_binary *binary);
static int test_chain(const struct xe_eu_target *target, int argc, char **argv);
static int test_chain_refuse(const struct xe_eu_target *target, int argc, char **argv);
static int test_chain_fragment_refuse(const struct xe_eu_target *target, int argc, char **argv);
static int test_check_push_regs(const struct xe_eu_target *target, const char *path, const struct xe_shader_binary *binary);
static int test_check_vertex(const char *path, const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *binary);
static int test_check_fragment(const char *path, const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *binary);
static uint32_t test_send_descriptor(const uint32_t *inst);
static uint32_t test_send_extended(const uint32_t *inst);
static int test_render_write(const uint32_t *inst);
static int test_check_messages(const struct xe_eu_target *target, const struct xe_shader_binary *gs, const struct drv_gpu_shader_ir *ir, const char *path, const uint32_t *want);
static int test_check_messages_simd8(const struct xe_shader_binary *gs, const struct drv_gpu_shader_ir *ir, const char *path, const uint32_t *want);
static int test_check_control(const struct xe_eu_target *target, const struct xe_shader_binary *gs, const struct drv_gpu_shader_ir *ir, const char *path, const uint32_t *want);
static int test_check_geometry(const struct xe_eu_target *target, const struct xe_shader_binary *gs, const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *vs, int argc, char **argv);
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
	const struct xe_eu_target *target;
	const char *path;
	uint32_t *code;
	size_t words;
	enum drv_gpu_shader_stage stage;
	int refuse;
	int error;
	int arg;
	FILE *file;

	/* Without an argument only the check that needs no module runs. */
	if (argc == 1) {
		error = test_divide();
		printf("SKIP the compile checks: no module given\n");
		return error;
	}

	/* The division's arithmetic needs no module. */
	if (argc == 2 && strcmp(argv[1], "-divide") == 0)
		return test_divide();

	/* The promises of the target and compile-for entry points, and Xe2's sameness with the older entry points. */
	if (argc >= 2 && strcmp(argv[1], "-contract") == 0)
		return test_contract(argc, argv);
	if (argc >= 2 && strcmp(argv[1], "-xe2-for") == 0)
		return test_xe2_for(argc, argv);

	/* The target the module is compiled for: Xe2 unless -gen125 comes first. */
	target = &xe_eu_target_xe2;
	if (argc >= 2 && strcmp(argv[1], "-gen125") == 0) {
		target = &xe_eu_target_gen125;
		argv[1] = argv[0];
		argv++;
		argc--;
	}

	/* A pipeline's stages compiled one against the one before. */
	if (argc >= 2 && strcmp(argv[1], "-chain") == 0)
		return test_chain(target, argc, argv);
	if (argc >= 2 && strcmp(argv[1], "-chain-refuse") == 0)
		return test_chain_refuse(target, argc, argv);
	if (argc >= 2 && strcmp(argv[1], "-chain-fragment-refuse") == 0)
		return test_chain_fragment_refuse(target, argc, argv);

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
		fprintf(stderr, "usage: host-xe-compile-test [-gen125] [-vertex|-fragment] FILE.spv OUT.bin | [-gen125] -refuse [-vertex|-fragment] FILE.spv | -divide\n");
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

	/* A Gen12.5 module that must be refused is refused by the compiler, with ENOTSUP, not by the parser. */
	if (refuse != 0 && target == &xe_eu_target_gen125) {
		if (error != 0) {
			printf("%s: FAIL refused by the parser: %d (%s)\n", path, error, diagnostic.reason != NULL ? diagnostic.reason : "?");
			return 1;
		}
		error = drv_xe_shader_compile_for(target, ir, NULL, &binary);
		if (error != ENOTSUP) {
			printf("%s: FAIL for %s: gave %d, but must be refused with ENOTSUP\n", path, target->name, error);
			return 1;
		}
		printf("%s: refused as expected by the compiler for %s: %d\n", path, target->name, error);
		return 0;
	}

	/* A module that must be refused passes when the parser or the compiler refuses it. */
	if (refuse != 0) {
		if (error != 0) {
			printf("%s: refused as expected by the parser: %d (%s)\n", path, error, diagnostic.reason != NULL ? diagnostic.reason : "?");
			return 0;
		}
		error = drv_xe_shader_compile_for(target, ir, NULL, &binary);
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
	error = drv_xe_shader_compile_for(target, ir, NULL, &binary);
	if (error != 0) {
		printf("%s: FAIL refused by the compiler: %d\n", path, error);
		return 1;
	}

	/* The kernel's shape. */
	if (test_check_kernel(target, path, binary) != 0)
		return 1;
	if (target == &xe_eu_target_gen125 && stage == DRV_GPU_STAGE_VERTEX && test_check_vertex(path, ir, binary) != 0)
		return 1;
	if (target == &xe_eu_target_gen125 && stage == DRV_GPU_STAGE_FRAGMENT && test_check_fragment(path, ir, binary) != 0)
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
 * Checks a kernel's shape: whole instructions, one end of the thread at the
 * end (to the gateway outside the mask for a compute kernel), a binary that
 * carries the target's register size and channels, and a workgroup the
 * binary describes.  Returns 0, or 1 after printing the failure.
 */
static int
test_check_kernel(
	const struct xe_eu_target *target,
	const char *path,
	const struct xe_shader_binary *binary)
{
	const uint32_t *inst;
	uint32_t count;
	uint32_t index;
	uint32_t invocations;

	/* The binary carries the register size and the channels of the target it was compiled for. */
	if (binary->grf_bytes != target->grf_bytes || binary->simd != target->simd) {
		printf("%s: FAIL the binary has %u-byte registers and %u channels, but %s has %u and %u\n", path,
		       binary->grf_bytes, binary->simd, target->name, target->grf_bytes, target->simd);
		return 1;
	}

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

	/* A sample count query is a message of a header alone. */
	if (test_check_sampleinfo(path, binary) != 0)
		return 1;

	/* A vertex or geometry thread ends with a URB write, a fragment thread with a render-target write. */
	inst = binary->code + 4U * (count - 1U);
	if (binary->stage != DRV_GPU_STAGE_COMPUTE) {
		if (((inst[0] & 0x7fU) != TEST_OP_SEND && (inst[0] & 0x7fU) != TEST_OP_SENDC) || test_bit(inst, TEST_EOT_BIT) == 0U ||
		    ((inst[2] >> 28) & 0xfU) != ((binary->stage == DRV_GPU_STAGE_VERTEX || binary->stage == DRV_GPU_STAGE_GEOMETRY) ?
						  TEST_SFID_URB : TEST_SFID_RENDER_CACHE) ||
		    binary->dispatch_grf_start == 0U) {
			printf("%s: FAIL the kernel does not end with its output message\n", path);
			return 1;
		}

		/*
		 * A geometry thread's last message is the store of its vertex count; where the URB is
		 * written through LSC messages that is an LSC store.
		 */
		if (binary->stage == DRV_GPU_STAGE_GEOMETRY && target->urb_through_lsc != 0U &&
		    (test_field(inst, XE2_EU_SEND_DESC_10_0_HI, XE2_EU_SEND_DESC_10_0_LO) & TEST_LSC_OP_MASK) != TEST_LSC_OP_STORE) {
			printf("%s: FAIL the last message of the geometry kernel is not a URB store\n", path);
			return 1;
		}

		/*
		 * Where the URB is written with its own SIMD8 write, the vertex thread's end is that message: its
		 * type is the descriptor's low four bits, and its handles (the first run) and data (the second)
		 * start where the end of a thread may send from.
		 */
		if (binary->stage == DRV_GPU_STAGE_VERTEX && target->urb_through_lsc == 0U) {
			if ((test_field(inst, XE2_EU_SEND_DESC_10_0_HI, XE2_EU_SEND_DESC_10_0_LO) & TEST_URB_TYPE_MASK) != TEST_URB_SIMD8_WRITE) {
				printf("%s: FAIL the last message of the vertex kernel is not a SIMD8 write to the URB\n", path);
				return 1;
			}
			if (test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO) < TEST_EOT_GRF ||
			    test_field(inst, XE2_EU_SRC1_REG_NR_HI, XE2_EU_SRC1_REG_NR_LO) < TEST_EOT_GRF) {
				printf("%s: FAIL the last message of the vertex kernel sends from below r%u\n", path, TEST_EOT_GRF);
				return 1;
			}
			if (binary->dispatch_grf_start != TEST_VERTEX_PUSH_GRF) {
				printf("%s: FAIL the vertex kernel's push data starts at r%u, not r%u\n", path, binary->dispatch_grf_start,
				       TEST_VERTEX_PUSH_GRF);
				return 1;
			}
			if (test_check_push_regs(target, path, binary) != 0)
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

	/* The workgroup: the target's channels to a thread, the group's threads covering its invocations. */
	invocations = binary->local_size[0] * binary->local_size[1] * binary->local_size[2];
	if (binary->group_threads != (invocations + target->simd - 1U) / target->simd ||
	    binary->cross_thread_regs != binary->push_regs ||
	    (binary->per_thread_regs != 0U && binary->per_thread_regs != XE_SHADER_PER_THREAD_REGS)) {
		printf("%s: FAIL the workgroup is described wrong\n", path);
		return 1;
	}

	/* The push data takes whole registers of the target. */
	if (test_check_push_regs(target, path, binary) != 0)
		return 1;

	/* Succeeded. */
	printf("%s: ends at the gateway; workgroup %ux%ux%u described\n", path,
	       binary->local_size[0], binary->local_size[1], binary->local_size[2]);
	return 0;
}

/*
 * Checks every sample count query (sampleinfo, sampler message type 11) of a
 * kernel: it has a header (descriptor bit 19) and the header is the whole
 * message (length 1), as Mesa's lower_sampler_logical_send sends it (a Xe2
 * descriptor of 0x024ab001 for the first sampler).  Returns 0, or 1 after
 * printing the failure.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp (shader_opcode_needs_header,
 * lower_sampler_logical_send).
 */
static int
test_check_sampleinfo(
	const char *path,
	const struct xe_shader_binary *binary)
{
	const uint32_t *inst;
	uint32_t count;
	uint32_t index;
	uint32_t descriptor;

	/* Each SEND to the sampler whose message type is sampleinfo. */
	count = binary->code_bytes / 16U;
	for (index = 0U; index < count; index++) {
		inst = binary->code + 4U * index;
		if ((inst[0] & 0x7fU) != TEST_OP_SEND && (inst[0] & 0x7fU) != TEST_OP_SENDC)
			continue;
		if (((inst[2] >> 28) & 0xfU) != TEST_SFID_SAMPLER)
			continue;
		descriptor = test_send_descriptor(inst);
		if (((descriptor >> TEST_SAMPLER_TYPE_SHIFT) & TEST_SAMPLER_TYPE_MASK) != TEST_SAMPLER_SAMPLEINFO)
			continue;

		/* A header, and nothing after it. */
		if ((descriptor & TEST_DESC_HEADER) == 0U ||
		    ((descriptor >> TEST_DESC_MLEN_SHIFT) & TEST_DESC_MLEN_MASK) != 1U) {
			printf("%s: FAIL instruction %u, a sampleinfo, has descriptor 0x%08x: it needs the header bit and a message length of 1\n",
			       path, index, descriptor);
			return 1;
		}
		printf("%s: instruction %u, a sampleinfo, has its header (descriptor 0x%08x)\n", path, index, descriptor);
	}
	return 0;
}

/*
 * Checks that the binary's push registers are the whole registers of the
 * target that hold its push data: the push constants, then each block at
 * its offset, a block read from memory by its 16-byte address and range.
 * Returns 0, or 1 after printing the failure.
 */
static int
test_check_push_regs(
	const struct xe_eu_target *target,
	const char *path,
	const struct xe_shader_binary *binary)
{
	uint32_t index;
	uint32_t bytes;
	uint32_t end;

	/* The end of the push data: the constants, then the farthest block. */
	end = binary->push_constant_bytes;
	for (index = 0U; index < binary->block_count; index++) {
		bytes = binary->blocks[index].bytes;
		if (binary->blocks[index].address != 0U)
			bytes = TEST_ADDRESS_BYTES;
		if (binary->blocks[index].push_offset + bytes > end)
			end = binary->blocks[index].push_offset + bytes;
	}

	/* Whole registers of the target. */
	if (binary->push_regs != (end + target->grf_bytes - 1U) / target->grf_bytes) {
		printf("%s: FAIL %u push registers of %u bytes for %u bytes of push data\n", path,
		       binary->push_regs, target->grf_bytes, end);
		return 1;
	}
	return 0;
}

/*
 * Checks a Gen12.5 vertex binary's description against the same module
 * compiled for Xe2: what the draw programs around the kernel -- the
 * inputs, the varyings, the push data's constants and blocks, the point
 * size, the samplers -- does not depend on the target.  Returns 0, or 1
 * after printing the first difference.
 */
static int
test_check_vertex(
	const char *path,
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *binary)
{
	struct xe_shader_binary *xe2;
	int error;

	/* The Xe2 binary of the same module. */
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, NULL, &xe2);
	if (error != 0) {
		printf("%s: FAIL Gen12.5 compiled a vertex module that Xe2 refuses with %d\n", path, error);
		return 1;
	}

	/* The counts, the locations and the push data. */
	if (binary->input_count != xe2->input_count || binary->varying_count != xe2->varying_count ||
	    binary->push_constant_bytes != xe2->push_constant_bytes || binary->block_count != xe2->block_count ||
	    binary->input_flat_mask != xe2->input_flat_mask || binary->writes_point_size != xe2->writes_point_size ||
	    binary->sampler_count != xe2->sampler_count) {
		printf("%s: FAIL the vertex description differs from Xe2's: inputs %u/%u, varyings %u/%u, push bytes %u/%u, blocks %u/%u, flat %x/%x, point size %u/%u, samplers %u/%u\n",
		       path, binary->input_count, xe2->input_count, binary->varying_count, xe2->varying_count,
		       binary->push_constant_bytes, xe2->push_constant_bytes, binary->block_count, xe2->block_count,
		       binary->input_flat_mask, xe2->input_flat_mask, binary->writes_point_size, xe2->writes_point_size,
		       binary->sampler_count, xe2->sampler_count);
		return 1;
	}
	if (memcmp(binary->input_locations, xe2->input_locations, sizeof(binary->input_locations)) != 0 ||
	    memcmp(binary->varying_locations, xe2->varying_locations, sizeof(binary->varying_locations)) != 0) {
		printf("%s: FAIL the vertex inputs or varyings are in other places than Xe2's\n", path);
		return 1;
	}
	drv_xe_shader_binary_free(xe2);
	return 0;
}

/*
 * Reassembles a SEND's 32-bit descriptor from the fields it is scattered in.
 */
static uint32_t
test_send_descriptor(
	const uint32_t *inst)
{
	uint32_t descriptor;

	/* The five fields, from the lowest bits up. */
	descriptor = test_field(inst, XE2_EU_SEND_DESC_10_0_HI, XE2_EU_SEND_DESC_10_0_LO);
	descriptor |= test_field(inst, XE2_EU_SEND_DESC_19_11_HI, XE2_EU_SEND_DESC_19_11_LO) << 11;
	descriptor |= test_field(inst, XE2_EU_SEND_DESC_24_20_HI, XE2_EU_SEND_DESC_24_20_LO) << 20;
	descriptor |= test_field(inst, XE2_EU_SEND_DESC_29_25_HI, XE2_EU_SEND_DESC_29_25_LO) << 25;
	descriptor |= test_field(inst, XE2_EU_SEND_DESC_31_30_HI, XE2_EU_SEND_DESC_31_30_LO) << 30;
	return descriptor;
}

/*
 * Reassembles a SEND's 32-bit extended descriptor (its bits 5:0 have no
 * place in the instruction and read as zero).
 */
static uint32_t
test_send_extended(
	const uint32_t *inst)
{
	uint32_t extended;

	/* The five fields, from the lowest bits up. */
	extended = test_field(inst, XE2_EU_SEND_EX_DESC_10_6_HI, XE2_EU_SEND_EX_DESC_10_6_LO) << 6;
	extended |= test_field(inst, XE2_EU_SEND_EX_DESC_23_11_HI, XE2_EU_SEND_EX_DESC_23_11_LO) << 11;
	extended |= test_field(inst, XE2_EU_SEND_EX_DESC_25_24_HI, XE2_EU_SEND_EX_DESC_25_24_LO) << 24;
	extended |= test_field(inst, XE2_EU_SEND_EX_DESC_27_26_HI, XE2_EU_SEND_EX_DESC_27_26_LO) << 26;
	extended |= test_field(inst, XE2_EU_SEND_EX_DESC_31_28_HI, XE2_EU_SEND_EX_DESC_31_28_LO) << 28;
	return extended;
}

/* Reports whether an instruction is a message to the render cache. */
static int
test_render_write(
	const uint32_t *inst)
{
	/* A SEND or a SENDC. */
	if ((inst[0] & 0x7fU) != TEST_OP_SEND && (inst[0] & 0x7fU) != TEST_OP_SENDC)
		return 0;

	/* To the render cache's shared function. */
	if (((inst[2] >> 28) & 0xfU) != TEST_SFID_RENDER_CACHE)
		return 0;
	return 1;
}

/*
 * Checks a Gen12.5 fragment binary against the same module compiled for Xe2.
 *
 * The description a draw programs around the kernel (inputs, varyings, push
 * data, samplers, discard, dual source, depth, oMask, and what the payload
 * carries) does not depend on the target; the first register after the
 * payload does, and is worked out here from the payload's layout: r0 the
 * header, r1 the dispatched pixels, the facing and the subspan coordinates,
 * r2 and r3 the perspective barycentrics, then a register each for the
 * source depth, the source w and the coverage mask the kernel reads, and two
 * for the linear barycentrics.  Every render-target write of the kernel is
 * the one Xe2 makes of the same module in its own form: the same entry
 * (descriptor bits 7:0), the SIMD8 single-source control 4 or dual-source
 * control 2 (bits 11:8), the last-target bit on the last write only, a
 * payload of four registers plus the oMask and the depth when the shader
 * stores them (and four for the first colour of a dual-source write, the
 * second colour in the second source), and an extended descriptor that is
 * the render target index from bit 12 and, for a dual-source write, the
 * second source's length at bit 6, and nothing else.  Returns 0, or 1 after
 * printing the first difference.
 */
static int
test_check_fragment(
	const char *path,
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *binary)
{
	struct xe_shader_binary *xe2;
	const uint32_t *gen_inst;
	const uint32_t *xe2_inst;
	uint32_t gen_desc;
	uint32_t xe2_desc;
	uint32_t gen_ex;
	uint32_t xe2_ex;
	uint32_t payload;
	uint32_t want_control;
	uint32_t want_mlen;
	uint32_t want_second;
	uint32_t gen_count;
	uint32_t xe2_count;
	uint32_t gen_index;
	uint32_t xe2_index;
	uint32_t writes;
	int error;

	/* The Xe2 binary of the same module. */
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, NULL, &xe2);
	if (error != 0) {
		printf("%s: FAIL Gen12.5 compiled a fragment module that Xe2 refuses with %d\n", path, error);
		return 1;
	}

	/* The counts, the locations and the push data. */
	if (binary->input_count != xe2->input_count || binary->varying_count != xe2->varying_count ||
	    binary->push_constant_bytes != xe2->push_constant_bytes || binary->block_count != xe2->block_count ||
	    binary->input_flat_mask != xe2->input_flat_mask || binary->sampler_count != xe2->sampler_count) {
		printf("%s: FAIL the fragment description differs from Xe2's: inputs %u/%u, varyings %u/%u, push bytes %u/%u, blocks %u/%u, flat %x/%x, samplers %u/%u\n",
		       path, binary->input_count, xe2->input_count, binary->varying_count, xe2->varying_count,
		       binary->push_constant_bytes, xe2->push_constant_bytes, binary->block_count, xe2->block_count,
		       binary->input_flat_mask, xe2->input_flat_mask, binary->sampler_count, xe2->sampler_count);
		return 1;
	}
	if (memcmp(binary->input_locations, xe2->input_locations, sizeof(binary->input_locations)) != 0 ||
	    memcmp(binary->varying_locations, xe2->varying_locations, sizeof(binary->varying_locations)) != 0) {
		printf("%s: FAIL the fragment inputs or varyings are in other places than Xe2's\n", path);
		return 1;
	}

	/* What the draw declares around the kernel. */
	if (binary->uses_kill != xe2->uses_kill || binary->dual_source != xe2->dual_source ||
	    binary->writes_depth != xe2->writes_depth || binary->writes_sample_mask != xe2->writes_sample_mask ||
	    binary->uses_linear_barycentrics != xe2->uses_linear_barycentrics ||
	    binary->uses_source_depth != xe2->uses_source_depth || binary->uses_source_w != xe2->uses_source_w ||
	    binary->uses_coverage_mask != xe2->uses_coverage_mask || binary->writes_memory != xe2->writes_memory ||
	    binary->early_fragment_tests != xe2->early_fragment_tests) {
		printf("%s: FAIL the fragment flags differ from Xe2's: kill %u/%u, dual %u/%u, depth %u/%u, omask %u/%u, linear %u/%u, source depth %u/%u, source w %u/%u, coverage %u/%u\n",
		       path, binary->uses_kill, xe2->uses_kill, binary->dual_source, xe2->dual_source, binary->writes_depth,
		       xe2->writes_depth, binary->writes_sample_mask, xe2->writes_sample_mask, binary->uses_linear_barycentrics,
		       xe2->uses_linear_barycentrics, binary->uses_source_depth, xe2->uses_source_depth, binary->uses_source_w,
		       xe2->uses_source_w, binary->uses_coverage_mask, xe2->uses_coverage_mask);
		return 1;
	}

	/* The first register after the payload: four, two more for the linear barycentrics, one each for what else is read. */
	payload = 4U + 2U * xe2->uses_linear_barycentrics + xe2->uses_source_depth + xe2->uses_source_w + xe2->uses_coverage_mask;
	if (binary->dispatch_grf_start != payload) {
		printf("%s: FAIL the payload takes %u registers, the kernel's push data starts at r%u\n", path, payload,
		       binary->dispatch_grf_start);
		return 1;
	}

	/* What every render-target write of the kernel must be, from the module's own description. */
	want_control = 4U;
	want_mlen = 4U + xe2->writes_sample_mask + xe2->writes_depth;
	want_second = 0U;
	if (xe2->dual_source != 0U) {
		want_control = 2U;
		want_mlen = 4U;
		want_second = 4U;
	}

	/* Walks the writes of both kernels together. */
	gen_count = binary->code_bytes / 16U;
	xe2_count = xe2->code_bytes / 16U;
	xe2_index = 0U;
	writes = 0U;
	for (gen_index = 0U; gen_index < gen_count; gen_index++) {
		gen_inst = binary->code + 4U * gen_index;
		if (test_render_write(gen_inst) == 0)
			continue;

		/* The same write of the Xe2 kernel. */
		while (xe2_index < xe2_count && test_render_write(xe2->code + 4U * xe2_index) == 0)
			xe2_index++;
		if (xe2_index == xe2_count) {
			printf("%s: FAIL the Gen12.5 kernel has more render-target writes than Xe2's\n", path);
			return 1;
		}
		xe2_inst = xe2->code + 4U * xe2_index;
		xe2_index++;
		writes++;
		gen_desc = test_send_descriptor(gen_inst);
		xe2_desc = test_send_descriptor(xe2_inst);
		gen_ex = test_send_extended(gen_inst);
		xe2_ex = test_send_extended(xe2_inst);

		/* The control, the entry and the payload's length. */
		if (((gen_desc >> 8) & 0xfU) != want_control || (gen_desc & 0xffU) != (xe2_desc & 0xffU) ||
		    ((gen_desc >> XE_EU_DESC_MLEN_SHIFT) & 0xfU) != want_mlen) {
			printf("%s: FAIL write %u: descriptor %08x (control %u, entry %u, length %u), want control %u, entry %u, length %u\n",
			       path, writes, gen_desc, (gen_desc >> 8) & 0xfU, gen_desc & 0xffU, (gen_desc >> XE_EU_DESC_MLEN_SHIFT) & 0xfU,
			       want_control, xe2_desc & 0xffU, want_mlen);
			return 1;
		}

		/* The last render target is the last write, which ends the thread, and no other. */
		if (((gen_desc >> 12) & 1U) != (test_bit(gen_inst, TEST_EOT_BIT) != 0U ? 1U : 0U)) {
			printf("%s: FAIL write %u: the last-target bit is not the end of the thread's\n", path, writes);
			return 1;
		}

		/* The extended descriptor: the render target index from bit 12 and the second source's length, nothing more. */
		if (gen_ex != (((xe2_ex >> 21) & 0x7ffU) << 12 | (want_second << 6))) {
			printf("%s: FAIL write %u: extended descriptor %08x, want index %u at bit 12 and second source %u at bit 6\n", path, writes,
			       gen_ex, (xe2_ex >> 21) & 0x7ffU, want_second);
			return 1;
		}
	}

	/* The same number of writes as Xe2's. */
	while (xe2_index < xe2_count && test_render_write(xe2->code + 4U * xe2_index) == 0)
		xe2_index++;
	if (writes == 0U || xe2_index != xe2_count) {
		printf("%s: FAIL %u render-target writes, and Xe2's has more or none\n", path, writes);
		return 1;
	}
	drv_xe_shader_binary_free(xe2);
	return 0;
}

/* Returns the bits [high:low] of a 128-bit instruction (at most 32). */
static uint32_t
test_field(
	const uint32_t *inst,
	unsigned high,
	unsigned low)
{
	uint32_t value;
	unsigned position;

	/* Each bit comes from its place in the four words. */
	value = 0U;
	for (position = low; position <= high; position++)
		value |= ((inst[position / 32U] >> (position % 32U)) & 1U) << (position - low);
	return value;
}

/* Reads and parses a module of a stage with the backend's features; returns 0, or 1 after printing why not. */
static int
test_load(
	const char *path,
	enum drv_gpu_shader_stage stage,
	struct drv_gpu_shader_ir **ir,
	uint32_t **code)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	size_t words;
	int error;

	/* Reads the module. */
	*code = test_read(path, &words);
	if (*code == NULL) {
		fprintf(stderr, "%s: cannot be read\n", path);
		return 1;
	}

	/* Parses it. */
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(*code, words, stage, XE_SHADER_SPIRV_FEATURES, ir, &diagnostic);
	if (error != 0) {
		printf("%s: FAIL refused by the parser: %d (%s, opcode %u)\n", path, error,
		       diagnostic.reason != NULL ? diagnostic.reason : "?", diagnostic.opcode);
		return 1;
	}
	return 0;
}

/* Writes a kernel's words for the disassembler; returns 0, or 1. */
static int
test_write(
	const char *path,
	const struct xe_shader_binary *binary)
{
	FILE *file;

	file = fopen(path, "wb");
	if (file == NULL)
		return 1;
	fwrite(binary->code, 1U, binary->code_bytes, file);
	fclose(file);
	return 0;
}

/*
 * Compiles a pipeline's stages one against the one before: the vertex
 * shader, the geometry shader (when the argument is not "-") against it,
 * the fragment shader against the last of them.  The fragment kernel must be
 * the one a compile without a producer makes.  For Xe2 every stage must also
 * be what the older entry point, drv_xe_shader_compile_stage(), returns.
 * Returns 0, or 1 after printing the failure.
 */
static int
test_chain(
	const struct xe_eu_target *target,
	int argc,
	char **argv)
{
	struct drv_gpu_shader_ir *ir[3];
	struct xe_shader_binary *binary[3];
	struct xe_shader_binary *alone;
	struct xe_shader_binary hostile;
	struct xe_shader_binary *hostile_out;
	struct xe_shader_binary *older;
	const struct xe_shader_binary *producer;
	uint32_t *code[3];
	char path[512];
	int has_geometry;
	int error;

	/* OUT VS GS FS, and the geometry numbers when there is a geometry shader. */
	if (argc < 6) {
		fprintf(stderr, "usage: host-xe-compile-test -chain OUT VS.spv GS.spv|- FS.spv [numbers]\n");
		return 2;
	}
	has_geometry = strcmp(argv[4], "-") != 0;
	if (has_geometry && argc != 6 + 14) {
		fprintf(stderr, "a geometry shader needs the fourteen numbers\n");
		return 2;
	}

	/* The vertex shader. */
	if (test_load(argv[3], DRV_GPU_STAGE_VERTEX, &ir[0], &code[0]) != 0)
		return 1;
	error = drv_xe_shader_compile_for(target, ir[0], NULL, &binary[0]);
	if (error != 0) {
		printf("%s: FAIL the vertex shader is refused: %d\n", argv[3], error);
		return 1;
	}
	if (test_check_kernel(target, argv[3], binary[0]) != 0)
		return 1;
	if (target == &xe_eu_target_gen125 && test_check_vertex(argv[3], ir[0], binary[0]) != 0)
		return 1;
	if (target == &xe_eu_target_xe2) {
		error = drv_xe_shader_compile_stage(ir[0], NULL, &older);
		if (error != 0 || test_same_binary(argv[3], binary[0], older) != 0) {
			printf("%s: FAIL the vertex shader differs from the older entry point's (%d)\n", argv[3], error);
			return 1;
		}
		drv_xe_shader_binary_free(older);
	}
	snprintf(path, sizeof(path), "%s.vs.bin", argv[2]);
	if (test_write(path, binary[0]) != 0)
		return 1;
	producer = binary[0];

	/* The geometry shader against it. */
	if (has_geometry) {
		if (test_load(argv[4], DRV_GPU_STAGE_GEOMETRY, &ir[1], &code[1]) != 0)
			return 1;
		error = drv_xe_shader_compile_for(target, ir[1], binary[0], &binary[1]);
		if (error != 0) {
			printf("%s: FAIL the geometry shader is refused: %d\n", argv[4], error);
			return 1;
		}
		if (test_check_kernel(target, argv[4], binary[1]) != 0 || test_check_geometry(target, binary[1], ir[1], binary[0], argc, argv) != 0)
			return 1;
		if (target == &xe_eu_target_xe2) {
			error = drv_xe_shader_compile_stage(ir[1], binary[0], &older);
			if (error != 0 || test_same_binary(argv[4], binary[1], older) != 0) {
				printf("%s: FAIL the geometry shader differs from the older entry point's (%d)\n", argv[4], error);
				return 1;
			}
			drv_xe_shader_binary_free(older);
		}

		/* With no producer the shader still compiles: what it reads of the vertex shader's varyings reads 0. */
		error = drv_xe_shader_compile_for(target, ir[1], NULL, &alone);
		if (error != 0) {
			printf("%s: FAIL the geometry shader is refused without a producer: %d\n", argv[4], error);
			return 1;
		}
		drv_xe_shader_binary_free(alone);
		snprintf(path, sizeof(path), "%s.gs.bin", argv[2]);
		if (test_write(path, binary[1]) != 0)
			return 1;
		producer = binary[1];
	}

	/* A stage that cannot come before another is inconsistent: a vertex shader has no producer, a geometry shader's is a vertex shader. */
	error = drv_xe_shader_compile_for(target, ir[0], binary[0], &alone);
	if (error != EINVAL || alone != NULL) {
		printf("%s: FAIL a vertex shader compiled against a producer gave %d\n", argv[3], error);
		return 1;
	}
	if (has_geometry) {
		error = drv_xe_shader_compile_for(target, ir[1], binary[1], &alone);
		if (error != EINVAL || alone != NULL) {
			printf("%s: FAIL a geometry shader compiled against a geometry shader gave %d\n", argv[4], error);
			return 1;
		}

		/* A producer that names more varyings than a binary holds is refused, not read past. */
		hostile = *binary[0];
		hostile.varying_count = XE_SHADER_MAX_INPUTS + 1U;
		error = drv_xe_shader_compile_for(target, ir[1], &hostile, &alone);
		if (error != EINVAL || alone != NULL) {
			printf("%s: FAIL a producer of %u varyings gave %d\n", argv[4], hostile.varying_count, error);
			return 1;
		}

		/* A producer made for another target has registers of another size: a Gen12.5 geometry shader against an Xe2 vertex binary is inconsistent. */
		if (target == &xe_eu_target_gen125) {
			error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[0], NULL, &older);
			if (error != 0) {
				printf("%s: FAIL the vertex shader is refused for Xe2: %d\n", argv[3], error);
				return 1;
			}
			error = drv_xe_shader_compile_for(target, ir[1], older, &hostile_out);
			if (error != EINVAL || hostile_out != NULL) {
				printf("%s: FAIL a Gen12.5 geometry shader against an Xe2 vertex binary gave %d\n", argv[4], error);
				return 1;
			}
			drv_xe_shader_binary_free(older);
		}
	}

	/* The fragment shader against the last of them; the same kernel as one compiled alone. */
	if (test_load(argv[5], DRV_GPU_STAGE_FRAGMENT, &ir[2], &code[2]) != 0)
		return 1;
	error = drv_xe_shader_compile_for(target, ir[2], producer, &binary[2]);
	if (error != 0) {
		printf("%s: FAIL the fragment shader is refused: %d\n", argv[5], error);
		return 1;
	}
	error = drv_xe_shader_compile_for(target, ir[2], NULL, &alone);
	if (error != 0 || alone->code_bytes != binary[2]->code_bytes || memcmp(alone->code, binary[2]->code, alone->code_bytes) != 0) {
		printf("%s: FAIL the fragment kernel depends on its producer\n", argv[5]);
		return 1;
	}
	if (test_check_kernel(target, argv[5], binary[2]) != 0)
		return 1;
	if (target == &xe_eu_target_gen125 && test_check_fragment(argv[5], ir[2], binary[2]) != 0)
		return 1;

	/* A producer made for another target has registers of another size: the pair is inconsistent, not lowered. */
	if (target == &xe_eu_target_gen125) {
		error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[0], NULL, &older);
		if (error != 0) {
			printf("%s: FAIL the vertex shader is refused for Xe2: %d\n", argv[3], error);
			return 1;
		}
		error = drv_xe_shader_compile_for(target, ir[2], older, &hostile_out);
		if (error != EINVAL || hostile_out != NULL) {
			printf("%s: FAIL a Gen12.5 fragment shader against an Xe2 vertex binary gave %d\n", argv[5], error);
			return 1;
		}
		drv_xe_shader_binary_free(older);
	}
	if (target == &xe_eu_target_xe2) {
		error = drv_xe_shader_compile_stage(ir[2], producer, &older);
		if (error != 0 || test_same_binary(argv[5], binary[2], older) != 0) {
			printf("%s: FAIL the fragment shader differs from the older entry point's (%d)\n", argv[5], error);
			return 1;
		}
		drv_xe_shader_binary_free(older);
	}
	snprintf(path, sizeof(path), "%s.fs.bin", argv[2]);
	if (test_write(path, binary[2]) != 0)
		return 1;
	if (has_geometry) {
		printf("%s: chain of three stages: vs %u, gs %u, fs %u instructions\n", argv[5], binary[0]->code_bytes / 16U,
		       binary[1]->code_bytes / 16U, binary[2]->code_bytes / 16U);
	} else {
		printf("%s: chain of two stages: vs %u, fs %u instructions\n", argv[5], binary[0]->code_bytes / 16U,
		       binary[2]->code_bytes / 16U);
	}

	/* Gives back what the chain made, so a run under the leak checker is clean. */
	drv_xe_shader_binary_free(alone);
	drv_xe_shader_binary_free(binary[2]);
	drv_gpu_shader_ir_free(ir[2]);
	free(code[2]);
	if (has_geometry) {
		drv_xe_shader_binary_free(binary[1]);
		drv_gpu_shader_ir_free(ir[1]);
		free(code[1]);
	}
	drv_xe_shader_binary_free(binary[0]);
	drv_gpu_shader_ir_free(ir[0]);
	free(code[0]);
	return 0;
}

/*
 * Checks a geometry binary's description against the numbers the script
 * worked out by hand.  Returns 0, or 1 after printing the first difference.
 */
static int
test_check_geometry(
	const struct xe_eu_target *target,
	const struct xe_shader_binary *gs,
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *vs,
	int argc,
	char **argv)
{
	uint32_t want[14];
	uint32_t index;

	/*
	 * vertices_in, topology, vertex hwords, control hwords, entry size, invocations, varyings, stores, loaded dwords,
	 * handle registers, control stores, cut-bit sums, primitive's number (0 or 1), layer (0 or 1).
	 */
	for (index = 0U; index < 14U; index++)
		want[index] = (uint32_t)strtoul(argv[argc - 14 + (int)index], NULL, 0);
	if (gs->vertices_in != want[0] || gs->output_topology != want[1] || gs->output_vertex_hwords != want[2] ||
	    gs->control_data_hwords != want[3] || gs->urb_entry_size != want[4] || gs->invocations != want[5] ||
	    gs->varying_count != want[6]) {
		printf("%s: FAIL geometry description: vertices_in %u topology %u vertex hwords %u control hwords %u entry %u invocations %u varyings %u; wanted %u %u %u %u %u %u %u\n",
		       argv[4], gs->vertices_in, gs->output_topology, gs->output_vertex_hwords, gs->control_data_hwords,
		       gs->urb_entry_size, gs->invocations, gs->varying_count, want[0], want[1], want[2], want[3], want[4],
		       want[5], want[6]);
		return 1;
	}

	/* The other fields: a geometry binary has no fragment or compute data, and it is SIMD16 with push data after its handles. */
	if (gs->stage != DRV_GPU_STAGE_GEOMETRY || gs->simd != target->simd || gs->control_data_format != (gs->output_topology == 1U ? 1U : 0U) ||
	    gs->uses_primitive_id != want[12] || gs->writes_layer != want[13] || gs->dispatch_grf_start != 2U + want[12] + gs->vertices_in ||
	    gs->uses_kill != 0U || gs->group_threads != 0U) {
		printf("%s: FAIL geometry binary fields\n", argv[4]);
		return 1;
	}

	/* The URB messages: the stores the vertices and the count take, the dwords of the input VUE read, the places the stores go to. */
	if (test_check_messages(target, gs, ir, argv[4], want) != 0)
		return 1;

	/* A vertex shader has none of the geometry fields. */
	if (vs->vertices_in != 0U || vs->urb_entry_size != 0U || vs->output_vertex_hwords != 0U || vs->invocations != 0U) {
		printf("%s: FAIL the vertex binary has geometry fields\n", argv[3]);
		return 1;
	}
	printf("%s: geometry description as worked out: %u in, topology %u, vertex %u hwords, entry %u, %u varyings\n",
	       argv[4], gs->vertices_in, gs->output_topology, gs->output_vertex_hwords, gs->urb_entry_size, gs->varying_count);
	return 0;
}

/*
 * Reads a geometry kernel's URB messages: each one's address is the sum the
 * ADD before it makes, whose immediate is the byte offset in the VUE or the
 * entry.  Checks the number of stores (every write of an emit, the cut-bit
 * dwords, then the thread's own store of the vertex count), the dwords of the
 * vertex shader's VUE the loads read (bit n for byte 4 n), the registers of
 * the input vertices' handles they read (or, when the shader runs several
 * times, the dwords of the one handle register every channel reads), and that
 * the stores of an emit start at the slots 0 and 2 of the vertex (bytes 0 and
 * 32).  Also that the output handle is made by an AND with its low 24 bits,
 * and that an emit tests the vertex count against the shader's OutputVertices
 * with a less-than; that the first vertex goes after the vertex count (byte
 * 32) and after the control data header; that an emit counts the vertex (an
 * ADD of 1) and moves the next vertex's place on by its size (an ADD of 32
 * bytes to the hword), and that every store carries as many registers of
 * data as it has elements.  The control data and the built-ins are checked
 * by test_check_control().  Returns 0, or 1 after printing the difference.
 */
static int
test_check_messages(
	const struct xe_eu_target *target,
	const struct xe_shader_binary *gs,
	const struct drv_gpu_shader_ir *ir,
	const char *path,
	const uint32_t *want)
{
	const uint32_t *inst;
	uint64_t load_mask;
	uint64_t store_mask;
	uint32_t handle_mask;
	uint32_t scalar_mask;
	uint32_t base;
	uint32_t count;
	uint32_t index;
	uint32_t back;
	uint32_t found;
	uint32_t control;
	uint32_t immediate;
	uint32_t lsc;
	uint32_t masks;
	uint32_t guards;
	uint32_t first;
	uint32_t counted;
	uint32_t moved;
	uint32_t elements;
	uint32_t data;
	uint32_t opcode;

	/* A target that reaches the URB with its own messages is read message by message. */
	if (target->urb_through_lsc == 0U)
		return test_check_messages_simd8(gs, ir, path, want);

	/* The handle's mask and the guard of an emit: the immediates of the ANDs and of the less-than comparisons. */
	masks = 0U;
	guards = 0U;
	first = 0U;
	counted = 0U;
	moved = 0U;
	for (index = 0U; index < gs->code_bytes / 16U; index++) {
		inst = gs->code + 4U * index;
		if ((inst[0] & 0x7fU) == TEST_OP_AND && inst[3] == TEST_HANDLE_MASK)
			masks++;
		if (index < 4U && (inst[0] & 0x7fU) == TEST_OP_ADD && inst[3] == TEST_VERTEX_COUNT_BYTES * (1U + gs->control_data_hwords))
			first++;
		if ((inst[0] & 0x7fU) == TEST_OP_ADD && inst[3] == 1U)
			counted++;
		if ((inst[0] & 0x7fU) == TEST_OP_ADD && inst[3] == 32U * gs->output_vertex_hwords)
			moved++;
		if ((inst[0] & 0x7fU) == TEST_OP_CMP && test_field(inst, XE2_EU_COND_MODIFIER_HI, XE2_EU_COND_MODIFIER_LO) == XE_EU_CMOD_L &&
		    inst[3] == ir->max_vertices)
			guards++;
	}
	if (masks == 0U || guards == 0U || first == 0U || counted == 0U || moved == 0U) {
		printf("%s: FAIL the handle is not masked to 24 bits (%u), an emit is not guarded by OutputVertices (%u) or the first vertex is not after the vertex count and the control data (%u), or an emit does not count (%u) or move on (%u)\n",
		       path, masks, guards, first, counted, moved);
		return 1;
	}

	/* Walks every message to the URB, and every read of the handles' payload registers. */
	base = 2U + want[12];
	count = gs->code_bytes / 16U;
	load_mask = 0U;
	store_mask = 0U;
	handle_mask = 0U;
	scalar_mask = 0U;
	found = 0U;
	control = 0U;
	for (index = 0U; index < count; index++) {
		inst = gs->code + 4U * index;
		opcode = inst[0] & 0x7fU;

		/* A scalar read of a dword of the first handle register: the handle of the vertex of that dword. */
		if ((opcode == XE_EU_OP_MOV || opcode == XE_EU_OP_SEL) && test_bit(inst, XE2_EU_SRC0_IS_IMM_BIT) == 0U &&
		    test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO) == base &&
		    test_field(inst, XE2_EU_SRC0_VSTRIDE_HI, XE2_EU_SRC0_VSTRIDE_LO) == XE_EU_VSTRIDE_0) {
			elements = (test_field(inst, XE2_EU_SRC0_SUBREG_HI, XE2_EU_SRC0_SUBREG_LO) << 1) | test_bit(inst, XE2_EU_SRC0_SUBREG_LOW_BIT);
			scalar_mask |= 1U << (elements / 4U);
		}
		if (opcode != TEST_OP_SEND || ((inst[2] >> 28) & 0xfU) != TEST_SFID_URB)
			continue;
		lsc = test_field(inst, XE2_EU_SEND_DESC_10_0_HI, XE2_EU_SEND_DESC_10_0_LO) & TEST_LSC_OP_MASK;

		/* The thread's own store of the count has no ADD of its address. */
		if (test_bit(inst, TEST_EOT_BIT) != 0U) {
			found++;
			continue;
		}

		/* The nearest ADD before the message makes its address. */
		for (back = index; back > 0U && (gs->code[4U * (back - 1U)] & 0x7fU) != TEST_OP_ADD; back--)
			;
		if (back == 0U) {
			printf("%s: FAIL a URB message has no address sum\n", path);
			return 1;
		}
		immediate = gs->code[4U * (back - 1U) + 3U];
		if (lsc == TEST_LSC_OP_STORE) {
			found++;

			/* A store of V elements carries V registers of data (the extended descriptor's length of the second payload). */
			elements = (test_field(inst, XE2_EU_SEND_DESC_19_11_HI, XE2_EU_SEND_DESC_19_11_LO) >> 1) & 7U;
			elements = elements < 4U ? elements + 1U : 8U;
			data = test_field(inst, XE2_EU_SEND_EX_DESC_10_6_HI, XE2_EU_SEND_EX_DESC_10_6_LO);
			if (data != elements) {
				printf("%s: FAIL a store of %u elements carries %u registers\n", path, elements, data);
				return 1;
			}

			/* A store of one dword that does not end the thread is a dword of cut bits: it goes after the vertex count. */
			if (elements == 1U) {
				control++;

				/* Past 32 cut bits no vertex may be a channel's, so the write is predicated; up to 32 it is for every channel. */
				if ((test_field(inst, XE2_EU_PRED_CONTROL_HI, XE2_EU_PRED_CONTROL_LO) != 0U) != (ir->max_vertices > 32U)) {
					printf("%s: FAIL a dword of cut bits is predicated or not against the header's size (%u vertices)\n", path, ir->max_vertices);
					return 1;
				}
				if (immediate != TEST_VERTEX_COUNT_BYTES) {
					printf("%s: FAIL a dword of cut bits goes to byte %u of the entry, not 32\n", path, immediate);
					return 1;
				}
				continue;
			}
			store_mask |= 1ULL << (immediate / 4U);
		} else if (lsc == 0U) {
			load_mask |= 1ULL << (immediate / 4U);

			/* A payload register of an input vertex's handle the sum reads. */
			elements = test_field(gs->code + 4U * (back - 1U), XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO);
			if (elements >= base && elements < base + ir->vertices_in)
				handle_mask |= 1U << elements;
		}
	}

	/* The handles read: the registers they are in, or, for a shader that runs several times, the dwords of the one register. */
	if (ir->invocations > 1U) {
		if (handle_mask != 0U || scalar_mask != want[9]) {
			printf("%s: FAIL the handle dwords read 0x%x (registers 0x%x); wanted 0x%x and no register\n", path, scalar_mask, handle_mask, want[9]);
			return 1;
		}
	} else if (handle_mask != want[9]) {
		printf("%s: FAIL the loads read the handle registers 0x%x; wanted 0x%x\n", path, handle_mask, want[9]);
		return 1;
	}

	/* A vertex's slots go out two at a time, from byte 0 and from byte 32. */
	if (found != want[7] || load_mask != want[8] || store_mask != 0x101ULL || control != want[10]) {
		printf("%s: FAIL URB messages: %u stores (%u of cut bits), loaded dwords 0x%llx, store offsets 0x%llx; wanted %u (%u), 0x%x, 0x101\n",
		       path, found, control, (unsigned long long)load_mask, (unsigned long long)store_mask, want[7], want[10], want[8]);
		return 1;
	}
	return test_check_control(target, gs, ir, path, want);
}

/*
 * Reads a Gen12.5 geometry kernel's URB messages, the URB's own SIMD8 ones.  A
 * read is opcode 8 of the descriptor's low four bits: the slot is its global
 * offset (16-byte units), the reply is a register to each component up to the
 * one read (so it loads the dwords from the slot's first to that component),
 * and its header is one register, the vertex's handle.  A write is opcode 7:
 *   - an emit's write has per-slot offsets and no channel mask, a header of
 *     two registers that are the output handle and the vertex's place (the
 *     registers the layout puts after the vertex count's), data of four
 *     registers to a slot, and a global offset after the vertex count and
 *     the control data (2 + 2 * control hwords, then 2 more for the second
 *     pair of slots);
 *   - a write of cut bits has global offset 2, a header of the handle alone
 *     (32 bits or fewer), or the handle and a channel mask (past 32) and, past
 *     128 bits, the per-slot offsets between them; its data is one register,
 *     or four under a mask; it is predicated exactly past 32 bits;
 *   - the thread's own write of the vertex count ends the thread, at global
 *     offset 0, a header of the handle, one register of data, no mask.
 * It also checks that the output handle is made by an AND with its low 16
 * bits, that an emit tests the count against OutputVertices with a less-than,
 * counts the vertex (an ADD of 1) and moves the place on by the vertex's size
 * in 16-byte units (an ADD of 2 * hwords), and that the loaded dwords, the
 * handle registers read, the number of writes and of cut-bit writes are the
 * hand-worked numbers.  Returns 0, or 1 after printing the difference.
 */
static int
test_check_messages_simd8(
	const struct xe_shader_binary *gs,
	const struct drv_gpu_shader_ir *ir,
	const char *path,
	const uint32_t *want)
{
	const uint32_t *inst;
	uint64_t load_mask;
	uint32_t store_mask;
	uint32_t handle_mask;
	uint32_t scalar_mask;
	uint32_t base;
	uint32_t out_grf;
	uint32_t entry_base;
	uint32_t count;
	uint32_t index;
	uint32_t found;
	uint32_t control;
	uint32_t masks;
	uint32_t guards;
	uint32_t counted;
	uint32_t moved;
	uint32_t descriptor;
	uint32_t extended;
	uint32_t type;
	uint32_t global;
	uint32_t per_slot;
	uint32_t channel_mask;
	uint32_t mlen;
	uint32_t rlen;
	uint32_t data;
	uint32_t source;
	uint32_t opcode;
	uint32_t elements;
	uint32_t want_mask;
	uint32_t want_per_slot;

	/* The handle's mask, the guard of an emit, and what an emit does after its writes. */
	masks = 0U;
	guards = 0U;
	counted = 0U;
	moved = 0U;
	for (index = 0U; index < gs->code_bytes / 16U; index++) {
		inst = gs->code + 4U * index;
		if ((inst[0] & 0x7fU) == TEST_OP_AND && inst[3] == TEST_HANDLE_MASK_GEN125)
			masks++;
		if ((inst[0] & 0x7fU) == TEST_OP_ADD && inst[3] == 1U)
			counted++;
		if ((inst[0] & 0x7fU) == TEST_OP_ADD && inst[3] == 2U * gs->output_vertex_hwords)
			moved++;
		if ((inst[0] & 0x7fU) == TEST_OP_CMP && test_field(inst, XE2_EU_COND_MODIFIER_HI, XE2_EU_COND_MODIFIER_LO) == XE_EU_CMOD_L &&
		    inst[3] == ir->max_vertices)
			guards++;
	}
	if (masks == 0U || guards == 0U || counted == 0U || moved == 0U) {
		printf("%s: FAIL the handle is not masked to 16 bits (%u), an emit is not guarded by OutputVertices (%u), or an emit does not count (%u) or move on (%u)\n",
		       path, masks, guards, counted, moved);
		return 1;
	}

	/* The registers: the input vertices' handles after r1 and the primitive's number, the output handle after the push data and the count. */
	base = 2U + want[12];
	out_grf = gs->dispatch_grf_start + gs->push_regs + 1U;
	entry_base = 2U + 2U * gs->control_data_hwords;

	/* What the cut bits are written with, from the shader's size: a mask past 32, per-slot offsets past 128. */
	want_mask = ir->max_vertices > 32U ? 1U : 0U;
	want_per_slot = ir->max_vertices > 128U ? 1U : 0U;

	/* Walks every message to the URB, and every scalar read of the handles' first payload register. */
	count = gs->code_bytes / 16U;
	load_mask = 0U;
	store_mask = 0U;
	handle_mask = 0U;
	scalar_mask = 0U;
	found = 0U;
	control = 0U;
	for (index = 0U; index < count; index++) {
		inst = gs->code + 4U * index;
		opcode = inst[0] & 0x7fU;

		/* A scalar read of a dword of the first handle register: the handle of the vertex of that dword. */
		if ((opcode == XE_EU_OP_MOV || opcode == XE_EU_OP_SEL) && test_bit(inst, XE2_EU_SRC0_IS_IMM_BIT) == 0U &&
		    test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO) == base &&
		    test_field(inst, GEN125_EU_SRC0_VSTRIDE_HI, GEN125_EU_SRC0_VSTRIDE_LO) == XE_EU_VSTRIDE_0) {
			elements = test_field(inst, GEN125_EU_SRC0_SUBREG_HI, GEN125_EU_SRC0_SUBREG_LO);
			scalar_mask |= 1U << (elements / 4U);
		}
		if (opcode != TEST_OP_SEND || ((inst[2] >> 28) & 0xfU) != TEST_SFID_URB)
			continue;
		descriptor = test_send_descriptor(inst);
		extended = test_send_extended(inst);
		type = descriptor & TEST_URB_TYPE_MASK;
		global = (descriptor >> 4) & 0x7ffU;
		channel_mask = (descriptor >> 15) & 1U;
		per_slot = (descriptor >> 17) & 1U;
		mlen = (descriptor >> TEST_DESC_MLEN_SHIFT) & TEST_DESC_MLEN_MASK;
		rlen = (descriptor >> 20) & 0x1fU;
		data = (extended >> 6) & 0x1fU;
		source = test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO);
		if ((descriptor & TEST_DESC_HEADER) == 0U) {
			printf("%s: FAIL a URB message without its header\n", path);
			return 1;
		}

		/* A read: the slot's components up to the one read, from the handle of a vertex. */
		if (type == TEST_URB_SIMD8_READ) {
			if (mlen != 1U || data != 0U || per_slot != 0U || channel_mask != 0U || rlen < 1U || rlen > 4U) {
				printf("%s: FAIL a URB read of %u header registers, %u of data, per-slot %u, mask %u, reply %u\n", path, mlen, data, per_slot,
				       channel_mask, rlen);
				return 1;
			}
			load_mask |= (uint64_t)((1U << rlen) - 1U) << (4U * global);
			if (source >= base && source < base + ir->vertices_in)
				handle_mask |= 1U << source;
			continue;
		}
		if (type != TEST_URB_SIMD8_WRITE) {
			printf("%s: FAIL a URB message of type %u is neither a SIMD8 read nor a write\n", path, type);
			return 1;
		}
		found++;

		/* The thread's own write: the vertex count at the entry's start. */
		if (test_bit(inst, TEST_EOT_BIT) != 0U) {
			if (global != 0U || mlen != 1U || data != 1U || per_slot != 0U || channel_mask != 0U) {
				printf("%s: FAIL the write that ends the thread: offset %u, %u header registers, %u of data, per-slot %u, mask %u\n", path, global,
				       mlen, data, per_slot, channel_mask);
				return 1;
			}
			continue;
		}

		/* An emit's write: per-slot offsets and no mask, the output handle and the place as the header, two slots at most. */
		if (per_slot != 0U && channel_mask == 0U) {
			if (mlen != 2U || source != out_grf || (data != 4U && data != 8U) || global < entry_base || global - entry_base > 2U) {
				printf("%s: FAIL an emit's write: offset %u (the vertices start at %u), %u header registers from r%u (the handle is r%u), %u of data\n",
				       path, global, entry_base, mlen, source, out_grf, data);
				return 1;
			}
			store_mask |= 1U << (global - entry_base);
			continue;
		}

		/* A write of cut bits: after the vertex count, as the shader's size says, predicated past 32 bits. */
		control++;
		if (global != 2U || channel_mask != want_mask || per_slot != want_per_slot || mlen != 1U + per_slot + channel_mask ||
		    data != (channel_mask != 0U ? 4U : 1U) ||
		    (test_field(inst, GEN125_EU_PRED_CONTROL_HI, GEN125_EU_PRED_CONTROL_LO) != 0U) != (want_mask != 0U)) {
			printf("%s: FAIL a write of cut bits for %u vertices: offset %u, mask %u, per-slot %u, %u header registers, %u of data\n", path,
			       ir->max_vertices, global, channel_mask, per_slot, mlen, data);
			return 1;
		}
	}

	/* The handles read: the registers they are in, or, for a shader that runs several times, the dwords of the one register. */
	if (ir->invocations > 1U) {
		if (handle_mask != 0U || scalar_mask != want[9]) {
			printf("%s: FAIL the handle dwords read 0x%x (registers 0x%x); wanted 0x%x and no register\n", path, scalar_mask, handle_mask, want[9]);
			return 1;
		}
	} else if (handle_mask != want[9]) {
		printf("%s: FAIL the reads use the handle registers 0x%x; wanted 0x%x\n", path, handle_mask, want[9]);
		return 1;
	}

	/* A vertex's slots go out two at a time, from the vertices' start and two 16-byte units on. */
	if (found != want[7] || load_mask != want[8] || (store_mask != 0x1U && store_mask != 0x5U) || control != want[10]) {
		printf("%s: FAIL URB messages: %u writes (%u of cut bits), loaded dwords 0x%llx, write offsets 0x%x; wanted %u (%u), 0x%x\n",
		       path, found, control, (unsigned long long)load_mask, store_mask, want[7], want[10], want[8]);
		return 1;
	}
	return test_check_control(&xe_eu_target_gen125, gs, ir, path, want);
}

/*
 * Checks the control data and the built-ins of a geometry kernel against
 * what the IR (not the binary) says.  An END_PRIMITIVE sets the bit of the
 * last vertex emitted: an ADD of -1 to the vertex count, a shift of 1 by the
 * result and an OR into the register that gathers the bits; past 32 cut
 * bits every write of a dword adds -1 to the count as well, shifts it right
 * by 5 (the dword) and left by 2 (its byte offset).  The invocation's number
 * is the output handle's bits 31:27 (a right shift of r1 by 27), the
 * primitive's number a move from r2, and the layer a move into the VUE
 * header's second dword.  Returns 0, or 1 after printing the difference.
 */
static int
test_check_control(
	const struct xe_eu_target *target,
	const struct xe_shader_binary *gs,
	const struct drv_gpu_shader_ir *ir,
	const char *path,
	const uint32_t *want)
{
	const uint32_t *inst;
	uint32_t ends;
	uint32_t numbers;
	uint32_t primitive_ids;
	uint32_t layers;
	uint32_t point_sizes;
	uint32_t want_adds;
	uint32_t index;
	uint32_t adds;
	uint32_t shifts;
	uint32_t ors;
	uint32_t dwords;
	uint32_t bytes;
	uint32_t moves;
	uint32_t numbers_seen;
	uint32_t ids_seen;
	uint32_t layer_grf;
	uint32_t opcode;
	uint32_t long_header;
	uint32_t units;
	uint32_t mask_ands;
	uint32_t mask_shifts;
	uint32_t vstride;
	uint32_t very_long;
	int simd8;

	/* A target with the URB's own messages finds the dword of a long header by a channel mask and per-slot offsets, not a byte offset. */
	simd8 = target->urb_through_lsc == 0U;

	/* What the IR asks for. */
	ends = 0U;
	numbers = 0U;
	primitive_ids = 0U;
	layers = 0U;
	point_sizes = 0U;
	for (index = 0U; index < ir->instruction_count; index++) {
		if (ir->instructions[index].op == DRV_GPU_IR_STORE_OUTPUT && ir->instructions[index].location == DRV_GPU_IR_LOCATION_POINT_SIZE)
			point_sizes++;
		if (ir->instructions[index].op == DRV_GPU_IR_END_PRIMITIVE)
			ends++;
		if (ir->instructions[index].op == DRV_GPU_IR_LOAD_SYSTEM && ir->instructions[index].component == DRV_GPU_IR_SYSTEM_INVOCATION_ID)
			numbers++;
		if (ir->instructions[index].op == DRV_GPU_IR_LOAD_SYSTEM && ir->instructions[index].component == DRV_GPU_IR_SYSTEM_PRIMITIVE_ID)
			primitive_ids++;
		if (ir->instructions[index].op == DRV_GPU_IR_STORE_OUTPUT && ir->instructions[index].location == DRV_GPU_IR_LOCATION_LAYER)
			layers++;
	}

	/* The cut bits: a strip shader has them, as many as it emits at most. */
	long_header = 0U;
	if (ends != 0U && gs->output_topology != 1U && ir->max_vertices > 32U)
		long_header = 1U;
	if ((ends != 0U && gs->output_topology != 1U) != (gs->control_data_hwords != 0U)) {
		printf("%s: FAIL the control data header is %u hwords for %u ends of a strip\n", path, gs->control_data_hwords, ends);
		return 1;
	}

	very_long = 0U;
	if (long_header != 0U && ir->max_vertices > 128U)
		very_long = 1U;

	/* An ADD of -1 to the count makes each end's bit; a long header's dword writes (one at each 32nd vertex and one at the end) make theirs. */
	want_adds = 0U;
	if (gs->control_data_hwords != 0U)
		want_adds = ends + 2U * long_header;
	adds = 0U;
	shifts = 0U;
	ors = 0U;
	dwords = 0U;
	bytes = 0U;
	units = 0U;
	mask_ands = 0U;
	mask_shifts = 0U;
	moves = 0U;
	numbers_seen = 0U;
	ids_seen = 0U;
	layer_grf = COMPILE_MAX_GRF - 4U * (2U + gs->varying_count) + COMPILE_VUE_LAYER;
	for (index = 0U; index < gs->code_bytes / 16U; index++) {
		inst = gs->code + 4U * index;
		opcode = inst[0] & 0x7fU;
		if (opcode == TEST_OP_ADD && inst[3] == 0xFFFFFFFFU)
			adds++;

		/* A shift of 1 by a register: the bit of an end. */
		if (opcode == XE_EU_OP_SHL && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) == 0U)
			shifts++;
		if (opcode == XE_EU_OP_OR && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) == 0U)
			ors++;

		/* The dword of a long header and its byte offset. */
		if (opcode == XE_EU_OP_SHR && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 5U)
			dwords++;
		if (opcode == XE_EU_OP_SHL && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 2U)
			bytes++;

		/* A 16-byte unit's number (the dword's / 4), the dword's place in it (& 3), and the mask's place in the mask register's bits 23:16. */
		if (opcode == XE_EU_OP_SHR && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 2U)
			units++;
		if (opcode == TEST_OP_AND && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 3U &&
		    test_field(inst, XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO) == test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO))
			mask_ands++;

		/* The shift by 16 of the register the shift by the dword's place has just made (a shift of 1 by a register). */
		if (index != 0U && opcode == XE_EU_OP_SHL && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 16U &&
		    (gs->code[4U * (index - 1U)] & 0x7fU) == XE_EU_OP_SHL && test_bit(gs->code + 4U * (index - 1U), XE2_EU_SRC1_IS_IMM_BIT) == 0U &&
		    test_field(inst, XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO) ==
		    test_field(gs->code + 4U * (index - 1U), XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO))
			mask_shifts++;

		/* The invocation's number: r1 shifted right by 27; the primitive's number: r2 moved. */
		if (opcode == XE_EU_OP_SHR && test_bit(inst, XE2_EU_SRC1_IS_IMM_BIT) != 0U && inst[3] == 27U &&
		    test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO) == 1U)
			numbers_seen++;
		vstride = simd8 ? test_field(inst, GEN125_EU_SRC0_VSTRIDE_HI, GEN125_EU_SRC0_VSTRIDE_LO) :
				  test_field(inst, XE2_EU_SRC0_VSTRIDE_HI, XE2_EU_SRC0_VSTRIDE_LO);
		if (want[12] != 0U && opcode == XE_EU_OP_MOV && test_bit(inst, XE2_EU_SRC0_IS_IMM_BIT) == 0U &&
		    test_field(inst, XE2_EU_SRC0_REG_NR_HI, XE2_EU_SRC0_REG_NR_LO) == 2U && vstride != XE_EU_VSTRIDE_0)
			ids_seen++;

		/* A move of a value into the layer's dword of the VUE header (the prologue's zero is an immediate). */
		if (opcode == XE_EU_OP_MOV && test_bit(inst, XE2_EU_SRC0_IS_IMM_BIT) == 0U &&
		    test_field(inst, XE2_EU_DST_REG_NR_HI, XE2_EU_DST_REG_NR_LO) == layer_grf)
			moves++;
	}
	if (adds != want[11] || adds != want_adds) {
		printf("%s: FAIL %u additions of -1 to the vertex count make the cut bits; wanted %u (%u from the ends of strips)\n",
		       path, adds, want[11], want_adds);
		return 1;
	}
	if (!simd8 && (shifts != (gs->control_data_hwords != 0U ? ends : 0U) || ors != shifts)) {
		printf("%s: FAIL %u shifts and %u ORs set the cut bits of %u ends\n", path, shifts, ors, ends);
		return 1;
	}
	if (!simd8 && (dwords != 2U * long_header || bytes != 2U * long_header)) {
		printf("%s: FAIL a long header's dword is found by %u shifts by 5 and %u by 2; wanted %u\n", path, dwords, bytes, 2U * long_header);
		return 1;
	}

	/*
	 * On Gen12.5 each write of a long header's dword shifts the count by 5 (the dword), and makes the channel mask
	 * (an AND with 3, a shift of 1 by it and a shift of the result by 16) and, past 128 bits, the 16-byte unit (a shift
	 * right by 2); the shifts by a register are those of the ends' bits and of the masks.
	 */
	if (simd8 && (shifts != (gs->control_data_hwords != 0U ? ends : 0U) + 2U * long_header || ors != (gs->control_data_hwords != 0U ? ends : 0U))) {
		printf("%s: FAIL %u shifts and %u ORs set the cut bits of %u ends and make the channel masks of %u writes\n", path, shifts, ors, ends, 2U * long_header);
		return 1;
	}
	if (simd8 && (dwords != 2U * long_header || units != 2U * very_long || mask_ands != 2U * long_header || mask_shifts != 2U * long_header || bytes != 0U)) {
		printf("%s: FAIL a long header's dword is found by %u shifts by 5, %u units, %u ANDs with 3, %u mask shifts and %u byte shifts; wanted %u, %u, %u, %u and 0\n",
		       path, dwords, units, mask_ands, mask_shifts, bytes, 2U * long_header, 2U * very_long, 2U * long_header, 2U * long_header);
		return 1;
	}
	if ((point_sizes != 0U) != (gs->writes_point_size != 0U)) {
		printf("%s: FAIL the binary says writes_point_size %u for %u stores of the point size\n", path, gs->writes_point_size, point_sizes);
		return 1;
	}
	if (numbers_seen != numbers || ids_seen != primitive_ids || moves != layers) {
		printf("%s: FAIL built-ins: invocation numbers %u of %u, primitive numbers %u of %u, layer writes %u of %u\n",
		       path, numbers_seen, numbers, ids_seen, primitive_ids, moves, layers);
		return 1;
	}
	return 0;
}

/*
 * Expects the vertex shader of a pipeline to compile and its fragment shader
 * to be refused (ENOTSUP) against it, for a target whose fragment stage is
 * not lowered yet.  Writes OUT.vs.bin.
 */
static int
test_chain_fragment_refuse(
	const struct xe_eu_target *target,
	int argc,
	char **argv)
{
	struct drv_gpu_shader_ir *ir[2];
	struct xe_shader_binary *binary[2];
	uint32_t *code[2];
	char path[512];
	int error;

	if (argc != 5) {
		fprintf(stderr, "usage: host-xe-compile-test -chain-fragment-refuse OUT VS.spv FS.spv\n");
		return 2;
	}

	/* The vertex shader compiles, and is the target's vertex kernel. */
	if (test_load(argv[3], DRV_GPU_STAGE_VERTEX, &ir[0], &code[0]) != 0)
		return 1;
	error = drv_xe_shader_compile_for(target, ir[0], NULL, &binary[0]);
	if (error != 0) {
		printf("%s: FAIL the vertex shader is refused: %d\n", argv[3], error);
		return 1;
	}
	if (test_check_kernel(target, argv[3], binary[0]) != 0)
		return 1;
	if (target == &xe_eu_target_gen125 && test_check_vertex(argv[3], ir[0], binary[0]) != 0)
		return 1;
	snprintf(path, sizeof(path), "%s.vs.bin", argv[2]);
	if (test_write(path, binary[0]) != 0)
		return 1;

	/* The fragment shader is refused against it. */
	if (test_load(argv[4], DRV_GPU_STAGE_FRAGMENT, &ir[1], &code[1]) != 0)
		return 1;
	error = drv_xe_shader_compile_for(target, ir[1], binary[0], &binary[1]);
	if (error != ENOTSUP) {
		printf("%s: FAIL the fragment shader gave %d, but must be refused with ENOTSUP\n", argv[4], error);
		return 1;
	}
	printf("%s: chain of two stages: vertex compiled (%u instructions), fragment refused as expected: %d\n", argv[4],
	       binary[0]->code_bytes / 16U, error);
	drv_xe_shader_binary_free(binary[0]);
	drv_gpu_shader_ir_free(ir[0]);
	drv_gpu_shader_ir_free(ir[1]);
	free(code[0]);
	free(code[1]);
	return 0;
}

/*
 * Expects a geometry shader to be refused against the vertex shader (ENOTSUP).
 * For a target whose vertex stage is not lowered yet the geometry shader is
 * compiled with no producer, and must be refused all the same.
 */
static int
test_chain_refuse(
	const struct xe_eu_target *target,
	int argc,
	char **argv)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir[2];
	struct xe_shader_binary *vs;
	struct xe_shader_binary *gs;
	uint32_t *code[2];
	size_t words;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: host-xe-compile-test -chain-refuse VS.spv GS.spv\n");
		return 2;
	}
	if (test_load(argv[2], DRV_GPU_STAGE_VERTEX, &ir[0], &code[0]) != 0)
		return 1;
	error = drv_xe_shader_compile_for(target, ir[0], NULL, &vs);
	if (error == ENOTSUP && target != &xe_eu_target_xe2) {
		/* The vertex stage is not open for this target yet: the geometry shader has no producer. */
		vs = NULL;
	} else if (error != 0) {
		printf("%s: FAIL the vertex shader is refused: %d\n", argv[2], error);
		return 1;
	}

	/* A geometry shader the parser refuses is as good as one the compiler does. */
	code[1] = test_read(argv[3], &words);
	if (code[1] == NULL)
		return 1;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(code[1], words, DRV_GPU_STAGE_GEOMETRY, XE_SHADER_SPIRV_FEATURES, &ir[1], &diagnostic);
	if (error != 0) {
		printf("%s: refused as expected by the parser: %d (%s)\n", argv[3], error, diagnostic.reason != NULL ? diagnostic.reason : "?");
		return 0;
	}
	error = drv_xe_shader_compile_for(target, ir[1], vs, &gs);
	if (error != ENOTSUP) {
		printf("%s: FAIL accepted or refused with %d, but must be refused with ENOTSUP\n", argv[3], error);
		return 1;
	}
	printf("%s: refused as expected by the compiler: %d\n", argv[3], error);
	return 0;
}

/*
 * Checks that two binaries are the same: the same code bytes and the same
 * description in every field (the code pointer itself aside).  Returns 0, or
 * 1 after printing the first difference.
 */
static int
test_same_binary(
	const char *path,
	const struct xe_shader_binary *left,
	const struct xe_shader_binary *right)
{
	struct xe_shader_binary left_fields;
	struct xe_shader_binary right_fields;

	/* The code: the same length and the same bytes. */
	if (left->code_bytes != right->code_bytes) {
		printf("%s: FAIL the code is %u bytes and %u bytes\n", path, left->code_bytes, right->code_bytes);
		return 1;
	}
	if (memcmp(left->code, right->code, left->code_bytes) != 0) {
		printf("%s: FAIL the code bytes differ\n", path);
		return 1;
	}

	/* The description: every field, the code pointer taken out of both copies. */
	left_fields = *left;
	right_fields = *right;
	left_fields.code = NULL;
	right_fields.code = NULL;
	if (memcmp(&left_fields, &right_fields, sizeof(left_fields)) != 0) {
		printf("%s: FAIL the binaries describe different kernels\n", path);
		return 1;
	}

	/* Succeeded: the binaries are the same. */
	return 0;
}

/*
 * Compiles one module with drv_xe_shader_compile() and with
 * drv_xe_shader_compile_for() for Xe2, and expects the same result: the same
 * error, or the same binary.  Returns 0, or 1 after printing the difference.
 */
static int
test_xe2_for(
	int argc,
	char **argv)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	struct xe_shader_binary *older;
	struct xe_shader_binary *named;
	enum drv_gpu_shader_stage stage;
	uint32_t *code;
	size_t words;
	int older_error;
	int named_error;
	int arg;
	int error;

	/* The stage and the module. */
	arg = 2;
	stage = DRV_GPU_STAGE_COMPUTE;
	if (arg < argc && strcmp(argv[arg], "-vertex") == 0) {
		stage = DRV_GPU_STAGE_VERTEX;
		arg++;
	} else if (arg < argc && strcmp(argv[arg], "-fragment") == 0) {
		stage = DRV_GPU_STAGE_FRAGMENT;
		arg++;
	}
	if (arg + 1 != argc) {
		fprintf(stderr, "usage: host-xe-compile-test -xe2-for [-vertex|-fragment] FILE.spv\n");
		return 2;
	}

	/* Reads and parses the module. */
	code = test_read(argv[arg], &words);
	if (code == NULL) {
		fprintf(stderr, "%s: cannot be read\n", argv[arg]);
		return 1;
	}
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(code, words, stage, XE_SHADER_SPIRV_FEATURES, &ir, &diagnostic);
	if (error != 0) {
		printf("%s: no compile to compare: refused by the parser: %d\n", argv[arg], error);
		free(code);
		return 0;
	}

	/* The two entry points. */
	older_error = drv_xe_shader_compile(ir, &older);
	named_error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, NULL, &named);
	if (older_error != named_error) {
		printf("%s: FAIL compile gave %d and compile-for Xe2 gave %d\n", argv[arg], older_error, named_error);
		return 1;
	}
	if (older_error != 0) {
		if (older != NULL || named != NULL) {
			printf("%s: FAIL a refused compile left a binary\n", argv[arg]);
			return 1;
		}
		printf("%s: both entry points refuse with %d\n", argv[arg], older_error);
		drv_gpu_shader_ir_free(ir);
		free(code);
		return 0;
	}
	if (test_same_binary(argv[arg], older, named) != 0)
		return 1;

	/* Succeeded: the two entry points made the same binary. */
	printf("%s: compile and compile-for Xe2 make the same binary (%u bytes)\n", argv[arg], older->code_bytes);
	drv_xe_shader_binary_free(older);
	drv_xe_shader_binary_free(named);
	drv_gpu_shader_ir_free(ir);
	free(code);
	return 0;
}

/*
 * Reports whether `name` is one of the stage names after the four modules of
 * -contract (the stages Gen12.5 lowers).
 */
static int
test_stage_open(
	const char *name,
	int argc,
	char **argv)
{
	int arg;

	/* Looks the name up among the stage names. */
	for (arg = 6; arg < argc; arg++) {
		if (strcmp(argv[arg], name) == 0)
			return 1;
	}

	/* The stage is not in the list. */
	return 0;
}

/*
 * Checks what drv_xe_shader_target() promises: the target of each graphics
 * version of the device descriptions, NULL for any other.  The wanted values
 * are those written in compiler.h.  Returns 0, or 1 after printing the first
 * difference.
 */
static int
test_contract_target(
	void)
{
	static const unsigned xe2_versions[] = { 2004U };
	static const unsigned gen125_versions[] = { 1270U, 1271U, 1274U };
	static const unsigned none_versions[] = { 0U, 1200U, 1255U, 1260U, 2001U, 3000U };
	unsigned index;

	/* Lunar Lake's graphics version names Xe2. */
	for (index = 0U; index < sizeof(xe2_versions) / sizeof(xe2_versions[0]); index++) {
		if (drv_xe_shader_target(xe2_versions[index]) != &xe_eu_target_xe2) {
			printf("contract: FAIL version %u is not the Xe2 target\n", xe2_versions[index]);
			return 1;
		}
	}

	/* Meteor Lake's and Arrow Lake's graphics versions name Gen12.5. */
	for (index = 0U; index < sizeof(gen125_versions) / sizeof(gen125_versions[0]); index++) {
		if (drv_xe_shader_target(gen125_versions[index]) != &xe_eu_target_gen125) {
			printf("contract: FAIL version %u is not the Gen12.5 target\n", gen125_versions[index]);
			return 1;
		}
	}

	/* Any other version has no target. */
	for (index = 0U; index < sizeof(none_versions) / sizeof(none_versions[0]); index++) {
		if (drv_xe_shader_target(none_versions[index]) != NULL) {
			printf("contract: FAIL version %u has a target\n", none_versions[index]);
			return 1;
		}
	}

	/* Succeeded: every version maps as promised. */
	printf("contract: drv_xe_shader_target maps 2004, 1270, 1271, 1274 and no other\n");
	return 0;
}

/*
 * Checks the promises of drv_xe_shader_target() and
 * drv_xe_shader_compile_for(), one condition at a time, from the doc comments
 * of compiler.h: -contract COMPUTE VERTEX FRAGMENT GEOMETRY [OPEN_STAGE...].
 * Returns 0, or 1 after printing the first difference.
 */
static int
test_contract(
	int argc,
	char **argv)
{
	static const char *const names[4] = { "compute", "vertex", "fragment", "geometry" };
	static const enum drv_gpu_shader_stage stages[4] = {
		DRV_GPU_STAGE_COMPUTE, DRV_GPU_STAGE_VERTEX, DRV_GPU_STAGE_FRAGMENT, DRV_GPU_STAGE_GEOMETRY
	};
	struct drv_gpu_shader_ir *ir[4];
	struct drv_gpu_shader_ir bad_stage;
	struct xe_eu_target copy;
	struct xe_shader_binary hostile;
	struct xe_shader_binary placeholder;
	struct xe_shader_binary *vertex;
	struct xe_shader_binary *binary;
	uint32_t *code[4];
	int want;
	int index;
	int error;

	/* The four modules, one of each stage, then the stages Gen12.5 lowers. */
	if (argc < 6) {
		fprintf(stderr, "usage: host-xe-compile-test -contract COMPUTE.spv VERTEX.spv FRAGMENT.spv GEOMETRY.spv [OPEN_STAGE...]\n");
		return 2;
	}
	if (test_contract_target() != 0)
		return 1;
	for (index = 0; index < 4; index++) {
		if (test_load(argv[2 + index], stages[index], &ir[index], &code[index]) != 0)
			return 1;
	}

	/* No target is an error, and nothing is returned: `binary` starts as a value an error must overwrite. */
	binary = &placeholder;
	error = drv_xe_shader_compile_for(NULL, ir[0], NULL, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a NULL target gave %d\n", error);
		return 1;
	}

	/* A copy of a target, whatever its contents, is not a target. */
	copy = xe_eu_target_xe2;
	binary = &placeholder;
	error = drv_xe_shader_compile_for(&copy, ir[0], NULL, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a copy of the Xe2 target gave %d\n", error);
		return 1;
	}
	copy = xe_eu_target_gen125;
	binary = &placeholder;
	error = drv_xe_shader_compile_for(&copy, ir[0], NULL, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a copy of the Gen12.5 target gave %d\n", error);
		return 1;
	}

	/* A stage past the known ones is inconsistent IR, for either target. */
	bad_stage = *ir[0];
	bad_stage.stage = DRV_GPU_STAGE_COUNT;
	binary = &placeholder;
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, &bad_stage, NULL, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a stage past the known ones gave %d for Xe2\n", error);
		return 1;
	}
	binary = &placeholder;
	error = drv_xe_shader_compile_for(&xe_eu_target_gen125, &bad_stage, NULL, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a stage past the known ones gave %d for Gen12.5\n", error);
		return 1;
	}

	/* Xe2 compiles the four stages, with its own register size and channels in the binary. */
	vertex = NULL;
	for (index = 0; index < 4; index++) {
		error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[index], NULL, &binary);
		if (error != 0) {
			printf("contract: FAIL the %s module gave %d for Xe2\n", names[index], error);
			return 1;
		}
		if (binary->grf_bytes != 64U || binary->simd != 16U) {
			printf("contract: FAIL the Xe2 %s binary has %u-byte registers and %u channels\n", names[index], binary->grf_bytes, binary->simd);
			return 1;
		}
		if (stages[index] == DRV_GPU_STAGE_VERTEX) {
			vertex = binary;
		} else {
			drv_xe_shader_binary_free(binary);
		}
	}

	/* A producer of the same target and stage compiles; with only its register size changed it does not, for the geometry shader. */
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[3], vertex, &binary);
	if (error != 0) {
		printf("contract: FAIL the geometry module against the Xe2 vertex binary gave %d\n", error);
		return 1;
	}
	drv_xe_shader_binary_free(binary);
	hostile = *vertex;
	hostile.grf_bytes = 32U;
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[3], &hostile, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a producer with 32-byte registers gave %d for Xe2\n", error);
		return 1;
	}

	/* The same with only the channel count changed. */
	hostile = *vertex;
	hostile.simd = 8U;
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir[3], &hostile, &binary);
	if (error != EINVAL || binary != NULL) {
		printf("contract: FAIL a producer with 8 channels gave %d for Xe2\n", error);
		return 1;
	}
	drv_xe_shader_binary_free(vertex);

	/* Gen12.5: a stage it lowers compiles, any other is refused with ENOTSUP. */
	for (index = 0; index < 4; index++) {
		if (test_stage_open(names[index], argc, argv) != 0) {
			want = 0;
		} else {
			want = ENOTSUP;
		}
		error = drv_xe_shader_compile_for(&xe_eu_target_gen125, ir[index], NULL, &binary);
		if (error != want) {
			printf("contract: FAIL the %s module gave %d for Gen12.5, wanted %d\n", names[index], error, want);
			return 1;
		}
		if (error != 0) {
			if (binary != NULL) {
				printf("contract: FAIL a refused %s module left a binary\n", names[index]);
				return 1;
			}
			continue;
		}
		if (binary->grf_bytes != 32U || binary->simd != 8U) {
			printf("contract: FAIL the Gen12.5 %s binary has %u-byte registers and %u channels\n", names[index], binary->grf_bytes, binary->simd);
			return 1;
		}
		drv_xe_shader_binary_free(binary);
	}

	/* The modules are no longer needed. */
	for (index = 0; index < 4; index++) {
		drv_gpu_shader_ir_free(ir[index]);
		free(code[index]);
	}

	/* Succeeded: every promise held. */
	printf("contract: drv_xe_shader_compile_for keeps its promises\n");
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

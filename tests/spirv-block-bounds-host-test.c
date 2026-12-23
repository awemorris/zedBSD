/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the SPIR-V parser (src/drivers/gpu/compiler/spirv.c) on a
 * block read through a dynamic index whose decorations put a word past
 * the 32-bit offsets of a block: an ArrayStride of 2^31, a member
 * Offset of 0xFFFFFFF8, or one of 0xFFFFFFC0, whose last word starts at
 * 0xFFFFFFFC and ends past them.  Each such module is refused with EINVAL, and
 * every allocation of the parse is given back (the parser runs in the
 * kernel, and a module comes from a user of the device node, who may
 * send it again and again).  The same modules with the decorations glslc
 * wrote parse, and give everything back too.
 *
 * usage: spirv-block-bounds-host-test   One line per check, PASS or FAIL.
 * Build it with AddressSanitizer (tests/spirv-block-bounds-host-test.sh).
 * Nothing here is evidence about any GPU.
 */

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of parses run on each module: a leak shows as a count that grows. */
#define ROUNDS 3

/* The opcodes and decorations the patches look for. */
#define T_OP_DECORATE 71U
#define T_OP_MEMBER_DECORATE 72U
#define T_DECORATION_ARRAY_STRIDE 6U
#define T_DECORATION_OFFSET 35U

/* Which decoration a check changes. */
enum patch {
	PATCH_NONE,
	PATCH_ARRAY_STRIDE,
	PATCH_MEMBER_OFFSET
};

/* One check: a module, the decoration changed and its value, the features, and the answer. */
struct check {
	const char *name;
	const uint32_t *words;
	uint32_t count;
	enum patch patch;
	uint32_t value;
	uint32_t features;
	int error;
};

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);

static int run(const struct check *check);
static int patch_words(uint32_t *words, uint32_t count, enum patch patch, uint32_t value);

/*
 * What glslc --target-env=vulkan1.0 makes of
 *   layout(set=0, binding=0) uniform U { vec4 a[4]; } u;
 *   layout(location=0) flat in int i;
 *   layout(location=0) out vec4 o;
 *   void main() { o = u.a[i]; }
 * (ArrayStride 16, member Offset 0).
 */
static const uint32_t uniform_module[] = {
	0x07230203U, 0x00010000U, 0x000d000bU, 0x00000018U, 0x00000000U, 0x00020011U,
	0x00000001U, 0x0006000bU, 0x00000001U, 0x4c534c47U, 0x6474732eU, 0x3035342eU,
	0x00000000U, 0x0003000eU, 0x00000000U, 0x00000001U, 0x0007000fU, 0x00000004U,
	0x00000004U, 0x6e69616dU, 0x00000000U, 0x00000009U, 0x00000013U, 0x00030010U,
	0x00000004U, 0x00000007U, 0x00040047U, 0x00000009U, 0x0000001eU, 0x00000000U,
	0x00040047U, 0x0000000cU, 0x00000006U, 0x00000010U, 0x00030047U, 0x0000000dU,
	0x00000002U, 0x00050048U, 0x0000000dU, 0x00000000U, 0x00000023U, 0x00000000U,
	0x00040047U, 0x0000000fU, 0x00000021U, 0x00000000U, 0x00040047U, 0x0000000fU,
	0x00000022U, 0x00000000U, 0x00030047U, 0x00000013U, 0x0000000eU, 0x00040047U,
	0x00000013U, 0x0000001eU, 0x00000000U, 0x00020013U, 0x00000002U, 0x00030021U,
	0x00000003U, 0x00000002U, 0x00030016U, 0x00000006U, 0x00000020U, 0x00040017U,
	0x00000007U, 0x00000006U, 0x00000004U, 0x00040020U, 0x00000008U, 0x00000003U,
	0x00000007U, 0x0004003bU, 0x00000008U, 0x00000009U, 0x00000003U, 0x00040015U,
	0x0000000aU, 0x00000020U, 0x00000000U, 0x0004002bU, 0x0000000aU, 0x0000000bU,
	0x00000004U, 0x0004001cU, 0x0000000cU, 0x00000007U, 0x0000000bU, 0x0003001eU,
	0x0000000dU, 0x0000000cU, 0x00040020U, 0x0000000eU, 0x00000002U, 0x0000000dU,
	0x0004003bU, 0x0000000eU, 0x0000000fU, 0x00000002U, 0x00040015U, 0x00000010U,
	0x00000020U, 0x00000001U, 0x0004002bU, 0x00000010U, 0x00000011U, 0x00000000U,
	0x00040020U, 0x00000012U, 0x00000001U, 0x00000010U, 0x0004003bU, 0x00000012U,
	0x00000013U, 0x00000001U, 0x00040020U, 0x00000015U, 0x00000002U, 0x00000007U,
	0x00050036U, 0x00000002U, 0x00000004U, 0x00000000U, 0x00000003U, 0x000200f8U,
	0x00000005U, 0x0004003dU, 0x00000010U, 0x00000014U, 0x00000013U, 0x00060041U,
	0x00000015U, 0x00000016U, 0x0000000fU, 0x00000011U, 0x00000014U, 0x0004003dU,
	0x00000007U, 0x00000017U, 0x00000016U, 0x0003003eU, 0x00000009U, 0x00000017U,
	0x000100fdU, 0x00010038U
};

/* The same with layout(push_constant) uniform P { vec4 a[4]; } p; and o = p.a[i]. */
static const uint32_t push_module[] = {
	0x07230203U, 0x00010000U, 0x000d000bU, 0x00000018U, 0x00000000U, 0x00020011U,
	0x00000001U, 0x0006000bU, 0x00000001U, 0x4c534c47U, 0x6474732eU, 0x3035342eU,
	0x00000000U, 0x0003000eU, 0x00000000U, 0x00000001U, 0x0007000fU, 0x00000004U,
	0x00000004U, 0x6e69616dU, 0x00000000U, 0x00000009U, 0x00000013U, 0x00030010U,
	0x00000004U, 0x00000007U, 0x00040047U, 0x00000009U, 0x0000001eU, 0x00000000U,
	0x00040047U, 0x0000000cU, 0x00000006U, 0x00000010U, 0x00030047U, 0x0000000dU,
	0x00000002U, 0x00050048U, 0x0000000dU, 0x00000000U, 0x00000023U, 0x00000000U,
	0x00030047U, 0x00000013U, 0x0000000eU, 0x00040047U, 0x00000013U, 0x0000001eU,
	0x00000000U, 0x00020013U, 0x00000002U, 0x00030021U, 0x00000003U, 0x00000002U,
	0x00030016U, 0x00000006U, 0x00000020U, 0x00040017U, 0x00000007U, 0x00000006U,
	0x00000004U, 0x00040020U, 0x00000008U, 0x00000003U, 0x00000007U, 0x0004003bU,
	0x00000008U, 0x00000009U, 0x00000003U, 0x00040015U, 0x0000000aU, 0x00000020U,
	0x00000000U, 0x0004002bU, 0x0000000aU, 0x0000000bU, 0x00000004U, 0x0004001cU,
	0x0000000cU, 0x00000007U, 0x0000000bU, 0x0003001eU, 0x0000000dU, 0x0000000cU,
	0x00040020U, 0x0000000eU, 0x00000009U, 0x0000000dU, 0x0004003bU, 0x0000000eU,
	0x0000000fU, 0x00000009U, 0x00040015U, 0x00000010U, 0x00000020U, 0x00000001U,
	0x0004002bU, 0x00000010U, 0x00000011U, 0x00000000U, 0x00040020U, 0x00000012U,
	0x00000001U, 0x00000010U, 0x0004003bU, 0x00000012U, 0x00000013U, 0x00000001U,
	0x00040020U, 0x00000015U, 0x00000009U, 0x00000007U, 0x00050036U, 0x00000002U,
	0x00000004U, 0x00000000U, 0x00000003U, 0x000200f8U, 0x00000005U, 0x0004003dU,
	0x00000010U, 0x00000014U, 0x00000013U, 0x00060041U, 0x00000015U, 0x00000016U,
	0x0000000fU, 0x00000011U, 0x00000014U, 0x0004003dU, 0x00000007U, 0x00000017U,
	0x00000016U, 0x0003003eU, 0x00000009U, 0x00000017U, 0x000100fdU, 0x00010038U
};

/* The allocations the parser holds now. */
static long live_allocations;

/* The kernel's allocator, counting what is held. */
void *
kern_malloc(
	size_t size)
{
	void *pointer;

	pointer = malloc(size);
	if (pointer != NULL)
		live_allocations++;
	return pointer;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	pointer = calloc(count, size);
	if (pointer != NULL)
		live_allocations++;
	return pointer;
}

void
kern_free(
	void *pointer)
{
	if (pointer != NULL)
		live_allocations--;
	free(pointer);
}

/* Runs the checks and reports. */
int
main(void)
{
	static const struct check checks[] = {
		{ "uniform as written", uniform_module, sizeof(uniform_module) / 4U, PATCH_NONE, 0U, 0U, 0 },
		{ "uniform ArrayStride 2^31", uniform_module, sizeof(uniform_module) / 4U, PATCH_ARRAY_STRIDE, 0x80000000U, 0U, EINVAL },
		{ "uniform ArrayStride 2^31, every feature", uniform_module, sizeof(uniform_module) / 4U, PATCH_ARRAY_STRIDE, 0x80000000U,
		  0xffffffffU, EINVAL },
		{ "uniform Offset 0xFFFFFFF8", uniform_module, sizeof(uniform_module) / 4U, PATCH_MEMBER_OFFSET, 0xfffffff8U, 0U, EINVAL },
		{ "uniform Offset 0xFFFFFFF8, every feature", uniform_module, sizeof(uniform_module) / 4U, PATCH_MEMBER_OFFSET, 0xfffffff8U,
		  0xffffffffU, EINVAL },
		{ "push constant as written", push_module, sizeof(push_module) / 4U, PATCH_NONE, 0U, 0U, 0 },
		{ "push constant ArrayStride 2^31", push_module, sizeof(push_module) / 4U, PATCH_ARRAY_STRIDE, 0x80000000U, 0U, EINVAL },
		{ "push constant ArrayStride 2^31, feature 0x200000", push_module, sizeof(push_module) / 4U, PATCH_ARRAY_STRIDE, 0x80000000U,
		  0x200000U, EINVAL },
		{ "push constant ArrayStride 2^31, every feature", push_module, sizeof(push_module) / 4U, PATCH_ARRAY_STRIDE, 0x80000000U,
		  0xffffffffU, EINVAL },
		{ "push constant Offset 0xFFFFFFF8", push_module, sizeof(push_module) / 4U, PATCH_MEMBER_OFFSET, 0xfffffff8U, 0U, EINVAL },
		{ "uniform Offset 0xFFFFFFC0", uniform_module, sizeof(uniform_module) / 4U, PATCH_MEMBER_OFFSET, 0xffffffc0U, 0U, EINVAL },
		{ "uniform Offset 0xFFFFFFB0", uniform_module, sizeof(uniform_module) / 4U, PATCH_MEMBER_OFFSET, 0xffffffb0U, 0U, 0 },
		{ "push constant Offset 0xFFFFFFC0", push_module, sizeof(push_module) / 4U, PATCH_MEMBER_OFFSET, 0xffffffc0U, 0U, EINVAL }
	};
	unsigned failed;
	unsigned index;

	/* Each check. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	failed = 0U;
	for (index = 0U; index < sizeof(checks) / sizeof(checks[0]); index++) {
		if (!run(&checks[index]))
			failed++;
	}

	/* The last line. */
	if (failed != 0U) {
		printf("spirv-block-bounds-host-test: FAIL (%u)\n", failed);
		return 1;
	}
	printf("spirv-block-bounds-host-test: PASS\n");
	return 0;
}

/* Parses a check's module ROUNDS times.  Returns 1 when every answer and every count held. */
static int
run(
	const struct check *check)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	uint32_t words[256];
	int passed;
	int error;
	int round;

	/* The module with its decoration changed. */
	passed = check->count <= sizeof(words) / sizeof(words[0]);
	if (passed) {
		memcpy(words, check->words, check->count * sizeof(words[0]));
		passed = patch_words(words, check->count, check->patch, check->value);
	}

	/* Each parse answers as the check says and holds nothing after. */
	error = -1;
	for (round = 0; passed && round < ROUNDS; round++) {
		ir = NULL;
		memset(&diagnostic, 0, sizeof(diagnostic));
		error = drv_gpu_shader_parse_features(words, check->count, DRV_GPU_STAGE_FRAGMENT, check->features, &ir, &diagnostic);
		drv_gpu_shader_ir_free(ir);
		if (error != check->error || live_allocations != 0)
			passed = 0;
	}

	/* The line. */
	printf("%s %s: error %d, allocations held %ld\n", passed ? "PASS" : "FAIL", check->name, error, live_allocations);
	live_allocations = 0;
	return passed;
}

/*
 * Changes the decoration a patch names to value: the array's
 * ArrayStride, or member 0's Offset.  Returns 1 when the module had it
 * (always for PATCH_NONE), 0 when not.
 */
static int
patch_words(
	uint32_t *words,
	uint32_t count,
	enum patch patch,
	uint32_t value)
{
	uint32_t position;
	uint32_t length;
	uint32_t opcode;

	/* The module as written. */
	if (patch == PATCH_NONE)
		return 1;

	/* Each instruction after the header of 5 words. */
	for (position = 5U; position < count; position += length) {
		length = words[position] >> 16;
		opcode = words[position] & 0xffffU;
		if (length == 0U || position + length > count)
			return 0;
		if (patch == PATCH_ARRAY_STRIDE && opcode == T_OP_DECORATE && length == 4U &&
		    words[position + 2U] == T_DECORATION_ARRAY_STRIDE) {
			words[position + 3U] = value;
			return 1;
		}
		if (patch == PATCH_MEMBER_OFFSET && opcode == T_OP_MEMBER_DECORATE && length == 5U && words[position + 2U] == 0U &&
		    words[position + 3U] == T_DECORATION_OFFSET) {
			words[position + 4U] = value;
			return 1;
		}
	}

	/* The module has no such decoration. */
	return 0;
}

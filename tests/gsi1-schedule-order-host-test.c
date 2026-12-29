/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host checks for GSI1 instruction scheduling order (gsi1-schedule.c):
 *  - uniform block loads (LOAD_UBO and LOAD_UBO_INDIRECT) stay before
 *    memory writes (STORE_STORAGE, ATOMIC, IMAGE_WRITE, STORE_RAW,
 *    ATOMIC_RAW) and memory-ordering instructions (BARRIER, FENCE),
 *    including writes inside loops and skippable blocks;
 *  - uniform block loads still sink down to their first reader when no
 *    write or ordering instruction lies between;
 *  - push-constant loads (LOAD_PUSH) still sink past memory writes;
 *  - end-to-end compilation under register pressure preserves uniform
 *    load ordering before storage writes while sinking when unblocked.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/compiler/ir.h"
#include "drivers/gpu/ghci/compiler/gsi1-compile.h"
#include "drivers/gpu/ghci/compiler/gsi1-private.h"
#include "drivers/gpu/ghci/compiler/gsi1_isa.h"

/* Byte offset used to identify the tested uniform word in compiled code. */
#define TEST_UBO_OFFSET			0x100U

/* Register limit small enough to trigger gsi1_schedule_sink() via compile_sunk(). */
#define TEST_PRESSURE_REGISTERS		8U

/* Number of live filler values kept across the barrier/write to force sinking. */
#define TEST_PRESSURE_VALUES		10U

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

static void check_cond(const char *name, int ok);
static int find_op_index(const struct drv_gpu_shader_ir_inst *list, uint32_t count, enum drv_gpu_shader_ir_op op);
static int find_op_dst_index(const struct drv_gpu_shader_ir_inst *list, uint32_t count, enum drv_gpu_shader_ir_op op, uint32_t dst);
static uint32_t inst_opcode(uint32_t w0);
static uint32_t inst_funct3(uint32_t w0);
static uint32_t inst_sub(uint32_t w1);
static int32_t inst_imm_i(uint32_t w0, uint32_t w1);
static void fill_compute_ir(struct drv_gpu_shader_ir *ir, struct drv_gpu_shader_ir_uniform *uniforms, uint32_t uniform_count, struct drv_gpu_shader_ir_inst *insts, uint32_t inst_count, uint32_t value_count);
static void check_sink_stops_before(const char *name, enum drv_gpu_shader_ir_op ubo_op, enum drv_gpu_shader_ir_op blocker_op);
static void test_sink_stops_before_writes(void);
static void test_sink_stops_before_blocks(void);
static void test_sink_chain_before_write(void);
static void test_sink_moves_without_write(void);
static void test_compiled_pressure_order(void);

/* Provides zero-initialized allocations for the compiler on the host. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	/* Delegates to the host allocator. */
	return calloc(count, bytes);
}

/* Provides heap allocations for the compiler on the host. */
void *
kern_malloc(
	size_t bytes)
{
	/* Delegates to the host allocator. */
	return malloc(bytes);
}

/* Releases compiler heap allocations on the host. */
void
kern_free(
	void *pointer)
{
	/* Delegates to the host allocator. */
	free(pointer);
}

/* Copies bytes for the compiler on the host. */
void *
kern_memcpy(
	void *dst,
	const void *src,
	size_t bytes)
{
	/* Delegates to the host memcpy. */
	return memcpy(dst, src, bytes);
}

/* Fills bytes for the compiler on the host. */
void *
kern_memset(
	void *dst,
	int value,
	size_t bytes)
{
	/* Delegates to the host memset. */
	return memset(dst, value, bytes);
}

/* Records one assertion outcome. */
static void
check_cond(
	const char *name,
	int ok)
{
	g_checks++;

	/* Prints each outcome so logs pinpoint any failing case. */
	if (ok == 0) {
		printf("FAIL %s\n", name);
		g_failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

/* Finds the first instruction index with the given opcode, or -1. */
static int
find_op_index(
	const struct drv_gpu_shader_ir_inst *list,
	uint32_t count,
	enum drv_gpu_shader_ir_op op)
{
	uint32_t idx;

	for (idx = 0U; idx < count; idx++) {
		if (list[idx].op == op)
			return (int)idx;
	}
	return -1;
}

/* Finds the first instruction index matching both opcode and dst, or -1. */
static int
find_op_dst_index(
	const struct drv_gpu_shader_ir_inst *list,
	uint32_t count,
	enum drv_gpu_shader_ir_op op,
	uint32_t dst)
{
	uint32_t idx;

	for (idx = 0U; idx < count; idx++) {
		if (list[idx].op == op && list[idx].dst == dst)
			return (int)idx;
	}
	return -1;
}

/* Extracts the 7-bit major opcode from GSI1 word0. */
static uint32_t
inst_opcode(
	uint32_t w0)
{
	return w0 & 0x7fU;
}

/* Extracts the 3-bit funct3 field from GSI1 word0. */
static uint32_t
inst_funct3(
	uint32_t w0)
{
	return (w0 >> GSI1_W0_FUNCT3_SHIFT) & 0x7U;
}

/* Extracts the 5-bit sub-operation field from GSI1 word1. */
static uint32_t
inst_sub(
	uint32_t w1)
{
	return (w1 >> GSI1_W1_SUB_SHIFT) & 0x1fU;
}

/* Extracts the sign-extended 22-bit I-form immediate from GSI1 words. */
static int32_t
inst_imm_i(
	uint32_t w0,
	uint32_t w1)
{
	uint32_t low;
	uint32_t high;
	uint32_t val;

	low = (w0 >> GSI1_W0_IMM_SHIFT) & 0xfffU;
	high = (w1 >> GSI1_W1_IMM_HI_SHIFT) & 0x3ffU;
	val = low | (high << 12);
	if ((val & (1U << 21)) != 0U)
		val |= ~0x3fffffU;
	return (int32_t)val;
}

/* Populates a minimal compute IR container. */
static void
fill_compute_ir(
	struct drv_gpu_shader_ir *ir,
	struct drv_gpu_shader_ir_uniform *uniforms,
	uint32_t uniform_count,
	struct drv_gpu_shader_ir_inst *insts,
	uint32_t inst_count,
	uint32_t value_count)
{
	memset(ir, 0, sizeof(*ir));
	ir->stage = DRV_GPU_STAGE_COMPUTE;
	ir->local_size[0] = 1U;
	ir->local_size[1] = 1U;
	ir->local_size[2] = 1U;
	ir->uniforms = uniforms;
	ir->uniform_count = uniform_count;
	ir->instructions = insts;
	ir->instruction_count = inst_count;
	ir->value_count = value_count;
}

/* Checks that a uniform load stays before a given write or ordering op. */
static void
check_sink_stops_before(
	const char *name,
	enum drv_gpu_shader_ir_op ubo_op,
	enum drv_gpu_shader_ir_op blocker_op)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[16];
	struct drv_gpu_shader_ir_inst *sunk;
	uint32_t n;
	int error;
	int ubo_pos;
	int blocker_pos;
	int use_pos;
	char label[128];

	memset(uniforms, 0, sizeof(uniforms));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].offset = 0U;
	uniforms[0].size = 512U;
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_STORAGE;
	uniforms[1].binding = 1U;
	uniforms[1].size = 512U;

	memset(insts, 0, sizeof(insts));
	n = 0U;

	/* v0 = 0 (offset/coord), v1 = 42 (data), v2 = 0 (extra/coord). */
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 1U;
	insts[n].immediate = 42U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 2U;
	n++;

	/* v3 = LOAD_UBO or LOAD_UBO_INDIRECT (reads v0). */
	insts[n].op = ubo_op;
	insts[n].dst = 3U;
	insts[n].location = 0U;
	insts[n].src[0] = 0U;
	n++;

	/* v4..v7 = unrelated texel values, v8 = unrelated addend. */
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 4U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 5U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 6U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 7U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 8U;
	insts[n].immediate = 7U;
	n++;

	/* Memory write or ordering instruction between the load and its reader. */
	insts[n].op = blocker_op;
	insts[n].location = 1U;
	if (blocker_op == DRV_GPU_IR_STORE_STORAGE) {
		insts[n].src[0] = 0U;
		insts[n].src[1] = 1U;
	} else if (blocker_op == DRV_GPU_IR_ATOMIC) {
		insts[n].dst = 9U;
		insts[n].immediate = DRV_GPU_IR_ATOMIC_ADD;
		insts[n].src[0] = 0U;
		insts[n].src[1] = 1U;
	} else if (blocker_op == DRV_GPU_IR_IMAGE_WRITE) {
		insts[n].src[0] = 0U;
		insts[n].src[1] = 3U;
		insts[n].src[2] = 4U;
	} else if (blocker_op == DRV_GPU_IR_STORE_RAW) {
		insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
		insts[n].immediate = 4U;
		insts[n].src[0] = 0U;
		insts[n].src[1] = 2U;
		insts[n].src[2] = 1U;
	} else if (blocker_op == DRV_GPU_IR_ATOMIC_RAW) {
		insts[n].dst = 9U;
		insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
		insts[n].immediate = DRV_GPU_IR_ATOMIC_ADD;
		insts[n].src[0] = 0U;
		insts[n].src[1] = 2U;
		insts[n].src[2] = 1U;
	} else if (blocker_op == DRV_GPU_IR_BARRIER || blocker_op == DRV_GPU_IR_FENCE) {
		insts[n].immediate = DRV_GPU_IR_FENCE_GLOBAL;
	}
	n++;

	/* Reader v10 = v3 + v8 after the blocker. */
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 10U;
	insts[n].src[0] = 3U;
	insts[n].src[1] = 8U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 11U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	snprintf(label, sizeof(label), "%s: sink succeeds", name);
	check_cond(label, error == 0 && sunk != NULL);
	if (error != 0 || sunk == NULL)
		return;

	ubo_pos = find_op_dst_index(sunk, n, ubo_op, 3U);
	blocker_pos = find_op_index(sunk, n, blocker_op);
	use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 10U);

	snprintf(label, sizeof(label), "%s: ubo load stays before blocker", name);
	check_cond(label, ubo_pos >= 0 && blocker_pos >= 0 && use_pos >= 0 && ubo_pos < blocker_pos && blocker_pos < use_pos);

	kern_free(sunk);
}

/* Tests LOAD_UBO and LOAD_UBO_INDIRECT against all write/ordering ops. */
static void
test_sink_stops_before_writes(void)
{
	check_sink_stops_before("LOAD_UBO before STORE_STORAGE", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_STORE_STORAGE);
	check_sink_stops_before("LOAD_UBO_INDIRECT before STORE_STORAGE", DRV_GPU_IR_LOAD_UBO_INDIRECT, DRV_GPU_IR_STORE_STORAGE);
	check_sink_stops_before("LOAD_UBO before ATOMIC", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_ATOMIC);
	check_sink_stops_before("LOAD_UBO before IMAGE_WRITE", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_IMAGE_WRITE);
	check_sink_stops_before("LOAD_UBO before BARRIER", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_BARRIER);
	check_sink_stops_before("LOAD_UBO before FENCE", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_FENCE);
	check_sink_stops_before("LOAD_UBO before STORE_RAW", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_STORE_RAW);
	check_sink_stops_before("LOAD_UBO before ATOMIC_RAW", DRV_GPU_IR_LOAD_UBO, DRV_GPU_IR_ATOMIC_RAW);
}

/* Tests LOAD_UBO before writes inside a loop and inside a skippable block. */
static void
test_sink_stops_before_blocks(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[16];
	struct drv_gpu_shader_ir_inst *sunk;
	uint32_t n;
	int error;
	int ubo_pos;
	int begin_pos;
	int use_pos;

	memset(uniforms, 0, sizeof(uniforms));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].size = 512U;
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_STORAGE;
	uniforms[1].binding = 1U;
	uniforms[1].size = 512U;

	/* Case 1: write inside a loop. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_BOOL;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = 2U;
	insts[n].location = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_LOOP_BEGIN;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOOP_END;
	insts[n].src[0] = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 4U;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 3U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 5U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("loop write: sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		ubo_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_UBO, 2U);
		begin_pos = find_op_index(sunk, n, DRV_GPU_IR_LOOP_BEGIN);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 4U);
		check_cond("loop write: LOAD_UBO stays before LOOP_BEGIN",
		    ubo_pos >= 0 && begin_pos >= 0 && use_pos >= 0 && ubo_pos < begin_pos && begin_pos < use_pos);
		kern_free(sunk);
	}

	/* Case 2: write inside a skippable block. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_BOOL;
	insts[n].dst = 1U;
	insts[n].immediate = UINT32_MAX;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = 2U;
	insts[n].location = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_SKIP_BEGIN;
	insts[n].src[0] = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_SKIP_END;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 4U;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 3U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 5U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("skip write: sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		ubo_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_UBO, 2U);
		begin_pos = find_op_index(sunk, n, DRV_GPU_IR_SKIP_BEGIN);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 4U);
		check_cond("skip write: LOAD_UBO stays before SKIP_BEGIN",
		    ubo_pos >= 0 && begin_pos >= 0 && use_pos >= 0 && ubo_pos < begin_pos && begin_pos < use_pos);
		kern_free(sunk);
	}
}

/* Tests a pure chain fed by LOAD_UBO across a storage write. */
static void
test_sink_chain_before_write(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[6];
	struct drv_gpu_shader_ir_inst *sunk;
	uint32_t n;
	int error;
	int ubo_pos;
	int store_pos;
	int use_pos;

	memset(uniforms, 0, sizeof(uniforms));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].size = 512U;
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_STORAGE;
	uniforms[1].binding = 1U;
	uniforms[1].size = 512U;

	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = 1U;
	insts[n].location = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 2U;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 3U;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 0U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 4U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("chain across write: sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		ubo_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_UBO, 1U);
		store_pos = find_op_index(sunk, n, DRV_GPU_IR_STORE_STORAGE);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 3U);
		check_cond("chain across write: LOAD_UBO stays before STORE_STORAGE",
		    ubo_pos >= 0 && store_pos >= 0 && use_pos >= 0 && ubo_pos < store_pos && store_pos < use_pos);
		kern_free(sunk);
	}
}

/* Tests that uniform loads still sink when no write blocks them, and LOAD_PUSH sinks past writes. */
static void
test_sink_moves_without_write(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[6];
	struct drv_gpu_shader_ir_inst *sunk;
	uint32_t n;
	int error;
	int ubo_pos;
	int load_pos;
	int store_pos;
	int push_pos;
	int use_pos;

	memset(uniforms, 0, sizeof(uniforms));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].size = 512U;
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_STORAGE;
	uniforms[1].binding = 1U;
	uniforms[1].size = 512U;

	/* Case 1: LOAD_UBO across LOAD_STORAGE (no write) sinks to its reader. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = 1U;
	insts[n].location = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_STORAGE;
	insts[n].dst = 2U;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 3U;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 2U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 4U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("no write (LOAD_UBO): sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		load_pos = find_op_index(sunk, n, DRV_GPU_IR_LOAD_STORAGE);
		ubo_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_UBO, 1U);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 3U);
		check_cond("no write (LOAD_UBO): sinks past LOAD_STORAGE",
		    load_pos >= 0 && ubo_pos >= 0 && use_pos >= 0 && load_pos < ubo_pos && ubo_pos < use_pos);
		kern_free(sunk);
	}

	/* Case 2: LOAD_UBO_INDIRECT across LOAD_STORAGE (no write) sinks to its reader. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
	insts[n].dst = 1U;
	insts[n].location = 0U;
	insts[n].src[0] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_STORAGE;
	insts[n].dst = 2U;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 3U;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 2U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 4U);
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("no write (LOAD_UBO_INDIRECT): sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		load_pos = find_op_index(sunk, n, DRV_GPU_IR_LOAD_STORAGE);
		ubo_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_UBO_INDIRECT, 1U);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 3U);
		check_cond("no write (LOAD_UBO_INDIRECT): sinks past LOAD_STORAGE",
		    load_pos >= 0 && ubo_pos >= 0 && use_pos >= 0 && load_pos < ubo_pos && ubo_pos < use_pos);
		kern_free(sunk);
	}

	/* Case 3: LOAD_PUSH across STORE_STORAGE still sinks past the write. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_PUSH;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = 2U;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 0U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, 3U);
	ir.push_bytes = 16U;
	sunk = NULL;
	error = gsi1_schedule_sink(&ir, &sunk);
	check_cond("LOAD_PUSH across write: sink succeeds", error == 0 && sunk != NULL);
	if (error == 0 && sunk != NULL) {
		store_pos = find_op_index(sunk, n, DRV_GPU_IR_STORE_STORAGE);
		push_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_LOAD_PUSH, 1U);
		use_pos = find_op_dst_index(sunk, n, DRV_GPU_IR_IADD, 2U);
		check_cond("LOAD_PUSH across write: sinks past STORE_STORAGE",
		    store_pos >= 0 && push_pos >= 0 && use_pos >= 0 && store_pos < push_pos && push_pos < use_pos);
		kern_free(sunk);
	}
}

/* Compiles under register pressure and verifies machine instruction order. */
static void
test_compiled_pressure_order(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[48];
	struct ghci_gsi1_options options;
	struct ghci_gsi1_diagnostic diagnostic;
	struct ghci_gsi1_program *program;
	uint32_t n;
	uint32_t v;
	uint32_t k;
	uint32_t count;
	uint32_t idx;
	uint32_t w0;
	uint32_t w1;
	uint32_t op;
	uint32_t f3;
	int32_t imm;
	int ubo_lw_idx;
	int first_sw_idx;
	int storage_lw_idx;
	int error;

	memset(uniforms, 0, sizeof(uniforms));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].offset = 0U;
	uniforms[0].size = 512U;
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_STORAGE;
	uniforms[1].binding = 1U;
	uniforms[1].size = 512U;

	memset(&options, 0, sizeof(options));
	options.registers = TEST_PRESSURE_REGISTERS;
	options.unit_lanes = 64U;

	/*
	 * Case A: LOAD_UBO(0x100) before STORE_STORAGE, with enough live
	 * values to trigger compile_sunk() under 8 registers.
	 */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	v = 0U;

	/* v0 = 0 (offset), v1 = 42 (store value). */
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = v++;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = v++;
	insts[n].immediate = 42U;
	n++;

	/* v2 = LOAD_UBO at TEST_UBO_OFFSET. */
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = v++;
	insts[n].location = 0U;
	insts[n].immediate = TEST_UBO_OFFSET;
	n++;

	/* Live values v3 .. v(2 + TEST_PRESSURE_VALUES) from LOAD_UBO so register pressure forces compile_sunk(). */
	for (k = 0U; k < TEST_PRESSURE_VALUES; k++) {
		insts[n].op = DRV_GPU_IR_LOAD_UBO;
		insts[n].dst = v++;
		insts[n].location = 0U;
		insts[n].immediate = TEST_UBO_OFFSET + 4U + k * 4U;
		n++;
	}

	/* First STORE_STORAGE before v2 is read. */
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 1U;
	n++;

	/* Consume v2 and all live values after the first write, then write out. */
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = v;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 3U;
	v++;
	n++;
	for (k = 1U; k < TEST_PRESSURE_VALUES; k++) {
		insts[n].op = DRV_GPU_IR_IADD;
		insts[n].dst = v;
		insts[n].src[0] = v - 1U;
		insts[n].src[1] = 3U + k;
		v++;
		n++;
	}
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	insts[n].src[1] = v - 1U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, v);
	ir.push_bytes = TEST_PRESSURE_VALUES * 4U;

	program = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = ghci_gsi1_compile_ir(&ir, &options, &program, &diagnostic);
	check_cond("compiled pressure with write: succeeds", error == 0 && program != NULL);
	if (error == 0 && program != NULL) {
		ubo_lw_idx = -1;
		first_sw_idx = -1;
		count = program->word_count / 2U;
		for (idx = 0U; idx < count; idx++) {
			w0 = program->words[idx * 2U];
			w1 = program->words[idx * 2U + 1U];
			op = inst_opcode(w0);
			f3 = inst_funct3(w0);

			if (ubo_lw_idx < 0 && op == GSI1_OP_LOAD && f3 == GSI1_F3_LW &&
			    inst_imm_i(w0, w1) == (int32_t)TEST_UBO_OFFSET)
				ubo_lw_idx = (int)idx;
			if (first_sw_idx < 0 && op == GSI1_OP_STORE && f3 == GSI1_F3_SW &&
			    inst_sub(w1) == GSI1_SW_PLAIN)
				first_sw_idx = (int)idx;
		}
		check_cond("compiled pressure with write: UBO lw precedes first sw",
		    ubo_lw_idx >= 0 && first_sw_idx >= 0 && ubo_lw_idx < first_sw_idx);
		ghci_gsi1_program_free(program);
	}

	/*
	 * Case B: Without a write, LOAD_UBO(0x100) sinks past LOAD_STORAGE(0x040).
	 */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	v = 0U;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = v++;
	insts[n].immediate = 0x40U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].dst = v++;
	insts[n].immediate = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_UBO;
	insts[n].dst = v++;
	insts[n].location = 0U;
	insts[n].immediate = TEST_UBO_OFFSET;
	n++;
	for (k = 0U; k < TEST_PRESSURE_VALUES; k++) {
		insts[n].op = DRV_GPU_IR_LOAD_UBO;
		insts[n].dst = v++;
		insts[n].location = 0U;
		insts[n].immediate = TEST_UBO_OFFSET + 4U + k * 4U;
		n++;
	}
	insts[n].op = DRV_GPU_IR_LOAD_STORAGE;
	insts[n].dst = v++;
	insts[n].location = 1U;
	insts[n].src[0] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].dst = v;
	insts[n].src[0] = 2U;
	insts[n].src[1] = v - 1U;
	v++;
	n++;
	for (k = 0U; k < TEST_PRESSURE_VALUES; k++) {
		insts[n].op = DRV_GPU_IR_IADD;
		insts[n].dst = v;
		insts[n].src[0] = v - 1U;
		insts[n].src[1] = 3U + k;
		v++;
		n++;
	}
	insts[n].op = DRV_GPU_IR_STORE_STORAGE;
	insts[n].location = 1U;
	insts[n].src[0] = 1U;
	insts[n].src[1] = v - 1U;
	n++;

	fill_compute_ir(&ir, uniforms, 2U, insts, n, v);
	ir.push_bytes = TEST_PRESSURE_VALUES * 4U;

	program = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = ghci_gsi1_compile_ir(&ir, &options, &program, &diagnostic);
	check_cond("compiled pressure without write: succeeds", error == 0 && program != NULL);
	if (error == 0 && program != NULL) {
		ubo_lw_idx = -1;
		storage_lw_idx = -1;
		count = program->word_count / 2U;
		for (idx = 0U; idx < count; idx++) {
			w0 = program->words[idx * 2U];
			w1 = program->words[idx * 2U + 1U];
			op = inst_opcode(w0);
			f3 = inst_funct3(w0);

			if (op == GSI1_OP_LOAD && f3 == GSI1_F3_LW) {
				imm = inst_imm_i(w0, w1);
				if (ubo_lw_idx < 0 && imm == (int32_t)TEST_UBO_OFFSET)
					ubo_lw_idx = (int)idx;
				/*
				 * LOAD_STORAGE has offset in register, so its lw has imm 0
				 * after the resource base/bytes loads; track the last imm 0 lw
				 * before ubo_lw or simply confirm ubo_lw appears after the
				 * LOAD_STORAGE lowering (past the resource table lw at offset 16).
				 */
				if (storage_lw_idx < 0 && imm == 16)
					storage_lw_idx = (int)idx;
			}
		}
		check_cond("compiled pressure without write: UBO lw sinks past LOAD_STORAGE resource read",
		    ubo_lw_idx >= 0 && storage_lw_idx >= 0 && ubo_lw_idx > storage_lw_idx);
		ghci_gsi1_program_free(program);
	}
}

/* Entry point: runs all scheduling order checks and reports totals. */
int
main(void)
{
	test_sink_stops_before_writes();
	test_sink_stops_before_blocks();
	test_sink_chain_before_write();
	test_sink_moves_without_write();
	test_compiled_pressure_order();

	printf("gsi1-schedule-order-host-test: %d/%d passed, %d failed\n",
	    g_checks - g_failures, g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}

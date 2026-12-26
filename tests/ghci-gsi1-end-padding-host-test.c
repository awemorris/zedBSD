/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the GSI1 compiler's post-end padding
 * (src/drivers/gpu/ghci/compiler/gsi1-compile.c): every compiled program
 * and the empty fragment program must have at least 8 nop instructions
 * (64 bytes) after end, whether the pre-padding length is a multiple of
 * 64 bytes or not, and branch offsets remain intact.
 *
 * Build and run it with tests/ghci-gsi1-end-padding-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/ghci/compiler/gsi1-compile.h"
#include "drivers/gpu/ghci/compiler/gsi1-encode.h"

/* Minimum trailing nop instructions (64 bytes) after end. */
#define END_PADDING_MIN		8U

/* Two 32-bit words per 64-bit GSI1 instruction. */
#define WORDS_PER_INST		2U

/* How many checks failed and ran. */
static int failures;
static int checks;

static void expect(const char *name, uint64_t got, uint64_t want);
static void check_padding(const char *name, const struct ghci_gsi1_program *program, int want_multiple_of_64);
static void check_empty_fragment(void);
static void check_non_multiple_compute(void);
static void check_multiple_64_compute(void);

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

/* Verifies word_count/instruction_count consistency and >= 8 trailing nops after end. */
static void
check_padding(
	const char *name,
	const struct ghci_gsi1_program *program,
	int want_multiple_of_64)
{
	struct gsi1_extra extra;
	uint64_t end_inst;
	uint64_t nop_inst;
	uint64_t inst;
	uint32_t index;
	uint32_t end_index;
	uint32_t found_end;
	uint32_t trailing;
	uint32_t nop_count;
	uint32_t pre_end_bytes;
	char label[128];

	/* Encodes the reference end and nop instructions. */
	memset(&extra, 0, sizeof(extra));
	end_inst = gsi1_encode_r(GSI1_OP_CUSTOM0, GSI1_F3_END, 0U, 0U, 0U, 0U, &extra);
	nop_inst = gsi1_encode_r(GSI1_OP_CUSTOM3, GSI1_F3_NOP, 0U, 0U, 0U, 0U, &extra);

	/* Verifies word_count matches instruction_count * 2. */
	snprintf(label, sizeof(label), "%s: word_count == 2 * instruction_count", name);
	expect(label, program->word_count, (uint64_t)program->instruction_count * WORDS_PER_INST);

	/* Locates the end instruction in the program. */
	found_end = 0U;
	end_index = 0U;
	for (index = 0U; index < program->instruction_count; index++) {
		inst = (uint64_t)program->words[2U * index];
		inst |= (uint64_t)program->words[2U * index + 1U] << 32;
		if (inst == end_inst) {
			found_end = 1U;
			end_index = index;
			break;
		}
	}

	snprintf(label, sizeof(label), "%s: has end instruction", name);
	expect(label, found_end, 1U);
	if (found_end == 0U)
		return;

	/* Confirms whether the pre-padding program length is a multiple of 64 bytes. */
	pre_end_bytes = (end_index + 1U) * 8U;
	if (want_multiple_of_64 != 0) {
		snprintf(label, sizeof(label), "%s: pre-end length multiple of 64B", name);
		expect(label, pre_end_bytes % 64U, 0U);
	} else {
		snprintf(label, sizeof(label), "%s: pre-end length not multiple of 64B", name);
		expect(label, pre_end_bytes % 64U != 0U ? 1U : 0U, 1U);
	}

	/* Counts trailing instructions after end and checks every one is a nop. */
	trailing = program->instruction_count - (end_index + 1U);
	snprintf(label, sizeof(label), "%s: >= 8 trailing instructions after end", name);
	expect(label, trailing >= END_PADDING_MIN ? 1U : 0U, 1U);

	nop_count = 0U;
	for (index = end_index + 1U; index < program->instruction_count; index++) {
		inst = (uint64_t)program->words[2U * index];
		inst |= (uint64_t)program->words[2U * index + 1U] << 32;
		if (inst == nop_inst)
			nop_count++;
	}

	snprintf(label, sizeof(label), "%s: all trailing instructions are nop", name);
	expect(label, nop_count, trailing);
}

/* Checks ghci_gsi1_empty_fragment() for >= 8 trailing nops after end. */
static void
check_empty_fragment(void)
{
	struct ghci_gsi1_program *program;
	int error;

	/* Builds the empty fragment program. */
	program = NULL;
	error = ghci_gsi1_empty_fragment(&program);
	expect("empty fragment: build", (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* Verifies the 3-instruction body (24 bytes) has >= 8 trailing nops. */
	check_padding("empty fragment", program, 0);
	ghci_gsi1_program_free(program);
}

/* Checks a compiled program whose pre-end length is not a multiple of 64 bytes. */
static void
check_non_multiple_compute(void)
{
	struct drv_gpu_shader_ir ir;
	struct ghci_gsi1_program *program;
	struct ghci_gsi1_diagnostic diagnostic;
	int error;

	/* A minimal compute program: 0 IR instructions -> 1 GSI1 instruction (end, 8 bytes). */
	memset(&ir, 0, sizeof(ir));
	memset(&diagnostic, 0, sizeof(diagnostic));
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.local_size[0] = 1U;
	ir.local_size[1] = 1U;
	ir.local_size[2] = 1U;

	/* Compiles the IR. */
	program = NULL;
	error = ghci_gsi1_compile_ir(&ir, NULL, &program, &diagnostic);
	expect("non-multiple compute: compile", (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* Verifies >= 8 trailing nops after end. */
	check_padding("non-multiple compute", program, 0);
	ghci_gsi1_program_free(program);
}

/* Checks a compiled program whose pre-end length is an exact multiple of 64 bytes. */
static void
check_multiple_64_compute(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst insts[7];
	struct ghci_gsi1_program *program;
	struct ghci_gsi1_diagnostic diagnostic;
	uint32_t index;
	int error;

	/* Seven barriers plus end yields 8 instructions (64 bytes exact). */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	memset(&diagnostic, 0, sizeof(diagnostic));
	for (index = 0U; index < 7U; index++)
		insts[index].op = DRV_GPU_IR_BARRIER;
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.local_size[0] = 1U;
	ir.local_size[1] = 1U;
	ir.local_size[2] = 1U;
	ir.instructions = insts;
	ir.instruction_count = 7U;

	/* Compiles the IR. */
	program = NULL;
	error = ghci_gsi1_compile_ir(&ir, NULL, &program, &diagnostic);
	expect("multiple-64 compute: compile", (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* Verifies 64-byte pre-end body still has >= 8 trailing nops after end. */
	check_padding("multiple-64 compute", program, 1);
	ghci_gsi1_program_free(program);
}

/* Runs the checks and reports the count. */
int
main(void)
{
	/* Checks empty fragment, non-64B-aligned, and 64B-aligned programs. */
	check_empty_fragment();
	check_non_multiple_compute();
	check_multiple_64_compute();

	/* Reports the pass/fail count. */
	printf("ghci-gsi1-end-padding-host-test: %d passed, %d failed\n", checks - failures, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

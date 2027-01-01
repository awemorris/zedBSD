/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how many resources the shader compilers of the i915 and the
 * xe drivers take: compiles one compute SPIR-V module as the driver does,
 * checks the blocks of the push data and the sampled images the kernel
 * names, and writes the kernel; or expects the module to be refused.
 *
 * One program per driver, built from the top of the tree by
 * tests/gpu-shader-tables-host-test.sh (-DTEST_XE for the xe):
 *
 *   gpu-shader-tables GEN FILE.spv BLOCKS SAMPLERS [OUT.bin]
 *                                      GEN is 9, 11 or 12 for the i915 and 125 or 200 for the xe
 *   gpu-shader-tables GEN -refuse FILE.spv
 *
 * Nothing here is evidence about GPU execution: the script has Mesa's
 * disassembler and assembler judge the encoding of the kernel this writes.
 */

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

#include "../src/drivers/gpu/compiler/spirv.c"
#include "../src/drivers/gpu/compiler/skip.c"
#ifdef TEST_XE
#include "../src/drivers/gpu/xe/compiler/eu.c"
#include "../src/drivers/gpu/xe/compiler/compile.c"
#else
#include "../src/drivers/gpu/i915/compiler/eu.c"
#include "../src/drivers/gpu/i915/compiler/compile.c"
#endif

/* The most push data one stage is given, and the bytes of a buffer's address in it. */
#define TABLES_PUSH_LIMIT	1024U
#define TABLES_ADDRESS_BYTES	16U

/* The push data of the largest layout: every block a stage may name, the addresses packed. */
#define TABLES_FULL_BLOCKS	37U
#define TABLES_FULL_PUSH_REGS	25U

/* The binary and the parse features of the driver under test. */
#ifdef TEST_XE
typedef struct xe_shader_binary tables_binary;
#define TABLES_FEATURES		(XE_SHADER_SPIRV_FEATURES | XE_SHADER_SPIRV_FEATURES_ARRAYS)
#else
typedef struct i915_shader_binary tables_binary;
#define TABLES_FEATURES		(I915_SHADER_SPIRV_FEATURES | I915_SHADER_SPIRV_FEATURES_ARRAYS)
#endif

static int tables_refuse(const char *path, unsigned generation);
static int tables_compile(const struct drv_gpu_shader_ir *ir, unsigned generation, tables_binary **binary);
static uint32_t tables_register_bytes(const tables_binary *binary);
static int tables_check(const char *path, const tables_binary *binary, uint32_t blocks, uint32_t samplers);
static int tables_load(const char *path, struct drv_gpu_shader_ir **ir);
static int tables_write(const char *path, const tables_binary *binary);
static uint32_t *tables_read(const char *path, size_t *words);

/* Runs the mode the arguments name. */
int
main(
	int argc,
	char **argv)
{
	struct drv_gpu_shader_ir *ir;
	tables_binary *binary;
	unsigned generation;
	uint32_t blocks;
	uint32_t samplers;
	int error;

	/* A module that must be refused is its own mode. */
	if (argc == 4 && strcmp(argv[2], "-refuse") == 0) {
		generation = (unsigned)strtoul(argv[1], NULL, 10);
		error = tables_refuse(argv[3], generation);
		return error;
	}

	/* The generation, the module, the counts it must give and, at will, where the kernel goes. */
	if (argc != 5 && argc != 6) {
		fprintf(stderr, "usage: gpu-shader-tables GEN FILE.spv BLOCKS SAMPLERS [OUT.bin] | GEN -refuse FILE.spv\n");
		return 2;
	}
	generation = (unsigned)strtoul(argv[1], NULL, 10);
	blocks = (uint32_t)strtoul(argv[3], NULL, 10);
	samplers = (uint32_t)strtoul(argv[4], NULL, 10);

	/* Reads and parses the module as the driver does. */
	error = tables_load(argv[2], &ir);
	if (error != 0) {
		printf("%s: FAIL refused by the parser: %d\n", argv[2], error);
		return 1;
	}

	/* Compiles it for the generation. */
	error = tables_compile(ir, generation, &binary);
	if (error != 0) {
		printf("%s: FAIL refused by the compiler: %d\n", argv[2], error);
		return 1;
	}

	/* Checks what the kernel names and where its blocks land. */
	error = tables_check(argv[2], binary, blocks, samplers);
	if (error != 0)
		return 1;

	/* Writes the kernel's code where it was asked for. */
	if (argc == 6) {
		error = tables_write(argv[5], binary);
		if (error != 0)
			return 1;
	}

	/* Succeeded: the module compiled to the layout asked for. */
	return 0;
}

/* Expects a module to be refused with ENOTSUP, by the parser or by the compiler. */
static int
tables_refuse(
	const char *path,
	unsigned generation)
{
	struct drv_gpu_shader_ir *ir;
	tables_binary *binary;
	const char *stage;
	int error;

	/* The parser refuses what the driver does not lower. */
	stage = "parser";
	error = tables_load(path, &ir);
	if (error == 0) {
		/* What it accepts, the compiler has to refuse. */
		stage = "compiler";
		error = tables_compile(ir, generation, &binary);
	}

	/* A module that compiled was not refused. */
	if (error == 0) {
		printf("%s: FAIL accepted, but must be refused\n", path);
		return 1;
	}

	/* The refusal says the module is not supported, not that it is broken. */
	if (error != ENOTSUP) {
		printf("%s: FAIL refused by the %s with %d, not ENOTSUP\n", path, stage, error);
		return 1;
	}

	/* Succeeded: refused as expected. */
	printf("%s: refused as expected by the %s: %d\n", path, stage, error);
	return 0;
}

/* Compiles the module for a generation of the driver under test. */
static int
tables_compile(
	const struct drv_gpu_shader_ir *ir,
	unsigned generation,
	tables_binary **binary)
{
	int error;

#ifdef TEST_XE
	const struct xe_eu_target *target;

	/* Meteor Lake's instruction set, or Lunar Lake's. */
	target = &xe_eu_target_xe2;
	if (generation == 125U)
		target = &xe_eu_target_gen125;

	/* Compiles for the target, with no stage before it. */
	error = drv_xe_shader_compile_for(target, ir, NULL, binary);
#else
	/* Compiles for the generation, with no stage before it. */
	error = drv_i915_shader_compile_gen(ir, NULL, generation, binary);
#endif
	if (error != 0)
		return error;

	/* Succeeded: the kernel is made. */
	return 0;
}

/* The bytes of one general register of the kernel's generation. */
static uint32_t
tables_register_bytes(
	const tables_binary *binary)
{
#ifdef TEST_XE
	/* The xe kernels name their register size. */
	return binary->grf_bytes;
#else
	(void)binary;

	/* A register of the i915's generations is 32 bytes. */
	return 32U;
#endif
}

/*
 * Checks the counts of blocks and sampled images, and that the blocks lie
 * apart, after the push constants and inside the push data, with each
 * address packed in sixteen bytes.
 */
static int
tables_check(
	const char *path,
	const tables_binary *binary,
	uint32_t blocks,
	uint32_t samplers)
{
	uint32_t push_bytes;
	uint32_t register_bytes;
	uint32_t index;
	uint32_t other;
	uint32_t start;
	uint32_t end;
	int failed;

	/* The counts the module was written for. */
	failed = 0;
	if (binary->block_count != blocks) {
		printf("%s: FAIL %u blocks, expected %u\n", path, binary->block_count, blocks);
		failed = 1;
	}
	if (binary->sampler_count != samplers) {
		printf("%s: FAIL %u sampled images, expected %u\n", path, binary->sampler_count, samplers);
		failed = 1;
	}

	/* The push data fits what one stage is given. */
	register_bytes = tables_register_bytes(binary);
	push_bytes = binary->push_regs * register_bytes;
	if (push_bytes > TABLES_PUSH_LIMIT) {
		printf("%s: FAIL %u bytes of push data\n", path, push_bytes);
		failed = 1;
	}

	/* The largest layout packs into the registers its addresses allow. */
	if (blocks == TABLES_FULL_BLOCKS && register_bytes == 32U && binary->push_regs != TABLES_FULL_PUSH_REGS) {
		printf("%s: FAIL %u registers of push data, expected %u\n", path, binary->push_regs, TABLES_FULL_PUSH_REGS);
		failed = 1;
	}

	/* Each block in turn, against the push data and the blocks before it. */
	for (index = 0U; index < binary->block_count; index++) {
		start = binary->blocks[index].push_offset;
		end = start + binary->blocks[index].bytes;
		printf("%s: block %u set %u binding %u address %u push offset %u bytes %u\n",
		       path, index,
		       binary->blocks[index].set, binary->blocks[index].binding,
		       binary->blocks[index].address, start, binary->blocks[index].bytes);

		/* After the push constants and inside the push data. */
		if (start < binary->push_constant_bytes || end > push_bytes) {
			printf("%s: FAIL block %u lies outside the push data's blocks\n", path, index);
			failed = 1;
		}

		/* An address takes sixteen bytes on a boundary of sixteen. */
		if (binary->blocks[index].address != 0U) {
			if (binary->blocks[index].bytes != TABLES_ADDRESS_BYTES || start % TABLES_ADDRESS_BYTES != 0U) {
				printf("%s: FAIL block %u is an address that is not packed\n", path, index);
				failed = 1;
			}
		}

		/* No two blocks share a byte. */
		for (other = 0U; other < index; other++) {
			if (start >= binary->blocks[other].push_offset + binary->blocks[other].bytes)
				continue;
			if (end <= binary->blocks[other].push_offset)
				continue;
			printf("%s: FAIL blocks %u and %u overlap\n", path, other, index);
			failed = 1;
		}
	}

	/* A module with any fault fails. */
	if (failed != 0)
		return 1;

	/* Succeeded: the layout is as asked. */
	printf("%s: %u blocks, %u sampled images, %u registers of push data\n", path, binary->block_count, binary->sampler_count, binary->push_regs);
	return 0;
}

/* Reads a module and parses it as a compute shader of the driver under test. */
static int
tables_load(
	const char *path,
	struct drv_gpu_shader_ir **ir)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	uint32_t *code;
	size_t words;
	int error;

	/* Reads the module's words. */
	code = tables_read(path, &words);
	if (code == NULL) {
		printf("%s: FAIL cannot be read\n", path);
		exit(1);
	}

	/* Parses it with the features the driver asks for. */
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(code, words, DRV_GPU_STAGE_COMPUTE, TABLES_FEATURES, ir, &diagnostic);
	free(code);
	if (error != 0) {
		printf("%s: parser: %d (%s, opcode %u)\n", path, error, diagnostic.reason != NULL ? diagnostic.reason : "?", diagnostic.opcode);
		return error;
	}

	/* Succeeded: the module is parsed. */
	return 0;
}

/* Writes a kernel's code to a file. */
static int
tables_write(
	const char *path,
	const tables_binary *binary)
{
	FILE *file;
	size_t written;
	int closed;

	/* Opens the output. */
	file = fopen(path, "wb");
	if (file == NULL) {
		printf("%s: FAIL cannot be written\n", path);
		return 1;
	}

	/* Writes the code whole. */
	written = fwrite(binary->code, 1U, binary->code_bytes, file);
	closed = fclose(file);
	if (written != binary->code_bytes || closed != 0) {
		printf("%s: FAIL cannot be written\n", path);
		return 1;
	}

	/* Succeeded: the kernel is on disk. */
	return 0;
}

/* Reads a SPIR-V module into words; NULL when it cannot be read. */
static uint32_t *
tables_read(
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

	/* Takes room for the whole module. */
	code = malloc((size_t)size + 4U);
	if (code == NULL) {
		fclose(file);
		return NULL;
	}

	/* Reads it whole. */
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

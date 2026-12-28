/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the loads of fragment helper and killed lanes: the
 * GSI1 compiler (src/drivers/gpu/ghci/compiler/) takes lw.x and texf.x on
 * a device that has them (EXT_CAP_FEATURE2[26] CAP_LOAD_EXEC, the
 * capability block's word 18) and only lw and texf on one that does not,
 * and the driver reads that bit (caps.c, isa.c).
 *
 * Hand-built IR programs are compiled with load_exec 0 and 1.  The number
 * of each form each program must have is worked out from what it accesses:
 * a uniform block's word reads the block's address from the resource table
 * and then the word; a clamped access also reads the range; a storage
 * image's texel reads its extent, layers, base, layer pitch and row pitch
 * and then its word; a texel buffer's fetch reads the range and the stride
 * of its entry.  Also, the two compiles of a program must differ in
 * nothing but the .x bits.
 *
 * Build and run it with tests/ghci-load-exec-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/ghci/compiler/ghci-isa.h"
#include "drivers/gpu/ghci/compiler/gsi1-compile.h"
#include "drivers/gpu/ghci/compiler/gsi1-encode.h"
#include "drivers/gpu/ghci/ghci-regs.h"

/* The window's words: the magic, the version, BOOT_CAPS and room to spare. */
#define WINDOW_WORDS		64U

/* The most instructions and uniforms a hand-built program has. */
#define PROGRAM_MAX		128U
#define UNIFORM_MAX		4U

/* The words of the block the spill programs load, and their registers. */
#define SPILL_WORDS		16U
#define SPILL_REGISTERS		8U

/* VK_FORMAT_R32_SFLOAT, a 4-byte storage image format. */
#define FORMAT_R32_SFLOAT	100U

/*
 * One hand-built program with its tables; the IR points into it, so it
 * lives as long as the compiles of it.
 */
struct test_program {
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst inst[PROGRAM_MAX];
	struct drv_gpu_shader_ir_uniform uniform[UNIFORM_MAX];
	struct drv_gpu_shader_ir_io output[1];
};

/* The loads and fetches of a compiled program, by form. */
struct load_count {
	uint32_t lw;
	uint32_t lw_x;
	uint32_t texf;
	uint32_t texf_x;
};

/* How many checks failed and ran. */
static int failures;
static int checks;

static void expect(const char *name, uint64_t got, uint64_t want);
static void start_program(struct test_program *test, enum drv_gpu_shader_stage stage);
static struct drv_gpu_shader_ir_inst *add_inst(struct test_program *test, enum drv_gpu_shader_ir_op op, uint32_t dst);
static uint32_t add_value(struct test_program *test, uint32_t count);
static uint32_t add_constant(struct test_program *test, uint32_t bits);
static uint32_t add_uniform(struct test_program *test, uint32_t kind);
static void add_output(struct test_program *test, uint32_t value);
static struct ghci_gsi1_program *compile(const char *name, const struct test_program *test, const struct ghci_gsi1_options *options);
static void count_loads(const struct ghci_gsi1_program *program, struct load_count *count);
static void check_difference(const char *name, const struct ghci_gsi1_program *without, const struct ghci_gsi1_program *with);
static void check_program(const char *name, const struct test_program *test, const struct ghci_gsi1_options *base, const struct load_count *want_with, int clamps);
static void check_uniform(const char *name, uint32_t robust, uint32_t checked, int indirect, uint32_t want_lw, uint32_t want_lw_x, int clamps);
static void check_storage(const char *name, enum drv_gpu_shader_stage stage, int predicated, uint32_t want_lw, uint32_t want_lw_x, int clamps);
static void check_image(void);
static void check_fetch(const char *name, uint32_t shape, uint32_t want_lw_x);
static void check_sample(void);
static void build_spill(struct test_program *test, enum drv_gpu_shader_stage stage);
static void check_spill_fragment(void);
static void check_spill_compute(void);
static void check_device(const char *name, uint32_t word18, uint32_t want_load_exec);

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

/* Starts an empty program of a stage, whose fragment has one colour output. */
static void
start_program(
	struct test_program *test,
	enum drv_gpu_shader_stage stage)
{
	/* Everything empty. */
	memset(test, 0, sizeof(*test));
	test->ir.stage = stage;
	test->ir.instructions = test->inst;
	test->ir.uniforms = test->uniform;

	/* A compute program's workgroup of one. */
	if (stage == DRV_GPU_STAGE_COMPUTE) {
		test->ir.local_size[0] = 1U;
		test->ir.local_size[1] = 1U;
		test->ir.local_size[2] = 1U;
		return;
	}

	/* A fragment program's colour output. */
	test->output[0].location = 0U;
	test->output[0].components = 4U;
	test->ir.outputs = test->output;
	test->ir.output_count = 1U;
}

/* Appends one instruction and returns it for the caller to fill in. */
static struct drv_gpu_shader_ir_inst *
add_inst(
	struct test_program *test,
	enum drv_gpu_shader_ir_op op,
	uint32_t dst)
{
	struct drv_gpu_shader_ir_inst *inst;

	/* A program that does not fit is a fault of this test. */
	if (test->ir.instruction_count == PROGRAM_MAX) {
		printf("FAIL the test program is too long\n");
		exit(1);
	}

	/* The next instruction. */
	inst = &test->inst[test->ir.instruction_count];
	test->ir.instruction_count++;
	inst->op = op;
	inst->dst = dst;
	return inst;
}

/* Takes `count` new values and returns the first. */
static uint32_t
add_value(
	struct test_program *test,
	uint32_t count)
{
	uint32_t first;

	/* The next values. */
	first = test->ir.value_count;
	test->ir.value_count += count;
	return first;
}

/* Appends an integer constant and returns its value. */
static uint32_t
add_constant(
	struct test_program *test,
	uint32_t bits)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t value;

	/* The constant. */
	value = add_value(test, 1U);
	inst = add_inst(test, DRV_GPU_IR_ICONST, value);
	inst->immediate = bits;
	return value;
}

/* Appends a uniform of a kind at set 0, the binding of its index; returns its index. */
static uint32_t
add_uniform(
	struct test_program *test,
	uint32_t kind)
{
	struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t index;

	/* The next uniform, a block of 64 bytes where it is a block. */
	index = test->ir.uniform_count;
	uniform = &test->uniform[index];
	uniform->binding = index;
	uniform->kind = kind;
	uniform->size = 64U;
	uniform->format = FORMAT_R32_SFLOAT;
	test->ir.uniform_count++;
	return index;
}

/* Appends the store of a value to the first component of the first colour output. */
static void
add_output(
	struct test_program *test,
	uint32_t value)
{
	struct drv_gpu_shader_ir_inst *inst;

	/* Keeps the value read, so that its instruction is not dropped. */
	inst = add_inst(test, DRV_GPU_IR_STORE_OUTPUT, 0U);
	inst->src[0] = value;
}

/* Compiles a program, reporting a refusal; NULL when it is refused. */
static struct ghci_gsi1_program *
compile(
	const char *name,
	const struct test_program *test,
	const struct ghci_gsi1_options *options)
{
	struct ghci_gsi1_program *program;
	struct ghci_gsi1_diagnostic diagnostic;
	char label[128];
	int error;

	/* The compile. */
	memset(&diagnostic, 0, sizeof(diagnostic));
	program = NULL;
	error = ghci_gsi1_compile_ir(&test->ir, options, &program, &diagnostic);
	snprintf(label, sizeof(label), "%s: compile (%s)", name, diagnostic.reason != NULL ? diagnostic.reason : "ok");
	expect(label, (uint64_t)error, 0U);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller frees the program. */
	return program;
}

/* Counts a program's lw and texf by form. */
static void
count_loads(
	const struct ghci_gsi1_program *program,
	struct load_count *count)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t index;
	uint32_t opcode;
	uint32_t funct3;
	uint32_t funct7;
	uint32_t sub;

	/* Nothing counted yet. */
	memset(count, 0, sizeof(*count));

	/* Each instruction of the program. */
	for (index = 0U; index < program->instruction_count; index++) {
		word0 = program->words[2U * index];
		word1 = program->words[2U * index + 1U];
		opcode = word0 & 0x7fU;
		funct3 = (word0 >> GSI1_W0_FUNCT3_SHIFT) & 7U;
		funct7 = word0 >> GSI1_W0_FUNCT7_SHIFT;
		sub = (word1 >> GSI1_W1_SUB_SHIFT) & 0x1fU;

		/* lw and lw.x. */
		if (opcode == GSI1_OP_LOAD && funct3 == GSI1_F3_LW) {
			if (sub == GSI1_LD_X)
				count->lw_x++;
			else if (sub == GSI1_LD_PLAIN)
				count->lw++;
			else
				expect("an lw sub field", sub, GSI1_LD_PLAIN);
			continue;
		}

		/* texf and texf.x. */
		if (opcode == GSI1_OP_CUSTOM1 && funct3 == GSI1_F3_TEXF) {
			if ((funct7 & GSI1_TEX_F7_FETCH_X) != 0U)
				count->texf_x++;
			else
				count->texf++;
		}
	}
}

/* Checks that two compiles of a program differ in nothing but the .x bits of lw and texf. */
static void
check_difference(
	const char *name,
	const struct ghci_gsi1_program *without,
	const struct ghci_gsi1_program *with)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t differ0;
	uint32_t differ1;
	uint32_t allowed0;
	uint32_t allowed1;
	uint32_t index;
	uint32_t opcode;
	uint32_t funct3;
	uint32_t wrong;
	char label[128];

	/* The same length. */
	snprintf(label, sizeof(label), "%s: same instruction count", name);
	expect(label, with->instruction_count, without->instruction_count);
	if (with->instruction_count != without->instruction_count)
		return;

	/* Each instruction's differing bits are the .x bit of its form. */
	wrong = 0U;
	for (index = 0U; index < without->instruction_count; index++) {
		word0 = without->words[2U * index];
		word1 = without->words[2U * index + 1U];
		differ0 = word0 ^ with->words[2U * index];
		differ1 = word1 ^ with->words[2U * index + 1U];
		opcode = word0 & 0x7fU;
		funct3 = (word0 >> GSI1_W0_FUNCT3_SHIFT) & 7U;
		allowed0 = 0U;
		allowed1 = 0U;
		if (opcode == GSI1_OP_LOAD && funct3 == GSI1_F3_LW)
			allowed1 = GSI1_LD_X << GSI1_W1_SUB_SHIFT;
		if (opcode == GSI1_OP_CUSTOM1 && funct3 == GSI1_F3_TEXF)
			allowed0 = GSI1_TEX_F7_FETCH_X << GSI1_W0_FUNCT7_SHIFT;
		if ((differ0 & ~allowed0) != 0U || (differ1 & ~allowed1) != 0U)
			wrong++;
	}

	/* One count for the whole program. */
	snprintf(label, sizeof(label), "%s: only the .x bits differ", name);
	expect(label, wrong, 0U);
}

/*
 * Compiles a program without and with load_exec: the second has the forms
 * of *want_with, the first the same accesses all in the plain forms.  With
 * `clamps` the second also bounds an offset that the first does not, for
 * which it reads the buffer's range.
 */
static void
check_program(
	const char *name,
	const struct test_program *test,
	const struct ghci_gsi1_options *base,
	const struct load_count *want_with,
	int clamps)
{
	struct ghci_gsi1_options options;
	struct ghci_gsi1_program *without;
	struct ghci_gsi1_program *with;
	struct load_count count;
	char label[128];

	/* Without CAP_LOAD_EXEC: no .x form. */
	options = *base;
	options.load_exec = 0U;
	without = compile(name, test, &options);
	if (without == NULL)
		return;

	/* With it. */
	options.load_exec = 1U;
	with = compile(name, test, &options);
	if (with == NULL) {
		ghci_gsi1_program_free(without);
		return;
	}

	/* The forms of the compile without. */
	count_loads(without, &count);
	snprintf(label, sizeof(label), "%s cap 0: lw.x", name);
	expect(label, count.lw_x, 0U);
	snprintf(label, sizeof(label), "%s cap 0: texf.x", name);
	expect(label, count.texf_x, 0U);
	snprintf(label, sizeof(label), "%s cap 0: lw", name);
	expect(label, count.lw, (uint64_t)want_with->lw + want_with->lw_x - (clamps != 0 ? 1U : 0U));
	snprintf(label, sizeof(label), "%s cap 0: texf", name);
	expect(label, count.texf, (uint64_t)want_with->texf + want_with->texf_x);

	/* The forms of the compile with. */
	count_loads(with, &count);
	snprintf(label, sizeof(label), "%s cap 1: lw", name);
	expect(label, count.lw, want_with->lw);
	snprintf(label, sizeof(label), "%s cap 1: lw.x", name);
	expect(label, count.lw_x, want_with->lw_x);
	snprintf(label, sizeof(label), "%s cap 1: texf", name);
	expect(label, count.texf, want_with->texf);
	snprintf(label, sizeof(label), "%s cap 1: texf.x", name);
	expect(label, count.texf_x, want_with->texf_x);

	/* Nothing else differs, but for the clamp's instructions. */
	if (clamps == 0)
		check_difference(name, without, with);

	/* The programs are done with. */
	ghci_gsi1_program_free(with);
	ghci_gsi1_program_free(without);
}

/* A fragment program that reads one word of a uniform block, at a constant offset or at a value. */
static void
check_uniform(
	const char *name,
	uint32_t robust,
	uint32_t checked,
	int indirect,
	uint32_t want_lw,
	uint32_t want_lw_x,
	int clamps)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct load_count want;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t block;
	uint32_t index;
	uint32_t word;

	/* The block and the word read from it. */
	start_program(&test, DRV_GPU_STAGE_FRAGMENT);
	block = add_uniform(&test, DRV_GPU_IR_UNIFORM_BLOCK);
	index = 0U;
	if (indirect != 0)
		index = add_constant(&test, 16U);
	word = add_value(&test, 1U);
	if (indirect != 0) {
		inst = add_inst(&test, DRV_GPU_IR_LOAD_UBO_INDIRECT, word);
		inst->src[0] = index;
	} else {
		inst = add_inst(&test, DRV_GPU_IR_LOAD_UBO, word);
	}
	inst->location = block;
	inst->immediate = 4U;
	add_output(&test, word);

	/* The device and the pipeline's choices. */
	memset(&options, 0, sizeof(options));
	options.robust_buffer_access = robust;
	options.checked_uniforms = checked;
	memset(&want, 0, sizeof(want));
	want.lw = want_lw;
	want.lw_x = want_lw_x;
	check_program(name, &test, &options, &want, clamps);
}

/* A program that loads a word of a storage buffer, predicated or not, and keeps it. */
static void
check_storage(
	const char *name,
	enum drv_gpu_shader_stage stage,
	int predicated,
	uint32_t want_lw,
	uint32_t want_lw_x,
	int clamps)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct load_count want;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t buffer;
	uint32_t offset;
	uint32_t predicate;
	uint32_t word;

	/* The buffer, the offset and the predicate. */
	start_program(&test, stage);
	buffer = add_uniform(&test, DRV_GPU_IR_UNIFORM_STORAGE);
	offset = add_constant(&test, 8U);
	predicate = add_constant(&test, UINT32_MAX);
	word = add_value(&test, 1U);
	inst = add_inst(&test, DRV_GPU_IR_LOAD_STORAGE, word);
	inst->location = buffer;
	inst->src[0] = offset;
	if (predicated != 0) {
		inst->component = 1U;
		inst->src[1] = predicate;
	}

	/* A fragment exports the word; a compute program stores it back. */
	if (stage == DRV_GPU_STAGE_FRAGMENT) {
		add_output(&test, word);
	} else {
		inst = add_inst(&test, DRV_GPU_IR_STORE_STORAGE, 0U);
		inst->location = buffer;
		inst->src[0] = offset;
		inst->src[1] = word;
	}

	/* A device with no robustness. */
	memset(&options, 0, sizeof(options));
	memset(&want, 0, sizeof(want));
	want.lw = want_lw;
	want.lw_x = want_lw_x;
	check_program(name, &test, &options, &want, clamps);
}

/* A fragment program that reads a texel of a storage image. */
static void
check_image(void)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct load_count want;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t image;
	uint32_t x;
	uint32_t texel;

	/* The image, the coordinates (x, y, layer) in a row, and the read. */
	start_program(&test, DRV_GPU_STAGE_FRAGMENT);
	image = add_uniform(&test, DRV_GPU_IR_UNIFORM_STORAGE_IMAGE);
	x = add_constant(&test, 1U);
	add_constant(&test, 2U);
	add_constant(&test, 0U);
	texel = add_value(&test, 4U);
	inst = add_inst(&test, DRV_GPU_IR_IMAGE_READ, texel);
	inst->location = image;
	inst->src[0] = x;
	inst->src[1] = 3U;
	add_output(&test, texel);

	/* Extent, layers, base, layer pitch, row pitch and the texel's one word. */
	memset(&options, 0, sizeof(options));
	memset(&want, 0, sizeof(want));
	want.lw_x = 6U;
	check_program("storage image read", &test, &options, &want, 0);
}

/* A fragment program that fetches a texel: of a 2D image, or of a uniform texel buffer. */
static void
check_fetch(
	const char *name,
	uint32_t shape,
	uint32_t want_lw_x)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct load_count want;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t u;
	uint32_t texel;

	/* The image and the message u, v, level (a buffer reads u alone). */
	start_program(&test, DRV_GPU_STAGE_FRAGMENT);
	add_uniform(&test, DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE);
	u = add_constant(&test, 3U);
	add_constant(&test, 4U);
	add_constant(&test, 0U);
	texel = add_value(&test, 4U);
	inst = add_inst(&test, DRV_GPU_IR_TEXTURE, texel);
	inst->component = DRV_GPU_IR_TEXTURE_LD;
	inst->src[0] = u;
	inst->src[1] = 3U;
	inst->image_shape = shape;
	add_output(&test, texel);

	/* One texf, and the entry words a buffer reads. */
	memset(&options, 0, sizeof(options));
	memset(&want, 0, sizeof(want));
	want.lw_x = want_lw_x;
	want.texf_x = 1U;
	check_program(name, &test, &options, &want, 0);
}

/* A fragment program that samples with an implicit level: nothing of it changes. */
static void
check_sample(void)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct load_count want;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t u;
	uint32_t texel;

	/* The image and the message u, v. */
	start_program(&test, DRV_GPU_STAGE_FRAGMENT);
	add_uniform(&test, DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE);
	u = add_constant(&test, 0x3f000000U);
	add_constant(&test, 0x3f000000U);
	texel = add_value(&test, 4U);
	inst = add_inst(&test, DRV_GPU_IR_TEXTURE, texel);
	inst->component = DRV_GPU_IR_TEXTURE_SAMPLE;
	inst->src[0] = u;
	inst->src[1] = 2U;
	add_output(&test, texel);

	/* No load and no texf. */
	memset(&options, 0, sizeof(options));
	memset(&want, 0, sizeof(want));
	check_program("implicit sample", &test, &options, &want, 0);
}

/*
 * Builds a program whose values do not fit its registers: SPILL_WORDS
 * words of a uniform block, all summed, and then all summed again, so
 * that every one of them is live at once.
 */
static void
build_spill(
	struct test_program *test,
	enum drv_gpu_shader_stage stage)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t block;
	uint32_t buffer;
	uint32_t offset;
	uint32_t word[SPILL_WORDS];
	uint32_t sum;
	uint32_t next;
	uint32_t pass;
	uint32_t index;

	/* The block's words. */
	start_program(test, stage);
	block = add_uniform(test, DRV_GPU_IR_UNIFORM_BLOCK);
	for (index = 0U; index < SPILL_WORDS; index++) {
		word[index] = add_value(test, 1U);
		inst = add_inst(test, DRV_GPU_IR_LOAD_UBO, word[index]);
		inst->location = block;
		inst->immediate = 4U * index;
	}

	/* Two sums over all of them. */
	sum = word[0];
	for (pass = 0U; pass < 2U; pass++) {
		for (index = 0U; index < SPILL_WORDS; index++) {
			next = add_value(test, 1U);
			inst = add_inst(test, DRV_GPU_IR_IADD, next);
			inst->src[0] = sum;
			inst->src[1] = word[index];
			sum = next;
		}
	}

	/* A fragment exports the sum; a compute program stores it. */
	if (stage == DRV_GPU_STAGE_FRAGMENT) {
		add_output(test, sum);
		return;
	}
	buffer = add_uniform(test, DRV_GPU_IR_UNIFORM_STORAGE);
	offset = add_constant(test, 0U);
	inst = add_inst(test, DRV_GPU_IR_STORE_STORAGE, 0U);
	inst->location = buffer;
	inst->src[0] = offset;
	inst->src[1] = sum;
}

/*
 * A fragment program that spills: with load_exec every lw of it is lw.x,
 * the driver's table word that gives the scratch address included, and the
 * reloads are among them.
 */
static void
check_spill_fragment(void)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct ghci_gsi1_program *without;
	struct ghci_gsi1_program *with;
	struct load_count before;
	struct load_count after;
	uint32_t fixed;

	/* The program in few registers, without and with load_exec. */
	build_spill(&test, DRV_GPU_STAGE_FRAGMENT);
	memset(&options, 0, sizeof(options));
	options.registers = SPILL_REGISTERS;
	without = compile("fragment spill", &test, &options);
	options.load_exec = 1U;
	with = compile("fragment spill", &test, &options);
	if (without == NULL || with == NULL) {
		ghci_gsi1_program_free(without);
		ghci_gsi1_program_free(with);
		return;
	}

	/* The loads of the block (its address and the word each) and the scratch address: the rest are reloads. */
	fixed = 2U * SPILL_WORDS + 1U;
	count_loads(without, &before);
	count_loads(with, &after);
	expect("fragment spill: spills", with->scratch_bytes != 0U ? 1U : 0U, 1U);
	expect("fragment spill cap 0: lw.x", before.lw_x, 0U);
	expect("fragment spill cap 1: lw", after.lw, 0U);
	expect("fragment spill cap 1: reloads", after.lw_x > fixed ? 1U : 0U, 1U);
	expect("fragment spill: same loads", before.lw, after.lw_x);
	check_difference("fragment spill", without, with);

	/* The programs are done with. */
	ghci_gsi1_program_free(with);
	ghci_gsi1_program_free(without);
}

/*
 * A compute program that spills: with load_exec its reloads are lw.x, and
 * its other loads (the block's addresses and words, the scratch address,
 * the stored buffer's address) stay lw.
 */
static void
check_spill_compute(void)
{
	static struct test_program test;
	struct ghci_gsi1_options options;
	struct ghci_gsi1_program *without;
	struct ghci_gsi1_program *with;
	struct load_count before;
	struct load_count after;
	uint32_t fixed;

	/* The program in few registers, without and with load_exec. */
	build_spill(&test, DRV_GPU_STAGE_COMPUTE);
	memset(&options, 0, sizeof(options));
	options.registers = SPILL_REGISTERS;
	without = compile("compute spill", &test, &options);
	options.load_exec = 1U;
	with = compile("compute spill", &test, &options);
	if (without == NULL || with == NULL) {
		ghci_gsi1_program_free(without);
		ghci_gsi1_program_free(with);
		return;
	}

	/* Its other loads: as the fragment's, and the stored buffer's address. */
	fixed = 2U * SPILL_WORDS + 2U;
	count_loads(without, &before);
	count_loads(with, &after);
	expect("compute spill: spills", with->scratch_bytes != 0U ? 1U : 0U, 1U);
	expect("compute spill cap 0: lw.x", before.lw_x, 0U);
	expect("compute spill cap 1: lw", after.lw, fixed);
	expect("compute spill cap 1: reloads are lw.x", after.lw_x != 0U ? 1U : 0U, 1U);
	expect("compute spill: same loads", before.lw, (uint64_t)after.lw + after.lw_x);
	check_difference("compute spill", without, with);

	/* The programs are done with. */
	ghci_gsi1_program_free(with);
	ghci_gsi1_program_free(without);
}

/*
 * Decodes a device whose capability block has word 18 as given, and checks
 * the load_exec of the options it gives every compile.
 */
static void
check_device(
	const char *name,
	uint32_t word18,
	uint32_t want_load_exec)
{
	uint32_t window[WINDOW_WORDS] = { 0 };
	uint32_t words[GHCI_CAPS_HEADER_DWORDS] = { 0 };
	struct ghci_caps caps;
	struct ghci_gsi1_options options;
	char label[128];
	int error;

	/* The window of a GHCI 1.1 GPU whose addresses are 32 and 40 bits. */
	window[GHCI_REG_MAGIC / 4U] = GHCI_MAGIC_VALUE;
	window[GHCI_REG_VERSION / 4U] = (GHCI_VERSION_MAJOR << GHCI_VERSION_MAJOR_SHIFT) | 1U;
	window[GHCI_REG_BOOT_CAPS / 4U] = (GHCI_VA_ENC_32 << GHCI_BOOT_VA_BITS_SHIFT) | (GHCI_PA_ENC_40 << GHCI_BOOT_PA_BITS_SHIFT);

	/* A block of the header words alone, with one shader unit. */
	words[GHCI_CAPS_WORD_ID] = GHCI_CAPS_ID_VALUE;
	words[GHCI_CAPS_WORD_INFO] = 1U | (GHCI_CAPS_HEADER_DWORDS << GHCI_CAPS_DWORDS_SHIFT);
	words[GHCI_CAPS_WORD_DEVICE_CAPS] = 1U << GHCI_CAP_NUM_SU_SHIFT;
	words[GHCI_CAPS_WORD_FEATURE] = GHCI_VA_ENC_32 | (GHCI_PA_ENC_40 << GHCI_FEATURE_PA_BITS_SHIFT);
	words[GHCI_CAPS_WORD_RESIDENT_WARPS] = 4U | (63U << 16);
	words[GHCI_CAPS_WORD_FEATURE2] = word18;
	words[GHCI_CAPS_WORD_FMT_FIRST] = GHCI_CAPS_HEADER_DWORDS;

	/* Both decoders must accept the device. */
	error = ghci_caps_boot(window, &caps);
	if (error == 0)
		error = ghci_caps_block(words, GHCI_CAPS_HEADER_DWORDS, &caps);
	snprintf(label, sizeof(label), "%s: decode", name);
	expect(label, (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* The options the device gives a compile. */
	ghci_isa_options(&caps, &options);
	snprintf(label, sizeof(label), "%s: load_exec", name);
	expect(label, options.load_exec, want_load_exec);
}

/* Runs the checks and reports the count. */
int
main(void)
{
	/*
	 * Uniform blocks in a fragment program: a constant offset reads the
	 * block's address and the word; a clamp also reads the range.  An
	 * indirect word is clamped when the helper lanes load it.
	 */
	check_uniform("uniform constant", 0U, 0U, 0, 0U, 2U, 0);
	check_uniform("uniform constant robust", 1U, 0U, 0, 0U, 3U, 0);
	check_uniform("uniform constant checked", 1U, 1U, 0, 0U, 2U, 0);
	check_uniform("uniform indirect", 0U, 0U, 1, 0U, 3U, 1);
	check_uniform("uniform indirect robust", 1U, 0U, 1, 0U, 3U, 0);
	check_uniform("uniform indirect checked", 1U, 1U, 1, 0U, 3U, 0);

	/*
	 * Storage buffers: a fragment's unpredicated load is clamped (range,
	 * address, word), a predicated one when the helper lanes load it; a compute
	 * program's loads and its store's address are lw.
	 */
	check_storage("fragment storage", DRV_GPU_STAGE_FRAGMENT, 0, 0U, 3U, 0);
	check_storage("fragment storage predicated", DRV_GPU_STAGE_FRAGMENT, 1, 0U, 3U, 1);
	check_storage("compute storage predicated", DRV_GPU_STAGE_COMPUTE, 1, 3U, 0U, 0);

	/* Images and texture fetches. */
	check_image();
	check_fetch("fetch 2D", DRV_GPU_IR_IMAGE_2D, 0U);
	check_fetch("fetch texel buffer", DRV_GPU_IR_IMAGE_BUFFER, 2U);
	check_sample();

	/* Spills. */
	check_spill_fragment();
	check_spill_compute();

	/* The capability: word 18 [26] alone turns the .x forms on. */
	check_device("word 18 zero", 0U, 0U);
	check_device("word 18 bit 26", 1U << 26, 1U);
	check_device("word 18 bits but 26", ~(1U << 26), 0U);

	/* Reports the pass/fail count. */
	printf("ghci-load-exec-host-test: %d passed, %d failed\n", checks - failures, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

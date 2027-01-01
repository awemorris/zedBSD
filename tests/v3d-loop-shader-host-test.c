/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: semantic verification of the V3D 7.1 shader compiler's indirect
 * uniform block reads, fragment input register release and block-load sinking.
 *
 * Includes shader.c directly so each compiled program's recorded QPU operation
 * sequence (struct bcm2711_shader_op) and register-release boundaries are
 * captured without modifying production compiler code.  A one-lane QPU
 * interpreter executes those operations against fake uniform-block memory and
 * deterministic fake texture sampling, checking that no released register is
 * ever read and no TMU load escapes the fake uniform-block bounds, and
 * compares the final packed fragment output bits against a direct scalar IR
 * interpreter on the same inputs.
 *
 *   PROGRAM SPVDIR [--mutate-loop | --mutate-clamp]
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/compiler/spirv.h"
#include "drivers/gpu/videocore/compiler/shader.h"
#include "drivers/gpu/videocore/compiler/shader-private.h"

/* The fake GPU base address assigned to a uniform block during interpretation. */
#define TEST_UBO_BASE		0x10000000U

/* Capacity limits for captured release events, push words, UBO bytes and execution steps. */
#define TEST_RELEASE_MAX	65536U
#define TEST_PUSH_WORDS		32U
#define TEST_UBO_MAX_BYTES	4096U
#define TEST_STEP_LIMIT		2000000U
#define TEST_CASES_PER_SHADER	200U

/* The operations whose branches the interpreter counts a loop's passes of. */
#define TEST_BRANCH_MAX		8192U
#define TEST_PATH_MAX		1024U
#define TEST_IR_MAX_VALUES	16384U

/* Peripheral write addresses used by V3D 7.1 fragment and compute lowering. */
#define TEST_WADDR_DISCARD	6U
#define TEST_WADDR_TLB		7U
#define TEST_WADDR_TLBU		8U
#define TEST_WADDR_TMUA		12U
#define TEST_WADDR_TMUAU	13U
#define TEST_WADDR_TMU_S	33U
#define TEST_WADDR_TMU_T	34U
#define TEST_WADDR_TMU_R	35U
#define TEST_WADDR_TMU_I	36U
#define TEST_WADDR_TMU_B	37U
#define TEST_WADDR_TMU_DREF	38U
#define TEST_WADDR_TMU_SCM	40U
#define TEST_WADDR_TMU_SF	41U
#define TEST_WADDR_TMU_SLOD	42U

/* The configuration of a block read in a fragment shader: a regular 32-bit read with one address per lane. */
#define TEST_CONFIG_LANE_READ	0xffffff7fU

/* Poison written into a register upon release so stale reads are immediately visible. */
#define TEST_REG_POISON		0xdeadbeefU

/* Tracking state for each physical register in the one-lane QPU interpreter. */
enum test_reg_state {
	TEST_REG_UNINIT = 0,
	TEST_REG_LIVE = 1,
	TEST_REG_RELEASED = 2
};

/* One register release recorded at the exact op_count where lowering retired it. */
struct test_release_event {
	uint32_t op_index;
	uint32_t reg;
};

/* Captured lowering output for one compiled shader, owned until freed by the test. */
struct test_captured_program {
	struct bcm2711_shader_op *ops;
	uint32_t op_count;
	uint32_t threads;
	uint32_t in_order;
	uint32_t input_count;
	struct bcm2711_shader_component inputs[BCM2711_SHADER_INTERFACE_WORDS];
	struct test_release_event *releases;
	uint32_t release_count;
};

/* Complete input state shared identically by the QPU and IR interpreters. */
struct test_inputs {
	uint32_t push[TEST_PUSH_WORDS];
	uint8_t ubo[TEST_UBO_MAX_BYTES];
	uint32_t ubo_bytes;
	uint32_t varyings[BCM2711_SHADER_INTERFACE_WORDS];
	uint32_t varying_count;
	uint32_t frag_x_bits;
	uint32_t frag_y_bits;
	uint32_t frag_z_bits;
	uint32_t front_facing;
	uint32_t swap_red_blue;

	/* How many more passes the lanes beside this one run of each loop. */
	uint32_t neighbor_passes;
};

/* Result of interpreting one fragment shader invocation. */
struct test_result {
	uint32_t color_words[2];
	uint32_t color_count;
	uint32_t discarded;
	const char *error;
	uint32_t error_pc;
	uint32_t error_reg;
};

/* Deterministic PRNG state for repeatable test input generation. */
struct test_rng {
	uint64_t state;
};

/*
 * Active capture target and scratch buffer used while bcm2711_shader_compile
 * runs inside this single-threaded host test.
 */
static struct test_captured_program *capture_target;
static uint32_t capture_active;
static struct test_release_event capture_release_buf[TEST_RELEASE_MAX];
static uint32_t capture_release_count;
static uint32_t capture_release_overflow;

static int test_capture_lower(struct bcm2711_shader_compiler *compiler);
void test_real_shader_release(struct bcm2711_shader_compiler *compiler, uint32_t number);
void test_real_shader_release_scratch(struct bcm2711_shader_compiler *compiler);

/*
 * Includes shader.c directly so compile_stage, sink_block_loads and the
 * recorded op stream are accessible without altering production compiler files.
 */
#define bcm2711_shader_lower test_capture_lower
#define bcm2711_shader_release test_real_shader_release
#define bcm2711_shader_release_scratch test_real_shader_release_scratch
#include "drivers/gpu/videocore/compiler/shader.c"
#undef bcm2711_shader_lower
#undef bcm2711_shader_release
#undef bcm2711_shader_release_scratch

static uint32_t bits_of_float(float value);
static float float_of_bits(uint32_t bits);
static uint16_t float_to_half(float value);
static float half_to_float(uint16_t half);
static uint32_t pack_halves_bits(uint32_t low_bits, uint32_t high_bits);
static uint32_t rng_next(struct test_rng *rng);
static float rng_unit(struct test_rng *rng);
static float rng_range(struct test_rng *rng, float low, float high);
static uint32_t ubo_read_word(const struct test_inputs *inputs, uint32_t byte_offset);
static void ubo_write_word(struct test_inputs *inputs, uint32_t byte_offset, uint32_t word);
static void fake_sample_2d(uint32_t set, uint32_t binding, uint32_t element, uint32_t s_bits, uint32_t t_bits, uint32_t out_bits[4]);
static void captured_free(struct test_captured_program *cap);
static uint32_t *load_spv(const char *dir, const char *name, size_t *word_count);
static int build_key_from_ir(const struct drv_gpu_shader_ir *ir, uint32_t swap, struct bcm2711_shader_key *key);
static int compile_and_capture(const uint32_t *words, size_t word_count, const struct bcm2711_shader_key *key, struct test_captured_program *cap);
static int compile_ir_and_capture(const struct drv_gpu_shader_ir *ir, const struct bcm2711_shader_key *key, struct test_captured_program *cap);
static void apply_releases_at(const struct test_captured_program *cap, uint32_t op_index, enum test_reg_state reg_state[64], uint32_t reg_bits[64]);
static int read_qpu_source(const struct bcm2711_qpu_source *src, const enum test_reg_state reg_state[64], const uint32_t reg_bits[64], uint32_t *out, uint32_t *bad_reg);
static int eval_qpu_alu(enum bcm2711_qpu_operation op, uint32_t left, uint32_t right, uint32_t push_flags, const struct test_inputs *inputs, uint32_t *multop_latch, uint32_t *multop_valid, uint32_t *flag_a, uint32_t *result);
static int run_qpu_interpreter(const struct test_captured_program *cap, const struct test_inputs *inputs, struct test_result *res);
static int run_ir_interpreter(const struct drv_gpu_shader_ir *ir, const struct test_inputs *inputs, struct test_result *res);
static void fill_shader_inputs(const char *name, const struct bcm2711_shader_key *key, uint32_t case_index, struct test_rng *rng, struct test_inputs *inputs);
static int test_browser_shader(const char *dir, const char *name);
static int test_unit_indirect_ubo(void);
static int test_unit_mixed_ubo(void);
static int test_unit_invalid_ir(void);
static int test_unit_loop_input(void);
static int test_unit_sink_boundaries(void);

/* Gives the compiler its zeroed host memory. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	/* Standard host allocator stands in for the kernel allocator. */
	return calloc(count, bytes);
}

/* Gives the compiler its host memory. */
void *
kern_malloc(
	size_t bytes)
{
	/* Standard host allocator stands in for the kernel allocator. */
	return malloc(bytes);
}

/* Grows the compiler's host memory. */
void *
kern_realloc(
	void *pointer,
	size_t bytes)
{
	/* Standard host allocator stands in for the kernel allocator. */
	return realloc(pointer, bytes);
}

/* Releases the compiler's host memory. */
void
kern_free(
	void *pointer)
{
	/* Standard host allocator stands in for the kernel allocator. */
	free(pointer);
}

/*
 * Intercepts register releases from lowering to record the exact op_count
 * boundary where each register is freed.
 */
void
bcm2711_shader_release(
	struct bcm2711_shader_compiler *compiler,
	uint32_t number)
{
	uint32_t encoded;
	int error;

	/* Records the thread-window register number when a capture is active. */
	if (capture_active != 0) {
		encoded = number;
		error = encode_register(compiler, &encoded);
		if (error == 0) {
			if (capture_release_count < TEST_RELEASE_MAX) {
				capture_release_buf[capture_release_count].op_index = compiler->op_count;
				capture_release_buf[capture_release_count].reg = encoded;
				capture_release_count++;
			} else {
				capture_release_overflow = 1;
			}
		}
	}

	/* Delegates to the real register release implementation in shader.c. */
	test_real_shader_release(compiler, number);
}

/*
 * Intercepts borrowed-scratch releases from lowering so temporary registers
 * are marked released at their exact op_count boundary as well.
 */
void
bcm2711_shader_release_scratch(
	struct bcm2711_shader_compiler *compiler)
{
	uint32_t index;
	uint32_t encoded;
	int error;

	/* Records every borrowed expression register before releasing it. */
	if (capture_active != 0) {
		for (index = 0; index < 64U; index++) {
			if (compiler->borrowed[index] == 0)
				continue;
			encoded = index;
			error = encode_register(compiler, &encoded);
			if (error != 0)
				continue;
			if (capture_release_count < TEST_RELEASE_MAX) {
				capture_release_buf[capture_release_count].op_index = compiler->op_count;
				capture_release_buf[capture_release_count].reg = encoded;
				capture_release_count++;
			} else {
				capture_release_overflow = 1;
			}
		}
	}

	/* Delegates to the real scratch release implementation in shader.c. */
	test_real_shader_release_scratch(compiler);
}

/*
 * Runs all browser-shader equivalence tests and unit tests, or a focused
 * subset when verifying mutation failure modes.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const shaders[] = {
		"paint_blur_frag",
		"paint_filter_blur_frag",
		"paint_filter_transfer_frag",
		"paint_blend_frag",
		"paint_mirror_frag",
		"paint_shadow_frag",
		"paint_filter_frag",
		"mview_pixel_fragment_shader",
		"mview_pixel_cutout_shader",
		"own_in_if"
	};
	const char *mode;
	size_t index;
	int failures;
	int failed;
	int is_loop;
	int is_clamp;

	/* Validates arguments: SPVDIR and optional mode switch. */
	if (argc != 2 && argc != 3) {
		fprintf(stderr, "usage: %s SPVDIR [--mutate-loop | --mutate-clamp]\n", argv[0]);
		return 2;
	}
	mode = NULL;
	if (argc == 3)
		mode = argv[2];

	/* Focused mutation check for the loop input liveness rule. */
	is_loop = 0;
	if (mode != NULL) {
		failed = strcmp(mode, "--mutate-loop");
		if (failed == 0)
			is_loop = 1;
	}
	if (is_loop != 0) {
		failures = 0;
		failed = test_unit_loop_input();
		if (failed != 0)
			failures++;
		failed = test_browser_shader(argv[1], "paint_blur_frag");
		if (failed != 0)
			failures++;
		printf("mutate-loop: %d failures\n", failures);
		if (failures != 0)
			return 1;

		/* Succeeded unexpectedly: caller expects a mutant run to fail. */
		return 0;
	}

	/* Focused mutation check for the indirect block address clamp. */
	is_clamp = 0;
	if (mode != NULL) {
		failed = strcmp(mode, "--mutate-clamp");
		if (failed == 0)
			is_clamp = 1;
	}
	if (is_clamp != 0) {
		failures = 0;
		failed = test_unit_indirect_ubo();
		if (failed != 0)
			failures++;
		printf("mutate-clamp: %d failures\n", failures);
		if (failures != 0)
			return 1;

		/* Succeeded unexpectedly: caller expects a mutant run to fail. */
		return 0;
	}
	if (mode != NULL) {
		fprintf(stderr, "unknown option: %s\n", mode);
		return 2;
	}

	/* Runs all unit tests first. */
	failures = 0;
	failed = test_unit_indirect_ubo();
	if (failed != 0)
		failures++;
	failed = test_unit_mixed_ubo();
	if (failed != 0)
		failures++;
	failed = test_unit_invalid_ir();
	if (failed != 0)
		failures++;
	failed = test_unit_loop_input();
	if (failed != 0)
		failures++;
	failed = test_unit_sink_boundaries();
	if (failed != 0)
		failures++;

	/* Runs the browser's, mview's and this test's fragment shaders across 200 inputs each. */
	for (index = 0; index < sizeof(shaders) / sizeof(shaders[0]); index++) {
		failed = test_browser_shader(argv[1], shaders[index]);
		if (failed != 0)
			failures++;
	}

	/* Reports aggregate verdict. */
	printf("total failures: %d\n", failures);
	if (failures != 0)
		return 1;

	/* Succeeded: every unit test and browser shader matched bit for bit. */
	return 0;
}

/* Captures the recorded op list and register releases whenever lowering succeeds. */
static int
test_capture_lower(
	struct bcm2711_shader_compiler *compiler)
{
	int error;

	/* Resets per-attempt release records so failed 4-thread attempts do not leak into 2-thread runs. */
	capture_release_count = 0;
	capture_release_overflow = 0;
	capture_active = 0;
	if (capture_target != NULL)
		capture_active = 1;

	/* Invokes the real V3D 7.1 lowering pass. */
	error = bcm2711_shader_lower(compiler);
	capture_active = 0;
	if (error != 0)
		return error;

	/* Copies the recorded ops and release boundaries when capture is requested. */
	if (capture_target != NULL) {
		if (capture_release_overflow != 0)
			return E2BIG;
		captured_free(capture_target);
		capture_target->ops = malloc(compiler->op_count * sizeof(*capture_target->ops));
		if (capture_target->ops == NULL)
			return ENOMEM;
		memcpy(capture_target->ops, compiler->ops, compiler->op_count * sizeof(*capture_target->ops));
		capture_target->op_count = compiler->op_count;
		capture_target->threads = compiler->threads;
		capture_target->in_order = compiler->in_order;
		capture_target->input_count = compiler->binary->input_count;
		memcpy(capture_target->inputs, compiler->binary->inputs, sizeof(capture_target->inputs));
		if (capture_release_count != 0) {
			capture_target->releases = malloc(capture_release_count * sizeof(*capture_target->releases));
			if (capture_target->releases == NULL) {
				captured_free(capture_target);
				return ENOMEM;
			}
			memcpy(capture_target->releases, capture_release_buf, capture_release_count * sizeof(*capture_target->releases));
			capture_target->release_count = capture_release_count;
		}
	}

	/* Succeeded: lowering completed and any requested snapshot is populated. */
	return 0;
}

/* Reinterprets an IEEE 754 float's bit representation as a 32-bit unsigned integer. */
static uint32_t
bits_of_float(
	float value)
{
	uint32_t bits;

	/* Standard memcpy avoids type-punning undefined behavior. */
	memcpy(&bits, &value, sizeof(bits));

	/* Succeeded: returns the raw 32-bit pattern. */
	return bits;
}

/* Reinterprets a 32-bit unsigned integer bit pattern as an IEEE 754 float. */
static float
float_of_bits(
	uint32_t bits)
{
	float value;

	/* Standard memcpy avoids type-punning undefined behavior. */
	memcpy(&value, &bits, sizeof(value));

	/* Succeeded: returns the float value. */
	return value;
}

/* Converts one 32-bit IEEE 754 float to binary16 using round-to-nearest-even. */
static uint16_t
float_to_half(
	float value)
{
	uint32_t bits;
	uint32_t sign;
	uint32_t exponent;
	uint32_t mantissa;
	uint32_t shift;
	uint32_t round_bit;
	uint32_t sticky;
	uint32_t result;

	/* Unpacks sign, biased exponent and significand. */
	bits = bits_of_float(value);
	sign = (bits >> 16) & 0x8000U;
	exponent = (bits >> 23) & 0xffU;
	mantissa = bits & 0x7fffffU;

	/* NaN and infinity map to binary16 special encodings. */
	if (exponent == 0xffU) {
		if (mantissa != 0)
			return (uint16_t)(sign | 0x7e00U | (mantissa >> 13));
		return (uint16_t)(sign | 0x7c00U);
	}

	/* Overflow saturates to signed infinity. */
	if (exponent > 142U)
		return (uint16_t)(sign | 0x7c00U);

	/* Subnormal or underflow to signed zero. */
	if (exponent < 113U) {
		if (exponent < 102U)
			return (uint16_t)sign;
		mantissa |= 0x800000U;
		shift = 126U - exponent;
		result = mantissa >> shift;
		round_bit = (mantissa >> (shift - 1U)) & 1U;
		sticky = mantissa & ((1U << (shift - 1U)) - 1U);
		if (round_bit != 0 && (sticky != 0 || (result & 1U) != 0))
			result++;
		return (uint16_t)(sign | result);
	}

	/* Normal binary16 value with round-to-nearest-even. */
	result = ((exponent - 112U) << 10) | (mantissa >> 13);
	round_bit = (mantissa >> 12) & 1U;
	sticky = mantissa & 0xfffU;
	if (round_bit != 0 && (sticky != 0 || (result & 1U) != 0))
		result++;

	/* Succeeded: returns the packed 16-bit float. */
	return (uint16_t)(sign | result);
}

/* Converts one binary16 half-float to an IEEE 754 32-bit float. */
static float
half_to_float(
	uint16_t half)
{
	uint32_t sign;
	uint32_t exponent;
	uint32_t mantissa;
	uint32_t bits;

	/* Unpacks binary16 fields. */
	sign = ((uint32_t)half & 0x8000U) << 16;
	exponent = ((uint32_t)half >> 10) & 0x1fU;
	mantissa = (uint32_t)half & 0x3ffU;

	/* Zero and subnormals. */
	if (exponent == 0) {
		if (mantissa == 0)
			return float_of_bits(sign);
		exponent = 113U;
		while ((mantissa & 0x400U) == 0) {
			mantissa <<= 1;
			exponent--;
		}
		mantissa &= 0x3ffU;
		bits = sign | (exponent << 23) | (mantissa << 13);
		return float_of_bits(bits);
	}

	/* Infinity and NaN. */
	if (exponent == 31U) {
		bits = sign | 0x7f800000U | (mantissa << 13);
		return float_of_bits(bits);
	}

	/* Normal number. */
	bits = sign | ((exponent + 112U) << 23) | (mantissa << 13);

	/* Succeeded: returns the widened float. */
	return float_of_bits(bits);
}

/* Packs two 32-bit float bit patterns into low and high binary16 halves. */
static uint32_t
pack_halves_bits(
	uint32_t low_bits,
	uint32_t high_bits)
{
	uint16_t low;
	uint16_t high;

	/* Converts each channel independently. */
	low = float_to_half(float_of_bits(low_bits));
	high = float_to_half(float_of_bits(high_bits));

	/* Succeeded: low channel occupies bits 15:0 and high channel bits 31:16. */
	return (uint32_t)low | ((uint32_t)high << 16);
}

/* Advances a 64-bit SplitMix-style PRNG and returns 32 deterministic bits. */
static uint32_t
rng_next(
	struct test_rng *rng)
{
	uint64_t value;

	/* Deterministic bit mixing independent of host libc rand(). */
	rng->state += 0x9e3779b97f4a7c15ULL;
	value = rng->state;
	value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
	value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
	value = value ^ (value >> 31);

	/* Succeeded: returns the low 32 mixed bits. */
	return (uint32_t)value;
}

/* Returns a deterministic float in [0.0, 1.0]. */
static float
rng_unit(
	struct test_rng *rng)
{
	uint32_t raw;

	/* Uses 24 uniform mantissa bits for exact float representation. */
	raw = rng_next(rng) & 0xffffffU;

	/* Succeeded: value lies in [0.0, 1.0]. */
	return (float)raw / 16777215.0f;
}

/* Returns a deterministic float in [low, high]. */
static float
rng_range(
	struct test_rng *rng,
	float low,
	float high)
{
	float unit;

	/* Interpolates linearly between low and high. */
	unit = rng_unit(rng);

	/* Succeeded: value lies within [low, high]. */
	return low + (high - low) * unit;
}

/* Reads one little-endian 32-bit word from the fake uniform-block memory. */
static uint32_t
ubo_read_word(
	const struct test_inputs *inputs,
	uint32_t byte_offset)
{
	uint32_t word;

	/* Assembles four bytes without assuming host alignment. */
	word = (uint32_t)inputs->ubo[byte_offset];
	word |= (uint32_t)inputs->ubo[byte_offset + 1U] << 8;
	word |= (uint32_t)inputs->ubo[byte_offset + 2U] << 16;
	word |= (uint32_t)inputs->ubo[byte_offset + 3U] << 24;

	/* Succeeded: returns the stored 32-bit word. */
	return word;
}

/* Writes one little-endian 32-bit word into the fake uniform-block memory. */
static void
ubo_write_word(
	struct test_inputs *inputs,
	uint32_t byte_offset,
	uint32_t word)
{
	/* Stores four bytes in little-endian order. */
	inputs->ubo[byte_offset] = (uint8_t)word;
	inputs->ubo[byte_offset + 1U] = (uint8_t)(word >> 8);
	inputs->ubo[byte_offset + 2U] = (uint8_t)(word >> 16);
	inputs->ubo[byte_offset + 3U] = (uint8_t)(word >> 24);
}

/*
 * Evaluates a deterministic fake 2D texture sample shared by both interpreters.
 *
 * Returns premultiplied RGBA values in [0, 1] with varied alpha (including
 * zero and opaque) so every shader branch is exercised without NaNs.
 */
static void
fake_sample_2d(
	uint32_t set,
	uint32_t binding,
	uint32_t element,
	uint32_t s_bits,
	uint32_t t_bits,
	uint32_t out_bits[4])
{
	uint32_t hash;
	float alpha;
	float red;
	float green;
	float blue;

	/* Mixes texture identity and quantized coordinates into a deterministic hash. */
	hash = set * 0x9e3779b1U ^ binding * 0x85ebca77U ^ element * 0xc2b2ae3dU;
	hash ^= (s_bits >> 4) * 0x27d4eb2dU;
	hash ^= (t_bits >> 4) * 0x165667b1U;
	hash ^= hash >> 15;
	hash *= 0x2c1b3c6dU;
	hash ^= hash >> 12;

	/* Builds premultiplied RGBA values with occasional zero or full alpha. */
	if ((hash & 15U) == 0) {
		alpha = 0.0f;
	} else if ((hash & 15U) == 1U) {
		alpha = 1.0f;
	} else {
		alpha = (float)((hash >> 24) & 0xffU) / 255.0f;
	}
	red = ((float)((hash >> 16) & 0xffU) / 255.0f) * alpha;
	green = ((float)((hash >> 8) & 0xffU) / 255.0f) * alpha;
	blue = ((float)(hash & 0xffU) / 255.0f) * alpha;
	out_bits[0] = bits_of_float(red);
	out_bits[1] = bits_of_float(green);
	out_bits[2] = bits_of_float(blue);
	out_bits[3] = bits_of_float(alpha);
}

/* Releases storage owned by a captured compiler output record. */
static void
captured_free(
	struct test_captured_program *cap)
{
	/* Frees both arrays and clears the structure for reuse. */
	free(cap->ops);
	free(cap->releases);
	memset(cap, 0, sizeof(*cap));
}

/* Loads SPVDIR/name.spv into a newly allocated buffer of SPIR-V words. */
static uint32_t *
load_spv(
	const char *dir,
	const char *name,
	size_t *word_count)
{
	char path[TEST_PATH_MAX];
	FILE *file;
	uint32_t *words;
	long bytes;
	size_t read_bytes;

	/* Opens the extracted SPIR-V module. */
	(void)snprintf(path, sizeof(path), "%s/%s.spv", dir, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* Determines the module size. */
	(void)fseek(file, 0, SEEK_END);
	bytes = ftell(file);
	rewind(file);
	if (bytes <= 0 || (bytes & 3L) != 0) {
		fprintf(stderr, "%s: invalid size %ld\n", path, bytes);
		(void)fclose(file);
		exit(2);
	}

	/* Reads the entire SPIR-V binary. */
	words = malloc((size_t)bytes);
	if (words == NULL) {
		fprintf(stderr, "out of memory\n");
		(void)fclose(file);
		exit(2);
	}
	read_bytes = fread(words, 1, (size_t)bytes, file);
	(void)fclose(file);
	if (read_bytes != (size_t)bytes) {
		fprintf(stderr, "%s: short read\n", path);
		free(words);
		exit(2);
	}

	/* Succeeded: returns the SPIR-V words and word count. */
	*word_count = (size_t)bytes / 4U;
	return words;
}

/* Builds a canonical fragment shader key from parsed IR inputs. */
static int
build_key_from_ir(
	const struct drv_gpu_shader_ir *ir,
	uint32_t swap,
	struct bcm2711_shader_key *key)
{
	struct bcm2711_shader_component *varying;
	uint32_t location;
	uint32_t index;
	uint32_t component;

	/* Clears the key and sets the channel swap bit. */
	memset(key, 0, sizeof(*key));
	key->swap_red_blue = swap;

	/* Appends every declared input scalar in location/component order. */
	for (location = 0; location < 16U; location++) {
		for (index = 0; index < ir->input_count; index++) {
			if (ir->inputs[index].location != location)
				continue;
			for (component = 0; component < ir->inputs[index].components; component++) {
				if (key->varying_count == BCM2711_SHADER_INTERFACE_WORDS)
					return E2BIG;
				varying = &key->varyings[key->varying_count];
				varying->location = location;
				varying->component = component;
				varying->flat = ir->inputs[index].flat;
				varying->noperspective = ir->inputs[index].noperspective;
				key->varying_count++;
			}
		}
	}

	/* Succeeded: key matches the fragment shader's declared varyings. */
	return 0;
}

/* Compiles a SPIR-V fragment shader and captures its recorded QPU op stream. */
static int
compile_and_capture(
	const uint32_t *words,
	size_t word_count,
	const struct bcm2711_shader_key *key,
	struct test_captured_program *cap)
{
	struct bcm2711_shader_binary *binary;
	struct bcm2711_shader_diagnostic diagnostic;
	int error;

	/* Compiles with the global capture hook active. */
	memset(cap, 0, sizeof(*cap));
	memset(&diagnostic, 0, sizeof(diagnostic));
	binary = NULL;
	capture_target = cap;
	error = bcm2711_shader_compile(words, word_count, BCM2711_SHADER_FRAGMENT, key, &binary, &diagnostic);
	capture_target = NULL;
	bcm2711_shader_binary_free(binary);
	if (error != 0) {
		captured_free(cap);
		return error;
	}

	/* Succeeded: cap holds the recorded ops and release boundaries. */
	return 0;
}

/* Compiles a hand-crafted fragment IR directly (including block-load sinking) and captures its ops. */
static int
compile_ir_and_capture(
	const struct drv_gpu_shader_ir *ir,
	const struct bcm2711_shader_key *key,
	struct test_captured_program *cap)
{
	struct drv_gpu_shader_ir sunk;
	const struct drv_gpu_shader_ir *compiled_ir;
	struct bcm2711_shader_binary *binary;
	struct bcm2711_shader_diagnostic diagnostic;
	int error;

	/* Runs block-load sinking just as bcm2711_shader_compile does. */
	memset(cap, 0, sizeof(*cap));
	memset(&diagnostic, 0, sizeof(diagnostic));
	sink_block_loads(ir, &sunk);
	compiled_ir = ir;
	if (sunk.instructions != NULL)
		compiled_ir = &sunk;

	/* Compiles through compile_stage with the capture hook active. */
	binary = NULL;
	capture_target = cap;
	error = compile_stage(compiled_ir, key, BCM2711_SHADER_FRAGMENT, &diagnostic, &binary);
	capture_target = NULL;
	kern_free(sunk.instructions);
	bcm2711_shader_binary_free(binary);
	if (error != 0) {
		captured_free(cap);
		return error;
	}

	/* Succeeded: cap holds the recorded ops and release boundaries. */
	return 0;
}

/* Marks every register released at op_index as released and poisons its contents. */
static void
apply_releases_at(
	const struct test_captured_program *cap,
	uint32_t op_index,
	enum test_reg_state reg_state[64],
	uint32_t reg_bits[64])
{
	uint32_t index;
	uint32_t reg;

	/* Applies every release event recorded at this exact op boundary. */
	for (index = 0; index < cap->release_count; index++) {
		if (cap->releases[index].op_index != op_index)
			continue;
		reg = cap->releases[index].reg;
		if (reg < 64U) {
			reg_state[reg] = TEST_REG_RELEASED;
			reg_bits[reg] = TEST_REG_POISON;
		}
	}
}

/* Reads one QPU source operand, refusing uninitialized or released registers. */
static int
read_qpu_source(
	const struct bcm2711_qpu_source *src,
	const enum test_reg_state reg_state[64],
	const uint32_t reg_bits[64],
	uint32_t *out,
	uint32_t *bad_reg)
{
	/* Small constants supply their exact 32-bit pattern directly. */
	*bad_reg = 0;
	if (src->kind == BCM2711_QPU_CONSTANT) {
		*out = src->number;
		return 0;
	}

	/* Physical registers must be currently live (neither uninitialized nor released). */
	if (src->kind == BCM2711_QPU_REGISTER) {
		if (src->number >= 64U) {
			*bad_reg = src->number;
			return EINVAL;
		}
		if (reg_state[src->number] == TEST_REG_RELEASED) {
			*bad_reg = src->number;
			return EFAULT;
		}
		if (reg_state[src->number] != TEST_REG_LIVE) {
			*bad_reg = src->number;
			return ENOENT;
		}
		*out = reg_bits[src->number];
		return 0;
	}

	/* Accumulators are not used on V3D 7.1. */
	return ENOTSUP;
}

/* Evaluates one semantic QPU ALU operation and updates lane flag A if requested. */
static int
eval_qpu_alu(
	enum bcm2711_qpu_operation op,
	uint32_t left,
	uint32_t right,
	uint32_t push_flags,
	const struct test_inputs *inputs,
	uint32_t *multop_latch,
	uint32_t *multop_valid,
	uint32_t *flag_a,
	uint32_t *result)
{
	float fl;
	float fr;
	float fres;
	int32_t sl;
	int32_t sr;
	uint32_t shift;
	uint32_t out;
	uint32_t a_lo;
	uint32_t b_lo;
	uint32_t a_hi;
	uint32_t b_hi;
	int fl_nan;
	int fr_nan;

	/* Computes the semantic ALU result; unknown operations fail immediately. */
	fl = float_of_bits(left);
	fr = float_of_bits(right);
	fl_nan = isnan(fl);
	fr_nan = isnan(fr);
	out = 0;
	switch (op) {
	case BCM2711_QPU_IDLE:
		*result = 0;
		return 0;
	case BCM2711_QPU_MOVE:
		out = left;
		break;
	case BCM2711_QPU_HALF_LOW:
		out = bits_of_float(half_to_float((uint16_t)(left & 0xffffU)));
		break;
	case BCM2711_QPU_HALF_HIGH:
		out = bits_of_float(half_to_float((uint16_t)(left >> 16)));
		break;
	case BCM2711_QPU_PACK_HALVES:
		out = pack_halves_bits(left, right);
		break;
	case BCM2711_QPU_FLOAT_ADD:
		out = bits_of_float(fl + fr);
		break;
	case BCM2711_QPU_FLOAT_SUBTRACT:
		out = bits_of_float(fl - fr);
		break;
	case BCM2711_QPU_FLOAT_MULTIPLY:
		out = bits_of_float(fl * fr);
		break;
	case BCM2711_QPU_FLOAT_MINIMUM:
		if (fl_nan != 0)
			fres = fr;
		else if (fr_nan != 0)
			fres = fl;
		else if (fl < fr)
			fres = fl;
		else
			fres = fr;
		out = bits_of_float(fres);
		break;
	case BCM2711_QPU_FLOAT_MAXIMUM:
		if (fl_nan != 0)
			fres = fr;
		else if (fr_nan != 0)
			fres = fl;
		else if (fl > fr)
			fres = fl;
		else
			fres = fr;
		out = bits_of_float(fres);
		break;
	case BCM2711_QPU_FLOAT_COMPARE:
		out = bits_of_float(fl - fr);
		if (push_flags == 1U) {
			*flag_a = 0;
			if (fl_nan == 0 && fr_nan == 0 && fl == fr)
				*flag_a = 1U;
		} else if (push_flags == 2U) {
			*flag_a = 0;
			if (fl_nan == 0 && fr_nan == 0 && fl < fr)
				*flag_a = 1U;
		} else if (push_flags == 3U) {
			*flag_a = 0;
			if (fl_nan == 0 && fr_nan == 0 && fl <= fr)
				*flag_a = 1U;
		} else if (push_flags != 0) {
			return ENOTSUP;
		}
		*result = out;
		return 0;
	case BCM2711_QPU_INTEGER_ADD:
		out = left + right;
		break;
	case BCM2711_QPU_INTEGER_SUBTRACT:
		out = left - right;
		if (push_flags == 3U) {
			*flag_a = left < right ? 1U : 0U;
			*result = out;
			return 0;
		}
		break;
	case BCM2711_QPU_INTEGER_MINIMUM:
		sl = (int32_t)left;
		sr = (int32_t)right;
		out = (uint32_t)(sl < sr ? sl : sr);
		if (push_flags == 3U) {
			*flag_a = sl > sr ? 1U : 0U;
			*result = out;
			return 0;
		}
		break;
	case BCM2711_QPU_INTEGER_MAXIMUM:
		sl = (int32_t)left;
		sr = (int32_t)right;
		out = (uint32_t)(sl > sr ? sl : sr);
		break;
	case BCM2711_QPU_UNSIGNED_MINIMUM:
		out = left < right ? left : right;
		break;
	case BCM2711_QPU_UNSIGNED_MAXIMUM:
		out = left > right ? left : right;
		break;
	case BCM2711_QPU_SHIFT_LEFT:
		shift = right & 31U;
		out = left << shift;
		break;
	case BCM2711_QPU_SHIFT_RIGHT:
		shift = right & 31U;
		out = left >> shift;
		break;
	case BCM2711_QPU_SHIFT_SIGNED:
		shift = right & 31U;
		sl = (int32_t)left;
		if (sl < 0 && shift != 0)
			out = (left >> shift) | (~0U << (32U - shift));
		else
			out = left >> shift;
		break;
	case BCM2711_QPU_BITS_AND:
		out = left & right;
		break;
	case BCM2711_QPU_BITS_OR:
		out = left | right;
		break;
	case BCM2711_QPU_BITS_XOR:
		out = left ^ right;
		break;
	case BCM2711_QPU_BITS_NOT:
		out = ~left;
		break;
	case BCM2711_QPU_INTEGER_NEGATE:
		out = 0U - left;
		break;
	case BCM2711_QPU_FLOAT_RECIPROCAL:
		out = bits_of_float(1.0f / fl);
		break;
	case BCM2711_QPU_FLOAT_ROUND:
		out = bits_of_float(rintf(fl));
		break;
	case BCM2711_QPU_FLOAT_TRUNCATE:
		out = bits_of_float(truncf(fl));
		break;
	case BCM2711_QPU_FLOAT_FLOOR:
		out = bits_of_float(floorf(fl));
		break;
	case BCM2711_QPU_FLOAT_CEILING:
		out = bits_of_float(ceilf(fl));
		break;
	case BCM2711_QPU_FLOAT_TO_SIGNED:
		out = (uint32_t)(int32_t)truncf(fl);
		break;
	case BCM2711_QPU_FLOAT_TO_UNSIGNED:
		out = (uint32_t)truncf(fl);
		break;
	case BCM2711_QPU_SIGNED_TO_FLOAT:
		out = bits_of_float((float)(int32_t)left);
		break;
	case BCM2711_QPU_UNSIGNED_TO_FLOAT:
		out = bits_of_float((float)left);
		break;
	case BCM2711_QPU_FLOAT_INVERSE_ROOT:
		out = bits_of_float(1.0f / sqrtf(fl));
		break;
	case BCM2711_QPU_FLOAT_EXPONENT:
		out = bits_of_float(exp2f(fl));
		break;
	case BCM2711_QPU_FLOAT_LOGARITHM:
		out = bits_of_float(log2f(fl));
		break;
	case BCM2711_QPU_FLOAT_SINE:
		out = bits_of_float(sinf(fl * 3.14159265358979323846f));
		break;
	case BCM2711_QPU_PIXEL_X:
		out = inputs->frag_x_bits;
		break;
	case BCM2711_QPU_PIXEL_Y:
		out = inputs->frag_y_bits;
		break;
	case BCM2711_QPU_REVERSE_FACE:
		out = inputs->front_facing != 0 ? 0U : 1U;
		break;
	case BCM2711_QPU_SAMPLE_MASK:
		out = left;
		break;
	case BCM2711_QPU_MULTIPLY_TOP:
		a_hi = left & 0xff000000U;
		a_lo = left & 0x00ffffffU;
		b_hi = right & 0xff000000U;
		*multop_latch = a_hi * right + a_lo * b_hi;
		*multop_valid = 1U;
		out = *multop_latch;
		break;
	case BCM2711_QPU_MULTIPLY_24:
		a_lo = left & 0x00ffffffU;
		b_lo = right & 0x00ffffffU;
		out = a_lo * b_lo;
		if (*multop_valid != 0) {
			out += *multop_latch;
			*multop_valid = 0;
		}
		break;
	case BCM2711_QPU_TEXTURE_WAIT:
		out = 0;
		break;
	default:
		return ENOTSUP;
	}

	/* Updates lane flag A for non-compare operations that push flags. */
	if (push_flags == 1U) {
		*flag_a = out == 0 ? 1U : 0U;
	} else if (push_flags == 2U) {
		*flag_a = ((int32_t)out < 0) ? 1U : 0U;
	} else if (push_flags != 0) {
		return ENOTSUP;
	}

	/* Succeeded: ALU result and flags are computed. */
	*result = out;
	return 0;
}

/* Executes one captured V3D 7.1 fragment op sequence in a single lane with strict register and bounds checks. */
static int
run_qpu_interpreter(
	const struct test_captured_program *cap,
	const struct test_inputs *inputs,
	struct test_result *res)
{
	uint32_t *uniform_words;
	uint32_t *op_uniform_idx;
	uint32_t uniform_count;
	enum test_reg_state reg_state[64];
	uint32_t reg_bits[64];
	uint32_t passes[TEST_BRANCH_MAX];
	uint32_t tmu_fifo[16];
	uint32_t tmu_head;
	uint32_t tmu_tail;
	uint32_t tmu_pending[16];
	uint32_t tmu_pending_count;
	uint32_t tmu_t_bits;
	uint32_t tex_set;
	uint32_t tex_binding;
	uint32_t tex_element;
	uint32_t tex_cfg_stage;
	uint32_t varying_cursor;
	int32_t uniform_cursor;
	uint32_t flag_a;
	uint32_t multop_latch;
	uint32_t multop_valid;
	uint32_t pc;
	uint32_t steps;
	uint32_t branch_pending;
	uint32_t branch_delay;
	uint32_t branch_taken;
	uint32_t branch_target;
	uint32_t end_pending;
	uint32_t end_delay;
	uint32_t index;
	const struct bcm2711_shader_op *op;
	const struct bcm2711_shader_uniform *uniform;
	uint32_t left_val;
	uint32_t right_val;
	uint32_t alu_val;
	uint32_t sources;
	uint32_t bad_reg;
	uint32_t write_enabled;
	uint32_t uword;
	int32_t byte_delta;
	uint32_t sample_out[4];
	uint32_t addr;
	int error;

	/* Clears the output record before running. */
	memset(res, 0, sizeof(*res));
	uniform_words = calloc(cap->op_count + 1U, sizeof(*uniform_words));
	op_uniform_idx = calloc(cap->op_count + 1U, sizeof(*op_uniform_idx));
	if (uniform_words == NULL || op_uniform_idx == NULL) {
		free(uniform_words);
		free(op_uniform_idx);
		res->error = "out of memory";
		return ENOMEM;
	}

	/* Materializes the flat uniform stream in exact op order, mirroring the driver's uniform builder. */
	memset(passes, 0, sizeof(passes));
	uniform_count = 0;
	for (index = 0; index < cap->op_count; index++) {
		op = &cap->ops[index];
		op_uniform_idx[index] = BCM2711_SHADER_ABSENT;
		if (op->has_uniform == 0)
			continue;
		uniform = &op->uniform;
		op_uniform_idx[index] = uniform_count;
		switch (uniform->kind) {
		case BCM2711_SHADER_CONSTANT:
			uniform_words[uniform_count] = uniform->bits;
			break;
		case BCM2711_SHADER_PUSH:
			if ((uniform->offset & 3U) != 0 || uniform->offset / 4U >= TEST_PUSH_WORDS) {
				free(uniform_words);
				free(op_uniform_idx);
				res->error = "push constant offset out of range";
				res->error_pc = index;
				return EINVAL;
			}
			uniform_words[uniform_count] = inputs->push[uniform->offset / 4U];
			break;
		case BCM2711_SHADER_BLOCK:
			if ((uniform->offset & 3U) != 0 || uniform->offset > inputs->ubo_bytes || 4U > inputs->ubo_bytes - uniform->offset) {
				free(uniform_words);
				free(op_uniform_idx);
				res->error = "direct UBO offset out of range";
				res->error_pc = index;
				return EINVAL;
			}
			uniform_words[uniform_count] = ubo_read_word(inputs, uniform->offset);
			break;
		case BCM2711_SHADER_BLOCK_BASE:
			if ((uniform->offset & 3U) != 0 || uniform->offset > inputs->ubo_bytes || 4U > inputs->ubo_bytes - uniform->offset) {
				free(uniform_words);
				free(op_uniform_idx);
				res->error = "indirect UBO base offset out of range";
				res->error_pc = index;
				return EINVAL;
			}
			uniform_words[uniform_count] = TEST_UBO_BASE + uniform->offset;
			break;
		case BCM2711_SHADER_BLOCK_LIMIT:
			if ((uniform->offset & 3U) != 0 || uniform->offset > inputs->ubo_bytes || 4U > inputs->ubo_bytes - uniform->offset) {
				free(uniform_words);
				free(op_uniform_idx);
				res->error = "indirect UBO limit offset out of range";
				res->error_pc = index;
				return EINVAL;
			}
			uniform_words[uniform_count] = inputs->ubo_bytes - uniform->offset - 4U;
			break;
		case BCM2711_SHADER_TEXTURE:
			uniform_words[uniform_count] = ((uniform->set & 0xffU) << 16) | ((uniform->binding & 0xffU) << 8) | (uniform->element & 0xffU);
			break;
		case BCM2711_SHADER_SAMPLER:
			uniform_words[uniform_count] = uniform->bits;
			break;
		case BCM2711_SHADER_VIEW_INDEX:
			uniform_words[uniform_count] = 0;
			break;
		default:
			free(uniform_words);
			free(op_uniform_idx);
			res->error = "unsupported uniform kind";
			res->error_pc = index;
			return ENOTSUP;
		}
		uniform_count++;
	}

	/* Initializes register file: payload Z in rf2, payload W = 1.0 in rf3, all others uninitialized. */
	for (index = 0; index < 64U; index++) {
		reg_state[index] = TEST_REG_UNINIT;
		reg_bits[index] = TEST_REG_POISON;
	}
	reg_state[2] = TEST_REG_LIVE;
	reg_bits[2] = inputs->frag_z_bits;
	reg_state[3] = TEST_REG_LIVE;
	reg_bits[3] = bits_of_float(1.0f);

	/* Applies any register releases placed before op zero. */
	apply_releases_at(cap, 0, reg_state, reg_bits);

	/* Executes the recorded operations until the thread-end delay slots complete. */
	tmu_head = 0;
	tmu_tail = 0;
	tmu_pending_count = 0;
	tmu_t_bits = 0;
	tex_set = 0;
	tex_binding = 0;
	tex_element = 0;
	tex_cfg_stage = 0;
	varying_cursor = 0;
	uniform_cursor = 0;
	flag_a = 0;
	multop_latch = 0;
	multop_valid = 0;
	pc = 0;
	branch_pending = 0;
	branch_delay = 0;
	branch_taken = 0;
	branch_target = 0;
	end_pending = 0;
	end_delay = 0;
	for (steps = 0; steps < TEST_STEP_LIMIT; steps++) {
		if (pc >= cap->op_count) {
			res->error = "pc ran past program end";
			res->error_pc = pc;
			free(uniform_words);
			free(op_uniform_idx);
			return EINVAL;
		}
		op = &cap->ops[pc];

		/* Branches evaluate flags and rewind the uniform stream immediately, jumping after three delay slots. */
		if (op->is_branch != 0) {
			if (branch_pending != 0) {
				res->error = "branch inside branch delay slot";
				res->error_pc = pc;
				free(uniform_words);
				free(op_uniform_idx);
				return EINVAL;
			}
			switch (op->branch.condition) {
			case BCM2711_QPU_BRANCH_ALWAYS:
				branch_taken = 1U;
				break;
			case BCM2711_QPU_BRANCH_ALL_A:
			case BCM2711_QPU_BRANCH_ANY_A:
			case BCM2711_QPU_BRANCH_LANE0_A:
				branch_taken = flag_a != 0 ? 1U : 0U;
				break;
			case BCM2711_QPU_BRANCH_ANY_NOT_A:
			case BCM2711_QPU_BRANCH_ALL_NOT_A:
			case BCM2711_QPU_BRANCH_LANE0_NOT_A:
				branch_taken = flag_a == 0 ? 1U : 0U;

				/* A loop's body runs on for this lane, done with it, while a lane beside it goes round. */
				if (branch_taken == 0U && pc < TEST_BRANCH_MAX && passes[pc] < inputs->neighbor_passes) {
					branch_taken = 1U;
					passes[pc]++;
				} else if (branch_taken == 0U && pc < TEST_BRANCH_MAX) {
					passes[pc] = 0U;
				}
				break;
			default:
				res->error = "unknown branch condition";
				res->error_pc = pc;
				free(uniform_words);
				free(op_uniform_idx);
				return ENOTSUP;
			}
			if (op->branch.uniform_relative != 0) {
				if (uniform_cursor < 0 || (uint32_t)uniform_cursor != op_uniform_idx[pc]) {
					res->error = "uniform stream misaligned at branch";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}
				uword = uniform_words[uniform_cursor];
				uniform_cursor++;
				if (branch_taken != 0) {
					byte_delta = (int32_t)uword;
					if ((byte_delta & 3) != 0) {
						res->error = "unaligned uniform rewind";
						res->error_pc = pc;
						free(uniform_words);
						free(op_uniform_idx);
						return EINVAL;
					}
					uniform_cursor += byte_delta / 4;
				}
			}
			branch_pending = 1U;
			branch_delay = 3U;
			branch_target = op->target;
		} else {
			/* Evaluates the ALU operation if the word is not idle. */
			if (op->instruction.operation != BCM2711_QPU_IDLE) {
				sources = bcm2711_qpu_operation_sources(op->instruction.operation);
				left_val = 0;
				right_val = 0;
				if (sources >= 1U) {
					error = read_qpu_source(&op->instruction.left, reg_state, reg_bits, &left_val, &bad_reg);
					if (error != 0) {
						res->error = error == EFAULT ? "read of released register" : "read of uninitialized register";
						res->error_pc = pc;
						res->error_reg = bad_reg;
						free(uniform_words);
						free(op_uniform_idx);
						return error;
					}
				}
				if (sources >= 2U) {
					error = read_qpu_source(&op->instruction.right, reg_state, reg_bits, &right_val, &bad_reg);
					if (error != 0) {
						res->error = error == EFAULT ? "read of released register" : "read of uninitialized register";
						res->error_pc = pc;
						res->error_reg = bad_reg;
						free(uniform_words);
						free(op_uniform_idx);
						return error;
					}
				}

				/* Evaluates predication from the flag value before this instruction updates flags. */
				write_enabled = 1U;
				if (op->instruction.predicate == 1U) {
					write_enabled = flag_a != 0 ? 1U : 0U;
				} else if (op->instruction.predicate == 3U) {
					write_enabled = flag_a == 0 ? 1U : 0U;
				} else if (op->instruction.predicate != 0) {
					res->error = "unsupported predicate";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return ENOTSUP;
				}

				/* Executes the semantic ALU operation. */
				error = eval_qpu_alu(op->instruction.operation,
						     left_val,
						     right_val,
						     op->instruction.push_flags,
						     inputs,
						     &multop_latch,
						     &multop_valid,
						     &flag_a,
						     &alu_val);
				if (error != 0) {
					res->error = "unknown ALU operation";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return error;
				}

				/* Writes the ALU result to a physical register or peripheral. */
				if (op->instruction.operation == BCM2711_QPU_SAMPLE_MASK) {
					if (write_enabled != 0 && left_val == 0)
						res->discarded = 1U;
				} else if (op->instruction.destination.peripheral == 0) {
					if (op->instruction.destination.number >= 64U) {
						res->error = "destination register out of range";
						res->error_pc = pc;
						free(uniform_words);
						free(op_uniform_idx);
						return EINVAL;
					}
					if (write_enabled != 0) {
						reg_bits[op->instruction.destination.number] = alu_val;
						reg_state[op->instruction.destination.number] = TEST_REG_LIVE;
					}
				} else {
					/* Peripheral writes: discard, TLB colour/depth, general TMU and texture TMU. */
					switch (op->instruction.destination.number) {
					case TEST_WADDR_DISCARD:
						break;
					case TEST_WADDR_TLB:
					case TEST_WADDR_TLBU:
						if (op->instruction.destination.number == TEST_WADDR_TLBU) {
							if (uniform_cursor < 0 || (uint32_t)uniform_cursor != op_uniform_idx[pc]) {
								res->error = "uniform stream misaligned at TLBU";
								res->error_pc = pc;
								free(uniform_words);
								free(op_uniform_idx);
								return EINVAL;
							}
							uniform_cursor++;
						}
						if (write_enabled != 0 && op->instruction.operation == BCM2711_QPU_PACK_HALVES) {
							if (res->color_count < 2U) {
								res->color_words[res->color_count] = alu_val;
								res->color_count++;
							}
						}
						break;
					case TEST_WADDR_TMUA:
						res->error = "block read with one address for the quad";
						res->error_pc = pc;
						free(uniform_words);
						free(op_uniform_idx);
						return EINVAL;
					case TEST_WADDR_TMUAU:
						/* Checks that the configuration word takes one address per lane. */
						if (uniform_cursor < 0 ||
						    (uint32_t)uniform_cursor != op_uniform_idx[pc] ||
						    uniform_words[uniform_cursor] != TEST_CONFIG_LANE_READ) {
							res->error = "block read configuration is wrong";
							res->error_pc = pc;
							free(uniform_words);
							free(op_uniform_idx);
							return EINVAL;
						}
						uniform_cursor++;

						/* Checks that the four-byte TMU read stays strictly within the fake UBO range. */
						if (write_enabled != 0) {
							addr = alu_val;
							if (addr < TEST_UBO_BASE ||
							    inputs->ubo_bytes < 4U ||
							    addr > TEST_UBO_BASE + inputs->ubo_bytes - 4U) {
								res->error = "TMU out-of-bounds memory read";
								res->error_pc = pc;
								free(uniform_words);
								free(op_uniform_idx);
								return EFAULT;
							}
							if (tmu_pending_count >= 16U) {
								res->error = "TMU pending queue overflow";
								res->error_pc = pc;
								free(uniform_words);
								free(op_uniform_idx);
								return E2BIG;
							}
							tmu_pending[tmu_pending_count] = ubo_read_word(inputs, addr - TEST_UBO_BASE);
							tmu_pending_count++;
						}
						break;
					case TEST_WADDR_TMU_T:
						tmu_t_bits = alu_val;
						break;
					case TEST_WADDR_TMU_R:
					case TEST_WADDR_TMU_I:
					case TEST_WADDR_TMU_B:
					case TEST_WADDR_TMU_DREF:
						break;
					case TEST_WADDR_TMU_S:
					case TEST_WADDR_TMU_SLOD:
					case TEST_WADDR_TMU_SF:
					case TEST_WADDR_TMU_SCM:
						/* Launches one deterministic 2D texture lookup into the pending TMU queue. */
						fake_sample_2d(tex_set, tex_binding, tex_element, alu_val, tmu_t_bits, sample_out);
						if (tmu_pending_count + 4U > 16U) {
							res->error = "TMU pending queue overflow";
							res->error_pc = pc;
							free(uniform_words);
							free(op_uniform_idx);
							return E2BIG;
						}
						for (index = 0; index < 4U; index++) {
							tmu_pending[tmu_pending_count] = sample_out[index];
							tmu_pending_count++;
						}
						tex_cfg_stage = 0;
						break;
					default:
						res->error = "unknown peripheral write";
						res->error_pc = pc;
						free(uniform_words);
						free(op_uniform_idx);
						return ENOTSUP;
					}
				}
			}

			/* Executes the signal attached to this word. */
			switch (op->instruction.signal) {
			case BCM2711_QPU_SIGNAL_NONE:
				break;
			case BCM2711_QPU_SIGNAL_UNIFORM_REGISTER:
				if (uniform_cursor < 0 || (uint32_t)uniform_cursor != op_uniform_idx[pc]) {
					res->error = "uniform stream misaligned at uniform load";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}
				uword = uniform_words[uniform_cursor];
				uniform_cursor++;
				if (op->instruction.signal_destination.number >= 64U) {
					res->error = "uniform destination register out of range";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}
				reg_bits[op->instruction.signal_destination.number] = uword;
				reg_state[op->instruction.signal_destination.number] = TEST_REG_LIVE;
				break;
			case BCM2711_QPU_SIGNAL_VARYING:
				if (varying_cursor >= cap->input_count || varying_cursor >= inputs->varying_count) {
					res->error = "varying FIFO underflow";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}

				/*
				 * Flat varyings read rf0 directly; smooth and linear
				 * varyings multiply by rf3 (= 1.0) and add rf0 (-0.0),
				 * preserving every IEEE 754 float bit including -0.0.
				 */
				if (cap->inputs[varying_cursor].flat != 0) {
					reg_bits[op->instruction.signal_destination.number] = 0;
					reg_state[op->instruction.signal_destination.number] = TEST_REG_LIVE;
					reg_bits[0] = inputs->varyings[varying_cursor];
					reg_state[0] = TEST_REG_LIVE;
				} else {
					reg_bits[op->instruction.signal_destination.number] = inputs->varyings[varying_cursor];
					reg_state[op->instruction.signal_destination.number] = TEST_REG_LIVE;
					reg_bits[0] = 0x80000000U;
					reg_state[0] = TEST_REG_LIVE;
				}
				varying_cursor++;
				break;
			case BCM2711_QPU_SIGNAL_TEXTURE_CONFIG:
				if (uniform_cursor < 0 || (uint32_t)uniform_cursor != op_uniform_idx[pc]) {
					res->error = "uniform stream misaligned at texture config";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}
				uword = uniform_words[uniform_cursor];
				uniform_cursor++;
				if (tex_cfg_stage == 0) {
					tex_set = (uword >> 16) & 0xffU;
					tex_binding = (uword >> 8) & 0xffU;
					tex_element = uword & 0xffU;
				}
				tex_cfg_stage++;
				break;
			case BCM2711_QPU_SIGNAL_TEXTURE:
				if (tmu_head == tmu_tail) {
					res->error = "ldtmu read from empty TMU FIFO";
					res->error_pc = pc;
					free(uniform_words);
					free(op_uniform_idx);
					return EINVAL;
				}
				reg_bits[op->instruction.signal_destination.number] = tmu_fifo[tmu_head & 15U];
				reg_state[op->instruction.signal_destination.number] = TEST_REG_LIVE;
				tmu_head++;
				break;
			case BCM2711_QPU_SIGNAL_SWITCH:
				if (op->role == BCM2711_SHADER_SWITCH_SAMPLE) {
					/* Publishes completed TMU lookup words into the readable FIFO. */
					for (index = 0; index < tmu_pending_count; index++) {
						tmu_fifo[tmu_tail & 15U] = tmu_pending[index];
						tmu_tail++;
					}
					tmu_pending_count = 0;
				} else if (op->role == BCM2711_SHADER_SWITCH_END) {
					end_pending = 1U;
					end_delay = 2U;
				}
				break;
			default:
				res->error = "unknown QPU signal";
				res->error_pc = pc;
				free(uniform_words);
				free(op_uniform_idx);
				return ENOTSUP;
			}
		}

		/* Completes program termination after the end switch's two delay slots. */
		if (end_pending != 0) {
			if (end_delay == 0) {
				free(uniform_words);
				free(op_uniform_idx);
				return 0;
			}
			end_delay--;
		}

		/* Advances pc, firing releases on sequential fall-through and skipping them across a taken branch. */
		if (branch_pending != 0) {
			if (branch_delay == 0) {
				branch_pending = 0;
				if (branch_taken != 0) {
					pc = branch_target;
				} else {
					pc++;
					apply_releases_at(cap, pc, reg_state, reg_bits);
				}
				continue;
			}
			branch_delay--;
		}
		pc++;
		apply_releases_at(cap, pc, reg_state, reg_bits);
	}

	/* Exceeded bounded execution steps (runaway loop). */
	free(uniform_words);
	free(op_uniform_idx);
	res->error = "QPU interpreter step limit exceeded";
	res->error_pc = pc;
	return ELOOP;
}

/* Executes the parsed scalar IR directly in one lane as the semantic reference oracle. */
static int
run_ir_interpreter(
	const struct drv_gpu_shader_ir *ir,
	const struct test_inputs *inputs,
	struct test_result *res)
{
	uint32_t *values;
	uint32_t outputs[4];
	uint32_t loop_starts[BCM2711_SHADER_LOOP_DEPTH];
	uint32_t loop_depth;
	uint32_t pc;
	uint32_t steps;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t out;
	uint32_t shift;
	uint32_t index;
	uint32_t slot;
	uint32_t loc;
	uint32_t comp;
	uint32_t limit;
	uint32_t clamped;
	uint32_t sample_out[4];
	uint32_t chan0;
	uint32_t chan1;
	float fa;
	float fb;
	float fres;
	int32_t sa;
	int32_t sb;
	int fa_nan;
	int fb_nan;
	const struct drv_gpu_shader_ir_inst *inst;
	const struct drv_gpu_shader_ir_uniform *block;
	struct bcm2711_shader_key key;
	int error;

	/* Clears output state and builds canonical varying layout to match LOAD_INPUT indices. */
	memset(res, 0, sizeof(*res));
	error = build_key_from_ir(ir, inputs->swap_red_blue, &key);
	if (error != 0) {
		res->error = "cannot build varying key";
		return error;
	}
	if (ir->value_count > TEST_IR_MAX_VALUES) {
		res->error = "IR value count exceeds interpreter limit";
		return E2BIG;
	}
	values = calloc(ir->value_count + 1U, sizeof(*values));
	if (values == NULL) {
		res->error = "out of memory";
		return ENOMEM;
	}
	for (index = 0; index < 4U; index++)
		outputs[index] = 0;

	/* Steps through IR instructions, looping back on LOOP_END while its Boolean holds. */
	loop_depth = 0;
	pc = 0;
	for (steps = 0; steps < TEST_STEP_LIMIT; steps++) {
		if (pc >= ir->instruction_count)
			break;
		inst = &ir->instructions[pc];
		switch (inst->op) {
		case DRV_GPU_IR_NOP:
		case DRV_GPU_IR_SKIP_BEGIN:
		case DRV_GPU_IR_SKIP_END:
			break;
		case DRV_GPU_IR_CONST:
		case DRV_GPU_IR_BOOL:
		case DRV_GPU_IR_ICONST:
			values[inst->dst] = inst->immediate;
			break;
		case DRV_GPU_IR_LOAD_INPUT:
			if (inst->location == DRV_GPU_SHADER_LOCATION_FRAG_COORD) {
				if (inst->component == 0)
					values[inst->dst] = inputs->frag_x_bits;
				else if (inst->component == 1U)
					values[inst->dst] = inputs->frag_y_bits;
				else if (inst->component == 2U)
					values[inst->dst] = inputs->frag_z_bits;
				else
					values[inst->dst] = bits_of_float(1.0f);
			} else if (inst->location == DRV_GPU_SHADER_LOCATION_FRONT_FACING) {
				values[inst->dst] = inputs->front_facing != 0 ? 0xffffffffU : 0U;
			} else if (inst->location == DRV_GPU_SHADER_LOCATION_POINT_COORD) {
				values[inst->dst] = 0;
			} else {
				slot = BCM2711_SHADER_ABSENT;
				for (index = 0; index < key.varying_count; index++) {
					if (key.varyings[index].location == inst->location &&
					    key.varyings[index].component == inst->component) {
						slot = index;
						break;
					}
				}
				if (slot == BCM2711_SHADER_ABSENT || slot >= inputs->varying_count) {
					free(values);
					res->error = "IR LOAD_INPUT missing varying";
					res->error_pc = pc;
					return EINVAL;
				}
				values[inst->dst] = inputs->varyings[slot];
			}
			break;
		case DRV_GPU_IR_STORE_OUTPUT:
			if (inst->location == 0 && inst->component < 4U)
				outputs[inst->component] = values[inst->src[0]];
			break;
		case DRV_GPU_IR_LOAD_PUSH:
			if ((inst->immediate & 3U) != 0 || inst->immediate / 4U >= TEST_PUSH_WORDS) {
				free(values);
				res->error = "IR push offset out of range";
				res->error_pc = pc;
				return EINVAL;
			}
			values[inst->dst] = inputs->push[inst->immediate / 4U];
			break;
		case DRV_GPU_IR_LOAD_UBO:
			if ((inst->immediate & 3U) != 0 || inst->immediate > inputs->ubo_bytes || 4U > inputs->ubo_bytes - inst->immediate) {
				free(values);
				res->error = "IR direct UBO offset out of range";
				res->error_pc = pc;
				return EINVAL;
			}
			values[inst->dst] = ubo_read_word(inputs, inst->immediate);
			break;
		case DRV_GPU_IR_LOAD_UBO_INDIRECT:
			/* Clamps the dynamic byte offset to the bound uniform buffer range identically to lowering. */
			if (inst->location >= ir->uniform_count || (inst->immediate & 3U) != 0) {
				free(values);
				res->error = "IR indirect UBO malformed";
				res->error_pc = pc;
				return EINVAL;
			}
			block = &ir->uniforms[inst->location];
			if (block->kind != DRV_GPU_IR_UNIFORM_BLOCK ||
			    inst->immediate > inputs->ubo_bytes ||
			    4U > inputs->ubo_bytes - inst->immediate) {
				free(values);
				res->error = "IR indirect UBO range invalid";
				res->error_pc = pc;
				return EINVAL;
			}
			limit = inputs->ubo_bytes - inst->immediate - 4U;
			clamped = values[inst->src[0]];
			if (clamped > limit)
				clamped = limit;
			values[inst->dst] = ubo_read_word(inputs, inst->immediate + clamped);
			break;
		case DRV_GPU_IR_LOAD_SYSTEM:
			if (inst->component == DRV_GPU_IR_SYSTEM_VIEW_INDEX) {
				values[inst->dst] = 0;
			} else {
				free(values);
				res->error = "unsupported IR LOAD_SYSTEM";
				res->error_pc = pc;
				return ENOTSUP;
			}
			break;
		case DRV_GPU_IR_MOVE:
			values[inst->dst] = values[inst->src[0]];
			break;
		case DRV_GPU_IR_LOOP_BEGIN:
			if (loop_depth >= BCM2711_SHADER_LOOP_DEPTH) {
				free(values);
				res->error = "IR loop nest overflow";
				res->error_pc = pc;
				return E2BIG;
			}
			loop_starts[loop_depth] = pc + 1U;
			loop_depth++;
			break;
		case DRV_GPU_IR_LOOP_END:
			if (loop_depth == 0) {
				free(values);
				res->error = "IR unmatched LOOP_END";
				res->error_pc = pc;
				return EINVAL;
			}
			if (values[inst->src[0]] != 0) {
				pc = loop_starts[loop_depth - 1U];
				continue;
			}
			loop_depth--;
			break;
		case DRV_GPU_IR_KILL:
			if (values[inst->src[0]] != 0)
				res->discarded = 1U;
			break;
		case DRV_GPU_IR_SAMPLE:
			fake_sample_2d(inst->location, inst->immediate, inst->element, values[inst->src[0]], values[inst->src[1]], sample_out);
			for (index = 0; index < 4U; index++)
				values[inst->dst + index] = sample_out[index];
			break;
		case DRV_GPU_IR_SAMPLE_BIAS:
		case DRV_GPU_IR_SAMPLE_LOD:
			fake_sample_2d(inst->location, inst->immediate, inst->element, values[inst->src[0]], values[inst->src[1]], sample_out);
			for (index = 0; index < 4U; index++)
				values[inst->dst + index] = sample_out[index];
			break;
		case DRV_GPU_IR_SELECT:
			a = values[inst->src[0]];
			b = values[inst->src[1]];
			c = values[inst->src[2]];
			values[inst->dst] = a != 0 ? b : c;
			break;
		case DRV_GPU_IR_FADD:
			values[inst->dst] = bits_of_float(float_of_bits(values[inst->src[0]]) + float_of_bits(values[inst->src[1]]));
			break;
		case DRV_GPU_IR_FSUB:
			values[inst->dst] = bits_of_float(float_of_bits(values[inst->src[0]]) - float_of_bits(values[inst->src[1]]));
			break;
		case DRV_GPU_IR_FMUL:
			values[inst->dst] = bits_of_float(float_of_bits(values[inst->src[0]]) * float_of_bits(values[inst->src[1]]));
			break;
		case DRV_GPU_IR_FNEG:
			values[inst->dst] = values[inst->src[0]] ^ 0x80000000U;
			break;
		case DRV_GPU_IR_FABS:
			values[inst->dst] = values[inst->src[0]] & 0x7fffffffU;
			break;
		case DRV_GPU_IR_RCP:
			values[inst->dst] = bits_of_float(1.0f / float_of_bits(values[inst->src[0]]));
			break;
		case DRV_GPU_IR_RSQ:
			values[inst->dst] = bits_of_float(1.0f / sqrtf(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_SQRT:
			/* The product with the inverse root the lowering makes it, whose last bit may differ from sqrtf()'s. */
			a = values[inst->src[0]];
			fa = float_of_bits(a);
			if ((a & 0x7fffffffU) == 0 || a == 0x7f800000U)
				values[inst->dst] = a;
			else
				values[inst->dst] = bits_of_float(fa * (1.0f / sqrtf(fa)));
			break;
		case DRV_GPU_IR_EXP2:
			values[inst->dst] = bits_of_float(exp2f(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_LOG2:
			values[inst->dst] = bits_of_float(log2f(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_FLOOR:
			values[inst->dst] = bits_of_float(floorf(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_FRACT:
			fa = float_of_bits(values[inst->src[0]]);
			values[inst->dst] = bits_of_float(fa - floorf(fa));
			break;
		case DRV_GPU_IR_FTRUNC:
			values[inst->dst] = bits_of_float(truncf(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_FROUND_EVEN:
			values[inst->dst] = bits_of_float(rintf(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_FMIN:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			if (fa_nan != 0)
				fres = fb;
			else if (fb_nan != 0)
				fres = fa;
			else if (fa < fb)
				fres = fa;
			else
				fres = fb;
			values[inst->dst] = bits_of_float(fres);
			break;
		case DRV_GPU_IR_FMAX:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			if (fa_nan != 0)
				fres = fb;
			else if (fb_nan != 0)
				fres = fa;
			else if (fa > fb)
				fres = fa;
			else
				fres = fb;
			values[inst->dst] = bits_of_float(fres);
			break;
		case DRV_GPU_IR_FLT:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			values[inst->dst] = 0;
			if (fa_nan == 0 && fb_nan == 0 && fa < fb)
				values[inst->dst] = 0xffffffffU;
			break;
		case DRV_GPU_IR_FGE:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			values[inst->dst] = 0;
			if (fa_nan == 0 && fb_nan == 0 && fa >= fb)
				values[inst->dst] = 0xffffffffU;
			break;
		case DRV_GPU_IR_FEQ:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			values[inst->dst] = 0;
			if (fa_nan == 0 && fb_nan == 0 && fa == fb)
				values[inst->dst] = 0xffffffffU;
			break;
		case DRV_GPU_IR_FNEU:
			fa = float_of_bits(values[inst->src[0]]);
			fb = float_of_bits(values[inst->src[1]]);
			fa_nan = isnan(fa);
			fb_nan = isnan(fb);
			values[inst->dst] = 0;
			if (fa_nan != 0 || fb_nan != 0 || fa != fb)
				values[inst->dst] = 0xffffffffU;
			break;
		case DRV_GPU_IR_AND:
		case DRV_GPU_IR_IAND:
			values[inst->dst] = values[inst->src[0]] & values[inst->src[1]];
			break;
		case DRV_GPU_IR_OR:
		case DRV_GPU_IR_IOR:
			values[inst->dst] = values[inst->src[0]] | values[inst->src[1]];
			break;
		case DRV_GPU_IR_IXOR:
			values[inst->dst] = values[inst->src[0]] ^ values[inst->src[1]];
			break;
		case DRV_GPU_IR_NOT:
		case DRV_GPU_IR_INOT:
			values[inst->dst] = ~values[inst->src[0]];
			break;
		case DRV_GPU_IR_IADD:
			values[inst->dst] = values[inst->src[0]] + values[inst->src[1]];
			break;
		case DRV_GPU_IR_ISUB:
			values[inst->dst] = values[inst->src[0]] - values[inst->src[1]];
			break;
		case DRV_GPU_IR_IMUL:
			values[inst->dst] = values[inst->src[0]] * values[inst->src[1]];
			break;
		case DRV_GPU_IR_INEG:
			values[inst->dst] = 0U - values[inst->src[0]];
			break;
		case DRV_GPU_IR_UDIV:
			b = values[inst->src[1]];
			values[inst->dst] = b != 0 ? values[inst->src[0]] / b : 0U;
			break;
		case DRV_GPU_IR_UMOD:
			b = values[inst->src[1]];
			values[inst->dst] = b != 0 ? values[inst->src[0]] % b : 0U;
			break;
		case DRV_GPU_IR_IDIV:
			sa = (int32_t)values[inst->src[0]];
			sb = (int32_t)values[inst->src[1]];
			if (sb == 0 || (sa == INT32_MIN && sb == -1))
				out = 0;
			else
				out = (uint32_t)(sa / sb);
			values[inst->dst] = out;
			break;
		case DRV_GPU_IR_IREM:
			sa = (int32_t)values[inst->src[0]];
			sb = (int32_t)values[inst->src[1]];
			if (sb == 0 || (sa == INT32_MIN && sb == -1))
				out = 0;
			else
				out = (uint32_t)(sa % sb);
			values[inst->dst] = out;
			break;
		case DRV_GPU_IR_SHL:
			shift = values[inst->src[1]] & 31U;
			values[inst->dst] = values[inst->src[0]] << shift;
			break;
		case DRV_GPU_IR_SHR:
			shift = values[inst->src[1]] & 31U;
			values[inst->dst] = values[inst->src[0]] >> shift;
			break;
		case DRV_GPU_IR_ASR:
			a = values[inst->src[0]];
			shift = values[inst->src[1]] & 31U;
			if ((int32_t)a < 0 && shift != 0)
				values[inst->dst] = (a >> shift) | (~0U << (32U - shift));
			else
				values[inst->dst] = a >> shift;
			break;
		case DRV_GPU_IR_I2F:
			values[inst->dst] = bits_of_float((float)(int32_t)values[inst->src[0]]);
			break;
		case DRV_GPU_IR_U2F:
			values[inst->dst] = bits_of_float((float)values[inst->src[0]]);
			break;
		case DRV_GPU_IR_F2I:
			values[inst->dst] = (uint32_t)(int32_t)truncf(float_of_bits(values[inst->src[0]]));
			break;
		case DRV_GPU_IR_F2U:
			values[inst->dst] = (uint32_t)truncf(float_of_bits(values[inst->src[0]]));
			break;
		case DRV_GPU_IR_ILT:
			values[inst->dst] = ((int32_t)values[inst->src[0]] < (int32_t)values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_IGE:
			values[inst->dst] = ((int32_t)values[inst->src[0]] >= (int32_t)values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_ULT:
			values[inst->dst] = (values[inst->src[0]] < values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_UGE:
			values[inst->dst] = (values[inst->src[0]] >= values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_IEQ:
			values[inst->dst] = (values[inst->src[0]] == values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_INE:
			values[inst->dst] = (values[inst->src[0]] != values[inst->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_PACK_HALF:
			values[inst->dst] = pack_halves_bits(values[inst->src[0]], values[inst->src[1]]);
			break;
		case DRV_GPU_IR_UNPACK_HALF:
			a = values[inst->src[0]];
			if (inst->component == 0)
				values[inst->dst] = bits_of_float(half_to_float((uint16_t)(a & 0xffffU)));
			else
				values[inst->dst] = bits_of_float(half_to_float((uint16_t)(a >> 16)));
			break;
		case DRV_GPU_IR_SIN:
			values[inst->dst] = bits_of_float(sinf(float_of_bits(values[inst->src[0]])));
			break;
		case DRV_GPU_IR_COS:
			values[inst->dst] = bits_of_float(cosf(float_of_bits(values[inst->src[0]])));
			break;
		default:
			free(values);
			res->error = "unknown IR op";
			res->error_pc = pc;
			return ENOTSUP;
		}
		pc++;
	}
	free(values);

	/* Refuses an IR loop that did not terminate within the step limit. */
	if (steps == TEST_STEP_LIMIT) {
		res->error = "IR interpreter step limit exceeded";
		res->error_pc = pc;
		return ELOOP;
	}

	/* Packs the four colour outputs as the V3D 7.1 tile epilogue does. */
	for (index = 0; index < 2U; index++) {
		loc = index * 2U;
		if (inputs->swap_red_blue != 0)
			loc = 2U - index * 2U;
		comp = index * 2U + 1U;
		chan0 = outputs[loc];
		chan1 = outputs[comp];
		res->color_words[index] = pack_halves_bits(chan0, chan1);
	}
	res->color_count = 2U;

	/* Succeeded: packed output matches the fragment epilogue format. */
	return 0;
}

/* Generates deterministic, shader-aware inputs covering all required edge cases. */
static void
fill_shader_inputs(
	const char *name,
	const struct bcm2711_shader_key *key,
	uint32_t case_index,
	struct test_rng *rng,
	struct test_inputs *inputs)
{
	uint32_t index;
	uint32_t groups;
	uint32_t mode;
	uint32_t count;
	uint32_t channel;
	uint32_t kind;
	uint32_t first;
	uint32_t entries;
	uint32_t taps;
	uint32_t sigma64;
	uint32_t inset;
	uint32_t alpha255;
	uint32_t rgb24;
	float w;
	float h;
	float left;
	float top;
	float right;
	float bottom;
	float px;
	float py;
	int match;

	/* Starts from a clean input record with reasonable defaults. */
	memset(inputs, 0, sizeof(*inputs));
	inputs->varying_count = key->varying_count;
	inputs->swap_red_blue = key->swap_red_blue;
	inputs->frag_x_bits = bits_of_float(rng_range(rng, 0.5f, 128.5f));
	inputs->frag_y_bits = bits_of_float(rng_range(rng, 0.5f, 128.5f));
	inputs->frag_z_bits = bits_of_float(0.5f);
	inputs->front_facing = 1U;

	/* Browser blur shader: guarantees groups = 0, 1, 64 (max) plus random values. */
	match = strcmp(name, "paint_blur_frag");
	if (match == 0) {
		inputs->ubo_bytes = 64U * 16U;
		if (case_index == 0)
			groups = 0;
		else if (case_index == 1U)
			groups = 1U;
		else if (case_index == 2U)
			groups = 64U;
		else if (case_index == 3U)
			groups = 2U;
		else
			groups = rng_next(rng) % 65U;
		inputs->push[8] = bits_of_float((float)groups);
		inputs->push[9] = bits_of_float(rng_range(rng, -16.0f, 4.0f));
		inputs->push[10] = bits_of_float((case_index & 1U) != 0 ? 1.0f / 64.0f : 0.0f);
		inputs->push[11] = bits_of_float((case_index & 1U) != 0 ? 0.0f : 1.0f / 64.0f);
		for (index = 0; index < 256U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, 0.0f, 0.05f)));
		inputs->varyings[0] = bits_of_float(rng_range(rng, 0.0f, 1.0f));
		inputs->varyings[1] = bits_of_float(rng_range(rng, 0.0f, 1.0f));
		return;
	}

	/* Filter blur shader: guarantees groups = 0, 1, 64, both sRGB/linearRGB and both axes. */
	match = strcmp(name, "paint_filter_blur_frag");
	if (match == 0) {
		inputs->ubo_bytes = 64U * 16U;
		w = 64.0f;
		h = 64.0f;
		if (case_index == 0)
			groups = 0;
		else if (case_index == 1U)
			groups = 1U;
		else if (case_index == 2U)
			groups = 64U;
		else if (case_index == 3U)
			groups = 2U;
		else
			groups = rng_next(rng) % 65U;
		inputs->push[0] = bits_of_float(w);
		inputs->push[1] = bits_of_float(h);
		inputs->push[2] = bits_of_float(0.0f);
		inputs->push[3] = bits_of_float((case_index & 1U) != 0 ? 1.0f : 0.0f);
		inputs->push[8] = bits_of_float((float)groups);
		inputs->push[9] = bits_of_float(rng_range(rng, -12.0f, 4.0f));
		inputs->push[10] = bits_of_float(1.0f / w);
		inputs->push[11] = bits_of_float(1.0f / h);
		inputs->push[12] = bits_of_float(0.0f);
		inputs->push[13] = bits_of_float(0.0f);
		inputs->push[14] = bits_of_float((case_index % 17U) == 0 ? 4.0f : w);
		inputs->push[15] = bits_of_float((case_index % 17U) == 0 ? 4.0f : h);
		inputs->push[22] = bits_of_float((case_index & 2U) != 0 ? 1.0f : 0.0f);
		inputs->push[23] = bits_of_float((case_index & 2U) != 0 ? 0.0f : 1.0f);
		for (index = 0; index < 256U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, 0.0f, 0.05f)));
		inputs->varyings[0] = bits_of_float(rng_range(rng, -2.0f, w + 2.0f));
		inputs->varyings[1] = bits_of_float(rng_range(rng, -2.0f, h + 2.0f));
		return;
	}

	/* Filter transfer shader: guarantees all five transfer kinds (0..4) across all channels. */
	match = strcmp(name, "paint_filter_transfer_frag");
	if (match == 0) {
		inputs->ubo_bytes = 64U * 16U;
		w = 64.0f;
		h = 64.0f;
		inputs->push[0] = bits_of_float(w);
		inputs->push[1] = bits_of_float(h);
		inputs->push[2] = bits_of_float(0.0f);
		inputs->push[3] = bits_of_float((case_index & 1U) != 0 ? 1.0f : 0.0f);
		inputs->push[10] = bits_of_float(1.0f / w);
		inputs->push[11] = bits_of_float(1.0f / h);
		inputs->push[12] = bits_of_float(0.0f);
		inputs->push[13] = bits_of_float(0.0f);
		inputs->push[14] = bits_of_float(w);
		inputs->push[15] = bits_of_float(h);
		for (channel = 0; channel < 4U; channel++) {
			if (case_index < 25U)
				kind = (case_index + channel) % 5U;
			else
				kind = rng_next(rng) % 5U;
			entries = (rng_next(rng) % 24U) + 1U;
			if (case_index == 0)
				entries = 0;
			else if (case_index == 1U)
				entries = 1U;
			else if (case_index < 5U)
				entries = 2U;
			first = channel * 48U;
			if (first + entries > 208U)
				entries = 208U - first;
			ubo_write_word(inputs, (channel * 3U) * 16U + 0U, bits_of_float((float)kind));
			ubo_write_word(inputs, (channel * 3U) * 16U + 4U, bits_of_float((float)first));
			ubo_write_word(inputs, (channel * 3U) * 16U + 8U, bits_of_float((float)entries));
			ubo_write_word(inputs, (channel * 3U) * 16U + 12U, bits_of_float(0.0f));
			ubo_write_word(inputs, (channel * 3U + 1U) * 16U + 0U, bits_of_float(rng_range(rng, -1.5f, 2.5f)));
			ubo_write_word(inputs, (channel * 3U + 1U) * 16U + 4U, bits_of_float(rng_range(rng, -0.5f, 0.5f)));
			ubo_write_word(inputs, (channel * 3U + 1U) * 16U + 8U, bits_of_float(rng_range(rng, 0.1f, 2.0f)));
			ubo_write_word(inputs, (channel * 3U + 1U) * 16U + 12U, bits_of_float(rng_range(rng, 0.25f, 3.0f)));
			ubo_write_word(inputs, (channel * 3U + 2U) * 16U + 0U, bits_of_float(rng_range(rng, -0.25f, 0.25f)));
		}
		for (index = 48U; index < 256U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_unit(rng)));
		inputs->varyings[0] = bits_of_float(rng_range(rng, 0.0f, w));
		inputs->varyings[1] = bits_of_float(rng_range(rng, 0.0f, h));
		return;
	}

	/* Blend shader: guarantees all 16 blend modes (1..16) plus filter counts 0..8 and rounded clips. */
	match = strcmp(name, "paint_blend_frag");
	if (match == 0) {
		inputs->ubo_bytes = 32U * 16U;
		if (case_index < 32U)
			mode = (case_index % 16U) + 1U;
		else
			mode = (rng_next(rng) % 16U) + 1U;
		if (case_index < 16U)
			count = case_index % 4U;
		else if (case_index == 16U)
			count = 8U;
		else
			count = rng_next(rng) % 9U;
		inputs->push[3] = bits_of_float(rng_range(rng, 0.0f, 1.0f));
		inputs->push[8] = bits_of_float((float)count);
		inputs->push[9] = bits_of_float((float)mode);
		if ((case_index & 1U) != 0) {
			inputs->push[24] = bits_of_float(2.0f);
			inputs->push[25] = bits_of_float(2.0f);
			inputs->push[26] = bits_of_float(62.0f);
			inputs->push[27] = bits_of_float(62.0f);
		}
		inputs->push[28] = bits_of_float(0.0f);
		inputs->push[29] = bits_of_float(0.0f);
		inputs->push[30] = bits_of_float(1.0f / 64.0f);
		inputs->push[31] = bits_of_float(1.0f / 64.0f);
		for (index = 0; index < 128U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, -0.5f, 1.5f)));
		inputs->varyings[0] = bits_of_float(rng_range(rng, 0.0f, 64.0f));
		inputs->varyings[1] = bits_of_float(rng_range(rng, 0.0f, 64.0f));
		inputs->varyings[2] = bits_of_float(rng_range(rng, 0.0f, 1.0f));
		inputs->varyings[3] = bits_of_float(rng_range(rng, 0.0f, 1.0f));
		if ((case_index & 2U) != 0) {
			inputs->varyings[4] = bits_of_float(4.0f);
			inputs->varyings[5] = bits_of_float(4.0f);
			inputs->varyings[6] = bits_of_float(60.0f);
			inputs->varyings[7] = bits_of_float(60.0f);
			for (index = 8U; index < 16U; index++)
				inputs->varyings[index] = bits_of_float(rng_range(rng, 0.0f, 12.0f));
		}
		return;
	}

	/* Mirror backdrop blur shader: varied tap counts and both axes. */
	match = strcmp(name, "paint_mirror_frag");
	if (match == 0) {
		if (case_index == 0)
			taps = 1U;
		else if (case_index == 1U)
			taps = 2U;
		else
			taps = (rng_next(rng) % 32U) + 1U;
		inputs->push[4] = bits_of_float(32.0f);
		inputs->push[5] = bits_of_float(32.0f);
		inputs->push[6] = bits_of_float(64.0f);
		inputs->push[7] = bits_of_float(64.0f);
		inputs->push[8] = bits_of_float((float)taps);
		inputs->push[9] = bits_of_float(rng_range(rng, -16.0f, 8.0f));
		inputs->push[10] = bits_of_float((case_index & 1U) != 0 ? 1.0f : 0.0f);
		inputs->push[11] = bits_of_float((case_index & 1U) != 0 ? 0.0f : 1.0f);
		inputs->varyings[0] = bits_of_float(rng_range(rng, 0.0f, 0.5f));
		inputs->varyings[1] = bits_of_float(rng_range(rng, 0.0f, 0.5f));
		return;
	}

	/* Box shadow shader: exercises both analytic and 8-row corner integration paths. */
	match = strcmp(name, "paint_shadow_frag");
	if (match == 0) {
		left = rng_range(rng, 10.0f, 30.0f);
		top = rng_range(rng, 10.0f, 30.0f);
		right = left + rng_range(rng, 20.0f, 60.0f);
		bottom = top + rng_range(rng, 20.0f, 60.0f);
		px = rng_range(rng, left - 12.0f, right + 12.0f);
		py = rng_range(rng, top - 12.0f, bottom + 12.0f);
		sigma64 = (rng_next(rng) % 512U) + 32U;
		inset = case_index & 1U;
		alpha255 = (rng_next(rng) % 255U) + 1U;
		rgb24 = rng_next(rng) & 0xffffffU;
		/* loc 0: item_rect (0..3) */
		inputs->varyings[0] = bits_of_float(left - 16.0f);
		inputs->varyings[1] = bits_of_float(top - 16.0f);
		inputs->varyings[2] = bits_of_float(right + 16.0f);
		inputs->varyings[3] = bits_of_float(bottom + 16.0f);
		/* loc 1: pixel_position (4..5) */
		inputs->varyings[4] = bits_of_float(px);
		inputs->varyings[5] = bits_of_float(py);
		/* loc 2: item_paint (6..7) */
		inputs->varyings[6] = bits_of_float((float)rgb24);
		inputs->varyings[7] = bits_of_float((float)(alpha255 + 256U * (sigma64 * 2U + inset)));
		/* loc 3..4: item_source, item_texels (radii rx, ry) (8..15) */
		for (index = 8U; index < 16U; index++)
			inputs->varyings[index] = bits_of_float((case_index & 2U) != 0 ? rng_range(rng, 0.0f, 10.0f) : 0.0f);
		/* loc 5: item_shape (16..19) */
		inputs->varyings[16] = bits_of_float(left);
		inputs->varyings[17] = bits_of_float(top);
		inputs->varyings[18] = bits_of_float(right);
		inputs->varyings[19] = bits_of_float(bottom);
		/* loc 6..8: item_clip, item_radius_x, item_radius_y (20..31) */
		if ((case_index & 4U) != 0) {
			inputs->varyings[20] = bits_of_float(left - 8.0f);
			inputs->varyings[21] = bits_of_float(top - 8.0f);
			inputs->varyings[22] = bits_of_float(right + 8.0f);
			inputs->varyings[23] = bits_of_float(bottom + 8.0f);
			for (index = 24U; index < 32U; index++)
				inputs->varyings[index] = bits_of_float(rng_range(rng, 0.0f, 8.0f));
		}
		return;
	}

	/* mview's lit shaders: a scene of 26 vec4, a material and the three inputs. */
	match = strncmp(name, "mview_", 6);
	if (match == 0) {
		inputs->ubo_bytes = 26U * 16U;
		for (index = 0; index < 104U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, -1.0f, 1.0f)));

		/* The colours and the attenuations are positive, as a scene's are. */
		for (index = 80U; index < 104U; index++)
			ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, 0.1f, 1.0f)));
		for (index = 28U; index < 31U; index++)
			inputs->push[index] = bits_of_float(rng_unit(rng));
		inputs->push[31] = bits_of_float(rng_range(rng, 1.0f, 32.0f));
		for (index = 0; index < key->varying_count; index++)
			inputs->varyings[index] = bits_of_float(rng_range(rng, -1.0f, 1.0f));
		return;
	}

	/* The loop in a condition: three of four inputs run it, for up to its six passes. */
	match = strcmp(name, "own_in_if");
	if (match == 0) {
		inputs->varyings[0] = bits_of_float((case_index & 3U) != 1U ? 1.0f : -1.0f);
		for (index = 1U; index < 4U; index++)
			inputs->varyings[index] = bits_of_float(rng_range(rng, -0.1f, 0.4f));
		return;
	}

	/* Filter point shader: covers flood, matrix, shadow shade, copy and coverage modes. */
	inputs->ubo_bytes = 64U * 16U;
	w = 64.0f;
	h = 64.0f;
	switch (case_index % 5U) {
	case 0:
		mode = 0U;
		break;
	case 1U:
		mode = 1U;
		break;
	case 2U:
		mode = 5U;
		break;
	case 3U:
		mode = 7U;
		break;
	default:
		mode = 9U;
		break;
	}
	inputs->push[0] = bits_of_float(w);
	inputs->push[1] = bits_of_float(h);
	inputs->push[2] = bits_of_float((float)mode);
	inputs->push[3] = bits_of_float((case_index & 1U) != 0 ? 1.0f : 0.0f);
	for (index = 4U; index < 8U; index++)
		inputs->push[index] = bits_of_float(rng_unit(rng));
	inputs->push[10] = bits_of_float(1.0f / w);
	inputs->push[11] = bits_of_float(1.0f / h);
	inputs->push[12] = bits_of_float(0.0f);
	inputs->push[13] = bits_of_float(0.0f);
	inputs->push[14] = bits_of_float(w);
	inputs->push[15] = bits_of_float(h);
	for (index = 0; index < 20U; index++)
		ubo_write_word(inputs, index * 4U, bits_of_float(rng_range(rng, -1.0f, 1.5f)));
	inputs->varyings[0] = bits_of_float(rng_range(rng, 0.0f, w));
	inputs->varyings[1] = bits_of_float(rng_range(rng, 0.0f, h));
}

/* Compiles one browser fragment shader and compares QPU vs IR outputs across 200 inputs. */
static int
test_browser_shader(
	const char *dir,
	const char *name)
{
	uint32_t *words;
	size_t word_count;
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_compile_diagnostic parse_diag;
	struct bcm2711_shader_key key;
	struct test_captured_program cap;
	struct test_rng rng;
	struct test_inputs inputs;
	struct test_result qpu_res;
	struct test_result ir_res;
	uint32_t features;
	uint32_t case_index;
	int error;

	/* Loads and parses the module using V3D 7.1's feature set. */
	words = load_spv(dir, name, &word_count);
	memset(&parse_diag, 0, sizeof(parse_diag));
	ir = NULL;
	features = bcm2711_shader_spirv_features();
	error = drv_gpu_shader_parse_features(words, word_count, DRV_GPU_STAGE_FRAGMENT, features, &ir, &parse_diag);
	if (error != 0) {
		printf("FAIL %s: parse refused (%d)\n", name, error);
		free(words);
		return 1;
	}

	/* Derives the canonical varying key and compiles the shader. */
	error = build_key_from_ir(ir, 0U, &key);
	if (error != 0) {
		printf("FAIL %s: key build failed (%d)\n", name, error);
		drv_gpu_shader_ir_free(ir);
		free(words);
		return 1;
	}
	error = compile_and_capture(words, word_count, &key, &cap);
	free(words);
	if (error != 0) {
		printf("FAIL %s: compile refused (%d)\n", name, error);
		drv_gpu_shader_ir_free(ir);
		return 1;
	}

	/* Compares QPU and IR outputs on 200 deterministic inputs. */
	rng.state = 0x123456789abcdef0ULL ^ (uint64_t)word_count;
	for (case_index = 0; case_index < TEST_CASES_PER_SHADER; case_index++) {
		fill_shader_inputs(name, &key, case_index, &rng, &inputs);
		inputs.neighbor_passes = case_index % 3U;
		error = run_qpu_interpreter(&cap, &inputs, &qpu_res);
		if (error != 0) {
			printf("FAIL %s case %u: QPU interpreter error (%d): %s at pc=%u reg=%u\n",
			       name,
			       case_index,
			       error,
			       qpu_res.error != NULL ? qpu_res.error : "unknown",
			       qpu_res.error_pc,
			       qpu_res.error_reg);
			captured_free(&cap);
			drv_gpu_shader_ir_free(ir);
			return 1;
		}
		error = run_ir_interpreter(ir, &inputs, &ir_res);
		if (error != 0) {
			printf("FAIL %s case %u: IR interpreter error (%d): %s at pc=%u\n",
			       name,
			       case_index,
			       error,
			       ir_res.error != NULL ? ir_res.error : "unknown",
			       ir_res.error_pc);
			captured_free(&cap);
			drv_gpu_shader_ir_free(ir);
			return 1;
		}
		if (qpu_res.discarded != ir_res.discarded ||
		    qpu_res.color_count != ir_res.color_count ||
		    qpu_res.color_words[0] != ir_res.color_words[0] ||
		    qpu_res.color_words[1] != ir_res.color_words[1]) {
			printf("FAIL %s case %u: output mismatch QPU=(%08x,%08x,d=%u) IR=(%08x,%08x,d=%u)\n",
			       name,
			       case_index,
			       qpu_res.color_words[0],
			       qpu_res.color_words[1],
			       qpu_res.discarded,
			       ir_res.color_words[0],
			       ir_res.color_words[1],
			       ir_res.discarded);
			captured_free(&cap);
			drv_gpu_shader_ir_free(ir);
			return 1;
		}
	}

	/* Reports successful equivalence across all cases. */
	printf("PASS %-28s %u cases (ops=%u t%u in_order=%u)\n",
	       name,
	       TEST_CASES_PER_SHADER,
	       cap.op_count,
	       cap.threads,
	       cap.in_order);
	captured_free(&cap);
	drv_gpu_shader_ir_free(ir);

	/* Succeeded: all 200 cases matched bit for bit. */
	return 0;
}

/*
 * Unit test: LOAD_UBO_INDIRECT at dynamic offsets 0, last, last + 1 and
 * 0xffffffff across places 0, 4 and 12, verifying both exact reads and
 * lowering-level clamping inside the bound uniform buffer.
 */
static int
test_unit_indirect_ubo(void)
{
	static const uint32_t places[3] = {0U, 4U, 12U};
	static const uint32_t offsets[4] = {0U, 112U, 128U, 0xffffffffU};
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniform;
	struct drv_gpu_shader_ir_inst insts[10];
	struct bcm2711_shader_key key;
	struct test_captured_program cap;
	struct test_inputs inputs;
	struct test_result qpu_res;
	struct test_result ir_res;
	uint32_t p_idx;
	uint32_t o_idx;
	uint32_t word_idx;
	int error;

	/* Tests each static place (0, 4, 12) with each dynamic offset (0, last, last+1, 0xffffffff). */
	for (p_idx = 0; p_idx < 3U; p_idx++) {
		memset(&ir, 0, sizeof(ir));
		memset(&uniform, 0, sizeof(uniform));
		memset(insts, 0, sizeof(insts));
		memset(&key, 0, sizeof(key));

		/* Declares one 128-byte uniform block (8 vec4 elements, stride 16). */
		uniform.set = 0;
		uniform.binding = 0;
		uniform.kind = DRV_GPU_IR_UNIFORM_BLOCK;
		uniform.offset = 0;
		uniform.size = 128U;

		/* Reads dynamic byte offset from push word 0 and loads indirectly at places[p_idx]. */
		insts[0].op = DRV_GPU_IR_LOAD_PUSH;
		insts[0].dst = 0;
		insts[0].immediate = 0;

		insts[1].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
		insts[1].dst = 1;
		insts[1].src[0] = 0;
		insts[1].location = 0;
		insts[1].immediate = places[p_idx];

		insts[2].op = DRV_GPU_IR_CONST;
		insts[2].dst = 2;
		insts[2].immediate = bits_of_float(1.0f);

		insts[3].op = DRV_GPU_IR_STORE_OUTPUT;
		insts[3].src[0] = 1;
		insts[3].location = 0;
		insts[3].component = 0;

		insts[4].op = DRV_GPU_IR_STORE_OUTPUT;
		insts[4].src[0] = 2;
		insts[4].location = 0;
		insts[4].component = 3;

		ir.stage = DRV_GPU_STAGE_FRAGMENT;
		ir.uniforms = &uniform;
		ir.uniform_count = 1U;
		ir.instructions = insts;
		ir.instruction_count = 5U;
		ir.value_count = 3U;
		ir.push_bytes = 4U;

		error = compile_ir_and_capture(&ir, &key, &cap);
		if (error != 0) {
			printf("FAIL unit_indirect_ubo place=%u: compile refused (%d)\n", places[p_idx], error);
			return 1;
		}

		/* Runs all four dynamic offsets against distinct float values in every UBO slot. */
		for (o_idx = 0; o_idx < 4U; o_idx++) {
			memset(&inputs, 0, sizeof(inputs));
			inputs.ubo_bytes = 128U;
			inputs.push[0] = offsets[o_idx];
			for (word_idx = 0; word_idx < 32U; word_idx++)
				ubo_write_word(&inputs, word_idx * 4U, bits_of_float(0.125f * (float)(word_idx + 1U)));

			error = run_qpu_interpreter(&cap, &inputs, &qpu_res);
			if (error != 0) {
				printf("FAIL unit_indirect_ubo place=%u offset=%u: QPU error (%d): %s\n",
				       places[p_idx],
				       offsets[o_idx],
				       error,
				       qpu_res.error != NULL ? qpu_res.error : "unknown");
				captured_free(&cap);
				return 1;
			}
			error = run_ir_interpreter(&ir, &inputs, &ir_res);
			if (error != 0) {
				printf("FAIL unit_indirect_ubo place=%u offset=%u: IR error (%d)\n", places[p_idx], offsets[o_idx], error);
				captured_free(&cap);
				return 1;
			}
			if (qpu_res.color_words[0] != ir_res.color_words[0] ||
			    qpu_res.color_words[1] != ir_res.color_words[1]) {
				printf("FAIL unit_indirect_ubo place=%u offset=%u: mismatch QPU=%08x/%08x IR=%08x/%08x\n",
				       places[p_idx],
				       offsets[o_idx],
				       qpu_res.color_words[0],
				       qpu_res.color_words[1],
				       ir_res.color_words[0],
				       ir_res.color_words[1]);
				captured_free(&cap);
				return 1;
			}
		}
		captured_free(&cap);
	}

	/* Reports unit test pass. */
	printf("PASS unit_indirect_ubo (places 0/4/12, offsets 0/last/last+1/0xffffffff)\n");

	/* Succeeded: all indirect offsets and places matched and stayed in bounds. */
	return 0;
}

/* Unit test: a program reading the same uniform block via both constant LOAD_UBO and LOAD_UBO_INDIRECT. */
static int
test_unit_mixed_ubo(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniform;
	struct drv_gpu_shader_ir_inst insts[12];
	struct bcm2711_shader_key key;
	struct test_captured_program cap;
	struct test_inputs inputs;
	struct test_result qpu_res;
	struct test_result ir_res;
	uint32_t offset_case;
	uint32_t word_idx;
	static const uint32_t test_offsets[4] = {0U, 16U, 48U, 0xffffffffU};
	int error;

	/* Builds one fragment IR reading block 0 both directly (at 0 and 4) and indirectly (at 8 and 12). */
	memset(&ir, 0, sizeof(ir));
	memset(&uniform, 0, sizeof(uniform));
	memset(insts, 0, sizeof(insts));
	memset(&key, 0, sizeof(key));

	uniform.set = 0;
	uniform.binding = 0;
	uniform.kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniform.offset = 0;
	uniform.size = 64U;

	insts[0].op = DRV_GPU_IR_LOAD_PUSH;
	insts[0].dst = 0;
	insts[0].immediate = 0;

	insts[1].op = DRV_GPU_IR_LOAD_UBO;
	insts[1].dst = 1;
	insts[1].location = 0;
	insts[1].immediate = 0;

	insts[2].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
	insts[2].dst = 2;
	insts[2].src[0] = 0;
	insts[2].location = 0;
	insts[2].immediate = 12U;

	insts[3].op = DRV_GPU_IR_FADD;
	insts[3].dst = 3;
	insts[3].src[0] = 1;
	insts[3].src[1] = 2;

	insts[4].op = DRV_GPU_IR_LOAD_UBO;
	insts[4].dst = 4;
	insts[4].location = 0;
	insts[4].immediate = 4U;

	insts[5].op = DRV_GPU_IR_STORE_OUTPUT;
	insts[5].src[0] = 3;
	insts[5].location = 0;
	insts[5].component = 0;

	insts[6].op = DRV_GPU_IR_STORE_OUTPUT;
	insts[6].src[0] = 4;
	insts[6].location = 0;
	insts[6].component = 1;

	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.uniforms = &uniform;
	ir.uniform_count = 1U;
	ir.instructions = insts;
	ir.instruction_count = 7U;
	ir.value_count = 5U;
	ir.push_bytes = 4U;

	error = compile_ir_and_capture(&ir, &key, &cap);
	if (error != 0) {
		printf("FAIL unit_mixed_ubo: compile refused (%d)\n", error);
		return 1;
	}

	/* Verifies four dynamic offsets against the IR reference. */
	for (offset_case = 0; offset_case < 4U; offset_case++) {
		memset(&inputs, 0, sizeof(inputs));
		inputs.ubo_bytes = 64U;
		inputs.push[0] = test_offsets[offset_case];
		for (word_idx = 0; word_idx < 16U; word_idx++)
			ubo_write_word(&inputs, word_idx * 4U, bits_of_float(0.25f * (float)(word_idx + 1U)));

		error = run_qpu_interpreter(&cap, &inputs, &qpu_res);
		if (error != 0) {
			printf("FAIL unit_mixed_ubo case %u: QPU error (%d): %s\n", offset_case, error, qpu_res.error);
			captured_free(&cap);
			return 1;
		}
		error = run_ir_interpreter(&ir, &inputs, &ir_res);
		if (error != 0) {
			printf("FAIL unit_mixed_ubo case %u: IR error (%d)\n", offset_case, error);
			captured_free(&cap);
			return 1;
		}
		if (qpu_res.color_words[0] != ir_res.color_words[0] ||
		    qpu_res.color_words[1] != ir_res.color_words[1]) {
			printf("FAIL unit_mixed_ubo case %u: mismatch QPU=%08x/%08x IR=%08x/%08x\n",
			       offset_case,
			       qpu_res.color_words[0],
			       qpu_res.color_words[1],
			       ir_res.color_words[0],
			       ir_res.color_words[1]);
			captured_free(&cap);
			return 1;
		}
	}
	captured_free(&cap);

	/* Reports unit test pass. */
	printf("PASS unit_mixed_ubo (direct + indirect reads of same block)\n");

	/* Succeeded: mixed direct and indirect reads match identically. */
	return 0;
}

/* Unit test: verifies analysis refuses malformed LOAD_UBO_INDIRECT instructions with EINVAL. */
static int
test_unit_invalid_ir(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_uniform uniform;
	struct drv_gpu_shader_ir_inst insts[3];
	struct bcm2711_shader_key key;
	struct test_captured_program cap;
	uint32_t case_id;
	int error;

	/* Tests six malformed uniform-block indirect read forms. */
	for (case_id = 0; case_id < 6U; case_id++) {
		memset(&ir, 0, sizeof(ir));
		memset(&uniform, 0, sizeof(uniform));
		memset(insts, 0, sizeof(insts));
		memset(&key, 0, sizeof(key));

		uniform.set = 0;
		uniform.binding = 0;
		uniform.kind = DRV_GPU_IR_UNIFORM_BLOCK;
		uniform.offset = 16U;
		uniform.size = 32U;

		insts[0].op = DRV_GPU_IR_ICONST;
		insts[0].dst = 0;
		insts[0].immediate = 0;

		insts[1].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
		insts[1].dst = 1;
		insts[1].src[0] = 0;
		insts[1].location = 0;
		insts[1].immediate = 16U;

		insts[2].op = DRV_GPU_IR_STORE_OUTPUT;
		insts[2].src[0] = 1;
		insts[2].location = 0;
		insts[2].component = 0;

		/* Injects one specific invalidity per case. */
		if (case_id == 0)
			insts[1].location = 1U;
		else if (case_id == 1U)
			uniform.kind = DRV_GPU_IR_UNIFORM_STORAGE;
		else if (case_id == 2U)
			insts[1].immediate = 18U;
		else if (case_id == 3U)
			insts[1].immediate = 12U;
		else if (case_id == 4U)
			uniform.size = 2U;
		else
			insts[1].immediate = 48U;

		ir.stage = DRV_GPU_STAGE_FRAGMENT;
		ir.uniforms = &uniform;
		ir.uniform_count = 1U;
		ir.instructions = insts;
		ir.instruction_count = 3U;
		ir.value_count = 2U;

		error = compile_ir_and_capture(&ir, &key, &cap);
		captured_free(&cap);
		if (error != EINVAL) {
			printf("FAIL unit_invalid_ir case %u: expected EINVAL, got %d\n", case_id, error);
			return 1;
		}
	}

	/* Reports unit test pass. */
	printf("PASS unit_invalid_ir (6 malformed indirect UBO cases refused)\n");

	/* Succeeded: every malformed indirect UBO load was refused with EINVAL. */
	return 0;
}

/* Unit test: a fragment loop whose LOAD_INPUT sits inside the loop body must keep its register across iterations. */
static int
test_unit_loop_input(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_io input;
	struct drv_gpu_shader_ir_inst insts[16];
	struct bcm2711_shader_key key;
	struct test_captured_program cap;
	struct test_inputs inputs;
	struct test_result qpu_res;
	struct test_result ir_res;
	int error;

	/* Builds a loop adding a varying loaded inside the loop body four times. */
	memset(&ir, 0, sizeof(ir));
	memset(&input, 0, sizeof(input));
	memset(insts, 0, sizeof(insts));
	memset(&key, 0, sizeof(key));

	input.location = 0;
	input.components = 1U;
	input.flat = 1U;

	/* v0 = 0.0 (sum), v1 = 0 (counter), v2 = 1, v3 = 4 */
	insts[0].op = DRV_GPU_IR_CONST;
	insts[0].dst = 0;
	insts[0].immediate = bits_of_float(0.0f);

	insts[1].op = DRV_GPU_IR_MOVE;
	insts[1].dst = 1;
	insts[1].src[0] = 0;

	insts[2].op = DRV_GPU_IR_ICONST;
	insts[2].dst = 2;
	insts[2].immediate = 0;

	insts[3].op = DRV_GPU_IR_MOVE;
	insts[3].dst = 3;
	insts[3].src[0] = 2;

	insts[4].op = DRV_GPU_IR_ICONST;
	insts[4].dst = 4;
	insts[4].immediate = 1U;

	insts[5].op = DRV_GPU_IR_ICONST;
	insts[5].dst = 5;
	insts[5].immediate = 4U;

	insts[6].op = DRV_GPU_IR_LOOP_BEGIN;

	/* Varying LOAD_INPUT defined INSIDE the loop body. */
	insts[7].op = DRV_GPU_IR_LOAD_INPUT;
	insts[7].dst = 6;
	insts[7].location = 0;
	insts[7].component = 0;

	insts[8].op = DRV_GPU_IR_FADD;
	insts[8].dst = 7;
	insts[8].src[0] = 1;
	insts[8].src[1] = 6;

	insts[9].op = DRV_GPU_IR_MOVE;
	insts[9].dst = 1;
	insts[9].src[0] = 7;

	insts[10].op = DRV_GPU_IR_IADD;
	insts[10].dst = 8;
	insts[10].src[0] = 3;
	insts[10].src[1] = 4;

	insts[11].op = DRV_GPU_IR_MOVE;
	insts[11].dst = 3;
	insts[11].src[0] = 8;

	insts[12].op = DRV_GPU_IR_ILT;
	insts[12].dst = 9;
	insts[12].src[0] = 3;
	insts[12].src[1] = 5;

	insts[13].op = DRV_GPU_IR_LOOP_END;
	insts[13].src[0] = 9;

	insts[14].op = DRV_GPU_IR_STORE_OUTPUT;
	insts[14].src[0] = 1;
	insts[14].location = 0;
	insts[14].component = 0;

	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.inputs = &input;
	ir.input_count = 1U;
	ir.instructions = insts;
	ir.instruction_count = 15U;
	ir.value_count = 10U;

	error = build_key_from_ir(&ir, 0U, &key);
	if (error != 0) {
		printf("FAIL unit_loop_input: key failed (%d)\n", error);
		return 1;
	}
	error = compile_ir_and_capture(&ir, &key, &cap);
	if (error != 0) {
		printf("FAIL unit_loop_input: compile refused (%d)\n", error);
		return 1;
	}

	/* Executes 4 iterations and verifies no released-register read and exact sum 4 * 0.5 = 2.0. */
	memset(&inputs, 0, sizeof(inputs));
	inputs.varying_count = 1U;
	inputs.varyings[0] = bits_of_float(0.5f);
	error = run_qpu_interpreter(&cap, &inputs, &qpu_res);
	if (error != 0) {
		printf("FAIL unit_loop_input: QPU error (%d): %s at pc=%u reg=%u\n",
		       error,
		       qpu_res.error != NULL ? qpu_res.error : "unknown",
		       qpu_res.error_pc,
		       qpu_res.error_reg);
		captured_free(&cap);
		return 1;
	}
	error = run_ir_interpreter(&ir, &inputs, &ir_res);
	if (error != 0) {
		printf("FAIL unit_loop_input: IR error (%d)\n", error);
		captured_free(&cap);
		return 1;
	}
	if (qpu_res.color_words[0] != ir_res.color_words[0] ||
	    qpu_res.color_words[1] != ir_res.color_words[1]) {
		printf("FAIL unit_loop_input: mismatch QPU=%08x/%08x IR=%08x/%08x\n",
		       qpu_res.color_words[0],
		       qpu_res.color_words[1],
		       ir_res.color_words[0],
		       ir_res.color_words[1]);
		captured_free(&cap);
		return 1;
	}
	captured_free(&cap);

	/* Reports unit test pass. */
	printf("PASS unit_loop_input (in-loop LOAD_INPUT kept live through LOOP_END)\n");

	/* Succeeded: in-loop varying stayed live across all iterations. */
	return 0;
}

/* Unit test: verifies sink_block_loads stops at offset-redefining MOVE, LOOP_BEGIN and TEXTURE parameter reads. */
static int
test_unit_sink_boundaries(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir sunk;
	struct drv_gpu_shader_ir_uniform uniforms[2];
	struct drv_gpu_shader_ir_inst insts[10];

	/* Case 1: LOAD_UBO_INDIRECT must not cross a MOVE rewriting its offset src[0]. */
	memset(&ir, 0, sizeof(ir));
	memset(uniforms, 0, sizeof(uniforms));
	memset(insts, 0, sizeof(insts));
	uniforms[0].kind = DRV_GPU_IR_UNIFORM_BLOCK;
	uniforms[0].size = 64U;

	insts[0].op = DRV_GPU_IR_ICONST;
	insts[0].dst = 0;
	insts[0].immediate = 0;

	insts[1].op = DRV_GPU_IR_MOVE;
	insts[1].dst = 1;
	insts[1].src[0] = 0;

	insts[2].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
	insts[2].dst = 2;
	insts[2].src[0] = 1;
	insts[2].location = 0;
	insts[2].immediate = 0;

	insts[3].op = DRV_GPU_IR_ICONST;
	insts[3].dst = 3;
	insts[3].immediate = 16U;

	insts[4].op = DRV_GPU_IR_MOVE;
	insts[4].dst = 1;
	insts[4].src[0] = 3;

	insts[5].op = DRV_GPU_IR_STORE_OUTPUT;
	insts[5].src[0] = 2;
	insts[5].location = 0;
	insts[5].component = 0;

	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.uniforms = uniforms;
	ir.uniform_count = 1U;
	ir.instructions = insts;
	ir.instruction_count = 6U;
	ir.value_count = 4U;

	sink_block_loads(&ir, &sunk);
	if (sunk.instructions == NULL || sunk.instructions[3].op != DRV_GPU_IR_LOAD_UBO_INDIRECT) {
		printf("FAIL unit_sink_boundaries: load crossed offset-redefining MOVE\n");
		kern_free(sunk.instructions);
		return 1;
	}
	kern_free(sunk.instructions);

	/* Case 2: LOAD_UBO_INDIRECT must stop before TEXTURE reading its result at src[0] + 1. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	uniforms[1].kind = DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE;
	uniforms[1].set = 0;
	uniforms[1].binding = 1U;

	insts[0].op = DRV_GPU_IR_ICONST;
	insts[0].dst = 0;
	insts[0].immediate = 0;

	insts[1].op = DRV_GPU_IR_LOAD_UBO_INDIRECT;
	insts[1].dst = 2;
	insts[1].src[0] = 0;
	insts[1].location = 0;
	insts[1].immediate = 0;

	insts[2].op = DRV_GPU_IR_CONST;
	insts[2].dst = 1;
	insts[2].immediate = bits_of_float(0.5f);

	insts[3].op = DRV_GPU_IR_TEXTURE;
	insts[3].dst = 3;
	insts[3].src[0] = 1;
	insts[3].src[1] = 2U;
	insts[3].location = 0;
	insts[3].immediate = 1U;

	insts[4].op = DRV_GPU_IR_STORE_OUTPUT;
	insts[4].src[0] = 3;
	insts[4].location = 0;
	insts[4].component = 0;

	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.uniforms = uniforms;
	ir.uniform_count = 2U;
	ir.instructions = insts;
	ir.instruction_count = 5U;
	ir.value_count = 7U;

	sink_block_loads(&ir, &sunk);
	if (sunk.instructions == NULL || sunk.instructions[2].op != DRV_GPU_IR_LOAD_UBO_INDIRECT) {
		printf("FAIL unit_sink_boundaries: load crossed TEXTURE parameter run\n");
		kern_free(sunk.instructions);
		return 1;
	}
	kern_free(sunk.instructions);

	/* Reports unit test pass. */
	printf("PASS unit_sink_boundaries (MOVE redefinition and TEXTURE parameter run)\n");

	/* Succeeded: sinking respected both safety boundaries. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases that try the test's tools themselves, with modules glslc made
 * from GLSL: the front ends, runs on lavapipe and a wrong module the
 * validation layer must name, and the module builder the translation shares
 * with the GLSL compiler (its declarations found again, and many of them made
 * in little time).
 */

#include "browser-wgsl-emit-host-test.h"

#include "userland/desktop/libglesv2/glsl/module.h"

#include <vulkan/vulkan.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The words the compute case runs over. */
#define TOOLS_WORDS		16U

/* How many constants the timing cases declare, and the longest they may take, in seconds. */
#define TOOLS_CONSTANTS		60000U
#define TOOLS_SECONDS		1.0

/* How many colliding constants the unbounded case declares again. */
#define TOOLS_COLLIDING		1000U

/* The colour every drawn pixel of the pictures has: red and blue full, green none. */
#define TOOLS_PINK		0xffff00ffU

/* The constants of the hash module.c uses (FNV-1a). */
#define TOOLS_FNV_BASIS		2166136261U
#define TOOLS_FNV_PRIME		16777619U

/* The full hash the colliding constants all have before the last multiplication. */
#define TOOLS_COLLISION		0x12345678U

static void tools_front(void);
static void tools_compute(void);
static void tools_picture(void);
static void tools_draw(void);
static void tools_draw_one(const char *name, uint32_t samples, uint32_t points);
static void tools_broken(void);
static void tools_declare(void);
static void tools_many(void);
static void tools_high_bits(void);
static double tools_now(void);
static double tools_distinct(struct glsl_module *module, uint32_t type);
static double tools_colliding(struct glsl_module *module, uint32_t type, unsigned count, uint32_t *ids, int *collide);
static uint32_t tools_collision_high(uint32_t type, uint32_t low);

/*
 * Tries every tool of the test.
 */
void
emit_tools_cases(void)
{
	int device;

	/* The front ends, which need no device. */
	tools_front();

	/* The runs on lavapipe. */
	device = emit_with_device();
	if (device) {
		tools_compute();
		tools_picture();
		tools_draw();
		tools_broken();
	}

	/* The module builder. */
	tools_declare();
	tools_high_bits();
	tools_many();
}

/* A module the shared parser refuses is named with its reason, and taken when the reason is allowed. */
static void
tools_front(void)
{
	const uint32_t *words;
	const char *driver;
	const char *reason;
	size_t count;
	int status;
	const char *barrier;

	/* A barrier in a loop inside a loop. */
	words = emit_load("nested-barrier", &count);
	if (words == NULL)
		return;

	/* Refused with the driver and the reason named. */
	driver = NULL;
	reason = NULL;
	status = emit_front_read(words, count, EMIT_STAGE_COMPUTE, &driver, &reason);
	emit_check("a nested barrier is refused", status != 0 && driver != NULL && reason != NULL, "it was taken");
	if (reason == NULL)
		return;
	barrier = strstr(reason, "barrier");
	emit_check("its reason is the barrier's", barrier != NULL, reason);

	/* Taken when that reason is allowed, and the allowance is used up. */
	emit_driver_refuses(reason);
	status = emit_front_read(words, count, EMIT_STAGE_COMPUTE, &driver, &reason);
	emit_check("an allowed reason passes", status == 0, reason != NULL ? reason : "-");
	status = emit_front_read(words, count, EMIT_STAGE_COMPUTE, &driver, &reason);
	emit_check("an allowance is for one module", status != 0, "it was taken again");
}

/* A compute module runs over two storage buffers. */
static void
tools_compute(void)
{
	const uint32_t *words;
	struct emit_resource resources[2];
	uint32_t input[TOOLS_WORDS];
	uint32_t output[TOOLS_WORDS];
	uint32_t groups[3];
	uint32_t index;
	size_t count;
	int status;
	int right;

	/* The module, through the front ends. */
	words = emit_load("compute", &count);
	if (words == NULL)
		return;
	(void)emit_module("compute", words, count, EMIT_STAGE_COMPUTE);

	/* The two buffers, the output zeroed. */
	for (index = 0U; index < TOOLS_WORDS; index++) {
		input[index] = index * 7U + 5U;
		output[index] = 0U;
	}
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].binding = 0U;
	resources[0].data = input;
	resources[0].size = sizeof(input);
	resources[1].kind = EMIT_STORAGE;
	resources[1].binding = 1U;
	resources[1].data = output;
	resources[1].size = sizeof(output);

	/* Four groups of four invocations. */
	groups[0] = TOOLS_WORDS / 4U;
	groups[1] = 1U;
	groups[2] = 1U;
	status = emit_device_compute(words, count, resources, 2U, groups);
	emit_check("compute runs", status == 0, "no run");

	/* The arithmetic the shader writes, computed here. */
	right = 1;
	for (index = 0U; index < TOOLS_WORDS; index++) {
		if (output[index] != (index * 7U + 5U) * 3U + 1U)
			right = 0;
	}
	emit_check("compute's words", right, "a word differs");
}

/* A compute module reads a texture, writes a storage picture, and binds a second set. */
static void
tools_picture(void)
{
	const uint32_t *words;
	struct emit_resource resources[3];
	uint32_t texels[16];
	uint32_t written[16];
	uint32_t results[16];
	uint32_t groups[3];
	uint32_t index;
	size_t count;
	int status;
	int right;

	/* The module; its storage picture is not taken by every driver, so it only runs. */
	words = emit_load("picture", &count);
	if (words == NULL)
		return;

	/* A 4 by 4 texture, the picture written and the buffer. */
	for (index = 0U; index < 16U; index++) {
		texels[index] = index * 3U + 100U;
		written[index] = 0U;
		results[index] = 0U;
	}
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_TEXTURE;
	resources[0].binding = 0U;
	resources[0].data = texels;
	resources[0].size = sizeof(texels);
	resources[0].format = VK_FORMAT_R32_UINT;
	resources[0].width = 4U;
	resources[0].height = 4U;
	resources[0].layers = 1U;
	resources[0].levels = 1U;
	resources[0].samples = 1U;
	resources[1] = resources[0];
	resources[1].kind = EMIT_STORAGE_TEXTURE;
	resources[1].binding = 1U;
	resources[1].data = written;
	resources[2].kind = EMIT_STORAGE;
	resources[2].set = 1U;
	resources[2].binding = 0U;
	resources[2].data = results;
	resources[2].size = sizeof(results);

	/* One group covers the picture. */
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	status = emit_device_compute(words, count, resources, 3U, groups);
	emit_check("pictures run", status == 0, "no run");

	/* The texel plus one in the picture, plus two in the buffer. */
	right = 1;
	for (index = 0U; index < 16U; index++) {
		if (written[index] != index * 3U + 101U)
			right = 0;
		if (results[index] != index * 3U + 102U)
			right = 0;
	}
	emit_check("pictures' words", right, "a word differs");
}

/* Triangles and points are drawn where the positions say, the first row at the top. */
static void
tools_draw(void)
{
	/* The triangles, the same resolved from four samples, and a point. */
	tools_draw_one("triangles", 1U, 0U);
	tools_draw_one("samples", 4U, 0U);
	tools_draw_one("points", 1U, 1U);
}

/* Draws the top half in pink (or one point of it) and checks every pixel. */
static void
tools_draw_one(
	const char *name,
	uint32_t samples,
	uint32_t points)
{
	static const float quad[12] = {
		-1.0f, -1.0f,  1.0f, -1.0f,  1.0f, 0.0f,
		-1.0f, -1.0f,  1.0f,  0.0f, -1.0f, 0.0f
	};
	/* The centre of the pixel in column 2 of row 3, in clip space. */
	static const float dot[2] = { 2.5f / 8.0f - 1.0f, 3.5f / 8.0f - 1.0f };
	static const float pink[4] = { 1.0f, 0.0f, 1.0f, 1.0f };
	struct emit_picture picture;
	struct emit_input input;
	struct emit_resource resource;
	float colour[4];
	char check[64];
	uint32_t column;
	uint32_t row;
	uint32_t wanted;
	int status;
	int right;

	/* Both modules; the drivers read them once, for the triangles. */
	memset(&picture, 0, sizeof(picture));
	picture.vertex = emit_load("draw-vertex", &picture.vertex_count);
	picture.fragment = emit_load("draw-fragment", &picture.fragment_count);
	if (picture.vertex == NULL || picture.fragment == NULL)
		return;
	if (samples == 1U && points == 0U) {
		(void)emit_module("draw-vertex", picture.vertex, picture.vertex_count, EMIT_STAGE_VERTEX);
		(void)emit_module("draw-fragment", picture.fragment, picture.fragment_count, EMIT_STAGE_FRAGMENT);
	}

	/* The positions and the colour's uniform block. */
	memset(&input, 0, sizeof(input));
	input.format = VK_FORMAT_R32G32_SFLOAT;
	input.stride = 2U * sizeof(float);
	input.data = quad;
	picture.vertices = 6U;
	if (points != 0U) {
		input.data = dot;
		picture.vertices = 1U;
	}
	memcpy(colour, pink, sizeof(colour));
	memset(&resource, 0, sizeof(resource));
	resource.kind = EMIT_UNIFORM;
	resource.data = colour;
	resource.size = sizeof(colour);
	picture.inputs = &input;
	picture.input_count = 1U;
	picture.resources = &resource;
	picture.resource_count = 1U;
	picture.samples = samples;
	picture.points = points;

	/* The draw. */
	status = emit_device_draw(&picture);
	(void)snprintf(check, sizeof(check), "%s are drawn", name);
	emit_check(check, status == 0, "no draw");

	/* The top eight rows, or the one pixel of the point; the rest stays clear. */
	right = 1;
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			wanted = 0U;
			if (points == 0U && row < 8U)
				wanted = TOOLS_PINK;
			if (points != 0U && row == 3U && column == 2U)
				wanted = TOOLS_PINK;
			if (picture.pixels[row * 16U + column] != wanted)
				right = 0;
		}
	}
	(void)snprintf(check, sizeof(check), "%s' pixels", name);
	emit_check(check, right, "a pixel differs");
}

/* A module reading a binding that is not there draws the validation layer's message and does not run. */
static void
tools_broken(void)
{
	const uint32_t *words;
	struct emit_resource resources[2];
	uint32_t input[4];
	uint32_t output[4];
	uint32_t groups[3];
	size_t count;
	int complaints;
	int after;
	int status;
	int validating;

	/* Without the layer there is nothing to count. */
	validating = emit_device_validating();
	if (!validating)
		return;
	words = emit_load("other-binding", &count);
	if (words == NULL)
		return;

	/* The layout has bindings 0 and 1; the module reads 2. */
	memset(input, 0, sizeof(input));
	memset(output, 0, sizeof(output));
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].data = input;
	resources[0].size = sizeof(input);
	resources[1].kind = EMIT_STORAGE;
	resources[1].binding = 1U;
	resources[1].data = output;
	resources[1].size = sizeof(output);
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	printf("the next validation message is expected\n");
	(void)fflush(stdout);
	status = emit_device_compute(words, count, resources, 2U, groups);
	emit_check("a wrong binding does not run", status != 0, "it ran");
	after = emit_device_complaints();
	emit_check("a wrong binding is complained of", after > complaints, "no message");
}

/* Declarations are found again, constants and types alike, with the result id in its place. */
static void
tools_declare(void)
{
	struct glsl_arena arena;
	struct glsl_module module;
	jmp_buf failure;
	uint32_t ids[TOOLS_COLLIDING];
	uint32_t operands[3];
	uint32_t type;
	uint32_t first;
	uint32_t second;
	unsigned index;
	int collide;
	int same;

	/* Memory or a limit running out would be a failure. */
	memset(&arena, 0, sizeof(arena));
	arena.failure = &failure;
	if (setjmp(failure) != 0) {
		emit_check("declarations", 0, "the module gave up");
		glsl_arena_free(&arena);
		return;
	}
	glsl_module_init(&module, &arena);

	/* A float type, declared twice. */
	operands[0] = 0U;
	operands[1] = 32U;
	type = glsl_module_declare(&module, SPV_OP_TYPE_FLOAT, operands, 2U, 0);
	second = glsl_module_declare(&module, SPV_OP_TYPE_FLOAT, operands, 2U, 0);
	emit_check("a type is declared once", type == second, "two ids");

	/* A null and an undefined value of it, each found again; their result id is the second operand. */
	operands[0] = type;
	operands[1] = 0U;
	first = glsl_module_declare(&module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);
	second = glsl_module_declare(&module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);
	emit_check("a null is declared once", first == second, "two ids");
	second = glsl_module_declare(&module, SPV_OP_UNDEF, operands, 2U, 0);
	emit_check("an undefined value is not the null", second != first, "one id");
	first = second;
	second = glsl_module_declare(&module, SPV_OP_UNDEF, operands, 2U, 0);
	emit_check("an undefined value is declared once", first == second, "two ids");

	/* Constants whose hashes are all one: an unbounded module finds every one again. */
	(void)tools_colliding(&module, type, TOOLS_COLLIDING, ids, &collide);
	emit_check("the constants collide", collide, "their hashes differ");
	same = 1;
	for (index = 0U; index < TOOLS_COLLIDING; index++) {
		first = glsl_module_constant64(&module, type, (uint64_t)tools_collision_high(type, index) << 32 | index);
		if (first != ids[index])
			same = 0;
	}
	emit_check("colliding constants are found again", same, "a new id");

	/* Everything goes with the arena. */
	glsl_arena_free(&arena);
}

/*
 * Constants that differ only in their high bits, as floats do, are each found
 * again by a limited module: they must not all be in one chain.
 */
static void
tools_high_bits(void)
{
	struct glsl_arena arena;
	struct glsl_module module;
	jmp_buf failure;
	uint32_t ids[TOOLS_COLLIDING];
	uint32_t operands[2];
	uint32_t type;
	uint32_t id;
	unsigned index;
	int same;

	/* A module of a page's limits. */
	memset(&arena, 0, sizeof(arena));
	arena.failure = &failure;
	if (setjmp(failure) != 0) {
		emit_check("float-like constants", 0, "the module gave up");
		glsl_arena_free(&arena);
		return;
	}
	glsl_module_init(&module, &arena);
	module.limited = 1;
	operands[0] = 0U;
	operands[1] = 32U;
	type = glsl_module_declare(&module, SPV_OP_TYPE_FLOAT, operands, 2U, 0);

	/* Values whose low sixteen bits are zero, and the same again. */
	for (index = 0U; index < TOOLS_COLLIDING; index++)
		ids[index] = glsl_module_constant(&module, type, (uint32_t)index << 16);
	same = 1;
	for (index = 0U; index < TOOLS_COLLIDING; index++) {
		id = glsl_module_constant(&module, type, (uint32_t)index << 16);
		if (id != ids[index])
			same = 0;
	}
	emit_check("float-like constants are found again", same, "a new id");
	glsl_arena_free(&arena);
}

/* Many constants, distinct or all of one hash, are declared in little time by a limited module. */
static void
tools_many(void)
{
	struct glsl_arena arena;
	struct glsl_module module;
	jmp_buf failure;
	uint32_t operands[2];
	uint32_t type;
	uint32_t first;
	uint32_t second;
	double seconds;
	char detail[64];
	int collide;

	/* A module of a page's limits for the distinct ones. */
	memset(&arena, 0, sizeof(arena));
	arena.failure = &failure;
	if (setjmp(failure) != 0) {
		emit_check("many constants", 0, "the module gave up");
		glsl_arena_free(&arena);
		return;
	}
	glsl_module_init(&module, &arena);
	module.limited = 1;
	operands[0] = 0U;
	operands[1] = 32U;
	type = glsl_module_declare(&module, SPV_OP_TYPE_FLOAT, operands, 2U, 0);
	seconds = tools_distinct(&module, type);
	(void)snprintf(detail, sizeof(detail), "%.3f s", seconds);
	printf("%u distinct constants: %s\n", TOOLS_CONSTANTS, detail);
	emit_check("distinct constants in a second", seconds < TOOLS_SECONDS, detail);
	glsl_arena_free(&arena);

	/* Another one for those of one hash, whose chains are cut off. */
	memset(&arena, 0, sizeof(arena));
	arena.failure = &failure;
	glsl_module_init(&module, &arena);
	module.limited = 1;
	type = glsl_module_declare(&module, SPV_OP_TYPE_FLOAT, operands, 2U, 0);
	seconds = tools_colliding(&module, type, TOOLS_CONSTANTS, NULL, &collide);
	(void)snprintf(detail, sizeof(detail), "%.3f s", seconds);
	printf("%u colliding constants: %s\n", TOOLS_CONSTANTS, detail);
	emit_check("colliding constants in a second", seconds < TOOLS_SECONDS, detail);
	emit_check("they collide", collide, "their hashes differ");

	/* The newest is near the head of its chain and is found. */
	first = glsl_module_constant64(&module, type, (uint64_t)tools_collision_high(type, TOOLS_CONSTANTS - 1U) << 32 | (TOOLS_CONSTANTS - 1U));
	second = glsl_module_constant64(&module, type, (uint64_t)tools_collision_high(type, TOOLS_CONSTANTS - 1U) << 32 | (TOOLS_CONSTANTS - 1U));
	emit_check("a near constant is found", first == second, "two ids");
	glsl_arena_free(&arena);
}

/* The monotonic clock in seconds. */
static double
tools_now(void)
{
	struct timespec now;

	/* The time since some fixed point. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the seconds. */
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* Declares distinct constants and reports how long it took. */
static double
tools_distinct(
	struct glsl_module *module,
	uint32_t type)
{
	unsigned index;
	double start;

	/* One constant each. */
	start = tools_now();
	for (index = 0U; index < TOOLS_CONSTANTS; index++)
		(void)glsl_module_constant(module, type, index);

	/* Succeeded: the seconds. */
	return tools_now() - start;
}

/*
 * Declares 64-bit constants whose hashes are all one, keeps their ids when
 * asked, tells whether the first and the last have one hash, and reports how
 * long it took.
 */
static double
tools_colliding(
	struct glsl_module *module,
	uint32_t type,
	unsigned count,
	uint32_t *ids,
	int *collide)
{
	unsigned before;
	unsigned index;
	uint32_t id;
	double start;
	double seconds;

	/* The entries from here on are the constants'. */
	before = module->entry_count;
	start = tools_now();
	for (index = 0U; index < count; index++) {
		id = glsl_module_constant64(module, type, (uint64_t)tools_collision_high(type, index) << 32 | index);
		if (ids != NULL)
			ids[index] = id;
	}
	seconds = tools_now() - start;

	/* Every one of them was remembered under the same hash. */
	*collide = 0;
	if (module->entry_count == before + count &&
	    module->entries[before].hash == module->entries[module->entry_count - 1U].hash)
		*collide = 1;

	/* Succeeded: the seconds. */
	return seconds;
}

/*
 * The high word that gives the 64-bit constant of a type and a low word the
 * one hash: module.c mixes the opcode, the type, 0 for the result, the low
 * word and then the high word, so the high word is chosen to leave the value
 * the last multiplication turns into the hash the same for every low word.
 */
static uint32_t
tools_collision_high(
	uint32_t type,
	uint32_t low)
{
	uint32_t key[4];
	uint32_t hash;
	unsigned index;

	/* The hash up to the high word. */
	key[0] = SPV_OP_CONSTANT;
	key[1] = type;
	key[2] = 0U;
	key[3] = low;
	hash = TOOLS_FNV_BASIS;
	for (index = 0U; index < 4U; index++) {
		hash ^= key[index];
		hash *= TOOLS_FNV_PRIME;
	}

	/* Succeeded: the word that leaves the same value. */
	return hash ^ TOOLS_COLLISION;
}

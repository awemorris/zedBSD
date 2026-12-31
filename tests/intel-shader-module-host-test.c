/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of vkCreateShaderModule in the i915 and xe Vulkan executors.  A
 * module larger than the session's decoding scratch is made with every one
 * of its words, one larger than the executor accepts is answered as out of
 * memory without failing the command (a failed command loses the session),
 * and a malformed one fails the command.  What is allocated for the
 * decoding is freed.  It is built once for each driver (TEST_XE for xe).
 *
 * Build and run:
 *   sh tests/intel-shader-module-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef TEST_XE
#include "drivers/gpu/xe/vk/vk-pipeline.c"
#define test_session		xe_vk_session
#define test_shader		xe_gfx_shader
#define test_kind		xe_vk_object_kind
#define test_create		drv_xe_gfx_create_shader
#define test_insert		drv_xe_vk_object_insert
#else
#include "drivers/gpu/i915/vk/vk-pipeline.c"
#define test_session		i915_render_session
#define test_shader		i915_gfx_shader
#define test_kind		i915_vk_object_kind
#define test_create		drv_i915_gfx_create_shader
#define test_insert		drv_i915_object_insert
#endif

/* The decoding scratch of the session, and the room of the command and of its reply, in bytes. */
#define TEST_SCRATCH		(256U * 1024U)
#define TEST_STREAM		(8U * 1024U * 1024U)
#define TEST_REPLY		64U

/* The dwords of the command before the words. */
#define TEST_FRAME		16U

/* The identity the module is made under. */
#define TEST_IDENTITY		0x1234U

/* One module: its words, the size it says, and what the command answers. */
struct test_module {
	const char *name;
	uint32_t words;
	uint32_t bytes;
	int error;
	uint32_t result;
	int made;
};

static const struct test_module test_modules[] = {
	{ "small", 64U, 256U, 0, 0U, 1 },
	{ "larger than the scratch", 100000U, 400000U, 0, 0U, 1 },
	{ "the largest", 262144U, 1048576U, 0, 0U, 1 },
	{ "too large", 262145U, 1048580U, 0, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY, 0 },
	{ "part of a word", 64U, 254U, EINVAL, 0U, 0 },
	{ "no words", 0U, 0U, EINVAL, 0U, 0 },
	{ "shorter than it says", 64U, 65536U, EINVAL, 0U, 0 }
};

/* The command and its reply, the module the executor published last, and the allocations not freed yet. */
static uint32_t test_stream[TEST_STREAM / 4U];
static uint8_t test_answer[TEST_REPLY];
static struct test_shader *test_published;
static int test_allocations;

static uint32_t test_write(const struct test_module *module);
static unsigned test_run(const struct test_module *module);

/* Makes every module. */
int
main(void)
{
	unsigned failures;
	size_t index;

	/* Each module by a command of its own. */
	failures = 0U;
	for (index = 0U; index < sizeof(test_modules) / sizeof(test_modules[0]); index++)
		failures += test_run(&test_modules[index]);

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every module is answered as it should be. */
	printf("%u modules ok\n", (unsigned)index);
	return 0;
}

/* Stands in for the kernel's allocator, counting what is not freed. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	test_allocations++;
	return calloc(count, size);
}

/* Stands in for the kernel's release of an allocation. */
void
kern_free(
	void *memory)
{
	/* Nothing was allocated. */
	if (memory == NULL)
		return;

	/* One allocation less is held. */
	test_allocations--;
	free(memory);
}

/* Stands in for the kernel's log. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* Stands in for the session's table of objects: keeps the module published last. */
int
test_insert(
	struct test_session *session,
	enum test_kind kind,
	uint64_t handle,
	void *object)
{
	(void)session;
	(void)kind;

	/* A module under another identity is an error of the executor. */
	if (handle != TEST_IDENTITY)
		return EINVAL;

	/* Succeeded: the module is kept for the check. */
	test_published = object;
	return 0;
}

/* Writes the command of one module, as the Vulkan library sends it, and returns its dwords. */
static uint32_t
test_write(
	const struct test_module *module)
{
	uint32_t index;
	uint32_t at;

	/* The device and its presence, the structure's type, no chain and no flags. */
	memset(test_stream, 0, TEST_FRAME * 4U);
	at = 0U;
	test_stream[at] = 1U;
	at += 2U;
	test_stream[at] = 1U;
	at += 2U;
	test_stream[at] = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	at += 1U + 2U + 1U;

	/* The size it says, the count of its words and the words. */
	test_stream[at] = module->bytes;
	test_stream[at + 2U] = module->words;
	at += 4U;
	for (index = 0U; index < module->words; index++)
		test_stream[at + index] = index * 2654435761U;
	at += module->words;

	/* No allocator, the identity's presence and the identity. */
	memset(&test_stream[at], 0, 6U * 4U);
	test_stream[at + 2U] = 1U;
	test_stream[at + 4U] = TEST_IDENTITY;
	at += 6U;

	/* The dwords of the command. */
	return at;
}

/* Runs the command of one module and checks its answer. */
static unsigned
test_run(
	const struct test_module *module)
{
	static struct test_session session;
	static uint8_t scratch[TEST_SCRATCH];
	struct i915_wire_reader reader;
	struct i915_wire_writer reply;
	uint32_t result;
	uint32_t index;
	int made;
	int error;

	/* A session with its decoding scratch, and no module yet. */
	memset(&session, 0, sizeof(session));
	session.arena.base = scratch;
	session.arena.size = sizeof(scratch);
	test_published = NULL;
	test_allocations = 0;

	/* The command. */
	memset(&reader, 0, sizeof(reader));
	reader.base = (const uint8_t *)test_stream;
	reader.size = (size_t)test_write(module) * 4U;
	memset(test_answer, 0, sizeof(test_answer));
	memset(&reply, 0, sizeof(reply));
	reply.base = test_answer;
	reply.size = sizeof(test_answer);
	error = test_create(&session, &reader, &reply);

	/* A command that fails, or not, and the result in its reply. */
	memcpy(&result, test_answer, sizeof(result));
	if (error != module->error || result != module->result) {
		printf("FAIL %s: error %d, result %d\n", module->name, error, (int)result);
		return 1U;
	}

	/* The module alone is still allocated. */
	made = 0;
	if (test_published != NULL)
		made = 1;
	if (made != module->made || test_allocations != module->made) {
		printf("FAIL %s: made %d, %d allocations are left\n", module->name, made, test_allocations);
		return 1U;
	}

	/* A module that was not made has no words. */
	if (made == 0)
		return 0U;

	/* Every word of the module. */
	if (test_published->word_count != module->words) {
		printf("FAIL %s: %u words\n", module->name, (unsigned)test_published->word_count);
		return 1U;
	}
	for (index = 0U; index < module->words; index++) {
		if (test_published->words[index] != index * 2654435761U) {
			printf("FAIL %s: word %u\n", module->name, (unsigned)index);
			return 1U;
		}
	}
	kern_free(test_published);

	/* Succeeded: answered as it should be. */
	return 0U;
}

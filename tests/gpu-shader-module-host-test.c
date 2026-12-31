/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of vkCreateShaderModule in the Vulkan executors of the NVIDIA,
 * AMD, GHCI, Mali, PowerVR and VideoCore drivers.  A module larger than the
 * session's decoding scratch is made with every one of its words (where the
 * executor accepts one so large), one larger than the executor accepts is
 * answered as out of memory without failing the command (a failed command
 * loses the session), and a malformed one is refused.  What is allocated
 * for the decoding is freed.  It is built once for each driver (TEST_NVRTX,
 * TEST_AMDRDNA, TEST_GHCI, TEST_MALI, TEST_POWERVR or TEST_VIDEOCORE).
 *
 * Build and run:
 *   sh tests/gpu-shader-module-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The identities of the device and of the module. */
#define TEST_DEVICE		0x77U
#define TEST_IDENTITY		0x1234U

#if defined(TEST_NVRTX)

#include "drivers/gpu/nvrtx/vk/vk-layout.c"
#define TEST_SCRATCH		NVRTX_VK_ARENA_BYTES
#define TEST_LIMIT		LAYOUT_SHADER_BYTES
#define TEST_REFUSED_ERROR	0
#define TEST_REFUSED_RESULT	((uint32_t)VK_ERROR_INITIALIZATION_FAILED)
#define test_session		nvrtx_vk_session
#define test_shader		nvrtx_vk_shader

#elif defined(TEST_AMDRDNA)

#include "drivers/gpu/amdrdna/vk/vk-layout.c"
#define TEST_SCRATCH		AMDRDNA_VK_ARENA_BYTES
#define TEST_LIMIT		LAYOUT_SHADER_BYTES
#define TEST_REFUSED_ERROR	0
#define TEST_REFUSED_RESULT	((uint32_t)VK_ERROR_INITIALIZATION_FAILED)
#define test_session		amdrdna_vk_session
#define test_shader		amdrdna_vk_shader

#elif defined(TEST_GHCI)

#include "drivers/gpu/ghci/vk/vk-pipeline.c"
#define TEST_SCRATCH		GHCI_VK_ARENA_BYTES
#define TEST_LIMIT		(PIPELINE_MODULE_WORDS_MAX * 4U)
#define TEST_REFUSED_ERROR	EINVAL
#define TEST_REFUSED_RESULT	0U
#define test_session		ghci_vk_session
#define test_shader		ghci_vk_shader_module

#elif defined(TEST_MALI)

#include "drivers/gpu/mali/vk/vk-layout.c"
#define TEST_SCRATCH		MALI_VK_ARENA_BYTES
#define TEST_LIMIT		SHADER_BYTES_MAX
#define TEST_REFUSED_ERROR	0
#define TEST_REFUSED_RESULT	((uint32_t)VK_ERROR_INITIALIZATION_FAILED)
#define test_session		mali_vk_session
#define test_shader		mali_vk_shader

#elif defined(TEST_POWERVR)

#include "drivers/gpu/powervr/vk/vk-layout.c"
#define TEST_SCRATCH		POWERVR_VK_ARENA_BYTES
#define TEST_LIMIT		LAYOUT_SHADER_BYTES
#define TEST_REFUSED_ERROR	0
#define TEST_REFUSED_RESULT	((uint32_t)VK_ERROR_INITIALIZATION_FAILED)
#define test_session		powervr_vk_session
#define test_shader		powervr_vk_shader

#elif defined(TEST_VIDEOCORE)

#include "drivers/gpu/videocore/vk/vulkan-input.c"
#define TEST_SCRATCH		(256U * 1024U)
#define TEST_LIMIT		VULKAN_MODULE_BYTES
#define TEST_REFUSED_ERROR	ENOTSUP
#define TEST_REFUSED_RESULT	0U
#define test_session		bcm2711_vulkan_session
#define test_shader		bcm2711_vulkan_module

#endif

/* The room of the command and of its reply, in bytes. */
#define TEST_STREAM		(8U * 1024U * 1024U)
#define TEST_REPLY		64U

/* The dwords of the command before the words. */
#define TEST_FRAME		16U

/* How a module's size is taken from the driver's limit and scratch. */
enum test_size {
	TEST_SMALL,
	TEST_LARGEST,
	TEST_OVER_SCRATCH,
	TEST_TOO_LARGE,
	TEST_FAR_TOO_LARGE,
	TEST_PART_OF_A_WORD,
	TEST_NO_WORDS,
	TEST_SHORTER
};

/* The command and its reply, and the allocations not freed yet. */
static uint32_t test_stream[TEST_STREAM / 4U];
static uint8_t test_answer[TEST_REPLY];
static int test_allocations;

static uint32_t test_word(uint32_t index);
static uint32_t test_write(uint32_t words, uint32_t bytes);
static void test_open(struct test_session *session, uint8_t *scratch);
static int test_call(struct test_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static struct test_shader *test_find(struct test_session *session);
static void test_drop(struct test_session *session);
static unsigned test_run(const char *name, enum test_size size);

/* Makes every module. */
int
main(void)
{
	unsigned failures;

	/* Each module by a command of its own. */
	failures = 0U;
	failures += test_run("small", TEST_SMALL);
	failures += test_run("the largest", TEST_LARGEST);
	if (TEST_LIMIT > TEST_SCRATCH)
		failures += test_run("larger than the scratch", TEST_OVER_SCRATCH);
	failures += test_run("too large", TEST_TOO_LARGE);
	failures += test_run("far too large", TEST_FAR_TOO_LARGE);
	failures += test_run("part of a word", TEST_PART_OF_A_WORD);
	failures += test_run("no words", TEST_NO_WORDS);
	failures += test_run("shorter than it says", TEST_SHORTER);

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every module is answered as it should be. */
	printf("modules ok\n");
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

/* Stands in for the kernel's allocator of memory it does not clear. */
void *
kern_malloc(
	size_t size)
{
	test_allocations++;
	return malloc(size);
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

/* Gives the word of a module at an index: a SPIR-V header, then a pattern. */
static uint32_t
test_word(
	uint32_t index)
{
	/* The magic number, the bound and the reserved word of the header. */
	if (index == 0U)
		return 0x07230203U;
	if (index == 3U)
		return 1U;
	if (index == 4U)
		return 0U;

	/* Succeeded: a word that shows where it belongs. */
	return index * 2654435761U;
}

/* Writes the command of one module, as the Vulkan library sends it, and returns its dwords. */
static uint32_t
test_write(
	uint32_t words,
	uint32_t bytes)
{
	uint32_t index;
	uint32_t at;

	/* The device and its presence, the structure's type, no chain and no flags. */
	memset(test_stream, 0, TEST_FRAME * 4U);
	at = 0U;
	test_stream[at] = TEST_DEVICE;
	at += 2U;
	test_stream[at] = 1U;
	at += 2U;
	test_stream[at] = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	at += 1U + 2U + 1U;

	/* The size it says, the count of its words and the words. */
	test_stream[at] = bytes;
	test_stream[at + 2U] = words;
	at += 4U;
	for (index = 0U; index < words; index++)
		test_stream[at + index] = test_word(index);
	at += words;

	/* No allocator, the identity's presence and the identity. */
	memset(&test_stream[at], 0, 6U * 4U);
	test_stream[at + 2U] = 1U;
	test_stream[at + 4U] = TEST_IDENTITY;
	at += 6U;

	/* The dwords of the command. */
	return at;
}

#if defined(TEST_NVRTX)

/* A session with its decoding scratch. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return layout_create_shader(session, reader, reply);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct nvrtx_vk_object *object;

	object = nvrtx_vk_object_find(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return object->payload;
}

/* Destroys the published module. */
static void
test_drop(
	struct test_session *session)
{
	(void)nvrtx_vk_object_remove(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
}

#elif defined(TEST_AMDRDNA)

/* A session with its decoding scratch. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return layout_create_shader(session, reader, reply);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct amdrdna_vk_object *object;

	object = amdrdna_vk_object_find(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return object->payload;
}

/* Destroys the published module. */
static void
test_drop(
	struct test_session *session)
{
	(void)amdrdna_vk_object_remove(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
}

#elif defined(TEST_GHCI)

/* The device the modules are made on. */
static struct ghci_vk_device test_device;

/* A session with its decoding scratch and a device. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	struct ghci_vk_object *object;

	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
	object = NULL;
	if (ghci_vk_object_add(session, GHCI_VK_DEVICE, TEST_DEVICE, &test_device, &object) == 0)
		object->device = &test_device;
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return create_module(session, 1U, reader, reply);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct ghci_vk_object *object;

	object = ghci_vk_object_find(session, GHCI_VK_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return &object->as.module;
}

/* Frees the published module: its words and its record. */
static void
test_drop(
	struct test_session *session)
{
	struct ghci_vk_object *object;

	object = ghci_vk_object_find(session, GHCI_VK_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return;
	kern_free(object->as.module.words);
	kern_free(object);
}

#elif defined(TEST_MALI)

/* A session with its decoding scratch. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return create_shader(session, reader, reply);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct mali_vk_object *object;

	object = mali_vk_object_find(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return object->payload;
}

/* Destroys the published module. */
static void
test_drop(
	struct test_session *session)
{
	(void)mali_vk_object_remove(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
}

#elif defined(TEST_POWERVR)

/* A session with its decoding scratch. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return create_shader(session, reader, reply);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct powervr_vk_object *object;

	object = powervr_vk_object_find(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return object->payload;
}

/* Destroys the published module. */
static void
test_drop(
	struct test_session *session)
{
	(void)powervr_vk_object_remove(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
}

/* Stands in for the rewrite of input attachments: nothing to rewrite. */
int
drv_gpu_spirv_lower_input_attachments(
	const uint32_t *words,
	size_t count,
	uint32_t **output,
	size_t *output_count,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	(void)words;
	(void)count;
	(void)diagnostic;
	*output = NULL;
	*output_count = 0U;
	return 0;
}

/* Stands in for the lowering of storage images: nothing to lower. */
int
drv_gpu_spirv_lower_storage_images(
	const uint32_t *words,
	size_t count,
	uint32_t **output,
	size_t *output_count,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	(void)words;
	(void)count;
	(void)diagnostic;
	*output = NULL;
	*output_count = 0U;
	return 0;
}

/* Stands in for the compiler's workspace size. */
size_t
powervr_shader_workspace_size(void)
{
	return 16U;
}

/* Stands in for the compiler: the module has no compute entry. */
int
powervr_shader_read(
	const uint32_t *words,
	size_t count,
	uint32_t stage,
	const struct powervr_shader_key *key,
	struct powervr_shader_workspace *workspace,
	struct powervr_shader_program *program,
	struct powervr_ir_shader **shader)
{
	(void)words;
	(void)count;
	(void)stage;
	(void)key;
	(void)workspace;
	(void)program;
	(void)shader;
	return ENOTSUP;
}

#elif defined(TEST_VIDEOCORE)

/* Stands in for the image's layer count, which only an image view asks. */
uint32_t
bcm2711_vulkan_image_layers(
	const struct bcm2711_vulkan_resource *image)
{
	(void)image;
	return 0U;
}

/* Stands in for the depth format test, which only an image view asks. */
bool
bcm2711_vulkan_depth_format(
	VkFormat format)
{
	(void)format;
	return false;
}

/* Stands in for the colour format table, which only an image view asks. */
const struct bcm2711_vulkan_colour_format *
bcm2711_vulkan_colour_format(
	VkFormat format)
{
	(void)format;
	return NULL;
}

/* A device record the modules hold on to. */
static int test_device_payload;

/* Releases the device record: it is not allocated. */
static int
test_device_destroy(
	struct bcm2711_vulkan_session *session,
	void *payload)
{
	(void)session;
	(void)payload;
	return 0;
}

/* A session with its decoding scratch and a device. */
static void
test_open(
	struct test_session *session,
	uint8_t *scratch)
{
	struct bcm2711_vulkan_object *object;

	session->arena.base = scratch;
	session->arena.size = TEST_SCRATCH;
	(void)bcm2711_vulkan_object_publish(session, I915_VK_OBJ_DEVICE, TEST_DEVICE, &test_device_payload, test_device_destroy, &object);
}

/* Runs the driver's create. */
static int
test_call(
	struct test_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	int handled;

	return bcm2711_vulkan_input_dispatch(session, GPU_OP_CREATE_SHADER_MODULE, 1U, reader, reply, &handled);
}

/* Finds the module the create published. */
static struct test_shader *
test_find(
	struct test_session *session)
{
	struct bcm2711_vulkan_object *object;

	object = bcm2711_vulkan_object_find(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
	if (object == NULL)
		return NULL;
	return object->payload;
}

/* Destroys the published module. */
static void
test_drop(
	struct test_session *session)
{
	(void)bcm2711_vulkan_object_remove(session, I915_VK_OBJ_SHADER_MODULE, TEST_IDENTITY);
}

#endif

/* Runs the command of one module and checks its answer. */
static unsigned
test_run(
	const char *name,
	enum test_size size)
{
	static struct test_session session;
	static uint8_t scratch[TEST_SCRATCH];
	struct i915_wire_reader reader;
	struct i915_wire_writer reply;
	struct test_shader *shader;
	uint32_t expected_result;
	uint32_t result;
	uint32_t words;
	uint32_t bytes;
	uint32_t index;
	int expected_error;
	int expected_made;
	int held;
	int made;
	int error;

	/* The words and the size the module says, and what the command answers. */
	words = 64U;
	bytes = 256U;
	expected_error = 0;
	expected_result = 0U;
	expected_made = 1;
	switch (size) {
	case TEST_SMALL:
		break;
	case TEST_LARGEST:
		words = TEST_LIMIT / 4U;
		bytes = TEST_LIMIT;
		break;
	case TEST_OVER_SCRATCH:
		words = (TEST_SCRATCH + 4096U) / 4U;
		bytes = words * 4U;
		break;
	case TEST_TOO_LARGE:
		words = TEST_LIMIT / 4U + 1U;
		bytes = words * 4U;
		expected_result = (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY;
		expected_made = 0;
		break;
	case TEST_FAR_TOO_LARGE:
		if (TEST_LIMIT > TEST_SCRATCH)
			words = TEST_LIMIT / 4U + 65536U;
		else
			words = TEST_SCRATCH / 4U + 65536U;
		bytes = words * 4U;
		expected_result = (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY;
		expected_made = 0;
		break;
	case TEST_PART_OF_A_WORD:
		bytes = 254U;
		expected_error = TEST_REFUSED_ERROR;
		expected_result = TEST_REFUSED_RESULT;
		expected_made = 0;
		break;
	case TEST_NO_WORDS:
		words = 0U;
		bytes = 0U;
		expected_error = TEST_REFUSED_ERROR;
		expected_result = TEST_REFUSED_RESULT;
		expected_made = 0;
		break;
	case TEST_SHORTER:
		bytes = 65536U;
		expected_error = TEST_REFUSED_ERROR;
		expected_result = TEST_REFUSED_RESULT;
		expected_made = 0;
		break;
	}

	/* A session with its decoding scratch, and no module yet. */
	memset(&session, 0, sizeof(session));
	test_open(&session, scratch);
	held = test_allocations;

	/* The command. */
	memset(&reader, 0, sizeof(reader));
	reader.base = (const uint8_t *)test_stream;
	reader.size = (size_t)test_write(words, bytes) * 4U;
	memset(test_answer, 0, sizeof(test_answer));
	memset(&reply, 0, sizeof(reply));
	reply.base = test_answer;
	reply.size = sizeof(test_answer);
	error = test_call(&session, &reader, &reply);

	/* A command that fails, or not, and the result in its reply. */
	memcpy(&result, test_answer, sizeof(result));
	if (error != expected_error || result != expected_result) {
		printf("FAIL %s: error %d, result %d\n", name, error, (int)result);
		return 1U;
	}

	/* The module is published, or not. */
	shader = test_find(&session);
	made = 0;
	if (shader != NULL)
		made = 1;
	if (made != expected_made) {
		printf("FAIL %s: made %d\n", name, made);
		return 1U;
	}

	/* Every word of the module. */
	if (made != 0) {
		if (shader->word_count != words) {
			printf("FAIL %s: %u words\n", name, (unsigned)shader->word_count);
			return 1U;
		}
		for (index = 0U; index < words; index++) {
			if (shader->words[index] != test_word(index)) {
				printf("FAIL %s: word %u\n", name, (unsigned)index);
				return 1U;
			}
		}
		test_drop(&session);
	}

	/* Nothing is left of the command. */
	if (test_allocations != held) {
		printf("FAIL %s: %d allocations are left\n", name, test_allocations - held);
		return 1U;
	}

	/* Succeeded: answered as it should be. */
	return 0U;
}

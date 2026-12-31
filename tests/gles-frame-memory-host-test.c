/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the memory libGLESv2 holds for a frame (its buffer.c): what
 * is put aside while a frame is recorded stays until that frame is done,
 * with or without memory for the entry, and a place in the stream lies
 * inside its chunk whatever its size.  The Vulkan calls it reaches are
 * stand-ins below, which count what is destroyed; malloc is wrapped so that
 * a case can make it fail.
 */

#include "gles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the objects put aside. */
#define OBJECT_BYTES	65536U

/* The largest memory the device stand-in gives. */
#define DEVICE_BYTES	(64U * 1024U * 1024U)

/* How many cases failed. */
static int failures;

/* Whether malloc fails. */
static int malloc_fails;

/* The buffers and memories made and destroyed. */
static unsigned buffers_made;
static unsigned destroyed;

/* What the device was last asked for. */
static VkDeviceSize asked;

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size);
static void check(const char *name, int condition);
static void state_open(struct gles_state *state, struct zegl_display *display);
static void object_make(struct gles_garbage *object, uintptr_t name, void *mapped);
static void test_keep(void);
static void test_keep_without_memory(void);
static void test_stream(void);

/*
 * malloc, which fails while a case asks for it.
 */
void *
__wrap_malloc(
	size_t size)
{
	if (malloc_fails)
		return NULL;
	return __real_malloc(size);
}

/*
 * A buffer of the device stand-in: a name.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateBuffer(
	VkDevice device,
	const VkBufferCreateInfo *create,
	const VkAllocationCallbacks *allocator,
	VkBuffer *buffer)
{
	(void)device;
	(void)allocator;
	asked = create->size;
	buffers_made++;
	*buffer = (VkBuffer)(uintptr_t)(0x1000U + buffers_made);
	return VK_SUCCESS;
}

/*
 * What the last buffer needs: its size, of the one type of memory.
 */
VKAPI_ATTR void VKAPI_CALL
vkGetBufferMemoryRequirements(
	VkDevice device,
	VkBuffer buffer,
	VkMemoryRequirements *requirements)
{
	(void)device;
	(void)buffer;
	requirements->size = asked;
	requirements->alignment = 16U;
	requirements->memoryTypeBits = 1U;
}

/*
 * Memory of the device stand-in: the host's, up to DEVICE_BYTES.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *allocate,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *memory)
{
	void *bytes;

	(void)device;
	(void)allocator;
	if (allocate->allocationSize > DEVICE_BYTES)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	bytes = calloc(1U, (size_t)allocate->allocationSize);
	if (bytes == NULL)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*memory = (VkDeviceMemory)(uintptr_t)bytes;
	return VK_SUCCESS;
}

/*
 * Binds nothing.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindBufferMemory(
	VkDevice device,
	VkBuffer buffer,
	VkDeviceMemory memory,
	VkDeviceSize offset)
{
	(void)device;
	(void)buffer;
	(void)memory;
	(void)offset;
	return VK_SUCCESS;
}

/*
 * The memory's own bytes.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkMapMemory(
	VkDevice device,
	VkDeviceMemory memory,
	VkDeviceSize offset,
	VkDeviceSize size,
	VkMemoryMapFlags flags,
	void **mapped)
{
	(void)device;
	(void)offset;
	(void)size;
	(void)flags;
	*mapped = (void *)(uintptr_t)memory;
	return VK_SUCCESS;
}

/*
 * Counts a buffer destroyed.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyBuffer(
	VkDevice device,
	VkBuffer buffer,
	const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)buffer;
	(void)allocator;
	destroyed++;
}

/*
 * Counts a memory freed (the bytes stay, for the cases to look at).
 */
VKAPI_ATTR void VKAPI_CALL
vkFreeMemory(
	VkDevice device,
	VkDeviceMemory memory,
	const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)memory;
	(void)allocator;
	destroyed++;
}

/*
 * The device is idle at once; a frame still being recorded is not on it.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkDeviceWaitIdle(
	VkDevice device)
{
	(void)device;
	return VK_SUCCESS;
}

/*
 * No step is timed.
 */
uint64_t
gles_time_begin(void)
{
	return 0U;
}

/*
 * No step is timed.
 */
void
gles_time_end(
	const char *step,
	uint64_t started,
	size_t bytes)
{
	(void)step;
	(void)started;
	(void)bytes;
}

/*
 * Runs every case and reports whether all passed.
 */
int
main(void)
{
	/* The cases. */
	test_keep();
	test_keep_without_memory();
	test_stream();

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Prints a case's result and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* A case that did not hold is counted. */
	if (!condition) {
		failures++;
		printf("%s: FAIL\n", name);
		return;
	}

	/* The case held. */
	printf("%s: PASS\n", name);
}

/* A state that records frame 5 while frame 4 is done, over a device of one type of memory. */
static void
state_open(
	struct gles_state *state,
	struct zegl_display *display)
{
	memset(state, 0, sizeof(*state));
	memset(display, 0, sizeof(*display));
	state->display = display;
	state->frame = 5U;
	state->done = 4U;
	state->memory.memoryTypeCount = 1U;
	state->memory.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	destroyed = 0U;
}

/* A buffer object's device copy, of a size the spares take. */
static void
object_make(
	struct gles_garbage *object,
	uintptr_t name,
	void *mapped)
{
	memset(object, 0, sizeof(*object));
	object->buffer = (VkBuffer)name;
	object->memory = (VkDeviceMemory)(name + 1U);
	object->mapped = mapped;
	object->size = OBJECT_BYTES;
}

/* With memory for the entry, an object put aside waits for its frame and is then a spare. */
static void
test_keep(void)
{
	static struct gles_state state;
	static struct zegl_display display;
	static unsigned char bytes[OBJECT_BYTES];
	struct gles_garbage object;

	/* While the frame is recorded. */
	state_open(&state, &display);
	object_make(&object, 0x100U, bytes);
	gles_garbage_keep(&state, &object);
	gles_collect(&state);
	check("an object put aside waits for the frame", state.garbage != NULL && state.spare_count == 0U && destroyed == 0U);

	/* The frame done. */
	gles_frame_finished(&state, 1);
	check("an object put aside is reused after the frame", state.garbage == NULL && state.spare_count == 1U && destroyed == 0U);
}

/* Without memory for the entry, an object put aside is neither destroyed nor reused while the frame is recorded. */
static void
test_keep_without_memory(void)
{
	static struct gles_state state;
	static struct zegl_display display;
	static unsigned char bytes[OBJECT_BYTES];
	struct gles_garbage object;

	/* A copy that a spare could be made of. */
	state_open(&state, &display);
	object_make(&object, 0x200U, bytes);
	malloc_fails = 1;
	gles_garbage_keep(&state, &object);
	malloc_fails = 0;
	check("without memory a copy is not reused", state.spare_count == 0U);
	check("without memory a copy is not destroyed", destroyed == 0U);

	/* A buffer with memory of its own, which no spare is made of. */
	state_open(&state, &display);
	malloc_fails = 1;
	gles_throw_away(&state, (VkBuffer)(uintptr_t)0x300U, VK_NULL_HANDLE, VK_NULL_HANDLE, (VkDeviceMemory)(uintptr_t)0x301U);
	malloc_fails = 0;
	check("without memory a buffer is not destroyed", destroyed == 0U);
}

/* A place in the stream lies inside its chunk, also when its size and what is used add up past a size_t. */
static void
test_stream(void)
{
	static struct gles_state state;
	static struct zegl_display display;
	VkBuffer first_buffer;
	VkBuffer buffer;
	VkDeviceSize offset;
	unsigned char *first;
	unsigned char *place;

	/* The first place, and one after it in the same chunk. */
	state_open(&state, &display);
	first = gles_stream(&state, 64U, 16U, &first_buffer, &offset);
	check("a place in a new chunk", first != NULL && offset == 0U);
	place = gles_stream(&state, 16U, 16U, &buffer, &offset);
	check("a place after another", place == first + 64 && buffer == first_buffer && offset == 64U);

	/* Exactly the rest of the chunk, then one more byte. */
	place = gles_stream(&state, GLES_STREAM_CHUNK - 80U, 16U, &buffer, &offset);
	check("the rest of a chunk", place == first + 80 && buffer == first_buffer);
	place = gles_stream(&state, 1U, 1U, &buffer, &offset);
	check("a full chunk gives no more", place != NULL && buffer != first_buffer && offset == 0U);

	/* A size that no device has. */
	place = gles_stream(&state, SIZE_MAX - 15U, 16U, &buffer, &offset);
	check("a size past every chunk is refused", place == NULL);
}

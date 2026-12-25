/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libvulkan's mapped memory ranges
 * (userland/desktop/libvulkan/memory.c) where the CPU's caches can be cleaned:
 * which lines a flush writes back for a whole or partly mapped noncoherent
 * allocation, with offsets and mapping ends off the atom, that a coherent one
 * is not cleaned, that a range outside the mapping is refused before anything
 * is cleaned, and what an invalidate reports.  The cache operations are stood
 * in for and recorded; the data cache line is 64 bytes.
 *
 * Build and run:
 *   sh tests/libvulkan-flush-host-test.sh [WORKDIR]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/libvulkan/memory.c"

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The allocation's bytes, a page. */
#define BYTES	4096U

/* The device, its context and the two allocations. */
static struct vulkan_context context;
static struct VkDevice_T device;
static struct vulkan_memory noncoherent;
static struct vulkan_memory coherent;
static _Alignas(4096) unsigned char mapping[BYTES];

/* The lines cleaned since the last reset, and the waits. */
static uintptr_t lines[256];
static unsigned line_count;
static unsigned waits;
static unsigned check_count;

struct VkDevice_T *
vulkan_device(
	VkDevice handle)
{
	return (struct VkDevice_T *)handle;
}

struct vulkan_memory *
vulkan_memory(
	VkDeviceMemory handle)
{
	return (struct vulkan_memory *)(uintptr_t)handle;
}

uintptr_t
memory_cache_line(void)
{
	return 64U;
}

void
memory_cache_clean(
	uintptr_t address)
{
	CHECK(line_count < 256U);
	lines[line_count] = address;
	line_count++;
}

void
memory_cache_wait(void)
{
	waits++;
}

/* Sends one range of an allocation to the flush or the invalidate. */
static VkResult
send(
	struct vulkan_memory *memory,
	VkDeviceSize offset,
	VkDeviceSize size,
	int flush)
{
	VkMappedMemoryRange range;

	line_count = 0;
	waits = 0;
	memset(&range, 0, sizeof(range));
	range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	range.memory = (VkDeviceMemory)(uintptr_t)memory;
	range.offset = offset;
	range.size = size;
	if (flush)
		return vkFlushMappedMemoryRanges((VkDevice)&device, 1, &range);
	return vkInvalidateMappedMemoryRanges((VkDevice)&device, 1, &range);
}

/* Maps an allocation from offset for size bytes, as vkMapMemory records it. */
static void
map(
	struct vulkan_memory *memory,
	VkMemoryPropertyFlags properties,
	VkDeviceSize offset,
	VkDeviceSize size)
{
	memset(memory, 0, sizeof(*memory));
	memory->object.parent = &device.object;
	memory->bytes = BYTES;
	memory->properties = properties;
	memory->mapped_base = mapping;
	memory->mapped_offset = offset;
	memory->mapped_bytes = size;
}

/* Whether the cleaned lines are exactly those from first to last, in order. */
static int
cleaned(
	unsigned first,
	unsigned last)
{
	unsigned index;

	if (line_count != (last - first) / 64U + 1U)
		return 0;
	for (index = 0; index < line_count; index++) {
		if (lines[index] != (uintptr_t)mapping + first + index * 64U)
			return 0;
	}
	return waits == 1U;
}

int
main(void)
{
	const VkMemoryPropertyFlags cached = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

	device.object.context = &context;

	/* A whole mapping: the whole size is every line. */
	map(&noncoherent, cached, 0, BYTES);
	CHECK(send(&noncoherent, 0, VK_WHOLE_SIZE, 1) == VK_SUCCESS);
	CHECK(cleaned(0, 4032));

	/* Offsets off the line round down, and the last byte's line is included. */
	CHECK(send(&noncoherent, 100, 28, 1) == VK_SUCCESS);
	CHECK(cleaned(64, 64));
	CHECK(send(&noncoherent, 100, 29, 1) == VK_SUCCESS);
	CHECK(cleaned(64, 128));

	/* A partial mapping ending off the atom: the whole size ends with the mapping. */
	map(&noncoherent, cached, 256, 1000);
	CHECK(send(&noncoherent, 256, VK_WHOLE_SIZE, 1) == VK_SUCCESS);
	CHECK(cleaned(256, 1216));
	CHECK(send(&noncoherent, 1216, VK_WHOLE_SIZE, 1) == VK_SUCCESS);
	CHECK(cleaned(1216, 1216));

	/* Outside the mapping: refused, with nothing cleaned. */
	CHECK(send(&noncoherent, 0, 64, 1) == VK_ERROR_MEMORY_MAP_FAILED);
	CHECK(line_count == 0 && waits == 0);
	CHECK(send(&noncoherent, 1256, VK_WHOLE_SIZE, 1) == VK_ERROR_MEMORY_MAP_FAILED);
	CHECK(send(&noncoherent, 1300, VK_WHOLE_SIZE, 1) == VK_ERROR_MEMORY_MAP_FAILED);
	CHECK(send(&noncoherent, 256, 1001, 1) == VK_ERROR_MEMORY_MAP_FAILED);
	CHECK(line_count == 0 && waits == 0);

	/* Nothing to invalidate for the noncoherent type: a range in the mapping succeeds with no cache operation, one outside is refused. */
	CHECK(send(&noncoherent, 256, 64, 0) == VK_SUCCESS);
	CHECK(send(&noncoherent, 256, VK_WHOLE_SIZE, 0) == VK_SUCCESS);
	CHECK(send(&noncoherent, 1300, 64, 0) == VK_ERROR_MEMORY_MAP_FAILED);
	CHECK(line_count == 0 && waits == 0);

	/* A coherent allocation is ordered only, never cleaned. */
	map(&coherent, cached | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, BYTES);
	CHECK(send(&coherent, 0, VK_WHOLE_SIZE, 1) == VK_SUCCESS);
	CHECK(line_count == 0 && waits == 0);
	CHECK(send(&coherent, 0, VK_WHOLE_SIZE, 0) == VK_SUCCESS);

	/* Succeeded: no case failed. */
	printf("libvulkan-flush-host-test: PASS (%u checks)\n", check_count);
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the nvrtx Vulkan executor's copies between a buffer and an
 * image whose buffer rows are long: every texel arrives whatever the row
 * length, drawn by the GPU while its fields hold the row's pitch and copied
 * by the CPU past that.
 *
 * The executor is the real one.  The GPU is a model that runs the one quad
 * a copy draws: it reads the texture header's pitch (bits 111:96, the
 * pitch's bits 20:5) and the colour target's width (bits 27:0) as the
 * hardware's classes lay them out, so a pitch that does not fit its field
 * reads or writes other rows here too.
 *
 * Values referenced: Mesa 25.0.7
 * src/nouveau/headers/nvidia/classes/clc597tex.h and clc597.h.
 *
 * Build and run:
 *   sh tests/nvrtx-copy-pitch-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>

#include <kern/klog.h>
#include <uapi/errno.h>
#include <uapi/gpu-op.h>

#include "drivers/gpu/nvrtx/nvrtx-compute.h"
#include "drivers/gpu/nvrtx/nvrtx-draw.h"
#include "drivers/gpu/nvrtx/vk/nvrtx-exec.h"
#include "drivers/gpu/nvrtx/vk/nvrtx-vk-objects.h"
#include "drivers/gpu/nvrtx/compiler/sm75/sm75.h"

/* The 3D methods the model keeps the last word of, and the ones it reads. */
#define GPU_METHODS			0x4000U
#define GPU_COLOR_TARGET_A		0x0800U
#define GPU_COLOR_TARGET_B		0x0804U
#define GPU_COLOR_TARGET_WIDTH		0x0808U
#define GPU_COLOR_TARGET_MEMORY		0x0814U
#define GPU_SCISSOR_HORIZONTAL		0x0e04U
#define GPU_SCISSOR_VERTICAL		0x0e08U
#define GPU_TEX_HEADER_POOL_A		0x1574U
#define GPU_TEX_HEADER_POOL_B		0x1578U
#define GPU_BEGIN			0x1618U
#define GPU_CONSTANT_BUFFER_A		0x2384U
#define GPU_CONSTANT_BUFFER_B		0x2388U

/* The colour target's layout word of a pitch-linear target, and its width's bits. */
#define GPU_LAYOUT_PITCH		(1U << 12)
#define GPU_WIDTH_MASK			0x0fffffffU

/* The image's size in every case. */
#define TEST_WIDTH			5U
#define TEST_HEIGHT			4U

/* One copy: its name, direction, texel, image layout, row length and rows, and whether the GPU draws it. */
struct test_case {
	const char *name;
	bool to_image;
	bool tiled;
	uint32_t format;
	uint32_t texel;
	uint32_t row_length;
	uint32_t rows;
	bool drawn;
};

static const struct test_case test_cases[] = {
	{ "to image, 64 texels", true, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 64U, 4U, true },
	{ "to image, the longest pitch of a header", true, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524280U, 4U, true },
	{ "to image, 2 MiB a row", true, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524288U, 4U, false },
	{ "to image, 2 MiB and 32 bytes a row", true, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524296U, 4U, false },
	{ "to image, 2 MiB and 32 bytes a row, one row", true, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524296U, 1U, false },
	{ "to image, 16-byte texels", true, false, VK_FORMAT_R32G32B32A32_SFLOAT, 16U, 131074U, 4U, false },
	{ "to a tiled image, 64 texels", true, true, VK_FORMAT_R8G8B8A8_UNORM, 4U, 64U, 4U, true },
	{ "to a tiled image, 2 MiB and 32 bytes a row", true, true, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524296U, 4U, false },
	{ "from image, 64 texels", false, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 64U, 4U, true },
	{ "from image, 2 MiB and 128 bytes a row", false, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 524320U, 4U, true },
	{ "from image, the longest pitch of a target", false, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 67108832U, 2U, true },
	{ "from image, 256 MiB a row", false, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 67108864U, 2U, false },
	{ "from image, 256 MiB and 128 bytes a row", false, false, VK_FORMAT_R8G8B8A8_UNORM, 4U, 67108896U, 2U, false },
	{ "from a tiled image, 256 MiB and 128 bytes a row", false, true, VK_FORMAT_R8G8B8A8_UNORM, 4U, 67108896U, 2U, false }
};

/* The copies that came out wrong. */
static unsigned test_failures;

/* The last word each method was given, and the draws and the CPU's copies of the case. */
static uint32_t gpu_words[GPU_METHODS / 4U];
static unsigned gpu_draws;
static unsigned cpu_copies;

static void test_copy(const struct test_case *one);
static uint32_t test_word(uint32_t x, uint32_t y, uint32_t part);
static uint64_t test_image_byte(const struct nvrtx_vk_image *image, uint32_t x, uint32_t y);
static uint64_t test_gob_byte(uint32_t pitch, uint32_t x, uint32_t y);
static int test_run(struct nvrtx_vk_image *image, struct nvrtx_vk_buffer *buffer, VkBufferImageCopy *region, bool to_image);
static uint8_t *test_storage(uint64_t bytes);
static void gpu_quad(void);
static uint32_t gpu_bits(const uint32_t *words, unsigned low, unsigned bits);

/* Runs every copy. */
int
main(void)
{
	size_t index;

	/* Each case. */
	for (index = 0U; index < sizeof(test_cases) / sizeof(test_cases[0]); index++)
		test_copy(&test_cases[index]);

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every texel arrived. */
	printf("nvrtx copy pitch ok: %u copies\n", (unsigned)index);
	return 0;
}

/* The kernel's allocator, its log and its checks, on the host. */
void *
kern_malloc(size_t bytes)
{
	return malloc(bytes);
}

void *
kern_calloc(size_t count, size_t bytes)
{
	return calloc(count, bytes);
}

void
kern_free(void *pointer)
{
	free(pointer);
}

void
kern_logf(const char *format, ...)
{
	(void)format;
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	(void)log_class;
	(void)format;
}

/* The node: Turing, every memory in the CPU's sight, a GPU address the host's own. */
uint32_t
nvrtx_vk_shader_model(void *owner)
{
	(void)owner;
	return 75U;
}

uint32_t
nvrtx_vk_threed_class(void *owner)
{
	(void)owner;
	return 0xc597U;
}

void
nvrtx_vk_compute_kind(void *owner, struct nvrtx_compute_kind *kind)
{
	(void)owner;
	kind->qmd_major = 2U;
	kind->qmd_minor = 2U;
	kind->compute_class = NVRTX_CLASS_COMPUTE;
}

int
nvrtx_vk_memory_cpu(void *owner, void *backing, uint8_t **cpu)
{
	(void)owner;
	(void)backing;
	(void)cpu;
	return ENOSPC;
}

int
nvrtx_vk_memory_kind(void *owner, void *backing, uint64_t offset, uint64_t va, uint64_t bytes, uint32_t kind)
{
	(void)owner;
	(void)backing;
	(void)offset;
	(void)va;
	(void)bytes;
	(void)kind;
	return 0;
}

int
nvrtx_vk_gpu_alloc(void *owner, uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va)
{
	(void)owner;
	*cpu = aligned_alloc(4096U, (bytes + 4095U) & ~4095ULL);
	if (*cpu == NULL)
		return ENOMEM;
	memset(*cpu, 0, bytes);
	*token = *cpu;
	*va = (uint64_t)(uintptr_t)*cpu;
	return 0;
}

int
nvrtx_vk_gpu_alloc_system(void *owner, uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va)
{
	return nvrtx_vk_gpu_alloc(owner, bytes, token, cpu, va);
}

void
nvrtx_vk_gpu_free(void *owner, void *token)
{
	(void)owner;
	free(token);
}

/* A submission runs at once: each method's last word is kept, and a quad is drawn where it begins. */
int
nvrtx_vk_gpu_submit(void *owner, uint64_t va, uint32_t bytes, struct nvrtx_vk_ticket *ticket)
{
	const uint8_t *push;
	uint32_t header;
	uint32_t method;
	uint32_t count;
	uint32_t at;

	(void)owner;
	push = (const uint8_t *)(uintptr_t)va;
	at = 0U;
	while (at < bytes) {
		memcpy(&header, push + at, 4U);
		at += 4U;
		method = (header & 0xfffU) << 2;
		count = (header >> 16) & 0x1fffU;

		/* A word kept in the header itself. */
		if ((header >> 29) == 4U) {
			gpu_words[method / 4U] = count;
			continue;
		}

		/* The words of methods one after another (or all of one), the draws in their place. */
		while (count != 0U) {
			memcpy(&gpu_words[method / 4U], push + at, 4U);
			if (method == GPU_BEGIN)
				gpu_quad();
			if ((header >> 29) == 1U)
				method += 4U;
			at += 4U;
			count--;
		}
	}
	ticket->fence = 1U;
	ticket->submitted_us = 0U;
	return 0;
}

int
nvrtx_vk_gpu_wait(void *owner, const struct nvrtx_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	return 0;
}

bool
nvrtx_vk_gpu_passed(void *owner, const struct nvrtx_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	return true;
}

void
nvrtx_vk_gpu_retire(void *owner, struct nvrtx_vk_ticket *ticket)
{
	(void)owner;
	ticket->fence = 0U;
}

void
nvrtx_vk_gpu_last(void *owner, struct nvrtx_vk_ticket *ticket)
{
	(void)owner;
	ticket->fence = 0U;
	ticket->submitted_us = 0U;
}

int
nvrtx_vk_gpu_idle(void *owner)
{
	(void)owner;
	return 0;
}

bool
nvrtx_vk_gpu_state_kept(void *owner)
{
	(void)owner;
	return false;
}

uint64_t
nvrtx_vk_gpu_quiet(void *owner, void *backing)
{
	(void)owner;
	(void)backing;
	return 0U;
}

void
nvrtx_vk_gpu_copied(void *owner, uint64_t bytes)
{
	(void)owner;
	(void)bytes;
	cpu_copies++;
}

void
nvrtx_vk_gpu_drawn(void *owner, uint32_t draws, uint32_t quads)
{
	(void)owner;
	(void)draws;
	(void)quads;
}

int
nvrtx_vk_video_run(struct nvrtx_vk_session *session, const struct nvrtx_vk_record *record)
{
	(void)session;
	(void)record;
	return EIO;
}

int
nvrtx_vk_video_copy_queries(struct nvrtx_vk_session *session, const struct nvrtx_vk_record *record)
{
	(void)session;
	(void)record;
	return EIO;
}

bool
nvrtx_vk_video_query_place(const struct nvrtx_vk_record *record, struct nvrtx_vk_query_place *place)
{
	(void)record;
	(void)place;
	return false;
}

/* Runs one copy and compares every texel it should have written. */
static void
test_copy(
	const struct test_case *one)
{
	struct nvrtx_vk_image image;
	struct nvrtx_vk_buffer buffer;
	VkBufferImageCopy region;
	struct nvrtx_vk_object image_memory;
	struct nvrtx_vk_object buffer_memory;
	struct nvrtx_vk_memory image_storage;
	struct nvrtx_vk_memory buffer_storage;
	uint8_t *from;
	uint8_t *to;
	uint32_t x;
	uint32_t y;
	uint32_t part;
	uint32_t word;
	uint32_t wrong;
	int error;

	/* The image, a few rows, linear or in one-GOB blocks. */
	memset(&image, 0, sizeof(image));
	image.format = one->format;
	image.width = TEST_WIDTH;
	image.height = TEST_HEIGHT;
	image.type = VK_IMAGE_TYPE_2D;
	image.levels = 1U;
	image.layers = 1U;
	image.slices = 1U;
	image.samples = 1U;
	image.tiled = one->tiled;
	image.pitch = 128U;
	image.level_pitch[0] = 128U;
	image.layer_bytes = 4096U;
	image.bytes = 4096U;
	memset(&image_storage, 0, sizeof(image_storage));
	image_storage.bytes = image.bytes;
	image_storage.cpu = test_storage(image.bytes);
	image_storage.va = (uint64_t)(uintptr_t)image_storage.cpu;
	image_storage.attached = true;
	memset(&image_memory, 0, sizeof(image_memory));
	image_memory.payload = &image_storage;
	image.memory = &image_memory;

	/* The buffer, as long as the copy's rows. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.size = (uint64_t)one->row_length * one->texel * one->rows;
	memset(&buffer_storage, 0, sizeof(buffer_storage));
	buffer_storage.bytes = buffer.size;
	buffer_storage.cpu = test_storage(buffer.size);
	buffer_storage.va = (uint64_t)(uintptr_t)buffer_storage.cpu;
	buffer_storage.attached = true;
	memset(&buffer_memory, 0, sizeof(buffer_memory));
	buffer_memory.payload = &buffer_storage;
	buffer.memory = &buffer_memory;

	/* The region: the image's rows from its first texel. */
	memset(&region, 0, sizeof(region));
	region.bufferRowLength = one->row_length;
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = TEST_WIDTH;
	region.imageExtent.height = one->rows;
	region.imageExtent.depth = 1U;

	/* The source's texels. */
	for (y = 0U; y < one->rows; y++) {
		for (x = 0U; x < TEST_WIDTH; x++) {
			from = image_storage.cpu + test_image_byte(&image, x * one->texel, y);
			if (one->to_image)
				from = buffer_storage.cpu + ((uint64_t)y * one->row_length + x) * one->texel;
			for (part = 0U; part < one->texel / 4U; part++) {
				word = test_word(x, y, part);
				memcpy(from + part * 4U, &word, 4U);
			}
		}
	}

	/* The copy. */
	gpu_draws = 0U;
	cpu_copies = 0U;
	error = test_run(&image, &buffer, &region, one->to_image);

	/* The texels that did not arrive. */
	wrong = 0U;
	for (y = 0U; y < one->rows; y++) {
		for (x = 0U; x < TEST_WIDTH; x++) {
			to = buffer_storage.cpu + ((uint64_t)y * one->row_length + x) * one->texel;
			if (one->to_image)
				to = image_storage.cpu + test_image_byte(&image, x * one->texel, y);
			for (part = 0U; part < one->texel / 4U; part++) {
				memcpy(&word, to + part * 4U, 4U);
				if (word != test_word(x, y, part))
					wrong++;
			}
		}
	}

	/* Every texel, the way that was meant. */
	if (error != 0 || wrong != 0U) {
		printf("FAIL %s: error %d, %u wrong words\n", one->name, error, wrong);
		test_failures++;
	} else if (gpu_draws != (one->drawn ? 1U : 0U) || cpu_copies != (one->drawn ? 0U : 1U)) {
		printf("FAIL %s: %u draws, %u copies by the CPU\n", one->name, gpu_draws, cpu_copies);
		test_failures++;
	} else {
		printf("ok   %s\n", one->name);
	}

	/* Gives the storage back. */
	munmap(image_storage.cpu, image.bytes);
	munmap(buffer_storage.cpu, buffer.size);
}

/* Reports a source texel's word: its own for each place. */
static uint32_t
test_word(
	uint32_t x,
	uint32_t y,
	uint32_t part)
{
	return 0xa0000000U | (y << 16) | (x << 8) | part;
}

/* Reports where a byte of an image's row lies. */
static uint64_t
test_image_byte(
	const struct nvrtx_vk_image *image,
	uint32_t x,
	uint32_t y)
{
	/* A tiled image in its GOBs, another row after row. */
	if (image->tiled)
		return test_gob_byte(image->pitch, x, y);
	return (uint64_t)y * image->pitch + x;
}

/* Reports where a byte of a block-linear surface of one-GOB blocks lies. */
static uint64_t
test_gob_byte(
	uint32_t pitch,
	uint32_t x,
	uint32_t y)
{
	uint64_t gob;

	/* The GOB of 64 bytes by 8 rows, then the byte's bits in it: y2 x5 y1 y0 x4, x3 to x0 (Mesa's nil/copy.rs). */
	gob = (uint64_t)(y / 8U) * (pitch / 64U) + x / 64U;
	return gob * 512U + ((x & 32U) << 3) + ((y & 4U) << 5) + ((x & 16U) << 2) + ((y & 3U) << 4) + (x & 15U);
}

/* Runs a command buffer of the one copy in a session of its own. */
static int
test_run(
	struct nvrtx_vk_image *image,
	struct nvrtx_vk_buffer *buffer,
	VkBufferImageCopy *region,
	bool to_image)
{
	struct nvrtx_vk_session session;
	struct nvrtx_vk_command_buffer command;
	struct nvrtx_vk_record record;
	struct nvrtx_vk_object image_object;
	struct nvrtx_vk_object buffer_object;
	int error;

	/* The two objects. */
	memset(&image_object, 0, sizeof(image_object));
	image_object.payload = image;
	memset(&buffer_object, 0, sizeof(buffer_object));
	buffer_object.payload = buffer;

	/* The record, its source first. */
	memset(&record, 0, sizeof(record));
	record.opcode = GPU_OP_CMD_COPY_IMAGE_TO_BUFFER;
	record.objects[0] = &image_object;
	record.objects[1] = &buffer_object;
	if (to_image) {
		record.opcode = GPU_OP_CMD_COPY_BUFFER_TO_IMAGE;
		record.objects[0] = &buffer_object;
		record.objects[1] = &image_object;
	}
	record.object_count = 2U;
	record.regions = region;
	record.region_count = 1U;

	/* The command buffer, run. */
	memset(&command, 0, sizeof(command));
	command.state = NVRTX_VK_COMMAND_EXECUTABLE;
	command.records = &record;
	command.record_count = 1U;
	memset(&session, 0, sizeof(session));
	error = nvrtx_vk_execute(&session, &command);
	nvrtx_vk_execute_close(&session);
	return error;
}

/* Gives zeroed storage whose untouched pages take no memory. */
static uint8_t *
test_storage(
	uint64_t bytes)
{
	void *storage;

	/* A mapping of its own, its pages given as they are touched. */
	storage = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (storage == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}

	/* Succeeded: the storage reads as zero. */
	return storage;
}

/* Draws the quad the methods describe: each pixel of the scissor from its source's texel, four bytes a pixel. */
static void
gpu_quad(void)
{
	const uint8_t *constants;
	const uint8_t *source;
	uint8_t *target;
	uint32_t header[8];
	uint32_t handle;
	float corner[2];
	uint64_t source_pitch;
	uint64_t target_pitch;
	uint64_t place;
	uint32_t x0;
	uint32_t x1;
	uint32_t y0;
	uint32_t y1;
	uint32_t x;
	uint32_t y;
	uint32_t u;
	uint32_t v;

	gpu_draws++;

	/* The constants: the source's first corner and the texture's handle. */
	constants = (const uint8_t *)(uintptr_t)(((uint64_t)gpu_words[GPU_CONSTANT_BUFFER_A / 4U] << 32) | gpu_words[GPU_CONSTANT_BUFFER_B / 4U]);
	memcpy(corner, constants + NVRTX_DRAW_PUSH_TEXTURE, sizeof(corner));
	memcpy(&handle, constants + NVRTX_SM75_CB_TEXTURES, sizeof(handle));

	/* The header: the address (63:37 its bits 31:5, 80:64 its bits 48:32), and the pitch's bits 20:5 at 111:96. */
	source = (const uint8_t *)(uintptr_t)(((uint64_t)gpu_words[GPU_TEX_HEADER_POOL_A / 4U] << 32) | gpu_words[GPU_TEX_HEADER_POOL_B / 4U]);
	memcpy(header, source + (handle & 0xfffffU) * sizeof(header), sizeof(header));
	source = (const uint8_t *)(uintptr_t)(((uint64_t)gpu_bits(header, 64U, 17U) << 32) | ((uint64_t)gpu_bits(header, 37U, 27U) << 5));
	source_pitch = (uint64_t)gpu_bits(header, 96U, 16U) << 5;

	/* The target: its address, and its pitch in the width's bits (a tiled one's in pixels). */
	target = (uint8_t *)(uintptr_t)(((uint64_t)gpu_words[GPU_COLOR_TARGET_A / 4U] << 32) | gpu_words[GPU_COLOR_TARGET_B / 4U]);
	target_pitch = gpu_words[GPU_COLOR_TARGET_WIDTH / 4U] & GPU_WIDTH_MASK;

	/* The pixels inside the scissor. */
	x0 = gpu_words[GPU_SCISSOR_HORIZONTAL / 4U] & 0xffffU;
	x1 = gpu_words[GPU_SCISSOR_HORIZONTAL / 4U] >> 16;
	y0 = gpu_words[GPU_SCISSOR_VERTICAL / 4U] & 0xffffU;
	y1 = gpu_words[GPU_SCISSOR_VERTICAL / 4U] >> 16;
	for (y = y0; y < y1; y++) {
		for (x = x0; x < x1; x++) {
			u = (uint32_t)corner[0] + x - x0;
			v = (uint32_t)corner[1] + y - y0;
			place = (uint64_t)y * target_pitch + x * 4U;
			if ((gpu_words[GPU_COLOR_TARGET_MEMORY / 4U] & GPU_LAYOUT_PITCH) == 0U)
				place = test_gob_byte((uint32_t)target_pitch * 4U, x * 4U, y);
			memcpy(target + place, source + v * source_pitch + u * 4U, 4U);
		}
	}
}

/* Reports a run of bits (within one word) of a texture header. */
static uint32_t
gpu_bits(
	const uint32_t *words,
	unsigned low,
	unsigned bits)
{
	return (words[low / 32U] >> (low % 32U)) & ((1U << bits) - 1U);
}

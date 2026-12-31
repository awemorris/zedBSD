/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the amdrdna Vulkan executor's VP9 decode: what is reported,
 * a session and its memory, the pictures it runs and refuses, the numbers
 * of the firmware's hidden DPB, and what a failure leaves behind.
 *
 * The commands are written as libvulkan writes them (its wire writer and
 * its own encoders, tests/amdrdna-vp9-session-wire.c) and run through the
 * executor's real dispatcher.  The node and the video engine are faked:
 * the memory is this process's, and the engine reads each run's indirect
 * buffer and message and answers with the error the test asks for.  Every
 * expected value is worked out from the rules of the decode, not from the
 * executor's code.
 *
 * Build and run:
 *   sh tests/amdrdna-vp9-session-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>
#include <uapi/gpu-op.h>

#include "drivers/gpu/amdrdna/amdrdna-vcn.h"
#include "drivers/gpu/amdrdna/vk/amdrdna-vk-objects.h"
#include "drivers/gpu/amdrdna/vk/amdrdna-vk-exec.h"
#include "userland/desktop/libvulkan/internal.h"
#include "userland/desktop/libvulkan/codec.h"
#include "tests/amdrdna-vp9-session-wire.h"
#include <kern/klog.h>

/* The reply blob's id, where its replies start, and the device's identity. */
#define TEST_REPLY_BLOB		1U
#define TEST_REPLY_AT		16U
#define TEST_DEVICE		0x102U

/* The imported memory: its GPU address and bytes, the bitstream's and the session context's places in it. */
#define TEST_SCENE_VA		0x30000000ULL
#define TEST_SCENE_BYTES	0x100000U
#define TEST_CONTEXT_AT		0x80000U
#define TEST_BITSTREAM_AT	0xc0000U

/* The objects' identities. */
#define TEST_MEMORY		0x921U
#define TEST_BUFFER		0x924U
#define TEST_QUERIES		0x905U
#define TEST_POOL		0x910U
#define TEST_COMMAND		0x911U
#define TEST_SESSION		0x926U

/* The picture every test decodes, and the bytes of its bitstream range. */
#define TEST_WIDTH		352U
#define TEST_HEIGHT		288U
#define TEST_RANGE		1024U

/* The decode message's VP9 body and the places in it the test reads, and in the header. */
#define TEST_KIND_AT		12U
#define TEST_HANDLE_AT		16U
#define TEST_BODY_AT		376U
#define TEST_CURRENT_AT		(TEST_BODY_AT + 6U)
#define TEST_REFERENCES_AT	(TEST_BODY_AT + 91U)

/* The message kinds, the buffer kinds of an indirect buffer and the runs the node makes. */
#define TEST_MESSAGE_CREATE	0U
#define TEST_MESSAGE_DECODE	1U
#define TEST_BUFFER_MESSAGE	0x000U
#define TEST_BUFFER_TABLE	0x004U
#define TEST_RUNS		64U
#define TEST_RUN_BYTES		(6U * 4096U)

/* The CRC-32 of the default probabilities a VP9 context starts with. */
#define TEST_DEFAULT_CRC	0x0fadaaafU

/* The image views: the session's size, a smaller one and a larger one. */
enum test_view {
	VIEW_FRAME,
	VIEW_SMALL,
	VIEW_LARGE,
	VIEW_COUNT,
};

/* One of the executor's runs of memory. */
struct test_run {
	uint64_t va;
	uint8_t *cpu;
	uint64_t bytes;
};

/* What the fake engine saw of the last decode. */
struct test_decode {
	uint32_t handle;
	uint32_t current;
	uint32_t references[3];
	uint8_t table[AMDRDNA_VCN_VP9_TABLE_BYTES];
};

/* The session under test and the objects its commands name. */
struct test_world {
	struct amdrdna_vk_session *session;
	struct vulkan_object memory;
	struct vulkan_object images[VIEW_COUNT];
	struct vulkan_object views[VIEW_COUNT];
	struct vulkan_object buffer;
	struct vulkan_object video;
	struct vulkan_object pool;
};

static unsigned failures;
static unsigned checks;
static unsigned allocations;
static uint32_t reply_words[4096];
static uint8_t scene[TEST_SCENE_BYTES];
static uint8_t wire[16384];
static int backing_token;
static int dpb_token;

/* The node's runs and the DPBs, and which allocation the next one refuses. */
static struct test_run runs[TEST_RUNS];
static unsigned runs_live;
static unsigned dpbs_live;
static bool refuse_dpb;
static bool refuse_context;
static bool refuse_run;
static uint8_t *vp9_context;

/* The fake engine: its state, what it counted, what it is to answer and what it last saw. */
static uint32_t engine_generation = 1U;
static unsigned engine_sessions;
static uint64_t engine_taken;
static unsigned engine_creates;
static unsigned engine_decodes;
static unsigned engine_destroys;
static unsigned engine_bad_contexts;
static int engine_decode_error;
static int engine_create_error;
static struct test_decode engine_last;

/* The last reason a picture was skipped, from the log. */
static char skip_reason[160];

static void check(int ok, const char *what);
static uint32_t read32(const uint8_t *at);
static uint32_t crc32_of(const uint8_t *bytes, size_t length);
static uint8_t *gpu_bytes(uint64_t va, uint64_t bytes);
static uint64_t named(const uint32_t *words, uint32_t count, uint32_t kind);
static int run_alloc(uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va);
static void frame_begin(struct vulkan_writer *writer);
static int frame_run(struct amdrdna_vk_session *session, struct vulkan_writer *writer);
static uint32_t reply_u32(unsigned *at);
static uint64_t reply_u64(unsigned *at);
static void command_begin(struct vulkan_writer *writer, uint32_t opcode);
static void record_begin(struct vulkan_writer *writer, uint32_t opcode);
static void write_tail(struct vulkan_writer *writer, uint64_t identity);
static void write_create(struct vulkan_writer *writer, uint32_t opcode);
static void write_bytes(struct vulkan_writer *writer, const uint8_t *bytes, size_t length);
static void write_image(struct vulkan_writer *writer, struct vulkan_object *image, struct vulkan_object *view, uint32_t width, uint32_t height);
static void write_objects(struct vulkan_writer *writer, struct test_world *world);
static void write_commands(struct vulkan_writer *writer, struct test_world *world);
static uint32_t create_session(struct test_world *world, uint64_t identity, const struct wire_vp9_session *wanted);
static void destroy_session(struct test_world *world, uint64_t identity);
static struct wire_vp9_session wanted_session(void);
static void open_world(struct test_world *world);
static void close_world(struct test_world *world);
static int64_t decode(struct test_world *world, const struct wire_vp9_decode *picture, uint32_t control);
static void picture_key(struct test_world *world, struct wire_vp9_decode *picture, int32_t setup);
static void picture_inter(struct test_world *world, struct wire_vp9_decode *picture, int32_t setup, uint32_t refresh, int32_t last, int32_t golden, int32_t alternate);
static int decoded(struct test_world *world, const struct wire_vp9_decode *picture, uint32_t current, uint32_t last, uint32_t golden, uint32_t alternate);
static void refused_picture(struct test_world *world, struct wire_vp9_decode *picture, const char *reason, const char *what);
static void test_skips(void);
static void test_capabilities(void);
static void test_sessions(void);
static void test_numbers(void);
static void test_reuse(void);
static void test_failures(void);

/* Counts the executor's allocations. */
void *
kern_malloc(size_t bytes)
{
	allocations++;
	return malloc(bytes);
}

void *
kern_calloc(size_t count, size_t bytes)
{
	allocations++;
	return calloc(count, bytes);
}

void
kern_free(void *pointer)
{
	if (pointer != NULL)
		allocations--;
	free(pointer);
}

/* Keeps the reason of a skipped picture. */
void
kern_logf(const char *format, ...)
{
	va_list arguments;

	if (strstr(format, "not decoded") == NULL)
		return;
	va_start(arguments, format);
	snprintf(skip_reason, sizeof(skip_reason), "%s", va_arg(arguments, const char *));
	va_end(arguments);
}

void
kern_logf_debug(
	enum kern_log_class log_class __attribute__((unused)),
	const char *format,
	...)
{
	(void)format;
}

/* libvulkan's handles are its objects' addresses (objects.c). */
uint64_t
vulkan_object_wire_id(const struct vulkan_object *object)
{
	if (object == NULL)
		return 0;
	return object->wire_id;
}

struct vulkan_object *
vulkan_nondispatchable_object(uint64_t handle)
{
	return (struct vulkan_object *)(uintptr_t)handle;
}

/* The one blob: the reply array. */
int
amdrdna_vk_blob(void *owner, uint32_t resource_id, uint8_t **cpu, uint64_t *bytes)
{
	(void)owner;
	if (resource_id != TEST_REPLY_BLOB)
		return ENOENT;
	*cpu = (uint8_t *)reply_words;
	*bytes = sizeof(reply_words);
	return 0;
}

uint32_t
amdrdna_vk_device_id(void *owner)
{
	(void)owner;
	return 0x731fU;
}

uint32_t
amdrdna_vk_geometry_mode(void *owner)
{
	(void)owner;
	return 0U;
}

uint32_t
amdrdna_vk_backends(void *owner)
{
	(void)owner;
	return 0xffU;
}

uint64_t
amdrdna_vk_heap_bytes(void *owner, bool cpu)
{
	(void)owner;
	if (!cpu)
		return 5862ULL << 20;
	return 240ULL << 20;
}

/* A DPB: VRAM the CPU does not reach. */
int
amdrdna_vk_memory_create(void *owner, uint64_t bytes, uint64_t *va, void **backing)
{
	(void)owner;
	(void)bytes;
	if (refuse_dpb)
		return ENOMEM;
	dpbs_live++;
	*va = 0x32000000ULL;
	*backing = &dpb_token;
	return 0;
}

void
amdrdna_vk_memory_detach(void *owner, void *backing, uint64_t va, uint64_t bytes)
{
	(void)owner;
	(void)va;
	(void)bytes;

	/* The imported memory is let go of through here too. */
	if (backing == &dpb_token)
		dpbs_live--;
}

/* An import of resource 7 is the scene's storage. */
int
amdrdna_vk_memory_import(void *owner, uint32_t resource_id, uint64_t bytes, uint8_t **cpu, uint64_t *va, void **backing)
{
	(void)owner;
	if (resource_id != 7U)
		return ENOENT;
	if (bytes > TEST_SCENE_BYTES)
		return EINVAL;
	*cpu = scene;
	*va = TEST_SCENE_VA;
	*backing = &backing_token;
	return 0;
}

/* VRAM the CPU reaches; a VP9 context starts poisoned, so the probabilities must be written into it. */
int
amdrdna_vk_gpu_alloc(void *owner, uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va)
{
	int error;

	(void)owner;
	if (bytes == amdrdna_vcn_vp9_context_bytes() && refuse_context)
		return ENOMEM;
	error = run_alloc(bytes, token, cpu, va);
	if (error == 0 && bytes == amdrdna_vcn_vp9_context_bytes()) {
		vp9_context = *cpu;
		memset(*cpu, 0xa5, (size_t)bytes);
	}
	return error;
}

/* System memory: a video session's run among others. */
int
amdrdna_vk_gpu_alloc_system(void *owner, uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va)
{
	(void)owner;
	if (bytes == TEST_RUN_BYTES && refuse_run)
		return ENOMEM;
	return run_alloc(bytes, token, cpu, va);
}

void
amdrdna_vk_gpu_free(void *owner, void *token)
{
	unsigned index;

	(void)owner;
	for (index = 0; index < TEST_RUNS; index++) {
		if (runs[index].cpu == token) {
			runs[index].cpu = NULL;
			runs_live--;
		}
	}
	if (token == vp9_context)
		vp9_context = NULL;
	free(token);
}

void
amdrdna_vk_gpu_copied(void *owner, uint64_t bytes)
{
	(void)owner;
	(void)bytes;
}

void
amdrdna_vk_gpu_drawn(void *owner, uint32_t draws, uint32_t quads)
{
	(void)owner;
	(void)draws;
	(void)quads;
}

void
amdrdna_vk_blob_read(void *owner, uint8_t *to, const uint8_t *from, size_t length)
{
	(void)owner;
	memcpy(to, from, length);
}

/* No GPU work runs here. */
int
amdrdna_vk_gpu_run(void *owner, uint64_t va, uint32_t bytes)
{
	(void)owner;
	(void)va;
	(void)bytes;
	return 0;
}

int
amdrdna_vk_gpu_submit(void *owner, uint64_t va, uint32_t bytes, bool kernel_queue, struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)va;
	(void)bytes;
	memset(ticket, 0, sizeof(*ticket));
	ticket->queue = kernel_queue ? 1U : 0U;
	ticket->issued = true;
	return 0;
}

int
amdrdna_vk_gpu_wait(void *owner, const struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	return 0;
}

bool
amdrdna_vk_gpu_passed(void *owner, const struct amdrdna_vk_ticket *ticket)
{
	(void)owner;
	(void)ticket;
	return true;
}

bool
amdrdna_vk_vcn_available(void *owner)
{
	(void)owner;
	return true;
}

uint32_t
amdrdna_vk_vcn_generation(void *owner)
{
	(void)owner;
	return engine_generation;
}

int
amdrdna_vk_vcn_take(void *owner, uint64_t bytes, uint32_t *handle)
{
	(void)owner;
	engine_sessions++;
	engine_taken = bytes;
	*handle = 0x40U + engine_sessions;
	return 0;
}

void
amdrdna_vk_vcn_give(void *owner, uint64_t bytes)
{
	(void)owner;
	(void)bytes;
	engine_sessions--;
}

/* Reads the run's indirect buffer and message, and answers with the error asked for. */
int
amdrdna_vk_vcn_run(void *owner, uint64_t va, uint32_t words, unsigned milliseconds, uint64_t *elapsed_us)
{
	const uint32_t *indirect;
	const uint8_t *message;
	const uint8_t *table;
	uint32_t kind;
	unsigned index;
	int error;

	(void)owner;
	(void)milliseconds;
	*elapsed_us = 7U;
	indirect = (const uint32_t *)(const void *)gpu_bytes(va, (uint64_t)words * 4U);
	if (indirect == NULL)
		return EIO;
	message = gpu_bytes(named(indirect, words, TEST_BUFFER_MESSAGE), 4096U);
	if (message == NULL)
		return EIO;
	kind = read32(message + TEST_KIND_AT);

	/* A creation: the context must start with the default probabilities; it is poisoned for the next one. */
	if (kind == TEST_MESSAGE_CREATE) {
		engine_creates++;
		if (vp9_context == NULL || crc32_of(vp9_context, AMDRDNA_VCN_VP9_DEFAULT_BYTES) != TEST_DEFAULT_CRC)
			engine_bad_contexts++;
		if (vp9_context != NULL)
			memset(vp9_context, 0xa5, AMDRDNA_VCN_VP9_DEFAULT_BYTES);
		error = engine_create_error;
		engine_create_error = 0;
		return error;
	}

	/* A decode: the picture's number, its references' numbers and its table. */
	if (kind == TEST_MESSAGE_DECODE) {
		engine_decodes++;
		engine_last.handle = read32(message + TEST_HANDLE_AT);
		engine_last.current = message[TEST_CURRENT_AT];
		for (index = 0; index < 3U; index++)
			engine_last.references[index] = message[TEST_REFERENCES_AT + index];
		table = gpu_bytes(named(indirect, words, TEST_BUFFER_TABLE), sizeof(engine_last.table));
		memset(engine_last.table, 0xee, sizeof(engine_last.table));
		if (table != NULL)
			memcpy(engine_last.table, table, sizeof(engine_last.table));
		error = engine_decode_error;
		engine_decode_error = 0;
		return error;
	}

	/* Anything else is the session's end. */
	engine_destroys++;
	return 0;
}

uint64_t
amdrdna_vk_clock_us(void *owner)
{
	(void)owner;
	return 0U;
}

/* The skips come first: the log gives a skip's reason only for its first 32 lines. */
int
main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	test_skips();
	test_capabilities();
	test_sessions();
	test_numbers();
	test_reuse();
	test_failures();
	check(engine_bad_contexts == 0U && engine_creates > 0U, "every creation starts with the default probabilities");
	if (allocations != 0U || dpbs_live != 0U || runs_live != 0U || engine_sessions != 0U)
		printf("left: %u allocations, %u DPBs, %u runs, %u engine sessions\n", allocations, dpbs_live, runs_live, engine_sessions);
	check(allocations == 0U && dpbs_live == 0U && runs_live == 0U && engine_sessions == 0U, "everything given back");
	printf("%s amdrdna vp9 session: %u checks, %u failures\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
	return failures == 0 ? 0 : 1;
}

/* Counts a check, and tells of one that failed. */
static void
check(int ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAIL %s (last skip: %s)\n", what, skip_reason);
		failures++;
	}
}

/* A little-endian word. */
static uint32_t
read32(const uint8_t *at)
{
	return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* The CRC-32 of IEEE 802.3. */
static uint32_t
crc32_of(const uint8_t *bytes, size_t length)
{
	uint32_t crc;
	size_t at;
	unsigned bit;

	crc = 0xffffffffU;
	for (at = 0; at < length; at++) {
		crc ^= bytes[at];
		for (bit = 0; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return ~crc;
}

/* The fake memory of bytes at a GPU address: the scene's storage or a run, or NULL. */
static uint8_t *
gpu_bytes(uint64_t va, uint64_t bytes)
{
	unsigned index;

	if (va >= TEST_SCENE_VA && va + bytes <= TEST_SCENE_VA + TEST_SCENE_BYTES)
		return scene + (va - TEST_SCENE_VA);
	for (index = 0; index < TEST_RUNS; index++) {
		if (runs[index].cpu != NULL && va >= runs[index].va && va + bytes <= runs[index].va + runs[index].bytes)
			return runs[index].cpu + (va - runs[index].va);
	}
	return NULL;
}

/* The address an indirect buffer names for a buffer kind (the data words before the command), or 0. */
static uint64_t
named(const uint32_t *words, uint32_t count, uint32_t kind)
{
	uint32_t index;

	for (index = 0U; index + 6U <= count; index += 6U) {
		if (words[index] != 0x504U || words[index + 4U] != 0x503U)
			break;
		if (words[index + 5U] == kind << 1)
			return (uint64_t)words[index + 1U] | ((uint64_t)words[index + 3U] << 32);
	}
	return 0U;
}

/* A new run of memory at its own GPU address. */
static int
run_alloc(uint64_t bytes, void **token, uint8_t **cpu, uint64_t *va)
{
	unsigned index;

	for (index = 0; index < TEST_RUNS; index++) {
		if (runs[index].cpu == NULL)
			break;
	}
	if (index == TEST_RUNS)
		return ENOMEM;
	*cpu = calloc(1U, (size_t)bytes);
	if (*cpu == NULL)
		return ENOMEM;
	runs[index].va = 0x40000000ULL + (uint64_t)index * 0x01000000ULL;
	runs[index].cpu = *cpu;
	runs[index].bytes = bytes;
	runs_live++;
	*token = *cpu;
	*va = runs[index].va;
	return 0;
}

/* Starts a frame: the reply stream is the reply blob from TEST_REPLY_AT. */
static void
frame_begin(struct vulkan_writer *writer)
{
	vulkan_writer_init(writer);
	memset(reply_words, 0, sizeof(reply_words));
	vulkan_write_u32(writer, GPU_OP_SET_REPLY_STREAM);
	vulkan_write_u32(writer, 0);
	vulkan_write_u64(writer, 1);
	vulkan_write_u32(writer, TEST_REPLY_BLOB);
	vulkan_write_u64(writer, TEST_REPLY_AT);
	vulkan_write_u64(writer, sizeof(reply_words) - TEST_REPLY_AT);
}

static int
frame_run(struct amdrdna_vk_session *session, struct vulkan_writer *writer)
{
	int error;

	error = amdrdna_vk_stream_execute(session, writer->data, (uint32_t)writer->bytes, amdrdna_vk_dispatch);
	vulkan_writer_finish(writer);
	return error;
}

static uint32_t
reply_u32(unsigned *at)
{
	uint32_t word;

	word = reply_words[*at];
	(*at)++;
	return word;
}

static uint64_t
reply_u64(unsigned *at)
{
	uint64_t low;
	uint64_t high;

	low = reply_u32(at);
	high = reply_u32(at);
	return low | (high << 32);
}

/* A command's header as vulkan_command_begin() writes it. */
static void
command_begin(struct vulkan_writer *writer, uint32_t opcode)
{
	vulkan_write_u32(writer, opcode);
	vulkan_write_u32(writer, GPU_OP_FLAG_REPLY);
}

/* A recorded command's header: the opcode, no reply, the command buffer. */
static void
record_begin(struct vulkan_writer *writer, uint32_t opcode)
{
	vulkan_write_u32(writer, opcode);
	vulkan_write_u32(writer, 0);
	vulkan_write_u64(writer, TEST_COMMAND);
}

/* The create's tail: no allocator, the output present, the identity. */
static void
write_tail(struct vulkan_writer *writer, uint64_t identity)
{
	vulkan_write_u64(writer, 0);
	vulkan_write_u64(writer, 1);
	vulkan_write_u64(writer, identity);
}

/* A create's head: the opcode, the device, the create info's presence. */
static void
write_create(struct vulkan_writer *writer, uint32_t opcode)
{
	command_begin(writer, opcode);
	vulkan_write_u64(writer, TEST_DEVICE);
	vulkan_write_u64(writer, 1);
}

/* The bytes a wire helper wrote, as words of the stream. */
static void
write_bytes(struct vulkan_writer *writer, const uint8_t *bytes, size_t length)
{
	size_t index;

	check(length != 0U && length % 4U == 0U, "the wire is in whole words");
	for (index = 0; index + 4U <= length; index += 4U)
		vulkan_write_u32(writer, read32(bytes + index));
}

/* An NV12 video image of a size, bound at the memory's start, and its view. */
static void
write_image(struct vulkan_writer *writer, struct vulkan_object *image, struct vulkan_object *view, uint32_t width, uint32_t height)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view_info;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
	write_create(writer, GPU_OP_CREATE_IMAGE);
	vulkan_encode_VkImageCreateInfo(writer, &info);
	write_tail(writer, image->wire_id);
	command_begin(writer, GPU_OP_BIND_IMAGE_MEMORY);
	vulkan_write_u64(writer, TEST_DEVICE);
	vulkan_write_u64(writer, image->wire_id);
	vulkan_write_u64(writer, TEST_MEMORY);
	vulkan_write_u64(writer, 0);
	memset(&view_info, 0, sizeof(view_info));
	view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_info.image = (VkImage)(uintptr_t)image;
	view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_info.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.subresourceRange.levelCount = 1;
	view_info.subresourceRange.layerCount = 1;
	write_create(writer, GPU_OP_CREATE_IMAGE_VIEW);
	vulkan_encode_VkImageViewCreateInfo(writer, &view_info);
	write_tail(writer, view->wire_id);
}

/* The memory (imported), the images, the bitstream's buffer and the query pool. */
static void
write_objects(struct vulkan_writer *writer, struct test_world *world)
{
	static const uint32_t widths[VIEW_COUNT] = { TEST_WIDTH, 176U, 384U };
	static const uint32_t heights[VIEW_COUNT] = { TEST_HEIGHT, 144U, 320U };
	VkBufferCreateInfo buffer;
	unsigned index;

	command_begin(writer, GPU_OP_ALLOCATE_MEMORY);
	vulkan_write_u64(writer, TEST_DEVICE);
	vulkan_write_u64(writer, 1);
	vulkan_write_u32(writer, VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
	vulkan_write_u64(writer, 1);
	vulkan_write_u32(writer, GPU_OP_RECORD_IMPORT_RESOURCE);
	vulkan_write_u64(writer, 0);
	vulkan_write_u32(writer, 7);
	vulkan_write_u64(writer, TEST_SCENE_BYTES);
	vulkan_write_u32(writer, AMDRDNA_VK_MEMORY_HOST);
	write_tail(writer, TEST_MEMORY);
	for (index = 0; index < VIEW_COUNT; index++)
		write_image(writer, &world->images[index], &world->views[index], widths[index], heights[index]);
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = 4096U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	write_create(writer, GPU_OP_CREATE_BUFFER);
	vulkan_encode_VkBufferCreateInfo(writer, &buffer);
	write_tail(writer, TEST_BUFFER);
	command_begin(writer, GPU_OP_BIND_BUFFER_MEMORY);
	vulkan_write_u64(writer, TEST_DEVICE);
	vulkan_write_u64(writer, TEST_BUFFER);
	vulkan_write_u64(writer, TEST_MEMORY);
	vulkan_write_u64(writer, TEST_BITSTREAM_AT);
	write_create(writer, GPU_OP_CREATE_QUERY_POOL);
	vulkan_write_u32(writer, VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
	vulkan_write_u64(writer, 0);
	vulkan_write_u32(writer, 0);
	vulkan_write_u32(writer, VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR);
	vulkan_write_u32(writer, 1);
	vulkan_write_u32(writer, 0);
	write_tail(writer, TEST_QUERIES);
}

/* A command pool and the command buffer every decode is recorded into. */
static void
write_commands(struct vulkan_writer *writer, struct test_world *world)
{
	VkCommandPoolCreateInfo create;
	VkCommandBufferAllocateInfo allocate;

	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	create.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	write_create(writer, GPU_OP_CREATE_COMMAND_POOL);
	vulkan_encode_VkCommandPoolCreateInfo(writer, &create);
	write_tail(writer, TEST_POOL);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = (VkCommandPool)(uintptr_t)&world->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;
	command_begin(writer, GPU_OP_ALLOCATE_COMMAND_BUFFERS);
	vulkan_write_u64(writer, TEST_DEVICE);
	vulkan_write_u64(writer, 1);
	vulkan_encode_VkCommandBufferAllocateInfo(writer, &allocate);
	vulkan_write_u64(writer, 1);
	vulkan_write_u64(writer, TEST_COMMAND);
}

/* Creates a video session of an identity; reports the create's result. */
static uint32_t
create_session(struct test_world *world, uint64_t identity, const struct wire_vp9_session *wanted)
{
	struct vulkan_writer client;
	unsigned at;
	size_t length;

	length = wire_session(wanted, wire, sizeof(wire));
	frame_begin(&client);
	write_create(&client, GPU_OP_CREATE_VIDEO_SESSION);
	client.bytes -= 8U;
	write_bytes(&client, wire, length);
	write_tail(&client, identity);
	check(frame_run(world->session, &client) == 0, "session create ran");
	at = TEST_REPLY_AT / 4U;
	check(reply_u32(&at) == GPU_OP_CREATE_VIDEO_SESSION, "session create answered");
	return reply_u32(&at);
}

static void
destroy_session(struct test_world *world, uint64_t identity)
{
	struct vulkan_writer client;

	frame_begin(&client);
	command_begin(&client, GPU_OP_DESTROY_VIDEO_SESSION);
	vulkan_write_u64(&client, TEST_DEVICE);
	vulkan_write_u64(&client, identity);
	vulkan_write_u64(&client, 0);
	check(frame_run(world->session, &client) == 0, "session destroy ran");
}

/* The session the decodes run on: 352x288, 16 slots, 3 references, VP9 profile 0. */
static struct wire_vp9_session
wanted_session(void)
{
	struct wire_vp9_session wanted;

	memset(&wanted, 0, sizeof(wanted));
	wanted.width = TEST_WIDTH;
	wanted.height = TEST_HEIGHT;
	wanted.slots = 16U;
	wanted.references = 3U;
	wanted.depth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
	wanted.name = "VK_STD_vulkan_video_codec_vp9_decode";
	wanted.version = VK_MAKE_VIDEO_STD_VERSION(1, 0, 0);
	return wanted;
}

/* A session of the executor with the objects, a VP9 video session with its context bound, and the command buffer. */
static void
open_world(struct test_world *world)
{
	struct wire_vp9_session wanted;
	struct vulkan_writer client;
	size_t length;
	unsigned at;
	unsigned index;

	memset(world, 0, sizeof(*world));
	check(amdrdna_vk_session_open(NULL, &world->session) == 0, "session opened");
	world->memory.wire_id = TEST_MEMORY;
	for (index = 0; index < VIEW_COUNT; index++) {
		world->images[index].wire_id = 0x930U + index;
		world->views[index].wire_id = 0x940U + index;
	}
	world->buffer.wire_id = TEST_BUFFER;
	world->video.wire_id = TEST_SESSION;
	world->pool.wire_id = TEST_POOL;
	frame_begin(&client);
	write_objects(&client, world);
	write_commands(&client, world);
	check(frame_run(world->session, &client) == 0, "objects created");
	wanted = wanted_session();
	check(create_session(world, TEST_SESSION, &wanted) == VK_SUCCESS, "the VP9 session");
	length = wire_bind((uint64_t)(uintptr_t)&world->memory, TEST_CONTEXT_AT, 0x20000U, wire, sizeof(wire));
	frame_begin(&client);
	command_begin(&client, GPU_OP_BIND_VIDEO_SESSION_MEMORY);
	vulkan_write_u64(&client, TEST_DEVICE);
	vulkan_write_u64(&client, TEST_SESSION);
	vulkan_write_u32(&client, 1);
	vulkan_write_u64(&client, 1);
	write_bytes(&client, wire, length);
	check(frame_run(world->session, &client) == 0, "session context bound");
	at = TEST_REPLY_AT / 4U;
	check(reply_u32(&at) == GPU_OP_BIND_VIDEO_SESSION_MEMORY && reply_u32(&at) == VK_SUCCESS, "session context binding accepted");
}

static void
close_world(struct test_world *world)
{
	check(amdrdna_vk_session_close(&world->session) == 0, "session closed");
}

/*
 * Records one decode (with a reset before it when control says so) in a
 * coding scope with the query, submits it and reports the query's status.
 */
static int64_t
decode(struct test_world *world, const struct wire_vp9_decode *picture, uint32_t control)
{
	VkCommandBufferBeginInfo begin;
	struct vulkan_writer client;
	size_t length;
	unsigned at;
	int64_t status;

	frame_begin(&client);
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	command_begin(&client, GPU_OP_BEGIN_COMMAND_BUFFER);
	vulkan_write_u64(&client, TEST_COMMAND);
	vulkan_write_u64(&client, 1);
	vulkan_encode_VkCommandBufferBeginInfo(&client, &begin);
	record_begin(&client, GPU_OP_CMD_RESET_QUERY_POOL);
	vulkan_write_u64(&client, TEST_QUERIES);
	vulkan_write_u32(&client, 0);
	vulkan_write_u32(&client, 1);
	length = wire_begin((uint64_t)(uintptr_t)&world->video, wire, sizeof(wire));
	record_begin(&client, GPU_OP_CMD_BEGIN_VIDEO_CODING);
	write_bytes(&client, wire, length);
	if (control != 0U) {
		length = wire_control(control, wire, sizeof(wire));
		record_begin(&client, GPU_OP_CMD_CONTROL_VIDEO_CODING);
		write_bytes(&client, wire, length);
	}
	record_begin(&client, GPU_OP_CMD_BEGIN_QUERY);
	vulkan_write_u64(&client, TEST_QUERIES);
	vulkan_write_u32(&client, 0);
	vulkan_write_u32(&client, 0);
	length = wire_decode(picture, wire, sizeof(wire));
	record_begin(&client, GPU_OP_CMD_DECODE_VIDEO);
	write_bytes(&client, wire, length);
	record_begin(&client, GPU_OP_CMD_END_QUERY);
	vulkan_write_u64(&client, TEST_QUERIES);
	vulkan_write_u32(&client, 0);
	length = wire_end(wire, sizeof(wire));
	record_begin(&client, GPU_OP_CMD_END_VIDEO_CODING);
	write_bytes(&client, wire, length);
	command_begin(&client, GPU_OP_END_COMMAND_BUFFER);
	vulkan_write_u64(&client, TEST_COMMAND);

	/* vkQueueSubmit of the one command buffer, then the query's status. */
	command_begin(&client, GPU_OP_QUEUE_SUBMIT);
	vulkan_write_u64(&client, 0x103);
	vulkan_write_u32(&client, 1);
	vulkan_write_u64(&client, 1);
	vulkan_write_u32(&client, VK_STRUCTURE_TYPE_SUBMIT_INFO);
	vulkan_write_u64(&client, 0);
	vulkan_write_u32(&client, 0);
	vulkan_write_u64(&client, 0);
	vulkan_write_u64(&client, 0);
	vulkan_write_u32(&client, 1);
	vulkan_write_u64(&client, 1);
	vulkan_write_u64(&client, TEST_COMMAND);
	vulkan_write_u32(&client, 0);
	vulkan_write_u64(&client, 0);
	vulkan_write_u64(&client, 0);
	command_begin(&client, GPU_OP_GET_QUERY_POOL_RESULTS);
	vulkan_write_u64(&client, TEST_DEVICE);
	vulkan_write_u64(&client, TEST_QUERIES);
	vulkan_write_u32(&client, 0);
	vulkan_write_u32(&client, 1);
	vulkan_write_u64(&client, 16);
	vulkan_write_u64(&client, 16);
	vulkan_write_u64(&client, 16);
	vulkan_write_u32(&client, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
	check(frame_run(world->session, &client) == 0, "the submission ran");

	/* The begin, the end and the submission succeeded, then the status. */
	at = TEST_REPLY_AT / 4U;
	check(reply_u32(&at) == GPU_OP_BEGIN_COMMAND_BUFFER && reply_u32(&at) == VK_SUCCESS, "recording begun");
	check(reply_u32(&at) == GPU_OP_END_COMMAND_BUFFER && reply_u32(&at) == VK_SUCCESS, "recording ended");
	check(reply_u32(&at) == GPU_OP_QUEUE_SUBMIT && reply_u32(&at) == VK_SUCCESS, "submitted");
	check(reply_u32(&at) == GPU_OP_GET_QUERY_POOL_RESULTS && reply_u32(&at) == VK_SUCCESS && reply_u64(&at) == 16, "query read");
	status = (int64_t)reply_u64(&at);
	check(reply_u64(&at) == 1U, "query available");
	return status;
}

/* A key picture of 352x288 into a slot: no references, every name refreshed. */
static void
picture_key(struct test_world *world, struct wire_vp9_decode *picture, int32_t setup)
{
	memset(picture, 0, sizeof(*picture));
	picture->buffer = (uint64_t)(uintptr_t)&world->buffer;
	picture->range = TEST_RANGE;
	picture->view = (uint64_t)(uintptr_t)&world->views[VIEW_FRAME];
	picture->width = TEST_WIDTH;
	picture->height = TEST_HEIGHT;
	picture->setup = setup;
	picture->names[0] = -1;
	picture->names[1] = -1;
	picture->names[2] = -1;
	picture->compressed_offset = 18U;
	picture->tiles_offset = 40U;
	picture->std.flags.show_frame = 1U;
	picture->std.frame_type = STD_VIDEO_VP9_FRAME_TYPE_KEY;
	picture->std.refresh_frame_flags = 0xffU;
	picture->std.base_q_idx = 60U;
	picture->color.BitDepth = 8U;
	picture->color.subsampling_x = 1U;
	picture->color.subsampling_y = 1U;
	picture->filter.loop_filter_level = 10U;
}

/* An inter picture into a slot, predicting from the three slots, which the decode lists once each. */
static void
picture_inter(struct test_world *world, struct wire_vp9_decode *picture, int32_t setup, uint32_t refresh, int32_t last, int32_t golden, int32_t alternate)
{
	unsigned index;
	unsigned other;

	picture_key(world, picture, setup);
	picture->std.frame_type = STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
	picture->std.refresh_frame_flags = (uint8_t)refresh;
	picture->names[0] = last;
	picture->names[1] = golden;
	picture->names[2] = alternate;
	for (index = 0; index < 3U; index++) {
		for (other = 0; other < picture->slot_count; other++) {
			if (picture->slots[other] == picture->names[index])
				break;
		}
		if (other < picture->slot_count)
			continue;
		picture->slots[other] = picture->names[index];
		picture->slot_width[other] = TEST_WIDTH;
		picture->slot_height[other] = TEST_HEIGHT;
		picture->slot_count++;
	}
}

/* Whether a picture decodes, run once, into the number and from the numbers given. */
static int
decoded(struct test_world *world, const struct wire_vp9_decode *picture, uint32_t current, uint32_t last, uint32_t golden, uint32_t alternate)
{
	unsigned before;

	before = engine_decodes;
	if (decode(world, picture, 0U) != 1 || engine_decodes != before + 1U)
		return 0;
	return engine_last.current == current && engine_last.references[0] == last &&
	    engine_last.references[1] == golden && engine_last.references[2] == alternate;
}

/*
 * A picture the decoder refuses: not run, the query in error, the next
 * inter picture refused too, and a key picture running after one new
 * creation.
 */
static void
refused_picture(struct test_world *world, struct wire_vp9_decode *picture, const char *reason, const char *what)
{
	struct wire_vp9_decode next;
	unsigned decodes;
	unsigned creates;
	int64_t status;
	char name[160];

	decodes = engine_decodes;
	creates = engine_creates;
	status = decode(world, picture, 0U);
	snprintf(name, sizeof(name), "%s: refused for its reason", what);
	check(status == -1 && engine_decodes == decodes && strcmp(skip_reason, reason) == 0, name);
	picture_inter(world, &next, 1, 1U, 0, 0, 0);
	snprintf(name, sizeof(name), "%s: the inter picture after it refused", what);
	check(decode(world, &next, 0U) == -1 && engine_decodes == decodes, name);
	picture_key(world, &next, 0);
	snprintf(name, sizeof(name), "%s: a key picture runs after one new creation", what);
	check(decoded(world, &next, 0U, 0x7fU, 0x7fU, 0x7fU) && engine_creates == creates + 1U, name);
}

/* Every picture the checks refuse. */
static void
test_skips(void)
{
	struct test_world world;
	struct wire_vp9_decode picture;

	open_world(&world);
	picture_key(&world, &picture, 0);
	check(decoded(&world, &picture, 0U, 0x7fU, 0x7fU, 0x7fU), "skips: the first key picture");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.compressed_offset = 0U;
	refused_picture(&world, &picture, "VP9 header offsets out of order", "offsets out of order");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.tiles_offset = TEST_RANGE;
	refused_picture(&world, &picture, "VP9 tiles outside the bitstream range", "tiles outside the range");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.offset = 64U;
	refused_picture(&world, &picture, "a bitstream off its boundary", "bitstream off 128");
	picture_inter(&world, &picture, 1, 1U, -1, 0, 0);
	refused_picture(&world, &picture, "VP9 reference slot out of range", "negative slot");
	picture_inter(&world, &picture, 1, 1U, 16, 0, 0);
	refused_picture(&world, &picture, "VP9 reference slot out of range", "slot 16");
	picture_inter(&world, &picture, 1, 1U, 7, 0, 0);
	refused_picture(&world, &picture, "VP9 reference slot holds no picture", "slot without a picture");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.slot_count = 0U;
	refused_picture(&world, &picture, "a reference the decode does not list", "reference not listed");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.slot_width[0] = 320U;
	refused_picture(&world, &picture, "VP9 reference size differs from its slot", "reference of another size");
	picture_key(&world, &picture, 0);
	picture.view = (uint64_t)(uintptr_t)&world.views[VIEW_LARGE];
	picture.width = 384U;
	picture.height = 320U;
	refused_picture(&world, &picture, "VP9 picture larger than the session", "larger than the session");
	picture_key(&world, &picture, 0);
	picture.view = (uint64_t)(uintptr_t)&world.views[VIEW_SMALL];
	refused_picture(&world, &picture, "VP9 picture larger than the output image", "larger than the output");
	picture_key(&world, &picture, -1);
	refused_picture(&world, &picture, "VP9 output slot out of range", "no setup slot");
	picture_inter(&world, &picture, 0, 1U, 0, 0, 0);
	refused_picture(&world, &picture, "VP9 reference slot is the output slot", "setup slot as reference");
	picture_key(&world, &picture, 0);
	picture.std.refresh_frame_flags = 0x7fU;
	refused_picture(&world, &picture, "VP9 key frame not refreshing every reference", "key not refreshing all");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	picture.std.interpolation_filter = (StdVideoVP9InterpolationFilter)5;
	refused_picture(&world, &picture, "VP9 interpolation filter out of range", "enumeration out of range");
	picture_inter(&world, &picture, 4, 1U, 0, 1, 2);
	picture.slots[picture.slot_count] = 3;
	picture.slot_width[picture.slot_count] = TEST_WIDTH;
	picture.slot_height[picture.slot_count] = TEST_HEIGHT;
	picture.slot_count++;
	refused_picture(&world, &picture, "more references than the session's", "four references");
	close_world(&world);
}

/* What is reported of VP9: the capabilities, the profile's format, and the profiles refused. */
static void
test_capabilities(void)
{
	static const uint32_t profiles[3] = { 0U, 1U, 0U };
	static const uint32_t depths[3] = {
		VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
		VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
		VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
	};
	static const int32_t results[3] = { 0, -1000023004, -1000023003 };
	struct test_world world;
	struct vulkan_writer client;
	char name[256];
	size_t length;
	unsigned at;
	unsigned index;
	unsigned word;

	open_world(&world);
	for (index = 0; index < 3U; index++) {
		length = wire_capabilities(profiles[index], depths[index], wire, sizeof(wire));
		frame_begin(&client);
		command_begin(&client, GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES);
		vulkan_write_u64(&client, 0x101);
		write_bytes(&client, wire, length);
		check(frame_run(world.session, &client) == 0, "capabilities ran");
		at = TEST_REPLY_AT / 4U;
		check(reply_u32(&at) == GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES && (int32_t)reply_u32(&at) == results[index],
		    "capabilities: profile 0 of 8 bits, not profile 1 nor 10 bits");
		if (index != 0U)
			continue;
		check(reply_u64(&at) == 1 && reply_u32(&at) == VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR && reply_u64(&at) == 1 &&
		    reply_u32(&at) == VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR && reply_u64(&at) == 1 &&
		    reply_u32(&at) == VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR && reply_u64(&at) == 0, "capabilities: the shape");
		check(reply_u32(&at) == STD_VIDEO_VP9_LEVEL_5_1, "capabilities: level 5.1");
		check(reply_u32(&at) == VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR, "capabilities: coincide");
		check(reply_u32(&at) == VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR && reply_u64(&at) == 128 && reply_u64(&at) == 128,
		    "capabilities: separate references, bitstream on 128");
		check(reply_u32(&at) == 16 && reply_u32(&at) == 16 && reply_u32(&at) == 16 && reply_u32(&at) == 16,
		    "capabilities: granularity and smallest 16");
		check(reply_u32(&at) == 4096 && reply_u32(&at) == 2304, "capabilities: largest 4096x2304");
		check(reply_u32(&at) == 16 && reply_u32(&at) == 3, "capabilities: 16 slots, 3 references");
		check(reply_u64(&at) == 256, "capabilities: the header's name");
		for (word = 0; word < 64U; word++)
			memcpy(name + word * 4U, &reply_words[at + word], 4U);
		at += 64U;
		check(strcmp(name, "VK_STD_vulkan_video_codec_vp9_decode") == 0, "capabilities: the VP9 decode header");
		check(reply_u32(&at) == VK_MAKE_VIDEO_STD_VERSION(1, 0, 0), "capabilities: the header's version");
	}

	/* The profile's one format: NV12. */
	length = wire_format_query(0U, VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, wire, sizeof(wire));
	frame_begin(&client);
	command_begin(&client, GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_FORMAT_PROPERTIES);
	vulkan_write_u64(&client, 0x101);
	write_bytes(&client, wire, length);
	check(frame_run(world.session, &client) == 0, "format query ran");
	at = TEST_REPLY_AT / 4U;
	check(reply_u32(&at) == GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_FORMAT_PROPERTIES && reply_u32(&at) == VK_SUCCESS && reply_u64(&at) == 1 &&
	    reply_u32(&at) == 1U && reply_u64(&at) == 1 && reply_u32(&at) == VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR &&
	    reply_u64(&at) == 0 && reply_u32(&at) == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, "format query: one format, NV12");
	close_world(&world);
}

/* Sessions accepted and refused, what an allocation that fails leaves, and no parameters object. */
static void
test_sessions(void)
{
	struct test_world world;
	struct wire_vp9_session wanted;
	struct vulkan_writer client;
	bool *refusals[3];
	unsigned dpbs;
	unsigned live;
	unsigned kernel;
	unsigned sessions;
	unsigned index;
	size_t length;
	unsigned at;

	open_world(&world);
	check(engine_taken == amdrdna_vcn_vp9_dpb_bytes(TEST_WIDTH, TEST_HEIGHT) + amdrdna_vcn_vp9_context_bytes(),
	    "sessions: the DPB and the context counted");

	/* Refused: the limits, then the header's name and version, then the profiles. */
	wanted = wanted_session();
	wanted.slots = 17U;
	check(create_session(&world, 0x960, &wanted) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "sessions: 17 slots");
	wanted = wanted_session();
	wanted.references = 4U;
	check(create_session(&world, 0x960, &wanted) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "sessions: 4 references");
	wanted = wanted_session();
	wanted.width = 4096U;
	wanted.height = 2305U;
	check(create_session(&world, 0x960, &wanted) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "sessions: 4096x2305");
	wanted = wanted_session();
	wanted.name = "VK_STD_vulkan_video_codec_h264_decode";
	check(create_session(&world, 0x960, &wanted) == (uint32_t)-1000023005, "sessions: another header");
	wanted = wanted_session();
	wanted.version = VK_MAKE_VIDEO_STD_VERSION(1, 1, 0);
	check(create_session(&world, 0x960, &wanted) == (uint32_t)-1000023005, "sessions: a newer header");
	wanted = wanted_session();
	wanted.profile = 1U;
	check(create_session(&world, 0x960, &wanted) == (uint32_t)-1000023004, "sessions: profile 1");
	wanted = wanted_session();
	wanted.depth = VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
	check(create_session(&world, 0x960, &wanted) == (uint32_t)-1000023003, "sessions: 10 bits");

	/* A session whose DPB, context or run cannot be had leaves nothing. */
	refusals[0] = &refuse_dpb;
	refusals[1] = &refuse_context;
	refusals[2] = &refuse_run;
	for (index = 0; index < 3U; index++) {
		dpbs = dpbs_live;
		live = runs_live;
		kernel = allocations;
		sessions = engine_sessions;
		*refusals[index] = true;
		wanted = wanted_session();
		check(create_session(&world, 0x961, &wanted) == (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY, "sessions: an allocation refused");
		*refusals[index] = false;
		check(dpbs_live == dpbs && runs_live == live && allocations == kernel && engine_sessions == sessions,
		    "sessions: a refused session leaves nothing");
	}

	/* The largest session, then destroyed. */
	wanted = wanted_session();
	wanted.width = 4096U;
	wanted.height = 2304U;
	dpbs = dpbs_live;
	check(create_session(&world, 0x962, &wanted) == VK_SUCCESS && dpbs_live == dpbs + 1U, "sessions: 4096x2304");
	destroy_session(&world, 0x962);
	check(dpbs_live == dpbs, "sessions: destroyed");

	/* A VP9 session takes no parameters object. */
	length = wire_parameters((uint64_t)(uintptr_t)&world.video, wire, sizeof(wire));
	frame_begin(&client);
	write_create(&client, GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS);
	client.bytes -= 8U;
	write_bytes(&client, wire, length);
	write_tail(&client, 0x970);
	check(frame_run(world.session, &client) == 0, "sessions: parameters create ran");
	at = TEST_REPLY_AT / 4U;
	check(reply_u32(&at) == GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS && reply_u32(&at) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED,
	    "sessions: no parameters for VP9");
	close_world(&world);
}

/*
 * A key picture and three inter pictures: each goes into the smallest
 * number no name and no reference holds; a segmented picture's table; a
 * picture refreshing nothing leaves its number free and its slot empty.
 */
static void
test_numbers(void)
{
	struct test_world world;
	struct wire_vp9_decode picture;
	uint8_t expected[AMDRDNA_VCN_VP9_TABLE_BYTES];
	unsigned index;

	open_world(&world);
	memset(expected, 0, sizeof(expected));
	picture_key(&world, &picture, 0);
	check(decoded(&world, &picture, 0U, 0x7fU, 0x7fU, 0x7fU), "numbers: the key picture into 0");
	check(engine_last.handle == 0x41U, "numbers: the message names the session's handle");
	check(memcmp(engine_last.table, expected, sizeof(expected)) == 0, "numbers: no segmentation, an empty table");
	picture_inter(&world, &picture, 1, 1U, 0, 0, 0);
	check(decoded(&world, &picture, 1U, 0U, 0U, 0U), "numbers: the first inter picture into 1");
	picture_inter(&world, &picture, 2, 2U, 1, 0, 0);
	check(decoded(&world, &picture, 2U, 1U, 0U, 0U), "numbers: the second into 2");

	/* Segment 1 with a quantizer of -3 and a filter level of 5, added to the frame's. */
	picture_inter(&world, &picture, 3, 4U, 1, 2, 0);
	picture.std.flags.segmentation_enabled = 1U;
	for (index = 0; index < 7U; index++)
		picture.segmentation.segmentation_tree_probs[index] = (uint8_t)(10U + index);
	for (index = 0; index < 3U; index++)
		picture.segmentation.segmentation_pred_prob[index] = (uint8_t)(20U + index);
	picture.segmentation.FeatureEnabled[1] = 3U;
	picture.segmentation.FeatureData[1][0] = -3;
	picture.segmentation.FeatureData[1][1] = 5;
	check(decoded(&world, &picture, 3U, 1U, 2U, 0U), "numbers: the third into 3");
	expected[2304 + 4] = 0xfdU;
	expected[2304 + 5] = 0xffU;
	expected[2304 + 6] = 0x05U;
	for (index = 0; index < 7U; index++)
		expected[2336 + index] = (uint8_t)(10U + index);
	for (index = 0; index < 3U; index++)
		expected[2343 + index] = (uint8_t)(20U + index);
	expected[2347 + 1] = 3U;
	check(memcmp(engine_last.table, expected, sizeof(expected)) == 0, "numbers: the segmented picture's table");

	/* Refreshing nothing: into 4, its slot empty, and 4 free for the next. */
	picture_inter(&world, &picture, 4, 0U, 1, 2, 3);
	check(decoded(&world, &picture, 4U, 1U, 2U, 3U), "numbers: a picture refreshing nothing into 4");
	picture_inter(&world, &picture, 5, 1U, 1, 2, 3);
	check(decoded(&world, &picture, 4U, 1U, 2U, 3U), "numbers: the next picture takes 4 again");
	picture_inter(&world, &picture, 6, 1U, 4, 2, 3);
	check(decode(&world, &picture, 0U) == -1, "numbers: the slot of the picture refreshing nothing is empty");
	close_world(&world);
}

/*
 * Eight names on eight pictures: the ninth and tenth pictures take the
 * numbers no name holds any more, and the slots that remembered them are
 * emptied; a reference to a picture no name holds can leave no number free.
 */
static void
test_reuse(void)
{
	struct test_world world;
	struct wire_vp9_decode picture;
	uint32_t round;
	uint32_t index;

	open_world(&world);
	for (round = 0; round < 2U; round++) {
		picture_key(&world, &picture, 0);
		check(decode(&world, &picture, 0U) == 1, "reuse: the key picture");
		for (index = 0; index < 8U; index++) {
			picture_inter(&world, &picture, (int32_t)index + 1, 1U << index, (int32_t)index, (int32_t)index, (int32_t)index);
			check(decoded(&world, &picture, index + 1U, index, index, index), "reuse: a name on each of eight pictures");
		}
		picture_inter(&world, &picture, 9, 1U, 8, 8, 8);
		check(decoded(&world, &picture, 0U, 8U, 8U, 8U), "reuse: the ninth takes 0");
		if (round == 0U) {
			picture_inter(&world, &picture, 11, 0U, 0, 0, 0);
			check(decode(&world, &picture, 0U) == -1 && strcmp(skip_reason, "VP9 reference slot holds no picture") == 0,
			    "reuse: the slot that remembered 0 is empty");
			continue;
		}
		picture_inter(&world, &picture, 10, 2U, 9, 9, 9);
		check(decoded(&world, &picture, 1U, 0U, 0U, 0U), "reuse: the tenth takes 1");
		picture_inter(&world, &picture, 11, 0U, 2, 2, 2);
		check(decode(&world, &picture, 0U) == -1, "reuse: nine numbers held, none free");
	}
	close_world(&world);
}

/* A run that fails, a refused creation and a restart of the engine. */
static void
test_failures(void)
{
	static const int hung[2] = { ETIMEDOUT, EFAULT };
	struct test_world world;
	struct wire_vp9_decode key;
	struct wire_vp9_decode inter;
	unsigned decodes;
	unsigned creates;
	unsigned index;

	open_world(&world);
	picture_key(&world, &key, 0);
	picture_inter(&world, &inter, 1, 1U, 0, 0, 0);

	/* A run that does not end or faults: everything refused until a reset. */
	for (index = 0; index < 2U; index++) {
		check(decode(&world, &key, 0U) == 1, "failures: a key picture");
		engine_decode_error = hung[index];
		check(decode(&world, &inter, 0U) == -1, "failures: a hung or faulted run");
		decodes = engine_decodes;
		check(decode(&world, &key, 0U) == -1 && engine_decodes == decodes, "failures: refused until a reset");
		creates = engine_creates;
		check(decode(&world, &key, VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR) == 1 && engine_creates == creates + 1U,
		    "failures: a reset brings it back");
		check(decode(&world, &inter, 0U) == 1, "failures: an inter picture after the reset's key");
	}

	/* A reset empties the slots. */
	decodes = engine_decodes;
	check(decode(&world, &inter, VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR) == -1 && engine_decodes == decodes,
	    "failures: a reset empties the slots");

	/* Another error: a key picture runs again, after a new creation. */
	check(decode(&world, &key, 0U) == 1, "failures: a key picture again");
	engine_decode_error = EIO;
	check(decode(&world, &inter, 0U) == -1, "failures: a run that failed");
	decodes = engine_decodes;
	check(decode(&world, &inter, 0U) == -1 && engine_decodes == decodes, "failures: its references are gone");
	creates = engine_creates;
	check(decode(&world, &key, 0U) == 1 && engine_creates == creates + 1U, "failures: a key picture after it");

	/* A refused creation: the next key picture makes the session again. */
	engine_decode_error = EIO;
	check(decode(&world, &inter, 0U) == -1, "failures: another failed run");
	engine_create_error = EIO;
	decodes = engine_decodes;
	check(decode(&world, &key, 0U) == -1 && engine_decodes == decodes, "failures: a creation refused");
	check(decode(&world, &key, 0U) == 1, "failures: the creation tried again");

	/* The engine restarted: its pictures are gone, a key picture makes the session again. */
	engine_generation++;
	decodes = engine_decodes;
	creates = engine_creates;
	check(decode(&world, &inter, 0U) == -1 && engine_decodes == decodes && engine_creates == creates,
	    "failures: an inter picture after a restart refused");
	check(decode(&world, &key, 0U) == 1 && engine_creates == creates + 1U, "failures: a key picture after the restart");
	engine_generation++;
	creates = engine_creates;
	check(decode(&world, &key, 0U) == 1 && engine_creates == creates + 1U, "failures: a key picture right after a restart");
	close_world(&world);
}

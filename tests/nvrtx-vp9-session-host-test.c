/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of nvrtx's Vulkan video for VP9 (run by
 * tests/nvrtx-vp9-session-host-test.sh): the real vk-video.c and
 * vk-video-vp9.c over a faked node, memory, log and decoder.  The wire is
 * written here by hand, as libvulkan writes it, and the capabilities,
 * sizes, picture table words and addresses are worked out here from the
 * values the specification and the decoder's layout give.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/drivers/gpu/nvrtx/vk/vk-video.c"

/* A compressed header of a picture, its picture's values and what the model made of them. */
struct vector {
	uint32_t flags, context, reset, filter, quantizer, sign_bias;	/* the picture; the deltas are 0 */
	const uint8_t *header;
	size_t bytes;
	uint32_t seed;			/* of the counts */
	uint32_t used;			/* the context */
	uint32_t transform_mode, reference_mode, fixed, variable[2];
	uint32_t frame_crc;		/* CRC-32 of the picture's probabilities */
	uint32_t contexts_crc;		/* CRC-32 of the four contexts after its end */
};

#include "gpu-vp9-entropy-vectors.h"

/* The bytes a stream and a reply hold at most. */
#define STREAM_MAX	4096U
#define REPLY_MAX	4096U

/* The GPU allocations the fake node keeps at once, and what it spaces their addresses by. */
#define ALLOCATIONS_MAX	64U
#define ADDRESS_STEP	0x10000000ULL

/* The session the tests make, and the size of its pictures. */
#define PICTURE_WIDTH	352U
#define PICTURE_HEIGHT	288U

/* A VP9 session's sizes at PICTURE_WIDTH x PICTURE_HEIGHT: the motion data of one picture and the filter buffer. */
#define MOTION_BYTES	30720U
#define FILTER_BYTES	469760U

/* The identities the tests publish. */
#define ID_SESSION	100U
#define ID_PARAMETERS	101U

/* A wire stream being written. */
struct stream {
	uint8_t data[STREAM_MAX];
	size_t length;
};

/* A GPU allocation of the fake node. */
struct allocation {
	uint8_t *cpu;
	uint64_t va;
	uint64_t bytes;
	uint32_t live;
};

/* Checks run and failed. */
static unsigned g_checks;
static unsigned g_failures;

/* The fake node: its allocations, which allocation and which kern_calloc() fail (0 none, else the nth from now). */
static struct allocation g_allocations[ALLOCATIONS_MAX];
static unsigned g_allocation_count;
static unsigned g_alloc_fail;
static unsigned g_calloc_fail;
static int g_calloc_live;

/* The fake decoder's answers and what it has seen. */
static unsigned g_decodes;
static int g_decode_error;
static int g_open_error;

/* The executor's session and its owner word. */
static struct nvrtx_vk_session g_session;
static int g_owner;

static void check(const char *name, unsigned number, int ok);
static void put32(struct stream *stream, uint32_t value);
static void put64(struct stream *stream, uint64_t value);
static void put_tail(struct stream *stream, uint64_t identity);
static void put_profile(struct stream *stream, uint32_t operation, uint32_t codec_type, uint32_t idc, uint32_t layout, uint32_t depth);
static size_t route(uint32_t opcode, const struct stream *stream, uint8_t *reply, int *error);
static uint32_t get32(const uint8_t *bytes, size_t at);
static uint32_t create_session(uint32_t width, uint32_t height, uint32_t slots, uint32_t references, const char *name, uint32_t version, uint64_t identity);
static void destroy_session(uint64_t identity);
static unsigned live_allocations(void);
static void capabilities_case(uint32_t operation, uint32_t codec_type, uint32_t idc, uint32_t depth, uint32_t codec_record, int32_t expected, const struct stream *answer);
static void expected_capabilities(struct stream *stream, uint32_t record, uint32_t granularity, uint32_t min_width, uint32_t min_height, uint32_t slots, uint32_t references, const char *name);
static void test_capabilities(void);
static void test_session(void);
static void test_parameters(void);

/* Runs every case and reports the counts. */
int
main(void)
{
	/* The session starts empty. */
	memset(&g_session, 0, sizeof(g_session));
	g_session.owner = &g_owner;

	test_capabilities();
	test_session();
	test_parameters();

	printf("nvrtx-vp9-session-host-test: %u checks, %u failures: %s\n", g_checks, g_failures,
	    g_failures == 0U ? "PASS" : "FAIL");

	/* A failed check fails the run. */
	if (g_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* What the code under test calls beside itself. */

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	/* The failure the case asked for. */
	if (g_calloc_fail != 0U) {
		g_calloc_fail--;
		if (g_calloc_fail == 0U)
			return NULL;
	}

	memory = calloc(count, size);
	if (memory != NULL)
		g_calloc_live++;

	return memory;
}

void
kern_free(
	void *memory)
{
	if (memory != NULL)
		g_calloc_live--;
	free(memory);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

int
nvrtx_vk_gpu_alloc_system(
	void *owner,
	uint64_t bytes,
	void **token,
	uint8_t **cpu,
	uint64_t *va)
{
	struct allocation *allocation;

	/* The failure the case asked for. */
	if (g_alloc_fail != 0U) {
		g_alloc_fail--;
		if (g_alloc_fail == 0U)
			return ENOSPC;
	}

	/* A new zeroed allocation at its own address. */
	if (g_allocation_count >= ALLOCATIONS_MAX)
		return ENOSPC;
	allocation = &g_allocations[g_allocation_count];
	allocation->cpu = calloc(1U, (size_t)bytes);
	if (allocation->cpu == NULL)
		return ENOSPC;
	allocation->va = ADDRESS_STEP * (uint64_t)(g_allocation_count + 1U);
	allocation->bytes = bytes;
	allocation->live = 1U;
	g_allocation_count++;

	*token = allocation;
	*cpu = allocation->cpu;
	*va = allocation->va;

	return 0;
}

void
nvrtx_vk_gpu_free(
	void *owner,
	void *token)
{
	struct allocation *allocation;

	allocation = token;
	check("a free of a live allocation", 0U, allocation->live == 1U);
	allocation->live = 0U;
	free(allocation->cpu);
	allocation->cpu = NULL;
}

bool
nvrtx_vk_video_available(
	void *owner)
{
	return true;
}

int
nvrtx_vk_video_open(
	void *owner)
{
	return g_open_error;
}

int
nvrtx_vk_video_decode(
	void *owner,
	uint64_t va,
	uint32_t bytes)
{
	g_decodes++;
	return g_decode_error;
}

bool
nvrtx_vk_video_hevc_trace(
	void *owner)
{
	return false;
}

bool
nvrtx_vk_video_hevc_dxva(
	void *owner)
{
	return false;
}

/* The checks and the wire. */

static void
check(
	const char *name,
	unsigned number,
	int ok)
{
	g_checks++;
	if (ok)
		return;
	g_failures++;
	printf("FAIL %s (%u)\n", name, number);
}

static void
put32(
	struct stream *stream,
	uint32_t value)
{
	if (stream->length + 4U > STREAM_MAX) {
		printf("FAIL the stream is full\n");
		exit(1);
	}

	memcpy(stream->data + stream->length, &value, 4U);
	stream->length += 4U;
}

static void
put64(
	struct stream *stream,
	uint64_t value)
{
	put32(stream, (uint32_t)value);
	put32(stream, (uint32_t)(value >> 32));
}

/* A create's tail: no allocator, the output present, its identity. */
static void
put_tail(
	struct stream *stream,
	uint64_t identity)
{
	put64(stream, 0U);
	put64(stream, 1U);
	put64(stream, identity);
}

/* A profile: its type, the codec's record (codec_type 0 leaves it out), then its four fields. */
static void
put_profile(
	struct stream *stream,
	uint32_t operation,
	uint32_t codec_type,
	uint32_t idc,
	uint32_t layout,
	uint32_t depth)
{
	put32(stream, VIDEO_TYPE_PROFILE);
	if (codec_type == 0U) {
		put64(stream, 0U);
	} else {
		put64(stream, 1U);
		put32(stream, codec_type);
		put64(stream, 0U);
		put32(stream, idc);
		if (codec_type == VIDEO_TYPE_H264_PROFILE)
			put32(stream, layout);
	}

	put32(stream, operation);
	put32(stream, VIDEO_CHROMA_420);
	put32(stream, depth);
	put32(stream, depth);
}

/* Routes a command through the video code; returns the bytes of its reply. */
static size_t
route(
	uint32_t opcode,
	const struct stream *stream,
	uint8_t *reply,
	int *error)
{
	struct i915_wire_reader reader;
	struct i915_wire_writer writer;
	int handled;

	memset(&reader, 0, sizeof(reader));
	memset(&writer, 0, sizeof(writer));
	memset(reply, 0xee, REPLY_MAX);
	reader.base = stream->data;
	reader.size = stream->length;
	writer.base = reply;
	writer.size = REPLY_MAX;
	*error = nvrtx_vk_video_route(&g_session, opcode, 0U, &reader, &writer, &handled);
	check("the video code takes the command", opcode, handled == 1);

	return writer.offset;
}

static uint32_t
get32(
	const uint8_t *bytes,
	size_t at)
{
	uint32_t value;

	memcpy(&value, bytes + at, 4U);
	return value;
}

/* A VP9 session create; returns its VkResult (0 on success). */
static uint32_t
create_session(
	uint32_t width,
	uint32_t height,
	uint32_t slots,
	uint32_t references,
	const char *name,
	uint32_t version,
	uint64_t identity)
{
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	uint8_t bytes[VK_MAX_EXTENSION_NAME_SIZE];
	int error;

	memset(&stream, 0, sizeof(stream));
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, name, strlen(name));
	put64(&stream, 1U);				/* device */
	put64(&stream, 1U);				/* the create info */
	put32(&stream, VIDEO_TYPE_SESSION_CREATE);
	put64(&stream, 0U);				/* no chain */
	put32(&stream, 0U);				/* family */
	put32(&stream, 0U);				/* flags */
	put64(&stream, 1U);				/* the profile */
	put_profile(&stream, VIDEO_OP_DECODE_VP9, VIDEO_TYPE_VP9_PROFILE, 0U, 0U, VIDEO_DEPTH_8);
	put32(&stream, NVRTX_VK_FORMAT_NV12);
	put32(&stream, width);
	put32(&stream, height);
	put32(&stream, NVRTX_VK_FORMAT_NV12);
	put32(&stream, slots);
	put32(&stream, references);
	put64(&stream, 1U);				/* the header's name and version */
	put64(&stream, VK_MAX_EXTENSION_NAME_SIZE);
	memcpy(stream.data + stream.length, bytes, sizeof(bytes));
	stream.length += sizeof(bytes);
	put32(&stream, version);
	put_tail(&stream, identity);

	(void)route(GPU_OP_CREATE_VIDEO_SESSION, &stream, reply, &error);
	check("a session create is read", 0U, error == 0);

	return get32(reply, 0U);
}

static void
destroy_session(
	uint64_t identity)
{
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	int error;

	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put64(&stream, identity);
	put64(&stream, 0U);
	(void)route(GPU_OP_DESTROY_VIDEO_SESSION, &stream, reply, &error);
	check("a session destroy is read", 0U, error == 0);
}

static unsigned
live_allocations(void)
{
	unsigned index;
	unsigned live;

	live = 0U;
	for (index = 0U; index < g_allocation_count; index++)
		live += g_allocations[index].live;

	return live;
}

/* Test 1: the capabilities. */

/*
 * Asks for the capabilities of a profile and compares the whole reply: the
 * expected result alone when the profile is refused, else answer.
 */
static void
capabilities_case(
	uint32_t operation,
	uint32_t codec_type,
	uint32_t idc,
	uint32_t depth,
	uint32_t codec_record,
	int32_t expected,
	const struct stream *answer)
{
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	size_t length;
	int error;

	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);				/* physical device */
	put64(&stream, 1U);				/* the profile */
	put_profile(&stream, operation, codec_type, idc, VIDEO_LAYOUT_PROGRESSIVE, depth);
	put64(&stream, 1U);				/* the output's shape */
	put32(&stream, VIDEO_TYPE_CAPABILITIES);
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_DECODE_CAPABILITIES);
	put64(&stream, 1U);
	put32(&stream, codec_record);
	put64(&stream, 0U);

	length = route(GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES, &stream, reply, &error);
	check("the capabilities are read", operation, error == 0);
	if (expected != 0) {
		check("a refused profile", idc, length == 4U && (int32_t)get32(reply, 0U) == expected);
		return;
	}

	check("the capabilities' length", operation, length == answer->length);
	check("the capabilities", operation, length == answer->length && memcmp(reply, answer->data, length) == 0);
}

/* The whole reply of a taken profile's capabilities. */
static void
expected_capabilities(
	struct stream *stream,
	uint32_t record,
	uint32_t granularity,
	uint32_t min_width,
	uint32_t min_height,
	uint32_t slots,
	uint32_t references,
	const char *name)
{
	uint8_t bytes[VK_MAX_EXTENSION_NAME_SIZE];

	memset(stream, 0, sizeof(*stream));
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, name, strlen(name));

	/* The result, then the three records' types, nested before their fields. */
	put32(stream, 0U);
	put64(stream, 1U);
	put32(stream, VIDEO_TYPE_CAPABILITIES);
	put64(stream, 1U);
	put32(stream, VIDEO_TYPE_DECODE_CAPABILITIES);
	put64(stream, 1U);
	put32(stream, record);
	put64(stream, 0U);

	/* The codec's record: its level (H.264: 5.2 and no field offset). */
	if (record == VIDEO_TYPE_H264_CAPABILITIES) {
		put32(stream, 15U);
		put32(stream, 0U);
		put32(stream, 0U);
	} else if (record == VIDEO_TYPE_H265_CAPABILITIES) {
		put32(stream, 8U);
	} else {
		put32(stream, 9U);
	}

	/* The decode record: the output is the reference. */
	put32(stream, 1U);

	/* The capabilities: separate reference images, 256-byte alignment, sizes, slots and the header. */
	put32(stream, 2U);
	put64(stream, 256U);
	put64(stream, 256U);
	put32(stream, granularity);
	put32(stream, granularity);
	put32(stream, min_width);
	put32(stream, min_height);
	put32(stream, 4096U);
	put32(stream, 4096U);
	put32(stream, slots);
	put32(stream, references);
	put64(stream, VK_MAX_EXTENSION_NAME_SIZE);
	memcpy(stream->data + stream->length, bytes, sizeof(bytes));
	stream->length += sizeof(bytes);
	put32(stream, 1U << 22);
}

static void
test_capabilities(void)
{
	struct stream answer;

	/* VP9 profile 0, then what is refused. */
	expected_capabilities(&answer, VIDEO_TYPE_VP9_CAPABILITIES, 64U, 128U, 128U, 16U, 3U,
	    "VK_STD_vulkan_video_codec_vp9_decode");
	capabilities_case(VIDEO_OP_DECODE_VP9, VIDEO_TYPE_VP9_PROFILE, 0U, VIDEO_DEPTH_8, VIDEO_TYPE_VP9_CAPABILITIES, 0, &answer);
	capabilities_case(VIDEO_OP_DECODE_VP9, VIDEO_TYPE_VP9_PROFILE, 1U, VIDEO_DEPTH_8, VIDEO_TYPE_VP9_CAPABILITIES, VIDEO_ERROR_CODEC, NULL);
	capabilities_case(VIDEO_OP_DECODE_VP9, VIDEO_TYPE_VP9_PROFILE, 0U, 0x4U, VIDEO_TYPE_VP9_CAPABILITIES, VIDEO_ERROR_FORMAT, NULL);
	capabilities_case(VIDEO_OP_DECODE_VP9, 0U, 0U, VIDEO_DEPTH_8, VIDEO_TYPE_VP9_CAPABILITIES, VIDEO_ERROR_CODEC, NULL);

	/* H.264 and H.265 answer as they did. */
	expected_capabilities(&answer, VIDEO_TYPE_H264_CAPABILITIES, 16U, 48U, 16U, 17U, 16U,
	    "VK_STD_vulkan_video_codec_h264_decode");
	capabilities_case(VIDEO_OP_DECODE_H264, VIDEO_TYPE_H264_PROFILE, 100U, VIDEO_DEPTH_8, VIDEO_TYPE_H264_CAPABILITIES, 0, &answer);
	expected_capabilities(&answer, VIDEO_TYPE_H265_CAPABILITIES, 64U, 64U, 64U, 16U, 15U,
	    "VK_STD_vulkan_video_codec_h265_decode");
	capabilities_case(VIDEO_OP_DECODE_H265, VIDEO_TYPE_H265_PROFILE, 1U, VIDEO_DEPTH_8, VIDEO_TYPE_H265_CAPABILITIES, 0, &answer);
}

/* Test 2: the session. */

static void
test_session(void)
{
	static const char name[] = "VK_STD_vulkan_video_codec_vp9_decode";
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	uint32_t result;
	unsigned fail;
	int error;
	int live;

	/* The largest slots and references the decoder takes. */
	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 16U, 3U, name, 1U << 22, ID_SESSION);
	check("a session of 16 slots and 3 references", result, result == 0U);
	check("its run and its tables", live_allocations(), live_allocations() == 2U);

	/* Its two bindings: the motion data of two pictures and the filter buffer, each on 256 bytes. */
	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put64(&stream, ID_SESSION);
	put64(&stream, 1U);
	put32(&stream, 8U);
	put64(&stream, 1U);
	(void)route(GPU_OP_GET_VIDEO_SESSION_MEMORY_REQUIREMENTS, &stream, reply, &error);
	check("the requirements are read", 0U, error == 0 && get32(reply, 0U) == 0U);
	check("two bindings", 0U, get32(reply, 12U) == 2U);
	check("the motion data's size", get32(reply, 40U), get32(reply, 40U) == MOTION_BYTES * 2U);
	check("the filter buffer's size", get32(reply, 76U), get32(reply, 76U) == FILTER_BYTES);
	destroy_session(ID_SESSION);
	check("a destroyed session keeps nothing", live_allocations(), live_allocations() == 0U && g_calloc_live == 0);

	/* What is past the decoder's limits or header. */
	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 17U, 3U, name, 1U << 22, ID_SESSION);
	check("17 slots", result, (int32_t)result == VK_ERROR_INITIALIZATION_FAILED);
	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 16U, 4U, name, 1U << 22, ID_SESSION);
	check("4 references", result, (int32_t)result == VK_ERROR_INITIALIZATION_FAILED);
	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 8U, 3U, "VK_STD_vulkan_video_codec_h264_decode", 1U << 22, ID_SESSION);
	check("another header", result, (int32_t)result == VIDEO_ERROR_STD_VERSION);
	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 8U, 3U, name, 2U << 22, ID_SESSION);
	check("a newer header", result, (int32_t)result == VIDEO_ERROR_STD_VERSION);
	result = create_session(4097U, PICTURE_HEIGHT, 8U, 3U, name, 1U << 22, ID_SESSION);
	check("4097 wide", result, (int32_t)result == VK_ERROR_INITIALIZATION_FAILED);
	result = create_session(PICTURE_WIDTH, 127U, 8U, 3U, name, 1U << 22, ID_SESSION);
	check("127 high", result, (int32_t)result == VK_ERROR_INITIALIZATION_FAILED);
	check("a refused session keeps nothing", live_allocations(), live_allocations() == 0U && g_calloc_live == 0);

	/* Each allocation failing in turn: the run, then the VP9 run, and each kern_calloc() of the create. */
	for (fail = 1U; fail <= 2U; fail++) {
		g_alloc_fail = fail;
		result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 8U, 3U, name, 1U << 22, ID_SESSION);
		check("no GPU memory", fail, (int32_t)result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
		check("nothing leaks without GPU memory", fail, live_allocations() == 0U && g_calloc_live == 0);
		g_alloc_fail = 0U;
	}

	for (fail = 1U; fail <= 3U; fail++) {
		live = g_calloc_live;
		g_calloc_fail = fail;
		result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 8U, 3U, name, 1U << 22, ID_SESSION);
		check("no host memory", fail, (int32_t)result == VK_ERROR_OUT_OF_HOST_MEMORY);
		check("nothing leaks without host memory", fail, live_allocations() == 0U && g_calloc_live == live);
		g_calloc_fail = 0U;
	}
}

/* Test 3: no parameter sets, and no VP9 picture outside a decode. */

static void
test_parameters(void)
{
	static const char name[] = "VK_STD_vulkan_video_codec_vp9_decode";
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	struct nvrtx_vk_record record;
	struct i915_wire_reader reader;
	struct nvrtx_vk_command_buffer command;
	uint32_t result;
	int error;

	result = create_session(PICTURE_WIDTH, PICTURE_HEIGHT, 8U, 3U, name, 1U << 22, ID_SESSION);
	check("a session for the parameters", result, result == 0U);

	/* A parameters object of a VP9 session is refused. */
	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_PARAMETERS_CREATE);
	put64(&stream, 0U);
	put32(&stream, 0U);
	put64(&stream, 0U);
	put64(&stream, ID_SESSION);
	put_tail(&stream, ID_PARAMETERS);
	(void)route(GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS, &stream, reply, &error);
	check("VP9 parameters are refused", get32(reply, 0U), error == 0 && get32(reply, 0U) != 0U);

	/* A VP9 picture chained to a command that is not a decode: the stream is refused. */
	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_CONTROL);
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_VP9_PICTURE);
	put64(&stream, 0U);
	put64(&stream, 0U);
	put32(&stream, 0U);
	memset(&command, 0, sizeof(command));
	memset(&record, 0, sizeof(record));
	memset(&reader, 0, sizeof(reader));
	reader.base = stream.data;
	reader.size = stream.length;
	record.opcode = GPU_OP_CMD_CONTROL_VIDEO_CODING;
	error = nvrtx_vk_video_record(&g_session, &command, GPU_OP_CMD_CONTROL_VIDEO_CODING, &reader, &record);
	check("a VP9 picture outside a decode", (unsigned)error, error == EINVAL && reader.error != 0);
	nvrtx_vk_video_drop(&record);
	destroy_session(ID_SESSION);
}

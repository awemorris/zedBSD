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
#define ID_MEMORY	200U	/* the session's bindings */
#define ID_BUFFER	201U	/* the bitstream */
#define ID_STORAGE	202U	/* the buffer's memory */
#define ID_IMAGES	300U	/* one for each slot, and one smaller */
#define ID_VIEWS	400U
#define ID_PICTURES	500U	/* the images' memories */

/* The images: one for each slot (the output of a decode into it), then a small one. */
#define IMAGES		18U
#define SMALL_IMAGE	17U

/* Where the fake node puts the objects' memory; each image's after the last. */
#define BINDING_VA	0x5000000000ULL
#define BUFFER_VA	0x6000000000ULL
#define IMAGE_VA	0x7000000000ULL
#define IMAGE_STEP	0x10000000ULL

/* The bitstream buffer, and the bytes of the uncompressed header the tests put first. */
#define BUFFER_BYTES	(16U * 1024U * 1024U)
#define UNCOMPRESSED	16U

/* The decoder's methods in a VP9 push buffer. */
#define METHOD_PIC		0x8101U
#define METHOD_BITSTREAM	0x8102U
#define METHOD_STATUS		0x8109U
#define METHOD_PROBABILITIES	0x8170U
#define METHOD_COUNTS		0x8171U
#define METHOD_MAP_READ		0x8172U
#define METHOD_MAP_WRITE	0x8173U
#define METHOD_TILES		0x8174U
#define METHOD_MOTION_WRITE	0x8175U
#define METHOD_MOTION_READ	0x8176U
#define METHOD_FILTER		0x8177U
#define METHOD_LUMA		0x810cU
#define METHOD_CHROMA		0x811dU
#define METHODS			0x200U

/* The picture's flags the wire carries (bits 0 to 7 of the standard's). */
#define STD_PREVIOUS_MOTION	(1U << 7)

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

/* What the fake decoder does with a picture, and what the last one named. */
static uint32_t g_status_at = 0xffffffffU;	/* the status word it sets */
static int g_rewrite;				/* it rewrites the application's buffer */
static uint32_t g_count_seed;			/* the counts of the next picture */
static uint32_t g_method[METHODS];		/* by method - 0x8100 */
static uint32_t g_luma[NVRTX_NVDEC_VP9_SURFACES];
static uint32_t g_chroma[NVRTX_NVDEC_VP9_SURFACES];

/* The objects' memory: the images', the bindings' and the bitstream's. */
static struct nvrtx_vk_memory g_binding_memory;
static struct nvrtx_vk_memory g_buffer_memory;
static struct nvrtx_vk_memory g_image_memory[IMAGES];
static struct nvrtx_vk_image g_images[IMAGES];
static struct nvrtx_vk_view g_views[IMAGES];
static struct nvrtx_vk_buffer g_buffer;
static struct video_pool g_pool;

/* A decode command, and the bytes of its bitstream. */
struct decode {
	uint32_t flags;				/* the standard's one-bit values */
	uint32_t key;
	uint32_t context, reset, refresh, sign_bias, filter, quantizer;
	int32_t refs[3];			/* the picture's last, golden and altref */
	uint32_t listed;			/* the slots the command names */
	int32_t list[4];
	uint32_t list_image[4];
	uint32_t list_width[4];
	uint32_t width, height;			/* the output's */
	int32_t x, y;
	uint32_t layer;
	int32_t setup;				/* -1 without */
	uint32_t output;			/* the image */
	uint32_t setup_image;			/* the setup slot's */
	const uint8_t *header;
	uint32_t header_bytes;
	uint32_t tile_bytes;
	uint32_t offset;
	int32_t range_delta;			/* added to the range */
	int32_t offset_delta;			/* added to the compressed header's offset */
	int picture;				/* 0: the decode carries no VP9 picture */
	int reset_session;			/* a RESET before the decode */
};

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
static uint8_t *address_of(uint64_t va);
static uint32_t crc32_of(const void *data, size_t length);
static void fill_counts(uint8_t *table, uint32_t seed);
static void push_parse(const uint8_t *push, uint32_t bytes);
static uint64_t method_address(uint32_t method);
static void rig_open(uint32_t width, uint32_t height, int bind);
static void rig_close(void);
static struct video_session *rig_session(void);
static void publish(enum i915_vk_object_kind kind, uint64_t identity, void *payload);
static int drop_nothing(struct nvrtx_vk_session *session, void *payload);
static void decode_init(struct decode *decode, const struct vector *vector, int32_t setup);
static void decode_list(struct decode *decode, int32_t first, int32_t second, int32_t third);
static void encode_resource(struct stream *stream, uint32_t image, int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t layer);
static void encode_picture(struct stream *stream, const struct decode *decode);
static void record_command(struct nvrtx_vk_command_buffer *command, uint32_t opcode, const struct stream *stream);
static void record_decode(struct nvrtx_vk_command_buffer *command, struct nvrtx_vk_record *records, const struct decode *decode);
static int run_records(struct nvrtx_vk_command_buffer *command);
static void drop_records(struct nvrtx_vk_command_buffer *command);
static int run_decode(const struct decode *decode, int *status);
static void expect_ran(const char *name, unsigned number, const struct decode *decode);
static void expect_skipped(const char *name, unsigned number, const struct decode *decode);
static void test_pictures(void);
static void test_picture(unsigned number, const struct decode *decode, const struct vector *vector, struct drv_gpu_vp9_entropy *mirror, uint32_t flags, uint32_t motion_write, uint32_t map_write, int cleared);
static void test_copies(void);
static void test_copy(unsigned number, const struct decode *decode, uint32_t allocation_bytes);
static void test_skips(void);
static void test_failures(void);
static void test_again(void);

/* Runs every case and reports the counts. */
int
main(void)
{
	/* A line at a time, so that a failed check is seen before a sanitizer stops the run. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0U);

	/* The session starts empty. */
	memset(&g_session, 0, sizeof(g_session));
	g_session.owner = &g_owner;

	test_capabilities();
	test_session();
	test_parameters();
	test_pictures();
	test_copies();
	test_skips();
	test_again();

	/* Last: what a decoder that did not finish holds stays held. */
	test_failures();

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
nvrtx_vk_buffer_address(
	const struct nvrtx_vk_buffer *buffer,
	uint64_t *va,
	uint8_t **cpu)
{
	const struct nvrtx_vk_memory *memory;

	memory = buffer->memory->payload;
	*va = memory->va + buffer->offset;
	*cpu = memory->cpu + buffer->offset;

	return 0;
}

int
nvrtx_vk_buffer_cpu(
	struct nvrtx_vk_session *session,
	const struct nvrtx_vk_buffer *buffer,
	uint8_t **cpu)
{
	return EINVAL;
}

int
nvrtx_vk_image_address(
	const struct nvrtx_vk_image *image,
	uint64_t *va,
	uint8_t **cpu)
{
	const struct nvrtx_vk_memory *memory;

	memory = image->memory->payload;
	*va = memory->va;
	*cpu = NULL;

	return 0;
}

void
nvrtx_vk_gpu_copied(
	void *owner,
	uint64_t bytes)
{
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
	unsigned index;

	/* The failure the case asked for. */
	if (g_alloc_fail != 0U) {
		g_alloc_fail--;
		if (g_alloc_fail == 0U)
			return ENOSPC;
	}

	/* A new zeroed allocation in the first free place, each place with its own address. */
	for (index = 0U; index < g_allocation_count; index++) {
		if (!g_allocations[index].live)
			break;
	}
	if (index >= ALLOCATIONS_MAX)
		return ENOSPC;
	allocation = &g_allocations[index];
	allocation->cpu = calloc(1U, (size_t)bytes);
	if (allocation->cpu == NULL)
		return ENOSPC;
	allocation->va = ADDRESS_STEP * (uint64_t)(index + 1U);
	allocation->bytes = bytes;
	allocation->live = 1U;
	if (index == g_allocation_count)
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
	uint8_t *status;
	uint8_t *counts;

	g_decodes++;
	push_parse(address_of(va), bytes);
	if (g_rewrite)
		memset(g_buffer_memory.cpu, 0xee, BUFFER_BYTES);

	/* The counts and the status the picture's decode left. */
	counts = address_of(method_address(METHOD_COUNTS));
	fill_counts(counts, g_count_seed);
	status = address_of(method_address(METHOD_STATUS));
	if (g_status_at != 0xffffffffU) {
		status[g_status_at] = 1U;
		g_status_at = 0xffffffffU;
	}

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
	struct stream stream;
	uint8_t reply[REPLY_MAX];
	int error;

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

	/* The one queue family decodes H.264 (1), H.265 (2) and VP9 (8). */
	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put32(&stream, 1U);
	(void)route(GPU_OP_GET_PHYSICAL_DEVICE_QUEUE_FAMILY_VIDEO_PROPERTIES, &stream, reply, &error);
	check("the family's operations", get32(reply, 12U), error == 0 && get32(reply, 12U) == 0xbU);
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

/* The fake node's memory, the counts and the push buffer. */

/* The CPU's view of a GPU address of a live allocation. */
static uint8_t *
address_of(
	uint64_t va)
{
	unsigned index;

	for (index = 0U; index < g_allocation_count; index++) {
		if (g_allocations[index].live &&
		    va >= g_allocations[index].va &&
		    va < g_allocations[index].va + g_allocations[index].bytes)
			return g_allocations[index].cpu + (va - g_allocations[index].va);
	}

	printf("FAIL an address outside the allocations\n");
	exit(1);
}

static uint32_t
crc32_of(
	const void *data,
	size_t length)
{
	const uint8_t *bytes;
	uint32_t crc;
	size_t index;
	unsigned bit;

	bytes = data;
	crc = 0xffffffffU;
	for (index = 0U; index < length; index++) {
		crc ^= bytes[index];
		for (bit = 0U; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}

	return ~crc;
}

/* A count table of small words. */
static void
fill_counts(
	uint8_t *table,
	uint32_t seed)
{
	uint32_t state;
	uint32_t value;
	uint32_t index;

	state = seed;
	for (index = 0U; index < NVRTX_NVDEC_VP9_COUNT_BYTES / 4U; index++) {
		state = state * 1103515245U + 12345U;
		value = (state >> 16) % 40U;
		memcpy(table + index * 4U, &value, 4U);
	}
}

/* Keeps the value of each method of a push buffer, and the planes' four values. */
static void
push_parse(
	const uint8_t *push,
	uint32_t bytes)
{
	uint32_t at;
	uint32_t header;
	uint32_t method;
	uint32_t count;
	uint32_t index;
	uint32_t value;

	memset(g_method, 0, sizeof(g_method));
	for (at = 0U; at + 4U <= bytes; at += count * 4U) {
		header = get32(push, at);
		at += 4U;
		method = header & 0xffffU;
		count = (header >> 16) & 0x1fffU;
		for (index = 0U; index < count; index++) {
			value = get32(push, at + index * 4U);
			if (method == METHOD_LUMA && index < NVRTX_NVDEC_VP9_SURFACES)
				g_luma[index] = value;
			else if (method == METHOD_CHROMA && index < NVRTX_NVDEC_VP9_SURFACES)
				g_chroma[index] = value;
			else if (method >= 0x8100U && method - 0x8100U + index < METHODS)
				g_method[method - 0x8100U + index] = value;
		}
	}
}

/* The address a method carries in 256-byte units. */
static uint64_t
method_address(
	uint32_t method)
{
	return (uint64_t)g_method[method - 0x8100U] << 8;
}

/* A session of width by height with its images, buffer and, when bind, bindings. */
static void
rig_open(
	uint32_t width,
	uint32_t height,
	int bind)
{
	struct stream stream;
	struct video_session *state;
	uint8_t reply[REPLY_MAX];
	uint64_t at;
	unsigned index;
	uint32_t result;
	int error;

	memset(&g_session, 0, sizeof(g_session));
	g_session.owner = &g_owner;
	result = create_session(width, height, 16U, 3U, "VK_STD_vulkan_video_codec_vp9_decode", 1U << 22, ID_SESSION);
	check("the rig's session", result, result == 0U);
	state = rig_session();

	/* The bitstream's buffer. */
	memset(&g_buffer_memory, 0, sizeof(g_buffer_memory));
	g_buffer_memory.bytes = BUFFER_BYTES;
	g_buffer_memory.cpu = calloc(1U, BUFFER_BYTES);
	g_buffer_memory.va = BUFFER_VA;
	g_buffer_memory.attached = true;
	publish(I915_VK_OBJ_MEMORY, ID_STORAGE, &g_buffer_memory);
	memset(&g_buffer, 0, sizeof(g_buffer));
	g_buffer.size = BUFFER_BYTES;
	g_buffer.memory = nvrtx_vk_object_find(&g_session, I915_VK_OBJ_MEMORY, ID_STORAGE);
	publish(I915_VK_OBJ_BUFFER, ID_BUFFER, &g_buffer);

	/* The images, all as large as the tests' pictures but one, and their views. */
	for (index = 0U; index < IMAGES; index++) {
		memset(&g_image_memory[index], 0, sizeof(g_image_memory[index]));
		g_image_memory[index].va = IMAGE_VA + (uint64_t)index * IMAGE_STEP;
		g_image_memory[index].attached = true;
		publish(I915_VK_OBJ_MEMORY, ID_PICTURES + index, &g_image_memory[index]);
		memset(&g_images[index], 0, sizeof(g_images[index]));
		g_images[index].video = true;
		g_images[index].width = PICTURE_WIDTH;
		g_images[index].height = PICTURE_HEIGHT;
		if (index == SMALL_IMAGE)
			g_images[index].width = PICTURE_WIDTH - 32U;
		g_images[index].pitch = 384U;
		g_images[index].plane_offset[1] = 384U * 320U;
		g_images[index].memory = nvrtx_vk_object_find(&g_session, I915_VK_OBJ_MEMORY, ID_PICTURES + index);
		publish(I915_VK_OBJ_IMAGE, ID_IMAGES + index, &g_images[index]);
		memset(&g_views[index], 0, sizeof(g_views[index]));
		g_views[index].image = nvrtx_vk_object_find(&g_session, I915_VK_OBJ_IMAGE, ID_IMAGES + index);
		publish(I915_VK_OBJ_IMAGE_VIEW, ID_VIEWS + index, &g_views[index]);
	}

	if (!bind)
		return;

	/* One memory for both bindings, the filter buffer after the motion data. */
	memset(&g_binding_memory, 0, sizeof(g_binding_memory));
	at = (state->sizes[0] + 255U) & ~255ULL;
	g_binding_memory.bytes = at + state->sizes[1] + 256U;
	g_binding_memory.va = BINDING_VA;
	g_binding_memory.attached = true;
	publish(I915_VK_OBJ_MEMORY, ID_MEMORY, &g_binding_memory);
	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put64(&stream, ID_SESSION);
	put32(&stream, 2U);
	put64(&stream, 2U);
	for (index = 0U; index < 2U; index++) {
		put32(&stream, VIDEO_TYPE_BIND_MEMORY);
		put64(&stream, 0U);
		put32(&stream, index);
		put64(&stream, ID_MEMORY);
		put64(&stream, index == 0U ? 0U : at);
		put64(&stream, ((uint64_t)state->sizes[index] + 255U) & ~255ULL);
	}

	(void)route(GPU_OP_BIND_VIDEO_SESSION_MEMORY, &stream, reply, &error);
	check("the rig's bindings", 0U, error == 0 && get32(reply, 0U) == 0U);
}

/* Lets go of the rig's objects, which gives the session's memory back. */
static void
rig_close(void)
{
	int error;

	error = nvrtx_vk_objects_close(&g_session);
	check("the rig's objects close", (unsigned)error, error == 0);
	check("a closed rig keeps nothing", live_allocations(), live_allocations() == 0U && g_calloc_live == 0);
	free(g_buffer_memory.cpu);
}

static struct video_session *
rig_session(void)
{
	return nvrtx_vk_payload(&g_session, I915_VK_OBJ_VIDEO_SESSION, ID_SESSION);
}

static void
publish(
	enum i915_vk_object_kind kind,
	uint64_t identity,
	void *payload)
{
	struct nvrtx_vk_object *object;
	int error;

	error = nvrtx_vk_object_publish(&g_session, kind, identity, payload, drop_nothing, &object);
	check("an object published", (unsigned)identity, error == 0);
}

static int
drop_nothing(
	struct nvrtx_vk_session *session,
	void *payload)
{
	return 0;
}

/* A decode of a vector's picture into slot setup, naming no reference. */
static void
decode_init(
	struct decode *decode,
	const struct vector *vector,
	int32_t setup)
{
	memset(decode, 0, sizeof(*decode));
	decode->flags = vector->flags & 0xffU;
	decode->key = (vector->flags & DRV_GPU_VP9_KEY) != 0U;
	decode->context = vector->context;
	decode->reset = vector->reset;
	decode->sign_bias = vector->sign_bias;
	decode->filter = vector->filter;
	decode->quantizer = vector->quantizer;
	decode->refresh = 1U;
	if (decode->key)
		decode->refresh = 0xffU;
	decode->width = PICTURE_WIDTH;
	decode->height = PICTURE_HEIGHT;
	decode->setup = setup;
	decode->output = (uint32_t)setup;
	decode->setup_image = (uint32_t)setup;
	decode->header = vector->header;
	decode->header_bytes = (uint32_t)vector->bytes;
	decode->tile_bytes = 1000U;
	decode->picture = 1;
}

/* The picture's references, and the command's list of the slots they name, each once. */
static void
decode_list(
	struct decode *decode,
	int32_t first,
	int32_t second,
	int32_t third)
{
	unsigned reference;
	unsigned at;

	decode->refs[0] = first;
	decode->refs[1] = second;
	decode->refs[2] = third;
	decode->listed = 0U;
	for (reference = 0U; reference < 3U; reference++) {
		for (at = 0U; at < decode->listed; at++) {
			if (decode->list[at] == decode->refs[reference])
				break;
		}
		if (at < decode->listed)
			continue;
		decode->list[at] = decode->refs[reference];
		decode->list_image[at] = (uint32_t)decode->refs[reference] % IMAGES;
		decode->list_width[at] = PICTURE_WIDTH;
		decode->listed++;
	}
}

static void
encode_resource(
	struct stream *stream,
	uint32_t image,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	uint32_t layer)
{
	put32(stream, VIDEO_TYPE_PICTURE_RESOURCE);
	put64(stream, 0U);
	put32(stream, (uint32_t)x);
	put32(stream, (uint32_t)y);
	put32(stream, width);
	put32(stream, height);
	put32(stream, layer);
	put64(stream, ID_VIEWS + image);
}

/* The VP9 picture information as libvulkan writes it: the standard's picture, its records, the slots and the offsets. */
static void
encode_picture(
	struct stream *stream,
	const struct decode *decode)
{
	unsigned index;
	uint32_t compressed;
	int segmentation;

	put64(stream, 1U);
	put32(stream, decode->flags);
	put32(stream, 0U);				/* profile */
	put32(stream, decode->key ? 0U : 1U);
	put32(stream, decode->context);
	put32(stream, decode->reset);
	put32(stream, decode->refresh);
	put32(stream, decode->sign_bias);
	put32(stream, decode->filter);
	put32(stream, decode->quantizer);
	put32(stream, 0U);				/* the three deltas */
	put32(stream, 0U);
	put32(stream, 0U);
	put32(stream, 0U);				/* tiles: 1 by 1 */
	put32(stream, 0U);

	/* The colour: 8 bits, 4:2:0. */
	put64(stream, 1U);
	put32(stream, 0U);
	put32(stream, 8U);
	put32(stream, 1U);
	put32(stream, 1U);
	put32(stream, 1U);

	/* The loop filter: level 20, sharpness 2, no deltas. */
	put64(stream, 1U);
	put32(stream, 0U);
	put32(stream, 20U);
	put32(stream, 2U);
	for (index = 0U; index < 8U; index++)
		put32(stream, 0U);

	/* The segments, when the picture uses them: the map updated, no features. */
	segmentation = (decode->flags & DRV_GPU_VP9_SEGMENTATION) != 0U;
	put64(stream, segmentation ? 1U : 0U);
	if (segmentation) {
		put32(stream, 1U);
		for (index = 0U; index < 10U; index++)
			put32(stream, 128U);
		for (index = 0U; index < 8U + 32U; index++)
			put32(stream, 0U);
	}

	for (index = 0U; index < 3U; index++)
		put32(stream, (uint32_t)decode->refs[index]);

	/* The headers and the tiles in the range. */
	compressed = (uint32_t)((int32_t)UNCOMPRESSED + decode->offset_delta);
	put32(stream, 0U);
	put32(stream, compressed);
	put32(stream, UNCOMPRESSED + decode->header_bytes);
}

/* Records one command into a command buffer. */
static void
record_command(
	struct nvrtx_vk_command_buffer *command,
	uint32_t opcode,
	const struct stream *stream)
{
	struct nvrtx_vk_record *record;
	struct i915_wire_reader reader;
	int error;

	record = &command->records[command->record_count];
	memset(record, 0, sizeof(*record));
	record->opcode = opcode;
	memset(&reader, 0, sizeof(reader));
	reader.base = stream->data;
	reader.size = stream->length;
	error = nvrtx_vk_video_record(&g_session, command, opcode, &reader, record);
	check("a command recorded", opcode, error == 0 && reader.offset == stream->length);
	command->record_count++;
}

/* Writes a decode's bitstream and records it: begin, an optional RESET, decode, end. */
static void
record_decode(
	struct nvrtx_vk_command_buffer *command,
	struct nvrtx_vk_record *records,
	const struct decode *decode)
{
	struct stream stream;
	uint8_t *bytes;
	uint32_t range;
	uint32_t index;

	/* The application's bytes: an uncompressed header, the compressed header, the tiles. */
	range = UNCOMPRESSED + decode->header_bytes + decode->tile_bytes;
	bytes = g_buffer_memory.cpu + decode->offset;
	memset(bytes, 0x5a, UNCOMPRESSED);
	memcpy(bytes + UNCOMPRESSED, decode->header, decode->header_bytes);
	for (index = 0U; index < decode->tile_bytes; index++)
		bytes[UNCOMPRESSED + decode->header_bytes + index] = (uint8_t)(index * 7U + 3U);

	memset(command, 0, sizeof(*command));
	command->records = records;

	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_BEGIN);
	put64(&stream, 0U);
	put32(&stream, 0U);
	put64(&stream, ID_SESSION);
	put64(&stream, 0U);
	put32(&stream, 0U);
	put64(&stream, 0U);
	record_command(command, GPU_OP_CMD_BEGIN_VIDEO_CODING, &stream);

	if (decode->reset_session) {
		memset(&stream, 0, sizeof(stream));
		put64(&stream, 1U);
		put32(&stream, VIDEO_TYPE_CONTROL);
		put64(&stream, 0U);
		put32(&stream, VIDEO_CONTROL_RESET);
		record_command(command, GPU_OP_CMD_CONTROL_VIDEO_CODING, &stream);
	}

	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_DECODE);
	if (decode->picture) {
		put64(&stream, 1U);
		put32(&stream, VIDEO_TYPE_VP9_PICTURE);
		put64(&stream, 0U);
		encode_picture(&stream, decode);
	} else {
		put64(&stream, 0U);
	}
	put32(&stream, 0U);
	put64(&stream, ID_BUFFER);
	put64(&stream, decode->offset);
	put64(&stream, (uint64_t)(uint32_t)((int32_t)range + decode->range_delta));
	encode_resource(&stream, decode->output, decode->x, decode->y, decode->width, decode->height, decode->layer);
	if (decode->setup >= 0) {
		put64(&stream, 1U);
		put32(&stream, VIDEO_TYPE_REFERENCE_SLOT);
		put64(&stream, 0U);
		put32(&stream, (uint32_t)decode->setup);
		put64(&stream, 1U);
		encode_resource(&stream, decode->setup_image, 0, 0, decode->width, decode->height, 0U);
	} else {
		put64(&stream, 0U);
	}
	put32(&stream, 0U);
	put64(&stream, decode->listed);
	for (index = 0U; index < decode->listed; index++) {
		put32(&stream, VIDEO_TYPE_REFERENCE_SLOT);
		put64(&stream, 0U);
		put32(&stream, (uint32_t)decode->list[index]);
		put64(&stream, 1U);
		encode_resource(&stream, decode->list_image[index], 0, 0, decode->list_width[index], PICTURE_HEIGHT, 0U);
	}
	record_command(command, GPU_OP_CMD_DECODE_VIDEO, &stream);

	memset(&stream, 0, sizeof(stream));
	put64(&stream, 1U);
	put32(&stream, VIDEO_TYPE_END);
	put64(&stream, 0U);
	put32(&stream, 0U);
	record_command(command, GPU_OP_CMD_END_VIDEO_CODING, &stream);
}

/* Runs the records, with a status query open for the decode. */
static int
run_records(
	struct nvrtx_vk_command_buffer *command)
{
	uint32_t index;
	int error;
	int run;

	error = 0;
	g_pool.status[0] = 77;
	for (index = 0U; index < command->record_count; index++) {
		run = nvrtx_vk_video_run(&g_session, &command->records[index]);
		if (run != 0)
			error = run;
		if (command->records[index].opcode == GPU_OP_CMD_BEGIN_VIDEO_CODING) {
			g_session.video_open_pool = &g_pool;
			g_session.video_open_query = 0U;
		}
	}
	g_session.video_open_pool = NULL;

	return error;
}

static void
drop_records(
	struct nvrtx_vk_command_buffer *command)
{
	uint32_t index;

	for (index = 0U; index < command->record_count; index++)
		nvrtx_vk_video_drop(&command->records[index]);
}

/* Records, runs and drops one decode; returns the run's error and the query's status. */
static int
run_decode(
	const struct decode *decode,
	int *status)
{
	struct nvrtx_vk_command_buffer command;
	struct nvrtx_vk_record records[4];
	int error;

	record_decode(&command, records, decode);
	error = run_records(&command);
	*status = g_pool.status[0];
	drop_records(&command);

	return error;
}

/* A decode the decoder runs and finishes. */
static void
expect_ran(
	const char *name,
	unsigned number,
	const struct decode *decode)
{
	unsigned before;
	int status;
	int error;

	before = g_decodes;
	error = run_decode(decode, &status);
	check(name, number, error == 0 && status == VIDEO_STATUS_COMPLETE && g_decodes == before + 1U);
}

/* A decode that is skipped: the decoder is not called and the query is in error. */
static void
expect_skipped(
	const char *name,
	unsigned number,
	const struct decode *decode)
{
	unsigned before;
	int status;
	int error;

	before = g_decodes;
	error = run_decode(decode, &status);
	check(name, number, error == 0 && status == VIDEO_STATUS_ERROR && g_decodes == before);
}

/* Test 4: the vectors' pictures in order, then a segmented one and one after it. */

static void
test_pictures(void)
{
	static const uint32_t refs[10][3] = {
		{ 0U, 0U, 0U }, { 0U, 0U, 0U }, { 1U, 0U, 0U }, { 0U, 0U, 0U }, { 2U, 0U, 3U },
		{ 4U, 0U, 3U }, { 5U, 0U, 3U }, { 6U, 0U, 3U }, { 7U, 0U, 3U }, { 8U, 0U, 3U },
	};
	/* The picture table's flags: key, previous key, error resilient, previous motion, intra only. */
	static const uint32_t flags[10] = { 0x01U, 0x12U, 0x10U, 0x20U, 0x10U, 0x10U, 0x08U, 0x10U, 0x10U, 0x10U };
	static struct drv_gpu_vp9_entropy mirror;
	const struct vector *vector;
	struct decode decode;
	uint32_t number;

	rig_open(PICTURE_WIDTH, PICTURE_HEIGHT, 1);
	drv_gpu_vp9_entropy_reset(&mirror);
	for (number = 0U; number < 10U; number++) {
		vector = &vectors[number < 8U ? number : 1U];
		decode_init(&decode, vector, (int32_t)number);
		decode_list(&decode, (int32_t)refs[number][0], (int32_t)refs[number][1], (int32_t)refs[number][2]);
		if (number == 3U)
			decode.refresh = 4U;
		if (decode.key || (decode.flags & DRV_GPU_VP9_INTRA_ONLY) != 0U)
			decode.listed = 0U;
		else
			decode.flags |= STD_PREVIOUS_MOTION;
		if (number == 8U)
			decode.flags |= DRV_GPU_VP9_SEGMENTATION;

		/* The motion data alternate with every picture; the maps only after the segmented one. */
		test_picture(number, &decode, vector, &mirror, flags[number], number & 1U, number == 9U,
		    number == 0U || number == 3U || number == 6U);
	}

	rig_close();
}

/* Runs one picture and checks its tables and addresses against the mirror of the probabilities. */
static void
test_picture(
	unsigned number,
	const struct decode *decode,
	const struct vector *vector,
	struct drv_gpu_vp9_entropy *mirror,
	uint32_t flags,
	uint32_t motion_write,
	uint32_t map_write,
	int cleared)
{
	static struct drv_gpu_vp9_entropy_frame frame;
	static struct drv_gpu_vp9_counts counts;
	static uint8_t table[NVRTX_NVDEC_VP9_PROBABILITY_BYTES];
	static uint8_t raw[NVRTX_NVDEC_VP9_COUNT_BYTES];
	struct drv_gpu_vp9_picture picture;
	struct nvrtx_video_vp9 *vp9;
	const uint8_t *pic;
	uint32_t motion;
	uint32_t map;
	uint32_t intra;
	uint32_t index;
	uint32_t image;
	uint16_t half;
	int error;

	vp9 = rig_session()->vp9;
	motion = vp9->buffers.motion;
	map = vp9->buffers.map;
	intra = decode->key || (decode->flags & DRV_GPU_VP9_INTRA_ONLY) != 0U;

	/* The map read is marked before the picture, to see whether it is cleared. */
	memset(vp9->cpu + NVRTX_VIDEO_VP9_MAPS_AT + (map_write ^ 1U) * map, 0xaa, map);

	g_count_seed = vector->seed;
	expect_ran("a picture decodes", number, decode);

	/* The mirror decodes the same picture with the counts the decoder gave. */
	memset(&picture, 0, sizeof(picture));
	picture.flags = vector->flags;
	picture.context = vector->context;
	picture.reset_context = vector->reset;
	picture.filter = vector->filter;
	picture.quantizer = vector->quantizer;
	picture.sign_bias = vector->sign_bias;
	error = drv_gpu_vp9_entropy_begin(mirror, &picture, vector->header, (uint32_t)vector->bytes, &frame);
	check("the mirror reads the header", number, error == 0);
	if (number == 0U)
		check("the model's probabilities", number,
		    crc32_of(&vp9->entropy.probabilities, sizeof(vp9->entropy.probabilities)) == vector->frame_crc);
	check("the probabilities", number,
	    memcmp(&vp9->entropy.probabilities, &frame.probabilities, sizeof(frame.probabilities)) == 0);
	nvrtx_nvdec_vp9_probabilities(table, &vp9->picture, &frame.probabilities);
	check("the probability table", number,
	    memcmp(address_of(method_address(METHOD_PROBABILITIES)), table, sizeof(table)) == 0);
	if (drv_gpu_vp9_entropy_adapts(&picture)) {
		fill_counts(raw, vector->seed);
		nvrtx_nvdec_vp9_counts(raw, &counts);
		drv_gpu_vp9_entropy_end(mirror, &picture, &frame, &counts);
	} else {
		drv_gpu_vp9_entropy_end(mirror, &picture, &frame, NULL);
	}
	check("the contexts after it", number,
	    memcmp(vp9->state.entropy.contexts, mirror->contexts, sizeof(mirror->contexts)) == 0);

	/* The picture table: the extent, rows, flags and references. */
	pic = address_of(method_address(METHOD_PIC));
	check("the picture's flags", number, pic[104] == flags);
	check("the tiles' bytes", number, get32(pic, 48U) == 1000U);
	memcpy(&half, pic + 96U, 2U);
	check("the width", number, half == PICTURE_WIDTH);
	memcpy(&half, pic + 98U, 2U);
	check("the height", number, half == PICTURE_HEIGHT);
	memcpy(&half, pic + 100U, 2U);
	check("the rows", number, half == 384U);
	for (index = 0U; index < 3U; index++) {
		memcpy(&half, pic + 72U + index * 8U, 2U);
		check("a reference's width", number, half == (intra ? 0U : PICTURE_WIDTH));
		memcpy(&half, pic + 72U + index * 8U + 4U, 2U);
		check("a reference's rows", number, half == (intra ? 0U : 384U));
	}

	/* The four pictures: the references and the output, or the output four times. */
	for (index = 0U; index < 4U; index++) {
		image = decode->output;
		if (index < 3U && !intra)
			image = (uint32_t)decode->refs[index];
		check("a luma address", number, g_luma[index] == (IMAGE_VA + image * IMAGE_STEP) >> 8);
		check("a chroma address", number, g_chroma[index] == (IMAGE_VA + image * IMAGE_STEP + 384U * 320U) >> 8);
	}

	/* The two sides of the motion data and of the map. */
	check("the motion written", number, method_address(METHOD_MOTION_WRITE) == BINDING_VA + motion_write * motion);
	check("the motion read", number, method_address(METHOD_MOTION_READ) == BINDING_VA + (motion_write ^ 1U) * motion);
	check("the filter buffer", number, method_address(METHOD_FILTER) == BINDING_VA + ((2ULL * motion + 255U) & ~255ULL));
	check("the map written", number, method_address(METHOD_MAP_WRITE) == vp9->va + NVRTX_VIDEO_VP9_MAPS_AT + map_write * map);
	check("the map read", number,
	    method_address(METHOD_MAP_READ) == vp9->va + NVRTX_VIDEO_VP9_MAPS_AT + (map_write ^ 1U) * map);
	check("the map read cleared or kept", number,
	    vp9->cpu[NVRTX_VIDEO_VP9_MAPS_AT + (map_write ^ 1U) * map] == (cleared ? 0U : 0xaaU));
}

/* Test 5: the copies of the bitstream. */

static void
test_copies(void)
{
	struct decode key;
	struct decode inter;

	rig_open(4096U, 2304U, 1);
	decode_init(&key, &vectors[0], 0);
	test_copy(0U, &key, NVRTX_VIDEO_VP9_STREAM_BYTES);

	/* The application's buffer rewritten while the decoder runs changes nothing used. */
	g_rewrite = 1;
	test_copy(1U, &key, NVRTX_VIDEO_VP9_STREAM_BYTES);
	g_rewrite = 0;

	/* Larger frames take larger copies; the earlier ones stay until the session ends. */
	key.tile_bytes = 2U * 1024U * 1024U;
	test_copy(2U, &key, 4U * NVRTX_VIDEO_VP9_STREAM_BYTES);
	key.tile_bytes = 5U * 1024U * 1024U;
	test_copy(3U, &key, 8U * NVRTX_VIDEO_VP9_STREAM_BYTES);
	check("the earlier copies are kept", live_allocations(), live_allocations() == 5U);

	/* No memory for a larger one: the picture is skipped, the next small key decodes. */
	key.tile_bytes = 9U * 1024U * 1024U;
	g_alloc_fail = 1U;
	expect_skipped("no memory for a copy", 0U, &key);
	g_alloc_fail = 0U;
	key.tile_bytes = 1000U;
	test_copy(4U, &key, 8U * NVRTX_VIDEO_VP9_STREAM_BYTES);

	/* The key left slot 0 for an inter picture. */
	decode_init(&inter, &vectors[1], 1);
	decode_list(&inter, 0, 0, 0);
	expect_ran("an inter after the key", 0U, &inter);
	rig_close();
}

/* Decodes and checks the copy: aligned, the tiles first, zeros after them, the compressed header after those. */
static void
test_copy(
	unsigned number,
	const struct decode *decode,
	uint32_t allocation_bytes)
{
	const uint8_t *copy;
	uint64_t va;
	uint32_t at;
	uint32_t index;
	int good;

	g_count_seed = 1U;
	expect_ran("a picture to copy", number, decode);
	va = method_address(METHOD_BITSTREAM);
	copy = address_of(va);
	check("the copy's boundary", number, (va & 255U) == 0U);
	check("the copy's size", number, rig_session()->vp9->stream_bytes == allocation_bytes);

	good = 1;
	for (index = 0U; index < decode->tile_bytes; index++) {
		if (copy[index] != (uint8_t)(index * 7U + 3U))
			good = 0;
	}
	check("the tiles first", number, good);

	at = ((decode->tile_bytes + 255U) & ~255U) + 256U;
	for (index = decode->tile_bytes; index < at; index++) {
		if (copy[index] != 0U)
			good = 0;
	}
	check("zeros after the tiles", number, good);
	check("the compressed header", number, memcmp(copy + at, decode->header, decode->header_bytes) == 0);
}

/*
 * Test 6: what is skipped.  Before each, a key in slot 0 and an inter into
 * slot 1; each bad picture would fill slot 1, so that after it an inter
 * that predicts from slot 1 is skipped until a key.
 */

static void
test_skips(void)
{
	static uint8_t unreadable[64];
	struct decode key;
	struct decode inter;
	struct decode follow;
	struct decode bad;
	unsigned number;

	memset(unreadable, 0xff, sizeof(unreadable));
	for (number = 0U; number < 23U; number++) {
		rig_open(PICTURE_WIDTH, PICTURE_HEIGHT, number != 17U);
		decode_init(&key, &vectors[0], 0);
		decode_init(&inter, &vectors[1], 1);
		decode_list(&inter, 0, 0, 0);
		decode_init(&follow, &vectors[1], 2);
		decode_list(&follow, 1, 0, 0);
		if (number != 17U) {
			g_count_seed = 1U;
			expect_ran("the key before", number, &key);
			expect_ran("the inter before", number, &inter);
		}

		bad = inter;
		switch (number) {
		case 0U:
			bad.picture = 0;
			break;
		case 1U:
			bad.range_delta = (int32_t)BUFFER_BYTES;
			break;
		case 2U:
			bad.offset = 128U;
			break;
		case 3U:
			bad.offset_delta = (int32_t)bad.header_bytes;
			break;
		case 4U:
			decode_list(&bad, -1, 0, 0);
			break;
		case 5U:
			decode_list(&bad, 16, 0, 0);
			break;
		case 6U:
			decode_list(&bad, 9, 0, 0);
			break;
		case 7U:
			bad.listed = 0U;
			break;
		case 8U:
			bad.list_width[0] = 320U;
			break;
		case 9U:
			bad.width = 416U;
			break;
		case 10U:
			bad.output = SMALL_IMAGE;
			bad.setup_image = SMALL_IMAGE;
			break;
		case 11U:
			bad.width = 96U;
			break;
		case 12U:
			bad.setup = -1;
			break;
		case 13U:
			bad.setup_image = 2U;
			break;
		case 14U:
			bad.list_image[0] = 1U;		/* another slot of the output's image */
			break;
		case 15U:
			g_images[1].pitch = 65536U;
			break;
		case 16U:
			bad.x = 16;
			break;
		case 17U:
			bad = key;			/* the session's memory not bound */
			break;
		case 18U:
			bad.header = unreadable;
			bad.header_bytes = sizeof(unreadable);
			break;
		case 19U:
			bad.tile_bytes = 300000U;
			break;
		case 20U:
			bad.y = 16;
			break;
		case 21U:
			bad.layer = 1U;
			break;
		default:
			decode_list(&bad, 1, 0, 0);	/* the output's own slot */
			break;
		}

		expect_skipped("a picture that cannot be decoded", number, &bad);
		g_images[1].pitch = 384U;

		if (number != 17U) {
			/* A skipped picture without a setup slot spoils no slot. */
			if (number == 12U)
				expect_ran("the inter after it", number, &follow);
			else
				expect_skipped("the inter after it", number, &follow);
			g_count_seed = 1U;
			expect_ran("the next key", number, &key);
			expect_ran("an inter after that", number, &inter);
		}

		rig_close();
	}
}

/* Test 7: a decoder that fails. */

static void
test_failures(void)
{
	static const uint32_t words[3] = {
		NVRTX_NVDEC_STATUS_ERRORS_AT, NVRTX_NVDEC_STATUS_ERROR_AT, NVRTX_NVDEC_STATUS_HEADER_AT,
	};
	struct decode key;
	struct decode inter;
	struct decode follow;
	unsigned number;
	int status;
	int error;

	rig_open(PICTURE_WIDTH, PICTURE_HEIGHT, 1);
	decode_init(&key, &vectors[0], 0);
	decode_init(&inter, &vectors[1], 1);
	decode_list(&inter, 0, 0, 0);
	decode_init(&follow, &vectors[1], 2);
	decode_list(&follow, 1, 0, 0);
	g_count_seed = 1U;

	/* Each of the status words makes the result an error and waits for a key. */
	for (number = 0U; number < 3U; number++) {
		expect_ran("the key before an error", number, &key);
		g_status_at = words[number];
		error = run_decode(&inter, &status);
		check("a status word set", number, error == 0 && status == VIDEO_STATUS_ERROR);
		check("the probabilities lost", number, rig_session()->vp9->state.entropy.needs_reset != 0U);
		expect_skipped("the inter after an error", number, &follow);
	}

	/* A decoder that did not finish: the session's work is lost and its objects are held for the boot. */
	expect_ran("the key before a timeout", 0U, &key);
	g_decode_error = ETIMEDOUT;
	error = run_decode(&inter, &status);
	check("a timeout", (unsigned)error, error == EIO && status == VIDEO_STATUS_ERROR);
	check("the objects held", video_isolated_objects, video_isolated_objects != 0U);
	check("the probabilities lost", 0U, rig_session()->vp9->state.entropy.needs_reset != 0U);
	g_decode_error = 0;
}

/* Test 8: a command buffer run again, and a RESET. */

static void
test_again(void)
{
	struct nvrtx_vk_command_buffer command;
	struct nvrtx_vk_record records[4];
	struct drv_gpu_vp9_picture before;
	const struct video_record *video;
	struct decode key;
	struct decode inter;

	rig_open(PICTURE_WIDTH, PICTURE_HEIGHT, 1);
	decode_init(&key, &vectors[0], 0);
	decode_init(&inter, &vectors[1], 1);
	decode_list(&inter, 0, 0, 0);
	g_count_seed = 1U;
	expect_ran("the key", 0U, &key);

	record_decode(&command, records, &inter);
	video = records[1].regions;
	before = video->vp9_picture;
	check("the first run", 0U, run_records(&command) == 0 && g_pool.status[0] == VIDEO_STATUS_COMPLETE);
	check("the second run", 0U, run_records(&command) == 0 && g_pool.status[0] == VIDEO_STATUS_COMPLETE);
	check("the record's picture is its own", 0U, memcmp(&before, &video->vp9_picture, sizeof(before)) == 0);
	drop_records(&command);

	/* A RESET forgets the references and the probabilities: an inter waits for a key. */
	inter.reset_session = 1;
	expect_skipped("an inter after a RESET", 0U, &inter);
	inter.reset_session = 0;
	expect_ran("a key after it", 0U, &key);
	expect_ran("an inter after the key", 0U, &inter);
	rig_close();
}

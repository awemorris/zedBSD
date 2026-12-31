/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the VP9 video sessions of the i915 Vulkan executor: the
 * executor (vk-video.c, included so that its records and the checks-only
 * walk are reachable) is fed libvulkan's wire, and the object table, the
 * memory, the GPU run and the log are fakes.
 *
 * It checks what a session of the codec reports and holds, that a sequence
 * of pictures runs with the state carried from one to the next, that a
 * picture the decoder does not take writes nothing and loses that state,
 * that a failed run loses it too, and that the checks-only walk touches
 * nothing.  Run it with tests/i915-vp9-session-host-test.sh.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/drivers/gpu/i915/vk/vk-video.c"

/* The identities of the fake objects. */
#define SESSION_ID		0x100U
#define SECOND_SESSION_ID	0x101U
#define OTHER_SESSION_ID	0x102U
#define BITSTREAM_MEMORY_ID	0x201U
#define SESSION_MEMORY_ID	0x202U
#define SECOND_MEMORY_ID	0x203U
#define IMAGE_MEMORY_ID		0x300U
#define BUFFER_ID		0x400U
#define VIEW_ID			0x500U

/* The pictures: seven NV12 ones, and one RGBA picture. */
#define IMAGES			8U
#define IMAGE_RGBA		6U
#define IMAGE_LINEAR		7U

/* The coded size of every picture of the flows. */
#define SIDE			128U

/* The VP9 picture information's flags and frame types, as libvulkan packs them. */
#define STD_ERROR_RESILIENT	(1U << 0)
#define STD_INTRA_ONLY		(1U << 1)
#define STD_REFRESH_CONTEXT	(1U << 3)
#define STD_SHOW		(1U << 6)
#define STD_PREVIOUS_MOTION	(1U << 7)
#define FRAME_KEY		0U
#define FRAME_NOT_KEY		1U

/* The picture state's second dword (Intel Tiger Lake PRM Volume 2a, HCP_VP9_PIC_STATE). */
#define PIC_NOT_KEY		(1U << 0)
#define PIC_ADAPT		(1U << 1)
#define PIC_INTRA_ONLY		(1U << 2)
#define PIC_USE_MOTION		(1U << 10)
#define PIC_LAST_NOT_KEY	(1U << 13)
#define PIC_REFRESH_CONTEXT	(1U << 14)
#define PIC_LEVEL(level)	((uint32_t)(level) << 17)
#define PIC_MAP_READ		(1U << 31)

/* The command headers: (opcode << 16) | (dwords - 2). */
#define HEADER_PIPE_BUF		0x73820077U
#define HEADER_PIC		0x73b0000aU
#define HEADER_BSD		0x73a00001U

/* The VkResult values the checks name. */
#define RESULT_OUT_OF_HOST	(-1)
#define RESULT_OUT_OF_DEVICE	(-2)
#define RESULT_INIT_FAILED	(-3)
#define RESULT_DEVICE_LOST	(-4)

/* The wire bytes of one command, and a reply. */
struct wire {
	uint8_t bytes[4096];
	size_t length;
};

/* One slot of a begin or a decode: its index, its picture (-1 none) and coded size. */
struct slot_spec {
	int32_t index;
	int image;
	uint32_t side;
};

/* One decode: its range, pictures, references and VP9 picture information. */
struct decode_spec {
	uint64_t offset;
	uint64_t range;
	int destination;
	int32_t setup_index;
	struct slot_spec references[3];
	unsigned reference_count;
	int has_picture;
	uint32_t flags;
	uint32_t frame_type;
	uint32_t context;
	uint32_t refresh;
	int32_t names[3];
};

/* The operations of one command buffer. */
struct job {
	struct i915_gfx_op ops[16];
	unsigned count;
};

static unsigned g_checks;
static unsigned g_failures;

/* The fake object table. */
static struct {
	enum i915_vk_object_kind kind;
	uint64_t identity;
	void *object;
	int used;
} g_objects[64];

/* The fakes' record of what was asked of them, and what they answer. */
static uint32_t g_ran[1024];
static unsigned g_ran_count;
static unsigned g_runs;
static int g_run_error;
static int g_create_error;
static int g_attach_error;
static int g_callocs;
static int g_calloc_fail = -1;
static unsigned g_flushes;
static int32_t g_status;
static char g_log[256];
static int g_pool;

/* The executor, the node session and their device. */
static struct i915_device g_device;
static struct i915_render_device g_vk;
static struct i915_session g_gpu;
static struct i915_render_session g_session;

/* The pictures, the bitstream buffer and the memories. */
static struct i915_gfx_image g_images[IMAGES];
static struct i915_gfx_view g_views[IMAGES];
static struct i915_gfx_memory g_image_memory[IMAGES];
static struct i915_gem_object g_image_object[IMAGES];
static struct i915_gfx_buffer g_buffer;
static struct i915_gfx_memory g_bitstream_memory;
static struct i915_gem_object g_bitstream_object;
static uint8_t g_bitstream[8192];
static struct i915_gfx_memory g_session_memory[2];
static struct i915_gem_object g_session_object[2];
static uint64_t g_session_offsets[DRV_GPU_VP9_HCP_BINDINGS];

/*
 * The kernel's calls, the host's.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	/* Fails the allocation a test names, counting from 1. */
	g_callocs++;
	if (g_callocs == g_calloc_fail)
		return NULL;

	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	/* Keeps the last line. */
	va_start(arguments, format);
	vsnprintf(g_log, sizeof(g_log), format, arguments);
	va_end(arguments);
}

/* The locks: the test has one thread. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/*
 * The object table.
 */
int
drv_i915_object_insert(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle,
	void *object)
{
	unsigned index;

	(void)session;
	for (index = 0U; index < sizeof(g_objects) / sizeof(g_objects[0]); index++) {
		if (!g_objects[index].used) {
			g_objects[index].used = 1;
			g_objects[index].kind = kind;
			g_objects[index].identity = handle;
			g_objects[index].object = object;
			return 0;
		}
	}
	return ENOMEM;
}

void *
drv_i915_object_lookup(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	unsigned index;

	(void)session;
	for (index = 0U; index < sizeof(g_objects) / sizeof(g_objects[0]); index++) {
		if (g_objects[index].used && g_objects[index].kind == kind && g_objects[index].identity == handle)
			return g_objects[index].object;
	}
	return NULL;
}

void
drv_i915_object_remove(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle handle)
{
	unsigned index;

	(void)session;
	for (index = 0U; index < sizeof(g_objects) / sizeof(g_objects[0]); index++) {
		if (g_objects[index].used && g_objects[index].kind == kind && g_objects[index].identity == handle)
			g_objects[index].used = 0;
	}
}

void *
drv_i915_object_take(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	int (*match)(void *object, void *argument),
	void *argument)
{
	unsigned index;

	(void)session;
	(void)match;
	(void)argument;
	for (index = 0U; index < sizeof(g_objects) / sizeof(g_objects[0]); index++) {
		if (g_objects[index].used && g_objects[index].kind == kind) {
			g_objects[index].used = 0;
			return g_objects[index].object;
		}
	}
	return NULL;
}

/*
 * The GPU: its memory, its objects, its runs and its queries.
 */
void
drv_i915_gem_destroy(
	struct i915_gem_registry *registry,
	struct i915_gem_object *object)
{
	(void)registry;
	free(object->address);
	free(object);
}

int
drv_i915_gfx_object_create(
	struct i915_render_session *session,
	uint64_t bytes,
	struct i915_gem_object **result)
{
	struct i915_gem_object *object;

	(void)session;
	if (g_create_error != 0)
		return g_create_error;
	object = calloc(1U, sizeof(*object));
	if (object == NULL)
		return ENOMEM;
	object->bytes = bytes;
	object->address = calloc(1U, bytes);
	object->va = 0x700000000ULL;
	*result = object;
	return 0;
}

void
drv_i915_gfx_object_destroy(
	struct i915_render_session *session,
	struct i915_gem_object *object)
{
	(void)session;
	free(object->address);
	free(object);
}

int
drv_i915_gfx_batch_run(
	struct i915_render_session *session,
	struct i915_gfx_batch *batch,
	uint64_t batch_va,
	unsigned engine)
{
	(void)session;
	(void)batch_va;
	(void)engine;

	/* Keeps the commands of the run. */
	g_ran_count = batch->count;
	if (g_ran_count > sizeof(g_ran) / sizeof(g_ran[0]))
		g_ran_count = 0U;
	memcpy(g_ran, batch->cmds, g_ran_count * sizeof(g_ran[0]));
	g_runs++;
	return g_run_error;
}

uint8_t *
drv_i915_gfx_memory_cpu(
	struct i915_gfx_memory *memory,
	uint64_t offset,
	uint64_t bytes)
{
	if (memory == NULL || memory->object == NULL)
		return NULL;
	if (offset > memory->object->bytes || bytes > memory->object->bytes - offset)
		return NULL;
	return (uint8_t *)memory->object->address + offset;
}

uint64_t
drv_i915_gfx_memory_va(
	struct i915_gfx_memory *memory,
	uint64_t offset)
{
	if (memory == NULL || memory->object == NULL || memory->object->va == 0U)
		return 0U;
	return memory->object->va + offset;
}

void
drv_i915_gt_clflush(
	const volatile void *address,
	size_t bytes)
{
	(void)address;
	(void)bytes;
	g_flushes++;
}

int
drv_i915_worker_context_attach(
	struct i915_device *device,
	struct i915_context *context)
{
	(void)device;
	(void)context;
	return g_attach_error;
}

int
drv_i915_worker_video_state(
	struct i915_device *device)
{
	(void)device;
	return 0;
}

uint32_t
drv_i915_worker_video_mmio_base(
	struct i915_device *device)
{
	(void)device;
	return 0x1c0000U;
}

int
drv_i915_gfx_query_execute(
	struct i915_render_session *session,
	const struct i915_gfx_op *op)
{
	(void)session;
	(void)op;
	return 0;
}

int
drv_i915_gfx_query_status_pool(
	const struct i915_gfx_query_pool *pool,
	uint32_t query)
{
	(void)query;
	return pool == (const void *)&g_pool;
}

int
drv_i915_gfx_query_feedback_pool(
	const struct i915_gfx_query_pool *pool,
	uint32_t query)
{
	(void)pool;
	(void)query;
	return 0;
}

int
drv_i915_gfx_query_in_range(
	const struct i915_gfx_query_pool *pool,
	uint32_t first,
	uint32_t count)
{
	(void)pool;
	(void)first;
	(void)count;
	return 1;
}

void
drv_i915_gfx_query_status_end(
	struct i915_gfx_query_pool *pool,
	uint32_t query,
	int32_t status)
{
	(void)pool;
	(void)query;
	g_status = status;
}

void
drv_i915_gfx_query_feedback_end(
	struct i915_gfx_query_pool *pool,
	uint32_t query,
	uint64_t offset,
	uint64_t bytes_written,
	uint64_t has_overrides)
{
	(void)pool;
	(void)query;
	(void)offset;
	(void)bytes_written;
	(void)has_overrides;
}

/* Counts one check and reports the one that fails. */
static void
check(
	const char *label,
	uint64_t actual,
	uint64_t expected)
{
	g_checks++;
	if (actual != expected) {
		g_failures++;
		printf("FAIL %s: 0x%llx, expected 0x%llx\n", label, (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Appends a 32-bit word to a wire. */
static void
put32(
	struct wire *wire,
	uint32_t value)
{
	unsigned index;

	for (index = 0U; index < 4U; index++)
		wire->bytes[wire->length++] = (uint8_t)(value >> (8U * index));
}

/* Appends a 64-bit word to a wire. */
static void
put64(
	struct wire *wire,
	uint64_t value)
{
	put32(wire, (uint32_t)value);
	put32(wire, (uint32_t)(value >> 32));
}

/* Appends the name array of a standard header: its count, then the name in 256 bytes. */
static void
put_name(
	struct wire *wire,
	const char *name)
{
	put64(wire, VK_MAX_EXTENSION_NAME_SIZE);
	memset(wire->bytes + wire->length, 0, VK_MAX_EXTENSION_NAME_SIZE);
	memcpy(wire->bytes + wire->length, name, strlen(name));
	wire->length += VK_MAX_EXTENSION_NAME_SIZE;
}

/*
 * Appends a profile structure: its codec operation, its codec record (0 none)
 * holding std_profile, and the bit depth.
 */
static void
put_profile(
	struct wire *wire,
	uint32_t operation,
	uint32_t record,
	uint32_t std_profile,
	uint32_t depth)
{
	put32(wire, 1000023000U);
	if (record != 0U) {
		put64(wire, 1U);
		put32(wire, record);
		put64(wire, 0U);
		put32(wire, std_profile);
		/* H.264's record also names the picture layout: progressive. */
		if (record == 1000040003U)
			put32(wire, 0U);
	} else {
		put64(wire, 0U);
	}
	put32(wire, operation);
	put32(wire, 2U);
	put32(wire, depth);
	put32(wire, depth);
}

/* Runs one dispatched command and reports its reply's first word. */
static int
dispatch(
	uint32_t opcode,
	const struct wire *wire,
	struct wire *reply)
{
	struct i915_wire_reader reader;
	struct i915_wire_writer writer;
	int error;

	memset(&reader, 0, sizeof(reader));
	reader.base = wire->bytes;
	reader.size = wire->length;
	memset(&writer, 0, sizeof(writer));
	memset(reply, 0, sizeof(*reply));
	writer.base = reply->bytes;
	writer.size = sizeof(reply->bytes);
	error = drv_i915_video_dispatch(&g_session, opcode, &reader, &writer);
	reply->length = writer.offset;
	check("dispatch error", (uint64_t)error, 0U);
	check("wire read whole", reader.offset, wire->length);
	return 0;
}

/* Reads a 32-bit word of a reply. */
static uint32_t
get32(
	const struct wire *reply,
	size_t *offset)
{
	uint32_t value;
	unsigned index;

	value = 0U;
	for (index = 0U; index < 4U; index++)
		value |= (uint32_t)reply->bytes[*offset + index] << (8U * index);
	*offset += 4U;
	return value;
}

/* Reads a 64-bit word of a reply. */
static uint64_t
get64(
	const struct wire *reply,
	size_t *offset)
{
	uint64_t low;
	uint64_t high;

	low = get32(reply, offset);
	high = get32(reply, offset);
	return low | (high << 32);
}

/* Creates a video session and reports the VkResult of the reply. */
static int32_t
create_session(
	uint64_t identity,
	uint32_t operation,
	uint32_t record,
	uint32_t std_profile,
	const char *name,
	uint32_t side,
	uint32_t slots,
	uint32_t references)
{
	struct wire wire;
	struct wire reply;
	size_t offset;

	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, 1U);
	put32(&wire, 1000023005U);
	put64(&wire, 0U);
	put32(&wire, 1U);
	put32(&wire, 0U);
	put64(&wire, 1U);
	put_profile(&wire, operation, record, std_profile, 1U);
	put32(&wire, 1000156003U);
	put32(&wire, side);
	put32(&wire, side);
	put32(&wire, 1000156003U);
	put32(&wire, slots);
	put32(&wire, references);
	put64(&wire, 1U);
	put_name(&wire, name);
	put32(&wire, 1U << 22);
	put64(&wire, 0U);
	put64(&wire, 1U);
	put64(&wire, identity);
	dispatch(GPU_OP_CREATE_VIDEO_SESSION, &wire, &reply);

	offset = 0U;
	return (int32_t)get32(&reply, &offset);
}

/* Creates a VP9 session of the flows' size. */
static int32_t
create_vp9(
	uint64_t identity,
	uint32_t slots,
	uint32_t references,
	const char *name)
{
	return create_session(identity, 0x8U, 1000514003U, 0U, name, SIDE, slots, references);
}

/* Destroys a video session. */
static void
destroy_session(
	uint64_t identity)
{
	struct wire wire;
	struct wire reply;

	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, identity);
	put64(&wire, 0U);
	dispatch(GPU_OP_DESTROY_VIDEO_SESSION, &wire, &reply);
}

/*
 * Reads a session's memory requirements, makes its memory (the bindings one
 * after another) and binds it.  The sizes go to sizes when it is not NULL.
 */
static void
bind_session(
	uint64_t identity,
	struct i915_gfx_memory *memory,
	struct i915_gem_object *object,
	uint64_t memory_id,
	uint64_t *sizes)
{
	struct wire wire;
	struct wire reply;
	uint64_t size[DRV_GPU_VP9_HCP_BINDINGS];
	uint64_t total;
	size_t offset;
	uint32_t count;
	uint32_t index;

	/* The requirements: twelve bindings. */
	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, identity);
	put64(&wire, 1U);
	put32(&wire, 32U);
	put64(&wire, 1U);
	dispatch(GPU_OP_GET_VIDEO_SESSION_MEMORY_REQUIREMENTS, &wire, &reply);

	offset = 0U;
	check("requirements result", get32(&reply, &offset), 0U);
	(void)get64(&reply, &offset);
	count = get32(&reply, &offset);
	check("binding count", count, DRV_GPU_VP9_HCP_BINDINGS);
	(void)get64(&reply, &offset);
	total = 0U;
	for (index = 0U; index < count && index < DRV_GPU_VP9_HCP_BINDINGS; index++) {
		(void)get32(&reply, &offset);
		(void)get64(&reply, &offset);
		check("binding index", get32(&reply, &offset), index);
		size[index] = get64(&reply, &offset);
		check("binding alignment", get64(&reply, &offset), 4096U);
		check("binding memory types", get32(&reply, &offset), 1U);
		g_session_offsets[index] = total;
		total += size[index];
		if (sizes != NULL)
			sizes[index] = size[index];
	}

	/* The memory that holds them all. */
	memset(object, 0, sizeof(*object));
	object->bytes = total;
	object->address = calloc(1U, total);
	object->va = 0x200000000ULL + (memory_id << 32);
	memset(memory, 0, sizeof(*memory));
	memory->identity = memory_id;
	memory->size = total;
	memory->object = object;
	drv_i915_object_insert(&g_session, I915_VK_OBJ_MEMORY, memory_id, memory);

	/* The bind of every binding. */
	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, identity);
	put32(&wire, count);
	put64(&wire, count);
	for (index = 0U; index < count; index++) {
		put32(&wire, 1000023004U);
		put64(&wire, 0U);
		put32(&wire, index);
		put64(&wire, memory_id);
		put64(&wire, g_session_offsets[index]);
		put64(&wire, size[index]);
	}
	dispatch(GPU_OP_BIND_VIDEO_SESSION_MEMORY, &wire, &reply);
	offset = 0U;
	check("bind result", get32(&reply, &offset), 0U);
}

/* Appends a picture resource of a picture (its coded size side, or the picture's own). */
static void
put_resource(
	struct wire *wire,
	int image,
	uint32_t side)
{
	put32(wire, 1000023002U);
	put64(wire, 0U);
	put32(wire, 0U);
	put32(wire, 0U);
	put32(wire, side != 0U ? side : SIDE);
	put32(wire, side != 0U ? side : SIDE);
	put32(wire, 0U);
	put64(wire, VIEW_ID + (uint64_t)image);
}

/* Appends a reference slot. */
static void
put_slot(
	struct wire *wire,
	const struct slot_spec *slot)
{
	put32(wire, 1000023011U);
	put64(wire, 0U);
	put32(wire, (uint32_t)slot->index);
	if (slot->image >= 0) {
		put64(wire, 1U);
		put_resource(wire, slot->image, slot->side);
	} else {
		put64(wire, 0U);
	}
}

/* Records one command from its wire and appends it to a job. */
static void
record(
	struct job *job,
	enum i915_gfx_op_kind kind,
	uint32_t opcode,
	const struct wire *wire)
{
	struct i915_wire_reader reader;
	struct i915_video_command *command;
	int error;

	memset(&reader, 0, sizeof(reader));
	reader.base = wire->bytes;
	reader.size = wire->length;
	error = drv_i915_video_record(&g_session, opcode, &reader, &command);
	check("record", (uint64_t)error, 0U);
	check("record read whole", reader.offset, wire->length);
	if (error != 0)
		return;
	job->ops[job->count].kind = kind;
	job->ops[job->count].u.video = command;
	job->count++;
}

/* Records a begin of a session with its slots. */
static void
record_begin(
	struct job *job,
	uint64_t identity,
	const struct slot_spec *slots,
	unsigned count)
{
	struct wire wire;
	unsigned index;

	wire.length = 0U;
	put64(&wire, 1U);
	put32(&wire, 1000023008U);
	put64(&wire, 0U);
	put32(&wire, 0U);
	put64(&wire, identity);
	put64(&wire, 0U);
	put32(&wire, count);
	put64(&wire, count);
	for (index = 0U; index < count; index++)
		put_slot(&wire, &slots[index]);
	record(job, I915_GFX_OP_VIDEO_BEGIN, GPU_OP_CMD_BEGIN_VIDEO_CODING, &wire);
}

/* Records a control or an end. */
static void
record_flags(
	struct job *job,
	int control,
	uint32_t flags)
{
	struct wire wire;

	wire.length = 0U;
	put64(&wire, 1U);
	put32(&wire, control ? 1000023010U : 1000023009U);
	put64(&wire, 0U);
	put32(&wire, flags);
	if (control)
		record(job, I915_GFX_OP_VIDEO_CONTROL, GPU_OP_CMD_CONTROL_VIDEO_CODING, &wire);
	else
		record(job, I915_GFX_OP_VIDEO_END, GPU_OP_CMD_END_VIDEO_CODING, &wire);
}

/* Appends the VP9 picture record of a decode, in the order libvulkan writes it. */
static void
put_picture(
	struct wire *wire,
	const struct decode_spec *decode)
{
	unsigned index;

	put32(wire, 1000514002U);
	put64(wire, 0U);
	put64(wire, 1U);
	put32(wire, decode->flags);
	put32(wire, 0U);
	put32(wire, decode->frame_type);
	put32(wire, decode->context);
	put32(wire, 0U);
	put32(wire, decode->refresh);
	put32(wire, 0U);
	put32(wire, 0U);
	put32(wire, 60U);
	put32(wire, 0U);
	put32(wire, 0U);
	put32(wire, 0U);
	put32(wire, 0U);
	put32(wire, 0U);

	/* The colour configuration: 8-bit 4:2:0. */
	put64(wire, 1U);
	put32(wire, 0U);
	put32(wire, 8U);
	put32(wire, 1U);
	put32(wire, 1U);
	put32(wire, 0U);

	/* The loop filter: level 10, no deltas. */
	put64(wire, 1U);
	put32(wire, 0U);
	put32(wire, 10U);
	put32(wire, 0U);
	put32(wire, 0U);
	for (index = 0U; index < 4U; index++)
		put32(wire, 0U);
	put32(wire, 0U);
	for (index = 0U; index < 2U; index++)
		put32(wire, 0U);

	/* No segmentation record. */
	put64(wire, 0U);

	/* The reference names' slots and the three offsets. */
	for (index = 0U; index < 3U; index++)
		put32(wire, (uint32_t)decode->names[index]);
	put32(wire, 0U);
	put32(wire, 20U);
	put32(wire, 40U);
}

/* Records a decode. */
static void
record_decode(
	struct job *job,
	const struct decode_spec *decode)
{
	struct wire wire;
	struct slot_spec setup;
	unsigned index;

	wire.length = 0U;
	put64(&wire, 1U);
	put32(&wire, 1000024000U);
	if (decode->has_picture) {
		put64(&wire, 1U);
		put_picture(&wire, decode);
	} else {
		put64(&wire, 0U);
	}
	put32(&wire, 0U);
	put64(&wire, BUFFER_ID);
	put64(&wire, decode->offset);
	put64(&wire, decode->range);
	put_resource(&wire, decode->destination, 0U);
	setup.index = decode->setup_index;
	setup.image = decode->destination;
	setup.side = 0U;
	put64(&wire, 1U);
	put_slot(&wire, &setup);
	put32(&wire, decode->reference_count);
	put64(&wire, decode->reference_count);
	for (index = 0U; index < decode->reference_count; index++)
		put_slot(&wire, &decode->references[index]);
	record(job, I915_GFX_OP_VIDEO_DECODE, GPU_OP_CMD_DECODE_VIDEO, &wire);
}

/* Appends a result status query's begin or end. */
static void
record_query(
	struct job *job,
	enum i915_gfx_op_kind kind)
{
	memset(&job->ops[job->count], 0, sizeof(job->ops[job->count]));
	job->ops[job->count].kind = kind;
	job->ops[job->count].u.query.pool = (struct i915_gfx_query_pool *)(void *)&g_pool;
	job->ops[job->count].u.query.first = 0U;
	job->count++;
}

/* Frees a job's records and empties it. */
static void
job_free(
	struct job *job)
{
	unsigned index;

	for (index = 0U; index < job->count; index++) {
		if (job->ops[index].kind != I915_GFX_OP_QUERY_BEGIN && job->ops[index].kind != I915_GFX_OP_QUERY_END)
			drv_i915_video_command_free(job->ops[index].u.video);
	}
	job->count = 0U;
}

/* Submits a job of one command buffer, frees it and reports the VkResult. */
static int32_t
submit(
	struct job *job)
{
	const struct i915_gfx_op *lists[1];
	uint32_t counts[1];
	uint32_t result;

	lists[0] = job->ops;
	counts[0] = job->count;
	g_status = 0;
	g_log[0] = '\0';
	result = drv_i915_video_submit(&g_session, lists, counts, 1U);
	job_free(job);
	return (int32_t)result;
}

/* Builds one coding scope: its begin, an optional reset, a decode within a status query and its end. */
static void
scope(
	struct job *job,
	uint64_t identity,
	const struct slot_spec *slots,
	unsigned count,
	int reset,
	const struct decode_spec *decode)
{
	job->count = 0U;
	record_begin(job, identity, slots, count);
	if (reset)
		record_flags(job, 1, 1U);
	record_query(job, I915_GFX_OP_QUERY_BEGIN);
	record_decode(job, decode);
	record_query(job, I915_GFX_OP_QUERY_END);
	record_flags(job, 0, 0U);
}

/* A decode of a range at offset 64 of 1000 bytes, the compressed header at 20 and the tiles at 40. */
static struct decode_spec
decode_of(
	uint32_t flags,
	uint32_t frame_type,
	uint32_t refresh,
	int image,
	int32_t setup)
{
	struct decode_spec decode;

	memset(&decode, 0, sizeof(decode));
	decode.offset = 64U;
	decode.range = 1000U;
	decode.destination = image;
	decode.setup_index = setup;
	decode.has_picture = 1;
	decode.flags = flags;
	decode.frame_type = frame_type;
	decode.refresh = refresh;
	return decode;
}

/* A key frame into a slot. */
static struct decode_spec
key_of(
	int image,
	int32_t setup)
{
	return decode_of(STD_SHOW | STD_REFRESH_CONTEXT, FRAME_KEY, 0xffU, image, setup);
}

/* An inter frame predicting from one slot under all three names. */
static struct decode_spec
inter_of(
	int image,
	int32_t setup,
	int32_t slot,
	int slot_image)
{
	struct decode_spec decode;
	unsigned index;

	decode = decode_of(STD_SHOW | STD_REFRESH_CONTEXT | STD_PREVIOUS_MOTION, FRAME_NOT_KEY, 1U, image, setup);
	for (index = 0U; index < 3U; index++)
		decode.names[index] = slot;
	decode.references[0].index = slot;
	decode.references[0].image = slot_image;
	decode.reference_count = 1U;
	return decode;
}

/* Runs a key frame into slot 0 after a reset, from a clean state. */
static void
run_key(
	uint64_t identity)
{
	struct job job;
	struct slot_spec slots[1] = { { -1, 0, 0U } };
	struct decode_spec decode;
	unsigned runs;

	decode = key_of(0, 0);
	scope(&job, identity, slots, 1U, 1, &decode);
	runs = g_runs;
	check("key submit", (uint64_t)submit(&job), 0U);
	check("key runs", g_runs, runs + 1U);
	check("key status", (uint64_t)g_status, 1U);
}

/* Finds a command of a header in the last run, or reports its absence. */
static const uint32_t *
command_of(
	uint32_t header)
{
	static const uint32_t nothing[128];
	unsigned index;

	for (index = 0U; index < g_ran_count; index++) {
		if (g_ran[index] == header)
			return &g_ran[index];
	}
	check("command in the run", 0U, header);
	return nothing;
}

/* Reports the address at a dword of a command. */
static uint64_t
address_at(
	const uint32_t *command,
	unsigned dword)
{
	return (uint64_t)command[dword] | ((uint64_t)command[dword + 1U] << 32);
}

/* The address of a binding of the first session. */
static uint64_t
binding_address(
	unsigned binding)
{
	return g_session_object[0].va + g_session_offsets[binding];
}

/* The address of a picture. */
static uint64_t
picture_address(
	int image)
{
	return g_image_object[image].va;
}

/*
 * Checks the last run's state: the picture state's second dword, the frame
 * context's address and the motion vector buffers written and read (0 none).
 */
static void
check_state(
	const char *label,
	uint32_t dword2,
	uint32_t context,
	int write_binding,
	int read_binding)
{
	const uint32_t *picture;
	const uint32_t *buffers;
	char what[96];

	picture = command_of(HEADER_PIC);
	buffers = command_of(HEADER_PIPE_BUF);
	snprintf(what, sizeof(what), "%s picture state dword 2", label);
	check(what, picture[2], dword2);
	snprintf(what, sizeof(what), "%s context address", label);
	check(what, address_at(buffers, 83U), binding_address(DRV_GPU_VP9_HCP_CONTEXTS) + (uint64_t)context * 4096U);
	snprintf(what, sizeof(what), "%s motion written", label);
	check(what, address_at(buffers, 31U), write_binding != 0 ? binding_address((unsigned)write_binding) : 0U);
	snprintf(what, sizeof(what), "%s motion read", label);
	check(what, address_at(buffers, 66U), read_binding != 0 ? binding_address((unsigned)read_binding) : 0U);
}

/* Checks the output and the three references of the last run. */
static void
check_pictures(
	const char *label,
	int output,
	int last,
	int golden,
	int altref)
{
	const uint32_t *buffers;
	char what[96];

	buffers = command_of(HEADER_PIPE_BUF);
	snprintf(what, sizeof(what), "%s output", label);
	check(what, address_at(buffers, 1U), picture_address(output));
	snprintf(what, sizeof(what), "%s last", label);
	check(what, address_at(buffers, 37U), picture_address(last));
	snprintf(what, sizeof(what), "%s golden", label);
	check(what, address_at(buffers, 39U), picture_address(golden));
	snprintf(what, sizeof(what), "%s altref", label);
	check(what, address_at(buffers, 41U), picture_address(altref));
}

/* The VP9 state of a session. */
static struct drv_gpu_vp9_hcp *
state_of(
	uint64_t identity)
{
	struct i915_video_session *video;

	video = drv_i915_object_lookup(&g_session, I915_VK_OBJ_VIDEO_SESSION, identity);
	if (video == NULL || video->vp9 == NULL) {
		printf("FAIL no VP9 session %llu\n", (unsigned long long)identity);
		exit(1);
	}
	return &video->vp9->state;
}

/* Makes the executor, the pictures and the bitstream buffer. */
static void
setup(void)
{
	unsigned index;

	g_vk.video = 1;
	g_vk.i915 = &g_device;
	g_gpu.device = &g_device;
	g_session.vk = &g_vk;
	g_session.gpu = &g_gpu;

	/* Y-tiled NV12 pictures of 128x128; one is RGBA and one linear. */
	for (index = 0U; index < IMAGES; index++) {
		g_image_object[index].bytes = SIDE * 192U;
		g_image_object[index].va = 0x400000000ULL + index * 0x100000ULL;
		g_image_memory[index].size = SIDE * 192U;
		g_image_memory[index].object = &g_image_object[index];
		g_images[index].format = index == IMAGE_RGBA ? VK_FORMAT_R8G8B8A8_UNORM : 1000156003U;
		g_images[index].width = SIDE;
		g_images[index].height = SIDE;
		g_images[index].pitch = SIDE;
		g_images[index].planar = index == IMAGE_RGBA ? 0U : 1U;
		g_images[index].linear = index == IMAGE_LINEAR ? 1U : 0U;
		g_images[index].chroma_rows = SIDE;
		g_images[index].memory = &g_image_memory[index];
		g_views[index].image = &g_images[index];
		drv_i915_object_insert(&g_session, I915_VK_OBJ_IMAGE_VIEW, VIEW_ID + index, &g_views[index]);
	}

	/* The bitstream buffer: 8 KiB at its memory's start. */
	g_bitstream_object.bytes = sizeof(g_bitstream);
	g_bitstream_object.address = g_bitstream;
	g_bitstream_object.va = 0x300000000ULL;
	g_bitstream_memory.size = sizeof(g_bitstream);
	g_bitstream_memory.object = &g_bitstream_object;
	g_buffer.size = sizeof(g_bitstream);
	g_buffer.memory = &g_bitstream_memory;
	drv_i915_object_insert(&g_session, I915_VK_OBJ_BUFFER, BUFFER_ID, &g_buffer);
}

/* The capabilities of the VP9 profile and the refusals of other profiles. */
static void
test_reading(void)
{
	static const uint64_t sizes_expected[DRV_GPU_VP9_HCP_BINDINGS] = {
		8192U, 8192U, 8192U, 4096U, 4096U, 4096U, 4096U, 4096U, 16384U, 4096U, 4096U, 4096U
	};
	struct wire wire;
	struct wire reply;
	uint64_t sizes[DRV_GPU_VP9_HCP_BINDINGS];
	size_t offset;
	unsigned index;
	unsigned cases;
	static const struct {
		const char *label;
		uint32_t record;
		uint32_t std_profile;
		uint32_t depth;
		int32_t result;
	} refused[] = {
		{ "profile 1", 1000514003U, 1U, 1U, -1000023004 },
		{ "10 bit", 1000514003U, 0U, 4U, -1000023003 },
		{ "no VP9 profile record", 0U, 0U, 1U, -1000023004 }
	};

	/* The profile, then the shape of the capabilities: general, decode and VP9. */
	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, 1U);
	put_profile(&wire, 0x8U, 1000514003U, 0U, 1U);
	put64(&wire, 1U);
	put32(&wire, 1000023001U);
	put64(&wire, 1U);
	put32(&wire, 1000024001U);
	put64(&wire, 1U);
	put32(&wire, 1000514001U);
	put64(&wire, 0U);
	dispatch(GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES, &wire, &reply);

	offset = 0U;
	check("capabilities result", get32(&reply, &offset), 0U);
	(void)get64(&reply, &offset);
	check("general type", get32(&reply, &offset), 1000023001U);
	(void)get64(&reply, &offset);
	check("decode type", get32(&reply, &offset), 1000024001U);
	(void)get64(&reply, &offset);
	check("VP9 type", get32(&reply, &offset), 1000514001U);
	(void)get64(&reply, &offset);
	check("max level", get32(&reply, &offset), 9U);
	check("decode flags", get32(&reply, &offset), 1U);
	check("capability flags", get32(&reply, &offset), 2U);
	check("offset alignment", get64(&reply, &offset), 32U);
	check("size alignment", get64(&reply, &offset), 1U);
	check("granularity width", get32(&reply, &offset), 64U);
	check("granularity height", get32(&reply, &offset), 64U);
	check("min width", get32(&reply, &offset), 8U);
	check("min height", get32(&reply, &offset), 8U);
	check("max width", get32(&reply, &offset), 4096U);
	check("max height", get32(&reply, &offset), 4096U);
	check("max slots", get32(&reply, &offset), 16U);
	check("max references", get32(&reply, &offset), 3U);
	check("name count", get64(&reply, &offset), VK_MAX_EXTENSION_NAME_SIZE);
	check("name", (uint64_t)strcmp((const char *)reply.bytes + offset, "VK_STD_vulkan_video_codec_vp9_decode"), 0U);
	offset += VK_MAX_EXTENSION_NAME_SIZE;
	check("version", get32(&reply, &offset), 1U << 22);
	check("reply read whole", offset, reply.length);

	/* The profiles refused reply their reason only. */
	for (cases = 0U; cases < sizeof(refused) / sizeof(refused[0]); cases++) {
		wire.length = 0U;
		put64(&wire, 1U);
		put64(&wire, 1U);
		put_profile(&wire, 0x8U, refused[cases].record, refused[cases].std_profile, refused[cases].depth);
		put64(&wire, 1U);
		put32(&wire, 1000023001U);
		put64(&wire, 0U);
		dispatch(GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES, &wire, &reply);
		offset = 0U;
		check(refused[cases].label, get32(&reply, &offset), (uint32_t)refused[cases].result);
		check("refusal alone", reply.length, 4U);
	}

	/* A session's limits and name. */
	check("17 slots", (uint64_t)create_vp9(SESSION_ID, 17U, 3U, "VK_STD_vulkan_video_codec_vp9_decode"), (uint64_t)RESULT_INIT_FAILED);
	check("4 references", (uint64_t)create_vp9(SESSION_ID, 8U, 4U, "VK_STD_vulkan_video_codec_vp9_decode"), (uint64_t)RESULT_INIT_FAILED);
	check("another header", (uint64_t)create_vp9(SESSION_ID, 8U, 3U, "VK_STD_vulkan_video_codec_h264_decode"), (uint64_t)(int32_t)-1000023005);
	check("16 slots", (uint64_t)create_vp9(SESSION_ID, 16U, 3U, "VK_STD_vulkan_video_codec_vp9_decode"), 0U);
	destroy_session(SESSION_ID);

	/*
	 * The session of the flows: 2x2 superblocks, each binding's 64-byte
	 * units (36, 36, 34 a side; 5, 5, 5; 1, 1; 9 and 1 a superblock) in
	 * whole pages, the contexts 16 KiB.
	 */
	check("session", (uint64_t)create_vp9(SESSION_ID, 8U, 3U, "VK_STD_vulkan_video_codec_vp9_decode"), 0U);
	bind_session(SESSION_ID, &g_session_memory[0], &g_session_object[0], SESSION_MEMORY_ID, sizes);
	for (index = 0U; index < DRV_GPU_VP9_HCP_BINDINGS; index++)
		check("binding size", sizes[index], sizes_expected[index]);

	/* VP9 has no parameter sets: a parameters object is refused. */
	wire.length = 0U;
	put64(&wire, 1U);
	put64(&wire, 1U);
	put32(&wire, 1000023006U);
	put64(&wire, 0U);
	put32(&wire, 0U);
	put64(&wire, 0U);
	put64(&wire, SESSION_ID);
	put64(&wire, 0U);
	put64(&wire, 1U);
	put64(&wire, 0x900U);
	dispatch(GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS, &wire, &reply);
	offset = 0U;
	check("parameters refused", get32(&reply, &offset), (uint32_t)RESULT_INIT_FAILED);
}

/* A sequence of pictures, each from what the one before left. */
static void
test_flow(void)
{
	struct job job;
	struct slot_spec slots[3];
	struct decode_spec decode;
	const uint32_t *bsd;
	struct drv_gpu_vp9_hcp *state;
	unsigned index;

	/* A key frame into slot 0, after the reset. */
	run_key(SESSION_ID);
	check_state("key", PIC_ADAPT | PIC_REFRESH_CONTEXT | PIC_LEVEL(10U) | PIC_MAP_READ, 0U, 0, 0);
	bsd = command_of(HEADER_BSD);
	check("compressed data length", bsd[1], 980U);
	check("compressed data start", bsd[2], 84U);

	/* An inter frame from slot 0, the header naming context 2; the frame before was intra. */
	slots[0] = (struct slot_spec){ 0, 0, 0U };
	slots[1] = (struct slot_spec){ -1, 1, 0U };
	decode = inter_of(1, 1, 0, 0);
	decode.context = 2U;
	scope(&job, SESSION_ID, slots, 2U, 0, &decode);
	check("inter submit", (uint64_t)submit(&job), 0U);
	check("inter status", (uint64_t)g_status, 1U);
	check_state("inter", PIC_NOT_KEY | PIC_ADAPT | PIC_REFRESH_CONTEXT | PIC_LEVEL(10U), 2U, 9, 10);
	check_pictures("inter", 1, 0, 0, 0);

	/* A second inter frame: the last one's motion vectors are used, the buffers swapped. */
	slots[1] = (struct slot_spec){ 1, 1, 0U };
	slots[2] = (struct slot_spec){ -1, 2, 0U };
	decode = inter_of(2, 2, 0, 0);
	decode.context = 1U;
	decode.names[1] = 1;
	decode.references[1] = (struct slot_spec){ 1, 1, 0U };
	decode.reference_count = 2U;
	scope(&job, SESSION_ID, slots, 3U, 0, &decode);
	check("second inter submit", (uint64_t)submit(&job), 0U);
	check_state("second inter", PIC_NOT_KEY | PIC_ADAPT | PIC_USE_MOTION | PIC_LAST_NOT_KEY | PIC_REFRESH_CONTEXT | PIC_LEVEL(10U), 1U, 10, 9);
	check_pictures("second inter", 2, 0, 1, 0);

	/* An intra-only frame uses the first context and no references. */
	slots[0] = (struct slot_spec){ -1, 3, 0U };
	decode = decode_of(STD_SHOW | STD_REFRESH_CONTEXT | STD_INTRA_ONLY, FRAME_NOT_KEY, 2U, 3, 3);
	decode.context = 1U;
	scope(&job, SESSION_ID, slots, 1U, 0, &decode);
	check("intra only submit", (uint64_t)submit(&job), 0U);
	check_state("intra only", PIC_NOT_KEY | PIC_ADAPT | PIC_INTRA_ONLY | PIC_REFRESH_CONTEXT | PIC_LEVEL(10U) | PIC_MAP_READ, 0U, 0, 0);

	/* An inter frame after it: no vectors from an intra frame. */
	slots[0] = (struct slot_spec){ 3, 3, 0U };
	slots[1] = (struct slot_spec){ -1, 4, 0U };
	decode = inter_of(4, 4, 3, 3);
	decode.context = 3U;
	scope(&job, SESSION_ID, slots, 2U, 0, &decode);
	check("after intra submit", (uint64_t)submit(&job), 0U);
	check_state("after intra", PIC_NOT_KEY | PIC_ADAPT | PIC_LAST_NOT_KEY | PIC_REFRESH_CONTEXT | PIC_LEVEL(10U), 3U, 9, 10);
	check_pictures("after intra", 4, 3, 3, 3);

	/* Every slot written holds its picture. */
	state = state_of(SESSION_ID);
	check("state kept", state->needs_reset, 0U);
	for (index = 0U; index < 5U; index++) {
		check("slot valid", state->slots[index].valid, 1U);
		check("slot width", state->slots[index].width, SIDE);
	}

	/* A reset alone forgets everything. */
	job.count = 0U;
	record_begin(&job, SESSION_ID, slots, 0U);
	record_flags(&job, 1, 1U);
	record_flags(&job, 0, 0U);
	check("reset submit", (uint64_t)submit(&job), 0U);
	check("reset needs reset", state->needs_reset, 1U);
	for (index = 0U; index < 5U; index++)
		check("reset slot", state->slots[index].valid, 0U);
}

/*
 * A picture the decoder does not take: after a key, the decode (into slot 5)
 * runs nothing, ends its query in error and loses the state; an inter frame
 * from slot 5 is skipped too, and a key frame recovers.
 */
static void
skipped(
	const char *label,
	const struct slot_spec *slots,
	unsigned count,
	const struct decode_spec *decode,
	const char *reason,
	int image_of_five)
{
	struct job job;
	struct slot_spec next_slots[2];
	struct slot_spec key_slots[1];
	struct decode_spec next;
	struct drv_gpu_vp9_hcp *state;
	uint8_t *before;
	unsigned runs;
	char what[96];

	run_key(SESSION_ID);
	state = state_of(SESSION_ID);
	before = malloc(g_session_object[0].bytes);
	memcpy(before, g_session_object[0].address, g_session_object[0].bytes);

	scope(&job, SESSION_ID, slots, count, 0, decode);
	runs = g_runs;
	snprintf(what, sizeof(what), "%s submit", label);
	check(what, (uint64_t)submit(&job), 0U);
	snprintf(what, sizeof(what), "%s not run", label);
	check(what, g_runs, runs);
	snprintf(what, sizeof(what), "%s status", label);
	check(what, (uint64_t)(int64_t)g_status, (uint64_t)(int64_t)-1);
	snprintf(what, sizeof(what), "%s reason", label);
	check(what, strstr(g_log, reason) != NULL, 1U);
	if (strstr(g_log, reason) == NULL)
		printf("     logged: %s\n", g_log);
	snprintf(what, sizeof(what), "%s memory untouched", label);
	check(what, (uint64_t)memcmp(before, g_session_object[0].address, g_session_object[0].bytes), 0U);
	snprintf(what, sizeof(what), "%s needs reset", label);
	check(what, state->needs_reset, 1U);
	snprintf(what, sizeof(what), "%s setup slot lost", label);
	check(what, state->slots[5].valid, 0U);
	snprintf(what, sizeof(what), "%s first slot kept", label);
	check(what, state->slots[0].valid, 1U);

	/* The next inter frame predicting from the lost slot is skipped. */
	if (image_of_five >= 0) {
		next_slots[0] = (struct slot_spec){ 5, image_of_five, 0U };
		next_slots[1] = (struct slot_spec){ -1, 1, 0U };
		next = inter_of(1, 1, 5, image_of_five);
		scope(&job, SESSION_ID, next_slots, 2U, 0, &next);
		snprintf(what, sizeof(what), "%s next submit", label);
		check(what, (uint64_t)submit(&job), 0U);
		snprintf(what, sizeof(what), "%s next not run", label);
		check(what, g_runs, runs);
		snprintf(what, sizeof(what), "%s next status", label);
		check(what, (uint64_t)(int64_t)g_status, (uint64_t)(int64_t)-1);
	}

	/* A key frame decodes again. */
	key_slots[0] = (struct slot_spec){ -1, 0, 0U };
	next = key_of(0, 0);
	scope(&job, SESSION_ID, key_slots, 1U, 0, &next);
	snprintf(what, sizeof(what), "%s recovery", label);
	check(what, (uint64_t)submit(&job), 0U);
	snprintf(what, sizeof(what), "%s recovery run", label);
	check(what, g_runs, runs + 1U);
	free(before);
}

/* The pictures the decoder does not take. */
static void
test_skips(void)
{
	struct job job;
	struct slot_spec slots[2];
	struct slot_spec other[2];
	struct decode_spec inter;
	struct decode_spec decode;
	uint64_t va;
	uint64_t bytes;
	unsigned runs;

	/* The inter frame from slot 0 into slot 5 that each case changes. */
	slots[0] = (struct slot_spec){ 0, 0, 0U };
	slots[1] = (struct slot_spec){ -1, 5, 0U };
	inter = inter_of(5, 5, 0, 0);

	decode = inter;
	decode.has_picture = 0;
	skipped("no picture", slots, 2U, &decode, "no VP9 picture information", -1);

	decode = inter;
	decode.offset = 8192U;
	skipped("offset past the buffer", slots, 2U, &decode, "past the buffer", 5);

	decode = inter;
	decode.offset = 8U;
	skipped("offset unaligned", slots, 2U, &decode, "multiple of 32", 5);

	decode = inter;
	decode.reference_count = 0U;
	skipped("reference not named", slots, 2U, &decode, "not among", 5);

	decode = inter;
	decode.references[0].image = 4;
	skipped("another picture than the begin's", slots, 2U, &decode, "another picture", 5);

	decode = inter;
	decode.references[0].side = 64U;
	skipped("another size", slots, 2U, &decode, "differs from its slot", 5);

	other[0] = slots[0];
	other[1] = (struct slot_spec){ -1, IMAGE_RGBA, 0U };
	decode = inter;
	decode.destination = IMAGE_RGBA;
	skipped("output not NV12", other, 2U, &decode, "not NV12", IMAGE_RGBA);

	other[1] = (struct slot_spec){ -1, IMAGE_LINEAR, 0U };
	decode = inter;
	decode.destination = IMAGE_LINEAR;
	skipped("output linear", other, 2U, &decode, "Y tiles", IMAGE_LINEAR);

	other[1] = (struct slot_spec){ -1, 0, 0U };
	decode = inter;
	decode.destination = 0;
	skipped("output is a reference", other, 2U, &decode, "is the output picture", 0);

	/* The session memory lost its address in the GPU's space. */
	va = g_session_object[0].va;
	run_key(SESSION_ID);
	g_session_object[0].va = 0U;
	scope(&job, SESSION_ID, slots, 2U, 0, &inter);
	runs = g_runs;
	check("unbound address submit", (uint64_t)submit(&job), 0U);
	check("unbound address not run", g_runs, runs);
	check("unbound address status", (uint64_t)(int64_t)g_status, (uint64_t)(int64_t)-1);
	check("unbound address lost", state_of(SESSION_ID)->needs_reset, 1U);
	g_session_object[0].va = va;

	/* The segment map's storage is not all there. */
	bytes = g_session_object[0].bytes;
	run_key(SESSION_ID);
	g_session_object[0].bytes = g_session_offsets[DRV_GPU_VP9_HCP_SEGMENT_MAP] + 64U;
	scope(&job, SESSION_ID, slots, 2U, 0, &inter);
	runs = g_runs;
	check("map storage submit", (uint64_t)submit(&job), 0U);
	check("map storage not run", g_runs, runs);
	check("map storage reason", strstr(g_log, "without storage") != NULL, 1U);
	g_session_object[0].bytes = bytes;

	/* A session binding's memory that is gone refuses the whole submission. */
	run_key(SESSION_ID);
	drv_i915_object_remove(&g_session, I915_VK_OBJ_MEMORY, SESSION_MEMORY_ID);
	scope(&job, SESSION_ID, slots, 2U, 0, &inter);
	runs = g_runs;
	check("memory gone submit", (uint64_t)submit(&job), (uint64_t)RESULT_DEVICE_LOST);
	check("memory gone not run", g_runs, runs);
	drv_i915_object_insert(&g_session, I915_VK_OBJ_MEMORY, SESSION_MEMORY_ID, &g_session_memory[0]);

	/* The longest range is taken; one byte more is not. */
	g_bitstream_object.bytes = 1ULL << 30;
	g_bitstream_memory.size = 1ULL << 30;
	g_buffer.size = 1ULL << 30;
	run_key(SESSION_ID);
	decode = inter;
	decode.offset = 0U;
	decode.range = 0x1ffff000ULL;
	scope(&job, SESSION_ID, slots, 2U, 0, &decode);
	runs = g_runs;
	check("longest range submit", (uint64_t)submit(&job), 0U);
	check("longest range run", g_runs, runs + 1U);
	run_key(SESSION_ID);
	decode.range = 0x1ffff001ULL;
	scope(&job, SESSION_ID, slots, 2U, 0, &decode);
	runs = g_runs;
	check("too long range submit", (uint64_t)submit(&job), 0U);
	check("too long range not run", g_runs, runs);
	check("too long range reason", strstr(g_log, "too long") != NULL, 1U);
	g_bitstream_object.bytes = sizeof(g_bitstream);
	g_bitstream_memory.size = sizeof(g_bitstream);
	g_buffer.size = sizeof(g_bitstream);
}

/* A run or a batch that fails loses the state and reports its error. */
static void
test_failures(void)
{
	static const struct {
		int error;
		int32_t result;
	} runs_failed[] = {
		{ ETIMEDOUT, RESULT_DEVICE_LOST },
		{ ENOMEM, RESULT_OUT_OF_HOST },
		{ ENOSPC, RESULT_OUT_OF_DEVICE }
	}, batches_failed[] = {
		{ ENOSPC, RESULT_OUT_OF_DEVICE },
		{ ENOMEM, RESULT_OUT_OF_HOST },
		{ EIO, RESULT_OUT_OF_HOST }
	};
	struct job job;
	struct slot_spec slots[2];
	struct decode_spec decode;
	struct drv_gpu_vp9_hcp *state;
	unsigned index;

	state = state_of(SESSION_ID);
	slots[0] = (struct slot_spec){ 0, 0, 0U };
	slots[1] = (struct slot_spec){ -1, 5, 0U };
	for (index = 0U; index < sizeof(runs_failed) / sizeof(runs_failed[0]); index++) {
		run_key(SESSION_ID);
		g_run_error = runs_failed[index].error;
		decode = inter_of(5, 5, 0, 0);
		scope(&job, SESSION_ID, slots, 2U, 0, &decode);
		check("failed run result", (uint64_t)submit(&job), (uint64_t)runs_failed[index].result);
		g_run_error = 0;
		check("failed run needs reset", state->needs_reset, 1U);
		check("failed run slot", state->slots[5].valid, 0U);
		check("failed run quarantine", g_gpu.quarantined, runs_failed[index].error == ETIMEDOUT ? 1U : 0U);
		g_gpu.quarantined = 0U;
	}

	/* A second session, whose first decode cannot make its batch. */
	check("second session", (uint64_t)create_vp9(SECOND_SESSION_ID, 8U, 3U, "VK_STD_vulkan_video_codec_vp9_decode"), 0U);
	bind_session(SECOND_SESSION_ID, &g_session_memory[1], &g_session_object[1], SECOND_MEMORY_ID, NULL);
	state = state_of(SECOND_SESSION_ID);
	for (index = 0U; index < sizeof(batches_failed) / sizeof(batches_failed[0]); index++) {
		slots[0] = (struct slot_spec){ -1, 0, 0U };
		decode = key_of(0, 0);
		scope(&job, SECOND_SESSION_ID, slots, 1U, 1, &decode);
		g_create_error = batches_failed[index].error;
		check("failed batch result", (uint64_t)submit(&job), (uint64_t)batches_failed[index].result);
		g_create_error = 0;
		check("failed batch needs reset", state->needs_reset, 1U);
		check("failed batch slot", state->slots[0].valid, 0U);
	}
	destroy_session(SECOND_SESSION_ID);
}

/* The checks-only walk touches neither the state nor the memory. */
static void
test_simulation(void)
{
	struct job job;
	struct slot_spec slots[1] = { { -1, 0, 0U } };
	struct decode_spec decode;
	const struct i915_gfx_op *lists[1];
	uint32_t counts[1];
	struct drv_gpu_vp9_hcp state_before;
	uint8_t *before;
	unsigned runs;
	unsigned flushes;

	run_key(SESSION_ID);
	state_before = *state_of(SESSION_ID);
	before = malloc(g_session_object[0].bytes);
	memcpy(before, g_session_object[0].address, g_session_object[0].bytes);
	decode = key_of(0, 0);
	scope(&job, SESSION_ID, slots, 1U, 1, &decode);
	lists[0] = job.ops;
	counts[0] = job.count;
	runs = g_runs;
	flushes = g_flushes;
	check("checks only", (uint64_t)i915_video_simulate(&g_session, lists, counts, 1U, 0), 0U);
	check("checks only run", g_runs, runs);
	check("checks only flush", g_flushes, flushes);
	check("checks only state", (uint64_t)memcmp(&state_before, state_of(SESSION_ID), sizeof(state_before)), 0U);
	check("checks only memory", (uint64_t)memcmp(before, g_session_object[0].address, g_session_object[0].bytes), 0U);
	job_free(&job);
	free(before);
}

/* The sessions of the other codecs, and the scratch freed on every way out. */
static void
test_sessions(void)
{
	const char *h265 = "VK_STD_vulkan_video_codec_h265_decode";
	const char *h264 = "VK_STD_vulkan_video_codec_h264_decode";
	const char *vp9 = "VK_STD_vulkan_video_codec_vp9_decode";
	int fail;

	check("H.265 session", (uint64_t)create_session(OTHER_SESSION_ID, 0x2U, 1000187003U, 1U, h265, SIDE, 8U, 4U), 0U);
	destroy_session(OTHER_SESSION_ID);
	for (fail = 2; fail <= 3; fail++) {
		g_callocs = 0;
		g_calloc_fail = fail;
		check("H.265 no memory", (uint64_t)create_session(OTHER_SESSION_ID, 0x2U, 1000187003U, 1U, h265, SIDE, 8U, 4U), (uint64_t)RESULT_OUT_OF_HOST);
		g_calloc_fail = -1;
	}
	g_callocs = 0;
	g_calloc_fail = 2;
	check("VP9 no memory", (uint64_t)create_vp9(OTHER_SESSION_ID, 8U, 3U, vp9), (uint64_t)RESULT_OUT_OF_HOST);
	g_calloc_fail = -1;
	g_attach_error = ENOSPC;
	check("VP9 no context", (uint64_t)create_vp9(OTHER_SESSION_ID, 8U, 3U, vp9), (uint64_t)RESULT_OUT_OF_DEVICE);
	check("H.265 no context", (uint64_t)create_session(OTHER_SESSION_ID, 0x2U, 1000187003U, 1U, h265, SIDE, 8U, 4U), (uint64_t)RESULT_OUT_OF_DEVICE);
	g_attach_error = 0;

	/* The H.264 session, then what is left open is released with the render session. */
	check("H.264 session", (uint64_t)create_session(OTHER_SESSION_ID, 0x1U, 1000040003U, 66U, h264, SIDE, 8U, 4U), 0U);
	destroy_session(OTHER_SESSION_ID);
	check("H.265 left", (uint64_t)create_session(OTHER_SESSION_ID, 0x2U, 1000187003U, 1U, h265, SIDE, 8U, 4U), 0U);
	drv_i915_video_objects_release(&g_session);
	check("released", drv_i915_object_lookup(&g_session, I915_VK_OBJ_VIDEO_SESSION, SESSION_ID) == NULL, 1U);
	check("released other", drv_i915_object_lookup(&g_session, I915_VK_OBJ_VIDEO_SESSION, OTHER_SESSION_ID) == NULL, 1U);
}

/* Runs every part and reports. */
int
main(void)
{
	setup();
	test_reading();
	test_flow();
	test_skips();
	test_failures();
	test_simulation();
	test_sessions();
	free(g_session_object[0].address);
	free(g_session_object[1].address);

	printf("%u checks, %u failed\n", g_checks, g_failures);
	if (g_failures != 0U) {
		printf("i915-vp9-session: FAIL\n");
		return 1;
	}
	printf("i915-vp9-session: PASS\n");
	return 0;
}

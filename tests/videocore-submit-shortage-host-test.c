/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the line the VideoCore driver logs when it refuses a queue
 * submission for memory.
 *
 * The test includes the real vk/vulkan-queue.c over fake objects, a fake
 * wire stream and a heap that can be made to refuse, and submits one or many
 * command buffers.
 *
 * It checks:
 *   - every refusal answers VK_ERROR_OUT_OF_HOST_MEMORY, and the line names
 *     the step: the preparation, the record, the unfinished work, and the two
 *     limits of one submission;
 *   - a submission that is accepted, or is refused as malformed, logs nothing;
 *   - refusals within a second of a line are counted and not logged, and the
 *     next line tells how many they were.
 *
 * Build and run:
 *   sh tests/videocore-submit-shortage-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t shortage_kernel_sigset_t
#include "../src/drivers/gpu/videocore/vk/vulkan-queue.c"
#undef sigset_t

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The identities of the fake objects. */
#define QUEUE_ID	1U
#define COMMAND_ID	2U

/* The most values one wire stream holds. */
#define STREAM_MAX	1024U

/* The wire stream's values, and the next one to read. */
static uint64_t stream[STREAM_MAX];
static unsigned stream_count;
static unsigned stream_next;

/* The device, its queue and one command buffer. */
static struct bcm2711_vulkan_object device_object;
static struct bcm2711_vulkan_object queue_object;
static struct bcm2711_vulkan_object command_object;
static struct bcm2711_vulkan_root queue_root;
static struct bcm2711_vulkan_command_buffer command_buffer;

/* The engine, the render device and the session. */
static struct bcm2711_v3d engine;
static struct bcm2711_render_device controller;
static struct bcm2711_render_session render;
static struct bcm2711_vulkan_session vulkan;

/* What the fakes refuse, and the bytes a prepared command has. */
static int refuse_job;
static int refuse_heap;
static int refuse_work;
static uint32_t prepared_bytes;

/* The clock in milliseconds, the last line logged and how many were. */
static uint64_t now_ms;
static char line[512];
static unsigned lines;

/* The answer of the last submission, the jobs alive and the submissions accepted. */
static uint32_t answer;
static int jobs;
static unsigned accepted;

static unsigned check_count;

static void put(uint64_t value);
static void put_batch(unsigned commands, uint32_t type);
static int submit(unsigned first, unsigned second, uint32_t type);
static void expect_line(const char *reason);

/* The clock: one tick is one millisecond. */
uint64_t
clock_ticks(void)
{
	return now_ms;
}

/* Milliseconds are ticks here. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Keeps the last line and counts it. */
void
kern_logf(
	const char *format,
	...)
{
	va_list args;

	va_start(args, format);
	(void)vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	lines++;
}

/* The heap, which refuses when it is told to. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	if (refuse_heap)
		return NULL;
	return calloc(count, size);
}

/* Gives a block back. */
void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* The locks do nothing in one thread. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/* The locks do nothing in one thread. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

/* Reads the stream's next value. */
uint64_t
drv_i915_wire_read_u64(
	struct i915_wire_reader *reader)
{
	if (stream_next == stream_count) {
		reader->error = 1;
		return 0;
	}
	return stream[stream_next++];
}

/* Reads the stream's next value. */
uint32_t
drv_i915_wire_read_u32(
	struct i915_wire_reader *reader)
{
	return (uint32_t)drv_i915_wire_read_u64(reader);
}

/* Keeps the answer. */
void
drv_i915_wire_reply_u32(
	struct i915_wire_writer *writer,
	uint32_t value)
{
	(void)writer;
	answer = value;
}

/* Takes cleared scratch, which a submission gives back all at once. */
void *
i915_vkc_array(
	struct i915_wire_reader *reader,
	struct i915_wire_arena *arena,
	uint64_t count,
	size_t element)
{
	void *result;

	(void)reader;
	CHECK(arena->used + count * element + 8U <= arena->size);
	result = arena->base + arena->used;
	arena->used += ((size_t)count * element + 7U) & ~(size_t)7U;
	memset(result, 0, (size_t)count * element);
	return result;
}

/* Finds one of the fake objects. */
struct bcm2711_vulkan_object *
bcm2711_vulkan_object_find(
	struct bcm2711_vulkan_session *session,
	enum i915_vk_object_kind kind,
	uint64_t identity)
{
	(void)session;
	if (kind == I915_VK_OBJ_QUEUE && identity == QUEUE_ID)
		return &queue_object;
	if (kind == I915_VK_OBJ_COMMAND_BUFFER && identity == COMMAND_ID)
		return &command_object;
	return NULL;
}

/* Counts a reference. */
int
bcm2711_vulkan_object_retain(
	struct bcm2711_vulkan_object *object)
{
	object->references++;
	return 0;
}

/* Drops a reference. */
int
bcm2711_vulkan_object_release(
	struct bcm2711_vulkan_object *object)
{
	/* A submission without a fence gives back none. */
	if (object == NULL)
		return 0;
	object->references--;
	return 0;
}

/* Prepares a job of prepared_bytes. */
int
bcm2711_vulkan_native_job_create(
	struct bcm2711_vulkan_object *command,
	struct bcm2711_vulkan_native_job **job)
{
	struct bcm2711_vulkan_native_job *created;

	(void)command;
	*job = NULL;
	if (refuse_job)
		return ENOMEM;
	created = calloc(1, sizeof(*created));
	CHECK(created != NULL);
	created->prepared = calloc(1, sizeof(*created->prepared));
	CHECK(created->prepared != NULL);
	created->prepared->bytes = prepared_bytes;
	jobs++;
	*job = created;
	return 0;
}

/* Frees a job. */
int
bcm2711_vulkan_native_job_dispose(
	struct bcm2711_render_device *device,
	void *payload,
	bool retired)
{
	struct bcm2711_vulkan_native_job *job;

	(void)device;
	(void)retired;
	job = payload;
	free(job->prepared);
	free(job);
	jobs--;
	return 0;
}

/* No submission runs here. */
int
bcm2711_vulkan_native_job_step(
	struct bcm2711_render_device *device,
	struct bcm2711_render_session *session,
	void *payload,
	bool *done,
	bool *retired)
{
	(void)device;
	(void)session;
	(void)payload;
	(void)done;
	(void)retired;
	CHECK(0);
	return 0;
}

/* The limits of the unfinished work. */
int
bcm2711_render_execution_admit(
	struct bcm2711_render_session *session,
	uint64_t bytes)
{
	(void)session;
	(void)bytes;
	return refuse_work ? ENOMEM : 0;
}

/* Accepts a submission and gives everything it owns back at once. */
void
bcm2711_render_execution_submit(
	struct bcm2711_render_session *session,
	struct bcm2711_render_execution *execution)
{
	struct queue_execution *queued;

	(void)session;
	queued = (struct queue_execution *)execution;
	accepted++;
	CHECK(release_owner(&vulkan, &queued->owner) == 0);
	free(queued);
}

/* No refusal here is one of the engine. */
void
bcm2711_render_refusal_line(
	const char *site,
	const char *reason)
{
	(void)site;
	(void)reason;
	CHECK(0);
}

/* Adds a value to the stream. */
static void
put(
	uint64_t value)
{
	CHECK(stream_count < STREAM_MAX);
	stream[stream_count++] = value;
}

/* Adds a batch of command buffers, with no waits and no signals, to the stream. */
static void
put_batch(
	unsigned commands,
	uint32_t type)
{
	unsigned index;

	/* The type, no extension, no waits and no stages. */
	put(type);
	put(0);
	put(0);
	put(0);
	put(0);

	/* The commands, and no signals. */
	put(commands);
	put(commands);
	for (index = 0; index < commands; index++)
		put(COMMAND_ID);
	put(0);
	put(0);
}

/* Submits two batches of command buffers and returns the dispatcher's error. */
static int
submit(
	unsigned first,
	unsigned second,
	uint32_t type)
{
	struct i915_wire_reader reader;
	struct i915_wire_writer reply;
	int handled;
	int error;

	/* The queue, the two batches and no fence. */
	stream_count = 0;
	stream_next = 0;
	put(QUEUE_ID);
	put(2);
	put(2);
	put_batch(first, type);
	put_batch(second, type);
	put(0);

	/* Runs the real dispatcher; nothing may stay owned after it. */
	memset(&reader, 0, sizeof(reader));
	memset(&reply, 0, sizeof(reply));
	vulkan.arena.used = 0;
	answer = 0x55555555U;
	error = bcm2711_vulkan_queue_dispatch(&vulkan, GPU_OP_QUEUE_SUBMIT, 1, &reader, &reply, &handled);
	CHECK(handled == 1);
	CHECK(jobs == 0);
	CHECK(queue_object.references == 0);
	return error;
}

/* Expects the last submission to be answered as a shortage, with one new line that says reason. */
static void
expect_line(
	const char *reason)
{
	CHECK(answer == (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
	CHECK(lines == 1);
	if (strstr(line, reason) == NULL)
		fprintf(stderr, "wanted \"%s\" in: %s", reason, line);
	CHECK(strstr(line, reason) != NULL);
	lines = 0;
	now_ms += 1000U;
}

/* Runs every case. */
int
main(void)
{
	size_t arena;

	/* A ready engine with one session, one queue and one command buffer. */
	arena = 256U * 1024U;
	engine.hardware.ready = true;
	engine.hardware.initialized = true;
	engine.power.ready = true;
	controller.space.native = &engine;
	render.device = &controller;
	vulkan.render = &render;
	vulkan.arena.base = calloc(1, arena);
	vulkan.arena.size = arena;
	CHECK(vulkan.arena.base != NULL);
	device_object.kind = I915_VK_OBJ_DEVICE;
	queue_root.parent = &device_object;
	queue_object.kind = I915_VK_OBJ_QUEUE;
	queue_object.payload = &queue_root;
	command_buffer.owner.device = &device_object;
	command_object.kind = I915_VK_OBJ_COMMAND_BUFFER;
	command_object.payload = &command_buffer;
	prepared_bytes = 2048;
	now_ms = 5000;

	/* An accepted submission says nothing. */
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	CHECK(answer == (uint32_t)VK_SUCCESS && accepted == 1 && lines == 0);

	/* A malformed one is an error of its own and says nothing here. */
	CHECK(submit(1, 0, 0) == EINVAL);
	CHECK(lines == 0);

	/* The kernel has no memory for the preparation. */
	refuse_job = 1;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("no kernel memory to prepare it (it has 0 KiB; unfinished 0 submissions, 0 KiB; 0 more");
	refuse_job = 0;

	/* The kernel has no memory for the record. */
	refuse_heap = 1;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("no kernel memory to queue it (it has 2 KiB;");
	refuse_heap = 0;

	/* The session has too much unfinished work, which the line gives. */
	refuse_work = 1;
	render.submitted = 30;
	render.executed = 6;
	render.execution_bytes = 7U * 1024U;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("too much unfinished work (it has 2 KiB; unfinished 24 submissions, 7 KiB;");
	refuse_work = 0;

	/* One submission at its limit of commands, and one past each of its limits. */
	CHECK(submit(QUEUE_ACTIONS, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	CHECK(answer == (uint32_t)VK_SUCCESS && lines == 0);
	prepared_bytes = QUEUE_PREPARED_BYTES;
	CHECK(submit(1, 1, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("its prepared commands are too large");
	prepared_bytes = 2048;

	CHECK(submit(QUEUE_ACTIONS, 1, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("it has too many commands and semaphores");

	/* Refusals within a second are counted, and the next line tells how many. */
	refuse_job = 1;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	CHECK(lines == 1);
	now_ms += 999U;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	CHECK(answer == (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY && lines == 1);
	lines = 0;
	now_ms += 1U;
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("2 more refusals since the last such line)");
	CHECK(submit(1, 0, VK_STRUCTURE_TYPE_SUBMIT_INFO) == 0);
	expect_line("0 more refusals since the last such line)");

	free(vulkan.arena.base);
	printf("videocore-submit-shortage-host-test: PASS (%u checks)\n", check_count);
	return 0;
}

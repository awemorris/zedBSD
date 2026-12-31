/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of a run of WebGPU and its threads (libbrowser/webgpu/run.c) and
 * of its buffers (run-buffer.c), driven as a page drives them: through the
 * client, waking and taking the replies.  The zeros of the GPU's own memory,
 * which nothing maps, are checked on a device without threads by copying a
 * buffer out.
 */

#include "browser-webgpu-run-test.h"

#include "webgpu/run-internal.h"

#include "gpu/session.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "webgpu/buffer.h"
#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/session.h"

#include "base/os.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MIB		((uint64_t)1024U * 1024U)

/* The rounds of the closes, and the commands queued before one. */
#define ROUNDS		100U
#define QUEUED		10000U

/* The writes of 1 MiB of the backlog's check. */
#define BACKLOG_WRITES	1024U

/* The seconds a reply is waited for. */
#define PATIENCE	60

/* The wakes of the run being checked. */
static pthread_mutex_t woken_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t woken_cond = PTHREAD_COND_INITIALIZER;
static unsigned woken;

/* What the losses of the run being checked told. */
static unsigned losses;

/* The buffer last filled with zeros (the script links with --wrap). */
static VkBuffer filled_buffer;

/* The call the wrapper stands in front of, under the linker's names. */
void __real_vkCmdFillBuffer(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t data);
void __wrap_vkCmdFillBuffer(VkCommandBuffer command, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t data);

static void page_wake(void *context);
static struct webgpu_run *page_open(const char *origin);
static int page_next(struct webgpu_run *run, struct webgpu_event *event);
static int page_wait(struct webgpu_run *run, enum webgpu_reply_kind kind, uint64_t token, enum webgpu_error *error);
static void page_adapter(struct webgpu_run *run);
static struct webgpu_device *page_device(struct webgpu_run *run, uint64_t token);
static void page_release(struct webgpu_run *run, struct webgpu_object *object);
static void page_buffer(struct webgpu_run *run, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t token, uint64_t size, uint32_t usage);
static void page_write(struct webgpu_run *run, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t offset, uint64_t size, uint32_t seed);
static void page_write_copy(struct webgpu_run *run, struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t offset, const uint8_t *source, uint64_t size);
static uint64_t page_done(struct webgpu_run *run, struct webgpu_device *device);
static void page_scope(struct webgpu_run *run, struct webgpu_device *device, int pop);
static uint64_t page_map_ask(struct webgpu_run *run, struct webgpu_client_buffer *buffer);
static const uint8_t *page_map(struct webgpu_run *run, struct webgpu_client_buffer *buffer);
static void page_unmap(struct webgpu_run *run, struct webgpu_client_buffer *buffer);
static void page_end(struct webgpu_run *run);
static void ignore_abort(void *context, uint64_t promise);
static void ignore_detach(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
static void pattern(uint8_t *bytes, uint64_t size, uint32_t seed);
static unsigned long seconds_now(void);
static void test_flow(void);
static void test_fill(void);
static void test_close_rounds(void);
static void close_busy(void);
static void close_answering(void);
static void test_loss(VkResult result, const char *origin, int blamed);
static void test_refusal(void);
static void test_backlog(void);

/* The callbacks of the unmaps. */
static const struct webgpu_client_unmapping unmapping = {
	ignore_abort,
	ignore_detach,
	NULL
};

/* Runs the checks of the runs and their threads. */
void
run_thread_checks(void)
{
	unsigned long started;
	unsigned long joined;

	test_flow();
	test_fill();
	test_close_rounds();
	test_loss(VK_ERROR_DEVICE_LOST, "https://lost.example", 1);
	test_loss(VK_TIMEOUT, "https://hung.example", 1);
	test_refusal();
	test_backlog();

	/* Every thread the runs started was joined. */
	webgpu_run_collect(1);
	browser_threads_posix_counts(&started, &joined);
	run_check(started == joined, "every thread of a run is joined");
}

/* vkCmdFillBuffer, noting the buffer. */
void
__wrap_vkCmdFillBuffer(
	VkCommandBuffer command,
	VkBuffer buffer,
	VkDeviceSize offset,
	VkDeviceSize size,
	uint32_t data)
{
	__atomic_store_n(&filled_buffer, buffer, __ATOMIC_SEQ_CST);
	__real_vkCmdFillBuffer(command, buffer, offset, size, data);
}

/* The processors the parse threads of the modules are made for. */
int
wb_os_processor_usable(
	unsigned *count)
{
	*count = 2;
	return 0;
}

/* Counts a wake and lets the page's thread go on. */
static void
page_wake(
	void *context)
{
	(void)context;
	pthread_mutex_lock(&woken_lock);
	woken++;
	pthread_cond_broadcast(&woken_cond);
	pthread_mutex_unlock(&woken_lock);
}

/* Opens a run for a site, forced so that any GPU serves. */
static struct webgpu_run *
page_open(
	const char *origin)
{
	struct webgpu_run_options options;
	struct webgpu_run *run;
	int error;

	memset(&options, 0, sizeof(options));
	options.origin = origin;
	options.force = 1;
	run = NULL;
	error = webgpu_run_open(&options, page_wake, NULL, &run);
	run_check(error == 0, "a run opens");
	if (error != 0)
		return NULL;

	return run;
}

/* Takes the next event, waiting for wakes; 0 when none comes. */
static int
page_next(
	struct webgpu_run *run,
	struct webgpu_event *event)
{
	struct timespec until;
	unsigned seen;
	int given;
	int late;

	for (;;) {
		/* The count is read first, so that no wake is missed. */
		pthread_mutex_lock(&woken_lock);
		seen = woken;
		pthread_mutex_unlock(&woken_lock);
		webgpu_run_replies(run);
		given = webgpu_client_take(webgpu_run_client(run), event);
		if (given != 0)
			return 1;

		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += PATIENCE;
		late = 0;
		pthread_mutex_lock(&woken_lock);
		while (woken == seen && late == 0)
			late = pthread_cond_timedwait(&woken_cond, &woken_lock, &until);
		pthread_mutex_unlock(&woken_lock);
		if (late != 0)
			return 0;
	}
}

/* Waits for the event of a kind and a token, counting the losses; *error is its error. */
static int
page_wait(
	struct webgpu_run *run,
	enum webgpu_reply_kind kind,
	uint64_t token,
	enum webgpu_error *error)
{
	struct webgpu_event event;
	int given;

	for (;;) {
		given = page_next(run, &event);
		if (given == 0) {
			run_check(0, "a reply comes");
			return 0;
		}

		if (event.kind == WEBGPU_REPLY_LOST)
			losses++;
		free(event.text);
		free(event.data);
		if (event.kind == kind && event.token == token) {
			*error = event.error;
			return 1;
		}
	}
}

/* requestAdapter, and its answer. */
static void
page_adapter(
	struct webgpu_run *run)
{
	struct webgpu_command_adapter command;
	struct webgpu_client *client;
	enum webgpu_error error;
	int given;

	client = webgpu_run_client(run);
	memset(&command, 0, sizeof(command));
	command.promise = webgpu_client_promise(client, WEBGPU_REPLY_ADAPTER);
	webgpu_client_put(client, WEBGPU_OP_ADAPTER, &command, sizeof(command), NULL, 0);
	webgpu_client_flush(client);
	error = WEBGPU_ERROR_INTERNAL;
	given = page_wait(run, WEBGPU_REPLY_ADAPTER, command.promise, &error);
	run_check(given && error == WEBGPU_ERROR_NONE, "the adapter answers");
}

/* requestDevice of a token, and its answer. */
static struct webgpu_device *
page_device(
	struct webgpu_run *run,
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_client *client;
	struct webgpu_object *object;
	enum webgpu_error error;
	uint64_t promise;
	int answered;
	int given;

	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		abort();
	client = webgpu_run_client(run);
	memset(&descriptor, 0, sizeof(descriptor));
	promise = 0;
	answered = webgpu_client_request_device(client, (struct webgpu_device *)object, token, &descriptor, &promise);
	webgpu_client_flush(client);
	error = WEBGPU_ERROR_INTERNAL;
	given = page_wait(run, WEBGPU_REPLY_DEVICE, promise, &error);
	run_check(answered == 0 && given && error == WEBGPU_ERROR_NONE, "a device opens");
	return (struct webgpu_device *)object;
}

/* Lets the page's hold of a handle go. */
static void
page_release(
	struct webgpu_run *run,
	struct webgpu_object *object)
{
	webgpu_client_release_object(webgpu_run_client(run), object);
}

/* createBuffer. */
static void
page_buffer(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer,
	struct webgpu_device *device,
	uint64_t token,
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;
	int error;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		abort();
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	error = webgpu_client_buffer_create(webgpu_run_client(run), buffer, (struct webgpu_buffer *)object, device, token, &descriptor);
	run_check(error == 0, "a buffer is asked for");
}

/* writeBuffer of a pattern. */
static void
page_write(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer,
	struct webgpu_device *device,
	uint64_t offset,
	uint64_t size,
	uint32_t seed)
{
	uint8_t *bytes;

	bytes = malloc((size_t)size);
	if (bytes == NULL)
		abort();
	pattern(bytes, size, seed);
	page_write_copy(run, buffer, device, offset, bytes, size);
	free(bytes);
}

/* writeBuffer of a copy of some bytes, which the command takes over. */
static void
page_write_copy(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer,
	struct webgpu_device *device,
	uint64_t offset,
	const uint8_t *source,
	uint64_t size)
{
	struct webgpu_command_write_buffer command;
	uint8_t *bytes;

	bytes = malloc((size_t)size);
	if (bytes == NULL)
		abort();
	memcpy(bytes, source, (size_t)size);
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.buffer = buffer->handle;
	command.offset = offset;
	command.data.bytes = bytes;
	command.data.size = size;
	webgpu_client_put(webgpu_run_client(run), WEBGPU_OP_WRITE_BUFFER, &command, sizeof(command), NULL, 0);
}

/* onSubmittedWorkDone; returns the promise. */
static uint64_t
page_done(
	struct webgpu_run *run,
	struct webgpu_device *device)
{
	struct webgpu_command_promise command;
	struct webgpu_client *client;

	client = webgpu_run_client(run);
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.promise = webgpu_client_promise(client, WEBGPU_REPLY_DONE);
	webgpu_client_put(client, WEBGPU_OP_QUEUE_DONE, &command, sizeof(command), NULL, 0);
	return command.promise;
}

/* pushErrorScope, or popErrorScope. */
static void
page_scope(
	struct webgpu_run *run,
	struct webgpu_device *device,
	int pop)
{
	struct webgpu_command_errors_push push;
	struct webgpu_command_promise ask;
	struct webgpu_client *client;

	client = webgpu_run_client(run);
	if (pop) {
		memset(&ask, 0, sizeof(ask));
		ask.device = device;
		ask.promise = webgpu_client_promise(client, WEBGPU_REPLY_SCOPE);
		webgpu_client_put(client, WEBGPU_OP_ERRORS_POP, &ask, sizeof(ask), NULL, 0);
		return;
	}

	memset(&push, 0, sizeof(push));
	push.device = device;
	push.filter = WEBGPU_ERROR_VALIDATION;
	webgpu_client_put(client, WEBGPU_OP_ERRORS_PUSH, &push, sizeof(push), NULL, 0);
}

/* mapAsync for reading; returns the promise. */
static uint64_t
page_map_ask(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer)
{
	uint64_t promise;
	int error;

	promise = 0;
	error = webgpu_client_buffer_map(webgpu_run_client(run), buffer, WEBGPU_MAP_READ, 0, 0, 0, &promise);
	run_check(error == 0, "a map is asked for");
	return promise;
}

/* mapAsync for reading, waited for; NULL when it fails. */
static const uint8_t *
page_map(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer)
{
	enum webgpu_error error;
	uint64_t promise;
	uint64_t length;
	void *address;
	int given;
	int mapped;

	promise = page_map_ask(run, buffer);
	webgpu_client_flush(webgpu_run_client(run));
	error = WEBGPU_ERROR_INTERNAL;
	given = page_wait(run, WEBGPU_REPLY_MAPPED, promise, &error);
	run_check(given && error == WEBGPU_ERROR_NONE, "a map answers");
	if (!given || error != WEBGPU_ERROR_NONE)
		return NULL;

	address = NULL;
	length = 0;
	mapped = webgpu_client_buffer_range(webgpu_run_client(run), buffer, 0, 0, 0, &address, &length);
	run_check(mapped == 0 && length == buffer->size, "the whole mapping is given");
	return address;
}

/* unmap. */
static void
page_unmap(
	struct webgpu_run *run,
	struct webgpu_client_buffer *buffer)
{
	webgpu_client_buffer_unmap(webgpu_run_client(run), buffer, &unmapping);
}

/* Closes a run and waits until its thread is gone. */
static void
page_end(
	struct webgpu_run *run)
{
	webgpu_run_close(run);
	webgpu_run_collect(1);
}

/* A cancelled map is not looked at here. */
static void
ignore_abort(
	void *context,
	uint64_t promise)
{
	(void)context;
	(void)promise;
}

/* A detached range is not looked at here. */
static void
ignore_detach(
	void *context,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *address)
{
	(void)context;
	(void)buffer;
	(void)offset;
	(void)size;
	(void)address;
}

/* Fills bytes with a pattern of a seed. */
static void
pattern(
	uint8_t *bytes,
	uint64_t size,
	uint32_t seed)
{
	uint64_t index;

	for (index = 0; index < size; index++)
		bytes[index] = (uint8_t)(index * 7U + (index >> 11) + seed);
}

/* The seconds of a monotonic clock. */
static unsigned long
seconds_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (unsigned long)now.tv_sec;
}

/* From requestAdapter to mapAsync: two buffers written in part, and what was not written is zero. */
static void
test_flow(void)
{
	struct webgpu_client_buffer small;
	struct webgpu_client_buffer large;
	struct webgpu_device *device;
	struct webgpu_run *run;
	const uint8_t *bytes;
	uint8_t *wanted;
	uint64_t index;
	unsigned wrong;

	run = page_open("https://flow.example");
	if (run == NULL)
		return;
	page_adapter(run);
	device = page_device(run, 7U);
	page_buffer(run, &small, device, 7U, 8192U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	page_buffer(run, &large, device, 7U, 6U * MIB, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	page_write(run, &small, device, 4096U, 1024U, 3U);
	page_write(run, &large, device, 8U, 5U * MIB, 11U);

	wanted = calloc(1, (size_t)(6U * MIB));
	if (wanted == NULL)
		abort();
	bytes = page_map(run, &small);
	pattern(wanted + 4096U, 1024U, 3U);
	wrong = 0;
	for (index = 0; bytes != NULL && index < 8192U; index++)
		wrong += bytes[index] != wanted[index];
	run_check(bytes != NULL && wrong == 0, "the small write and the zeros around it come back");

	memset(wanted, 0, (size_t)(6U * MIB));
	pattern(wanted + 8U, 5U * MIB, 11U);
	bytes = page_map(run, &large);
	run_check(bytes != NULL && memcmp(bytes, wanted, (size_t)(6U * MIB)) == 0, "the large write and the zeros around it come back");
	free(wanted);

	page_unmap(run, &small);
	page_unmap(run, &large);
	webgpu_client_buffer_release(webgpu_run_client(run), &small);
	webgpu_client_buffer_release(webgpu_run_client(run), &large);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
}

/* The GPU's own memory, reused dirty, reads as zeros around a partial write. */
static void
test_fill(void)
{
	struct webgpu_run_options options;
	struct webgpu_run run;
	struct webgpu_buffer *dirty;
	struct webgpu_buffer *fresh;
	struct webgpu_shape shape;
	struct webgpu_memory memory;
	VkMemoryRequirements requirements;
	VkBufferCreateInfo create;
	VkBufferCopy region;
	VkMemoryBarrier barrier;
	VkCommandBuffer command;
	VkBuffer filled;
	VkBuffer back;
	const char *why;
	uint8_t pattern_bytes[4096];
	uint8_t expected[4096];
	int error;

	memset(&options, 0, sizeof(options));
	options.force = 1;
	memset(&run, 0, sizeof(run));
	error = webgpu_run_device_open(&options, &run);
	run_check(error == 0, "a device opens for the zeros");
	if (error != 0)
		return;

	/* A buffer written whole and let go, so that its memory is dirty. */
	shape.levels = 1U;
	shape.layers = 1U;
	shape.aspects = 1U;
	shape.texture = 0;
	dirty = (struct webgpu_buffer *)webgpu_object_make(WEBGPU_KIND_BUFFER);
	fresh = (struct webgpu_buffer *)webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (dirty == NULL || fresh == NULL)
		abort();
	dirty->size = sizeof(pattern_bytes);
	dirty->usage = WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST;
	webgpu_track_init(&dirty->track, &shape);
	why = NULL;
	error = webgpu_run_backend.make(&run, &dirty->object, &why);
	memset(pattern_bytes, 0xab, sizeof(pattern_bytes));
	if (error == 0)
		error = webgpu_run_backend.write(&run, dirty, 0, pattern_bytes, sizeof(pattern_bytes));
	webgpu_run_backend.release(&run, &dirty->object);
	webgpu_object_release(&dirty->object);
	if (error == 0)
		error = webgpu_run_send(&run);
	if (error == 0)
		error = webgpu_run_drain(&run, WEBGPU_RUN_WAIT_MOST);

	/* Another of the same size, written at 16 for 32 bytes. */
	fresh->size = sizeof(pattern_bytes);
	fresh->usage = WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_COPY_SRC;
	webgpu_track_init(&fresh->track, &shape);
	if (error == 0)
		error = webgpu_run_backend.make(&run, &fresh->object, &why);
	__atomic_store_n(&filled_buffer, VK_NULL_HANDLE, __ATOMIC_SEQ_CST);
	memset(expected, 0, sizeof(expected));
	pattern(expected + 16U, 32U, 5U);
	if (error == 0)
		error = webgpu_run_backend.write(&run, fresh, 16U, expected + 16U, 32U);
	filled = __atomic_load_n(&filled_buffer, __ATOMIC_SEQ_CST);
	run_check(error == 0 && filled != VK_NULL_HANDLE, "a partial write of GPU memory is preceded by zeros");

	/* Copied out to be read. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = sizeof(expected);
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	memset(&memory, 0, sizeof(memory));
	back = VK_NULL_HANDLE;
	if (error == 0 && filled != VK_NULL_HANDLE && vkCreateBuffer(run.device, &create, NULL, &back) == VK_SUCCESS) {
		vkGetBufferMemoryRequirements(run.device, back, &requirements);
		error = webgpu_memory_take(&run, &requirements, WEBGPU_MEMORY_READBACK, &memory);
		if (error == 0 && vkBindBufferMemory(run.device, back, memory.memory, memory.offset) != VK_SUCCESS)
			error = EIO;
	}
	if (error == 0 && back != VK_NULL_HANDLE)
		error = webgpu_run_record(&run, &command);
	if (error == 0 && back != VK_NULL_HANDLE) {
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
		region.srcOffset = 0;
		region.dstOffset = 0;
		region.size = sizeof(expected);
		vkCmdCopyBuffer(command, filled, back, 1U, &region);
		error = webgpu_run_send(&run);
	}
	if (error == 0)
		error = webgpu_run_drain(&run, WEBGPU_RUN_WAIT_MOST);
	run_check(error == 0 && memory.mapped != NULL && memcmp(memory.mapped, expected, sizeof(expected)) == 0, "a partial write of GPU memory leaves zeros around it");

	webgpu_run_backend.release(&run, &fresh->object);
	webgpu_object_release(&fresh->object);
	vkDestroyBuffer(run.device, back, NULL);
	webgpu_memory_give(&run, &memory);
	webgpu_run_buffers_close(&run);
	webgpu_run_submit_close(&run);
	run_check(run.memory_used == 0, "the buffers give their memory back");
	webgpu_run_device_close(&run);
}

/* Closes a run just opened, one with commands queued, and one with replies waiting, a hundred times. */
static void
test_close_rounds(void)
{
	struct webgpu_run *run;
	unsigned long before;
	unsigned long spent;
	uint32_t round;

	before = seconds_now();
	for (round = 0; round < ROUNDS; round++) {
		run = page_open("https://close.example");
		if (run == NULL)
			return;
		page_end(run);
		close_busy();
		close_answering();
	}
	spent = seconds_now() - before;
	printf("closes: %u rounds in %lu s\n", ROUNDS, spent);
#ifndef RUN_UNDER_TSAN
	run_check(spent <= 10UL, "the closes end in time");
#endif
}

/* Queues many commands and closes without waiting for any. */
static void
close_busy(void)
{
	struct webgpu_device *device;
	struct webgpu_object *object;
	struct webgpu_device_descriptor descriptor;
	struct webgpu_client_buffer buffer;
	struct webgpu_run *run;
	uint64_t promise;
	uint32_t index;

	run = page_open("https://close.example");
	if (run == NULL)
		return;
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		abort();
	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	promise = 0;
	(void)webgpu_client_request_device(webgpu_run_client(run), device, 3U, &descriptor, &promise);
	page_buffer(run, &buffer, device, 3U, 65536U, WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_UNIFORM);
	page_write(run, &buffer, device, 0, 1024U, 1U);
	for (index = 0; index < QUEUED / 2U; index++) {
		page_scope(run, device, 0);
		page_scope(run, device, 1);
	}
	webgpu_client_buffer_release(webgpu_run_client(run), &buffer);
	page_release(run, object);
	page_end(run);
}

/* Closes a run whose replies were made and not taken. */
static void
close_answering(void)
{
	struct webgpu_client_buffer buffer;
	struct webgpu_device *device;
	struct webgpu_run *run;
	struct timespec until;
	unsigned seen;
	uint32_t index;
	int late;

	run = page_open("https://close.example");
	if (run == NULL)
		return;
	device = page_device(run, 4U);
	page_buffer(run, &buffer, device, 4U, 4096U, WEBGPU_BUFFER_COPY_DST | WEBGPU_BUFFER_MAP_READ);
	for (index = 0; index < 8U; index++) {
		page_write(run, &buffer, device, 0, 64U, index);
		(void)page_done(run, device);
	}
	(void)page_map_ask(run, &buffer);
	pthread_mutex_lock(&woken_lock);
	seen = woken;
	pthread_mutex_unlock(&woken_lock);
	webgpu_client_flush(webgpu_run_client(run));

	/* Waits for the first of the replies to be there. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += PATIENCE;
	late = 0;
	pthread_mutex_lock(&woken_lock);
	while (woken == seen && late == 0)
		late = pthread_cond_timedwait(&woken_cond, &woken_lock, &until);
	pthread_mutex_unlock(&woken_lock);
	run_check(late == 0, "the page is woken");

	webgpu_client_buffer_release(webgpu_run_client(run), &buffer);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
}

/* A lost GPU: the device is told lost, the map is aborted, the work counts as done, the site is blamed and, forgiven, gets a new run. */
static void
test_loss(
	VkResult result,
	const char *origin,
	int blamed)
{
	struct webgpu_client_buffer buffer;
	struct webgpu_device *device;
	struct webgpu_run *run;
	struct webgpu_event event;
	uint64_t mapped;
	uint64_t done;
	unsigned seen;
	int refused;
	int given;

	run = page_open(origin);
	if (run == NULL)
		return;
	page_adapter(run);
	device = page_device(run, 9U);
	page_buffer(run, &buffer, device, 9U, MIB, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);

	run_inject_wait(result);
	page_write(run, &buffer, device, 0, 4096U, 2U);
	mapped = page_map_ask(run, &buffer);
	done = page_done(run, device);
	webgpu_client_flush(webgpu_run_client(run));

	/* The loss, the aborted map and the done work, in whatever order. */
	losses = 0;
	seen = 0;
	while (seen != 7U) {
		given = page_next(run, &event);
		if (given == 0) {
			run_check(0, "the loss is answered");
			break;
		}
		if (event.kind == WEBGPU_REPLY_LOST)
			seen |= 1U;
		if (event.kind == WEBGPU_REPLY_MAPPED && event.token == mapped) {
			seen |= 2U;
			run_check(event.error == WEBGPU_ERROR_INTERNAL, "a map of a lost device is aborted");
		}
		if (event.kind == WEBGPU_REPLY_DONE && event.token == done)
			seen |= 4U;
		free(event.text);
		free(event.data);
	}
	run_inject_wait(VK_SUCCESS);

	refused = gpu_session_refused(origin);
	run_check(refused == blamed, "the site of a lost GPU is blamed");
	webgpu_client_buffer_release(webgpu_run_client(run), &buffer);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);

	/* A page loaded again gets a new adapter. */
	gpu_session_forgive(origin);
	run = page_open(origin);
	if (run == NULL)
		return;
	page_adapter(run);
	page_end(run);
}

/* A submit refused for want of memory loses the run but blames no one. */
static void
test_refusal(void)
{
	struct webgpu_client_buffer buffer;
	struct webgpu_device *device;
	struct webgpu_run *run;
	enum webgpu_error error;
	uint64_t done;
	int refused;
	int given;

	run = page_open("https://memory.example");
	if (run == NULL)
		return;
	device = page_device(run, 5U);
	page_buffer(run, &buffer, device, 5U, MIB, WEBGPU_BUFFER_COPY_DST);
	run_inject_submit_refusals(1U);
	losses = 0;
	page_write(run, &buffer, device, 0, 4096U, 2U);
	done = page_done(run, device);
	webgpu_client_flush(webgpu_run_client(run));
	error = WEBGPU_ERROR_INTERNAL;
	given = page_wait(run, WEBGPU_REPLY_DONE, done, &error);
	run_check(given, "the work of a refused submit counts as done");
	run_inject_submit_refusals(0);
	refused = gpu_session_refused("https://memory.example");
	run_check(losses == 1U && refused == 0, "a refused submit loses the device and blames no site");
	webgpu_client_buffer_release(webgpu_run_client(run), &buffer);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
}

/* 1 GiB of writes against a slow GPU: the queue stays near 256 MiB. */
static void
test_backlog(void)
{
	struct webgpu_client_buffer buffer;
	struct webgpu_device *device;
	struct webgpu_run *run;
	enum webgpu_error error;
	unsigned long before;
	uint64_t most;
	uint64_t done;
	uint32_t index;
	uint8_t *source;
	int given;

	source = calloc(1, (size_t)MIB);
	if (source == NULL)
		abort();
	run = page_open("https://backlog.example");
	if (run == NULL)
		return;
	device = page_device(run, 6U);
	page_buffer(run, &buffer, device, 6U, MIB, WEBGPU_BUFFER_COPY_DST);
	run_inject_submit_delay(100000U);
	before = seconds_now();
	for (index = 0; index < BACKLOG_WRITES; index++)
		page_write_copy(run, &buffer, device, 0, source, MIB);
	done = page_done(run, device);
	webgpu_client_flush(webgpu_run_client(run));
	error = WEBGPU_ERROR_INTERNAL;
	given = page_wait(run, WEBGPU_REPLY_DONE, done, &error);
	run_inject_submit_delay(0U);
	most = webgpu_run_queued_most(run);
	printf("backlog: %llu MiB at most, %lu s\n", (unsigned long long)(most / MIB), seconds_now() - before);
	run_check(given && error == WEBGPU_ERROR_NONE, "1 GiB of writes is done");
	run_check(most > 256U * MIB && most <= 258U * MIB, "the queue stays near 256 MiB");
	webgpu_client_buffer_release(webgpu_run_client(run), &buffer);
	page_release(run, (struct webgpu_object *)device);
	page_end(run);
	free(source);
}

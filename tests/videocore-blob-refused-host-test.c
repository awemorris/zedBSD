/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the line the VideoCore render device logs when a blob
 * allocation is refused for want of memory or room.
 *
 * The test includes the real render-device.c and calls its
 * allocate_resource() with replacements for the allocator, the V3D's page
 * table, the clock and the log.  The expected lines are written out from the
 * request and the counts the test sets.
 *
 * It checks:
 *   - a refused allocation and a refused import each name their step, the
 *     size rounded to pages, the flags, the resource count, the Vulkan
 *     memory held and the buffer pool's figures;
 *   - errors other than "no memory" and "no space", and success, log
 *     nothing;
 *   - a second refusal within five seconds logs nothing and the next line
 *     carries how many were left out;
 *   - without a counter only the first 32 refusals log;
 *   - a shortage gives the idle views back and is asked for once more.
 *
 * Build and run:
 *   sh tests/videocore-blob-refused-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/gpu/videocore/render-device.c"

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	exit(1); \
} while (0)

/* The bytes one request asks for: 1785 pages less 100 bytes, so 7140 KiB once rounded. */
#define REQUEST_BYTES (1785ULL * 4096ULL - 100ULL)

/* Five seconds of the counter, which the test runs at 1 GHz so a tick is a nanosecond. */
#define FIVE_SECONDS 5000000000ULL

/* The device and the engine under test; the engine stays ready throughout. */
static struct bcm2711_render_device device;
static struct bcm2711_v3d engine;

/* The one session that asks. */
static struct bcm2711_render_session session;

/* What the replaced allocator and page table answer next. */
static int allocate_error;
static int map_error;
static int calloc_fails;

/* What giving the idle views back does, and how often each was asked. */
static int drain_error;
static int drain_helps;
static unsigned drain_calls;
static unsigned allocate_calls;

/* The counter, and whether there is one. */
static uint64_t counter_value;
static int counter_present;

/* The last line logged and how many were logged since the last reset. */
static char last_line[512];
static unsigned line_count;

/* How many checks ran, for the summary. */
static unsigned check_count;

static void reset_state(void);
static int allocate(uint32_t flags);
static void expect_line(const char *stage, int error, unsigned resources, unsigned hidden);
static void expect_quiet(void);

/* Stands for the lock around the executor; the test has one thread. */
void
bcm2711_render_map_lock(
	struct bcm2711_render_device *controller)
{
	(void)controller;
}

/* Releases it. */
void
bcm2711_render_map_unlock(
	struct bcm2711_render_device *controller)
{
	(void)controller;
}

/* Answers a direct allocation with the chosen result. */
int
bcm2711_blob_allocate(
	const struct gpu_blob_create *request,
	const struct gpu_placement *placement,
	struct bcm2711_buffer **buffer)
{
	(void)request;
	(void)placement;

	/* A refusal leaves no buffer. */
	allocate_calls++;
	if (allocate_error != 0)
		return allocate_error;

	*buffer = (struct bcm2711_buffer *)&device;
	return 0;
}

/* Gives the idle views back: the device keeps none, and the memory may then suffice. */
int
bcm2711_native_storage_drain(
	struct bcm2711_v3d_space *space)
{
	drain_calls++;
	space->cache_bytes = 0;
	if (drain_error != 0)
		return drain_error;
	if (drain_helps)
		allocate_error = 0;
	return 0;
}

/* The buffer pool's figures: 256 MiB, 64 MiB of it taken, 96 MiB at most, 128 MiB in one run. */
void
bcm2711_buffer_pool_state(
	struct bcm2711_buffer_pool_state *state)
{
	state->bytes = 256ULL * 1024ULL * 1024ULL;
	state->used = 64ULL * 1024ULL * 1024ULL;
	state->peak = 96ULL * 1024ULL * 1024ULL;
	state->longest = 128ULL * 1024ULL * 1024ULL;
}

/* No request here names a Vulkan allocation. */
int
bcm2711_vulkan_memory_blob(
	struct bcm2711_vulkan_session *vulkan,
	const struct gpu_blob_create *request,
	const struct gpu_placement *placement,
	struct bcm2711_buffer **buffer)
{
	(void)vulkan;
	(void)request;
	(void)placement;
	(void)buffer;

	FAIL("unexpected Vulkan blob");
}

/* The buffer is a stand-in, so nothing is released. */
void
bcm2711_buffer_release(
	struct bcm2711_buffer *buffer)
{
	(void)buffer;
}

/* Answers the V3D mapping with the chosen result. */
int
bcm2711_v3d_memory_map(
	struct bcm2711_v3d_space *space,
	struct bcm2711_buffer *buffer,
	struct bcm2711_v3d_view **view)
{
	(void)space;
	(void)buffer;

	/* A refusal publishes no view. */
	if (map_error != 0)
		return map_error;

	*view = NULL;
	return 0;
}

/* The kernel heap. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	/* A chosen failure stands for an exhausted heap. */
	if (calloc_fails)
		return NULL;

	return calloc(count, size);
}

/* Returns memory to it. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* The kernel log, kept in one line. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(last_line, sizeof(last_line), format, arguments);
	va_end(arguments);
	line_count++;
}

/* The fine counter: 1 GHz, so its value is in nanoseconds. */
bool
kern_rtc_read_counter(
	uint64_t *value,
	uint64_t *frequency)
{
	/* A machine without one refuses. */
	if (!counter_present)
		return false;

	*value = counter_value;
	*frequency = 1000000000ULL;
	return true;
}

/* The engine's guard; one thread needs none. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/* Releases it. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/* Nor may the worker be told of a fault. */
void
bcm2711_render_worker_fault(
	struct bcm2711_render_device *controller,
	int error)
{
	(void)controller;
	FAIL("worker fault %d", error);
}

/* No case leaves the engine uncertain, so no failure may be reported. */
void
drv_gpu_report_error(
	struct drv_gpu_device *gpu,
	int error)
{
	(void)gpu;
	FAIL("device error %d reported", error);
}

/* Runs every case. */
int
main(void)
{
	unsigned index;
	int error;

	/* A ready engine and a session with five resources and 270 MiB of Vulkan memory held. */
	engine.hardware.ready = true;
	device.space.native = &engine;
	device.vulkan_memory_bytes = 270ULL * 1024ULL * 1024ULL;
	session.device = &device;

	/* A refused allocation names its step and the numbers of the moment. */
	reset_state();
	allocate_error = ENOMEM;
	error = allocate(5);
	if (error != ENOMEM)
		FAIL("error %d", error);
	expect_line("allocation", ENOMEM, 5, 0);

	/* Two refusals within five seconds are left out, one of them a tick before the end. */
	counter_value += 1000;
	allocate(5);
	expect_quiet();
	counter_value = 1000 + FIVE_SECONDS - 1U;
	allocate(5);
	expect_quiet();

	/* At five seconds the next line carries the two. */
	counter_value = 1000 + FIVE_SECONDS;
	allocate(5);
	expect_line("allocation", ENOMEM, 5, 2);

	/* Errors that are not a shortage say nothing and leave nothing to report. */
	counter_value += FIVE_SECONDS;
	allocate_error = EINVAL;
	allocate(5);
	expect_quiet();
	allocate_error = ENOTSUP;
	allocate(5);
	expect_quiet();
	allocate_error = EIO;
	allocate(5);
	expect_quiet();
	allocate_error = ENOSPC;
	allocate(5);
	expect_line("allocation", ENOSPC, 5, 0);

	/* A session at its resource limit is refused at the import step. */
	reset_state();
	allocate_error = 0;
	session.count = 128;
	error = allocate(5);
	if (error != ENOSPC)
		FAIL("error %d", error);
	expect_line("import", ENOSPC, 128, 0);

	/* So are a full V3D address space and an exhausted heap. */
	reset_state();
	map_error = ENOSPC;
	allocate(5);
	expect_line("import", ENOSPC, 5, 0);
	reset_state();
	calloc_fails = 1;
	allocate(5);
	expect_line("import", ENOMEM, 5, 0);

	/* A success logs nothing. */
	reset_state();
	error = allocate(5);
	if (error != 0)
		FAIL("error %d", error);
	expect_quiet();

	/* A shortage with idle views held gives them back and asks once more; a success then logs nothing. */
	reset_state();
	allocate_error = ENOMEM;
	device.space.cache_bytes = 4096;
	drain_helps = 1;
	error = allocate(5);
	if (error != 0 || drain_calls != 1U || allocate_calls != 2U)
		FAIL("error %d drains %u calls %u", error, drain_calls, allocate_calls);
	expect_quiet();

	/* A second shortage is the answer, told once. */
	reset_state();
	allocate_error = ENOMEM;
	device.space.snapshot_bytes = 4096;
	error = allocate(5);
	if (error != ENOMEM || drain_calls != 1U || allocate_calls != 2U)
		FAIL("error %d drains %u calls %u", error, drain_calls, allocate_calls);
	expect_line("allocation", ENOMEM, 5, 0);

	/* A drain that failed is the answer, without another try. */
	reset_state();
	allocate_error = ENOMEM;
	device.space.cache_bytes = 4096;
	drain_error = ENOTSUP;
	error = allocate(5);
	if (error != ENOTSUP || drain_calls != 1U || allocate_calls != 1U)
		FAIL("error %d drains %u calls %u", error, drain_calls, allocate_calls);
	expect_quiet();

	/* Another refusal, or nothing idle, drains nothing. */
	reset_state();
	allocate_error = EINVAL;
	device.space.cache_bytes = 4096;
	allocate(5);
	device.space.cache_bytes = 0;
	allocate_error = ENOMEM;
	allocate(5);
	if (drain_calls != 0U || allocate_calls != 2U)
		FAIL("drains %u calls %u", drain_calls, allocate_calls);
	expect_line("allocation", ENOMEM, 5, 0);

	/* Without a counter the first 32 refusals log and the rest do not. */
	reset_state();
	counter_present = 0;
	allocate_error = ENOMEM;
	for (index = 0; index < 32U; index++) {
		allocate(5);
		expect_line("allocation", ENOMEM, 5, 0);
	}

	line_count = 0;
	for (index = 0; index < 8U; index++)
		allocate(5);
	expect_quiet();

	/* Succeeded: no case failed. */
	printf("PASS (%u checks)\n", check_count);
	return 0;
}

/* Puts the answers, the counts and the spacing state back to the start. */
static void
reset_state(void)
{
	allocate_error = 0;
	map_error = 0;
	calloc_fails = 0;
	drain_error = 0;
	drain_helps = 0;
	drain_calls = 0;
	allocate_calls = 0;
	device.space.cache_bytes = 0;
	device.space.snapshot_bytes = 0;
	counter_present = 1;
	counter_value = 1000;
	line_count = 0;
	session.count = 5;
	device.blob_refused_ns = 0;
	device.blob_refused_lines = 0;
	device.blob_refused_hidden = 0;
}

/* Asks the render device for one blob and gives back its answer, dropping a granted resource. */
static int
allocate(
	uint32_t flags)
{
	struct gpu_blob_create request;
	struct bcm2711_render_resource *resource;
	void *result;
	uint32_t identifier;
	int error;

	/* One request that does not name a Vulkan allocation. */
	memset(&request, 0, sizeof(request));
	request.bytes = REQUEST_BYTES;
	request.flags = flags;
	error = allocate_resource(&device, &session, &request, NULL, true, &result, &identifier);

	/* A granted resource goes back at once, so the count stays as the case set it. */
	if (error == 0) {
		resource = result;
		session.resources = resource->next;
		session.count--;
		free(resource);
	}

	return error;
}

/* Checks the one new line against the request and counts. */
static void
expect_line(
	const char *stage,
	int error,
	unsigned resources,
	unsigned hidden)
{
	char wanted[512];

	/* 270 MiB held is 276480 KiB. */
	snprintf(wanted, sizeof(wanted),
	    "v3d: blob refused at %s (%d): kib=7140 flags=5 resources=%u/128 memory_kib=276480 pool_kib=262144 used_kib=65536 peak_kib=98304 longest_kib=131072 (%u more not shown)\n",
	    stage, error, resources, hidden);
	if (line_count != 1U)
		FAIL("%u lines, wanted one: %s", line_count, wanted);
	if (strcmp(last_line, wanted) != 0)
		FAIL("got: %s wanted: %s", last_line, wanted);
	line_count = 0;
	check_count++;
}

/* Checks that nothing was logged since the last check. */
static void
expect_quiet(void)
{
	/* No line may be waiting. */
	if (line_count != 0U)
		FAIL("an unexpected line: %s", last_line);
	check_count++;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the VideoCore driver dropping the texture copy of a run when
 * the last resource or Vulkan declaration that held the run lets it go.
 *
 * The test includes the real render-device.c, vk/vulkan-memory.c,
 * native-storage.c, v3d-memory.c and buffer.c over a fake physical allocator
 * of a few runs and a fake translation flush, and calls render_destroy() and
 * release_memory().
 *
 * It checks:
 *   - destroying the resource that held a run drops the run's idle snapshot
 *     and returns the run, and so does releasing the Vulkan declaration;
 *   - a snapshot whose run something else holds stays;
 *   - a snapshot in use stays, and goes at the next release once unused;
 *   - a run whose view waits for a batch or for the executor's window to end
 *     keeps its snapshot until a release after that;
 *   - the bytes told to hw.gpu.v3d.pool are the bytes the snapshots hold.
 *
 * Build and run:
 *   sh tests/videocore-snapshot-prune-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/gpu/videocore/buffer.c"
#include "../src/drivers/gpu/videocore/v3d-memory.c"
#include "../src/drivers/gpu/videocore/native-storage.c"
#include "../src/drivers/gpu/videocore/native71-texture.c"
#include "../src/drivers/gpu/videocore/render-device.c"
#include "../src/drivers/gpu/videocore/vk/vulkan-memory.c"

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The size of every run, and how many the machine has. */
#define RUN_BYTES	(64U * 1024U)
#define RUNS		8U

/* The side of the source images, whose pixels fill 16 KiB. */
#define SIDE		64U

/* The machine's runs, and which are taken. */
static _Alignas(4096) unsigned char ram[RUNS][RUN_BYTES];
static int taken[RUNS];

/* The page table, the engine, the render device and its one session. */
static _Alignas(4096) uint32_t table[1024U * 1024U];
static struct bcm2711_buffer table_buffer;
static struct bcm2711_v3d engine;
static struct bcm2711_render_device controller;
static struct bcm2711_render_session session;

/* The image the sources are converted from. */
static uint32_t raster[SIDE * SIDE];

/* The bytes last told to the pool's report. */
static uint64_t reported;

static unsigned check_count;

static void start(void);
static unsigned runs_taken(void);
static struct bcm2711_buffer *source_create(void);
static struct bcm2711_render_resource *resource_create(struct bcm2711_buffer *source);
static void resource_destroy(struct bcm2711_render_resource *resource);
static struct bcm2711_native_snapshot *snapshot_create(struct bcm2711_buffer *source);
static void trigger(void);
static void finish(void);
static void test_resource(void);
static void test_declaration(void);
static void test_held(void);
static void test_used(void);
static void test_batch(void);
static void test_window(void);

/* The physical allocator: the first run that is not taken. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	unsigned index;

	(void)alignment;
	(void)max_address;
	(void)boundary;
	CHECK(size <= RUN_BYTES);
	for (index = 0; index < RUNS; index++) {
		if (taken[index])
			continue;
		taken[index] = 1;
		run->paddr = (kern_physaddr_t)(0x100000U + index * RUN_BYTES);
		run->size = size;
		return 0;
	}
	return ENOMEM;
}

/* Takes a run back. */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	unsigned index;

	index = (unsigned)((run->paddr - 0x100000U) / RUN_BYTES);
	CHECK(index < RUNS && taken[index]);
	taken[index] = 0;
	run->size = 0;
	return 0;
}

/* The CPU's view of a run. */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	return ram[(address - 0x100000U) / RUN_BYTES];
}

/* No pool here. */
int
bcm2711_buffer_pool_take(
	size_t bytes,
	size_t alignment,
	uint64_t limit,
	struct kern_pmem *run)
{
	(void)bytes;
	(void)alignment;
	(void)limit;
	(void)run;
	return ENOMEM;
}

int
bcm2711_buffer_pool_give(
	struct kern_pmem *run)
{
	(void)run;
	CHECK(0);
	return EINVAL;
}

/* Keeps what the renderer tells the pool's report. */
void
bcm2711_buffer_pool_snapshots(
	uint64_t bytes)
{
	reported = bytes;
}

/* The translations always succeed. */
int
bcm2711_v3d_pages_map(
	uint32_t *pages,
	uint32_t virtual_address,
	uint64_t physical_address,
	uint64_t bytes)
{
	(void)pages;
	(void)virtual_address;
	(void)physical_address;
	(void)bytes;
	return 0;
}

int
bcm2711_v3d_pages_unmap(
	uint32_t *pages,
	uint32_t virtual_address,
	uint64_t bytes)
{
	(void)pages;
	(void)virtual_address;
	(void)bytes;
	return 0;
}

int
bcm2711_v3d_hardware_pages_sync(
	struct bcm2711_v3d *native,
	uint32_t address,
	uint64_t bytes)
{
	(void)native;
	(void)address;
	(void)bytes;
	return 0;
}

/* The declaration's device keeps no count here. */
int
bcm2711_vulkan_object_release(
	struct bcm2711_vulkan_object *object)
{
	(void)object;
	return 0;
}

/* No release here may fail the renderer. */
void
bcm2711_render_worker_fault(
	struct bcm2711_render_device *device,
	int error)
{
	(void)device;
	(void)error;
	CHECK(0);
}

void
drv_gpu_report_error(
	struct drv_gpu_device *gpu,
	int error)
{
	(void)gpu;
	(void)error;
	CHECK(0);
}

/* One thread: the locks do nothing. */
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
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/* The kernel's heap, log and cache. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *memory)
{
	free(memory);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_dcache_clean_range(
	const void *address,
	size_t bytes)
{
	(void)address;
	(void)bytes;
}

/* Runs every case. */
int
main(void)
{
	test_resource();
	test_declaration();
	test_held();
	test_used();
	test_batch();
	test_window();

	/* Succeeded: no case failed. */
	printf("PASS (%u checks)\n", check_count);
	return 0;
}

/* Readies a machine with every run free, an empty space and an empty session. */
static void
start(void)
{
	memset(taken, 0, sizeof(taken));
	memset(&engine, 0, sizeof(engine));
	memset(&controller, 0, sizeof(controller));
	memset(&session, 0, sizeof(session));
	table_buffer.address = table;
	engine.hardware.pages = &table_buffer;
	engine.hardware.ready = true;
	engine.hardware.physical_bits = 36;
	controller.space.native = &engine;
	controller.space.cache_limit = BCM2711_NATIVE_CACHE_BYTES;
	controller.space.snapshot_limit = BCM2711_NATIVE_SNAPSHOT_BYTES;
	session.device = &controller;
	reported = 0;
}

/* Counts the runs that are not free. */
static unsigned
runs_taken(void)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < RUNS; index++)
		count += (unsigned)taken[index];
	return count;
}

/* Makes a source run of the image's size, which the caller holds. */
static struct bcm2711_buffer *
source_create(void)
{
	struct bcm2711_buffer *source;
	int error;

	error = bcm2711_buffer_create(sizeof(raster), 0, 4096U, &source);
	CHECK(error == 0);
	return source;
}

/* Makes a resource of the session that holds the source through its view. */
static struct bcm2711_render_resource *
resource_create(
	struct bcm2711_buffer *source)
{
	struct bcm2711_render_resource *resource;
	int error;

	resource = calloc(1, sizeof(*resource));
	CHECK(resource != NULL);
	error = bcm2711_v3d_memory_map(&controller.space, source, &resource->view);
	CHECK(error == 0);
	resource->owner = &session;
	resource->next = session.resources;
	session.resources = resource;
	session.count++;
	return resource;
}

/* Destroys a resource through the driver. */
static void
resource_destroy(
	struct bcm2711_render_resource *resource)
{
	render_destroy(&controller, &session, resource);
}

/* Converts the source into an idle or used snapshot (the caller puts it). */
static struct bcm2711_native_snapshot *
snapshot_create(
	struct bcm2711_buffer *source)
{
	struct bcm2711_native_snapshot *snapshot;
	int error;

	error = bcm2711_native_snapshot_get(&controller.space, source, 0, SIDE, SIDE, SIDE * 4U, raster, sizeof(raster), true, &snapshot);
	CHECK(error == 0);
	return snapshot;
}

/* Releases something unrelated, as any later release of the machine does. */
static void
trigger(void)
{
	struct bcm2711_buffer *other;
	struct bcm2711_render_resource *resource;

	other = source_create();
	resource = resource_create(other);
	bcm2711_buffer_release(other);
	resource_destroy(resource);
}

/* Returns the idle views, after which nothing is taken. */
static void
finish(void)
{
	int error;

	CHECK(controller.space.snapshots == NULL);
	CHECK(controller.space.snapshot_bytes == 0);
	CHECK(reported == 0);
	error = bcm2711_native_storage_drain(&controller.space);
	CHECK(error == 0);
	CHECK(runs_taken() == 0);
	CHECK(controller.space.views == NULL);
}

/* The resource was the only holder: the snapshot goes and the source's run returns. */
static void
test_resource(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;

	start();
	source = source_create();
	resource = resource_create(source);
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	bcm2711_native_snapshot_put(snapshot);
	CHECK(runs_taken() == 2U);

	/* Only the pixels' run stays, among the idle views. */
	resource_destroy(resource);
	CHECK(controller.space.snapshots == NULL);
	CHECK(runs_taken() == 1U);
	CHECK(controller.space.cache_bytes != 0);
	finish();
}

/* The same through a Vulkan memory declaration. */
static void
test_declaration(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_vulkan_session vulkan;
	struct bcm2711_vulkan_memory *memory;
	struct bcm2711_native_snapshot *snapshot;
	int error;

	start();
	source = source_create();
	memory = calloc(1, sizeof(*memory));
	CHECK(memory != NULL);
	error = bcm2711_v3d_memory_map(&controller.space, source, &memory->view);
	CHECK(error == 0);
	source->vulkan_holders = 1;
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	bcm2711_native_snapshot_put(snapshot);

	/* The declaration's release reaches the device through its session. */
	memset(&vulkan, 0, sizeof(vulkan));
	vulkan.render = &session;
	error = release_memory(&vulkan, memory);
	CHECK(error == 0);
	CHECK(controller.space.snapshots == NULL);
	CHECK(runs_taken() == 1U);
	finish();
}

/* A source something else holds keeps its snapshot. */
static void
test_held(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;

	start();
	source = source_create();
	resource = resource_create(source);
	snapshot = snapshot_create(source);
	bcm2711_native_snapshot_put(snapshot);
	resource_destroy(resource);
	CHECK(controller.space.snapshots == snapshot);
	CHECK(runs_taken() == 2U);
	CHECK(reported != 0 && reported == controller.space.snapshot_bytes);

	/* Once it lets go, the next release drops the snapshot. */
	bcm2711_buffer_release(source);
	trigger();
	finish();
}

/* A snapshot in use stays, and goes at a release after its draw retired. */
static void
test_used(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;

	start();
	source = source_create();
	resource = resource_create(source);
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	resource_destroy(resource);
	CHECK(controller.space.snapshots == snapshot);
	CHECK(snapshot->users == 1U);

	bcm2711_native_snapshot_put(snapshot);
	trigger();
	finish();
}

/* Inside a batch the source's view is not yet gone: the snapshot waits for a later release. */
static void
test_batch(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;
	int error;

	start();
	source = source_create();
	resource = resource_create(source);
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	bcm2711_native_snapshot_put(snapshot);

	error = bcm2711_v3d_memory_begin(&controller.space);
	CHECK(error == 0);
	resource_destroy(resource);
	CHECK(controller.space.snapshots == snapshot);
	CHECK(controller.space.deferred);
	error = bcm2711_v3d_memory_end(&controller.space);
	CHECK(error == 0);

	trigger();
	finish();
}

/* Inside the executor's window the view stays mapped: the snapshot waits likewise. */
static void
test_window(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;
	int error;

	start();
	source = source_create();
	resource = resource_create(source);
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	bcm2711_native_snapshot_put(snapshot);

	engine.hardware.window = true;
	resource_destroy(resource);
	CHECK(controller.space.snapshots == snapshot);
	engine.hardware.window = false;
	error = bcm2711_v3d_memory_release_delayed(&controller.space);
	CHECK(error == 0);

	trigger();
	finish();
}

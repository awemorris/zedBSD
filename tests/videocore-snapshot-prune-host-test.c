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
 * render-worker.c, native-storage.c, v3d-memory.c and buffer.c over a fake
 * physical allocator of a few runs and a fake translation flush, and calls
 * render_destroy(), release_memory() and the executor's window.
 *
 * It checks:
 *   - destroying the resource that held a run drops the run's idle snapshot
 *     and returns the run, and so does releasing the Vulkan declaration;
 *   - a snapshot whose run something else holds stays;
 *   - a snapshot in use stays, and goes at the next release once unused;
 *   - a run whose view waits for a batch to end keeps its snapshot until a
 *     release after that;
 *   - runs released inside the executor's window keep their snapshots while it
 *     is open, and closing it drops them and returns the runs;
 *   - a window closed over a faulted engine drops nothing and succeeds, and
 *     recovery then returns every run;
 *   - the bytes told to hw.gpu.v3d.pool are the bytes the snapshots hold;
 *   - a machine with less than 3 GiB of RAM keeps 32 MiB of idle upload views
 *     and 64 MiB of snapshots, any other the full amounts.
 *
 * Build and run:
 *   sh tests/videocore-snapshot-prune-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t prune_kernel_sigset_t
#include "../src/drivers/gpu/videocore/buffer.c"
#include "../src/drivers/gpu/videocore/v3d-memory.c"
#include "../src/drivers/gpu/videocore/native-storage.c"
#include "../src/drivers/gpu/videocore/native71-texture.c"
#include "../src/drivers/gpu/videocore/render-device.c"
#include "../src/drivers/gpu/videocore/render-worker.c"
#include "../src/drivers/gpu/videocore/vk/vulkan-memory.c"
#undef sigset_t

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

/* The sources released inside one window: each and its copy take a run, which is every run. */
#define WINDOWED	(RUNS / 2U)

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

/* The RAM of the machine the limits are read on. */
static uint64_t machine_bytes;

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
static void test_fault(void);
static void test_limits(void);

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

/* The one thread never sleeps: nothing waits on the worker or the window. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return 0;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)condition_lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(0);
	return EINVAL;
}

void
waitq_wake_one(
	struct wait_queue *queue)
{
	(void)queue;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

/* Time stands still. */
uint64_t
clock_ticks(void)
{
	return 0;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

void
drv_gpu_capacity_changed(
	struct drv_gpu_device *gpu)
{
	(void)gpu;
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

/* The kernel's account of its RAM. */
void
kern_memstat(
	struct kern_memstat *statistics)
{
	memset(statistics, 0, sizeof(*statistics));
	statistics->physical_total = (size_t)machine_bytes;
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
	test_fault();
	test_limits();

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

/*
 * Inside the executor's window the views stay mapped, so the snapshots stay;
 * closing the window drops them and returns their sources' runs.
 */
static void
test_window(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resources[WINDOWED];
	struct bcm2711_native_snapshot *snapshot;
	unsigned index;
	int error;

	start();
	for (index = 0; index < WINDOWED; index++) {
		source = source_create();
		resources[index] = resource_create(source);
		bcm2711_buffer_release(source);
		snapshot = snapshot_create(source);
		bcm2711_native_snapshot_put(snapshot);
	}
	CHECK(runs_taken() == RUNS);

	bcm2711_render_window_open(&controller);
	for (index = 0; index < WINDOWED; index++)
		resource_destroy(resources[index]);
	CHECK(controller.space.snapshots != NULL);
	CHECK(runs_taken() == RUNS);

	/* Only the pixels' runs stay, among the idle views; nothing else is released. */
	error = bcm2711_render_window_close(&controller);
	CHECK(error == 0);
	CHECK(controller.space.snapshots == NULL);
	CHECK(reported == 0);
	CHECK(runs_taken() == WINDOWED);
	finish();
}

/*
 * A fault while a dead copy remains: closing the window succeeds and keeps the
 * copy, and recovery drops it and returns every run.
 */
static void
test_fault(void)
{
	struct bcm2711_buffer *source;
	struct bcm2711_render_resource *resource;
	struct bcm2711_native_snapshot *snapshot;
	int error;

	/* The copy is in use as its source goes, so it stays dead once put. */
	start();
	source = source_create();
	resource = resource_create(source);
	bcm2711_buffer_release(source);
	snapshot = snapshot_create(source);
	resource_destroy(resource);
	bcm2711_native_snapshot_put(snapshot);
	CHECK(controller.space.snapshots == snapshot);
	CHECK(runs_taken() == 2U);

	/* The engine faults inside the window. */
	bcm2711_render_window_open(&controller);
	engine.hardware.faulted = true;
	error = bcm2711_render_window_close(&controller);
	CHECK(error == 0);
	CHECK(controller.space.snapshots == snapshot);
	CHECK(runs_taken() == 2U);

	/* The reset clears the fault; recovery drops the copies before the translations. */
	engine.hardware.faulted = false;
	error = bcm2711_native_storage_drain(&controller.space);
	CHECK(error == 0);
	error = bcm2711_v3d_memory_recover(&controller.space);
	CHECK(error == 0);
	finish();
}

/* The limits the renderer is given at registration follow the machine's RAM. */
static void
test_limits(
	void)
{
	/* A 2 GiB machine keeps the small amounts. */
	start();
	machine_bytes = 2048ULL * 1024U * 1024U;
	limit_storage(&controller);
	CHECK(controller.space.cache_limit == 32ULL * 1024U * 1024U);
	CHECK(controller.space.snapshot_limit == 64ULL * 1024U * 1024U);

	/* So does the last byte below 3 GiB. */
	machine_bytes = 3072ULL * 1024U * 1024U - 1U;
	limit_storage(&controller);
	CHECK(controller.space.cache_limit == 32ULL * 1024U * 1024U);
	CHECK(controller.space.snapshot_limit == 64ULL * 1024U * 1024U);

	/* From 3 GiB on the amounts are the full ones. */
	machine_bytes = 3072ULL * 1024U * 1024U;
	limit_storage(&controller);
	CHECK(controller.space.cache_limit == 96ULL * 1024U * 1024U);
	CHECK(controller.space.snapshot_limit == 128ULL * 1024U * 1024U);
}

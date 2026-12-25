/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the VideoCore driver giving idle memory back when an
 * allocation finds no run.
 *
 * The test includes the real native-storage.c, v3d-memory.c and buffer.c over
 * a fake physical allocator of a few runs and a fake translation flush.
 *
 * It checks, outside and inside a caller's translation batch:
 *   - a storage that finds no run takes back the idle views and the unused
 *     snapshots, and is then given one of their runs;
 *   - a run is returned only after the flush that follows its withdrawal;
 *   - a snapshot in use stays;
 *   - with nothing idle the shortage is the answer, without a flush;
 *   - a failed flush is the answer, and frees nothing.
 *
 * Build and run:
 *   sh tests/videocore-storage-reclaim-host-test.sh [WORKDIR]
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

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The size of every run, and how many the machine has. */
#define RUN_BYTES	(64U * 1024U)
#define RUNS		4U

/* The machine's runs, and which are taken. */
static _Alignas(4096) unsigned char ram[RUNS][RUN_BYTES];
static int taken[RUNS];

/* The page table, the engine and its space. */
static _Alignas(4096) uint32_t table[1024U * 1024U];
static struct bcm2711_buffer table_buffer;
static struct bcm2711_v3d engine;
static struct bcm2711_v3d_space space;

/* The flushes, their answer, and whether a withdrawal waits for one. */
static unsigned flushes;
static int flush_error;
static int unflushed;

static unsigned check_count;

static void start(void);
static unsigned runs_taken(void);
static struct bcm2711_native_storage *take(int wanted);
static void give(struct bcm2711_native_storage *storage);
static void test_views(int batch);
static void test_snapshots(int batch);
static void test_failed_flush(void);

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

/* Takes a run back; its translation must have been flushed. */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	unsigned index;

	index = (unsigned)((run->paddr - 0x100000U) / RUN_BYTES);
	CHECK(index < RUNS && taken[index]);
	CHECK(!unflushed);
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

/* What the renderer tells the pool's report is not read here. */
void
bcm2711_buffer_pool_snapshots(
	uint64_t bytes)
{
	(void)bytes;
}

/* The translations: only the withdrawals matter. */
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
	unflushed = 1;
	return 0;
}

/* The flush. */
int
bcm2711_v3d_hardware_pages_sync(
	struct bcm2711_v3d *native,
	uint32_t address,
	uint64_t bytes)
{
	(void)native;
	(void)address;
	(void)bytes;
	flushes++;
	if (flush_error != 0)
		return flush_error;
	unflushed = 0;
	return 0;
}

/* The kernel's heap, log, locks and cache. */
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
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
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
	/* Each outside a batch and inside one. */
	test_views(0);
	test_views(1);
	test_snapshots(0);
	test_snapshots(1);
	test_failed_flush();

	/* Succeeded: no case failed. */
	printf("PASS (%u checks)\n", check_count);
	return 0;
}

/* Readies a machine with every run free and an empty space. */
static void
start(void)
{
	memset(taken, 0, sizeof(taken));
	memset(&engine, 0, sizeof(engine));
	memset(&space, 0, sizeof(space));
	table_buffer.address = table;
	engine.hardware.pages = &table_buffer;
	engine.hardware.ready = true;
	engine.hardware.physical_bits = 36;
	space.native = &engine;
	space.cache_limit = BCM2711_NATIVE_CACHE_BYTES;
	space.snapshot_limit = BCM2711_NATIVE_SNAPSHOT_BYTES;
	flushes = 0;
	flush_error = 0;
	unflushed = 0;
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

/* Asks for a storage of a whole run, of a size no idle view has, and checks the answer. */
static struct bcm2711_native_storage *
take(
	int wanted)
{
	struct bcm2711_native_storage *storage;
	int error;

	error = bcm2711_native_storage_create(&space, RUN_BYTES, &storage);
	CHECK(error == wanted);
	CHECK((storage != NULL) == (wanted == 0));
	return storage;
}

/* Lets a storage go, as after its job. */
static void
give(
	struct bcm2711_native_storage *storage)
{
	int error;

	error = bcm2711_native_storage_release(&space, &storage, true);
	CHECK(error == 0);
}

/* Fills the machine with idle views of another size; the next storage has one of their runs. */
static void
test_views(
	int batch)
{
	struct bcm2711_native_storage *small[RUNS];
	struct bcm2711_native_storage *large[RUNS + 1U];
	unsigned index;
	int error;

	start();
	for (index = 0; index < RUNS; index++) {
		error = bcm2711_native_storage_create(&space, 8192U, &small[index]);
		CHECK(error == 0);
	}
	for (index = 0; index < RUNS; index++)
		give(small[index]);
	CHECK(runs_taken() == RUNS);
	CHECK(space.cache_bytes != 0);

	/* The first gives every idle view back with one flush; the machine then has room for the rest. */
	if (batch) {
		error = bcm2711_v3d_memory_begin(&space);
		CHECK(error == 0);
	}
	flushes = 0;
	large[0] = take(0);
	CHECK(space.cache_bytes == 0);
	CHECK(space.deferred == (batch != 0));
	CHECK(flushes == (batch ? 1U : 2U));
	CHECK(runs_taken() == 1U);
	for (index = 1; index < RUNS; index++)
		large[index] = take(0);

	/* With nothing idle the shortage is the answer. */
	flushes = 0;
	(void)take(ENOMEM);
	CHECK(flushes == 0);
	if (batch) {
		error = bcm2711_v3d_memory_end(&space);
		CHECK(error == 0);
	}

	/* Everything returns. */
	for (index = 0; index < RUNS; index++)
		give(large[index]);
	error = bcm2711_native_storage_drain(&space);
	CHECK(error == 0);
	CHECK(runs_taken() == 0);
	CHECK(space.views == NULL);
}

/* Two snapshots, one of them in use: only the other's pixels and source return. */
static void
test_snapshots(
	int batch)
{
	static uint32_t raster[2][64U * 64U];
	struct bcm2711_native_snapshot *held;
	struct bcm2711_native_snapshot *idle;
	struct bcm2711_native_storage *storage;
	struct bcm2711_buffer *source[2];
	unsigned index;
	int error;

	/* Two sources and their converted pixels fill the machine; the idle one's source is let go. */
	start();
	for (index = 0; index < 2U; index++) {
		error = bcm2711_buffer_create(sizeof(raster[0]), 0, 4096U, &source[index]);
		CHECK(error == 0);
	}
	error = bcm2711_native_snapshot_get(&space, source[0], 0, 64U, 64U, 256U, raster[0], sizeof(raster[0]), true, &held);
	CHECK(error == 0);
	error = bcm2711_native_snapshot_get(&space, source[1], 0, 64U, 64U, 256U, raster[1], sizeof(raster[1]), true, &idle);
	CHECK(error == 0);
	bcm2711_native_snapshot_put(idle);
	bcm2711_buffer_release(source[1]);
	CHECK(runs_taken() == RUNS);

	/* The storage takes one of the two runs that return; the snapshot in use stays. */
	if (batch) {
		error = bcm2711_v3d_memory_begin(&space);
		CHECK(error == 0);
	}
	storage = take(0);
	CHECK(runs_taken() == 3U);
	CHECK(space.snapshots == held && held->next == NULL && held->users == 1U);
	if (batch) {
		error = bcm2711_v3d_memory_end(&space);
		CHECK(error == 0);
	}

	/* Everything returns. */
	give(storage);
	bcm2711_native_snapshot_put(held);
	bcm2711_buffer_release(source[0]);
	error = bcm2711_native_storage_drain(&space);
	CHECK(error == 0);
	CHECK(runs_taken() == 0);
	CHECK(space.snapshot_bytes == 0);
}

/* A flush that fails inside a batch: its error is the answer, no run returns, and the caller's end fails too. */
static void
test_failed_flush(void)
{
	struct bcm2711_native_storage *small[RUNS];
	unsigned index;
	int error;

	start();
	for (index = 0; index < RUNS; index++) {
		error = bcm2711_native_storage_create(&space, 8192U, &small[index]);
		CHECK(error == 0);
	}
	for (index = 0; index < RUNS; index++)
		give(small[index]);
	error = bcm2711_v3d_memory_begin(&space);
	CHECK(error == 0);
	flush_error = EIO;
	(void)take(EIO);
	CHECK(runs_taken() == RUNS);
	error = bcm2711_v3d_memory_end(&space);
	CHECK(error == EINVAL);

	/* Recovery then has them back. */
	flush_error = 0;
	error = bcm2711_v3d_memory_recover(&space);
	CHECK(error == 0);
	CHECK(runs_taken() == 0);
}

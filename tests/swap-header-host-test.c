/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the swap header in src/kern/vm/swap-header.c and for
 * the reason src/kern/vm/swap-source.c gives when it refuses a raw
 * partition (BUG-877): a partition that mkfs has cleared is "no header",
 * a header with the magic but wrong values is "bad header", and the errno
 * is EINVAL for both.
 *
 * It also checks what swap_can_store() of src/kern/vm/swap.c answers: only
 * an active source with a free slot counts.  SWAP_TEST_SOURCE names another
 * copy of swap.c (the mutation check uses it).
 *
 * clang -std=c11 -O1 -g -Wall -Wextra -Werror -ffunction-sections \
 *    -fdata-sections -Iinclude -Isrc -I. -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT \
 *    -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L \
 *    -include time.h -fsanitize=address,undefined \
 *    tests/swap-header-host-test.c -Wl,--gc-sections -o <out> && <out>
 */

#include "../src/kern/vm/swap-header.c"
#include "../src/kern/vm/swap-source.c"
#ifdef SWAP_TEST_SOURCE
#include SWAP_TEST_SOURCE
#else
#include "../src/kern/vm/swap.c"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* Host stubs for what the raw preparation calls. */
struct fixture_disk {
	struct disk disk;
	uint8_t first_page[SWAP_PAGE_SIZE];
	int read_error;
	int open_count;
	int close_count;
	int claim_count;
	int release_count;
};

int
disk_open(
	struct disk *disk)
{
	((struct fixture_disk *)disk)->open_count++;
	return 0;
}

void
disk_close(
	struct disk *disk)
{
	((struct fixture_disk *)disk)->close_count++;
}

void
disk_ref(
	struct disk *disk)
{
	(void)disk;
}

int
disk_read_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data)
{
	struct fixture_disk *fixture;

	(void)block;
	(void)count;
	fixture = (struct fixture_disk *)disk;
	if (fixture->read_error != 0)
		return fixture->read_error;
	memcpy(data, fixture->first_page, SWAP_PAGE_SIZE);
	return 0;
}

int
backing_claim_prepare_disk(
	struct disk *disk,
	uint64_t first,
	uint64_t count,
	enum backing_claim_owner kind,
	struct backing_claim **claim)
{
	(void)first;
	(void)count;
	(void)kind;
	((struct fixture_disk *)disk)->claim_count++;
	*claim = (struct backing_claim *)disk;
	return 0;
}

void
backing_claim_release(
	struct backing_claim *claim)
{
	((struct fixture_disk *)claim)->release_count++;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* Never reached: the raw swap operations are only linked in. */
int
bio_flush_device(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_write_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	(void)disk;
	(void)block;
	(void)count;
	(void)data;
	return EIO;
}

void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

void
inode_release(
	struct inode *inode)
{
	(void)inode;
}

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

/* Builds a version-two header for a backing of the given size. */
static void
build_v2(
	uint8_t *page,
	uint64_t backing_bytes,
	const char *label)
{
	uint64_t slots;
	uint32_t checksum;
	unsigned i;

	memset(page, 0, SWAP_PAGE_SIZE);
	memcpy(page, "ZEDSWAP2", 8U);
	slots = backing_bytes / SWAP_PAGE_SIZE - 1U;
	page[8] = 2U;
	page[10] = KERN_SWAP_HEADER_SIZE;
	page[12] = SWAP_PAGE_SIZE & 0xffU;
	page[13] = (SWAP_PAGE_SIZE >> 8) & 0xffU;
	for (i = 0; i < 8U; i++) {
		page[16U + i] = (uint8_t)(backing_bytes >> (8U * i));
		page[24U + i] = (uint8_t)(slots >> (8U * i));
	}
	memcpy(page + 40U, label, strlen(label));
	checksum = swap_header_checksum(page);
	for (i = 0; i < 4U; i++)
		page[60U + i] = (uint8_t)(checksum >> (8U * i));
}

/* Builds a version-one header: its backing is a fixed size. */
static void
build_v1(
	uint8_t *page,
	uint64_t backing_bytes)
{
	uint32_t checksum;
	uint32_t slots;
	unsigned i;

	memset(page, 0, SWAP_PAGE_SIZE);
	memcpy(page, "ZEDSWAP1", 8U);
	slots = (uint32_t)(backing_bytes / SWAP_PAGE_SIZE - 1U);
	page[8] = 1U;
	page[12] = KERN_SWAP_HEADER_SIZE;
	page[16] = SWAP_PAGE_SIZE & 0xffU;
	page[17] = (SWAP_PAGE_SIZE >> 8) & 0xffU;
	for (i = 0; i < 4U; i++) {
		page[20U + i] = (uint8_t)((uint32_t)backing_bytes >> (8U * i));
		page[24U + i] = (uint8_t)(slots >> (8U * i));
	}
	checksum = swap_header_checksum(page);
	for (i = 0; i < 4U; i++)
		page[28U + i] = (uint8_t)(checksum >> (8U * i));
}

/* Prepares a fixture partition of the given size and reports the reason. */
static int
prepare(
	struct fixture_disk *fixture,
	uint64_t bytes,
	enum kern_swap_raw_reject *reason)
{
	struct kern_swap_source source;
	int error;

	memset(&fixture->disk, 0, sizeof(fixture->disk));
	fixture->disk.d_flags = DISK_PARTITION;
	fixture->disk.d_block_size = 512U;
	fixture->disk.d_block_count = bytes / 512U;
	fixture->open_count = fixture->close_count = 0;
	fixture->claim_count = fixture->release_count = 0;
	kern_swap_source_init(&source);
	*reason = KERN_SWAP_RAW_OK;
	error = kern_swap_source_prepare_raw(&fixture->disk, 0, &source, reason);
	if (error == 0)
		kern_swap_source_destroy(&source);
	return error;
}

/* Sets one source of a backend to a state with some free slots. */
static void
set_source(
	struct swap_backend *backend,
	unsigned id,
	enum swap_source_state state,
	uint32_t free_slots)
{
	backend->source[id].state = state;
	backend->source[id].free_slots = free_slots;
}

/* Checks when a page could be written to swap. */
static void
check_can_store(void)
{
	static struct swap_backend backend;

	/* Without a system backend nothing can be written. */
	system_backend = NULL;
	CHECK(swap_can_store() == 0);

	/* An active source with a free slot takes a page. */
	system_backend = &backend;
	backend.enabled = 1;
	backend.free_slots = 3;
	set_source(&backend, 0, SWAP_SOURCE_STATE_ACTIVE, 3);
	CHECK(swap_can_store() == 1);

	/* A full active source does not. */
	backend.free_slots = 0;
	set_source(&backend, 0, SWAP_SOURCE_STATE_ACTIVE, 0);
	CHECK(swap_can_store() == 0);

	/* The free slots of a source being removed count in the total only. */
	backend.free_slots = 5;
	set_source(&backend, 0, SWAP_SOURCE_STATE_DRAINING, 5);
	CHECK(swap_can_store() == 0);

	/* A second source that is active and has room is found. */
	set_source(&backend, 1, SWAP_SOURCE_STATE_ACTIVE, 1);
	CHECK(swap_can_store() == 1);

	/* A backend that is not enabled, or is shutting down, takes nothing. */
	backend.enabled = 0;
	CHECK(swap_can_store() == 0);
	backend.enabled = 1;
	backend.shutting_down = 1;
	CHECK(swap_can_store() == 0);
	system_backend = NULL;
}

int
main(void)
{
	static struct fixture_disk fixture;
	struct swap_header_info info;
	uint8_t page[SWAP_PAGE_SIZE];
	uint8_t big[65536];
	enum kern_swap_raw_reject reason;
	uint64_t eight_mib;
	int error;
	unsigned i;

	eight_mib = 8ULL * 1024U * 1024U;

	/* A page of zeros, as mkfs leaves the start of the partition. */
	memset(page, 0, sizeof(page));
	CHECK(swap_header_parse(page, eight_mib, &info) == EINVAL);

	/* A 64 KiB region of what a filesystem writes: no zedBSD magic. */
	for (i = 0; i < sizeof(big); i++)
		big[i] = (uint8_t)(i * 7U + 1U);
	memcpy(big + 1372U, "\x19\x01\x54\x19", 4U);
	CHECK(swap_header_parse(big, eight_mib, &info) == EINVAL);

	/* A valid version-two header. */
	build_v2(page, eight_mib, "scratch");
	memset(&info, 0, sizeof(info));
	CHECK(swap_header_parse(page, eight_mib, &info) == 0);
	CHECK(info.version == 2U);
	CHECK(info.slot_count == eight_mib / SWAP_PAGE_SIZE - 1U);
	CHECK(strcmp(info.label, "scratch") == 0);

	/* A valid header for another size is refused. */
	CHECK(swap_header_parse(page, eight_mib * 2U, &info) == EINVAL);

	/* A damaged checksum is refused. */
	page[60] ^= 1U;
	CHECK(swap_header_parse(page, eight_mib, &info) == EINVAL);

	/* A valid version-one header, on its fixed size. */
	build_v1(page, KERN_SWAP_FILE_MIN_BYTES);
	CHECK(swap_header_parse(page, KERN_SWAP_FILE_MIN_BYTES, &info) == 0);
	CHECK(info.version == 1U);

	/* The raw preparation of a valid partition. */
	build_v2(fixture.first_page, eight_mib, "scratch");
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == 0);
	CHECK(reason == KERN_SWAP_RAW_OK);
	CHECK(fixture.claim_count == 1 && fixture.release_count == 1);
	CHECK(fixture.open_count == 1 && fixture.close_count == 1);

	/* A cleared partition has no header; the errno is the same EINVAL. */
	memset(fixture.first_page, 0, sizeof(fixture.first_page));
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == EINVAL);
	CHECK(reason == KERN_SWAP_RAW_NO_HEADER);
	CHECK(fixture.claim_count == 1 && fixture.release_count == 1);
	CHECK(fixture.open_count == 1 && fixture.close_count == 1);

	/* A filesystem's first page is no header either. */
	memcpy(fixture.first_page, big, SWAP_PAGE_SIZE);
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == EINVAL);
	CHECK(reason == KERN_SWAP_RAW_NO_HEADER);

	/* The magic with a damaged checksum is a bad header. */
	build_v2(fixture.first_page, eight_mib, "scratch");
	fixture.first_page[60] ^= 1U;
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == EINVAL);
	CHECK(reason == KERN_SWAP_RAW_BAD_HEADER);

	/* The magic of a valid header for another size is a bad header. */
	build_v2(fixture.first_page, eight_mib * 2U, "scratch");
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == EINVAL);
	CHECK(reason == KERN_SWAP_RAW_BAD_HEADER);

	/* A partition that is not a partition has no reason of its own. */
	build_v2(fixture.first_page, eight_mib, "scratch");
	memset(&fixture.disk, 0, sizeof(fixture.disk));
	fixture.disk.d_flags = 0;
	fixture.disk.d_block_size = 512U;
	fixture.disk.d_block_count = eight_mib / 512U;
	{
		struct kern_swap_source source;

		kern_swap_source_init(&source);
		reason = KERN_SWAP_RAW_OK;
		error = kern_swap_source_prepare_raw(&fixture.disk, 0, &source,
		    &reason);
		CHECK(error == EINVAL);
		CHECK(reason == KERN_SWAP_RAW_OTHER);
	}

	/* A read failure keeps its errno and is not a header reason. */
	fixture.read_error = EIO;
	error = prepare(&fixture, eight_mib, &reason);
	CHECK(error == EIO);
	CHECK(reason == KERN_SWAP_RAW_OTHER);
	CHECK(fixture.claim_count == 1 && fixture.release_count == 1);
	fixture.read_error = 0;

	/* A NULL reason is accepted and the errno is unchanged. */
	memset(fixture.first_page, 0, sizeof(fixture.first_page));
	{
		struct kern_swap_source source;

		kern_swap_source_init(&source);
		memset(&fixture.disk, 0, sizeof(fixture.disk));
		fixture.disk.d_flags = DISK_PARTITION;
		fixture.disk.d_block_size = 512U;
		fixture.disk.d_block_count = eight_mib / 512U;
		error = kern_swap_source_prepare_raw(&fixture.disk, 0, &source,
		    NULL);
		CHECK(error == EINVAL);
	}

	check_can_store();

	if (failures != 0) {
		fprintf(stderr, "FAIL: %d checks\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

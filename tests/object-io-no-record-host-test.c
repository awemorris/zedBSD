/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs vm_object_io_write_pages() on the host with no memory for a request
 * record: it has to answer EOPNOTSUPP, which sends the pages to the file's
 * write, before any byte moves, and to end the ordered run the mapping noted
 * with that error.
 *
 * Build and run from the top of the tree:
 *   sh tests/object-io-no-record-host-test.sh
 *
 * The last line is "object-io-no-record-host-test: PASS".
 */

#ifdef OBJECT_IO_TEST_SOURCE
#include OBJECT_IO_TEST_SOURCE
#else
#include "../src/kern/vm/object-io.c"
#endif

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

static unsigned maps;
static unsigned ends;
static int ended_error;
static unsigned fallbacks;
static unsigned allocations;

static int test_data_map(struct inode *inode, off_t offset, uint64_t length, unsigned how,
    const struct io_context *context, struct inode_data_extent *extent);
static void test_data_written(struct inode *inode, const struct inode_data_extent *extent, int error);
static ssize_t test_fallback(void *argument, off_t offset, const void *buffer, size_t length);

static const struct inode_ops test_ops = {
	.data_map = test_data_map,
	.data_written = test_data_written
};

int
main(void)
{
	static struct disk disk;
	static struct mount mount;
	static struct inode inode;
	static struct vm_object_page *pages[64];
	int error;

	disk.d_block_size = 512;
	disk.d_max_transfer_blocks = 128;
	mount.m_disk = &disk;
	inode.i_op = &test_ops;
	inode.i_mount = &mount;

	/* Two pages, and 64 pages that would take several records. */
	error = vm_object_io_write_pages(&inode, 0, pages, 2, 2U * PAGE_SIZE, NULL, test_fallback, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(maps == 1U && ends == 1U && ended_error == EOPNOTSUPP && fallbacks == 0U);
	CHECK(allocations == 1U);

	maps = 0;
	ends = 0;
	allocations = 0;
	error = vm_object_io_write_pages(&inode, 0, pages, 64, 64U * PAGE_SIZE, NULL, test_fallback, NULL);
	CHECK(error == EOPNOTSUPP);
	CHECK(maps == 1U && ends == 1U && ended_error == EOPNOTSUPP && fallbacks == 0U);
	CHECK(allocations == 2U);

	/* Succeeded: every check held. */
	printf("object-io-no-record-host-test: PASS\n");
	return 0;
}

/* The heap gives nothing. */
void *
kern_malloc(
	size_t size)
{
	(void)size;
	allocations++;
	return NULL;
}

void
kern_free(
	void *pointer)
{
	CHECK(pointer == NULL);
}

unsigned
disk_transfer_pages_limit(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

/* Maps what is asked for as one run a commit waits for. */
static int
test_data_map(
	struct inode *inode,
	off_t offset,
	uint64_t length,
	unsigned how,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	(void)inode;
	(void)context;
	CHECK(how == INODE_DATA_WRITEBACK);
	maps++;
	extent->offset = offset;
	extent->length = length;
	extent->sector = 64;
	extent->kind = INODE_DATA_MAPPED;
	extent->flags = INODE_DATA_ORDERED;
	return 0;
}

static void
test_data_written(
	struct inode *inode,
	const struct inode_data_extent *extent,
	int error)
{
	(void)inode;
	(void)extent;
	ends++;
	ended_error = error;
}

static ssize_t
test_fallback(
	void *argument,
	off_t offset,
	const void *buffer,
	size_t length)
{
	(void)argument;
	(void)offset;
	(void)buffer;
	fallbacks++;
	return (ssize_t)length;
}

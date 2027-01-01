/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the reservation of room for a page of a tmpfs file, and the writes,
 * truncations and release that meet a reservation, on the host.
 *
 * The kernel sources src/kern/tmpfs/tmpfs-pages.c and tmpfs.c are included
 * into this file.  Physical memory is a set of host pages that remembers
 * which allocator took each one, and the commit limit is a count.  The
 * mount and its files are laid out by hand.
 *
 * It checks that:
 *   - a reservation charges one page and takes no frame, and a page with
 *     data or a reservation is not charged again;
 *   - a full mount, a full ceiling, a refused commit or a missing table page
 *     leave nothing charged;
 *   - a write of a reserved page succeeds on a full mount and charges
 *     nothing more, and a write of any other hole still stops there;
 *   - a write that runs short of room or frames gives back what it took;
 *   - a truncation and the release of the inode give back the charges of
 *     data pages and reservations alike;
 *   - after every case the charges count the data pages and reservations.
 *
 * Build and run from the top of the tree:
 *   sh tests/tmpfs-store-reserve-host-test.sh
 *
 * The last line is "tmpfs-store-reserve-host-test: PASS".
 */

#include "../src/kern/tmpfs/tmpfs-pages.c"
#include "../src/kern/tmpfs/tmpfs.c"

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));
void *aligned_alloc(size_t, size_t);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d [%s]: %s\n", __FILE__,	\
			    __LINE__, case_name, #condition);		\
			exit(1);					\
		}							\
	} while (0)

/* The pages the memory stub can have out at once. */
#define TEST_SLOTS	64U

/* The two kinds of page: a table from kern_pmem, a frame from the VM. */
#define TEST_TABLE	1
#define TEST_FRAME	2

static const char *case_name;

/* The mount and two files on it. */
static struct tmpfs_state state;
static struct tmpfs_inode first;
static struct tmpfs_inode second;

/* The pages that are out, and which allocator took each. */
static void *slot_page[TEST_SLOTS];
static int slot_kind[TEST_SLOTS];

/* How many more tables or frames may be taken; negative for no limit. */
static int table_budget;
static int frame_budget;

/* The commit charged, and whether more is refused. */
static uint64_t committed;
static int commit_refused;

/* The bytes written and read back. */
static uint8_t source[4U * KERN_PAGE_SIZE];
static uint8_t sink[8U * KERN_PAGE_SIZE];

static void lay_out(const char *name, size_t limit);
static void size_file(struct tmpfs_inode *file, off_t size);
static int reserve(struct tmpfs_inode *file, uint64_t index);
static ssize_t write_pages(struct tmpfs_inode *file, uint64_t index, size_t pages);
static void read_pages(struct tmpfs_inode *file, size_t pages);
static unsigned live(int kind);
static void check_books(size_t charged);
static int all_bytes(const uint8_t *bytes, size_t length, uint8_t value);
static int take_slot(int kind, struct kern_pmem *run);
static void give_slot(int kind, struct kern_pmem *run);
static void test_reserve(void);
static void test_reserve_twice(void);
static void test_reserve_full(void);
static void test_write_back_full(void);
static void test_write_mixed(void);
static void test_write_mixed_full(void);
static void test_write_hole_first(void);
static void test_write_no_frame(void);
static void test_no_table(void);
static void test_truncate(void);
static void test_reclaim(void);
static void test_bounds(void);

int
main(void)
{
	/* What a reservation takes. */
	test_reserve();
	test_reserve_twice();
	test_reserve_full();

	/* How a write uses reservations. */
	test_write_back_full();
	test_write_mixed();
	test_write_mixed_full();
	test_write_hole_first();
	test_write_no_frame();

	/* How a reservation fails and goes away. */
	test_no_table();
	test_truncate();
	test_reclaim();
	test_bounds();

	/* Succeeded: every check held. */
	printf("tmpfs-store-reserve-host-test: PASS\n");
	return 0;
}

/* Lays out an empty mount of a number of pages with two empty files. */
static void
lay_out(
	const char *name,
	size_t limit)
{
	unsigned index;

	case_name = name;

	/* Nothing of an earlier case stays out. */
	for (index = 0; index < TEST_SLOTS; index++) {
		free(slot_page[index]);
		slot_page[index] = NULL;
		slot_kind[index] = 0;
	}

	/* The mount, its quota and the ceiling all mounts share. */
	kern_memset(&state, 0, sizeof(state));
	state.max_bytes = (uint64_t)limit * KERN_PAGE_SIZE;
	state.used_nodes = 2;
	tmpfs_nodes_in_use = 2;
	tmpfs_data_limit_value = 1000;
	tmpfs_data_in_use = 0;

	/* Two regular files of no size. */
	kern_memset(&first, 0, sizeof(first));
	first.inode.i_type = INODE_REG;
	first.inode.i_op = &tmpfs_inode_ops;
	first.inode.i_data = &first.node;
	first.node.state = &state;
	second = first;
	second.inode.i_data = &second.node;

	/* What the stubs do and hold. */
	kern_memset(source, 0x5a, sizeof(source));
	table_budget = -1;
	frame_budget = -1;
	committed = 0;
	commit_refused = 0;
}

/* Gives a file a size, all of it a hole, as a truncation that grows it does. */
static void
size_file(
	struct tmpfs_inode *file,
	off_t size)
{
	int error;

	error = tmpfs_truncate(&file->inode, size);
	CHECK(error == 0);
}

/* Reserves the room of one page, as a store's fault does. */
static int
reserve(
	struct tmpfs_inode *file,
	uint64_t index)
{
	off_t offset;
	int error;

	offset = (off_t)(index * KERN_PAGE_SIZE);
	error = file->inode.i_op->store_reserve(&file->inode, offset, KERN_PAGE_SIZE);
	return error;
}

/* Writes whole pages of a pattern from a page number on. */
static ssize_t
write_pages(
	struct tmpfs_inode *file,
	uint64_t index,
	size_t pages)
{
	off_t offset;
	ssize_t written;

	offset = (off_t)(index * KERN_PAGE_SIZE);
	written = tmpfs_write_at(&file->inode, source, pages * KERN_PAGE_SIZE, offset, 0);
	return written;
}

/* Reads the first pages of a file into the sink. */
static void
read_pages(
	struct tmpfs_inode *file,
	size_t pages)
{
	struct file open_file;
	ssize_t count;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = &file->inode;
	kern_memset(sink, 0xee, sizeof(sink));
	count = tmpfs_pread(&open_file, sink, pages * KERN_PAGE_SIZE, 0);
	CHECK(count == (ssize_t)(pages * KERN_PAGE_SIZE));
}

/* The pages of one kind that are out. */
static unsigned
live(
	int kind)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < TEST_SLOTS; index++) {
		if (slot_kind[index] == kind)
			count++;
	}

	return count;
}

/*
 * Checks that the quota, the ceiling and the commit all count the same pages,
 * that they are the data pages and reservations of the two files, and that
 * the frames out are the data pages.
 */
static void
check_books(
	size_t charged)
{
	size_t data;
	size_t reserved;
	unsigned frames;

	data = first.node.pages.count + second.node.pages.count;
	reserved = first.node.pages.reserved + second.node.pages.reserved;
	frames = live(TEST_FRAME);

	CHECK(state.used_bytes == (uint64_t)charged * KERN_PAGE_SIZE);
	CHECK(tmpfs_data_in_use == charged);
	CHECK(committed == (uint64_t)charged * KERN_PAGE_SIZE);
	CHECK(data + reserved == charged);
	CHECK(frames == data);
}

/* Reports whether every byte of a range has a value. */
static int
all_bytes(
	const uint8_t *bytes,
	size_t length,
	uint8_t value)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (bytes[index] != value)
			return 0;
	}

	return 1;
}

/* A reservation charges the page and takes no frame. */
static void
test_reserve(void)
{
	struct stat status;
	void *data;

	lay_out("reserve", 16);
	size_file(&first, 4 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 1) == 0);
	check_books(1);
	CHECK(live(TEST_FRAME) == 0);
	CHECK(tmpfs_pages_reserved(&first.node.pages, 1) == 1);
	CHECK(tmpfs_pages_reserved(&first.node.pages, 0) == 0);

	/* The page reads as a hole and is not part of the file's blocks. */
	data = tmpfs_pages_lookup(&first.node.pages, 1);
	CHECK(data == NULL);
	CHECK(tmpfs_getattr(&first.inode, &status) == 0);
	CHECK(status.st_blocks == 0);
	read_pages(&first, 4);
	CHECK(all_bytes(sink, 4 * KERN_PAGE_SIZE, 0));
}

/* A page that has its room is not charged again. */
static void
test_reserve_twice(void)
{
	lay_out("reserve-twice", 16);
	size_file(&first, 4 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 1) == 0);
	CHECK(reserve(&first, 1) == 0);
	check_books(1);

	/* So is a page with data. */
	CHECK(write_pages(&first, 2, 1) == KERN_PAGE_SIZE);
	check_books(2);
	CHECK(reserve(&first, 2) == 0);
	check_books(2);
	CHECK(first.node.pages.reserved == 1);
}

/* A reservation that finds no room takes nothing. */
static void
test_reserve_full(void)
{
	lay_out("reserve-full", 2);
	size_file(&first, 4 * KERN_PAGE_SIZE);
	size_file(&second, 4 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&second, 0) == 0);
	CHECK(reserve(&second, 1) == ENOSPC);
	check_books(2);

	/* Room that a truncation frees can be reserved. */
	size_file(&first, 0);
	check_books(1);
	CHECK(reserve(&second, 1) == 0);
	check_books(2);

	/* The ceiling all mounts share refuses the same way. */
	lay_out("reserve-full-ceiling", 16);
	size_file(&first, 4 * KERN_PAGE_SIZE);
	tmpfs_data_limit_value = 1;
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 1) == ENOSPC);
	check_books(1);

	/* So does the commit limit. */
	lay_out("reserve-full-commit", 16);
	size_file(&first, 4 * KERN_PAGE_SIZE);
	commit_refused = 1;
	CHECK(reserve(&first, 0) == ENOSPC);
	check_books(0);
}

/* The write-back of reserved pages succeeds on a full mount. */
static void
test_write_back_full(void)
{
	lay_out("write-back-full", 2);
	size_file(&first, 2 * KERN_PAGE_SIZE);
	size_file(&second, KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 1) == 0);

	/* The mount is full: a hole nobody reserved takes nothing. */
	CHECK(write_pages(&second, 0, 1) == -ENOSPC);
	check_books(2);

	CHECK(write_pages(&first, 0, 2) == 2 * KERN_PAGE_SIZE);
	check_books(2);
	CHECK(first.node.pages.count == 2);
	CHECK(first.node.pages.reserved == 0);
	read_pages(&first, 2);
	CHECK(all_bytes(sink, 2 * KERN_PAGE_SIZE, 0x5a));
}

/* One write fills reserved pages and an unreserved one between them. */
static void
test_write_mixed(void)
{
	lay_out("write-mixed", 3);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 2) == 0);
	CHECK(write_pages(&first, 0, 3) == 3 * KERN_PAGE_SIZE);
	check_books(3);
	CHECK(first.node.pages.count == 3);
	CHECK(first.node.pages.reserved == 0);
}

/* With no room left over, the write stops at the unreserved page. */
static void
test_write_mixed_full(void)
{
	lay_out("write-mixed-full", 2);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 2) == 0);
	CHECK(write_pages(&first, 0, 3) == KERN_PAGE_SIZE);
	check_books(2);
	CHECK(live(TEST_FRAME) == 1);
	CHECK(first.node.pages.count == 1);
	CHECK(first.node.pages.reserved == 1);

	/* The reserved page after it still takes its write. */
	CHECK(write_pages(&first, 2, 1) == KERN_PAGE_SIZE);
	check_books(2);
}

/* A write that starts at an unreserved hole of a full mount writes nothing. */
static void
test_write_hole_first(void)
{
	lay_out("write-hole-first", 2);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 1) == 0);
	CHECK(reserve(&first, 2) == 0);
	CHECK(write_pages(&first, 0, 3) == -ENOSPC);
	check_books(2);
	CHECK(live(TEST_FRAME) == 0);
	CHECK(first.node.pages.reserved == 2);

	/* With room over but none reserved, the write is as short as the room. */
	lay_out("write-short", 2);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(write_pages(&first, 0, 3) == 2 * KERN_PAGE_SIZE);
	check_books(2);
}

/* A write that runs out of frames keeps the reservations it did not use. */
static void
test_write_no_frame(void)
{
	lay_out("write-no-frame", 8);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 1) == 0);
	CHECK(reserve(&first, 2) == 0);
	frame_budget = 1;
	CHECK(write_pages(&first, 0, 3) == KERN_PAGE_SIZE);
	check_books(3);
	CHECK(first.node.pages.count == 1);
	CHECK(first.node.pages.reserved == 2);

	/* With no frame at all the write reports memory. */
	CHECK(write_pages(&first, 1, 2) == -ENOMEM);
	check_books(3);

	/* The charge made for a frame that never came goes back. */
	lay_out("write-no-frame-charged", 8);
	size_file(&first, 3 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	frame_budget = 1;
	CHECK(write_pages(&first, 0, 2) == KERN_PAGE_SIZE);
	check_books(1);
}

/* A reservation whose table page cannot be taken charges nothing. */
static void
test_no_table(void)
{
	lay_out("no-table", 16);
	size_file(&first, 700 * KERN_PAGE_SIZE);
	table_budget = 0;
	CHECK(reserve(&first, 0) == ENOMEM);
	check_books(0);

	/* Nor when a lower table of a taller tree cannot be taken. */
	table_budget = -1;
	CHECK(reserve(&first, 0) == 0);
	table_budget = 1;
	CHECK(reserve(&first, 600) == ENOMEM);
	check_books(1);
	table_budget = -1;
	CHECK(reserve(&first, 600) == 0);
	check_books(2);
	size_file(&first, 0);
	check_books(0);
	CHECK(live(TEST_TABLE) == 0);
}

/* A truncation gives back what it removes, and the rest reads as before. */
static void
test_truncate(void)
{
	lay_out("truncate", 16);
	size_file(&first, 8 * KERN_PAGE_SIZE);
	CHECK(write_pages(&first, 0, 1) == KERN_PAGE_SIZE);
	CHECK(write_pages(&first, 3, 1) == KERN_PAGE_SIZE);
	CHECK(reserve(&first, 1) == 0);
	CHECK(reserve(&first, 4) == 0);
	CHECK(reserve(&first, 5) == 0);
	check_books(5);

	/* A cut inside the reserved page keeps it. */
	size_file(&first, KERN_PAGE_SIZE + 100);
	check_books(2);
	CHECK(tmpfs_pages_reserved(&first.node.pages, 1) == 1);
	size_file(&first, 8 * KERN_PAGE_SIZE);
	check_books(2);
	read_pages(&first, 8);
	CHECK(all_bytes(sink, KERN_PAGE_SIZE, 0x5a));
	CHECK(all_bytes(sink + KERN_PAGE_SIZE, 7 * KERN_PAGE_SIZE, 0));

	/* A cut inside a data page zeroes its tail. */
	size_file(&first, 100);
	check_books(1);
	size_file(&first, 2 * KERN_PAGE_SIZE);
	read_pages(&first, 2);
	CHECK(all_bytes(sink, 100, 0x5a));
	CHECK(all_bytes(sink + 100, 2 * KERN_PAGE_SIZE - 100, 0));
}

/* The release of an inode gives back the charges of its reservations. */
static void
test_reclaim(void)
{
	lay_out("reclaim", 16);
	size_file(&first, 700 * KERN_PAGE_SIZE);
	CHECK(reserve(&first, 0) == 0);
	CHECK(reserve(&first, 1) == 0);
	CHECK(reserve(&first, 600) == 0);
	check_books(3);
	tmpfs_reclaim(&first.inode);
	check_books(0);
	CHECK(live(TEST_TABLE) == 0);
}

/* Only a page of the file, named by its start, is reserved. */
static void
test_bounds(void)
{
	const struct inode_ops *operations;

	lay_out("bounds", 16);
	size_file(&first, 2 * KERN_PAGE_SIZE);
	operations = first.inode.i_op;
	CHECK(reserve(&first, 2) == ENXIO);
	CHECK(reserve(&first, 3) == ENXIO);
	CHECK(operations->store_reserve(&first.inode, -(off_t)KERN_PAGE_SIZE, KERN_PAGE_SIZE) == EINVAL);
	CHECK(operations->store_reserve(&first.inode, 100, KERN_PAGE_SIZE) == EINVAL);
	CHECK(operations->store_reserve(&first.inode, 0, 0) == EINVAL);
	CHECK(operations->store_reserve(&first.inode, 0, KERN_PAGE_SIZE + 1U) == EINVAL);
	check_books(0);

	/* The last page of a file that ends inside it. */
	size_file(&first, KERN_PAGE_SIZE + 100);
	CHECK(operations->store_reserve(&first.inode, KERN_PAGE_SIZE, 100) == 0);
	check_books(1);
}

/* Takes a host page for one of the two allocators, filled with noise. */
static int
take_slot(
	int kind,
	struct kern_pmem *run)
{
	unsigned index;

	for (index = 0; index < TEST_SLOTS; index++) {
		if (slot_kind[index] == 0)
			break;
	}

	CHECK(index < TEST_SLOTS);
	free(slot_page[index]);
	slot_page[index] = aligned_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE);
	CHECK(slot_page[index] != NULL);
	kern_memset(slot_page[index], 0xcc, KERN_PAGE_SIZE);
	slot_kind[index] = kind;
	run->paddr = (uintptr_t)slot_page[index];
	run->size = KERN_PAGE_SIZE;
	return 0;
}

/* Takes a page back, which has to go to the allocator that gave it. */
static void
give_slot(
	int kind,
	struct kern_pmem *run)
{
	unsigned index;

	for (index = 0; index < TEST_SLOTS; index++) {
		if (slot_kind[index] != 0 && (uintptr_t)slot_page[index] == (uintptr_t)run->paddr)
			break;
	}

	CHECK(index < TEST_SLOTS);
	CHECK(slot_kind[index] == kind);
	slot_kind[index] = 0;
	run->paddr = 0;
	run->size = 0;
}

int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	CHECK(size == KERN_PAGE_SIZE);
	CHECK(alignment == KERN_PAGE_SIZE);
	if (table_budget == 0)
		return ENOMEM;
	if (table_budget > 0)
		table_budget--;
	return take_slot(TEST_TABLE, run);
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	give_slot(TEST_TABLE, run);
	return 0;
}

int
kern_pmem_free_uncharged(
	struct kern_pmem *run)
{
	give_slot(TEST_FRAME, run);
	return 0;
}

void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	return (void *)(uintptr_t)address;
}

int
vm_reclaim_frame_private(
	struct kern_pmem *run)
{
	if (frame_budget == 0)
		return ENOMEM;
	if (frame_budget > 0)
		frame_budget--;
	return take_slot(TEST_FRAME, run);
}

int
vm_commit_reserve(
	size_t size)
{
	if (commit_refused)
		return ENOMEM;
	committed += size;
	return 0;
}

void
vm_commit_release(
	size_t size)
{
	CHECK(committed >= size);
	committed -= size;
}

void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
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
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

dev_t
mount_device_number(
	const struct mount *mountp)
{
	(void)mountp;
	return 0;
}

void
tmpfs_dir_table_take(
	struct tmpfs_dir *dir,
	struct kern_pmem *old)
{
	(void)dir;
	old->paddr = 0;
	old->size = 0;
}

void
tmpfs_dir_table_release(
	struct kern_pmem *run)
{
	CHECK(run->size == 0);
}

void
kern_free(
	void *pointer)
{
	CHECK(pointer == NULL);
}

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, message);
	exit(1);
}

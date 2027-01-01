/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the page cache's record of which pages of a file have storage, and
 * the reservation that takes it ahead of a store, on the host.
 *
 * The kernel sources src/kern/vm/object-fault.c and object-io.c are
 * included into this file.  The file system is a stub that answers
 * data_map() with the holes and blocks a case lays out, and refuses with the
 * error a case chooses; the object and its pages are laid out by hand.
 *
 * A second stub file system keeps its data in memory: it maps nothing and
 * only keeps room for a page ahead of its write.
 *
 * It checks that:
 *   - a read from the disk marks the pages over blocks and not those over
 *     holes, and a page read again is marked anew;
 *   - a fault reports with its hold whether a store can be written back, and
 *     a page of anonymous memory or of a file system that maps no data
 *     always can;
 *   - a reservation takes blocks under the inode's I/O lock, never past the
 *     end of file, and marks the pages the allocation covers whole;
 *   - a reservation reports why no storage could be taken, and changes
 *     nothing under a resize or a content change;
 *   - a store target holds one reference of the object and one of its write
 *     handle until it is released;
 *   - a page of a file system that keeps room ahead has no storage until the
 *     room is taken, and its refusal is reported and marks nothing;
 *   - a page is charged as dirty data by its first store through a mapping,
 *     once, and only on a volume the background writer serves.
 *
 * Build and run from the top of the tree:
 *   sh tests/vm-object-store-host-test.sh
 *
 * The last line is "vm-object-store-host-test: PASS".
 */

#include "../src/kern/vm/object-fault.c"
#include "../src/kern/vm/object-io.c"

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));
void *malloc(size_t);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d [%s]: %s\n", __FILE__,	\
			    __LINE__, case_name, #condition);		\
			exit(1);					\
		}							\
	} while (0)

/* The pages of the object, and the blocks of the volume the reservation cases use. */
#define TEST_PAGES	8U
#define TEST_BLOCK	(2U * PAGE_SIZE)

atomic_uint_t object_pages;

static const char *case_name;

/* The object, its file system and its resident pages. */
static struct vm_object object;
static struct inode inode;
static struct inode lower;
static struct inode_ops ops;
static struct inode_ops no_map_ops;
static struct inode_ops room_ops;
static struct mount volume;
static struct disk disk;
static struct file file;
static struct vm_object_page pages[TEST_PAGES];
static struct vm_object_page *resident[TEST_PAGES];
static char memory[TEST_PAGES * PAGE_SIZE];

/* What the volume answers a read with: nonzero for a page over a block. */
static int block_at[TEST_PAGES];

/* What an allocation does: its error, the run's offset skew and a forced length. */
static int allocate_error;
static off_t allocate_skew;
static int allocate_forced;
static uint64_t allocate_length;

/* What the volume was asked to allocate. */
static unsigned allocations;
static off_t asked_offset;
static uint64_t asked_length;

/* What keeping room ahead answers, and what it was asked. */
static int room_error;
static unsigned rooms;
static off_t room_offset;
static size_t room_length;

/* The file_io stub: its refusal, whether the content is another inode, and the balance. */
static int begin_error;
static int stacked;
static int io_locked;
static unsigned ends;

/* The locks' balance, and the references taken. */
static int locks_held;
static int object_refs;
static int file_refs;

static int test_data_map(struct inode *target, off_t offset, uint64_t length, unsigned how, const struct io_context *context, struct inode_data_extent *extent);
static int test_store_reserve(struct inode *target, off_t offset, size_t length);
static void lay_out(const char *name);
static void check_balance(void);
static unsigned backed_pages(void);
static int reserve(off_t offset);
static int fault(off_t offset, int *storable);
static void test_read_marks(void);
static void test_read_again(void);
static void test_fault_reports(void);
static void test_always(void);
static void test_reserve(void);
static void test_reserve_fill(void);
static void test_reserve_end(void);
static void test_reserve_inode_shorter(void);
static void test_reserve_errors(int error);
static void test_reserve_busy_file(void);
static void test_reserve_unsupported(void);
static void test_reserve_past(void);
static void test_reserve_resizing(unsigned flag);
static void test_reserve_short(void);
static void test_target(void);
static void test_reserve_room(void);
static void test_reserve_room_full(void);
static ssize_t test_fallback(void *argument, off_t offset, void *buffer, size_t length);
static void test_note(void);
static void test_note_nothing(void);

/* Whether the writer serves the volume, the budget it charges, and how many pages were charged. */
static int writer_live;
static struct writeback_budget budget;
static unsigned charges;

int
main(void)
{
	/* What a read from the disk records. */
	test_read_marks();
	test_read_again();

	/* What a fault reports with its hold. */
	test_fault_reports();
	test_always();

	/* What a reservation takes and records. */
	test_reserve();
	test_reserve_fill();
	test_reserve_end();
	test_reserve_inode_shorter();
	test_reserve_errors(ENOSPC);
	test_reserve_errors(EDQUOT);
	test_reserve_errors(EROFS);
	test_reserve_errors(ENOMEM);
	test_reserve_busy_file();
	test_reserve_unsupported();
	test_reserve_past();
	test_reserve_resizing(VM_OBJECT_RESIZING);
	test_reserve_resizing(VM_OBJECT_CONTENT);
	test_reserve_short();
	test_reserve_room();
	test_reserve_room_full();

	/* What a store target keeps. */
	test_target();

	/* What a store through a mapping is charged. */
	test_note();
	test_note_nothing();

	/* Succeeded: every check held. */
	printf("vm-object-store-host-test: PASS\n");
	return 0;
}

/* Lays out an object of eight resident, clean pages over a volume of holes. */
static void
lay_out(
	const char *name)
{
	unsigned index;

	case_name = name;

	/* The file system, whose data the page cache maps. */
	kern_memset(&ops, 0, sizeof(ops));
	kern_memset(&no_map_ops, 0, sizeof(no_map_ops));
	ops.data_map = test_data_map;
	kern_memset(&room_ops, 0, sizeof(room_ops));
	room_ops.store_reserve = test_store_reserve;
	kern_memset(&disk, 0, sizeof(disk));
	disk.d_block_size = 512;
	disk.d_max_transfer_blocks = 128;
	kern_memset(&volume, 0, sizeof(volume));
	volume.m_disk = &disk;
	kern_memset(&inode, 0, sizeof(inode));
	kern_memset(&lower, 0, sizeof(lower));
	inode.i_op = &ops;
	inode.i_mount = &volume;
	inode.i_size = (off_t)TEST_PAGES * PAGE_SIZE;
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = &inode;

	/* The object, mapped once and writable through its handle. */
	kern_memset(&object, 0, sizeof(object));
	object.inode = &inode;
	object.file = &file;
	object.write_file = &file;
	object.mapping_count = 1;
	object.logical_size = inode.i_size;

	/* Its pages, all resident, none with storage yet. */
	for (index = 0; index < TEST_PAGES; index++) {
		kern_memset(&pages[index], 0, sizeof(pages[index]));
		pages[index].owner = &object;
		pages[index].offset = (off_t)index * PAGE_SIZE;
		pages[index].pmem.paddr = (hal_physaddr_t)index * PAGE_SIZE;
		pages[index].pmem.size = PAGE_SIZE;
		resident[index] = &pages[index];
		block_at[index] = 0;
	}

	/* What the stubs do and have seen. */
	allocate_error = 0;
	allocate_skew = 0;
	allocate_forced = 0;
	allocate_length = 0;
	allocations = 0;
	asked_offset = 0;
	asked_length = 0;
	room_error = 0;
	rooms = 0;
	room_offset = 0;
	room_length = 0;
	begin_error = 0;
	stacked = 0;
	io_locked = 0;
	ends = 0;
	locks_held = 0;
	object_refs = 0;
	file_refs = 0;
}

/* Checks that a step left no lock held. */
static void
check_balance(void)
{
	CHECK(locks_held == 0);
	CHECK(io_locked == 0);
}

/* The pages with storage, one bit each. */
static unsigned
backed_pages(void)
{
	unsigned index;
	unsigned bits;

	bits = 0;
	for (index = 0; index < TEST_PAGES; index++) {
		if (pages[index].backed != 0)
			bits |= 1U << index;
	}
	return bits;
}

/* Reserves the storage of a page of the object, as a store's fault does. */
static int
reserve(
	off_t offset)
{
	struct vm_object_store_target target;
	int error;

	target.object = &object;
	target.file = &file;
	error = vm_object_store_reserve(&target, offset);
	check_balance();
	return error;
}

/* Faults a resident page for a store and lets the hold go. */
static int
fault(
	off_t offset,
	int *storable)
{
	struct vm_object_page *page;
	int error;

	page = NULL;
	error = vm_object_fault(&object, offset, 1, storable, &page);
	check_balance();
	if (error == 0) {
		CHECK(page->hold_count == 1);
		page->hold_count = 0;
	}

	return error;
}

/* A read from the disk marks the pages over blocks. */
static void
test_read_marks(void)
{
	static struct vm_object_page *list[4];
	unsigned index;
	int error;

	lay_out("read-marks");
	block_at[1] = 1;
	block_at[2] = 1;
	for (index = 0; index < 4; index++) {
		list[index] = &pages[index];
		pages[index].backed = index == 0 || index == 3;
	}

	/* A hole, two blocks, a hole. */
	error = vm_object_io_read_pages(&inode, 0, list, 4, 4U * PAGE_SIZE, NULL, test_fallback, NULL);
	CHECK(error == 0);
	CHECK(backed_pages() == 0x6U);
}

/* A page whose read failed takes what its second read finds. */
static void
test_read_again(void)
{
	static int claim;
	int storable;

	/* Read by the page cache itself, as a hole. */
	lay_out("read-again");
	object.logical_size = PAGE_SIZE;
	inode.i_size = PAGE_SIZE;
	pages[0].flags = VM_OBJECT_PAGE_ERROR;
	pages[0].error = EIO;
	pages[0].backed = 1;
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(pages[0].backed == 0);
	CHECK(storable == 0);

	/* Read through the file, which records nothing. */
	lay_out("read-again-file");
	object.logical_size = PAGE_SIZE;
	inode.i_size = PAGE_SIZE;
	file.f_format_claim = (struct backing_claim *)&claim;
	pages[0].flags = VM_OBJECT_PAGE_ERROR;
	pages[0].backed = 1;
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(pages[0].backed == 0);
	CHECK(storable == 0);
}

/* Both faults report the page's storage with the hold. */
static void
test_fault_reports(void)
{
	struct vm_object_page *page;
	int storable;
	int busy;

	lay_out("fault-reports");
	pages[1].backed = 1;

	/* A hit on a hole, on a block, and for a caller that does not ask. */
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(storable == 0);
	CHECK(fault(PAGE_SIZE, &storable) == 0);
	CHECK(storable == 1);
	CHECK(fault(0, NULL) == 0);

	/* The fault that does not wait reports the same. */
	storable = 7;
	CHECK(vm_object_fault_resident(&object, 0, 1, &storable, &page) == 0);
	CHECK(storable == 0);
	page->hold_count = 0;
	CHECK(vm_object_fault_resident(&object, PAGE_SIZE, 1, &storable, &page) == 0);
	CHECK(storable == 1);
	page->hold_count = 0;
	CHECK(vm_object_fault_resident(&object, 0, 1, NULL, &page) == 0);
	page->hold_count = 0;

	/* A page asked about on its own says whether something holds it. */
	busy = 7;
	CHECK(vm_object_page_storable(&pages[0], &busy) == 0);
	CHECK(busy == 0);
	pages[1].flags = VM_OBJECT_PAGE_WRITEBACK;
	CHECK(vm_object_page_storable(&pages[1], &busy) == 1);
	CHECK(busy == 1);
	pages[1].flags = VM_OBJECT_PAGE_BUSY;
	CHECK(vm_object_page_storable(&pages[1], &busy) == 1);
	CHECK(busy == 1);
	check_balance();
}

/* Memory that no disk mapping stands behind can always be stored into. */
static void
test_always(void)
{
	int storable;
	int busy;

	lay_out("always");
	object.flags = VM_OBJECT_ANONYMOUS;
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(storable == 1);
	CHECK(vm_object_page_storable(&pages[0], &busy) == 1);

	/* A file system with no data_map. */
	object.flags = 0;
	inode.i_op = &no_map_ops;
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(storable == 1);
	CHECK(vm_object_page_storable(&pages[0], &busy) == 1);
	check_balance();
}

/* A block of two pages is taken once and marks both. */
static void
test_reserve(void)
{
	lay_out("reserve");
	CHECK(reserve(0) == 0);
	CHECK(allocations == 1);
	CHECK(asked_offset == 0);
	CHECK(asked_length == (uint64_t)TEST_PAGES * PAGE_SIZE);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0x3U);
}

/* A page being filled is left to its own read. */
static void
test_reserve_fill(void)
{
	lay_out("reserve-fill");
	pages[1].flags = VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_FILL;
	CHECK(reserve(0) == 0);
	CHECK(backed_pages() == 0x1U);
}

/* The request stops at an end of file inside a page, whose page counts. */
static void
test_reserve_end(void)
{
	lay_out("reserve-end");
	object.logical_size = 2 * PAGE_SIZE + 100;
	inode.i_size = object.logical_size;
	CHECK(reserve(2 * PAGE_SIZE) == 0);
	CHECK(asked_length == 100);
	CHECK(backed_pages() == 0x4U);
}

/* The size the file system knows bounds the request, which would grow the file otherwise. */
static void
test_reserve_inode_shorter(void)
{
	lay_out("reserve-inode-shorter");
	inode.i_size = PAGE_SIZE + 10;
	CHECK(reserve(0) == 0);
	CHECK(asked_length == PAGE_SIZE + 10);
	CHECK(backed_pages() == 0x3U);

	/* Past it there is nothing to take. */
	CHECK(reserve(2 * PAGE_SIZE) == ENXIO);
	CHECK(allocations == 1);
	CHECK(ends == 2);
}

/* The file system's refusal is reported and marks nothing. */
static void
test_reserve_errors(
	int error)
{
	lay_out("reserve-errors");
	allocate_error = error;
	CHECK(reserve(0) == error);
	CHECK(allocations == 1);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0);
}

/* A file that takes no write is refused before anything else. */
static void
test_reserve_busy_file(void)
{
	lay_out("reserve-errors-begin");
	begin_error = EBUSY;
	CHECK(reserve(0) == EBUSY);
	CHECK(allocations == 0);
	CHECK(ends == 0);
	CHECK(backed_pages() == 0);
}

/* A volume that allocates in its own write has the one page noted. */
static void
test_reserve_unsupported(void)
{
	lay_out("reserve-unsupported");
	allocate_error = EOPNOTSUPP;
	CHECK(reserve(PAGE_SIZE) == 0);
	CHECK(allocations == 1);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0x2U);

	/* So has a file stacked over another inode, which is not asked. */
	lay_out("reserve-stacked");
	stacked = 1;
	CHECK(reserve(PAGE_SIZE) == 0);
	CHECK(allocations == 0);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0x2U);
}

/* Nothing is taken past the end of file, and a bad request is refused. */
static void
test_reserve_past(void)
{
	struct vm_object_store_target target;

	lay_out("reserve-past");
	CHECK(reserve((off_t)TEST_PAGES * PAGE_SIZE) == ENXIO);
	CHECK(allocations == 0);
	CHECK(ends == 1);
	CHECK(inode.i_size == (off_t)TEST_PAGES * PAGE_SIZE);

	/* An offset off a page, and an object with no write handle. */
	CHECK(reserve(1) == EINVAL);
	CHECK(reserve(-(off_t)PAGE_SIZE) == EINVAL);
	target.object = &object;
	target.file = NULL;
	CHECK(vm_object_store_reserve(&target, 0) == EIO);
	CHECK(ends == 1);
	check_balance();
}

/* A transaction on the file is left to the caller's next fault. */
static void
test_reserve_resizing(
	unsigned flag)
{
	lay_out("reserve-resizing");
	object.flags = flag;
	CHECK(reserve(0) == 0);
	CHECK(allocations == 0);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0);
}

/* A run that does not cover the page asked for is an error of the file system. */
static void
test_reserve_short(void)
{
	lay_out("reserve-short");
	allocate_forced = 1;
	allocate_length = 0;
	CHECK(reserve(0) == EIO);

	/* Shorter than the page, or longer than what was asked for. */
	allocate_length = PAGE_SIZE - 512;
	CHECK(reserve(0) == EIO);
	allocate_length = (uint64_t)(TEST_PAGES + 1U) * PAGE_SIZE;
	CHECK(reserve(0) == EIO);

	/* Not where it was asked for. */
	allocate_forced = 0;
	allocate_skew = PAGE_SIZE;
	CHECK(reserve(0) == EIO);
	CHECK(ends == 4);
	CHECK(backed_pages() == 0);
}

/* A target keeps one reference of the object and one of its write handle. */
static void
test_target(void)
{
	struct vm_object_store_target target;

	lay_out("target");
	vm_object_store_target_take(&object, &target);
	CHECK(target.object == &object);
	CHECK(target.file == &file);
	CHECK(object_refs == 1);
	CHECK(file_refs == 1);
	vm_object_store_target_release(&target);
	CHECK(object_refs == 0);
	CHECK(file_refs == 0);
	CHECK(target.object == NULL);
	CHECK(target.file == NULL);

	/* An object nothing can write keeps itself alone. */
	object.write_file = NULL;
	vm_object_store_target_take(&object, &target);
	CHECK(target.file == NULL);
	CHECK(object_refs == 1);
	CHECK(file_refs == 0);
	vm_object_store_target_release(&target);
	CHECK(object_refs == 0);
	CHECK(file_refs == 0);
	check_balance();
}

/* A file system that keeps room ahead is asked for the one page, and maps nothing. */
static void
test_reserve_room(void)
{
	int storable;

	lay_out("reserve-room");
	inode.i_op = &room_ops;
	storable = 7;
	CHECK(fault(0, &storable) == 0);
	CHECK(storable == 0);
	CHECK(reserve(0) == 0);
	CHECK(rooms == 1);
	CHECK(room_offset == 0);
	CHECK(room_length == PAGE_SIZE);
	CHECK(allocations == 0);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0x1U);
	CHECK(fault(0, &storable) == 0);
	CHECK(storable == 1);

	/* The page that holds the end of file asks for the file's bytes of it. */
	lay_out("reserve-room-end");
	inode.i_op = &room_ops;
	object.logical_size = 2 * PAGE_SIZE + 100;
	inode.i_size = object.logical_size;
	CHECK(reserve(2 * PAGE_SIZE) == 0);
	CHECK(room_offset == 2 * PAGE_SIZE);
	CHECK(room_length == 100);
	CHECK(backed_pages() == 0x4U);
}

/* A refusal to keep room is reported and marks nothing. */
static void
test_reserve_room_full(void)
{
	lay_out("reserve-room-full");
	inode.i_op = &room_ops;
	room_error = ENOSPC;
	CHECK(reserve(0) == ENOSPC);
	CHECK(rooms == 1);
	CHECK(ends == 1);
	CHECK(backed_pages() == 0);
}

/* Keeps room as a case says, noting what was asked. */
static int
test_store_reserve(
	struct inode *target,
	off_t offset,
	size_t length)
{
	CHECK(target == &inode);
	CHECK(io_locked == 1);
	CHECK(locks_held == 0);
	rooms++;
	room_offset = offset;
	room_length = length;
	return room_error;
}

/* A page is charged and dirty from its first store on, once. */
static void
test_note(void)
{
	lay_out("note");
	writer_live = 1;
	charges = 0;

	/* The first store has to be seen, and charges the page. */
	CHECK(vm_object_page_store_faults(&pages[0]) == 1);
	CHECK(vm_object_store_note(&pages[0]) == &budget);
	CHECK(pages[0].writeback_budget == &budget);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_STORED) != 0);

	/* The next one need not be, and charges nothing. */
	CHECK(vm_object_page_store_faults(&pages[0]) == 0);
	CHECK(vm_object_store_note(&pages[0]) == NULL);
	CHECK(charges == 1);

	/* A page that is dirty without a charge takes one. */
	pages[1].flags = VM_OBJECT_PAGE_DIRTY;
	CHECK(vm_object_store_note(&pages[1]) == &budget);
	CHECK(charges == 2);
	check_balance();
}

/* A page that no writer would clean is neither charged nor made dirty. */
static void
test_note_nothing(void)
{
	lay_out("note-nothing");
	charges = 0;

	/* A volume without the writer. */
	writer_live = 0;
	CHECK(vm_object_page_store_faults(&pages[0]) == 0);
	CHECK(vm_object_store_note(&pages[0]) == NULL);
	CHECK(pages[0].flags == 0);
	writer_live = 1;

	/* A page cut off its file, and one of no object. */
	pages[1].flags = VM_OBJECT_PAGE_ORPHANED;
	CHECK(vm_object_page_store_faults(&pages[1]) == 0);
	CHECK(vm_object_store_note(&pages[1]) == NULL);
	pages[2].owner = NULL;
	CHECK(vm_object_page_store_faults(&pages[2]) == 0);
	CHECK(vm_object_store_note(&pages[2]) == NULL);

	/* A file on no mount, and anonymous memory. */
	inode.i_mount = NULL;
	CHECK(vm_object_page_store_faults(&pages[0]) == 0);
	CHECK(vm_object_store_note(&pages[0]) == NULL);
	inode.i_mount = &volume;
	object.flags = VM_OBJECT_ANONYMOUS;
	CHECK(vm_object_page_store_faults(&pages[0]) == 0);
	CHECK(vm_object_store_note(&pages[0]) == NULL);
	CHECK(pages[0].flags == 0);
	CHECK(charges == 0);
	check_balance();
}

/* Reads a run as one of holes and blocks, and allocates as a case says. */
static int
test_data_map(
	struct inode *target,
	off_t offset,
	uint64_t length,
	unsigned how,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	unsigned first;
	unsigned index;
	uint64_t run;

	(void)context;
	CHECK(target == &inode);
	first = (unsigned)(offset / PAGE_SIZE);
	extent->offset = offset;
	extent->sector = 64 + (uint64_t)first * 8;
	extent->flags = 0;

	/* The run of pages of one kind that a read starts in. */
	if (how == INODE_DATA_READ) {
		run = PAGE_SIZE;
		for (index = first + 1U; index < TEST_PAGES && run < length; index++) {
			if (block_at[index] != block_at[first])
				break;
			run += PAGE_SIZE;
		}

		if (run > length)
			run = length;
		extent->length = run;
		extent->kind = INODE_DATA_HOLE;
		if (block_at[first])
			extent->kind = INODE_DATA_MAPPED;
		return 0;
	}

	/* An allocation holds the I/O lock and stays inside the file. */
	CHECK(how == INODE_DATA_ALLOCATE);
	CHECK(io_locked == 1);
	CHECK(locks_held == 0);
	CHECK(length != 0);
	CHECK(offset + (off_t)length <= inode.i_size);
	allocations++;
	asked_offset = offset;
	asked_length = length;
	if (allocate_error != 0)
		return allocate_error;

	/* Up to the end of the block, unless the case says otherwise. */
	run = TEST_BLOCK - (uint64_t)offset % TEST_BLOCK;
	if (run > length)
		run = length;
	if (allocate_forced)
		run = allocate_length;
	extent->offset = offset + allocate_skew;
	extent->length = run;
	extent->kind = INODE_DATA_MAPPED;
	return 0;
}

/* The bytes of a mapped run that the buffer cache holds newer. */
static ssize_t
test_fallback(
	void *argument,
	off_t offset,
	void *buffer,
	size_t length)
{
	(void)argument;
	(void)offset;
	kern_memset(buffer, 0, length);
	return (ssize_t)length;
}

int
file_io_begin(
	struct file *target,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	(void)offset;
	CHECK(kind == FILE_IO_PREAD || kind == FILE_IO_PWRITE);
	CHECK(internal_flags == FILE_IO_VM_OBJECT);
	CHECK(locks_held == 0);
	if (begin_error != 0)
		return begin_error;
	kern_memset(io, 0, sizeof(*io));
	io->file = target;
	io->content_inode = &inode;
	if (stacked)
		io->content_inode = &lower;
	io_locked++;
	return 0;
}

void
file_io_end(
	struct file_io *io)
{
	(void)io;
	CHECK(io_locked == 1);
	CHECK(locks_held == 0);
	io_locked--;
	ends++;
}

ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	(void)io;
	kern_memset(buffer, 0, length);
	return (ssize_t)length;
}

void
file_ref(
	struct file *target)
{
	CHECK(target == &file);
	file_refs++;
}

int
file_close(
	struct file *target)
{
	CHECK(target == &file);
	CHECK(locks_held == 0);
	file_refs--;
	return 0;
}

void
vm_object_ref(
	struct vm_object *target)
{
	CHECK(target == &object);
	object_refs++;
}

void
vm_object_put(
	struct vm_object *target)
{
	CHECK(target == &object);
	CHECK(locks_held == 0);
	object_refs--;
}

bool
vm_object_registry_lock(void)
{
	locks_held++;
	return false;
}

void
vm_object_registry_unlock(
	bool enabled)
{
	(void)enabled;
	CHECK(locks_held > 0);
	locks_held--;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	locks_held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(locks_held > 0);
	locks_held--;
}

struct vm_object_page *
vm_object_find_page(
	struct vm_object *target,
	off_t offset)
{
	CHECK(target == &object);
	CHECK(locks_held > 0);
	if (offset / PAGE_SIZE >= TEST_PAGES)
		return NULL;
	return resident[offset / PAGE_SIZE];
}

int
writeback_mount_active(
	struct mount *mount)
{
	CHECK(mount == &volume);
	return writer_live;
}

struct writeback_budget *
writeback_store_charge(
	struct mount *mount,
	size_t bytes)
{
	/* The page's object is locked, so no write-back can miss the charge. */
	CHECK(locks_held == 1);
	CHECK(mount == &volume);
	CHECK(bytes == PAGE_SIZE);
	if (!writer_live)
		return NULL;
	charges++;
	return &budget;
}

void
vm_object_page_store_mark(
	struct vm_object_page *page)
{
	CHECK(locks_held == 1);
	page->flags |= VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED;
}

void
vm_object_page_touch(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_cache_discard_prepared(
	struct vm_object_page **list,
	unsigned count)
{
	(void)list;
	CHECK(count == 0);
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

struct thread *
thread_current(void)
{
	return NULL;
}

void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return memory + paddr;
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

unsigned
disk_transfer_pages_limit(
	struct disk *target)
{
	(void)target;
	return 0;
}

/* Every mapped run is held newer by the buffer cache, so that it is read through the file. */
int
buf_range_dirty(
	struct disk *target,
	uint64_t block,
	uint32_t count)
{
	(void)target;
	(void)block;
	(void)count;
	return 1;
}

void
hal_fatal(
	const char *source,
	int line,
	const char *message)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", source, line, message);
	exit(1);
}

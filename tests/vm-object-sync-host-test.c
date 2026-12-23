/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the write-back of a file's dirty pages on the host, over a volume
 * whose writes fail.
 *
 * The kernel source src/kern/vm/object-sync.c is included into this file, so
 * the syncs of a file, of a range, of a mount and of the background writer
 * run as they are built, over an object and pages this file lays out by
 * hand.  The volume is a stub that takes a write, or refuses it with the
 * error a step chooses, and counts what reached it.
 *
 * It checks that:
 *   - a volume that stopped taking writes (EROFS) gives every dirty page up
 *     in one sync that reports the failure, records it against the file and
 *     its mount, and leaves the mount's next sync nothing to fail for,
 *     whichever way the pages are written;
 *   - a file's own sync goes on reporting that the volume stopped;
 *   - bytes a mapping may have stored, given up by another sync, are told of
 *     by the next msync() that does not fail for a reason of its own, once;
 *   - bytes that were written, but whose barrier failed, are never reported
 *     durable;
 *   - any other failure keeps the pages: a medium that comes back within
 *     the tries gets every byte, only the run that kept failing is given up,
 *     and a failure that passes gives nothing up;
 *   - a run that fails for its own bytes does not keep the ones behind it
 *     from the disk, unless the failures take long, and a failure of the
 *     whole device ends the pass at once.
 *
 * Build and run it with tests/vm-object-sync-host-test.sh.  The last line is
 * "vm-object-sync-host-test: PASS".
 */

#include "../src/kern/vm/object-sync.c"

int printf(const char *, ...);
void abort(void);
void *malloc(size_t);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The pages of the object, 64 KiB to a batch: four batches, or 256 of a large one. */
#define TEST_PAGES	64U
#define LARGE_PAGES	4096U
#define BATCH_PAGES	16U

/* The globals of the files that are not included. */
struct vm_object *shared_objects;
struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS];
uint64_t object_registry_generation;
atomic_uint_t object_pages;

/* The one object, its pages, and the file system around them. */
static struct vm_object object;
static struct vm_object_page pages[LARGE_PAGES];
static struct vm_object_page *resident[LARGE_PAGES];
static unsigned page_total;
static struct inode inode;
static struct mount volume;
static struct file writer;
static struct file_ops writer_ops;
static char memory[LARGE_PAGES * PAGE_SIZE];
static char staging[BATCH_PAGES * PAGE_SIZE];

/* What the volume does: the error of a write of a page in [fail_low, fail_high), and of a barrier. */
static int write_error;
static unsigned fail_low;
static unsigned fail_high;
static int barrier_error;

/* The error of a write of each page alone, and how long a write that fails takes, in milliseconds. */
static int page_error[LARGE_PAGES];
static uint64_t failing_takes;

/* The clock. */
static uint64_t now;

/* What the volume saw. */
static unsigned writes;
static unsigned page_written[LARGE_PAGES];
static unsigned barriers;

/* The failures recorded against the file and the mount. */
static unsigned file_failures;
static unsigned mount_failures;
static int last_failure;

/* Whether the page cache writes the file itself. */
static int page_io;

/* The page a mapping stores into while another page is taken from its mappings, or NULL. */
static struct vm_object_page *stored_behind;

/* Whether a mapping of the object is wired. */
static int wired;

/* The locks' balance. */
static int locks_held;
static int io_locks_held;

/* Stops the test in a function it does not expect to be called. */
static void
unexpected(
	const char *name)
{
	printf("FAIL: unexpected call of %s\n", name);
	fflush(NULL);
	abort();
}

/* The volume's answer to a write of whole pages from a page on. */
static int
volume_write(
	unsigned first,
	unsigned count)
{
	unsigned index;
	int error;

	/* Refuses a write that touches a page that fails. */
	writes++;
	for (index = first; index < first + count; index++) {
		CHECK(index < page_total);
		error = page_error[index];
		if (write_error != 0 && index >= fail_low && index < fail_high)
			error = write_error;
		if (error != 0) {
			now += failing_takes;
			return error;
		}
	}

	/* Takes it. */
	for (index = first; index < first + count; index++)
		page_written[index]++;
	return 0;
}

/* The barrier of the file the pages are written through. */
static int
writer_fsync(
	struct file *file)
{
	CHECK(file == &writer);
	barriers++;
	return barrier_error;
}

int
file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	CHECK(file == &writer);
	CHECK(kind == FILE_IO_PWRITE);
	(void)internal_flags;
	kern_memset(io, 0, sizeof(*io));
	io->offset = offset;
	return 0;
}

void
file_io_end(
	struct file_io *io)
{
	(void)io;
}

ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	int error;

	(void)buffer;
	error = volume_write((unsigned)(io->offset / PAGE_SIZE), (unsigned)(length / PAGE_SIZE));
	if (error != 0)
		return -(ssize_t)error;
	return (ssize_t)length;
}

int
vm_object_io_write_pages(
	struct inode *target,
	off_t base,
	struct vm_object_page *const *run,
	unsigned count,
	size_t length,
	const struct io_context *context,
	vm_object_write_fallback fallback,
	void *argument)
{
	(void)target;
	(void)run;
	(void)length;
	(void)context;
	(void)fallback;
	(void)argument;
	return volume_write((unsigned)(base / PAGE_SIZE), count);
}

int
vm_object_page_io_candidate(
	const struct vm_object *candidate)
{
	(void)candidate;
	return page_io;
}

void
io_error_record(
	struct io_error_state *state,
	int error)
{
	if (state == &inode.i_write_error)
		file_failures++;
	else if (state == &volume.m_write_error)
		mount_failures++;
	else
		unexpected("io_error_record of another record");
	last_failure = error;
}

/* Takes a page from its mappings, as another mapping stores into a page the pass went by. */
int
vmspace_object_page_revoke(
	struct vm_object_page *page,
	uint32_t *observed)
{
	CHECK(locks_held == 0);
	page->mapping_count = 0;
	*observed = 0;
	if (stored_behind != NULL)
		vm_object_page_store_mark(stored_behind);
	return 0;
}

/* The index of resident pages, in offset order. */
struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *owner,
	uint64_t offset)
{
	unsigned index;

	(void)owner;
	if (offset >= (uint64_t)page_total * PAGE_SIZE)
		return NULL;
	for (index = (unsigned)(offset / PAGE_SIZE); index < page_total; index++) {
		if (resident[index] != NULL && (uint64_t)resident[index]->offset >= offset)
			return resident[index];
	}
	return NULL;
}

struct vm_object_page *
vm_object_page_after(
	const struct vm_object *owner,
	const struct vm_object_page *page)
{
	return vm_object_page_at_or_after(owner, (uint64_t)page->offset + 1U);
}

void
vm_object_page_index_remove(
	struct vm_object *owner,
	struct vm_object_page *page)
{
	(void)owner;
	CHECK(resident[page->offset / PAGE_SIZE] == page);
	resident[page->offset / PAGE_SIZE] = NULL;
}

int
vm_object_page_overlaps(
	const struct vm_object_page *page,
	uint64_t start,
	uint64_t end)
{
	return (uint64_t)page->offset < end && (uint64_t)page->offset + PAGE_SIZE > start;
}

void
vm_object_clear_page_dirty_locked(
	struct vm_object_page *page)
{
	CHECK(locks_held > 0);
	vm_object_page_dirty_unlink(page);
	page->flags &= ~(VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED);
	page->dirty_generation = 0;
}

int
vm_object_has_dirty_pages_locked(
	struct vm_object *owner)
{
	return owner->dirty_pages != NULL;
}

/* Ends a sync of the inode, as far as this file looks at it. */
void
vm_object_sync_inode_end(
	struct vm_object *owner,
	int error)
{
	(void)error;
	vm_object_operation_end(owner);
	CHECK(!refcount_put(&owner->refs));
}

int
vm_object_operation_begin(
	struct vm_object *owner)
{
	owner->active_operations++;
	return 0;
}

void
vm_object_operation_end(
	struct vm_object *owner)
{
	CHECK(owner->active_operations != 0);
	owner->active_operations--;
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

void
mutex_lock(
	struct mutex *mutex)
{
	CHECK(mutex == &inode.i_io_lock);
	CHECK(io_locks_held == 0);
	io_locks_held++;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	mutex_lock(mutex);
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	CHECK(mutex == &inode.i_io_lock);
	CHECK(io_locks_held == 1);
	io_locks_held--;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *s)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, s);
	fflush(NULL);
	abort();
	for (;;)
		;
}

/* The small services the write-back uses. */
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { return memory + paddr; }
void *kern_malloc(size_t size) { return malloc(size); }
void kern_free(void *pointer) { free(pointer); }
void kern_logf(const char *format, ...) { (void)format; }
uint64_t clock_ticks(void) { return now; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t ticks) { return ticks; }
uint64_t vm_object_next_generation(struct vm_object *owner) { return ++owner->generation; }
unsigned vm_object_hash_index(const struct inode *target) { (void)target; return 0; }
bool vm_object_registry_lock(void) { return false; }
void vm_object_registry_unlock(bool enabled) { (void)enabled; }
int vm_object_wait_resize(struct vm_object *owner) { (void)owner; return 0; }
int vm_object_inode_unnamed(const struct inode *target) { (void)target; return 0; }
int vm_object_mount_reserved(const struct vm_object *owner) { (void)owner; return 0; }
void vm_object_prefetch_retire(struct vm_object_page *page) { (void)page; }
void vm_object_page_isync_drop(struct vm_object_page *page) { (void)page; }
int vm_object_range_has_wired_mapping(struct vm_object *owner, uint64_t start, uint64_t end) { (void)owner; (void)start; (void)end; return wired; }
int vfs_clear_setid_on_writeback(struct inode *target) { (void)target; return 0; }
void vfs_note_mapped_store(struct inode *target) { (void)target; }
void vm_metadata_enter(void) { }
void vm_metadata_leave(void) { }
void inode_ref(struct inode *target) { (void)target; }
void inode_release(struct inode *target) { (void)target; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }

/* The page an invalidating sync takes out of the index. */
void
vm_object_free_page(
	struct vm_object_page *page)
{
	CHECK((page->flags & VM_OBJECT_PAGE_DIRTY) == 0);
}

/* Every other function the included file may call. */
int backing_mutation_begin_inode(struct inode *target, struct backing_mutation_guard *guard) { (void)target; (void)guard; unexpected(__func__); return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; unexpected(__func__); }
int file_access_writable(int flags) { (void)flags; unexpected(__func__); return 0; }
int file_close(struct file *file) { (void)file; unexpected(__func__); return 0; }
int file_open_resolved_class(const struct path *resolved, int flags, struct file **result, int privileged) { (void)resolved; (void)flags; (void)result; (void)privileged; unexpected(__func__); return 0; }
ssize_t file_pread_internal(struct file *file, void *buffer, size_t length, off_t offset, unsigned flags) { (void)file; (void)buffer; (void)length; (void)offset; (void)flags; unexpected(__func__); return 0; }
struct inode *file_vm_inode(struct file *file) { (void)file; unexpected(__func__); return NULL; }
int mutex_owned(struct mutex *mutex) { (void)mutex; unexpected(__func__); return 0; }
struct vm_object_page *vm_object_alloc_page(struct vm_object *owner, off_t offset, int optional) { (void)owner; (void)offset; (void)optional; unexpected(__func__); return NULL; }
int vm_object_cache_discard_inode(struct inode *target) { (void)target; unexpected(__func__); return 0; }
int vm_object_cache_evict_one(struct mount *target) { (void)target; unexpected(__func__); return 0; }
void vm_object_content_release_pages_locked(struct vm_object *owner, const struct vm_object_content *content) { (void)owner; (void)content; unexpected(__func__); }
void vm_object_destroy(struct vm_object *owner) { (void)owner; unexpected(__func__); }
struct vm_object_page *vm_object_find_page(struct vm_object *owner, off_t offset) { (void)owner; (void)offset; unexpected(__func__); return NULL; }
int vm_object_get_shared_internal(struct file *file, struct vm_object **result, int cache_only) { (void)file; (void)result; (void)cache_only; unexpected(__func__); return 0; }
void vm_object_page_index_insert(struct vm_object *owner, struct vm_object_page *page) { (void)owner; (void)page; unexpected(__func__); }
void vm_object_release_page_storage(struct vm_object_page *page) { (void)page; unexpected(__func__); }
int vm_object_wait_registry_transition(struct vm_object *owner, uint64_t sequence) { (void)owner; (void)sequence; unexpected(__func__); return 0; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; unexpected(__func__); return 0; }
int waitq_sleep(struct wait_queue *queue, struct spinlock *lock, uint64_t observed, uint64_t deadline, unsigned flags) { (void)queue; (void)lock; (void)observed; (void)deadline; (void)flags; unexpected(__func__); return 0; }

/* Lays the object out again with a number of pages, every one dirty, over a volume that works. */
static void
lay_out(
	int cache_writes,
	unsigned total)
{
	unsigned index;

	page_total = total;

	/* The file system. */
	kern_memset(&volume, 0, sizeof(volume));
	kern_memset(&inode, 0, sizeof(inode));
	kern_memset(&writer, 0, sizeof(writer));
	inode.i_mount = &volume;
	writer_ops.fsync = writer_fsync;
	writer.f_ops = &writer_ops;

	/* The object, published and unmapped. */
	kern_memset(&object, 0, sizeof(object));
	object.inode = &inode;
	object.write_file = &writer;
	object.logical_size = (off_t)total * PAGE_SIZE;
	object.registry_generation = 1;
	object_registry_generation = 1;
	refcount_init(&object.refs, 1);
	shared_objects = &object;
	object_hash[0] = &object;

	/* Its pages, stored into through a mapping that is gone. */
	for (index = 0; index < total; index++) {
		kern_memset(&pages[index], 0, sizeof(pages[index]));
		pages[index].owner = &object;
		pages[index].offset = (off_t)index * PAGE_SIZE;
		pages[index].pmem.paddr = (hal_physaddr_t)index * PAGE_SIZE;
		pages[index].pmem.size = PAGE_SIZE;
		resident[index] = &pages[index];
		vm_object_page_store_mark(&pages[index]);
		page_written[index] = 0;
		page_error[index] = 0;
	}

	/* The volume, and what is counted. */
	write_error = 0;
	fail_low = 0;
	fail_high = total;
	failing_takes = 0;
	now = 1;
	barrier_error = 0;
	writes = 0;
	barriers = 0;
	file_failures = 0;
	mount_failures = 0;
	last_failure = 0;
	page_io = cache_writes;
	stored_behind = NULL;
	wired = 0;
}

/* Lays out the small object most of the steps use. */
static void
setup(
	int cache_writes)
{
	lay_out(cache_writes, TEST_PAGES);
}

/* Counts the dirty pages in a range, and checks that no page is left in use. */
static unsigned
dirty_pages(
	unsigned first,
	unsigned end)
{
	unsigned index;
	unsigned count;

	CHECK(locks_held == 0);
	CHECK(io_locks_held == 0);
	CHECK(object.active_operations == 0);
	count = 0;
	for (index = first; index < end; index++) {
		CHECK((pages[index].flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK |
		    VM_OBJECT_PAGE_WRITE_FAILED)) == 0);
		if ((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0)
			count++;
	}
	return count;
}

/* Syncs the mount, as sync() and an unmount do. */
static int
sync_mount(void)
{
	return vm_object_sync_mount_buffer(&volume, staging, sizeof(staging));
}

/* A volume that stopped: one sync gives every page up and says so, and the next has nothing to fail for. */
static void
test_stopped(
	int cache_writes)
{
	setup(cache_writes);
	write_error = EROFS;
	barrier_error = EROFS;

	CHECK(sync_mount() == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(object.dirty_pages == NULL);
	CHECK(writes == 1);
	CHECK(file_failures == 1);
	CHECK(mount_failures == 1);
	CHECK(last_failure == EROFS);

	/* The object still carries the failure, and lets it go for the mount. */
	CHECK(object.writeback_error == EROFS);
	CHECK(sync_mount() == 0);
	CHECK(object.writeback_error == 0);
	CHECK(writes == 1);
	CHECK(mount_failures == 1);

	/* The next one has nothing to do at all. */
	barriers = 0;
	CHECK(sync_mount() == 0);
	CHECK(barriers == 0);
}

/* A volume that stops in the middle of a sync: what it took and what it did not are both let go. */
static void
test_stops_midway(void)
{
	setup(0);
	write_error = EROFS;
	fail_low = 2U * BATCH_PAGES;
	barrier_error = EROFS;

	CHECK(sync_mount() == EROFS);
	CHECK(writes == 3);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(sync_mount() == 0);

	/* The bytes that got there were written once. */
	CHECK(page_written[0] == 1);
	CHECK(page_written[2U * BATCH_PAGES] == 0);
}

/* A volume that stops after the writes, before the barrier: the sync may not call them durable. */
static void
test_stops_at_barrier(void)
{
	setup(0);
	barrier_error = EROFS;

	CHECK(sync_mount() == EROFS);
	CHECK(mount_failures == 1);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(sync_mount() == 0);
}

/* The sync of a file goes on reporting that its volume stopped, and does not keep the mount from ending. */
static void
test_stopped_file_sync(void)
{
	setup(0);
	write_error = EROFS;
	barrier_error = EROFS;

	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == EROFS);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == EROFS);
	CHECK(object.writeback_error == EROFS);
	CHECK(sync_mount() == 0);
	CHECK(object.writeback_error == 0);
}

/* The sync of a range of a stopped volume gives up the pages of the range only. */
static void
test_stopped_range(void)
{
	setup(0);
	write_error = EROFS;
	barrier_error = EROFS;

	CHECK(vm_object_sync_range(&object, 0, 3U * PAGE_SIZE, MS_SYNC) == EROFS);
	CHECK(dirty_pages(0, 3) == 0);
	CHECK(dirty_pages(3, TEST_PAGES) == TEST_PAGES - 3U);
	CHECK(sync_mount() == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(sync_mount() == 0);
}

/* The background writer gives them up as well, and records it for the next sync to report. */
static void
test_stopped_background(void)
{
	setup(1);
	write_error = EROFS;
	barrier_error = EROFS;

	CHECK(vm_object_writeback_mount(&volume, staging, sizeof(staging)) == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(mount_failures == 1);
	CHECK(file_failures == 1);
	CHECK(sync_mount() == 0);
	CHECK(vm_object_writeback_mount(&volume, staging, sizeof(staging)) == 0);
}

/* A clean page an invalidating sync takes on a stopped volume counts no failure. */
static void
test_stopped_clean_page(void)
{
	setup(0);
	locks_held++;
	vm_object_clear_page_dirty_locked(&pages[5]);
	locks_held--;
	write_error = EROFS;
	barrier_error = EROFS;

	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(pages[5].write_failures == 0);
	CHECK(pages[4].write_failures == 0);
}

/* A page stored into behind a pass that found nothing to write is not taken for given up. */
static void
test_stored_behind(void)
{
	unsigned index;

	/* Every page is clean, one of them mapped, and the object carries an old failure. */
	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.store_mapped = 1;
	object.writeback_error = EROFS;
	pages[9].mapping_count = 1;
	write_error = EROFS;
	barrier_error = EROFS;

	/* The page is dirtied once the pass is past it, and the sync may not succeed over it. */
	stored_behind = &pages[3];
	CHECK(sync_mount() == EROFS);
	CHECK(pages[9].mapping_count == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	CHECK((pages[3].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(writes == 0);

	/* The next sync takes it, and the one after has nothing left. */
	stored_behind = NULL;
	CHECK(sync_mount() == EROFS);
	CHECK(writes == 1);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(sync_mount() == 0);
}

/* Bytes of a mapping that other syncs gave up are told of by the next msync(), once. */
static void
test_loss_told(
	int background,
	unsigned rounds,
	int barrier)
{
	unsigned round;

	/* The writer or the mount's syncs lose the pages. */
	setup(background);
	object.store_mapped = 1;
	write_error = EROFS;
	barrier_error = barrier;
	for (round = 0; round < rounds; round++) {
		if (background)
			(void)vm_object_writeback_mount(&volume, staging, sizeof(staging));
		else
			(void)sync_mount();
	}
	CHECK(dirty_pages(0, TEST_PAGES) == 0);

	/* An msync() of any range is told, and the next one only of a barrier that fails. */
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == EROFS);
	CHECK(object.lost_error == 0);
	if (barrier == 0)
		CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);
}

/* The msync() that loses the bytes itself tells of it, and leaves nothing for the next one. */
static void
test_loss_own(void)
{
	setup(0);
	object.store_mapped = 1;
	write_error = EROFS;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == EROFS);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);
}

/* Bytes given up with no mapping that could have stored them are left to the records alone. */
static void
test_loss_unmapped(void)
{
	setup(0);
	write_error = EROFS;
	CHECK(sync_mount() == EROFS);
	CHECK(object.lost_error == 0);
	CHECK(sync_mount() == 0);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);
}

/* An msync() that fails for a reason of its own leaves the loss for the next one. */
static void
test_loss_kept(void)
{
	/* A wired mapping refuses an invalidation before anything is written. */
	setup(0);
	object.store_mapped = 1;
	write_error = EROFS;
	CHECK(sync_mount() == EROFS);
	CHECK(sync_mount() == 0);
	wired = 1;
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC | MS_INVALIDATE) == EBUSY);
	wired = 0;
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == EROFS);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);

	/* The first run is lost at its third failure, and the write of another page then times out. */
	setup(0);
	object.store_mapped = 1;
	write_error = EIO;
	fail_high = 1;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	vm_object_page_store_mark(&pages[BATCH_PAGES]);
	write_error = ETIMEDOUT;
	fail_high = TEST_PAGES;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == ETIMEDOUT);
	write_error = 0;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == EIO);
	CHECK(page_written[0] == 0);
	CHECK(page_written[BATCH_PAGES] == 2);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);
}

/* Any other failure keeps the pages for the tries, and a medium that comes back gets every byte. */
static void
test_comes_back(
	int error)
{
	unsigned index;

	setup(0);
	write_error = error;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(mount_failures == 2);

	/* The medium works again. */
	write_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(object.writeback_error == 0);
	for (index = 0; index < TEST_PAGES; index++) {
		CHECK(page_written[index] == 1);
		CHECK(pages[index].write_failures == 0);
	}
}

/* A run that keeps failing is given up alone, at the third try, and the others are written once. */
static void
test_bad_run(void)
{
	setup(0);
	write_error = EIO;
	fail_high = 1;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, BATCH_PAGES) == BATCH_PAGES);
	CHECK(dirty_pages(BATCH_PAGES, TEST_PAGES) == 0);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == BATCH_PAGES);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);

	/* No sync succeeds before a barrier did. */
	CHECK(barriers == 0);
	barrier_error = EIO;
	CHECK(sync_mount() == EIO);
	barrier_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(barriers == 2);
	CHECK(page_written[0] == 0);
	CHECK(page_written[BATCH_PAGES] == 1);
}

/* Counts the pages that reached the volume. */
static unsigned
written_pages(void)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < page_total; index++) {
		if (page_written[index] != 0)
			count++;
	}
	return count;
}

/* Counts the syncs of the mount it takes until one succeeds. */
static unsigned
syncs_to_end(void)
{
	unsigned count;
	int error;

	for (count = 1; count < 10000; count++) {
		error = sync_mount();
		if (error == 0)
			break;
	}
	return count;
}

/* Ten bad pages all over a large file: the first sync writes every other batch, and the fourth succeeds. */
static void
test_scattered(
	int error)
{
	unsigned index;

	lay_out(0, LARGE_PAGES);
	for (index = 0; index < 10; index++)
		page_error[5U + index * 400U] = error;
	CHECK(sync_mount() == error);
	CHECK(written_pages() == LARGE_PAGES - 10U * BATCH_PAGES);
	CHECK(dirty_pages(0, LARGE_PAGES) == 10U * BATCH_PAGES);
	CHECK(syncs_to_end() == 3);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(written_pages() == LARGE_PAGES - 10U * BATCH_PAGES);
}

/* A device that refuses every write, quickly: each batch gets its three tries in three syncs. */
static void
test_all_bad(void)
{
	lay_out(0, LARGE_PAGES);
	write_error = EIO;
	CHECK(syncs_to_end() == 4);
	CHECK(writes == 3U * LARGE_PAGES / BATCH_PAGES);
}

/* Failures that take long end the pass, sooner in the background; one that does not lets it go on. */
static void
test_slow_failures(void)
{
	/* Three failures of four seconds are past what a sync may spend on them. */
	setup(0);
	write_error = EIO;
	failing_takes = 4000;
	CHECK(sync_mount() == EIO);
	CHECK(writes == 3);

	/* One leaves the sync time for the batches behind it. */
	setup(0);
	page_error[0] = EIO;
	failing_takes = 4000;
	CHECK(sync_mount() == EIO);
	CHECK(writes == 4);
	CHECK(written_pages() == TEST_PAGES - BATCH_PAGES);

	/* The background writer spends less. */
	setup(0);
	write_error = EIO;
	failing_takes = 400;
	CHECK(vm_object_writeback_mount(&volume, staging, sizeof(staging)) == EIO);
	CHECK(writes == 3);

	/* However slow, the syncs come to an end. */
	setup(0);
	write_error = EIO;
	failing_takes = 60000;
	CHECK(syncs_to_end() == 3U * TEST_PAGES / BATCH_PAGES + 1U);
}

/* A failure of the whole device after one of a few bytes ends the pass there. */
static void
test_failure_changes(void)
{
	/* A volume that stops gives everything up, whatever failed before. */
	setup(0);
	page_error[0] = EIO;
	page_error[2U * BATCH_PAGES] = EROFS;
	CHECK(sync_mount() == EROFS);
	CHECK(writes == 3);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);

	/* A device that does not answer keeps its pages uncounted, and the first failure is reported. */
	setup(0);
	page_error[0] = EIO;
	page_error[2U * BATCH_PAGES] = ETIMEDOUT;
	CHECK(sync_mount() == EIO);
	CHECK(writes == 3);
	CHECK(pages[0].write_failures == 1);
	CHECK(pages[2U * BATCH_PAGES].write_failures == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
}

/* A write that goes well between the failures starts their count again. */
static void
test_failures_in_a_row(void)
{
	/* The first page fails twice, and is then written. */
	setup(0);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(pages[0].write_failures == 2);
	page_error[0] = 0;
	CHECK(sync_mount() == 0);

	/* Stored into again, it has its three tries once more. */
	vm_object_page_store_mark(&pages[0]);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	CHECK(pages[0].write_failures == 2);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
}

/* Two batches that fail in turns: what one sync wrote does not have to be written by the next. */
static void
test_in_turns(void)
{
	setup(0);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	page_error[0] = 0;
	page_error[2U * BATCH_PAGES] = EIO;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(page_written[0] == 1);
	CHECK(page_written[2U * BATCH_PAGES] == 1);
	CHECK(barriers == 1);
}

/* A disk that fails one write in twenty: a few syncs write every page of a large file, once. */
static void
test_now_and_then(void)
{
	uint64_t number;
	unsigned trial;
	unsigned round;
	unsigned index;
	int error;

	/* The numbers come from fixed seeds, so that every run is the same. */
	for (trial = 0; trial < 10; trial++) {
		number = 1000U + trial;
		lay_out(0, LARGE_PAGES);
		error = EIO;
		for (round = 0; round < 5 && error != 0; round++) {
			for (index = 0; index < LARGE_PAGES; index += BATCH_PAGES) {
				number = number * 6364136223846793005ULL + 1442695040888963407ULL;
				page_error[index] = 0;
				if ((number >> 33) % 20U == 0)
					page_error[index] = EIO;
			}
			error = sync_mount();
		}
		CHECK(error == 0);
		CHECK(dirty_pages(0, LARGE_PAGES) == 0);
		for (index = 0; index < LARGE_PAGES; index++)
			CHECK(page_written[index] == 1);
	}
}

/* A pass its slow failures cut short lets go only of what it came to. */
static void
test_cut_short(void)
{
	/* The first batch is written, the second takes the time, and the others wait for the next sync. */
	setup(0);
	page_error[BATCH_PAGES] = EIO;
	failing_takes = 10000;
	CHECK(sync_mount() == EIO);
	CHECK(writes == 2);
	CHECK(dirty_pages(0, BATCH_PAGES) == 0);
	CHECK(dirty_pages(BATCH_PAGES, TEST_PAGES) == TEST_PAGES - BATCH_PAGES);

	/* Nothing is lost by it. */
	page_error[BATCH_PAGES] = 0;
	CHECK(sync_mount() == 0);
	CHECK(written_pages() == TEST_PAGES);
}

/* A resize whose write-back fails leaves every page to write, those that were written as well. */
static void
test_resize_fails(void)
{
	setup(0);
	page_error[0] = EIO;
	object.flags |= VM_OBJECT_RESIZING;
	CHECK(vm_object_sync_range_buffer(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE, 0, 1,
	    (off_t)(2U * BATCH_PAGES) * PAGE_SIZE, staging, sizeof(staging)) == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(written_pages() == TEST_PAGES - BATCH_PAGES);
}

/* A volume the barrier itself stops, after the last bytes were given up: one sync says so. */
static void
test_barrier_stops(void)
{
	setup(0);
	write_error = EIO;
	fail_high = 1;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	barrier_error = EROFS;
	CHECK(sync_mount() == EROFS);
	CHECK(last_failure == EROFS);
	CHECK(sync_mount() == 0);
}

/* Checks what a sync answered, the pages given up and still dirty, and the writes tried so far. */
static void
check_no_room(
	int answer,
	int expected,
	unsigned lost,
	unsigned dirty,
	unsigned tried)
{
	unsigned index;
	unsigned missing;

	/* A page that is clean and never reached the volume was given up. */
	missing = 0;
	for (index = 0; index < page_total; index++) {
		if (page_written[index] == 0 &&
		    (pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0)
			missing++;
	}
	CHECK(answer == expected);
	CHECK(missing == lost);
	CHECK(dirty_pages(0, page_total) == dirty);
	CHECK(writes == tried);
}

/* A volume without room ends the pass at the first batch it refuses, and every page of the pass is kept. */
static void
test_no_room(
	int error)
{
	/* The third batch is given up at the third sync, with the others written each time. */
	setup(0);
	object.store_mapped = 1;
	page_error[2U * BATCH_PAGES + 3U] = error;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 3);
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 6);
	check_no_room(sync_mount(), error, BATCH_PAGES, TEST_PAGES - BATCH_PAGES, 9);
	CHECK(barriers == 0);
	check_no_room(sync_mount(), 0, BATCH_PAGES, 0, 12);
	CHECK(barriers == 1);
	CHECK(mount_failures == 3);

	/* A sync of the file succeeds then, and an msync() is told once. */
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == 0);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == error);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);

	/* Without any room a batch is given up every three syncs. */
	setup(0);
	write_error = error;
	CHECK(syncs_to_end() == 3U * TEST_PAGES / BATCH_PAGES + 1U);
	CHECK(writes == 3U * TEST_PAGES / BATCH_PAGES);

	/* A write that goes well before another fails does not start the count again. */
	setup(0);
	page_error[0] = error;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 1);
	page_error[0] = 0;
	page_error[BATCH_PAGES] = error;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 3);
	page_error[0] = error;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 4);
	check_no_room(sync_mount(), error, 0, TEST_PAGES - BATCH_PAGES, 5);

	/* The writer in the background does the same. */
	setup(0);
	page_error[BATCH_PAGES] = error;
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, 0, TEST_PAGES, 2);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, 0, TEST_PAGES, 4);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, BATCH_PAGES, TEST_PAGES - BATCH_PAGES, 6);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), 0, BATCH_PAGES, 0, 9);
	CHECK(barriers == 0);
}

/* A failure that passes gives nothing up, however often it comes. */
static void
test_passing(
	int error)
{
	unsigned round;

	setup(0);
	write_error = error;
	for (round = 0; round < 8; round++) {
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	}
	write_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
}

/* A barrier that fails for another reason keeps the pages, and the failure of what was given up. */
static void
test_barrier_fails(void)
{
	unsigned index;

	setup(0);
	barrier_error = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(sync_mount() == EIO);
	barrier_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);

	/* With nothing left to write, a device that does not flush is still told. */
	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.writeback_error = EIO;
	barrier_error = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(object.writeback_error == EIO);
	barrier_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(object.writeback_error == 0);

	/* Nor does an earlier refusal of writes hide it. */
	object.writeback_error = EROFS;
	barrier_error = EIO;
	CHECK(sync_mount() == EIO);
	barrier_error = 0;
	CHECK(sync_mount() == 0);
}

int
main(void)
{
	static const unsigned rounds[] = { 1, 2, 3, 5 };
	unsigned index;

	/* A volume that takes no writes any more. */
	test_stopped(0);
	test_stopped(1);
	test_stops_midway();
	test_stops_at_barrier();
	test_stopped_file_sync();
	test_stopped_range();
	test_stopped_background();
	test_stopped_clean_page();
	test_stored_behind();

	/* What a mapping is told of bytes that another sync gave up. */
	for (index = 0; index < sizeof(rounds) / sizeof(rounds[0]); index++) {
		test_loss_told(0, rounds[index], EROFS);
		test_loss_told(0, rounds[index], 0);
		test_loss_told(1, rounds[index], EROFS);
		test_loss_told(1, rounds[index], 0);
	}
	test_loss_own();
	test_loss_unmapped();
	test_loss_kept();

	/* A medium that may still take them. */
	test_comes_back(EIO);
	test_comes_back(ENOSPC);
	test_bad_run();
	test_passing(ENXIO);
	test_passing(ETIMEDOUT);
	test_passing(ENOMEM);
	test_barrier_fails();

	/* What a failure does to the batches behind it. */
	test_scattered(EIO);
	test_scattered(EFBIG);
	test_all_bad();
	test_slow_failures();
	test_failure_changes();
	test_failures_in_a_row();
	test_in_turns();
	test_now_and_then();
	test_cut_short();
	test_resize_fails();
	test_barrier_stops();

	/* A volume without room. */
	test_no_room(ENOSPC);
	test_no_room(EDQUOT);

	printf("vm-object-sync-host-test: PASS\n");
	return 0;
}

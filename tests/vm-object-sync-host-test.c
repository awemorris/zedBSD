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
 * The kernel sources src/kern/vm/object-sync.c and object-content.c are
 * included into this file, so the syncs of a file, of a range, of a mount and
 * of the background writer, and the write a change of contents makes first,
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
 *   - a mount's sync that finds the volume stopped at its barrier, with
 *     nothing left to write, lets an older failure of the object go whatever
 *     it was, without a failure of its own;
 *   - bytes a mapping may have stored, given up by another sync, are told of
 *     by the next msync() that does not fail for a reason of its own, once;
 *   - bytes that were written, but whose barrier failed, are never reported
 *     durable;
 *   - any other failure keeps the pages: a medium that comes back within
 *     the tries gets every byte, only the run that kept failing is given up,
 *     and a failure that passes gives nothing up;
 *   - a run that fails for its own bytes does not keep the ones behind it
 *     from the disk, unless the failures take long, and a failure of the
 *     whole device ends the pass at once;
 *   - a batch that failed for its own bytes is written again in smaller
 *     batches, so that only the pages around a bad one are given up, and
 *     the batches grow again while they keep failing;
 *   - a write through the file that takes part of the bytes is made once
 *     more for the rest, from where it stopped, and reports the error of
 *     that write; EIO when nothing was taken or the second write is short
 *     as well;
 *   - a batch of which only a part was taken is written in smaller ones
 *     even where the error is not of the bytes, so that the pages past the
 *     one without room are written, and the syncs still come to an end;
 *   - a pass goes on past a batch taken in part only where no room or quota
 *     was left, so that no page without a mark of a failure goes clean
 *     unwritten;
 *   - an msync() waits for a barrier over the bytes another pass wrote
 *     without one, and no other sync waits for more barriers for it;
 *   - a write-back nobody waits for (the background writer, the reaper,
 *     reclaim, a journal's ordered data) that runs short of memory records
 *     nothing against the file or its mount and keeps the pages to be written
 *     and waited for again; any other failure is recorded, whichever of the
 *     two came first;
 *   - the background writer writes a large file back in parts and lets the
 *     file's I/O lock go between them, looks at each page of the file as it
 *     was at the start once, goes on with the rest after a part that failed,
 *     and comes back for a file that became busy;
 *   - a sync that only writes back leaves the pages mapped and only takes the
 *     stores from the mappings, unless the cache is under pressure;
 *   - a sync that invalidates does not sleep for a page that is only pinned:
 *     it writes the page and leaves it cached and clean, as an exec's text
 *     stays pinned while the program runs, but waits for any other holder.
 *
 * Build and run it with tests/vm-object-sync-host-test.sh.  The last line is
 * "vm-object-sync-host-test: PASS".
 */

#include "../src/kern/vm/object-sync.c"
#include "../src/kern/vm/object-content.c"
#include "io-error-passes.inc"
#include <stdarg.h>

int printf(const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
char *strstr(const char *, const char *);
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
static struct file reader;
static struct file_ops writer_ops;
static char memory[LARGE_PAGES * PAGE_SIZE];
static char staging[BATCH_PAGES * PAGE_SIZE];

/* What the volume does: the error of a write of a page in [fail_low, fail_high), and of a barrier. */
static int write_error;
static unsigned fail_low;
static unsigned fail_high;
static int barrier_error;

/*
 * The answers to the next writes through the file, in order: the bytes one
 * takes, or a negative error; 0 takes nothing.  Once they run out, the
 * volume answers by the error of the pages.
 */
static ssize_t answers[2];
static unsigned answer_count;
static unsigned answer_next;

/* Where each of those writes was put, how long it was, and from which bytes. */
static off_t answer_offsets[2];
static size_t answer_lengths[2];
static const char *answer_data[2];

/* Whether the file system leaves each run of the page cache to the file's write. */
static int through_file;

/* Whether a write takes the pages before the first one that fails, as a file's write does. */
static int takes_part;

/* The error of a write of each page alone, and how long a write that fails takes, in milliseconds. */
static int page_error[LARGE_PAGES];
static uint64_t failing_takes;

/* The clock. */
static uint64_t now;

/* What runs while a barrier does, once, or NULL; and whether the last one ran under the file's I/O lock. */
static void (*during_barrier)(void);
static int barrier_locked;

/* What runs when a sync sleeps for a page, once; a sleep with none here fails the test. */
static void (*during_sleep)(void);
static unsigned sleeps;

/* What runs when a write reaches the simulated volume, once or repeatedly. */
static void (*during_write)(unsigned first, unsigned count);
static unsigned char written_byte[LARGE_PAGES];
static unsigned written_mismatch;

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

/* Whether the cache of file pages is over its target. */
static int cache_full;

/* How many pages had the stores taken from their mappings, and what the mappings had done. */
static unsigned protects;
static uint32_t store_found;

/* The locks' balance. */
static int locks_held;
static int io_locks_held;

/* How often an I/O lock was taken, and after how many of them a try finds it busy (0 for never). */
static unsigned io_locks_taken;
static unsigned io_busy_after;

/* The page a lookup by offset finds, or NULL while no case looks one up. */
static struct vm_object_page *looked_up;

/* Multi-file mount-pass fixture, used when multi_count != 0. */
#define MULTI_OBJECTS	128U
#define MULTI_ORDER_MAX	512U
#define MULTI_PAGES_MAX	512U

static unsigned multi_count;
static struct vm_object multi_objects[MULTI_OBJECTS];
static struct inode multi_inodes[MULTI_OBJECTS];
static struct file multi_writers[MULTI_OBJECTS];
/* Each object's pages stand together: page j of object i is i * multi_per + j. */
static struct vm_object_page multi_pages[MULTI_PAGES_MAX];
static unsigned multi_per;
static unsigned char multi_refused[MULTI_PAGES_MAX];
static uint64_t multi_refused_ms;
static int multi_error[MULTI_OBJECTS];
static uint64_t multi_delay_ms[MULTI_OBJECTS];
static unsigned multi_writes[MULTI_OBJECTS];
static unsigned multi_visits[MULTI_OBJECTS];
static unsigned multi_order[MULTI_ORDER_MAX];
static unsigned multi_order_count;
static int multi_shutdown_active;
static unsigned multi_shutdown_pass_num;
static unsigned multi_stop_logs;
static char multi_last_stop_log[256];

/* Returns the index of an object in multi_objects, or multi_count if absent. */
static unsigned
multi_object_index(
	const struct vm_object *owner)
{
	if (multi_count == 0)
		return 0;
	if (owner >= multi_objects && owner < multi_objects + multi_count)
		return (unsigned)(owner - multi_objects);
	return multi_count;
}

/* Returns the index of an inode in multi_inodes, or multi_count if absent. */
static unsigned
multi_inode_index(
	const struct inode *target)
{
	if (multi_count == 0)
		return 0;
	if (target >= multi_inodes && target < multi_inodes + multi_count)
		return (unsigned)(target - multi_inodes);
	return multi_count;
}

/* Returns the index of a writer file in multi_writers, or multi_count if absent. */
static unsigned
multi_file_index(
	const struct file *file)
{
	if (multi_count == 0)
		return 0;
	if (file >= multi_writers && file < multi_writers + multi_count)
		return (unsigned)(file - multi_writers);
	return multi_count;
}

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
	if (during_write != NULL)
		during_write(first, count);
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

	/* Takes it, recording the first byte of each page to check repeated writes. */
	for (index = first; index < first + count; index++) {
		unsigned char byte;

		byte = (unsigned char)memory[index * PAGE_SIZE];
		if (page_written[index] != 0 && written_byte[index] != byte)
			written_mismatch++;
		written_byte[index] = byte;
		page_written[index]++;
	}
	return 0;
}

/* The barrier of the file the pages are written through. */
static int
writer_fsync(
	struct file *file)
{
	void (*meanwhile)(void);

	if (multi_count != 0) {
		CHECK(multi_file_index(file) < multi_count);
		barriers++;
		return 0;
	}
	CHECK(file == &writer || (file == &reader && object.write_file == NULL));
	barriers++;
	barrier_locked = io_locks_held;
	meanwhile = during_barrier;
	during_barrier = NULL;
	if (meanwhile != NULL)
		meanwhile();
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
	if (multi_count != 0) {
		CHECK(multi_file_index(file) < multi_count);
		CHECK(kind == FILE_IO_PWRITE);
		(void)internal_flags;
		kern_memset(io, 0, sizeof(*io));
		io->file = file;
		io->offset = offset;
		return 0;
	}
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
	ssize_t answer;
	unsigned first;
	unsigned wanted;
	unsigned taken;
	unsigned idx;
	int error;

	/* Handles a write for one of the multi-file mount-pass objects. */
	if (multi_count != 0) {
		idx = multi_file_index(io->file);
		CHECK(idx < multi_count);
		writes++;
		now += multi_delay_ms[idx];
		if (multi_error[idx] != 0)
			return -(ssize_t)multi_error[idx];
		first = idx * multi_per + (unsigned)(io->offset / PAGE_SIZE);
		wanted = (unsigned)(length / PAGE_SIZE);
		for (taken = 0; taken < wanted; taken++) {
			if (multi_refused[first + taken]) {
				now += multi_refused_ms;
				return -(ssize_t)ENOSPC;
			}
		}
		multi_writes[idx]++;
		io->offset += (off_t)length;
		return (ssize_t)length;
	}

	/* Gives the write the answer a step chose, and steps past what it took. */
	if (answer_next < answer_count) {
		answer = answers[answer_next];
		answer_offsets[answer_next] = io->offset;
		answer_lengths[answer_next] = length;
		answer_data[answer_next] = buffer;
		answer_next++;
		writes++;
		if (answer > 0)
			io->offset += answer;
		return answer;
	}

	/* Takes the pages before the first one that fails, when the volume takes a part. */
	if (takes_part) {
		first = (unsigned)(io->offset / PAGE_SIZE);
		wanted = (unsigned)(length / PAGE_SIZE);
		for (taken = 0; taken < wanted; taken++) {
			if (page_error[first + taken] != 0)
				break;
		}
		if (taken != 0 && taken < wanted) {
			CHECK(volume_write(first, taken) == 0);
			io->offset += (off_t)taken * PAGE_SIZE;
			return (ssize_t)taken * PAGE_SIZE;
		}
	}

	/* Writes whole pages to the volume, and steps past them. */
	error = volume_write((unsigned)(io->offset / PAGE_SIZE), (unsigned)(length / PAGE_SIZE));
	if (error != 0)
		return -(ssize_t)error;
	io->offset += (off_t)length;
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
	if (through_file)
		return EOPNOTSUPP;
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
	unsigned index;

	if (multi_count != 0) {
		if (state == &volume.m_write_error) {
			mount_failures++;
			last_failure = error;
			return;
		}
		for (index = 0; index < multi_count; index++) {
			if (state == &multi_inodes[index].i_write_error) {
				file_failures++;
				last_failure = error;
				return;
			}
		}
		unexpected("io_error_record of another record");
	}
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

/* Takes the stores from a page's mappings, which stay, and finds one when a mapping stored. */
int
vmspace_object_page_write_protect(
	struct vm_object_page *page,
	uint32_t *observed)
{
	CHECK(locks_held == 0);
	(void)page;
	protects++;
	*observed = store_found;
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
	unsigned page;

	if (multi_count != 0) {
		index = multi_object_index(owner);
		CHECK(index < multi_count);
		for (page = (unsigned)((offset + PAGE_SIZE - 1U) / PAGE_SIZE); page < multi_per; page++) {
			if (multi_pages[index * multi_per + page].owner == owner)
				return &multi_pages[index * multi_per + page];
		}
		return NULL;
	}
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
	unsigned index;

	if (multi_count != 0) {
		index = multi_object_index(owner);
		CHECK(index < multi_count);
		CHECK(page >= &multi_pages[index * multi_per] && page < &multi_pages[(index + 1U) * multi_per]);
		page->owner = NULL;
		return;
	}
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

/* The syncs of the inode that came to their end, and those that recorded nothing. */
static unsigned settles;
static unsigned unrecorded_settles;

/* Ends a sync of the inode, as far as this file looks at it. */
void
vm_object_sync_inode_end(
	struct vm_object *owner,
	int error)
{
	unsigned idx;

	(void)error;
	if (multi_count != 0) {
		idx = multi_object_index(owner);
		CHECK(idx < multi_count);
		multi_visits[idx]++;
		if (multi_order_count < MULTI_ORDER_MAX)
			multi_order[multi_order_count++] = idx;
	}
	settles++;
	vm_object_operation_end(owner);
	CHECK(!refcount_put(&owner->refs));
}

/* Ends a sync of the inode whose failure nobody is told of. */
void
vm_object_sync_inode_end_unrecorded(
	struct vm_object *owner,
	int error)
{
	CHECK(error == ENOMEM);
	unrecorded_settles++;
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
	unsigned index;
	int found;

	if (multi_count != 0) {
		found = 0;
		for (index = 0; index < multi_count; index++) {
			if (mutex == &multi_inodes[index].i_io_lock) {
				found = 1;
				break;
			}
		}
		CHECK(found);
	} else {
		CHECK(mutex == &inode.i_io_lock);
	}
	CHECK(io_locks_held == 0);
	io_locks_held++;
	io_locks_taken++;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	/* Another holder came between two tries. */
	if (io_busy_after != 0 && io_locks_taken >= io_busy_after)
		return 0;

	mutex_lock(mutex);
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	unsigned index;
	int found;

	if (multi_count != 0) {
		found = 0;
		for (index = 0; index < multi_count; index++) {
			if (mutex == &multi_inodes[index].i_io_lock) {
				found = 1;
				break;
			}
		}
		CHECK(found);
	} else {
		CHECK(mutex == &inode.i_io_lock);
	}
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
/* Captures mount-stop log lines during multi-file tests. */
void
kern_logf(
	const char *format,
	...)
{
	va_list args;
	char line[256];

	if (multi_count == 0)
		return;
	va_start(args, format);
	(void)vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (strstr(line, "stopped after") != NULL) {
		multi_stop_logs++;
		kern_strncpy(multi_last_stop_log, line, sizeof(multi_last_stop_log) - 1U);
		multi_last_stop_log[sizeof(multi_last_stop_log) - 1U] = '\0';
	}
}

unsigned
shutdown_limit_pass(
	struct mount *mount,
	int *retry_first)
{
	(void)mount;
	if (!multi_shutdown_active)
		return 0;
	*retry_first = 0;
	return multi_shutdown_pass_num;
}

int
shutdown_limit_file(
	struct mount *mount,
	int error,
	unsigned what)
{
	(void)mount;
	(void)error;
	(void)what;
	return 0;
}

uint64_t clock_ticks(void) { return now; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t ticks) { return ticks; }
uint64_t vm_object_next_generation(struct vm_object *owner) { return ++owner->generation; }
uint64_t vm_object_next_inode_content_generation_locked(struct inode *target) { return ++target->i_vm_content_generation; }
uint64_t vm_object_next_inode_resize_generation_locked(struct inode *target) { return ++target->i_vm_resize_generation; }

struct vm_object *
vm_object_find_by_inode_locked(
	struct inode *target)
{
	unsigned index;

	if (multi_count != 0) {
		index = multi_inode_index(target);
		if (index < multi_count)
			return &multi_objects[index];
		return NULL;
	}
	return target == &inode ? &object : NULL;
}
unsigned vm_object_operation_end_locked(struct vm_object *owner) { vm_object_operation_end(owner); return 0; }
void vm_object_operation_end_finish(struct vm_object *owner, unsigned ended) { (void)owner; (void)ended; }
unsigned vm_object_hash_index(const struct inode *target) { (void)target; return 0; }
bool vm_object_registry_lock(void) { return false; }
void vm_object_registry_unlock(bool enabled) { (void)enabled; }
int vm_object_inode_unnamed(const struct inode *target) { (void)target; return 0; }
int vm_object_mount_reserved(const struct vm_object *owner) { (void)owner; return 0; }
void vm_object_prefetch_retire(struct vm_object_page *page) { (void)page; }
void vm_object_page_isync_drop(struct vm_object_page *page) { (void)page; }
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

/* The books of the cache memory: a target, and whether the cache is over it. */
void
cache_memory_get_stats(
	struct cache_memory_stats *stats)
{
	kern_memset(stats, 0, sizeof(*stats));
	stats->initialized = 1;
	stats->target_bytes = 1U << 20;
	if (cache_full)
		stats->resident_bytes = stats->target_bytes;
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
void vm_object_destroy(struct vm_object *owner) { (void)owner; unexpected(__func__); }
struct vm_object_page *vm_object_find_page(struct vm_object *owner, off_t offset) { (void)owner; (void)offset; if (looked_up == NULL) unexpected(__func__); return looked_up; }
int vm_object_get_shared_internal(struct file *file, struct vm_object **result, int cache_only) { (void)file; (void)result; (void)cache_only; unexpected(__func__); return 0; }
void vm_object_page_index_insert(struct vm_object *owner, struct vm_object_page *page) { (void)owner; (void)page; unexpected(__func__); }
void vm_object_release_page_storage(struct vm_object_page *page) { (void)page; unexpected(__func__); }
int vm_object_wait_registry_transition(struct vm_object *owner, uint64_t sequence) { (void)owner; (void)sequence; unexpected(__func__); return 0; }
int vm_object_cache_read_missing(struct vm_object *owner, off_t offset, void *buffer, size_t length, ssize_t *result, int *handled, int *stop) { (void)owner; (void)offset; (void)buffer; (void)length; *result = 0; *handled = 0; *stop = 0; return 0; }

/* How often a fault of a page reports a shortage, and what the wait for memory then answers. */
static unsigned fault_short[TEST_PAGES];
static int wait_answer;

/* The waits for memory made, and how many started afresh. */
static unsigned read_waits;
static unsigned read_waits_fresh;

/* Holds the page for a reader, unless the page is short of memory for now. */
int
vm_object_fault(
	struct vm_object *owner,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result)
{
	unsigned index;

	CHECK(owner == &object);
	CHECK(!store);
	CHECK(storable == NULL);
	index = (unsigned)(offset / PAGE_SIZE);
	CHECK(index < TEST_PAGES);
	if (fault_short[index] != 0) {
		fault_short[index]--;
		return ENOMEM;
	}
	pages[index].hold_count++;
	*result = &pages[index];
	return 0;
}

int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	CHECK(site == VM_STALL_OBJECT_FRAME);
	CHECK(flags == 0);
	CHECK(locks_held == 0);
	read_waits++;
	if (*started == 0) {
		read_waits_fresh++;
		*started = now;
	}
	return wait_answer;
}
size_t vm_object_prefetch_consume(struct vm_object_page *page, size_t start, size_t length) { (void)page; (void)start; (void)length; return 0; }

/* A sync that is about to sleep reads the sequence first. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	CHECK(queue == &object.page_waitq);
	return 0;
}

/* The sleep for a page: what lets the page go runs, or the sync would never end. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	void (*meanwhile)(void);

	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(queue == &object.page_waitq);
	CHECK(lock == &object.lock);
	CHECK(locks_held == 1);
	if (during_sleep == NULL)
		unexpected("waitq_sleep: the sync waits for a page nothing lets go");

	/* Runs it once. */
	sleeps++;
	meanwhile = during_sleep;
	during_sleep = NULL;
	meanwhile();
	return 0;
}

/* Lays the object out again with a number of pages, every one dirty, over a volume that works. */
static void
lay_out(
	int cache_writes,
	unsigned total)
{
	unsigned index;

	page_total = total;
	multi_count = 0;
	multi_shutdown_active = 0;
	multi_shutdown_pass_num = 0;

	/* The file system. */
	kern_memset(&volume, 0, sizeof(volume));
	kern_memset(&inode, 0, sizeof(inode));
	kern_memset(&writer, 0, sizeof(writer));
	inode.i_mount = &volume;
	writer_ops.fsync = writer_fsync;
	writer.f_ops = &writer_ops;
	reader.f_ops = &writer_ops;
	during_barrier = NULL;
	during_sleep = NULL;
	sleeps = 0;
	settles = 0;
	unrecorded_settles = 0;

	/* The object, published and unmapped. */
	kern_memset(&object, 0, sizeof(object));
	object.inode = &inode;
	object.write_file = &writer;
	object.file = &reader;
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
		memory[index * PAGE_SIZE] = (char)(0x20U + (index & 0x3fU));
		resident[index] = &pages[index];
		vm_object_page_store_mark(&pages[index]);
		page_written[index] = 0;
		written_byte[index] = 0;
		page_error[index] = 0;
	}

	/* The volume, and what is counted. */
	during_write = NULL;
	written_mismatch = 0;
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
	answer_count = 0;
	answer_next = 0;
	through_file = 0;
	takes_part = 0;
	stored_behind = NULL;
	cache_full = 0;
	protects = 0;
	store_found = 0;
	io_locks_taken = 0;
	io_busy_after = 0;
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
	CHECK(object.writeback_error != 0);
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
	CHECK(object.writeback_error != 0);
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

/*
 * A sync that only writes back leaves the pages mapped, and writes what a
 * mapping stored; one under cache pressure, or that invalidates, does not.
 */
static void
test_mappings_stay(void)
{
	unsigned index;

	/* A clean page a mapping stored into is found, written and left mapped. */
	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.store_mapped = 1;
	pages[9].mapping_count = 1;
	protects = 0;
	store_found = HAL_SPACE_PAGE_DIRTY;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);
	CHECK(protects == 1);
	CHECK(writes == 1);
	CHECK(pages[9].mapping_count == 1);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);

	/* Under cache pressure the page has to be able to leave. */
	cache_full = 1;
	store_found = 0;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);
	CHECK(protects == 1);
	CHECK(pages[9].mapping_count == 0);
	cache_full = 0;

	/* An invalidation takes the page out. */
	setup(0);
	object.store_mapped = 1;
	pages[9].mapping_count = 1;
	protects = 0;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(protects == 0);
	CHECK(pages[9].mapping_count == 0);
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
	CHECK(pages[9].mapping_count == 1);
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

/* Bytes the file system gives up after their pages were written back are told of by the next msync(), once. */
static void
test_loss_below(void)
{
	struct inode other;

	/* The writer writes the pages, and the disk does not take what the file system kept of them. */
	setup(1);
	object.store_mapped = 1;
	CHECK(vm_object_writeback_mount(&volume, staging, sizeof(staging)) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	kern_memset(&other, 0, sizeof(other));
	vm_object_content_lost(&other, EROFS);
	CHECK(object.lost_error == 0);
	vm_object_content_lost(&inode, EIO);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == EIO);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);

	/* Without a mapping that could have stored them the records alone have it. */
	object.store_mapped = 0;
	vm_object_content_lost(&inode, EIO);
	CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);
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

/* A bad page keeps its run for two tries, then is written alone and is the only one given up. */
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
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(page_written[1] == 1);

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

/* Ten bad pages all over a large file: the second sync writes all around them, and the fourth succeeds. */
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
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, LARGE_PAGES) == 10U);
	CHECK(syncs_to_end() == 2);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(written_pages() == LARGE_PAGES - 10U);
}

/* A device that refuses every write, quickly: each batch gets its three tries in three syncs. */
static void
test_all_bad(void)
{
	lay_out(0, LARGE_PAGES);
	write_error = EIO;
	CHECK(syncs_to_end() == 4);
	CHECK(writes == 773);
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
	CHECK(syncs_to_end() == 19);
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
	    (off_t)(2U * BATCH_PAGES) * PAGE_SIZE, staging, sizeof(staging), NULL) == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(written_pages() == TEST_PAGES - BATCH_PAGES);
}

/* A file that grows past an end inside a page leaves the page without the note of its storage. */
static void
test_grow_unbacks(void)
{
	setup(0);
	pages[1].backed = 1;
	looked_up = &pages[1];
	CHECK(resize_grow_keep_eof_page(&object, (off_t)PAGE_SIZE + 100) == 0);
	looked_up = NULL;
	CHECK(pages[1].backed == 0);
	CHECK((pages[1].flags & VM_OBJECT_PAGE_BUSY) == 0);
	CHECK(locks_held == 0);
}

/* Gives the first page up after three failed syncs, and leaves the object nothing to write. */
static void
give_first_page_up(void)
{
	setup(0);
	write_error = EIO;
	fail_high = 1;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(object.writeback_error == EIO);
}

/*
 * A barrier that finds the volume stopped, after the last bytes were given
 * up for another failure: the mount's sync lets the old failure go, as it
 * was recorded, and a file's own sync still says the volume stopped.
 */
static void
test_barrier_stops(void)
{
	/* The mount's sync has nothing of its own to fail for. */
	give_first_page_up();
	barrier_error = EROFS;
	barriers = 0;
	CHECK(sync_mount() == 0);
	CHECK(barriers == 1);
	CHECK(object.writeback_error == 0);
	CHECK(mount_failures == 3);
	CHECK(last_failure == EIO);
	CHECK(sync_mount() == 0);
	CHECK(barriers == 1);

	/* A file's own sync reports the stop. */
	give_first_page_up();
	barrier_error = EROFS;
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == EROFS);
	CHECK(last_failure == EROFS);
	CHECK(object.writeback_error != 0);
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

/* A volume without room ends the pass at the first batch whose pages all fail, and keeps every page of the pass. */
static void
test_no_room(
	int error)
{
	/*
	 * The third batch (all 16 pages without room) stops the pass on its
	 * first failure, advances on its second so the surrounding batches
	 * clean, and is given up at the third sync.
	 */
	setup(0);
	object.store_mapped = 1;
	write_error = error;
	fail_low = 2U * BATCH_PAGES;
	fail_high = 3U * BATCH_PAGES;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 22U);
	check_no_room(sync_mount(), error, 0, BATCH_PAGES, 45U);
	check_no_room(sync_mount(), error, BATCH_PAGES, 0, 65U);
	CHECK(barriers == 0);
	check_no_room(sync_mount(), 0, BATCH_PAGES, 0, 65U);
	CHECK(barriers == 1);
	CHECK(mount_failures == 3);

	/* A sync of the file succeeds then, and an msync() is told once. */
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == 0);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == error);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);

	/*
	 * Without any room, each pass advances past previously failed batches
	 * and stops at the first untouched batch, so B batches finish in
	 * B + VM_OBJECT_WRITE_FAILURES_MAX syncs with the same total writes.
	 */
	setup(0);
	write_error = error;
	CHECK(syncs_to_end() == TEST_PAGES / BATCH_PAGES + VM_OBJECT_WRITE_FAILURES_MAX);
	CHECK(writes == 3U * (TEST_PAGES / BATCH_PAGES) * 20U);

	/* A write that goes well before another full-hole batch fails does not start the count again. */
	setup(0);
	write_error = error;
	fail_low = 0;
	fail_high = BATCH_PAGES;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 20U);
	fail_low = BATCH_PAGES;
	fail_high = 2U * BATCH_PAGES;
	check_no_room(sync_mount(), error, 0, TEST_PAGES, 41U);
	fail_low = 0;
	fail_high = BATCH_PAGES;
	check_no_room(sync_mount(), error, 0, BATCH_PAGES, 64U);
	CHECK(pages[0].write_failures == 2U);
	check_no_room(sync_mount(), error, 0, 0, 84U);

	/* The writer in the background does the same. */
	setup(0);
	write_error = error;
	fail_low = BATCH_PAGES;
	fail_high = 2U * BATCH_PAGES;
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, 0, TEST_PAGES, 21U);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, 0, BATCH_PAGES, 44U);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), error, BATCH_PAGES, 0, 64U);
	check_no_room(vm_object_writeback_mount(&volume, staging, sizeof(staging)), 0, BATCH_PAGES, 0, 64U);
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

/* Syncs the first page as an msync() does. */
static int
msync_page(void)
{
	return vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC);
}

/* Writes everything as the writer in the background does. */
static int
write_behind(void)
{
	return vm_object_writeback_mount(&volume, staging, sizeof(staging));
}

/* Pages the background writer wrote: the next msync() waits for one barrier, and the one after for none. */
static void
test_settle_background(void)
{
	setup(0);
	CHECK(write_behind() == 0);
	CHECK(barriers == 0);
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);
}

/*
 * A retained object with nothing dirty, no failure and no writer handle: the
 * retained flag alone brings a background pass to it, so that the end of its
 * sync looks at it again.  Without the flag the pass leaves it.
 */
static void
test_retained_visited(void)
{
	unsigned index;

	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.write_file = NULL;
	CHECK(write_behind() == 0);
	CHECK(settles == 0);

	object.flags |= VM_OBJECT_RETAINED_WRITEBACK;
	CHECK(write_behind() == 0);
	CHECK(settles == 1);
	CHECK(writes == 0);
	CHECK(object.writeback_error == 0);
}

/* The barrier runs with the file's I/O lock free, so that a journal can write the file's other pages first. */
static void
test_settle_unlocked(void)
{
	setup(0);
	CHECK(write_behind() == 0);
	vm_object_page_store_mark(&pages[40]);
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);
	CHECK(barrier_locked == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
}

/* A pass that fails asks for no barrier; once the writer wrote the rest, the msync() does. */
static void
test_settle_after_failure(void)
{
	setup(0);
	page_error[0] = EIO;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == EIO);
	CHECK(barriers == 0);
	page_error[0] = 0;
	CHECK(write_behind() == 0);
	CHECK(barriers == 0);
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);

	/* Nor does one that finds what the writer wrote and fails for a page of its own. */
	setup(0);
	CHECK(write_behind() == 0);
	vm_object_page_store_mark(&pages[0]);
	page_error[0] = EIO;
	CHECK(msync_page() == EIO);
	CHECK(barriers == 0);
}

/* The background writer writes another page. */
static void
write_another(void)
{
	vm_object_page_store_mark(&pages[20]);
	CHECK(write_behind() == 0);
}

/* The same, and another msync() covers it, before the first one ends. */
static void
settle_another(void)
{
	write_another();
	CHECK(msync_page() == 0);
}

/* What goes clean while a barrier runs waits for the next one, and what another msync() covered does not. */
static void
test_settle_meanwhile(void)
{
	/* In the barrier of the msync() alone. */
	setup(0);
	CHECK(write_behind() == 0);
	during_barrier = write_another;
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);
	CHECK(msync_page() == 0);
	CHECK(barriers == 2);

	/* With another msync() inside it. */
	setup(0);
	CHECK(write_behind() == 0);
	during_barrier = settle_another;
	CHECK(msync_page() == 0);
	CHECK(barriers == 2);
	CHECK(msync_page() == 0);
	CHECK(barriers == 2);
}

/* A barrier that fails is told by its msync(), recorded once, and tried again by the next; it stays with no object. */
static void
test_settle_fails(
	int writable)
{
	setup(0);
	CHECK(write_behind() == 0);
	if (!writable)
		object.write_file = NULL;
	barrier_error = EIO;
	CHECK(msync_page() == EIO);
	CHECK(barriers == 1);
	CHECK(file_failures == 1);
	CHECK(mount_failures == 1);
	CHECK(last_failure == EIO);
	CHECK(msync_page() == EIO);
	CHECK(barriers == 2);

	/* The mount's sync and the file's have nothing to fail for here. */
	barrier_error = 0;
	CHECK(sync_mount() == 0);
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == 0);
	CHECK(barriers == 2);
	CHECK(msync_page() == 0);
	CHECK(barriers == 3);
}

/* A mapping that only reads has no writer, and its msync() waits for the barrier of the file it reads. */
static void
test_settle_reader(void)
{
	setup(0);
	CHECK(write_behind() == 0);
	object.write_file = NULL;
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);

	/* Nothing went clean without a barrier: there is nothing to wait for. */
	setup(0);
	CHECK(sync_mount() == 0);
	object.write_file = NULL;
	barriers = 0;
	CHECK(msync_page() == 0);
	CHECK(barriers == 0);
}

/* No other sync waits for more barriers than before: reclaim, the writer, fsync(), sync(), MS_ASYNC. */
static void
test_settle_others(void)
{
	unsigned index;

	setup(0);
	CHECK(write_behind() == 0);
	for (index = 0; index < 8; index++)
		CHECK(vm_object_sync_range_internal(&object, (off_t)index * PAGE_SIZE, PAGE_SIZE, MS_SYNC | MS_INVALIDATE, 0, 0, 0) == 0);
	CHECK(write_behind() == 0);
	CHECK(vm_object_sync_inode_buffer(&inode, staging, sizeof(staging)) == 0);
	CHECK(sync_mount() == 0);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_ASYNC) == 0);
	CHECK(barriers == 0);
}

/* A file with no barrier to offer says so to its msync(), and that is no failure of the storage. */
static void
test_settle_unoffered(
	int error)
{
	setup(0);
	CHECK(write_behind() == 0);
	barrier_error = error;
	CHECK(msync_page() == error);
	CHECK(barriers == 1);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
	CHECK(msync_page() == error);
	CHECK(barriers == 2);
	barrier_error = 0;
	CHECK(msync_page() == 0);
	CHECK(barriers == 3);
}

/* A write that takes a dirty page writes it first, with no barrier: the next msync() waits for one. */
static void
test_settle_content(void)
{
	struct vm_object_content content;
	unsigned long irq;

	/* Every page is durable after the mount's sync. */
	setup(0);
	CHECK(sync_mount() == 0);
	CHECK(barriers == 1);

	/* A page is dirtied again, and a change of its contents writes it. */
	vm_object_page_store_mark(&pages[2]);
	kern_memset(&content, 0, sizeof(content));
	content.inode = &inode;
	content.offset = 2 * PAGE_SIZE;
	content.length = PAGE_SIZE;
	content.generation = 7;
	content.active = 1;
	object.flags |= VM_OBJECT_CONTENT;
	object.content_generation = 7;
	CHECK(vm_object_content_prepare(&content) == 0);
	CHECK(barriers == 1);
	CHECK((pages[2].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	irq = spin_lock_irqsave(&object.lock);
	vm_object_content_release_pages_locked(&object, &content);
	spin_unlock_irqrestore(&object.lock, irq);
	object.flags &= ~VM_OBJECT_CONTENT;

	/* The msync() waits for the barrier, once. */
	CHECK(msync_page() == 0);
	CHECK(barriers == 2);
	CHECK(msync_page() == 0);
	CHECK(barriers == 2);
}

/* A stopped volume: a mount's sync lets the old failure go, but does not settle the pages written before. */
static void
test_settle_stopped(void)
{
	setup(0);
	CHECK(write_behind() == 0);
	vm_object_page_store_mark(&pages[1]);
	page_error[1] = EROFS;
	barrier_error = EROFS;
	CHECK(write_behind() == EROFS);
	CHECK(object.writeback_error != 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(sync_mount() == 0);
	CHECK(object.writeback_error == 0);

	/* Every msync() of the object is told, and asks again. */
	barriers = 0;
	mount_failures = 0;
	CHECK(msync_page() == EROFS);
	CHECK(msync_page() == EROFS);
	CHECK(barriers == 2);
	CHECK(mount_failures == 2);

	/* Nothing keeps the mount's sync from ending. */
	CHECK(object.writeback_error == 0);
	CHECK(sync_mount() == 0);
}

/* The barrier of a sync that wrote something covers what had gone clean before; a resize has none. */
static void
test_settle_passes(void)
{
	setup(0);
	CHECK(write_behind() == 0);
	vm_object_page_store_mark(&pages[30]);
	CHECK(sync_mount() == 0);
	CHECK(barriers == 1);
	CHECK(msync_page() == 0);
	CHECK(barriers == 1);

	/* The pages a resize wrote wait for the msync(). */
	setup(0);
	object.flags |= VM_OBJECT_RESIZING;
	CHECK(vm_object_sync_range_buffer(&object, (off_t)BATCH_PAGES * PAGE_SIZE, PAGE_SIZE, MS_SYNC | MS_INVALIDATE, 0, 1,
	    (off_t)BATCH_PAGES * PAGE_SIZE, staging, sizeof(staging), NULL) == 0);
	object.flags &= ~VM_OBJECT_RESIZING;
	CHECK(barriers == 0);
	CHECK(vm_object_sync_range(&object, (off_t)BATCH_PAGES * PAGE_SIZE, PAGE_SIZE, MS_SYNC) == 0);
	CHECK(barriers == 1);
}

/* Checks which pages of the object are still cached: the one at an index, or none of them. */
static void
check_cached(
	unsigned kept)
{
	unsigned index;

	for (index = 0; index < TEST_PAGES; index++) {
		if (index == kept)
			CHECK(resident[index] == &pages[index]);
		else
			CHECK(resident[index] == NULL);
	}
}

/* An invalidating sync writes a pinned page and keeps it, without a sleep; what the pin stores later is written too. */
static void
test_pinned_dirty(void)
{
	unsigned index;

	setup(0);
	pages[3].pin_count = 1;
	pages[3].hold_count = 1;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(sleeps == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(pages[3].pin_count == 1);
	CHECK(pages[3].hold_count == 1);
	for (index = 0; index < TEST_PAGES; index++)
		CHECK(page_written[index] == 1);
	check_cached(3);

	/* A store through the pin is dirty again, and the next sync writes it. */
	vm_object_page_store_mark(&pages[3]);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(page_written[3] == 2);
	check_cached(3);

	/* Without the pin the page leaves as the others did. */
	pages[3].pin_count = 0;
	pages[3].hold_count = 0;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(page_written[3] == 2);
	check_cached(TEST_PAGES);
}

/* An invalidating sync writes a page a space locked and keeps it, clean. */
static void
test_locked_kept(void)
{
	unsigned index;

	setup(0);
	pages[3].locked = 1;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	for (index = 0; index < TEST_PAGES; index++)
		CHECK(page_written[index] == 1);
	check_cached(3);

	/* Once unlocked the page leaves as the others did. */
	pages[3].locked = 0;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(page_written[3] == 1);
	check_cached(TEST_PAGES);
}

/* A full cache lets go of the pages a sync wrote, but not of a locked one. */
static void
test_locked_full(void)
{
	setup(0);
	pages[3].locked = 1;
	cache_full = 1;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	check_cached(3);
}

/* A resize drops a locked page with the others: the file no longer holds it. */
static void
test_locked_resize(void)
{
	setup(0);
	pages[3].locked = 1;
	object.flags |= VM_OBJECT_RESIZING;
	CHECK(vm_object_sync_range_buffer(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE, 0, 1,
	    0, staging, sizeof(staging), NULL) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	check_cached(TEST_PAGES);
}

/* The text of a running program is clean, mapped and pinned for as long as the program runs. */
static void
test_pinned_text(void)
{
	unsigned index;

	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.write_file = NULL;
	pages[7].pin_count = 2;
	pages[7].hold_count = 2;
	pages[7].mapping_count = 2;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(sleeps == 0);
	CHECK(writes == 0);
	CHECK(pages[7].mapping_count == 0);
	CHECK(pages[7].pin_count == 2);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	check_cached(7);
}

/* The holder that is not a pin lets the page go. */
static void
release_hold(void)
{
	pages[5].hold_count--;
}

/* A page that a fault or a reader holds, pinned or not, is still waited for before it is taken. */
static void
test_held(
	unsigned pins)
{
	setup(0);
	pages[5].pin_count = pins;
	pages[5].hold_count = pins + 1U;
	during_sleep = release_hold;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC | MS_INVALIDATE) == 0);
	CHECK(sleeps == 1);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(page_written[5] == 1);
	check_cached(pins != 0 ? 5 : TEST_PAGES);
}

/* Counts the syncs of the background writer it takes until one succeeds. */
static unsigned
background_syncs_to_end(void)
{
	unsigned count;
	int error;

	for (count = 1; count < 10000; count++) {
		error = write_behind();
		if (error == 0)
			break;
	}
	return count;
}

/* One bad page of a large file: its batch narrows to 16 pages and then to one, and only it is lost. */
static void
test_narrow_one(
	int error)
{
	lay_out(1, LARGE_PAGES);
	page_error[1000] = error;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, LARGE_PAGES) == 2048);
	CHECK(pages[1000].write_failures == 1);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, LARGE_PAGES) == BATCH_PAGES);
	CHECK(pages[1000].write_failures == 2);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(sync_mount() == 0);
	CHECK(written_pages() == LARGE_PAGES - 1U);
	CHECK(page_written[999] == 1);
	CHECK(page_written[1001] == 1);
}

/* Lays out a large file with ten bad pages all over it. */
static void
lay_out_scattered(void)
{
	unsigned index;

	lay_out(1, LARGE_PAGES);
	for (index = 0; index < 10; index++)
		page_error[5U + index * 400U] = EIO;
}

/* Ten bad pages all over a large file lose only themselves, however slowly the writes fail. */
static void
test_narrow_scattered(void)
{
	/* Failures that are quick. */
	lay_out_scattered();
	CHECK(syncs_to_end() == 4);
	CHECK(written_pages() == LARGE_PAGES - 10U);

	/* Failures that take long end a pass early, and take more syncs. */
	lay_out_scattered();
	failing_takes = 3000;
	CHECK(syncs_to_end() == 8);
	CHECK(written_pages() == LARGE_PAGES - 10U);

	/* The background writer spends less on them. */
	lay_out_scattered();
	failing_takes = 3000;
	CHECK(background_syncs_to_end() == 23);
	CHECK(written_pages() == LARGE_PAGES - 10U);
}

/* A large file whose every write fails still comes to an end, as the batches grow again. */
static void
test_narrow_all_bad(void)
{
	lay_out(1, LARGE_PAGES);
	write_error = EIO;
	CHECK(syncs_to_end() == 4);
	CHECK(writes == 17);

	lay_out(1, LARGE_PAGES);
	write_error = EIO;
	failing_takes = 60000;
	CHECK(syncs_to_end() == 19);
	CHECK(writes == 18);
}

/* Twenty bad pages in a row lose a few of the pages around them. */
static void
test_narrow_range(void)
{
	unsigned index;

	lay_out(1, LARGE_PAGES);
	for (index = 100; index < 120; index++)
		page_error[index] = EIO;
	CHECK(syncs_to_end() == 4);
	CHECK(written_pages() == LARGE_PAGES - 28U);
}

/* A volume without room is not narrowed: it is tried in the same batches as before. */
static void
test_narrow_no_room(
	int error)
{
	/*
	 * The second half of the file finds no room: sync 1 stops at the
	 * first-time failure of [2048, 4096) without cleaning [0, 2048); sync 2
	 * advances past the repeated failure and cleans [0, 2048); sync 3 drops
	 * [2048, 4096); sync 4 succeeds with 0 writes.
	 */
	lay_out(1, LARGE_PAGES);
	write_error = error;
	fail_low = 2048;
	CHECK(syncs_to_end() == 4);
	CHECK(writes == 2U + 3U * (11U + 2048U));
	CHECK(written_pages() == 2048);

	/*
	 * Pages a failure of their bytes narrowed are written in whole batches
	 * once the room runs out: after [0, 16) fails with zero pages written,
	 * write_limit is lifted on [16, 4096) so the remaining 4080 pages run
	 * as 2048 + 2032 in sync 1 and 2048 + 2048 in sync 2.
	 */
	lay_out(1, LARGE_PAGES);
	write_error = EIO;
	CHECK(sync_mount() == EIO);
	write_error = error;
	CHECK(syncs_to_end() == 3);
	CHECK(writes == 2U + (20U + 2059U + 2042U) + 2U * 2059U);
}

/* A page that is written after it failed is no longer limited. */
static void
test_narrow_recovers(void)
{
	unsigned index;
	unsigned before;

	lay_out(1, LARGE_PAGES);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(sync_mount() == EIO);
	page_error[0] = 0;
	CHECK(sync_mount() == 0);
	for (index = 0; index < LARGE_PAGES; index++)
		CHECK(pages[index].write_limit == 0);

	/* Written again, the whole file goes in two batches. */
	for (index = 0; index < LARGE_PAGES; index++)
		vm_object_page_store_mark(&pages[index]);
	before = writes;
	CHECK(sync_mount() == 0);
	CHECK(writes == before + 2U);
}

/* Giving every page up leaves neither a limit nor a count of failures behind. */
static void
test_narrow_forgets(void)
{
	unsigned index;

	lay_out(1, LARGE_PAGES);
	write_error = EIO;
	CHECK(syncs_to_end() == 4);
	CHECK(object.write_fail_run == 0);

	/* The first half is dirtied again, with one page bad; it behaves as the first time. */
	write_error = 0;
	for (index = 0; index < 2048; index++)
		vm_object_page_store_mark(&pages[index]);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, LARGE_PAGES) == 2048);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, LARGE_PAGES) == BATCH_PAGES);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(page_written[1] == 1);
}

/* A file whose pages go through the file narrows a 16-page batch to single pages. */
static void
test_narrow_file_path(void)
{
	setup(0);
	page_error[5] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == BATCH_PAGES);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
}

/* A batch ends where the limit changes, so that a page that failed does not take new pages with it. */
static void
test_narrow_boundary(void)
{
	unsigned index;

	/* The second half fails once and is limited; the first half is clean. */
	lay_out(1, LARGE_PAGES);
	write_error = EIO;
	fail_low = 2048;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, 2048) == 0);
	CHECK(dirty_pages(2048, LARGE_PAGES) == 2048);

	/* Pages before the limited ones are dirtied, and one limited page is bad. */
	write_error = 0;
	for (index = 1000; index < 2048; index++)
		vm_object_page_store_mark(&pages[index]);
	page_error[3000] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, LARGE_PAGES) == BATCH_PAGES);
	for (index = 1000; index < 2048; index++)
		CHECK(page_written[index] == 2);
}

/* The same, where the pages go through the file. */
static void
test_narrow_boundary_file(void)
{
	unsigned index;

	/* The batch of the bad page is limited. */
	setup(0);
	page_error[20] = EIO;
	CHECK(sync_mount() == EIO);

	/* The pages before it are dirtied, and only the bad page fails. */
	for (index = 8; index < BATCH_PAGES; index++)
		vm_object_page_store_mark(&pages[index]);
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, TEST_PAGES) == 1);
	for (index = 8; index < BATCH_PAGES; index++)
		CHECK(page_written[index] == 2);
}

/* A write a change of contents makes first clears the failures and the limit of its page. */
static void
test_content_forgets(void)
{
	struct vm_object_content content;
	unsigned long irq;

	/* A page that has failed twice and is limited is dirty. */
	setup(0);
	pages[2].write_failures = 2;
	pages[2].write_limit = 1;

	/* A change of its contents writes it. */
	kern_memset(&content, 0, sizeof(content));
	content.inode = &inode;
	content.offset = 2 * PAGE_SIZE;
	content.length = PAGE_SIZE;
	content.generation = 7;
	content.active = 1;
	object.flags |= VM_OBJECT_CONTENT;
	object.content_generation = 7;
	CHECK(vm_object_content_prepare(&content) == 0);
	CHECK((pages[2].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	CHECK(pages[2].write_failures == 0);
	CHECK(pages[2].write_limit == 0);
	irq = spin_lock_irqsave(&object.lock);
	vm_object_content_release_pages_locked(&object, &content);
	spin_unlock_irqrestore(&object.lock, irq);
}

/* A failure that says nothing of the bytes changes neither the count nor the limit. */
static void
test_narrow_passing(void)
{
	setup(0);
	page_error[0] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(pages[0].write_failures == 1);
	CHECK(pages[0].write_limit == 1);
	page_error[0] = ETIMEDOUT;
	CHECK(sync_mount() == ETIMEDOUT);
	CHECK(pages[0].write_failures == 1);
	CHECK(pages[0].write_limit == 1);
}

/* Every other page dirty, and every write failing: each page has its three tries in three syncs. */
static void
test_narrow_sparse(void)
{
	unsigned index;

	lay_out(1, LARGE_PAGES);
	locks_held++;
	for (index = 0; index < LARGE_PAGES; index += 2U)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	write_error = EIO;
	CHECK(syncs_to_end() == 4);
}

/*
 * Lays the object out to be written by one of the three ways through the
 * file, with the answers of its first writes.
 */
static void
lay_out_short(
	int way,
	ssize_t first,
	ssize_t second,
	unsigned count)
{
	setup(way == 2);
	through_file = way == 2;
	answers[0] = first;
	answers[1] = second;
	answer_count = count;
}

/*
 * Writes by one of the three ways through the file: one page alone (0), a
 * batch of a pass (1), or a page of a run the page cache leaves to the
 * file's write (2).
 */
static int
write_by(
	int way)
{
	if (way == 0)
		return vm_object_write_page_data(&object, &pages[1], object.logical_size, 0);
	return sync_mount();
}

/* Checks that the second write was of the rest, from where the first stopped. */
static void
check_rest(
	size_t unit,
	size_t taken)
{
	CHECK(answer_next == 2);
	CHECK(answer_lengths[0] == unit);
	CHECK(answer_offsets[1] == answer_offsets[0] + (off_t)taken);
	CHECK(answer_lengths[1] == unit - taken);
	CHECK(answer_data[1] == answer_data[0] + taken);
}

/*
 * A write that takes part of the bytes is made once more for the rest, and
 * the error of that write is the one told.
 */
static void
test_short_write(
	int way)
{
	static const int errors[] = { ENOSPC, EDQUOT };
	size_t unit;
	size_t half;
	unsigned batches;
	unsigned index;

	/* A batch of a pass is 16 pages; the other ways write one page. */
	unit = PAGE_SIZE;
	if (way == 1)
		unit = BATCH_PAGES * PAGE_SIZE;
	half = unit / 2U;
	batches = TEST_PAGES / BATCH_PAGES;

	/*
	 * The rest finds no room: a page written alone tells that.  A pass
	 * splits the refused batch or run, writes every page of it in smaller
	 * writes, and so succeeds and records nothing.
	 */
	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		lay_out_short(way, (ssize_t)half, -(ssize_t)errors[index], 2);
		if (way == 0) {
			CHECK(write_by(way) == errors[index]);
		} else {
			CHECK(write_by(way) == 0);
			CHECK(file_failures == 0);
			CHECK(mount_failures == 0);
			CHECK(object.writeback_error == 0);
			CHECK(barriers == 1);
		}
		check_rest(unit, half);
		if (way == 1) {
			CHECK(writes == batches + 3U);
			CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
			CHECK(dirty_pages(0, TEST_PAGES) == 0U);
		} else if (way == 2) {
			CHECK(writes == TEST_PAGES + 2U);
			CHECK(dirty_pages(0, TEST_PAGES) == 0U);
		} else {
			CHECK(writes == 2);
			CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
		}
	}

	/* The bytes of the first write are those of the pages written. */
	CHECK(answer_data[0] == (way == 1 ? staging : memory + (way == 0 ? PAGE_SIZE : 0U)));
	CHECK(answer_offsets[0] == (way == 0 ? (off_t)PAGE_SIZE : 0));

	/* The rest is taken: the pages go clean. */
	lay_out_short(way, (ssize_t)half, (ssize_t)(unit - half), 2);
	CHECK(write_by(way) == 0);
	check_rest(unit, half);
	if (way == 0) {
		CHECK(writes == 2);
	} else {
		CHECK(writes == (way == 1 ? batches + 1U : TEST_PAGES + 1U));
		CHECK(dirty_pages(0, TEST_PAGES) == 0);
	}

	/* The rest is short too, or takes nothing: a failure of the bytes. */
	for (index = 0; index < 2; index++) {
		lay_out_short(way, (ssize_t)half, index == 0 ? (ssize_t)(unit / 4U) : 0, 2);
		CHECK(write_by(way) == EIO);
		check_rest(unit, half);
		CHECK(dirty_pages(0, 1) == 1);
	}

	/* A write that takes nothing is not made again. */
	lay_out_short(way, 0, 0, 1);
	CHECK(write_by(way) == EIO);
	CHECK(writes == (way == 1 ? batches : 1U));
	CHECK(dirty_pages(0, 1) == 1);
}

/*
 * One page, the fifth of its batch, has no room: splitting the batch in place
 * writes every other page on the first sync and gives up only the hole at the
 * third sync.
 */
static void
test_part_no_room(
	int error,
	unsigned hole)
{
	unsigned index;

	setup(0);
	takes_part = 1;
	page_error[hole] = error;
	CHECK(sync_mount() == error);
	CHECK(written_pages() == TEST_PAGES - 1U);
	CHECK(dirty_pages(0, TEST_PAGES) == 1U);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == 1U);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);

	/* Every page with room was written. */
	for (index = 0; index < TEST_PAGES; index++) {
		if (index == hole)
			CHECK(page_written[index] == 0);
		else
			CHECK(page_written[index] != 0);
	}
}

/*
 * A batch taken in part, whose rest fails for a reason that says nothing of
 * the medium: its pages carry no mark of a failure, so the pass ends there
 * and none of them goes clean unwritten; the next sync writes them.
 */
static void
test_part_passing(
	int error)
{
	lay_out_short(1, (ssize_t)(BATCH_PAGES * PAGE_SIZE / 2U), -(ssize_t)error, 2);
	CHECK(sync_mount() == error);
	CHECK(writes == 2);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(pages[0].write_failures == 0);
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(written_pages() == TEST_PAGES);
}

/*
 * Many pages without room, each among pages with room: every failed sync
 * counts against a page, so the syncs end within three for each page.
 */
static void
test_part_ends(
	int error)
{
	unsigned index;

	setup(0);
	takes_part = 1;
	for (index = 1; index < TEST_PAGES; index += 3U)
		page_error[index] = error;
	CHECK(syncs_to_end() <= 3U * TEST_PAGES + 1U);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
}

/* Reads three pages through the object with shortages on some of them. */
static int
read_three(
	unsigned short_second,
	unsigned short_third,
	int answer,
	ssize_t *count)
{
	static char out[3 * PAGE_SIZE];
	unsigned index;
	int error;

	setup(0);
	kern_memset(out, 0, sizeof(out));
	for (index = 0; index < 3; index++)
		kern_memset(memory + index * PAGE_SIZE, 'a' + (int)index, PAGE_SIZE);
	kern_memset(fault_short, 0, sizeof(fault_short));
	fault_short[1] = short_second;
	fault_short[2] = short_third;
	wait_answer = answer;
	read_waits = 0;
	read_waits_fresh = 0;
	*count = -1;
	error = vm_object_read_coherent(&inode, 0, out, sizeof(out), count);
	if (*count == (ssize_t)sizeof(out)) {
		CHECK(out[0] == 'a');
		CHECK(out[PAGE_SIZE] == 'b');
		CHECK(out[2 * PAGE_SIZE] == 'c');
	}
	CHECK(locks_held == 0);
	CHECK(object.active_operations == 0);
	return error;
}

/*
 * A read of a file that runs short of memory waits for it, also with bytes
 * already copied, and times the wait afresh for every page that went on.
 */
static void
test_read_waits(void)
{
	ssize_t count;

	/* A page short twice after the first one was copied is waited for. */
	CHECK(read_three(2, 0, 0, &count) == 0);
	CHECK(count == 3 * PAGE_SIZE);
	CHECK(read_waits == 2);
	CHECK(read_waits_fresh == 1);

	/* A later shortage times its own wait. */
	CHECK(read_three(1, 1, 0, &count) == 0);
	CHECK(count == 3 * PAGE_SIZE);
	CHECK(read_waits == 2);
	CHECK(read_waits_fresh == 2);

	/* A wait that gives up leaves a short read of what was copied. */
	CHECK(read_three(1, 0, ENOMEM, &count) == 0);
	CHECK(count == PAGE_SIZE);
	CHECK(read_waits == 1);
}

/* The write-backs that nobody waits for. */
enum background {
	BACKGROUND_WRITER,
	BACKGROUND_REAPER,
	BACKGROUND_RECLAIM,
	BACKGROUND_JOURNAL
};

/* Runs one of them over the object; reclaim takes the first page alone. */
static int
run_background(
	enum background kind)
{
	switch (kind) {
	case BACKGROUND_WRITER:
		return write_behind();
	case BACKGROUND_REAPER:
		return vm_object_sync_inode_background(&inode);
	case BACKGROUND_RECLAIM:
		return vm_object_sync_range_internal(&object, 0, PAGE_SIZE,
		    MS_SYNC | MS_INVALIDATE | VM_OBJECT_SYNC_TRY |
		    VM_OBJECT_SYNC_BACKGROUND, 0, 0, 0);
	default:
		return vm_object_write_inode_range(&inode, 0,
		    (size_t)TEST_PAGES * PAGE_SIZE, 0);
	}
}

/* A lack of memory in the background records nothing, and any other failure stays. */
static void
test_background_short(
	enum background kind)
{
	unsigned recorded;

	/* Short of memory, then written: no sync has anything to report. */
	setup(0);
	write_error = ENOMEM;
	CHECK(run_background(kind) == ENOMEM);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
	CHECK(object.writeback_error == 0);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	write_error = 0;
	CHECK(run_background(kind) == 0);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	CHECK(vm_object_sync_inode(&inode) == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);

	/* A failure of the volume is recorded, and a lack of memory after it does not take its place. */
	setup(0);
	write_error = EIO;
	CHECK(run_background(kind) == EIO);
	CHECK(file_failures != 0);
	CHECK(mount_failures != 0);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);
	recorded = file_failures;
	write_error = ENOMEM;
	CHECK(run_background(kind) == ENOMEM);
	CHECK(file_failures == recorded);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);

	/* Nor does a lack of memory before it hide one. */
	setup(0);
	write_error = ENOMEM;
	CHECK(run_background(kind) == ENOMEM);
	write_error = EIO;
	CHECK(run_background(kind) == EIO);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);
}

/* The reaper's sync that ran short keeps the object without a record; another failure is settled as before. */
static void
test_background_settle(void)
{
	setup(0);
	write_error = ENOMEM;
	CHECK(run_background(BACKGROUND_REAPER) == ENOMEM);
	CHECK(unrecorded_settles == 1);
	CHECK(settles == 0);
	write_error = EIO;
	CHECK(run_background(BACKGROUND_REAPER) == EIO);
	CHECK(unrecorded_settles == 1);
	CHECK(settles == 1);

	/* A sync somebody waits for settles with the record, a lack of memory or not. */
	write_error = ENOMEM;
	CHECK(vm_object_sync_inode(&inode) == ENOMEM);
	CHECK(unrecorded_settles == 1);
	CHECK(settles == 2);
}

/* A batch that fails for its own bytes and one short of memory in one pass: the failure of the bytes stays. */
static void
test_background_both(void)
{
	setup(0);
	page_error[0] = EIO;
	page_error[BATCH_PAGES] = ENOMEM;
	CHECK(write_behind() == EIO);
	CHECK(file_failures != 0);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);
}

/*
 * A barrier that runs short of memory in the background records nothing: the
 * pages stay dirty, so that the next sync writes them and waits again.
 */
static void
test_background_barrier(
	enum background kind)
{
	setup(0);
	barrier_error = ENOMEM;
	CHECK(run_background(kind) == ENOMEM);
	CHECK(barriers == 1);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
	CHECK(object.writeback_error == 0);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	barrier_error = 0;
	CHECK(vm_object_sync_inode(&inode) == 0);
	CHECK(barriers == 2);
	CHECK(dirty_pages(0, TEST_PAGES) == 0);
	CHECK(page_written[0] == 2);

	/* A barrier the volume failed is recorded. */
	setup(0);
	barrier_error = EIO;
	CHECK(run_background(kind) == EIO);
	CHECK(file_failures != 0);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);
}

/* With nothing left to write, an older failure keeps the barrier to be waited for again. */
static void
test_background_barrier_again(void)
{
	unsigned index;

	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	locks_held--;
	object.writeback_error = EIO;
	barrier_error = ENOMEM;
	CHECK(run_background(BACKGROUND_REAPER) == ENOMEM);
	CHECK(object.writeback_error == EIO);
	CHECK(file_failures == 0);
	barrier_error = 0;
	CHECK(run_background(BACKGROUND_REAPER) == 0);
	CHECK(barriers == 2);
	CHECK(object.writeback_error == 0);
}

/*
 * A foreground sync that hits a passing error still remembers it on the
 * object (unlike background ENOMEM), but does not record it against the file
 * or mount so an unacknowledged EIO is never overwritten; if a pass actually
 * drops dirty pages under a passing error, EIO is recorded instead.
 */
static void
test_waited_short(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	unsigned index;

	setup(0);
	write_error = ENOMEM;
	CHECK(sync_mount() == ENOMEM);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
	CHECK(object.writeback_error == ENOMEM);

	setup(0);
	write_error = ENOMEM;
	CHECK(vm_object_sync_range(&object, 0, SIZE_MAX, MS_SYNC) == ENOMEM);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
	CHECK(object.writeback_error == ENOMEM);

	/* EIO followed by each passing error preserves EIO on file and mount. */
	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		setup(0);
		write_error = EIO;
		CHECK(sync_mount() == EIO);
		CHECK(file_failures == 1);
		CHECK(mount_failures == 1);
		CHECK(last_failure == EIO);

		write_error = passing[index];
		CHECK(sync_mount() == passing[index]);
		CHECK(file_failures == 1);
		CHECK(mount_failures == 1);
		CHECK(last_failure == EIO);

		/* Also on settle_written() barrier via msync(). */
		setup(0);
		CHECK(write_behind() == 0);
		barrier_error = EIO;
		CHECK(msync_page() == EIO);
		CHECK(file_failures == 1);
		CHECK(mount_failures == 1);
		CHECK(last_failure == EIO);
		barrier_error = passing[index];
		CHECK(msync_page() == passing[index]);
		CHECK(file_failures == 1);
		CHECK(mount_failures == 1);
		CHECK(last_failure == EIO);

		/* Giving up a dirty page during a passing-error pass records EIO. */
		setup(0);
		object.store_mapped = 1;
		pages[0].flags |= VM_OBJECT_PAGE_WRITE_FAILED;
		pages[0].write_failures = VM_OBJECT_WRITE_FAILURES_MAX - 1U;
		write_error = passing[index];
		CHECK(sync_mount() == passing[index]);
		CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES - 1U);
		CHECK(file_failures == 1);
		CHECK(mount_failures == 1);
		CHECK(last_failure == EIO);
		CHECK(object.lost_error == EIO);
	}
}

/* A wait that gives up before the first byte reports the shortage. */
static void
test_read_gives_up(void)
{
	ssize_t count;
	static char out[PAGE_SIZE];

	setup(0);
	kern_memset(fault_short, 0, sizeof(fault_short));
	fault_short[0] = 1;
	wait_answer = ENOMEM;
	read_waits = 0;
	count = -1;
	CHECK(vm_object_read_coherent(&inode, 0, out, sizeof(out), &count) == ENOMEM);
	CHECK(read_waits == 1);
	CHECK(object.active_operations == 0);
}

/*
 * Checks in-place splitting of batches refused with ENOSPC or EDQUOT.
 */

/* Verifies that no unwritten, unmarked page has been cleaned. */
static void
check_no_silent_clean(void)
{
	unsigned index;

	for (index = 0; index < page_total; index++) {
		if ((pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0)
			CHECK(page_written[index] != 0);
	}
}

/*
 * A 16-page batch whose leading page has no room: one sync writes the
 * trailing 15 pages and marks only the hole once; three syncs give up only
 * that single page.
 */
static void
test_split_leading_hole(
	int error,
	int cache_writes)
{
	unsigned index;

	lay_out(cache_writes, BATCH_PAGES);
	page_error[0] = error;

	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, BATCH_PAGES) == 1U);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(pages[0].write_failures == 1U);
	for (index = 1U; index < BATCH_PAGES; index++) {
		CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0);
		CHECK(page_written[index] == 1U);
		CHECK(pages[index].write_failures == 0U);
	}

	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, BATCH_PAGES) == 1U);
	CHECK(pages[0].write_failures == 2U);

	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
	CHECK(page_written[0] == 0U);
	CHECK(written_pages() == BATCH_PAGES - 1U);

	CHECK(sync_mount() == 0);
	CHECK(written_pages() == BATCH_PAGES - 1U);
}

/*
 * Holes at the start, middle, end, and every other page across both scratch
 * and page-cache run paths, including fallback through file writes.
 */
static void
test_split_patterns(
	int error,
	int cache_writes)
{
	static const unsigned single_holes[] = { 0U, 7U, 15U, 20U, 63U };
	unsigned hole_index;
	unsigned index;

	/* Single hole at start, middle, and end of batches. */
	for (hole_index = 0; hole_index < sizeof(single_holes) / sizeof(single_holes[0]); hole_index++) {
		setup(cache_writes);
		page_error[single_holes[hole_index]] = error;
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, TEST_PAGES) == 1U);
		CHECK(pages[single_holes[hole_index]].write_failures == 1U);
		CHECK(written_pages() == TEST_PAGES - 1U);
		CHECK(sync_mount() == error);
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, TEST_PAGES) == 0U);
		CHECK(written_pages() == TEST_PAGES - 1U);
		CHECK(sync_mount() == 0);
	}

	/* Every other page is a hole. */
	setup(cache_writes);
	for (index = 0; index < TEST_PAGES; index += 2U)
		page_error[index] = error;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES / 2U);
	CHECK(written_pages() == TEST_PAGES / 2U);
	for (index = 0; index < TEST_PAGES; index++) {
		if ((index & 1U) == 0U) {
			CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0);
			CHECK(pages[index].write_failures == 1U);
		} else {
			CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0);
			CHECK(page_written[index] == 1U);
		}
	}
	/*
	 * After sync 1 only the 32 non-adjacent hole pages remain (1 page per
	 * batch), each with write_failures == 1, so sync 2 marks all 32 to 2,
	 * sync 3 drops all 32, and sync 4 succeeds.
	 */
	CHECK(syncs_to_end() == 3U);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);
	CHECK(written_pages() == TEST_PAGES / 2U);

	/* Run path falling back through file writes also splits cleanly. */
	if (cache_writes) {
		lay_out(1, BATCH_PAGES);
		through_file = 1;
		page_error[0] = error;
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, BATCH_PAGES) == 1U);
		CHECK(written_pages() == BATCH_PAGES - 1U);
		CHECK(pages[0].write_failures == 1U);
	}
}

/* Large run (max run size 2048 pages) with one hole completes in O(log N) writes. */
static void
test_split_large_run_bound(
	int error)
{
	static const unsigned positions[] = { 0U, 1000U, 2047U };
	unsigned pos_index;

	for (pos_index = 0; pos_index < sizeof(positions) / sizeof(positions[0]); pos_index++) {
		lay_out(1, LARGE_PAGES);
		page_error[positions[pos_index]] = error;
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, LARGE_PAGES) == 1U);
		CHECK(pages[positions[pos_index]].write_failures == 1U);
		CHECK(written_pages() == LARGE_PAGES - 1U);
		CHECK(writes <= 64U);
	}
}

/*
 * When every page has no room, the pass stops after the first batch, later
 * batches remain untouched (write_failures == 0), and repeated syncs finish.
 */
static void
test_split_all_holes(
	int error,
	int cache_writes)
{
	unsigned batch_size;
	unsigned index;

	if (cache_writes) {
		lay_out(1, LARGE_PAGES);
		batch_size = VM_OBJECT_WRITE_RUN_PAGES;
	} else {
		setup(0);
		batch_size = BATCH_PAGES;
	}
	write_error = error;

	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, page_total) == page_total);
	for (index = 0; index < batch_size; index++)
		CHECK(pages[index].write_failures == 1U);
	for (index = batch_size; index < page_total; index++)
		CHECK(pages[index].write_failures == 0U);

	/*
	 * Sync 1 already marked batch 0; each subsequent sync advances through
	 * previously failed batches and stops at the next untouched batch, so
	 * B batches finish in B + 2 more syncs (B + 1 failing plus 1 clean).
	 */
	CHECK(syncs_to_end() == page_total / batch_size + 2U);
	CHECK(dirty_pages(0, page_total) == 0U);
	CHECK(written_pages() == 0U);
}

/* Once room frees up, the remaining hole pages are written cleanly. */
static void
test_split_room_returns(
	int error,
	int cache_writes)
{
	setup(cache_writes);
	page_error[0] = error;
	page_error[19] = error;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == 2U);
	CHECK(written_pages() == TEST_PAGES - 2U);

	page_error[0] = 0;
	page_error[19] = 0;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);
	CHECK(written_pages() == TEST_PAGES);
	CHECK(pages[0].write_failures == 0U);
	CHECK(pages[19].write_failures == 0U);
}

/*
 * EIO, EROFS, ETIMEDOUT, and failing_limit_ms timeout encountered while
 * splitting never leave an unwritten, unmarked page clean.
 */
static void
test_split_interrupting_errors(
	int error)
{
	/* EIO encountered mid-split: stops splitting and finishes pass safely. */
	setup(0);
	page_error[0] = error;
	page_error[1] = EIO;
	CHECK(sync_mount() == error);
	check_no_silent_clean();
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(pages[0].write_failures == 1U);
	CHECK((pages[1].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(pages[1].write_failures == 1U);
	CHECK(written_pages() == TEST_PAGES - 2U);

	/* EROFS encountered mid-split: outweighs ENOSPC/EDQUOT and gives all up. */
	setup(0);
	page_error[0] = error;
	page_error[5] = EROFS;
	barrier_error = EROFS;
	CHECK(sync_mount() == EROFS);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);
	CHECK(sync_mount() == 0);

	/* ETIMEDOUT mid-split: stops pass with *written_end = 0; no page cleaned. */
	setup(0);
	page_error[4] = error;
	page_error[6] = ETIMEDOUT;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(pages[4].write_failures == 1U);
	CHECK(pages[6].write_failures == 0U);
	CHECK(pages[7].write_failures == 0U);

	/* Timeout on a >=2-page split retry after batch 0 succeeded. */
	setup(0);
	page_error[BATCH_PAGES] = error;
	failing_takes = 4000;
	CHECK(sync_mount() == error);
	check_no_silent_clean();
	CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
	CHECK(dirty_pages(BATCH_PAGES, TEST_PAGES) == TEST_PAGES - BATCH_PAGES);
	CHECK(pages[BATCH_PAGES].write_failures == 0U);

	/* Timeout mid-split after pages [0..3] succeeded and [4..7] fails. */
	setup(0);
	page_error[4] = error;
	failing_takes = 3000;
	CHECK(sync_mount() == error);
	check_no_silent_clean();
	CHECK(dirty_pages(0, 4U) == 0U);
	CHECK(dirty_pages(4U, TEST_PAGES) == TEST_PAGES - 4U);
	CHECK(pages[4].write_failures == 0U);

	/* Timeout right after a 1-page ENOSPC mark inside split. */
	setup(0);
	page_error[0] = error;
	page_error[5] = error;
	failing_takes = 2000;
	CHECK(sync_mount() == error);
	check_no_silent_clean();
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(pages[0].write_failures == 1U);
	CHECK(pages[1].write_failures == 0U);

	/*
	 * Very slow full volume still makes progress and terminates: after the
	 * 60 s failure exceeds the 10 s limit, each pass probes only the
	 * leading page and marks that single page, so dropping all TEST_PAGES
	 * takes VM_OBJECT_WRITE_FAILURES_MAX * TEST_PAGES failed syncs plus 1
	 * final clean sync.
	 */
	setup(0);
	write_error = error;
	failing_takes = 60000;
	CHECK(syncs_to_end() == VM_OBJECT_WRITE_FAILURES_MAX * TEST_PAGES + 1U);
	CHECK(dirty_pages(0, TEST_PAGES) == 0U);
}

/*
 * Slow ENOSPC/EDQUOT failures (400, 1000, 1500, and 5000 ms) with one hole at
 * the start, middle, or end of a 16-page scratch batch or 2048-page run lose
 * only the single hole page in both background and waited syncs.
 */
static void
test_split_slow_single_hole(
	int error)
{
	static const uint64_t delays[] = { 400U, 1000U, 1500U, 5000U };
	static const unsigned sizes[] = { BATCH_PAGES, VM_OBJECT_WRITE_RUN_PAGES };
	static const unsigned holes_small[] = { 0U, BATCH_PAGES / 2U, BATCH_PAGES - 1U };
	static const unsigned holes_large[] = { 0U, 1500U, VM_OBJECT_WRITE_RUN_PAGES - 1U };
	unsigned delay_index;
	unsigned size_index;
	unsigned hole_index;
	unsigned background;
	unsigned total;
	unsigned hole;
	unsigned syncs;
	unsigned index;

	/* Tests every combination of delay, size, hole position, and sync mode. */
	for (size_index = 0; size_index < sizeof(sizes) / sizeof(sizes[0]); size_index++) {
		total = sizes[size_index];
		for (delay_index = 0; delay_index < sizeof(delays) / sizeof(delays[0]); delay_index++) {
			for (hole_index = 0; hole_index < 3U; hole_index++) {
				if (size_index == 0U)
					hole = holes_small[hole_index];
				else
					hole = holes_large[hole_index];

				for (background = 0; background < 2U; background++) {
					lay_out((int)size_index, total);
					page_error[hole] = error;
					failing_takes = delays[delay_index];

					/* Drives the write-back to completion in background or sync mode. */
					if (background != 0U)
						syncs = background_syncs_to_end();
					else
						syncs = syncs_to_end();

					CHECK(syncs < 10000U);
					CHECK(dirty_pages(0, total) == 0U);
					CHECK(written_pages() == total - 1U);
					CHECK(page_written[hole] == 0U);

					/* Verifies every page with room was written to the volume. */
					for (index = 0; index < total; index++) {
						if (index != hole)
							CHECK(page_written[index] != 0U);
					}
				}
			}
		}
	}

	/*
	 * Once a single slow refusal already exhausts the failure budget, the
	 * pass jumps directly to a 1-page probe (2 writes total) and marks
	 * only the leading hole page instead of halving through the whole run.
	 */
	lay_out(1, VM_OBJECT_WRITE_RUN_PAGES);
	page_error[0] = error;
	failing_takes = 1000;
	CHECK(write_behind() == error);
	CHECK(writes == 2U);
	CHECK(pages[0].write_failures == 1U);
	CHECK(pages[1].write_failures == 0U);
	CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == VM_OBJECT_WRITE_RUN_PAGES);
}

/*
 * Scattered 8-page hole groups (16 groups and 128 groups) across a 2048-page
 * run finish in at most 5 syncs, lose only the holes, count at most one
 * failure per page per pass, and still honor failing_limit_ms when slow.
 */
static void
test_split_scattered_hole_groups(
	int error)
{
	static const unsigned group_counts[] = { 16U, 128U };
	unsigned count_index;
	unsigned groups;
	unsigned index;
	unsigned hole_pages;
	unsigned syncs;
	unsigned background;

	for (count_index = 0; count_index < sizeof(group_counts) / sizeof(group_counts[0]); count_index++) {
		groups = group_counts[count_index];
		hole_pages = groups * 8U;
		lay_out(1, VM_OBJECT_WRITE_RUN_PAGES);

		/* Places groups of 8 holes separated by 8 writable pages. */
		for (index = 0; index < groups * 16U; index++) {
			if ((index / 8U) % 2U == 0U)
				page_error[index] = error;
		}

		/* Sync 1 writes every page with room and marks every hole once. */
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == hole_pages);
		CHECK(written_pages() == VM_OBJECT_WRITE_RUN_PAGES - hole_pages);
		for (index = 0; index < VM_OBJECT_WRITE_RUN_PAGES; index++) {
			if (page_error[index] != 0) {
				CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0);
				CHECK(pages[index].write_failures == 1U);
			} else {
				CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0);
				CHECK(page_written[index] == 1U);
			}
		}

		/* Sync 2 counts every repeated hole group once more without dropping early. */
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == hole_pages);
		for (index = 0; index < VM_OBJECT_WRITE_RUN_PAGES; index++) {
			if (page_error[index] != 0) {
				CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0);
				CHECK(pages[index].write_failures == 2U);
			}
		}

		/* Sync 3 drops every hole group, and sync 4 succeeds cleanly. */
		CHECK(sync_mount() == error);
		CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == 0U);
		CHECK(written_pages() == VM_OBJECT_WRITE_RUN_PAGES - hole_pages);
		CHECK(sync_mount() == 0);
		for (index = 0; index < VM_OBJECT_WRITE_RUN_PAGES; index++) {
			if (page_error[index] != 0)
				CHECK(page_written[index] == 0U);
			else
				CHECK(page_written[index] == 1U);
		}

		/* The same run ends within 5 syncs, waited for and behind, losing the holes alone. */
		for (background = 0; background < 2U; background++) {
			lay_out(1, VM_OBJECT_WRITE_RUN_PAGES);
			for (index = 0; index < groups * 16U; index++) {
				if ((index / 8U) % 2U == 0U)
					page_error[index] = error;
			}
			if (background != 0U)
				syncs = background_syncs_to_end();
			else
				syncs = syncs_to_end();
			CHECK(syncs <= 5U);
			CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == 0U);
			CHECK(written_pages() == VM_OBJECT_WRITE_RUN_PAGES - hole_pages);
		}
	}

	/* Time limit still cuts short a slow pass over repeated scattered holes. */
	lay_out(1, VM_OBJECT_WRITE_RUN_PAGES);
	for (index = 0; index < VM_OBJECT_WRITE_RUN_PAGES; index++) {
		if ((index / 8U) % 2U == 0U)
			page_error[index] = error;
	}
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == 1024U);
	writes = 0;
	failing_takes = 100;
	CHECK(sync_mount() == error);
	CHECK(writes <= 110U);
	CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == 1024U);
	CHECK(syncs_to_end() < 1000U);
	CHECK(dirty_pages(0, VM_OBJECT_WRITE_RUN_PAGES) == 0U);
	CHECK(written_pages() == 1024U);
}

/*
 * Verifies that one pass never marks the same page failed more than once, and
 * that once a repeated leading batch has already marked a page, a subsequent
 * slow multi-page split refusal stops without probing further.
 */
static void
test_split_single_mark_per_pass(
	int error)
{
	unsigned index;

	/*
	 * Sparse 1-page batch 0 ([0]) followed by multi-page batch 1 ([2..15]):
	 * sync 1 marks page 0 once and stops; sync 2 advances past page 0
	 * (marking it a second time, marked_failed == 1, pages_written == 0)
	 * and hits the 10 s limit on [2..15], stopping at page 2 without
	 * probing page 2.
	 */
	lay_out(0, BATCH_PAGES);
	locks_held++;
	vm_object_clear_page_dirty_locked(&pages[1]);
	locks_held--;
	page_error[0] = error;
	page_error[2] = error;
	CHECK(sync_mount() == error);
	CHECK(pages[0].write_failures == 1U);
	CHECK(pages[2].write_failures == 0U);

	writes = 0;
	failing_takes = 5000;
	CHECK(sync_mount() == error);
	CHECK(writes == 2U);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(pages[0].write_failures == 2U);
	CHECK(pages[2].write_failures == 0U);
	for (index = 2U; index < BATCH_PAGES; index++)
		CHECK((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0);

	/* Third sync drops page 0 and leaves page 2 at write_failures == 1, never >= 2. */
	failing_takes = 0;
	CHECK(sync_mount() == error);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	CHECK(page_written[0] == 0U);
	CHECK((pages[2].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(pages[2].write_failures == 1U);
	CHECK(written_pages() == BATCH_PAGES - 3U);
}

/* Gives the volume its room back once it has refused one write. */
static void
room_returns_after_first_write(
	unsigned first,
	unsigned count)
{
	(void)first;
	(void)count;
	if (writes >= 2U)
		kern_memset(page_error, 0, sizeof(page_error));
}

/*
 * A batch refused for lack of room whose pages are all written in smaller
 * batches is no failure: the sync succeeds and records nothing, whether the
 * refusal was quick or took longer than a pass may spend on failures.
 */
static void
test_split_success_is_no_failure(
	int error,
	int cache_writes)
{
	static const uint64_t delays[] = { 0U, 60000U };
	unsigned delay_index;
	unsigned index;

	for (delay_index = 0; delay_index < sizeof(delays) / sizeof(delays[0]); delay_index++) {
		lay_out(cache_writes, BATCH_PAGES);
		page_error[0] = error;
		failing_takes = delays[delay_index];
		during_write = room_returns_after_first_write;
		CHECK(sync_mount() == 0);
		during_write = NULL;
		CHECK(writes >= 2U);
		CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
		CHECK(written_pages() == BATCH_PAGES);
		for (index = 0; index < BATCH_PAGES; index++)
			CHECK(pages[index].write_failures == 0U);
		CHECK(file_failures == 0);
		CHECK(mount_failures == 0);
		CHECK(object.writeback_error == 0);
		CHECK(barriers == 1);
	}
}

/*
 * A refusal for lack of room that the split got around does not stand for a
 * later failure, and a failure inside a split is told as the refusal that
 * opened it only when the pass stops with the refused pages unwritten.
 */
static void
test_split_report_after_split(
	int error)
{
	unsigned index;

	/* The split gets around the refusal of batch 0; batch 1 then times out. */
	lay_out_short(1, (ssize_t)(8U * PAGE_SIZE), -(ssize_t)error, 2);
	page_error[BATCH_PAGES] = ETIMEDOUT;
	CHECK(sync_mount() == ETIMEDOUT);
	check_no_silent_clean();

	/* The same, with a failure of the bytes: that is what is recorded. */
	lay_out_short(1, (ssize_t)(8U * PAGE_SIZE), -(ssize_t)error, 2);
	page_error[BATCH_PAGES] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(last_failure == EIO);
	CHECK(object.writeback_error == EIO);
	check_no_silent_clean();

	/*
	 * The first half of a refused batch times out before any page was
	 * marked: the pass stops with every page unwritten, and reports the
	 * refusal.
	 */
	lay_out_short(1, -(ssize_t)error, -(ssize_t)ETIMEDOUT, 2);
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == TEST_PAGES);
	CHECK(file_failures == 1);
	CHECK(last_failure == error);
	for (index = 0; index < TEST_PAGES; index++)
		CHECK(pages[index].write_failures == 0U);

	/* A failure of the bytes of the first half ends the split and is the one told. */
	lay_out_short(1, -(ssize_t)error, -(ssize_t)EIO, 2);
	CHECK(sync_mount() == EIO);
	CHECK(last_failure == EIO);
	CHECK(pages[0].write_failures == 1U);
	CHECK(pages[8].write_failures == 0U);
	CHECK(dirty_pages(0, TEST_PAGES) == 8U);
	check_no_silent_clean();
}

/* Hook state for concurrent modification during split. */
static int redirty_done;

/* Simulates another thread writing new bytes into page 1 during split. */
static void
redirty_page_one_on_write(
	unsigned first,
	unsigned count)
{
	if (!redirty_done && first == 1U && count == 1U) {
		redirty_done = 1;
		memory[1U * PAGE_SIZE] = (char)0x7a;
		vm_object_page_store_mark(&pages[1]);
	}
}

/*
 * Pages written twice during a partial-write split carry identical bytes,
 * and a page rewritten by another thread during splitting stays dirty so its
 * new bytes are written by the next sync.
 */
static void
test_split_repeat_and_concurrent(
	int error)
{
	/* Partial writes rewrite pages [0..3] with identical bytes. */
	setup(0);
	takes_part = 1;
	page_error[4] = error;
	CHECK(sync_mount() == error);
	CHECK(page_written[0] >= 2U);
	CHECK(written_mismatch == 0U);
	CHECK(dirty_pages(0, TEST_PAGES) == 1U);
	CHECK((pages[4].flags & VM_OBJECT_PAGE_DIRTY) != 0);

	/* Concurrent rewrite of page 1 during split keeps page 1 dirty. */
	lay_out(0, BATCH_PAGES);
	page_error[0] = error;
	redirty_done = 0;
	during_write = redirty_page_one_on_write;
	CHECK(sync_mount() == error);
	during_write = NULL;
	CHECK(redirty_done == 1);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK((pages[1].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK(dirty_pages(2U, BATCH_PAGES) == 0U);

	/* Next sync writes the new bytes of page 1 cleanly. */
	page_error[0] = 0;
	CHECK(sync_mount() == 0);
	CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
	CHECK(written_byte[1] == (unsigned char)0x7a);
}

/*
 * A single-page ENOSPC/EDQUOT failure during splitting must not lift
 * write_limit on later batches that were narrowed by an earlier EIO.
 */
static void
test_split_keeps_other_limits(
	int error)
{
	unsigned index;

	setup(0);
	page_error[20] = EIO;
	CHECK(sync_mount() == EIO);
	CHECK(dirty_pages(0, BATCH_PAGES) == 0U);
	CHECK(dirty_pages(BATCH_PAGES, 2U * BATCH_PAGES) == BATCH_PAGES);
	CHECK(pages[20].write_limit == 1U);

	/* Re-dirty batch 0 with a single ENOSPC hole; batch 1 keeps write_limit 1. */
	for (index = 0; index < BATCH_PAGES; index++)
		vm_object_page_store_mark(&pages[index]);
	page_error[0] = error;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, TEST_PAGES) == 2U);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK((pages[20].flags & VM_OBJECT_PAGE_DIRTY) != 0);
}

/*
 * Non-splitting 1-page batches: a 1-page ENOSPC/EDQUOT with no bytes written
 * stops the pass, whereas a 1-page partial write continues to later batches.
 */
static void
test_single_page_no_room(
	int error)
{
	unsigned index;

	/* Sparse dirty pages (1 page per batch): ENOSPC/EDQUOT stops at page 0. */
	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++) {
		if (index != 0U && index != 2U && index != 4U)
			vm_object_clear_page_dirty_locked(&pages[index]);
	}
	locks_held--;
	write_error = error;
	CHECK(sync_mount() == error);
	CHECK(writes == 1U);
	CHECK(pages[0].write_failures == 1U);
	CHECK(pages[2].write_failures == 0U);
	CHECK(pages[4].write_failures == 0U);

	/* Sparse dirty pages where page 0 takes half a page before ENOSPC/EDQUOT. */
	setup(0);
	locks_held++;
	for (index = 0; index < TEST_PAGES; index++) {
		if (index != 0U && index != 2U)
			vm_object_clear_page_dirty_locked(&pages[index]);
	}
	locks_held--;
	answers[0] = PAGE_SIZE / 2;
	answers[1] = -(ssize_t)error;
	answer_count = 2;
	CHECK(sync_mount() == error);
	CHECK(dirty_pages(0, 1U) == 1U);
	CHECK(dirty_pages(2U, 3U) == 0U);
	CHECK(page_written[2] == 1U);
}

/* Lays out count independent objects of per pages on volume, every page dirty. */
static void
multi_lay_out_pages(
	unsigned count,
	unsigned per)
{
	struct vm_object_page *page;
	unsigned index;
	unsigned within;
	unsigned slot;

	CHECK(count > 0 && count <= MULTI_OBJECTS);
	CHECK(per > 0 && count * per <= MULTI_PAGES_MAX);
	multi_count = count;
	multi_per = per;
	multi_refused_ms = 0;
	kern_memset(multi_refused, 0, sizeof(multi_refused));
	multi_shutdown_active = 0;
	multi_shutdown_pass_num = 0;
	multi_order_count = 0;
	multi_stop_logs = 0;
	multi_last_stop_log[0] = '\0';

	/* Resets the shared mount and counters. */
	kern_memset(&volume, 0, sizeof(volume));
	kern_strcpy(volume.m_path, "/mnt/test");
	writer_ops.fsync = writer_fsync;
	shared_objects = NULL;
	kern_memset(object_hash, 0, sizeof(object_hash));
	object_registry_generation = count;
	now = 1;
	writes = 0;
	barriers = 0;
	file_failures = 0;
	mount_failures = 0;
	last_failure = 0;
	page_io = 0;
	through_file = 0;
	takes_part = 0;
	answer_count = 0;
	answer_next = 0;
	during_barrier = NULL;
	during_sleep = NULL;
	during_write = NULL;
	stored_behind = NULL;
	cache_full = 0;

	/* Builds objects 0..count-1 with generations 1..count. */
	for (index = 0; index < count; index++) {
		kern_memset(&multi_objects[index], 0, sizeof(multi_objects[index]));
		kern_memset(&multi_inodes[index], 0, sizeof(multi_inodes[index]));
		kern_memset(&multi_writers[index], 0, sizeof(multi_writers[index]));
		multi_error[index] = 0;
		multi_delay_ms[index] = 0;
		multi_writes[index] = 0;
		multi_visits[index] = 0;

		multi_inodes[index].i_ino = index + 1U;
		multi_inodes[index].i_mount = &volume;
		multi_writers[index].f_ops = &writer_ops;

		multi_objects[index].inode = &multi_inodes[index];
		multi_objects[index].write_file = &multi_writers[index];
		multi_objects[index].file = &multi_writers[index];
		multi_objects[index].logical_size = (off_t)per * PAGE_SIZE;
		multi_objects[index].registry_generation = index + 1U;
		refcount_init(&multi_objects[index].refs, 1);

		for (within = 0; within < per; within++) {
			slot = index * per + within;
			page = &multi_pages[slot];
			kern_memset(page, 0, sizeof(*page));
			page->owner = &multi_objects[index];
			page->offset = (off_t)within * PAGE_SIZE;
			page->pmem.paddr = (hal_physaddr_t)slot * PAGE_SIZE;
			page->pmem.size = PAGE_SIZE;
			memory[slot * PAGE_SIZE] = (char)(0x30U + (slot & 0x3fU));
			vm_object_page_store_mark(page);
		}

		multi_objects[index].next = shared_objects;
		shared_objects = &multi_objects[index];
		multi_objects[index].hash_next = object_hash[0];
		object_hash[0] = &multi_objects[index];
	}
}

/* Lays out count independent one-page objects on volume, each dirty. */
static void
multi_lay_out(
	unsigned count)
{
	multi_lay_out_pages(count, 1U);
}

/* Re-dirties every object in the multi-file fixture and clears per-pass visit logs. */
static void
multi_reset_pass_trace(
	int redirty)
{
	unsigned index;

	multi_order_count = 0;
	multi_stop_logs = 0;
	multi_last_stop_log[0] = '\0';
	for (index = 0; index < multi_count; index++) {
		multi_visits[index] = 0;
		if (redirty) {
			CHECK(multi_per == 1U);
			multi_pages[index].write_failures = 0;
			multi_pages[index].write_limit = 0;
			vm_object_page_store_mark(&multi_pages[index]);
		}
	}
}

/*
 * 100 files each failing in 10 s: one recorded mount sync stops at 30-40 s
 * with an error and logs one line with the mount path and elapsed ms.
 */
static void
test_mount_failing_limit_100(void)
{
	uint64_t started;
	uint64_t elapsed;
	unsigned index;
	int error;

	/* 100 files failing in 10 s each: stops after 3 files at 30 s. */
	multi_lay_out(100U);
	for (index = 0; index < 100U; index++) {
		multi_error[index] = EIO;
		multi_delay_ms[index] = 10000ULL;
	}
	started = now;
	error = sync_mount();
	elapsed = now - started;
	CHECK(error == EIO);
	CHECK(elapsed >= 30000ULL && elapsed <= 40000ULL);
	CHECK(multi_order_count == 3U);
	CHECK(multi_order[0] == 0U && multi_order[1] == 1U && multi_order[2] == 2U);
	CHECK(multi_stop_logs == 1U);
	CHECK(strstr(multi_last_stop_log, "/mnt/test") != NULL);
	CHECK(strstr(multi_last_stop_log, "30000") != NULL);

	/* 100 files failing in 12 s each: stops after 3 files at 36 s (still 30-40 s). */
	multi_lay_out(100U);
	for (index = 0; index < 100U; index++) {
		multi_error[index] = EIO;
		multi_delay_ms[index] = 12000ULL;
	}
	started = now;
	error = sync_mount();
	elapsed = now - started;
	CHECK(error == EIO);
	CHECK(elapsed == 36000ULL);
	CHECK(multi_order_count == 3U);
	CHECK(multi_stop_logs == 1U);
	CHECK(strstr(multi_last_stop_log, "/mnt/test") != NULL);
	CHECK(strstr(multi_last_stop_log, "36000") != NULL);
}

/*
 * Five failing files ahead of one healthy file: the first sync stops on the
 * failing prefix, and the next sync resumes past it, writes the healthy file,
 * wraps without duplicating any file, and resets resume after a full pass.
 */
static void
test_mount_failing_resume_reaches_good(void)
{
	unsigned index;
	int error;

	/* Five failing files (0..4, 10 s each) followed by one healthy file (5). */
	multi_lay_out(6U);
	for (index = 0; index < 5U; index++) {
		multi_error[index] = EIO;
		multi_delay_ms[index] = 10000ULL;
	}
	multi_error[5] = 0;
	multi_delay_ms[5] = 10ULL;

	/* Pass 1 stops after files 0, 1, 2 (30 s); file 5 has not been reached yet. */
	error = sync_mount();
	CHECK(error == EIO);
	CHECK(multi_order_count == 3U);
	CHECK(multi_order[0] == 0U && multi_order[1] == 1U && multi_order[2] == 2U);
	CHECK(multi_writes[5] == 0U);
	CHECK(multi_stop_logs == 1U);

	/* Pass 2 resumes at 3, 4, writes good file 5, then wraps to 0 and stops at 30 s. */
	multi_reset_pass_trace(0);
	error = sync_mount();
	CHECK(error == EIO);
	CHECK(multi_writes[5] == 1U);
	CHECK((multi_pages[5].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	CHECK(multi_order_count == 4U);
	CHECK(multi_order[0] == 3U && multi_order[1] == 4U &&
	    multi_order[2] == 5U && multi_order[3] == 0U);
	for (index = 0; index < 6U; index++)
		CHECK(multi_visits[index] <= 1U);
	CHECK(multi_stop_logs == 1U);

	/*
	 * Recovery: Pass 3 resumes after file 0, visits 1..5 then wraps to 0
	 * (the boundary file visited once, last), finishes cleanly, and resets resume.
	 */
	for (index = 0; index < 6U; index++) {
		multi_error[index] = 0;
		multi_delay_ms[index] = 10ULL;
	}
	multi_reset_pass_trace(1);
	error = sync_mount();
	CHECK(error == 0);
	CHECK(multi_order_count == 6U);
	CHECK(multi_order[0] == 1U && multi_order[1] == 2U &&
	    multi_order[2] == 3U && multi_order[3] == 4U &&
	    multi_order[4] == 5U && multi_order[5] == 0U);
	for (index = 0; index < 6U; index++)
		CHECK(multi_visits[index] == 1U);
	CHECK(multi_stop_logs == 0U);

	/* Pass 4 starts from file 0 again because Pass 3 completed and cleared resume. */
	multi_reset_pass_trace(1);
	error = sync_mount();
	CHECK(error == 0);
	CHECK(multi_order_count == 6U);
	for (index = 0; index < 6U; index++)
		CHECK(multi_order[index] == index);
	CHECK(multi_stop_logs == 0U);

	/* Stopping on the very last file (resume == cutoff) wraps cleanly on the next pass. */
	multi_lay_out(3U);
	for (index = 0; index < 3U; index++) {
		multi_error[index] = EIO;
		multi_delay_ms[index] = 10000ULL;
	}
	CHECK(sync_mount() == EIO);
	CHECK(multi_order_count == 3U);
	CHECK(multi_stop_logs == 1U);

	for (index = 0; index < 3U; index++) {
		multi_error[index] = 0;
		multi_delay_ms[index] = 10ULL;
	}
	multi_reset_pass_trace(1);
	CHECK(sync_mount() == 0);
	CHECK(multi_order_count == 3U);
	CHECK(multi_order[0] == 0U && multi_order[1] == 1U && multi_order[2] == 2U);
	for (index = 0; index < 3U; index++)
		CHECK(multi_visits[index] == 1U);
}

/*
 * Ten files each succeeding in 20 s (200 s total): one sync finishes every
 * file and returns 0 because successful file time is not charged to the limit.
 */
static void
test_mount_slow_success_not_counted(void)
{
	uint64_t started;
	uint64_t elapsed;
	unsigned index;
	int error;

	/* All 10 files succeed at 20 s each: completes in one pass. */
	multi_lay_out(10U);
	for (index = 0; index < 10U; index++) {
		multi_error[index] = 0;
		multi_delay_ms[index] = 20000ULL;
	}
	started = now;
	error = sync_mount();
	elapsed = now - started;
	CHECK(error == 0);
	CHECK(elapsed == 200000ULL);
	CHECK(multi_order_count == 10U);
	for (index = 0; index < 10U; index++) {
		CHECK(multi_order[index] == index);
		CHECK(multi_writes[index] == 1U);
		CHECK((multi_pages[index].flags & VM_OBJECT_PAGE_DIRTY) == 0);
	}
	CHECK(multi_stop_logs == 0U);

	/* Two 10 s failing files plus five 20 s succeeding files: failing time is 20 s < 30 s. */
	multi_lay_out(7U);
	multi_error[0] = EIO;
	multi_delay_ms[0] = 10000ULL;
	multi_error[1] = EIO;
	multi_delay_ms[1] = 10000ULL;
	for (index = 2U; index < 7U; index++) {
		multi_error[index] = 0;
		multi_delay_ms[index] = 20000ULL;
	}
	started = now;
	error = sync_mount();
	elapsed = now - started;
	CHECK(error == EIO);
	CHECK(elapsed == 120000ULL);
	CHECK(multi_order_count == 7U);
	for (index = 2U; index < 7U; index++)
		CHECK(multi_writes[index] == 1U);
	CHECK(multi_stop_logs == 0U);
}

/*
 * Background write-back and shutdown walks keep their exact order and counts
 * without being cut short by the recorded mount limit or disturbing resume.
 */
static void
test_mount_shutdown_and_background_unchanged(void)
{
	unsigned index;
	int error;

	/* Sets up 5 failing files (10 s each) plus 1 good file and saves resume at file 2. */
	multi_lay_out(6U);
	for (index = 0; index < 5U; index++) {
		multi_error[index] = EIO;
		multi_delay_ms[index] = 10000ULL;
	}
	multi_error[5] = 0;
	multi_delay_ms[5] = 10ULL;

	/* Seed resume at gen 3 (file 2) via a recorded mount sync. */
	CHECK(sync_mount() == EIO);
	CHECK(multi_order_count == 3U);

	/* Background write-back ignores the 30 s limit and visits all 6 in order 0..5. */
	multi_reset_pass_trace(1);
	error = vm_object_writeback_mount(&volume, staging, sizeof(staging));
	CHECK(error == EIO);
	CHECK(multi_order_count == 6U);
	for (index = 0; index < 6U; index++)
		CHECK(multi_order[index] == index);
	CHECK(multi_writes[5] == 1U);
	CHECK(multi_stop_logs == 0U);

	/* Shutdown walk ignores the 30 s limit and takes untried files in alternating order. */
	multi_reset_pass_trace(1);
	for (index = 0; index < 6U; index++) {
		multi_objects[index].shutdown_pass = 0;
		multi_objects[index].shutdown_tries = 0;
	}
	multi_shutdown_active = 1;
	multi_shutdown_pass_num = 1;
	error = sync_mount();
	multi_shutdown_active = 0;
	CHECK(error == EIO);
	CHECK(multi_order_count == 6U);
	CHECK(multi_order[0] == 0U && multi_order[1] == 5U &&
	    multi_order[2] == 4U && multi_order[3] == 1U &&
	    multi_order[4] == 3U && multi_order[5] == 2U);
	CHECK(multi_stop_logs == 0U);

	/* A subsequent recorded sync still resumes after file 2 (starting at file 3). */
	for (index = 0; index < 6U; index++) {
		multi_error[index] = 0;
		multi_delay_ms[index] = 10ULL;
	}
	multi_reset_pass_trace(1);
	error = sync_mount();
	CHECK(error == 0);
	CHECK(multi_order_count == 6U);
	CHECK(multi_order[0] == 3U && multi_order[1] == 4U &&
	    multi_order[2] == 5U && multi_order[3] == 0U &&
	    multi_order[4] == 1U && multi_order[5] == 2U);
}

/* The count of failures of each page before a sync, and whether it was dirty. */
static unsigned before_failures[MULTI_PAGES_MAX];
static unsigned before_dirty[MULTI_PAGES_MAX];

/*
 * Runs one recorded mount sync and returns how many pages it marked as
 * failed.  No page may gain more than one mark; a page at its last failure is
 * let go clean with its count cleared, and that was its one mark.
 */
static unsigned
multi_sync_marks(
	int error)
{
	const struct vm_object_page *page;
	unsigned marks;
	unsigned slot;
	unsigned dirty;

	for (slot = 0; slot < multi_count * multi_per; slot++) {
		before_failures[slot] = multi_pages[slot].write_failures;
		before_dirty[slot] = 0;
		if ((multi_pages[slot].flags & VM_OBJECT_PAGE_DIRTY) != 0)
			before_dirty[slot] = 1;
	}

	multi_reset_pass_trace(0);
	writes = 0;
	CHECK(sync_mount() == error);

	marks = 0;
	for (slot = 0; slot < multi_count * multi_per; slot++) {
		page = &multi_pages[slot];
		dirty = 0;
		if ((page->flags & VM_OBJECT_PAGE_DIRTY) != 0)
			dirty = 1;
		CHECK((page->flags & (VM_OBJECT_PAGE_WRITE_FAILED | VM_OBJECT_PAGE_BUSY |
		    VM_OBJECT_PAGE_WRITEBACK)) == 0);
		if (page->write_failures == before_failures[slot] + 1U) {
			CHECK(dirty);
			CHECK(multi_refused[slot]);
			marks++;
		} else if (before_dirty[slot] && !dirty && multi_refused[slot]) {
			CHECK(before_failures[slot] == VM_OBJECT_WRITE_FAILURES_MAX - 1U);
			CHECK(page->write_failures == 0U);
			marks++;
		} else {
			CHECK(page->write_failures == before_failures[slot]);
			CHECK(!dirty || before_dirty[slot]);
		}
	}
	return marks;
}

/*
 * Several files, each with holes that failed before, on a volume that refuses
 * them slowly: the pass over a file goes on from hole to hole until its own
 * time is up, the mount sync stops once those files have used its time, the
 * next one goes on with the files behind, and no page is marked twice by one
 * pass.
 */
static void
test_mount_failing_limit_with_advancing_holes(void)
{
	/* A refusal's time, and the writes one file's pass makes with it. */
	static const struct {
		uint64_t ms;
		unsigned writes_per_file;
		uint64_t elapsed;
	} cases[] = {
		{ 3000U, 4U, 36000U },
		{ 11000U, 1U, 33000U },
	};
	static const unsigned first_file[] = { 0U, 3U, 6U, 1U };
	uint64_t started;
	unsigned which;
	unsigned round;
	unsigned slot;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		/* Eight files of 64 pages, with a hole every eighth page. */
		multi_lay_out_pages(8U, 64U);
		for (slot = 0; slot < 8U * 64U; slot += 8U)
			multi_refused[slot] = 1;

		/* Quick refusals: one sync writes all around the holes and marks each once. */
		CHECK(multi_sync_marks(ENOSPC) == 64U);
		CHECK(multi_order_count == 8U);
		CHECK(multi_stop_logs == 0U);
		for (slot = 0; slot < 8U * 64U; slot++) {
			CHECK(multi_pages[slot].write_failures == (unsigned)multi_refused[slot]);
			CHECK(((multi_pages[slot].flags & VM_OBJECT_PAGE_DIRTY) != 0) == (multi_refused[slot] != 0));
		}

		/* Slow refusals: each sync takes three files, in turn. */
		multi_refused_ms = cases[which].ms;
		for (round = 0; round < 4U; round++) {
			started = now;
			CHECK(multi_sync_marks(ENOSPC) == 3U * cases[which].writes_per_file);
			CHECK(writes == 3U * cases[which].writes_per_file);
			CHECK(now - started == cases[which].elapsed);
			CHECK(multi_order_count == 3U);
			CHECK(multi_order[0] == first_file[round]);
			CHECK(multi_stop_logs == 1U);
		}
	}

	/*
	 * Slow refusals from the start: the split stops at its time, tries the
	 * leading page alone, and marks that page only.
	 */
	multi_lay_out_pages(8U, 64U);
	for (slot = 0; slot < 8U * 64U; slot += 8U)
		multi_refused[slot] = 1;
	multi_refused_ms = 3000U;
	started = now;
	CHECK(multi_sync_marks(ENOSPC) == 2U);
	CHECK(now - started == 30000U);
	CHECK(writes == 10U);
	CHECK(multi_order_count == 2U);
	CHECK(multi_pages[0].write_failures == 1U && multi_pages[64].write_failures == 1U);
	for (slot = 0; slot < 8U * 64U; slot++)
		CHECK((multi_pages[slot].flags & VM_OBJECT_PAGE_DIRTY) != 0);

	/*
	 * A refusal longer than a pass may take: each file makes two writes,
	 * the split one and the leading page, and the last file taken runs past
	 * the mount sync's time by its own.
	 */
	multi_lay_out_pages(8U, 64U);
	for (slot = 0; slot < 8U * 64U; slot += 8U)
		multi_refused[slot] = 1;
	multi_refused_ms = 11000U;
	started = now;
	CHECK(multi_sync_marks(ENOSPC) == 2U);
	CHECK(now - started == 44000U);
	CHECK(writes == 4U);
	CHECK(multi_order_count == 2U);
}

/* The device's writer lets a large file go between its parts; any other sync holds it to the end. */
static void
test_parts(void)
{
	unsigned index;

	/* Two full parts, and a third that finds nothing more. */
	lay_out(0, LARGE_PAGES);
	CHECK(write_behind() == 0);
	CHECK(io_locks_taken == LARGE_PAGES / VM_OBJECT_SYNC_PART_PAGES + 1U);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	for (index = 0; index < LARGE_PAGES; index++)
		CHECK(page_written[index] == 1);

	/* No page is taken for durable: a sync that promises it still waits for the barrier. */
	CHECK(barriers == 0);
	CHECK(object.unsettled == LARGE_PAGES);
	CHECK(object.settled == 0);

	/* The mount's sync and the file's own take the file whole. */
	lay_out(0, LARGE_PAGES);
	CHECK(sync_mount() == 0);
	CHECK(io_locks_taken == 1);
	CHECK(barriers == 1);
	lay_out(0, LARGE_PAGES);
	CHECK(vm_object_sync_inode(&inode) == 0);
	CHECK(io_locks_taken == 1);
	CHECK(barriers == 1);
}

/* Makes the file twice as long, with every new page dirty. */
static void
grow_meanwhile(
	unsigned first,
	unsigned count)
{
	unsigned index;

	(void)first;
	(void)count;
	during_write = NULL;
	object.logical_size = (off_t)LARGE_PAGES * PAGE_SIZE;
	for (index = LARGE_PAGES / 2U; index < LARGE_PAGES; index++)
		vm_object_page_store_mark(&pages[index]);
}

/* A file that grows while it is written back is not chased; its new pages wait for the next pass. */
static void
test_parts_grows(void)
{
	unsigned long irq;
	unsigned index;

	lay_out(0, LARGE_PAGES);
	object.logical_size = (off_t)(LARGE_PAGES / 2U) * PAGE_SIZE;
	irq = spin_lock_irqsave(&object.lock);
	for (index = 0; index < LARGE_PAGES; index++)
		vm_object_clear_page_dirty_locked(&pages[index]);
	for (index = 0; index < LARGE_PAGES / 2U; index++)
		vm_object_page_store_mark(&pages[index]);
	spin_unlock_irqrestore(&object.lock, irq);
	during_write = grow_meanwhile;
	CHECK(write_behind() == 0);
	CHECK(dirty_pages(0, LARGE_PAGES / 2U) == 0);
	CHECK(dirty_pages(LARGE_PAGES / 2U, LARGE_PAGES) == LARGE_PAGES / 2U);
	CHECK(write_behind() == 0);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(written_pages() == LARGE_PAGES);
}

/* A part that fails keeps its pages, and the rest of the file is still written in the same pass. */
static void
test_parts_fails(void)
{
	unsigned left;

	lay_out(0, LARGE_PAGES);
	page_error[0] = EIO;
	CHECK(write_behind() == EIO);
	CHECK(io_locks_taken == 2);
	left = dirty_pages(0, BATCH_PAGES);
	CHECK(left == BATCH_PAGES);
	CHECK(dirty_pages(BATCH_PAGES, LARGE_PAGES) == 0);
	CHECK(pages[0].write_failures == 1);
	CHECK(object.writeback_error == EIO);
	CHECK(last_failure == EIO);

	/* The medium takes the page again. */
	page_error[0] = 0;
	CHECK(write_behind() == 0);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(written_pages() == LARGE_PAGES);
}

/* A volume that stopped gives every page up in one pass, as it does for a file of one part. */
static void
test_parts_stops(void)
{
	lay_out(0, LARGE_PAGES);
	write_error = EROFS;
	CHECK(write_behind() == EROFS);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	CHECK(mount_failures != 0);
	CHECK(last_failure == EROFS);
}

/* A file that becomes busy between two parts is come back for, and no page is lost or written twice. */
static void
test_parts_busy(void)
{
	unsigned index;

	lay_out(0, LARGE_PAGES);
	io_busy_after = 1;
	CHECK(write_behind() == 0);
	CHECK(dirty_pages(0, LARGE_PAGES) == 0);
	for (index = 0; index < LARGE_PAGES; index++)
		CHECK(page_written[index] == 1);
	CHECK(file_failures == 0);
	CHECK(mount_failures == 0);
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
	test_mappings_stay();

	/* A read through the object that runs short of memory. */
	test_read_waits();
	test_read_gives_up();

	/* What a mapping is told of bytes that another sync gave up. */
	for (index = 0; index < sizeof(rounds) / sizeof(rounds[0]); index++) {
		test_loss_told(0, rounds[index], EROFS);
		test_loss_told(0, rounds[index], 0);
		test_loss_told(1, rounds[index], EROFS);
		test_loss_told(1, rounds[index], 0);
	}
	test_loss_own();
	test_loss_below();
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

	/* A batch that failed is written again in smaller ones. */
	test_narrow_one(EIO);
	test_narrow_one(EFBIG);
	test_narrow_scattered();
	test_narrow_all_bad();
	test_narrow_range();
	test_narrow_no_room(ENOSPC);
	test_narrow_no_room(EDQUOT);
	test_narrow_recovers();
	test_narrow_forgets();
	test_narrow_file_path();
	test_narrow_boundary();
	test_narrow_boundary_file();
	test_content_forgets();
	test_narrow_passing();
	test_narrow_sparse();

	/* A volume without room. */
	test_no_room(ENOSPC);
	test_no_room(EDQUOT);

	/* A write that takes part of the bytes. */
	test_short_write(0);
	test_short_write(1);
	test_short_write(2);
	test_part_no_room(ENOSPC, 4);
	test_part_no_room(ENOSPC, 20);
	test_part_no_room(EDQUOT, 4);
	test_part_ends(ENOSPC);
	test_part_ends(EDQUOT);
	test_part_passing(ETIMEDOUT);
	test_part_passing(ENOMEM);
	test_part_passing(EINTR);
	test_part_passing(EBUSY);
	test_part_passing(EAGAIN);
	test_part_passing(EACCES);
	test_part_passing(ENXIO);

	/* What an msync() waits for when another pass wrote the bytes. */
	test_settle_background();
	test_retained_visited();
	test_settle_unlocked();
	test_settle_after_failure();
	test_settle_meanwhile();
	test_settle_fails(1);
	test_settle_fails(0);
	test_settle_reader();
	test_settle_others();
	test_settle_passes();
	test_settle_unoffered(EINVAL);
	test_settle_unoffered(EBADF);
	test_settle_unoffered(EOPNOTSUPP);
	test_settle_content();
	test_settle_stopped();

	/* A page something holds while a sync takes the pages out of the cache. */
	test_pinned_text();
	test_pinned_dirty();
	test_locked_kept();
	test_locked_full();
	test_locked_resize();
	test_grow_unbacks();
	test_held(0);
	test_held(1);

	/* A lack of memory in a write-back nobody waits for. */
	test_background_short(BACKGROUND_WRITER);
	test_background_short(BACKGROUND_REAPER);
	test_background_short(BACKGROUND_RECLAIM);
	test_background_short(BACKGROUND_JOURNAL);
	test_background_settle();
	test_background_both();
	test_background_barrier(BACKGROUND_REAPER);
	test_background_barrier(BACKGROUND_RECLAIM);
	test_background_barrier_again();
	test_waited_short();

	/* A large file written back in parts. */
	test_parts();
	test_parts_grows();
	test_parts_fails();
	test_parts_stops();
	test_parts_busy();

	/* Splitting ENOSPC/EDQUOT batches so pages with blocks are still written. */
	test_split_leading_hole(ENOSPC, 0);
	test_split_leading_hole(ENOSPC, 1);
	test_split_leading_hole(EDQUOT, 0);
	test_split_leading_hole(EDQUOT, 1);
	test_split_patterns(ENOSPC, 0);
	test_split_patterns(ENOSPC, 1);
	test_split_patterns(EDQUOT, 0);
	test_split_patterns(EDQUOT, 1);
	test_split_large_run_bound(ENOSPC);
	test_split_large_run_bound(EDQUOT);
	test_split_all_holes(ENOSPC, 0);
	test_split_all_holes(ENOSPC, 1);
	test_split_all_holes(EDQUOT, 0);
	test_split_all_holes(EDQUOT, 1);
	test_split_room_returns(ENOSPC, 0);
	test_split_room_returns(ENOSPC, 1);
	test_split_room_returns(EDQUOT, 0);
	test_split_room_returns(EDQUOT, 1);
	test_split_interrupting_errors(ENOSPC);
	test_split_interrupting_errors(EDQUOT);
	test_split_slow_single_hole(ENOSPC);
	test_split_slow_single_hole(EDQUOT);
	test_split_scattered_hole_groups(ENOSPC);
	test_split_scattered_hole_groups(EDQUOT);
	test_split_single_mark_per_pass(ENOSPC);
	test_split_single_mark_per_pass(EDQUOT);
	test_split_success_is_no_failure(ENOSPC, 0);
	test_split_success_is_no_failure(ENOSPC, 1);
	test_split_success_is_no_failure(EDQUOT, 0);
	test_split_success_is_no_failure(EDQUOT, 1);
	test_split_report_after_split(ENOSPC);
	test_split_report_after_split(EDQUOT);
	test_split_repeat_and_concurrent(ENOSPC);
	test_split_repeat_and_concurrent(EDQUOT);
	test_split_keeps_other_limits(ENOSPC);
	test_split_keeps_other_limits(EDQUOT);
	test_single_page_no_room(ENOSPC);
	test_single_page_no_room(EDQUOT);

	/* Recorded mount sync failing-time bound and resume across passes. */
	test_mount_failing_limit_100();
	test_mount_failing_resume_reaches_good();
	test_mount_slow_success_not_counted();
	test_mount_shutdown_and_background_unchanged();
	test_mount_failing_limit_with_advancing_holes();

	printf("vm-object-sync-host-test: PASS\n");
	return 0;
}

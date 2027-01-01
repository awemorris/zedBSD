/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises passing write-back errors across src/kern/block/io.c,
 * src/kern/vfs/file.c, src/kern/vfs/mount.c, and src/kern/vm/object-sync.c.
 *
 * Those four kernel translation units are compiled and linked directly with
 * this harness; only the surrounding lock, page, and I/O primitives are
 * provided here.  A passing error (ENOMEM, EINTR, EBUSY, EAGAIN) must be
 * returned to its caller without overwriting an unacknowledged failure on
 * the file or the mount, unless dirty pages were actually given up, in which
 * case EIO is recorded so the loss is reported once.
 *
 * Build and run with tests/io-error-passing-host-test.sh.  The last line is
 * "io-error-passing-host-test: PASS".
 */

#include <kern/atomic.h>
#include <kern/backing-claim.h>
#include <kern/clock.h>
#include <kern/cpu.h>
#include <kern/cred.h>
#include <kern/disk.h>
#include <kern/file.h>
#include <kern/file-async.h>
#include <kern/filedesc.h>
#include <kern/inode.h>
#include <kern/io-epoch.h>
#include <kern/io-error.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/namei.h>
#include <kern/page.h>
#include <kern/path-buffer.h>
#include <kern/pmem.h>
#include <kern/record-lock.h>
#include <kern/slow-report.h>
#include <kern/system-event.h>
#include <kern/thread.h>
#include <kern/vm-object.h>
#include <kern/waitq.h>
#include <hal/hal.h>
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <stddef.h>
#include <stdint.h>
#include "object-internal.h"

int printf(const char *, ...);
int strcmp(const char *, const char *);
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

#define TEST_PAGES	32U
#define BATCH_PAGES	16U

/* Globals expected by object-sync.c. */
struct vm_object *shared_objects;
struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS];
uint64_t object_registry_generation;
atomic_uint_t object_pages;

/* Test fixture state: one volume, one inode, one object, two open descriptions. */
static struct filesystem_type volume_type;
static struct mount volume;
static struct inode inode;
static struct file user_file;
static struct file writer_file;
static struct file_ops file_ops;
static struct vm_object object;
static struct vm_object_page pages[TEST_PAGES];
static struct vm_object_page *resident[TEST_PAGES];
static char page_memory[TEST_PAGES * PAGE_SIZE];

/* Fault injection controls for the simulated volume and backend. */
static int write_error;
static int page_error[TEST_PAGES];
static int barrier_error;
static int mount_sync_error;
static uint64_t now_ticks;

/* Whether the simulated volume stopped taking writes, and the system's events posted: how many, and the last one's words. */
static int volume_has_stopped;
static unsigned event_count;
static uint32_t event_class;
static uint32_t event_action;
static char event_subject[32];
static char event_detail[64];

/* Forward declarations of test scenarios and helpers. */
static int volume_sync(struct mount *mountp);
static int volume_stopped(struct mount *mountp);
static int backend_fsync(struct file *file);
static void setup(int with_dirty);
static void make_dirty(unsigned first, unsigned count);
static unsigned count_dirty(void);
static void scenario_io_error_passes_classify(void);
static void scenario_file_fsync_backend_passing(void);
static void scenario_file_fsync_vm_passing(void);
static void scenario_file_fsync_passing_only(void);
static void scenario_mount_sync_passing(void);
static void scenario_object_sync_passing_dirty(void);
static void scenario_object_sync_dropped_under_passing(void);
static void scenario_mount_stopped_told(void);

struct scenario {
	const char *name;
	void (*run)(void);
};

static const struct scenario scenarios[] = {
	{ "io-error-passes-classify", scenario_io_error_passes_classify },
	{ "file-fsync-backend-passing", scenario_file_fsync_backend_passing },
	{ "file-fsync-vm-passing", scenario_file_fsync_vm_passing },
	{ "file-fsync-passing-only", scenario_file_fsync_passing_only },
	{ "mount-sync-passing", scenario_mount_sync_passing },
	{ "object-sync-passing-dirty", scenario_object_sync_passing_dirty },
	{ "object-sync-dropped-under-passing", scenario_object_sync_dropped_under_passing },
	{ "mount-stopped-told", scenario_mount_stopped_told }
};

/*
 * Lists or runs the requested scenario.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	/* Prints the scenario names when invoked with no arguments. */
	if (argc < 2) {
		for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++)
			printf("%s\n", scenarios[index].name);
		return 0;
	}

	/* Runs the named scenario. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (strcmp(argv[1], scenarios[index].name) == 0) {
			scenarios[index].run();
			printf("%s: PASS\n", scenarios[index].name);
			return 0;
		}
	}

	printf("unknown scenario: %s\n", argv[1]);
	return 2;
}

/* Simulates the filesystem-level sync hook called by mount_sync_buffer(). */
static int
volume_sync(
	struct mount *mountp)
{
	CHECK(mountp == &volume);
	return mount_sync_error;
}

/* Answers mount_stopped() for the simulated volume. */
static int
volume_stopped(
	struct mount *mountp)
{
	CHECK(mountp == &volume);
	return volume_has_stopped;
}

/* Simulates the file backend fsync hook called by file_fsync() and object-sync. */
static int
backend_fsync(
	struct file *file)
{
	CHECK(file == &user_file || file == &writer_file);
	return barrier_error;
}

/* Initializes one mount, inode, object, and open file for a scenario step. */
static void
setup(
	int with_dirty)
{
	unsigned index;

	kern_memset(&volume_type, 0, sizeof(volume_type));
	kern_memset(&volume, 0, sizeof(volume));
	kern_memset(&inode, 0, sizeof(inode));
	kern_memset(&user_file, 0, sizeof(user_file));
	kern_memset(&writer_file, 0, sizeof(writer_file));
	kern_memset(&file_ops, 0, sizeof(file_ops));
	kern_memset(&object, 0, sizeof(object));
	kern_memset(pages, 0, sizeof(pages));
	kern_memset(resident, 0, sizeof(resident));
	kern_memset(page_error, 0, sizeof(page_error));

	volume_type.fs_name = "testfs";
	volume_type.sync = volume_sync;
	volume.m_type = &volume_type;
	kern_strcpy(volume.m_path, "/test");

	inode.i_ino = 1;
	inode.i_type = INODE_REG;
	inode.i_mount = &volume;
	inode.i_size = (off_t)TEST_PAGES * PAGE_SIZE;

	file_ops.fsync = backend_fsync;

	user_file.f_inode = &inode;
	user_file.f_vm_inode = &inode;
	user_file.f_ops = &file_ops;

	writer_file.f_inode = &inode;
	writer_file.f_vm_inode = &inode;
	writer_file.f_ops = &file_ops;

	object.inode = &inode;
	object.file = &user_file;
	object.write_file = &writer_file;
	object.logical_size = (off_t)TEST_PAGES * PAGE_SIZE;
	object.registry_generation = 1;
	object_registry_generation = 1;
	refcount_init(&object.refs, 1);
	shared_objects = &object;
	object_hash[0] = &object;

	for (index = 0; index < TEST_PAGES; index++) {
		pages[index].owner = &object;
		pages[index].offset = (off_t)index * PAGE_SIZE;
		pages[index].pmem.paddr = (hal_physaddr_t)index * PAGE_SIZE;
		pages[index].pmem.size = PAGE_SIZE;
		resident[index] = &pages[index];
	}

	if (with_dirty)
		make_dirty(0, TEST_PAGES);

	write_error = 0;
	barrier_error = 0;
	mount_sync_error = 0;
	now_ticks = 1;
}

/* Marks a contiguous range of pages dirty. */
static void
make_dirty(
	unsigned first,
	unsigned count)
{
	unsigned index;

	for (index = first; index < first + count; index++)
		vm_object_page_store_mark(&pages[index]);
}

/* Counts currently dirty pages in the object. */
static unsigned
count_dirty(void)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < TEST_PAGES; index++) {
		if ((pages[index].flags & VM_OBJECT_PAGE_DIRTY) != 0)
			count++;
	}

	return count;
}

/*
 * Answers mount.c for a disk that lost nothing.
 */
unsigned
disk_flush_lost(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

/*
 * Takes the system's events in place of /dev/system.
 */
void
kern_system_event_post(
	uint32_t class_bit,
	uint32_t action,
	int32_t value,
	const char *subject,
	const char *detail)
{
	/* The last event, and how many there were. */
	CHECK(value == 1);
	event_count++;
	event_class = class_bit;
	event_action = action;
	kern_strncpy(event_subject, subject, sizeof(event_subject) - 1U);
	kern_strncpy(event_detail, detail, sizeof(event_detail) - 1U);
}

/* A volume that stopped is told to the system's events once, with its disk and its path; a private one is not. */
static void
scenario_mount_stopped_told(void)
{
	static struct disk volume_disk;
	size_t length;

	/* A volume that takes writes tells nothing. */
	setup(0);
	volume_type.stopped = volume_stopped;
	volume.m_disk = &volume_disk;
	kern_strcpy(volume_disk.d_name, "da0s1");
	CHECK(mount_sync(&volume) == 0);
	CHECK(event_count == 0);

	/* The first sync after the stop tells it, though the sync fails. */
	volume_has_stopped = 1;
	mount_sync_error = EIO;
	CHECK(mount_sync(&volume) == EIO);
	CHECK(event_count == 1);
	CHECK(event_class == KERN_SYSTEM_EVENT_DISK);
	CHECK(event_action == KERN_SYSTEM_EVENT_CHANGE);
	CHECK(strcmp(event_subject, "da0s1") == 0);
	CHECK(strcmp(event_detail, "stopped=1 mount=/test") == 0);

	/* No later one tells it again. */
	(void)mount_sync(&volume);
	mount_tell_stopped(&volume);
	CHECK(event_count == 1);

	/* A long path is cut where the record's text ends. */
	setup(0);
	volume_type.stopped = volume_stopped;
	volume.m_disk = &volume_disk;
	kern_memset(volume.m_path, 'a', 100U);
	volume.m_path[0] = '/';
	mount_tell_stopped(&volume);
	length = kern_strlen(event_detail);
	CHECK(event_count == 2);
	CHECK(length == sizeof(event_detail) - 1U);

	/* Nobody hears of a private mount. */
	setup(0);
	volume_type.stopped = volume_stopped;
	volume.m_disk = &volume_disk;
	volume.m_internal_flags = MOUNT_PRIVATE_INTERNAL;
	mount_tell_stopped(&volume);
	CHECK(event_count == 2);
}

/* Verifies which errnos io_error_passes() classifies as transient vs persistent. */
static void
scenario_io_error_passes_classify(void)
{
	CHECK(io_error_passes(ENOMEM) == 1);
	CHECK(io_error_passes(EINTR) == 1);
	CHECK(io_error_passes(EBUSY) == 1);
	CHECK(io_error_passes(EAGAIN) == 1);

	CHECK(io_error_passes(0) == 0);
	CHECK(io_error_passes(EIO) == 0);
	CHECK(io_error_passes(ENOSPC) == 0);
	CHECK(io_error_passes(EDQUOT) == 0);
	CHECK(io_error_passes(EROFS) == 0);
	CHECK(io_error_passes(EFBIG) == 0);
	CHECK(io_error_passes(ETIMEDOUT) == 0);
	CHECK(io_error_passes(ENXIO) == 0);
	CHECK(io_error_passes(EINVAL) == 0);
	CHECK(io_error_passes(EOPNOTSUPP) == 0);
}

/* A passing backend error in file_fsync() must not erase an earlier EIO. */
static void
scenario_file_fsync_backend_passing(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	unsigned index;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		setup(0);
		io_error_record(&inode.i_write_error, EIO);
		io_error_record(&volume.m_write_error, EIO);

		barrier_error = passing[index];
		CHECK(file_fsync(&user_file) == passing[index]);

		barrier_error = 0;
		CHECK(file_fsync(&user_file) == EIO);
		CHECK(file_fsync(&user_file) == 0);

		CHECK(mount_sync(&volume) == EIO);
		CHECK(mount_sync(&volume) == 0);
	}
}

/* A passing VM write-back error during file_fsync() must not erase an earlier EIO. */
static void
scenario_file_fsync_vm_passing(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	unsigned index;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		setup(1);

		/* Background write hits EIO, leaving EIO unacknowledged by user_file and volume. */
		write_error = EIO;
		CHECK(vm_object_writeback_mount(&volume, NULL, 0) == EIO);

		/* User fsync hits a passing error and returns it without overwriting EIO. */
		write_error = passing[index];
		CHECK(file_fsync(&user_file) == passing[index]);

		/* After recovery, both fsync and umount's mount_sync report EIO once. */
		write_error = 0;
		CHECK(file_fsync(&user_file) == EIO);
		CHECK(count_dirty() == 0);
		CHECK(file_fsync(&user_file) == 0);
		CHECK(mount_sync(&volume) == EIO);
		CHECK(mount_sync(&volume) == 0);
	}
}

/* A passing error with no prior failure leaves nothing recorded after recovery. */
static void
scenario_file_fsync_passing_only(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	unsigned index;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		/* Backend fsync failure only. */
		setup(0);
		barrier_error = passing[index];
		CHECK(file_fsync(&user_file) == passing[index]);
		barrier_error = 0;
		CHECK(file_fsync(&user_file) == 0);
		CHECK(mount_sync(&volume) == 0);

		/* VM write-back failure only. */
		setup(1);
		write_error = passing[index];
		CHECK(file_fsync(&user_file) == passing[index]);
		write_error = 0;
		CHECK(file_fsync(&user_file) == 0);
		CHECK(count_dirty() == 0);
		CHECK(mount_sync(&volume) == 0);
	}
}

/* Passing errors in mount_sync() and mount_sync_backend() preserve an earlier EIO. */
static void
scenario_mount_sync_passing(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	unsigned index;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		/* Passing error from filesystem sync. */
		setup(0);
		io_error_record(&volume.m_write_error, EIO);
		mount_sync_error = passing[index];
		CHECK(mount_sync(&volume) == passing[index]);
		CHECK(mount_sync_backend(&volume) == passing[index]);
		mount_sync_error = 0;
		CHECK(mount_sync(&volume) == EIO);
		CHECK(mount_sync(&volume) == 0);

		/* Passing error from VM write-back inside mount_sync(). */
		setup(1);
		io_error_record(&volume.m_write_error, EIO);
		write_error = passing[index];
		CHECK(mount_sync(&volume) == passing[index]);
		write_error = 0;
		CHECK(mount_sync(&volume) == EIO);
		CHECK(count_dirty() == 0);
		CHECK(mount_sync(&volume) == 0);
	}
}

/* Repeated passing errors keep dirty pages and never record into the ledgers. */
static void
scenario_object_sync_passing_dirty(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	struct io_error_snapshot snap;
	unsigned index;
	unsigned round;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		setup(1);
		write_error = passing[index];
		for (round = 0; round < 3; round++) {
			CHECK(file_fsync(&user_file) == passing[index]);
			CHECK(count_dirty() == TEST_PAGES);
		}
		io_error_snapshot(&inode.i_write_error, &snap);
		CHECK(snap.sequence == 0);
		io_error_snapshot(&volume.m_write_error, &snap);
		CHECK(snap.sequence == 0);

		write_error = 0;
		CHECK(file_fsync(&user_file) == 0);
		CHECK(count_dirty() == 0);
		CHECK(mount_sync(&volume) == 0);
	}
}

/*
 * Giving up a dirty page during a pass whose error passes records EIO once so
 * neither fsync(), mount_sync(), nor msync() misses the data loss.
 */
static void
scenario_object_sync_dropped_under_passing(void)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	struct io_error_snapshot snap;
	unsigned index;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		setup(1);
		object.store_mapped = 1;
		pages[0].flags |= VM_OBJECT_PAGE_WRITE_FAILED;
		pages[0].write_failures = VM_OBJECT_WRITE_FAILURES_MAX - 1U;
		write_error = passing[index];

		CHECK(file_fsync(&user_file) == passing[index]);
		CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) == 0);
		CHECK(count_dirty() == TEST_PAGES - 1U);

		io_error_snapshot(&inode.i_write_error, &snap);
		CHECK(snap.sequence == 1 && snap.error == EIO);
		io_error_snapshot(&volume.m_write_error, &snap);
		CHECK(snap.sequence == 1 && snap.error == EIO);
		CHECK(object.lost_error == EIO);

		write_error = 0;
		CHECK(file_fsync(&user_file) == EIO);
		CHECK(file_fsync(&user_file) == 0);
		CHECK(mount_sync(&volume) == EIO);
		CHECK(mount_sync(&volume) == 0);
		CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == EIO);
		CHECK(vm_object_sync_range(&object, 0, PAGE_SIZE, MS_SYNC) == 0);
	}

	/*
	 * A pass where batch 0 hits its third EIO (dropping page 0) and a
	 * later batch hits ENOMEM keeps EIO as the recorded failure.
	 */
	setup(1);
	page_error[0] = EIO;
	CHECK(vm_object_writeback_mount(&volume, NULL, 0) == EIO);
	CHECK(vm_object_writeback_mount(&volume, NULL, 0) == EIO);
	page_error[BATCH_PAGES] = ENOMEM;
	CHECK(vm_object_writeback_mount(&volume, NULL, 0) == EIO);
	CHECK((pages[0].flags & VM_OBJECT_PAGE_DIRTY) == 0);

	page_error[0] = 0;
	page_error[BATCH_PAGES] = 0;
	CHECK(file_fsync(&user_file) == EIO);
	CHECK(file_fsync(&user_file) == 0);
	CHECK(mount_sync(&volume) == EIO);
	CHECK(mount_sync(&volume) == 0);
}

/* --- Minimal host stubs for linked kernel units --- */

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
	for (;;)
		;
}

bool
hal_irq_disable(void)
{
	return false;
}

void
hal_irq_enable(void)
{
}

void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return page_memory + paddr;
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

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

uint64_t
clock_ticks(void)
{
	return now_ticks;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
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

void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	(void)mutex;
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

int
mutex_owned(
	struct mutex *mutex)
{
	(void)mutex;
	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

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
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	return 0;
}

int
inode_sync(
	struct inode *target)
{
	(void)target;
	return barrier_error;
}

void
inode_ref(
	struct inode *target)
{
	(void)target;
}

void
inode_release(
	struct inode *target)
{
	(void)target;
}

void
vfs_note_mapped_store(
	struct inode *target)
{
	(void)target;
}

int
vfs_clear_setid_on_writeback(
	struct inode *target)
{
	(void)target;
	return 0;
}

void
vm_metadata_enter(void)
{
}

void
vm_metadata_leave(void)
{
}

int __wrap_file_io_begin(struct file *file, enum file_io_kind kind, off_t offset, unsigned internal_flags, struct file_io *io);
void __wrap_file_io_end(struct file_io *io);
ssize_t __wrap_file_io_transfer(struct file_io *io, void *buffer, size_t length);

int
__wrap_file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	(void)file;
	(void)kind;
	(void)internal_flags;
	kern_memset(io, 0, sizeof(*io));
	io->offset = offset;
	return 0;
}

void
__wrap_file_io_end(
	struct file_io *io)
{
	(void)io;
}

ssize_t
__wrap_file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	unsigned first;
	unsigned count;
	unsigned index;
	int error;

	(void)buffer;
	first = (unsigned)(io->offset / PAGE_SIZE);
	count = (unsigned)(length / PAGE_SIZE);
	for (index = first; index < first + count; index++) {
		CHECK(index < TEST_PAGES);
		error = write_error;
		if (page_error[index] != 0)
			error = page_error[index];
		if (error != 0)
			return -(ssize_t)error;
	}
	io->offset += (off_t)length;
	return (ssize_t)length;
}

int
vm_object_page_io_candidate(
	const struct vm_object *candidate)
{
	(void)candidate;
	return 0;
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
	(void)base;
	(void)run;
	(void)count;
	(void)length;
	(void)context;
	(void)fallback;
	(void)argument;
	return EOPNOTSUPP;
}

struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *owner,
	uint64_t offset)
{
	unsigned index;

	(void)owner;
	if (offset >= (uint64_t)TEST_PAGES * PAGE_SIZE)
		return NULL;
	for (index = (unsigned)(offset / PAGE_SIZE); index < TEST_PAGES; index++) {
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

void
vm_object_sync_inode_end(
	struct vm_object *owner,
	int error)
{
	if (error != 0)
		vm_object_record_writeback_error_locked(owner, error);
	vm_object_operation_end(owner);
	CHECK(!refcount_put(&owner->refs));
}

void
vm_object_sync_inode_end_unrecorded(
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

uint64_t
vm_object_next_generation(
	struct vm_object *owner)
{
	return ++owner->generation;
}

unsigned
vm_object_hash_index(
	const struct inode *target)
{
	(void)target;
	return 0;
}

bool
vm_object_registry_lock(void)
{
	return false;
}

void
vm_object_registry_unlock(
	bool enabled)
{
	(void)enabled;
}

int
vm_object_inode_unnamed(
	const struct inode *target)
{
	(void)target;
	return 0;
}

int
vm_object_mount_reserved(
	const struct vm_object *owner)
{
	(void)owner;
	return 0;
}

void
vm_object_prefetch_retire(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_page_isync_drop(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_free_page(
	struct vm_object_page *page)
{
	(void)page;
}

int
vm_object_wait_resize(
	struct vm_object *owner)
{
	(void)owner;
	return 0;
}

int
vm_object_wait_registry_transition(
	struct vm_object *owner,
	uint64_t sequence)
{
	(void)owner;
	(void)sequence;
	return 0;
}

void
vm_object_destroy(
	struct vm_object *owner)
{
	(void)owner;
}

int
vm_object_cache_discard_inode(
	struct inode *target)
{
	(void)target;
	return 0;
}

int
vm_object_cache_evict_one(
	struct mount *target)
{
	(void)target;
	return 0;
}

int
vm_object_get_shared_internal(
	struct file *file,
	struct vm_object **result,
	int cache_only)
{
	(void)file;
	(void)result;
	(void)cache_only;
	return ENOSYS;
}

struct vm_object_page *
vm_object_find_page(
	struct vm_object *owner,
	off_t offset)
{
	(void)owner;
	(void)offset;
	return NULL;
}

struct vm_object_page *
vm_object_alloc_page(
	struct vm_object *owner,
	off_t offset,
	int optional)
{
	(void)owner;
	(void)offset;
	(void)optional;
	return NULL;
}

void
vm_object_page_index_insert(
	struct vm_object *owner,
	struct vm_object_page *page)
{
	(void)owner;
	(void)page;
}

void
vm_object_release_page_storage(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_content_release_pages_locked(
	struct vm_object *owner,
	const struct vm_object_content *content)
{
	(void)owner;
	(void)content;
}

int
backing_mutation_begin_inode(
	struct inode *target,
	struct backing_mutation_guard *guard)
{
	(void)target;
	(void)guard;
	return ENOSYS;
}

void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

void
kern_preempt_disable(void)
{
}

void
kern_preempt_enable(void)
{
}

int
inode_write_access_begin(
	struct inode *target)
{
	(void)target;
	return 0;
}

void
inode_write_access_end(
	struct inode *target)
{
	(void)target;
}

void
inode_touch(
	struct inode *target,
	unsigned mask)
{
	(void)target;
	(void)mask;
}

void
inode_dir_changed(
	struct inode *target)
{
	(void)target;
}

int
inode_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	(void)directory;
	(void)name;
	(void)result;
	return ENOENT;
}

const struct ucred *
cred_current(void)
{
	return NULL;
}

int
cred_is_superuser(
	const struct ucred *cred)
{
	(void)cred;
	return 0;
}

int
vfs_clear_setid_on_write(
	struct inode *target,
	const struct ucred *cred)
{
	(void)target;
	(void)cred;
	return 0;
}

struct thread *
thread_current(void)
{
	return NULL;
}

int
filedesc_get_file(
	struct filedesc *fd,
	int descriptor,
	struct file **result)
{
	(void)fd;
	(void)descriptor;
	(void)result;
	return EBADF;
}

void
file_async_forget(
	struct file *file)
{
	(void)file;
}

void
record_lock_release_file(
	struct file *file)
{
	(void)file;
}

void
backing_claim_release(
	struct backing_claim *claim)
{
	(void)claim;
}

int
backing_mutation_begin_inode_claimed(
	struct inode *target,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)target;
	(void)claim;
	(void)guard;
	return ENOSYS;
}

int
backing_mutation_begin_disk(
	struct disk *disk,
	uint64_t start,
	uint64_t count,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)disk;
	(void)start;
	(void)count;
	(void)claim;
	(void)guard;
	return ENOSYS;
}

int
backing_claim_check_mount(
	struct disk *disk,
	unsigned flags)
{
	(void)disk;
	(void)flags;
	return 0;
}

struct disk *
disk_find(
	const char *name)
{
	(void)name;
	return NULL;
}

void
disk_release(
	struct disk *disk)
{
	(void)disk;
}

int
disk_open(
	struct disk *disk)
{
	(void)disk;
	return ENXIO;
}

void
disk_close(
	struct disk *disk)
{
	(void)disk;
}

/* No flush of a disk here failed before its mount. */
unsigned
disk_flush_lost(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_resolve_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct disk **leaf_out,
	uint64_t *mapped_out)
{
	(void)disk;
	(void)block;
	(void)count;
	(void)leaf_out;
	(void)mapped_out;
	return ENXIO;
}

char *
kern_path_buffer_get(void)
{
	return NULL;
}

void
kern_path_buffer_put(
	char *buffer)
{
	(void)buffer;
}

int
fs_getcwd(
	const struct cwdinfo *context,
	char *buffer,
	size_t capacity)
{
	(void)context;
	(void)buffer;
	(void)capacity;
	return ENOENT;
}

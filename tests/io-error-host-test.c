/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises the already-reported write-back failure ledger in
 * src/kern/block/io.c together with the open and fsync paths of
 * src/kern/vfs/file.c and the mount sync path of src/kern/vfs/mount.c.
 *
 * Those three kernel translation units are compiled and linked directly with
 * this harness; only the surrounding pool backing, lookup, and lock stubs are
 * provided here.
 *
 * Build and run with tests/io-error-host-test.sh.
 * The last line is "io-error-host-test: PASS".
 */

#include <kern/atomic.h>
#include <kern/backing-claim.h>
#include <kern/boot.h>
#include <kern/clock.h>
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
#include <kern/thread.h>
#include <kern/vm-phys.h>
#include <kern/waitq.h>
#include <hal/hal.h>
#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

int printf(const char *, ...);
int strcmp(const char *, const char *);
void abort(void);
void *calloc(size_t, size_t);
void *malloc(size_t);
void *aligned_alloc(size_t, size_t);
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

/* Simulated mounts, inodes, and file operations. */
static struct filesystem_type fs_type;
static struct mount volume;
static struct mount outer_volume;
static struct inode regular_inode;
static struct inode outer_inode;
static struct file_ops direct_ops;
static struct file_ops overlay_ops;
static struct file_ops pseudo_ops;
static struct cwdinfo dummy_cwd;

static struct path lookup_target;
static int backend_fsync_error;
static int mount_sync_error;

/* Forward declarations of helpers and scenarios. */
static int stub_fsync(struct file *file);
static int stub_overlay_open(struct file *file);
static int stub_volume_sync(struct mount *mountp);
static void setup_world(void);
static struct file *open_by_path(const struct path *target);
static struct file *open_by_resolved(const struct path *target);
static struct file *open_via(int use_path, const struct path *target);

static void scenario_io_error_ledger(void);
static void scenario_told_hides_from_later_open(void);
static void scenario_untold_shown_to_later_open(void);
static void scenario_both_already_open_see_once(void);
static void scenario_new_failure_after_told_shown(void);
static void scenario_sync_does_not_mark_told(void);
static void scenario_overlay_open_redirect_and_pseudo(void);
static void scenario_direct_fsync_failure_marks_told(void);

struct scenario {
	const char *name;
	void (*run)(void);
};

static const struct scenario scenarios[] = {
	{ "io-error-ledger", scenario_io_error_ledger },
	{ "told-hides-from-later-open", scenario_told_hides_from_later_open },
	{ "untold-shown-to-later-open", scenario_untold_shown_to_later_open },
	{ "both-already-open-see-once", scenario_both_already_open_see_once },
	{ "new-failure-after-told-shown", scenario_new_failure_after_told_shown },
	{ "sync-does-not-mark-told", scenario_sync_does_not_mark_told },
	{ "overlay-open-redirect-and-pseudo", scenario_overlay_open_redirect_and_pseudo },
	{ "direct-fsync-failure-marks-told", scenario_direct_fsync_failure_marks_told }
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

	CHECK(file_pool_init() == 0);

	/* Prints scenario names when invoked without arguments. */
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

/* Backend fsync hook returning the configured error. */
static int
stub_fsync(
	struct file *file)
{
	(void)file;
	return backend_fsync_error;
}

/* Simulates an overlay open that redirects f_vm_inode to the inner inode. */
static int
stub_overlay_open(
	struct file *file)
{
	file->f_vm_inode = &regular_inode;
	return 0;
}

/* Filesystem sync hook returning the configured error. */
static int
stub_volume_sync(
	struct mount *mountp)
{
	(void)mountp;
	return mount_sync_error;
}

/* Resets the mounts, inodes, and operation tables for one test case. */
static void
setup_world(void)
{
	kern_memset(&fs_type, 0, sizeof(fs_type));
	kern_memset(&volume, 0, sizeof(volume));
	kern_memset(&outer_volume, 0, sizeof(outer_volume));
	kern_memset(&regular_inode, 0, sizeof(regular_inode));
	kern_memset(&outer_inode, 0, sizeof(outer_inode));
	kern_memset(&direct_ops, 0, sizeof(direct_ops));
	kern_memset(&overlay_ops, 0, sizeof(overlay_ops));
	kern_memset(&pseudo_ops, 0, sizeof(pseudo_ops));

	fs_type.fs_name = "testfs";
	fs_type.sync = stub_volume_sync;

	volume.m_type = &fs_type;
	kern_strcpy(volume.m_path, "/inner");
	refcount_init(&volume.m_refs, 100);

	outer_volume.m_type = &fs_type;
	kern_strcpy(outer_volume.m_path, "/overlay");
	refcount_init(&outer_volume.m_refs, 100);

	direct_ops.fsync = stub_fsync;
	overlay_ops.open = stub_overlay_open;
	overlay_ops.fsync = stub_fsync;

	regular_inode.i_ino = 10;
	regular_inode.i_type = INODE_REG;
	regular_inode.i_mount = &volume;
	regular_inode.i_fop = &direct_ops;
	refcount_init(&regular_inode.i_refs, 100);

	outer_inode.i_ino = 20;
	outer_inode.i_type = INODE_REG;
	outer_inode.i_mount = &outer_volume;
	outer_inode.i_fop = &overlay_ops;
	refcount_init(&outer_inode.i_refs, 100);

	backend_fsync_error = 0;
	mount_sync_error = 0;
}

/* Opens target through file_openat() (the path-based open path). */
static struct file *
open_by_path(
	const struct path *target)
{
	struct file *file;

	lookup_target = *target;
	file = NULL;
	CHECK(file_openat(&dummy_cwd, "/file", O_RDONLY, 0, &file) == 0);
	CHECK(file != NULL);
	return file;
}

/* Opens target through file_open_resolved_class() (the resolved open path). */
static struct file *
open_by_resolved(
	const struct path *target)
{
	struct file *file;

	file = NULL;
	CHECK(file_open_resolved_class(target, O_RDONLY, &file, 1) == 0);
	CHECK(file != NULL);
	return file;
}

/* Opens target via either path-based (use_path != 0) or resolved open. */
static struct file *
open_via(
	int use_path,
	const struct path *target)
{
	if (use_path)
		return open_by_path(target);
	return open_by_resolved(target);
}

/* Exercises io_error_told() and io_error_open() directly on io_error_state. */
static void
scenario_io_error_ledger(void)
{
	struct io_error_state state;
	struct io_error_snapshot snap;
	volatile uint64_t cursor;

	kern_memset(&state, 0, sizeof(state));

	/* NULL and zero-sequence calls are safe no-ops. */
	CHECK(io_error_open(NULL) == 0);
	io_error_told(NULL, 1);
	io_error_told(&state, 0);
	CHECK(io_error_open(&state) == 0);

	/* Recording failures advances sequence without advancing seen. */
	io_error_record(&state, EIO);
	io_error_record(&state, ENOSPC);
	io_error_record(&state, EIO);
	io_error_snapshot(&state, &snap);
	CHECK(snap.sequence == 3 && snap.error == EIO);
	CHECK(io_error_open(&state) == 0);

	/* Advancing seen to 2 sticks even if told is called with an older sequence. */
	io_error_told(&state, 2);
	CHECK(io_error_open(&state) == 2);
	io_error_told(&state, 1);
	CHECK(io_error_open(&state) == 2);

	/* seen never exceeds recorded sequence. */
	io_error_told(&state, 99);
	CHECK(io_error_open(&state) == 3);

	/* A newer failure leaves seen at 3 so a new opener observes sequence 4. */
	io_error_record(&state, EROFS);
	CHECK(io_error_open(&state) == 3);
	io_error_snapshot(&state, &snap);
	CHECK(snap.sequence == 4 && snap.error == EROFS);
	cursor = io_error_open(&state);
	CHECK(io_error_observe(&snap, &cursor) == EROFS);
	CHECK(io_error_observe(&snap, &cursor) == 0);
}

/* Failure -> A's fsync gets EIO -> B opened afterward gets 0. */
static void
scenario_told_hides_from_later_open(void)
{
	struct path target;
	struct file *a;
	struct file *b;
	int use_path;

	for (use_path = 0; use_path <= 1; use_path++) {
		/* File write-back failure. */
		setup_world();
		target.p_mount = &volume;
		target.p_inode = &regular_inode;
		a = open_via(use_path, &target);

		io_error_record(&regular_inode.i_write_error, EIO);
		CHECK(file_fsync(a) == EIO);
		CHECK(file_fsync(a) == 0);

		b = open_via(use_path, &target);
		CHECK(file_fsync(b) == 0);
		CHECK(file_close(a) == 0);
		CHECK(file_close(b) == 0);

		/* Mount metadata failure. */
		setup_world();
		target.p_mount = &volume;
		target.p_inode = &regular_inode;
		a = open_via(use_path, &target);

		io_error_record(&volume.m_metadata_error, EIO);
		CHECK(file_fsync(a) == EIO);
		CHECK(file_fsync(a) == 0);

		b = open_via(use_path, &target);
		CHECK(file_fsync(b) == 0);
		CHECK(file_close(a) == 0);
		CHECK(file_close(b) == 0);
	}
}

/* Failure -> nobody calls fsync -> B opened afterward still gets EIO once. */
static void
scenario_untold_shown_to_later_open(void)
{
	struct path target;
	struct file *b;
	struct file *c;
	int use_path;

	for (use_path = 0; use_path <= 1; use_path++) {
		/* Unreported file write-back failure. */
		setup_world();
		target.p_mount = &volume;
		target.p_inode = &regular_inode;
		io_error_record(&regular_inode.i_write_error, EIO);

		b = open_via(use_path, &target);
		CHECK(file_fsync(b) == EIO);
		CHECK(file_fsync(b) == 0);

		/* After B reported it, a third opener C gets 0. */
		c = open_via(use_path, &target);
		CHECK(file_fsync(c) == 0);
		CHECK(file_close(b) == 0);
		CHECK(file_close(c) == 0);

		/* Unreported mount metadata failure. */
		setup_world();
		target.p_mount = &volume;
		target.p_inode = &regular_inode;
		io_error_record(&volume.m_metadata_error, EIO);

		b = open_via(use_path, &target);
		CHECK(file_fsync(b) == EIO);
		CHECK(file_fsync(b) == 0);

		c = open_via(use_path, &target);
		CHECK(file_fsync(c) == 0);
		CHECK(file_close(b) == 0);
		CHECK(file_close(c) == 0);
	}
}

/* Both A and B open before failure -> both see EIO once each. */
static void
scenario_both_already_open_see_once(void)
{
	struct path target;
	struct file *a;
	struct file *b;

	setup_world();
	target.p_mount = &volume;
	target.p_inode = &regular_inode;
	a = open_by_path(&target);
	b = open_by_resolved(&target);

	io_error_record(&regular_inode.i_write_error, EIO);
	CHECK(file_fsync(a) == EIO);
	CHECK(file_fsync(a) == 0);
	CHECK(file_fsync(b) == EIO);
	CHECK(file_fsync(b) == 0);

	io_error_record(&volume.m_metadata_error, EIO);
	CHECK(file_fsync(b) == EIO);
	CHECK(file_fsync(b) == 0);
	CHECK(file_fsync(a) == EIO);
	CHECK(file_fsync(a) == 0);

	CHECK(file_close(a) == 0);
	CHECK(file_close(b) == 0);
}

/* Failure #1 told to A, then Failure #2 happens -> B opened afterward sees Failure #2. */
static void
scenario_new_failure_after_told_shown(void)
{
	struct path target;
	struct file *a;
	struct file *b;
	struct file *c;

	setup_world();
	target.p_mount = &volume;
	target.p_inode = &regular_inode;
	a = open_by_path(&target);

	/* Failure #1 is told to A. */
	io_error_record(&regular_inode.i_write_error, EIO);
	CHECK(file_fsync(a) == EIO);

	/* Failure #2 occurs afterward and has not been told yet. */
	io_error_record(&regular_inode.i_write_error, ENOSPC);
	b = open_by_path(&target);
	CHECK(file_fsync(b) == ENOSPC);
	CHECK(file_fsync(b) == 0);

	/* Now Failure #2 has been told to B, so C gets 0. */
	c = open_by_resolved(&target);
	CHECK(file_fsync(c) == 0);

	CHECK(file_close(a) == 0);
	CHECK(file_close(b) == 0);
	CHECK(file_close(c) == 0);
}

/* mount_sync() (sync(2)) observing a failure never hides it from a later fsync(). */
static void
scenario_sync_does_not_mark_told(void)
{
	struct path target;
	struct file *b;

	/* File write-back + mount write error observed by mount_sync(). */
	setup_world();
	target.p_mount = &volume;
	target.p_inode = &regular_inode;

	io_error_record(&regular_inode.i_write_error, EIO);
	io_error_record(&volume.m_write_error, EIO);
	CHECK(mount_sync(&volume) == EIO);
	CHECK(mount_sync(&volume) == 0);

	b = open_by_path(&target);
	CHECK(file_fsync(b) == EIO);
	CHECK(file_fsync(b) == 0);
	CHECK(file_close(b) == 0);

	/* Mount metadata + mount write error observed by mount_sync(). */
	setup_world();
	target.p_mount = &volume;
	target.p_inode = &regular_inode;

	io_error_record(&volume.m_metadata_error, EIO);
	io_error_record(&volume.m_write_error, EIO);
	CHECK(mount_sync(&volume) == EIO);
	CHECK(mount_sync(&volume) == 0);

	b = open_by_resolved(&target);
	CHECK(file_fsync(b) == EIO);
	CHECK(file_fsync(b) == 0);
	CHECK(file_close(b) == 0);
}

/*
 * Both open paths initialize cursors AFTER f_ops->open so an overlay redirect
 * of f_vm_inode picks up the inner inode/mount seen values; pseudo files with
 * no inode keep zero cursors.
 */
static void
scenario_overlay_open_redirect_and_pseudo(void)
{
	struct path outer_target;
	struct path inner_target;
	struct file *inner_a;
	struct file *ovl_b;
	struct file *pseudo;
	int use_path;

	for (use_path = 0; use_path <= 1; use_path++) {
		setup_world();
		inner_target.p_mount = &volume;
		inner_target.p_inode = &regular_inode;
		outer_target.p_mount = &outer_volume;
		outer_target.p_inode = &outer_inode;

		/* Record and report both write and metadata failures on the inner inode/mount. */
		inner_a = open_by_resolved(&inner_target);
		io_error_record(&regular_inode.i_write_error, EIO);
		CHECK(file_fsync(inner_a) == EIO);
		io_error_record(&volume.m_metadata_error, EIO);
		CHECK(file_fsync(inner_a) == EIO);
		CHECK(file_close(inner_a) == 0);

		/*
		 * Opening the outer overlay inode runs stub_overlay_open(), which
		 * replaces f_vm_inode with regular_inode.  Cursors must be read
		 * after f_ops->open so the already-told inner failures are skipped.
		 */
		ovl_b = open_via(use_path, &outer_target);
		CHECK(file_vm_inode(ovl_b) == &regular_inode);
		CHECK(atomic_u64_load_acquire(&ovl_b->f_write_error_cursor) == 1);
		CHECK(atomic_u64_load_acquire(&ovl_b->f_metadata_error_cursor) == 1);
		CHECK(file_fsync(ovl_b) == 0);
		CHECK(file_close(ovl_b) == 0);
	}

	/* A pseudo file without an inode leaves both cursors at zero. */
	pseudo = NULL;
	CHECK(file_create_pseudo(&pseudo_ops, O_RDWR, NULL, &pseudo) == 0);
	CHECK(pseudo != NULL);
	CHECK(atomic_u64_load_acquire(&pseudo->f_write_error_cursor) == 0);
	CHECK(atomic_u64_load_acquire(&pseudo->f_metadata_error_cursor) == 0);
	CHECK(file_close(pseudo) == 0);
}

/* Direct backend fsync error told to A hides it from later opener B, not earlier opener C. */
static void
scenario_direct_fsync_failure_marks_told(void)
{
	struct path target;
	struct file *a;
	struct file *b;
	struct file *c;

	setup_world();
	target.p_mount = &volume;
	target.p_inode = &regular_inode;
	a = open_by_path(&target);
	c = open_by_resolved(&target);

	/* A hits a direct EIO on backend fsync; A has been told. */
	backend_fsync_error = EIO;
	CHECK(file_fsync(a) == EIO);
	backend_fsync_error = 0;

	/* B opened afterward does not see A's already-reported EIO. */
	b = open_by_path(&target);
	CHECK(file_fsync(b) == 0);

	/* C was already open before the failure and still sees EIO once. */
	CHECK(file_fsync(c) == EIO);
	CHECK(file_fsync(c) == 0);

	CHECK(file_close(a) == 0);
	CHECK(file_close(b) == 0);
	CHECK(file_close(c) == 0);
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

size_t
hal_space_get_page_size(
	int kernel_space)
{
	(void)kernel_space;
	return KERN_PAGE_SIZE;
}

int
hal_pmem_alloc(
	size_t size,
	size_t alignment,
	hal_physaddr_t *paddr)
{
	void *ptr;

	if (alignment < KERN_PAGE_SIZE)
		alignment = KERN_PAGE_SIZE;
	ptr = aligned_alloc(alignment, size);
	if (ptr == NULL)
		return HAL_ERR_NOMEM;
	*paddr = (hal_physaddr_t)(uintptr_t)ptr;
	return HAL_OK;
}

int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	(void)size;
	if (paddr != NULL)
		free((void *)(uintptr_t)*paddr);
	return HAL_OK;
}

void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

int
vm_phys_kernel_take(
	size_t pages)
{
	(void)pages;
	return 0;
}

void
vm_phys_kernel_settle(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_freed(
	size_t pages)
{
	(void)pages;
}

void
kern_memstat(
	struct kern_memstat *stats)
{
	kern_memset(stats, 0, sizeof(*stats));
	stats->physical_total = 64ULL * 1024ULL * 1024ULL;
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
	return 1;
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
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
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
namei_path_flags_at(
	struct cwdinfo *context,
	const char *path,
	unsigned flags,
	struct path *result)
{
	(void)context;
	(void)path;
	(void)flags;
	path_set(result, lookup_target.p_mount, lookup_target.p_inode);
	return 0;
}

int
namei_path_create_at(
	struct cwdinfo *context,
	const char *path,
	unsigned flags,
	struct path *found,
	struct path *parent,
	struct componentname *last,
	char *storage)
{
	(void)context;
	(void)path;
	(void)flags;
	(void)found;
	(void)parent;
	(void)last;
	(void)storage;
	return EOPNOTSUPP;
}

int
vfs_access(
	const struct inode *inode,
	const struct ucred *cred,
	int requested)
{
	(void)inode;
	(void)cred;
	(void)requested;
	return 0;
}

int
inode_sync(
	struct inode *target)
{
	(void)target;
	return backend_fsync_error;
}

void
inode_ref(
	struct inode *target)
{
	if (target != NULL)
		refcount_get(&target->i_refs);
}

void
inode_release(
	struct inode *target)
{
	if (target != NULL)
		(void)refcount_put(&target->i_refs);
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

int
inode_truncate_limited_cred(
	struct inode *inode,
	off_t size,
	uint64_t limit,
	const struct ucred *cred,
	int *hit)
{
	(void)inode;
	(void)size;
	(void)limit;
	(void)cred;
	(void)hit;
	return EOPNOTSUPP;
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

int
inode_lookup_casefold(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	(void)directory;
	(void)name;
	(void)result;
	return ENOENT;
}

int
inode_creation_request_user(
	struct inode *directory,
	const struct ucred *cred,
	enum inode_type type,
	mode_t mode,
	dev_t rdev,
	void *special,
	struct inode_creation_request *result)
{
	(void)directory;
	(void)cred;
	(void)type;
	(void)mode;
	(void)rdev;
	(void)special;
	(void)result;
	return EOPNOTSUPP;
}

int
inode_creation_request_system(
	enum inode_type type,
	mode_t mode,
	uid_t uid,
	gid_t gid,
	dev_t rdev,
	struct inode_creation_request *result)
{
	(void)type;
	(void)mode;
	(void)uid;
	(void)gid;
	(void)rdev;
	(void)result;
	return EOPNOTSUPP;
}

int
inode_create(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	(void)directory;
	(void)name;
	(void)request;
	(void)result;
	return EOPNOTSUPP;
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
	return 1;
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
backing_claim_check_mount(
	struct disk *disk,
	unsigned flags)
{
	(void)disk;
	(void)flags;
	return 0;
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

void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;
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

const struct kern_boot_parameters *
kern_boot_parameters_current(void)
{
	return NULL;
}

const char *
kern_boot_parameters_value(
	const struct kern_boot_parameters *parameters,
	enum kern_boot_parameter_key key)
{
	(void)parameters;
	(void)key;
	return NULL;
}

struct thread *
thread_current(void)
{
	return NULL;
}

void
inode_dir_changed(
	struct inode *target)
{
	(void)target;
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

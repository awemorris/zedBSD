/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for delegated inner files, file keepers, VM object file
 * selection, record-lock sizing, FIONREAD, fsync ordering, prepared readdir
 * retries, and description-level truncation.
 *
 * Links the real src/kern/vfs/file.c, src/kern/vfs/record-lock.c,
 * src/kern/vm/object.c, and src/kern/vm/object-content.c against lightweight
 * single-threaded host stubs and a stub delegating filesystem.
 */

#include "kern/file.h"
#include "kern/file-async.h"
#include "kern/backing-claim.h"
#include "kern/boot.h"
#include "kern/cache-memory.h"
#include "kern/cred.h"
#include "kern/disk.h"
#include "kern/fat.h"
#include "kern/filedesc.h"
#include "kern/inode.h"
#include "kern/io-error.h"
#include "kern/io-stats.h"
#include "kern/kcrt.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namei.h"
#include "kern/page.h"
#include "kern/pmem.h"
#include "kern/process.h"
#include "kern/record-lock.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/vm-commit.h"
#include "kern/vm-object.h"
#include "kern/vm-phys.h"
#include "kern/vm-reclaim.h"
#include "kern/waitq.h"
#include "object-internal.h"
#include <hal/hal.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/ioctl.h>
#include <uapi/unistd.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Host C library entry points provided by the host runtime at link time. */
extern int printf(const char *fmt, ...);
extern void abort(void);
extern void *malloc(size_t size);
extern void *calloc(size_t count, size_t size);
extern void free(void *ptr);
extern void *memset(void *dst, int value, size_t length);
extern void *memcpy(void *dst, const void *src, size_t length);
extern int memcmp(const void *left, const void *right, size_t length);
extern size_t strlen(const char *text);

/* Capacity of the synthetic physical page pool used by file_pool_init(). */
#define TEST_PMEM_PAGES		64U

/* Backing byte storage size for the in-memory stub filesystem. */
#define TEST_BACKING_BYTES	8192U

/* Sentinel byte placed in unready regions to catch hole leaks. */
#define TEST_HOLE_BYTE		0xEEU

/* Capacity of the chronological close/path/keeper event trace. */
#define TEST_TRACE_MAX		64U

/* Event kinds recorded to verify close, path release, and keeper ordering. */
enum test_event_kind {
	EVENT_OUTER_CLOSE = 1,
	EVENT_INNER_CLOSE = 2,
	EVENT_INNER_PATH_RELEASE = 3,
	EVENT_OUTER_PATH_RELEASE = 4,
	EVENT_KEEPER_PUT = 5,
	EVENT_INNER_FSYNC = 6,
	EVENT_OUTER_FSYNC = 7,
};

/* One recorded event with the lock counts observed when it happened. */
struct test_event {
	enum test_event_kind kind;
	unsigned mutexes_held;
	unsigned spinlocks_held;
};

/* Stub content object owning a keeper, plain handle, and call counters. */
struct stub_content {
	struct file_keeper keeper;
	struct file *plain;
	int close_plain_on_put;
	unsigned refs;
	size_t ready_limit;
	int ready_override;
	unsigned ready_calls;
	off_t last_ready_offset;
	size_t last_ready_length;
	unsigned plain_calls;
	unsigned put_calls;
	unsigned put_mutexes_held;
	unsigned put_spinlocks_held;
	unsigned put_backing_refs_at_call;
};

/* Stub filesystem state shared across tests and reset between groups. */
struct stub_env {
	struct filesystem_type backing_fs;
	struct filesystem_type outer_fs;
	struct filesystem_type plain_fs;
	struct mount backing_mount;
	struct mount outer_mount;
	struct mount plain_mount;
	struct inode backing_inode;
	struct inode outer_inode;
	struct inode dir_inode;
	struct inode plain_inode;
	struct inode plain_dir_inode;
	struct file_ops backing_ops;
	struct file_ops outer_ops;
	struct file_ops dir_ops;
	struct file_ops plain_ops;
	struct file_ops plain_dir_ops;
	uint8_t backing_data[TEST_BACKING_BYTES];
	uint8_t plain_data[TEST_BACKING_BYTES];
	struct stub_content content;
	int outer_open_fail_after_inner;
	int outer_open_fail_before_inner;
	int outer_open_fail_error;
	int outer_open_fail_once;
	int outer_open_calls;
	int outer_close_error;
	int inner_close_error;
	unsigned outer_close_calls;
	unsigned inner_close_calls;
	unsigned plain_close_calls;
	int outer_prepare_error;
	unsigned outer_prepare_calls;
	unsigned last_prepare_how;
	off_t last_prepare_offset;
	size_t last_prepare_length;
	unsigned prepare_mutexes_held;
	unsigned prepare_spinlocks_held;
	int outer_fsync_error;
	int inner_fsync_error;
	int plain_fsync_error;
	int dir_fsync_error;
	unsigned outer_fsync_calls;
	unsigned inner_fsync_calls;
	unsigned plain_fsync_calls;
	unsigned dir_fsync_calls;
	int outer_fsync_flock_held;
	int outer_fsync_trylock_ok;
	int dir_fsync_flock_held;
	int dir_fsync_trylock_ok;
	int plain_fsync_flock_held;
	int inner_fsync_flock_held;
	int inner_fsync_outer_flock_held;
	struct file *active_outer_for_fsync;
	unsigned readdir_prepare_calls;
	int readdir_prepare_fail_at;
	int readdir_prepare_error;
	unsigned readdir_prepare_mutexes_held;
	unsigned readdir_calls;
	unsigned readdir_eagain_remaining;
	int readdir_hard_error_at;
	int readdir_hard_error;
	int readdir_flock_held;
	unsigned plain_readdir_calls;
	int plain_readdir_error;
	unsigned truncate_op_calls;
	off_t last_trunc_size;
	uint64_t last_trunc_limit;
	const struct ucred *last_trunc_cred;
	unsigned last_trunc_content_change;
	off_t last_trunc_actual_size_in;
	int truncate_op_error;
	int truncate_op_limit_exceeded;
	unsigned truncate_op_mutexes_held;
	unsigned inode_truncate_calls;
	off_t last_inode_trunc_size;
	uint64_t last_inode_trunc_limit;
	const struct ucred *last_inode_trunc_cred;
	int inode_truncate_error;
	int inode_truncate_limit_exceeded;
	unsigned pdirect_calls;
	size_t last_pdirect_length;
	off_t last_pdirect_offset;
	int last_pdirect_write;
	unsigned pwrite_calls;
	size_t last_pwrite_length;
	unsigned read_calls;
	size_t last_read_length;
	unsigned pread_calls;
	size_t last_pread_length;
	struct test_event trace[TEST_TRACE_MAX];
	unsigned trace_count;
};

/* Global check counter printed on the second-to-last output line. */
static unsigned long checks_run;

/* Global failure counter so the program reports every failure before failing. */
static unsigned long checks_failed;

/* Active kernel lock counts tracked by the mutex and spinlock stubs. */
static unsigned active_mutex_count;
static unsigned active_spinlock_count;

/* Static page storage backing hal_pmem_alloc() for the file pool. */
static uint8_t test_pmem_storage[TEST_PMEM_PAGES][KERN_PAGE_SIZE];
static unsigned test_pmem_next;

/* Stub hooks controlling VM and I/O-error interactions during tests. */
static int stub_io_error_observe_err;
static unsigned stub_vm_sync_inode_calls;
static int stub_vm_sync_inode_err;
static int stub_waitq_clear_content_active;
static struct inode *stub_waitq_target_inode;
static unsigned stub_waitq_sleep_calls;
static unsigned stub_write_access_begin_calls;
static unsigned stub_write_access_end_calls;
static int stub_write_access_fail_error;
static struct path stub_namei_target;
static int stub_namei_error;
static unsigned stub_vm_cache_evict_calls;

/* Active test environment accessed by callbacks and stubs. */
static struct stub_env env;

/* Forward declarations of test helpers and suites. */
static void check_impl(int condition, const char *expr, int line);
static void trace_push(enum test_event_kind kind);
static int trace_find_first(enum test_event_kind kind);
static void env_reset(void);
static size_t stub_keeper_ready(struct file_keeper *keeper, off_t offset, size_t length);
static struct file *stub_keeper_plain(struct file_keeper *keeper);
static void stub_keeper_put(struct file_keeper *keeper);
static ssize_t backing_read(struct file *file, void *buffer, size_t length);
static ssize_t backing_write(struct file *file, const void *buffer, size_t length);
static ssize_t backing_pread(struct file *file, void *buffer, size_t length, off_t offset);
static ssize_t backing_pwrite(struct file *file, const void *buffer, size_t length, off_t offset);
static ssize_t backing_pdirect(struct file *file, int write, const struct uaccess_pin *pin, size_t pin_offset, size_t length, off_t offset);
static int backing_fsync(struct file *file);
static int backing_close(struct file *file);
static int outer_open(struct file *file);
static int outer_close(struct file *file);
static int outer_prepare(struct file *file, unsigned how, off_t offset, size_t length);
static int outer_fsync(struct file *file);
static int outer_truncate(struct file *file, const struct inode_truncate_request *request, struct inode_truncate_result *result);
static int dir_prepare(struct file *file, unsigned how, off_t offset, size_t length);
static int dir_readdir(struct file *file, struct dirent *entry, int *eof);
static int dir_fsync(struct file *file);
static ssize_t plain_read(struct file *file, void *buffer, size_t length);
static ssize_t plain_pread(struct file *file, void *buffer, size_t length, off_t offset);
static ssize_t plain_pwrite(struct file *file, const void *buffer, size_t length, off_t offset);
static int plain_fsync(struct file *file);
static int plain_close(struct file *file);
static int plain_dir_readdir(struct file *file, struct dirent *entry, int *eof);
static int open_delegated(int flags, struct file **outer_out);
static void test_group_close_and_refs(void);
static void test_group_flags_fionread_locks(void);
static void test_group_ready_guard(void);
static void test_group_vm_object(void);
static void test_group_fsync_readdir_truncate(void);
static void test_group_ordinary_file(void);

#define CHECK(cond) check_impl((cond) != 0, #cond, __LINE__)

/* Keeper operations table wired to stub_content. */
static const struct file_keeper_ops stub_keeper_ops = {
	stub_keeper_ready,
	stub_keeper_plain,
	stub_keeper_put,
};

/*
 * Records one assertion outcome and prints a diagnostic on failure.
 */
static void
check_impl(
	int condition,
	const char *expr,
	int line)
{
	/* Counts every evaluated check for the final report line. */
	checks_run++;

	/* Reports a failed check without stopping earlier diagnostics. */
	if (!condition) {
		checks_failed++;
		printf("FAIL line %d: %s\n", line, expr);
		(void)fflush(NULL);
	}
}

/* Appends one event with the current lock counts to the trace buffer. */
static void
trace_push(
	enum test_event_kind kind)
{
	/* Records the event while room remains in the trace buffer. */
	if (env.trace_count < TEST_TRACE_MAX) {
		env.trace[env.trace_count].kind = kind;
		env.trace[env.trace_count].mutexes_held = active_mutex_count;
		env.trace[env.trace_count].spinlocks_held = active_spinlock_count;
		env.trace_count++;
	}
}

/* Returns the first index of kind in the event trace, or -1 if absent. */
static int
trace_find_first(
	enum test_event_kind kind)
{
	unsigned index;

	/* Scans the trace in chronological order. */
	for (index = 0; index < env.trace_count; index++) {
		if (env.trace[index].kind == kind)
			return (int)index;
	}

	/* Reports that the event never occurred. */
	return -1;
}

/*
 * Stub kernel runtime primitives for host execution.
 */

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	(void)fflush(NULL);
	abort();
}

bool
hal_irq_disable(
	void)
{
	return true;
}

void
hal_irq_enable(
	void)
{
}

int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *paddr)
{
	void *page;

	(void)align;

	/* Serves single-page file-pool chunks from the static pool. */
	if (size != KERN_PAGE_SIZE || test_pmem_next >= TEST_PMEM_PAGES)
		return ENOMEM;
	page = test_pmem_storage[test_pmem_next];
	test_pmem_next++;
	memset(page, 0, KERN_PAGE_SIZE);
	*paddr = (hal_physaddr_t)(uintptr_t)page;
	return 0;
}

int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	(void)paddr;
	(void)size;
	return 0;
}

void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

void
kern_memstat(
	struct kern_memstat *stats)
{
	/* Reports 64 MiB of physical memory so the file pool chooses a roomy limit. */
	memset(stats, 0, sizeof(*stats));
	stats->physical_total = 64UL * 1024UL * 1024UL;
	stats->physical_free = 32UL * 1024UL * 1024UL;
}

void *
kern_malloc(
	size_t size)
{
	if (size == 0)
		size = 1;
	return malloc(size);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	if (count == 0 || size == 0)
		return calloc(1, 1);
	return calloc(count, size);
}

void
kern_free(
	void *ptr)
{
	free(ptr);
}

void
kern_logf(
	const char *fmt,
	...)
{
	(void)fmt;
}

void
kern_preempt_disable(
	void)
{
}

void
kern_preempt_enable(
	void)
{
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	memset(mutex, 0, sizeof(*mutex));
	mutex->guard.rank = rank;
	mutex->guard.name = name;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	/* Stops immediately if a mutex is acquired recursively. */
	if (mutex->locked != 0)
		hal_fatal(__FILE__, __LINE__, "recursive mutex_lock in host test");
	mutex->locked = 1;
	active_mutex_count++;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	/* Fails if already held, otherwise acquires and counts it. */
	if (mutex->locked != 0)
		return 0;
	mutex->locked = 1;
	active_mutex_count++;
	return 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	/* Stops immediately if an unheld mutex is unlocked. */
	if (mutex->locked == 0 || active_mutex_count == 0)
		hal_fatal(__FILE__, __LINE__, "unbalanced mutex_unlock in host test");
	mutex->locked = 0;
	active_mutex_count--;
}

int
mutex_owned(
	struct mutex *mutex)
{
	if (mutex == NULL)
		return 0;
	return mutex->locked != 0;
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	/* Stops immediately on recursive spinlock acquisition. */
	if (atomic_load_acquire(&lock->held) != 0U)
		hal_fatal(__FILE__, __LINE__, "recursive spin_lock_irqsave in host test");
	atomic_store_release(&lock->held, 1U);
	active_spinlock_count++;
	return 1UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;

	/* Stops immediately on unbalanced spinlock release. */
	if (atomic_load_acquire(&lock->held) == 0U || active_spinlock_count == 0)
		hal_fatal(__FILE__, __LINE__, "unbalanced spin_unlock_irqrestore in host test");
	atomic_store_release(&lock->held, 0U);
	active_spinlock_count--;
}

void
waitq_init(
	struct wait_queue *wq,
	const char *name)
{
	memset(wq, 0, sizeof(*wq));
	wq->name = name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *wq)
{
	return wq->sequence;
}

int
waitq_sleep(
	struct wait_queue *wq,
	struct spinlock *lock,
	uint64_t seq,
	uint64_t deadline,
	unsigned flags)
{
	(void)lock;
	(void)seq;
	(void)deadline;
	(void)flags;

	/* Simulates a competing content transaction finishing when requested. */
	stub_waitq_sleep_calls++;
	if (stub_waitq_clear_content_active &&
	    stub_waitq_target_inode != NULL &&
	    wq == &stub_waitq_target_inode->i_vm_waitq) {
		stub_waitq_target_inode->i_vm_content_active = 0;
		stub_waitq_clear_content_active = 0;
	}

	return 0;
}

void
waitq_wake_all(
	struct wait_queue *wq)
{
	if (wq != NULL)
		wq->sequence++;
}

int
copyin(
	uintptr_t src,
	void *dst,
	size_t length)
{
	memcpy(dst, (const void *)src, length);
	return 0;
}

int
copyout(
	const void *src,
	uintptr_t dst,
	size_t length)
{
	memcpy((void *)dst, src, length);
	return 0;
}

void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

int
vm_phys_kernel_take(
	size_t pages)
{
	(void)pages;
	return 0;
}

void
vm_phys_kernel_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_settle(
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

/* No case here runs short of memory: a wait gives up at once. */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	(void)started;
	(void)site;
	(void)flags;
	return ENOMEM;
}

int
vm_commit_reserve(
	size_t bytes)
{
	(void)bytes;
	return 0;
}

void
vm_commit_release(
	size_t bytes)
{
	(void)bytes;
}

void
file_async_forget(
	struct file *file)
{
	(void)file;
}

const struct ucred *
cred_current(
	void)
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

struct thread *
thread_current(
	void)
{
	return NULL;
}

void
process_ref(
	struct process *process)
{
	if (process != NULL)
		refcount_get(&process->refs);
}

void
process_release(
	struct process *process)
{
	if (process != NULL)
		(void)refcount_put(&process->refs);
}

void
inode_ref(
	struct inode *inode)
{
	if (inode != NULL)
		refcount_get(&inode->i_refs);
}

void
inode_release(
	struct inode *inode)
{
	if (inode != NULL)
		(void)refcount_put(&inode->i_refs);
}

void
mount_release(
	struct mount *mountp)
{
	if (mountp != NULL)
		(void)refcount_put(&mountp->m_refs);
}

void
path_init(
	struct path *path)
{
	if (path != NULL) {
		path->p_mount = NULL;
		path->p_inode = NULL;
	}
}

void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode)
{
	/* Takes references on the mount and inode owned by the path. */
	path->p_mount = mountp;
	path->p_inode = inode;
	if (mountp != NULL)
		refcount_get(&mountp->m_refs);
	if (inode != NULL)
		inode_ref(inode);
}

void
path_release(
	struct path *path)
{
	struct inode *inode;
	struct mount *mountp;

	/* Records which inode's path is being released to check close ordering. */
	if (path == NULL)
		return;
	inode = path->p_inode;
	mountp = path->p_mount;
	path->p_inode = NULL;
	path->p_mount = NULL;
	if (inode != NULL)
		inode_release(inode);
	if (mountp != NULL)
		mount_release(mountp);
	if (inode == &env.backing_inode)
		trace_push(EVENT_INNER_PATH_RELEASE);
	else if (inode == &env.outer_inode)
		trace_push(EVENT_OUTER_PATH_RELEASE);
}

int
inode_write_access_begin(
	struct inode *inode)
{
	(void)inode;

	/* Allows tests to inject an open failure before f_ops->open runs. */
	stub_write_access_begin_calls++;
	if (stub_write_access_fail_error != 0)
		return stub_write_access_fail_error;
	return 0;
}

void
inode_write_access_end(
	struct inode *inode)
{
	(void)inode;
	stub_write_access_end_calls++;
}

int
inode_exec_text_begin(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

void
inode_exec_text_end(
	struct inode *inode)
{
	(void)inode;
}

int
inode_sync(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

void
inode_touch(
	struct inode *inode,
	unsigned mask)
{
	(void)inode;
	(void)mask;
}

int
inode_truncate_limited_cred(
	struct inode *i,
	off_t size,
	uint64_t growth_limit,
	const struct ucred *cred,
	int *limit_exceeded)
{
	(void)i;

	/* Records arguments passed through the fallback inode truncate path. */
	env.inode_truncate_calls++;
	env.last_inode_trunc_size = size;
	env.last_inode_trunc_limit = growth_limit;
	env.last_inode_trunc_cred = cred;
	if (limit_exceeded != NULL)
		*limit_exceeded = env.inode_truncate_limit_exceeded;
	return env.inode_truncate_error;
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
vfs_clear_setid_on_write(
	struct inode *inode,
	const struct ucred *cred)
{
	(void)inode;
	(void)cred;
	return 0;
}

int
vfs_clear_setid_on_writeback(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

int
mount_readdir_child(
	const struct path *directory,
	unsigned *cursor,
	struct dirent *entry)
{
	(void)directory;
	(void)cursor;
	(void)entry;
	return ENOENT;
}

int
mount_child_shadows(
	const struct path *directory,
	const char *name)
{
	(void)directory;
	(void)name;
	return 0;
}

void
mount_vfs_transaction_enter(
	struct mount *mountp)
{
	(void)mountp;
}

void
mount_vfs_transaction_leave(
	struct mount *mountp)
{
	(void)mountp;
}

struct mount *
mount_root_get_ref(
	void)
{
	return NULL;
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

	/* Resolves to the configured stub target for openat failure-path tests. */
	if (stub_namei_error != 0)
		return stub_namei_error;
	if (stub_namei_target.p_inode == NULL)
		return ENOENT;
	path_set(result, stub_namei_target.p_mount, stub_namei_target.p_inode);
	return 0;
}

int
namei_path_create_at(
	struct cwdinfo *context,
	const char *path,
	unsigned int flags,
	struct path *found,
	struct path *parent,
	struct componentname *last,
	char storage[NAME_MAX + 1U])
{
	(void)context;
	(void)path;
	(void)flags;
	(void)parent;
	(void)last;
	(void)storage;

	/* Resolves an existing stub target for writable openat tests. */
	if (stub_namei_error != 0)
		return stub_namei_error;
	if (stub_namei_target.p_inode == NULL)
		return ENOENT;
	path_set(found, stub_namei_target.p_mount, stub_namei_target.p_inode);
	return 0;
}

int
inode_create(
	struct inode *dir,
	const struct componentname *name,
	const struct inode_creation_request *req,
	struct inode **out)
{
	(void)dir;
	(void)name;
	(void)req;
	(void)out;
	return EOPNOTSUPP;
}

int
inode_creation_request_user(
	struct inode *parent,
	const struct ucred *cred,
	enum inode_type type,
	mode_t mode,
	dev_t rdev,
	void *private_data,
	struct inode_creation_request *request)
{
	(void)parent;
	(void)cred;
	(void)type;
	(void)mode;
	(void)rdev;
	(void)private_data;
	if (request != NULL)
		memset(request, 0, sizeof(*request));
	return EOPNOTSUPP;
}

int
inode_creation_request_system(
	enum inode_type type,
	mode_t mode,
	uid_t uid,
	gid_t gid,
	dev_t rdev,
	struct inode_creation_request *request)
{
	(void)type;
	(void)mode;
	(void)uid;
	(void)gid;
	(void)rdev;
	if (request != NULL)
		memset(request, 0, sizeof(*request));
	return EOPNOTSUPP;
}

int
inode_lookup_casefold(
	struct inode *dir,
	const struct componentname *name,
	struct inode **out)
{
	(void)dir;
	(void)name;
	(void)out;
	return ENOENT;
}

int
backing_mutation_begin_inode(
	struct inode *inode,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	if (guard != NULL)
		memset(guard, 0, sizeof(*guard));
	return 0;
}

int
backing_mutation_begin_inode_claimed(
	struct inode *inode,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	(void)inode;
	(void)claim;
	if (guard != NULL)
		memset(guard, 0, sizeof(*guard));
	return 0;
}

void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	(void)guard;
}

int
backing_claim_prepare_inode(
	struct inode *inode,
	enum backing_claim_owner owner,
	struct backing_claim **result)
{
	(void)inode;
	(void)owner;
	(void)result;
	return EOPNOTSUPP;
}

int
backing_claim_finalize_file(
	struct backing_claim *claim,
	struct file *file,
	const struct backing_claim_extent *entries,
	unsigned count)
{
	(void)claim;
	(void)file;
	(void)entries;
	(void)count;
	return EOPNOTSUPP;
}

int
backing_claim_inode_matches(
	const struct backing_claim *claim,
	struct inode *inode,
	int *matched)
{
	(void)claim;
	(void)inode;
	if (matched != NULL)
		*matched = 0;
	return 0;
}

void
backing_claim_release(
	struct backing_claim *claim)
{
	(void)claim;
}

int
filedesc_get_file(
	struct filedesc *fd,
	int num,
	struct file **result)
{
	(void)fd;
	(void)num;
	(void)result;
	return EBADF;
}

int
cwdinfo_init(
	struct cwdinfo *cwdi,
	const struct path *root)
{
	(void)cwdi;
	(void)root;
	return 0;
}

void
cwdinfo_destroy(
	struct cwdinfo *cwdi)
{
	(void)cwdi;
}

const struct kern_boot_parameters *
kern_boot_parameters_current(
	void)
{
	return NULL;
}

const char *
kern_boot_parameters_value(
	const struct kern_boot_parameters *params,
	enum kern_boot_parameter_key key)
{
	(void)params;
	(void)key;
	return NULL;
}

int
disk_sector_supported(
	const struct disk *disk)
{
	(void)disk;
	return 0;
}

const struct filesystem_type fat_filesystem_type;

/*
 * Stubs for VM object collaborators outside object.c and object-content.c.
 */

int
vm_object_sync_inode(
	struct inode *inode)
{
	(void)inode;
	stub_vm_sync_inode_calls++;
	return stub_vm_sync_inode_err;
}

void
io_error_record(
	struct io_error_state *state,
	int error)
{
	if (state != NULL && error != 0) {
		state->sequence++;
		state->error = error;
	}
}

void
io_error_snapshot(
	struct io_error_state *state,
	struct io_error_snapshot *snapshot)
{
	if (snapshot == NULL)
		return;
	if (state == NULL) {
		snapshot->sequence = 0;
		snapshot->error = 0;
		return;
	}
	snapshot->sequence = state->sequence;
	snapshot->error = state->error;
}

int
io_error_observe(
	const struct io_error_snapshot *snapshot,
	volatile uint64_t *cursor)
{
	(void)snapshot;
	(void)cursor;
	return stub_io_error_observe_err;
}

int
vm_object_has_dirty_pages_locked(
	struct vm_object *object)
{
	(void)object;
	return 0;
}

int
vm_object_has_busy_pages_locked(
	const struct vm_object *object)
{
	(void)object;
	return 0;
}

int
vm_object_has_busy_pages(
	struct vm_object *object)
{
	(void)object;
	return 0;
}

void
vm_object_clear_page_dirty_locked(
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

void
vm_object_page_index_insert(
	struct vm_object *object,
	struct vm_object_page *page)
{
	(void)object;
	(void)page;
}

void
vm_object_page_index_remove(
	struct vm_object *object,
	struct vm_object_page *page)
{
	(void)object;
	(void)page;
}

struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *object,
	uint64_t offset)
{
	(void)object;
	(void)offset;
	return NULL;
}

struct vm_object_page *
vm_object_find_page(
	struct vm_object *object,
	off_t offset)
{
	(void)object;
	(void)offset;
	return NULL;
}

int
vm_object_page_overlaps(
	const struct vm_object_page *page,
	uint64_t start,
	uint64_t end)
{
	(void)page;
	(void)start;
	(void)end;
	return 0;
}

void
vm_object_page_dirty_link(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_page_dirty_unlink(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_page_dirty_mark(
	struct vm_object_page *page)
{
	(void)page;
}

void
vm_object_page_store_mark(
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
vm_object_record_writeback_error_locked(
	struct vm_object *object,
	int error)
{
	(void)object;
	(void)error;
}

int
vm_object_write_page_data(
	struct vm_object *object,
	struct vm_object_page *page,
	off_t logical_size,
	int inode_io_owned)
{
	(void)object;
	(void)page;
	(void)logical_size;
	(void)inode_io_owned;
	return 0;
}

int
vm_object_sync_range_internal(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags,
	int detaching,
	int resize_owner,
	off_t resize_target)
{
	(void)object;
	(void)offset;
	(void)size;
	(void)flags;
	(void)detaching;
	(void)resize_owner;
	(void)resize_target;
	return 0;
}

void
vm_object_cache_mark_used_locked(
	struct vm_object *object)
{
	if (object != NULL)
		object->last_use = ++object_use_generation;
}

int
vm_object_cache_evict_one(
	struct mount *mount)
{
	struct vm_object *object;
	struct vm_object *victim;
	bool enabled;

	/* Evicts one unmapped cached object so tests can drive object destruction. */
	stub_vm_cache_evict_calls++;
	victim = NULL;
	enabled = vm_object_registry_lock();
	for (object = shared_objects; object != NULL; object = object->next) {
		if (mount != NULL &&
		    (object->inode == NULL || object->inode->i_mount != mount))
			continue;
		if ((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0 &&
		    object->mapping_count == 0 &&
		    object->active_operations == 0 &&
		    (object->flags & VM_OBJECT_DETACHING) == 0) {
			victim = object;
			break;
		}
	}

	if (victim != NULL) {
		victim->flags &= ~VM_OBJECT_CACHE_REFERENCE;
		if (cache_objects > 0)
			cache_objects--;
		(void)vm_object_unlink_locked(victim);
	}

	vm_object_registry_unlock(enabled);
	if (victim == NULL)
		return 0;

	/* Drops the registry reference and frees the evicted object. */
	if (refcount_put(&victim->refs))
		vm_object_destroy(victim);
	return 1;
}

int
vm_object_cache_read_missing(
	struct vm_object *object,
	off_t offset,
	void *buffer,
	size_t length,
	ssize_t *result,
	int *handled,
	int *stop)
{
	(void)object;
	(void)offset;
	(void)buffer;
	(void)length;
	if (result != NULL)
		*result = 0;
	if (handled != NULL)
		*handled = 0;
	if (stop != NULL)
		*stop = 1;
	return ENOENT;
}

int
vm_object_page_pin(
	struct vm_object_page *page)
{
	(void)page;
	return 0;
}

void
vm_object_page_unpin(
	struct vm_object_page *page)
{
	(void)page;
}

int
vm_object_fault(
	struct vm_object *object,
	off_t offset,
	int access,
	int *storable,
	struct vm_object_page **result)
{
	(void)object;
	(void)offset;
	(void)access;
	(void)storable;
	(void)result;
	return EOPNOTSUPP;
}

size_t
vm_object_prefetch_consume(
	struct vm_object_page *page,
	size_t start,
	size_t length)
{
	(void)page;
	(void)start;
	(void)length;
	return 0;
}

void
vm_object_prefetch_retire(
	struct vm_object_page *page)
{
	(void)page;
}

int
cache_memory_reserve(
	enum cache_memory_kind kind,
	size_t pages,
	int wait)
{
	(void)kind;
	(void)pages;
	(void)wait;
	return 0;
}

void
cache_memory_commit(
	enum cache_memory_kind kind,
	size_t pages)
{
	(void)kind;
	(void)pages;
}

void
cache_memory_cancel(
	enum cache_memory_kind kind,
	size_t pages)
{
	(void)kind;
	(void)pages;
}

void
cache_memory_release(
	enum cache_memory_kind kind,
	size_t pages)
{
	(void)kind;
	(void)pages;
}

/*
 * Stub keeper and filesystem callbacks.
 */

/* Reports how many bytes from offset are currently ready in stub_content. */
static size_t
stub_keeper_ready(
	struct file_keeper *keeper,
	off_t offset,
	size_t length)
{
	struct stub_content *content;

	content = (struct stub_content *)keeper;
	content->ready_calls++;
	content->last_ready_offset = offset;
	content->last_ready_length = length;

	/* Returns the explicit override limit when configured by the test. */
	if (content->ready_override) {
		if (content->ready_limit < length)
			return content->ready_limit;
		return length;
	}

	/* Otherwise reports the full requested length as ready. */
	return length;
}

/* Returns the plain read-write handle associated with stub_content. */
static struct file *
stub_keeper_plain(
	struct file_keeper *keeper)
{
	struct stub_content *content;

	content = (struct stub_content *)keeper;
	content->plain_calls++;
	return content->plain;
}

/* Drops one inner-file hold on stub_content and records lock/path invariants. */
static void
stub_keeper_put(
	struct file_keeper *keeper)
{
	struct stub_content *content;
	struct file *plain_to_close;

	content = (struct stub_content *)keeper;
	content->put_calls++;
	content->put_mutexes_held = active_mutex_count;
	content->put_spinlocks_held = active_spinlock_count;
	content->put_backing_refs_at_call = refcount_load(&env.backing_inode.i_refs);
	trace_push(EVENT_KEEPER_PUT);

	/* Drops the keeper's reference count and releases plain on the last hold. */
	if (content->refs > 0)
		content->refs--;
	if (content->refs == 0 &&
	    content->close_plain_on_put &&
	    content->plain != NULL) {
		plain_to_close = content->plain;
		content->plain = NULL;
		(void)file_close(plain_to_close);
	}
}

/* Reads bytes from the stub backing buffer at file->f_offset. */
static ssize_t
backing_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	size_t avail;

	env.read_calls++;
	env.last_read_length = length;
	if (file->f_offset < 0 ||
	    (uint64_t)file->f_offset >= (uint64_t)file->f_inode->i_size)
		return 0;
	avail = (size_t)((uint64_t)file->f_inode->i_size -
	    (uint64_t)file->f_offset);
	if (length > avail)
		length = avail;
	memcpy(buffer, &env.backing_data[file->f_offset], length);
	file->f_offset += (off_t)length;
	return (ssize_t)length;
}

/* Writes bytes into the stub backing buffer at file->f_offset. */
static ssize_t
backing_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	size_t avail;

	env.pwrite_calls++;
	env.last_pwrite_length = length;
	if (file->f_offset < 0 ||
	    (uint64_t)file->f_offset >= TEST_BACKING_BYTES)
		return -ENOSPC;
	avail = TEST_BACKING_BYTES - (size_t)file->f_offset;
	if (length > avail)
		length = avail;
	memcpy(&env.backing_data[file->f_offset], buffer, length);
	file->f_offset += (off_t)length;
	if (file->f_offset > file->f_inode->i_size)
		file->f_inode->i_size = file->f_offset;
	return (ssize_t)length;
}

/* Reads bytes from the stub backing buffer at an explicit offset. */
static ssize_t
backing_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	size_t avail;

	env.pread_calls++;
	env.last_pread_length = length;
	if (offset < 0 || (uint64_t)offset >= (uint64_t)file->f_inode->i_size)
		return 0;
	avail = (size_t)((uint64_t)file->f_inode->i_size - (uint64_t)offset);
	if (length > avail)
		length = avail;
	memcpy(buffer, &env.backing_data[offset], length);
	return (ssize_t)length;
}

/* Writes bytes into the stub backing buffer at an explicit offset. */
static ssize_t
backing_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	size_t avail;

	env.pwrite_calls++;
	env.last_pwrite_length = length;
	if (offset < 0 || (uint64_t)offset >= TEST_BACKING_BYTES)
		return -ENOSPC;
	avail = TEST_BACKING_BYTES - (size_t)offset;
	if (length > avail)
		length = avail;
	memcpy(&env.backing_data[offset], buffer, length);
	if (offset + (off_t)length > file->f_inode->i_size)
		file->f_inode->i_size = offset + (off_t)length;
	return (ssize_t)length;
}

/* Records a direct pinned transfer against the stub backing file. */
static ssize_t
backing_pdirect(
	struct file *file,
	int write,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length,
	off_t offset)
{
	(void)file;
	(void)pin;
	(void)pin_offset;

	env.pdirect_calls++;
	env.last_pdirect_write = write;
	env.last_pdirect_length = length;
	env.last_pdirect_offset = offset;
	return (ssize_t)length;
}

/* Records an inner backing fsync call and its lock state. */
static int
backing_fsync(
	struct file *file)
{
	env.inner_fsync_calls++;
	env.inner_fsync_flock_held = mutex_owned(&file->f_lock);
	if (env.active_outer_for_fsync != NULL)
		env.inner_fsync_outer_flock_held =
		    mutex_owned(&env.active_outer_for_fsync->f_lock);
	trace_push(EVENT_INNER_FSYNC);
	return env.inner_fsync_error;
}

/* Records an inner backing close call. */
static int
backing_close(
	struct file *file)
{
	(void)file;
	env.inner_close_calls++;
	trace_push(EVENT_INNER_CLOSE);
	return env.inner_close_error;
}

/* Opens an inner backing file for a delegated outer file. */
static int
outer_open(
	struct file *file)
{
	struct path backing_path;
	struct file *inner;
	int inner_flags;
	int error;

	env.outer_open_calls++;

	/* Optionally fails before allocating an inner backing file. */
	if (env.outer_open_fail_before_inner)
		return env.outer_open_fail_error;

	/* Opens the backing file with the matching access and status flags. */
	backing_path.p_mount = &env.backing_mount;
	backing_path.p_inode = &env.backing_inode;
	inner_flags = file_status_flags_get(file) &
	    (O_ACCMODE | O_APPEND | O_NONBLOCK | O_SYNC | O_DSYNC);
	if ((inner_flags & O_ACCMODE) == O_EXEC)
		inner_flags = (inner_flags & ~O_ACCMODE) | O_RDONLY;
	error = file_open_resolved_class(&backing_path, inner_flags, &inner, 0);
	if (error != 0)
		return error;

	/* Attaches the shared keeper; rolls back cleanly on a midway failure. */
	env.content.refs++;
	inner->f_keeper = &env.content.keeper;
	if (env.outer_open_fail_after_inner) {
		if (env.outer_open_fail_once)
			env.outer_open_fail_after_inner = 0;
		(void)file_close(inner);
		return env.outer_open_fail_error;
	}

	/* Binds the completed inner file onto the outer description. */
	file->f_inner = inner;

	return 0;
}

/* Records the outer filesystem close before file_close() tears down f_inner. */
static int
outer_close(
	struct file *file)
{
	(void)file;
	env.outer_close_calls++;
	trace_push(EVENT_OUTER_CLOSE);
	return env.outer_close_error;
}

/* Records a range-preparation call on a delegated regular file. */
static int
outer_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	(void)file;
	env.outer_prepare_calls++;
	env.last_prepare_how = how;
	env.last_prepare_offset = offset;
	env.last_prepare_length = length;
	env.prepare_mutexes_held = active_mutex_count;
	env.prepare_spinlocks_held = active_spinlock_count;
	return env.outer_prepare_error;
}

/* Records the outer fsync call and checks that f_lock is not held. */
static int
outer_fsync(
	struct file *file)
{
	env.outer_fsync_calls++;
	env.outer_fsync_flock_held = mutex_owned(&file->f_lock);
	env.outer_fsync_trylock_ok = 0;
	if (mutex_trylock(&file->f_lock)) {
		env.outer_fsync_trylock_ok = 1;
		mutex_unlock(&file->f_lock);
	}

	trace_push(EVENT_OUTER_FSYNC);
	return env.outer_fsync_error;
}

/* Records a description-level truncate call and fills result. */
static int
outer_truncate(
	struct file *file,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	(void)file;
	env.truncate_op_calls++;
	env.last_trunc_size = request->size;
	env.last_trunc_limit = request->growth_limit;
	env.last_trunc_cred = request->credential;
	env.last_trunc_content_change = request->content_change;
	env.last_trunc_actual_size_in = result->actual_size;
	env.truncate_op_mutexes_held = active_mutex_count;
	result->limit_exceeded = env.truncate_op_limit_exceeded;
	if (env.truncate_op_error == 0)
		result->actual_size = request->size;
	return env.truncate_op_error;
}

/* Prepares a directory listing outside f_lock. */
static int
dir_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	(void)file;
	env.readdir_prepare_calls++;
	env.last_prepare_how = how;
	env.last_prepare_offset = offset;
	env.last_prepare_length = length;
	env.readdir_prepare_mutexes_held = active_mutex_count;
	if (env.readdir_prepare_fail_at > 0 &&
	    env.readdir_prepare_calls == (unsigned)env.readdir_prepare_fail_at)
		return env.readdir_prepare_error;
	return 0;
}

/* Produces EAGAIN a configured number of times, then yields one entry. */
static int
dir_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	env.readdir_calls++;
	env.readdir_flock_held = mutex_owned(&file->f_lock);
	if (env.readdir_hard_error_at > 0 &&
	    env.readdir_calls == (unsigned)env.readdir_hard_error_at)
		return env.readdir_hard_error;
	if (env.readdir_eagain_remaining > 0) {
		env.readdir_eagain_remaining--;
		return EAGAIN;
	}

	entry->d_ino = 42;
	entry->d_type = INODE_REG;
	memcpy(entry->d_name, "alpha", 6);
	*eof = 0;
	return 0;
}

/* Records a prepared directory's fsync call and checks f_lock is not held. */
static int
dir_fsync(
	struct file *file)
{
	env.dir_fsync_calls++;
	env.dir_fsync_flock_held = mutex_owned(&file->f_lock);
	env.dir_fsync_trylock_ok = 0;
	if (mutex_trylock(&file->f_lock)) {
		env.dir_fsync_trylock_ok = 1;
		mutex_unlock(&file->f_lock);
	}

	return env.dir_fsync_error;
}

/* Reads from the ordinary (non-delegated) stub file. */
static ssize_t
plain_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	size_t avail;

	if (file->f_offset < 0 ||
	    (uint64_t)file->f_offset >= (uint64_t)file->f_inode->i_size)
		return 0;
	avail = (size_t)((uint64_t)file->f_inode->i_size -
	    (uint64_t)file->f_offset);
	if (length > avail)
		length = avail;
	memcpy(buffer, &env.plain_data[file->f_offset], length);
	file->f_offset += (off_t)length;
	return (ssize_t)length;
}

/* Reads at an explicit offset from the ordinary stub file. */
static ssize_t
plain_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	size_t avail;

	if (offset < 0 || (uint64_t)offset >= (uint64_t)file->f_inode->i_size)
		return 0;
	avail = (size_t)((uint64_t)file->f_inode->i_size - (uint64_t)offset);
	if (length > avail)
		length = avail;
	memcpy(buffer, &env.plain_data[offset], length);
	return (ssize_t)length;
}

/* Writes at an explicit offset to the ordinary stub file. */
static ssize_t
plain_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	size_t avail;

	if (offset < 0 || (uint64_t)offset >= TEST_BACKING_BYTES)
		return -ENOSPC;
	avail = TEST_BACKING_BYTES - (size_t)offset;
	if (length > avail)
		length = avail;
	memcpy(&env.plain_data[offset], buffer, length);
	if (offset + (off_t)length > file->f_inode->i_size)
		file->f_inode->i_size = offset + (off_t)length;
	return (ssize_t)length;
}

/* Records an ordinary file's fsync call and checks f_lock is held. */
static int
plain_fsync(
	struct file *file)
{
	env.plain_fsync_calls++;
	env.plain_fsync_flock_held = mutex_owned(&file->f_lock);
	return env.plain_fsync_error;
}

/* Records an ordinary file's close call. */
static int
plain_close(
	struct file *file)
{
	(void)file;
	env.plain_close_calls++;
	return 0;
}

/* Ordinary directory readdir without prepare hook. */
static int
plain_dir_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	(void)file;
	env.plain_readdir_calls++;
	if (env.plain_readdir_error != 0)
		return env.plain_readdir_error;
	entry->d_ino = 7;
	entry->d_type = INODE_REG;
	memcpy(entry->d_name, "plain", 6);
	*eof = 0;
	return 0;
}

/* Resets all stub mounts, inodes, ops, and counters between test groups. */
static void
env_reset(
	void)
{
	/* Clears all VM objects still sitting in the cache from earlier tests. */
	while (vm_object_cache_evict_one(NULL) != 0)
		;

	/* Zeroes the test environment and stub controls. */
	memset(&env, 0, sizeof(env));
	stub_io_error_observe_err = 0;
	stub_vm_sync_inode_calls = 0;
	stub_vm_sync_inode_err = 0;
	stub_waitq_clear_content_active = 0;
	stub_waitq_target_inode = NULL;
	stub_waitq_sleep_calls = 0;
	stub_write_access_begin_calls = 0;
	stub_write_access_end_calls = 0;
	stub_write_access_fail_error = 0;
	stub_namei_target.p_mount = NULL;
	stub_namei_target.p_inode = NULL;
	stub_namei_error = 0;
	stub_vm_cache_evict_calls = 0;

	/* Configures the backing filesystem (disk-like cacheable backing). */
	env.backing_fs.fs_name = "stub-backing";
	env.backing_fs.fs_flags = 0U;
	env.backing_mount.m_type = &env.backing_fs;
	refcount_init(&env.backing_mount.m_refs, 1);

	/* Configures the delegated external filesystem. */
	env.outer_fs.fs_name = "stub-outer";
	env.outer_fs.fs_flags = FILESYSTEM_EXTERNAL;
	env.outer_mount.m_type = &env.outer_fs;
	refcount_init(&env.outer_mount.m_refs, 1);

	/* Configures an ordinary non-delegated filesystem. */
	env.plain_fs.fs_name = "stub-plain";
	env.plain_fs.fs_flags = 0U;
	env.plain_mount.m_type = &env.plain_fs;
	refcount_init(&env.plain_mount.m_refs, 1);

	/* Initializes backing file operations. */
	env.backing_ops.read = backing_read;
	env.backing_ops.write = backing_write;
	env.backing_ops.pread = backing_pread;
	env.backing_ops.pwrite = backing_pwrite;
	env.backing_ops.pdirect = backing_pdirect;
	env.backing_ops.fsync = backing_fsync;
	env.backing_ops.close = backing_close;

	/* Initializes delegated outer file operations (no direct read/write/pread/pwrite). */
	env.outer_ops.open = outer_open;
	env.outer_ops.close = outer_close;
	env.outer_ops.prepare = outer_prepare;
	env.outer_ops.fsync = outer_fsync;
	env.outer_ops.truncate = outer_truncate;

	/* Initializes prepared directory operations (no f_inner). */
	env.dir_ops.prepare = dir_prepare;
	env.dir_ops.readdir = dir_readdir;
	env.dir_ops.fsync = dir_fsync;

	/* Initializes ordinary file and directory operations. */
	env.plain_ops.read = plain_read;
	env.plain_ops.pread = plain_pread;
	env.plain_ops.pwrite = plain_pwrite;
	env.plain_ops.fsync = plain_fsync;
	env.plain_ops.close = plain_close;
	env.plain_dir_ops.readdir = plain_dir_readdir;

	/* Initializes the backing inode. */
	env.backing_inode.i_ino = 100;
	env.backing_inode.i_type = INODE_REG;
	env.backing_inode.i_mode = 0600;
	env.backing_inode.i_size = 1024;
	env.backing_inode.i_mount = &env.backing_mount;
	env.backing_inode.i_fop = &env.backing_ops;
	refcount_init(&env.backing_inode.i_refs, 1);
	(void)mutex_init(&env.backing_inode.i_lock, LOCK_RANK_INODE, "backing inode");
	(void)mutex_init(&env.backing_inode.i_io_lock, LOCK_RANK_INODE_IO, "backing io");
	spin_init(&env.backing_inode.i_vm_lock, LOCK_RANK_VM_RESIZE, "backing vm");
	waitq_init(&env.backing_inode.i_vm_waitq, "backing vm wait");

	/* Initializes the outer regular inode. */
	env.outer_inode.i_ino = 200;
	env.outer_inode.i_type = INODE_REG;
	env.outer_inode.i_mode = 0644;
	env.outer_inode.i_size = 9999;
	env.outer_inode.i_mount = &env.outer_mount;
	env.outer_inode.i_fop = &env.outer_ops;
	refcount_init(&env.outer_inode.i_refs, 1);
	(void)mutex_init(&env.outer_inode.i_lock, LOCK_RANK_INODE, "outer inode");
	(void)mutex_init(&env.outer_inode.i_io_lock, LOCK_RANK_INODE_IO, "outer io");
	spin_init(&env.outer_inode.i_vm_lock, LOCK_RANK_VM_RESIZE, "outer vm");
	waitq_init(&env.outer_inode.i_vm_waitq, "outer vm wait");

	/* Initializes the prepared directory inode. */
	env.dir_inode.i_ino = 201;
	env.dir_inode.i_type = INODE_DIR;
	env.dir_inode.i_mode = 0755;
	env.dir_inode.i_mount = &env.outer_mount;
	env.dir_inode.i_fop = &env.dir_ops;
	refcount_init(&env.dir_inode.i_refs, 1);
	(void)mutex_init(&env.dir_inode.i_lock, LOCK_RANK_INODE, "dir inode");

	/* Initializes the ordinary regular inode. */
	env.plain_inode.i_ino = 300;
	env.plain_inode.i_type = INODE_REG;
	env.plain_inode.i_mode = 0644;
	env.plain_inode.i_size = 512;
	env.plain_inode.i_mount = &env.plain_mount;
	env.plain_inode.i_fop = &env.plain_ops;
	refcount_init(&env.plain_inode.i_refs, 1);
	(void)mutex_init(&env.plain_inode.i_lock, LOCK_RANK_INODE, "plain inode");
	(void)mutex_init(&env.plain_inode.i_io_lock, LOCK_RANK_INODE_IO, "plain io");
	spin_init(&env.plain_inode.i_vm_lock, LOCK_RANK_VM_RESIZE, "plain vm");
	waitq_init(&env.plain_inode.i_vm_waitq, "plain vm wait");

	/* Initializes the ordinary directory inode. */
	env.plain_dir_inode.i_ino = 301;
	env.plain_dir_inode.i_type = INODE_DIR;
	env.plain_dir_inode.i_mode = 0755;
	env.plain_dir_inode.i_mount = &env.plain_mount;
	env.plain_dir_inode.i_fop = &env.plain_dir_ops;
	refcount_init(&env.plain_dir_inode.i_refs, 1);
	(void)mutex_init(&env.plain_dir_inode.i_lock, LOCK_RANK_INODE, "plain dir");

	/* Wires the keeper ops and fills backing storage with hole sentinels. */
	env.content.keeper.ops = &stub_keeper_ops;
	memset(env.backing_data, (int)TEST_HOLE_BYTE, sizeof(env.backing_data));
	memset(env.plain_data, 'P', sizeof(env.plain_data));
}

/* Opens a delegated outer file against env.outer_inode. */
static int
open_delegated(
	int flags,
	struct file **outer_out)
{
	struct path outer_path;
	int error;

	outer_path.p_mount = &env.outer_mount;
	outer_path.p_inode = &env.outer_inode;
	error = file_open_resolved_class(&outer_path, flags, outer_out, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Group 1: reference counts, close ordering (outer close -> inner close ->
 * inner path release -> keeper put), file_content_get/enter/prepare, dup,
 * multiple inner files on one keeper, and open failure paths.
 */
static void
test_group_close_and_refs(
	void)
{
	struct file *outer;
	struct file *outer2;
	struct file *inner;
	struct file *got;
	struct file *cur;
	struct cwdinfo cwdi;
	struct path plain_path;
	int idx_outer_close;
	int idx_inner_close;
	int idx_inner_path;
	int idx_put;
	int idx_outer_path;
	int error;

	env_reset();

	/* Verifies file_alloc zeroes f_inner and f_keeper on a plain open. */
	plain_path.p_mount = &env.plain_mount;
	plain_path.p_inode = &env.plain_inode;
	error = file_open_resolved_class(&plain_path, O_RDONLY, &cur, 0);
	CHECK(error == 0);
	CHECK(cur != NULL);
	CHECK(cur->f_inner == NULL);
	CHECK(cur->f_keeper == NULL);
	CHECK(refcount_load(&cur->f_refs) == 1U);
	CHECK(file_close(cur) == 0);
	CHECK(file_count() == 0U);

	/* Opens a delegated file and verifies initial references and pointers. */
	error = open_delegated(O_RDWR, &outer);
	CHECK(error == 0);
	CHECK(outer != NULL);
	CHECK(outer->f_inner != NULL);
	CHECK(outer->f_keeper == NULL);
	inner = outer->f_inner;
	CHECK(inner->f_inner == NULL);
	CHECK(inner->f_keeper == &env.content.keeper);
	CHECK(refcount_load(&outer->f_refs) == 1U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(refcount_load(&env.outer_inode.i_refs) == 2U);
	CHECK(refcount_load(&env.backing_inode.i_refs) == 2U);
	CHECK(env.content.refs == 1U);

	/* Closes outer and verifies exact ordering: outer close -> inner close -> path release -> put -> outer path. */
	error = file_close(outer);
	CHECK(error == 0);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(env.content.put_mutexes_held == 0U);
	CHECK(env.content.put_spinlocks_held == 0U);
	CHECK(env.content.put_backing_refs_at_call == 1U);
	CHECK(env.content.refs == 0U);
	CHECK(refcount_load(&env.outer_inode.i_refs) == 1U);
	CHECK(refcount_load(&env.backing_inode.i_refs) == 1U);
	CHECK(file_count() == 0U);

	idx_outer_close = trace_find_first(EVENT_OUTER_CLOSE);
	idx_inner_close = trace_find_first(EVENT_INNER_CLOSE);
	idx_inner_path = trace_find_first(EVENT_INNER_PATH_RELEASE);
	idx_put = trace_find_first(EVENT_KEEPER_PUT);
	idx_outer_path = trace_find_first(EVENT_OUTER_PATH_RELEASE);
	CHECK(idx_outer_close >= 0);
	CHECK(idx_inner_close > idx_outer_close);
	CHECK(idx_inner_path > idx_inner_close);
	CHECK(idx_put > idx_inner_path);
	CHECK(idx_outer_path > idx_put);

	/* Verifies close error propagation when inner close fails or both fail. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	env.inner_close_error = EIO;
	CHECK(file_close(outer) == EIO);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	env.outer_close_error = ENOSPC;
	env.inner_close_error = EIO;
	CHECK(file_close(outer) == ENOSPC);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	/* Verifies dup (file_ref on outer): first close drops only one ref, second tears down once. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;
	file_ref(outer);
	CHECK(refcount_load(&outer->f_refs) == 2U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(file_close(outer) == 0);
	CHECK(refcount_load(&outer->f_refs) == 1U);
	CHECK(env.outer_close_calls == 0U);
	CHECK(env.inner_close_calls == 0U);
	CHECK(env.content.put_calls == 0U);
	CHECK(file_close(outer) == 0);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	/* Verifies file_prepare(), file_content_get(), and file_content_enter(). */
	env_reset();
	CHECK(file_prepare(NULL, FILE_PREPARE_READ, 0, 10) == EINVAL);
	CHECK(file_content_get(NULL, FILE_PREPARE_READ, 0, 10, &got) == EINVAL);
	CHECK(file_content_enter(NULL, FILE_PREPARE_READ, 0, 10) == EINVAL);
	cur = NULL;
	CHECK(file_content_enter(&cur, FILE_PREPARE_READ, 0, 10) == EINVAL);

	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;
	CHECK(file_content_get(outer, FILE_PREPARE_READ, 0, 10, NULL) == EINVAL);

	/* FILE_PREPARE_NONE skips prepare hook in both file_prepare and file_content_get. */
	CHECK(file_prepare(outer, FILE_PREPARE_NONE, 0, 100) == 0);
	CHECK(env.outer_prepare_calls == 0U);
	got = NULL;
	CHECK(file_content_get(outer, FILE_PREPARE_NONE, 0, 0, &got) == 0);
	CHECK(env.outer_prepare_calls == 0U);
	CHECK(got == inner);
	CHECK(refcount_load(&inner->f_refs) == 2U);
	CHECK(file_close(got) == 0);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(env.content.put_calls == 0U);

	/* Non-NONE prepare passes exact arguments with no locks held. */
	CHECK(file_prepare(outer, FILE_PREPARE_READ, 64, 512) == 0);
	CHECK(env.outer_prepare_calls == 1U);
	CHECK(env.last_prepare_how == FILE_PREPARE_READ);
	CHECK(env.last_prepare_offset == 64);
	CHECK(env.last_prepare_length == 512U);
	CHECK(env.prepare_mutexes_held == 0U);
	CHECK(env.prepare_spinlocks_held == 0U);

	/* Prepare failure leaves *result and refcounts untouched. */
	env.outer_prepare_error = ETIMEDOUT;
	got = (struct file *)(uintptr_t)0x1234U;
	CHECK(file_content_get(outer, FILE_PREPARE_WRITE, -1, 1024, &got) == ETIMEDOUT);
	CHECK(got == (struct file *)(uintptr_t)0x1234U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	cur = outer;
	CHECK(file_content_enter(&cur, FILE_PREPARE_MAP, 0, 4096) == ETIMEDOUT);
	CHECK(cur == outer);
	CHECK(refcount_load(&outer->f_refs) == 1U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	env.outer_prepare_error = 0;

	/* file_content_get keeps inner alive after outer closes until got is closed. */
	got = NULL;
	CHECK(file_content_get(outer, FILE_PREPARE_MAP_WRITE, 0, SIZE_MAX, &got) == 0);
	CHECK(got == inner);
	CHECK(env.last_prepare_how == FILE_PREPARE_MAP_WRITE);
	CHECK(env.last_prepare_length == SIZE_MAX);
	CHECK(refcount_load(&inner->f_refs) == 2U);
	CHECK(file_close(outer) == 0);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 0U);
	CHECK(env.content.put_calls == 0U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(file_close(got) == 0);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	/* file_content_enter on the sole ref to outer closes outer and transfers inner cleanly. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;
	cur = outer;
	CHECK(file_content_enter(&cur, FILE_PREPARE_READ, -1, 256) == 0);
	CHECK(cur == inner);
	CHECK(env.outer_close_calls == 1U);
	CHECK(env.inner_close_calls == 0U);
	CHECK(env.content.put_calls == 0U);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(file_close(cur) == 0);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	/* file_content_enter with two outer refs decrements outer by one without closing it. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;
	file_ref(outer);
	cur = outer;
	CHECK(file_content_enter(&cur, FILE_PREPARE_WRITE, 0, 128) == 0);
	CHECK(cur == inner);
	CHECK(refcount_load(&outer->f_refs) == 1U);
	CHECK(refcount_load(&inner->f_refs) == 2U);
	CHECK(env.outer_close_calls == 0U);
	CHECK(file_close(cur) == 0);
	CHECK(refcount_load(&inner->f_refs) == 1U);
	CHECK(env.content.put_calls == 0U);
	CHECK(file_close(outer) == 0);
	CHECK(env.content.put_calls == 1U);
	CHECK(file_count() == 0U);

	/* Two independent delegated opens share one keeper and have separate inner offsets. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	CHECK(open_delegated(O_RDONLY, &outer2) == 0);
	CHECK(outer->f_inner != outer2->f_inner);
	CHECK(outer->f_inner->f_keeper == &env.content.keeper);
	CHECK(outer2->f_inner->f_keeper == &env.content.keeper);
	CHECK(env.content.refs == 2U);
	outer->f_inner->f_offset = 100;
	outer2->f_inner->f_offset = 300;
	CHECK(outer->f_inner->f_offset == 100);
	CHECK(outer2->f_inner->f_offset == 300);
	CHECK(file_close(outer) == 0);
	CHECK(env.content.put_calls == 1U);
	CHECK(env.content.refs == 1U);
	CHECK(env.inner_close_calls == 1U);
	CHECK(file_close(outer2) == 0);
	CHECK(env.content.put_calls == 2U);
	CHECK(env.content.refs == 0U);
	CHECK(env.inner_close_calls == 2U);
	CHECK(file_count() == 0U);

	/* Open failure partway: f_ops->open attaches f_inner and then fails in file_open_resolved_class. */
	env_reset();
	env.outer_open_fail_after_inner = 1;
	env.outer_open_fail_error = EIO;
	outer = NULL;
	CHECK(open_delegated(O_RDWR, &outer) == EIO);
	CHECK(outer == NULL);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(env.content.refs == 0U);
	CHECK(refcount_load(&env.outer_inode.i_refs) == 1U);
	CHECK(refcount_load(&env.backing_inode.i_refs) == 1U);
	CHECK(file_count() == 0U);

	/* Open failure before f_inner is created calls put zero times and leaks nothing. */
	env_reset();
	env.outer_open_fail_before_inner = 1;
	env.outer_open_fail_error = EACCES;
	CHECK(open_delegated(O_RDONLY, &outer) == EACCES);
	CHECK(env.inner_close_calls == 0U);
	CHECK(env.content.put_calls == 0U);
	CHECK(file_count() == 0U);

	/* Open failure when inner write-access check fails propagates error cleanly. */
	env_reset();
	stub_write_access_fail_error = ETXTBSY;
	CHECK(open_delegated(O_RDWR, &outer) == ETXTBSY);
	CHECK(env.content.put_calls == 0U);
	CHECK(file_count() == 0U);

	/* Open failure partway during file_openat_cred ESTALE retry cleans up attempt 1's f_inner. */
	env_reset();
	memset(&cwdi, 0, sizeof(cwdi));
	stub_namei_target.p_mount = &env.outer_mount;
	stub_namei_target.p_inode = &env.outer_inode;
	env.outer_open_fail_after_inner = 1;
	env.outer_open_fail_once = 1;
	env.outer_open_fail_error = ESTALE;
	outer = NULL;
	error = file_openat_cred(&cwdi, NULL, "/delegated", O_RDWR, 0, &outer);
	CHECK(error == 0);
	CHECK(outer != NULL);
	CHECK(env.outer_open_calls == 2);
	CHECK(env.inner_close_calls == 1U);
	CHECK(env.content.put_calls == 1U);
	CHECK(env.content.refs == 1U);
	CHECK(outer->f_inner != NULL);
	CHECK(file_close(outer) == 0);
	CHECK(env.inner_close_calls == 2U);
	CHECK(env.content.put_calls == 2U);
	CHECK(env.content.refs == 0U);
	CHECK(refcount_load(&env.outer_inode.i_refs) == 1U);
	CHECK(refcount_load(&env.backing_inode.i_refs) == 1U);
	CHECK(file_count() == 0U);
}

/*
 * Group 2: F_SETFL mirroring to f_inner, FIONREAD and record-lock SEEK_CUR /
 * SEEK_END reading inner position and size while keeping locks on the outer
 * inode, and KERN_FILE_FORMAT_RESERVE refusal.
 */
static void
test_group_flags_fionread_locks(
	void)
{
	struct file *outer;
	struct file *inner;
	struct process proc_a;
	struct process proc_b;
	struct flock_record req;
	struct kern_file_format_reserve fmt_req;
	int nread;
	int outer_flags;
	int inner_flags;
	int error;

	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;

	/* Verifies file_status_flags_update mirrors F_SETFL changes to f_inner. */
	file_status_flags_update(outer, O_APPEND | O_NONBLOCK, O_APPEND | O_NONBLOCK);
	outer_flags = file_status_flags_get(outer);
	inner_flags = file_status_flags_get(inner);
	CHECK((outer_flags & O_APPEND) != 0);
	CHECK((outer_flags & O_NONBLOCK) != 0);
	CHECK((inner_flags & O_APPEND) != 0);
	CHECK((inner_flags & O_NONBLOCK) != 0);
	CHECK((outer_flags & O_ACCMODE) == O_RDWR);
	CHECK((inner_flags & O_ACCMODE) == O_RDWR);

	/* Clearing O_APPEND reaches inner while leaving O_NONBLOCK set. */
	file_status_flags_update(outer, O_APPEND | O_NONBLOCK, O_NONBLOCK);
	outer_flags = file_status_flags_get(outer);
	inner_flags = file_status_flags_get(inner);
	CHECK((outer_flags & O_APPEND) == 0);
	CHECK((outer_flags & O_NONBLOCK) != 0);
	CHECK((inner_flags & O_APPEND) == 0);
	CHECK((inner_flags & O_NONBLOCK) != 0);

	/* Verifies FIONREAD uses inner's offset and size rather than outer's. */
	env.outer_inode.i_size = 9999;
	outer->f_offset = 123;
	env.backing_inode.i_size = 500;
	inner->f_offset = 120;
	nread = -1;
	error = file_ioctl(outer, FIONREAD, (uintptr_t)&nread);
	CHECK(error == 0);
	CHECK(nread == 380);

	/* FIONREAD reports 0 when inner offset is at or past inner EOF. */
	inner->f_offset = 500;
	nread = -1;
	CHECK(file_ioctl(outer, FIONREAD, (uintptr_t)&nread) == 0);
	CHECK(nread == 0);
	inner->f_offset = 750;
	nread = -1;
	CHECK(file_ioctl(outer, FIONREAD, (uintptr_t)&nread) == 0);
	CHECK(nread == 0);

	/* FIONREAD clamps large remaining sizes to INT32_MAX. */
	if (sizeof(off_t) >= 8U) {
		inner->f_offset = 0;
		env.backing_inode.i_size = (off_t)INT32_MAX + 500;
		nread = 0;
		CHECK(file_ioctl(outer, FIONREAD, (uintptr_t)&nread) == 0);
		CHECK(nread == INT32_MAX);
	}

	/* Sets up two processes to test POSIX and OFD record locks. */
	memset(&proc_a, 0, sizeof(proc_a));
	memset(&proc_b, 0, sizeof(proc_b));
	proc_a.pid = 101;
	proc_b.pid = 202;
	refcount_init(&proc_a.refs, 1);
	refcount_init(&proc_b.refs, 1);

	env.outer_inode.i_size = 9999;
	outer->f_offset = 10;
	env.backing_inode.i_size = 1000;
	inner->f_offset = 250;

	/* SEEK_CUR resolves against inner->f_offset (250 + 50 = 300, length 100). */
	memset(&req, 0, sizeof(req));
	req.type = F_WRLCK;
	req.whence = SEEK_CUR;
	req.start = 50;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_a, outer, F_SETLK, &req) == 0);

	/* Lock state lives on the outer inode, never on the backing inode. */
	CHECK(env.outer_inode.i_record_locks != NULL);
	CHECK(env.backing_inode.i_record_locks == NULL);

	/* Querying outer's bogus offset [60, 160) sees no conflict. */
	memset(&req, 0, sizeof(req));
	req.type = F_WRLCK;
	req.whence = SEEK_SET;
	req.start = 60;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_b, outer, F_GETLK, &req) == 0);
	CHECK(req.type == F_UNLCK);

	/* Querying inner's normalized range [300, 400) reports proc_a's write lock. */
	memset(&req, 0, sizeof(req));
	req.type = F_RDLCK;
	req.whence = SEEK_SET;
	req.start = 300;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_b, outer, F_GETLK, &req) == 0);
	CHECK(req.type == F_WRLCK);
	CHECK(req.start == 300);
	CHECK(req.length == 100);
	CHECK(req.pid == 101);

	/* SEEK_END resolves against backing_inode.i_size (1000 - 200 = 800, length 100). */
	memset(&req, 0, sizeof(req));
	req.type = F_WRLCK;
	req.whence = SEEK_END;
	req.start = -200;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_a, outer, F_SETLK, &req) == 0);

	/* Querying [800, 900) reports conflict; outer's [9799, 9899) does not. */
	memset(&req, 0, sizeof(req));
	req.type = F_RDLCK;
	req.whence = SEEK_SET;
	req.start = 800;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_b, outer, F_GETLK, &req) == 0);
	CHECK(req.type == F_WRLCK);
	CHECK(req.start == 800);
	CHECK(req.length == 100);
	CHECK(req.pid == 101);

	memset(&req, 0, sizeof(req));
	req.type = F_RDLCK;
	req.whence = SEEK_SET;
	req.start = 9799;
	req.length = 100;
	CHECK(record_lock_fcntl(&proc_b, outer, F_GETLK, &req) == 0);
	CHECK(req.type == F_UNLCK);

	/* Releases process locks cleanly and verifies OFD lock ownership stays on outer. */
	record_lock_release_process_inode(&proc_a, &env.outer_inode);
	memset(&req, 0, sizeof(req));
	req.type = F_WRLCK;
	req.whence = SEEK_CUR;
	req.start = 0;
	req.length = 50;
	CHECK(record_lock_fcntl(&proc_a, outer, F_OFD_SETLK, &req) == 0);
	memset(&req, 0, sizeof(req));
	req.type = F_RDLCK;
	req.whence = SEEK_SET;
	req.start = 250;
	req.length = 50;
	CHECK(record_lock_fcntl(&proc_b, outer, F_GETLK, &req) == 0);
	CHECK(req.type == F_WRLCK);
	CHECK(req.pid == -1);

	/* KERN_FILE_FORMAT_RESERVE refuses a delegated file with EINVAL without fsyncing. */
	memset(&fmt_req, 0, sizeof(fmt_req));
	fmt_req.version = KERN_FILE_FORMAT_VERSION;
	fmt_req.struct_size = sizeof(fmt_req);
	fmt_req.size_bytes = 4096;
	CHECK(file_format_reserve(outer, 4096) == EINVAL);
	CHECK(file_ioctl(outer, KERN_FILE_FORMAT_RESERVE, (uintptr_t)&fmt_req) == EINVAL);
	CHECK(env.outer_fsync_calls == 0U);
	CHECK(env.inner_fsync_calls == 0U);

	/* Closing outer releases its OFD locks and frees record-lock state cleanly. */
	CHECK(file_close(outer) == 0);
	record_lock_inode_destroy(&env.outer_inode);
	CHECK(refcount_load(&proc_a.refs) == 1U);
	CHECK(refcount_load(&proc_b.refs) == 1U);
	CHECK(file_count() == 0U);
}

/*
 * Group 3: keeper ready() guard in file_io_transfer() and
 * file_io_transfer_pinned(), including transaction_retry: preservation of
 * requested_length, zero-ready -EAGAIN / 0 semantics, VM exemption, and
 * length-zero bypass.
 */
static void
test_group_ready_guard(
	void)
{
	struct file *outer;
	struct file *inner;
	struct file_io io;
	struct uaccess_pin pin;
	uint8_t buf[512];
	uint8_t wbuf[512];
	ssize_t moved;
	size_t idx;
	int hole_seen;

	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	inner = outer->f_inner;

	/* Places valid bytes in [0, 100) and hole sentinels in [100, 1024). */
	memset(env.backing_data, (int)TEST_HOLE_BYTE, 1024);
	memset(env.backing_data, 'D', 100);
	env.backing_inode.i_size = 1024;

	/* Short ready(): returns only 100 bytes; backend_transfer/transaction_retry does not leak holes. */
	env.content.ready_override = 1;
	env.content.ready_limit = 100;
	memset(buf, 'X', sizeof(buf));
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, buf, 512);
	moved = file_io_complete(&io, moved);
	CHECK(moved == 100);
	CHECK(env.content.ready_calls == 1U);
	CHECK(env.content.last_ready_offset == 0);
	CHECK(env.content.last_ready_length == 512U);
	CHECK(env.read_calls == 1U);
	CHECK(env.last_read_length == 100U);
	CHECK(inner->f_offset == 100);

	/* Verifies zero hole bytes appeared in the output buffer. */
	hole_seen = 0;
	for (idx = 0; idx < 100; idx++) {
		if (buf[idx] != 'D')
			hole_seen = 1;
	}
	CHECK(hole_seen == 0);
	CHECK(buf[100] == 'X');

	/* Forces a real EBUSY -> waitq_sleep -> goto transaction_retry: loop on a write. */
	memset(wbuf, 'W', sizeof(wbuf));
	env.content.ready_override = 1;
	env.content.ready_limit = 64;
	env.pwrite_calls = 0;
	env.last_pwrite_length = 0;
	env.backing_inode.i_vm_content_active = 1;
	stub_waitq_target_inode = &env.backing_inode;
	stub_waitq_clear_content_active = 1;
	stub_waitq_sleep_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_PWRITE, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, wbuf, 256);
	moved = file_io_complete(&io, moved);
	CHECK(stub_waitq_sleep_calls == 1U);
	CHECK(moved == 64);
	CHECK(env.pwrite_calls == 1U);
	CHECK(env.last_pwrite_length == 64U);
	CHECK(env.backing_data[0] == 'W');
	CHECK(env.backing_data[63] == 'W');
	CHECK(env.backing_data[64] == 'D');

	/* ready() == 0 with nothing transferred returns -EAGAIN and leaves f_offset unchanged. */
	inner->f_offset = 200;
	env.content.ready_override = 1;
	env.content.ready_limit = 0;
	env.read_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, buf, 128);
	CHECK(moved == -EAGAIN);
	moved = file_io_complete(&io, moved);
	CHECK(moved == -EAGAIN);
	CHECK(inner->f_offset == 200);
	CHECK(env.read_calls == 0U);

	/* ready() == 0 after a previous chunk transferred in the same file_io returns 0. */
	inner->f_offset = 0;
	env.content.ready_override = 1;
	env.content.ready_limit = 40;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, buf, 64);
	CHECK(moved == 40);
	CHECK(io.transferred == 1U);
	CHECK(io.offset == 40);
	env.content.ready_limit = 0;
	moved = file_io_transfer(&io, buf + 40, 64);
	CHECK(moved == 0);
	CHECK(io.offset == 40);
	moved = file_io_complete(&io, 40);
	CHECK(moved == 40);
	CHECK(inner->f_offset == 40);

	/* VM internal read (FILE_IO_VM_OBJECT) bypasses ready() even when ready() is 0. */
	env.content.ready_override = 1;
	env.content.ready_limit = 0;
	env.content.ready_calls = 0;
	env.pread_calls = 0;
	memset(buf, 0, sizeof(buf));
	moved = file_pread_internal(inner, buf, 256, 0, FILE_IO_VM_OBJECT);
	CHECK(moved == 256);
	CHECK(env.content.ready_calls == 0U);
	CHECK(env.pread_calls == 1U);
	CHECK(env.last_pread_length == 256U);
	CHECK(buf[150] == (uint8_t)TEST_HOLE_BYTE);

	/* Zero-length transfer returns 0 without consulting ready(). */
	env.content.ready_override = 1;
	env.content.ready_limit = 0;
	env.content.ready_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, buf, 0);
	moved = file_io_complete(&io, moved);
	CHECK(moved == 0);
	CHECK(env.content.ready_calls == 0U);

	/* Tests file_io_transfer_pinned() under all five guard cases. */
	memset(&pin, 0, sizeof(pin));
	inner->f_offset = 16;
	env.content.ready_override = 1;
	env.content.ready_limit = 128;
	env.pdirect_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer_pinned(&io, &pin, 0, 512);
	CHECK(moved == 128);
	CHECK(env.pdirect_calls == 1U);
	CHECK(env.last_pdirect_length == 128U);
	CHECK(env.last_pdirect_offset == 16);
	CHECK(io.transferred == 1U);

	/* Second pinned chunk with ready == 0 returns 0 because io.transferred != 0. */
	env.content.ready_limit = 0;
	moved = file_io_transfer_pinned(&io, &pin, 128, 256);
	CHECK(moved == 0);
	CHECK(env.pdirect_calls == 1U);
	CHECK(file_io_complete(&io, 128) == 128);
	CHECK(inner->f_offset == 144);

	/* Fresh pinned transfer with ready == 0 returns -EAGAIN and leaves offset unchanged. */
	env.pdirect_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer_pinned(&io, &pin, 0, 256);
	CHECK(moved == -EAGAIN);
	CHECK(file_io_complete(&io, moved) == -EAGAIN);
	CHECK(inner->f_offset == 144);
	CHECK(env.pdirect_calls == 0U);

	/* Pinned VM internal read bypasses ready(). */
	env.content.ready_calls = 0;
	env.pdirect_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_PREAD, 0, FILE_IO_VM_OBJECT, &io) == 0);
	moved = file_io_transfer_pinned(&io, &pin, 0, 256);
	CHECK(moved == 256);
	CHECK(env.content.ready_calls == 0U);
	CHECK(env.pdirect_calls == 1U);
	CHECK(env.last_pdirect_length == 256U);
	CHECK(file_io_complete(&io, moved) == 256);

	/* Zero-length pinned transfer returns 0 without consulting ready(). */
	env.content.ready_calls = 0;
	CHECK(file_io_begin(inner, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer_pinned(&io, &pin, 0, 0);
	CHECK(moved == 0);
	CHECK(env.content.ready_calls == 0U);
	CHECK(file_io_complete(&io, moved) == 0);

	CHECK(file_close(outer) == 0);
	CHECK(file_count() == 0U);
}

/*
 * Group 4: VM object retains plain (never inner), object survives closing all
 * inner files, plain loses its references when the object is destroyed, RO
 * inner with RW plain leaves object->write_file NULL, and RW inner sets
 * object->write_file == plain (both on create, join, and content begin).
 */
static void
test_group_vm_object(
	void)
{
	struct path backing_path;
	struct file *plain_handle;
	struct file *outer_ro;
	struct file *outer_ro2;
	struct file *outer_rw;
	struct file *inner_ro;
	struct file *inner_ro2;
	struct file *inner_rw;
	struct vm_object *obj;
	struct vm_object *obj2;
	struct vm_object *obj3;
	struct vm_object_content content_tx;
	int error;

	/* Scenario A: RO inner file with O_RDWR plain -> object->file == plain, write_file == NULL. */
	env_reset();
	backing_path.p_mount = &env.backing_mount;
	backing_path.p_inode = &env.backing_inode;
	CHECK(file_open_resolved_class(&backing_path, O_RDWR, &plain_handle, 0) == 0);
	CHECK(plain_handle->f_keeper == NULL);
	env.content.plain = plain_handle;
	env.content.close_plain_on_put = 1;

	CHECK(open_delegated(O_RDONLY, &outer_ro) == 0);
	inner_ro = outer_ro->f_inner;
	CHECK(file_object_file(inner_ro) == plain_handle);
	CHECK(file_object_file(plain_handle) == plain_handle);
	CHECK(file_object_file(NULL) == NULL);

	obj = NULL;
	error = vm_object_get_shared(inner_ro, &obj);
	CHECK(error == 0);
	CHECK(obj != NULL);
	CHECK(obj->file == plain_handle);
	CHECK(obj->write_file == NULL);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	CHECK(refcount_load(&inner_ro->f_refs) == 1U);

	/* Second RO inner file joining the existing object keeps write_file == NULL. */
	CHECK(open_delegated(O_RDONLY, &outer_ro2) == 0);
	inner_ro2 = outer_ro2->f_inner;
	obj2 = NULL;
	CHECK(vm_object_get_shared(inner_ro2, &obj2) == 0);
	CHECK(obj2 == obj);
	CHECK(obj->file == plain_handle);
	CHECK(obj->write_file == NULL);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	CHECK(refcount_load(&inner_ro2->f_refs) == 1U);

	/* Closing both inner files ends the keeper (dropping keeper's plain ref) while object persists. */
	CHECK(file_close(outer_ro) == 0);
	CHECK(file_close(outer_ro2) == 0);
	CHECK(env.content.put_calls == 2U);
	CHECK(env.content.refs == 0U);
	CHECK(env.content.plain == NULL);
	CHECK(refcount_load(&plain_handle->f_refs) == 1U);
	CHECK(obj->file == plain_handle);

	/* Putting both mappings leaves the clean object in cache, still holding plain. */
	vm_object_put(obj2);
	vm_object_put(obj);
	CHECK(refcount_load(&plain_handle->f_refs) == 1U);

	/* Evicting the cached object destroys it and closes the last ref on plain. */
	CHECK(vm_object_cache_evict_one(NULL) == 1);
	CHECK(file_count() == 0U);

	/* Scenario B: RW inner file on fresh create sets both object->file and write_file to plain. */
	env_reset();
	env.backing_fs.fs_flags = FILESYSTEM_MEMORY_DATA;
	backing_path.p_mount = &env.backing_mount;
	backing_path.p_inode = &env.backing_inode;
	CHECK(file_open_resolved_class(&backing_path, O_RDWR, &plain_handle, 0) == 0);
	env.content.plain = plain_handle;
	env.content.close_plain_on_put = 1;

	CHECK(open_delegated(O_RDWR, &outer_rw) == 0);
	inner_rw = outer_rw->f_inner;
	obj = NULL;
	CHECK(vm_object_get_shared(inner_rw, &obj) == 0);
	CHECK(obj != NULL);
	CHECK(obj->file == plain_handle);
	CHECK(obj->write_file == plain_handle);
	CHECK(refcount_load(&plain_handle->f_refs) == 3U);
	CHECK(refcount_load(&inner_rw->f_refs) == 1U);

	/* Closing inner_rw drops keeper's ref to plain; object keeps its two refs until vm_object_put. */
	CHECK(file_close(outer_rw) == 0);
	CHECK(env.content.put_calls == 1U);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	vm_object_put(obj);
	CHECK(file_count() == 0U);

	/* Scenario C: RO create followed by RW join upgrades write_file to plain (not inner_rw). */
	env_reset();
	env.backing_fs.fs_flags = FILESYSTEM_MEMORY_DATA;
	backing_path.p_mount = &env.backing_mount;
	backing_path.p_inode = &env.backing_inode;
	CHECK(file_open_resolved_class(&backing_path, O_RDWR, &plain_handle, 0) == 0);
	env.content.plain = plain_handle;
	env.content.close_plain_on_put = 1;

	CHECK(open_delegated(O_RDONLY, &outer_ro) == 0);
	inner_ro = outer_ro->f_inner;
	obj = NULL;
	CHECK(vm_object_get_shared(inner_ro, &obj) == 0);
	CHECK(obj->file == plain_handle);
	CHECK(obj->write_file == NULL);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);

	CHECK(open_delegated(O_RDWR, &outer_rw) == 0);
	inner_rw = outer_rw->f_inner;
	obj3 = NULL;
	CHECK(vm_object_get_shared(inner_rw, &obj3) == 0);
	CHECK(obj3 == obj);
	CHECK(obj->write_file == plain_handle);
	CHECK(refcount_load(&plain_handle->f_refs) == 3U);
	CHECK(refcount_load(&inner_rw->f_refs) == 1U);

	CHECK(file_close(outer_ro) == 0);
	CHECK(file_close(outer_rw) == 0);
	CHECK(env.content.put_calls == 2U);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	vm_object_put(obj3);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	vm_object_put(obj);
	CHECK(file_count() == 0U);

	/* Scenario D: vm_object_content_begin on mapped RO object adopts plain (never inner_rw). */
	env_reset();
	env.backing_fs.fs_flags = FILESYSTEM_MEMORY_DATA;
	backing_path.p_mount = &env.backing_mount;
	backing_path.p_inode = &env.backing_inode;
	CHECK(file_open_resolved_class(&backing_path, O_RDWR, &plain_handle, 0) == 0);
	env.content.plain = plain_handle;
	env.content.close_plain_on_put = 1;

	CHECK(open_delegated(O_RDONLY, &outer_ro) == 0);
	inner_ro = outer_ro->f_inner;
	obj = NULL;
	CHECK(vm_object_get_shared(inner_ro, &obj) == 0);
	CHECK(obj->file == plain_handle);
	CHECK(obj->write_file == NULL);

	CHECK(open_delegated(O_RDWR, &outer_rw) == 0);
	inner_rw = outer_rw->f_inner;
	memset(&content_tx, 0, sizeof(content_tx));
	CHECK(vm_object_content_begin(inner_rw, 0, 64, NULL, &content_tx) == 0);
	CHECK(obj->write_file == plain_handle);
	CHECK(refcount_load(&plain_handle->f_refs) == 3U);
	CHECK(refcount_load(&inner_rw->f_refs) == 1U);
	vm_object_content_abort(&content_tx);

	CHECK(file_close(outer_ro) == 0);
	CHECK(file_close(outer_rw) == 0);
	CHECK(env.content.put_calls == 2U);
	CHECK(refcount_load(&plain_handle->f_refs) == 2U);
	vm_object_put(obj);
	CHECK(file_count() == 0U);
}

/*
 * Group 5: fsync ordering and lock absence on delegated files and prepared
 * directories, file_readdir EAGAIN retries (7 succeed, 8 -> EIO), and
 * file_truncate_limited_cred pre-checks and limit_exceeded propagation.
 */
static void
test_group_fsync_readdir_truncate(
	void)
{
	struct file *outer;
	struct file *dir;
	struct file *plain_dir;
	struct file *plain;
	struct path dir_path;
	struct path plain_dir_path;
	struct path plain_path;
	struct dirent entry;
	struct ucred cred;
	int eof;
	int limit_exceeded;
	int idx_inner;
	int idx_outer;

	/* Delegated fsync: inner first under inner f_lock, then outer without f_lock. */
	env_reset();
	CHECK(open_delegated(O_RDWR, &outer) == 0);
	env.active_outer_for_fsync = outer;
	CHECK(file_fsync(outer) == 0);
	CHECK(env.inner_fsync_calls == 1U);
	CHECK(env.outer_fsync_calls == 1U);
	CHECK(env.inner_fsync_flock_held == 1);
	CHECK(env.inner_fsync_outer_flock_held == 0);
	CHECK(env.outer_fsync_flock_held == 0);
	CHECK(env.outer_fsync_trylock_ok == 1);
	idx_inner = trace_find_first(EVENT_INNER_FSYNC);
	idx_outer = trace_find_first(EVENT_OUTER_FSYNC);
	CHECK(idx_inner >= 0);
	CHECK(idx_outer > idx_inner);
	CHECK(env.trace[idx_outer].mutexes_held == 0U);
	CHECK(env.trace[idx_outer].spinlocks_held == 0U);

	/* Inner fsync failure prevents calling outer fsync. */
	env.inner_fsync_calls = 0;
	env.outer_fsync_calls = 0;
	env.inner_fsync_error = EIO;
	CHECK(file_fsync(outer) == EIO);
	CHECK(env.inner_fsync_calls == 1U);
	CHECK(env.outer_fsync_calls == 0U);

	/* Inner observed write-error cursor failure also prevents calling outer fsync. */
	env.inner_fsync_calls = 0;
	env.outer_fsync_calls = 0;
	env.inner_fsync_error = 0;
	stub_io_error_observe_err = EIO;
	CHECK(file_fsync(outer) == EIO);
	CHECK(env.inner_fsync_calls == 1U);
	CHECK(env.outer_fsync_calls == 0U);
	stub_io_error_observe_err = 0;

	/* Outer fsync failure is propagated after inner fsync succeeded. */
	env.inner_fsync_calls = 0;
	env.outer_fsync_calls = 0;
	env.outer_fsync_error = ETIMEDOUT;
	CHECK(file_fsync(outer) == ETIMEDOUT);
	CHECK(env.inner_fsync_calls == 1U);
	CHECK(env.outer_fsync_calls == 1U);
	CHECK(env.outer_fsync_flock_held == 0);
	CHECK(file_close(outer) == 0);
	CHECK(file_count() == 0U);

	/* Prepared directory fsync runs without f_lock and handles NULL fsync as EOPNOTSUPP. */
	env_reset();
	dir_path.p_mount = &env.outer_mount;
	dir_path.p_inode = &env.dir_inode;
	CHECK(file_open_resolved_class(&dir_path, O_RDONLY | O_DIRECTORY, &dir, 0) == 0);
	CHECK(dir->f_inner == NULL);
	CHECK(file_fsync(dir) == 0);
	CHECK(env.dir_fsync_calls == 1U);
	CHECK(env.dir_fsync_flock_held == 0);
	CHECK(env.dir_fsync_trylock_ok == 1);

	env.dir_fsync_error = EIO;
	CHECK(file_fsync(dir) == EIO);
	env.dir_fsync_error = 0;

	env.dir_ops.fsync = NULL;
	CHECK(file_fsync(dir) == EOPNOTSUPP);
	env.dir_ops.fsync = dir_fsync;

	/* file_readdir with prepare != NULL: 0 EAGAINs succeeds on attempt 1. */
	env.readdir_prepare_calls = 0;
	env.readdir_calls = 0;
	env.readdir_eagain_remaining = 0;
	eof = -1;
	memset(&entry, 0, sizeof(entry));
	CHECK(file_readdir(dir, &entry, &eof) == 0);
	CHECK(eof == 0);
	CHECK(entry.d_ino == 42);
	CHECK(env.readdir_prepare_calls == 1U);
	CHECK(env.last_prepare_how == FILE_PREPARE_READDIR);
	CHECK(env.last_prepare_offset == 0);
	CHECK(env.last_prepare_length == 0U);
	CHECK(env.readdir_prepare_mutexes_held == 0U);
	CHECK(env.readdir_calls == 1U);
	CHECK(env.readdir_flock_held == 1);

	/* 7 EAGAINs succeed on the 8th try. */
	env.readdir_prepare_calls = 0;
	env.readdir_calls = 0;
	env.readdir_eagain_remaining = 7;
	eof = -1;
	memset(&entry, 0, sizeof(entry));
	CHECK(file_readdir(dir, &entry, &eof) == 0);
	CHECK(eof == 0);
	CHECK(entry.d_ino == 42);
	CHECK(env.readdir_prepare_calls == 8U);
	CHECK(env.readdir_calls == 8U);

	/* 8 EAGAINs exhaust the retry budget and return EIO. */
	env.readdir_prepare_calls = 0;
	env.readdir_calls = 0;
	env.readdir_eagain_remaining = 8;
	CHECK(file_readdir(dir, &entry, &eof) == EIO);
	CHECK(env.readdir_prepare_calls == 8U);
	CHECK(env.readdir_calls == 8U);

	/* Prepare error stops retries immediately without taking f_lock. */
	env.readdir_prepare_calls = 0;
	env.readdir_calls = 0;
	env.readdir_eagain_remaining = 8;
	env.readdir_prepare_fail_at = 3;
	env.readdir_prepare_error = ETIMEDOUT;
	CHECK(file_readdir(dir, &entry, &eof) == ETIMEDOUT);
	CHECK(env.readdir_prepare_calls == 3U);
	CHECK(env.readdir_calls == 2U);
	env.readdir_prepare_fail_at = 0;

	/* Hard readdir error stops retries immediately and propagates that error. */
	env.readdir_prepare_calls = 0;
	env.readdir_calls = 0;
	env.readdir_eagain_remaining = 8;
	env.readdir_hard_error_at = 2;
	env.readdir_hard_error = ESTALE;
	CHECK(file_readdir(dir, &entry, &eof) == ESTALE);
	CHECK(env.readdir_prepare_calls == 2U);
	CHECK(env.readdir_calls == 2U);
	env.readdir_hard_error_at = 0;

	/* Ordinary directory without prepare does not retry EAGAIN or turn it into EIO. */
	plain_dir_path.p_mount = &env.plain_mount;
	plain_dir_path.p_inode = &env.plain_dir_inode;
	CHECK(file_open_resolved_class(&plain_dir_path, O_RDONLY | O_DIRECTORY,
	    &plain_dir, 0) == 0);
	env.plain_readdir_error = EAGAIN;
	CHECK(file_readdir(plain_dir, &entry, &eof) == EAGAIN);
	CHECK(env.plain_readdir_calls == 1U);
	CHECK(file_close(plain_dir) == 0);

	/* file_truncate_limited_cred pre-checks: NULL, negative length, EISDIR, non-REG, EBUSY, EROFS. */
	memset(&cred, 0, sizeof(cred));
	limit_exceeded = 1;
	CHECK(file_truncate_limited_cred(NULL, 0, 1024, &cred, &limit_exceeded) == EINVAL);
	CHECK(limit_exceeded == 0);

	CHECK(open_delegated(O_RDWR, &outer) == 0);
	limit_exceeded = 1;
	CHECK(file_truncate_limited_cred(outer, -1, 1024, &cred, &limit_exceeded) == EINVAL);
	CHECK(limit_exceeded == 0);
	CHECK(env.truncate_op_calls == 0U);

	CHECK(file_truncate_limited_cred(dir, 0, 1024, &cred, &limit_exceeded) == EISDIR);
	CHECK(env.truncate_op_calls == 0U);

	env.outer_inode.i_type = INODE_CHAR;
	CHECK(file_truncate_limited_cred(outer, 0, 1024, &cred, &limit_exceeded) == EINVAL);
	env.outer_inode.i_type = INODE_REG;
	CHECK(env.truncate_op_calls == 0U);

	env.outer_inode.i_flags = INODE_SWAPFILE;
	CHECK(file_truncate_limited_cred(outer, 0, 1024, &cred, &limit_exceeded) == EBUSY);
	env.outer_inode.i_flags = INODE_LOOPFILE;
	CHECK(file_truncate_limited_cred(outer, 0, 1024, &cred, &limit_exceeded) == EBUSY);
	env.outer_inode.i_flags = 0U;
	CHECK(env.truncate_op_calls == 0U);

	env.outer_mount.m_flags = MOUNT_READ_ONLY;
	CHECK(file_truncate_limited_cred(outer, 0, 1024, &cred, &limit_exceeded) == EROFS);
	env.outer_mount.m_flags = 0;
	CHECK(env.truncate_op_calls == 0U);

	/* Delegated f_ops->truncate receives content_change == 1, no locks, and propagates limit_exceeded. */
	env.outer_inode.i_size = 777;
	env.truncate_op_error = 0;
	env.truncate_op_limit_exceeded = 0;
	CHECK(file_truncate_limited_cred(outer, 128, 4096, &cred, &limit_exceeded) == 0);
	CHECK(env.truncate_op_calls == 1U);
	CHECK(env.last_trunc_size == 128);
	CHECK(env.last_trunc_limit == 4096U);
	CHECK(env.last_trunc_cred == &cred);
	CHECK(env.last_trunc_content_change == 1U);
	CHECK(env.last_trunc_actual_size_in == 777);
	CHECK(env.truncate_op_mutexes_held == 0U);
	CHECK(limit_exceeded == 0);

	env.truncate_op_error = EFBIG;
	env.truncate_op_limit_exceeded = 1;
	limit_exceeded = 0;
	CHECK(file_truncate_limited_cred(outer, 8192, 4096, &cred, &limit_exceeded) == EFBIG);
	CHECK(limit_exceeded == 1);
	CHECK(file_truncate_limited_cred(outer, 8192, 4096, &cred, NULL) == EFBIG);

	/* Ordinary file with f_ops->truncate == NULL falls back to inode_truncate_limited_cred. */
	plain_path.p_mount = &env.plain_mount;
	plain_path.p_inode = &env.plain_inode;
	CHECK(file_open_resolved_class(&plain_path, O_RDWR, &plain, 0) == 0);
	env.inode_truncate_error = EFBIG;
	env.inode_truncate_limit_exceeded = 1;
	limit_exceeded = 0;
	CHECK(file_truncate_limited_cred(plain, 2048, 1024, &cred, &limit_exceeded) == EFBIG);
	CHECK(env.inode_truncate_calls == 1U);
	CHECK(env.last_inode_trunc_size == 2048);
	CHECK(env.last_inode_trunc_limit == 1024U);
	CHECK(env.last_inode_trunc_cred == &cred);
	CHECK(limit_exceeded == 1);

	env.inode_truncate_error = 0;
	env.inode_truncate_limit_exceeded = 0;
	CHECK(file_truncate_limited_cred(plain, 256, 1024, &cred, &limit_exceeded) == 0);
	CHECK(env.inode_truncate_calls == 2U);
	CHECK(limit_exceeded == 0);

	CHECK(file_close(plain) == 0);
	CHECK(file_close(outer) == 0);
	CHECK(file_close(dir) == 0);
	CHECK(file_count() == 0U);
}

/*
 * Group 6: ordinary file path incurs zero prepare/ready/plain calls and
 * preserves existing file_fsync, file_close, file_io_transfer, and VM object
 * semantics.
 */
static void
test_group_ordinary_file(
	void)
{
	struct path plain_path;
	struct file *plain;
	struct file *got;
	struct file *cur;
	struct file_io io;
	struct vm_object *obj;
	uint8_t buf[64];
	ssize_t moved;
	int nread;

	env_reset();
	env.plain_fs.fs_flags = FILESYSTEM_MEMORY_DATA;
	plain_path.p_mount = &env.plain_mount;
	plain_path.p_inode = &env.plain_inode;
	CHECK(file_open_resolved_class(&plain_path, O_RDWR, &plain, 0) == 0);
	CHECK(plain->f_inner == NULL);
	CHECK(plain->f_keeper == NULL);

	/* file_prepare, file_content_get, file_content_enter, file_object_file take no locks or hooks. */
	CHECK(file_prepare(plain, FILE_PREPARE_READ, 0, 64) == 0);
	got = NULL;
	CHECK(file_content_get(plain, FILE_PREPARE_READ, 0, 64, &got) == 0);
	CHECK(got == plain);
	CHECK(refcount_load(&plain->f_refs) == 2U);
	CHECK(file_close(got) == 0);
	CHECK(refcount_load(&plain->f_refs) == 1U);

	cur = plain;
	CHECK(file_content_enter(&cur, FILE_PREPARE_WRITE, 0, 64) == 0);
	CHECK(cur == plain);
	CHECK(refcount_load(&plain->f_refs) == 1U);
	CHECK(file_object_file(plain) == plain);

	/* Ordinary transfer reads full range without touching any keeper hook. */
	memset(buf, 0, sizeof(buf));
	CHECK(file_io_begin(plain, FILE_IO_READ, 0, 0, &io) == 0);
	moved = file_io_transfer(&io, buf, 64);
	moved = file_io_complete(&io, moved);
	CHECK(moved == 64);
	CHECK(buf[0] == 'P');
	CHECK(buf[63] == 'P');
	CHECK(plain->f_offset == 64);

	/* FIONREAD reads ordinary file's offset and size directly. */
	nread = -1;
	CHECK(file_ioctl(plain, FIONREAD, (uintptr_t)&nread) == 0);
	CHECK(nread == 512 - 64);

	/* Ordinary fsync holds f_lock across f_ops->fsync and calls vm_object_sync_inode. */
	CHECK(file_fsync(plain) == 0);
	CHECK(env.plain_fsync_calls == 1U);
	CHECK(env.plain_fsync_flock_held == 1);
	CHECK(stub_vm_sync_inode_calls == 1U);

	/* Ordinary VM object keeps plain directly on both file and write_file. */
	obj = NULL;
	CHECK(vm_object_get_shared(plain, &obj) == 0);
	CHECK(obj->file == plain);
	CHECK(obj->write_file == plain);
	CHECK(refcount_load(&plain->f_refs) == 3U);
	vm_object_put(obj);
	CHECK(refcount_load(&plain->f_refs) == 1U);

	/* Closing ordinary file calls its close hook and never touches keeper hooks. */
	CHECK(file_close(plain) == 0);
	CHECK(env.plain_close_calls == 1U);
	CHECK(env.outer_prepare_calls == 0U);
	CHECK(env.content.ready_calls == 0U);
	CHECK(env.content.plain_calls == 0U);
	CHECK(env.content.put_calls == 0U);
	CHECK(file_count() == 0U);
}

/*
 * Entry point running all six test groups and printing the summary lines.
 */
int
main(
	void)
{
	/* Initializes the real file description pool once for all groups. */
	if (file_pool_init() != 0) {
		printf("FAIL: file_pool_init() failed\n");
		printf("checks: 0\n");
		printf("file-inner-host-test: FAIL\n");
		return 1;
	}

	/* Runs every test group in order. */
	test_group_close_and_refs();
	test_group_flags_fionread_locks();
	test_group_ready_guard();
	test_group_vm_object();
	test_group_fsync_readdir_truncate();
	test_group_ordinary_file();

	/* Verifies no locks or file descriptions leaked across the run. */
	CHECK(active_mutex_count == 0U);
	CHECK(active_spinlock_count == 0U);
	CHECK(file_count() == 0U);

	/* Emits the check count and final PASS/FAIL status lines. */
	printf("checks: %lu\n", checks_run);
	if (checks_failed != 0UL) {
		printf("file-inner-host-test: FAIL\n");
		return 1;
	}

	printf("file-inner-host-test: PASS\n");
	return 0;
}

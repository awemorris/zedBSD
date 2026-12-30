/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host runtime, pthread-backed locks, and kernel stubs for the external
 * filesystem VFS host test.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Capacity of the address-to-mutex table used by host lock stubs. */
#define HOST_LOCK_SLOTS		32768U

/* zedBSD kernel errno values (include/uapi/errno.h), distinct from host errno. */
#define KERN_EINVAL		3
#define KERN_ENOMEM		4
#define KERN_ENODEV		13
#define KERN_EOPNOTSUPP		21
#define KERN_EFAULT		23
#define KERN_ENODATA		62

/* One host pthread mutex backing a kernel mutex or spinlock address. */
struct host_lock_slot {
	void *key;
	pthread_mutex_t mutex;
	_Atomic uint64_t owner_tid;
};

/* Barrier state shared across host test worker threads. */
struct host_barrier {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	unsigned target;
	unsigned arrived;
	unsigned phase;
};

/* Wrapper for launching a host pthread. */
struct host_thread {
	pthread_t thread;
};

/* Wrapper for a raw host mutex used by thread-safe test filesystem stubs. */
struct host_raw_mutex {
	pthread_mutex_t mutex;
};

/* Table mapping kernel lock pointers to host pthread mutexes. */
static struct host_lock_slot host_lock_table[HOST_LOCK_SLOTS];

/* Protects insertions into host_lock_table. */
static pthread_mutex_t host_lock_table_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Monotonic thread identifier source so each pthread has a nonzero ID. */
static _Atomic uint64_t host_next_tid = 1U;

/* Address of the VFS namespace transaction mutex recorded at mutex_init(). */
static _Atomic uintptr_t host_gate_mutex_addr = 0U;

/* Number of times the namespace transaction gate mutex was acquired. */
static _Atomic uint64_t host_gate_locks = 0U;

/* Simulated realtime clock values returned by clock_realtime(). */
static _Atomic int64_t host_clock_sec = 1700000000;
static _Atomic long host_clock_nsec = 0;

/* Simulated monotonic tick counter returned by clock_ticks(). */
static _Atomic uint64_t host_ticks = 1U;

/* Per-thread cached nonzero identifier. */
static _Thread_local uint64_t host_cached_tid = 0U;

static uint64_t host_self_tid(void);
static struct host_lock_slot *host_lock_find(void *key, int create);

/* Public host test helpers. */
int host_thread_create(void **handle_out, void *(*fn)(void *), void *arg);
void host_thread_join(void *handle);
void host_barrier_init(void **handle_out, unsigned count);
void host_barrier_wait(void *handle);
void host_barrier_destroy(void *handle);
void host_mutex_create(void **handle_out);
void host_mutex_lock_raw(void *handle);
void host_mutex_unlock_raw(void *handle);
void host_mutex_destroy(void *handle);
uint64_t host_gate_lock_count(void);
void host_gate_lock_count_reset(void);
void host_clock_set(int64_t sec, long nsec);
void host_clock_advance(int64_t sec);
void host_printf(const char *fmt, ...);
void host_abort(void);
void *host_calloc(size_t count, size_t size);
void host_free(void *ptr);

/* Kernel runtime entry points supplied to linked kernel objects. */
void spin_init(void *lock, int rank, const char *name);
void spin_lock(void *lock);
int spin_trylock(void *lock);
void spin_unlock(void *lock);
unsigned long spin_lock_irqsave(void *lock);
void spin_unlock_irqrestore(void *lock, unsigned long enabled);
int mutex_init(void *mutex, int rank, const char *name);
void mutex_lock(void *mutex);
void mutex_unlock(void *mutex);
int mutex_trylock(void *mutex);
int mutex_owned(void *mutex);
int mutex_lock_interruptible(void *mutex);
void waitq_init(void *wq, const char *name);
uint64_t waitq_sequence(void *wq);
int waitq_sleep(void *wq, void *lock, uint64_t seq, uint64_t deadline, unsigned flags);
void waitq_wake_all(void *wq);
void waitq_wake_one(void *wq);
void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *ptr);
void *kern_memset(void *dst, int value, size_t length);
void *kern_memcpy(void *dst, const void *src, size_t length);
void *kern_memmove(void *dst, const void *src, size_t length);
int kern_memcmp(const void *left, const void *right, size_t length);
size_t kern_strlen(const char *text);
size_t kern_strnlen(const char *text, size_t limit);
int kern_strcmp(const char *left, const char *right);
int kern_strncmp(const char *left, const char *right, size_t limit);
char *kern_strcpy(char *dst, const char *src);
char *kern_strncpy(char *dst, const char *src, size_t limit);
char *kern_strcat(char *dst, const char *src);
char *kern_strchr(const char *text, int ch);
char *kern_strrchr(const char *text, int ch);
void kern_logf(const char *fmt, ...);
void hal_fatal(const char *file, int line, const char *message);
int hal_pmem_alloc(size_t size, size_t align, uint64_t *paddr);
int hal_pmem_free(const uint64_t *paddr, size_t size);
void *hal_pmem_phys_to_virt(uint64_t paddr);
void kern_preempt_disable(void);
void kern_preempt_enable(void);
int kern_preempt_active(void);
int vm_phys_kernel_take(size_t pages);
void vm_phys_kernel_cancel(size_t pages);
void vm_phys_kernel_settle(size_t pages);
void vm_phys_kernel_freed(size_t pages);
void clock_realtime(int64_t *sec, long *nsec);
uint64_t clock_ticks(void);
uint64_t kern_ms_to_ticks(uint64_t ms);
uint64_t kern_ticks_to_ms(uint64_t ticks);
void sched_sleep(uint64_t deadline);
int backing_mutation_begin_inode(void *inode, void *guard);
int backing_mutation_begin_inode_claimed(void *inode, void *guard);
int backing_mutation_begin_disk(void *disk, uint64_t start, uint64_t count, void *claim, void *guard);
void backing_mutation_end(void *guard);
int backing_claim_check_mount(void *disk, unsigned flags);
void backing_claim_release(void *claim);
void *hal_pmem_to_kernel(uint64_t paddr);
void record_lock_release_file(void *file);
const void *fifo_file_ops(void);
void *disk_find(const char *name);
void disk_release(void *disk);
int disk_open(void *disk);
void disk_close(void *disk);
int disk_media_status(void *disk);
unsigned disk_flush_lost(void *disk);
int disk_resolve_range(void *disk, uint64_t start, uint64_t count, void **leaf, uint64_t *out_start);
void record_lock_inode_destroy(void *inode);
void file_async_forget(void *file);
int cdev_file_can_seek(void *file);
const void *cdev_file_ops(void);
int cdev_file_read_never_waits(void *file);
int pipe_file_is_pipe(void *file);
void *socket_from_file(void *file);
void socket_ref(void *socket);
void socket_release(void *socket);
int socket_tryref(void *socket);
int socket_file_takes_pinned(void *file);
ssize_t socket_file_write_pinned(void *file, const void *buf, size_t len);
int socket_poll_common(void *file, unsigned events);
void *filedesc_get_file(void *table, int fd);
void *fd_object_get(void *table, int fd);
void fd_object_put(void *obj);
void fd_object_clear(void *table, int fd);
int copyin(void *dst, const void *src, size_t len);
int copyout(const void *src, void *dst, size_t len);
int copyin_pinned(void *dst, const void *src, size_t len);
int copyout_pinned(const void *src, void *dst, size_t len);
int uaccess_pin(uintptr_t addr, size_t len, unsigned flags, void *pin);
void uaccess_unpin(void *pin);
void *io_pool_borrow(size_t size);
void io_pool_release(void *buf);
void io_stats_record(unsigned kind, uint64_t bytes);
const void *kern_boot_parameters_current(void);
const char *kern_boot_parameters_value(const void *params, const char *key);
int posix_acl_check_access(void *inode, const void *cred, int requested);
int posix_acl_chmod(void *inode, unsigned mode);
int posix_acl_load(void *inode, const char *name, void *acl);
int posix_acl_store(void *inode, const char *name, const void *acl);
int fat_file_set_format_claim(void *file, void *claim);
void slow_report_begin(void *report, const char *what);
void slow_report_note(void *report, const char *msg);
void slow_report_end(void *report);
void shutdown_limit_begin(void *limit);
int shutdown_limit_record(void *limit, uint64_t elapsed, int failed);
int shutdown_limit_expired(void *limit);

/*
 * Launches a host worker thread running fn(arg).
 */
int
host_thread_create(
	void **handle_out,
	void *(*fn)(void *),
	void *arg)
{
	struct host_thread *thr;
	int rc;

	/* Allocates the thread wrapper. */
	thr = calloc(1, sizeof(*thr));
	if (thr == NULL)
		return KERN_ENOMEM;

	/* Starts the pthread. */
	rc = pthread_create(&thr->thread, NULL, fn, arg);
	if (rc != 0) {
		free(thr);
		return KERN_ENOMEM;
	}

	*handle_out = thr;

	/* Succeeded. */
	return 0;
}

/*
 * Joins a host worker thread and releases its wrapper.
 */
void
host_thread_join(
	void *handle)
{
	struct host_thread *thr;

	/* Ignores a missing handle. */
	if (handle == NULL)
		return;

	/* Waits for completion and frees the wrapper. */
	thr = handle;
	(void)pthread_join(thr->thread, NULL);
	free(thr);
}

/*
 * Initializes a reusable barrier for count participating threads.
 */
void
host_barrier_init(
	void **handle_out,
	unsigned count)
{
	struct host_barrier *bar;

	/* Allocates and initializes the barrier primitives. */
	bar = calloc(1, sizeof(*bar));
	if (bar == NULL)
		abort();
	if (pthread_mutex_init(&bar->mutex, NULL) != 0)
		abort();
	if (pthread_cond_init(&bar->cond, NULL) != 0)
		abort();
	bar->target = count;
	bar->arrived = 0U;
	bar->phase = 0U;
	*handle_out = bar;
}

/*
 * Blocks until all participating threads reach the barrier.
 */
void
host_barrier_wait(
	void *handle)
{
	struct host_barrier *bar;
	unsigned phase;

	bar = handle;

	/* Counts this thread's arrival and wakes peers on the last arrival. */
	pthread_mutex_lock(&bar->mutex);

	phase = bar->phase;
	bar->arrived++;
	if (bar->arrived == bar->target) {
		bar->arrived = 0U;
		bar->phase++;
		pthread_cond_broadcast(&bar->cond);
	} else {
		/* Waits until the phase advances. */
		while (bar->phase == phase)
			pthread_cond_wait(&bar->cond, &bar->mutex);
	}

	pthread_mutex_unlock(&bar->mutex);
}

/*
 * Destroys a host barrier.
 */
void
host_barrier_destroy(
	void *handle)
{
	struct host_barrier *bar;

	/* Ignores a missing barrier. */
	if (handle == NULL)
		return;

	/* Destroys the synchronization objects and frees the wrapper. */
	bar = handle;
	(void)pthread_cond_destroy(&bar->cond);
	(void)pthread_mutex_destroy(&bar->mutex);
	free(bar);
}

/*
 * Allocates a raw host mutex for test filesystem stubs.
 */
void
host_mutex_create(
	void **handle_out)
{
	struct host_raw_mutex *wrapper;

	/* Allocates and initializes the underlying pthread mutex. */
	wrapper = calloc(1, sizeof(*wrapper));
	if (wrapper == NULL)
		abort();
	if (pthread_mutex_init(&wrapper->mutex, NULL) != 0)
		abort();
	*handle_out = wrapper;
}

/*
 * Locks a raw host mutex.
 */
void
host_mutex_lock_raw(
	void *handle)
{
	struct host_raw_mutex *wrapper;

	wrapper = handle;
	if (pthread_mutex_lock(&wrapper->mutex) != 0)
		abort();
}

/*
 * Unlocks a raw host mutex.
 */
void
host_mutex_unlock_raw(
	void *handle)
{
	struct host_raw_mutex *wrapper;

	wrapper = handle;
	if (pthread_mutex_unlock(&wrapper->mutex) != 0)
		abort();
}

/*
 * Destroys a raw host mutex.
 */
void
host_mutex_destroy(
	void *handle)
{
	struct host_raw_mutex *wrapper;

	/* Ignores a missing mutex wrapper. */
	if (handle == NULL)
		return;

	wrapper = handle;
	(void)pthread_mutex_destroy(&wrapper->mutex);
	free(wrapper);
}

/*
 * Reports how many times the namespace transaction gate mutex was acquired.
 */
uint64_t
host_gate_lock_count(
	void)
{
	uint64_t count;

	/* Reads the gate acquisition counter atomically. */
	count = atomic_load_explicit(&host_gate_locks, memory_order_acquire);

	/* Reports the observed acquisition count. */
	return count;
}

/*
 * Resets the namespace transaction gate acquisition counter to zero.
 */
void
host_gate_lock_count_reset(
	void)
{
	atomic_store_explicit(&host_gate_locks, 0U, memory_order_release);
}

/*
 * Sets the simulated kernel realtime clock.
 */
void
host_clock_set(
	int64_t sec,
	long nsec)
{
	atomic_store_explicit(&host_clock_sec, sec, memory_order_release);
	atomic_store_explicit(&host_clock_nsec, nsec, memory_order_release);
}

/*
 * Advances the simulated kernel realtime clock by sec seconds.
 */
void
host_clock_advance(
	int64_t sec)
{
	atomic_fetch_add_explicit(&host_clock_sec, sec, memory_order_acq_rel);
}

/*
 * Prints formatted output to stdout for the freestanding test translation unit.
 */
void
host_printf(
	const char *fmt,
	...)
{
	va_list args;

	va_start(args, fmt);
	(void)vprintf(fmt, args);
	va_end(args);
	(void)fflush(stdout);
}

/*
 * Aborts the test process immediately on a fatal invariant violation.
 */
void
host_abort(
	void)
{
	abort();
}

/*
 * Allocates zeroed host memory for test fixtures.
 */
void *
host_calloc(
	size_t count,
	size_t size)
{
	void *ptr;

	ptr = calloc(count != 0U ? count : 1U, size != 0U ? size : 1U);

	/* Reports the allocated block. */
	return ptr;
}

/*
 * Releases host memory allocated by host_calloc().
 */
void
host_free(
	void *ptr)
{
	free(ptr);
}

/*
 * Initializes a kernel spinlock stub.
 */
void
spin_init(
	void *lock,
	int rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/*
 * Acquires the host mutex backing a kernel spinlock.
 */
void
spin_lock(
	void *lock)
{
	struct host_lock_slot *slot;

	/* Aborts on a NULL lock pointer. */
	if (lock == NULL)
		abort();

	/* Acquires the backing host mutex. */
	slot = host_lock_find(lock, 1);
	if (pthread_mutex_lock(&slot->mutex) != 0)
		abort();
	atomic_store_explicit(&slot->owner_tid, host_self_tid(),
			      memory_order_release);
}

/*
 * Attempts to acquire a kernel spinlock without blocking.
 */
int
spin_trylock(
	void *lock)
{
	struct host_lock_slot *slot;
	int rc;

	/* Aborts on a NULL lock pointer. */
	if (lock == NULL)
		abort();

	/* Attempts a non-blocking acquire on the backing mutex. */
	slot = host_lock_find(lock, 1);
	rc = pthread_mutex_trylock(&slot->mutex);
	if (rc != 0)
		return 0;
	atomic_store_explicit(&slot->owner_tid, host_self_tid(),
			      memory_order_release);

	/* Succeeded. */
	return 1;
}

/*
 * Releases the host mutex backing a kernel spinlock.
 */
void
spin_unlock(
	void *lock)
{
	struct host_lock_slot *slot;
	uint64_t owner;

	/* Aborts on a NULL lock pointer. */
	if (lock == NULL)
		abort();

	/* Verifies ownership before releasing the backing mutex. */
	slot = host_lock_find(lock, 0);
	if (slot == NULL)
		abort();
	owner = atomic_load_explicit(&slot->owner_tid, memory_order_acquire);
	if (owner != host_self_tid())
		abort();
	atomic_store_explicit(&slot->owner_tid, 0U, memory_order_release);
	if (pthread_mutex_unlock(&slot->mutex) != 0)
		abort();
}

/*
 * Acquires a spinlock with IRQ-save semantics on the host.
 */
unsigned long
spin_lock_irqsave(
	void *lock)
{
	spin_lock(lock);

	/* Reports a dummy saved IRQ state. */
	return 1UL;
}

/*
 * Releases a spinlock acquired with spin_lock_irqsave().
 */
void
spin_unlock_irqrestore(
	void *lock,
	unsigned long enabled)
{
	(void)enabled;
	spin_unlock(lock);
}

/*
 * Accepts the waiter hand-off mark, which these tests do not observe.
 */
void
mutex_set_fair(
	void *mutex)
{
	(void)mutex;
}

/*
 * Initializes a kernel mutex stub and notes the namespace transaction gate.
 */
int
mutex_init(
	void *mutex,
	int rank,
	const char *name)
{
	(void)rank;

	/* Records the namespace transaction gate address so acquisitions are counted. */
	if (mutex != NULL &&
	    name != NULL &&
	    strcmp(name, "VFS namespace transaction") == 0) {
		atomic_store_explicit(&host_gate_mutex_addr,
				      (uintptr_t)mutex,
				      memory_order_release);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Acquires the host mutex backing a kernel mutex.
 */
void
mutex_lock(
	void *mutex)
{
	struct host_lock_slot *slot;
	uintptr_t gate;

	/* Dereferencing a NULL mutex aborts, exposing missing NULL guards. */
	if (mutex == NULL)
		abort();

	/* Acquires the backing mutex and records ownership. */
	slot = host_lock_find(mutex, 1);
	if (pthread_mutex_lock(&slot->mutex) != 0)
		abort();
	atomic_store_explicit(&slot->owner_tid, host_self_tid(),
			      memory_order_release);

	/* Counts acquisitions of the shared VFS namespace transaction gate. */
	gate = atomic_load_explicit(&host_gate_mutex_addr,
				    memory_order_acquire);
	if ((uintptr_t)mutex == gate && gate != 0U)
		atomic_fetch_add_explicit(&host_gate_locks, 1U,
					  memory_order_acq_rel);
}

/*
 * Releases the host mutex backing a kernel mutex.
 */
void
mutex_unlock(
	void *mutex)
{
	struct host_lock_slot *slot;
	uint64_t owner;

	/* Aborts on a NULL mutex pointer. */
	if (mutex == NULL)
		abort();

	/* Verifies ownership and releases the backing mutex. */
	slot = host_lock_find(mutex, 0);
	if (slot == NULL)
		abort();
	owner = atomic_load_explicit(&slot->owner_tid, memory_order_acquire);
	if (owner != host_self_tid())
		abort();
	atomic_store_explicit(&slot->owner_tid, 0U, memory_order_release);
	if (pthread_mutex_unlock(&slot->mutex) != 0)
		abort();
}

/*
 * Attempts to acquire a kernel mutex without blocking.
 */
int
mutex_trylock(
	void *mutex)
{
	struct host_lock_slot *slot;
	uintptr_t gate;
	int rc;

	/* Aborts on a NULL mutex pointer. */
	if (mutex == NULL)
		abort();

	/* Attempts a non-blocking acquire on the backing mutex. */
	slot = host_lock_find(mutex, 1);
	rc = pthread_mutex_trylock(&slot->mutex);
	if (rc != 0)
		return 0;
	atomic_store_explicit(&slot->owner_tid, host_self_tid(),
			      memory_order_release);

	/* Counts gate acquisitions if this mutex is the namespace gate. */
	gate = atomic_load_explicit(&host_gate_mutex_addr,
				    memory_order_acquire);
	if ((uintptr_t)mutex == gate && gate != 0U)
		atomic_fetch_add_explicit(&host_gate_locks, 1U,
					  memory_order_acq_rel);

	/* Succeeded. */
	return 1;
}

/*
 * Reports whether the calling thread currently holds a kernel mutex.
 */
int
mutex_owned(
	void *mutex)
{
	struct host_lock_slot *slot;
	uint64_t owner;

	/* Aborts on a NULL mutex pointer. */
	if (mutex == NULL)
		abort();

	/* Checks the lock table without inserting a fresh entry. */
	slot = host_lock_find(mutex, 0);
	if (slot == NULL)
		return 0;
	owner = atomic_load_explicit(&slot->owner_tid, memory_order_acquire);
	if (owner == host_self_tid())
		return 1;

	/* Not owned by this thread. */
	return 0;
}

/*
 * Acquires a kernel mutex interruptibly on the host.
 */
int
mutex_lock_interruptible(
	void *mutex)
{
	mutex_lock(mutex);

	/* Succeeded. */
	return 0;
}

/*
 * Stub wait queue operations unused by synchronous VFS tests.
 */
void
waitq_init(
	void *wq,
	const char *name)
{
	(void)wq;
	(void)name;
}

uint64_t
waitq_sequence(
	void *wq)
{
	(void)wq;

	return 0U;
}

int
waitq_sleep(
	void *wq,
	void *lock,
	uint64_t seq,
	uint64_t deadline,
	unsigned flags)
{
	(void)wq;
	(void)lock;
	(void)seq;
	(void)deadline;
	(void)flags;

	return 0;
}

void
waitq_wake_all(
	void *wq)
{
	(void)wq;
}

void
waitq_wake_one(
	void *wq)
{
	(void)wq;
}

/*
 * Allocates kernel heap memory from the host heap.
 */
void *
kern_malloc(
	size_t size)
{
	return malloc(size != 0U ? size : 1U);
}

/*
 * Allocates zeroed kernel heap memory from the host heap.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count != 0U ? count : 1U, size != 0U ? size : 1U);
}

/*
 * Releases kernel heap memory to the host heap.
 */
void
kern_free(
	void *ptr)
{
	free(ptr);
}

/*
 * Host implementations of kernel C runtime memory and string helpers.
 */
void *
kern_memset(
	void *dst,
	int value,
	size_t length)
{
	return memset(dst, value, length);
}

void *
kern_memcpy(
	void *dst,
	const void *src,
	size_t length)
{
	return memcpy(dst, src, length);
}

void *
kern_memmove(
	void *dst,
	const void *src,
	size_t length)
{
	return memmove(dst, src, length);
}

int
kern_memcmp(
	const void *left,
	const void *right,
	size_t length)
{
	return memcmp(left, right, length);
}

size_t
kern_strlen(
	const char *text)
{
	return strlen(text);
}

size_t
kern_strnlen(
	const char *text,
	size_t limit)
{
	return strnlen(text, limit);
}

int
kern_strcmp(
	const char *left,
	const char *right)
{
	return strcmp(left, right);
}

int
kern_strncmp(
	const char *left,
	const char *right,
	size_t limit)
{
	return strncmp(left, right, limit);
}

char *
kern_strcpy(
	char *dst,
	const char *src)
{
	return strcpy(dst, src);
}

char *
kern_strncpy(
	char *dst,
	const char *src,
	size_t limit)
{
	return strncpy(dst, src, limit);
}

char *
kern_strcat(
	char *dst,
	const char *src)
{
	return strcat(dst, src);
}

char *
kern_strchr(
	const char *text,
	int ch)
{
	return strchr(text, ch);
}

char *
kern_strrchr(
	const char *text,
	int ch)
{
	return strrchr(text, ch);
}

void
kern_logf(
	const char *fmt,
	...)
{
	(void)fmt;
}

/*
 * Aborts on a kernel fatal error during host testing.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	fprintf(stderr, "HAL_FATAL %s:%d: %s\n",
		file != NULL ? file : "?",
		line,
		message != NULL ? message : "");
	abort();
}

/*
 * Allocates an aligned host page for the file pool chunk allocator.
 */
int
hal_pmem_alloc(
	size_t size,
	size_t align,
	uint64_t *paddr)
{
	void *ptr;
	size_t use_align;
	int rc;

	/* Rejects a missing output address. */
	if (paddr == NULL)
		return -1;

	/* Allocates aligned storage from the host heap. */
	use_align = align < sizeof(void *) ? sizeof(void *) : align;
	ptr = NULL;
	rc = posix_memalign(&ptr, use_align, size != 0U ? size : use_align);
	if (rc != 0 || ptr == NULL)
		return -1;
	*paddr = (uint64_t)(uintptr_t)ptr;

	/* Succeeded. */
	return 0;
}

/*
 * Frees a host page allocated by hal_pmem_alloc().
 */
int
hal_pmem_free(
	const uint64_t *paddr,
	size_t size)
{
	(void)size;
	if (paddr != NULL)
		free((void *)(uintptr_t)*paddr);

	/* Succeeded. */
	return 0;
}

/*
 * Converts a host physical address token back to a pointer.
 */
void *
hal_pmem_phys_to_virt(
	uint64_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

void *
hal_pmem_to_kernel(
	uint64_t paddr)
{
	return (void *)(uintptr_t)paddr;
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
kern_preempt_active(
	void)
{
	return 0;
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

/*
 * Returns the simulated kernel wall-clock time.
 */
void
clock_realtime(
	int64_t *sec,
	long *nsec)
{
	if (sec != NULL)
		*sec = atomic_load_explicit(&host_clock_sec,
					    memory_order_acquire);
	if (nsec != NULL)
		*nsec = atomic_load_explicit(&host_clock_nsec,
					     memory_order_acquire);
}

/*
 * Returns an advancing monotonic tick count.
 */
uint64_t
clock_ticks(
	void)
{
	return atomic_fetch_add_explicit(&host_ticks, 1U,
					 memory_order_relaxed);
}

uint64_t
kern_ms_to_ticks(
	uint64_t ms)
{
	return ms;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

void
sched_sleep(
	uint64_t deadline)
{
	(void)deadline;
}

/*
 * Stubs for backing-claim, disk, and peripheral subsystems not under test.
 */
int
backing_mutation_begin_inode(
	void *inode,
	void *guard)
{
	(void)inode;
	(void)guard;

	return 0;
}

int
backing_mutation_begin_inode_claimed(
	void *inode,
	void *guard)
{
	(void)inode;
	(void)guard;

	return 0;
}

int
backing_mutation_begin_disk(
	void *disk,
	uint64_t start,
	uint64_t count,
	void *claim,
	void *guard)
{
	(void)disk;
	(void)start;
	(void)count;
	(void)claim;
	(void)guard;

	return 0;
}

void
backing_mutation_end(
	void *guard)
{
	(void)guard;
}

int
backing_claim_check_mount(
	void *disk,
	unsigned flags)
{
	(void)disk;
	(void)flags;

	return 0;
}

void
backing_claim_release(
	void *claim)
{
	(void)claim;
}

void
record_lock_release_file(
	void *file)
{
	(void)file;
}

const void *
fifo_file_ops(
	void)
{
	return NULL;
}

void *
disk_find(
	const char *name)
{
	(void)name;

	return NULL;
}

void
disk_release(
	void *disk)
{
	(void)disk;
}

int
disk_open(
	void *disk)
{
	(void)disk;

	return KERN_ENODEV;
}

void
disk_close(
	void *disk)
{
	(void)disk;
}

int
disk_media_status(
	void *disk)
{
	(void)disk;

	return 0;
}

/* No flush of the test's disks ever fails. */
unsigned
disk_flush_lost(
	void *disk)
{
	(void)disk;

	/* Reports no lost flush. */
	return 0U;
}

int
disk_resolve_range(
	void *disk,
	uint64_t start,
	uint64_t count,
	void **leaf,
	uint64_t *out_start)
{
	(void)disk;
	(void)start;
	(void)count;
	(void)leaf;
	(void)out_start;

	return KERN_EINVAL;
}

void
record_lock_inode_destroy(
	void *inode)
{
	(void)inode;
}

void
file_async_forget(
	void *file)
{
	(void)file;
}

int
cdev_file_can_seek(
	void *file)
{
	(void)file;

	return 0;
}

const void *
cdev_file_ops(
	void)
{
	return NULL;
}

int
cdev_file_read_never_waits(
	void *file)
{
	(void)file;

	return 0;
}

int
pipe_file_is_pipe(
	void *file)
{
	(void)file;

	return 0;
}

void *
socket_from_file(
	void *file)
{
	(void)file;

	return NULL;
}

void
socket_ref(
	void *socket)
{
	(void)socket;
}

void
socket_release(
	void *socket)
{
	(void)socket;
}

int
socket_tryref(
	void *socket)
{
	(void)socket;

	return 0;
}

int
socket_file_takes_pinned(
	void *file)
{
	(void)file;

	return 0;
}

ssize_t
socket_file_write_pinned(
	void *file,
	const void *buf,
	size_t len)
{
	(void)file;
	(void)buf;
	(void)len;

	return -KERN_EOPNOTSUPP;
}

int
socket_poll_common(
	void *file,
	unsigned events)
{
	(void)file;
	(void)events;

	return 0;
}

void *
filedesc_get_file(
	void *table,
	int fd)
{
	(void)table;
	(void)fd;

	return NULL;
}

void *
fd_object_get(
	void *table,
	int fd)
{
	(void)table;
	(void)fd;

	return NULL;
}

void
fd_object_put(
	void *obj)
{
	(void)obj;
}

void
fd_object_clear(
	void *table,
	int fd)
{
	(void)table;
	(void)fd;
}

int
copyin(
	void *dst,
	const void *src,
	size_t len)
{
	(void)dst;
	(void)src;
	(void)len;

	return KERN_EFAULT;
}

int
copyout(
	const void *src,
	void *dst,
	size_t len)
{
	(void)src;
	(void)dst;
	(void)len;

	return KERN_EFAULT;
}

int
copyin_pinned(
	void *dst,
	const void *src,
	size_t len)
{
	(void)dst;
	(void)src;
	(void)len;

	return KERN_EFAULT;
}

int
copyout_pinned(
	const void *src,
	void *dst,
	size_t len)
{
	(void)src;
	(void)dst;
	(void)len;

	return KERN_EFAULT;
}

int
uaccess_pin(
	uintptr_t addr,
	size_t len,
	unsigned flags,
	void *pin)
{
	(void)addr;
	(void)len;
	(void)flags;
	(void)pin;

	return KERN_EFAULT;
}

void
uaccess_unpin(
	void *pin)
{
	(void)pin;
}

void *
io_pool_borrow(
	size_t size)
{
	return malloc(size != 0U ? size : 1U);
}

void
io_pool_release(
	void *buf)
{
	free(buf);
}

void
io_stats_record(
	unsigned kind,
	uint64_t bytes)
{
	(void)kind;
	(void)bytes;
}

const void *
kern_boot_parameters_current(
	void)
{
	return NULL;
}

const char *
kern_boot_parameters_value(
	const void *params,
	const char *key)
{
	(void)params;
	(void)key;

	return NULL;
}

int
posix_acl_check_access(
	void *inode,
	const void *cred,
	int requested)
{
	(void)inode;
	(void)cred;
	(void)requested;

	return KERN_ENODATA;
}

int
posix_acl_chmod(
	void *inode,
	unsigned mode)
{
	(void)inode;
	(void)mode;

	return 0;
}

int
posix_acl_load(
	void *inode,
	const char *name,
	void *acl)
{
	(void)inode;
	(void)name;
	(void)acl;

	return KERN_ENODATA;
}

int
posix_acl_store(
	void *inode,
	const char *name,
	const void *acl)
{
	(void)inode;
	(void)name;
	(void)acl;

	return KERN_EOPNOTSUPP;
}

int
fat_file_set_format_claim(
	void *file,
	void *claim)
{
	(void)file;
	(void)claim;

	return KERN_EOPNOTSUPP;
}

void
slow_report_begin(
	void *report,
	const char *what)
{
	(void)report;
	(void)what;
}

void
slow_report_note(
	void *report,
	const char *msg)
{
	(void)report;
	(void)msg;
}

void
slow_report_end(
	void *report)
{
	(void)report;
}

void
shutdown_limit_begin(
	void *limit)
{
	(void)limit;
}

int
shutdown_limit_record(
	void *limit,
	uint64_t elapsed,
	int failed)
{
	(void)limit;
	(void)elapsed;
	(void)failed;

	return 0;
}

int
shutdown_limit_expired(
	void *limit)
{
	(void)limit;

	return 0;
}

/* Returns a stable nonzero identifier for the calling pthread. */
static uint64_t
host_self_tid(
	void)
{
	/* Assigns a fresh nonzero identifier on the thread's first call. */
	if (host_cached_tid == 0U) {
		host_cached_tid = atomic_fetch_add_explicit(&host_next_tid,
							    1U,
							    memory_order_relaxed);
	}

	/* Reports the thread's identifier. */
	return host_cached_tid;
}

/* Looks up or inserts the host mutex slot for a kernel lock address. */
static struct host_lock_slot *
host_lock_find(
	void *key,
	int create)
{
	uintptr_t hash;
	unsigned idx;
	unsigned step;
	unsigned pos;
	struct host_lock_slot *slot;

	/* Computes a starting bucket from the lock pointer. */
	hash = (uintptr_t)key;
	hash ^= hash >> 16;
	hash *= 2654435761U;
	idx = (unsigned)(hash & (HOST_LOCK_SLOTS - 1U));
	slot = NULL;

	/* Searches the open-addressed table under the table mutex. */
	pthread_mutex_lock(&host_lock_table_mutex);

	for (step = 0U; step < HOST_LOCK_SLOTS; step++) {
		pos = (idx + step) & (HOST_LOCK_SLOTS - 1U);
		if (host_lock_table[pos].key == key) {
			slot = &host_lock_table[pos];
			break;
		}
		if (host_lock_table[pos].key == NULL) {
			if (create) {
				if (pthread_mutex_init(
					&host_lock_table[pos].mutex,
					NULL) != 0)
					abort();
				atomic_store_explicit(
					&host_lock_table[pos].owner_tid,
					0U,
					memory_order_relaxed);
				host_lock_table[pos].key = key;
				slot = &host_lock_table[pos];
			}
			break;
		}
	}

	pthread_mutex_unlock(&host_lock_table_mutex);

	/* Aborts if the table filled completely when creation was requested. */
	if (create && slot == NULL)
		abort();

	/* Reports the located or created slot, or NULL when absent. */
	return slot;
}

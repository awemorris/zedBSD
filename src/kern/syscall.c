/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system call layer.
 *
 * kernel_syscall_handler() is the entry the HAL calls for every system call.
 * It copies the arguments, runs one sys_*_call() handler, and applies the
 * restart policy: a handler interrupted by a transparent stop, or by a
 * signal of the process that another thread took, is redispatched with its
 * original arguments, an interruptible handler that returned EINTR is
 * restarted after a handler with SA_RESTART, and a wait deadline survives
 * the redispatch.  sigreturn and close are never run twice.  Handlers reach
 * user memory only through copyin/copyout and pinned uaccess windows.
 */

#include "kern/io-pool.h"
#include "kern/syscall.h"
#include "kern/file.h"
#include "kern/io-stats.h"
#include "kern/filedesc.h"
#include "kern/cred.h"
#include "kern/clock.h"
#include "kern/inode.h"
#include "kern/exec.h"
#include "kern/exec-args.h"
#include "kern/kmem.h"
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include "kern/namecache.h"
#include "kern/net/packet-buf.h"
#include "kern/net/socket.h"
#include "kern/process.h"
#include "kern/process-timer.h"
#include "kern/sandbox.h"
#include "kern/record-lock.h"
#include "kern/resource-limit.h"
#include "kern/pipe.h"
#include "kern/poll.h"
#include "kern/file-async.h"
#include "kern/page.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/cdev.h"
#include "kern/random.h"
#include "kern/sysctl.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/usync.h"
#include "kern/sysv-ipc.h"
#include "kern/posix-mq.h"
#include "kern/vm-object.h"
#include "kern/vmspace.h"
#include "kern/tls-range.h"
#include "kern/vm-device.h"
#include <kern/kcrt.h>

#include <uapi/dirent.h>
#include <uapi/atomic.h>
#include <uapi/cachectl.h>
#include <uapi/fcntl.h>
#include <uapi/rename.h>
#include <uapi/resource.h>
#include <uapi/syscall.h>
#include <uapi/process.h>
#include <uapi/poll.h>
#include <uapi/quota.h>
#include <uapi/snapshot.h>
#include <uapi/sysctl.h>
#include <uapi/select.h>
#include <uapi/usync.h>
#include <uapi/thread.h>
#include <uapi/errno.h>
#include <hal/hal.h>
#include <limits.h>
#include <uapi/limits.h>
#include <stdint.h>
#include <uapi/mman.h>
#include <uapi/time.h>
#include <uapi/mount.h>
#include <uapi/socket.h>
#include <uapi/stat.h>
#include <uapi/statvfs.h>
#include <uapi/wait.h>
#include <uapi/sandbox.h>
#include <uapi/tcp-info.h>
#include <uapi/unistd.h>

#define SYSCALL_IO_CHUNK 512U
/* The largest bounce buffer a pipe, socket or device transfer allocates. */
#define SYSCALL_STREAM_CHUNK (64U * 1024U)
/*
 * The largest bounce buffer a regular file or block device transfer
 * allocates, so a long read or write reaches the disk as one long request
 * instead of 64 KiB ones.
 */
#define SYSCALL_LARGE_CHUNK (1024U * 1024U)
#define SYSCALL_SOCKET_BUFFER_MAX (64U * 1024U)
#define SOCKET_SEND_FLAGS (MSG_DONTWAIT | MSG_NOSIGNAL)
#define SOCKET_RECV_FLAGS (MSG_DONTWAIT | MSG_PEEK | MSG_TRUNC | MSG_WAITALL)
/*
 * The largest socket option value setsockopt and getsockopt carry, on the
 * kernel stack: TCP_INFO's struct tcp_info is the largest.
 */
#define SYSCALL_SOCKET_OPTION_MAX 256U
_Static_assert(sizeof(struct tcp_info) <= SYSCALL_SOCKET_OPTION_MAX,
    "TCP_INFO must fit the socket option buffer");
/*
 * The page mask at the width of a syscall argument: a narrower mask would
 * drop the high half of a 64-bit length when its complement is applied.
 */
#define SYSCALL_PAGE_MASK ((uintptr_t)KERN_PAGE_SIZE - 1U)

/* The elements one readv() or writev() takes. */
#define SYSCALL_VECTORS		16

/*
 * How many elements of a readv(2) or writev(2) have their pins on the kernel
 * stack.  A call with more takes the pins from the heap: a file system over a
 * loop device runs on what the call leaves of the stack.
 */
#define SYSCALL_STACK_PINS	2

/*
 * A write whose pages the heap has no records for is written a piece of
 * SYSCALL_RESERVED_PIECE bytes at a time, whose records fit in the reserved
 * ones at any alignment of each element.
 */
#define SYSCALL_RESERVED_PIECE		(2U * 1024U * 1024U)
#define SYSCALL_RESERVED_RECORDS	(SYSCALL_RESERVED_PIECE / KERN_PAGE_SIZE + 2U * SYSCALL_VECTORS)
#define SYSCALL_ATOMIC_CHUNK 128U
/* A poll or select of this many descriptors keeps its array on the stack. */
#define SYSCALL_POLL_INLINE 32U
/* The most directory records one getdents(2) call fills. */
#define GETDENTS_RECORDS_MAX 64U
/* The largest byte range prepared in one step on a filesystem with prepare. */
#define SYSCALL_PREPARE_CHUNK (8U * 1024U * 1024U)
/* How many prepare-and-transfer attempts run before EAGAIN becomes EIO. */
#define SYSCALL_PREPARE_EAGAIN_ATTEMPTS 8U
/* How many times an external path operation retries ESTALE from lookup. */
#define SYSCALL_EXTERNAL_ESTALE_RETRIES 8U
#ifdef KERN_USER_ABI_LP64
#define SYSCALL_OFF_T_MAX ((off_t)INT64_MAX)
#else
#define SYSCALL_OFF_T_MAX ((off_t)INT32_MAX)
#endif
#define SYSCALL_EXT __attribute__((section(".hightext")))
#define SYSCALL_SYSCTL_VALUE_MAX 512U
#define SYSCALL_SYSCTL_OUTPUT_MAX (1024U * 1024U)

#define SIGNAL_VALID_MASK ((sigset_t)(UINT64_MAX >> 1U))
#define POLL_SIGNAL_BIT(n) \
	((sigset_t)1ULL << ((unsigned)(n) - 1U))

_Static_assert(KERN_PIPE_BUF <= SYSCALL_IO_CHUNK,
    "writev PIPE_BUF coalescing buffer is too small");

struct poll_mask_guard {
	struct thread *thread;
	sigset_t saved;
	unsigned active;
};

struct sockaddr_output_pin {
	struct uaccess_pin address;
	struct uaccess_pin length;
	socklen_t capacity;
};

/* What getdents(2) copies records out through. */
struct getdents_output {
	struct uaccess_pin pin;
	struct dirent_record record;
};

struct syscall_inode_ref {
	struct inode *inode;
	struct file *file;
	struct file *held;
	struct path path;
	int has_path;
};

#ifdef KERN_USER_ABI_LP64
struct syscall_iovec {
	uint64_t base;
	uint64_t length;
};
#else
struct syscall_iovec {
	uint32_t base;
	uint32_t length;
};
#endif

/*
 * The records a write pins its pages in when the heap refuses them.  One
 * write at a time holds them, from the pin to the unpin of one piece.
 */
static struct vmspace_pinned_page syscall_reserved_records[SYSCALL_RESERVED_RECORDS];

/* The pins that go with those records, one for each element of a piece, under the same lock. */
static struct uaccess_pin syscall_reserved_pins[SYSCALL_VECTORS];

/* Held by the write that uses the reserved records and pins. */
static struct mutex syscall_reserved_lock;

static struct mutex user_atomic_lock;

#ifdef KERN_SYSCALL_STOP_TEST
#endif

static int poll_mask_enter(uintptr_t address, struct poll_mask_guard *guard);
static void poll_mask_leave(struct poll_mask_guard *guard, int defer_restore);
static int poll_mask_defer_restore(const struct poll_mask_guard *guard, int error);
#ifdef KERN_SYSCALL_STOP_TEST
static int syscall_stop_should_redispatch(enum signal_stop_return_result result);
#endif
static int poll_timeout(uintptr_t address, uint64_t *deadline, int *immediate);
static intptr_t sys_ppoll_call(const uintptr_t args[6]);
static int pselect_pin(uintptr_t address, size_t bytes, struct uaccess_pin *pin, fd_set *value);
static int pselect_isset(const fd_set *set, unsigned fd);
static void pselect_set(fd_set *set, unsigned fd);
static intptr_t sys_pselect_call(const uintptr_t args[6]);
static intptr_t sys_sysctl_call(const uintptr_t args[6]);
static struct process *current_process(void);
static struct ucred * peercred_snapshot_ref(struct process *process, struct kern_peercred *snapshot);
static int descriptor_socket(struct process *process, int descriptor, struct socket_file_ref *reference);
static intptr_t socket_result(struct socket_file_ref *reference, intptr_t result);
static int copy_sockaddr_in(uintptr_t address, socklen_t length, struct sockaddr_storage *storage);
static int copy_sockaddr_out(uintptr_t address, uintptr_t length_address, const struct sockaddr_storage *storage, socklen_t actual);
static void sockaddr_output_unpin(struct sockaddr_output_pin *pin);
static int sockaddr_output_pin(uintptr_t address, uintptr_t length_address, struct sockaddr_output_pin *pin);
static int copy_sockaddr_out_pinned(const struct sockaddr_output_pin *pin, const struct sockaddr_storage *storage, socklen_t actual);
static intptr_t sys_socket_call(const uintptr_t args[6]);
static intptr_t sys_socketpair_call(const uintptr_t args[6]);
static intptr_t sys_bind_call(const uintptr_t args[6]);
static intptr_t sys_connect_call(const uintptr_t args[6]);
static intptr_t sys_listen_call(const uintptr_t args[6]);
static intptr_t sys_accept_call(const uintptr_t args[6]);
static intptr_t sys_sendto_call(const uintptr_t args[6]);
static intptr_t sys_recvfrom_call(const uintptr_t args[6]);
static intptr_t sys_sendmsg_call(const uintptr_t args[6]);
static intptr_t sys_recvmsg_call(const uintptr_t args[6]);
static intptr_t sys_shutdown_call(const uintptr_t args[6]);
static intptr_t sys_socket_name_call(const uintptr_t args[6], int peer);
static intptr_t sys_setsockopt_call(const uintptr_t args[6]);
static intptr_t sys_getsockopt_call(const uintptr_t args[6]);
static void syscall_context_release(struct cwdinfo *temporary, struct file *held);
static int syscall_context_at(struct process *process, int dirfd, struct cwdinfo *temporary, struct cwdinfo **context, struct file **held);
static intptr_t sys_open_call(const uintptr_t args[6], int at);
static intptr_t sys_close_call(const uintptr_t args[6]);
static int syscall_mount_is_external(const struct mount *mountp);
static int syscall_file_needs_content_enter(const struct file *file);
static SYSCALL_EXT intptr_t syscall_read_once(struct file *file, uintptr_t address, size_t length, int *stop_out);
static SYSCALL_EXT intptr_t syscall_read_prepared(struct file *outer, uintptr_t address, size_t length);
static SYSCALL_EXT intptr_t sys_read_call(const uintptr_t args[6]);
static uint8_t *syscall_io_buffer(struct file *file, size_t length, uint8_t *fallback, size_t *capacity);
static void syscall_io_buffer_release(struct file *file, uint8_t *buffer, uint8_t *fallback, size_t capacity);
static int syscall_takes_reserved(struct file *file);
static intptr_t syscall_write_reserved(struct process *process, struct file *file, const struct syscall_iovec *vectors, int count, enum file_io_kind kind, off_t offset, const struct ucred *credential, uint8_t *buffer, size_t capacity);
static int syscall_write_pinned(struct file_io *io, const struct uaccess_pin *pins, int count, uint8_t *buffer, size_t capacity, intptr_t *written);
static SYSCALL_EXT intptr_t syscall_write_once(struct process *process, struct file *file, uintptr_t address, size_t length, const struct ucred *cred, int *stop_out);
static SYSCALL_EXT intptr_t syscall_write_prepared(struct process *process, struct file *outer, uintptr_t address, size_t length, const struct ucred *cred);
static SYSCALL_EXT intptr_t sys_write_call(const uintptr_t args[6]);
static intptr_t sys_lseek_call(const uintptr_t args[6]);
static intptr_t sys_fstat_call(const uintptr_t args[6]);
static int syscall_io_pooled(struct file *file);
static int pseudo_file_getattr(struct file *file, struct stat *status);
static int descriptor_getattr(struct process *process, int descriptor, struct stat *status);
static int descriptor_link_target(struct process *process, const struct inode *alias, char *buffer, size_t capacity);
static int descriptor_link_getattr(struct process *process, struct inode *alias, struct stat *status);
static uint32_t dirent_type(enum inode_type type);
static intptr_t sys_getdents_call(const uintptr_t args[6]);
static int getdents_emit(void *context, const struct dirent *entry, size_t index);
static intptr_t sys_chdir_call(const uintptr_t args[6]);
static intptr_t sys_chroot_call(const uintptr_t args[6]);
static intptr_t sys_flock_call(const uintptr_t args[6]);
static intptr_t sys_setproctitle_call(const uintptr_t args[6]);
static intptr_t sys_getcwd_call(const uintptr_t args[6]);
static int vm_prot(int prot, int jit, uint32_t *result);
static intptr_t sys_mmap_call(const uintptr_t args[6]);
static intptr_t sys_munmap_call(const uintptr_t args[6]);
static intptr_t sys_mprotect_call(const uintptr_t args[6]);
static intptr_t sys_msync_call(const uintptr_t args[6]);
static intptr_t sys_mlock_call(const uintptr_t args[6], int lock);
static intptr_t sys_mincore_call(const uintptr_t args[6]);
static intptr_t sys_brk_call(const uintptr_t args[6]);
static intptr_t sys_ioctl_call(const uintptr_t args[6]);
static intptr_t sys_clock_gettime_call(const uintptr_t args[6]);
static intptr_t sys_clock_getres_call(const uintptr_t args[6]);
static intptr_t sys_clock_settime_call(const uintptr_t args[6]);
static intptr_t sys_timer_create_call(const uintptr_t args[6]);
static intptr_t sys_timer_delete_call(const uintptr_t args[6]);
static intptr_t sys_timer_settime_call(const uintptr_t args[6]);
static intptr_t sys_timer_gettime_call(const uintptr_t args[6]);
static intptr_t sys_timer_getoverrun_call(const uintptr_t args[6]);
static int mount_type_internal(const char *type);
static intptr_t sys_mount_call(const uintptr_t args[6]);
static intptr_t sys_unmount_call(const uintptr_t args[6]);
static intptr_t sys_statvfs_call(const uintptr_t args[6], int by_fd);
static intptr_t sys_quotactl_call(const uintptr_t args[6]);
static intptr_t sys_snapshotctl_call(const uintptr_t args[6]);
static intptr_t sys_nanosleep_call(const uintptr_t args[6]);
static int file_cannot_seek(struct file *file);
static SYSCALL_EXT intptr_t syscall_positional_once(struct process *process, struct file *file, uintptr_t address, size_t length, off_t offset, int writing, const struct ucred *cred, int *stop_out);
static SYSCALL_EXT intptr_t syscall_positional_prepared(struct process *process, struct file *outer, uintptr_t address, size_t length, off_t offset, int writing, const struct ucred *cred);
static SYSCALL_EXT intptr_t sys_positional_call(const uintptr_t args[6], int writing);
static SYSCALL_EXT intptr_t syscall_vector_once(struct process *process, struct file *file, const struct syscall_iovec *vectors, int count, size_t total_length, int writing, const struct ucred *cred, int *stop_out);
static SYSCALL_EXT intptr_t syscall_vector_prepared(struct process *process, struct file *outer, const struct syscall_iovec *vectors, int count, size_t total_length, int writing, const struct ucred *cred);
static SYSCALL_EXT intptr_t sys_vector_call(const uintptr_t args[6], int writing);
static intptr_t sys_fsync_call(const uintptr_t args[6]);
static intptr_t sys_stat_path_call(const uintptr_t args[6], int at, int nofollow);
static intptr_t sys_truncate_call(const uintptr_t args[6], int by_fd);
static SYSCALL_EXT intptr_t sys_mutation_common(uint32_t number, int old_dirfd, uintptr_t old_address, uintptr_t option, int new_dirfd, uintptr_t new_address);
static SYSCALL_EXT int taken_dot_error(struct cwdinfo *context, const char *pathname);
static SYSCALL_EXT int taken_name_error(struct inode *directory, const struct componentname *name, int error);
static intptr_t sys_mutation_call(uint32_t number, const uintptr_t args[6]);
static intptr_t sys_mutation_at_call(uint32_t number, const uintptr_t args[6]);
static intptr_t sys_umask_call(const uintptr_t args[6]);
static intptr_t sys_cred_get_call(uint32_t number, const uintptr_t args[6]);
static int uid_permitted(const struct ucred *cred, uid_t id);
static int gid_permitted(const struct ucred *cred, gid_t id);
static intptr_t sys_cred_getres_call(uint32_t number, const uintptr_t args[6]);
static intptr_t sys_getentropy_call(const uintptr_t args[6]);
static int user_atomic_copy(const struct uaccess_pin *source, struct uaccess_pin *destination, size_t size);
static int user_atomic_equal(const struct uaccess_pin *left, const struct uaccess_pin *right, size_t size, int *equal);
static intptr_t sys_atomic_call(const uintptr_t args[6]);
static int cred_set_compose(uint32_t number, const uintptr_t args[6], const struct ucred *old, struct ucred *cred);
static intptr_t sys_cred_set_call(uint32_t number, const uintptr_t args[6]);
static intptr_t sys_access_call(const uintptr_t args[6]);
static SYSCALL_EXT int sys_resolve_path_at(struct process *process, int dirfd, uintptr_t address, unsigned namei_flags, struct path *path, struct file **held);
static int sys_inode_ref_acquire(struct process *process, uintptr_t object, int by_fd, int nofollow, struct syscall_inode_ref *reference);
static void sys_inode_ref_release(struct syscall_inode_ref *reference);
static SYSCALL_EXT intptr_t sys_getxattr_call(const uintptr_t args[6], int by_fd, int nofollow);
static SYSCALL_EXT intptr_t sys_setxattr_call(const uintptr_t args[6], int by_fd, int nofollow);
static SYSCALL_EXT intptr_t sys_listxattr_call(const uintptr_t args[6], int by_fd, int nofollow);
static SYSCALL_EXT intptr_t sys_removexattr_call(const uintptr_t args[6], int by_fd, int nofollow);
static int inode_chmod_allowed(const struct inode *inode, const struct ucred *cred);
static SYSCALL_EXT intptr_t sys_chmod_common(int dirfd, uintptr_t pathname, int fd, mode_t mode, int flags);
static SYSCALL_EXT intptr_t sys_chown_common(int dirfd, uintptr_t pathname, int fd, uid_t uid, gid_t gid, int flags);
static int valid_utime_nsec(long nanoseconds);
static SYSCALL_EXT intptr_t sys_utimens_common(int dirfd, uintptr_t pathname, int fd, uintptr_t times_address, int flags);
static SYSCALL_EXT intptr_t sys_faccessat_call(const uintptr_t args[6]);
static SYSCALL_EXT int sys_parent_path_at(struct process *process, int dirfd, const char *pathname, struct cwdinfo *temporary, struct cwdinfo **context, struct file **held, struct path *parent, struct componentname *name, char storage[NAME_MAX + 1U]);
static SYSCALL_EXT intptr_t sys_linkat_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_symlinkat_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_readlinkat_call(const uintptr_t args[6]);
static intptr_t sys_sigaction_call(const uintptr_t args[6]);
static intptr_t sys_sigprocmask_call(const uintptr_t args[6]);
static intptr_t sys_sigpending_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_mknodat_call(const uintptr_t args[6]);
static intptr_t sys_fchdir_call(const uintptr_t args[6]);
static intptr_t sys_sigaltstack_call(const uintptr_t args[6]);
static intptr_t sys_sigtimedwait_call(const uintptr_t args[6]);
static intptr_t sys_sigqueue_call(const uintptr_t args[6]);
static intptr_t sys_thread_create_call(const uintptr_t args[6]);
static intptr_t sys_thread_exit_call(const uintptr_t args[6]);
static int thread_join_claim_locked(struct thread *target, tid_t owner, unsigned stop_redispatch);
static void thread_join_release_locked(struct thread *target, tid_t owner);
static intptr_t sys_thread_join_call(const uintptr_t args[6]);
static intptr_t sys_thread_detach_call(const uintptr_t args[6]);
static intptr_t sys_thread_self_call(const uintptr_t args[6]);
static intptr_t sys_thread_kill_call(const uintptr_t args[6]);
static intptr_t sys_thread_cancel_call(const uintptr_t args[6]);
static intptr_t sys_usync_call(const uintptr_t args[6]);
static intptr_t sys_sigsuspend_call(const uintptr_t args[6]);
static intptr_t sys_sigreturn_call(const uintptr_t args[6]);
static int sigreturn_find_level(uint32_t token, uintptr_t user_context, unsigned *index);
static void sigreturn_unwind_above(unsigned index);
static intptr_t sys_dup_call(const uintptr_t args[6]);
static intptr_t sys_dup2_call(const uintptr_t args[6], int is_dup3);
static intptr_t sys_fcntl_call(const uintptr_t args[6]);
static intptr_t sys_pipe2_call(const uintptr_t args[6], int plain);
static intptr_t sys_fork_call(const uintptr_t args[6]);
static intptr_t sys_vfork_call(const uintptr_t args[6]);
static intptr_t sys_sandbox_spawn_call(const uintptr_t args[6]);
static int sandbox_request_read(uintptr_t address, struct sandbox_spawn *request);
static int sandbox_files_take(struct process *process, const struct sandbox_spawn *request, struct sandbox_spawn_plan *plan);
static intptr_t sys_sched_yield_call(const uintptr_t args[6]);
static intptr_t sys_times_call(const uintptr_t args[6]);
static int priority_matches(struct process *target, struct process *caller, int which, id_t who);
static intptr_t sys_getpriority_call(const uintptr_t args[6]);
static intptr_t sys_setpriority_call(const uintptr_t args[6]);
static void ticks_to_timeval(uint64_t ticks, struct timeval *value);
static intptr_t sys_getrusage_call(const uintptr_t args[6]);
static int timeval_ticks(const struct timeval *value, uint64_t *ticks);
static void timer_snapshot(struct process *process, int which, struct itimerval *value);
static intptr_t sys_getitimer_call(const uintptr_t args[6]);
static intptr_t sys_setitimer_call(const uintptr_t args[6]);
static intptr_t sys_execve_call(const uintptr_t args[6]);
static intptr_t sys_fexecve_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_waitpid_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_wait4_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_ptrace_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_waitid_call(const uintptr_t args[6]);
static SYSCALL_EXT intptr_t sys_resource_limit_call(const uintptr_t args[6], int setting);
static intptr_t sys_process_identity_call(uint32_t number, const uintptr_t args[6]);
static intptr_t syscall_dispatch_body(uint32_t number, const uintptr_t args[6]);
static int syscall_restartable(uint32_t number);
static int syscall_runs_once(uint32_t number);

/*
 * Clears the restart bookkeeping of a thread at the start of a system
 * call.
 */
void
syscall_restart_state_begin(
	struct thread *thread)
{
	if (thread == NULL)
		return;
	thread->syscall_stop_redispatch = 0;
	thread->syscall_wait_deadline = 0;
	thread->syscall_wait_deadline_valid = 0;
}

/*
 * Clears the restart bookkeeping of a thread at the end of a system
 * call.
 */
void
syscall_restart_state_finish(
	struct thread *thread)
{
	if (thread == NULL)
		return;
	thread->syscall_stop_redispatch = 0;
	thread->syscall_wait_deadline = 0;
	thread->syscall_wait_deadline_valid = 0;
}

/*
 * Computes a fresh wait deadline and records it for a later redispatch.
 */
int
syscall_restart_deadline_rearm(
	uint64_t ticks,
	uint64_t *deadline)
{
	struct thread *thread;
	uint64_t now_ceil;
	int error;

	/* Rejects a call that names no deadline. */
	thread = curthread;
	if (deadline == NULL)
		return EINVAL;

	/*
	 * Records the new deadline so a restart can reuse it, from the time
	 * rounded up so that the wait never ends early.
	 */
	now_ceil = clock_ticks_ceil();
	error = kern_deadline_after(now_ceil, ticks, deadline);
	if (error == 0 && thread != NULL) {
		thread->syscall_wait_deadline = *deadline;
		thread->syscall_wait_deadline_valid = 1;
	}

	/* Reports how the deadline arithmetic went. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports the wait deadline of a system call, reusing the one of its first run
 * when it is redispatched.
 */
int
syscall_restart_deadline_after(
	uint64_t ticks,
	uint64_t *deadline)
{
	struct thread *thread;
	int error;

	/* Rejects a call that names no deadline. */
	thread = curthread;
	if (deadline == NULL)
		return EINVAL;

	/* Reuses the deadline of the call that is redispatched. */
	if (thread != NULL &&
	    thread->syscall_stop_redispatch &&
	    thread->syscall_wait_deadline_valid) {
		*deadline = thread->syscall_wait_deadline;
		return 0;
	}

	/* Reports the failure. */
	error = syscall_restart_deadline_rearm(ticks, deadline);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Prepares a thread to redispatch its system call, after a transparent stop or
 * for a signal that another thread took.
 */
void
syscall_restart_prepare_stop(
	struct thread *thread)
{
	struct process *process;
	unsigned long irq;

	if (thread == NULL)
		return;

	/*
	 * ppoll()/pselect() defer restoration for an ordinary caught
	 * signal.  A redispatch does not cross a user-handler boundary, so
	 * restore now before re-entering the syscall.
	 */
	process = thread->proc;
	if (process != NULL) {
		irq = spin_lock_irqsave(&process->lock);
		if (thread->signal_suspended) {
			thread->signal_mask = thread->signal_suspend_mask;
			thread->signal_suspended = 0;
		}

		spin_unlock_irqrestore(&process->lock, irq);
	}

	thread->syscall_stop_redispatch = 1;
}

#ifdef KERN_SYSCALL_STOP_TEST
/*
 * Simulates the stop-redispatch decision of the dispatcher for a test.
 */
intptr_t
syscall_test_stop_ready_cycle(
	enum signal_stop_return_result stop_result,
	intptr_t redispatched_result,
	int *body_calls)
{
	if (body_calls == NULL)
		return -EINVAL;
	*body_calls = 1;
	if (!syscall_stop_should_redispatch(stop_result))
		return -EINTR;
	(*body_calls)++;
	return redispatched_result;
}

/*
 * Runs one temporary signal mask cycle for a test.
 */
int
syscall_test_poll_mask_cycle(
	uint64_t requested,
	int error,
	unsigned stop_interrupted)
{
	struct poll_mask_guard guard;
	int enter_error;

	/* Installs the temporary mask the test asked for. */
	enter_error = poll_mask_enter((uintptr_t)&requested, &guard);
	if (enter_error != 0)
		return enter_error;

	/* Runs one mask cycle and reports that it completed. */
	guard.thread->stop_interrupted = stop_interrupted;
	poll_mask_leave(&guard, poll_mask_defer_restore(&guard, error));
	return 0;
}

/*
 * Claims a thread for joining on behalf of a test.
 */
int
syscall_test_thread_join_claim(
	struct thread *target,
	tid_t owner,
	unsigned stop_redispatch)
{
	int error;

	if (target == NULL)
		return EINVAL;

	/* Reports the failure. */
	error = thread_join_claim_locked(target, owner, stop_redispatch);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases a join claim on behalf of a test.
 */
void
syscall_test_thread_join_release(
	struct thread *target,
	tid_t owner)
{
	if (target != NULL)
		thread_join_release_locked(target, owner);
}

/*
 * Runs the thread join handler for a test.
 */
intptr_t
syscall_test_thread_join_call(
	const uintptr_t args[6])
{
	intptr_t result;

	result = sys_thread_join_call(args);
	return result;
}

/*
 * Runs the thread cancel handler for a test.
 */
intptr_t
syscall_test_thread_cancel_call(
	const uintptr_t args[6])
{
	intptr_t result;

	result = sys_thread_cancel_call(args);
	return result;
}
#endif

/*
 * Initializes the system call layer.
 */
void
syscall_init(
	void)
{
	poll_init();
	file_async_init();
	usync_init();
	sysv_ipc_init();
	(void)mutex_init(&syscall_reserved_lock, LOCK_RANK_VFS_TRANSACTION,
	    "reserved pin records");
	(void)mutex_init(&user_atomic_lock, LOCK_RANK_USER_ATOMIC,
	    "user atomic");
	signal_init();
}

/* Installs a temporary signal mask for ppoll() or pselect(). */
static int
poll_mask_enter(
	uintptr_t address,
	struct poll_mask_guard *guard)
{
	struct process *process;
	sigset_t requested;
	unsigned long irq;
	int error;

	/* Leaves the mask alone when the caller supplied none. */
	kern_memset(guard, 0, sizeof(*guard));
	if (address == 0)
		return 0;

	/* Reads the mask the caller wants installed. */
	error = copyin(address, &requested, sizeof(requested));
	if (error != 0)
		return error;

	/* Refuses the call outside a process context. */
	guard->thread = curthread;
	if (guard->thread != NULL)
		process = guard->thread->proc;
	else
		process = NULL;
	if (process == NULL)
		return EINVAL;

	/* SIGKILL and SIGSTOP can never be masked. */
	requested &= SIGNAL_VALID_MASK &
	    ~(POLL_SIGNAL_BIT(SIGKILL) | POLL_SIGNAL_BIT(SIGSTOP));
	irq = spin_lock_irqsave(&process->lock);

	guard->saved = guard->thread->signal_mask;
	guard->thread->signal_mask = requested;
	guard->active = 1;

	spin_unlock_irqrestore(&process->lock, irq);

	return 0;
}

/* Restores the signal mask saved by poll_mask_enter(), now or at handler entry. */
static void
poll_mask_leave(
	struct poll_mask_guard *guard,
	int defer_restore)
{
	struct process *process;
	unsigned long irq;

	/* Does nothing when no mask was installed. */
	if (guard == NULL || !guard->active || guard->thread == NULL)
		return;

	/* Does nothing once the thread has left its process. */
	process = guard->thread->proc;
	if (process == NULL)
		return;

	/* Restores the saved mask under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	if (defer_restore) {
		/*
		 * Keep the temporary mask installed until the selected
		 * handler is entered.  Restoring it here would reopen the
		 * classic pselect()/ppoll() lost-signal window.
		 */
		guard->thread->signal_suspend_mask = guard->saved;
		guard->thread->signal_suspended = 1;
	} else {
		guard->thread->signal_mask = guard->saved;
	}

	guard->active = 0;

	spin_unlock_irqrestore(&process->lock, irq);
}

/* Tests whether a poll ended by a caught signal must keep its mask until the handler runs. */
static int
poll_mask_defer_restore(
	const struct poll_mask_guard *guard,
	int error)
{
	if (error != EINTR)
		return 0;
	if (guard == NULL)
		return 0;
	if (guard->thread == NULL)
		return 0;
	if (guard->thread->stop_interrupted)
		return 0;
	return 1;
}

#ifdef KERN_SYSCALL_STOP_TEST
/* Tests whether a stop result asks for a redispatch. */
static int
syscall_stop_should_redispatch(
	enum signal_stop_return_result result)
{
	if (result == SIGNAL_STOP_RETURN_REDISPATCH)
		return 1;
	return 0;
}
#endif

/* Converts a user timeout into a deadline, reusing one saved for a redispatch. */
static int
poll_timeout(
	uintptr_t address,
	uint64_t *deadline,
	int *immediate)
{
	struct timespec timeout;
	uint64_t ticks;
	int error;

	*deadline = 0;
	*immediate = 0;
	if (address == 0)
		return 0;
	if (curthread != NULL &&
	    curthread->syscall_stop_redispatch &&
	    curthread->syscall_wait_deadline_valid) {
		*deadline = curthread->syscall_wait_deadline;
		return 0;
	}

	/* Reads the timeout and turns it into whole ticks. */
	error = copyin(address, &timeout, sizeof(timeout));
	if (error != 0)
		return error;
	error = kern_duration_to_ticks_ceil(&timeout, &ticks);
	if (error != 0)
		return error;
	if (ticks == 0) {
		*immediate = 1;
		return 0;
	}

	/* Reports the failure. */
	error = syscall_restart_deadline_after(ticks, deadline);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Handles ppoll(2). */
static intptr_t
sys_ppoll_call(
	const uintptr_t args[6])
{
	struct pollfd inline_fds[SYSCALL_POLL_INLINE];
	struct pollfd *fds;
	struct uaccess_pin pin;
	struct poll_mask_guard guard;
	struct process *process;
	nfds_t count;
	uint64_t deadline;
	int immediate;
	int ready;
	int error;
	size_t bytes;

	process = current_process();
	count = (nfds_t)args[1];
	ready = 0;

	/* Pins and copies the descriptor array. */
	kern_memset(&pin, 0, sizeof(pin));
	kern_memset(&guard, 0, sizeof(guard));
	if (args[1] > KERN_OPEN_MAX)
		return -EINVAL;
	bytes = (size_t)count * sizeof(fds[0]);

	/* A long array is copied to the heap rather than the kernel stack. */
	fds = inline_fds;
	if (count > SYSCALL_POLL_INLINE) {
		fds = kern_malloc(bytes);
		if (fds == NULL)
			return -ENOMEM;
	}
	if (bytes != 0) {
		error = uaccess_pin(args[0], bytes,
		    HAL_SPACE_READ | HAL_SPACE_WRITE, &pin);
		if (error == 0) {
			error = copyin_pinned(&pin, 0, fds, bytes);
			if (error != 0)
				uaccess_unpin(&pin);
		}
		if (error != 0) {
			if (fds != inline_fds)
				kern_free(fds);
			return -error;
		}
	} else {
		kern_memset(inline_fds, 0, sizeof(inline_fds));
	}

	/* Waits under the temporary mask and copies the results back. */
	error = poll_timeout(args[2], &deadline, &immediate);
	if (error == 0)
		error = poll_mask_enter(args[3], &guard);
	if (error == 0)
		error = kern_poll_wait(process, fds, count, deadline, immediate,
		    &ready);
	if (args[3] != 0)
		poll_mask_leave(&guard, poll_mask_defer_restore(&guard, error));
	if (error == 0 && bytes != 0)
		error = copyout_pinned(&pin, 0, fds, bytes);
	uaccess_unpin(&pin);
	if (fds != inline_fds)
		kern_free(fds);
	if (error != 0)
		return -error;
	return ready;
}

/*
 * Pins and copies in the first bytes of one optional fd_set of pselect().
 *
 * Only the words that hold descriptors below nfds are touched, as on other
 * systems: a caller may pass a set smaller than fd_set when nfds is small,
 * and a program built when fd_set held 32 descriptors still passes 4 bytes.
 */
static int
pselect_pin(
	uintptr_t address,
	size_t bytes,
	struct uaccess_pin *pin,
	fd_set *value)
{
	int error;

	/* Reports an empty pin when the caller supplied no address. */
	kern_memset(pin, 0, sizeof(*pin));
	kern_memset(value, 0, sizeof(*value));
	if (address == 0 || bytes == 0)
		return 0;

	/* Pins the user words for the whole call. */
	error = uaccess_pin(address, bytes,
	    HAL_SPACE_READ | HAL_SPACE_WRITE, pin);
	if (error != 0)
		return error;

	/* Reads the initial value through the pin. */
	error = copyin_pinned(pin, 0, value, bytes);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports whether descriptor fd is in set. */
static int
pselect_isset(
	const fd_set *set,
	unsigned fd)
{
	return (set->fds_bits[fd / KERN_NFDBITS] &
	    ((uint32_t)1U << (fd % KERN_NFDBITS))) != 0U;
}

/* Adds descriptor fd to set. */
static void
pselect_set(
	fd_set *set,
	unsigned fd)
{
	set->fds_bits[fd / KERN_NFDBITS] |= (uint32_t)1U << (fd % KERN_NFDBITS);
}

/* Handles pselect(2) on top of the poll machinery. */
static intptr_t
sys_pselect_call(
	const uintptr_t args[6])
{
	struct pollfd inline_fds[SYSCALL_POLL_INLINE];
	struct pollfd *fds;
	struct uaccess_pin read_pin;
	struct uaccess_pin write_pin;
	struct uaccess_pin except_pin;
	fd_set read_set;
	fd_set write_set;
	fd_set except_set;
	struct poll_mask_guard guard;
	struct process *process;
	uint64_t deadline;
	size_t bytes;
	int nfds;
	int immediate;
	int ready;
	int error;
	int result;
	nfds_t count;
	nfds_t i;
	unsigned fd;
	short events;
	short revents;

	process = current_process();
	nfds = (int)args[0];
	ready = 0;
	result = 0;
	count = 0;
	fds = inline_fds;

	/* Pins the words of the three sets that hold descriptors below nfds. */
	kern_memset(&read_pin, 0, sizeof(read_pin));
	kern_memset(&write_pin, 0, sizeof(write_pin));
	kern_memset(&except_pin, 0, sizeof(except_pin));
	kern_memset(&guard, 0, sizeof(guard));
	if (nfds < 0 || nfds > KERN_FD_SETSIZE)
		return -EINVAL;
	bytes = (((size_t)nfds + KERN_NFDBITS - 1U) / KERN_NFDBITS) *
	    sizeof(uint32_t);
	error = pselect_pin(args[1], bytes, &read_pin, &read_set);
	if (error == 0)
		error = pselect_pin(args[2], bytes, &write_pin, &write_set);
	if (error == 0)
		error = pselect_pin(args[3], bytes, &except_pin, &except_set);
	if (error != 0)
		goto out;

	/* Room for one entry a descriptor; a long one goes on the heap. */
	if ((unsigned)nfds > SYSCALL_POLL_INLINE) {
		fds = kern_malloc((size_t)nfds * sizeof(fds[0]));
		if (fds == NULL) {
			fds = inline_fds;
			error = ENOMEM;
			goto out;
		}
	}

	/*
	 * Converts the sets into a pollfd array.  A set bit at or above
	 * KERN_OPEN_MAX cannot name an open descriptor.
	 */
	for (fd = 0; fd < (unsigned)nfds; fd++) {
		events = 0;
		if (pselect_isset(&read_set, fd))
			events |= POLLIN | POLLRDNORM;
		if (pselect_isset(&write_set, fd))
			events |= POLLOUT | POLLWRNORM;
		if (pselect_isset(&except_set, fd))
			events |= POLLPRI;
		if (events == 0)
			continue;
		if (fd >= KERN_OPEN_MAX) {
			error = EBADF;
			goto out;
		}
		fds[count].fd = (int)fd;
		fds[count].events = events;
		fds[count].revents = 0;
		count++;
	}

	/* Waits under the temporary mask. */
	error = poll_timeout(args[4], &deadline, &immediate);
	if (error == 0)
		error = poll_mask_enter(args[5], &guard);
	if (error == 0)
		error = kern_poll_wait(process, fds, count, deadline, immediate,
		    &ready);
	if (args[5] != 0)
		poll_mask_leave(&guard, poll_mask_defer_restore(&guard, error));
	if (error != 0)
		goto out;
	(void)ready;

	/*
	 * Converts the results back into sets.  What each descriptor asked
	 * for is kept in its events, so the sets are reused for the output.
	 */
	kern_memset(&read_set, 0, sizeof(read_set));
	kern_memset(&write_set, 0, sizeof(write_set));
	kern_memset(&except_set, 0, sizeof(except_set));
	for (i = 0; i < count; i++) {
		fd = (unsigned)fds[i].fd;
		events = fds[i].events;
		revents = fds[i].revents;
		if ((revents & POLLNVAL) != 0) {
			error = EBADF;
			goto out;
		}

		/* Reports readiness for reading. */
		if ((events & POLLIN) != 0 &&
		    (revents & (POLLIN | POLLRDNORM | POLLERR | POLLHUP)) != 0) {
			pselect_set(&read_set, fd);
			result++;
		}

		/* Reports readiness for writing. */
		if ((events & POLLOUT) != 0 &&
		    (revents & (POLLOUT | POLLWRNORM | POLLERR)) != 0) {
			pselect_set(&write_set, fd);
			result++;
		}

		/* Reports an exceptional condition the caller asked about. */
		if ((events & POLLPRI) != 0 &&
		    (revents & POLLPRI) != 0) {
			pselect_set(&except_set, fd);
			result++;
		}
	}

	/* Copies each requested set back through its pin. */
	if (read_pin.active)
		error = copyout_pinned(&read_pin, 0, &read_set, bytes);
	if (error == 0 && write_pin.active)
		error = copyout_pinned(&write_pin, 0, &write_set, bytes);
	if (error == 0 && except_pin.active)
		error = copyout_pinned(&except_pin, 0, &except_set, bytes);
out:
	uaccess_unpin(&except_pin);
	uaccess_unpin(&write_pin);
	uaccess_unpin(&read_pin);
	if (fds != inline_fds)
		kern_free(fds);
	if (error != 0)
		return -error;
	return result;
}

/* Handles sysctl(2). */
static intptr_t
sys_sysctl_call(
	const uintptr_t args[6])
{
	int name[CTL_MAXNAME];
	uint8_t old_value[SYSCALL_SYSCTL_VALUE_MAX];
	uint8_t new_value[SYSCALL_SYSCTL_VALUE_MAX];
	uint8_t *old_output;
	size_t old_length;
	unsigned namelen;
	struct process *process;
	uint8_t *old_argument;
	size_t *old_length_argument;
	uint8_t *new_argument;
	int superuser;
	int error;
	int copy_error;
	const struct ucred *cred;

	old_output = old_value;
	old_length = 0;
	namelen = (unsigned)args[1];
	process = current_process();
	cred = cred_current();

	/* Copies the name and sizes an output buffer for the old value. */
	if (args[0] == 0 ||
	    namelen == 0 ||
	    namelen > CTL_MAXNAME ||
	    args[5] > sizeof(new_value))
		return -EINVAL;
	error = copyin(args[0], name, namelen * sizeof(name[0]));
	if (error != 0)
		return -error;
	if (args[2] != 0 && args[3] == 0)
		return -EINVAL;
	if (args[3] != 0) {
		error = copyin(args[3], &old_length, sizeof(old_length));
		if (error != 0)
			return -error;
		if (args[2] != 0 && old_length > sizeof(old_value)) {
			if (old_length > SYSCALL_SYSCTL_OUTPUT_MAX)
				return -ENOMEM;
			old_output = kern_malloc(old_length);
			if (old_output == NULL)
				return -ENOMEM;
		}
	}

	/* Reads the new value, refusing a length with no buffer. */
	if (args[4] != 0) {
		error = copyin(args[4], new_value, (size_t)args[5]);
		if (error != 0)
			goto out;
	} else if (args[5] != 0) {
		error = EINVAL;
		goto out;
	}

	/* Runs the request and copies the old value and its length back. */
	if (args[2] != 0)
		old_argument = old_output;
	else
		old_argument = NULL;
	if (args[3] != 0)
		old_length_argument = &old_length;
	else
		old_length_argument = NULL;
	if (args[4] != 0)
		new_argument = new_value;
	else
		new_argument = NULL;
	superuser = process != NULL && cred_is_superuser(cred);
	error = kern_sysctl(name, namelen, old_argument, old_length_argument,
	    new_argument, (size_t)args[5], superuser);
	if (args[3] != 0) {
		copy_error = copyout(&old_length, args[3], sizeof(old_length));
		if (copy_error != 0) {
			error = copy_error;
			goto out;
		}
	}

	if (error == 0 && args[2] != 0 && old_length != 0)
		error = copyout(old_output, args[2], old_length);
out:
	if (old_output != old_value)
		kern_free(old_output);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Reports the process of the current thread, or NULL. */
static struct process *
current_process(
	void)
{
	if (curthread == NULL)
		return NULL;
	return curthread->proc;
}

/* Takes a credential reference and fills a peer credential snapshot. */
static struct ucred *
peercred_snapshot_ref(
	struct process *process,
	struct kern_peercred *snapshot)
{
	struct ucred *credential;

	/* Rejects a call that names no process or no snapshot. */
	if (process == NULL || snapshot == NULL)
		return NULL;

	/* Takes a reference on the credentials to snapshot. */
	credential = cred_process_ref(process);
	if (credential == NULL)
		return NULL;

	/* Copies out the identity the peer is allowed to see. */
	snapshot->pid = process->pid;
	snapshot->euid = credential->euid;
	snapshot->egid = credential->egid;
	return credential;
}

/* Takes a socket reference from a descriptor. */
static int
descriptor_socket(
	struct process *process,
	int descriptor,
	struct socket_file_ref *reference)
{
	int error;

	if (process == NULL || process->fd == NULL)
		return EBADF;

	/* Reports the failure. */
	error = socket_file_ref_get(process->fd, descriptor, reference);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Drops a socket reference and passes a result through. */
static intptr_t
socket_result(
	struct socket_file_ref *reference,
	intptr_t result)
{
	socket_file_ref_put(reference);
	return result;
}

/* Copies a socket address in from user memory. */
static int
copy_sockaddr_in(
	uintptr_t address,
	socklen_t length,
	struct sockaddr_storage *storage)
{
	int error;

	/* Rejects an address the storage cannot hold. */
	if (address == 0 ||
	    storage == NULL ||
	    length < sizeof(sa_family_t) ||
	    length > sizeof(*storage))
		return EINVAL;

	/* Reads the address into cleared storage. */
	kern_memset(storage, 0, sizeof(*storage));

	/* Reports the failure. */
	error = copyin(address, storage, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Copies a socket address and its length out to user memory. */
static int
copy_sockaddr_out(
	uintptr_t address,
	uintptr_t length_address,
	const struct sockaddr_storage *storage,
	socklen_t actual)
{
	socklen_t capacity;
	int error;
	socklen_t copied;

	/* Copies nothing out when the caller wants nothing. */
	if (address == 0 && length_address == 0)
		return 0;

	/* Rejects a request that names only half the pair. */
	if (address == 0 || length_address == 0 || storage == NULL)
		return EINVAL;

	/* Reads how much room the caller set aside. */
	error = copyin(length_address, &capacity, sizeof(capacity));
	if (error != 0)
		return error;
	if (capacity != 0) {
		if (capacity < actual)
			copied = capacity;
		else
			copied = actual;
		error = copyout(storage, address, copied);
		if (error != 0)
			return error;
	}

	/* Reports the failure. */
	error = copyout(&actual, length_address, sizeof(actual));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Releases the pins of a socket address output. */
static void
sockaddr_output_unpin(
	struct sockaddr_output_pin *pin)
{
	if (pin == NULL)
		return;
	uaccess_unpin(&pin->address);
	uaccess_unpin(&pin->length);
}

/* Pins the address and length outputs of a socket call before it may sleep. */
static int
sockaddr_output_pin(
	uintptr_t address,
	uintptr_t length_address,
	struct sockaddr_output_pin *pin)
{
	size_t bytes;
	int error;

	/* Rejects a call that names no pin. */
	if (pin == NULL)
		return EINVAL;

	/* Leaves the pin empty when the caller wants no address back. */
	kern_memset(pin, 0, sizeof(*pin));
	if (address == 0 && length_address == 0)
		return 0;

	/* Rejects a request that names only half the pair. */
	if (address == 0 || length_address == 0)
		return EINVAL;

	/* Pins the length word and reads the room it holds. */
	error = uaccess_pin(length_address, sizeof(pin->capacity),
	    HAL_SPACE_READ | HAL_SPACE_WRITE, &pin->length);
	if (error != 0)
		return error;
	error = copyin_pinned(&pin->length, 0, &pin->capacity,
	    sizeof(pin->capacity));
	if (error != 0) {
		sockaddr_output_unpin(pin);
		return error;
	}

	/* Pins only as much of the buffer as an address can fill. */
	if (pin->capacity < sizeof(struct sockaddr_storage))
		bytes = pin->capacity;
	else
		bytes = sizeof(struct sockaddr_storage);
	error = uaccess_pin(address, bytes, PROT_WRITE, &pin->address);
	if (error != 0)
		sockaddr_output_unpin(pin);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Copies a socket address and its length out through pinned outputs. */
static int
copy_sockaddr_out_pinned(
	const struct sockaddr_output_pin *pin,
	const struct sockaddr_storage *storage,
	socklen_t actual)
{
	size_t copied;
	int error;

	/* Rejects a call that names no pin or no address. */
	if (pin == NULL || storage == NULL)
		return EINVAL;

	/* Copies nothing out when the caller wanted no address. */
	if (!pin->length.active)
		return 0;

	/* Truncates the address to the room the caller set aside. */
	if (pin->capacity < actual)
		copied = pin->capacity;
	else
		copied = actual;

	/* Writes the address and then the length it really has. */
	if (copied == 0)
		error = 0;
	else
		error = copyout_pinned(&pin->address, 0, storage, copied);
	if (error == 0)
		error = copyout_pinned(&pin->length, 0, &actual, sizeof(actual));

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Handles socket(2). */
static intptr_t
sys_socket_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct socket *socket;
	struct file *file;
	int supplied_type;
	int type;
	int file_flags;
	unsigned descriptor_flags;
	int descriptor;
	int error;
	const struct ucred *cred;

	/* Splits the descriptor and file flags out of the type. */
	process = current_process();
	cred = cred_current();
	file = NULL;
	supplied_type = (int)args[1];
	type = supplied_type &
	    ~(SOCK_NONBLOCK | SOCK_CLOEXEC | SOCK_CLOFORK);
	if ((supplied_type & SOCK_NONBLOCK) != 0)
		file_flags = O_NONBLOCK;
	else
		file_flags = 0;
	descriptor_flags = 0;
	if ((supplied_type & SOCK_CLOEXEC) != 0)
		descriptor_flags |= FILEDESC_CLOEXEC;
	if ((supplied_type & SOCK_CLOFORK) != 0)
		descriptor_flags |= FILEDESC_CLOFORK;

	/* Raw and packet sockets need privilege. */
	if (process == NULL ||
	    process->fd == NULL ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	if (type != SOCK_RAW && type != SOCK_DGRAM && type != SOCK_STREAM)
		return -EINVAL;
	if (((int)args[0] == AF_PACKET || type == SOCK_RAW) &&
	    !cred_is_superuser(cred))
		return -EPERM;

	/* Creates the socket, wraps it in a file, and installs a descriptor. */
	error = socket_create((int)args[0], type, (int)args[2],
	    &socket);
	if (error != 0)
		return -error;
	error = socket_file_create(socket, &file);
	if (error != 0) {
		socket_release(socket);
		return -error;
	}

	/* Installs the socket on a descriptor and reports it. */
	file_status_flags_update(file, O_NONBLOCK, file_flags);
	error = filedesc_install_from(process->fd, file, descriptor_flags, 0,
	    &descriptor);
	if (error != 0) {
		(void)file_close(file);
		return -error;
	}

	return descriptor;
}

/* Handles socketpair(2). */
static intptr_t
sys_socketpair_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *credential;
	struct kern_peercred creator;
	struct socket *left_socket;
	struct socket *right_socket;
	struct file *left_file;
	struct file *right_file;
	int descriptors[2];
	int supplied_type;
	int type;
	int file_flags;
	unsigned descriptor_flags;
	int error;

	/* Starts with neither end of the pair created. */
	process = current_process();
	left_socket = NULL;
	right_socket = NULL;
	left_file = NULL;
	right_file = NULL;
	descriptors[0] = -1;
	descriptors[1] = -1;

	/* Splits the descriptor and file flags out of the type. */
	supplied_type = (int)args[1];
	type = supplied_type &
	    ~(SOCK_NONBLOCK | SOCK_CLOEXEC | SOCK_CLOFORK);
	if ((supplied_type & SOCK_NONBLOCK) != 0)
		file_flags = O_NONBLOCK;
	else
		file_flags = 0;
	descriptor_flags = 0;
	if ((supplied_type & SOCK_CLOEXEC) != 0)
		descriptor_flags |= FILEDESC_CLOEXEC;
	if ((supplied_type & SOCK_CLOFORK) != 0)
		descriptor_flags |= FILEDESC_CLOFORK;

	/* Only AF_UNIX stream and datagram pairs exist. */
	if (process == NULL ||
	    process->fd == NULL ||
	    args[3] == 0 ||
	    args[4] != 0 ||
	    args[5] != 0 ||
	    (type != SOCK_STREAM && type != SOCK_DGRAM))
		return -EINVAL;
	if ((int)args[0] != AF_UNIX)
		return -EAFNOSUPPORT;

	/* Creates both sockets and their files. */
	credential = peercred_snapshot_ref(process, &creator);
	if (credential == NULL)
		return -EINVAL;
	error = unix_socket_pair_create(type, (int)args[2], &creator,
	    &left_socket, &right_socket);
	cred_release(credential);
	if (error == 0)
		error = socket_file_create(left_socket, &left_file);
	if (error == 0)
		error = socket_file_create(right_socket, &right_file);
	if (error != 0) {
		if (left_file != NULL)
			(void)file_close(left_file);
		else if (left_socket != NULL)
			socket_release(left_socket);
		if (right_file != NULL)
			(void)file_close(right_file);
		else if (right_socket != NULL)
			socket_release(right_socket);
		return -error;
	}

	/* Installs both descriptors and reports them. */
	file_status_flags_update(left_file, O_NONBLOCK, file_flags);
	file_status_flags_update(right_file, O_NONBLOCK, file_flags);
	error = filedesc_install_pair(process->fd, left_file, descriptor_flags,
	    right_file, descriptor_flags, descriptors);
	if (error == 0)
		error = copyout(descriptors, args[3], sizeof(descriptors));
	if (error != 0) {
		if (descriptors[0] >= 0) {
			(void)filedesc_close(process->fd, descriptors[0]);
			(void)filedesc_close(process->fd, descriptors[1]);
		} else {
			(void)file_close(left_file);
			(void)file_close(right_file);
		}

		return -error;
	}

	return 0;
}

/* Handles bind(2). */
static intptr_t
sys_bind_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *credential;
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	intptr_t result;
	int error;

	process = current_process();
	credential = NULL;

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Refuses an operation this socket does not implement. */
	socket = reference.socket;
	if (socket->ops == NULL || socket->ops->bind == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	/* A path binding goes through the namespace with the caller's credential. */
	error = copy_sockaddr_in(args[1], (socklen_t)args[2], &address);
	if (error == 0 && socket->family == AF_UNIX) {
		credential = cred_process_ref(process);
		if (credential == NULL)
			error = EINVAL;
		else
			error = unix_socket_bind_path(socket, process->cwdi,
			    credential, process->umask,
			    (struct sockaddr *)&address, (socklen_t)args[2]);
		cred_release(credential);
	} else if (error == 0) {
		error = socket->ops->bind(socket, (struct sockaddr *)&address,
		    (socklen_t)args[2]);
	}

	/* Reports the outcome and releases the socket reference. */
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles connect(2). */
static intptr_t
sys_connect_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *credential;
	struct kern_peercred connector;
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	intptr_t result;
	int io_flags;
	int error;

	process = current_process();
	credential = NULL;

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Refuses an operation this socket does not implement. */
	socket = reference.socket;
	if (socket->ops == NULL || socket->ops->connect == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	/* A path connection goes through the namespace with the caller's identity. */
	error = copy_sockaddr_in(args[1], (socklen_t)args[2], &address);
	if (error == 0 && socket->family == AF_UNIX) {
		credential = peercred_snapshot_ref(process, &connector);
		if (credential == NULL) {
			error = EINVAL;
		} else {
			if ((file_status_flags_get(reference.file) & O_NONBLOCK) != 0)
				io_flags = SOCKET_IO_NONBLOCK;
			else
				io_flags = 0;
			error = unix_socket_connect_path(socket, process->cwdi,
			    credential, &connector, (struct sockaddr *)&address,
			    (socklen_t)args[2], io_flags);
		}
	} else if (error == 0) {
		if ((file_status_flags_get(reference.file) & O_NONBLOCK) != 0)
			io_flags = SOCKET_IO_NONBLOCK;
		else
			io_flags = 0;
		error = socket->ops->connect(socket, (struct sockaddr *)&address,
		    (socklen_t)args[2], io_flags);
	}

	/* Releases the credential, then reports the outcome. */
	cred_release(credential);
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles listen(2). */
static intptr_t
sys_listen_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct socket_file_ref reference;
	struct socket *socket;
	struct ucred *credential;
	struct kern_peercred listener;
	intptr_t result;
	int error;

	process = current_process();
	credential = NULL;

	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* A listening AF_UNIX socket records the listener's identity. */
	socket = reference.socket;
	if (socket->family == AF_UNIX) {
		credential = peercred_snapshot_ref(process, &listener);
		if (credential == NULL)
			error = EINVAL;
		else
			error = unix_socket_listen(socket, (int)args[1], &listener);
		cred_release(credential);
		if (error != 0)
			result = -error;
		else
			result = 0;
		result = socket_result(&reference, result);
		return result;
	}

	if (socket->ops == NULL || socket->ops->listen == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	/* Marks the socket as listening and reports the outcome. */
	error = socket->ops->listen(socket, (int)args[1]);
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles accept(2) and accept4(2). */
static intptr_t
sys_accept_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	struct sockaddr_output_pin output;
	struct socket *accepted;
	struct file *file;
	struct file *files[1];
	struct filedesc_reservation reservation;
	struct sockaddr *address_argument;
	socklen_t *length_argument;
	int supplied_flags;
	unsigned descriptor_flags;
	socklen_t length;
	int io_flags;
	int descriptor;
	intptr_t result;
	int error;

	/* Starts with no accepted socket in hand. */
	process = current_process();
	accepted = NULL;
	file = NULL;

	/* Splits the descriptor flags out of the accept flags. */
	supplied_flags = (int)args[3];
	descriptor_flags = 0;
	if ((supplied_flags & SOCK_CLOEXEC) != 0)
		descriptor_flags |= FILEDESC_CLOEXEC;
	if ((supplied_flags & SOCK_CLOFORK) != 0)
		descriptor_flags |= FILEDESC_CLOFORK;
	length = sizeof(address);

	/* Validates the flags and the address output pair. */
	if ((supplied_flags &
	    ~(SOCK_NONBLOCK | SOCK_CLOEXEC | SOCK_CLOFORK)) != 0 ||
	    args[4] != 0 || args[5] != 0)
		return -EINVAL;
	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;
	socket = reference.socket;
	if ((args[1] == 0) != (args[2] == 0)) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	if (socket->ops == NULL || socket->ops->accept == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	/* Reserves every output before the accept may sleep. */
	error = sockaddr_output_pin(args[1], args[2], &output);
	if (error != 0) {
		result = socket_result(&reference, -error);
		return result;
	}

	/* Reserves a descriptor and a file before the connection is taken. */
	kern_memset(&reservation, 0, sizeof(reservation));
	error = filedesc_reserve_many(process->fd, 1, descriptor_flags,
	    &reservation);
	if (error == 0)
		error = socket_file_reserve(&file);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		sockaddr_output_unpin(&output);
		result = socket_result(&reference, -error);
		return result;
	}

	/* Accepts a connection. */
	kern_memset(&address, 0, sizeof(address));
	if (args[1] != 0) {
		address_argument = (struct sockaddr *)&address;
		length_argument = &length;
	} else {
		address_argument = NULL;
		length_argument = NULL;
	}

	/* Takes a connection, blocking unless the listener is non-blocking. */
	if ((file_status_flags_get(reference.file) & O_NONBLOCK) != 0)
		io_flags = SOCKET_IO_NONBLOCK;
	else
		io_flags = 0;
	error = socket->ops->accept(socket, &accepted, address_argument,
	    length_argument, io_flags);
	if (error != 0) {
		(void)file_close(file);
		filedesc_abort_reserved(&reservation);
		sockaddr_output_unpin(&output);
		result = socket_result(&reference, -error);
		return result;
	}

	/* Refuses an accept that reported success but produced no socket. */
	if (accepted == NULL) {
		(void)file_close(file);
		filedesc_abort_reserved(&reservation);
		sockaddr_output_unpin(&output);
		result = socket_result(&reference, -EIO);
		return result;
	}

	/* Publishes the accepted socket and reports the peer address. */
	socket_file_ref_put(&reference);
	error = socket_file_attach(file, accepted);
	if (error == 0 && (supplied_flags & SOCK_NONBLOCK) != 0)
		file_status_flags_update(file, O_NONBLOCK, O_NONBLOCK);
	files[0] = file;
	if (error == 0)
		error = filedesc_commit_reserved(&reservation, files, &descriptor);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		if (file->f_data == NULL)
			socket_release(accepted);
		(void)file_close(file);
		sockaddr_output_unpin(&output);
		return -error;
	}

	/* Reports the peer address, closing the descriptor if that fails. */
	error = copy_sockaddr_out_pinned(&output, &address, length);
	sockaddr_output_unpin(&output);
	if (error != 0) {
		(void)filedesc_close(process->fd, descriptor);
		return -error;
	}

	return descriptor;
}

/* Handles sendto(2). */
static intptr_t
sys_sendto_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	const struct sockaddr *destination;
	void *buffer;
	ssize_t result;
	int io_flags;
	int error;
	size_t amount;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	destination = NULL;

	/* Validates the flags, the destination pair, and the datagram size. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;
	socket = reference.socket;
	if (socket->ops == NULL || socket->ops->sendto == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	if (((int)args[3] & ~SOCKET_SEND_FLAGS) != 0) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	if ((args[4] == 0) != (args[5] == 0)) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	if (socket->type != SOCK_STREAM &&
	    args[2] > socket_datagram_max(socket)) {
		result = socket_result(&reference, -EMSGSIZE);
		return result;
	}

	/* Reads the destination address when the caller named one. */
	if (args[4] != 0) {
		error = copy_sockaddr_in(args[4], (socklen_t)args[5], &address);
		if (error != 0) {
			result = socket_result(&reference, -error);
			return result;
		}

		destination = (const struct sockaddr *)&address;
	}

	/* An empty send needs no buffer. */
	if (args[2] == 0) {
		io_flags = (int)socket_file_effective_flags(&reference, (int)args[3]);
		if (socket->family == AF_UNIX)
			result = unix_socket_send_message_at(socket, process->cwdi,
			    cred, "", 0, io_flags, destination,
			    (socklen_t)args[5], NULL, 0);
		else
			result = socket->ops->sendto(socket, "", 0, io_flags,
			    destination, (socklen_t)args[5]);
		result = socket_result(&reference, result);
		return result;
	}

	/* Copies at most one buffer's worth and sends it. */
	if (socket->type == SOCK_STREAM && args[2] > SYSCALL_SOCKET_BUFFER_MAX)
		amount = SYSCALL_SOCKET_BUFFER_MAX;
	else
		amount = (size_t)args[2];
	buffer = kern_malloc(amount);
	if (buffer == NULL) {
		result = socket_result(&reference, -ENOMEM);
		return result;
	}

	/* Reads the data and hands it to the protocol. */
	error = copyin(args[1], buffer, amount);
	if (error != 0) {
		result = -error;
	} else {
		io_flags = (int)socket_file_effective_flags(&reference, (int)args[3]);
		if (socket->family == AF_UNIX)
			result = unix_socket_send_message_at(socket, process->cwdi,
			    cred, buffer, amount, io_flags, destination,
			    (socklen_t)args[5], NULL, 0);
		else
			result = socket->ops->sendto(socket, buffer, amount,
			    io_flags, destination, (socklen_t)args[5]);
	}

	kern_free(buffer);
	result = socket_result(&reference, result);
	return result;
}

/* Handles recvfrom(2). */
static intptr_t
sys_recvfrom_call(
	const uintptr_t args[6])
{
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	struct sockaddr_output_pin output;
	struct uaccess_pin data_pin;
	struct sockaddr *address_argument;
	socklen_t *length_argument;
	socklen_t length;
	size_t capacity;
	size_t datagram_max;
	void *buffer;
	uint8_t empty;
	ssize_t result;
	int error;
	size_t copied;

	length = sizeof(address);
	empty = 0;

	/* Validates the flags and the address output pair. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;
	socket = reference.socket;
	if (socket->ops == NULL || socket->ops->recvfrom == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	if (((int)args[3] & ~SOCKET_RECV_FLAGS) != 0) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	if ((args[4] == 0) != (args[5] == 0)) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	/* A zero-length stream receive is a successful no-op. */
	if (socket->type == SOCK_STREAM && args[2] == 0) {
		result = socket_result(&reference, 0);
		return result;
	}

	/* Stream receives without an address or special flags copy directly to user pages. */
	if (socket->type == SOCK_STREAM &&
	    socket->ops->recv_user != NULL &&
	    args[4] == 0 &&
	    ((int)args[3] & ~MSG_DONTWAIT) == 0) {
		if (args[2] > SYSCALL_SOCKET_BUFFER_MAX)
			capacity = SYSCALL_SOCKET_BUFFER_MAX;
		else
			capacity = (size_t)args[2];
		error = user_range_check(args[1], capacity, HAL_SPACE_WRITE);
		if (error != 0) {
			result = socket_result(&reference, -error);
			return result;
		}

		result = socket->ops->recv_user(socket, args[1], capacity,
		    (int)socket_file_effective_flags(&reference, (int)args[3]));
		result = socket_result(&reference, result);
		return result;
	}

	/* Pins the outputs and allocates a bounded buffer. */
	if (socket->type == SOCK_STREAM) {
		if (args[2] > SYSCALL_SOCKET_BUFFER_MAX)
			capacity = SYSCALL_SOCKET_BUFFER_MAX;
		else
			capacity = (size_t)args[2];
	} else {
		datagram_max = socket_datagram_max(socket);
		if (args[2] > datagram_max)
			capacity = datagram_max;
		else
			capacity = (size_t)args[2];
	}

	error = uaccess_pin(args[1], capacity, PROT_WRITE, &data_pin);
	if (error != 0) {
		result = socket_result(&reference, -error);
		return result;
	}

	/* Pins where the source address will be reported. */
	error = sockaddr_output_pin(args[4], args[5], &output);
	if (error != 0) {
		uaccess_unpin(&data_pin);
		result = socket_result(&reference, -error);
		return result;
	}

	/* Allocates the staging the data is received into. */
	if (capacity != 0)
		buffer = kern_malloc(capacity);
	else
		buffer = &empty;
	if (capacity != 0 && buffer == NULL) {
		sockaddr_output_unpin(&output);
		uaccess_unpin(&data_pin);
		result = socket_result(&reference, -ENOMEM);
		return result;
	}

	/* Receives and copies the data and the source address out. */
	kern_memset(&address, 0, sizeof(address));
	if (args[4] != 0) {
		address_argument = (struct sockaddr *)&address;
		length_argument = &length;
	} else {
		address_argument = NULL;
		length_argument = NULL;
	}

	/* Receives, then copies the data and the address out. */
	result = socket->ops->recvfrom(socket, buffer, capacity,
	    (int)socket_file_effective_flags(&reference, (int)args[3]),
	    address_argument, length_argument);
	if (result >= 0) {
		if ((size_t)result < capacity)
			copied = (size_t)result;
		else
			copied = capacity;
		error = copyout_pinned(&data_pin, 0, buffer, copied);
		if (error == 0)
			error = copy_sockaddr_out_pinned(&output, &address, length);
		if (error != 0)
			result = -error;
	}

	/* Releases everything the receive held and reports the outcome. */
	if (capacity != 0)
		kern_free(buffer);
	sockaddr_output_unpin(&output);
	uaccess_unpin(&data_pin);
	result = socket_result(&reference, result);
	return result;
}

/* Handles sendmsg(2). */
static intptr_t
sys_sendmsg_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct sendmsg_args request;
	struct socket_file_ref reference;
	struct sockaddr_storage address;
	struct sockaddr *destination;
	struct fd_object objects[KERN_MSG_FD_MAX];
	int descriptors[KERN_MSG_FD_MAX];
	void *buffer;
	void *data;
	unsigned index;
	unsigned count;
	ssize_t result;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	destination = NULL;
	buffer = NULL;
	count = 0;

	/* Copies and validates the request. */
	if (args[1] == 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	error = copyin(args[1], &request, sizeof(request));
	if (error != 0)
		return -error;
	if (request.reserved != 0 ||
	    request.data_length > SIZE_MAX ||
	    request.name_length > sizeof(address) ||
	    request.descriptor_count > KERN_MSG_FD_MAX ||
	    (request.data_length != 0 && request.data == 0) ||
	    (request.name_length != 0 && request.name == 0) ||
	    (request.descriptor_count != 0 && request.descriptors == 0))
		return -EINVAL;
	if ((request.flags & ~SOCKET_SEND_FLAGS) != 0)
		return -EOPNOTSUPP;
	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;
	if (reference.socket->type != SOCK_STREAM &&
	    request.data_length > socket_datagram_max(reference.socket)) {
		result = socket_result(&reference, -EMSGSIZE);
		return result;
	}

	if (reference.socket->type == SOCK_STREAM &&
	    request.data_length > SYSCALL_SOCKET_BUFFER_MAX)
		request.data_length = SYSCALL_SOCKET_BUFFER_MAX;

	/* Copies the destination, the data, and the descriptors in. */
	if (request.name_length != 0) {
		error = copy_sockaddr_in((uintptr_t)request.name,
		    request.name_length, &address);
		if (error != 0) {
			result = socket_result(&reference, -error);
			return result;
		}

		destination = (struct sockaddr *)&address;
	}

	/* Allocates the staging the message body is read into. */
	if (request.data_length != 0) {
		buffer = kern_malloc((size_t)request.data_length);
		if (buffer == NULL) {
			result = socket_result(&reference, -ENOMEM);
			return result;
		}

		/* Reads the message body. */
		error = copyin((uintptr_t)request.data, buffer,
		    (size_t)request.data_length);
		if (error != 0) {
			kern_free(buffer);
			result = socket_result(&reference, -error);
			return result;
		}
	}

	/* Resolves every descriptor the message carries. */
	if (request.descriptor_count != 0) {
		error = copyin((uintptr_t)request.descriptors, descriptors,
		    request.descriptor_count * sizeof(descriptors[0]));
		if (error != 0)
			goto fail;

		/* Capture every typed reference while its descriptor slot is still protected. */
		for (count = 0; count < request.descriptor_count; count++) {
			/* A failed lookup leaves only the preceding references for shared unwind. */
			error = filedesc_get_object_ref(process->fd, descriptors[count], &objects[count]);
			if (error != 0)
				goto fail;
		}
	}

	/* Only AF_UNIX carries descriptors. */
	if (request.data_length != 0)
		data = buffer;
	else
		data = "";
	if (reference.socket->family == AF_UNIX) {
		/* The Unix transport consumes all captured descriptor references on every outcome. */
		result = unix_socket_send_objects_at(
			reference.socket,
			process->cwdi,
			cred,
			data,
			(size_t)request.data_length,
			(int)socket_file_effective_flags(&reference, (int)request.flags),
			destination,
			request.name_length,
			objects,
			count);
	} else if (count != 0) {
		error = EOPNOTSUPP;
		goto fail;
	} else if (reference.socket->ops == NULL ||
	    reference.socket->ops->sendto == NULL) {
		result = -EOPNOTSUPP;
	} else {
		result = reference.socket->ops->sendto(reference.socket, data,
		    (size_t)request.data_length,
		    (int)socket_file_effective_flags(&reference,
		    (int)request.flags), destination, request.name_length);
	}

	/* Releases the staging and reports the outcome. */
	kern_free(buffer);
	result = socket_result(&reference, result);
	return result;

/* Closes every descriptor the message had resolved. */
fail:
	for (index = 0; index < count; index++)
		(void)fd_object_put(&objects[index]);
	kern_free(buffer);
	result = socket_result(&reference, -error);
	return result;
}

/* Handles recvmsg(2). */
static intptr_t
sys_recvmsg_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct recvmsg_args request;
	struct socket_file_ref reference;
	struct sockaddr_storage address;
	struct unix_recv_transaction transaction;
	struct filedesc_reservation reservation;
	int descriptors[KERN_MSG_FD_MAX];
	void *buffer;
	void *data;
	uint8_t *buffer_argument;
	struct sockaddr *address_argument;
	socklen_t *name_length_argument;
	size_t buffer_capacity;
	socklen_t name_length;
	unsigned file_count;
	unsigned truncated;
	unsigned index;
	unsigned descriptor_flags;
	unsigned output_flags;
	ssize_t result;
	int error;
	ssize_t wire_result;
	size_t copied;
	int receive_flags;
	int wait_all;
	ssize_t part;
	socklen_t amount;
	socklen_t name_copied;
	struct socket_receive_info info;
	size_t request_size;

	process = current_process();
	buffer = NULL;
	truncated = 0;

	/* Copies and validates the request. */
	if (args[1] == 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	kern_memset(&request, 0, sizeof(request));
	request_size = offsetof(struct recvmsg_args, traffic_class);
	error = copyin(args[1], &request, request_size);
	if (error != 0)
		return -error;

	/*
	 * A request that says it has room for the receive information after
	 * hop_limit is read whole; one that says nothing ends at hop_limit,
	 * and nothing after it is read or written.
	 */
	if (request.size == sizeof(request)) {
		request_size = sizeof(request);
		error = copyin(args[1], &request, request_size);
		if (error != 0)
			return -error;
	} else if (request.size != 0) {
		return -EINVAL;
	}

	if (request.hop_limit != 0 ||
	    request.traffic_class != 0 ||
	    request.reserved != 0 ||
	    request.timestamp_seconds != 0 ||
	    request.timestamp_nanoseconds != 0 ||
	    request.data_capacity > SIZE_MAX ||
	    request.name_capacity > sizeof(address) ||
	    request.descriptor_capacity > KERN_MSG_FD_MAX ||
	    (request.data_capacity != 0 && request.data == 0) ||
	    (request.name_capacity != 0 && request.name == 0) ||
	    (request.descriptor_capacity != 0 && request.descriptors == 0))
		return -EINVAL;
	if ((request.flags & ~(SOCKET_RECV_FLAGS | MSG_CMSG_CLOEXEC |
	    MSG_CMSG_CLOFORK)) != 0)
		return -EOPNOTSUPP;
	error = descriptor_socket(process, (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Bounds the buffer; an empty stream receive completes at once. */
	buffer_capacity = (size_t)request.data_capacity;
	if (reference.socket->type == SOCK_STREAM &&
	    buffer_capacity > SYSCALL_SOCKET_BUFFER_MAX)
		buffer_capacity = SYSCALL_SOCKET_BUFFER_MAX;
	if (reference.socket->type != SOCK_STREAM &&
	    buffer_capacity > socket_datagram_max(reference.socket))
		buffer_capacity = socket_datagram_max(reference.socket);
	if (reference.socket->type == SOCK_STREAM && buffer_capacity == 0) {
		request.data_length = 0;
		request.name_length = 0;
		request.descriptor_count = 0;
		request.output_flags = 0;
		error = copyout(&request, args[1], request_size);
		if (error != 0)
			result = -error;
		else
			result = 0;
		result = socket_result(&reference, result);
		return result;
	}

	/* Allocates the staging the message body is received into. */
	if (buffer_capacity != 0) {
		buffer = kern_malloc(buffer_capacity);
		if (buffer == NULL) {
			result = socket_result(&reference, -ENOMEM);
			return result;
		}
	}

	/* Asks for the source address only when the caller wants it. */
	name_length = request.name_capacity;
	if (request.name_capacity != 0) {
		address_argument = (struct sockaddr *)&address;
		name_length_argument = &name_length;
	} else {
		address_argument = NULL;
		name_length_argument = NULL;
	}

	/*
	 * A non-AF_UNIX socket receives through recvfrom without descriptors
	 * (with what the datagram came with, where the protocol keeps it).
	 */
	if (reference.socket->family != AF_UNIX) {
		wire_result = 0;
		socket_receive_info_clear(&info);
		if (reference.socket->ops == NULL ||
		    reference.socket->ops->recvfrom == NULL) {
			kern_free(buffer);
			result = socket_result(&reference, -EOPNOTSUPP);
			return result;
		}

		receive_flags = (int)socket_file_effective_flags(&reference,
		    (int)request.flags);

		/* Ancillary descriptor flags are meaningful only to AF_UNIX. */
		receive_flags &= ~(MSG_CMSG_CLOEXEC | MSG_CMSG_CLOFORK);
		wait_all = 0;
		if (reference.socket->type == SOCK_STREAM &&
		    (receive_flags & MSG_WAITALL) != 0 &&
		    (receive_flags & MSG_PEEK) == 0)
			wait_all = 1;
		receive_flags &= ~MSG_WAITALL;
		if (reference.socket->type != SOCK_STREAM)
			receive_flags |= MSG_TRUNC;
		kern_memset(&address, 0, sizeof(address));
		do {
			if (buffer_capacity != 0)
				buffer_argument = (uint8_t *)buffer + (size_t)wire_result;
			else
				buffer_argument = (uint8_t *)"";
			if (reference.socket->ops->recvfrom_info != NULL) {
				part = reference.socket->ops->recvfrom_info(
				    reference.socket, buffer_argument,
				    buffer_capacity - (size_t)wire_result, receive_flags,
				    address_argument, name_length_argument, &info);
			} else {
				part = reference.socket->ops->recvfrom(
				    reference.socket, buffer_argument,
				    buffer_capacity - (size_t)wire_result, receive_flags,
				    address_argument, name_length_argument);
			}
			if (part < 0) {
				if (wire_result == 0)
					wire_result = part;
				break;
			}

			/* Stops at end of stream, or once the whole buffer is filled. */
			if (part == 0)
				break;
			wire_result += part;
		} while (wait_all && (size_t)wire_result < buffer_capacity);
		if (wire_result < 0) {
			kern_free(buffer);
			result = socket_result(&reference, wire_result);
			return result;
		}

		/* Copies the data and the source address out. */
		if ((size_t)wire_result < buffer_capacity)
			copied = (size_t)wire_result;
		else
			copied = buffer_capacity;
		if (copied != 0)
			error = copyout(buffer, (uintptr_t)request.data, copied);
		else
			error = 0;
		if (error == 0 && request.name_capacity != 0) {
			if (request.name_capacity < name_length)
				amount = request.name_capacity;
			else
				amount = name_length;
			if (amount != 0)
				error = copyout(&address, (uintptr_t)request.name,
				    amount);
		}

		/* Reports what was received, and whether it had to be truncated. */
		if ((request.flags & MSG_TRUNC) != 0)
			request.data_length = (uint64_t)wire_result;
		else
			request.data_length = (uint64_t)copied;
		request.name_length = name_length;
		request.descriptor_count = 0;
		if ((size_t)wire_result > copied)
			request.output_flags = MSG_TRUNC;
		else
			request.output_flags = 0;

		/* The hop limit the datagram came with, when its socket kept it. */
		if (info.hop_limit >= 0) {
			request.hop_limit = (uint32_t)info.hop_limit;
			request.output_flags |= RECVMSG_HOP_LIMIT;
		}

		/*
		 * Its Type of Service byte or traffic class, and the time it was
		 * queued, when its socket kept them and the request has room.
		 */
		if (request_size == sizeof(request)) {
			if (info.traffic_class_version == 4) {
				request.traffic_class = (uint32_t)info.traffic_class;
				request.output_flags |= RECVMSG_TOS;
			} else if (info.traffic_class_version == 6) {
				request.traffic_class = (uint32_t)info.traffic_class;
				request.output_flags |= RECVMSG_TCLASS;
			}

			if (info.time_known) {
				request.timestamp_seconds = info.seconds;
				request.timestamp_nanoseconds = (int64_t)info.nanoseconds;
				request.output_flags |= RECVMSG_TIMESTAMP;
			}
		}

		/* The request with what was received. */
		if (error == 0)
			error = copyout(&request, args[1], request_size);
		kern_free(buffer);
		if (error != 0)
			result = -error;
		else
			result = (ssize_t)request.data_length;
		result = socket_result(&reference, result);
		return result;
	}

	/* Begins an AF_UNIX receive transaction that may carry descriptors. */
	kern_memset(&transaction, 0, sizeof(transaction));
	kern_memset(&reservation, 0, sizeof(reservation));
	if (buffer_capacity != 0)
		data = buffer;
	else
		data = "";
	result = unix_socket_receive_begin(reference.socket, data,
	    buffer_capacity,
	    (int)socket_file_effective_flags(&reference,
	    (int)request.flags & ~(MSG_CMSG_CLOEXEC | MSG_CMSG_CLOFORK)),
	    address_argument, name_length_argument,
	    request.descriptor_capacity, &transaction);
	if (result < 0) {
		kern_free(buffer);
		result = socket_result(&reference, result);
		return result;
	}

	/* Reserves a descriptor for every file the message carries. */
	file_count = transaction.file_count;
	truncated = transaction.control_truncated;
	if (transaction.active) {
		descriptor_flags = 0;
		if ((request.flags & MSG_CMSG_CLOEXEC) != 0)
			descriptor_flags |= FILEDESC_CLOEXEC;
		if ((request.flags & MSG_CMSG_CLOFORK) != 0)
			descriptor_flags |= FILEDESC_CLOFORK;
		error = filedesc_reserve_many(process->fd, file_count,
		    descriptor_flags, &reservation);
		if (error != 0) {
			unix_socket_receive_abort(&transaction);
			kern_free(buffer);
			result = socket_result(&reference, -error);
			return result;
		}

		for (index = 0; index < file_count; index++)
			descriptors[index] = reservation.slots[index];
	}

	/* Copies the data, the source address, and the descriptors out. */
	if (transaction.copied != 0)
		error = copyout(buffer, (uintptr_t)request.data,
		    transaction.copied);
	else
		error = 0;
	if (error == 0 && request.name_capacity != 0) {
		if (request.name_capacity < name_length)
			name_copied = request.name_capacity;
		else
			name_copied = name_length;
		if (name_copied != 0)
			error = copyout(&address, (uintptr_t)request.name, name_copied);
	}

	/* Reports the descriptors, the address, and the truncation flags. */
	if (error == 0 && file_count != 0)
		error = copyout(descriptors, (uintptr_t)request.descriptors,
		    file_count * sizeof(descriptors[0]));
	request.data_length = (uint64_t)result;
	request.name_length = name_length;
	request.descriptor_count = file_count;
	output_flags = 0;
	if (truncated)
		output_flags |= MSG_CTRUNC;
	if (transaction.data_truncated)
		output_flags |= MSG_TRUNC;
	request.output_flags = output_flags;
	if (error == 0)
		error = copyout(&request, args[1], request_size);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		unix_socket_receive_abort(&transaction);
		kern_free(buffer);
		result = socket_result(&reference, -error);
		return result;
	}

	/* Publishes the descriptors and commits or peeks the transaction. */
	if (transaction.active) {
		/* Reserved numbers become live only after every user copy has succeeded. */
		error = filedesc_commit_objects(&reservation, transaction.objects, descriptors);
		if (error != 0) {
			filedesc_abort_reserved(&reservation);
			unix_socket_receive_abort(&transaction);
			kern_free(buffer);
			result = socket_result(&reference, -error);
			return result;
		}

		/* The descriptor table owns these references after publication. */
		for (index = 0; index < transaction.file_count; index++)
			fd_object_clear(&transaction.objects[index]);

		/* Only non-peeking receive consumes the queued originals after fd publication. */
		if ((request.flags & MSG_PEEK) != 0)
			unix_socket_receive_abort(&transaction);
		else
			unix_socket_receive_commit(&transaction);
	}

	kern_free(buffer);
	result = socket_result(&reference, result);
	return result;
}

/* Handles shutdown(2). */
static intptr_t
sys_shutdown_call(
	const uintptr_t args[6])
{
	struct socket_file_ref reference;
	struct socket *socket;
	intptr_t result;
	int error;

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;
	socket = reference.socket;
	if (socket->ops == NULL || socket->ops->shutdown == NULL) {
		result = socket_result(&reference, -EOPNOTSUPP);
		return result;
	}

	/* Shuts the named directions down and reports the outcome. */
	error = socket->ops->shutdown(socket, (int)args[1]);
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles getsockname(2) and getpeername(2). */
static intptr_t
sys_socket_name_call(
	const uintptr_t args[6],
	int peer)
{
	struct socket_file_ref reference;
	struct socket *socket;
	struct sockaddr_storage address;
	socklen_t length;
	intptr_t result;
	int error;

	length = sizeof(address);

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Rejects a request that names no output pair. */
	socket = reference.socket;
	if (args[1] == 0 || args[2] == 0) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	/* Asks the protocol for the requested end of the connection. */
	kern_memset(&address, 0, sizeof(address));
	if (peer) {
		if (socket->ops == NULL || socket->ops->getpeername == NULL) {
			result = socket_result(&reference, -EOPNOTSUPP);
			return result;
		}

		/* Asks the protocol for the requested end of the connection. */
		error = socket->ops->getpeername(socket,
		    (struct sockaddr *)&address, &length);
	} else {
		if (socket->ops == NULL || socket->ops->getsockname == NULL) {
			result = socket_result(&reference, -EOPNOTSUPP);
			return result;
		}

		error = socket->ops->getsockname(socket,
		    (struct sockaddr *)&address, &length);
	}

	/* Copies the address out and reports the outcome. */
	if (error == 0)
		error = copy_sockaddr_out(args[1], args[2], &address, length);
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles setsockopt(2). */
static intptr_t
sys_setsockopt_call(
	const uintptr_t args[6])
{
	struct socket_file_ref reference;
	struct socket *socket;
	uint8_t value[SYSCALL_SOCKET_OPTION_MAX];
	intptr_t result;
	int error;

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Rejects a value the option storage cannot hold. */
	socket = reference.socket;
	if (args[4] > sizeof(value) || (args[4] != 0 && args[3] == 0)) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	/* The common layer handles generic options; the protocol handles the rest. */
	if (args[4] == 0)
		error = 0;
	else
		error = copyin(args[3], value, (size_t)args[4]);
	if (error == 0)
		error = socket_setsockopt_common(socket, (int)args[1],
		    (int)args[2], value, (socklen_t)args[4]);
	if (error == ENOPROTOOPT && socket->ops != NULL &&
	    socket->ops->setsockopt != NULL)
		error = socket->ops->setsockopt(socket, (int)args[1],
		    (int)args[2], value, (socklen_t)args[4]);
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/* Handles getsockopt(2). */
static intptr_t
sys_getsockopt_call(
	const uintptr_t args[6])
{
	struct socket_file_ref reference;
	struct socket *socket;
	uint8_t value[SYSCALL_SOCKET_OPTION_MAX];
	socklen_t length;
	intptr_t result;
	int error;

	/* Resolves the descriptor to a socket. */
	error = descriptor_socket(current_process(), (int)args[0], &reference);
	if (error != 0)
		return -error;

	/* Rejects a request that names no value or no length. */
	socket = reference.socket;
	if (args[3] == 0 || args[4] == 0) {
		result = socket_result(&reference, -EINVAL);
		return result;
	}

	/* Clamps the read to the room the caller set aside. */
	error = copyin(args[4], &length, sizeof(length));
	if (error != 0) {
		result = socket_result(&reference, -error);
		return result;
	}

	if (length > sizeof(value))
		length = sizeof(value);

	/* The common layer handles generic options; the protocol handles the rest. */
	error = socket_getsockopt_common(socket, (int)args[1], (int)args[2],
	    value, &length);
	if (error == ENOPROTOOPT && socket->ops != NULL &&
	    socket->ops->getsockopt != NULL)
		error = socket->ops->getsockopt(socket, (int)args[1],
		    (int)args[2], value, &length);
	if (error == 0)
		error = copyout(value, args[3], length);
	if (error == 0)
		error = copyout(&length, args[4], sizeof(length));
	if (error != 0)
		result = -error;
	else
		result = 0;
	result = socket_result(&reference, result);
	return result;
}

/*
 * Gives back the root a lookup context made by syscall_context_at() holds.
 *
 * Only a context made for a descriptor (held is its directory's file) has
 * one; the process's own context is left alone.  The caller closes held
 * after this, once nothing looks a path up through the context.
 */
static void
syscall_context_release(
	struct cwdinfo *temporary,
	struct file *held)
{
	/* The process's context holds nothing of the call's. */
	if (held == NULL)
		return;

	/* The root reference the copy took. */
	path_release(&temporary->root);
}

/* Resolves a dirfd into a lookup context, holding the directory file. */
static int
syscall_context_at(
	struct process *process,
	int dirfd,
	struct cwdinfo *temporary,
	struct cwdinfo **context,
	struct file **held)
{
	struct cwdinfo *source;
	unsigned long irq;

	if (process == NULL || temporary == NULL || context == NULL || held == NULL)
		return EINVAL;
	*held = NULL;
	if (dirfd == AT_FDCWD) {
		*context = process->cwdi;
		return 0;
	}

	/* A descriptor context copies the cwdinfo with the directory as cwd. */
	*held = filedesc_get_ref(process->fd, dirfd);
	if (*held == NULL)
		return EBADF;
	if ((*held)->f_inode == NULL || (*held)->f_inode->i_type != INODE_DIR) {
		(void)file_close(*held);
		*held = NULL;
		return ENOTDIR;
	}

	/*
	 * The copy has a lock of its own, never the process's lock as it
	 * happened to be: a copy made while another thread of the process
	 * held that lock would start out held, and the first lookup through
	 * the copy would spin on it for good with interrupts off.  The root
	 * is taken with a reference under the process's lock (another thread
	 * may chroot meanwhile), which syscall_context_release() gives back;
	 * the directory is the held file's, which its reference keeps.  The
	 * copy lives on the caller's stack and is not a dynamically owned
	 * record (it does not carry CWDINFO_DYNAMIC).
	 */
	source = process->cwdi;
	kern_memset(temporary, 0, sizeof(*temporary));
	refcount_init(&temporary->refs, 1);
	spin_init(&temporary->lock, LOCK_RANK_PROCESS, "cwdinfo");
	path_init(&temporary->root);
	irq = spin_lock_irqsave(&source->lock);

	path_set(&temporary->root, source->root.p_mount, source->root.p_inode);

	spin_unlock_irqrestore(&source->lock, irq);

	temporary->cwd = (*held)->f_path;

	/*
	 * A directory opened to search is searched without a permission check
	 * where a walk begins; the walk checks every directory it enters.
	 */
	if ((file_status_flags_get(*held) & O_ACCMODE) == O_SEARCH)
		temporary->flags |= CWDINFO_SEARCH_GRANTED;

	*context = temporary;
	return 0;
}

/* Handles open(2) and openat(2). */
static intptr_t
sys_open_call(
	const uintptr_t args[6],
	int at)
{
	struct process *process;
	struct ucred *credential;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *file;
	struct file *held;
	struct file *files[1];
	struct filedesc_reservation reservation;
	char *path;
	uintptr_t path_address;
	int flags;
	mode_t mode;
	int dirfd;
	unsigned descriptor_flags;
	int descriptor;
	int error;

	/* Reads the arguments from where this entry point puts them. */
	process = current_process();
	if (at) {
		path_address = args[1];
		flags = (int)args[2];
		mode = (mode_t)args[3];
		dirfd = (int)args[0];
	} else {
		path_address = args[0];
		flags = (int)args[1];
		mode = (mode_t)args[2];
		dirfd = AT_FDCWD;
	}

	if (process == NULL || process->fd == NULL || process->cwdi == NULL)
		return -EINVAL;
	credential = cred_process_ref(process);
	if (credential == NULL)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	path = kern_path_buffer_get();
	if (path == NULL) {
		cred_release(credential);
		return -ENOMEM;
	}

	/* Reserves the descriptor before opening, then opens with the caller's credential. */
	kern_memset(&reservation, 0, sizeof(reservation));
	error = copyinstr(path_address, path, KERN_PATH_BUFFER_BYTES, NULL);
	held = NULL;
	if (error == 0 && path[0] == '/')
		context = process->cwdi;
	else if (error == 0)
		error = syscall_context_at(process, dirfd, &temporary, &context,
		    &held);
	if (error == 0) {
		descriptor_flags = 0;
		if ((flags & O_CLOEXEC) != 0)
			descriptor_flags |= FILEDESC_CLOEXEC;
		if ((flags & O_CLOFORK) != 0)
			descriptor_flags |= FILEDESC_CLOFORK;
		error = filedesc_reserve_many(process->fd, 1, descriptor_flags,
		    &reservation);
	}

	/* Opens the file with the caller's credentials and mask applied. */
	if (error == 0)
		error = file_openat_cred(context, credential, path,
		    flags & ~(O_CLOEXEC | O_CLOFORK | O_ASYNC),
		    (mode & 07777U) & ~process->umask,
		    &file);

	/* Gives the buffer back. */
	kern_path_buffer_put(path);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);
	cred_release(credential);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		return -error;
	}

	/* Commits the open file to the reserved descriptor. */
	files[0] = file;
	error = filedesc_commit_reserved(&reservation, files, &descriptor);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		(void)file_close(file);
		return -error;
	}

	return descriptor;
}

/* Handles close(2). */
static intptr_t
sys_close_call(
	const uintptr_t args[6])
{
	struct process *process;
	int error;

	/* Closes the descriptor the caller named. */
	process = current_process();
	if (process == NULL || process->fd == NULL)
		error = EBADF;
	else
		error = filedesc_close(process->fd, (int)args[0]);

	/* Reports the outcome of the close. */
	if (error != 0)
		return -error;
	return 0;
}

/*
 * Tells whether a transfer of a file borrows its bounce from the shared I/O
 * pool: a regular file or a block device, whose transfer waits for a disk
 * at most, never for another process the way a pipe, a socket or a
 * terminal can.
 */
static int
syscall_io_pooled(
	struct file *file)
{
	/* A file with no inode is neither a regular file nor a disk. */
	if (file->f_inode == NULL)
		return 0;

	/* A regular file waits for a disk at most. */
	if (file->f_inode->i_type == INODE_REG)
		return 1;

	/* A block device waits for a disk at most. */
	if (file->f_inode->i_type == INODE_BLOCK)
		return 1;

	/* Reports that the transfer may wait for another process. */
	return 0;
}

/*
 * Picks the bounce buffer of one transfer.
 *
 * A short transfer uses the caller's stack buffer.  A transfer of a regular
 * file or a block device longer than one pool batch first gets a heap buffer
 * of up to SYSCALL_LARGE_CHUNK, so the disk sees long requests.
 * Otherwise a regular file or a block device borrows shared scratch without
 * allocation or waiting.  A pipe, socket or other device gets a heap buffer of up to
 * SYSCALL_STREAM_CHUNK: it may block while it holds it, so it does not take
 * from the shared pool, and a read of it ends after one backend transfer, so
 * a stack-sized buffer would cut every read to SYSCALL_IO_CHUNK bytes.  Any
 * buffer it cannot get falls back to the next choice and at last to the
 * stack one.  A capacity above KERN_IO_BATCH_MAX names a large heap buffer.
 */
static uint8_t *
syscall_io_buffer(struct file *file, size_t length, uint8_t *fallback,
	size_t *capacity)
{
	uint8_t *buffer;
	size_t size;
	int large;
	int pooled;

	*capacity = SYSCALL_IO_CHUNK;
	if (length <= SYSCALL_IO_CHUNK)
		return fallback;

	/* A long transfer of a file or a disk tries one large heap buffer first. */
	large = 0;
	if (file->f_inode != NULL && length > KERN_IO_BATCH_MAX) {
		if (file->f_inode->i_type == INODE_REG)
			large = 1;
		else if (file->f_inode->i_type == INODE_BLOCK)
			large = 1;
	}
	if (large) {
		size = length < SYSCALL_LARGE_CHUNK ? length : SYSCALL_LARGE_CHUNK;
		buffer = kern_malloc(size);
		if (buffer != NULL) {
			*capacity = size;
			return buffer;
		}
	}

	/* A file that waits for a disk at most borrows shared scratch. */
	pooled = syscall_io_pooled(file);
	if (pooled) {
		buffer = io_pool_borrow(length, capacity);
		if (buffer == NULL)
			return fallback;
		return buffer;
	}
	size = length < SYSCALL_STREAM_CHUNK ? length : SYSCALL_STREAM_CHUNK;
	buffer = kern_malloc(size);
	if (buffer == NULL)
		return fallback;
	*capacity = size;
	return buffer;
}

/*
 * Gives back a bounce buffer syscall_io_buffer() picked for the same file,
 * with the capacity it reported.
 */
static void
syscall_io_buffer_release(struct file *file, uint8_t *buffer,
	uint8_t *fallback, size_t capacity)
{
	int pooled;

	if (buffer == fallback)
		return;

	/* A large heap buffer goes back to the heap whatever the file is. */
	if (capacity > KERN_IO_BATCH_MAX) {
		kern_free(buffer);
		return;
	}

	/* A pooled transfer returns its scratch to the pool; any other frees its heap buffer. */
	pooled = syscall_io_pooled(file);
	if (pooled)
		io_pool_release(buffer);
	else
		kern_free(buffer);
}

/*
 * Reports whether a write whose pages could not be pinned, for want of
 * memory, may go through the reserved records: a regular file that moves its
 * data through the cache.  A pipe, a socket or a device keeps the failure,
 * as does a direct file.  So does a file that backs a loop device or a swap
 * area: a fault of the caller's memory read through that device would wait
 * for the write to end.
 */
static int
syscall_takes_reserved(
	struct file *file)
{
	if (file->f_inode == NULL || file->f_inode->i_type != INODE_REG)
		return 0;
	if (file_io_direct(file))
		return 0;
	if (file->f_backing_claim != NULL ||
	    (file->f_inode->i_flags & (INODE_LOOPFILE | INODE_SWAPFILE)) != 0)
		return 0;
	return 1;
}

/*
 * Writes a regular file's data whose pages could not be pinned with records
 * from the heap: in pieces of SYSCALL_RESERVED_PIECE bytes, each pinned in
 * the reserved records before its transaction begins, so that no fault on
 * the caller's memory happens while the file's I/O lock is held (the fault of
 * a mapping of the file itself would take it again), then copied, written
 * and released.  A call no longer than a piece is one transaction, as it is
 * with memory; a longer one lets other writers of the file in between its
 * pieces.  The shared position stays held from the first piece to the last,
 * and a synchronous file is synced once at the end.
 *
 * Holding the reserved records, a write waits for nothing that waits for
 * them: a fault reads the file, the disk or the swap inside the kernel,
 * which pins through no syscall.
 *
 * Returns the bytes written, or a negative errno when none were.
 */
static intptr_t
syscall_write_reserved(
	struct process *process,
	struct file *file,
	const struct syscall_iovec *vectors,
	int count,
	enum file_io_kind kind,
	off_t offset,
	const struct ucred *credential,
	uint8_t *buffer,
	size_t capacity)
{
	struct file_io io;
	size_t done;
	size_t at;
	size_t size;
	size_t bytes;
	size_t used;
	intptr_t total;
	intptr_t result;
	intptr_t piece;
	int element;
	int next;
	int pinned;
	int stop;
	int error;
	int begun;

	total = 0;
	result = 0;
	element = 0;
	done = 0;
	stop = 0;

	/* Keeps the shared position from the first piece to the last. */
	if (kind == FILE_IO_WRITE)
		mutex_lock(&file->f_lock);
	while (!stop && element < count) {
		if (done == (size_t)vectors[element].length) {
			element++;
			done = 0;
			continue;
		}

		/* Pins the next piece, over as many elements as it reaches. */
		mutex_lock(&syscall_reserved_lock);
		pinned = 0;
		used = 0;
		bytes = 0;
		error = 0;
		next = element;
		at = done;
		while (next < count && bytes < SYSCALL_RESERVED_PIECE) {
			size = (size_t)vectors[next].length - at;
			if (size > SYSCALL_RESERVED_PIECE - bytes)
				size = SYSCALL_RESERVED_PIECE - bytes;
			if (size != 0) {
				error = uaccess_pin_records((uintptr_t)vectors[next].base + at,
				    size, HAL_SPACE_READ, syscall_reserved_records + used,
				    SYSCALL_RESERVED_RECORDS - used, &syscall_reserved_pins[pinned]);
				if (error != 0)
					break;
				used += syscall_reserved_pins[pinned].page_count;
				pinned++;
				bytes += size;
				at += size;
			}
			if (at == (size_t)vectors[next].length) {
				next++;
				at = 0;
			}
		}

		/* Writes it in a transaction of its own. */
		piece = 0;
		begun = 0;
		if (pinned != 0) {
			if (kind == FILE_IO_WRITE)
				begun = file_io_begin_held(file, credential, &io);
			else
				begun = file_io_begin_cred(file, kind, offset + total, 0, credential, &io);
			if (begun == 0) {
				file_io_set_growth_limit(&io,
				    resource_limit_current(process, RLIMIT_FSIZE));
				io.synchronous = 0;
				stop = syscall_write_pinned(&io, syscall_reserved_pins, pinned, buffer, capacity, &piece);
				piece = file_io_complete(&io, piece);
			} else {
				piece = -begun;
			}
		}
		while (pinned != 0) {
			pinned--;
			uaccess_unpin(&syscall_reserved_pins[pinned]);
		}
		mutex_unlock(&syscall_reserved_lock);

		/* A failure with nothing written is the call's answer. */
		if (piece < 0) {
			result = piece;
			break;
		}
		total += piece;

		/* A later page that is not there ends the call after what came before it. */
		if (error != 0) {
			result = -error;
			break;
		}
		element = next;
		done = at;
		if (!stop && element < count && curthread != NULL &&
		    signal_terminating_pending(curthread))
			break;
	}
	if (kind == FILE_IO_WRITE)
		mutex_unlock(&file->f_lock);

	/* A synchronous file is synced once, over every piece. */
	if (total > 0 && (file_status_flags_get(file) & (O_SYNC | O_DSYNC)) != 0) {
		error = file_fsync(file);
		if (error != 0)
			return -error;
	}
	if (total > 0)
		return total;
	return result;
}

/*
 * Writes the pinned segments of one piece through the transaction, adding
 * the bytes to *written; a failure with none written goes there as a
 * negative errno.  Returns nonzero when the call ends here: a failure, a
 * size limit, a short write or a terminating signal.
 */
static int
syscall_write_pinned(
	struct file_io *io,
	const struct uaccess_pin *pins,
	int count,
	uint8_t *buffer,
	size_t capacity,
	intptr_t *written)
{
	size_t done;
	size_t chunk;
	ssize_t result;
	int limited;
	int error;
	int i;

	for (i = 0; i < count; i++) {
		for (done = 0; done < pins[i].size; done += chunk) {
			chunk = pins[i].size - done;
			if (chunk > capacity)
				chunk = capacity;
			error = copyin_pinned(&pins[i], done, buffer, chunk);
			if (error != 0) {
				if (*written == 0)
					*written = -error;
				return 1;
			}

			/* Writes one chunk, signalling the caller if a limit stopped it. */
			io_stats_record(IO_SYSCALL_WRITE, chunk);
			result = file_io_transfer(io, buffer, chunk);
			limited = file_io_take_growth_limit_hit(io);
			if (limited)
				(void)signal_send_thread(curthread, SIGXFSZ);
			if (result < 0) {
				if (*written == 0)
					*written = result;
				return 1;
			}
			*written += result;
			if (limited || (size_t)result < chunk)
				return 1;
			if ((done + chunk < pins[i].size || i + 1 < count) &&
			    curthread != NULL && signal_terminating_pending(curthread))
				return 1;
		}
	}
	return 0;
}

/* Reports whether a mount belongs to an external filesystem type. */
static int
syscall_mount_is_external(
	const struct mount *mountp)
{
	/* Rejects a missing mount or filesystem type. */
	if (mountp == NULL || mountp->m_type == NULL)
		return 0;

	/* External filesystems carry FILESYSTEM_EXTERNAL on their type. */
	if ((mountp->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return 1;

	/* Any other mount runs inside the kernel. */
	return 0;
}

/* Reports whether a file needs preparation or inner-file entry before I/O. */
static int
syscall_file_needs_content_enter(
	const struct file *file)
{
	/* Delegated handles and prepared files enter content before pinning. */
	if (file->f_inner != NULL)
		return 1;
	if (file->f_ops != NULL && file->f_ops->prepare != NULL)
		return 1;

	/* Ordinary files move bytes directly without preparation or splitting. */
	return 0;
}

/* Performs one unsplit read transfer on a ready file handle. */
static SYSCALL_EXT intptr_t
syscall_read_once(
	struct file *file,
	uintptr_t address,
	size_t length,
	int *stop_out)
{
	struct file_io io;
	struct uaccess_pin pin;
	uint8_t small_buffer[SYSCALL_IO_CHUNK];
	uint8_t *buffer = small_buffer;
	size_t capacity = sizeof(small_buffer);
	size_t done;
	intptr_t result;
	int error;
	int direct;
	int from_socket;
	size_t chunk;
	ssize_t count;

	done = 0;
	*stop_out = 0;

	/* Stream sockets pin only the queued pages after checking the bounded range. */
	from_socket = socket_file_takes_user_reads(file);
	if (length != 0 && from_socket) {
		if (length > SYSCALL_SOCKET_BUFFER_MAX)
			chunk = SYSCALL_SOCKET_BUFFER_MAX;
		else
			chunk = length;
		error = user_range_check(address, chunk, HAL_SPACE_WRITE);
		if (error != 0)
			return -error;

		error = file_io_begin(file, FILE_IO_READ, 0, 0, &io);
		if (error != 0)
			return -error;

		io_stats_record(IO_SYSCALL_READ, chunk);
		result = socket_file_read_user(file, address, chunk);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		result = file_io_complete(&io, result);
		if (result < 0)
			return result;

		/* Succeeded: reports the bytes transferred. */
		return result;
	}

	/* Pins the user buffer before taking any file lock. */
	error = uaccess_pin(address, length, HAL_SPACE_WRITE, &pin);
	if (error != 0)
		return -error;

	/* Takes a staging buffer, unless the data goes straight to the pages, and opens the transfer. */
	direct = file_io_direct(file);
	if (!direct)
		buffer = syscall_io_buffer(file, length, small_buffer, &capacity);
	error = file_io_begin(file, FILE_IO_READ, 0, 0, &io);
	if (error != 0) {
		syscall_io_buffer_release(file, buffer, small_buffer, capacity);
		uaccess_unpin(&pin);
		return -error;
	}

	/* A file without a cache moves the whole request between its device and the pages. */
	if (direct) {
		io_stats_record(IO_SYSCALL_READ, length);
		result = file_io_transfer_pinned(&io, &pin, 0, length);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		goto out;
	}

	/* Copies one chunk at a time until the request or the data runs out. */
	while (done < length) {
		if (length - done > capacity)
			chunk = capacity;
		else
			chunk = length - done;
		io_stats_record(IO_SYSCALL_READ, chunk);
		count = file_io_transfer(&io, buffer, chunk);
		if (count < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = count;
			*stop_out = 1;
			goto out;
		}

		/* Stops at end of file, and copies each chunk out through the pin. */
		if (count == 0) {
			*stop_out = 1;
			break;
		}

		error = copyout_pinned(&pin, done, buffer, (size_t)count);
		if (error != 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -error;
			*stop_out = 1;
			goto out;
		}

		done += (size_t)count;
		if ((size_t)count < chunk) {
			*stop_out = 1;
			break;
		}

		/*
		 * A stream/device read completes after the first successful
		 * backend transfer.  Re-entering it merely because the syscall
		 * bounce buffer was filled can turn an available short read
		 * into a second block.  A device whose reads never wait is
		 * read on, until a signal arrives, so that a long request is
		 * filled as it is on other systems.
		 */
		if (file->f_inode == NULL ||
		    (file->f_inode->i_type != INODE_REG &&
		     file->f_inode->i_type != INODE_BLOCK &&
		     !cdev_file_read_never_waits(file))) {
			*stop_out = 1;
			break;
		}

		if (curthread != NULL && signal_pending_unblocked(curthread)) {
			*stop_out = 1;
			break;
		}
	}

	/* Closes the transfer and releases everything it held. */
	result = (intptr_t)done;
out:
	result = file_io_complete(&io, result);
	syscall_io_buffer_release(file, buffer, small_buffer, capacity);
	uaccess_unpin(&pin);
	return result;
}

/* Prepares and transfers read(2) on a prepared or delegated file, consuming outer. */
static SYSCALL_EXT intptr_t
syscall_read_prepared(
	struct file *outer,
	uintptr_t address,
	size_t length)
{
	struct file *content;
	size_t done;
	size_t piece;
	unsigned attempt;
	int split;
	int has_keeper;
	int stop;
	int error;
	intptr_t piece_result;
	intptr_t result;

	/* Checks read access on the outer handle before any prepare or pin. */
	if (!file_access_readable(file_status_flags_get(outer))) {
		(void)file_close(outer);
		return -EBADF;
	}

	/* Directories cannot be read as byte streams. */
	if (outer->f_inode != NULL && outer->f_inode->i_type == INODE_DIR) {
		(void)file_close(outer);
		return -EISDIR;
	}

	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	do {
		if (done > UINTPTR_MAX - address) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFAULT;
			break;
		}

		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;

		/* Prepares before pinning and retries keeper EAGAIN up to the cap. */
		piece_result = 0;
		stop = 0;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, FILE_PREPARE_READ,
						   (off_t)-1, piece);
			if (error != 0) {
				if (error == EAGAIN)
					error = EIO;
				(void)file_close(content);
				piece_result = -error;
				break;
			}

			has_keeper = content->f_keeper != NULL;
			stop = 0;
			piece_result = syscall_read_once(content,
							 address + done,
							 piece,
							 &stop);
			(void)file_close(content);
			if (piece_result != -EAGAIN || !has_keeper)
				break;
		}

		/* Exhausted keeper retries report EIO. */
		if (attempt == SYSCALL_PREPARE_EAGAIN_ATTEMPTS &&
		    piece_result == -EAGAIN)
			piece_result = -EIO;
		if (piece_result < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = piece_result;
			break;
		}

		done += (size_t)piece_result;
		result = (intptr_t)done;
		if (stop || (size_t)piece_result < piece)
			break;
		if (done < length && curthread != NULL &&
		    signal_pending_unblocked(curthread))
			break;
	} while (done < length);

	(void)file_close(outer);
	return result;
}

/* Handles read(2) through a bounce buffer. */
static SYSCALL_EXT intptr_t
sys_read_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	size_t length;
	intptr_t result;
	int stop;

	process = current_process();
	length = (size_t)args[2];

	/* Resolves the open file once from the descriptor table. */
	if (process == NULL)
		return -EBADF;
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/* Prepared or delegated files enter content before pinning. */
	if (syscall_file_needs_content_enter(file))
		return syscall_read_prepared(file, args[1], length);

	/* Ordinary files transfer directly without splitting or retry. */
	result = syscall_read_once(file, args[1], length, &stop);
	(void)file_close(file);
	return result;
}

/* Performs one unsplit write transfer on a ready file handle. */
static SYSCALL_EXT intptr_t
syscall_write_once(
	struct process *process,
	struct file *file,
	uintptr_t address,
	size_t length,
	const struct ucred *cred,
	int *stop_out)
{
	struct file_io io;
	struct uaccess_pin pin;
	struct syscall_iovec vector;
	uint8_t small_buffer[SYSCALL_IO_CHUNK];
	uint8_t *buffer = small_buffer;
	size_t capacity = sizeof(small_buffer);
	size_t done;
	intptr_t result;
	int error;
	int direct;
	int to_socket;
	size_t chunk;
	int limited;
	ssize_t count;

	done = 0;
	*stop_out = 0;

	/* Pins the user buffer; without heap records, writes in reserved pieces. */
	error = uaccess_pin(address, length, HAL_SPACE_READ, &pin);
	if (error == ENOMEM && syscall_takes_reserved(file)) {
		vector.base = address;
		vector.length = length;
		buffer = syscall_io_buffer(file, length, small_buffer, &capacity);
		result = syscall_write_reserved(process, file, &vector, 1,
						FILE_IO_WRITE, 0, cred,
						buffer, capacity);
		syscall_io_buffer_release(file, buffer, small_buffer, capacity);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		return result;
	}

	if (error != 0)
		return -error;

	/*
	 * Takes a staging buffer, unless the data goes straight from the pages
	 * (a direct file, or a stream socket that copies from them into its
	 * own buffers), and opens the transfer.
	 */
	direct = file_io_direct(file);
	to_socket = socket_file_takes_pinned(file);
	if (!direct && !to_socket)
		buffer = syscall_io_buffer(file, length, small_buffer, &capacity);
	error = file_io_begin_cred(file, FILE_IO_WRITE, 0, 0, cred,
	    &io);
	if (error != 0) {
		syscall_io_buffer_release(file, buffer, small_buffer, capacity);
		uaccess_unpin(&pin);
		return -error;
	}

	file_io_set_growth_limit(&io,
	    resource_limit_current(process, RLIMIT_FSIZE));

	/* A file without a cache moves the whole request between the pages and its device. */
	if (direct) {
		io_stats_record(IO_SYSCALL_WRITE, length);
		result = file_io_transfer_pinned(&io, &pin, 0, length);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		goto out;
	}

	/* A stream socket takes the bytes from the pages itself. */
	if (to_socket) {
		io_stats_record(IO_SYSCALL_WRITE, length);
		result = socket_file_write_pinned(file, &pin, length);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		goto out;
	}

	/* Copies one chunk at a time; a hit size limit raises SIGXFSZ. */
	while (done < length) {
		if (length - done > capacity)
			chunk = capacity;
		else
			chunk = length - done;
		error = copyin_pinned(&pin, done, buffer, chunk);
		if (error != 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -error;
			*stop_out = 1;
			goto out;
		}

		/* Writes one chunk, signalling the caller if a limit stopped it. */
		io_stats_record(IO_SYSCALL_WRITE, chunk);
		count = file_io_transfer(&io, buffer, chunk);
		limited = file_io_take_growth_limit_hit(&io);
		if (limited)
			(void)signal_send_thread(curthread, SIGXFSZ);
		if (count < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = count;
			*stop_out = 1;
			goto out;
		}

		/* Stops on a limit, a short write, or a terminating signal. */
		done += (size_t)count;
		if (limited) {
			*stop_out = 1;
			break;
		}

		if ((size_t)count < chunk) {
			*stop_out = 1;
			break;
		}

		if (done < length && curthread != NULL &&
		    signal_terminating_pending(curthread)) {
			*stop_out = 1;
			break;
		}
	}

	/* Closes the transfer and releases everything it held. */
	result = (intptr_t)done;
out:
	result = file_io_complete(&io, result);
	syscall_io_buffer_release(file, buffer, small_buffer, capacity);
	uaccess_unpin(&pin);
	return result;
}

/* Prepares and transfers write(2) on a prepared or delegated file, consuming outer. */
static SYSCALL_EXT intptr_t
syscall_write_prepared(
	struct process *process,
	struct file *outer,
	uintptr_t address,
	size_t length,
	const struct ucred *cred)
{
	struct file *content;
	size_t done;
	size_t piece;
	unsigned attempt;
	int split;
	int has_keeper;
	int stop;
	int error;
	intptr_t piece_result;
	intptr_t result;

	/* Checks write access on the outer handle before any prepare or pin. */
	if (!file_access_writable(file_status_flags_get(outer))) {
		(void)file_close(outer);
		return -EBADF;
	}

	/* Directories cannot be written as byte streams. */
	if (outer->f_inode != NULL && outer->f_inode->i_type == INODE_DIR) {
		(void)file_close(outer);
		return -EISDIR;
	}

	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	do {
		if (done > UINTPTR_MAX - address) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFAULT;
			break;
		}

		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;

		/* Prepares before pinning and retries keeper EAGAIN up to the cap. */
		piece_result = 0;
		stop = 0;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, FILE_PREPARE_WRITE,
						   (off_t)-1, piece);
			if (error != 0) {
				if (error == EAGAIN)
					error = EIO;
				(void)file_close(content);
				piece_result = -error;
				break;
			}

			has_keeper = content->f_keeper != NULL;
			stop = 0;
			piece_result = syscall_write_once(process,
							  content,
							  address + done,
							  piece,
							  cred,
							  &stop);
			(void)file_close(content);
			if (piece_result != -EAGAIN || !has_keeper)
				break;
		}

		/* Exhausted keeper retries report EIO. */
		if (attempt == SYSCALL_PREPARE_EAGAIN_ATTEMPTS &&
		    piece_result == -EAGAIN)
			piece_result = -EIO;
		if (piece_result < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = piece_result;
			break;
		}

		done += (size_t)piece_result;
		result = (intptr_t)done;
		if (stop || (size_t)piece_result < piece)
			break;
		if (done < length && curthread != NULL &&
		    signal_terminating_pending(curthread))
			break;
	} while (done < length);

	(void)file_close(outer);
	return result;
}

/* Handles write(2) through a bounce buffer. */
static SYSCALL_EXT intptr_t
sys_write_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	size_t length;
	intptr_t result;
	int stop;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	length = (size_t)args[2];

	/* Resolves the open file once from the descriptor table. */
	if (process == NULL)
		return -EBADF;
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/* Prepared or delegated files enter content before pinning. */
	if (syscall_file_needs_content_enter(file)) {
		return syscall_write_prepared(process, file, args[1], length,
					      cred);
	}

	/* Ordinary files transfer directly without splitting or retry. */
	result = syscall_write_once(process, file, args[1], length, cred,
				    &stop);
	(void)file_close(file);
	return result;
}

/* Handles lseek(2). */
static intptr_t
sys_lseek_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	off_t result;
	int error;

	process = current_process();
	if (process != NULL)
		file = filedesc_get_ref(process->fd, (int)args[0]);
	else
		file = NULL;

	if (file == NULL)
		return -EBADF;

	/* Resolves to the inner file without triggering any preparation. */
	error = file_content_enter(&file, FILE_PREPARE_NONE, 0, 0);
	if (error != 0) {
		(void)file_close(file);
		return -error;
	}

	result = file_seek(file, (off_t)args[1], (int)args[2]);
	(void)file_close(file);
	return result;
}

/*
 * Describes a pipe or socket that has no inode: its type, one link, the
 * caller's identity as owner, and a number that tells two such files apart.
 * Sizes and times are left zero, as POSIX leaves them unspecified.
 */
static int
pseudo_file_getattr(
	struct file *file,
	struct stat *status)
{
	const struct ucred *cred;

	kern_memset(status, 0, sizeof(*status));
	if (pipe_file_is_pipe(file))
		status->st_mode = S_IFIFO | 0600;
	else if (socket_from_file(file) != NULL)
		status->st_mode = S_IFSOCK | 0777;
	else
		return EINVAL;

	/* One link, a number that tells the files apart, and the caller as owner. */
	status->st_nlink = 1;
	status->st_ino = (ino_t)file->f_serial;
	status->st_blksize = 4096;
	cred = cred_current();
	if (cred != NULL) {
		status->st_uid = cred->euid;
		status->st_gid = cred->egid;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Describes what a descriptor of a process holds, for fstat and for stat
 * of a /dev/fd node.
 */
static int
descriptor_getattr(
	struct process *process,
	int descriptor,
	struct stat *status)
{
	struct file *file;
	int error;

	/* Kernel handles have no filesystem stat identity. */
	error = filedesc_get_file(process->fd, descriptor, &file);
	if (error != 0)
		return error;

	/*
	 * An anonymous pipe or a socket has no inode, but POSIX still
	 * describes it by its type; other files without an inode (kernel
	 * handles) have nothing to describe.
	 */
	if (file->f_inode == NULL)
		error = pseudo_file_getattr(file, status);
	else
		error = inode_getattr(file->f_inode, status);
	(void)file_close(file);

	/* Reports the outcome of the query. */
	return error;
}

/*
 * Writes the target that readlink and lstat show for a /dev/fd node.
 *
 * /dev/stdin and its two siblings point at fd/N, a link relative to /dev.
 * /dev/fd/N points at the path of the file that descriptor N holds when one
 * can be found, and otherwise describes the file by its kind and number the
 * way Linux does ("pipe:[12]"), which is a target no lookup resolves.
 */
static int
descriptor_link_target(
	struct process *process,
	const struct inode *alias,
	char *buffer,
	size_t capacity)
{
	struct file *file;
	struct stat status;
	const char *kind;
	mode_t format;
	int descriptor;
	int length;
	int error;

	/* The descriptor number is the node's minor. */
	descriptor = (int)(alias->i_rdev & 0xffffU);

	/* A standard name points at its number in /dev/fd. */
	if (alias->i_descriptor_alias == INODE_DESCRIPTOR_ALIAS_STANDARD) {
		length = kern_snprintf(buffer, capacity, "fd/%d", descriptor);
		if (length < 0 || (size_t)length >= capacity)
			return ERANGE;

		/* Succeeded: the buffer holds fd/N. */
		return 0;
	}

	/* Takes a reference to what the descriptor holds. */
	error = filedesc_get_file(process->fd, descriptor, &file);
	if (error != 0)
		return error;

	/* A file reached through a path is named by that path when possible. */
	error = ENOENT;
	if (file->f_inode != NULL && file->f_path.p_inode != NULL) {
		error = fs_path_of(process->cwdi, &file->f_path, buffer,
		    capacity);
	}

	/* Drops the reference; the path, if any, is in the buffer. */
	(void)file_close(file);

	/* Succeeded: the file has a path. */
	if (error == 0)
		return 0;

	/* Anything else is described by its kind and its number. */
	error = descriptor_getattr(process, descriptor, &status);
	if (error != 0)
		return error;

	/* Picks the word Linux uses for each kind of file. */
	format = status.st_mode & S_IFMT;
	if (format == S_IFIFO) {
		kind = "pipe";
	} else if (format == S_IFSOCK) {
		kind = "socket";
	} else {
		/* A file whose name could not be recovered, such as an unlinked one. */
		kind = "file";
	}

	/* Writes the description when it fits. */
	length = kern_snprintf(buffer, capacity, "%s:[%llu]", kind,
	    (unsigned long long)status.st_ino);
	if (length < 0 || (size_t)length >= capacity)
		return ERANGE;

	/* Succeeded: the buffer holds the description. */
	return 0;
}

/*
 * Describes a /dev/fd node itself, as lstat does not follow it.
 *
 * The node is a symbolic link: its size is the length of its target, and
 * its permission bits say how the descriptor was opened, as Linux shows
 * them.  The standard names are ordinary links, open to everyone.
 */
static int
descriptor_link_getattr(
	struct process *process,
	struct inode *alias,
	struct stat *status)
{
	struct file *file;
	char *target;
	size_t target_length;
	unsigned access;
	int descriptor;
	int error;
	const struct ucred *cred;

	/* Starts from the node's own identity and times. */
	error = inode_getattr(alias, status);
	if (error != 0)
		return error;

	/* Takes the buffer the target is rendered in. */
	target = kern_path_buffer_get();
	if (target == NULL)
		return ENOMEM;

	/* Measures the target the link shows. */
	error = descriptor_link_target(process, alias, target,
				       KERN_PATH_BUFFER_BYTES);
	if (error != 0) {
		kern_path_buffer_put(target);
		return error;
	}

	/* Measures the target and gives the buffer back. */
	target_length = kern_strlen(target);
	kern_path_buffer_put(target);

	/* The link is owned by the process that holds the descriptor. */
	status->st_size = (off_t)target_length;
	status->st_rdev = 0;
	status->st_nlink = 1;
	cred = cred_current();
	if (cred != NULL) {
		status->st_uid = cred->euid;
		status->st_gid = cred->egid;
	}

	/* A standard name is a plain link open to everyone. */
	if (alias->i_descriptor_alias == INODE_DESCRIPTOR_ALIAS_STANDARD) {
		status->st_mode = S_IFLNK | 0777U;
		return 0;
	}

	/* Samples how the descriptor was opened. */
	descriptor = (int)(alias->i_rdev & 0xffffU);
	error = filedesc_get_file(process->fd, descriptor, &file);
	if (error != 0)
		return error;

	/* Reads the access mode the descriptor was opened with. */
	access = file_status_flags_get(file) & O_ACCMODE;
	(void)file_close(file);

	/* The owner's bits: search always, read and write as opened. */
	status->st_mode = S_IFLNK | 0100U;
	if (file_access_readable(access))
		status->st_mode |= 0400U;
	if (file_access_writable(access))
		status->st_mode |= 0200U;

	/* Succeeded: status describes the link. */
	return 0;
}

/* Handles fstat(2). */
static intptr_t
sys_fstat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct stat status;
	int error;

	/* Without a process there is no descriptor namespace to query. */
	process = current_process();
	if (process == NULL)
		return -EBADF;

	/* The attributes of what the descriptor holds. */
	error = descriptor_getattr(process, (int)args[0], &status);
	if (error == 0)
		error = copyout(&status, args[1], sizeof(status));

	/* Reports the outcome of the query. */
	if (error != 0)
		return -error;
	return 0;
}

/* Maps an inode type to its dirent type code. */
static uint32_t
dirent_type(
	enum inode_type type)
{
	switch (type) {
	case INODE_REG:
		return KERN_DT_REG;
	case INODE_DIR:
		return KERN_DT_DIR;
	case INODE_BLOCK:
		return KERN_DT_BLK;
	case INODE_CHAR:
		return KERN_DT_CHR;
	case INODE_FIFO:
		return KERN_DT_FIFO;
	case INODE_SYMLINK:
		return KERN_DT_LNK;
	case INODE_SOCKET:
		return KERN_DT_SOCK;
	default:
		return KERN_DT_UNKNOWN;
	}
}

/*
 * Handles getdents(2): fills the buffer with as many whole records as it
 * holds, up to GETDENTS_RECORDS_MAX, and reports their bytes.  A buffer
 * of one record is read one entry per call, as before.
 */
static intptr_t
sys_getdents_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	struct getdents_output output;
	size_t limit;
	size_t count;
	unsigned attempt;
	int error;

	process = current_process();
	if (process != NULL)
		file = filedesc_get_ref(process->fd, (int)args[0]);
	else
		file = NULL;

	/* The buffer must hold one record. */
	if (file == NULL)
		return -EBADF;
	if (args[2] < sizeof(struct dirent_record)) {
		(void)file_close(file);
		return -EINVAL;
	}

	/* Counts the whole records the buffer holds, up to the cap. */
	limit = args[2] / sizeof(struct dirent_record);
	if (limit > GETDENTS_RECORDS_MAX)
		limit = GETDENTS_RECORDS_MAX;
	count = 0;

	/*
	 * Prepares the directory listing outside uaccess_pin when the
	 * filesystem provides a prepare hook, retrying EAGAIN up to the cap.
	 */
	if (file->f_ops != NULL && file->f_ops->prepare != NULL) {
		if (file->f_inode == NULL || file->f_inode->i_type != INODE_DIR) {
			(void)file_close(file);
			return -ENOTDIR;
		}

		if (!file_access_readable(file_status_flags_get(file))) {
			(void)file_close(file);
			return -EBADF;
		}

		if (file->f_ops->readdir == NULL) {
			(void)file_close(file);
			return -EOPNOTSUPP;
		}

		error = EAGAIN;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			error = file_prepare(file, FILE_PREPARE_READDIR, 0, 0);
			if (error != 0)
				break;
			error = uaccess_pin(args[1],
					    limit * sizeof(struct dirent_record),
					    HAL_SPACE_WRITE,
					    &output.pin);
			if (error != 0)
				break;
			error = file_readdir_many(file, getdents_emit, &output,
						  limit, &count);
			uaccess_unpin(&output.pin);
			if (error != EAGAIN)
				break;
		}

		if (error == EAGAIN)
			error = EIO;
		(void)file_close(file);
		if (error != 0)
			return -error;

		/* Succeeded: reports the bytes written into the caller buffer. */
		return (intptr_t)(count * sizeof(struct dirent_record));
	}

	error = uaccess_pin(args[1], limit * sizeof(struct dirent_record),
			    HAL_SPACE_WRITE, &output.pin);
	if (error != 0) {
		(void)file_close(file);
		return -error;
	}

	/* Reads the entries and copies each out as it comes. */
	error = file_readdir_many(file, getdents_emit, &output, limit, &count);
	uaccess_unpin(&output.pin);
	(void)file_close(file);
	if (error != 0)
		return -error;
	return (intptr_t)(count * sizeof(struct dirent_record));
}

/* Renders one directory entry as the record getdents(2) copies out. */
static int
getdents_emit(
	void *context,
	const struct dirent *entry,
	size_t index)
{
	struct getdents_output *output;
	int error;

	output = context;

	/* Renders the entry in the layout the caller expects and copies it out. */
	kern_memset(&output->record, 0, sizeof(output->record));
	output->record.d_ino = entry->d_ino;
	output->record.d_type = dirent_type(entry->d_type);
	kern_strncpy(output->record.d_name, entry->d_name,
		     sizeof(output->record.d_name) - 1U);
	error = copyout_pinned(&output->pin, index * sizeof(output->record),
			       &output->record, sizeof(output->record));

	return error;
}

/* Handles chdir(2). */
static intptr_t
sys_chdir_call(
	const uintptr_t args[6])
{
	struct process *process;
	char *path;
	int error;

	/* Refuses the call without a current directory to change. */
	process = current_process();
	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	path = kern_path_buffer_get();
	if (path == NULL)
		return -ENOMEM;

	/* Reads the path and walks to it. */
	error = copyinstr(args[0], path, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = fs_chdir(process->cwdi, path);

	/* Gives the buffer back. */
	kern_path_buffer_put(path);

	/* Reports the outcome of the walk. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles chroot(2). */
static intptr_t
sys_chroot_call(
	const uintptr_t args[6])
{
	struct process *process;
	char *path;
	int error;

	/* Refuses the call without a name space to narrow. */
	process = current_process();
	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	path = kern_path_buffer_get();
	if (path == NULL)
		return -ENOMEM;

	/* Reads the path and moves the root to it. */
	error = copyinstr(args[0], path, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = fs_chroot(process->cwdi, path);

	/* Gives the buffer back. */
	kern_path_buffer_put(path);

	/* Reports the outcome of the change. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles flock(2). */
static intptr_t
sys_flock_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	int error;

	/* Refuses the call without a process to own the descriptor. */
	process = current_process();
	if (process == NULL || process->fd == NULL)
		return -EINVAL;

	/* Typed lookup rejects a handle that describes no open file. */
	error = filedesc_get_file(process->fd, (int)args[0], &file);
	if (error != 0)
		return -error;

	/* Runs the whole-file lock against the open file description. */
	error = record_lock_flock(process, file, (int)args[1]);
	(void)file_close(file);

	/* Reports the outcome of the operation. */
	if (error != 0)
		return -error;
	return 0;
}

/*
 * Handles setproctitle(2).
 *
 * The title a process reports is kept beside the one exec gave it, so an
 * empty request puts the original back.  A process only ever renames
 * itself, so there is nobody else's title to protect.
 */
static intptr_t
sys_setproctitle_call(
	const uintptr_t args[6])
{
	struct process *process;
	char title[sizeof(process0.command)];
	size_t length;
	int error;

	/* Refuses the call without a process to rename. */
	process = current_process();
	if (process == NULL)
		return -EINVAL;

	/* An empty request restores the title the program started with. */
	length = (size_t)args[1];
	if (args[0] == 0 || length == 0U) {
		kern_memcpy(process->command, process->command_initial,
		    sizeof(process->command));
		return 0;
	}

	/* Rejects a title that does not fit rather than silently cutting it. */
	if (length >= sizeof(title))
		return -ENAMETOOLONG;

	/* Reads the title and publishes it. */
	error = copyin(args[0], title, length);
	if (error != 0)
		return -error;
	title[length] = '\0';
	kern_memcpy(process->command, title, length + 1U);
	return 0;
}

/* Handles getcwd(2). */
static intptr_t
sys_getcwd_call(
	const uintptr_t args[6])
{
	struct process *process;
	char *path;
	size_t length;
	int error;

	/* Refuses the call without a current directory to report. */
	process = current_process();
	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Takes the buffer the path is rendered in. */
	path = kern_path_buffer_get();
	if (path == NULL)
		return -ENOMEM;

	/* Renders the current directory as a path. */
	error = fs_getcwd(process->cwdi, path, KERN_PATH_BUFFER_BYTES);
	if (error != 0) {
		kern_path_buffer_put(path);
		return -error;
	}

	/* Rejects a buffer the path does not fit in. */
	length = kern_strlen(path) + 1U;
	if (length > args[1]) {
		kern_path_buffer_put(path);
		return -ERANGE;
	}

	/* Copies the path out and reports where it landed. */
	error = copyout(path, args[0], length);

	/* Gives the buffer back. */
	kern_path_buffer_put(path);
	if (error != 0)
		return -error;
	return (intptr_t)args[0];
}

/*
 * Converts mmap protection bits into HAL space protection.  Writable and
 * executable at once is refused unless jit says the protection is for a
 * just-in-time compiler's memory (MAP_JIT; mprotect(2) leaves the check to
 * the regions it changes).
 */
static int
vm_prot(
	int prot,
	int jit,
	uint32_t *result)
{
	uint32_t value;

	/* Rejects a protection this kernel does not define. */
	value = 0;
	if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC))
		return EINVAL;

	/* Refuses a mapping that is both writable and executable. */
	if (!jit && (prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC))
		return EACCES;

	/* Translates the protection into the space flags. */
	if (prot & PROT_READ)
		value |= HAL_SPACE_READ;
	if (prot & PROT_WRITE)
		value |= HAL_SPACE_WRITE;
	if (prot & PROT_EXEC)
		value |= HAL_SPACE_EXEC;
	*result = value;
	return 0;
}

/* Handles mmap(2). */
static intptr_t
sys_mmap_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	struct vm_device_mapping *device_mapping;
	int access_mode;
	int outer_flags;
	unsigned prepare_how;
	int device_placement;
	int placement;
	uintptr_t mapped;
	uint32_t prot;
	size_t data_size;
	int fixed;
	int shared;
	int error;
	size_t size;

	process = current_process();
	file = NULL;
	data_size = 0;

	/* Validates the flags, the length, and the alignment. */
	if (process == NULL || process->vmspace == NULL)
		return -EINVAL;
	if ((args[3] & (MAP_PRIVATE | MAP_SHARED)) != MAP_PRIVATE &&
	    (args[3] & (MAP_PRIVATE | MAP_SHARED)) != MAP_SHARED)
		return -EINVAL;
	/* MAP_FIXED replaces what is mapped in the range (POSIX). */
	/*
	 * MAP_NORESERVE asks for lazy commitment, which this kernel never
	 * grants: reservation is free and commitment is strict, so the flag
	 * is accepted and changes nothing.
	 */
	if ((args[3] & ~(MAP_PRIVATE | MAP_SHARED | MAP_ANONYMOUS |
	    MAP_FIXED | MAP_FIXED_NOREPLACE | MAP_NORESERVE | MAP_JIT)) != 0)
		return -EOPNOTSUPP;
	/* A just-in-time compiler's memory is anonymous and private (as on macOS). */
	if ((args[3] & MAP_JIT) != 0 &&
	    (args[3] & (MAP_ANONYMOUS | MAP_PRIVATE)) != (MAP_ANONYMOUS | MAP_PRIVATE))
		return -EINVAL;
	fixed = (args[3] & MAP_FIXED) != 0;
	if (fixed && (args[3] & MAP_FIXED_NOREPLACE) != 0)
		return -EINVAL;
	shared = (args[3] & MAP_SHARED) != 0;
	if (args[1] == 0 || args[1] > SIZE_MAX - SYSCALL_PAGE_MASK)
		return -EINVAL;
	if (args[0] != 0 && (args[0] & SYSCALL_PAGE_MASK) != 0)
		return -EINVAL;
	if ((args[3] & MAP_FIXED_NOREPLACE) != 0 && args[0] == 0)
		return -EINVAL;

	/* A file mapping needs a readable regular file and a bounded data size. */
	if ((args[3] & MAP_ANONYMOUS) != 0) {
		if ((int)args[4] != -1 || args[5] != 0)
			return -EINVAL;
	} else {
		if ((args[5] & SYSCALL_PAGE_MASK) != 0 || (off_t)args[5] < 0)
			return -EINVAL;

		/* Release-only handles expose no direct userspace mapping. */
		error = filedesc_get_file(process->fd, (int)args[4], &file);
		if (error != 0)
			return -error;

		/* Device mappings share a retained backend view, never a file cache. */
		if (file->f_inode != NULL &&
		    file->f_inode->i_type == INODE_CHAR) {
			/* A device that offers no view of itself cannot be mapped, whatever the request. */
			if (file->f_ops == NULL ||
			    file->f_ops->mmap == NULL ||
			    (file->f_ops == &cdev_file_ops &&
			     !cdev_file_can_map(file))) {
				(void)file_close(file);
				return -ENODEV;
			}

			/* Mapping authority cannot exceed the shared read/write rights of this original open. */
			access_mode = file_status_flags_get(file) & O_ACCMODE;
			if ((args[2] & PROT_EXEC) != 0 ||
			    !file_access_readable(access_mode) ||
			    (shared &&
			     (args[2] & PROT_WRITE) != 0 &&
			     !file_access_writable(access_mode))) {
				(void)file_close(file);
				return -EACCES;
			}

			/* A device view is shared with the device, so a private copy of it is not supported. */
			if (!shared) {
				(void)file_close(file);
				return -ENOTSUP;
			}

			/* Retains a temporary mapping reference before VM insertion. */
			device_mapping = NULL;
			size = (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK;
			error = vm_prot((int)args[2], 0, &prot);
			if (error == 0) {
				/* Acquires a resource hold before the VM can publish its physical view. */
				error = file->f_ops->mmap(
					file,
					(off_t)args[5],
					size,
					prot,
					&device_mapping);
			}

			/* A successful backend must transfer a real retained mapping reference. */
			if (error == 0 && device_mapping == NULL)
				error = EIO;

			/* MAP_FIXED places the mapping exactly in place of the range's, MAP_FIXED_NOREPLACE only on a free range. */
			device_placement = VM_DEVICE_PLACE_HINT;
			if (fixed)
				device_placement = VM_DEVICE_PLACE_FIXED;
			else if ((args[3] & MAP_FIXED_NOREPLACE) != 0)
				device_placement = VM_DEVICE_PLACE_NOREPLACE;

			/* Publishes shared device storage only after protection and backend acquisition succeed. */
			if (error == 0) {
				error = vmspace_map_device(
					process->vmspace,
					args[0],
					size,
					prot,
					device_mapping,
					device_placement,
					&mapped);
			}

			/* Successful VM ownership outlives this syscall and fd ref. */
			if (device_mapping != NULL)
				vm_device_put(device_mapping);
			(void)file_close(file);
			if (error != 0)
				return -error;

			/* Succeeded: the VM region now retains shared storage beyond descriptor close. */
			return (intptr_t)mapped;
		}

		/* A pipe, a socket, a directory and the like have no content to map. */
		if (file->f_inode == NULL ||
		    file->f_inode->i_type != INODE_REG) {
			(void)file_close(file);
			return -ENODEV;
		}

		/* Checks mapping permissions against the outer handle before entering content. */
		outer_flags = file_status_flags_get(file);
		if (!file_access_readable(outer_flags)) {
			(void)file_close(file);
			return -EACCES;
		}

		if (shared && (args[2] & PROT_WRITE) != 0 &&
		    !file_access_writable(outer_flags)) {
			(void)file_close(file);
			return -EACCES;
		}

		/*
		 * Rejects invalid or W|X protections before preparing a
		 * delegated or prepared file range; ordinary files keep their
		 * existing error order below.
		 */
		if (file->f_inner != NULL ||
		    (file->f_ops != NULL && file->f_ops->prepare != NULL)) {
			error = vm_prot((int)args[2], 0, &prot);
			if (error != 0) {
				(void)file_close(file);
				return -error;
			}
		}

		/*
		 * Prepares the unrounded mapping range and switches to the
		 * inner backing file.  Any shared mapping of a writable
		 * descriptor prepares for writes so a later mprotect need not
		 * wait.
		 */
		if (shared && file_access_writable(outer_flags))
			prepare_how = FILE_PREPARE_MAP_WRITE;
		else
			prepare_how = FILE_PREPARE_MAP;
		error = file_content_enter(&file, prepare_how, (off_t)args[5],
					   (size_t)args[1]);
		if (error != 0) {
			if (error == EAGAIN)
				error = EIO;
			(void)file_close(file);
			return -error;
		}

		/* Refuses a shared writable mapping when the content handle cannot write back. */
		if (shared && (args[2] & PROT_WRITE) != 0 &&
		    (file->f_ops == NULL || file->f_ops->pwrite == NULL)) {
			(void)file_close(file);
			return -EACCES;
		}

		/* Clamps the mapped data to what the content file actually holds. */
		if (file->f_inode == NULL) {
			(void)file_close(file);
			return -EIO;
		}

		if (file->f_inode->i_size > (off_t)args[5])
			data_size = (size_t)(file->f_inode->i_size -
			    (off_t)args[5]);
		if (data_size > args[1])
			data_size = args[1];
	}

	/* A just-in-time compiler's memory: its own region kind, where the flags place it. */
	if ((args[3] & MAP_JIT) != 0) {
		error = vm_prot((int)args[2], 1, &prot);
		if (error == 0) {
			placement = VM_DEVICE_PLACE_HINT;
			if (fixed)
				placement = VM_DEVICE_PLACE_FIXED;
			else if ((args[3] & MAP_FIXED_NOREPLACE) != 0)
				placement = VM_DEVICE_PLACE_NOREPLACE;
			error = vmspace_map_jit(process->vmspace, args[0], args[1], prot, placement, &mapped);
		}
		if (error != 0)
			return -error;
		return (intptr_t)mapped;
	}

	/* Picks the mapping primitive for the flag combination. */
	error = vm_prot((int)args[2], 0, &prot);
	if (error == 0 && fixed && file != NULL) {
		size = (args[1] + SYSCALL_PAGE_MASK) &
		    ~SYSCALL_PAGE_MASK;
		error = vmspace_map_file_fixed(process->vmspace, args[0], size,
		    prot, file, (off_t)args[5], data_size, shared, NULL);
		mapped = args[0];
	} else if (error == 0 && fixed) {
		size = (args[1] + SYSCALL_PAGE_MASK) &
		    ~SYSCALL_PAGE_MASK;
		error = vmspace_map_anon_fixed(process->vmspace, args[0], size,
		    prot, shared, NULL);
		mapped = args[0];
	} else if (error == 0 && file != NULL && shared &&
	    (args[3] & MAP_FIXED_NOREPLACE) != 0) {
		error = vmspace_map_file_shared(process->vmspace, args[0],
		    (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK, prot, file,
		    (off_t)args[5], data_size, NULL);
		mapped = args[0];
	} else if (error == 0 && file != NULL &&
	    (args[3] & MAP_FIXED_NOREPLACE) != 0) {
		error = vmspace_map_file(process->vmspace, args[0],
		    (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK, prot, file,
		    (off_t)args[5], args[0], data_size, NULL);
		mapped = args[0];
	} else if (error == 0 &&
	    (args[3] & MAP_FIXED_NOREPLACE) != 0) {
		size = (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK;
		error = vmspace_map_anon_fixed_noreplace(process->vmspace,
			args[0], size, prot, NULL);
		mapped = args[0];
	} else if (error == 0 && file == NULL && shared) {
		error = vmspace_map_anon_shared_find(process->vmspace, args[0],
		    args[1], prot, &mapped);
	} else if (error == 0 && file == NULL) {
		error = vmspace_map_find(process->vmspace, args[0], args[1], prot,
			&mapped);
	} else if (error == 0 && shared) {
		error = vmspace_map_file_shared_find(process->vmspace, args[0],
		    args[1], prot, file, (off_t)args[5], data_size, &mapped);
	} else if (error == 0) {
		error = vmspace_map_file_find(process->vmspace, args[0], args[1],
		    prot, file, (off_t)args[5], data_size, &mapped);
	}

	if (file != NULL)
		(void)file_close(file);
	if (error != 0)
		return -error;
	return (intptr_t)mapped;
}

/* Handles munmap(2). */
static intptr_t
sys_munmap_call(
	const uintptr_t args[6])
{
	struct process *process;
	size_t size;
	int error;

	/* Rejects a length that cannot be rounded to whole pages. */
	process = current_process();
	if (args[1] == 0 || args[1] > SIZE_MAX - SYSCALL_PAGE_MASK)
		return -EINVAL;

	/* Unmaps the rounded range. */
	size = (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK;
	if (process == NULL)
		error = EINVAL;
	else
		error = vmspace_unmap(process->vmspace, args[0], size);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles mprotect(2). */
static intptr_t
sys_mprotect_call(
	const uintptr_t args[6])
{
	struct process *process;
	uint32_t prot;
	int error;

	/*
	 * Translates the protection and checks the length; writable and
	 * executable at once is left to the regions (only a MAP_JIT one
	 * takes it).
	 */
	process = current_process();
	error = vm_prot((int)args[2], 1, &prot);
	if (error == 0 && (args[1] == 0 ||
	    args[1] > SIZE_MAX - SYSCALL_PAGE_MASK))
		error = EINVAL;

	/* Applies the protection to the rounded range. */
	if (error == 0) {
		if (process == NULL)
			error = EINVAL;
		else
			error = vmspace_protect(process->vmspace, args[0],
			    (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK, prot);
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles msync(2). */
static intptr_t
sys_msync_call(
	const uintptr_t args[6])
{
	struct process *process;
	size_t size;
	int error;

	/* Rejects a length that cannot be rounded to whole pages. */
	process = current_process();
	if (args[1] == 0 || args[1] > SIZE_MAX - SYSCALL_PAGE_MASK)
		return -EINVAL;

	/* Writes the rounded range back. */
	size = (args[1] + SYSCALL_PAGE_MASK) & ~SYSCALL_PAGE_MASK;
	if (process == NULL)
		error = EINVAL;
	else
		error = vmspace_sync(process->vmspace, args[0], size,
		    (int)args[2]);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles mlock(2) and munlock(2). */
static intptr_t
sys_mlock_call(
	const uintptr_t args[6],
	int lock)
{
	struct process *process;
	const struct ucred *cred;
	int exempt;
	int error;

	process = current_process();
	if (process == NULL || process->vmspace == NULL)
		return -EINVAL;

	/* A superuser is not held to its lock limit; its credential is read here alone. */
	if (lock) {
		cred = cred_current();
		exempt = cred_is_superuser(cred);
		error = vmspace_lock(process->vmspace, args[0], args[1], exempt);
	} else {
		error = vmspace_unlock(process->vmspace, args[0], args[1]);
	}
	if (error != 0)
		return -error;
	return 0;
}

/* Handles mincore(2). */
static intptr_t
sys_mincore_call(
	const uintptr_t args[6])
{
	struct process *process;
	uint8_t chunk[256];
	size_t page_size;
	size_t total_pages;
	size_t done;
	size_t batch;
	uintptr_t address;
	uintptr_t user_vec;
	int error;

	process = current_process();
	if (process == NULL || process->vmspace == NULL)
		return -EINVAL;

	/* The start address must be page-aligned. */
	page_size = SYSCALL_PAGE_MASK + 1U;
	if ((args[0] & SYSCALL_PAGE_MASK) != 0)
		return -EINVAL;
	if (args[1] == 0)
		return 0;
	if (args[1] > SIZE_MAX - SYSCALL_PAGE_MASK)
		return -ENOMEM;
	if (args[2] == 0)
		return -EFAULT;

	/* Queries residency in bounded chunks so copyout runs unlocked. */
	total_pages = (args[1] + SYSCALL_PAGE_MASK) / page_size;
	address = args[0];
	user_vec = args[2];
	done = 0;
	while (done < total_pages) {
		batch = total_pages - done;
		if (batch > sizeof(chunk))
			batch = sizeof(chunk);
		error = vmspace_mincore_chunk(process->vmspace, address, batch,
		    chunk);
		if (error != 0)
			return -error;
		error = copyout(chunk, user_vec, batch);
		if (error != 0)
			return -error;
		address += batch * page_size;
		user_vec += batch;
		done += batch;
	}

	return 0;
}

#if defined(__riscv)

/*
 * Handles riscv_flush_icache(2): makes the instructions the process wrote
 * visible to instruction fetch on every hart.  The range is only a hint, as
 * on Linux; the whole instruction stream is synchronized.  The local flag
 * asks for less and gets the same.
 */
static intptr_t
sys_riscv_flush_icache_call(
	const uintptr_t args[6])
{
	size_t size;

	/* Refuses a flag this kernel does not define. */
	if ((args[2] & ~SYS_RISCV_FLUSH_ICACHE_ALL) != 0)
		return -EINVAL;

	/* Every hart, even for an empty range. */
	size = 1;
	if (args[1] > args[0])
		size = args[1] - args[0];
	hal_icache_invalidate_range(args[0], size);
	return 0;
}

#endif

/* Handles brk(2). */
static intptr_t
sys_brk_call(
	const uintptr_t args[6])
{
	struct process *process;
	uintptr_t result;
	int error;

	/* Refuses the call without an address space to resize. */
	process = current_process();
	if (process == NULL || process->vmspace == NULL)
		return -EINVAL;

	/* Moves the break and reports where it now sits. */
	error = vmspace_brk(process->vmspace, args[0], &result);
	if (error != 0)
		return -error;
	return (intptr_t)result;
}

/* Handles ioctl(2). */
static intptr_t
sys_ioctl_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	int asynchronous;
	int nonblocking;
	int error;

	/* Resolves the descriptor to an open file. */
	process = current_process();
	if (process == NULL)
		return -EBADF;

	/* Handles deliberately expose no ioctl entry point of their own. */
	error = filedesc_get_file(process->fd, (int)args[0], &file);
	if (error == EOPNOTSUPP)
		return -ENOTTY;

	/* An absent descriptor is distinct from a non-I/O handle. */
	if (error != 0)
		return -error;

	/* Non-blocking mode belongs to the file description, whatever it is. */
	if (args[1] == FIONBIO) {
		error = copyin(args[2], &nonblocking, sizeof(nonblocking));
		if (error == 0)
			file_status_flags_update(file, O_NONBLOCK,
			    nonblocking != 0 ? O_NONBLOCK : 0);
		(void)file_close(file);
		if (error != 0)
			return -error;
		return 0;
	}

	/* Asynchronous notification belongs to the file description, and needs a file that can be followed. */
	if (args[1] == FIOASYNC) {
		error = copyin(args[2], &asynchronous, sizeof(asynchronous));
		if (error == 0)
			error = file_async_set(file, asynchronous != 0);
		(void)file_close(file);
		if (error != 0)
			return -error;
		return 0;
	}

	/* Only an actual open file description receives this request. */
	error = file_ioctl(file, args[1], args[2]);
	(void)file_close(file);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;

	/* Succeeded: the actual file backend accepted the control request. */
	return 0;
}

/* Handles clock_gettime(2). */
static intptr_t
sys_clock_gettime_call(
	const uintptr_t args[6])
{
	struct timespec time;
	int error;

	/* Reads the clock and copies the time out. */
	error = kern_clock_gettime((clockid_t)args[0], &time);
	if (error != 0)
		return -error;

	/* Reports the outcome of the call. */
	error = copyout(&time, args[1], sizeof(time));
	if (error != 0)
		return -error;
	return 0;
}

/* Handles clock_getres(2). */
static intptr_t
sys_clock_getres_call(
	const uintptr_t args[6])
{
	struct timespec resolution;
	struct timespec *resolution_argument;
	int error;

	/* Reads the resolution only when the caller wants it. */
	if (args[1] == 0)
		resolution_argument = NULL;
	else
		resolution_argument = &resolution;

	/* Queries the clock and copies the resolution out. */
	error = kern_clock_getres((clockid_t)args[0], resolution_argument);
	if (error == 0 && args[1] != 0)
		error = copyout(&resolution, args[1], sizeof(resolution));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles clock_settime(2). */
static intptr_t
sys_clock_settime_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct timespec requested;
	int error;
	const struct ucred *cred;

	/* Refuses the call without credentials to check. */
	process = current_process();
	cred = cred_current();
	if (process == NULL || cred == NULL)
		return -EINVAL;

	/* Reads the requested time and sets the clock. */
	error = copyin(args[1], &requested, sizeof(requested));
	if (error == 0)
		error = kern_clock_settime((clockid_t)args[0], &requested,
		    cred);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles timer_create(2). */
static intptr_t
sys_timer_create_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct sigevent event;
	const struct sigevent *eventp;
	timer_t id;
	int error;

	process = current_process();
	eventp = NULL;

	/* Rejects a call that names no process or no timer id. */
	if (process == NULL || args[2] == 0)
		return -EINVAL;

	/* Reads the notification the caller attached to the timer. */
	if (args[1] != 0) {
		error = copyin(args[1], &event, sizeof(event));
		if (error != 0)
			return -error;
		eventp = &event;
	}

	/* A timer whose id cannot be reported is deleted again. */
	error = process_timer_create(process, (clockid_t)args[0], eventp, &id);
	if (error != 0)
		return -error;
	error = copyout(&id, args[2], sizeof(id));
	if (error != 0) {
		(void)process_timer_delete(process, id);
		return -error;
	}

	return 0;
}

/* Handles timer_delete(2). */
static intptr_t
sys_timer_delete_call(
	const uintptr_t args[6])
{
	struct process *process;
	int error;

	process = current_process();
	if (process == NULL)
		error = EINVAL;
	else
		error = process_timer_delete(process, (timer_t)args[0]);

	if (error != 0)
		return -error;
	return 0;
}

/* Handles timer_settime(2). */
static intptr_t
sys_timer_settime_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct itimerspec requested;
	struct itimerspec previous;
	struct itimerspec *previous_argument;
	int error;

	/* Rejects a call that names no process or no interval. */
	process = current_process();
	if (process == NULL || args[2] == 0)
		return -EINVAL;

	/* Reports the previous interval only when the caller wants it. */
	if (args[3] == 0)
		previous_argument = NULL;
	else
		previous_argument = &previous;

	/* Reads the new interval, arms the timer, and reports the old one. */
	error = copyin(args[2], &requested, sizeof(requested));
	if (error == 0)
		error = process_timer_settime(process, (timer_t)args[0],
		    (int)args[1], &requested, previous_argument);
	if (error == 0 && args[3] != 0)
		error = copyout(&previous, args[3], sizeof(previous));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles timer_gettime(2). */
static intptr_t
sys_timer_gettime_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct itimerspec current;
	int error;

	/* Rejects a call that names no process or no output. */
	process = current_process();
	if (process == NULL || args[1] == 0)
		return -EINVAL;

	/* Reads the interval left and copies it out. */
	error = process_timer_gettime(process, (timer_t)args[0], &current);
	if (error == 0)
		error = copyout(&current, args[1], sizeof(current));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles timer_getoverrun(2). */
static intptr_t
sys_timer_getoverrun_call(
	const uintptr_t args[6])
{
	struct process *process;
	int overrun;
	int error;

	/* Refuses the call outside a process context. */
	process = current_process();
	if (process == NULL)
		return -EINVAL;

	/* Reports how many expirations the timer lost. */
	error = process_timer_getoverrun(process, (timer_t)args[0], &overrun);
	if (error != 0)
		return -error;
	return overrun;
}

/*
 * Tells whether a type of file system is mounted by the kernel alone: its
 * arguments are the kernel's own objects, which no program can name.
 */
static int
mount_type_internal(
	const char *type)
{
	int difference;

	/* The layers of an overlay are held paths. */
	difference = kern_strcmp(type, "overlay");
	if (difference == 0)
		return 1;

	/* The service of a user file system is the connection it opened. */
	difference = kern_strcmp(type, "userfs");
	if (difference == 0)
		return 1;

	/* Every other type takes a disk, or nothing. */
	return 0;
}

/* Handles mount(2). */
static intptr_t
sys_mount_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct mount_args_owner requested;
	struct fat_mount_args internal;
	struct fat_mount_args *mount_arguments;
	char type[NAME_MAX + 1U];
	char *directory;
	uint32_t header[2];
	int internal_type;
	int flags;
	int mount_flags;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	flags = (int)args[2];

	/* Only the superuser mounts, and only with the supported flags. */
	if (process == NULL || cred == NULL)
		return -EINVAL;
	if (!cred_is_superuser(cred))
		return -EPERM;
	if ((flags & ~(int)(MNT_RDONLY | MNT_NOSUID | MNT_WRITETHRU |
	    MNT_NOJOURNAL | MNT_NOEXEC)) != 0)
		return -EINVAL;

	/* Takes the buffer the directory is read into. */
	directory = kern_path_buffer_get();
	if (directory == NULL)
		return -ENOMEM;

	/* Copies the type and the directory. */
	error = copyinstr(args[0], type, sizeof(type), NULL);
	if (error == 0)
		error = copyinstr(args[1], directory, KERN_PATH_BUFFER_BYTES, NULL);

	/* A type whose arguments are not a program's to give is not one for it. */
	if (error == 0) {
		internal_type = mount_type_internal(type);
		if (internal_type)
			error = EOPNOTSUPP;
	}

	kern_memset(&requested, 0, sizeof(requested));
	kern_memset(&internal, 0, sizeof(internal));

	/* The optional arguments: version 1 names the disk, version 2 also the owner (ws132-p004). */
	if (error == 0 && args[3] != 0)
		error = copyin(args[3], header, sizeof(header));
	if (error == 0 && args[3] != 0) {
		if (header[0] == sizeof(struct mount_args) && header[1] == KERN_MOUNT_ARGS_VERSION) {
			error = copyin(args[3], &requested, sizeof(struct mount_args));
		} else if (header[0] == sizeof(struct mount_args_owner) && header[1] == KERN_MOUNT_ARGS_VERSION_OWNER) {
			error = copyin(args[3], &requested, sizeof(struct mount_args_owner));
		} else {
			error = EINVAL;
		}
	}

	/* The disk's name must end within its field; version 2's flags and reserved are known. */
	if (error == 0 && args[3] != 0) {
		if (kern_memchr(requested.fspec, '\0', sizeof(requested.fspec)) == NULL ||
		    (requested.flags & ~KERN_MOUNT_ARGS_OWNER) != 0U ||
		    requested.reserved != 0U)
			error = EINVAL;
	}

	/* The disk, and the owner a filesystem without owners shows. */
	if (error == 0 && args[3] != 0) {
		if (requested.fspec[0] != '\0')
			internal.fspec = requested.fspec;
		if ((requested.flags & KERN_MOUNT_ARGS_OWNER) != 0U) {
			internal.owner_set = 1U;
			internal.owner_uid = (uid_t)requested.owner_uid;
			internal.owner_gid = (gid_t)requested.owner_gid;
		}
	}

	/* Translates the flags and performs the mount. */
	if (error == 0) {
		mount_flags = 0;
		if ((flags & MNT_RDONLY) != 0)
			mount_flags |= MOUNT_READ_ONLY;
		if ((flags & MNT_NOSUID) != 0)
			mount_flags |= MOUNT_NOSUID;
		if ((flags & MNT_WRITETHRU) != 0)
			mount_flags |= MOUNT_WRITE_THROUGH;
		if ((flags & MNT_NOJOURNAL) != 0)
			mount_flags |= MOUNT_NO_JOURNAL;
		if ((flags & MNT_NOEXEC) != 0)
			mount_flags |= MOUNT_NOEXEC;
		if (internal.fspec != NULL || internal.owner_set != 0U)
			mount_arguments = &internal;
		else
			mount_arguments = NULL;
		error = mount_context(process->cwdi, type, directory,
		    mount_flags, mount_arguments);
	}

	/* Gives the buffer back. */
	kern_path_buffer_put(directory);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles unmount(2). */
static intptr_t
sys_unmount_call(
	const uintptr_t args[6])
{
	struct process *process;
	char *directory;
	int error;
	const struct ucred *cred;

	/* Refuses the call without credentials to check. */
	process = current_process();
	cred = cred_current();
	if (process == NULL || cred == NULL)
		return -EINVAL;

	/* Rejects a flag word this kernel does not define. */
	if ((args[1] & ~(uintptr_t)MNT_FORCE) != 0)
		return -EINVAL;

	/* Takes the buffer the mount point is read into. */
	directory = kern_path_buffer_get();
	if (directory == NULL)
		return -ENOMEM;

	/* Reads the mount point and detaches it after verifying superuser or external owner privilege. */
	error = copyinstr(args[0], directory, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = unmount_context_flags(process->cwdi, directory, (int)args[1], cred);

	/* Gives the buffer back. */
	kern_path_buffer_put(directory);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles statvfs(2) and fstatvfs(2). */
static intptr_t
sys_statvfs_call(
	const uintptr_t args[6],
	int by_fd)
{
	struct process *process;
	struct statvfs status;
	struct path path;
	struct file *file;
	char *pathname;
	int error;

	process = current_process();
	file = NULL;

	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Finds the mount by descriptor or by path. */
	if (by_fd) {
		file = filedesc_get_ref(process->fd, (int)args[0]);
		if (file == NULL)
			return -EBADF;
		error = mount_statvfs(file->f_path.p_mount, &status);
	} else {
		/* Takes the buffer the path is read into. */
		pathname = kern_path_buffer_get();
		if (pathname == NULL)
			return -ENOMEM;

		/* Reads the path from the caller. */
		error = copyinstr(args[0], pathname, KERN_PATH_BUFFER_BYTES, NULL);
		if (error == 0)
			error = namei_path_at(process->cwdi, pathname, &path);

		/* Gives the buffer back. */
		kern_path_buffer_put(pathname);

		/* Asks the mount the path names. */
		if (error == 0) {
			error = mount_statvfs(path.p_mount, &status);
			path_release(&path);
		}
	}

	if (file != NULL)
		(void)file_close(file);
	if (error == 0)
		error = copyout(&status, args[1], sizeof(status));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles quotactl(2). */
static intptr_t
sys_quotactl_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct quota_control request;
	struct path path;
	char *pathname;
	int error;
	int allowed;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	allowed = 0;

	/* Copies and validates the request. */
	if (process == NULL ||
	    cred == NULL ||
	    process->cwdi == NULL ||
	    args[1] == 0)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return -ENOMEM;

	/* Reads the path from the caller. */
	error = copyinstr(args[0], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = copyin(args[1], &request, sizeof(request));
	if (error == 0 &&
	    (request.size != sizeof(request) ||
	    request.version != KERN_QUOTA_VERSION ||
	    request.type > KERN_QUOTA_GROUP ||
	    request.command < KERN_QUOTA_GET ||
	    request.command > KERN_QUOTA_SYNC))
		error = EINVAL;

	/* An unprivileged caller may only query its own quotas. */
	if (error == 0) {
		allowed = cred_is_superuser(cred);
		if (request.command == KERN_QUOTA_GET && !allowed) {
			if (request.type == KERN_QUOTA_USER) {
				allowed = 0;
				if (request.id == cred->ruid ||
				    request.id == cred->euid ||
				    request.id == cred->suid)
					allowed = 1;
			} else {
				allowed = cred_in_group(cred,
				    (gid_t)request.id);
			}
		}

		if (!allowed)
			error = EPERM;
	}

	/* Runs the request on the path's mount and copies it back. */
	if (error == 0)
		error = namei_path_at(process->cwdi, pathname, &path);

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);
	if (error == 0) {
		error = mount_quotactl(path.p_mount, &request);
		path_release(&path);
	}

	if (error == 0)
		error = copyout(&request, args[1], sizeof(request));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles snapshotctl(2). */
static intptr_t
sys_snapshotctl_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct snapshot_control request;
	struct path path;
	char *pathname;
	int error;
	const struct ucred *cred;

	/* Only the superuser controls snapshots. */
	process = current_process();
	cred = cred_current();
	if (process == NULL ||
	    cred == NULL ||
	    process->cwdi == NULL ||
	    args[1] == 0)
		return -EINVAL;
	if (!cred_is_superuser(cred))
		return -EPERM;

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return -ENOMEM;

	/* Copies and validates the request, then runs it on the path's mount. */
	error = copyinstr(args[0], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = copyin(args[1], &request, sizeof(request));
	if (error == 0 &&
	    (request.size != sizeof(request) ||
	    request.version != KERN_SNAPSHOT_VERSION ||
	    request.command < KERN_SNAPSHOT_CREATE ||
	    request.command > KERN_SNAPSHOT_STATUS))
		error = EINVAL;
	if (error == 0)
		error = namei_path_at(process->cwdi, pathname, &path);

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);
	if (error == 0) {
		error = mount_snapshotctl(path.p_mount, &request);
		path_release(&path);
	}

	if (error == 0)
		error = copyout(&request, args[1], sizeof(request));

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles nanosleep(2). */
static intptr_t
sys_nanosleep_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct timespec request;
	struct timespec remaining;
	uint64_t ticks;
	uint64_t deadline;
	uint64_t left;
	unsigned long irq;
	int error;
	uint64_t now;

	process = current_process();

	/*
	 * Converts the request into a deadline, from the time rounded up so that
	 * the sleep never ends early; a redispatched call keeps the first one.
	 */
	error = copyin(args[0], &request, sizeof(request));
	if (process == NULL || curthread == NULL)
		return -EINVAL;
	if (error != 0)
		return -error;
	error = kern_duration_to_ticks_ceil(&request, &ticks);
	if (error != 0)
		return -error;
	if (ticks == 0)
		return 0;
	error = syscall_restart_deadline_after(ticks, &deadline);
	if (error != 0)
		return -error;

	/* Sleeps until the deadline, a signal, a stop, or termination. */
	irq = spin_lock_irqsave(&process->lock);

	/* Sleeps until the deadline, a stop, or a signal ends the wait. */
	for (;;) {
		now = sched_ticks();
		if (now >= deadline) {
			spin_unlock_irqrestore(&process->lock, irq);
			return 0;
		}

		if (curthread->terminate_requested) {
			spin_unlock_irqrestore(&process->lock, irq);
			return -EINTR;
		}

		/* Runs a requested stop and then resumes waiting. */
		if (process->stop_requested) {
			spin_unlock_irqrestore(&process->lock, irq);
			process_stop_current(0);
			irq = spin_lock_irqsave(&process->lock);
			continue;
		}

		if (!signal_pending_unblocked_locked(curthread)) {
			kern_thread_sleep_signal_locked(deadline,
			    &process->lock, "nanosleep");
			continue;
		}

		spin_unlock_irqrestore(&process->lock, irq);

		/*
		 * The call was told of a signal: it runs again if the signal
		 * goes to another thread.
		 */
		curthread->signal_interrupted = 1;

		/* Sleeps on unless a signal is this thread's to take. */
		if (signal_stop_before_return(curthread) !=
		    SIGNAL_STOP_RETURN_INTERRUPT) {
			irq = spin_lock_irqsave(&process->lock);
			continue;
		}

		/* Reports the remaining time to a caller interrupted by a signal. */
		left = kern_deadline_remaining(sched_ticks(), deadline);
		if (args[1] != 0) {
			/* Converts the remaining ticks to the time the caller reads. */
			kern_ticks_to_timespec(left, &remaining);
			error = copyout(&remaining, args[1], sizeof(remaining));
			if (error != 0)
				return -error;
		}

		return -EINTR;
	}
}

/* Tells whether a file is of a kind that has no position to seek in. */
static int
file_cannot_seek(
	struct file *file)
{
	/* A file with no inode is a pipe, a socket, a queue or the like. */
	if (file->f_inode == NULL)
		return 1;

	/* A FIFO and a socket have a stream, not a position. */
	if (file->f_inode->i_type == INODE_FIFO ||
	    file->f_inode->i_type == INODE_SOCKET)
		return 1;

	/* A device seeks only when it says it does. */
	if (file->f_inode->i_type == INODE_CHAR) {
		if (file->f_ops == NULL || file->f_ops->seek == NULL)
			return 1;
		if (file->f_ops == &cdev_file_ops &&
		    !cdev_file_can_seek(file))
			return 1;
	}

	/* Anything else, a directory included, can be seeked in. */
	return 0;
}

/* Performs one unsplit positional read or write on a ready file handle. */
static SYSCALL_EXT intptr_t
syscall_positional_once(
	struct process *process,
	struct file *file,
	uintptr_t address,
	size_t length,
	off_t offset,
	int writing,
	const struct ucred *cred,
	int *stop_out)
{
	struct file_io io;
	struct uaccess_pin pin;
	struct syscall_iovec vector;
	uint8_t small_buffer[SYSCALL_IO_CHUNK];
	uint8_t *buffer = small_buffer;
	size_t capacity = sizeof(small_buffer);
	size_t done;
	uint32_t access;
	enum file_io_kind operation;
	const struct ucred *credential;
	intptr_t result;
	int error;
	int direct;
	size_t chunk;
	int limited;
	ssize_t count;

	done = 0;
	*stop_out = 0;

	/* Pins the caller's buffer for the direction of this transfer. */
	if (writing)
		access = HAL_SPACE_READ;
	else
		access = HAL_SPACE_WRITE;
	error = uaccess_pin(address, length, access, &pin);

	/* Without memory to pin it, a regular file's write goes a piece at a time. */
	if (error == ENOMEM && writing && syscall_takes_reserved(file)) {
		vector.base = address;
		vector.length = length;
		buffer = syscall_io_buffer(file, length, small_buffer, &capacity);
		result = syscall_write_reserved(process, file, &vector, 1,
						FILE_IO_PWRITE, offset, cred,
						buffer, capacity);
		syscall_io_buffer_release(file, buffer, small_buffer, capacity);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		return result;
	}

	if (error != 0)
		return -error;

	/* Selects the operation and the credentials it runs under. */
	if (writing) {
		operation = FILE_IO_PWRITE;
		credential = cred;
	} else {
		operation = FILE_IO_PREAD;
		credential = NULL;
	}

	/* Takes a staging buffer, unless the data goes straight through the pages, and opens the transfer. */
	direct = file_io_direct(file);
	if (!direct)
		buffer = syscall_io_buffer(file, length, small_buffer, &capacity);
	error = file_io_begin_cred(file, operation, offset, 0, credential, &io);
	if (error != 0) {
		syscall_io_buffer_release(file, buffer, small_buffer, capacity);
		uaccess_unpin(&pin);
		return -error;
	}

	if (writing)
		file_io_set_growth_limit(&io,
		    resource_limit_current(process, RLIMIT_FSIZE));

	/* A file without a cache moves the whole request between its device and the pages. */
	if (direct) {
		io_stats_record(writing ? IO_SYSCALL_WRITE : IO_SYSCALL_READ, length);
		result = file_io_transfer_pinned(&io, &pin, 0, length);
		if (result >= 0 && (size_t)result < length)
			*stop_out = 1;
		goto out;
	}

	/* Copies one chunk at a time in the requested direction. */
	while (done < length) {
		if (length - done > capacity)
			chunk = capacity;
		else
			chunk = length - done;
		limited = 0;
		if (writing) {
			error = copyin_pinned(&pin, done, buffer, chunk);
			if (error != 0)
				goto copy_error;
			io_stats_record(IO_SYSCALL_WRITE, chunk);
			count = file_io_transfer(&io, buffer, chunk);
			limited = file_io_take_growth_limit_hit(&io);
			if (limited)
				(void)signal_send_thread(curthread, SIGXFSZ);
		} else {
			io_stats_record(IO_SYSCALL_READ, chunk);
			count = file_io_transfer(&io, buffer, chunk);
		}

		/* Reports a failure only when nothing was transferred yet. */
		if (count < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = count;
			*stop_out = 1;
			goto out;
		}

		/* Stops at end of file, and copies a read chunk out through the pin. */
		if (count == 0) {
			*stop_out = 1;
			break;
		}

		if (!writing) {
			error = copyout_pinned(&pin, done, buffer, (size_t)count);
			if (error != 0)
				goto copy_error;
		}

		/* Stops on a limit, a short transfer, or a terminating signal. */
		done += (size_t)count;
		if (limited) {
			*stop_out = 1;
			break;
		}

		if ((size_t)count < chunk) {
			*stop_out = 1;
			break;
		}

		if (done < length && curthread != NULL &&
		    signal_terminating_pending(curthread)) {
			*stop_out = 1;
			break;
		}
	}

	/* Closes the transfer and releases everything it held. */
	result = (intptr_t)done;
	goto out;
copy_error:
	if (done != 0)
		result = (intptr_t)done;
	else
		result = -error;
	*stop_out = 1;
out:
	result = file_io_complete(&io, result);
	syscall_io_buffer_release(file, buffer, small_buffer, capacity);
	uaccess_unpin(&pin);
	return result;
}

/* Prepares and transfers pread(2) or pwrite(2) on a prepared or delegated file, consuming outer. */
static SYSCALL_EXT intptr_t
syscall_positional_prepared(
	struct process *process,
	struct file *outer,
	uintptr_t address,
	size_t length,
	off_t offset,
	int writing,
	const struct ucred *cred)
{
	struct file *content;
	size_t done;
	size_t piece;
	off_t piece_offset;
	unsigned how;
	unsigned attempt;
	int outer_flags;
	int split;
	int has_keeper;
	int stop;
	int error;
	intptr_t piece_result;
	intptr_t result;

	/* Checks read or write access on the outer handle before any prepare or pin. */
	outer_flags = file_status_flags_get(outer);
	if (writing) {
		if (!file_access_writable(outer_flags)) {
			(void)file_close(outer);
			return -EBADF;
		}

		how = FILE_PREPARE_WRITE;
	} else {
		if (!file_access_readable(outer_flags)) {
			(void)file_close(outer);
			return -EBADF;
		}

		how = FILE_PREPARE_READ;
	}

	/* Directories cannot be read or written positionally. */
	if (outer->f_inode != NULL && outer->f_inode->i_type == INODE_DIR) {
		(void)file_close(outer);
		return -EISDIR;
	}

	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	do {
		if (done > UINTPTR_MAX - address) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFAULT;
			break;
		}

		if ((uint64_t)done > (uint64_t)(SYSCALL_OFF_T_MAX - offset)) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFBIG;
			break;
		}

		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;
		piece_offset = offset + (off_t)done;

		/* Prepares before pinning and retries keeper EAGAIN up to the cap. */
		piece_result = 0;
		stop = 0;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, how, piece_offset,
						   piece);
			if (error != 0) {
				if (error == EAGAIN)
					error = EIO;
				(void)file_close(content);
				piece_result = -error;
				break;
			}

			has_keeper = content->f_keeper != NULL;
			stop = 0;
			piece_result = syscall_positional_once(process,
							       content,
							       address + done,
							       piece,
							       piece_offset,
							       writing,
							       cred,
							       &stop);
			(void)file_close(content);
			if (piece_result != -EAGAIN || !has_keeper)
				break;
		}

		/* Exhausted keeper retries report EIO. */
		if (attempt == SYSCALL_PREPARE_EAGAIN_ATTEMPTS &&
		    piece_result == -EAGAIN)
			piece_result = -EIO;
		if (piece_result < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = piece_result;
			break;
		}

		done += (size_t)piece_result;
		result = (intptr_t)done;
		if (stop || (size_t)piece_result < piece)
			break;
		if (done < length && curthread != NULL &&
		    signal_terminating_pending(curthread))
			break;
	} while (done < length);

	(void)file_close(outer);
	return result;
}

/* Handles pread(2) and pwrite(2) through a bounce buffer. */
static SYSCALL_EXT intptr_t
sys_positional_call(
	const uintptr_t args[6],
	int writing)
{
	struct process *process;
	struct file *file;
	size_t length;
	off_t offset;
	intptr_t result;
	int stop;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	length = (size_t)args[2];
	offset = (off_t)args[3];

	/* Resolves the open file once from the descriptor table. */
	if (process == NULL)
		return -EBADF;
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/*
	 * A file that cannot seek, such as a pipe or a socket, has no position
	 * to read or write at.  A file that can seek but has no positional
	 * operation is left to the transfer to refuse as it always has.
	 */
	if ((file->f_ops == NULL ||
	     (!writing && file->f_ops->pread == NULL) ||
	     (writing && file->f_ops->pwrite == NULL)) &&
	    file_cannot_seek(file)) {
		(void)file_close(file);
		return -ESPIPE;
	}

	if (offset < 0) {
		(void)file_close(file);
		return -EINVAL;
	}

	/* Prepared or delegated files enter content before pinning. */
	if (syscall_file_needs_content_enter(file)) {
		return syscall_positional_prepared(process, file, args[1],
						   length, offset, writing,
						   cred);
	}

	/* Ordinary files transfer directly without splitting or retry. */
	result = syscall_positional_once(process, file, args[1], length,
					 offset, writing, cred, &stop);
	(void)file_close(file);
	return result;
}

/*
 * Performs one unsplit vectored read or write on a ready file handle.
 *
 * Without memory for its pins a regular file's write goes through the
 * reserved ones, and any other transfer fails with ENOMEM before it begins.
 */
static SYSCALL_EXT intptr_t
syscall_vector_once(
	struct process *process,
	struct file *file,
	const struct syscall_iovec *vectors,
	int count,
	size_t total_length,
	int writing,
	const struct ucred *cred,
	int *stop_out)
{
	struct uaccess_pin stack_pins[SYSCALL_STACK_PINS];
	struct uaccess_pin *pins;
	struct file_io io;
	uint8_t small_buffer[SYSCALL_IO_CHUNK];
	uint8_t *buffer = small_buffer;
	size_t capacity = sizeof(small_buffer);
	int i;
	int pinned;
	intptr_t total;
	int io_started;
	int error;
	size_t amount;
	size_t length;
	size_t done;
	size_t chunk;
	int limited;
	ssize_t result;
	uint32_t access;
	enum file_io_kind operation;
	const struct ucred *credential;
	int direct;
	int reserved;

	pinned = 0;
	total = 0;
	io_started = 0;
	reserved = 0;
	*stop_out = 0;

	/* Takes a pin for each element, from the heap when the stack has too few. */
	pins = stack_pins;
	if (count > SYSCALL_STACK_PINS) {
		pins = kern_malloc((size_t)count * sizeof(pins[0]));
		if (pins == NULL) {
			/* Without that memory a regular file's write goes a piece at a time. */
			if (writing)
				reserved = syscall_takes_reserved(file);

			/* Anything else ends here, with nothing moved. */
			error = ENOMEM;
			if (!reserved)
				goto fail;
		}
	}

	/* Pins every vector element, falling back to reserved records on ENOMEM write. */
	if (writing)
		access = HAL_SPACE_READ;
	else
		access = HAL_SPACE_WRITE;
	for (i = 0; !reserved && i < count; i++) {
		error = uaccess_pin((uintptr_t)vectors[i].base,
		    (size_t)vectors[i].length, access, &pins[i]);

		/* Without memory to pin it, a regular file's write goes a piece at a time. */
		if (error == ENOMEM && writing && syscall_takes_reserved(file)) {
			reserved = 1;
			while (pinned != 0) {
				pinned--;
				uaccess_unpin(&pins[pinned]);
			}

			break;
		}

		if (error != 0)
			goto fail;
		pinned++;
	}

	if (reserved) {
		buffer = syscall_io_buffer(file, total_length, small_buffer,
		    &capacity);
		total = syscall_write_reserved(process, file, vectors, count,
		    FILE_IO_WRITE, 0, cred, buffer, capacity);
		if (total >= 0 && (size_t)total < total_length)
			*stop_out = 1;
		goto out;
	}

	/* Selects the operation and the credentials it runs under. */
	if (writing) {
		operation = FILE_IO_WRITE;
		credential = cred;
	} else {
		operation = FILE_IO_READ;
		credential = NULL;
	}

	/* Takes a staging buffer, unless the data goes straight through the pages, and opens the transfer. */
	direct = file_io_direct(file);
	if (!direct)
		buffer = syscall_io_buffer(file, total_length, small_buffer,
		    &capacity);
	error = file_io_begin_cred(file, operation, 0, 0, credential, &io);
	if (error != 0)
		goto fail;
	io_started = 1;
	if (writing)
		file_io_set_growth_limit(&io,
		    resource_limit_current(process, RLIMIT_FSIZE));

	/*
	 * A file without a cache moves each element whole between its device
	 * and the element's pages, and stops at the first short or failed one.
	 */
	if (direct) {
		total = 0;
		for (i = 0; i < count; i++) {
			length = (size_t)vectors[i].length;
			io_stats_record(writing ? IO_SYSCALL_WRITE : IO_SYSCALL_READ, length);
			result = file_io_transfer_pinned(&io, &pins[i], 0, length);
			if (result < 0) {
				if (total == 0)
					total = result;
				*stop_out = 1;
				goto out;
			}

			total += result;
			if ((size_t)result < length) {
				*stop_out = 1;
				goto out;
			}

			if (total != 0 && i + 1 < count && curthread != NULL &&
			    signal_terminating_pending(curthread)) {
				*stop_out = 1;
				goto out;
			}
		}

		goto out;
	}

	/*
	 * POSIX requires a writev no larger than PIPE_BUF to be
	 * indivisible.  Coalesce it before the one and only pipe backend
	 * call.
	 */
	if (writing && pipe_file_is_pipe(file) &&
	    (uint64_t)total_length <= KERN_PIPE_BUF) {
		amount = 0;
		for (i = 0; i < count; i++) {
			length = (size_t)vectors[i].length;
			error = copyin_pinned(&pins[i], 0, buffer + amount, length);
			if (error != 0) {
				total = -error;
				*stop_out = 1;
				goto out;
			}

			amount += length;
		}

		io_stats_record(IO_SYSCALL_WRITE, amount);
		total = file_io_transfer(&io, buffer, amount);
		if (total >= 0 && (size_t)total < amount)
			*stop_out = 1;
		goto out;
	}

	/* Transfers each element one chunk at a time. */
	total = 0;
	for (i = 0; i < count; i++) {
		done = 0;
		length = (size_t)vectors[i].length;
		while (done < length) {
			if (length - done > capacity)
				chunk = capacity;
			else
				chunk = length - done;
			limited = 0;
			if (writing) {
				error = copyin_pinned(&pins[i], done, buffer, chunk);
				if (error != 0) {
					if (total == 0)
						total = -error;
					*stop_out = 1;
					goto out;
				}
			}

			/* Transfers one chunk, signalling the caller if a limit stopped it. */
			io_stats_record(writing ? IO_SYSCALL_WRITE : IO_SYSCALL_READ, chunk);
			result = file_io_transfer(&io, buffer, chunk);
			if (writing) {
				limited = file_io_take_growth_limit_hit(&io);
				if (limited)
					(void)signal_send_thread(curthread, SIGXFSZ);
			}

			if (result < 0) {
				if (total == 0)
					total = result;
				*stop_out = 1;
				goto out;
			}

			/* Stops at end of file, and copies a read chunk out through the pin. */
			if (result == 0) {
				*stop_out = 1;
				goto out;
			}

			if (!writing) {
				error = copyout_pinned(&pins[i], done, buffer,
				    (size_t)result);
				if (error != 0) {
					if (total == 0)
						total = -error;
					*stop_out = 1;
					goto out;
				}
			}

			/* Stops on a limit, a short transfer, or a non-seekable file. */
			done += (size_t)result;
			total += result;
			if (limited) {
				*stop_out = 1;
				goto out;
			}

			if ((size_t)result < chunk) {
				*stop_out = 1;
				goto out;
			}

			if (!writing && (file->f_inode == NULL ||
			    (file->f_inode->i_type != INODE_REG &&
			     file->f_inode->i_type != INODE_BLOCK))) {
				*stop_out = 1;
				goto out;
			}

			if ((done < length || i + 1 < count) &&
			    curthread != NULL &&
			    signal_terminating_pending(curthread)) {
				*stop_out = 1;
				goto out;
			}
		}
	}

	goto out;

/* Closes the transfer and releases every pin and buffer it held. */
fail:
	total = -error;
	*stop_out = 1;
out:
	if (io_started)
		total = file_io_complete(&io, total);
	syscall_io_buffer_release(file, buffer, small_buffer, capacity);
	while (pinned != 0) {
		pinned--;
		uaccess_unpin(&pins[pinned]);
	}

	/* Gives back the pins that came from the heap. */
	if (pins != stack_pins)
		kern_free(pins);

	/* Reports the bytes moved, or why none were. */
	return total;
}

/* Prepares and transfers readv(2) or writev(2) on a prepared or delegated file, consuming outer. */
static SYSCALL_EXT intptr_t
syscall_vector_prepared(
	struct process *process,
	struct file *outer,
	const struct syscall_iovec *vectors,
	int count,
	size_t total_length,
	int writing,
	const struct ucred *cred)
{
	struct syscall_iovec piece_vecs[SYSCALL_VECTORS];
	struct file *content;
	size_t done;
	size_t vec_offset;
	size_t next_offset;
	size_t piece_len;
	size_t avail;
	size_t take;
	unsigned how;
	unsigned attempt;
	int outer_flags;
	int split;
	int vec_index;
	int next_index;
	int piece_count;
	int has_keeper;
	int stop;
	int error;
	intptr_t piece_result;
	intptr_t result;

	/* Checks read or write access on the outer handle before any prepare or pin. */
	outer_flags = file_status_flags_get(outer);
	if (writing) {
		if (!file_access_writable(outer_flags)) {
			(void)file_close(outer);
			return -EBADF;
		}

		how = FILE_PREPARE_WRITE;
	} else {
		if (!file_access_readable(outer_flags)) {
			(void)file_close(outer);
			return -EBADF;
		}

		how = FILE_PREPARE_READ;
	}

	/* Directories cannot be read or written as byte streams. */
	if (outer->f_inode != NULL && outer->f_inode->i_type == INODE_DIR) {
		(void)file_close(outer);
		return -EISDIR;
	}

	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	vec_index = 0;
	vec_offset = 0;
	do {
		/* Builds the next vector slice of at most one prepare chunk. */
		piece_count = 0;
		piece_len = 0;
		next_index = vec_index;
		next_offset = vec_offset;
		while (next_index < count) {
			avail = (size_t)vectors[next_index].length - next_offset;
			if (avail == 0) {
				if (total_length == 0) {
					piece_vecs[piece_count].base =
					    vectors[next_index].base;
					piece_vecs[piece_count].length = 0;
					piece_count++;
				}

				next_index++;
				next_offset = 0;
				continue;
			}

			if (split && piece_len == SYSCALL_PREPARE_CHUNK)
				break;
			take = avail;
			if (split && take > SYSCALL_PREPARE_CHUNK - piece_len)
				take = SYSCALL_PREPARE_CHUNK - piece_len;
			piece_vecs[piece_count].base =
			    vectors[next_index].base + next_offset;
			piece_vecs[piece_count].length = take;
			piece_count++;
			piece_len += take;
			next_offset += take;
			if (next_offset == (size_t)vectors[next_index].length) {
				next_index++;
				next_offset = 0;
			}

			if (split && piece_len == SYSCALL_PREPARE_CHUNK)
				break;
		}

		/* Prepares before pinning and retries keeper EAGAIN up to the cap. */
		piece_result = 0;
		stop = 0;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, how, (off_t)-1,
						   piece_len);
			if (error != 0) {
				if (error == EAGAIN)
					error = EIO;
				(void)file_close(content);
				piece_result = -error;
				break;
			}

			has_keeper = content->f_keeper != NULL;
			stop = 0;
			piece_result = syscall_vector_once(process,
							   content,
							   piece_vecs,
							   piece_count,
							   piece_len,
							   writing,
							   cred,
							   &stop);
			(void)file_close(content);
			if (piece_result != -EAGAIN || !has_keeper)
				break;
		}

		/* Exhausted keeper retries report EIO. */
		if (attempt == SYSCALL_PREPARE_EAGAIN_ATTEMPTS &&
		    piece_result == -EAGAIN)
			piece_result = -EIO;
		if (piece_result < 0) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = piece_result;
			break;
		}

		done += (size_t)piece_result;
		result = (intptr_t)done;
		if (stop || (size_t)piece_result < piece_len)
			break;
		vec_index = next_index;
		vec_offset = next_offset;
		if (done < total_length && curthread != NULL &&
		    signal_terminating_pending(curthread))
			break;
	} while (done < total_length);

	(void)file_close(outer);
	return result;
}

/* Handles readv(2) and writev(2) through a bounce buffer. */
static SYSCALL_EXT intptr_t
sys_vector_call(
	const uintptr_t args[6],
	int writing)
{
	struct syscall_iovec vectors[SYSCALL_VECTORS];
	struct process *process;
	struct file *file;
	size_t total_length;
	int count;
	int i;
	int stop;
	int error;
	intptr_t total;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	count = (int)args[2];

	/* Validates the descriptor table and vector arguments before lookup. */
	if (process == NULL || process->fd == NULL)
		return -EBADF;
	if (count < 0 || count > SYSCALL_VECTORS)
		return -EINVAL;
	if (count == 0)
		return 0;
	if ((size_t)count > SIZE_MAX / sizeof(vectors[0]))
		return -EOVERFLOW;
	error = copyin(args[1], vectors, (size_t)count * sizeof(vectors[0]));
	if (error != 0)
		return -error;

	/* Sums the requested length and rejects an SSIZE_MAX overflow. */
	total_length = 0;
	for (i = 0; i < count; i++) {
		if (vectors[i].length >
		    (uint64_t)SSIZE_MAX - (uint64_t)total_length)
			return -EINVAL;
		total_length += (size_t)vectors[i].length;
	}

	/* Resolves the open file once before any prepare or pin. */
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/* Prepared or delegated files enter content before pinning. */
	if (syscall_file_needs_content_enter(file)) {
		return syscall_vector_prepared(process, file, vectors, count,
					       total_length, writing, cred);
	}

	/* Ordinary files pin and transfer directly without splitting or retry. */
	total = syscall_vector_once(process, file, vectors, count, total_length,
				    writing, cred, &stop);
	(void)file_close(file);
	return total;
}

/* Handles fsync(2) and fdatasync(2). */
static intptr_t
sys_fsync_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	int error;

	process = current_process();
	if (process != NULL)
		file = filedesc_get_ref(process->fd, (int)args[0]);
	else
		file = NULL;

	/* Uses one drain and observer owner for both direct and syscall fsync. */
	if (file == NULL)
		error = EBADF;
	else if (file_vm_inode(file) == NULL)
		error = EINVAL;
	else
		error = file_fsync(file);
	if (file != NULL)
		(void)file_close(file);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles stat(2), lstat(2), and fstatat(2). */
static intptr_t
sys_stat_path_call(
	const uintptr_t args[6],
	int at,
	int nofollow)
{
	struct process *process;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *held;
	struct path path;
	struct stat status;
	char *pathname;
	uintptr_t pathname_address;
	uintptr_t status_address;
	int descriptor;
	int dirfd;
	int external;
	unsigned attempt;
	unsigned namei_flags;
	int error;

	/* Reads the arguments from where this entry point puts them. */
	process = current_process();
	held = NULL;
	namei_flags = 0;
	if (at) {
		pathname_address = args[1];
		status_address = args[2];
		dirfd = (int)args[0];
	} else {
		pathname_address = args[0];
		status_address = args[1];
		dirfd = AT_FDCWD;
	}

	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;
	if (at && ((int)args[3] & ~AT_SYMLINK_NOFOLLOW) != 0)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return -ENOMEM;

	/* Resolves the lookup context once for the path. */
	error = copyinstr(pathname_address, pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0 && pathname[0] == '/') {
		context = process->cwdi;
		held = NULL;
	} else if (error == 0) {
		error = syscall_context_at(process, dirfd, &temporary, &context,
		    &held);
	}

	/* Walks to the path and queries attributes, retrying ESTALE on external mounts. */
	if (error == 0) {
		if (nofollow ||
		    (at && ((int)args[3] & AT_SYMLINK_NOFOLLOW) != 0))
			namei_flags = NAMEI_NOFOLLOW_FINAL;
		for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
		     attempt++) {
			error = namei_path_flags_at(context, pathname,
						    namei_flags, &path);
			if (error != 0)
				break;

			/*
			 * A /dev/fd node reports the file its descriptor holds
			 * unless the link is not followed, when it reports
			 * itself as a link; anything else reports its own
			 * attributes.
			 */
			external = 0;
			if (path.p_inode->i_descriptor_alias != 0U &&
			    namei_flags == NAMEI_NOFOLLOW_FINAL) {
				error = descriptor_link_getattr(process,
								path.p_inode,
								&status);
			} else if (path.p_inode->i_descriptor_alias != 0U) {
				descriptor =
				    (int)(path.p_inode->i_rdev & 0xffffU);
				error = descriptor_getattr(process, descriptor,
							   &status);
			} else {
				external = syscall_mount_is_external(
				    path.p_mount);
				error = inode_getattr(path.p_inode, &status);
			}

			path_release(&path);
			if (error == ESTALE && external) {
				if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
					error = ENOENT;
					break;
				}

				continue;
			}

			break;
		}
	}

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);

	if (error == 0)
		error = copyout(&status, status_address, sizeof(status));
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles truncate(2) and ftruncate(2). */
static intptr_t
sys_truncate_call(
	const uintptr_t args[6],
	int by_fd)
{
	struct process *process;
	struct inode *inode;
	struct path path;
	struct file *file;
	char *pathname;
	off_t length;
	unsigned attempt;
	int external;
	int error;
	int limit_exceeded;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	length = (off_t)args[1];
	limit_exceeded = 0;

	if (process == NULL || length < 0)
		return -EINVAL;

	/* Descriptor-based ftruncate delegates through the open file description. */
	if (by_fd) {
		file = filedesc_get_ref(process->fd, (int)args[0]);
		if (file == NULL)
			return -EBADF;
		if (!file_access_writable(file_status_flags_get(file))) {
			(void)file_close(file);
			return -EINVAL;
		}

		error = file_truncate_limited_cred(
		    file,
		    length,
		    resource_limit_current(process, RLIMIT_FSIZE),
		    cred,
		    &limit_exceeded);
		if (limit_exceeded)
			(void)signal_send_thread(curthread, SIGXFSZ);
		(void)file_close(file);
		if (error != 0)
			return -error;

		/* Succeeded. */
		return 0;
	}

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return -ENOMEM;

	/* Reads the path from the caller. */
	error = copyinstr(args[0], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error != 0) {
		kern_path_buffer_put(pathname);
		return -error;
	}

	/* Walks to the path and truncates, retrying ESTALE on external mounts. */
	for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
	     attempt++) {
		limit_exceeded = 0;
		error = namei_path_at(process->cwdi, pathname, &path);
		if (error != 0)
			break;
		external = syscall_mount_is_external(path.p_mount);
		inode = path.p_inode;

		/* Truncates a writable regular file under the size limit. */
		if (inode == NULL || inode->i_type != INODE_REG) {
			if (inode != NULL && inode->i_type == INODE_DIR)
				error = EISDIR;
			else
				error = EINVAL;
		} else {
			/*
			 * A path holds no write access of its own, so it takes
			 * it for the call: a file an exec image maps is refused.
			 */
			error = vfs_access(inode, cred, W_OK);
			if (error == 0)
				error = inode_write_access_begin(inode);
			if (error == 0) {
				error = inode_truncate_limited_cred(
				    inode,
				    length,
				    resource_limit_current(process,
							   RLIMIT_FSIZE),
				    cred,
				    &limit_exceeded);
				inode_write_access_end(inode);
			}
		}

		path_release(&path);
		if (error == ESTALE && external) {
			if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
				error = ENOENT;
				break;
			}

			continue;
		}

		break;
	}

	/* Gives the buffer back and signals a caller that hit the size limit. */
	kern_path_buffer_put(pathname);
	if (limit_exceeded)
		(void)signal_send_thread(curthread, SIGXFSZ);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/*
 * Gives the error of a call that asks for a free name (mkdir, link, symlink,
 * mknod, a rename that may not replace) when the parent lookup refused the
 * last component: EEXIST when it is . or .., or the path is the root, and the
 * whole path resolves (the directory is there, as mkdir -p expects), the
 * lookup's own error when it does not, and EINVAL for any other refusal.
 */
static SYSCALL_EXT int
taken_dot_error(
	struct cwdinfo *context,
	const char *pathname)
{
	struct path existing;
	size_t length;
	size_t start;
	int dot;
	int dot_dot;
	int error;

	/* The last component, trailing slashes ignored. */
	length = kern_strlen(pathname);
	while (length > 1 && pathname[length - 1U] == '/')
		length--;
	start = length;
	while (start > 0 && pathname[start - 1U] != '/')
		start--;

	/*
	 * Only ., .., and the root (slashes alone, so no last component) are
	 * refused for being there already.
	 */
	dot = 0;
	if (length > 0U && length == start)
		dot = 1;
	if (length - start == 1U && pathname[start] == '.')
		dot = 1;
	dot_dot = 0;
	if (length - start == 2U && pathname[start] == '.' && pathname[start + 1U] == '.')
		dot_dot = 1;
	if (!dot && !dot_dot)
		return EINVAL;

	/* The whole path must resolve for the directory to be there. */
	path_init(&existing);
	error = namei_path_at(context, pathname, &existing);
	if (error != 0)
		return error;
	path_release(&existing);

	/* Succeeded: the directory exists. */
	return EEXIST;
}

/*
 * Gives the error of a call that makes a name (link, symlink, mknod) when it
 * failed: EEXIST when a permission or a read-only mount refused it but the
 * name is taken, as mkdir answers, and the same error otherwise.  The caller
 * may search the directory, as the lookup of it asked, so this tells nothing new.
 */
static SYSCALL_EXT int
taken_name_error(
	struct inode *directory,
	const struct componentname *name,
	int error)
{
	struct inode *existing;
	int lookup;

	/* Leaves a success, and a failure that is not a refusal, as they are. */
	if (error != EACCES && error != EPERM && error != EROFS)
		return error;

	/* Looks for the name; when there is none the refusal stands. */
	lookup = inode_lookup(directory, name, &existing);
	if (lookup != 0)
		return error;
	inode_release(existing);

	/* Reports the taken name. */
	return EEXIST;
}

/* Performs mkdir, unlink, rmdir, or rename with resolved parents. */
static SYSCALL_EXT intptr_t
sys_mutation_common(
	uint32_t number,
	int old_dirfd,
	uintptr_t old_address,
	uintptr_t option,
	int new_dirfd,
	uintptr_t new_address)
{
	struct process *process;
	struct ucred *credential;
	struct cwdinfo temporary;
	struct cwdinfo other_temporary;
	struct cwdinfo *context;
	struct cwdinfo *other_context;
	struct file *held;
	struct file *other_held;
	struct path parent;
	struct path other_parent;
	struct componentname name;
	struct componentname other_name;
	struct inode_creation_request creation;
	struct inode *created;
	struct inode *source;
	struct inode *target;
	char *pathname;
	char *other_pathname;
	char storage[NAME_MAX + 1U];
	char other_storage[NAME_MAX + 1U];
	mode_t process_umask;
	unsigned attempt;
	int error;
	int other_valid;
	int other_context_ready;
	int tx_entered;
	int external;
	int post_lookup;
	struct inode *victim;
	int target_error;
	int same_file;
	int respelled;
	struct inode *replaced;

	/* Starts with nothing resolved and nothing held. */
	process = current_process();
	credential = NULL;
	pathname = NULL;
	other_pathname = NULL;
	other_context = NULL;
	held = NULL;
	other_held = NULL;
	other_context_ready = 0;

	/* Refuses the call without a current directory to walk from. */
	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Pins the credentials and the mask the walk applies. */
	credential = cred_process_ref(process);
	if (credential == NULL)
		return -EINVAL;
	process_umask = process->umask;

	/* Takes the buffer the first path is read into, then reads it. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL) {
		error = ENOMEM;
	} else {
		error = copyinstr(old_address, pathname,
		    KERN_PATH_BUFFER_BYTES, NULL);
	}

	if (error != 0)
		goto out_held;

	/* Resolves the lookup context of the first path once. */
	if (pathname[0] == '/') {
		context = process->cwdi;
	} else {
		error = syscall_context_at(process, old_dirfd, &temporary,
		    &context, &held);
		if (error != 0)
			goto out_held;
	}

	/* Resolves parents and performs the mutation, retrying ESTALE on external mounts. */
	for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
	     attempt++) {
		created = NULL;
		source = NULL;
		target = NULL;
		other_valid = 0;
		tx_entered = 0;
		external = 0;
		post_lookup = 0;

		error = namei_parent_path_at(context, pathname, &parent, &name,
		    storage);

		/*
		 * mkdir of the root, . or .. names a directory that is there:
		 * EEXIST, as POSIX says.  unlink answers EPERM for it, as for
		 * any other directory.
		 */
		if (error == EINVAL &&
		    (number == KERN_SYS_mkdir || number == KERN_SYS_unlink))
			error = taken_dot_error(context, pathname);
		if (error == EEXIST && number == KERN_SYS_unlink)
			error = EPERM;
		if (error != 0)
			break;
		external = syscall_mount_is_external(parent.p_mount);

		/* Performs the operation under the mount's namespace transaction. */
		if (number == KERN_SYS_mkdir) {
			post_lookup = 1;
			mount_vfs_transaction_enter(parent.p_mount);

			/*
			 * A name that is there already is EEXIST before the
			 * parent's write permission is asked, as POSIX systems
			 * answer: mkdir -p passes over read-only ancestors.
			 */
			error = inode_lookup(parent.p_inode, &name, &victim);
			if (error == 0) {
				inode_release(victim);
				error = EEXIST;
			} else if (error == ENOENT) {
				error = 0;
			}

			/* A name that is not there yet is made, when the caller may write the parent. */
			if (error == 0) {
				error = inode_creation_request_user(
				    parent.p_inode,
				    credential,
				    INODE_DIR,
				    ((mode_t)option & 07777U) & ~process_umask,
				    0,
				    NULL,
				    &creation);
			}

			if (error == 0) {
				error = inode_mkdir(parent.p_inode, &name,
						    &creation, &created);
			}

			mount_vfs_transaction_leave(parent.p_mount);
		} else if (number == KERN_SYS_unlink ||
		    number == KERN_SYS_rmdir) {
			post_lookup = 1;
			mount_vfs_transaction_enter(parent.p_mount);
			error = mount_namespace_check_name(parent.p_inode,
							   &name);
			if (error == 0)
				error = inode_lookup(parent.p_inode, &name,
						     &victim);
			if (error == 0) {
				error = vfs_may_remove(parent.p_inode, victim,
						       credential);
				inode_release(victim);
			}

			/* Removes the name, as a file or as a directory. */
			if (error == 0) {
				if (number == KERN_SYS_unlink)
					error = inode_unlink(parent.p_inode,
							     &name);
				else
					error = inode_rmdir(parent.p_inode,
							    &name);
			}

			mount_vfs_transaction_leave(parent.p_mount);
		} else {
			/* Reads the second path once on the first attempt. */
			if (other_pathname == NULL) {
				other_pathname = kern_path_buffer_get();
				if (other_pathname == NULL) {
					error = ENOMEM;
				} else {
					error = copyinstr(
					    new_address,
					    other_pathname,
					    KERN_PATH_BUFFER_BYTES,
					    NULL);
				}
			}

			/* Resolves the second lookup context once. */
			if (error == 0 && !other_context_ready) {
				if (other_pathname[0] == '/') {
					other_context = process->cwdi;
					other_context_ready = 1;
				} else {
					error = syscall_context_at(
					    process,
					    new_dirfd,
					    &other_temporary,
					    &other_context,
					    &other_held);
					if (error == 0)
						other_context_ready = 1;
				}
			}

			/* A rename resolves the second parent on the same mount. */
			if (error == 0) {
				error = namei_parent_path_at(other_context,
							     other_pathname,
							     &other_parent,
							     &other_name,
							     other_storage);
				if (error == 0)
					other_valid = 1;

				/* A rename that may not replace finds the root, . and .. taken. */
				if (error == EINVAL &&
				    (option & RENAME_NOREPLACE) != 0)
					error = taken_dot_error(other_context,
								other_pathname);
			}

			/* Resolves both ends of a rename inside one file system. */
			if (error == 0 && parent.p_mount != other_parent.p_mount)
				error = EXDEV;
			if (error == 0) {
				post_lookup = 1;
				mount_vfs_transaction_enter(parent.p_mount);
				tx_entered = 1;
				error = mount_namespace_check_name(
				    parent.p_inode, &name);
			}

			if (error == 0) {
				error = mount_namespace_check_name(
				    other_parent.p_inode, &other_name);
			}

			if (error == 0) {
				error = inode_lookup(parent.p_inode, &name,
						     &source);
			}

			if (error == 0) {
				target_error = inode_lookup(
				    other_parent.p_inode, &other_name, &target);
				if (target_error != 0 && target_error != ENOENT)
					error = target_error;
			}

			/* Two names of one file leave nothing to remove or replace, so the directories need not be writable. */
			same_file = 0;
			if (error == 0 && target != NULL &&
			    target->i_mount == source->i_mount &&
			    target->i_ino == source->i_ino)
				same_file = 1;

			/* A new spelling of the name writes the directory, as a rename to a free name does. */
			replaced = target;
			respelled = 0;
			if (same_file) {
				respelled = inode_rename_respells(parent.p_inode,
								  &name,
								  other_parent.p_inode,
								  &other_name,
								  source,
								  target);
			}

			if (respelled) {
				same_file = 0;
				replaced = NULL;
			}

			/* Checks the rename against the caller's credentials; a taken name that may not be replaced is said first. */
			if (error == 0 && !same_file) {
				error = vfs_may_rename(parent.p_inode,
						       source,
						       other_parent.p_inode,
						       replaced,
						       credential);
				if (error != 0 && replaced != NULL &&
				    (option & RENAME_NOREPLACE) != 0)
					error = EEXIST;
			}

			/* Performs the rename. */
			if (error == 0) {
				error = inode_rename(parent.p_inode,
						     &name,
						     other_parent.p_inode,
						     &other_name,
						     (unsigned)option);
				if (error == 0) {
					namecache_remove(other_parent.p_inode,
							 &other_name);
				}
			}

			/* Releases everything this rename attempt resolved. */
			if (target != NULL)
				inode_release(target);
			if (source != NULL)
				inode_release(source);
			if (tx_entered)
				mount_vfs_transaction_leave(parent.p_mount);
			if (other_valid)
				path_release(&other_parent);
		}

		/* Releases what this attempt created or held and invalidates the name. */
		if (created != NULL)
			inode_release(created);
		if (error == 0)
			namecache_remove(parent.p_inode, &name);
		path_release(&parent);

		if (error == ESTALE && external && post_lookup) {
			if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
				error = ENOENT;
				break;
			}

			continue;
		}

		break;
	}

out_held:

	/* Gives the path buffers and lookup contexts back. */
	if (other_pathname != NULL)
		kern_path_buffer_put(other_pathname);
	if (other_context_ready)
		syscall_context_release(&other_temporary, other_held);
	if (other_held != NULL)
		(void)file_close(other_held);
	kern_path_buffer_put(pathname);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);
	if (credential != NULL)
		cred_release(credential);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles mkdir(2), unlink(2), rmdir(2), and rename(2). */
static intptr_t
sys_mutation_call(
	uint32_t number,
	const uintptr_t args[6])
{
	intptr_t result;
	uintptr_t option;

	/* Only mkdir has a mode argument; rename's second argument is a path. */
	option = number == KERN_SYS_mkdir ? args[1] : 0;
	result = sys_mutation_common(number, AT_FDCWD, args[0], option,
		AT_FDCWD, args[1]);
	return result;
}

/* Handles mkdirat(2), unlinkat(2), and renameat(2). */
static intptr_t
sys_mutation_at_call(
	uint32_t number,
	const uintptr_t args[6])
{
	uint32_t operation;
	intptr_t result;

	/* Creates a directory relative to the descriptor. */
	if (number == KERN_SYS_mkdirat) {
		result = sys_mutation_common(KERN_SYS_mkdir, (int)args[0],
			args[1], args[2], AT_FDCWD, 0);
		return result;
	}

	/* Removes a file or a directory, as the flag asks. */
	if (number == KERN_SYS_unlinkat) {
		if ((args[2] & ~AT_REMOVEDIR) != 0)
			return -EINVAL;
		if ((args[2] & AT_REMOVEDIR) != 0)
			operation = KERN_SYS_rmdir;
		else
			operation = KERN_SYS_unlink;
		result = sys_mutation_common(operation, (int)args[0],
			args[1], 0, AT_FDCWD, 0);
		return result;
	}

	/* Validates the new ABI without changing renameat's four arguments. */
	if (number == KERN_SYS_renameat2) {
		if ((args[4] & ~(uintptr_t)RENAME_NOREPLACE) != 0)
			return -EINVAL;
		result = sys_mutation_common(KERN_SYS_rename, (int)args[0],
		    args[1], args[4], (int)args[2], args[3]);
		return result;
	}

	/* Renames across the two named directories. */
	result = sys_mutation_common(KERN_SYS_rename, (int)args[0], args[1],
		0, (int)args[2], args[3]);
	return result;
}

/* Handles umask(2). */
static intptr_t
sys_umask_call(
	const uintptr_t args[6])
{
	struct process *process;
	mode_t old;

	/* Refuses the call outside a process context. */
	process = current_process();
	if (process == NULL)
		return -EINVAL;

	/* Installs the new mask and reports the old one. */
	old = process->umask;
	process->umask = (mode_t)args[0] & 0777U;
	return old;
}

/* Handles getuid(2), geteuid(2), getgid(2), getegid(2), and getgroups(2). */
static intptr_t
sys_cred_get_call(
	uint32_t number,
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *cred;
	intptr_t result;
	int error;

	/* Takes a reference on the credentials to read. */
	process = current_process();
	if (process != NULL)
		cred = cred_current_ref();
	else
		cred = NULL;
	error = 0;

	/* Refuses the call outside a process context. */
	if (cred == NULL)
		return -EINVAL;

	/* Reports the identity the call number names. */
	switch (number) {
	case KERN_SYS_getuid:
		result = cred->ruid;
		break;
	case KERN_SYS_geteuid:
		result = cred->euid;
		break;
	case KERN_SYS_getgid:
		result = cred->rgid;
		break;
	case KERN_SYS_getegid:
		result = cred->egid;
		break;
	case KERN_SYS_getgroups:
		/* A zero count only asks for the group count. */
		if ((int)args[0] < 0 ||
		    ((unsigned)args[0] != 0 &&
		    (unsigned)args[0] < cred->ngroups)) {
			error = EINVAL;
			break;
		}

		/* Copies the groups out when the caller supplied room, and reports the count. */
		if (args[0] != 0)
			error = copyout(cred->groups, args[1],
			    cred->ngroups * sizeof(cred->groups[0]));
		result = cred->ngroups;
		break;
	default:
		error = EINVAL;
		result = 0;
		break;
	}

	cred_release(cred);
	if (error != 0)
		return -error;
	return result;
}

/* Tests whether a credential may adopt a user id. */
static int
uid_permitted(
	const struct ucred *cred,
	uid_t id)
{
	if (cred_is_superuser(cred))
		return 1;
	if (id == cred->ruid)
		return 1;
	if (id == cred->euid)
		return 1;
	if (id == cred->suid)
		return 1;
	return 0;
}

/* Tests whether a credential may adopt a group id. */
static int
gid_permitted(
	const struct ucred *cred,
	gid_t id)
{
	if (cred_is_superuser(cred))
		return 1;
	if (id == cred->rgid)
		return 1;
	if (id == cred->egid)
		return 1;
	if (id == cred->sgid)
		return 1;
	return 0;
}

/* Handles getresuid(2) and getresgid(2). */
static intptr_t
sys_cred_getres_call(
	uint32_t number,
	const uintptr_t args[6])
{
	struct uaccess_pin pins[3];
	struct ucred *cred;
	uint32_t values[3];
	size_t i;
	int error;

	error = 0;

	/* Pins all three outputs before reading the credential. */
	kern_memset(pins, 0, sizeof(pins));
	for (i = 0; i < 3; i++) {
		error = uaccess_pin(args[i], sizeof(values[i]), HAL_SPACE_WRITE,
		    &pins[i]);
		if (error != 0)
			break;
	}

	/* Takes the three identities the call number names. */
	if (error == 0)
		cred = cred_current_ref();
	else
		cred = NULL;
	if (error == 0 && cred == NULL)
		error = EINVAL;
	if (error == 0 && number == KERN_SYS_getresuid) {
		values[0] = cred->ruid;
		values[1] = cred->euid;
		values[2] = cred->suid;
	} else if (error == 0 && number == KERN_SYS_getresgid) {
		values[0] = cred->rgid;
		values[1] = cred->egid;
		values[2] = cred->sgid;
	} else if (error == 0) {
		error = EINVAL;
	}

	for (i = 0; error == 0 && i < 3; i++)
		error = copyout_pinned(&pins[i], 0, &values[i], sizeof(values[i]));
	cred_release(cred);
	for (i = 0; i < 3; i++)
		uaccess_unpin(&pins[i]);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles getentropy(2). */
static intptr_t
sys_getentropy_call(
	const uintptr_t args[6])
{
	struct uaccess_pin pin;
	uint8_t entropy[GETENTROPY_MAX];
	size_t size;
	int error;

	size = (size_t)args[1];

	/* Rejects a request larger than one draw may be. */
	kern_memset(&pin, 0, sizeof(pin));
	if (size > GETENTROPY_MAX)
		return -EINVAL;

	/* Draws nothing for an empty request. */
	if (size == 0U)
		return 0;

	/* Pins the buffer for the whole draw. */
	error = uaccess_pin(args[0], size, HAL_SPACE_WRITE, &pin);
	if (error != 0)
		return -error;

	/* Draws the bytes once seeded, copies them out, and erases the staging. */
	error = kern_random_read(entropy, size, KERN_RANDOM_WAIT);
	if (error == 0)
		error = copyout_pinned(&pin, 0, entropy, size);
	kern_memset_explicit(entropy, 0, sizeof(entropy));
	uaccess_unpin(&pin);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Copies between two pinned user objects in bounded chunks. */
static int
user_atomic_copy(
	const struct uaccess_pin *source,
	struct uaccess_pin *destination,
	size_t size)
{
	uint8_t bytes[SYSCALL_ATOMIC_CHUNK];
	size_t offset;
	int error;
	size_t amount;

	/* Moves the object through a bounded staging buffer. */
	offset = 0;
	while (offset < size) {
		amount = size - offset;
		if (amount > sizeof(bytes))
			amount = sizeof(bytes);
		error = copyin_pinned(source, offset, bytes, amount);
		if (error == 0)
			error = copyout_pinned(destination, offset, bytes, amount);
		if (error != 0)
			return error;
		offset += amount;
	}

	/* Reports that the whole object was moved. */
	return 0;
}

/* Compares two pinned user objects in bounded chunks. */
static int
user_atomic_equal(
	const struct uaccess_pin *left,
	const struct uaccess_pin *right,
	size_t size,
	int *equal)
{
	uint8_t left_bytes[SYSCALL_ATOMIC_CHUNK];
	uint8_t right_bytes[SYSCALL_ATOMIC_CHUNK];
	size_t offset;
	int error;
	size_t amount;

	offset = 0;
	*equal = 1;
	while (offset < size) {
		amount = size - offset;
		if (amount > sizeof(left_bytes))
			amount = sizeof(left_bytes);
		error = copyin_pinned(left, offset, left_bytes, amount);
		if (error == 0)
			error = copyin_pinned(right, offset, right_bytes, amount);
		if (error != 0)
			return error;
		if (kern_memcmp(left_bytes, right_bytes, amount) != 0) {
			*equal = 0;
			return 0;
		}

		offset += amount;
	}

	return 0;
}

/* Handles the atomic(2) fallback for non-lock-free objects. */
static intptr_t
sys_atomic_call(
	const uintptr_t args[6])
{
	struct uaccess_pin object;
	struct uaccess_pin first;
	struct uaccess_pin second;
	size_t size;
	unsigned operation;
	uint32_t object_prot;
	uint32_t first_prot;
	uint32_t second_prot;
	int equal;
	int error;

	size = (size_t)args[3];
	operation = (unsigned)args[4];
	second_prot = 0;
	equal = 0;

	/* Pins every operand with the access its operation needs. */
	kern_memset(&object, 0, sizeof(object));
	kern_memset(&first, 0, sizeof(first));
	kern_memset(&second, 0, sizeof(second));
	if (size == 0 ||
	    operation > KERN_ATOMIC_COMPARE_EXCHANGE ||
	    args[0] == 0 ||
	    args[1] == 0 ||
	    (operation >= KERN_ATOMIC_EXCHANGE && args[2] == 0))
		return -EINVAL;
	if (operation == KERN_ATOMIC_LOAD)
		object_prot = HAL_SPACE_READ;
	else if (operation == KERN_ATOMIC_STORE)
		object_prot = HAL_SPACE_WRITE;
	else
		object_prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
	if (operation == KERN_ATOMIC_LOAD)
		first_prot = HAL_SPACE_WRITE;
	else if (operation == KERN_ATOMIC_COMPARE_EXCHANGE)
		first_prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
	else
		first_prot = HAL_SPACE_READ;
	if (operation == KERN_ATOMIC_EXCHANGE)
		second_prot = HAL_SPACE_WRITE;
	else if (operation == KERN_ATOMIC_COMPARE_EXCHANGE)
		second_prot = HAL_SPACE_READ;
	error = uaccess_pin(args[0], size, object_prot, &object);
	if (error == 0)
		error = uaccess_pin(args[1], size, first_prot, &first);
	if (error == 0 && second_prot != 0)
		error = uaccess_pin(args[2], size, second_prot, &second);
	if (error != 0)
		goto out;

	/*
	 * One kernel mutex covers every non-lock-free atomic object,
	 * including shared mappings seen at different virtual addresses by
	 * two processes.  Pins make every backing page resident before the
	 * transaction starts.
	 *
	 * The full barriers right after the lock and right before the unlock
	 * make every libcall operation a full fence on both sides, which is
	 * what a seq_cst operation needs.  The mutex alone is only acquire and
	 * release; without the barrier an inline seq_cst store of the caller
	 * can still sit in its store buffer while this operation reads the
	 * object (store to load reordering, BUG-853).
	 */
	mutex_lock(&user_atomic_lock);
	hal_mb();

	/* Runs the requested operation with the objects pinned and the lock held. */
	switch (operation) {
	case KERN_ATOMIC_LOAD:
		error = user_atomic_copy(&object, &first, size);
		break;
	case KERN_ATOMIC_STORE:
		error = user_atomic_copy(&first, &object, size);
		break;
	case KERN_ATOMIC_EXCHANGE:
		error = user_atomic_copy(&object, &second, size);
		if (error == 0)
			error = user_atomic_copy(&first, &object, size);
		break;
	case KERN_ATOMIC_COMPARE_EXCHANGE:
		error = user_atomic_equal(&object, &first, size, &equal);
		if (error == 0 && equal)
			error = user_atomic_copy(&second, &object, size);
		else if (error == 0)
			error = user_atomic_copy(&object, &first, size);
		break;
	default:
		error = EINVAL;
		break;
	}

	hal_mb();
	mutex_unlock(&user_atomic_lock);

/* Releases the pins and reports the outcome, or the comparison result. */
out:
	uaccess_unpin(&second);
	uaccess_unpin(&first);
	uaccess_unpin(&object);
	if (error != 0)
		return -error;
	if (operation == KERN_ATOMIC_COMPARE_EXCHANGE)
		return equal;
	return 0;
}

/*
 * Applies a credential-setting call to cred, a copy of old, checking the
 * change against old.  Reports EPERM for a change old may not make.
 */
static int
cred_set_compose(
	uint32_t number,
	const uintptr_t args[6],
	const struct ucred *old,
	struct ucred *cred)
{
	uid_t ruid;
	uid_t euid;
	gid_t rgid;
	gid_t egid;
	uid_t uids[3];
	gid_t gids[3];
	unsigned i;
	int error;

	/* Applies the change the call number names. */
	switch (number) {
	case KERN_SYS_setuid:
		if (!uid_permitted(old, (uid_t)args[0])) {
			error = EPERM;
			break;
		}

		/* The superuser sets all three user identities; anyone else only the effective one. */
		if (cred_is_superuser(old)) {
			cred->ruid = (uid_t)args[0];
			cred->euid = (uid_t)args[0];
			cred->suid = (uid_t)args[0];
		} else {
			cred->euid = (uid_t)args[0];
		}

		/* Sets only the effective user identity. */
		error = 0;
		break;
	case KERN_SYS_seteuid:
		if (!uid_permitted(old, (uid_t)args[0])) {
			error = EPERM;
			break;
		}

		/* Sets the effective user identity. */
		cred->euid = (uid_t)args[0];
		error = 0;
		break;
	case KERN_SYS_setgid:
		if (!gid_permitted(old, (gid_t)args[0])) {
			error = EPERM;
			break;
		}

		/* The superuser sets all three group identities; anyone else only the effective one. */
		if (cred_is_superuser(old)) {
			cred->rgid = (gid_t)args[0];
			cred->egid = (gid_t)args[0];
			cred->sgid = (gid_t)args[0];
		} else {
			cred->egid = (gid_t)args[0];
		}

		/* Sets only the effective group identity. */
		error = 0;
		break;
	case KERN_SYS_setegid:
		if (!gid_permitted(old, (gid_t)args[0])) {
			error = EPERM;
			break;
		}

		/* Sets the effective group identity. */
		cred->egid = (gid_t)args[0];
		error = 0;
		break;
	case KERN_SYS_setreuid:
		ruid = (uid_t)args[0];
		euid = (uid_t)args[1];
		if ((ruid != (uid_t)-1 && !uid_permitted(old, ruid)) ||
		    (euid != (uid_t)-1 && !uid_permitted(old, euid))) {
			error = EPERM;
			break;
		}

		/* Sets whichever of the two user identities the caller named. */
		if (ruid != (uid_t)-1)
			cred->ruid = ruid;
		if (euid != (uid_t)-1)
			cred->euid = euid;

		/* The saved identity follows the effective one when the real one changes or the effective one leaves the real one. */
		if (ruid != (uid_t)-1 ||
		    (euid != (uid_t)-1 && euid != old->ruid))
			cred->suid = cred->euid;
		error = 0;
		break;
	case KERN_SYS_setregid:
		rgid = (gid_t)args[0];
		egid = (gid_t)args[1];
		if ((rgid != (gid_t)-1 && !gid_permitted(old, rgid)) ||
		    (egid != (gid_t)-1 && !gid_permitted(old, egid))) {
			error = EPERM;
			break;
		}

		/* Sets whichever of the two group identities the caller named. */
		if (rgid != (gid_t)-1)
			cred->rgid = rgid;
		if (egid != (gid_t)-1)
			cred->egid = egid;

		/* The saved identity follows the effective one when the real one changes or the effective one leaves the real one. */
		if (rgid != (gid_t)-1 ||
		    (egid != (gid_t)-1 && egid != old->rgid))
			cred->sgid = cred->egid;
		error = 0;
		break;
	case KERN_SYS_setresuid:
		uids[0] = (uid_t)args[0];
		uids[1] = (uid_t)args[1];
		uids[2] = (uid_t)args[2];
		for (i = 0; i < 3; i++) {
			if (uids[i] != (uid_t)-1 && !uid_permitted(old, uids[i])) {
				error = EPERM;
				break;
			}
		}

		/* Sets whichever of the three user identities the caller named. */
		if (i != 3)
			break;
		if (uids[0] != (uid_t)-1)
			cred->ruid = uids[0];
		if (uids[1] != (uid_t)-1)
			cred->euid = uids[1];
		if (uids[2] != (uid_t)-1)
			cred->suid = uids[2];
		error = 0;
		break;
	case KERN_SYS_setresgid:
		gids[0] = (gid_t)args[0];
		gids[1] = (gid_t)args[1];
		gids[2] = (gid_t)args[2];
		for (i = 0; i < 3; i++) {
			if (gids[i] != (gid_t)-1 && !gid_permitted(old, gids[i])) {
				error = EPERM;
				break;
			}
		}

		/* Sets whichever of the three group identities the caller named. */
		if (i != 3)
			break;
		if (gids[0] != (gid_t)-1)
			cred->rgid = gids[0];
		if (gids[1] != (gid_t)-1)
			cred->egid = gids[1];
		if (gids[2] != (gid_t)-1)
			cred->sgid = gids[2];
		error = 0;
		break;
	case KERN_SYS_setgroups:
		if (!cred_is_superuser(old)) {
			error = EPERM;
			break;
		}

		if (args[0] > KERN_NGROUPS_MAX) {
			error = EINVAL;
			break;
		}

		/* Reads the new group list, or empties it. */
		if (args[0] == 0)
			error = 0;
		else
			error = copyin(args[1], cred->groups,
			    (size_t)args[0] * sizeof(cred->groups[0]));
		if (error == 0)
			cred->ngroups = (unsigned)args[0];
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports a change old may not make. */
	if (error != 0)
		return error;

	/* Succeeded: cred holds the change. */
	return 0;
}

/* Handles the credential-setting system calls. */
static intptr_t
sys_cred_set_call(
	uint32_t number,
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *old;
	struct ucred *cred;
	int changed;
	int error;

	/* Refuses the kernel process and a call outside a process. */
	process = current_process();
	if (process == NULL || process == &process0)
		return -EPERM;

	/*
	 * Builds the change from the process's latest credential, and
	 * installs it only while that is still the latest, so that a change
	 * another thread made meanwhile is never lost.
	 */
	for (;;) {
		/* References the latest credential, which the change is built from. */
		old = cred_process_ref(process);
		if (old == NULL)
			return -EPERM;

		/* Copies it to build the change on. */
		cred = cred_copy(old);
		if (cred == NULL) {
			cred_release(old);
			return -ENOMEM;
		}

		/* Applies the change, and installs it; a changed identity marks the process. */
		error = cred_set_compose(number, args, old, cred);
		if (error == 0) {
			changed = cred_ids_differ(old, cred);
			error = process_cred_replace(
				process,
				old,
				cred,
				(unsigned)changed);
		}

		/* Drops the copy when it was not installed, and the reference to the old credential. */
		if (error != 0)
			cred_release(cred);
		cred_release(old);

		/* Builds again only when another thread replaced the credential meanwhile. */
		if (error != EAGAIN)
			break;
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles access(2) with the real credential. */
static intptr_t
sys_access_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct path path;
	struct ucred real;
	char *pathname;
	int error;
	const struct ucred *cred;

	/* Rejects a mode this call does not define. */
	process = current_process();
	cred = cred_current();
	if (process == NULL ||
	    cred == NULL ||
	    ((int)args[1] & ~(R_OK | W_OK | X_OK)) != 0)
		return -EINVAL;

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return -ENOMEM;

	/* Reads the path and walks to it. */
	error = copyinstr(args[0], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = namei_path_at(process->cwdi, pathname, &path);

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);

	/* Tests access against the real identity rather than the effective one. */
	if (error == 0) {
		real = *cred;
		real.euid = real.ruid;
		real.egid = real.rgid;
		error = vfs_access(path.p_inode, &real, (int)args[1]);
		path_release(&path);
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Resolves a user path relative to a dirfd, holding the directory file. */
static SYSCALL_EXT int
sys_resolve_path_at(
	struct process *process,
	int dirfd,
	uintptr_t address,
	unsigned namei_flags,
	struct path *path,
	struct file **held)
{
	struct cwdinfo temporary;
	struct cwdinfo *context;
	char *pathname;
	int error;

	if (process == NULL || process->cwdi == NULL || path == NULL || held == NULL)
		return EINVAL;
	*held = NULL;

	/* Takes the buffer the path is read into. */
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		return ENOMEM;

	/* Reads the path from the caller. */
	error = copyinstr(address, pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error != 0) {
		kern_path_buffer_put(pathname);
		return error;
	}

	/* Takes the directory the path is relative to. */
	if (pathname[0] == '/') {
		context = process->cwdi;
	} else {
		error = syscall_context_at(process, dirfd, &temporary, &context, held);
		if (error != 0) {
			kern_path_buffer_put(pathname);
			return error;
		}
	}

	error = namei_path_flags_at(context, pathname, namei_flags, path);

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);
	syscall_context_release(&temporary, *held);
	if (error != 0 && *held != NULL) {
		(void)file_close(*held);
		*held = NULL;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes an inode reference by descriptor or by path for the xattr calls. */
static int
sys_inode_ref_acquire(
	struct process *process,
	uintptr_t object,
	int by_fd,
	int nofollow,
	struct syscall_inode_ref *reference)
{
	unsigned namei_flags;
	int error;

	/* Refuses the call without descriptors and a current directory. */
	kern_memset(reference, 0, sizeof(*reference));
	if (process == NULL || process->fd == NULL || process->cwdi == NULL)
		return EINVAL;

	/* Takes the inode straight from the descriptor. */
	if (by_fd) {
		reference->file = filedesc_get_ref(process->fd, (int)object);
		if (reference->file == NULL || reference->file->f_inode == NULL) {
			if (reference->file != NULL)
				(void)file_close(reference->file);
			kern_memset(reference, 0, sizeof(*reference));
			return EBADF;
		}

		reference->inode = reference->file->f_inode;
		return 0;
	}

	/* Walks to the path, following the final link unless told not to. */
	if (nofollow)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;
	error = sys_resolve_path_at(process, AT_FDCWD, object, namei_flags,
		&reference->path, &reference->held);
	if (error == 0) {
		reference->inode = reference->path.p_inode;
		reference->has_path = 1;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Releases an inode reference taken by sys_inode_ref_acquire(). */
static void
sys_inode_ref_release(
	struct syscall_inode_ref *reference)
{
	if (reference->has_path)
		path_release(&reference->path);
	if (reference->held != NULL)
		(void)file_close(reference->held);
	if (reference->file != NULL)
		(void)file_close(reference->file);
}

/* Handles getxattr(2), lgetxattr(2), and fgetxattr(2). */
static SYSCALL_EXT intptr_t
sys_getxattr_call(
	const uintptr_t args[6],
	int by_fd,
	int nofollow)
{
	struct process *process;
	struct syscall_inode_ref reference;
	char name[INODE_XATTR_NAME_MAX + 1U];
	void *value;
	ssize_t result;
	size_t size;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	value = NULL;

	/* Rejects a request larger than one attribute may be. */
	size = (size_t)args[3];
	if (process == NULL ||
	    cred == NULL ||
	    size > INODE_XATTR_SIZE_MAX ||
	    (size != 0 && args[2] == 0))
		return -EINVAL;

	/* Reads the attribute name and resolves the inode. */
	error = copyinstr(args[1], name, sizeof(name), NULL);
	if (error == 0)
		error = sys_inode_ref_acquire(process, args[0], by_fd, nofollow,
			&reference);
	if (error != 0)
		return -error;

	/* Allocates the staging the value is read into. */
	if (size != 0) {
		value = kern_malloc(size);
		if (value == NULL) {
			sys_inode_ref_release(&reference);
			return -ENOMEM;
		}
	}

	/* A zero size only asks for the attribute length. */
	result = vfs_getxattr(reference.inode, cred, name, value, size);
	if (result >= 0 && size != 0 && (size_t)result > size) {
		error = ERANGE;
	} else if (result >= 0 && result != 0 && size != 0) {
		error = copyout(value, args[2], (size_t)result);
	} else {
		if (result < 0)
			error = (int)-result;
		else
			error = 0;
	}

	kern_free(value);
	sys_inode_ref_release(&reference);
	if (error != 0)
		return -error;
	return result;
}

/* Handles setxattr(2), lsetxattr(2), and fsetxattr(2). */
static SYSCALL_EXT intptr_t
sys_setxattr_call(
	const uintptr_t args[6],
	int by_fd,
	int nofollow)
{
	struct process *process;
	struct syscall_inode_ref reference;
	char name[INODE_XATTR_NAME_MAX + 1U];
	void *value;
	size_t size;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	value = NULL;

	/* Rejects a value larger than one attribute may be. */
	size = (size_t)args[3];
	if (process == NULL ||
	    cred == NULL ||
	    size > INODE_XATTR_SIZE_MAX ||
	    (size != 0 && args[2] == 0))
		return -EINVAL;

	/* Reads the attribute name and the value that goes with it. */
	error = copyinstr(args[1], name, sizeof(name), NULL);
	if (error == 0 && size != 0) {
		value = kern_malloc(size);
		if (value == NULL)
			error = ENOMEM;
		else
			error = copyin(args[2], value, size);
	}

	/* Resolves the inode the attribute belongs to. */
	if (error == 0)
		error = sys_inode_ref_acquire(process, args[0], by_fd, nofollow,
			&reference);
	if (error == 0) {

		/* Stores the attribute and releases what the walk held. */
		error = vfs_setxattr(reference.inode, cred, name, value,
			size, (unsigned)args[4]);
		sys_inode_ref_release(&reference);
	}

	kern_free(value);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles listxattr(2), llistxattr(2), and flistxattr(2). */
static SYSCALL_EXT intptr_t
sys_listxattr_call(
	const uintptr_t args[6],
	int by_fd,
	int nofollow)
{
	struct process *process;
	struct syscall_inode_ref reference;
	void *list;
	ssize_t result;
	size_t size;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	list = NULL;

	/* Rejects a request larger than one list may be. */
	size = (size_t)args[2];
	if (process == NULL ||
	    cred == NULL ||
	    size > INODE_XATTR_SIZE_MAX ||
	    (size != 0 && args[1] == 0))
		return -EINVAL;

	/* Resolves the inode whose attributes are listed. */
	error = sys_inode_ref_acquire(process, args[0], by_fd, nofollow,
		&reference);
	if (error != 0)
		return -error;

	/* Allocates the staging the list is read into. */
	if (size != 0) {
		list = kern_malloc(size);
		if (list == NULL) {
			sys_inode_ref_release(&reference);
			return -ENOMEM;
		}
	}

	/* A zero size only asks for the list length. */
	result = vfs_listxattr(reference.inode, cred, list, size);
	if (result >= 0 && size != 0 && (size_t)result > size) {
		error = ERANGE;
	} else if (result >= 0 && result != 0 && size != 0) {
		error = copyout(list, args[1], (size_t)result);
	} else {
		if (result < 0)
			error = (int)-result;
		else
			error = 0;
	}

	kern_free(list);
	sys_inode_ref_release(&reference);
	if (error != 0)
		return -error;
	return result;
}

/* Handles removexattr(2), lremovexattr(2), and fremovexattr(2). */
static SYSCALL_EXT intptr_t
sys_removexattr_call(
	const uintptr_t args[6],
	int by_fd,
	int nofollow)
{
	struct process *process;
	struct syscall_inode_ref reference;
	char name[INODE_XATTR_NAME_MAX + 1U];
	int error;
	const struct ucred *cred;

	/* Refuses the call without credentials to check. */
	process = current_process();
	cred = cred_current();
	if (process == NULL || cred == NULL)
		return -EINVAL;

	/* Reads the attribute name and resolves the inode. */
	error = copyinstr(args[1], name, sizeof(name), NULL);
	if (error == 0)
		error = sys_inode_ref_acquire(process, args[0], by_fd, nofollow,
			&reference);
	if (error == 0) {

		/* Removes the attribute and releases what the walk held. */
		error = vfs_removexattr(reference.inode, cred, name);
		sys_inode_ref_release(&reference);
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Tests whether a credential owns an inode or is the superuser. */
static int
inode_chmod_allowed(
	const struct inode *inode,
	const struct ucred *cred)
{
	if (inode == NULL)
		return 0;
	if (cred == NULL)
		return 0;
	if (cred_is_superuser(cred))
		return 1;
	if (cred->euid == inode->i_uid)
		return 1;
	return 0;
}

/* Performs chmod, fchmod, or fchmodat. */
static SYSCALL_EXT intptr_t
sys_chmod_common(
	int dirfd,
	uintptr_t pathname,
	int fd,
	mode_t mode,
	int flags)
{
	struct process *process;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *file;
	struct file *held;
	struct path path;
	struct inode *inode;
	struct stat status;
	char *path_copy;
	unsigned attempt;
	unsigned namei_flags;
	int by_fd;
	int external;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	file = NULL;
	held = NULL;
	by_fd = fd >= 0;

	if (process == NULL ||
	    cred == NULL ||
	    (flags & ~AT_SYMLINK_NOFOLLOW) != 0)
		return -EINVAL;

	/* Descriptor-based fchmod works on the outer inode without ESTALE retry. */
	if (by_fd) {
		file = filedesc_get_ref(process->fd, fd);
		if (file == NULL || file->f_inode == NULL) {
			if (file != NULL)
				(void)file_close(file);
			return -EBADF;
		}

		inode = file->f_inode;
		if (!inode_chmod_allowed(inode, cred)) {
			error = EPERM;
		} else {
			error = inode_getattr(inode, &status);
			if (error == 0) {
				status.st_mode =
				    (status.st_mode & S_IFMT) | (mode & 07777U);
				if (!cred_is_superuser(cred) &&
				    !cred_in_group(cred, inode->i_gid))
					status.st_mode &= ~(mode_t)S_ISGID;
				error = inode_setattr(inode, &status,
						      INODE_ATTR_MODE);
			}
		}

		(void)file_close(file);
		if (error != 0)
			return -error;

		/* Succeeded. */
		return 0;
	}

	if (process->cwdi == NULL)
		return -EINVAL;
	if ((flags & AT_SYMLINK_NOFOLLOW) != 0)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;

	/* Copies the user path and resolves the lookup context once. */
	path_copy = kern_path_buffer_get();
	if (path_copy == NULL)
		return -ENOMEM;
	error = copyinstr(pathname, path_copy, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0 && path_copy[0] == '/') {
		context = process->cwdi;
	} else if (error == 0) {
		error = syscall_context_at(process, dirfd, &temporary, &context,
		    &held);
	}

	/* Resolves the path and applies mode, retrying ESTALE on external mounts. */
	if (error == 0) {
		for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
		     attempt++) {
			error = namei_path_flags_at(context, path_copy,
						    namei_flags, &path);
			if (error != 0)
				break;
			external = syscall_mount_is_external(path.p_mount);
			inode = path.p_inode;

			/* A non-member owner cannot set the set-group-id bit. */
			if (!inode_chmod_allowed(inode, cred)) {
				error = EPERM;
			} else {
				error = inode_getattr(inode, &status);
				if (error == 0) {
					status.st_mode =
					    (status.st_mode & S_IFMT) |
					    (mode & 07777U);
					if (!cred_is_superuser(cred) &&
					    !cred_in_group(cred, inode->i_gid))
						status.st_mode &=
						    ~(mode_t)S_ISGID;
					error = inode_setattr(inode, &status,
							      INODE_ATTR_MODE);
				}
			}

			path_release(&path);
			if (error == ESTALE && external) {
				if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
					error = ENOENT;
					break;
				}

				continue;
			}

			break;
		}
	}

	/* Releases the path buffer and lookup context. */
	kern_path_buffer_put(path_copy);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Performs chown, lchown, fchown, or fchownat. */
static SYSCALL_EXT intptr_t
sys_chown_common(
	int dirfd,
	uintptr_t pathname,
	int fd,
	uid_t uid,
	gid_t gid,
	int flags)
{
	struct process *process;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *file;
	struct file *held;
	struct path path;
	struct inode *inode;
	struct stat status;
	char *path_copy;
	unsigned attempt;
	unsigned mask;
	unsigned namei_flags;
	int by_fd;
	int external;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	file = NULL;
	held = NULL;
	by_fd = fd >= 0;

	if (process == NULL ||
	    cred == NULL ||
	    (flags & ~AT_SYMLINK_NOFOLLOW) != 0)
		return -EINVAL;

	/* Descriptor-based fchown works on the outer inode without ESTALE retry. */
	if (by_fd) {
		file = filedesc_get_ref(process->fd, fd);
		if (file == NULL || file->f_inode == NULL) {
			if (file != NULL)
				(void)file_close(file);
			return -EBADF;
		}

		inode = file->f_inode;
		mask = 0;
		error = vfs_may_chown(inode, cred, uid, gid);
		if (error == 0) {
			error = inode_getattr(inode, &status);
			if (error == 0 && uid != (uid_t)-1) {
				status.st_uid = uid;
				mask |= INODE_ATTR_UID;
			}

			if (error == 0 && gid != (gid_t)-1) {
				status.st_gid = gid;
				mask |= INODE_ATTR_GID;
			}

			if (error == 0 &&
			    (status.st_mode & (S_ISUID | S_ISGID)) != 0 &&
			    (!cred_is_superuser(cred) || uid != (uid_t)-1 ||
			     gid != (gid_t)-1)) {
				status.st_mode &= ~(mode_t)(S_ISUID | S_ISGID);
				mask |= INODE_ATTR_MODE;
			}

			if (error == 0 && mask != 0)
				error = inode_setattr(inode, &status, mask);
		}

		(void)file_close(file);
		if (error != 0)
			return -error;

		/* Succeeded. */
		return 0;
	}

	if (process->cwdi == NULL)
		return -EINVAL;
	if ((flags & AT_SYMLINK_NOFOLLOW) != 0)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;

	/* Copies the user path and resolves the lookup context once. */
	path_copy = kern_path_buffer_get();
	if (path_copy == NULL)
		return -ENOMEM;
	error = copyinstr(pathname, path_copy, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0 && path_copy[0] == '/') {
		context = process->cwdi;
	} else if (error == 0) {
		error = syscall_context_at(process, dirfd, &temporary, &context,
		    &held);
	}

	/* Resolves the path and applies ownership, retrying ESTALE on external mounts. */
	if (error == 0) {
		for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
		     attempt++) {
			mask = 0;
			error = namei_path_flags_at(context, path_copy,
						    namei_flags, &path);
			if (error != 0)
				break;
			external = syscall_mount_is_external(path.p_mount);
			inode = path.p_inode;

			/* Applies the requested ids and clears set-id where required. */
			error = vfs_may_chown(inode, cred, uid, gid);
			if (error == 0) {
				error = inode_getattr(inode, &status);
				if (error == 0 && uid != (uid_t)-1) {
					status.st_uid = uid;
					mask |= INODE_ATTR_UID;
				}

				if (error == 0 && gid != (gid_t)-1) {
					status.st_gid = gid;
					mask |= INODE_ATTR_GID;
				}

				/*
				 * A successful unprivileged chown clears set-id
				 * even when both requested IDs are unchanged
				 * (or both are the -1 sentinel).  A privileged
				 * caller retains clearing on an explicit
				 * ownership request.
				 */
				if (error == 0 &&
				    (status.st_mode & (S_ISUID | S_ISGID)) != 0 &&
				    (!cred_is_superuser(cred) ||
				     uid != (uid_t)-1 ||
				     gid != (gid_t)-1)) {
					status.st_mode &=
					    ~(mode_t)(S_ISUID | S_ISGID);
					mask |= INODE_ATTR_MODE;
				}

				if (error == 0 && mask != 0) {
					error = inode_setattr(inode, &status,
							      mask);
				}
			}

			path_release(&path);
			if (error == ESTALE && external) {
				if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
					error = ENOENT;
					break;
				}

				continue;
			}

			break;
		}
	}

	/* Releases the path buffer and lookup context. */
	kern_path_buffer_put(path_copy);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Tests whether a utimens nanosecond field is a valid value or marker. */
static int
valid_utime_nsec(
	long nanoseconds)
{
	if (nanoseconds >= 0 && nanoseconds < 1000000000L)
		return 1;
	if (nanoseconds == UTIME_NOW)
		return 1;
	if (nanoseconds == UTIME_OMIT)
		return 1;
	return 0;
}

/* Performs utimensat or futimens. */
static SYSCALL_EXT intptr_t
sys_utimens_common(
	int dirfd,
	uintptr_t pathname,
	int fd,
	uintptr_t times_address,
	int flags)
{
	struct process *process;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *file;
	struct file *held;
	struct path path;
	struct inode *inode;
	struct stat status;
	struct timespec times[2];
	char *path_copy;
	unsigned attempt;
	unsigned mask;
	unsigned namei_flags;
	int by_fd;
	int external;
	int explicit_time;
	int error;
	const struct ucred *cred;

	/* Starts with nothing held and no timestamp chosen. */
	process = current_process();
	cred = cred_current();
	file = NULL;
	held = NULL;
	by_fd = fd >= 0;

	if (process == NULL ||
	    cred == NULL ||
	    (flags & ~AT_SYMLINK_NOFOLLOW) != 0)
		return -EINVAL;

	/* A missing times array means now for both timestamps. */
	if (times_address == 0) {
		kern_memset(times, 0, sizeof(times));
		times[0].tv_nsec = UTIME_NOW;
		times[1].tv_nsec = UTIME_NOW;
	} else {
		error = copyin(times_address, times, sizeof(times));
		if (error != 0)
			return -error;
		if (!valid_utime_nsec(times[0].tv_nsec) ||
		    !valid_utime_nsec(times[1].tv_nsec))
			return -EINVAL;
	}

	/* Descriptor-based futimens works on the outer inode without ESTALE retry. */
	if (by_fd) {
		file = filedesc_get_ref(process->fd, fd);
		if (file == NULL || file->f_inode == NULL) {
			if (file != NULL)
				(void)file_close(file);
			return -EBADF;
		}

		inode = file->f_inode;
		mask = 0;
		explicit_time = 0;
		error = inode_getattr(inode, &status);
		if (error == 0 && times[0].tv_nsec != UTIME_OMIT) {
			if (times[0].tv_nsec == UTIME_NOW) {
				mask |= INODE_ATTR_ATIME_NOW;
			} else {
				status.st_atim = times[0];
				mask |= INODE_ATTR_ATIME;
				explicit_time = 1;
			}
		}

		if (error == 0 && times[1].tv_nsec != UTIME_OMIT) {
			if (times[1].tv_nsec == UTIME_NOW) {
				mask |= INODE_ATTR_MTIME_NOW;
			} else {
				status.st_mtim = times[1];
				mask |= INODE_ATTR_MTIME;
				explicit_time = 1;
			}
		}

		if (error == 0 && mask != 0 &&
		    !inode_chmod_allowed(inode, cred)) {
			if (explicit_time)
				error = EPERM;
			else if (vfs_access(inode, cred, W_OK) != 0)
				error = EACCES;
		}

		if (error == 0 && mask != 0)
			error = inode_setattr(inode, &status, mask);
		(void)file_close(file);
		if (error != 0)
			return -error;

		/* Succeeded. */
		return 0;
	}

	if (process->cwdi == NULL)
		return -EINVAL;
	if ((flags & AT_SYMLINK_NOFOLLOW) != 0)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;

	/* Copies the user path and resolves the lookup context once. */
	path_copy = kern_path_buffer_get();
	if (path_copy == NULL)
		return -ENOMEM;
	error = copyinstr(pathname, path_copy, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0 && path_copy[0] == '/') {
		context = process->cwdi;
	} else if (error == 0) {
		error = syscall_context_at(process, dirfd, &temporary, &context,
		    &held);
	}

	/* Resolves the path and applies times, retrying ESTALE on external mounts. */
	if (error == 0) {
		for (attempt = 0U; attempt <= SYSCALL_EXTERNAL_ESTALE_RETRIES;
		     attempt++) {
			mask = 0;
			explicit_time = 0;
			error = namei_path_flags_at(context, path_copy,
						    namei_flags, &path);
			if (error != 0)
				break;
			external = syscall_mount_is_external(path.p_mount);
			inode = path.p_inode;

			/* Builds the attribute mask from the two timestamps. */
			error = inode_getattr(inode, &status);
			if (error == 0 && times[0].tv_nsec != UTIME_OMIT) {
				if (times[0].tv_nsec == UTIME_NOW) {
					mask |= INODE_ATTR_ATIME_NOW;
				} else {
					status.st_atim = times[0];
					mask |= INODE_ATTR_ATIME;
					explicit_time = 1;
				}
			}

			/* Adds the modification time to the mask, as an explicit time or as now. */
			if (error == 0 && times[1].tv_nsec != UTIME_OMIT) {
				if (times[1].tv_nsec == UTIME_NOW) {
					mask |= INODE_ATTR_MTIME_NOW;
				} else {
					status.st_mtim = times[1];
					mask |= INODE_ATTR_MTIME;
					explicit_time = 1;
				}
			}

			/* An explicit time needs ownership; "now" needs write access. */
			if (error == 0 && mask != 0 &&
			    !inode_chmod_allowed(inode, cred)) {
				if (explicit_time)
					error = EPERM;
				else if (vfs_access(inode, cred, W_OK) != 0)
					error = EACCES;
			}

			if (error == 0 && mask != 0)
				error = inode_setattr(inode, &status, mask);
			path_release(&path);
			if (error == ESTALE && external) {
				if (attempt == SYSCALL_EXTERNAL_ESTALE_RETRIES) {
					error = ENOENT;
					break;
				}

				continue;
			}

			break;
		}
	}

	/* Releases the path buffer and lookup context. */
	kern_path_buffer_put(path_copy);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles faccessat(2). */
static SYSCALL_EXT intptr_t
sys_faccessat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *held;
	struct path path;
	struct ucred check;
	unsigned namei_flags;
	int mode;
	int flags;
	int error;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	held = NULL;
	mode = (int)args[2];
	flags = (int)args[3];

	if (process == NULL ||
	    cred == NULL ||
	    (mode & ~(R_OK | W_OK | X_OK)) != 0 ||
	    (flags & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW)) != 0)
		return -EINVAL;

	/* Checks with the real credential unless AT_EACCESS is given. */
	if ((flags & AT_SYMLINK_NOFOLLOW) != 0)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;
	error = sys_resolve_path_at(process, (int)args[0], args[1], namei_flags,
		&path, &held);
	if (error == 0) {
		check = *cred;
		if ((flags & AT_EACCESS) == 0) {
			check.euid = check.ruid;
			check.egid = check.rgid;
		}

		error = vfs_access(path.p_inode, &check, mode);
		path_release(&path);
	}

	if (held != NULL)
		(void)file_close(held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Resolves the parent directory and the free last name of a path relative to a dirfd; the root, . and .. are EEXIST. */
static SYSCALL_EXT int
sys_parent_path_at(
	struct process *process,
	int dirfd,
	const char *pathname,
	struct cwdinfo *temporary,
	struct cwdinfo **context,
	struct file **held,
	struct path *parent,
	struct componentname *name,
	char storage[NAME_MAX + 1U])
{
	int error;

	*held = NULL;
	if (pathname[0] == '/') {
		*context = process->cwdi;
	} else {
		error = syscall_context_at(process, dirfd, temporary, context, held);
		if (error != 0)
			return error;
	}

	/* Finds the directory; a path that leaves no name to make may be there already. */
	error = namei_parent_path_at(*context, pathname, parent, name, storage);
	if (error == EINVAL)
		error = taken_dot_error(*context, pathname);

	/* Gives the descriptor's directory back when there is no parent. */
	if (error != 0 && *held != NULL) {
		syscall_context_release(temporary, *held);
		(void)file_close(*held);
		*held = NULL;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Handles linkat(2). */
static SYSCALL_EXT intptr_t
sys_linkat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *old_held;
	struct file *new_held;
	struct path target;
	struct path parent;
	struct componentname name;
	char *new_path;
	char storage[NAME_MAX + 1U];
	unsigned namei_flags;
	int flags;
	int error;
	int parent_valid;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	old_held = NULL;
	new_held = NULL;
	flags = (int)args[4];
	parent_valid = 0;

	if (process == NULL ||
	    cred == NULL ||
	    (flags & ~AT_SYMLINK_FOLLOW) != 0)
		return -EINVAL;

	/* Resolves the target, then the parent of the new name. */
	if ((flags & AT_SYMLINK_FOLLOW) != 0)
		namei_flags = 0;
	else
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	error = sys_resolve_path_at(process, (int)args[0], args[1], namei_flags,
		&target, &old_held);
	if (error != 0)
		return -error;

	/* Takes the buffer the new name's path is read into, then reads it. */
	new_path = kern_path_buffer_get();
	if (new_path == NULL)
		error = ENOMEM;
	else
		error = copyinstr(args[3], new_path, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = sys_parent_path_at(process, (int)args[2], new_path,
			&temporary, &context, &new_held, &parent, &name, storage);

	/* Gives the buffer back. */
	kern_path_buffer_put(new_path);

	/* Remembers that the parent is held. */
	if (error == 0)
		parent_valid = 1;

	/*
	 * Links under the mount's namespace transaction.
	 *
	 * The target was resolved outside the transaction, so inode_link
	 * checks again that it still has a name.
	 */
	if (error == 0)
		mount_vfs_transaction_enter(parent.p_mount);
	if (error == 0)
		error = vfs_may_create(parent.p_inode, cred);
	if (error == 0)
		error = vfs_may_link(target.p_inode, cred);
	if (error == 0)
		error = inode_link(parent.p_inode, &name, target.p_inode);

	/* A taken name is said even where the call was refused. */
	if (parent_valid)
		error = taken_name_error(parent.p_inode, &name, error);
	if (error == 0)
		namecache_remove(parent.p_inode, &name);
	if (parent_valid)
		mount_vfs_transaction_leave(parent.p_mount);
	if (parent_valid)
		path_release(&parent);
	syscall_context_release(&temporary, new_held);
	if (new_held != NULL)
		(void)file_close(new_held);
	path_release(&target);
	if (old_held != NULL)
		(void)file_close(old_held);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles symlinkat(2). */
static SYSCALL_EXT intptr_t
sys_symlinkat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *credential;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *held;
	struct path parent;
	struct componentname name;
	struct inode_creation_request creation;
	struct inode *created;
	char *target;
	char *pathname;
	char storage[NAME_MAX + 1U];
	int error;
	int parent_valid;
	const struct ucred *cred;

	process = current_process();
	cred = cred_current();
	credential = NULL;
	target = NULL;
	pathname = NULL;
	held = NULL;
	created = NULL;
	parent_valid = 0;

	/* Refuses the call without credentials to check. */
	if (process == NULL || cred == NULL)
		return -EINVAL;
	credential = cred_process_ref(process);
	if (credential == NULL)
		return -EINVAL;

	/* Takes the buffers the link's target and the new name's path are read into. */
	target = kern_path_buffer_get();
	pathname = kern_path_buffer_get();
	if (target == NULL || pathname == NULL)
		error = ENOMEM;
	else
		error = 0;

	/* Copies both strings and resolves the parent of the link. */
	if (error == 0)
		error = copyinstr(args[0], target, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0)
		error = copyinstr(args[2], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error == 0) {
		error = sys_parent_path_at(process, (int)args[1], pathname,
			&temporary, &context, &held, &parent, &name, storage);
		if (error == 0)
			parent_valid = 1;
	}

	/* Creates the link under the mount's namespace transaction. */
	if (error == 0)
		mount_vfs_transaction_enter(parent.p_mount);
	if (error == 0)
		error = inode_creation_request_user(parent.p_inode, credential,
		    INODE_SYMLINK, 0777U, 0, NULL, &creation);
	if (error == 0)
		error = inode_symlink(parent.p_inode, &name, target, &creation,
		    &created);

	/* A taken name is said even where the call was refused. */
	if (parent_valid)
		error = taken_name_error(parent.p_inode, &name, error);
	if (error == 0)
		namecache_remove(parent.p_inode, &name);
	if (created != NULL)
		inode_release(created);
	if (parent_valid)
		mount_vfs_transaction_leave(parent.p_mount);
	if (parent_valid)
		path_release(&parent);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);
	kern_path_buffer_put(target);
	cred_release(credential);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles readlinkat(2). */
static SYSCALL_EXT intptr_t
sys_readlinkat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *held;
	struct path path;
	char *buffer;
	size_t capacity;
	ssize_t count;
	int error;

	process = current_process();
	held = NULL;

	/* Rejects a call that names no process or no buffer. */
	if (process == NULL || args[3] == 0)
		return -EINVAL;

	/* Takes the buffer the link's target is read into. */
	buffer = kern_path_buffer_get();
	if (buffer == NULL)
		return -ENOMEM;

	/* Walks to the link itself rather than to its target. */
	error = sys_resolve_path_at(process, (int)args[0], args[1],
		NAMEI_NOFOLLOW_FINAL, &path, &held);
	if (error != 0) {
		kern_path_buffer_put(buffer);
		return -error;
	}

	/* Reads at most a buffer's worth and copies it out unterminated. */
	if (args[3] < KERN_PATH_BUFFER_BYTES)
		capacity = (size_t)args[3];
	else
		capacity = KERN_PATH_BUFFER_BYTES;

	/*
	 * A /dev/fd node is a link to what its descriptor holds (BUG-061);
	 * its target is built whole and then cut to the caller's buffer, as a
	 * link's target is.
	 */
	if (path.p_inode->i_descriptor_alias != 0U) {
		error = descriptor_link_target(process, path.p_inode, buffer,
		    KERN_PATH_BUFFER_BYTES);
		if (error == 0) {
			count = (ssize_t)kern_strlen(buffer);
			if ((size_t)count > capacity)
				count = (ssize_t)capacity;
		} else {
			count = -(ssize_t)error;
		}
	} else {
		count = inode_readlink(path.p_inode, buffer, capacity);
	}

	if (count >= 0)
		error = copyout(buffer, args[2], (size_t)count);
	else
		error = (int)-count;

	/* Gives the buffer back. */
	kern_path_buffer_put(buffer);
	path_release(&path);
	if (held != NULL)
		(void)file_close(held);
	if (error != 0)
		return -error;
	return count;
}

/* Handles sigaction(2). */
static intptr_t
sys_sigaction_call(
	const uintptr_t args[6])
{
	struct process *process;
	int signo;
	int error;
	int install;
	struct sigaction action;
	struct sigaction old;
	struct signal_action replacement;
	struct signal_action previous;
	struct signal_action *replacement_argument;

	process = current_process();
	signo = (int)args[0];
	install = args[1] != 0;

	if (process == NULL || signo <= 0 || signo >= NSIG)
		return -EINVAL;

	/* Validates a new action before touching the process. */

	/* Renders the caller's action in the form the kernel keeps. */
	if (install) {
		error = copyin(args[1], &action, sizeof(action));
		if (error != 0)
			return -error;
		if (signo == SIGKILL || signo == SIGSTOP)
			return -EINVAL;
		if (action.__sa_reserved != 0 ||
		    (action.sa_flags & ~(SA_RESTART | SA_NOCLDSTOP |
		    SA_NOCLDWAIT | SA_NODEFER | SA_RESETHAND |
		    SA_SIGINFO | SA_ONSTACK)) != 0 ||
		    (action.__sa_handler_value > 1U &&
		     !vmspace_user_range_valid(
			 (uintptr_t)action.__sa_handler_value, 1)) ||
		    (action.__sa_handler_value > 1U &&
		    (action.sa_restorer == 0 ||
		     !vmspace_user_range_valid((uintptr_t)action.sa_restorer, 1))))
			return -EINVAL;
	}

	/* Renders the caller's action in the form the kernel keeps. */
	if (install) {
		replacement.handler = (uintptr_t)action.__sa_handler_value;
		replacement.mask = action.sa_mask;
		replacement.flags = action.sa_flags;
		replacement.restorer = (uintptr_t)action.sa_restorer;
	}

	/* Installs the action and reports the previous one. */
	if (install)
		replacement_argument = &replacement;
	else
		replacement_argument = NULL;
	error = signal_action_set(process, signo, replacement_argument,
	    &previous);
	if (error != 0)
		return -error;
	kern_memset(&old, 0, sizeof(old));
	old.__sa_handler_value = previous.handler;
	old.sa_mask = previous.mask;
	old.sa_flags = previous.flags;
	old.sa_restorer = previous.restorer;
	if (args[2] != 0) {
		error = copyout(&old, args[2], sizeof(old));
		if (error != 0)
			return -error;
	}

	return 0;
}

/* Handles sigprocmask(2). */
static intptr_t
sys_sigprocmask_call(
	const uintptr_t args[6])
{
	sigset_t set;
	sigset_t old;
	unsigned long irq;
	int operation;
	int error;

	operation = (int)args[0];

	/* Refuses the call outside a process context. */
	if (curthread == NULL || curthread->proc == NULL)
		return -EINVAL;

	/* Reads the mask, dropping the signals that can never be blocked. */
	if (args[1] != 0) {
		error = copyin(args[1], &set, sizeof(set));
		if (error != 0)
			return -error;
		set &= SIGNAL_VALID_MASK & ~POLL_SIGNAL_BIT(SIGKILL) &
		    ~POLL_SIGNAL_BIT(SIGSTOP);
		if (operation != SIG_BLOCK && operation != SIG_UNBLOCK &&
		    operation != SIG_SETMASK)
			return -EINVAL;
	}

	/* Applies the operation under the process lock. */
	irq = spin_lock_irqsave(&curthread->proc->lock);

	/* Keeps the old mask and applies the requested change to it. */
	old = curthread->signal_mask;
	if (args[1] != 0) {
		if (operation == SIG_BLOCK)
			curthread->signal_mask |= set;
		else if (operation == SIG_UNBLOCK)
			curthread->signal_mask &= ~set;
		else
			curthread->signal_mask = set;
	}

	spin_unlock_irqrestore(&curthread->proc->lock, irq);

	if (args[2] != 0) {
		error = copyout(&old, args[2], sizeof(old));
		if (error != 0)
			return -error;
	}

	return 0;
}

/* Handles sigpending(2). */
static intptr_t
sys_sigpending_call(
	const uintptr_t args[6])
{
	sigset_t pending;
	unsigned long irq;
	int error;

	/* Rejects a call that names no process or no output. */
	if (curthread == NULL || curthread->proc == NULL || args[0] == 0)
		return -EINVAL;

	/* Samples the signals pending against the current mask. */
	irq = spin_lock_irqsave(&curthread->proc->lock);

	pending = (curthread->signal_pending |
	    curthread->proc->signal_pending) & curthread->signal_mask;

	spin_unlock_irqrestore(&curthread->proc->lock, irq);

	/* Reports the outcome of the call. */
	error = copyout(&pending, args[0], sizeof(pending));
	if (error != 0)
		return -error;
	return 0;
}

/* Handles mknodat(2). */
static SYSCALL_EXT intptr_t
sys_mknodat_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct ucred *credential;
	struct cwdinfo temporary;
	struct cwdinfo *context;
	struct file *held;
	struct path parent;
	struct componentname name;
	struct inode_creation_request creation;
	struct inode *created;
	char *pathname;
	char storage[NAME_MAX + 1U];
	mode_t mode;
	enum inode_type type;
	mode_t process_umask;
	int error;

	process = current_process();
	credential = NULL;
	pathname = NULL;
	held = NULL;
	created = NULL;
	mode = (mode_t)args[2];

	/* Refuses the call without a current directory to walk from. */
	if (process == NULL || process->cwdi == NULL)
		return -EINVAL;

	/* Pins the credentials and the mask the creation applies. */
	credential = cred_process_ref(process);
	if (credential == NULL)
		return -EINVAL;
	process_umask = process->umask;

	/* Only FIFOs and, for the superuser, device nodes can be made. */
	if ((mode & S_IFMT) == S_IFIFO) {
		type = INODE_FIFO;
	} else if ((mode & S_IFMT) == S_IFCHR) {
		type = INODE_CHAR;
	} else if ((mode & S_IFMT) == S_IFBLK) {
		type = INODE_BLOCK;
	} else {
		error = EOPNOTSUPP;
		goto out_credential;
	}

	if (type == INODE_FIFO && args[3] != 0) {
		error = EINVAL;
		goto out_credential;
	}

	if ((type == INODE_CHAR || type == INODE_BLOCK) &&
	    !cred_is_superuser(credential)) {
		error = EPERM;
		goto out_credential;
	}

	/* Takes the buffer the path is read into, then reads it. */
	path_init(&parent);
	pathname = kern_path_buffer_get();
	if (pathname == NULL)
		error = ENOMEM;
	else
		error = copyinstr(args[1], pathname, KERN_PATH_BUFFER_BYTES, NULL);
	if (error != 0)
		goto out_credential;

	/* Resolves the parent and creates the node under its transaction. */
	if (pathname[0] == '/') {
		context = process->cwdi;
	} else {
		error = syscall_context_at(process, (int)args[0], &temporary,
		    &context, &held);
		if (error != 0)
			goto out_credential;
	}

	/* Finds the directory; a path that leaves no name to make may be there already. */
	error = namei_parent_path_at(context, pathname, &parent, &name, storage);
	if (error == EINVAL)
		error = taken_dot_error(context, pathname);

	/* Creates the node in its parent and releases everything the walk held. */
	if (error == 0)
		mount_vfs_transaction_enter(parent.p_mount);
	if (error == 0)
		error = inode_creation_request_user(parent.p_inode, credential,
		    type, (mode & 07777U) & ~process_umask, (dev_t)args[3], NULL,
		    &creation);
	if (error == 0)
		error = inode_mknod(parent.p_inode, &name, &creation, &created);

	/* A taken name is said even where the call was refused. */
	if (parent.p_inode != NULL)
		error = taken_name_error(parent.p_inode, &name, error);
	if (created != NULL)
		inode_release(created);
	if (parent.p_mount != NULL)
		mount_vfs_transaction_leave(parent.p_mount);
	path_release(&parent);
	syscall_context_release(&temporary, held);
	if (held != NULL)
		(void)file_close(held);
out_credential:

	/* Gives the buffer back. */
	kern_path_buffer_put(pathname);
	cred_release(credential);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles fchdir(2). */
static intptr_t
sys_fchdir_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct file *file;
	int error;

	/* Refuses the call without descriptors and a current directory. */
	process = current_process();
	if (process == NULL || process->cwdi == NULL || process->fd == NULL)
		return -EINVAL;

	/* Rejects a descriptor that names no open file. */
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/* Moves to the directory the descriptor already holds. */
	error = fs_chdir_path(process->cwdi, &file->f_path);
	(void)file_close(file);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles sigaltstack(2). */
static intptr_t
sys_sigaltstack_call(
	const uintptr_t args[6])
{
	struct sigaltstack_record requested;
	struct sigaltstack_record old;
	uintptr_t user_stack_pointer;
	int error;

	if (curthread == NULL)
		return -EINVAL;

	/*
	 * Forgets the handlers the program has left by longjmp(), so that a
	 * stack they ran on is no longer reported or refused as in use.
	 */
	user_stack_pointer = hal_task_get_user_stack();
	signal_forget_left_handlers(curthread, user_stack_pointer);

	/* Snapshots the current stack, marking it in use when it is. */
	kern_memset(&old, 0, sizeof(old));
	old.ss_sp = (uapi_ptr_t)curthread->signal_altstack_base;
	old.ss_size = curthread->signal_altstack_size;
	old.ss_flags = (int32_t)curthread->signal_altstack_flags;
	if (curthread->signal_on_altstack_depth != 0)
		old.ss_flags |= SS_ONSTACK;

	/* A new stack cannot be installed while the old one is in use. */
	if (args[0] != 0) {
		error = copyin(args[0], &requested, sizeof(requested));
		if (error != 0)
			return -error;
		if (curthread->signal_on_altstack_depth != 0)
			return -EPERM;
		if (requested.ss_flags == SS_DISABLE) {
			curthread->signal_altstack_base = 0;
			curthread->signal_altstack_size = 0;
			curthread->signal_altstack_flags = SS_DISABLE;
		} else {
			if (requested.ss_flags != 0)
				return -EINVAL;

			/* A stack too small to run a handler on is refused for lack of memory. */
			if (requested.ss_size < MINSIGSTKSZ)
				return -ENOMEM;
			if (user_range_check((uintptr_t)requested.ss_sp,
			    (size_t)requested.ss_size, HAL_SPACE_WRITE) != 0)
				return -EINVAL;
			curthread->signal_altstack_base = (uintptr_t)requested.ss_sp;
			curthread->signal_altstack_size = (size_t)requested.ss_size;
			curthread->signal_altstack_flags = 0;
		}
	}

	if (args[1] != 0) {
		error = copyout(&old, args[1], sizeof(old));
		if (error != 0)
			return -error;
	}

	return 0;
}

/* Handles sigtimedwait(2). */
static intptr_t
sys_sigtimedwait_call(
	const uintptr_t args[6])
{
	sigset_t set;
	struct signal_info selected;
	siginfo_t info;
	uint64_t deadline;
	int immediate;
	int signo;
	int error;

	/* Rejects a call that names no thread or no signal set. */
	if (curthread == NULL || args[0] == 0)
		return -EINVAL;

	/* Reads the set the caller wants to wait on. */
	error = copyin(args[0], &set, sizeof(set));
	if (error != 0)
		return -error;

	/* Turns the timeout into the deadline the wait runs to. */
	error = poll_timeout(args[2], &deadline, &immediate);
	if (error != 0)
		return -error;
	if (immediate)
		deadline = sched_ticks();

	/* Waits, then converts the kernel signal info to the user layout. */
	kern_memset(&selected, 0, sizeof(selected));
	error = signal_timedwait(curthread, set, deadline, args[2] != 0,
	    &selected, &signo);
	if (error != 0)
		return -error;
	kern_memset(&info, 0, sizeof(info));
	info.si_signo = signo;
	info.si_errno = selected.error;
	info.si_code = selected.code;
	info.si_pid = selected.pid;
	info.si_uid = selected.uid;
	info.si_status = selected.status;
	info.si_addr = (void *)selected.address;
	kern_memcpy(&info.si_value, &selected.value, sizeof(selected.value));
	if (args[1] != 0) {
		error = copyout(&info, args[1], sizeof(info));
		if (error != 0)
			return -error;
	}

	return signo;
}

/*
 * Handles sigqueue(2).
 *
 * The arguments are the target process, the signal, the value word and the
 * flags.  The value word is the first pointer-wide group of bytes of the
 * sender's union sigval, as it lies in memory, not a number.
 */
static intptr_t
sys_sigqueue_call(
	const uintptr_t args[6])
{
	struct process *sender;
	struct process *target;
	struct signal_info info;
	pid_t pid;
	int signo;
	int error;
	unsigned flags;
	const struct ucred *cred;

	sender = current_process();
	cred = cred_current();
	pid = (pid_t)args[0];
	flags = (unsigned)args[3];

	/* A null signal only checks permission. */
	signo = (int)args[1];
	if (sender == NULL || pid <= 0 || signo < 0 || signo >= NSIG)
		return -EINVAL;

	/*
	 * Only KERN_SIGQUEUE_ASYNCIO is defined.  It sets si_code to
	 * SI_ASYNCIO (the code table of XSH 2.4.3) for libc's asynchronous
	 * I/O, and a process may use it only on itself so that it cannot
	 * make another process see a code the kernel did not choose.
	 */
	if ((flags & ~KERN_SIGQUEUE_ASYNCIO) != 0)
		return -EINVAL;

	/* A flagged signal goes only to the sender itself. */
	if ((flags & KERN_SIGQUEUE_ASYNCIO) != 0 && pid != sender->pid)
		return -EINVAL;
	error = signal_kill(sender, pid, 0);
	if (error != 0)
		return -error;
	if (signo == 0)
		return 0;

	/* Queues the signal with the sender's identity and value. */
	target = process_find_ref(pid);
	if (target == NULL)
		return -ESRCH;
	kern_memset(&info, 0, sizeof(info));
	if ((flags & KERN_SIGQUEUE_ASYNCIO) != 0)
		info.code = SI_ASYNCIO;
	else
		info.code = SI_QUEUE;

	/* The sender's identity travels with the signal. */
	info.pid = sender->pid;
	if (cred != NULL)
		info.uid = cred->ruid;
	else
		info.uid = 0;
	info.value = signal_value_from_user_word((uapi_ptr_t)args[2]);
	error = signal_send_process_info(target, signo, &info);
	process_release(target);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles thread_create(2). */
static intptr_t
sys_thread_create_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct thread *thread;
	struct uaccess_pin pin;
	tid_t tid;
	int error;

	/* Rejects a call that leaves the new thread underspecified. */
	process = current_process();
	if (process == NULL ||
	    process->vmspace == NULL ||
	    args[0] == 0 ||
	    args[1] == 0 ||
	    args[4] != 0 ||
	    args[5] == 0)
		return -EINVAL;

	/* A thread pointer outside user space would stop the kernel when the thread first runs. */
	if (!kern_tls_value_valid(args[3], vm_layout.user_limit))
		return -EINVAL;

	/* The new thread starts only once its id has been reported. */
	kern_memset(&pin, 0, sizeof(pin));
	error = uaccess_pin(args[5], sizeof(tid), HAL_SPACE_WRITE, &pin);
	if (error != 0)
		return -error;
	error = thread_create(process, args[0], args[1], &thread);
	if (error == 0) {
		hal_task_set_tls(thread->task, args[3]);

		/*
		 * The new thread inherits the creator's signal mask, as
		 * pthread_create() promises and as a forked child does; a
		 * library thread created under a full mask must not become
		 * the one thread that a process-directed signal can reach.
		 */
		thread->signal_mask = curthread->signal_mask;
		tid = thread->tid;
		error = copyout_pinned(&pin, 0, &tid, sizeof(tid));
		if (error == 0)
			thread_start(thread);
		else
			(void)thread_abort_new(thread);
	}

	uaccess_unpin(&pin);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles thread_exit(2). */
static intptr_t
sys_thread_exit_call(
	const uintptr_t args[6])
{
	if (curthread == NULL || curthread->proc == &process0)
		return -EINVAL;
	curthread->user_exit_value = args[0];
	thread_exit(0);
}

/* Claims a thread for one joiner; the caller holds the process lock. */
static int
thread_join_claim_locked(
	struct thread *target,
	tid_t owner,
	unsigned stop_redispatch)
{
	if (target->detached)
		return EINVAL;
	if (!target->join_claimed) {
		target->join_claimed = 1;
		target->join_owner_tid = owner;
		return 0;
	}

	/* A redispatch after a stop keeps the claim it already owns. */
	if (stop_redispatch && target->join_owner_tid == owner)
		return 0;
	return EINVAL;
}

/* Releases a joiner's claim on a thread; the caller holds the process lock. */
static void
thread_join_release_locked(
	struct thread *target,
	tid_t owner)
{
	if (target->join_claimed && target->join_owner_tid == owner) {
		target->join_claimed = 0;
		target->join_owner_tid = 0;
	}
}

/* Handles thread_join(2). */
static intptr_t
sys_thread_join_call(
	const uintptr_t args[6])
{
	struct thread *target;
	struct process *process;
	struct uaccess_pin pin;
	uintptr_t value;
	unsigned long irq;
	int error;
	int pin_active;
	int retain_claim;
	unsigned cancelable;
	unsigned wait_flags;
	tid_t owner;
	uint64_t sequence;

	process = current_process();
	pin_active = 0;
	retain_claim = 0;

	/* Refuses a thread that would join itself. */
	if (process == NULL || (tid_t)args[0] == curthread->tid)
		return -EDEADLK;

	/* Rejects a flag word this call does not define. */
	if ((args[2] & ~(uintptr_t)KERN_THREAD_JOIN_CANCELABLE) != 0 ||
	    args[3] != 0 || args[4] != 0 || args[5] != 0)
		return -EINVAL;

	/* Records who is joining and how the wait may end. */
	cancelable = (args[2] & KERN_THREAD_JOIN_CANCELABLE) != 0;
	owner = curthread->tid;
	kern_memset(&pin, 0, sizeof(pin));

	/* Claims the target for this joiner. */
	target = thread_find_ref((tid_t)args[0]);
	if (target == NULL || target->proc != process) {
		if (target != NULL)
			thread_release(target);
		return -ESRCH;
	}

	irq = spin_lock_irqsave(&process->lock);

	error = thread_join_claim_locked(target, owner,
	    curthread->syscall_stop_redispatch);

	spin_unlock_irqrestore(&process->lock, irq);

	if (error != 0)
		goto out;

	/*
	 * Pin before waiting or observing a consumable zombie.  A failed
	 * copyout must leave the target joinable, not reap it and report
	 * EFAULT afterward.
	 */
	if (args[1] != 0) {
		error = uaccess_pin(args[1], sizeof(value), HAL_SPACE_WRITE, &pin);
		if (error != 0)
			goto release;
		pin_active = 1;
	}

	/* Waits for the target to become a zombie. */
	irq = spin_lock_irqsave(&process->lock);

	/* Sleeps until the target ends, or until a cancel or a signal arrives. */
	if (cancelable &&
	    atomic_raw_load_acquire(&curthread->cancel_pending) != 0)
		error = EINTR;
	wait_flags = WAITQ_INTERRUPTIBLE;
	if (cancelable)
		wait_flags |= WAITQ_CANCELABLE;
	while (error == 0 && target->state != THREAD_ZOMBIE) {
		sequence = waitq_sequence(&target->join_waitq);
		error = waitq_sleep(&target->join_waitq, &process->lock,
		    sequence, 0, wait_flags);
		if (error == EAGAIN)
			error = 0;
		if (error == 0 && cancelable &&
		    atomic_raw_load_acquire(&curthread->cancel_pending) != 0)
			error = EINTR;
	}

	if (error == 0)
		value = target->user_exit_value;

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * STOP is transparent to userspace.  Keep ownership across that one
	 * redispatch only; ordinary signal EINTR relinquishes it for
	 * another joiner.
	 */
	retain_claim = error == EINTR && curthread->stop_interrupted;
	if (error == 0 && pin_active)
		error = copyout_pinned(&pin, 0, &value, sizeof(value));
	if (error == 0)
		error = thread_wait(target, NULL);
release:
	if (error != 0 && !retain_claim) {
		irq = spin_lock_irqsave(&process->lock);
		thread_join_release_locked(target, owner);
		spin_unlock_irqrestore(&process->lock, irq);
	}

out:
	if (pin_active)
		uaccess_unpin(&pin);
	thread_release(target);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles thread_detach(2). */
static intptr_t
sys_thread_detach_call(
	const uintptr_t args[6])
{
	struct thread *target;
	struct process *process;
	unsigned long irq;
	int error;
	int reap;

	target = thread_find_ref((tid_t)args[0]);
	process = current_process();
	error = 0;
	reap = 0;

	if (target == NULL || process == NULL || target->proc != process) {
		if (target != NULL)
			thread_release(target);
		return -ESRCH;
	}

	/* A detached zombie is reaped right away. */
	irq = spin_lock_irqsave(&process->lock);

	/* Detaches a thread nothing has already claimed. */
	if (target->detached || target->join_claimed) {
		error = EINVAL;
	} else {
		target->detached = 1;
		reap = target->state == THREAD_ZOMBIE;
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * The end of the target publishes the zombie and only then looks at the
	 * mark set above, so it may reap the thread itself.  The thread is
	 * detached all the same, and EBUSY says just who reaped it.
	 */
	if (error == 0 && reap) {
		error = thread_wait(target, NULL);
		if (error == EBUSY)
			error = 0;
	}

	thread_release(target);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles thread_self(2). */
static intptr_t
sys_thread_self_call(
	const uintptr_t args[6])
{
	if (curthread == NULL ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	if (args[0] == KERN_THREAD_SELF_TID && args[1] == 0)
		return curthread->tid;
	if (args[0] == KERN_THREAD_SELF_GET_TLS && args[1] == 0)
		return (intptr_t)hal_task_get_tls(curthread->task);
	if (args[0] == KERN_THREAD_SELF_SET_TLS) {
		/* A thread pointer outside user space would stop the kernel at once. */
		if (!kern_tls_value_valid(args[1], vm_layout.user_limit))
			return -EINVAL;
		hal_task_set_tls(curthread->task, args[1]);
		return 0;
	}

	/* Registers the head of the thread's list of held robust mutexes. */
	if (args[0] == KERN_THREAD_SELF_SET_ROBUST) {
		curthread->robust_head = args[1];
		return 0;
	}

	return -EINVAL;
}

/* Handles thread_kill(2). */
static intptr_t
sys_thread_kill_call(
	const uintptr_t args[6])
{
	struct thread *target;
	struct process *process;
	struct ucred *sender_cred;
	struct signal_info info;
	int error;

	target = thread_find_ref((tid_t)args[0]);

	/* Refuses a thread that belongs to another process. */
	process = current_process();
	if (target == NULL || process == NULL || target->proc != process) {
		if (target != NULL)
			thread_release(target);
		return -ESRCH;
	}

	/* Describes the signal as sent by this process, as kill(2) does. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_USER;
	info.pid = process->pid;
	sender_cred = cred_process_ref(process);
	if (sender_cred != NULL)
		info.uid = sender_cred->ruid;
	cred_release(sender_cred);

	/* Sends the signal, or only tests that the thread exists. */
	error = 0;
	if (args[1] != 0)
		error = signal_send_thread_info(target, (int)args[1], &info);
	thread_release(target);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles thread_cancel(2). */
static intptr_t
sys_thread_cancel_call(
	const uintptr_t args[6])
{
	struct thread *current;
	struct thread *target;
	unsigned operation;
	unsigned long irq;
	int pending;

	current = curthread;
	operation = (unsigned)args[1];

	/* Rejects a call that names no process or no known operation. */
	if (current == NULL ||
	    current->proc == NULL ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0 ||
	    operation > KERN_THREAD_CANCEL_CLEAR)
		return -EINVAL;

	/* A request marks another thread of the process and interrupts it. */
	if (operation == KERN_THREAD_CANCEL_REQUEST) {
		target = thread_find_ref((tid_t)args[0]);
		if (target == NULL || target->proc != current->proc) {
			if (target != NULL)
				thread_release(target);
			return -ESRCH;
		}

		irq = spin_lock_irqsave(&target->proc->lock);
		atomic_raw_store_release(&target->cancel_pending, 1U);
		spin_unlock_irqrestore(&target->proc->lock, irq);

		/*
		 * This retained interrupt closes the RUNNING-to-wait-
		 * registration gap.  Non-cancelable waits treat it as a
		 * spurious wake because they do not inspect cancel_pending.
		 */
		sched_interrupt(target);
		thread_release(target);
		return 0;
	}

	/* A test or clear only applies to the calling thread. */
	if (args[0] != 0 && (tid_t)args[0] != current->tid)
		return -EINVAL;
	irq = spin_lock_irqsave(&current->proc->lock);

	pending = atomic_raw_load_acquire(&current->cancel_pending) != 0;
	if (operation == KERN_THREAD_CANCEL_CLEAR)
		atomic_raw_store_release(&current->cancel_pending, 0U);

	spin_unlock_irqrestore(&current->proc->lock, irq);

	return pending;
}

/* Handles usync(2), the user synchronization wait and wake primitive. */
static intptr_t
sys_usync_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct vm_object *shared_object;
	struct timespec timeout;
	uintptr_t key_object;
	uintptr_t key_offset;
	uint64_t ticks;
	uint64_t deadline;
	unsigned flags;
	int error;
	struct timespec now;
	struct kern_timespec absolute_time;
	struct kern_timespec current_time;
	struct kern_timespec duration;
	clockid_t clock;
	struct timespec relative;
	uint64_t now_ceil;

	process = current_process();
	shared_object = NULL;
	deadline = 0;

	/* Rejects a flag word this call does not define. */
	flags = (unsigned)args[5];
	if (process == NULL ||
	    (flags & ~(KERN_USYNC_PRIVATE | KERN_USYNC_CANCELABLE |
	    KERN_USYNC_ABSTIME | KERN_USYNC_CLOCK_REALTIME)) != 0 ||
	    ((flags & KERN_USYNC_CLOCK_REALTIME) != 0 &&
	    (flags & KERN_USYNC_ABSTIME) == 0))
		return -EINVAL;

	/* A private object is keyed by process; a shared one by its VM object. */
	if ((flags & KERN_USYNC_PRIVATE) != 0) {
		key_object = (uintptr_t)process;
		key_offset = args[0];
	} else {
		error = vmspace_shared_mapping_key(process->vmspace, args[0],
		    sizeof(uint32_t), &shared_object, &key_offset);
		if (error != 0)
			return -EINVAL;
		key_object = (uintptr_t)shared_object;
	}

	/* A wait converts its absolute or relative timeout to a deadline. */
	if ((unsigned)args[1] == KERN_USYNC_WAIT) {
		if (args[4] != 0) {
			error = EINVAL;
			goto out;
		}

		/* Turns an absolute timeout into the deadline this wait runs to. */
		if (args[3] != 0) {
			if ((flags & KERN_USYNC_ABSTIME) != 0) {
				error = copyin(args[3], &timeout, sizeof(timeout));
				if (error == 0)
					error = kern_timespec_validate(&timeout);
				if ((flags & KERN_USYNC_CLOCK_REALTIME) != 0)
					clock = CLOCK_REALTIME;
				else
					clock = CLOCK_MONOTONIC;
				if (error == 0)
					error = kern_clock_gettime(clock, &now);
				if (error == 0) {
					absolute_time.tv_sec = timeout.tv_sec;
					absolute_time.tv_nsec = (int32_t)timeout.tv_nsec;
					current_time.tv_sec = now.tv_sec;
					current_time.tv_nsec = (int32_t)now.tv_nsec;
					if (kern_timespec_compare(&absolute_time,
					    &current_time) <= 0)
						error = ETIMEDOUT;
				}

				/* Converts the remaining time into ticks. */
				if (error == 0)
					error = kern_timespec_sub(&absolute_time,
					    &current_time, &duration);
				if (error == 0) {
					relative.tv_sec = (time_t)duration.tv_sec;
					relative.tv_nsec = (long)duration.tv_nsec;
					error = kern_duration_to_ticks_ceil(&relative,
					    &ticks);
				}

				/* Takes the deadline, reusing the one a stop interrupted. */
				if (error == 0) {
					now_ceil = clock_ticks_ceil();
					error = kern_deadline_after(now_ceil, ticks, &deadline);
				}
			} else if (curthread != NULL &&
			    curthread->syscall_stop_redispatch &&
			    curthread->syscall_wait_deadline_valid) {
				deadline = curthread->syscall_wait_deadline;
				error = 0;
			} else {
				error = copyin(args[3], &timeout, sizeof(timeout));
				if (error == 0)
					error = kern_duration_to_ticks_ceil(&timeout,
					    &ticks);
				if (error == 0)
					error = syscall_restart_deadline_after(ticks,
					    &deadline);
			}

			/* A timeout that memory is too short to read is asked for again, as the word is. */
			if (error == ENOMEM)
				error = usync_pause(key_object, key_offset, (flags & KERN_USYNC_CANCELABLE) != 0);
			if (error != 0)
				goto out;
		}

		error = usync_wait(args[0], (uint32_t)args[2],
		    key_object, key_offset, deadline,
		    (flags & KERN_USYNC_CANCELABLE) != 0);
		goto out;
	}

	/* A wake takes only a count. */
	if ((unsigned)args[1] == KERN_USYNC_WAKE) {
		if (args[2] != 0 ||
		    args[3] != 0 ||
		    (flags & (KERN_USYNC_CANCELABLE | KERN_USYNC_ABSTIME |
		    KERN_USYNC_CLOCK_REALTIME)) != 0)
			error = EINVAL;
		else
			error = usync_wake(args[0], key_object, key_offset,
			    (unsigned)args[4]);
		goto out;
	}

	error = EINVAL;
out:
	if (shared_object != NULL)
		vm_object_put(shared_object);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles sigsuspend(2). */
static intptr_t
sys_sigsuspend_call(
	const uintptr_t args[6])
{
	struct process *process;
	sigset_t mask;
	unsigned long irq;
	int error;

	/* Refuses the call outside a thread context. */
	if (curthread == NULL)
		return -EINVAL;

	/* Rejects a call that names no process or no mask. */
	process = curthread->proc;
	if (process == NULL || args[0] == 0)
		return -EINVAL;

	/* Reads the mask that stands in for the duration of the wait. */
	error = copyin(args[0], &mask, sizeof(mask));
	if (error != 0)
		return -error;
	mask &= SIGNAL_VALID_MASK & ~POLL_SIGNAL_BIT(SIGKILL) &
	    ~POLL_SIGNAL_BIT(SIGSTOP);

	/* Installs the temporary mask and sleeps until a signal is selected. */
	irq = spin_lock_irqsave(&process->lock);

	/* Substitutes the caller's mask and waits under it. */
	curthread->signal_suspend_mask = curthread->signal_mask;
	curthread->signal_mask = mask;
	curthread->signal_suspended = 1;
	for (;;) {
		if (curthread->terminate_requested) {
			spin_unlock_irqrestore(&process->lock, irq);
			return -EINTR;
		}

		/* Runs a requested stop and then resumes waiting. */
		if (process->stop_requested) {
			spin_unlock_irqrestore(&process->lock, irq);
			process_stop_current(0);
			irq = spin_lock_irqsave(&process->lock);
			continue;
		}

		/* Ends the wait when a deliverable signal is this thread's. */
		if (signal_pending_unblocked_locked(curthread)) {
			spin_unlock_irqrestore(&process->lock, irq);

			/*
			 * The call was told of a signal: it runs again if the
			 * signal goes to another thread.
			 */
			curthread->signal_interrupted = 1;

			/* Waits on for a stop, or for a signal that has gone. */
			if (signal_stop_before_return(curthread) !=
			    SIGNAL_STOP_RETURN_INTERRUPT) {
				irq = spin_lock_irqsave(&process->lock);
				continue;
			}

			break;
		}

		kern_thread_sleep_signal_locked(0, &process->lock,
		    "sigsuspend");
	}

	/*
	 * The user-return hook restores the original mask before entering
	 * the selected handler.  Its sigreturn therefore resumes this call
	 * at EINTR.
	 */
	return -EINTR;
}

/* Handles sigreturn(2). */
static intptr_t
sys_sigreturn_call(
	const uintptr_t args[6])
{
	intptr_t restored;
	struct thread_signal_level *level;
	struct uapi_ucontext context;
	sigset_t restored_mask;
	uint32_t restart_number;
	uintptr_t restart_args[HAL_SYSCALL_ARGS];
	unsigned long irq;
	unsigned index;
	int restart;
	int copy_again;
	int error;
	enum signal_fatal fatal;

	/* Refuses a return without a token, a context or a handler to leave. */
	if (curthread == NULL ||
	    args[0] == 0 ||
	    args[1] == 0 ||
	    curthread->signal_depth == 0)
		return -EINVAL;

	/*
	 * Finds the handler level the token and the context name.  It is the
	 * innermost one unless handlers entered above it were left by
	 * longjmp(), which no sigreturn ever retires.
	 */
	error = sigreturn_find_level((uint32_t)args[0], args[1], &index);
	if (error != 0)
		return -error;

	/* Reads the context the handler hands back. */
	level = &curthread->signal_levels[index];

	/* The copy waits for memory as long as it takes, counted from here. */
	curthread->vm_shortage_slept = 0;
	do {
		error = copyin(args[1], &context, sizeof(context));
		copy_again = signal_copy_again(error, &fatal);
	} while (copy_again != 0);

	/*
	 * A kill that ended the wait for memory ends the process here: another
	 * thread may have taken it by the time the call returns.
	 */
	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);

	/* A context that cannot be read leaves the handler level as it is. */
	if (error != 0)
		return -error;

	/*
	 * The first signal ABI exposes machine state for diagnosis but does
	 * not yet permit userland to replace it.  Only the signal mask is
	 * mutable.
	 */
	restored_mask = context.uc_sigmask & SIGNAL_VALID_MASK &
	    ~POLL_SIGNAL_BIT(SIGKILL) & ~POLL_SIGNAL_BIT(SIGSTOP);
	context.uc_sigmask = level->saved_ucontext.uc_sigmask;

	/*
	 * The alternate stack is changed by sigaltstack(), never by handing a
	 * context back, so what the program wrote there is not looked at.
	 */
	context.uc_stack = level->saved_ucontext.uc_stack;
	if (kern_memcmp(&context, &level->saved_ucontext, sizeof(context)) != 0)
		return -EINVAL;

	/* Retires the levels of the handlers that were left without a return. */
	sigreturn_unwind_above(index);

	/* Restores the machine state and pops the signal level. */
	restart = level->restart_on_return != 0;
	restart_number = level->restart_number;
	kern_memcpy(restart_args, level->restart_args, sizeof(restart_args));
	if (hal_task_signal_return((uint32_t)args[0], &restored) != 0)
		return -EINVAL;
	if (level->used_altstack && curthread->signal_on_altstack_depth != 0)
		curthread->signal_on_altstack_depth--;
	irq = spin_lock_irqsave(&curthread->proc->lock);

	curthread->signal_mask = restored_mask;

	spin_unlock_irqrestore(&curthread->proc->lock, irq);

	/* Retires this handler level and restores the token of the one below. */
	kern_memset(level, 0, sizeof(*level));
	curthread->signal_depth--;
	if (curthread->signal_depth == 0)
		curthread->signal_token = 0;
	else
		curthread->signal_token =
		    curthread->signal_levels[curthread->signal_depth - 1U].token;

	/* Arranges the redispatch of an interrupted restartable call. */
	curthread->syscall_restart_valid = 0;
	if (restart) {
		curthread->syscall_restart_number = restart_number;
		kern_memcpy(curthread->syscall_restart_args, restart_args,
		    sizeof(curthread->syscall_restart_args));
		curthread->syscall_redispatch_valid = 1;
	}

	return restored;
}

/* Finds the live handler level that a sigreturn's token and context name. */
static int
sigreturn_find_level(
	uint32_t token,
	uintptr_t user_context,
	unsigned *index)
{
	const struct thread_signal_level *level;
	unsigned candidate;

	/* Searches the levels from the innermost one outward. */
	candidate = curthread->signal_depth;
	while (candidate > 0) {
		candidate--;
		level = &curthread->signal_levels[candidate];

		/* Every live level holds a token of its own, so the token names one. */
		if (level->token != token)
			continue;

		/* Refuses a context other than the one written for that level. */
		if (level->user_ucontext != user_context)
			return EINVAL;

		/* Succeeded: reports the level the return leaves. */
		*index = candidate;
		return 0;
	}

	/* No live level holds the token. */
	return EINVAL;
}

/*
 * Retires the handler levels above the one a sigreturn leaves.
 *
 * Their handlers were left by longjmp() into the handler below them, so
 * nothing they saved is ever resumed.  The HAL keeps its saved contexts
 * as a stack, so they are popped in order; each pop writes a stale
 * context into the frame, and the return of the named level replaces it
 * right after.
 */
static void
sigreturn_unwind_above(
	unsigned index)
{
	struct thread_signal_level *level;
	intptr_t discarded;
	unsigned top;
	int error;

	/* Pops every level above the named one, the innermost first. */
	while (curthread->signal_depth > index + 1U) {
		top = curthread->signal_depth - 1U;
		level = &curthread->signal_levels[top];

		/*
		 * Drops the context the HAL saved for the level.  The HAL and
		 * the thread push and pop their levels together, so a refusal
		 * means they disagree, and the frame may already hold a stale
		 * context the thread must not resume.
		 */
		error = hal_task_signal_return(level->token, &discarded);
		if (error != 0)
			exit1_signal(SIGSEGV);

		/* A level that moved onto the alternate stack gives it up. */
		if (level->used_altstack && curthread->signal_on_altstack_depth != 0)
			curthread->signal_on_altstack_depth--;

		/* Retires the level and exposes the token of the one below. */
		kern_memset(level, 0, sizeof(*level));
		curthread->signal_depth = top;
		curthread->signal_token = curthread->signal_levels[top - 1U].token;
	}
}

/*
 * Handles dup(2).
 *
 * The new descriptor names the same open file description, so the two share
 * the file offset, the status flags and the locks the description owns.
 * Opening /dev/fd/N is defined to do the same thing, and does it by the
 * open path handing back this very file rather than making a second one;
 * see i_descriptor_alias in <kern/inode.h>.
 */
static intptr_t
sys_dup_call(
	const uintptr_t args[6])
{
	struct process *process;
	int result;
	int error;

	/* Refuses the call without a descriptor table. */
	process = current_process();
	if (process == NULL || process->fd == NULL)
		return -EBADF;

	/* Duplicates onto the lowest free descriptor. */
	error = filedesc_dup(process->fd, (int)args[0], 0, 0, &result);
	if (error != 0)
		return -error;
	return result;
}

/* Handles dup2(2) and dup3(2). */
static intptr_t
sys_dup2_call(
	const uintptr_t args[6],
	int is_dup3)
{
	struct process *process;
	unsigned flags;
	int error;

	process = current_process();

	/* Refuses the call without a descriptor table. */
	flags = 0;
	if (process == NULL || process->fd == NULL)
		return -EBADF;

	/* Splits the descriptor flags out of the open flags. */
	if (is_dup3) {
		if (((int)args[2] & ~(O_CLOEXEC | O_CLOFORK)) != 0)
			return -EINVAL;
		if (((int)args[2] & O_CLOEXEC) != 0)
			flags |= FILEDESC_CLOEXEC;
		if (((int)args[2] & O_CLOFORK) != 0)
			flags |= FILEDESC_CLOFORK;
	}

	/* Duplicates onto the descriptor the caller named. */
	error = filedesc_dup2(process->fd, (int)args[0], (int)args[1],
	    flags, is_dup3);
	if (error != 0)
		return -error;
	return (intptr_t)(int)args[1];
}

/* Handles fcntl(2). */
static intptr_t
sys_fcntl_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct process *target;
	struct file *file;
	struct flock_record request;
	unsigned flags;
	unsigned dup_flags;
	unsigned descriptor_flags;
	uint64_t generation;
	int owner;
	int result;
	int error;
	int command;

	process = current_process();

	/* Refuses the call without a descriptor table. */
	command = (int)args[1];
	if (process == NULL || process->fd == NULL)
		return -EBADF;

	/* Runs the operation the command names. */
	switch (command) {
	case F_DUPFD:
	case F_DUPFD_CLOEXEC:
	case F_DUPFD_CLOFORK:
		if (command == F_DUPFD_CLOEXEC)
			dup_flags = FILEDESC_CLOEXEC;
		else if (command == F_DUPFD_CLOFORK)
			dup_flags = FILEDESC_CLOFORK;
		else
			dup_flags = 0;
		error = filedesc_dup(process->fd, (int)args[0], (int)args[2],
		    dup_flags, &result);
		if (error != 0)
			return -error;
		return result;

	/* Reports the descriptor flags. */
	case F_GETFD:
		error = filedesc_get_flags(process->fd, (int)args[0], &flags);
		if (error != 0)
			return -error;
		result = 0;
		if ((flags & FILEDESC_CLOEXEC) != 0)
			result |= FD_CLOEXEC;
		if ((flags & FILEDESC_CLOFORK) != 0)
			result |= FD_CLOFORK;
		return result;

	/* Installs the descriptor flags. */
	case F_SETFD:
		if (((int)args[2] & ~(FD_CLOEXEC | FD_CLOFORK)) != 0)
			return -EINVAL;
		descriptor_flags = 0;
		if (((int)args[2] & FD_CLOEXEC) != 0)
			descriptor_flags |= FILEDESC_CLOEXEC;
		if (((int)args[2] & FD_CLOFORK) != 0)
			descriptor_flags |= FILEDESC_CLOFORK;
		error = filedesc_set_flags(process->fd, (int)args[0],
		    descriptor_flags);
		if (error != 0)
			return -error;
		return 0;

	/* Reports the status flags of the open file. */
	case F_GETFL:

		/* This operation requires an I/O description rather than a release-only handle. */
		error = filedesc_get_file(process->fd, (int)args[0], &file);
		if (error != 0)
			return -error;

		/* Snapshot status while this temporary file reference remains live. */
		result = file_status_flags_get(file);
		(void)file_close(file);
		return result;

	/* Installs the status flags the file allows. */
	case F_SETFL:

		/* This operation requires an I/O description rather than a release-only handle. */
		error = filedesc_get_file(process->fd, (int)args[0], &file);
		if (error != 0)
			return -error;

		/*
		 * F_GETFL returns the access mode and immutable open flags as
		 * well as the flags F_SETFL may change.  Applications
		 * conventionally pass that value back after toggling
		 * O_NONBLOCK or O_APPEND; ignore the immutable bits rather
		 * than rejecting the standard idiom.
		 */
		/* Only a file that moves its data without a cache takes O_DIRECT. */
		if (((int)args[2] & O_DIRECT) != 0 &&
		    (file->f_ops == NULL || file->f_ops->pdirect == NULL)) {
			(void)file_close(file);
			return -EINVAL;
		}

		/*
		 * O_ASYNC turns asynchronous notification on or off.  A file
		 * that cannot be followed keeps the flag clear, which
		 * F_GETFL shows, and F_SETFL does not fail for it.
		 */
		if (((int)args[2] & O_ASYNC) != (file_status_flags_get(file) & O_ASYNC)) {
			error = file_async_set(file, ((int)args[2] & O_ASYNC) != 0);
			if (error != 0 && error != ENOTTY) {
				(void)file_close(file);
				return -error;
			}
		}
		file_status_flags_update(file, O_APPEND | O_NONBLOCK | O_DIRECT,
		    (int)args[2]);
		(void)file_close(file);
		return 0;
	case F_GETOWN:
		/* Only an open file description owns asynchronous-I/O signal state. */
		error = filedesc_get_file(process->fd, (int)args[0], &file);
		if (error != 0)
			return -error;

		/* The referenced file supplies the signal recipient before temporary ownership ends. */
		result = atomic_int_load_acquire(&file->f_signal_owner);
		(void)file_close(file);
		error = copyout(&result, args[2], sizeof(result));
		if (error != 0)
			return -error;
		return 0;
	case F_SETOWN:
		/* The owner must be a process or group in the caller's session. */
		owner = (int)args[2];
		if (owner == INT_MIN)
			return -EINVAL;
		generation = 0;
		if (owner > 0) {
			target = process_find_ref((pid_t)owner);
			if (target == NULL)
				return -ESRCH;
			if (target->session != process->session)
				error = EPERM;
			else
				error = 0;

			/* Keeps which process it is, since its number can be given to another later. */
			generation = target->generation;
			process_release(target);
			if (error != 0)
				return -error;
		} else if (owner < 0 && !process_pgrp_in_session(process->session,
		    (pid_t)-owner)) {
			return -ESRCH;
		}

		/* This operation requires an I/O description rather than a release-only handle. */
		error = filedesc_get_file(process->fd, (int)args[0], &file);
		if (error != 0)
			return -error;

		/* Publish the validated recipient, and the credential it is signaled under, while the file identity is stable. */
		error = file_async_set_owner(file, owner, generation);
		(void)file_close(file);
		if (error != 0)
			return -error;
		return 0;
	case F_GETLK:
	case F_SETLK:
	case F_SETLKW:
	case F_OFD_GETLK:
	case F_OFD_SETLK:
	case F_OFD_SETLKW:
		/* Runs one record-lock operation and reports a query's result. */
		error = copyin(args[2], &request, sizeof(request));
		if (error != 0)
			return -error;

		/* Typed lookup rejects non-I/O handles before any filesystem lock operation. */
		error = filedesc_get_file(process->fd, (int)args[0], &file);
		if (error != 0)
			return -error;

		/* Filesystem lock policy runs only for the referenced I/O description. */
		error = record_lock_fcntl(process, file, command, &request);
		(void)file_close(file);
		if (error == 0 &&
		    (command == F_GETLK || command == F_OFD_GETLK))
			error = copyout(&request, args[2], sizeof(request));
		if (error != 0)
			return -error;
		return 0;
	default:
		return -EINVAL;
	}
}

/* Handles pipe(2) and pipe2(2). */
static intptr_t
sys_pipe2_call(
	const uintptr_t args[6],
	int plain)
{
	struct process *process;
	struct file *read_file;
	struct file *write_file;
	int descriptors[2];
	int flags;
	unsigned fdflags;
	int error;

	/* Starts with neither end of the pipe created. */
	process = current_process();
	descriptors[0] = -1;
	descriptors[1] = -1;
	if (plain)
		flags = 0;
	else
		flags = (int)args[1];

	if (process == NULL || process->fd == NULL)
		return -EBADF;
	error = pipe_create(flags, &read_file, &write_file);
	if (error != 0)
		return -error;

	/* Installs both ends and reports them. */
	fdflags = 0;
	if ((flags & O_CLOEXEC) != 0)
		fdflags |= FILEDESC_CLOEXEC;
	if ((flags & O_CLOFORK) != 0)
		fdflags |= FILEDESC_CLOFORK;
	error = filedesc_install_pair(process->fd, read_file, fdflags,
	    write_file, fdflags, descriptors);
	if (error == 0)
		error = copyout(descriptors, args[0], sizeof(descriptors));
	if (error != 0) {
		if (descriptors[0] >= 0) {
			(void)filedesc_close(process->fd, descriptors[0]);
			(void)filedesc_close(process->fd, descriptors[1]);
		} else {
			(void)file_close(read_file);
			(void)file_close(write_file);
		}

		return -error;
	}

	return 0;
}

/* Handles fork(2). */
static intptr_t
sys_fork_call(
	const uintptr_t args[6])
{
	struct process *parent;
	struct process *child;
	int error;

	/* Forks and reports the child to the parent. */
	parent = current_process();
	(void)args;
	error = process_fork(parent, &child);
	if (error != 0)
		return -error;
	return child->pid;
}

/* Handles the vfork system call under posix_spawn. */
static intptr_t
sys_vfork_call(
	const uintptr_t args[6])
{
	struct process *parent;
	pid_t child;
	int error;

	/* Creates the borrowing child and waits until it execs or ends. */
	parent = current_process();
	(void)args;
	error = process_vfork(parent, &child);
	if (error != 0)
		return -error;

	/* Succeeded: the parent learns the child's pid. */
	return child;
}

/* Handles sched_yield(2). */
static intptr_t
sys_sched_yield_call(
	const uintptr_t args[6])
{
	if (args[0] != 0 ||
	    args[1] != 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	sched_yield();
	return 0;
}

/* Converts kernel ticks to the fixed unit of the times(2) record, rounding down. */
static uint64_t
times_units(
	uint64_t ticks)
{
	/* Returns the computed result. */
	return kern_ticks_to_rate(ticks, KERN_PROCESS_TIMES_HZ);
}

/* Handles times(2). */
static intptr_t
sys_times_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct process_times_record result;
	size_t record_size;
	uint64_t user_ticks;
	uint64_t system_ticks;
	uint64_t child_user_ticks;
	uint64_t child_system_ticks;
	int error;

	/* The record size selects the ABI version. */
	process = current_process();
	if (process == NULL ||
	    args[0] == 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	if (args[1] == 0)
		record_size = KERN_PROCESS_TIMES_V1_SIZE;
	else
		record_size = (size_t)args[1];
	if (record_size != KERN_PROCESS_TIMES_V1_SIZE &&
	    record_size != sizeof(result))
		return -EINVAL;

	/*
	 * Samples the accounting counters in the record's unit.  User and
	 * system time are converted apart, so their sums keep system time no
	 * larger than the total.
	 */
	user_ticks = times_units(atomic_u64_load_acquire(&process->user_ticks));
	system_ticks = times_units(
	    atomic_u64_load_acquire(&process->system_ticks));
	child_user_ticks = times_units(
	    atomic_u64_load_acquire(&process->child_user_ticks));
	child_system_ticks = times_units(
	    atomic_u64_load_acquire(&process->child_system_ticks));
	result.self_ticks = user_ticks + system_ticks;
	result.child_ticks = child_user_ticks + child_system_ticks;
	result.elapsed_ticks = times_units(sched_ticks());
	result.system_ticks = system_ticks;
	result.child_system_ticks = child_system_ticks;

	/* Reports the outcome of the call. */
	error = copyout(&result, args[0], record_size);
	if (error != 0)
		return -error;
	return 0;
}

/* Tests whether a process is selected by a priority which/who pair. */
static int
priority_matches(
	struct process *target,
	struct process *caller,
	int which,
	id_t who)
{
	struct ucred *target_cred;
	uid_t target_euid;
	const struct ucred *cred;

	target_euid = (uid_t)-1;
	cred = cred_current();

	/* A zero who names the caller's own process, group, or user. */
	if (who == 0) {
		if (which == PRIO_PROCESS)
			who = (id_t)caller->pid;
		else if (which == PRIO_PGRP)
			who = (id_t)caller->pgrp;
		else if (which == PRIO_USER)
			who = (id_t)cred->euid;
	}

	if (which == PRIO_PROCESS) {
		if (target->pid == (pid_t)who)
			return 1;
		return 0;
	}

	if (which == PRIO_PGRP) {
		if (target->pgrp == (pid_t)who)
			return 1;
		return 0;
	}

	/* Matches a target by the effective user identity it runs under. */
	if (which == PRIO_USER) {
		target_cred = cred_process_ref(target);
		if (target_cred != NULL) {
			target_euid = target_cred->euid;
			cred_release(target_cred);
		}

		if (target_euid == (uid_t)who)
			return 1;
		return 0;
	}

	return 0;
}

/* Handles getpriority(2). */
static intptr_t
sys_getpriority_call(
	const uintptr_t args[6])
{
	struct process *caller;
	struct process *target;
	pid_t cursor;
	int which;
	int found;
	int best;
	int error;
	int value;

	caller = current_process();
	cursor = -1;
	which = (int)args[0];
	found = 0;
	best = 20;

	/* Rejects a call that names no known target class. */
	if (caller == NULL ||
	    args[2] == 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0 ||
	    (which != PRIO_PROCESS && which != PRIO_PGRP && which != PRIO_USER))
		return -EINVAL;

	/* Reports the lowest nice value among the selected processes. */
	for (;;) {
		target = process_find_next_ref(cursor);
		if (target == NULL)
			break;
		cursor = target->pid;
		if (priority_matches(target, caller, which, (id_t)args[1])) {
			value = atomic_int_load_relaxed(&target->nice_value);
			if (!found || value < best)
				best = value;
			found = 1;
		}

		process_release(target);
	}

	if (!found)
		return -ESRCH;

	/* Reports the outcome of the call. */
	error = copyout(&best, args[2], sizeof(best));
	if (error != 0)
		return -error;
	return 0;
}

/* Handles setpriority(2). */
static intptr_t
sys_setpriority_call(
	const uintptr_t args[6])
{
	struct process *caller;
	struct process *target;
	pid_t cursor;
	int which;
	int value;
	int found;
	int denied;
	struct ucred *target_cred;
	int old;
	const struct ucred *cred;

	/* Starts with nothing found and nothing denied. */
	caller = current_process();
	cred = cred_current();
	cursor = -1;
	which = (int)args[0];
	value = (int)args[2];
	found = 0;
	denied = 0;

	/* Rejects a call that names no known target class. */
	if (caller == NULL ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0 ||
	    (which != PRIO_PROCESS && which != PRIO_PGRP && which != PRIO_USER))
		return -EINVAL;

	/* Clamps the value to the range nice values occupy. */
	if (value < -20)
		value = -20;
	if (value > 20)
		value = 20;

	/* Applies the value to every selected process the caller may change. */
	for (;;) {
		target = process_find_next_ref(cursor);
		if (target == NULL)
			break;
		cursor = target->pid;
		if (priority_matches(target, caller, which, (id_t)args[1])) {
			old = atomic_int_load_relaxed(&target->nice_value);
			found = 1;
			target_cred = cred_process_ref(target);
			if (target_cred == NULL ||
			    (cred->euid != 0 &&
			    cred->euid != target_cred->euid)) {
				cred_release(target_cred);
				process_release(target);
				denied = 1;
				continue;
			}

			/* Only the superuser may lower a nice value. */
			cred_release(target_cred);
			if (value < old && !cred_is_superuser(cred)) {
				denied = 1;
				process_release(target);
				continue;
			}

			atomic_int_store_relaxed(&target->nice_value, value);
#if !CONFIG_KERN_DESKTOP_BALANCER
			sched_set_process_priority(target, sched_nice_priority(value));
#endif
		}

		process_release(target);
	}

	if (!found)
		return -ESRCH;
	if (denied)
		return -EPERM;
	return 0;
}

/* Converts scheduler ticks to a timeval. */
static void
ticks_to_timeval(
	uint64_t ticks,
	struct timeval *value)
{
	struct timespec exact;

	/* Rounds down to whole microseconds. */
	kern_ticks_to_timespec(ticks, &exact);
	value->tv_sec = exact.tv_sec;
	value->tv_usec = exact.tv_nsec / 1000L;
}

/* Handles getrusage(2). */
static intptr_t
sys_getrusage_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct rusage usage;
	uint64_t user_ticks;
	uint64_t system_ticks;
	int error;

	/* Rejects a call that names no process or no output. */
	process = current_process();
	if (process == NULL ||
	    args[1] == 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;

	/* Reports the caller's own or its children's CPU time. */
	kern_memset(&usage, 0, sizeof(usage));
	if ((int)args[0] == RUSAGE_SELF) {
		user_ticks = atomic_u64_load_acquire(&process->user_ticks);
		system_ticks = atomic_u64_load_acquire(&process->system_ticks);
	} else if ((int)args[0] == RUSAGE_CHILDREN) {
		user_ticks = atomic_u64_load_acquire(&process->child_user_ticks);
		system_ticks = atomic_u64_load_acquire(
		    &process->child_system_ticks);
	} else {
		return -EINVAL;
	}

	ticks_to_timeval(user_ticks, &usage.ru_utime);
	ticks_to_timeval(system_ticks, &usage.ru_stime);

	/* Reports the outcome of the call. */
	error = copyout(&usage, args[1], sizeof(usage));
	if (error != 0)
		return -error;
	return 0;
}

/* Converts a timeval to scheduler ticks, rounding up. */
static int
timeval_ticks(
	const struct timeval *value,
	uint64_t *ticks)
{
	struct timespec duration;
	int error;

	/* Rejects a time this kernel does not represent. */
	if (value->tv_sec < 0 || value->tv_usec < 0 || value->tv_usec >= 1000000)
		return EINVAL;

	/* Rounds up to whole ticks; a time the tick counter cannot hold overflows. */
	duration.tv_sec = value->tv_sec;
	duration.tv_nsec = value->tv_usec * 1000L;
	error = kern_duration_to_ticks_ceil(&duration, ticks);
	if (error != 0)
		return error;

	/* Succeeded: the ticks that cover the time. */
	return 0;
}

/* Reads an interval timer into the user layout. */
static void
timer_snapshot(
	struct process *process,
	int which,
	struct itimerval *value)
{
	uint64_t remaining;
	uint64_t interval;

	(void)process_itimer_get(process, which, &remaining, &interval);
	kern_memset(value, 0, sizeof(*value));
	ticks_to_timeval(remaining, &value->it_value);
	ticks_to_timeval(interval, &value->it_interval);
}

/* Handles getitimer(2). */
static intptr_t
sys_getitimer_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct itimerval value;
	int which;
	int error;

	process = current_process();

	/* Rejects a call that names no known timer or no output. */
	which = (int)args[0];
	if (process == NULL ||
	    which < 0 ||
	    which > 2 ||
	    args[1] == 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;

	/* Samples the timer and copies it out. */
	timer_snapshot(process, which, &value);

	/* Reports the outcome of the call. */
	error = copyout(&value, args[1], sizeof(value));
	if (error != 0)
		return -error;
	return 0;
}

/* Handles setitimer(2). */
static intptr_t
sys_setitimer_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct itimerval value;
	struct itimerval old;
	uint64_t remaining;
	uint64_t interval;
	int which;
	int error;
	uint64_t old_remaining;
	uint64_t old_interval;

	process = current_process();

	/* Rejects a call that names no known timer. */
	which = (int)args[0];
	if (process == NULL ||
	    which < 0 ||
	    which > 2 ||
	    args[1] == 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;

	/* Converts both intervals to ticks. */
	error = copyin(args[1], &value, sizeof(value));
	if (error != 0)
		return -error;
	error = timeval_ticks(&value.it_value, &remaining);
	if (error != 0)
		return -error;
	error = timeval_ticks(&value.it_interval, &interval);
	if (error != 0)
		return -error;

	/* Arms the timer and reports the previous setting. */
	(void)process_itimer_set(process, which, remaining, interval,
	    &old_remaining, &old_interval);
	kern_memset(&old, 0, sizeof(old));
	ticks_to_timeval(old_remaining, &old.it_value);
	ticks_to_timeval(old_interval, &old.it_interval);
	if (args[2] != 0) {
		error = copyout(&old, args[2], sizeof(old));
		if (error != 0)
			return -error;
	}

	return 0;
}

/* Handles execve(2). */
static intptr_t
sys_execve_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct exec_args copy;
	char *path;
	int error;

	/* Rejects a call that sets a reserved argument. */
	process = current_process();
	if (process == NULL || args[3] != 0 || args[4] != 0 || args[5] != 0)
		return -EINVAL;

	/* Takes the buffer the path of the image is read into. */
	path = kern_path_buffer_get();
	if (path == NULL)
		return -ENOMEM;

	/* Reads the path of the image to run. */
	error = copyinstr(args[0], path, KERN_PATH_BUFFER_BYTES, NULL);
	if (error != 0) {
		kern_path_buffer_put(path);
		return -error;
	}

	/* Copies both vectors into kernel memory before the image loads. */
	exec_args_init(&copy);
	error = exec_args_copy_vector(&copy, args[1], 0, 0);
	if (error == 0)
		error = exec_args_copy_vector(&copy, args[2], 1, 1);
	if (error == 0)
		error = exec_args_finish(&copy);

	/* Runs the image with the copied vectors. */
	if (error == 0)
		error = process_execve(process, path, copy.argv, copy.envp);
	exec_args_release(&copy);
	kern_path_buffer_put(path);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles fexecve(2). */
static intptr_t
sys_fexecve_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct exec_args copy;
	struct file *file;
	int error;

	/* Rejects a call that sets a reserved argument. */
	process = current_process();
	if (process == NULL ||
	    process->fd == NULL ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;

	/* Rejects a descriptor that names no open image. */
	file = filedesc_get_ref(process->fd, (int)args[0]);
	if (file == NULL)
		return -EBADF;

	/* Copies both vectors into kernel memory before the image loads. */
	exec_args_init(&copy);
	error = exec_args_copy_vector(&copy, args[1], 0, 0);
	if (error == 0)
		error = exec_args_copy_vector(&copy, args[2], 1, 1);
	if (error == 0)
		error = exec_args_finish(&copy);

	/* Runs the image with the copied vectors. */
	if (error == 0)
		error = process_fexecve(process, file, copy.argv, copy.envp);
	exec_args_release(&copy);
	(void)file_close(file);

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/*
 * Handles sandbox_spawn (ws168-p002; uapi/sandbox.h): reads and checks
 * the versioned request, takes the image, the files and the argument
 * vector, makes the sandbox's set, and starts the child.  Returns its
 * PID.
 */
static intptr_t
sys_sandbox_spawn_call(
	const uintptr_t args[6])
{
	struct sandbox_spawn request;
	struct sandbox_spawn_plan plan;
	struct exec_args copy;
	struct process *process;
	struct process *child;
	unsigned index;
	pid_t pid;
	int error;

	/* One argument: the request. */
	process = current_process();
	if (process == NULL || process->fd == NULL)
		return -EINVAL;
	if (args[1] != 0 ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;
	error = sandbox_request_read(args[0], &request);
	if (error != 0)
		return -error;

	/* The image and the files, each held. */
	kern_memset(&plan, 0, sizeof(plan));
	plan.image = filedesc_get_ref(process->fd, request.image);
	if (plan.image == NULL)
		return -EBADF;
	error = sandbox_files_take(process, &request, &plan);

	/* The argument vector, the limits and the set. */
	exec_args_init(&copy);
	if (error == 0)
		error = exec_args_copy_vector(&copy, (uintptr_t)request.argv, 0, 0);
	if (error == 0)
		error = exec_args_finish(&copy);
	if (error == 0) {
		plan.argv = copy.argv;
		plan.memory_max = request.memory_max;
		plan.cpu_seconds = request.cpu_seconds;
		plan.write_max = request.write_max;
		plan.sandbox = sandbox_create(request.flags, request.allow);
		if (plan.sandbox == NULL)
			error = ENOMEM;
	}

	/* The child. */
	pid = 0;
	if (error == 0) {
		error = process_spawn_sandbox(process, &plan, &child);
		if (error == 0)
			pid = child->pid;
	}

	/* What was held, let go. */
	if (plan.sandbox != NULL)
		sandbox_free(plan.sandbox);
	exec_args_release(&copy);
	for (index = 0U; index < plan.count; index++)
		(void)file_close(plan.files[index]);
	(void)file_close(plan.image);

	/* Not started. */
	if (error != 0)
		return -error;

	/* Succeeded: the child's PID. */
	return pid;
}

/*
 * Reads a sandbox_spawn request (versioned by its size): at least the
 * first version; bytes beyond what this kernel knows must be zero
 * (E2BIG otherwise, and for more than SANDBOX_SPAWN_SIZE_MAX); no flag or
 * allow bit this kernel does not know (EINVAL).
 */
static int
sandbox_request_read(
	uintptr_t address,
	struct sandbox_spawn *request)
{
	uint8_t extra[64];
	uint32_t size;
	size_t offset;
	size_t chunk;
	size_t index;
	int error;

	/* The size first. */
	if (address == 0U)
		return EFAULT;
	error = copyin(address, &size, sizeof(size));
	if (error != 0)
		return error;
	if (size < SANDBOX_SPAWN_SIZE_V1)
		return EINVAL;
	if (size > SANDBOX_SPAWN_SIZE_MAX)
		return E2BIG;

	/* The part this kernel knows. */
	kern_memset(request, 0, sizeof(*request));
	error = copyin(address, request, sizeof(*request));
	if (error != 0)
		return error;

	/* The rest, which must be zero. */
	for (offset = sizeof(*request); offset < size; offset += chunk) {
		chunk = size - offset;
		if (chunk > sizeof(extra))
			chunk = sizeof(extra);
		error = copyin(address + offset, extra, chunk);
		if (error != 0)
			return error;
		for (index = 0U; index < chunk; index++) {
			if (extra[index] != 0U)
				return E2BIG;
		}
	}

	/* Only flags and allow bits this kernel knows, and a sane count of files. */
	if ((request->flags & ~SANDBOX_SPAWN_KNOWN) != 0U)
		return EINVAL;
	if ((request->allow & ~SANDBOX_ALLOW_KNOWN) != 0U)
		return EINVAL;
	if (request->fd_count > SANDBOX_FD_MAX)
		return EINVAL;

	/* Succeeded: the request. */
	return 0;
}

/*
 * Takes the files a request hands over: each number in range and used
 * once (EINVAL), each descriptor an open file of the caller's (EBADF).
 * The references are in the plan, for the caller to let go.
 */
static int
sandbox_files_take(
	struct process *process,
	const struct sandbox_spawn *request,
	struct sandbox_spawn_plan *plan)
{
	struct sandbox_fd mapping[SANDBOX_FD_MAX];
	unsigned used;
	unsigned index;
	int error;

	/* The mapping. */
	if (request->fd_count == 0U)
		return 0;
	if (request->fds == 0U)
		return EFAULT;
	error = copyin((uintptr_t)request->fds, mapping, request->fd_count * sizeof(mapping[0]));
	if (error != 0)
		return error;

	/* Each entry: a number used once, an open file. */
	used = 0U;
	for (index = 0U; index < request->fd_count; index++) {
		if (mapping[index].to < 0 || mapping[index].to >= (int32_t)SANDBOX_FD_MAX)
			return EINVAL;
		if ((used & (1U << mapping[index].to)) != 0U)
			return EINVAL;
		used |= 1U << mapping[index].to;
		plan->files[plan->count] = filedesc_get_ref(process->fd, mapping[index].from);
		if (plan->files[plan->count] == NULL)
			return EBADF;
		plan->numbers[plan->count] = mapping[index].to;
		plan->count++;
	}

	/* Succeeded: the files held. */
	return 0;
}

/* Handles waitpid(2). */
static SYSCALL_EXT intptr_t
sys_waitpid_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct process_wait_event event;
	struct uaccess_pin pin;
	int status;
	pid_t result;
	int error;
	int wait_options;

	process = current_process();
	status = 0;
	error = 0;

	/*
	 * Rejects options this kernel does not know, and unused arguments.
	 * The flag word is compared whole, so the high bits are refused too.
	 */
	if ((args[3] & ~(uintptr_t)KERN_WAIT_CANCELABLE) != 0 ||
	    args[4] != 0 ||
	    args[5] != 0 ||
	    ((int)args[2] & ~(WNOHANG | WUNTRACED | WCONTINUED)) != 0)
		return -EINVAL;

	/* Lets a cancellation end the wait when the C library asks for it. */
	wait_options = (int)args[2];
	if ((args[3] & KERN_WAIT_CANCELABLE) != 0)
		wait_options |= PROCESS_WAIT_CANCELABLE;

	/* Pins the status output before the child can be consumed. */
	if (args[1] != 0) {
		error = uaccess_pin(args[1], sizeof(status), HAL_SPACE_WRITE, &pin);
		if (error != 0)
			return -error;
	} else {
		kern_memset(&pin, 0, sizeof(pin));
	}

	/* Commits the event straight away when no status is wanted. */
	result = process_wait_select(process, (pid_t)args[0], wait_options,
	    &event);
	if (result <= 0 || args[1] == 0) {
		if (result > 0) {
			error = process_wait_commit(&event);
			if (error != 0) {
				process_wait_abort(&event);
				result = -error;
			}
		}

		uaccess_unpin(&pin);
		return result;
	}

	/* Reports the status, then consumes the event. */
	status = event.status;
	error = copyout_pinned(&pin, 0, &status, sizeof(status));
	if (error == 0)
		error = process_wait_commit(&event);
	if (error != 0)
		process_wait_abort(&event);
	uaccess_unpin(&pin);
	if (error != 0)
		return -error;
	return result;
}

/* Handles ptrace(2). */
static SYSCALL_EXT intptr_t
sys_ptrace_call(
	const uintptr_t args[6])
{
#if !defined(__x86_64__) && !defined(__aarch64__)

	/*
	 * The registers a debugger reads are described in <uapi/reg.h> for
	 * amd64 and aarch64 only, so src/kern/proc/ptrace.c is not part of the
	 * other kernels yet.  Those report the request as one this system
	 * does not have.
	 */
	(void)args;
	return -ENOSYS;

#else
	intptr_t result;
	int error;

	result = 0;
	error = kern_ptrace((int)args[0], (pid_t)args[1], args[2],
	    (int)args[3], &result);

	/* Reports the failure. */
	if (error != 0)
		return -error;

	/* Reports what the request returned. */
	return result;

#endif
}


/*
 * Handles wait4(2).
 *
 * Reaps a child as waitpid does, and reports what that child spent while it
 * ran, together with what the children it waited for spent: the same time
 * the reaping charges to the caller's RUSAGE_CHILDREN.  The commit of the
 * event reads it, after the child's threads were reaped and before the child
 * is freed.
 */
static SYSCALL_EXT intptr_t
sys_wait4_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct process_wait_event event;
	struct uaccess_pin pin;
	struct rusage usage;
	uint64_t user_ticks;
	uint64_t system_ticks;
	int status;
	pid_t result;
	int error;
	int wait_options;

	process = current_process();
	status = 0;
	error = 0;
	user_ticks = 0;
	system_ticks = 0;
	kern_memset(&usage, 0, sizeof(usage));

	/* Rejects options this kernel does not know, and unused arguments. */
	if ((args[4] & ~(uintptr_t)KERN_WAIT_CANCELABLE) != 0 ||
	    args[5] != 0 ||
	    ((int)args[2] & ~(WNOHANG | WUNTRACED | WCONTINUED)) != 0)
		return -EINVAL;

	/* Lets a cancellation end the wait when the C library asks for it. */
	wait_options = (int)args[2];
	if ((args[4] & KERN_WAIT_CANCELABLE) != 0)
		wait_options |= PROCESS_WAIT_CANCELABLE;

	/* Pins the status output before the child can be consumed. */
	if (args[1] != 0) {
		error = uaccess_pin(args[1], sizeof(status), HAL_SPACE_WRITE,
		    &pin);
		if (error != 0)
			return -error;
	} else {
		kern_memset(&pin, 0, sizeof(pin));
	}
	result = process_wait_select(process, (pid_t)args[0], wait_options,
	    &event);

	/* Commits the event straight away when no status is wanted. */
	if (result <= 0 || args[1] == 0) {
		if (result > 0) {
			error = process_wait_commit_usage(&event, &user_ticks,
			    &system_ticks);
			if (error != 0) {
				process_wait_abort(&event);
				result = -error;
			}
		}
		uaccess_unpin(&pin);

		/* The cost is reported once the child has been reaped. */
		if (result > 0 && args[3] != 0) {
			ticks_to_timeval(user_ticks, &usage.ru_utime);
			ticks_to_timeval(system_ticks, &usage.ru_stime);
			error = copyout(&usage, args[3], sizeof(usage));
			if (error != 0)
				return -error;
		}
		return result;
	}

	/* Reports the status, then consumes the event. */
	status = event.status;
	error = copyout_pinned(&pin, 0, &status, sizeof(status));
	if (error == 0)
		error = process_wait_commit_usage(&event, &user_ticks,
		    &system_ticks);
	if (error != 0)
		process_wait_abort(&event);
	uaccess_unpin(&pin);
	if (error != 0)
		return -error;

	/* Handles a caller that wanted the cost as well as the status. */
	if (args[3] != 0) {
		ticks_to_timeval(user_ticks, &usage.ru_utime);
		ticks_to_timeval(system_ticks, &usage.ru_stime);
		error = copyout(&usage, args[3], sizeof(usage));
		if (error != 0)
			return -error;
	}
	return result;
}

/* Handles waitid(2). */
static SYSCALL_EXT intptr_t
sys_waitid_call(
	const uintptr_t args[6])
{
	struct process *process;
	struct process_wait_event event;
	siginfo_t information;
	idtype_t type;
	id_t id;
	int options;
	pid_t selector;
	pid_t result;
	unsigned mask;
	int error;
	int wait_options;

	process = current_process();
	type = (idtype_t)args[0];
	id = (id_t)args[1];
	options = (int)args[3];
	mask = 0;

	/* Converts the options and the id type into a wait selection. */
	if (process == NULL ||
	    args[2] == 0 ||
	    (args[4] & ~(uintptr_t)KERN_WAIT_CANCELABLE) != 0 ||
	    args[5] != 0 ||
	    (options & ~(WEXITED | WSTOPPED | WCONTINUED | WNOHANG |
	    WNOWAIT)) != 0)
		return -EINVAL;
	if ((options & WEXITED) != 0)
		mask |= PROCESS_WAIT_EVENT_EXITED;
	if ((options & WSTOPPED) != 0)
		mask |= PROCESS_WAIT_EVENT_STOPPED;
	if ((options & WCONTINUED) != 0)
		mask |= PROCESS_WAIT_EVENT_CONTINUED;
	if (mask == 0)
		return -EINVAL;
	if (type == P_ALL) {
		selector = -1;
	} else if (type == P_PID && id > 0 && id <= INT32_MAX) {
		selector = (pid_t)id;
	} else if (type == P_PGID && id <= INT32_MAX) {
		if (id == 0)
			selector = 0;
		else
			selector = -(pid_t)id;
	} else {
		return -EINVAL;
	}

	/* Lets a cancellation end the wait when the C library asks for it. */
	wait_options = options & WNOHANG;
	if ((args[4] & KERN_WAIT_CANCELABLE) != 0)
		wait_options |= PROCESS_WAIT_CANCELABLE;

	/* Selects and reserves the event, sleeping until there is one. */
	result = process_wait_select_mask(process, selector, wait_options,
	    mask, &event);
	if (result < 0)
		return result;

	/* Fills the signal information for the selected event. */
	kern_memset(&information, 0, sizeof(information));
	if (result == 0) {
		error = copyout(&information, args[2], sizeof(information));
		if (error != 0)
			return -EFAULT;
		return 0;
	}

	/* Renders the event as the signal information a caller sees. */
	information.si_signo = SIGCHLD;
	information.si_pid = event.pid;
	information.si_uid = event.uid;
	if (event.kind == PROCESS_WAIT_STOPPED) {
		information.si_code = CLD_STOPPED;
		information.si_status = WSTOPSIG(event.status);
	} else if (event.kind == PROCESS_WAIT_CONTINUED) {
		information.si_code = CLD_CONTINUED;
		information.si_status = SIGCONT;
	} else if (WIFEXITED(event.status)) {
		information.si_code = CLD_EXITED;
		information.si_status = WEXITSTATUS(event.status);
	} else {
		information.si_code = CLD_KILLED;
		information.si_status = WTERMSIG(event.status);
	}

	/* WNOWAIT leaves the event for a later wait. */
	error = copyout(&information, args[2], sizeof(information));
	if (error != 0 || (options & WNOWAIT) != 0) {
		process_wait_abort(&event);
	} else {
		error = process_wait_commit(&event);
		if (error != 0)
			process_wait_abort(&event);
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles getrlimit(2) and setrlimit(2). */
static SYSCALL_EXT intptr_t
sys_resource_limit_call(
	const uintptr_t args[6],
	int setting)
{
	struct process *process;
	struct rlimit_record limit;
	int error;

	/* Rejects a call that sets a reserved argument. */
	process = current_process();
	if (process == NULL ||
	    args[2] != 0 ||
	    args[3] != 0 ||
	    args[4] != 0 ||
	    args[5] != 0)
		return -EINVAL;

	/* Sets or reports the limit, as the entry point asks. */
	if (setting) {
		error = copyin(args[1], &limit, sizeof(limit));
		if (error == 0)
			error = resource_limit_set(process, (int)args[0], &limit);
	} else {
		error = resource_limit_get(process, (int)args[0], &limit);
		if (error == 0)
			error = copyout(&limit, args[1], sizeof(limit));
	}

	/* Reports the outcome of the call. */
	if (error != 0)
		return -error;
	return 0;
}

/* Handles the process and session identity system calls. */
static intptr_t
sys_process_identity_call(
	uint32_t number,
	const uintptr_t args[6])
{
	struct process *process;
	struct process *target;
	pid_t pid;
	pid_t value;
	intptr_t result;
	int error;

	/* Refuses the call outside a process context. */
	process = current_process();
	if (process == NULL)
		return -EINVAL;

	/* Reports or changes the identity the call number names. */
	switch (number) {
	case KERN_SYS_getpid:
		return process->pid;
	case KERN_SYS_getppid:
		result = process_parent_pid(process);
		return result;
	case KERN_SYS_getpgrp:
		return process->pgrp;

	/* Reports the group of the caller or of the named process. */
	case KERN_SYS_getpgid:
		pid = (pid_t)args[0];
		if (pid == 0)
			return process->pgrp;
		target = process_find_ref(pid);
		if (target != NULL) {
			value = target->pgrp;
			process_release(target);
			return value;
		}

		return -ESRCH;

	/* Moves a process into a group. */
	case KERN_SYS_setpgid:
		error = process_setpgid(process, (pid_t)args[0],
		    (pid_t)args[1]);
		if (error != 0)
			return -error;
		return 0;

	/* Starts a session and reports the one a process belongs to. */
	case KERN_SYS_setsid:
		result = process_setsid(process);
		return result;
	case KERN_SYS_getsid:
		pid = (pid_t)args[0];
		if (pid == 0)
			return process->session;
		target = process_find_ref(pid);
		if (target != NULL) {
			value = target->session;
			process_release(target);
			return value;
		}

		return -ESRCH;
	default:
		return -ENOSYS;
	}
}

/* Runs the handler of one system call number. */
static intptr_t
syscall_dispatch_body(
	uint32_t number,
	const uintptr_t args[6])
{
	struct process *process;
	intptr_t result;
	int permitted;
	int answered;
	int error;

	/* A sandboxed process makes only the calls of its set (ws168-p002), redispatched ones too; the terminal query is answered. */
	process = NULL;
	if (curthread != NULL)
		process = curthread->proc;
	if (process != NULL && process->sandbox != NULL) {
		answered = sandbox_answers(number, args, &result);
		if (answered)
			return result;
		permitted = sandbox_permits(process->sandbox, number, args);
		if (!permitted) {
			result = sandbox_deny(process, number);
			return result;
		}
	}

	/* Runs the handler the call number names. */
	switch (number) {
	case KERN_SYS_exit:
		exit1((int)args[0]);

	/* Opens files and moves through the directory tree. */
	case KERN_SYS_open:
		result = sys_open_call(args, 0);
		break;
	case KERN_SYS_openat:
		result = sys_open_call(args, 1);
		break;
	case KERN_SYS_close:
		result = sys_close_call(args);
		break;
	case KERN_SYS_read:
		result = sys_read_call(args);
		break;
	case KERN_SYS_write:
		result = sys_write_call(args);
		break;
	case KERN_SYS_lseek:
		result = sys_lseek_call(args);
		break;
	case KERN_SYS_fstat:
		result = sys_fstat_call(args);
		break;
	case KERN_SYS_getdents:
		result = sys_getdents_call(args);
		break;
	case KERN_SYS_chdir:
		result = sys_chdir_call(args);
		break;
	case KERN_SYS_fchdir:
		result = sys_fchdir_call(args);
		break;
	case KERN_SYS_chroot:
		result = sys_chroot_call(args);
		break;
	case KERN_SYS_flock:
		result = sys_flock_call(args);
		break;
	case KERN_SYS_setproctitle:
		result = sys_setproctitle_call(args);
		break;
	case KERN_SYS_mknodat:
		result = sys_mknodat_call(args);
		break;
	case KERN_SYS_getcwd:
		result = sys_getcwd_call(args);
		break;

	/* Maps and unmaps address space. */
	case KERN_SYS_mmap:
		result = sys_mmap_call(args);
		break;
	case KERN_SYS_munmap:
		result = sys_munmap_call(args);
		break;
	case KERN_SYS_mprotect:
		result = sys_mprotect_call(args);
		break;

	/* Reaches devices and kernel state directly. */
	case KERN_SYS_ioctl:
		result = sys_ioctl_call(args);
		break;
	case KERN_SYS_sysctl:
		result = sys_sysctl_call(args);
		break;

	/* Waits for a descriptor to become ready. */
	case KERN_SYS_ppoll:
		result = sys_ppoll_call(args);
		break;
	case KERN_SYS_pselect:
		result = sys_pselect_call(args);
		break;

	/* Handles the signal calls that carry their own stack or wait. */
	case KERN_SYS_sigaltstack:
		result = sys_sigaltstack_call(args);
		break;
	case KERN_SYS_sigtimedwait:
		result = sys_sigtimedwait_call(args);
		break;
	case KERN_SYS_sigqueue:
		result = sys_sigqueue_call(args);
		break;

	/* Creates threads and steers the ones that exist. */
	case KERN_SYS_thread_create:
		result = sys_thread_create_call(args);
		break;
	case KERN_SYS_thread_exit:
		result = sys_thread_exit_call(args);
		break;
	case KERN_SYS_thread_join:
		result = sys_thread_join_call(args);
		break;
	case KERN_SYS_thread_detach:
		result = sys_thread_detach_call(args);
		break;
	case KERN_SYS_thread_self:
		result = sys_thread_self_call(args);
		break;
	case KERN_SYS_thread_kill:
		result = sys_thread_kill_call(args);
		break;
	case KERN_SYS_thread_cancel:
		result = sys_thread_cancel_call(args);
		break;
	case KERN_SYS_usync:
		result = sys_usync_call(args);
		break;

	/* Reads clocks and drives the per-process timers. */
	case KERN_SYS_clock_gettime:
		result = sys_clock_gettime_call(args);
		break;
	case KERN_SYS_clock_getres:
		result = sys_clock_getres_call(args);
		break;
	case KERN_SYS_clock_settime:
		result = sys_clock_settime_call(args);
		break;
	case KERN_SYS_timer_create:
		result = sys_timer_create_call(args);
		break;
	case KERN_SYS_timer_delete:
		result = sys_timer_delete_call(args);
		break;
	case KERN_SYS_timer_settime:
		result = sys_timer_settime_call(args);
		break;
	case KERN_SYS_timer_gettime:
		result = sys_timer_gettime_call(args);
		break;
	case KERN_SYS_timer_getoverrun:
		result = sys_timer_getoverrun_call(args);
		break;

	/* Attaches file systems and reports their statistics. */
	case KERN_SYS_mount:
		result = sys_mount_call(args);
		break;
	case KERN_SYS_unmount:
		result = sys_unmount_call(args);
		break;
	case KERN_SYS_statvfs:
		result = sys_statvfs_call(args, 0);
		break;
	case KERN_SYS_fstatvfs:
		result = sys_statvfs_call(args, 1);
		break;

	/* Reads and writes extended attributes. */
	case KERN_SYS_getxattr:
		result = sys_getxattr_call(args, 0, 0);
		break;
	case KERN_SYS_lgetxattr:
		result = sys_getxattr_call(args, 0, 1);
		break;
	case KERN_SYS_fgetxattr:
		result = sys_getxattr_call(args, 1, 0);
		break;
	case KERN_SYS_setxattr:
		result = sys_setxattr_call(args, 0, 0);
		break;
	case KERN_SYS_lsetxattr:
		result = sys_setxattr_call(args, 0, 1);
		break;
	case KERN_SYS_fsetxattr:
		result = sys_setxattr_call(args, 1, 0);
		break;
	case KERN_SYS_listxattr:
		result = sys_listxattr_call(args, 0, 0);
		break;
	case KERN_SYS_llistxattr:
		result = sys_listxattr_call(args, 0, 1);
		break;
	case KERN_SYS_flistxattr:
		result = sys_listxattr_call(args, 1, 0);
		break;
	case KERN_SYS_removexattr:
		result = sys_removexattr_call(args, 0, 0);
		break;
	case KERN_SYS_lremovexattr:
		result = sys_removexattr_call(args, 0, 1);
		break;
	case KERN_SYS_fremovexattr:
		result = sys_removexattr_call(args, 1, 0);
		break;

	/* Administers quotas and snapshots. */
	case KERN_SYS_quotactl:
		result = sys_quotactl_call(args);
		break;
	case KERN_SYS_snapshotctl:
		result = sys_snapshotctl_call(args);
		break;

	/* Sleeps for an interval. */
	case KERN_SYS_nanosleep:
		result = sys_nanosleep_call(args);
		break;

	/* Moves the program break. */
	case KERN_SYS_brk:
		result = sys_brk_call(args);
		break;

	/* Carries the whole socket interface. */
	case KERN_SYS_socket:
		result = sys_socket_call(args);
		break;
	case KERN_SYS_socketpair:
		result = sys_socketpair_call(args);
		break;
	case KERN_SYS_sendmsg:
		result = sys_sendmsg_call(args);
		break;
	case KERN_SYS_recvmsg:
		result = sys_recvmsg_call(args);
		break;
	case KERN_SYS_bind:
		result = sys_bind_call(args);
		break;
	case KERN_SYS_connect:
		result = sys_connect_call(args);
		break;
	case KERN_SYS_listen:
		result = sys_listen_call(args);
		break;
	case KERN_SYS_accept:
		result = sys_accept_call(args);
		break;
	case KERN_SYS_sendto:
		result = sys_sendto_call(args);
		break;
	case KERN_SYS_recvfrom:
		result = sys_recvfrom_call(args);
		break;
	case KERN_SYS_shutdown:
		result = sys_shutdown_call(args);
		break;
	case KERN_SYS_getsockname:
		result = sys_socket_name_call(args, 0);
		break;
	case KERN_SYS_getpeername:
		result = sys_socket_name_call(args, 1);
		break;
	case KERN_SYS_setsockopt:
		result = sys_setsockopt_call(args);
		break;
	case KERN_SYS_getsockopt:
		result = sys_getsockopt_call(args);
		break;

	/* Forks and yields. */
	case KERN_SYS_fork:
		result = sys_fork_call(args);
		break;
	case KERN_SYS_vfork:
		result = sys_vfork_call(args);
		break;
	case KERN_SYS_sandbox_spawn:
		result = sys_sandbox_spawn_call(args);
		break;
	case KERN_SYS_sched_yield:
		result = sys_sched_yield_call(args);
		break;
	case KERN_SYS_times:
		result = sys_times_call(args);
		break;

	/* Flushes every dirty buffer. */
	case KERN_SYS_sync:
		result = -(long)mount_sync_all();
		break;

	/* Reads and sets scheduling priority and accounting. */
	case KERN_SYS_getpriority:
		result = sys_getpriority_call(args);
		break;
	case KERN_SYS_setpriority:
		result = sys_setpriority_call(args);
		break;
	case KERN_SYS_getrusage:
		result = sys_getrusage_call(args);
		break;
	case KERN_SYS_getitimer:
		result = sys_getitimer_call(args);
		break;
	case KERN_SYS_setitimer:
		result = sys_setitimer_call(args);
		break;

	/* Replaces the image and reaps children. */
	case KERN_SYS_execve:
		result = sys_execve_call(args);
		break;
	case KERN_SYS_fexecve:
		result = sys_fexecve_call(args);
		break;
	case KERN_SYS_waitpid:
		result = sys_waitpid_call(args);
		break;
	case KERN_SYS_wait4:
		result = sys_wait4_call(args);
		break;
	case KERN_SYS_ptrace:
		result = sys_ptrace_call(args);
		break;
	case KERN_SYS_waitid:
		result = sys_waitid_call(args);
		break;

	/* Reads and sets the resource limits. */
	case KERN_SYS_getrlimit:
		result = sys_resource_limit_call(args, 0);
		break;
	case KERN_SYS_setrlimit:
		result = sys_resource_limit_call(args, 1);
		break;

	/* Reads and sets the process identifiers. */
	case KERN_SYS_getpid:
	case KERN_SYS_getppid:
	case KERN_SYS_getpgrp:
	case KERN_SYS_getpgid:
	case KERN_SYS_setpgid:
	case KERN_SYS_setsid:
	case KERN_SYS_getsid:
		result = sys_process_identity_call(number, args);
		break;

	/* Duplicates descriptors and creates pipes. */
	case KERN_SYS_dup:
		result = sys_dup_call(args);
		break;
	case KERN_SYS_dup2:
		result = sys_dup2_call(args, 0);
		break;
	case KERN_SYS_dup3:
		result = sys_dup2_call(args, 1);
		break;
	case KERN_SYS_fcntl:
		result = sys_fcntl_call(args);
		break;
	case KERN_SYS_pipe:
		result = sys_pipe2_call(args, 1);
		break;
	case KERN_SYS_pipe2:
		result = sys_pipe2_call(args, 0);
		break;

	/* Transfers at an offset, in vectors, and flushes. */
	case KERN_SYS_pread:
		result = sys_positional_call(args, 0);
		break;
	case KERN_SYS_pwrite:
		result = sys_positional_call(args, 1);
		break;
	case KERN_SYS_readv:
		result = sys_vector_call(args, 0);
		break;
	case KERN_SYS_writev:
		result = sys_vector_call(args, 1);
		break;
	case KERN_SYS_fsync:
	case KERN_SYS_fdatasync:
		result = sys_fsync_call(args);
		break;

	/* Reports file attributes and changes file length. */
	case KERN_SYS_stat:
		result = sys_stat_path_call(args, 0, 0);
		break;
	case KERN_SYS_lstat:
		result = sys_stat_path_call(args, 0, 1);
		break;
	case KERN_SYS_fstatat:
		result = sys_stat_path_call(args, 1, 0);
		break;
	case KERN_SYS_truncate:
		result = sys_truncate_call(args, 0);
		break;
	case KERN_SYS_ftruncate:
		result = sys_truncate_call(args, 1);
		break;

	/* Changes the shape of the directory tree. */
	case KERN_SYS_mkdir:
	case KERN_SYS_unlink:
	case KERN_SYS_rmdir:
	case KERN_SYS_rename:
		result = sys_mutation_call(number, args);
		break;
	case KERN_SYS_mkdirat:
	case KERN_SYS_unlinkat:
	case KERN_SYS_renameat:
	case KERN_SYS_renameat2:
		result = sys_mutation_at_call(number, args);
		break;

	/* Sets the creation mask. */
	case KERN_SYS_umask:
		result = sys_umask_call(args);
		break;

	/* Reads the credentials of the caller. */
	case KERN_SYS_getuid:
	case KERN_SYS_geteuid:
	case KERN_SYS_getgid:
	case KERN_SYS_getegid:
	case KERN_SYS_getgroups:
		result = sys_cred_get_call(number, args);
		break;
	case KERN_SYS_getresuid:
	case KERN_SYS_getresgid:
		result = sys_cred_getres_call(number, args);
		break;

	/* Draws random bytes. */
	case KERN_SYS_getentropy:
		result = sys_getentropy_call(args);
		break;

	/* Runs one atomic operation on user memory. */
	case KERN_SYS_atomic:
		result = sys_atomic_call(args);
		break;

	/* Sets the credentials of the caller. */
	case KERN_SYS_setuid:
	case KERN_SYS_seteuid:
	case KERN_SYS_setgid:
	case KERN_SYS_setegid:
	case KERN_SYS_setgroups:
	case KERN_SYS_setreuid:
	case KERN_SYS_setregid:
	case KERN_SYS_setresuid:
	case KERN_SYS_setresgid:
		result = sys_cred_set_call(number, args);
		break;

	/* Tests access against the caller's credentials. */
	case KERN_SYS_access:
		result = sys_access_call(args);
		break;

	/* Installs handlers, masks signals, and sends them. */
	case KERN_SYS_sigaction:
		result = sys_sigaction_call(args);
		break;
	case KERN_SYS_sigprocmask:
		result = sys_sigprocmask_call(args);
		break;
	case KERN_SYS_sigpending:
		result = sys_sigpending_call(args);
		break;
	case KERN_SYS_kill:
		error = signal_kill(current_process(), (pid_t)args[0],
		    (int)args[1]);
		if (error != 0)
			result = -error;
		else
			result = 0;
		break;

	/* Returns from a handler. */
	case KERN_SYS_sigreturn:
		result = sys_sigreturn_call(args);
		break;

	/* Writes a mapping back. */
	case KERN_SYS_msync:
		result = sys_msync_call(args);
		break;
	case KERN_SYS_mlock:
		result = sys_mlock_call(args, 1);
		break;
	case KERN_SYS_munlock:
		result = sys_mlock_call(args, 0);
		break;
	case KERN_SYS_mincore:
		result = sys_mincore_call(args);
		break;
#if defined(__riscv)
	case KERN_SYS_riscv_flush_icache:
		result = sys_riscv_flush_icache_call(args);
		break;
#endif

	/* Runs a System V semaphore, message queue or shared memory operation. */
	case KERN_SYS_sysv_sem:
		result = sys_sysv_sem_call(args);
		break;
	case KERN_SYS_sysv_msg:
		result = sys_sysv_msg_call(args);
		break;
	case KERN_SYS_sysv_shm:
		result = sys_sysv_shm_call(args);
		break;

	/* Runs a POSIX message queue operation. */
	case KERN_SYS_posix_mq:
		result = sys_posix_mq_call(args);
		break;

	/* Changes the mode and the ownership of a file. */
	case KERN_SYS_chmod:
		result = sys_chmod_common(AT_FDCWD, args[0], -1,
			(mode_t)args[1], 0);
		break;
	case KERN_SYS_fchmod:
		/* A negative descriptor names no file; it must not fall back to a path lookup. */
		if ((int)args[0] < 0) {
			result = -EBADF;
			break;
		}
		result = sys_chmod_common(AT_FDCWD, 0, (int)args[0],
			(mode_t)args[1], 0);
		break;
	case KERN_SYS_fchmodat:
		result = sys_chmod_common((int)args[0], args[1], -1,
			(mode_t)args[2], (int)args[3]);
		break;
	case KERN_SYS_chown:
		result = sys_chown_common(AT_FDCWD, args[0], -1,
			(uid_t)args[1], (gid_t)args[2], 0);
		break;
	case KERN_SYS_lchown:
		result = sys_chown_common(AT_FDCWD, args[0], -1,
			(uid_t)args[1], (gid_t)args[2], AT_SYMLINK_NOFOLLOW);
		break;
	case KERN_SYS_fchown:
		/* A negative descriptor names no file; it must not fall back to a path lookup. */
		if ((int)args[0] < 0) {
			result = -EBADF;
			break;
		}
		result = sys_chown_common(AT_FDCWD, 0, (int)args[0],
			(uid_t)args[1], (gid_t)args[2], 0);
		break;
	case KERN_SYS_fchownat:
		result = sys_chown_common((int)args[0], args[1], -1,
			(uid_t)args[2], (gid_t)args[3], (int)args[4]);
		break;

	/* Sets timestamps and tests access by descriptor. */
	case KERN_SYS_utimensat:
		result = sys_utimens_common((int)args[0], args[1], -1,
			args[2], (int)args[3]);
		break;
	case KERN_SYS_futimens:
		/* A negative descriptor names no file; it must not fall back to a path lookup. */
		if ((int)args[0] < 0) {
			result = -EBADF;
			break;
		}
		result = sys_utimens_common(AT_FDCWD, 0, (int)args[0], args[1], 0);
		break;
	case KERN_SYS_faccessat:
		result = sys_faccessat_call(args);
		break;

	/* Creates and reads links. */
	case KERN_SYS_linkat:
		result = sys_linkat_call(args);
		break;
	case KERN_SYS_symlinkat:
		result = sys_symlinkat_call(args);
		break;
	case KERN_SYS_readlinkat:
		result = sys_readlinkat_call(args);
		break;

	/* Waits with a substituted signal mask. */
	case KERN_SYS_sigsuspend:
		result = sys_sigsuspend_call(args);
		break;
	default:
		result = -ENOSYS;
		break;
	}

	return result;
}

/* Tests whether a system call is restarted after a handler with SA_RESTART. */
static int
syscall_restartable(
	uint32_t number)
{
	switch (number) {
	case KERN_SYS_read:
	case KERN_SYS_write:
	case KERN_SYS_pread:
	case KERN_SYS_pwrite:
	case KERN_SYS_readv:
	case KERN_SYS_writev:
	case KERN_SYS_open:
	case KERN_SYS_openat:
	case KERN_SYS_fcntl: /* F_SETLKW is an interruptible slow operation. */
	case KERN_SYS_ioctl:
	case KERN_SYS_fsync:
	case KERN_SYS_fdatasync:
	case KERN_SYS_waitpid:
	case KERN_SYS_wait4:
	case KERN_SYS_waitid:
	case KERN_SYS_accept:
	case KERN_SYS_sendto:
	case KERN_SYS_recvfrom:
	case KERN_SYS_sendmsg:
	case KERN_SYS_recvmsg:
	case KERN_SYS_thread_join:
	case KERN_SYS_socketpair:

	/*
	 * The System V calls restart after a handler installed with
	 * SA_RESTART.  Get and control calls never sleep, so restarting them
	 * does no harm; a pthread cancellation ends a wait with EINTR without
	 * running a handler, so it is not restarted.
	 */
	case KERN_SYS_sysv_sem:
	case KERN_SYS_sysv_msg:
	case KERN_SYS_sysv_shm:

	/*
	 * A message queue send or receive restarts after a handler installed
	 * with SA_RESTART.  A timed wait carries an absolute time, so starting
	 * it again does not lengthen it; a pthread cancellation ends the wait
	 * with EINTR and is not restarted.
	 */
	case KERN_SYS_posix_mq:
		return 1;
	default:
		return 0;
	}
}

/*
 * Tests whether a system call must never be run a second time, whatever
 * ended it.
 *
 * A sigreturn has already given up the frame it restores, and the number a
 * close has freed may name another file by the time it would run again.
 */
static int
syscall_runs_once(
	uint32_t number)
{
	/* A sigreturn gave up the frame it would restore. */
	if (number == KERN_SYS_sigreturn)
		return 1;

	/* A close gave up a number another thread may open again. */
	if (number == KERN_SYS_close)
		return 1;

	/* Every other call may run again. */
	return 0;
}

/* Runs one system call with accounting, redispatch, and restart policy. */
intptr_t
kernel_syscall_handler(
	uint32_t number,
	const uintptr_t args[6])
{
	struct thread *thread;
	uintptr_t dispatch_args[HAL_SYSCALL_ARGS];
	uint32_t dispatch_number;
	intptr_t result;
	enum signal_stop_return_result stop_result;

	/* Resolves the caller. */
	thread = curthread;
	dispatch_number = number;

	/*
	 * HAL calls the registered dispatcher with the active user frame
	 * installed and local IRQs masked.  Accounting and interruptibility
	 * are generic syscall policy; HAL only owns the masked frame-commit
	 * boundaries.
	 */
	if (hal_irq_disable())
		HAL_FATAL("syscall callback entered with IRQs enabled");
	sched_accounting_kernel_enter();
	sched_note_syscall();
	hal_irq_enable();

	/* Takes a private copy of the arguments a restart may reuse. */
	kern_memcpy(dispatch_args, args, sizeof(dispatch_args));

	/* Arms the restart state and takes the process's current credential. */
	syscall_restart_state_begin(thread);
	process_cred_sync(thread);

	/* The call's waits for memory are counted from here. */
	if (thread != NULL)
		thread->vm_shortage_slept = 0;

	/*
	 * Runs the handler, redispatching after a sigreturn, a transparent stop,
	 * or a signal that another thread took.
	 */
	for (;;) {
		if (thread != NULL && dispatch_number != KERN_SYS_sigreturn) {
			thread->syscall_restart_number = dispatch_number;
			kern_memcpy(thread->syscall_restart_args, dispatch_args,
			    sizeof(thread->syscall_restart_args));
			thread->syscall_restart_valid = 0;
			thread->syscall_redispatch_valid = 0;
			thread->stop_interrupted = 0;
			thread->signal_interrupted = 0;
		}

		/* Runs the handler, and leaves for good if the thread was told to end. */
		result = syscall_dispatch_body(dispatch_number, dispatch_args);
		if (thread != NULL)
			thread->syscall_stop_redispatch = 0;
		if (thread != NULL && dispatch_number != KERN_SYS_sigreturn)
			thread->syscall_restart_valid = result == -EINTR &&
			    syscall_restartable(dispatch_number);
		if (thread != NULL && thread->terminate_requested)
			thread_exit(0);

		/* Redispatches the call a signal handler returned into. */
		if (thread != NULL && dispatch_number == KERN_SYS_sigreturn &&
		    thread->syscall_redispatch_valid) {
			dispatch_number = thread->syscall_restart_number;
			kern_memcpy(dispatch_args, thread->syscall_restart_args,
			    sizeof(dispatch_args));
			thread->syscall_redispatch_valid = 0;
			syscall_restart_state_begin(thread);

			/* The handler ran in user mode: the call made again counts its waits anew. */
			thread->vm_shortage_slept = 0;
			continue;
		}

		/*
		 * A call that must not run again ends here; the return to
		 * user mode takes any stop and signal still waiting.
		 */
		if (syscall_runs_once(dispatch_number))
			break;

		/* Runs a pending stop, and restarts the call the stop interrupted. */
		if (thread != NULL && thread->stop_interrupted) {
			thread->stop_interrupted = 0;
			if (process_stop_requested(thread))
				process_stop_current(0);

			/* A kill or a retirement during the stop ends the call, not a redo. */
			if (result == -EINTR &&
			    signal_fatal_pending(thread) != SIGNAL_FATAL_NONE)
				break;

			if (result == -EINTR) {
				syscall_restart_prepare_stop(thread);
				process_cred_sync(thread);
				continue;
			}
		} else if (thread != NULL && result == -EINTR) {
			stop_result =
			    signal_stop_before_return(thread);
			if (stop_result == SIGNAL_STOP_RETURN_INTERRUPT)
				break;

			/*
			 * Runs the call again when a stop was all that ended it,
			 * or the signal it was told of went to another thread.
			 */
			if (stop_result == SIGNAL_STOP_RETURN_REDISPATCH ||
			    thread->signal_interrupted) {
				syscall_restart_prepare_stop(thread);
				process_cred_sync(thread);
				continue;
			}
		}

		break;
	}

	/* Retires the restart state and the accounting this call opened. */
	syscall_restart_state_finish(thread);
	if (!hal_irq_disable())
		HAL_FATAL("syscall callback returned with IRQs disabled");
	sched_accounting_kernel_leave();
	return result;
}

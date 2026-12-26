/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs large pread, pwrite, write, readv, and writev calls on the host
 * through kernel_syscall_handler() and the real signal.c, checking that an
 * unblocked terminating signal (SIGINT, SIGTERM, SIGKILL, or SIGPIPE with
 * SIG_DFL) raised during the second chunk stops the loop after that chunk
 * and returns the bytes transferred so far, while handled, ignored, blocked,
 * stop, ignored-by-default, and sigtimedwait-claimed signals let the full
 * transfer complete.
 *
 * Build and run from the top of the tree:
 *   sh tests/large-io-signal-host-test.sh
 *
 * The last line is "large-io-signal-host-test: PASS".
 */

#ifdef LARGE_IO_SIGNAL_TEST_SYSCALL_SOURCE
#include LARGE_IO_SIGNAL_TEST_SYSCALL_SOURCE
#else
#include "../src/kern/syscall.c"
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

#define TEST_CHUNKS		4U
#define TEST_TOTAL_BYTES	(TEST_CHUNKS * SYSCALL_LARGE_CHUNK)
#define TEST_SIGNAL_BIT(n)	((sigset_t)1ULL << ((unsigned)(n) - 1U))

/* The calling process, its main thread, and a sibling thread for sigwait cases. */
static struct process caller_process;
static struct thread caller_thread;
static struct thread sibling_thread;

/* The fake regular file, its inode, and a dummy descriptor table address. */
static struct file test_file;
static struct inode test_inode;
static char test_fd_table;

/* Single bounce buffer returned by kern_malloc() for SYSCALL_LARGE_CHUNK. */
static uint8_t test_heap_buffer[SYSCALL_LARGE_CHUNK];
static int test_heap_in_use;

/* Whether the one CPU has interrupts enabled. */
static int irq_enabled;

/* Spinlock tracking for process->lock. */
static struct spinlock *held_lock;

/* Per-case transfer scripting and observation. */
static unsigned transfer_calls;
static unsigned trigger_on_chunk;
static int trigger_signo;
static int trigger_thread_directed;
static int test_direct_mode;
static int test_pipe_mode;
static int test_fail_first_error;

static void world_init(void);
static intptr_t call_large_op(uint32_t sysno);
static void run_terminating_case(uint32_t sysno, int signo, int thread_directed);
static void run_complete_case(uint32_t sysno, int signo, uintptr_t handler, sigset_t mask, int wait_claimed);
static void test_terminating_signals(void);
static void test_non_terminating_signals(void);
static void test_special_cases(void);

/*
 * Runs all large I/O signal responsiveness test cases.
 */
int
main(void)
{
	test_terminating_signals();
	test_non_terminating_signals();
	test_special_cases();

	/* Succeeded: every check held. */
	printf("large-io-signal-host-test: PASS\n");
	return 0;
}

/* Reports the calling thread. */
struct thread *
thread_current(
	void)
{
	return &caller_thread;
}

/* Disables the interrupts and reports whether they were enabled. */
bool
hal_irq_disable(
	void)
{
	int enabled;

	enabled = irq_enabled;
	irq_enabled = 0;
	if (enabled != 0)
		return true;

	/* Interrupts were already disabled. */
	return false;
}

/* Enables the interrupts. */
void
hal_irq_enable(
	void)
{
	irq_enabled = 1;
}

/* Accounts nothing on the host. */
void
sched_accounting_kernel_enter(
	void)
{
}

/* Accounts nothing on the host. */
void
sched_accounting_kernel_leave(
	void)
{
}

/* Keeps the caller's credentials unchanged. */
void
process_cred_sync(
	struct thread *thread)
{
	(void)thread;
}

/* Returns no credential; file_io_begin_cred() ignores it on the host. */
const struct ucred *
cred_current(
	void)
{
	return NULL;
}

/* Takes a spinlock and verifies no nested acquisition occurs. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	CHECK(held_lock == NULL);
	held_lock = lock;
	return 0x5aUL;
}

/* Releases the held spinlock. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	CHECK(held_lock == lock);
	CHECK(irq == 0x5aUL);
	held_lock = NULL;
}

/* Aborts the test on an unexpected kernel fatal error. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	exit(1);
}

/* Reports no pending process stop. */
int
process_stop_requested(
	const struct thread *thread)
{
	(void)thread;
	return 0;
}

/* Returns the single test file for descriptor 3. */
struct file *
filedesc_get_ref(
	struct filedesc *fd,
	int descriptor)
{
	CHECK(fd == (struct filedesc *)&test_fd_table);
	CHECK(descriptor == 3);
	return &test_file;
}

/* Releases the test file reference. */
int
file_close(
	struct file *file)
{
	CHECK(file == &test_file);
	return 0;
}

/* Reports whether the test file is a pipe. */
int
pipe_file_is_pipe(
	const struct file *file)
{
	CHECK(file == &test_file);
	return test_pipe_mode;
}

/* Reports whether the test file uses direct I/O. */
int
file_io_direct(
	struct file *file)
{
	CHECK(file == &test_file);
	return test_direct_mode;
}

/* Reports that the test file is not a pinned stream socket. */
int
socket_file_takes_pinned(
	struct file *file)
{
	(void)file;
	return 0;
}

/* Pins a user buffer without touching real page tables. */
int
uaccess_pin(
	uintptr_t address,
	size_t length,
	uint32_t access,
	struct uaccess_pin *pin)
{
	(void)address;
	(void)length;
	(void)access;
	kern_memset(pin, 0, sizeof(*pin));
	return 0;
}

/* Releases a fake pin. */
void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	(void)pin;
}

/* Copies the iovec array from the test's own address space. */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	kern_memcpy(destination, (const void *)source, size);
	return 0;
}

/* Pretends to copy write data from pinned user pages. */
int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	(void)pin;
	(void)offset;
	(void)destination;
	(void)size;
	return 0;
}

/* Pretends to copy read data to pinned user pages. */
int
copyout_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	const void *source,
	size_t size)
{
	(void)pin;
	(void)offset;
	(void)source;
	(void)size;
	return 0;
}

/* Hands out the single static 1 MiB staging buffer. */
void *
kern_malloc(
	size_t size)
{
	CHECK(!test_heap_in_use);
	CHECK(size <= sizeof(test_heap_buffer));
	test_heap_in_use = 1;
	return test_heap_buffer;
}

/* Releases the single static staging buffer. */
void
kern_free(
	void *pointer)
{
	CHECK(pointer == test_heap_buffer);
	CHECK(test_heap_in_use == 1);
	test_heap_in_use = 0;
}

/* Records no I/O statistics on the host. */
void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

/* Returns an unlimited file size resource limit. */
uint64_t
resource_limit_current(
	struct process *process,
	int resource)
{
	(void)process;
	(void)resource;
	return UINT64_MAX;
}

/* Starts a fake file_io transaction. */
int
file_io_begin_cred(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io)
{
	(void)internal_flags;
	(void)credential;
	kern_memset(io, 0, sizeof(*io));
	io->file = file;
	io->kind = kind;
	io->offset = offset;
	return 0;
}

/* Ignores the growth limit on the host. */
void
file_io_set_growth_limit(
	struct file_io *io,
	uint64_t limit)
{
	(void)io;
	(void)limit;
}

/* Reports that no file size limit was hit. */
int
file_io_take_growth_limit_hit(
	struct file_io *io)
{
	(void)io;
	return 0;
}

/*
 * Simulates one chunk transfer and raises the scripted signal on the target
 * chunk.
 */
ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	(void)io;
	(void)buffer;
	transfer_calls++;
	if (test_fail_first_error != 0 && transfer_calls == 1U)
		return -test_fail_first_error;
	if (trigger_signo != 0 && transfer_calls == trigger_on_chunk) {
		if (trigger_thread_directed != 0)
			caller_thread.signal_pending |= TEST_SIGNAL_BIT(trigger_signo);
		else
			caller_process.signal_pending |= TEST_SIGNAL_BIT(trigger_signo);
	}

	/* Reports the full chunk transferred. */
	return (ssize_t)length;
}

/* Simulates one direct pinned transfer for readv/writev direct mode. */
ssize_t
file_io_transfer_pinned(
	struct file_io *io,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length)
{
	(void)pin;
	(void)pin_offset;
	return file_io_transfer(io, NULL, length);
}

/* Completes the fake file_io transaction, returning its result unchanged. */
ssize_t
file_io_complete(
	struct file_io *io,
	ssize_t result)
{
	(void)io;
	return result;
}

/* Resets process, thread, file, and test harness state between cases. */
static void
world_init(
	void)
{
	kern_memset(&caller_process, 0, sizeof(caller_process));
	kern_memset(&caller_thread, 0, sizeof(caller_thread));
	kern_memset(&sibling_thread, 0, sizeof(sibling_thread));
	kern_memset(&test_file, 0, sizeof(test_file));
	kern_memset(&test_inode, 0, sizeof(test_inode));

	caller_process.state = PROCESS_RUNNING;
	caller_process.pid = 42;
	caller_process.fd = (struct filedesc *)&test_fd_table;
	caller_process.threads = &caller_thread;

	caller_thread.proc = &caller_process;
	caller_thread.state = THREAD_RUNNING;
	caller_thread.proc_next = NULL;

	sibling_thread.proc = &caller_process;
	sibling_thread.state = THREAD_RUNNING;

	test_inode.i_type = INODE_REG;
	test_file.f_inode = &test_inode;

	irq_enabled = 0;
	held_lock = NULL;
	test_heap_in_use = 0;
	transfer_calls = 0;
	trigger_on_chunk = 2U;
	trigger_signo = 0;
	trigger_thread_directed = 0;
	test_direct_mode = 0;
	test_pipe_mode = 0;
	test_fail_first_error = 0;
}

/* Dispatches a 4 MiB transfer through kernel_syscall_handler(). */
static intptr_t
call_large_op(
	uint32_t sysno)
{
	struct syscall_iovec iov[2];
	uintptr_t args[6];
	intptr_t result;

	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;

	if (sysno == KERN_SYS_readv || sysno == KERN_SYS_writev) {
		iov[0].base = 0x10000U;
		iov[0].length = 2U * SYSCALL_LARGE_CHUNK;
		iov[1].base = 0x300000U;
		iov[1].length = 2U * SYSCALL_LARGE_CHUNK;
		args[1] = (uintptr_t)iov;
		args[2] = 2U;
	} else {
		args[1] = 0x10000U;
		args[2] = TEST_TOTAL_BYTES;
		args[3] = 0U;
	}

	result = kernel_syscall_handler(sysno, args);

	/* Reports the syscall return value. */
	return result;
}

/*
 * Verifies that a terminating signal raised during chunk 2 stops the transfer
 * after chunk 2 and returns exactly 2 MiB.
 */
static void
run_terminating_case(
	uint32_t sysno,
	int signo,
	int thread_directed)
{
	intptr_t result;

	world_init();
	trigger_signo = signo;
	trigger_thread_directed = thread_directed;

	result = call_large_op(sysno);
	CHECK(result == (intptr_t)(2U * SYSCALL_LARGE_CHUNK));
	CHECK(transfer_calls == 2U);
	CHECK(held_lock == NULL);
	CHECK(test_heap_in_use == 0);
}

/*
 * Verifies that a non-terminating, ignored, blocked, or sigwait-claimed
 * signal does not cut the transfer short.
 */
static void
run_complete_case(
	uint32_t sysno,
	int signo,
	uintptr_t handler,
	sigset_t mask,
	int wait_claimed)
{
	intptr_t result;

	world_init();
	trigger_signo = signo;
	caller_process.signal_actions[signo].handler = handler;
	caller_thread.signal_mask = mask;
	if (wait_claimed != 0) {
		caller_thread.proc_next = &sibling_thread;
		sibling_thread.signal_waiting = 1;
		sibling_thread.signal_wait_set = TEST_SIGNAL_BIT(signo);
	}

	result = call_large_op(sysno);
	CHECK(result == (intptr_t)TEST_TOTAL_BYTES);
	CHECK(transfer_calls == TEST_CHUNKS);
	CHECK(held_lock == NULL);
	CHECK(test_heap_in_use == 0);
}

/* Tests SIGINT, SIGTERM, SIGKILL, and default SIGPIPE across all five syscalls. */
static void
test_terminating_signals(
	void)
{
	static const uint32_t syscalls[] = {
		KERN_SYS_pread,
		KERN_SYS_pwrite,
		KERN_SYS_write,
		KERN_SYS_readv,
		KERN_SYS_writev,
	};
	static const int signals[] = {
		SIGINT,
		SIGTERM,
		SIGKILL,
		SIGPIPE,
	};
	unsigned s_index;
	unsigned sig_index;

	/* Checks both process-directed and thread-directed terminating signals. */
	for (s_index = 0U; s_index < 5U; s_index++) {
		for (sig_index = 0U; sig_index < 4U; sig_index++) {
			run_terminating_case(syscalls[s_index],
					     signals[sig_index], 0);
			run_terminating_case(syscalls[s_index],
					     signals[sig_index], 1);
		}
	}

	/* SIGKILL cannot be blocked even when its bit is set in signal_mask. */
	for (s_index = 0U; s_index < 5U; s_index++) {
		intptr_t result;

		world_init();
		trigger_signo = SIGKILL;
		caller_thread.signal_mask = TEST_SIGNAL_BIT(SIGKILL);
		result = call_large_op(syscalls[s_index]);
		CHECK(result == (intptr_t)(2U * SYSCALL_LARGE_CHUNK));
		CHECK(transfer_calls == 2U);
	}
}

/* Tests handled, ignored, blocked, stop, ignored-default, and sigwait signals. */
static void
test_non_terminating_signals(
	void)
{
	static const uint32_t syscalls[] = {
		KERN_SYS_pread,
		KERN_SYS_pwrite,
		KERN_SYS_write,
		KERN_SYS_readv,
		KERN_SYS_writev,
	};
	unsigned s_index;

	/* Each syscall must complete all 4 chunks when the signal is not fatal. */
	for (s_index = 0U; s_index < 5U; s_index++) {
		/* Handled SIGINT and SIGTERM. */
		run_complete_case(syscalls[s_index], SIGINT, 0x1000U, 0, 0);
		run_complete_case(syscalls[s_index], SIGTERM, 0x1000U, 0, 0);

		/* Ignored SIGINT, SIGTERM, and SIGPIPE. */
		run_complete_case(syscalls[s_index], SIGINT, (uintptr_t)SIG_IGN, 0, 0);
		run_complete_case(syscalls[s_index], SIGTERM, (uintptr_t)SIG_IGN, 0, 0);
		run_complete_case(syscalls[s_index], SIGPIPE, (uintptr_t)SIG_IGN, 0, 0);

		/* Blocked SIGINT and SIGTERM. */
		run_complete_case(syscalls[s_index], SIGINT, (uintptr_t)SIG_DFL,
				  TEST_SIGNAL_BIT(SIGINT), 0);
		run_complete_case(syscalls[s_index], SIGTERM, (uintptr_t)SIG_DFL,
				  TEST_SIGNAL_BIT(SIGTERM), 0);

		/* Default-ignored signals (SIGCHLD, SIGCONT, SIGURG, SIGWINCH). */
		run_complete_case(syscalls[s_index], SIGCHLD, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGCONT, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGURG, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGWINCH, (uintptr_t)SIG_DFL, 0, 0);

		/* Stop signals (SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU). */
		run_complete_case(syscalls[s_index], SIGSTOP, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGTSTP, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGTTIN, (uintptr_t)SIG_DFL, 0, 0);
		run_complete_case(syscalls[s_index], SIGTTOU, (uintptr_t)SIG_DFL, 0, 0);

		/* Process-directed SIGTERM claimed by a sibling's sigtimedwait(). */
		run_complete_case(syscalls[s_index], SIGTERM, (uintptr_t)SIG_DFL, 0, 1);
	}
}

/* Tests 0-byte transfers, first-chunk errors, PIPE_BUF writev, and direct readv/writev. */
static void
test_special_cases(
	void)
{
	struct syscall_iovec iov[4];
	uintptr_t args[6];
	intptr_t result;

	/* Zero-length write with SIGTERM already pending still returns 0. */
	world_init();
	caller_process.signal_pending = TEST_SIGNAL_BIT(SIGTERM);
	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;
	args[1] = 0x10000U;
	args[2] = 0U;
	result = kernel_syscall_handler(KERN_SYS_write, args);
	CHECK(result == 0);
	CHECK(transfer_calls == 0U);

	/* Error on first chunk before any byte moves returns the error as before. */
	world_init();
	test_fail_first_error = EIO;
	caller_process.signal_pending = TEST_SIGNAL_BIT(SIGTERM);
	result = call_large_op(KERN_SYS_pwrite);
	CHECK(result == -EIO);
	CHECK(transfer_calls == 1U);

	/* Pipe writev <= PIPE_BUF coalesces into one transfer even with SIGTERM pending. */
	world_init();
	test_pipe_mode = 1;
	caller_process.signal_pending = TEST_SIGNAL_BIT(SIGTERM);
	iov[0].base = 0x10000U;
	iov[0].length = 128U;
	iov[1].base = 0x10080U;
	iov[1].length = 128U;
	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;
	args[1] = (uintptr_t)iov;
	args[2] = 2U;
	result = kernel_syscall_handler(KERN_SYS_writev, args);
	CHECK(result == 256);
	CHECK(transfer_calls == 1U);

	/* Direct writev stops between iovecs when SIGTERM is raised on iovec 2. */
	world_init();
	test_direct_mode = 1;
	trigger_on_chunk = 2U;
	trigger_signo = SIGTERM;
	iov[0].base = 0x10000U;
	iov[0].length = SYSCALL_LARGE_CHUNK;
	iov[1].base = 0x200000U;
	iov[1].length = SYSCALL_LARGE_CHUNK;
	iov[2].base = 0x400000U;
	iov[2].length = SYSCALL_LARGE_CHUNK;
	iov[3].base = 0x600000U;
	iov[3].length = SYSCALL_LARGE_CHUNK;
	kern_memset(args, 0, sizeof(args));
	args[0] = 3U;
	args[1] = (uintptr_t)iov;
	args[2] = 4U;
	result = kernel_syscall_handler(KERN_SYS_writev, args);
	CHECK(result == (intptr_t)(2U * SYSCALL_LARGE_CHUNK));
	CHECK(transfer_calls == 2U);
}

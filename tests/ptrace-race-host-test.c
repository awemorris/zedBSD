/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs ptrace requests on the host against what can happen beside them, in a
 * fixed order: an attach at each stage of an exec that takes set-id bits, and
 * a request during which the traced process is let go, attached again or
 * killed.
 *
 * ptrace.c, process.c, exec.c and cred.c of the kernel are linked in as they
 * are built.  What they call outside is a stub here, or is left unresolved
 * when no path run here calls it.  The debugger and the two stopped threads
 * are host threads that hand one turn to each other, so nothing runs at the
 * same time and every order is the one the case asks for.
 *
 * A detach only marks the threads: each takes back its stepping and debug
 * points itself, so the stubs of the two settings let a thread set its own
 * after others left the stop, and fail when another thread takes them back.
 *
 * The lock stubs keep who holds what: a lock is taken once and released by its
 * holder, nobody sleeps or gives the turn away with one held, and the fields
 * that an exec, an attach and a request decide on change only while the traced
 * process's lock is held.  The traced process's list of threads is there only
 * for the holder of its lock: anyone else finds it empty.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude \
 *      -Iinclude/libc -Isrc -no-pie -Wl,--unresolved-symbols=ignore-all \
 *      tests/ptrace-race-host-test.c src/kern/proc/ptrace.c \
 *      src/kern/proc/process.c src/kern/proc/cred.c src/kern/exec/exec.c \
 *      -lpthread -o build/tmp/ptrace-race-host-test
 *   build/tmp/ptrace-race-host-test
 *
 * The last line is "ptrace-race-host-test: PASS".
 */

#include "kern/cred.h"
#include "kern/exec.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/process.h"
#include "kern/signal.h"
#include "kern/thread.h"
#include "kern/vmspace.h"
#include <hal/hal.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <uapi/ptrace.h>
#include <uapi/reg.h>

int printf(const char *, ...);
void abort(void);
void *calloc(size_t, size_t);
void free(void *);
int usleep(unsigned);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);
void process_test_set_registry(struct process *head);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s (case %s)\n", __FILE__,	\
			    __LINE__, #condition, case_name);		\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

static const char *case_name = "";
static struct process shell, debugger, second, target;
static struct thread debugger_thread, second_thread, target_threads[2];
static struct thread exiting_thread;
static struct vmspace debugger_vm, old_vm, new_vm;
static struct ucred user_cred, root_cred;
static __thread struct thread *self;

#define STOP_BIT ((sigset_t)1 << ((unsigned)SIGSTOP - 1U))

/* The turn: 0 is the debugger's side, 1 and 2 are the stopped threads'. */
static int turn;
static __thread int side;
static int target_done[2];

/* The locks held now.  One host thread runs at a time, so one list serves. */
static const struct spinlock *held_locks[8];
static unsigned held_count;

/* The guarded fields as the last holder of the traced process's lock left them. */
static unsigned guarded[4];
static void (*lock_hook)(void);

/* The traced process's threads, put on the process for its lock's holder. */
static struct thread *target_list;

static void
guarded_read(unsigned *fields)
{
	fields[0] = target.traced;
	fields[1] = target.exec_set_id;
	fields[2] = target.trace_requests;
	fields[3] = target.trace_detached;
}

/* A guarded field that differs from the last release was written unlocked. */
static void
guarded_check(void)
{
	unsigned now[4];

	guarded_read(now);
	CHECK(kern_memcmp(now, guarded, sizeof(now)) == 0);
}

static void
lock_take(const struct spinlock *lock)
{
	unsigned index;

	/* What another CPU does just before this lock is taken. */
	if (held_count == 0 && lock_hook != NULL)
		lock_hook();
	for (index = 0; index < held_count; index++)
		CHECK(held_locks[index] != lock);
	CHECK(held_count < 8);
	held_locks[held_count++] = lock;
	if (lock == &target.lock) {
		guarded_check();
		target.threads = target_list;
	}
}

static void
lock_release(const struct spinlock *lock)
{
	CHECK(held_count != 0 && held_locks[held_count - 1] == lock);
	held_count--;
	if (lock == &target.lock) {
		guarded_read(guarded);
		target_list = target.threads;
		target.threads = NULL;
	}
}

static void
hand_over(int to)
{
	CHECK(held_count == 0);
	__atomic_store_n(&turn, to, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != side)
		usleep(20);
}

/* Lets each thread that is awake run until it sleeps again or is through. */
static void
run_target(void)
{
	int index;

	for (index = 0; index < 2; index++) {
		if (!target_done[index] &&
		    target_threads[index].state != THREAD_SLEEPING)
			hand_over(index + 1);
	}
}

/* Counts the threads that have left the stop, each to run a new image. */
static int target_left;
static int kill_pending;

/* What each thread's task was told: its stepping, and its debug points. */
static int task_step[2];
static unsigned task_points[2];

/* The request a debugger is in, and how the test woke a thread itself. */
static int requesting;
static int early_wake;

/* Set while a wake by the kernel must find the thread already marked. */
static int marks_before_wake;
static void (*step_hook)(void);
static void (*copy_hook)(void);
static void (*exec_hook)(int stage);
static int exec_no_memory;
static mode_t image_mode;
static uintptr_t image_secure;

/* A request may touch the traced process only while it is held stopped. */
static int
touch_target(void)
{
	CHECK(target_left == 0);
	return 0;
}

/*
 * Names the thread of a task, which must not be the exiting one's.  A thread
 * may set its own also after the others have left the stop.
 */
static unsigned
touch_task(hal_task_t task)
{
	if (self == NULL || task != (hal_task_t)self->task)
		(void)touch_target();
	CHECK(task == (hal_task_t)&target_threads[0] ||
	    task == (hal_task_t)&target_threads[1]);
	return task == (hal_task_t)&target_threads[1];
}

struct thread *thread_current(void) { return self; }
unsigned long spin_lock_irqsave(struct spinlock *l) { lock_take(l); return 0; }
void spin_unlock_irqrestore(struct spinlock *l, unsigned long f)
{ (void)f; lock_release(l); }
void sched_interrupt(struct thread *thread) { sched_wakeup(thread); }
void *kern_malloc(size_t size) { return calloc(1, size); }
void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *pointer) { free(pointer); }
int signal_kill_pending_locked(const struct thread *t) { (void)t; return kill_pending; }

void
sched_wakeup(struct thread *thread)
{
	/* A thread the kernel wakes after a detach finds its mark set. */
	if (marks_before_wake != 0 && early_wake == 0)
		CHECK(thread->trace_withdraw == 1U);
	if (thread->state == THREAD_SLEEPING)
		thread->state = THREAD_RUNNABLE;
}

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* The stopped thread gives its turn away; an exec's own stop is let go at once. */
void
sched_sleep_locked(uint64_t deadline, struct spinlock *lock)
{
	(void)deadline;
	lock_release(lock);
	if (side == 0) {
		(void)process_continue(&target, 0);
	} else {
		self->state = THREAD_SLEEPING;
		while (self->state == THREAD_SLEEPING)
			hand_over(0);
	}
	lock_take(lock);
}

void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	lock_release(lock);
	notify(argument);
	lock_take(lock);
	sched_sleep_locked(deadline, lock);
}

int
signal_send_process(struct process *process, int signo)
{
	CHECK(process == &target);
	if (signo == SIGKILL)
		kill_pending = 1;

	/* An attach's SIGSTOP waits to be taken, as signal.c would leave it. */
	if (signo == SIGSTOP) {
		lock_take(&target.lock);
		target.signal_pending |= STOP_BIT;
		target.signal_unqueued_pending |= STOP_BIT;
		target.signal_info[SIGSTOP].code = SI_KERNEL;
		lock_release(&target.lock);
	}
	return 0;
}

int
vmspace_copy_from(struct vmspace *vm, void *to, uintptr_t from, size_t size)
{
	if (vm != &debugger_vm)
		return touch_target();
	kern_memcpy(to, (const void *)from, size);
	if (copy_hook != NULL)
		copy_hook();
	return 0;
}

int
vmspace_copy_to(struct vmspace *vm, uintptr_t to, const void *from, size_t size)
{
	size_t index;

	if (vm == &old_vm)
		return touch_target();
	if (vm == &debugger_vm)
		kern_memcpy((void *)to, from, size);

	/* Finds AT_SECURE in the tables of a new image's stack. */
	for (index = 0; vm == &new_vm && index + 1 < size / 8; index++) {
		if (((const uintptr_t *)from)[index] == 23U)
			image_secure = ((const uintptr_t *)from)[index + 1];
	}
	return 0;
}

int
vmspace_region_protection(struct vmspace *vm, uintptr_t address, size_t size,
    uint32_t *prot, uint32_t *max_prot)
{
	(void)address;
	(void)size;
	CHECK(vm == &old_vm);
	*prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
	*max_prot = *prot;
	return 0;
}

int vmspace_user_range_valid(uintptr_t address, size_t size)
{ (void)address; (void)size; return 1; }
int hal_task_set_user_gpregs(hal_task_t task, const struct hal_gpregs *regs)
{ (void)regs; (void)touch_task(task); return 0; }
int
hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{
	/* Only a thread takes its own points back. */
	if (points == NULL)
		CHECK(task == (hal_task_t)self->task);
	task_points[touch_task(task)] = count;
	return 0;
}

int
hal_task_set_single_step(hal_task_t task, int enable)
{
	if (step_hook != NULL)
		step_hook();

	/* Only a continue may take another thread's step back. */
	if (!enable && task != (hal_task_t)self->task)
		CHECK(requesting == PT_CONTINUE);
	task_step[touch_task(task)] = enable;
	return 0;
}

/* The image an exec opens, and the stages at which something else happens. */
struct vmspace *
vmspace_create(void)
{
	exec_hook(1);
	return exec_no_memory ? NULL : &new_vm;
}

void robust_release_current(void) { if (exec_hook != NULL) exec_hook(2); }

int
file_open_exec_image(struct cwdinfo *cwd, const char *path, struct file **file)
{
	static struct inode inode;
	static struct file image;

	(void)cwd;
	(void)path;
	inode.i_type = INODE_REG;
	inode.i_mode = image_mode;
	image.f_inode = &inode;
	*file = &image;
	return 0;
}

/* The content of an ordinary file is the file itself; a case can refuse it. */
static int content_error;

int
file_content_get(struct file *file, unsigned how, off_t offset, size_t length,
    struct file **result)
{
	(void)how;
	(void)offset;
	(void)length;
	if (content_error != 0)
		return content_error;
	*result = file;
	return 0;
}

int
inode_getattr(struct inode *inode, struct stat *status)
{
	kern_memset(status, 0, sizeof(*status));
	status->st_mode = inode->i_mode;
	status->st_gid = 100;
	return 0;
}

int file_exec_snapshot_begin(struct file *f, struct file_content_lease *lease)
{ (void)f; lease->active = 1; return 0; }
int posix_acl_load() { return ENODATA; }
int exec_stack_reserve_size(uint64_t limit, uint64_t budget, size_t *size)
{ (void)limit; (void)budget; *size = 0x10000; return 0; }
uint64_t exec_stack_soft_size(uint64_t limit) { (void)limit; return 0x10000; }

/* The calls whose only answer is that they succeeded. */
#define OK(name) __asm__(".globl " #name "\n" #name ": xor %eax, %eax\n ret\n")
OK(cwdinfo_release); OK(elf64_load_content); OK(exec_stack_commit_size);
OK(file_close);
OK(file_content_lease_end); OK(file_content_lease_pread);
OK(filedesc_close_on_exec); OK(fs_getcwd); OK(hal_irq_disable);
OK(hal_irq_enable); OK(hal_task_exec_current); OK(hal_task_exec_validate);
OK(hal_task_set_tls); OK(kern_path_buffer_get);
OK(kern_path_buffer_put); OK(process_timer_cleanup);
OK(resource_limit_apply_vm); OK(signal_exec);
OK(signal_send_process_info); OK(sysv_ipc_exec); OK(vmspace_layout_init);
OK(vmspace_map_stack); OK(vmspace_put); OK(vmspace_ref);
OK(vmspace_set_brk_start); OK(waitq_wake_all); OK(vmspace_sync_instructions);
struct vm_layout vm_layout;
struct vmspace kernel_vmspace;
struct thread thread0;

static void
world_init(const struct ucred *debugger_cred)
{
	static int cwd;
	struct process *process;
	int index;

	kern_memset(&shell, 0, sizeof(shell));
	kern_memset(&debugger, 0, sizeof(debugger));
	kern_memset(&second, 0, sizeof(second));
	kern_memset(&target, 0, sizeof(target));
	kern_memset(target_threads, 0, sizeof(target_threads));
	kern_memset(&exiting_thread, 0, sizeof(exiting_thread));
	shell.pid = 10;
	debugger.pid = 20;
	second.pid = 25;
	target.pid = 30;
	shell.all_next = &debugger;
	debugger.all_next = &second;
	second.all_next = &target;
	for (process = &shell; process != NULL; process = process->all_next) {
		refcount_init(&process->refs, 1000);
		process->state = PROCESS_RUNNING;
	}
	process_test_set_registry(&shell);
	shell.children = &target;
	target.parent = &shell;
	target.cwdi = (struct cwdinfo *)&cwd;
	target.vmspace = &old_vm;
	new_vm.stack_top = 0x7fff0000U;
	target_list = &target_threads[0];
	target.trace_signal = -1;
	for (index = 0; index < 2; index++) {
		target_threads[index].proc = &target;
		target_threads[index].tid = 300 + index;
		target_threads[index].state = THREAD_RUNNING;
		target_threads[index].task =
		    (struct task *)&target_threads[index];
		task_step[index] = 0;
		task_points[index] = 0;
		target_done[index] = 0;
	}
	debugger.vmspace = &debugger_vm;
	debugger_thread.proc = &debugger;
	second.vmspace = &debugger_vm;
	second_thread.proc = &second;
	user_cred.ruid = user_cred.euid = user_cred.suid = 1000;
	user_cred.rgid = user_cred.egid = user_cred.sgid = 100;
	refcount_init(&user_cred.refs, 1000);
	refcount_init(&root_cred.refs, 1000);
	target.cred = &user_cred;
	debugger.cred = (struct ucred *)debugger_cred;
	second.cred = &user_cred;
	kill_pending = 0;
	target_left = 0;
	exec_no_memory = 0;
	copy_hook = NULL;
	step_hook = NULL;
	exec_hook = NULL;
	lock_hook = NULL;
	requesting = 0;
	early_wake = 0;
	marks_before_wake = 0;
	held_count = 0;
	guarded_read(guarded);
	self = &debugger_thread;
}

static int
request(int number, void *address, int data)
{
	intptr_t result;
	int before;
	int error;

	before = requesting;
	requesting = number;
	error = kern_ptrace(number, target.pid, (uintptr_t)address, data, &result);
	requesting = before;
	return error;
}

/* Reports whether both of the stopped threads are marked to take back. */
static int
both_marked(void)
{
	return target_threads[0].trace_withdraw == 1U &&
	    target_threads[1].trace_withdraw == 1U;
}

/* An attach, or a sibling's PT_TRACE_ME, at one stage of an exec. */
static int attach_stage;
static int attach_self;
static int attach_error;

static void
attach_at(int stage)
{
	struct thread *caller;

	if (stage != attach_stage)
		return;
	caller = self;
	if (!attach_self)
		self = &debugger_thread;
	attach_error = request(attach_self ? PT_TRACE_ME : PT_ATTACH, NULL, 0);
	self = caller;
}

/* Counts down to one attach, made just before a lock is taken that often. */
static unsigned attach_countdown;

static void
attach_before_lock(void)
{
	if (attach_countdown == 0 || --attach_countdown != 0)
		return;
	attach_at(attach_stage);
}

/* Runs the exec with the attach at a stage: 0 before, 3 after. */
static int
run_exec(const char *name, const struct ucred *cred, mode_t mode, int stage,
    int no_memory)
{
	char *argv[] = { (char *)"su", NULL };
	char *envp[] = { NULL };
	int error;

	case_name = name;
	world_init(cred);
	image_mode = mode;
	attach_stage = stage;
	exec_no_memory = no_memory;
	exec_hook = attach_at;
	if (attach_countdown != 0)
		lock_hook = attach_before_lock;
	self = &target_threads[0];
	attach_at(0);
	error = process_execve(&target, "/su", argv, envp);
	attach_at(3);
	lock_hook = NULL;
	CHECK(held_count == 0);
	guarded_check();

	/* The identity, its mark, and what the program is told agree. */
	if (error == 0) {
		CHECK(target.set_id == (target.cred->euid == 0));
		CHECK(image_secure == target.set_id);
	}

	/* The rule: no tracer but the superuser holds another identity. */
	CHECK(!target.traced || cred == &root_cred || target.cred->euid == 1000);
	return error;
}

static void
test_exec(void)
{
	unsigned refused;
	unsigned taken;
	unsigned at;

	/* Before the exec the attach succeeds, and the bits are ignored. */
	CHECK(run_exec("before", &user_cred, 04755, 0, 0) == 0);
	CHECK(attach_error == 0 && target.traced && target.cred->euid == 1000);

	/* From the decision on, the exec keeps the bits and the attach is refused. */
	CHECK(run_exec("load", &user_cred, 04755, 1, 0) == 0);
	CHECK(attach_error == EPERM && !target.traced && target.cred->euid == 0);
	CHECK(run_exec("commit", &user_cred, 04755, 2, 0) == 0);
	CHECK(attach_error == EPERM && !target.traced && target.cred->euid == 0);
	CHECK(run_exec("after", &user_cred, 04755, 3, 0) == 0);
	CHECK(attach_error == EPERM && target.cred->euid == 0);

	/* A sibling thread cannot hand the image to the parent either. */
	attach_self = 1;
	CHECK(run_exec("trace me", &user_cred, 04755, 1, 0) == 0);
	CHECK(attach_error == EPERM && !target.traced);
	attach_self = 0;

	/* The superuser, an ordinary image, and a failed exec are as before. */
	CHECK(run_exec("root", &root_cred, 04755, 1, 0) == 0);
	CHECK(attach_error == 0 && target.traced && target.cred->euid == 0);
	CHECK(run_exec("plain", &user_cred, 0755, 1, 0) == 0);
	CHECK(attach_error == 0 && target.traced && target.cred->euid == 1000);
	CHECK(run_exec("failed", &user_cred, 04755, 3, 1) == ENOMEM);
	CHECK(attach_error == 0 && target.traced && target.set_id == 0);
	content_error = EIO;
	CHECK(run_exec("no content", &user_cred, 04755, 3, 0) == EIO);
	CHECK(attach_error == 0 && target.traced && target.set_id == 0);
	content_error = 0;

	/* The rule holds before each time the exec takes a lock. */
	refused = 0;
	taken = 0;
	for (at = 1;; at++) {
		attach_countdown = at;
		CHECK(run_exec("each lock", &user_cred, 04755, 4, 0) == 0);
		if (attach_countdown != 0)
			break;
		if (attach_error == 0) {
			CHECK(target.traced && target.cred->euid == 1000);
			taken++;
		} else {
			CHECK(attach_error == EPERM && target.cred->euid == 0);
			refused++;
		}
	}
	attach_countdown = 0;
	CHECK(taken != 0 && refused != 0);
}

/* A traced thread: stops, and once out of the stop runs another image. */
static void *
target_main(void *argument)
{
	int index;

	self = argument;
	index = self == &target_threads[1];
	side = index + 1;
	while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != side)
		usleep(20);
	process_stop_current(SIGSTOP);
	CHECK(held_count == 0);
	target_left++;
	target.vmspace = &new_vm;
	target_done[index] = 1;
	__atomic_store_n(&turn, 0, __ATOMIC_SEQ_CST);
	return NULL;
}

/*
 * Attaches to a process of two threads and stops it.  A third thread, whose
 * exit is committed, is on the list and its task must not be touched.
 */
static void
start_target(const char *name, unsigned long *host_threads)
{
	int index;

	case_name = name;
	world_init(&user_cred);
	target_threads[0].proc_next = &exiting_thread;
	exiting_thread.proc_next = &target_threads[1];
	exiting_thread.proc = &target;
	exiting_thread.tid = 310;
	exiting_thread.state = THREAD_EXITING;
	exiting_thread.exit_committed = 1;
	exiting_thread.task = (struct task *)&exiting_thread;
	CHECK(request(PT_ATTACH, NULL, 0) == 0);
	CHECK(request(PT_READ_D, NULL, 0) == EBUSY);
	for (index = 0; index < 2; index++) {
		CHECK(pthread_create(&host_threads[index], NULL, target_main,
		    &target_threads[index]) == 0);
	}
	run_target();
	CHECK(target.state == PROCESS_STOPPED);
}

/* Lets every thread go to its end: nothing keeps the process, killed or not. */
static void
finish_target(unsigned long *host_threads)
{
	run_target();
	CHECK(target_left == 2);

	/* The next debugger's settings are not taken for this one's. */
	CHECK(!target.trace_detached && target.trace_requests == 0);
	(void)pthread_join(host_threads[0], NULL);
	(void)pthread_join(host_threads[1], NULL);
	CHECK(held_count == 0);
	guarded_check();
}

/* Wakes the threads twice without a reason: a held process stays in its stop. */
static void
wake_target_early(void)
{
	int index;

	for (index = 0; index < 4; index++) {
		early_wake = 1;
		sched_wakeup(&target_threads[index & 1]);
		early_wake = 0;
		if ((index & 1) != 0)
			run_target();
	}
	CHECK(target_left == 0);
}

/* What another thread of the debugger, or someone else, does meanwhile. */
static const char *const release_names[] = {
	"detach", "continue", "step", "PT_KILL", "SIGCONT", "SIGKILL"
};
static unsigned release_way;

static void
release_target(void)
{
	static const int requests[] = {
		PT_DETACH, PT_CONTINUE, PT_STEP, PT_KILL
	};

	copy_hook = NULL;
	if (release_way < 4) {
		CHECK(request(requests[release_way], NULL, 0) == 0);
	} else {
		kill_pending = release_way == 5;

		/* The sender of a SIGCONT counts it before it ends the stop. */
		if (release_way == 4)
			target.continue_sequence++;
		(void)process_continue(&target, release_way == 4);
	}

	/* Letting the process go wakes no thread while the request runs. */
	CHECK(target_threads[0].state == THREAD_SLEEPING);
	CHECK(target_threads[1].state == THREAD_SLEEPING);
	wake_target_early();
}

static void
test_request(int number)
{
	static struct reg registers;
	static struct ptrace_debug_points points;
	struct ptrace_io_desc io;
	char bytes[16];
	unsigned long host_threads[2];
	void *address;

	for (release_way = 0; release_way < 6; release_way++) {
		start_target(release_names[release_way], host_threads);

		/* A request alone leaves the process stopped and asleep. */
		CHECK(request(PT_READ_D, NULL, 0) == 0);
		CHECK(target_threads[0].state == THREAD_SLEEPING);

		/* The request is served whole, on the process it began on. */
		io.piod_op = number == PT_IO ? PIOD_WRITE_D : PIOD_READ_D;
		io.piod_offs = (void *)0x10000;
		io.piod_addr = bytes;
		io.piod_len = sizeof(bytes);
		address = &io;
		if (number == PT_SETREGS)
			address = &registers;
		else if (number == PT_SET_DEBUG_POINTS)
			address = &points;
		copy_hook = release_target;
		CHECK(request(number < 0 ? PT_IO : number, address, 0) == 0);
		finish_target(host_threads);
	}
}

/* Another debugger attaches as soon as the first has let the process go. */
static void
attach_second(void)
{
	if (target.traced)
		return;
	lock_hook = NULL;
	self = &second_thread;
	CHECK(request(PT_ATTACH, NULL, 0) == 0);

	/* The old stop is over: the new debugger has none to work in. */
	CHECK(request(PT_STEP, NULL, 0) == EBUSY);
	self = &debugger_thread;
}

/* Another thread of the debugger detaches, and another debugger may attach. */
static int attach_again;

static void
detach_target(void)
{
	step_hook = NULL;
	copy_hook = NULL;
	CHECK(request(PT_DETACH, NULL, 0) == 0);
	CHECK(!target.traced);
	if (attach_again)
		attach_second();
	wake_target_early();
}

/*
 * A detach marks every thread, also for what a request that began before it
 * sets after it, and each takes its own back as it leaves the stop.
 */
static void
test_detach(void)
{
	static struct ptrace_debug_points points;
	unsigned long host_threads[2];

	points.pdps_count = 1;
	points.pdps_point[0].pdp_address = 0x10000;
	points.pdps_point[0].pdp_length = 1;

	/* A step with no detach stays set, and so do the points. */
	start_target("step kept", host_threads);
	points.pdps_thread = 301;
	CHECK(request(PT_SET_DEBUG_POINTS, &points, 0) == 0);
	CHECK(request(PT_STEP, NULL, 0) == 0);
	CHECK(task_step[0] + task_step[1] == 1 && task_points[1] == 1);
	finish_target(host_threads);

	/* A detach alone, then in the middle of a step, and of a set of points. */
	for (attach_again = 0; attach_again < 2; attach_again++) {
		start_target(attach_again ? "detach, attach" : "detach alone",
		    host_threads);
		CHECK(request(PT_SET_DEBUG_POINTS, &points, 0) == 0);
		task_step[0] = 1;
		task_step[1] = 1;
		if (attach_again)
			lock_hook = attach_second;
		marks_before_wake = 1;
		CHECK(request(PT_DETACH, NULL, 0) == 0);
		marks_before_wake = 0;

		/* Both are marked, and the hardware has not been told yet. */
		CHECK(both_marked());
		CHECK(task_step[0] == 1 && task_step[1] == 1);
		CHECK(task_points[1] == 1);
		CHECK((int)target.traced == attach_again);

		/* The pending SIGSTOP left is that of the attach that holds. */
		CHECK((target.signal_pending == STOP_BIT) == attach_again);
		CHECK(target.signal_pending == target.signal_unqueued_pending);
		finish_target(host_threads);
		CHECK(task_step[0] == 0 && task_step[1] == 0);
		CHECK(task_points[1] == 0);

		start_target(attach_again ? "step, detach, attach" :
		    "step, detach", host_threads);
		step_hook = detach_target;
		CHECK(request(PT_STEP, NULL, 0) == 0);
		CHECK(both_marked());
		CHECK(task_step[0] + task_step[1] == 1);
		CHECK((int)target.traced == attach_again);
		finish_target(host_threads);
		CHECK(task_step[0] == 0 && task_step[1] == 0);

		start_target(attach_again ? "points, detach, attach" :
		    "points, detach", host_threads);
		copy_hook = detach_target;
		CHECK(request(PT_SET_DEBUG_POINTS, &points, 0) == 0);
		CHECK(both_marked());
		CHECK(task_points[1] == 1);
		CHECK((int)target.traced == attach_again);
		finish_target(host_threads);
		CHECK(task_points[0] == 0 && task_points[1] == 0);
	}
}

/* A process that is ending stays with its parent, whoever attaches. */
static void
test_attach_ending(void)
{
	static const enum process_state states[] = {
		PROCESS_EXITING, PROCESS_ZOMBIE
	};
	unsigned index;

	case_name = "ending";
	for (index = 0; index < 4; index++) {
		world_init(index < 2 ? &user_cred : &root_cred);
		target.state = states[index % 2];
		CHECK(request(PT_ATTACH, NULL, 0) == EPERM);
		CHECK(!target.traced);
		CHECK(target.parent == &shell && shell.children == &target);
		CHECK(debugger.children == NULL && target.signal_pending == 0);
	}

	/* A stopped one is attached to as a running one is. */
	world_init(&user_cred);
	target.state = PROCESS_STOPPED;
	CHECK(request(PT_ATTACH, NULL, 0) == 0);
	CHECK(target.traced && target.parent == &debugger);
}

/* Another CPU reaps the exiting thread: its task goes, and then the thread. */
static void
reap_exiting(void)
{
	copy_hook = NULL;
	target_threads[0].proc_next = &target_threads[1];
	kern_memset(&exiting_thread, 0xa5, sizeof(exiting_thread));
}

/*
 * An exiting thread can be reaped at any point of a request, so a tracer does
 * not find it, whether it names the thread or the stop was reported for it.
 */
static void
test_exiting(void)
{
	static const int numbers[] = {
		PT_GETREGS, PT_SETREGS, PT_GETFPREGS, PT_SETFPREGS,
		PT_GETXMMREGS, PT_SETXMMREGS, PT_SET_DEBUG_POINTS,
		PT_GET_DEBUG_POINTS
	};
	static union {
		struct reg registers;
		struct fpreg fp_registers;
		struct xmmreg xmm_registers;
		struct ptrace_debug_points points;
	} data;
	struct ptrace_thread_state threads;
	unsigned long host_threads[2];
	unsigned index;

	/* The thread is named, and is reaped while the request copies. */
	for (index = 0; index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		start_target("exiting named", host_threads);
		kern_memset(&data, 0, sizeof(data));
		if (numbers[index] == PT_SET_DEBUG_POINTS ||
		    numbers[index] == PT_GET_DEBUG_POINTS)
			data.points.pdps_thread = 310;
		copy_hook = reap_exiting;
		CHECK(request(numbers[index], &data, 310) == ESRCH);
		copy_hook = NULL;
		CHECK(request(PT_DETACH, NULL, 0) == 0);
		finish_target(host_threads);
	}

	/*
	 * The stop was reported for it, and it is the first of the list: a
	 * thread the stop holds is stepped.
	 */
	start_target("exiting reported", host_threads);
	target_list = &exiting_thread;
	exiting_thread.proc_next = &target_threads[0];
	target_threads[0].proc_next = &target_threads[1];
	target.trace_thread = 310;
	CHECK(request(PT_STEP, NULL, 0) == 0);
	CHECK(task_step[0] == 1 && task_step[1] == 0);
	finish_target(host_threads);

	/* The list has the threads the stop holds, also past the exiting one. */
	start_target("exiting listed", host_threads);
	threads.pts_thread = 0;
	CHECK(request(PT_GET_THREAD_FIRST, &threads, 0) == 0);
	CHECK(threads.pts_thread == 300);
	CHECK(request(PT_GET_THREAD_NEXT, &threads, 0) == 0);
	CHECK(threads.pts_thread == 301);
	CHECK(request(PT_GET_THREAD_NEXT, &threads, 0) == ESRCH);
	threads.pts_thread = 310;
	CHECK(request(PT_GET_THREAD_NEXT, &threads, 0) == 0);
	CHECK(threads.pts_thread == 301);
	CHECK(request(PT_DETACH, NULL, 0) == 0);
	finish_target(host_threads);
}

int
main(void)
{
	test_exec();
	test_request(PT_IO);
	test_request(-1);
	test_request(PT_SETREGS);
	test_request(PT_SET_DEBUG_POINTS);
	test_detach();
	test_exiting();
	test_attach_ending();
	printf("ptrace-race-host-test: PASS\n");
	return 0;
}

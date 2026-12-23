/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs ptrace requests on the host against what can happen beside them, in a
 * fixed order: an attach at each stage of an exec that takes set-id bits, and
 * a request during which the traced process is let go or killed.
 *
 * ptrace.c, process.c, exec.c and cred.c of the kernel are linked in as they
 * are built.  What they call outside is a stub here, or is left unresolved
 * when no path run here calls it.  The debugger and the stopped thread are
 * two host threads that hand one turn to each other, so nothing runs at the
 * same time and every order is the one the case asks for.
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
static struct process shell, debugger, target;
static struct thread debugger_thread, target_thread;
static struct vmspace debugger_vm, old_vm, new_vm;
static struct ucred user_cred, root_cred;
static __thread struct thread *self;

/* The turn: 0 is the debugger's side, 1 the stopped thread's. */
static int turn;
static __thread int side;
static int target_done;

static void
hand_over(int to)
{
	__atomic_store_n(&turn, to, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != side)
		usleep(20);
}

/* Lets the stopped thread run until it sleeps again or is through. */
static void
run_target(void)
{
	if (!target_done && target_thread.state != THREAD_SLEEPING)
		hand_over(1);
}

/* Set once the traced process has left its stop and runs a new image. */
static int target_left;
static int kill_pending;
static void (*copy_hook)(void);
static void (*exec_hook)(int stage);
static int exec_no_memory;
static mode_t image_mode;
static uintptr_t image_secure;

/* A request may touch the traced process only while it is held stopped. */
static int
touch_target(void)
{
	CHECK(!target_left);
	return 0;
}

struct thread *thread_current(void) { return self; }
unsigned long spin_lock_irqsave(struct spinlock *l) { (void)l; return 0; }
void spin_unlock_irqrestore(struct spinlock *l, unsigned long f) { (void)l; (void)f; }
void *kern_malloc(size_t size) { return calloc(1, size); }
void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *pointer) { free(pointer); }
int signal_kill_pending_locked(const struct thread *t) { (void)t; return kill_pending; }
void sched_wakeup(struct thread *thread) { thread->state = THREAD_RUNNABLE; }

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
	(void)lock;
	if (side == 0) {
		(void)process_continue(&target, 0);
		return;
	}
	self->state = THREAD_SLEEPING;
	while (self->state == THREAD_SLEEPING)
		hand_over(0);
}

void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	notify(argument);
	sched_sleep_locked(deadline, lock);
}

int
signal_send_process(struct process *process, int signo)
{
	CHECK(process == &target);
	if (signo == SIGKILL)
		kill_pending = 1;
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

struct vm_region *
vmspace_find_region(struct vmspace *vm, uintptr_t address, size_t size)
{
	static struct vm_region region;

	(void)address;
	(void)size;
	CHECK(vm == &old_vm);
	region.prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
	return &region;
}

int hal_task_set_user_gpregs(hal_task_t task, const struct hal_gpregs *regs)
{ (void)task; (void)regs; return touch_target(); }
int hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{ (void)task; (void)points; (void)count; return touch_target(); }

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
OK(hal_task_set_single_step); OK(hal_task_set_tls); OK(kern_path_buffer_get);
OK(kern_path_buffer_put); OK(process_timer_cleanup);
OK(resource_limit_apply_vm); OK(signal_discard_process); OK(signal_exec);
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

	kern_memset(&shell, 0, sizeof(shell));
	kern_memset(&debugger, 0, sizeof(debugger));
	kern_memset(&target, 0, sizeof(target));
	kern_memset(&target_thread, 0, sizeof(target_thread));
	shell.pid = 10;
	debugger.pid = 20;
	target.pid = 30;
	shell.all_next = &debugger;
	debugger.all_next = &target;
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
	target.threads = &target_thread;
	target.trace_signal = -1;
	target_thread.proc = &target;
	target_thread.tid = 300;
	target_thread.state = THREAD_RUNNING;
	debugger.vmspace = &debugger_vm;
	debugger_thread.proc = &debugger;
	user_cred.ruid = user_cred.euid = user_cred.suid = 1000;
	user_cred.rgid = user_cred.egid = user_cred.sgid = 100;
	refcount_init(&user_cred.refs, 1000);
	refcount_init(&root_cred.refs, 1000);
	target.cred = &user_cred;
	debugger.cred = (struct ucred *)debugger_cred;
	kill_pending = 0;
	target_left = 0;
	target_done = 0;
	exec_no_memory = 0;
	copy_hook = NULL;
	exec_hook = NULL;
	self = &debugger_thread;
}

static int
request(int number, void *address, int data)
{
	intptr_t result;

	return kern_ptrace(number, target.pid, (uintptr_t)address, data, &result);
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
	self = &target_thread;
	attach_at(0);
	error = process_execve(&target, "/su", argv, envp);
	attach_at(3);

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
}

/* The traced process: stops, and once out of the stop runs another image. */
static void *
target_main(void *argument)
{
	(void)argument;
	side = 1;
	self = &target_thread;
	while (__atomic_load_n(&turn, __ATOMIC_SEQ_CST) != 1)
		usleep(20);
	process_stop_current(SIGSTOP);
	target_left = 1;
	target.vmspace = &new_vm;
	target_done = 1;
	__atomic_store_n(&turn, 0, __ATOMIC_SEQ_CST);
	return NULL;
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
		(void)process_continue(&target, release_way == 4);
	}

	/* The process may run now; it must not get past its stop. */
	run_target();
}

static void
test_request(int number)
{
	static struct reg registers;
	static struct ptrace_debug_points points;
	struct ptrace_io_desc io;
	char bytes[16];
	unsigned long host_thread;
	void *address;

	for (release_way = 0; release_way < 6; release_way++) {
		case_name = release_names[release_way];
		world_init(&user_cred);
		CHECK(request(PT_ATTACH, NULL, 0) == 0);
		CHECK(request(PT_READ_D, NULL, 0) == EBUSY);
		CHECK(pthread_create(&host_thread, NULL, target_main, NULL) == 0);
		run_target();
		CHECK(target.state == PROCESS_STOPPED);

		/* A request alone leaves the process stopped and asleep. */
		CHECK(request(PT_READ_D, NULL, 0) == 0);
		CHECK(target_thread.state == THREAD_SLEEPING);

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

		/* Then the process goes: nothing keeps it, killed or not. */
		run_target();
		CHECK(target_left);
		(void)pthread_join(host_thread, NULL);
	}
}

int
main(void)
{
	test_exec();
	test_request(PT_IO);
	test_request(-1);
	test_request(PT_SETREGS);
	test_request(PT_SET_DEBUG_POINTS);
	printf("ptrace-race-host-test: PASS\n");
	return 0;
}

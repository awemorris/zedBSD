/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's PT_SET_DEBUG_POINTS request on the host.
 *
 * The kernel source src/kern/proc/ptrace.c is included into this file, so the
 * request runs as it is built.  The processor's debug point setter is a
 * model that records how often it is called and with which set, and the
 * address range of user processes is modelled as [0x10000, 0x7ffffffff000).
 *
 * It checks that a set whose points all lie in the user range reaches the
 * processor unchanged, that a point in the kernel's range, a point that
 * reaches past the end of the user range, a point of length 0 and any point
 * after the first are each refused with EINVAL without the processor being
 * called, and that an empty set (which clears the points) still goes
 * through.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/ptrace-debug-points-host-test.c \
 *      -o build/tmp/ptrace-debug-points-host-test
 *   build/tmp/ptrace-debug-points-host-test
 *
 * The last line is "ptrace-debug-points-host-test: PASS".
 */

#include "../src/kern/proc/ptrace.c"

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

/* The address range of user processes the model reports. */
#define USER_MINIMUM 0x10000ULL
#define USER_LIMIT 0x7ffffffff000ULL
#define KERNEL_ADDRESS 0xffffffff80001000ULL

static struct process tracee;
static struct process tracer;
static struct thread tracer_thread;
static struct thread tracee_thread;
static struct vmspace tracee_vm;
static struct vmspace tracer_vm;

/* What the model saw. */
static unsigned hal_calls;
static unsigned hal_count;
static struct hal_debug_point hal_points[HAL_DEBUG_POINT_MAX];

/* The request block the tracer hands the kernel. */
static struct ptrace_debug_points request_block;

struct thread *
thread_current(void)
{
	return &tracer_thread;
}

struct vmspace *
process_vmspace_ref(struct process *process)
{
	return process->vmspace;
}

void
vmspace_put(struct vmspace *vmspace)
{
	(void)vmspace;
}

int
vmspace_user_range_valid(uintptr_t start, size_t size)
{
	if (size == 0)
		return 0;
	if (start < USER_MINIMUM || start >= USER_LIMIT)
		return 0;
	return size <= USER_LIMIT - start;
}

int
vmspace_copy_from(struct vmspace *vm, void *destination, uintptr_t source,
    size_t size)
{
	CHECK(vm == &tracer_vm);
	CHECK(size == sizeof(request_block));
	kern_memcpy(destination, (const void *)source, size);
	return 0;
}

int
vmspace_copy_to(struct vmspace *vm, uintptr_t destination, const void *source,
    size_t size)
{
	CHECK(vm == &tracer_vm);
	kern_memcpy((void *)destination, source, size);
	return 0;
}

struct process *
process_find_ref(pid_t pid)
{
	return pid == tracee.pid ? &tracee : NULL;
}

void
process_release(struct process *process)
{
	CHECK(process == &tracee);
}

void process_trace_request_end(struct process *process)
{ (void)process; }
int process_trace_request_begin(struct process *process,
    const struct process *who)
{ return process == &tracee && who == &tracer ? 0 : ESRCH; }

int
hal_task_set_debug_points(hal_task_t task,
    const struct hal_debug_point *points, unsigned count)
{
	unsigned index;

	CHECK(task == (hal_task_t)tracee_thread.task);
	hal_calls++;
	hal_count = count;
	for (index = 0; index < count; index++)
		hal_points[index] = points[index];
	return 0;
}

#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(cred_process_ref);
UNUSED_STUB(cred_release);
UNUSED_STUB(hal_task_get_debug_points);
UNUSED_STUB(hal_task_get_user_fpregs);
UNUSED_STUB(hal_task_get_user_gpregs);
UNUSED_STUB(hal_task_get_user_vregs);
UNUSED_STUB(hal_task_set_single_step);
UNUSED_STUB(hal_task_set_user_fpregs);
UNUSED_STUB(hal_task_set_user_gpregs);
UNUSED_STUB(hal_task_set_user_vregs);
UNUSED_STUB(kern_free);
UNUSED_STUB(kern_malloc);
UNUSED_STUB(process_continue);
UNUSED_STUB(process_trace_attach);
UNUSED_STUB(process_trace_detach);
UNUSED_STUB(process_trace_drop_attach_stop);
UNUSED_STUB(process_trace_self);
UNUSED_STUB(vmspace_sync_instructions);
UNUSED_STUB(signal_send_process);
UNUSED_STUB(vmspace_find_region);
UNUSED_STUB(vmspace_protect);

/* The walk over the threads takes the traced process's lock; one CPU runs here. */
unsigned long spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }

static void
world_init(void)
{
	kern_memset(&tracee, 0, sizeof(tracee));
	kern_memset(&tracer, 0, sizeof(tracer));
	kern_memset(&tracer_thread, 0, sizeof(tracer_thread));
	kern_memset(&tracee_thread, 0, sizeof(tracee_thread));
	tracee.pid = 30;
	tracee.state = PROCESS_STOPPED;
	tracee.vmspace = &tracee_vm;
	tracee.threads = &tracee_thread;
	tracee_thread.tid = 31;
	tracee_thread.proc = &tracee;
	tracee_thread.task = (struct task *)&tracee_thread;
	tracee.trace_thread = tracee_thread.tid;
	tracer.pid = 20;
	tracer.vmspace = &tracer_vm;
	tracer_thread.proc = &tracer;
	hal_calls = 0;
	hal_count = 0;
	kern_memset(hal_points, 0, sizeof(hal_points));
	kern_memset(&request_block, 0, sizeof(request_block));
	request_block.pdps_thread = (int)tracee_thread.tid;
}

static void
set_point(unsigned index, uint64_t address, unsigned length, unsigned kind)
{
	request_block.pdps_point[index].pdp_address = (uintptr_t)address;
	request_block.pdps_point[index].pdp_length = length;
	request_block.pdps_point[index].pdp_kind = kind;
}

static int
request_set(void)
{
	intptr_t result;

	return kern_ptrace(PT_SET_DEBUG_POINTS, tracee.pid,
	    (uintptr_t)&request_block, 0, &result);
}

/* A point in the user range reaches the processor as it was given. */
static void
test_user_point(void)
{
	world_init();
	request_block.pdps_count = 1;
	set_point(0, 0x20000, 8, PTRACE_DEBUG_WRITE);
	CHECK(request_set() == 0);
	CHECK(hal_calls == 1 && hal_count == 1);
	CHECK(hal_points[0].address == 0x20000);
	CHECK(hal_points[0].length == 8);
	CHECK(hal_points[0].kind == HAL_DEBUG_KIND_WRITE);
}

/* An instruction point in the kernel's range is refused. */
static void
test_kernel_point(void)
{
	world_init();
	request_block.pdps_count = 1;
	set_point(0, KERNEL_ADDRESS, 1, PTRACE_DEBUG_EXECUTE);
	CHECK(request_set() == EINVAL);
	CHECK(hal_calls == 0);
}

/* A set with a kernel point after a user point is refused as a whole. */
static void
test_second_point_kernel(void)
{
	world_init();
	request_block.pdps_count = 2;
	set_point(0, 0x20000, 4, PTRACE_DEBUG_WRITE);
	set_point(1, KERNEL_ADDRESS, 1, PTRACE_DEBUG_EXECUTE);
	CHECK(request_set() == EINVAL);
	CHECK(hal_calls == 0);
}

/* A point whose bytes reach past the end of the user range is refused. */
static void
test_crosses_limit(void)
{
	world_init();
	request_block.pdps_count = 1;
	set_point(0, USER_LIMIT - 4, 8, PTRACE_DEBUG_WRITE);
	CHECK(request_set() == EINVAL);
	CHECK(hal_calls == 0);

	/* The last whole point inside the range is taken. */
	world_init();
	request_block.pdps_count = 1;
	set_point(0, USER_LIMIT - 8, 8, PTRACE_DEBUG_WRITE);
	CHECK(request_set() == 0);
	CHECK(hal_calls == 1);
}

/* A point with no length is refused. */
static void
test_zero_length(void)
{
	world_init();
	request_block.pdps_count = 1;
	set_point(0, 0x20000, 0, PTRACE_DEBUG_WRITE);
	CHECK(request_set() == EINVAL);
	CHECK(hal_calls == 0);
}

/* An empty set clears the points and reaches the processor. */
static void
test_clear(void)
{
	world_init();
	request_block.pdps_count = 0;
	CHECK(request_set() == 0);
	CHECK(hal_calls == 1 && hal_count == 0);
}

int
main(void)
{
	test_user_point();
	test_kernel_point();
	test_second_point_kernel();
	test_crosses_limit();
	test_zero_length();
	test_clear();
	printf("ptrace-debug-points-host-test: PASS\n");
	return 0;
}

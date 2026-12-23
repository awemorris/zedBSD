/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's reads and writes of a traced process on the host
 * (BUG-792).
 *
 * The kernel source src/kern/proc/ptrace.c is included into this file, so the
 * requests run as they are built.  The address space of the traced process
 * is a model that counts the references taken and given back, and refuses
 * any use of it while none is held: a tracer that reads a process while the
 * process is killed and lets go of its address space must hold its own
 * reference, or it reads what was freed.  The model also lets the process go
 * of its address space in the middle of the copy, as a kill does.
 *
 * It checks that a read (PT_IO, PT_READ_D) and a write (PT_IO, PT_WRITE_D)
 * hold a reference for the whole transfer and give it back on every path,
 * that a process with no address space is refused with ESRCH, that the
 * transfer staging buffer is freed on every path, and that a write into text
 * raises the protection and puts it back, on the same address space.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -Iinclude -Iinclude/libc \
 *      -Isrc tests/ptrace-vmspace-host-test.c \
 *      -o build/tmp/ptrace-vmspace-host-test
 *   build/tmp/ptrace-vmspace-host-test
 *
 * The last line is "ptrace-vmspace-host-test: PASS".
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

/* The traced process, its address space model, and the tracer. */
#define TARGET_BASE 0x10000U
#define TARGET_SIZE 0x2000U

static struct process tracee;
static struct process tracer;
static struct thread tracer_thread;
static struct vmspace tracee_vm;
static struct vmspace tracer_vm;
static unsigned char target_memory[TARGET_SIZE];
static struct vm_region target_region;

/* What the model saw. */
static int refs_out;
static unsigned refs_taken;
static unsigned refs_given;
static int kill_during_copy;
static int allocated;
static int protect_count;
static uint32_t protect_log[4];
static int released_subject;

struct thread *
thread_current(void)
{
	return &tracer_thread;
}

struct vmspace *
process_vmspace_ref(struct process *process)
{
	/* Takes the address space the process publishes, if any. */
	if (process->vmspace == NULL)
		return NULL;
	CHECK(process->vmspace == &tracee_vm);
	refs_out++;
	refs_taken++;
	return process->vmspace;
}

void
vmspace_put(struct vmspace *vmspace)
{
	CHECK(vmspace == &tracee_vm);
	CHECK(refs_out > 0);
	refs_out--;
	refs_given++;
}

/* The tracee's address space may be used only while a reference is held. */
static void
check_held(struct vmspace *vmspace)
{
	CHECK(vmspace == &tracee_vm);
	CHECK(refs_out > 0);
}

int
vmspace_copy_from(struct vmspace *vm, void *destination, uintptr_t source,
    size_t size)
{
	if (vm == &tracer_vm) {
		kern_memcpy(destination, (const void *)source, size);
		return 0;
	}
	check_held(vm);
	if (source < TARGET_BASE || source + size > TARGET_BASE + TARGET_SIZE)
		return EFAULT;
	kern_memcpy(destination, target_memory + (source - TARGET_BASE), size);

	/* The process is killed and lets go of its address space. */
	if (kill_during_copy)
		tracee.vmspace = NULL;
	return 0;
}

int
vmspace_copy_to(struct vmspace *vm, uintptr_t destination, const void *source,
    size_t size)
{
	if (vm == &tracer_vm) {
		kern_memcpy((void *)destination, source, size);
		return 0;
	}
	check_held(vm);
	if (destination < TARGET_BASE ||
	    destination + size > TARGET_BASE + TARGET_SIZE)
		return EFAULT;
	kern_memcpy(target_memory + (destination - TARGET_BASE), source, size);
	if (kill_during_copy)
		tracee.vmspace = NULL;
	return 0;
}

/*
 * The hardware-point requests check each point against the user range.  No
 * test here sets a point, so a range is taken as valid when it is not empty.
 */
int
vmspace_user_range_valid(uintptr_t start, size_t size)
{
	(void)start;
	return size != 0;
}

/* The walk over the threads takes the traced process's lock; one CPU runs here. */
unsigned long spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }

struct vm_region *
vmspace_find_region(struct vmspace *vm, uintptr_t address, size_t size)
{
	check_held(vm);
	if (address < TARGET_BASE || address + size > TARGET_BASE + TARGET_SIZE)
		return NULL;
	return &target_region;
}

int
vmspace_protect(struct vmspace *vm, uintptr_t start, size_t size,
    uint32_t prot)
{
	(void)start;
	(void)size;
	check_held(vm);
	CHECK(protect_count < 4);
	protect_log[protect_count++] = prot;
	return 0;
}

void *
kern_malloc(size_t size)
{
	allocated++;
	return malloc(size);
}

void
kern_free(void *pointer)
{
	CHECK(pointer != NULL);
	allocated--;
	free(pointer);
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
	released_subject++;
}

int process_trace_request_begin(struct process *process,
    const struct process *who)
{ return process == &tracee && who == &tracer ? 0 : ESRCH; }
void process_trace_request_end(struct process *process)
{ CHECK(process == &tracee && released_subject == 0); }

/*
 * The instruction stream of a page written while it stayed executable is
 * synchronized in the traced process's address space, at the written range.
 */
static unsigned sync_count;
static uintptr_t sync_address;
static size_t sync_size;

int
vmspace_sync_instructions(struct vmspace *vm, uintptr_t address, size_t size)
{
	check_held(vm);
	sync_count++;
	sync_address = address;
	sync_size = size;
	return 0;
}

/* The order a detach calls its steps in. */
static char detach_log[8];
static unsigned detach_steps;

static void
detach_note(char step)
{
	CHECK(detach_steps < sizeof(detach_log));
	detach_log[detach_steps++] = step;
}

int process_continue(struct process *process, int report)
{ (void)process; (void)report; detach_note('c'); return 0; }
int process_trace_detach(struct process *process, struct process *who)
{ (void)process; (void)who; detach_note('d'); return 0; }
void process_trace_drop_attach_stop(struct process *process)
{ (void)process; detach_note('p'); }
int signal_send_process(struct process *process, int signo)
{ (void)process; (void)signo; return 0; }
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(cred_process_ref);
UNUSED_STUB(cred_release);
UNUSED_STUB(hal_task_get_debug_points);
UNUSED_STUB(hal_task_get_user_fpregs);
UNUSED_STUB(hal_task_get_user_gpregs);
UNUSED_STUB(hal_task_get_user_vregs);
UNUSED_STUB(hal_task_set_debug_points);
UNUSED_STUB(hal_task_set_single_step);
UNUSED_STUB(hal_task_set_user_fpregs);
UNUSED_STUB(hal_task_set_user_gpregs);
UNUSED_STUB(hal_task_set_user_vregs);
UNUSED_STUB(process_trace_attach);
UNUSED_STUB(process_trace_self);

static void
world_init(void)
{
	unsigned index;

	kern_memset(&tracee, 0, sizeof(tracee));
	kern_memset(&tracer, 0, sizeof(tracer));
	kern_memset(&tracer_thread, 0, sizeof(tracer_thread));
	tracee.pid = 30;
	tracee.state = PROCESS_STOPPED;
	tracee.vmspace = &tracee_vm;
	tracer.pid = 20;
	tracer.vmspace = &tracer_vm;
	tracer_thread.proc = &tracer;
	for (index = 0; index < TARGET_SIZE; index++)
		target_memory[index] = (unsigned char)(index * 7U + 1U);
	target_region.prot = HAL_SPACE_READ | HAL_SPACE_EXEC;
	target_region.max_prot = HAL_SPACE_READ | HAL_SPACE_WRITE |
	    HAL_SPACE_EXEC;
	refs_out = 0;
	refs_taken = 0;
	refs_given = 0;
	kill_during_copy = 0;
	allocated = 0;
	protect_count = 0;
	released_subject = 0;
	detach_steps = 0;
	sync_count = 0;
	sync_address = 0;
	sync_size = 0;
}

/* Asks the kernel for a block transfer, as a debugger's PT_IO does. */
static int
request_io(int op, uintptr_t offset, void *buffer, size_t length)
{
	struct ptrace_io_desc io;
	intptr_t result;
	int error;

	io.piod_op = op;
	io.piod_offs = (void *)offset;
	io.piod_addr = buffer;
	io.piod_len = length;
	error = kern_ptrace(PT_IO, tracee.pid, (uintptr_t)&io, 0, &result);
	return error;
}

/* A read holds the address space for the copy, and gives it back. */
static void
test_io_read(void)
{
	unsigned char buffer[64];

	world_init();
	kill_during_copy = 1;
	CHECK(request_io(PIOD_READ_D, TARGET_BASE + 16, buffer,
	    sizeof(buffer)) == 0);
	CHECK(kern_memcmp(buffer, target_memory + 16, sizeof(buffer)) == 0);
	CHECK(refs_out == 0 && refs_taken == 1 && refs_given == 1);
	CHECK(allocated == 0 && released_subject == 1);
}

/* A process with no address space is refused, and nothing is left held. */
static void
test_io_read_dead(void)
{
	unsigned char buffer[64];

	world_init();
	tracee.vmspace = NULL;
	CHECK(request_io(PIOD_READ_D, TARGET_BASE, buffer,
	    sizeof(buffer)) == ESRCH);
	CHECK(refs_taken == 0 && refs_out == 0);
	CHECK(allocated == 0 && released_subject == 1);
}

/* A write into text raises the protection and puts it back, killed or not. */
static void
test_io_write(void)
{
	unsigned char buffer[16];

	world_init();
	kern_memset(buffer, 0xcc, sizeof(buffer));
	kill_during_copy = 1;
	CHECK(request_io(PIOD_WRITE_I, TARGET_BASE + 0x20, buffer,
	    sizeof(buffer)) == 0);
	CHECK(kern_memcmp(target_memory + 0x20, buffer, sizeof(buffer)) == 0);
	CHECK(protect_count == 2);
	CHECK((protect_log[0] & HAL_SPACE_WRITE) != 0 &&
	    (protect_log[0] & HAL_SPACE_EXEC) == 0);
	CHECK(protect_log[1] == target_region.prot);
	CHECK(refs_out == 0 && refs_taken == 1 && refs_given == 1);
	CHECK(allocated == 0);
}

/*
 * A write into a page that is writable and executable already keeps the
 * protection, and synchronizes the written range in the traced process's
 * address space; a write into text leaves that to the protection change.
 */
static void
test_io_write_jit(void)
{
	unsigned char buffer[16];

	world_init();
	target_region.prot = HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC;
	kern_memset(buffer, 0xcc, sizeof(buffer));
	CHECK(request_io(PIOD_WRITE_I, TARGET_BASE + 0x30, buffer,
	    sizeof(buffer)) == 0);
	CHECK(kern_memcmp(target_memory + 0x30, buffer, sizeof(buffer)) == 0);
	CHECK(protect_count == 0);
	CHECK(sync_count == 1);
	CHECK(sync_address == TARGET_BASE + 0x30);
	CHECK(sync_size == sizeof(buffer));
	CHECK(refs_out == 0 && refs_taken == 1 && refs_given == 1);
	CHECK(allocated == 0);

	world_init();
	CHECK(request_io(PIOD_WRITE_I, TARGET_BASE + 0x30, buffer,
	    sizeof(buffer)) == 0);
	CHECK(protect_count == 2 && sync_count == 0);
}

/* A write to a process with no address space is refused. */
static void
test_io_write_dead(void)
{
	unsigned char buffer[16];

	world_init();
	tracee.vmspace = NULL;
	kern_memset(buffer, 0xcc, sizeof(buffer));
	CHECK(request_io(PIOD_WRITE_D, TARGET_BASE, buffer,
	    sizeof(buffer)) == ESRCH);
	CHECK(refs_taken == 0 && refs_out == 0 && allocated == 0);
}

/* A write that is refused after the address space is held gives it back. */
static void
test_write_refused(void)
{
	unsigned char buffer[16];

	world_init();
	kern_memset(buffer, 0xcc, sizeof(buffer));

	/* Where nothing is mapped. */
	CHECK(request_io(PIOD_WRITE_D, TARGET_BASE + TARGET_SIZE + 0x1000U,
	    buffer, sizeof(buffer)) == EFAULT);
	CHECK(refs_out == 0 && refs_taken == 1 && allocated == 0);

	/* Where the mapping can never be written. */
	world_init();
	target_region.max_prot = HAL_SPACE_READ | HAL_SPACE_EXEC;
	CHECK(request_io(PIOD_WRITE_D, TARGET_BASE, buffer,
	    sizeof(buffer)) == EACCES);
	CHECK(refs_out == 0 && refs_taken == 1 && allocated == 0);
}

/* The word forms hold the address space too. */
static void
test_word_forms(void)
{
	intptr_t result;
	uintptr_t expected;

	world_init();
	kill_during_copy = 1;
	CHECK(kern_ptrace(PT_READ_D, tracee.pid, TARGET_BASE + 8, 0,
	    &result) == 0);
	kern_memcpy(&expected, target_memory + 8, sizeof(expected));
	CHECK((uintptr_t)result == expected);
	CHECK(refs_out == 0 && refs_taken == 1 && refs_given == 1);

	world_init();
	tracee.vmspace = NULL;
	CHECK(kern_ptrace(PT_READ_D, tracee.pid, TARGET_BASE + 8, 0,
	    &result) == ESRCH);
	CHECK(refs_taken == 0);

	world_init();
	kill_during_copy = 1;
	CHECK(kern_ptrace(PT_WRITE_D, tracee.pid, TARGET_BASE + 8, 0x1234,
	    &result) == 0);
	CHECK(refs_out == 0 && refs_taken == 1 && refs_given == 1);
	CHECK(protect_count == 2);
}

/*
 * A detach drops the attach's SIGSTOP after it let the process go, and leaves
 * the resume to process_trace_detach() and the end of the request.
 */
static void
test_detach_drops_attach_stop(void)
{
	intptr_t result;

	world_init();
	CHECK(kern_ptrace(PT_DETACH, tracee.pid, 0, 0, &result) == 0);
	CHECK(detach_steps == 2);
	CHECK(detach_log[0] == 'd' && detach_log[1] == 'p');
}

int
main(void)
{
	test_io_read();
	test_io_read_dead();
	test_io_write();
	test_io_write_jit();
	test_io_write_dead();
	test_write_refused();
	test_word_forms();
	test_detach_drops_attach_stop();
	printf("ptrace-vmspace-host-test: PASS\n");
	return 0;
}

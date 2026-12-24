/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's resource limits of a process on the host and checks the
 * stack limit (BUG-816).  It also checks the limit of locked memory: its
 * default, what reaches the address space, and who may raise it.
 *
 * The kernel source src/kern/proc/resource.c is included into this file, so the
 * limit tables and resource_limit_set() run as they are built, over a process
 * this file lays out by hand.  Everything the file calls outside itself is
 * replaced here by a function that records the call or answers from a value
 * the test sets (whether the caller is the superuser, the address space cap).
 *
 * Before the fix a fresh process had a soft and hard stack limit of 1 MiB, and
 * the kernel refused to set a hard limit above 1 MiB, or a soft limit above the
 * hard one, even for the superuser.  The test checks that a fresh process has
 * a soft limit of 8 MiB and no hard limit, that a user can raise the soft limit
 * to infinity, that lowering the hard limit is a one-way trip for a user and
 * not for the superuser, and that a soft limit above the hard limit is refused.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc tests/resource-stack-host-test.c \
 *      -o build/tmp/resource-stack-host-test
 *   build/tmp/resource-stack-host-test
 *
 * The last line is "resource-stack-host-test: PASS".
 */

#include "../src/kern/proc/resource.c"

int printf(const char *, ...);

/* The numbers of the bug, written out so a change of a constant shows. */
#define MIB (1024ULL * 1024ULL)
#define GIB (1024ULL * MIB)

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* Whether the caller of resource_limit_set() is the superuser. */
static int caller_is_superuser;

/* The soft stack limit last pushed to the address space, and how often. */
static uint64_t pushed_stack_limit;
static unsigned pushed_stack_count;

/* The locked-memory limit last pushed to the address space, and how often. */
static uint64_t pushed_lock_limit;
static unsigned pushed_lock_count;

/* What the address space answers to a stack limit (ENOMEM: no commit room). */
static int stack_limit_error;

/* The process under test, its credential and its address space. */
static struct process subject;
static struct ucred subject_cred;
static struct vmspace subject_vm;

/* The things resource.c calls, replaced by records and fixed answers. */
int
cred_is_superuser(const struct ucred *cred)
{
	(void)cred;

	return caller_is_superuser;
}

int
filedesc_set_limit(struct filedesc *fd, unsigned limit)
{
	(void)fd;
	(void)limit;

	return 0;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;

	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)lock;
	(void)irq;
}

void
mutex_lock(struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(struct mutex *mutex)
{
	(void)mutex;
}

int
vmspace_set_stack_limit(struct vmspace *vm, uint64_t limit)
{
	(void)vm;
	if (stack_limit_error != 0)
		return stack_limit_error;
	pushed_stack_limit = limit;
	pushed_stack_count++;

	return 0;
}

int
vmspace_set_lock_limit(struct vmspace *vm, uint64_t limit)
{
	(void)vm;
	pushed_lock_limit = limit;
	pushed_lock_count++;

	return 0;
}

int
vmspace_set_address_limit(struct vmspace *vm, uint64_t limit)
{
	(void)vm;
	(void)limit;

	return 0;
}

int
vmspace_set_data_limit(struct vmspace *vm, uint64_t limit)
{
	(void)vm;
	(void)limit;

	return 0;
}

uint64_t
vmspace_address_cap(void)
{
	return 1ULL << 47;
}

uint64_t
kern_ticks_to_ms(uint64_t ticks)
{
	return ticks;
}

int
signal_send_process(struct process *process, int signo)
{
	(void)process;
	(void)signo;

	return 0;
}

struct process process0;

/* The counters of kern_resource_snapshot(), which this test does not read. */
void process_resource_count(uint64_t *processes, uint64_t *threads) { (void)processes; (void)threads; }
unsigned filedesc_count(void) { return 0; }
unsigned file_count(void) { return 0; }
unsigned pipe_count(void) { return 0; }
unsigned mount_count(void) { return 0; }
unsigned inode_cache_count(void) { return 0; }
unsigned namecache_count(void) { return 0; }
unsigned vmspace_count(void) { return 0; }
unsigned vm_object_count(void) { return 0; }
unsigned vm_object_page_count(void) { return 0; }
struct swap_backend *swap_system_backend(void) { return NULL; }
int swap_get_stats(struct swap_backend *b, uint32_t *t, uint32_t *f) { (void)b; (void)t; (void)f; return 0; }
unsigned disk_count(void) { return 0; }
unsigned disk_inflight_count(void) { return 0; }
unsigned socket_count_current(void) { return 0; }
unsigned packet_buf_in_use(void) { return 0; }
unsigned net_device_count(void) { return 0; }

/* Counts one check and prints a failure. */
static void
check(int ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL %s\n", what);
	}
}

/* Sets the stack limit of the subject and reports the error. */
static int
set_stack(uint64_t current, uint64_t maximum)
{
	struct rlimit_record request;

	request.current = current;
	request.maximum = maximum;

	return resource_limit_set(&subject, RLIMIT_STACK, &request);
}

/* Reads the stack limit of the subject. */
static struct rlimit_record
get_stack(void)
{
	struct rlimit_record record;

	record.current = 0;
	record.maximum = 0;
	(void)resource_limit_get(&subject, RLIMIT_STACK, &record);

	return record;
}

/* Sets the locked-memory limit of the subject and reports the error. */
static int
set_lock(uint64_t current, uint64_t maximum)
{
	struct rlimit_record request;

	request.current = current;
	request.maximum = maximum;

	return resource_limit_set(&subject, RLIMIT_MEMLOCK, &request);
}

/* Reads the locked-memory limit of the subject. */
static struct rlimit_record
get_lock(void)
{
	struct rlimit_record record;

	record.current = 0;
	record.maximum = 0;
	(void)resource_limit_get(&subject, RLIMIT_MEMLOCK, &record);

	return record;
}

/* Starts the subject over with the default limits. */
static void
reset_subject(int superuser)
{
	kern_memset(&subject, 0, sizeof(subject));
	subject.cred = &subject_cred;
	subject.vmspace = &subject_vm;
	resource_limits_default(&subject.limits);
	caller_is_superuser = superuser;
	pushed_stack_limit = 0;
	pushed_stack_count = 0;
	stack_limit_error = 0;
	pushed_lock_limit = 0;
	pushed_lock_count = 0;
}

int
main(void)
{
	struct rlimit_record record;

	/* A fresh process: soft 8 MiB, no hard limit. */
	reset_subject(0);
	record = get_stack();
	check(record.current == 8 * MIB, "default soft limit is 8 MiB");
	check(record.maximum == RLIM_INFINITY, "default hard limit is infinity");

	/* A user may set the soft limit to 8 MiB (the command of the bug) and push it. */
	check(set_stack(8 * MIB, RLIM_INFINITY) == 0, "user sets 8 MiB / infinity");
	check(pushed_stack_count == 1 && pushed_stack_limit == 8 * MIB, "8 MiB reached the address space");

	/* A user may raise the soft limit to infinity, and lower it again. */
	check(set_stack(RLIM_INFINITY, RLIM_INFINITY) == 0, "user raises soft to infinity");
	check(pushed_stack_limit == RLIM_INFINITY, "infinity reached the address space");
	check(set_stack(1 * MIB, RLIM_INFINITY) == 0, "user lowers soft to 1 MiB");
	check(set_stack(16 * MIB, RLIM_INFINITY) == 0, "user raises soft to 16 MiB");
	record = get_stack();
	check(record.current == 16 * MIB && record.maximum == RLIM_INFINITY, "the record holds what was set");

	/* A soft limit above the hard limit is refused, and nothing changes. */
	check(set_stack(2 * GIB, 1 * GIB) == EINVAL, "soft above hard is EINVAL");
	record = get_stack();
	check(record.current == 16 * MIB && record.maximum == RLIM_INFINITY, "a refused request leaves the record");

	/* A user lowers the hard limit, then cannot raise it back. */
	check(set_stack(8 * MIB, 1 * GIB) == 0, "user lowers hard to 1 GiB");
	check(set_stack(8 * MIB, RLIM_INFINITY) == EPERM, "user cannot raise hard back");
	check(set_stack(2 * GIB, 1 * GIB) == EINVAL, "soft above hard is still EINVAL");
	check(set_stack(1 * GIB, 1 * GIB) == 0, "user sets soft to the hard limit");
	record = get_stack();
	check(record.current == 1 * GIB && record.maximum == 1 * GIB, "hard stays 1 GiB");

	/* The superuser raises the hard limit back. */
	caller_is_superuser = 1;
	check(set_stack(8 * MIB, RLIM_INFINITY) == 0, "root raises hard back to infinity");
	record = get_stack();
	check(record.current == 8 * MIB && record.maximum == RLIM_INFINITY, "root's change is recorded");

	/* A hard limit of 8 MiB, which the old cap of 1 MiB refused, is accepted. */
	reset_subject(0);
	check(set_stack(8 * MIB, 8 * MIB) == 0, "hard 8 MiB is accepted");

	/* The limits applied to a new address space carry the soft limit. */
	reset_subject(0);
	pushed_stack_count = 0;
	check(resource_limit_apply_vm(&subject, &subject_vm) == 0, "apply to a new vm");
	check(pushed_stack_count == 1 && pushed_stack_limit == 8 * MIB, "the new vm gets 8 MiB");

	/*
	 * BUG-849: a soft limit the commit limit cannot hold is refused with
	 * ENOMEM (the address space charges the difference), and the record, the
	 * hard limit and what was pushed stay as they were.
	 */
	reset_subject(0);
	check(set_stack(1 * MIB, RLIM_INFINITY) == 0, "user lowers soft to 1 MiB first");
	stack_limit_error = ENOMEM;
	check(set_stack(64 * MIB, RLIM_INFINITY) == ENOMEM, "a raise with no commit room is ENOMEM");
	record = get_stack();
	check(record.current == 1 * MIB && record.maximum == RLIM_INFINITY, "a refused raise leaves the record");
	check(pushed_stack_limit == 1 * MIB && pushed_stack_count == 1, "a refused raise pushes nothing");
	stack_limit_error = 0;
	check(set_stack(64 * MIB, RLIM_INFINITY) == 0, "the same raise works once there is room");
	record = get_stack();
	check(record.current == 64 * MIB, "the raise is recorded");

	/* Applying the limits to a new address space reports a charge that fails. */
	stack_limit_error = ENOMEM;
	check(resource_limit_apply_vm(&subject, &subject_vm) == ENOMEM, "apply reports ENOMEM");
	stack_limit_error = 0;

	/* A fresh process may lock 8 MiB, soft and hard. */
	reset_subject(0);
	record = get_lock();
	check(record.current == 8 * MIB, "default soft locked limit is 8 MiB");
	check(record.maximum == 8 * MIB, "default hard locked limit is 8 MiB");

	/* What is set reaches the address space. */
	check(set_lock(2 * MIB, 8 * MIB) == 0, "user lowers the soft locked limit");
	check(pushed_lock_count == 1 && pushed_lock_limit == 2 * MIB, "2 MiB reached the address space");

	/* A user cannot raise the hard limit; the superuser can, up to no limit. */
	check(set_lock(2 * MIB, 16 * MIB) == EPERM, "user cannot raise the hard locked limit");
	check(pushed_lock_count == 1, "a refused raise pushes no locked limit");
	caller_is_superuser = 1;
	check(set_lock(16 * MIB, RLIM_INFINITY) == 0, "root raises the locked limit to no limit");
	check(pushed_lock_limit == 16 * MIB, "16 MiB reached the address space");

	/* A new address space gets the soft limit. */
	reset_subject(0);
	check(set_lock(2 * MIB, 8 * MIB) == 0, "user lowers the soft locked limit before the apply");
	pushed_lock_count = 0;
	pushed_lock_limit = 0;
	check(resource_limit_apply_vm(&subject, &subject_vm) == 0, "apply the locked limit to a new vm");
	check(pushed_lock_count == 1 && pushed_lock_limit == 2 * MIB, "the new vm gets 2 MiB");

	printf("%u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("resource-stack-host-test: FAIL\n");
		return 1;
	}
	printf("resource-stack-host-test: PASS\n");

	return 0;
}

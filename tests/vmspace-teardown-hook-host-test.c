/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the end of an address space on the host and checks the function that
 * the space calls when it is gone (the teardown hook), the queue of spaces
 * waiting for the reaper, and the count of vfork borrowers.
 *
 * The kernel source src/kern/vm/vmspace.c is included into this file, so
 * vmspace_put(), vmspace_put_deferred(), vmspace_reap_pending(),
 * vmspace_reap_owned() and vmspace_destroy() run as they are built, over
 * spaces this file lays out by hand.  Everything they call outside the file
 * is replaced by a function that records the call.
 *
 * It checks that:
 *   - the hook runs once, after every region gave its commit back, after
 *     the machine layer's space went, and after the record was freed (the
 *     record is overwritten when it is freed, so a hook read from it
 *     afterwards fails), whoever drops the last reference: the synchronous
 *     put, or the reaper that took a deferred one;
 *   - a put that is not the last one runs no hook;
 *   - the reaper takes the queue one space at a time, so while it destroys
 *     one, the others are still queued and a wait can take its own out;
 *   - a space taken out of the queue by its owner keeps the order of the
 *     rest and the tail the queue appends to;
 *   - the borrower count rises and falls and reports a borrowed space.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -Isrc/kern/vm \
 *      tests/vmspace-teardown-hook-host-test.c \
 *      -o build/tmp/vmspace-teardown-hook-host-test
 *   build/tmp/vmspace-teardown-hook-host-test
 *
 * The last line is "vmspace-teardown-hook-host-test: PASS".  The mutations
 * are checked by vmspace-teardown-hook-host-test-mutations.sh.
 */

#ifndef VMSPACE_TEARDOWN_HOOK_TEST_SOURCE
#define VMSPACE_TEARDOWN_HOOK_TEST_SOURCE "../src/kern/vm/vmspace.c"
#endif
#include VMSPACE_TEARDOWN_HOOK_TEST_SOURCE

int printf(const char *, ...);
void abort(void);
void _exit(int);
void (*signal(int, void (*)(int)))(int);
void *memset(void *, int, unsigned long);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The order of the calls the cases look at. */
static unsigned order_counter;

static unsigned
tick(void)
{
	return ++order_counter;
}

/* A lock this test can see held: the destroy must not run with the queue lock. */
static unsigned locks_held_count;

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	(void)lock;
	locks_held_count++;
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)lock;
	(void)irq;
	CHECK(locks_held_count != 0);
	locks_held_count--;
}

/* The space's lock, which the limit of locked memory is set under; no case sets it. */
void
rwlock_wlock(struct rwlock *lock)
{
	(void)lock;
}

void
rwlock_wunlock(struct rwlock *lock)
{
	(void)lock;
}

/* The metadata lock: entered and left in pairs, and not held at the end. */
static unsigned metadata_depth;

void
vm_metadata_enter(void)
{
	metadata_depth++;
}

void
vm_metadata_leave(void)
{
	CHECK(metadata_depth != 0);
	metadata_depth--;
}

/* The commit given back, and the machine layer's space. */
static size_t commit_returned;
static unsigned space_destroyed;
static unsigned space_destroyed_at;

void
vm_commit_release(size_t bytes)
{
	commit_returned += bytes;
}

void
hal_space_destroy(kern_space_handle_t space)
{
	(void)space;
	space_destroyed++;
	space_destroyed_at = tick();
}

/* The frees: the record of a space is overwritten, as a freed one may be. */
static unsigned vm_freed;
static unsigned vm_freed_at;
static struct vmspace *vm_freed_pointer;

void
kern_free(void *pointer)
{
	if (vm_freed_pointer != NULL && pointer == (void *)vm_freed_pointer) {
		vm_freed++;
		vm_freed_at = tick();
		memset(pointer, 0xa5, sizeof(struct vmspace));
	}
}

/* The calls the end of a region makes that these cases do not look at. */
void vmspace_region_index_remove(struct vmspace *vm, struct vm_region *region)
{ (void)vm; (void)region; }
void vmspace_detach_page(struct vm_page *page) { (void)page; }
void vmspace_lock_destroy(struct vmspace *vm) { (void)vm; }
void vmspace_release_detached_region_pages(struct vm_region *region)
{ (void)region; }
void vmspace_region_page_index_free(struct vm_region *region) { (void)region; }
void sysv_shm_region_detached(struct file *file) { (void)file; }
int file_close(struct file *file) { (void)file; return 0; }
void file_exec_snapshot_put(struct file_exec_snapshot *snapshot)
{ (void)snapshot; }
void vm_object_put(struct vm_object *object) { (void)object; }
void vm_device_put(struct vm_device_mapping *mapping) { (void)mapping; }
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* An assertion of the kernel: a case that provokes one says so first. */
static unsigned assert_expected;
static unsigned assert_hits;

void
hal_assert(const char *file, int line, const char *expression)
{
	if (!assert_expected) {
		printf("FAIL unexpected assertion at %s:%d: %s\n", file, line,
		    expression);
		fflush(NULL);
		abort();
	}
	assert_hits++;
}
int vm_phys_take(size_t pages, enum vm_phys_floor floor)
{ (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }

/*
 * Symbols the rest of vmspace.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(hal_space_create);
UNUSED_STUB(hal_space_get_user_range);
UNUSED_STUB(kern_calloc);
UNUSED_STUB(rwlock_init);
UNUSED_STUB(spin_init);
UNUSED_STUB(vm_metadata_init);
UNUSED_STUB(waitq_init);
struct spinlock vm_page_slab_lock;
struct spinlock vm_private_page_slab_lock;
struct vm_page_slab *vm_page_slabs;
struct vm_private_page_slab *vm_private_page_slabs;

/* The hook: what it saw of the space's end, and what it was told. */
static unsigned hook_calls;
static unsigned hook_at;
static void *hook_seen_argument;
static size_t hook_seen_commit;
static unsigned hook_seen_space_destroyed;
static unsigned hook_seen_vm_freed;
static unsigned hook_seen_locks;
static unsigned hook_seen_metadata;

/* What the hook of a space did to the space queued behind it. */
static unsigned steal_found;

static void
hook(void *argument)
{
	hook_calls++;
	hook_at = tick();
	hook_seen_argument = argument;
	hook_seen_commit = commit_returned;
	hook_seen_space_destroyed = space_destroyed;
	hook_seen_vm_freed = vm_freed;
	hook_seen_locks = locks_held_count;
	hook_seen_metadata = metadata_depth;
}

/* Two spaces with two regions each, laid out by hand. */
#define SPACES 4
#define REGION_COMMIT_A 4096U
#define REGION_COMMIT_B 8192U
static struct vmspace spaces[SPACES];
static struct vm_region regions[SPACES][2];
static char hook_arguments[SPACES];

static void
world_init(void)
{
	unsigned index;

	order_counter = 0;
	locks_held_count = 0;
	metadata_depth = 0;
	commit_returned = 0;
	space_destroyed = 0;
	space_destroyed_at = 0;
	vm_freed = 0;
	vm_freed_at = 0;
	vm_freed_pointer = NULL;
	hook_calls = 0;
	hook_at = 0;
	hook_seen_argument = NULL;
	hook_seen_commit = 0;
	hook_seen_space_destroyed = 0;
	hook_seen_vm_freed = 0;
	hook_seen_locks = 0;
	hook_seen_metadata = 0;
	steal_found = 0;
	assert_expected = 0;
	assert_hits = 0;
	vmspace_reap_head = NULL;
	vmspace_reap_tail = NULL;
	vmspace_reap_notify = NULL;
	vmspace_reap_notify_argument = NULL;

	for (index = 0; index < SPACES; index++) {
		memset(&spaces[index], 0, sizeof(spaces[index]));
		memset(&regions[index], 0, sizeof(regions[index]));
		refcount_init(&spaces[index].refs, 1);
		regions[index][0].commit_size = REGION_COMMIT_A;
		regions[index][0].next = &regions[index][1];
		regions[index][1].commit_size = REGION_COMMIT_B;
		spaces[index].regions = &regions[index][0];
	}
}

static unsigned
queue_length(void)
{
	struct vmspace *vm;
	unsigned count;

	count = 0;
	for (vm = vmspace_reap_head; vm != NULL; vm = vm->reap_next)
		count++;
	return count;
}

/* The hook of a synchronous last put runs once, after the end. */
static void
test_put_runs_hook_after_destroy(void)
{
	world_init();
	vm_freed_pointer = &spaces[0];
	vmspace_set_teardown_hook(&spaces[0], hook, &hook_arguments[0]);
	vmspace_put(&spaces[0]);
	CHECK(hook_calls == 1);
	CHECK(hook_seen_argument == &hook_arguments[0]);
	CHECK(hook_seen_commit == REGION_COMMIT_A + REGION_COMMIT_B);
	CHECK(hook_seen_space_destroyed == 1);
	CHECK(hook_seen_vm_freed == 1);
	CHECK(hook_at > space_destroyed_at);
	CHECK(hook_at > vm_freed_at);
	CHECK(hook_seen_locks == 0);
	CHECK(hook_seen_metadata == 0);
	CHECK(locks_held_count == 0);
}

/* A put that is not the last runs no hook. */
static void
test_put_not_last_no_hook(void)
{
	world_init();
	refcount_init(&spaces[0].refs, 2);
	vmspace_set_teardown_hook(&spaces[0], hook, &hook_arguments[0]);
	vmspace_put(&spaces[0]);
	CHECK(hook_calls == 0);
	CHECK(commit_returned == 0);
	vmspace_put_deferred(&spaces[0]);
	CHECK(hook_calls == 0);
	CHECK(queue_length() == 1);
}

/* A space with no hook ends as before. */
static void
test_put_without_hook(void)
{
	world_init();
	vm_freed_pointer = &spaces[0];
	vmspace_put(&spaces[0]);
	CHECK(hook_calls == 0);
	CHECK(commit_returned == REGION_COMMIT_A + REGION_COMMIT_B);
	CHECK(vm_freed == 1);
}

/* A deferred last put queues the space: nothing runs until the reaper. */
static void
test_deferred_put_runs_hook_in_reaper(void)
{
	world_init();
	vm_freed_pointer = &spaces[0];
	vmspace_set_teardown_hook(&spaces[0], hook, &hook_arguments[0]);
	vmspace_put_deferred(&spaces[0]);
	CHECK(hook_calls == 0);
	CHECK(commit_returned == 0);
	CHECK(queue_length() == 1);
	CHECK(vmspace_reap_pending() == 1);
	CHECK(hook_calls == 1);
	CHECK(hook_seen_commit == REGION_COMMIT_A + REGION_COMMIT_B);
	CHECK(hook_seen_vm_freed == 1);
	CHECK(hook_seen_space_destroyed == 1);
	CHECK(hook_seen_locks == 0);
	CHECK(queue_length() == 0);
	CHECK(vmspace_reap_head == NULL && vmspace_reap_tail == NULL);
}

/*
 * What the hook of the first space does in the middle of the reaper's loop:
 * its owner's wait takes the second out, and destroys it there.
 */
static unsigned steal_hook_calls;

static void
steal_hook(void *argument)
{
	steal_hook_calls++;
	if (steal_hook_calls == 1) {
		CHECK(queue_length() == 1);
		(void)argument;
		steal_found = vmspace_reap_owned(hook, &hook_arguments[1]);
	}
}

static void
test_wait_takes_its_space_while_reaper_busy(void)
{
	world_init();
	steal_hook_calls = 0;
	vmspace_set_teardown_hook(&spaces[0], steal_hook, &hook_arguments[2]);
	vmspace_set_teardown_hook(&spaces[1], hook, &hook_arguments[1]);
	vmspace_put_deferred(&spaces[0]);
	vmspace_put_deferred(&spaces[1]);
	CHECK(queue_length() == 2);

	/* The reaper runs the first; during it the owner of the second takes it. */
	CHECK(vmspace_reap_pending() == 1);
	CHECK(steal_found == 1);
	CHECK(steal_hook_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(hook_seen_argument == &hook_arguments[1]);
	CHECK(queue_length() == 0);
	CHECK(commit_returned == 2U * (REGION_COMMIT_A + REGION_COMMIT_B));
}

/* The owner takes its own space out of the middle, the tail and the head. */
static void
test_reap_owned_unlinks(void)
{
	world_init();
	vmspace_set_teardown_hook(&spaces[0], hook, &hook_arguments[0]);
	vmspace_set_teardown_hook(&spaces[1], hook, &hook_arguments[1]);
	vmspace_set_teardown_hook(&spaces[2], hook, &hook_arguments[2]);
	vmspace_put_deferred(&spaces[0]);
	vmspace_put_deferred(&spaces[1]);
	vmspace_put_deferred(&spaces[2]);
	CHECK(queue_length() == 3);

	/* Nothing queued carries this argument. */
	CHECK(vmspace_reap_owned(hook, &hook_arguments[3]) == 0);
	CHECK(hook_calls == 0);
	CHECK(queue_length() == 3);

	/* The middle one goes; the others keep their order. */
	CHECK(vmspace_reap_owned(hook, &hook_arguments[1]) == 1);
	CHECK(hook_calls == 1);
	CHECK(hook_seen_argument == &hook_arguments[1]);
	CHECK(hook_seen_commit == REGION_COMMIT_A + REGION_COMMIT_B);
	CHECK(hook_seen_locks == 0);
	CHECK(vmspace_reap_head == &spaces[0]);
	CHECK(spaces[0].reap_next == &spaces[2]);
	CHECK(vmspace_reap_tail == &spaces[2]);

	/* The space it took no longer points into the queue. */
	CHECK(spaces[1].reap_next == NULL);

	/* The tail goes; a later enqueue appends after the new tail. */
	CHECK(vmspace_reap_owned(hook, &hook_arguments[2]) == 1);
	CHECK(vmspace_reap_tail == &spaces[0]);
	CHECK(spaces[0].reap_next == NULL);
	vmspace_set_teardown_hook(&spaces[3], hook, &hook_arguments[3]);
	vmspace_put_deferred(&spaces[3]);
	CHECK(vmspace_reap_head == &spaces[0]);
	CHECK(spaces[0].reap_next == &spaces[3]);
	CHECK(vmspace_reap_tail == &spaces[3]);

	/* The head goes; the queue's head follows. */
	CHECK(vmspace_reap_owned(hook, &hook_arguments[0]) == 1);
	CHECK(vmspace_reap_head == &spaces[3]);
	CHECK(vmspace_reap_tail == &spaces[3]);

	/* The last one goes; the queue is empty and taken once only. */
	CHECK(vmspace_reap_owned(hook, &hook_arguments[3]) == 1);
	CHECK(vmspace_reap_head == NULL && vmspace_reap_tail == NULL);
	CHECK(vmspace_reap_owned(hook, &hook_arguments[3]) == 0);
	CHECK(hook_calls == 4);
	CHECK(locks_held_count == 0);
}

/* A hook and an argument both have to match. */
static void
test_reap_owned_matches_hook_and_argument(void)
{
	world_init();
	vmspace_set_teardown_hook(&spaces[0], hook, &hook_arguments[0]);
	vmspace_put_deferred(&spaces[0]);
	CHECK(vmspace_reap_owned(steal_hook, &hook_arguments[0]) == 0);
	CHECK(vmspace_reap_owned(hook, &hook_arguments[1]) == 0);
	CHECK(queue_length() == 1);
	CHECK(vmspace_reap_owned(hook, &hook_arguments[0]) == 1);
	CHECK(queue_length() == 0);
}

/* The borrower count rises and falls and reports a borrowed space. */
static void
test_borrow_count(void)
{
	world_init();
	CHECK(!vmspace_is_borrowed(&spaces[0]));
	vmspace_borrow_begin(&spaces[0]);
	CHECK(vmspace_is_borrowed(&spaces[0]));
	vmspace_borrow_begin(&spaces[0]);
	vmspace_borrow_end(&spaces[0]);
	CHECK(vmspace_is_borrowed(&spaces[0]));
	vmspace_borrow_end(&spaces[0]);
	CHECK(!vmspace_is_borrowed(&spaces[0]));

	/* The space the kernel runs in is never lent. */
	vmspace_borrow_begin(&kernel_vmspace);
	CHECK(!vmspace_is_borrowed(&kernel_vmspace));
	vmspace_borrow_end(&kernel_vmspace);
	CHECK(!vmspace_is_borrowed(NULL));
}

/* An end of a borrow that was never begun is caught, and does not wrap. */
static void
test_borrow_end_without_begin(void)
{
	world_init();
	assert_expected = 1;
	vmspace_borrow_end(&spaces[0]);
	CHECK(assert_hits == 1);
	assert_expected = 0;
}

/* A space destroyed while a borrower is still counted is caught. */
static void
test_destroy_with_borrower(void)
{
	world_init();
	vmspace_borrow_begin(&spaces[0]);
	assert_expected = 1;
	vmspace_put(&spaces[0]);
	CHECK(assert_hits == 1);
	assert_expected = 0;

	/* One whose borrowers all ended is not. */
	world_init();
	vmspace_borrow_begin(&spaces[0]);
	vmspace_borrow_end(&spaces[0]);
	vmspace_put(&spaces[0]);
	CHECK(assert_hits == 0);
}

/* The kernel's own space gets no hook and no end. */
static void
test_kernel_space_untouched(void)
{
	world_init();
	vmspace_set_teardown_hook(&kernel_vmspace, hook, &hook_arguments[0]);
	CHECK(kernel_vmspace.teardown_hook == NULL);
	vmspace_put(&kernel_vmspace);
	vmspace_put_deferred(&kernel_vmspace);
	CHECK(hook_calls == 0);
	CHECK(queue_length() == 0);
}

/*
 * A crash is a failed check too: a mutation that reads a freed record or runs
 * a hook twice ends in a signal and not in a CHECK.
 */
static void
crash_handler(int number)
{
	printf("FAIL %s: crashed with signal %d\n", __FILE__, number);
	fflush(NULL);
	_exit(1);
}

int
main(void)
{
	(void)signal(4, crash_handler);		/* SIGILL */
	(void)signal(7, crash_handler);		/* SIGBUS */
	(void)signal(11, crash_handler);	/* SIGSEGV */
	test_put_runs_hook_after_destroy();
	test_put_not_last_no_hook();
	test_put_without_hook();
	test_deferred_put_runs_hook_in_reaper();
	test_wait_takes_its_space_while_reaper_busy();
	test_reap_owned_unlinks();
	test_reap_owned_matches_hook_and_argument();
	test_borrow_count();
	test_borrow_end_without_begin();
	test_destroy_with_borrower();
	test_kernel_space_untouched();
	printf("vmspace-teardown-hook-host-test: PASS\n");
	return 0;
}

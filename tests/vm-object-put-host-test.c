/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the final mapping drop of a VM object on the host.
 *
 * The kernel source src/kern/vm/object.c is included into this file, so
 * vm_object_put() and vm_object_operation_end() run as they are built, over
 * objects this file lays out by hand.  Everything they call outside the file
 * is replaced here by a function that records the call.  The wait for the
 * operations in flight is replaced by one that counts the call and then
 * ends the operation, as the exit of the pinning process would.
 *
 * It checks that the last mapping of a registered file object is dropped
 * without waiting for the operations in flight (a loader's pin lasts as long
 * as its process): a clean object the cache keeps stays registered for the
 * cache, and any other file object stays registered under the release mark
 * until its last operation ends.  That end takes a clean object out of the
 * registry, and the reaper's retire call destroys it; the end of the last
 * operation of an object with something to write back (a dirty page, a
 * failure, a writer handle) queues it for the reaper to write back, and a
 * cached object then loses its mark.  A clean file object that only a full
 * cache holds back asks the cache to evict one entry (outside the registry
 * lock) first.  No object waits: the last mapping of an anonymous object is
 * released at once, with DETACHING and no registry mark, and the end of its
 * last pin frees it together with its commitment.
 *
 * The end of a sync that overlaps the last put runs here as well, through
 * vm_object_sync_inode_end().  It records no failure on a marked object that
 * still has something to write back; the end of that sync's operation queues
 * the object for the reaper instead.  A failure that did happen, a busy
 * page seen while the sync's operation is still counted, and an object
 * without the mark are retained as before.
 *
 * An object that leaves the registry owing a barrier (a page went clean with
 * none after its write) hands that to the next object of the same file, so
 * that the first msync() there still calls the barrier.
 *
 * It counts the walks over an object's pages for a busy one.  An unmapped
 * object with no operation in flight is not walked, and a test kernel, built
 * with KERN_TEST_CHECKPOINTS, walks it to check that nothing is busy and
 * stops when something is.  Build and run it with and without that macro.
 *
 * Whatever the build, freeing an object whose page is busy, under write-back
 * or held stops with hal_fatal; a child process takes that stop.  The child
 * leaves with status 42 only when the message is the one the step expects,
 * so a stop for another reason does not pass for it.
 *
 * Build and run both ways with tests/vm-object-put-host-test.sh.
 *
 * The last line is "vm-object-put-host-test: PASS".
 */

#include "../src/kern/vm/object.c"
#include "../src/kern/vm/vm-lock-table.h"

int printf(const char *, ...);
void abort(void);
int fork(void);
int waitpid(int, int *, int);
void _exit(int);
void *calloc(unsigned long, unsigned long);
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

/* What the stubs saw, and what they are told to report. */
static struct vm_object *wait_object;
static unsigned wait_calls;
static unsigned sync_calls;
static unsigned evict_calls;
static int stub_evict_result;
static int stub_evict_frees_room;
static unsigned freed_objects;
static unsigned freed_pages;
static size_t commit_released;
static unsigned closed_files;
static int stub_dirty;
static unsigned busy_walks;

/*
 * Set in a child process that is meant to stop in hal_fatal: the message it
 * must stop with.  A child that stops with it leaves with FATAL_MATCHED.
 */
static int fatal_expected;
static const char *fatal_message;
#define FATAL_MATCHED	42

/* Whether the pages the stubs report are busy, and what the wait stub does. */
static int stub_busy;
static int wait_ends_operation;

/* What the object looked like when the wait began; -1 when no wait happened. */
static int store_mapped_at_wait;
static int mark_at_wait;

/* The reaper's wakeup, and what the stub write-back and discard did. */
static unsigned retire_notify_calls;
static unsigned record_calls;
static unsigned sync_inode_calls;
static int sync_cleans;
static int sync_runs_end;
static int sync_inode_result;
static struct vm_object *sync_object;
static unsigned discard_inode_calls;

/* The handle a joining mapper passes; zero fields are all the join reads. */
static struct file join_file;

/*
 * The point just after a put released the registry lock: the interrupt state
 * is restored there, and so another CPU's work can run.  A test sets
 * race_object to have the end of the last pin run at that point, as the
 * unpin of another process does.  It runs only once the put has taken the
 * mapping away, so earlier unlocks of the registry are not touched.
 */
static struct vm_object *race_object;
static void race_end_pin(struct vm_object *object);

bool hal_irq_disable(void) { return true; }
void
hal_irq_enable(void)
{
	struct vm_object *object = race_object;

	if (object != NULL && object->mapping_count == 0 &&
	    (object->flags & (VM_OBJECT_DETACHING |
	    VM_OBJECT_RELEASE_ON_IDLE)) != 0) {
		race_object = NULL;
		race_end_pin(object);
	}
}

void
hal_fatal(const char *file, int line, const char *message)
{
	const char *left;
	const char *right;

	if (!fatal_expected)
		printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	else if (fatal_message != NULL) {
		left = message;
		right = fatal_message;
		while (*left != '\0' && *left == *right) {
			left++;
			right++;
		}
		if (*left == *right)
			_exit(FATAL_MATCHED);
	}
	fflush(NULL);
	abort();
}

unsigned long spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{ (void)lock; (void)rank; (void)name; }
void waitq_init(struct wait_queue *queue, const char *name)
{ (void)queue; (void)name; }
uint64_t waitq_sequence(const struct wait_queue *queue)
{ (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }

/* The wait for the last operation: counts, then ends the pin it waited for. */
int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock, uint64_t observed,
    uint64_t deadline, unsigned flags)
{
	(void)queue; (void)lock; (void)observed; (void)deadline; (void)flags;
	wait_calls++;
	if (wait_object != NULL) {
		store_mapped_at_wait = (int)wait_object->store_mapped;
		mark_at_wait = (wait_object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0;
	}
	if (!wait_ends_operation)
		return 0;
	CHECK(wait_object != NULL && wait_object->active_operations != 0);
	wait_object->active_operations--;
	CHECK(!refcount_put(&wait_object->refs));
	return 0;
}

void *kern_calloc(unsigned long count, unsigned long size)
{ return calloc(count, size); }
void kern_free(void *pointer) { freed_objects++; free(pointer); }
int file_close(struct file *file) { (void)file; closed_files++; return 0; }
int vm_commit_reserve(size_t size) { (void)size; return 0; }
void vm_commit_release(size_t size) { commit_released += size; }

int vm_object_has_dirty_pages_locked(struct vm_object *object)
{ (void)object; return stub_dirty; }
int vm_object_has_busy_pages_locked(const struct vm_object *object)
{ (void)object; busy_walks++; return stub_busy; }
int vm_object_has_busy_pages(struct vm_object *object)
{ (void)object; busy_walks++; return stub_busy; }
void vm_object_cache_mark_used_locked(struct vm_object *object)
{ (void)object; }
int vm_object_cache_evict_one(struct mount *mount)
{
	(void)mount;
	evict_calls++;
	if (stub_evict_result && stub_evict_frees_room)
		cache_objects--;
	return stub_evict_result;
}
int
vm_object_sync_range_internal(struct vm_object *object, off_t offset,
    size_t size, int flags, int detaching, int resize_owner,
    off_t resize_target)
{
	(void)object; (void)offset; (void)size; (void)flags;
	(void)detaching; (void)resize_owner; (void)resize_target;
	sync_calls++;
	stub_dirty = 0;
	return 0;
}
void vm_object_record_writeback_error_locked(struct vm_object *object, int error)
{ object->writeback_error = error; record_calls++; }
/*
 * Counts the operation and the reference that a sync takes when it looks the
 * object up (sync_inode_flags does this before it writes anything back).
 */
static void
begin_sync(struct vm_object *object)
{
	CHECK(vm_object_operation_begin(object) == 0);
	refcount_get(&object->refs);
}

/*
 * The reaper's write-back of one inode.  With sync_cleans set it behaves as a
 * successful write-back of sync_object.  Without sync_runs_end the unlink or
 * retain that the real idle branch of the sync does is left out, so that the
 * tests see only what the queue and the second look decide.  With it the
 * stub ends the sync as sync_inode_flags does, through the real
 * vm_object_sync_inode_end(), and leaves the writer handle to it.
 */
int
vm_object_sync_inode_background(struct inode *inode)
{
	(void)inode;
	sync_inode_calls++;
	if (sync_runs_end && sync_object != NULL)
		begin_sync(sync_object);
	if (sync_cleans && sync_object != NULL) {
		stub_dirty = 0;
		sync_object->writeback_error = 0;
		if (!sync_runs_end && sync_object->write_file != NULL) {
			(void)file_close(sync_object->write_file);
			sync_object->write_file = NULL;
		}
	}
	if (sync_runs_end && sync_object != NULL)
		vm_object_sync_inode_end(sync_object, sync_inode_result);
	return sync_inode_result;
}
int vm_object_cache_discard_inode(struct inode *inode)
{ (void)inode; discard_inode_calls++; return 0; }
void vm_object_free_page(struct vm_object_page *page)
{ (void)page; freed_pages++; }
void vm_object_page_index_remove(struct vm_object *object,
    struct vm_object_page *page)
{
	/* The pages a test lays out form a list of one, so the root is the page. */
	if (object->page_index == page)
		object->page_index = NULL;
}
void vm_object_page_dirty_unlink(struct vm_object_page *page) { (void)page; }

/* The calls only the lookup and creation paths make. */
static struct inode *vm_inode_result;
static unsigned open_calls;
struct inode *file_vm_inode(struct file *file) { (void)file; return vm_inode_result; }
int backing_mutation_begin_inode(struct inode *inode,
    struct backing_mutation_guard *guard)
{ (void)inode; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard)
{ (void)guard; }
int file_access_writable(int flags) { (void)flags; return 0; }
int file_open_resolved(const struct path *resolved, int flags,
    struct file **result)
{ (void)resolved; (void)flags; (void)result; open_calls++; return 0; }
int file_open_resolved_class(const struct path *resolved, int flags,
    struct file **result, int privileged)
{ (void)privileged; return file_open_resolved(resolved, flags, result); }
void file_ref(struct file *file) { (void)file; }
void inode_ref(struct inode *inode) { (void)inode; }
void inode_release(struct inode *inode) { (void)inode; }
int backing_claim_inode_matches(const struct backing_claim *claim,
    struct inode *inode, int *matches)
{ (void)claim; (void)inode; (void)matches; return 0; }
void vm_object_initialize_eof_locked(struct vm_object *object,
    struct inode *inode) { (void)object; (void)inode; }

/* A registered file object: the registry's reference, a mapping, a pin. */
#define FILE_TAG ((struct file *)0x1000)
#define WRITE_TAG ((struct file *)0x2000)

static struct inode inodes[8];
static unsigned inode_next;

/* A filesystem that keeps its files' data in memory, and one that does not. */
static struct filesystem_type memory_type;
static struct filesystem_type disk_type;
static struct mount memory_mount;
static struct mount disk_mount;

static struct vm_object *
make_object(unsigned flags, int pinned)
{
	struct vm_object *object;
	struct inode *inode;
	unsigned bucket;

	inode = &inodes[inode_next++];
	object = calloc(1, sizeof(*object));
	CHECK(object != NULL);
	object->flags = flags;
	object->inode = inode;
	object->mapping_count = 1;
	object->refs.value = 1;
	if ((flags & VM_OBJECT_ANONYMOUS) == 0) {
		object->file = FILE_TAG;
		object->flags |= VM_OBJECT_REGISTERED;
		object->next = shared_objects;
		if (shared_objects != NULL)
			shared_objects->previous = object;
		shared_objects = object;
		bucket = vm_object_hash_index(inode);
		object->hash_next = object_hash[bucket];
		object_hash[bucket] = object;
		object_count++;
		if ((flags & VM_OBJECT_CACHE_REFERENCE) != 0)
			cache_objects++;
		/* The registry's reference, and the mapping's. */
		object->refs.value = 2;
	}
	object->store_mapped = 1;
	if (pinned) {
		object->active_operations = 1;
		object->refs.value++;
	}
	wait_object = object;
	return object;
}

/*
 * An anonymous object: the mapping's reference, a mapping, and with pinned
 * set one pin and its reference.  It has no inode, file or registry entry.
 */
static struct vm_object *
make_anonymous(int pinned)
{
	struct vm_object *object;

	object = calloc(1, sizeof(*object));
	CHECK(object != NULL);
	object->flags = VM_OBJECT_ANONYMOUS;
	object->mapping_count = 1;
	object->refs.value = 1;
	object->store_mapped = 1;
	object->commit_size = 4 * PAGE_SIZE;
	if (pinned) {
		object->active_operations = 1;
		object->refs.value++;
	}
	wait_object = object;
	return object;
}

static void count_retire_notify(void *argument);

static void
reset(void)
{
	wait_calls = 0;
	sync_calls = 0;
	evict_calls = 0;
	stub_evict_result = 0;
	stub_evict_frees_room = 0;
	freed_objects = 0;
	freed_pages = 0;
	commit_released = 0;
	closed_files = 0;
	stub_dirty = 0;
	stub_busy = 0;
	busy_walks = 0;
	wait_ends_operation = 1;
	store_mapped_at_wait = -1;
	mark_at_wait = -1;
	sync_inode_calls = 0;
	sync_cleans = 0;
	sync_runs_end = 0;
	sync_inode_result = 0;
	sync_object = NULL;
	discard_inode_calls = 0;
	retire_notify_calls = 0;
	record_calls = 0;
	object_retire_list = NULL;
	object_sync_list = NULL;
	vm_object_set_retire_notify(count_retire_notify, NULL);
	wait_object = NULL;
	inode_next = 0;
	for (unsigned index = 0; index < 8; index++)
		inodes[index] = (struct inode){ 0 };
	vm_inode_result = NULL;
	open_calls = 0;
	memory_type.fs_flags = FILESYSTEM_MEMORY_DATA;
	disk_type.fs_flags = 0;
	memory_mount.m_type = &memory_type;
	disk_mount.m_type = &disk_type;
	shared_objects = NULL;
	object_count = 0;
	cache_objects = 0;
	for (unsigned index = 0; index < VM_OBJECT_HASH_BUCKETS; index++)
		object_hash[index] = NULL;
}

/* Ends the pin that make_object() counted, as the end of a syscall's pin does. */
static void
end_pin(struct vm_object *object)
{
	vm_object_operation_end(object);
	if (refcount_put(&object->refs))
		vm_object_destroy(object);
}

static void race_end_pin(struct vm_object *object) { end_pin(object); }

/* Adds a second pin to an object: one more operation and its reference. */
static void
pin_more(struct vm_object *object)
{
	object->active_operations++;
	object->refs.value++;
}

/* The reaper's wakeup stub: counts the notifications. */
static void
count_retire_notify(void *argument)
{
	(void)argument;
	retire_notify_calls++;
}

/* Makes the object's inode a file that has lost its last name. */
static void
make_unnamed(struct vm_object *object)
{
	object->inode->i_flags |= INODE_DEAD;
}

/* 1: a clean cached file object lets its last mapping go without waiting. */
static void
test_clean_file_does_not_wait(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK(object->store_mapped == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK(object->active_operations == 1);
	CHECK(refcount_load(&object->refs) == 2);
	CHECK(freed_objects == 0 && sync_calls == 0);

	/* 4: the last operation ends; the cache can retire the idle object. */
	vm_object_operation_end(object);
	CHECK(!refcount_put(&object->refs));
	CHECK(refcount_load(&object->refs) == 1);
	CHECK(object->active_operations == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(freed_objects == 0);
	CHECK(vm_object_can_destroy(object));
	CHECK(vm_object_unlink_locked(object) == 1);
	CHECK(shared_objects == NULL && object_count == 0 && cache_objects == 0);
	CHECK(refcount_put(&object->refs));
	vm_object_destroy(object);
	CHECK(freed_objects == 1);
}

/* 1b: an object the cache has no hold on is admitted by the early drop. */
static void
test_clean_file_gets_cache_hold(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK(cache_objects == 1);
	CHECK(refcount_load(&object->refs) == 2);
}

/*
 * 2: an object with something to write back is released as well; the end of
 * its last operation queues it, and the reaper's write-back lets the cache
 * keep it unmarked.
 */
static void
test_writeback_work_released_with_cache(void)
{
	struct vm_object *object;
	int kind;

	/* A dirty page, a recorded failure, and a writer handle. */
	for (kind = 0; kind < 3; kind++) {
		reset();
		object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
		if (kind == 0)
			stub_dirty = 1;
		else if (kind == 1)
			object->writeback_error = 5;
		else
			object->write_file = WRITE_TAG;
		vm_object_put(object);
		CHECK(wait_calls == 0);
		CHECK(sync_calls == 0);
		CHECK(object->mapping_count == 0);
		CHECK(object->store_mapped == 0);
		CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
		CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
		CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);

		/* The last operation ends: the object is queued for the reaper. */
		end_pin(object);
		CHECK(freed_objects == 0);
		CHECK(retire_notify_calls == 1);
		CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
		CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
		CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
		CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
		CHECK(refcount_load(&object->refs) == 2);

		/* The write-back succeeds: the cache keeps the object, and the mark is spent. */
		sync_cleans = 1;
		sync_object = object;
		CHECK(vm_object_retire_pending() == 1);
		CHECK(sync_inode_calls == 1);
		CHECK(discard_inode_calls == 0);
		CHECK(retire_notify_calls == 1);
		CHECK(freed_objects == 0);
		CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
		CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
		CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
		CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
		CHECK(refcount_load(&object->refs) == 1);
		if (kind == 1)
			CHECK(object->writeback_error == 0);
		if (kind == 2) {
			CHECK(object->write_file == NULL);
			CHECK(closed_files == 1);
		}
	}
}

/* N1: the last put of an anonymous object leaves its pin and does not wait. */
static void
test_anonymous_basic(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(sync_calls == 0);
	CHECK(freed_objects == 0);
	CHECK(commit_released == 0);
	CHECK(retire_notify_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK(object->store_mapped == 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(object->active_operations == 1);
	CHECK(refcount_load(&object->refs) == 1);

	/* The end of the pin frees the object and gives the commitment back. */
	end_pin(object);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
	CHECK(closed_files == 0);
	CHECK(retire_notify_calls == 0);
	CHECK(vm_object_retire_pending() == 0);
}

/* N2: with two pins the object is freed by the end of the second one. */
static void
test_anonymous_two_pins(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	pin_more(object);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(refcount_load(&object->refs) == 2);

	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(commit_released == 0);

	end_pin(object);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
}

/* N3: a put that is not the last mapping leaves the object alone. */
static void
test_anonymous_not_last_mapping(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	object->mapping_count = 2;
	object->refs.value++;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 1);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK(object->store_mapped == 1);
	CHECK(refcount_load(&object->refs) == 2);

	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) != 0);
	CHECK(refcount_load(&object->refs) == 1);

	end_pin(object);
	CHECK(freed_objects == 1);
}

/* N4: an idle anonymous object is torn down by its put, as before. */
static void
test_anonymous_idle_teardown(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(0);
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(sync_calls == 1);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
}

/* N5: an object whose last mapping went takes no new operation. */
static void
test_anonymous_refuses_operation(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	vm_object_put(object);
	CHECK(vm_object_operation_begin(object) == EBUSY);
	CHECK(object->active_operations == 1);
	end_pin(object);
	CHECK(freed_objects == 1);
}

/* N6: an anonymous object that looks like a cached file object takes no file path. */
static void
test_anonymous_file_shaped(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	object->flags |= VM_OBJECT_REGISTERED | VM_OBJECT_CACHE_REFERENCE;
	object->file = FILE_TAG;
	cache_objects = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK(cache_objects == 1);
	CHECK(object->mapping_count == 0);

	/* A made-up object: it is not ended, only dropped. */
	free(object);
}

/* N7: the two halves of an operation end free the object the same way. */
static void
test_anonymous_end_locked_and_finish(void)
{
	struct vm_object *object;
	unsigned ended;
	bool enabled;

	reset();
	object = make_anonymous(1);
	vm_object_put(object);

	enabled = vm_object_registry_lock();
	ended = vm_object_operation_end_locked(object);
	vm_object_registry_unlock(enabled);
	CHECK(ended == VM_OBJECT_END_IDLE);
	CHECK(freed_objects == 0);

	vm_object_operation_end_finish(object, ended);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 1);
	CHECK(retire_notify_calls == 0);

	/* The pin's own reference is the last one. */
	CHECK(refcount_put(&object->refs));
	vm_object_destroy(object);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
	CHECK(retire_notify_calls == 0);
}

/*
 * N8: the end of the last pin on another CPU, right after the put released
 * the registry lock, must not make the mapping's reference the last one.
 * The put drops it under the lock, while the pin's reference still stands.
 */
static void
test_race_unpin_after_unlock_anonymous(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(1);
	race_object = object;
	vm_object_put(object);
	CHECK(race_object == NULL);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
}

/* N8: the same for a marked file object that the cache cannot take. */
static void
test_race_unpin_after_unlock_file(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	race_object = object;
	vm_object_put(object);
	CHECK(race_object == NULL);
	CHECK(wait_calls == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
}

/*
 * A clean file object the cache cannot take is released early and marked;
 * the end of its last operation retires it to the reaper.
 */
static void
test_cache_refused_released_on_idle(void)
{
	struct vm_object *object;

	/* (i) The cache is full and nothing can be evicted. */
	reset();
	object = make_object(0, 1);
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(cache_objects == VM_OBJECT_CACHE_OBJECTS);
	CHECK(freed_objects == 0);
	end_pin(object);
	CHECK(object_count == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(cache_objects == VM_OBJECT_CACHE_OBJECTS);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);

	/* (ii) An unlinked file is not kept by the cache either. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/* Without an operation in flight the ordinary final drop is unchanged. */
static void
test_idle_object_unchanged(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
}

/* 5: an object of a file whose data the filesystem keeps in memory is not kept as an optional cache. */
static void
test_memory_data_not_cached(void)
{
	struct vm_object *object;

	/* The last mapping goes: no cache hold, the object is torn down. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &memory_mount;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK(cache_objects == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(freed_objects == 0);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);

	/* A full cache is not asked to make room for it. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &memory_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	vm_object_put(object);
	CHECK(evict_calls == 0);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);

	/* The same object that already holds the cache hold is released without the quiet path. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	object->inode->i_mount = &memory_mount;
	vm_object_put(object);
	CHECK(object->mapping_count == 0);
}

/* 6: a file of a filesystem that keeps its data elsewhere is still kept. */
static void
test_disk_file_still_cached(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK(cache_objects == 1);

	/* The full cache is asked to make room for it. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	vm_object_put(object);
	CHECK(evict_calls == 1);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
}

/* 7: the cacheable test, and the optional admission it refuses. */
static void
test_cacheable_and_admission(void)
{
	struct vm_object *object;
	struct inode *inode;
	int error;

	reset();
	inode = &inodes[0];
	CHECK(vm_object_inode_cacheable(NULL) == 1);
	CHECK(vm_object_inode_cacheable(inode) == 1);
	inode->i_mount = &disk_mount;
	CHECK(vm_object_inode_cacheable(inode) == 1);
	inode->i_mount = &memory_mount;
	CHECK(vm_object_inode_cacheable(inode) == 0);
	inode->i_mount = &disk_mount;
	inode->i_flags |= INODE_DEAD;
	CHECK(vm_object_inode_cacheable(inode) == 0);

	/* An optional cache object of such a file is refused before anything is opened. */
	reset();
	inode = &inodes[0];
	inode->i_mount = &memory_mount;
	vm_inode_result = inode;
	object = NULL;
	error = vm_object_get_shared_internal(FILE_TAG, &object, 1);
	CHECK(error == EOPNOTSUPP);
	CHECK(object == NULL);
	CHECK(open_calls == 0);
	CHECK(object_count == 0 && cache_objects == 0);
}

/*
 * 8: a clean object the full cache would not keep asks the cache for room
 * first, and then drops its last mapping without waiting.
 */
static void
test_full_cache_makes_room(void)
{
	struct vm_object *object;

	/* (a) The eviction succeeds: no wait, the object is kept. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	stub_evict_frees_room = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 1);
	CHECK(object->mapping_count == 0);
	CHECK(object->store_mapped == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK(cache_objects == VM_OBJECT_CACHE_OBJECTS);
	CHECK(object->active_operations == 1);
	CHECK(refcount_load(&object->refs) == 2);
	CHECK(freed_objects == 0 && sync_calls == 0);

	/* (b) Nothing can be evicted: the mapping is released with the mark. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(freed_objects == 0);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);

	/* A success that frees no room is tried twice, then the mark is used. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == VM_OBJECT_PUT_ROOM_ATTEMPTS);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/* 9: (c) an object with writeback work, or one the cache never keeps, evicts nothing before it is released. */
static void
test_no_room_asked_when_not_keepable(void)
{
	struct vm_object *object;

	/* A dirty page. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	stub_evict_frees_room = 1;
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	/* A writer handle. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	stub_evict_frees_room = 1;
	object->write_file = WRITE_TAG;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	/* An unlinked file. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &disk_mount;
	object->inode->i_flags |= INODE_DEAD;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	stub_evict_frees_room = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	/* A file whose data the filesystem keeps in memory. */
	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &memory_mount;
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	stub_evict_result = 1;
	stub_evict_frees_room = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
}

/* R1: the basic early release: marked, retired at the last operation's end, destroyed by the reaper. */
static void
test_early_release_basic(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK(freed_objects == 0);
	CHECK(closed_files == 0);
	CHECK(object_count == 1);
	CHECK(object->mapping_count == 0);
	CHECK(object->store_mapped == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) == 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) == 0);
	CHECK(object->active_operations == 1);
	CHECK(refcount_load(&object->refs) == 2);

	/* The last operation ends: the object leaves the registry; the destroy is only queued. */
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(closed_files == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(object_count == 0);
	CHECK(shared_objects == NULL);
	CHECK((object->flags & VM_OBJECT_REGISTERED) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) != 0);

	/* The reaper destroys it. */
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(cache_objects == 0);
	CHECK(vm_object_retire_pending() == 0);
}

/* R2: with two pins the object stays until the second one ends. */
static void
test_early_release_two_pins(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	pin_more(object);
	vm_object_put(object);

	/* The first pin ends: the object stays registered. */
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(object_count == 1);
	CHECK(retire_notify_calls == 0);

	/* The second pin ends: the object leaves the registry. */
	end_pin(object);
	CHECK(object_count == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/* R3: a mapper that joins a marked object clears the mark. */
static void
test_early_release_join(void)
{
	struct vm_object *object;
	struct vm_object *result;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	/* Joins the marked object as a new mapping. */
	vm_inode_result = object->inode;
	result = NULL;
	CHECK(vm_object_get_shared_internal(&join_file, &result, 0) == 0);
	CHECK(result == object);
	CHECK(object->mapping_count == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK(refcount_load(&object->refs) == 3);

	/* The pin ends: the object, now mapped again, stays registered. */
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The new mapping's put is the ordinary final drop, with no wait. */
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(freed_objects == 1);
	CHECK(retire_notify_calls == 0);
}

/* R4: an object with something to write back is released as well, and left to the reaper. */
static void
test_writeback_released_marked(void)
{
	struct vm_object *object;

	/* A dirty page: queued at the end of the last operation, then retired. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(sync_calls == 0);
	CHECK(store_mapped_at_wait == -1);
	CHECK(object->store_mapped == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 2);
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);

	/* A recorded failure: the write-back keeps it, and it is not queued again. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	object->writeback_error = 5;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	object->flags |= VM_OBJECT_RETAINED_WRITEBACK;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(object->writeback_error == 5);
	CHECK(refcount_load(&object->refs) == 1);

	/* A writer handle alone: the object is clean, so it leaves and the reaper closes the handle. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	object->write_file = WRITE_TAG;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(object->write_file == WRITE_TAG);
	CHECK(closed_files == 0);
	end_pin(object);
	CHECK(object_count == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) != 0);
	CHECK(freed_objects == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(closed_files == 2);
	CHECK(freed_objects == 1);
}

/* R5: a marked object that fell dirty is queued for the reaper's write-back, and queued again while dirty. */
static void
test_idle_dirty_queued(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	/* The last operation ends with a dirty page: the object is queued. */
	stub_dirty = 1;
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(object_count == 1);
	CHECK(sync_inode_calls == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* Another operation's end while queued does nothing: no second entry. */
	CHECK(vm_object_operation_begin(object) == 0);
	vm_object_operation_end(object);
	CHECK(retire_notify_calls == 1);
	CHECK(refcount_load(&object->refs) == 2);

	/* The write-back changes nothing: the second look queues it again. */
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(discard_inode_calls == 1);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 0);
	CHECK(object_count == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The write-back succeeds: the object leaves the registry and is destroyed. */
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 2);
	CHECK(retire_notify_calls == 3);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(vm_object_retire_pending() == 0);
}

/*
 * R5b: the end of the last operation of a marked object does not look for a
 * busy page, as an object with no operation has none, and retires it.
 */
static void
test_idle_end_clean_retired(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(object_count == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);

	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(sync_inode_calls == 0);
}

/* R6: an object without the mark is not taken out of the registry. */
static void
test_unmarked_stays(void)
{
	struct vm_object *object;

	/* A cache-held object. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	vm_object_put(object);
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK(object_count == 1);
	CHECK(freed_objects == 0);

	/* A retained object. */
	reset();
	object = make_object(VM_OBJECT_RETAINED_WRITEBACK, 1);
	object->mapping_count = 0;
	object->refs.value--;
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK(object_count == 1);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/* R7: any unlink of a marked object clears the mark. */
static void
test_unlink_clears_mark(void)
{
	struct vm_object *object;
	bool enabled;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	enabled = vm_object_registry_lock();
	CHECK(vm_object_unlink_locked(object) == 1);
	vm_object_registry_unlock(enabled);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) == 0);
	CHECK(!refcount_put(&object->refs));

	/* The pin's end destroys it directly: it was not retired by the helper. */
	end_pin(object);
	CHECK(freed_objects == 1);
	CHECK(retire_notify_calls == 0);
}

/* R8: a registry waiter does not hold the object in the registry. */
static void
test_waiter_does_not_hold(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	object->registry_waiters = 1;
	object->refs.value++;
	vm_object_put(object);
	end_pin(object);
	CHECK(object_count == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) != 0);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 1);

	/* The waiter's last put hands the destruction to the reaper. */
	wait_ends_operation = 0;
	CHECK(vm_object_wait_registry_transition(object, 0) == 0);
	CHECK(wait_calls == 1);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/* R9: the locked end and its finish step, as a content transaction calls them. */
static void
test_end_locked_and_finish(void)
{
	struct vm_object *object;
	unsigned first;
	unsigned second;
	bool enabled;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	pin_more(object);
	vm_object_put(object);

	/* An end that is not the last owes nothing. */
	enabled = vm_object_registry_lock();
	first = vm_object_operation_end_locked(object);
	vm_object_registry_unlock(enabled);
	CHECK(first == 0);
	CHECK(object->active_operations == 1);
	vm_object_operation_end_finish(object, first);
	CHECK(refcount_load(&object->refs) == 3);

	/* The last end retires the object and owes the finish step. */
	enabled = vm_object_registry_lock();
	second = vm_object_operation_end_locked(object);
	vm_object_registry_unlock(enabled);
	CHECK(second == (VM_OBJECT_END_IDLE | VM_OBJECT_END_UNLINKED));
	CHECK(object_count == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) != 0);
	CHECK(refcount_load(&object->refs) == 4);
	vm_object_operation_end_finish(object, second);
	CHECK(refcount_load(&object->refs) == 2);
	CHECK(retire_notify_calls == 0);

	/* The two pins' references go; the last one hands the destruction to the reaper. */
	CHECK(!refcount_put(&object->refs));
	CHECK(refcount_put(&object->refs));
	vm_object_destroy(object);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/* R10: work queued before the reaper registers its wakeup is announced at registration. */
static void
test_notify_registered_late(void)
{
	struct vm_object *object;

	/* A retired object waiting to be destroyed. */
	reset();
	vm_object_set_retire_notify(NULL, NULL);
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	end_pin(object);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	vm_object_set_retire_notify(count_retire_notify, NULL);
	CHECK(retire_notify_calls == 1);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);

	/* An object queued for write-back. */
	reset();
	vm_object_set_retire_notify(NULL, NULL);
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	stub_dirty = 1;
	end_pin(object);
	CHECK(retire_notify_calls == 0);
	vm_object_set_retire_notify(count_retire_notify, NULL);
	CHECK(retire_notify_calls == 1);
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 1);
	CHECK(freed_objects == 1);
}

/* R11: an object that becomes clean while queued is retired by the second look. */
static void
test_queued_then_clean(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	stub_dirty = 1;
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* An operation ends while the object is queued and clean: the helper leaves it to the reaper. */
	stub_dirty = 0;
	CHECK(vm_object_operation_begin(object) == 0);
	vm_object_operation_end(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(object_count == 1);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The reaper's second look retires it, and the same call destroys it. */
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(object_count == 0);
	CHECK(vm_object_retire_pending() == 0);
}

/* R12: an object whose write-back failed is not queued again. */
static void
test_retained_not_queued(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);

	object->writeback_error = 5;
	object->flags |= VM_OBJECT_RETAINED_WRITEBACK;
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 0);
	CHECK(object_count == 1);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/* R14: a cached object whose write-back failed is not queued, and its mark is spent. */
static void
test_retained_cached_spends_mark(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	object->writeback_error = 5;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	object->flags |= VM_OBJECT_RETAINED_WRITEBACK;
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 0);
	CHECK(object_count == 1);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/* R15: a put that is not the last mapping changes nothing about the release state. */
static void
test_not_last_mapping_not_released(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	object->mapping_count = 2;
	object->refs.value++;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(evict_calls == 0);
	CHECK(object->mapping_count == 1);
	CHECK(object->store_mapped == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(object->active_operations == 1);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 3);
}

/* R13: a mapper joins an object that is queued for the reaper: it stays, mapped and unmarked. */
static void
test_join_while_queued(void)
{
	struct vm_object *object;
	struct vm_object *result;

	reset();
	object = make_object(0, 1);
	object->inode->i_mount = &memory_mount;
	vm_object_put(object);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	/* The last operation ends with a dirty page: the object is queued. */
	stub_dirty = 1;
	end_pin(object);
	CHECK(freed_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* A mapper joins it while it waits in the queue. */
	vm_inode_result = object->inode;
	result = NULL;
	CHECK(vm_object_get_shared_internal(&join_file, &result, 0) == 0);
	CHECK(result == object);
	CHECK(object->mapping_count == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 3);

	/* The reaper writes it back and leaves it to its new mapper. */
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(discard_inode_calls == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(object_count == 1);
	CHECK(object->mapping_count == 1);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 2);
}

/* R13b: the removed file's storage is freed only after a write-back that did not fail. */
static void
test_discard_after_clean_sync(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	stub_dirty = 1;
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);

	/* The write-back fails: the object is queued again, and nothing is discarded. */
	sync_inode_result = 5;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(discard_inode_calls == 0);
	CHECK(retire_notify_calls == 2);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(freed_objects == 0);

	/* It succeeds: the object is destroyed and the storage freed. */
	sync_inode_result = 0;
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 2);
	CHECK(discard_inode_calls == 1);
	CHECK(freed_objects == 1);
}

/* R16: the second look does not call the helper while an operation is still running. */
static void
test_retire_skips_running_operation(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	stub_dirty = 1;
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* An operation began while the object was queued: the look leaves it. */
	CHECK(vm_object_operation_begin(object) == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 1);

	/* That operation's end queues it again. */
	vm_object_operation_end(object);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
}

/* R17: a sync that overlaps the last put leaves a dirty marked object to its operation's end. */
static void
test_sync_overlap_queues_dirty(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	make_unnamed(object);
	begin_sync(object);
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(object->mapping_count == 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The sync found nothing it could fail on: no failure is recorded. */
	vm_object_sync_inode_end(object, 0);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(object->writeback_error == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The reaper writes it back and the object is destroyed. */
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 2);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
}

/* R17b: the same with a cache reference and a writer handle; the reaper's sync closes the handle. */
static void
test_sync_overlap_queues_cached_writer(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->write_file = WRITE_TAG;
	begin_sync(object);
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);

	vm_object_sync_inode_end(object, 0);
	CHECK(retire_notify_calls == 1);
	CHECK(closed_files == 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK(object->writeback_error == 0);
	CHECK(object->write_file == WRITE_TAG);

	/* The reaper's sync runs the real end: it recovers the handle and closes it. */
	sync_runs_end = 1;
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 1);
	CHECK(closed_files == 1);
	CHECK(discard_inode_calls == 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(object->write_file == NULL);
	CHECK(refcount_load(&object->refs) == 1);
}

/* R18: the reaper's own sync ends while the object is dirty again: it is queued once more, then retired. */
static void
test_reaper_sync_still_dirty(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	stub_dirty = 1;
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	sync_runs_end = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 0);
	CHECK(object->writeback_error == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* It is clean now: the sync's end unlinks it and the queue's put destroys it. */
	sync_cleans = 1;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 2);
	CHECK(retire_notify_calls == 2);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(object_count == 0);
	CHECK(vm_object_retire_pending() == 0);
}

/* R19: a marked object that is busy at the sync's end is retained, and no failure is recorded. */
static void
test_sync_overlap_busy(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	make_unnamed(object);
	begin_sync(object);
	stub_dirty = 1;
	vm_object_put(object);
	stub_busy = 1;
	vm_object_sync_inode_end(object, 0);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	CHECK(object->writeback_error == 0);
	CHECK(record_calls == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/*
 * R20: the end of the last operation of an object with something to write
 * back does not look for a busy page: a writer handle alone retires it, and
 * a dirty page queues it for the reaper.
 */
static void
test_idle_end_with_work(void)
{
	struct vm_object *object;

	/* (a) A writer handle and clean pages: retired, and the retire closes the handle. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	object->write_file = WRITE_TAG;
	vm_object_put(object);
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK(closed_files == 0);
	CHECK(freed_objects == 0);
	CHECK(object_count == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 2);

	/* (b) A dirty page: queued as well. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	stub_dirty = 1;
	vm_object_put(object);
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK(refcount_load(&object->refs) == 2);
}

/* R21: a failure that did happen is still recorded on a marked object. */
static void
test_sync_overlap_real_failure(void)
{
	struct vm_object *object;
	int errors[2];
	int index;

	errors[0] = EIO;
	errors[1] = ENOSPC;
	for (index = 0; index < 2; index++) {
		reset();
		object = make_object(0, 0);
		make_unnamed(object);
		begin_sync(object);
		stub_dirty = 1;
		vm_object_put(object);
		vm_object_sync_inode_end(object, errors[index]);
		CHECK(retire_notify_calls == 0);
		CHECK(freed_objects == 0);
		CHECK(object->writeback_error == errors[index]);
		CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
		CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
		CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
		CHECK(refcount_load(&object->refs) == 1);
	}
}

/*
 * R21a: a sync whose failure nobody is told of keeps the object for another
 * pass as a failed one, and records nothing.
 */
static void
test_sync_unrecorded_failure(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	make_unnamed(object);
	begin_sync(object);
	stub_dirty = 1;
	vm_object_put(object);
	vm_object_sync_inode_end_unrecorded(object, ENOMEM);
	CHECK(freed_objects == 0);
	CHECK(object->writeback_error == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/*
 * R22: an object without the mark that a writer dirtied again before the end
 * of a successful sync is retained without a failure, and the next sync that
 * leaves it clean takes it out.
 */
static void
test_sync_unmarked_retained(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	object->mapping_count = 0;
	object->refs.value--;
	begin_sync(object);
	stub_dirty = 1;
	vm_object_sync_inode_end(object, 0);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	CHECK(object->writeback_error == 0);
	CHECK(record_calls == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 1);

	/* The next sync leaves it clean: it goes, still without a failure. */
	begin_sync(object);
	stub_dirty = 0;
	vm_object_sync_inode_end(object, 0);
	CHECK(freed_objects == 1);
	CHECK(object_count == 0);
	CHECK(record_calls == 0);
}

/* R22b: the same with a cache reference: the flag goes with the next clean sync, and the object stays. */
static void
test_sync_cached_retained(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->mapping_count = 0;
	object->refs.value--;
	begin_sync(object);
	stub_dirty = 1;
	vm_object_sync_inode_end(object, 0);
	CHECK(object->writeback_error == 0);
	CHECK(record_calls == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);

	begin_sync(object);
	stub_dirty = 0;
	vm_object_sync_inode_end(object, 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(freed_objects == 0);
	CHECK(refcount_load(&object->refs) == 1);
}

/*
 * R22c: a failure that did happen is recorded once on an object without the
 * mark, and a later sync that succeeds but leaves the object dirty neither
 * loses it nor records it again.
 */
static void
test_sync_real_failure_kept(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->mapping_count = 0;
	object->refs.value--;
	begin_sync(object);
	stub_dirty = 1;
	vm_object_sync_inode_end(object, EIO);
	CHECK(object->writeback_error == EIO);
	CHECK(record_calls == 1);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);

	begin_sync(object);
	vm_object_sync_inode_end(object, 0);
	CHECK(object->writeback_error == EIO);
	CHECK(record_calls == 1);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
}

/* R23: the other branches of the end of a sync keep their behaviour after the move. */
static void
test_sync_end_branches(void)
{
	struct vm_object *object;

	/* (a) A clean unnamed object leaves the registry and the sync's put destroys it. */
	reset();
	object = make_object(0, 0);
	make_unnamed(object);
	begin_sync(object);
	vm_object_put(object);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	vm_object_sync_inode_end(object, 0);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(retire_notify_calls == 0);
	CHECK(object_count == 0);

	/* (b) A cached object gives up its writer handle, which is closed. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->write_file = WRITE_TAG;
	begin_sync(object);
	vm_object_put(object);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	vm_object_sync_inode_end(object, 0);
	CHECK(closed_files == 1);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(object->write_file == NULL);
	CHECK(refcount_load(&object->refs) == 1);

	/* (c) A resolved failure on a cached object is retired. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE | VM_OBJECT_RETAINED_WRITEBACK, 0);
	object->mapping_count = 0;
	object->refs.value--;
	begin_sync(object);
	vm_object_sync_inode_end(object, 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 1);

	/* (d) Another operation is running: the sync's end leaves the object to it. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	begin_sync(object);
	vm_object_put(object);
	vm_object_sync_inode_end(object, 0);
	CHECK(object_count == 1);
	CHECK(retire_notify_calls == 0);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(object->active_operations == 1);
	end_pin(object);
	CHECK(object_count == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
}

/*
 * The walks for a busy page: an object with no operation in flight is not
 * walked, except by a test kernel, which walks it to check the rule.
 */
#ifdef KERN_TEST_CHECKPOINTS
#define CHECK_IDLE_WALKS()	CHECK(busy_walks > 0)
#else
#define CHECK_IDLE_WALKS()	CHECK(busy_walks == 0)
#endif

/* B1: the last put of a clean file object that the cache keeps walks no page. */
static void
test_idle_put_cached_no_walk(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	object->inode->i_mount = &disk_mount;
	vm_object_put(object);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK((object->flags & VM_OBJECT_DETACHING) == 0);
	CHECK(freed_objects == 0 && sync_calls == 0);
	CHECK_IDLE_WALKS();

	/* The object that already holds the cache hold. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	vm_object_put(object);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK_IDLE_WALKS();
}

/* B2: the last put of a clean file object that the cache refuses walks no page. */
static void
test_idle_put_unlinked_no_walk(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 0);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(freed_objects == 1);
	CHECK(object_count == 0);
	CHECK(sync_calls == 0);
	CHECK_IDLE_WALKS();
}

/* B3: the last put of an anonymous object walks no page. */
static void
test_idle_put_anonymous_no_walk(void)
{
	struct vm_object *object;

	reset();
	object = make_anonymous(0);
	vm_object_put(object);
	CHECK(freed_objects == 1);
	CHECK(commit_released == 4 * PAGE_SIZE);
	CHECK(sync_calls == 0);
	CHECK_IDLE_WALKS();
}

/* B4: the end of the last operation of a marked object walks no page. */
static void
test_idle_end_no_walk(void)
{
	struct vm_object *object;

	/* A clean one is retired. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(busy_walks == 0);
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK_IDLE_WALKS();

	/* One with a dirty page is queued. */
	reset();
	object = make_object(0, 1);
	make_unnamed(object);
	stub_dirty = 1;
	vm_object_put(object);
	end_pin(object);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK_IDLE_WALKS();
}

/* B5: an object with an operation in flight is still walked for a busy page. */
static void
test_operation_walked(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	object->mapping_count = 0;
	CHECK(vm_object_can_destroy(object) == 1);
	CHECK(busy_walks == 1);
	stub_busy = 1;
	CHECK(vm_object_can_destroy(object) == 0);
	CHECK(busy_walks == 2);
	CHECK(vm_object_cache_retainable(object) == 0);
	CHECK(busy_walks == 2);
	object->flags |= VM_OBJECT_CACHE_REFERENCE;
	CHECK(vm_object_cache_retainable(object) == 0);
	CHECK(busy_walks == 3);
}

/*
 * Runs a step in a child process; true when the child stopped in hal_fatal
 * with the message the step expects, and so left with FATAL_MATCHED.
 */
static int
step_stops(void (*step)(void), const char *message)
{
	int status;
	int child;

	fflush(NULL);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		fatal_expected = 1;
		fatal_message = message;
		reset();
		step();
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	return (status & 0x7f) == 0 && ((status >> 8) & 0xff) == FATAL_MATCHED;
}

#ifdef KERN_TEST_CHECKPOINTS
#define IDLE_BUSY_MESSAGE	"idle VM object has a busy page"

static void
step_can_destroy(void)
{
	struct vm_object *object;

	object = make_object(0, 0);
	object->mapping_count = 0;
	stub_busy = 1;
	(void)vm_object_can_destroy(object);
}

static void
step_put_cached(void)
{
	struct vm_object *object;

	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	stub_busy = 1;
	vm_object_put(object);
}

static void
step_end_pin(void)
{
	struct vm_object *object;

	object = make_object(0, 1);
	make_unnamed(object);
	vm_object_put(object);
	stub_busy = 1;
	end_pin(object);
}

static void
step_put_anonymous(void)
{
	struct vm_object *object;

	object = make_anonymous(0);
	stub_busy = 1;
	vm_object_put(object);
}

static void
step_mapped(void)
{
	struct vm_object *object;

	/* The rule rests on the mapping count; a mapped caller is a bug. */
	object = make_object(0, 0);
	object_check_idle_locked(object);
}

/* B6: a busy page in an object with no operation stops a test kernel. */
static void
test_idle_busy_is_fatal(void)
{
	CHECK(step_stops(step_can_destroy, IDLE_BUSY_MESSAGE));
	CHECK(step_stops(step_put_cached, IDLE_BUSY_MESSAGE));
	CHECK(step_stops(step_end_pin, IDLE_BUSY_MESSAGE));
	CHECK(step_stops(step_put_anonymous, IDLE_BUSY_MESSAGE));
	CHECK(step_stops(step_mapped, "busy check of a mapped VM object"));
}
#endif

#define DESTROY_MESSAGE		"VM object freed with a busy page"
#define DESTROY_ORPHAN_MESSAGE	"VM object freed with a busy orphan page"

/* A page laid out by hand; the stubs report nothing about it. */
static struct vm_object_page *
make_page(void)
{
	struct vm_object_page *page;

	page = calloc(1, sizeof(*page));
	CHECK(page != NULL);
	return page;
}

/* Destroys an anonymous object whose only page has the given state. */
static void
destroy_with_page(unsigned flags, unsigned hold, int orphan)
{
	struct vm_object *object;
	struct vm_object_page *page;

	object = make_anonymous(0);
	page = make_page();
	page->flags = flags;
	page->hold_count = hold;
	page->owner = object;
	if (orphan)
		object->orphan_pages = page;
	else
		object->page_index = page;
	vm_object_put(object);
}

static void step_destroy_busy(void)
{ destroy_with_page(VM_OBJECT_PAGE_BUSY, 0, 0); }
static void step_destroy_writeback(void)
{ destroy_with_page(VM_OBJECT_PAGE_WRITEBACK, 0, 0); }
static void step_destroy_held(void)
{ destroy_with_page(0, 1, 0); }
static void step_destroy_orphan_busy(void)
{ destroy_with_page(VM_OBJECT_PAGE_BUSY, 0, 1); }
static void step_destroy_orphan_held(void)
{ destroy_with_page(0, 1, 1); }

static void
step_destroy_file_busy(void)
{
	struct vm_object *object;
	struct vm_object_page *page;

	/* A file object the cache refuses is destroyed by the reaper's retire. */
	object = make_object(0, 0);
	make_unnamed(object);
	page = make_page();
	page->flags = VM_OBJECT_PAGE_BUSY;
	object->page_index = page;
	vm_object_put(object);
}

static void
step_destroy_locked(void)
{
	static struct vm_lock_range record;
	struct vm_object *object;

	/* A range holds the object through its region, so none may be left. */
	object = make_anonymous(0);
	object->lock_tree = &record;
	vm_object_put(object);
}

/*
 * B7: freeing an object with a busy, written-back or held page stops in any
 * build, as does one that a locked range still names, and an idle page is
 * freed as before.
 */
static void
test_destroy_busy_is_fatal(void)
{
	struct vm_object_page *page;
	struct vm_object_page *orphan;
	struct vm_object *object;

	CHECK(step_stops(step_destroy_busy, DESTROY_MESSAGE));
	CHECK(step_stops(step_destroy_writeback, DESTROY_MESSAGE));
	CHECK(step_stops(step_destroy_held, DESTROY_MESSAGE));
	CHECK(step_stops(step_destroy_file_busy, DESTROY_MESSAGE));
	CHECK(step_stops(step_destroy_orphan_busy, DESTROY_ORPHAN_MESSAGE));
	CHECK(step_stops(step_destroy_orphan_held, DESTROY_ORPHAN_MESSAGE));
	CHECK(step_stops(step_destroy_locked, "VM object freed with a locked range"));

	/* An idle page, live and orphaned, is freed without a stop. */
	reset();
	object = make_anonymous(0);
	page = make_page();
	object->page_index = page;
	orphan = make_page();
	object->orphan_pages = orphan;
	vm_object_put(object);
	CHECK(freed_objects == 1);
	CHECK(freed_pages == 2);
	free(page);
	free(orphan);
}

/* D1: the last put of a cache-held file that lost its name does not leave it in the cache. */
static void
test_unnamed_cached_last_put_destroyed(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
	CHECK(object_count == 0);
	CHECK(cache_objects == 0);
	CHECK(shared_objects == NULL);
}

/* D2: with an operation in flight the release is marked, and the end of the operation retires it. */
static void
test_unnamed_cached_early_release(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	make_unnamed(object);
	vm_object_put(object);
	CHECK(wait_calls == 0);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(freed_objects == 0);

	end_pin(object);
	CHECK((object->flags & VM_OBJECT_REGISTERED) == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) == 0);
	CHECK((object->flags & VM_OBJECT_DESTROY_DEFERRED) != 0);
	CHECK(object_count == 0);
	CHECK(cache_objects == 0);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
}

/* D3: the end of a whole-object sync of an unmapped cache-held file that lost its name unlinks it. */
static void
test_unnamed_cached_sync_end(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->mapping_count = 0;
	object->refs.value--;
	make_unnamed(object);
	begin_sync(object);
	vm_object_sync_inode_end(object, 0);
	CHECK(object_count == 0);
	CHECK(cache_objects == 0);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 1);
}

/* D4: a cache-held file that lost its name and has a writer handle is queued, then retired. */
static void
test_unnamed_cached_writer(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	object->write_file = WRITE_TAG;
	make_unnamed(object);
	vm_object_put(object);
	CHECK((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0);
	CHECK(freed_objects == 0);

	/* The end of the operation queues it, as before. */
	end_pin(object);
	CHECK(retire_notify_calls == 1);
	CHECK(freed_objects == 0);
	CHECK((object->flags & VM_OBJECT_SYNC_QUEUED) != 0);
	CHECK((object->flags & VM_OBJECT_REGISTERED) != 0);
	CHECK(refcount_load(&object->refs) == 2);

	/* The reaper's sync cleans it, and its end unlinks the object. */
	sync_runs_end = 1;
	sync_cleans = 1;
	sync_object = object;
	CHECK(vm_object_retire_pending() == 1);
	CHECK(sync_inode_calls == 1);
	CHECK(object_count == 0);
	CHECK(cache_objects == 0);
	CHECK(freed_objects == 1);
	CHECK(closed_files == 2);
}

/* D5: a cache-held file of a filesystem that keeps its data in memory is not left in the cache. */
static void
test_memory_data_cached_last_put_destroyed(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->inode->i_mount = &memory_mount;
	CHECK((object->inode->i_flags & INODE_DEAD) == 0);
	vm_object_put(object);
	CHECK(freed_objects == 1);
	CHECK(object_count == 0);
	CHECK(cache_objects == 0);
}

/* D6: a cache-held file that is still named stays in the cache. */
static void
test_named_cached_stays(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 0);
	object->inode->i_mount = &disk_mount;
	vm_object_put(object);
	CHECK(freed_objects == 0);
	CHECK(object_count == 1);
	CHECK(cache_objects == 1);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
}

/* S2: a rename that replaces a file drops the idle page cache of the file that lost its name. */
static void
test_rename_discards_replaced_cache(void)
{
	FILE *file;
	char line[4096];
	int in_function;
	int found;

	file = fopen("src/kern/vfs/inode.c", "r");
	CHECK(file != NULL);
	in_function = 0;
	found = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "inode_rename_locked(", 20) == 0)
			in_function = 1;
		else if (in_function && strncmp(line, "}", 1) == 0)
			break;
		if (in_function &&
		    strstr(line, "vm_object_cache_discard_inode(replaced)") != NULL)
			found = 1;
	}
	fclose(file);
	CHECK(found);
}

/* Whether an msync() on the object would still have to call the barrier. */
static int
wants_barrier(struct vm_object *object)
{
	return object->settled < object->unsettled;
}

/* Drops a mapping of an idle clean object, and evicts the object from the cache. */
static void
put_and_evict(struct vm_object *object)
{
	vm_object_put(object);
	CHECK(object->mapping_count == 0);
	CHECK((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0);
	CHECK(vm_object_unlink_locked(object) == 1);
	CHECK(refcount_put(&object->refs));
	vm_object_destroy(object);
	CHECK(freed_objects == 1);
	CHECK(shared_objects == NULL);
	freed_objects = 0;
}

/* Maps the file again, which makes a new object. */
static struct vm_object *
map_again(struct inode *inode)
{
	struct vm_object *object;

	vm_inode_result = inode;
	object = NULL;
	CHECK(vm_object_get_shared_internal(&join_file, &object, 0) == 0);
	CHECK(object != NULL && object->inode == inode);
	CHECK(object->mapping_count == 1);
	return object;
}

/*
 * Pages went clean with no barrier after their writes, and the object that
 * counted them left the cache.  The next object of the same file must still
 * have its first msync() call the barrier, as must the one after it when no
 * barrier came in between.
 */
static void
test_unsettled_outlives_object(void)
{
	struct vm_object *object;
	struct inode *inode;
	unsigned round;

	reset();
	object = make_object(0, 0);
	inode = object->inode;
	object->unsettled = 5;
	object->settled = 3;
	for (round = 0; round < 3; round++) {
		put_and_evict(object);
		object = map_again(inode);
		CHECK(wants_barrier(object));
	}

	/* Another file's object owes nothing. */
	CHECK(!wants_barrier(map_again(&inodes[7])));
}

/*
 * The inode left memory with the barrier its last object owed, and only the
 * mount remembers: every object made on the mount since starts as owing one,
 * and pays it once.  Another mount's objects owe nothing.
 */
static void
test_unsettled_outlives_inode(void)
{
	struct vm_object *object;
	struct inode *inode;

	reset();
	object = make_object(0, 0);
	inode = object->inode;
	inode->i_mount = &disk_mount;
	put_and_evict(object);
	CHECK(!wants_barrier(map_again(inode)));

	reset();
	object = make_object(0, 0);
	inode = object->inode;
	inode->i_mount = &disk_mount;
	disk_mount.m_vm_unsettled = 1;
	put_and_evict(object);
	object = map_again(inode);
	CHECK(wants_barrier(object));
	object->settled = object->unsettled;
	CHECK(!wants_barrier(object));
	CHECK(!wants_barrier(map_again(&inodes[7])));
	disk_mount.m_vm_unsettled = 0;
}

/* A barrier covered every write: the next object starts with nothing to settle. */
static void
test_settled_object_leaves_nothing(void)
{
	struct vm_object *object;
	struct inode *inode;

	/* Every write was covered before the object went. */
	reset();
	object = make_object(0, 0);
	inode = object->inode;
	object->unsettled = 5;
	object->settled = 5;
	put_and_evict(object);
	object = map_again(inode);
	CHECK(!wants_barrier(object));

	/* The object that took a debt over settled it. */
	reset();
	object = make_object(0, 0);
	inode = object->inode;
	object->unsettled = 1;
	put_and_evict(object);
	object = map_again(inode);
	object->settled = object->unsettled;
	put_and_evict(object);
	object = map_again(inode);
	CHECK(!wants_barrier(object));
}

/* The object leaves by the end of its last operation instead, through the reaper. */
static void
test_unsettled_outlives_retired_object(void)
{
	struct vm_object *object;
	struct inode *inode;

	reset();
	object = make_object(0, 1);
	inode = object->inode;
	inode->i_mount = &memory_mount;
	object->unsettled = 1;
	vm_object_put(object);
	end_pin(object);
	CHECK(vm_object_retire_pending() == 1);
	CHECK(freed_objects == 1);
	CHECK(wants_barrier(map_again(inode)));
}

/* An open that fails to publish its object takes nothing from the file. */
static void
test_unsettled_kept_by_failed_creation(void)
{
	struct vm_object *object;
	struct inode *inode;
	uint64_t generation;

	reset();
	object = make_object(0, 0);
	inode = object->inode;
	object->unsettled = 1;
	put_and_evict(object);

	/* No registry identity is left for the object. */
	generation = object_registry_generation;
	object_registry_generation = UINT64_MAX;
	vm_inode_result = inode;
	CHECK(vm_object_get_shared_internal(&join_file, &object, 0) == EOVERFLOW);
	object_registry_generation = generation;
	CHECK(wants_barrier(map_again(inode)));
}

int
main(void)
{
	test_clean_file_does_not_wait();
	test_clean_file_gets_cache_hold();
	test_writeback_work_released_with_cache();
	test_anonymous_basic();
	test_anonymous_two_pins();
	test_anonymous_not_last_mapping();
	test_anonymous_idle_teardown();
	test_anonymous_refuses_operation();
	test_anonymous_file_shaped();
	test_anonymous_end_locked_and_finish();
	test_race_unpin_after_unlock_anonymous();
	test_race_unpin_after_unlock_file();
	test_cache_refused_released_on_idle();
	test_idle_object_unchanged();
	test_memory_data_not_cached();
	test_disk_file_still_cached();
	test_cacheable_and_admission();
	test_full_cache_makes_room();
	test_no_room_asked_when_not_keepable();
	test_early_release_basic();
	test_early_release_two_pins();
	test_early_release_join();
	test_writeback_released_marked();
	test_idle_dirty_queued();
	test_idle_end_clean_retired();
	test_unmarked_stays();
	test_unlink_clears_mark();
	test_waiter_does_not_hold();
	test_end_locked_and_finish();
	test_notify_registered_late();
	test_queued_then_clean();
	test_retained_not_queued();
	test_retained_cached_spends_mark();
	test_not_last_mapping_not_released();
	test_join_while_queued();
	test_discard_after_clean_sync();
	test_retire_skips_running_operation();
	test_sync_overlap_queues_dirty();
	test_sync_overlap_queues_cached_writer();
	test_reaper_sync_still_dirty();
	test_sync_overlap_busy();
	test_idle_end_with_work();
	test_sync_overlap_real_failure();
	test_sync_unrecorded_failure();
	test_sync_unmarked_retained();
	test_sync_cached_retained();
	test_sync_real_failure_kept();
	test_sync_end_branches();
	test_idle_put_cached_no_walk();
	test_idle_put_unlinked_no_walk();
	test_idle_put_anonymous_no_walk();
	test_idle_end_no_walk();
	test_operation_walked();
	test_unnamed_cached_last_put_destroyed();
	test_unnamed_cached_early_release();
	test_unnamed_cached_sync_end();
	test_unnamed_cached_writer();
	test_memory_data_cached_last_put_destroyed();
	test_named_cached_stays();
	test_rename_discards_replaced_cache();
	test_unsettled_outlives_object();
	test_unsettled_outlives_inode();
	test_settled_object_leaves_nothing();
	test_unsettled_outlives_retired_object();
	test_unsettled_kept_by_failed_creation();
#ifdef KERN_TEST_CHECKPOINTS
	test_idle_busy_is_fatal();
#endif
	test_destroy_busy_is_fatal();
	printf("vm-object-put-host-test: PASS\n");
	return 0;
}

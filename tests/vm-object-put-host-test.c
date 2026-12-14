/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the final mapping drop of a VM object on the host (BUG-788).
 *
 * The kernel source src/kern/vm/object.c is included into this file, so
 * vm_object_put() and vm_object_operation_end() run as they are built, over
 * objects this file lays out by hand.  Everything they call outside the file
 * is replaced here by a function that records the call.  The wait for the
 * operations in flight is replaced by one that counts the call and then
 * ends the operation, as the exit of the pinning process would.
 *
 * It checks that the last mapping of a clean file object that the cache
 * keeps is dropped without waiting for the operations in flight (a loader's
 * pin lasts as long as its process), that the object stays registered, and
 * that the cache can retire it once the last operation ends.  Objects with
 * something to write back (a dirty page, a failure, a writer handle),
 * anonymous objects, and a file object the cache cannot take, still wait.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_CHECKPOINTS -Iinclude -Iinclude/libc -Isrc \
 *      tests/vm-object-put-host-test.c -o build/tmp/vm-object-put-host-test
 *   build/tmp/vm-object-put-host-test
 *
 * The last line is "vm-object-put-host-test: PASS".
 */

#include "../src/kern/vm/object.c"

int printf(const char *, ...);
void abort(void);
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
static unsigned freed_objects;
static unsigned closed_files;
static int stub_dirty;

void
hal_fatal(const char *file, int line, const char *message)
{
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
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
void vm_commit_release(size_t size) { (void)size; }

int vm_object_has_dirty_pages_locked(struct vm_object *object)
{ (void)object; return stub_dirty; }
int vm_object_has_busy_pages_locked(const struct vm_object *object)
{ (void)object; return 0; }
int vm_object_has_busy_pages(struct vm_object *object)
{ (void)object; return 0; }
void vm_object_cache_mark_used_locked(struct vm_object *object)
{ (void)object; }
int vm_object_cache_evict_one(struct mount *mount)
{ (void)mount; evict_calls++; return 0; }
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
{ object->writeback_error = error; }
void vm_object_free_page(struct vm_object_page *page) { (void)page; }
void vm_object_page_index_remove(struct vm_object *object,
    struct vm_object_page *page) { (void)object; (void)page; }
void vm_object_page_dirty_unlink(struct vm_object_page *page) { (void)page; }

/* The calls only the lookup and creation paths make. */
struct inode *file_vm_inode(struct file *file) { (void)file; return NULL; }
int backing_mutation_begin_inode(struct inode *inode,
    struct backing_mutation_guard *guard)
{ (void)inode; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard)
{ (void)guard; }
int file_access_writable(int flags) { (void)flags; return 0; }
int file_open_resolved(const struct path *resolved, int flags,
    struct file **result)
{ (void)resolved; (void)flags; (void)result; return 0; }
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

static void
reset(void)
{
	wait_calls = 0;
	sync_calls = 0;
	evict_calls = 0;
	freed_objects = 0;
	closed_files = 0;
	stub_dirty = 0;
	wait_object = NULL;
	inode_next = 0;
	for (unsigned index = 0; index < 8; index++)
		inodes[index].i_flags = 0;
	shared_objects = NULL;
	object_count = 0;
	cache_objects = 0;
	for (unsigned index = 0; index < VM_OBJECT_HASH_BUCKETS; index++)
		object_hash[index] = NULL;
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

/* 2: anything to write back still takes the wait and the full teardown. */
static void
test_writeback_work_waits(void)
{
	struct vm_object *object;

	/* A dirty page. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	stub_dirty = 1;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
	CHECK(sync_calls == 1);
	CHECK(object->mapping_count == 0);

	/* A recorded writeback failure. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	object->writeback_error = 5;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
	CHECK(object->mapping_count == 0);

	/* A writer handle. */
	reset();
	object = make_object(VM_OBJECT_CACHE_REFERENCE, 1);
	object->write_file = WRITE_TAG;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
	CHECK(object->write_file == NULL);
	CHECK(closed_files == 1);
}

/* 3: an anonymous object waits as before, and is destroyed by its put. */
static void
test_anonymous_waits(void)
{
	struct vm_object *object;

	reset();
	object = make_object(VM_OBJECT_ANONYMOUS, 1);
	vm_object_put(object);
	CHECK(wait_calls >= 1);
	CHECK(freed_objects == 1);

	/* Even one that looks like a cached file object in every other way. */
	reset();
	object = make_object(VM_OBJECT_ANONYMOUS | VM_OBJECT_REGISTERED |
	    VM_OBJECT_CACHE_REFERENCE, 1);
	object->file = FILE_TAG;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
}

/* A file object the cache cannot take keeps the wait (the remaining risk). */
static void
test_cache_full_waits(void)
{
	struct vm_object *object;

	reset();
	object = make_object(0, 1);
	cache_objects = VM_OBJECT_CACHE_OBJECTS;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
	CHECK(evict_calls >= 1);
	CHECK(freed_objects == 1);

	/* An unlinked file is not kept by the cache either. */
	reset();
	object = make_object(0, 1);
	object->inode->i_flags |= INODE_DEAD;
	vm_object_put(object);
	CHECK(wait_calls >= 1);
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

int
main(void)
{
	test_clean_file_does_not_wait();
	test_clean_file_gets_cache_hold();
	test_writeback_work_waits();
	test_anonymous_waits();
	test_cache_full_waits();
	test_idle_object_unchanged();
	printf("vm-object-put-host-test: PASS\n");
	return 0;
}

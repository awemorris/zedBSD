/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declarations private to the object side of the VM: the registry, content,
 * fault, sync, cache, prefetch, page and I/O parts.  These connect
 * object.c, object-content.c, object-fault.c, object-sync.c,
 * object-cache.c, object-prefetch.c, object-page.c and object-io.c and are
 * not part of the kernel's public VM API.
 *
 * Internal VM API: used only between the files in src/kern/vm/.  Its
 * compatibility is not guaranteed and it may change at any time.  None of
 * these declarations belongs in the public headers under include/kern.
 *
 * The registry below is guarded by the spin word taken through
 * vm_object_registry_lock() and vm_object_registry_unlock() (object.c),
 * with interrupts disabled.  Function bodies and the order they take the
 * VM locks are as they were in vm.c: the metadata lock before any other VM
 * lock (kern/vm-lock.h).
 */

#ifndef KERN_VM_OBJECT_INTERNAL_H
#define KERN_VM_OBJECT_INTERNAL_H

#include "kern/vm-object.h"
#include "kern/file.h"
#include "kern/cache-memory.h"
#include "kern/lock.h"
#include "kern/disk.h"
#include "kern/page.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct file;
struct inode;
struct mount;

#define PAGE_SIZE			KERN_PAGE_SIZE
#define VM_OBJECT_DATA			__attribute__((section(".vfs_bss")))
#define VM_OBJECT_FAULT_RECLAIM_RETRIES	4U
#define VM_OBJECT_BACKING_SNAPSHOT_MAX	1024U
/*
 * How many file objects the page cache keeps for files nobody maps.
 *
 * Each cache object holds a read handle and may hold a writer handle, two
 * slots of the table of open file descriptions, and the cache must leave
 * the table to the processes.  Its size follows from the least the table
 * may be (KERN_FILE_MAX), an eighth of it, so the cache takes at most a
 * quarter of the least table, and a smaller share of a table that has
 * grown.  A machine with a small table gets a small cache.
 */
#define VM_OBJECT_CACHE_OBJECTS		(KERN_FILE_MAX / 8U)
_Static_assert(VM_OBJECT_CACHE_OBJECTS >= 16U &&
	       VM_OBJECT_CACHE_OBJECTS <= KERN_FILE_MAX / 8U,
	       "the page cache's file objects must fit in a quarter of the least file table");
/* How many cheapest objects one eviction tries when a page walk finds them busy. */
#define VM_OBJECT_EVICT_ATTEMPTS	8U
#define VM_OBJECT_CACHE_PAGES		16U /* Bounded transfer vector, not retention. */
/* A read with at least MIN bytes left goes to its buffer in runs of up to MAX bytes, not through pages. */
#define VM_OBJECT_READ_THROUGH_MIN	(256U * 1024U)
#define VM_OBJECT_READ_THROUGH_MAX	(1024U * 1024U)
#define VM_OBJECT_HASH_BITS		10U
#define VM_OBJECT_HASH_BUCKETS		(1U << VM_OBJECT_HASH_BITS)

/* How many resident pages one hold of the object lock marks or unmarks for a locked range. */
#define VM_OBJECT_LOCK_BATCH		512U

/* How many pages an object-page fault reclaims for its frame before it reports the shortage. */
#define VM_OBJECT_FAULT_ALLOC_RECLAIMS	16U

/* How many busy files one reclaim of an object page passes over before it gives up. */
#define VM_OBJECT_RECLAIM_BUSY_MAX	16U

/* How many pages of the clock one search for an unused mapped page looks at. */
#define VM_OBJECT_MAPPED_SCAN		512U

/* How many pages one such search takes the mappings off before it gives up. */
#define VM_OBJECT_MAPPED_REVOKES	64U

/* A page with more mappings than this is left to the last stage of the reclaim. */
#define VM_OBJECT_MAPPED_SHARERS	4U

/* The least time from the start of one turn of that search to the next. */
#define VM_OBJECT_MAPPED_TURN_MS	100U

/*
 * Internal sync flag, above the msync() flags: no wait for the inode's I/O
 * lock or a transaction (EBUSY instead).
 */
#define VM_OBJECT_SYNC_TRY		0x20000000

/*
 * Internal sync flag: a write-back nobody waits for (reclaim, the writers
 * that run by themselves).  A lack of memory it runs into leaves the pages
 * dirty to be written again, and is not recorded against the file or its
 * mount, where a later fsync() would report it.
 */
#define VM_OBJECT_SYNC_BACKGROUND	0x08000000

/*
 * The registry of shared objects, in most-recently-published order.
 *
 * A file-backed object lives here for as long as any mapping, cache
 * reference or write-back holds it, so a second mapping of the same inode
 * finds the object that already exists.
 */
extern struct vm_object *shared_objects;

/*
 * The registry's objects again, chained by the inode they cache.
 *
 * A file read or fault finds its inode's object here instead of walking
 * every published object with interrupts disabled.  The chains hold
 * exactly the objects of shared_objects, and change under the same lock.
 */
extern struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS];

/*
 * How many objects the registry holds.
 */
extern unsigned object_count;

/*
 * The generation stamped on the object published next.
 *
 * It only ever increases, so a stale reference to a slot that has been
 * reused is recognized by the generation that came with it.
 */
extern uint64_t object_registry_generation;

/*
 * The use count stamped on an object each time it is admitted or referenced.
 *
 * It only ever increases under the registry lock, so the cache object with
 * the lowest stamp is the least recently used one.
 */
extern uint64_t object_use_generation;

/*
 * The cache's eviction floor: the rank of the last object it evicted.
 *
 * It only ever increases under the registry lock.  An object admitted or
 * referenced takes the floor as its credit, so its rank starts above that
 * of the object evicted last.
 */
extern uint64_t object_cache_floor;

/*
 * How many registry entries exist only because the page cache asked for them.
 *
 * These are bounded by VM_OBJECT_CACHE_OBJECTS: an optional admission is
 * refused once that many are already held.
 */
extern unsigned cache_objects;

/*
 * How many pages every object holds together.
 */
extern atomic_uint_t object_pages;

/*
 * Defined in object.c, part of the registry of shared objects and their
 * lifetime: admission, lookup by inode, references, generations and
 * destruction.
 */
int vm_object_get_shared_internal(struct file *file, struct vm_object **result, int cache_only);
bool vm_object_registry_lock(void);
void vm_object_registry_unlock(bool enabled);
struct vm_object *vm_object_find_by_inode_locked(struct inode *inode);
int vm_object_wait_registry_transition(struct vm_object *object, uint64_t sequence);
void vm_object_wake_registry_waiters(struct vm_object *object);
int vm_object_operation_begin(struct vm_object *object);
void vm_object_operation_end(struct vm_object *object);

/*
 * What vm_object_operation_end_locked() reports.
 *
 * IDLE: the last operation ended, so the caller owes a wakeup and the put of
 * the temporary reference the helper took.  UNLINKED: the object also left the
 * registry, so the registry's reference is the caller's to put.  QUEUED: the
 * object went onto the reaper's write-back queue, so the caller owes the
 * reaper a notification.  UNLINKED and QUEUED never come together.
 */
#define VM_OBJECT_END_IDLE	0x1U
#define VM_OBJECT_END_UNLINKED	0x2U
#define VM_OBJECT_END_QUEUED	0x4U

unsigned vm_object_operation_end_locked(struct vm_object *object);
void vm_object_operation_end_finish(struct vm_object *object, unsigned ended);
uint64_t vm_object_next_generation(struct vm_object *object);
uint64_t vm_object_next_inode_resize_generation_locked(struct inode *inode);
uint64_t vm_object_next_inode_content_generation_locked(struct inode *inode);
int vm_object_can_destroy(struct vm_object *object);
int vm_object_unlink_locked(struct vm_object *object);
unsigned vm_object_hash_index(const struct inode *inode);
void vm_object_destroy(struct vm_object *object);
void vm_object_retain(struct vm_object *object, int error);
int vm_object_cache_retainable(struct vm_object *object);

/*
 * Ends a whole-object sync of an unmapped object: settles it (keeps it in the
 * cache, takes it out of the registry, or retains it), then ends the sync's
 * operation and drops its reference.  The caller holds no lock, and has
 * counted one operation and taken one reference, which this call uses up.
 */
void vm_object_sync_inode_end(struct vm_object *object, int error);
void vm_object_sync_inode_end_unrecorded(struct vm_object *object, int error);
int vm_object_sync_inode_background(struct inode *inode);
int vm_object_inode_unnamed(const struct inode *inode);
int vm_object_inode_cacheable(const struct inode *inode);

/*
 * Defined in object-page.c, part of where object pages live: the
 * descriptor slabs, page storage, the dirty and busy tests, the AVL
 * index of an object's pages and the clock of resident file pages.
 */
struct vm_object_page *vm_object_find_page(struct vm_object *object, off_t offset);
int vm_object_unlink_page_locked(struct vm_object_page **head, struct vm_object_page *page);
int vm_object_page_overlaps(const struct vm_object_page *page, uint64_t start, uint64_t end);
int vm_object_has_dirty_pages_locked(struct vm_object *object);
int vm_object_has_busy_pages_locked(const struct vm_object *object);
int vm_object_has_busy_pages(struct vm_object *object);
void vm_object_clear_page_dirty_locked(struct vm_object_page *page);
void vm_object_free_page(struct vm_object_page *page);
struct vm_object_page *vm_object_alloc_page(struct vm_object *object, off_t offset, int optional);
void vm_object_release_page_storage(struct vm_object_page *page);
void vm_object_page_index_insert(struct vm_object *object, struct vm_object_page *page);
void vm_object_page_index_remove(struct vm_object *object, struct vm_object_page *page);
struct vm_object_page *vm_object_page_at_or_after(const struct vm_object *object, uint64_t offset);
struct vm_object_page *vm_object_page_after(const struct vm_object *object, const struct vm_object_page *page);
void vm_object_page_touch(struct vm_object_page *page);
int vm_object_clock_offer_locked(size_t *budget, struct vm_object_page **page, struct vm_object **owner, off_t *offset);
size_t vm_object_clock_count(void);

/*
 * The pages of an object that the locked ranges keep (object-page.c).  The
 * caller holds the metadata lock and the lock of the address space the range
 * belongs to; the functions take the object lock.  cut() takes [low, high) of
 * the range's addresses away and is called before the caller changes the
 * start or the size; right is the record of the second part, passed only when
 * something stays on both sides.
 */
void vm_object_lock_extend(struct vm_lock_range *range);
void vm_object_lock_cut(struct vm_lock_range *range, uintptr_t low, uintptr_t high, struct vm_lock_range *right);
void vm_object_lock_join(struct vm_lock_range *left, struct vm_lock_range *right);

/*
 * Defined in object-content.c, part of changes to an object's content and
 * size: the content and resize transactions, inode I/O waits and coherent
 * reads.
 */
void vm_object_initialize_eof_locked(struct vm_object *object, struct inode *inode);
int vm_object_wait_resize(struct vm_object *object);
void vm_object_content_release_pages_locked(struct vm_object *object, const struct vm_object_content *content);

/*
 * Defined in object-sync.c, part of synchronizing dirty object pages to
 * their inode, write-back preparation and the delayed content path.
 */
void vm_object_record_writeback_error_locked(struct vm_object *object, int error);
int vm_object_write_page_data(struct vm_object *object, struct vm_object_page *page, off_t logical_size, int inode_io_owned);
int vm_object_sync_range_internal(struct vm_object *object, off_t offset, size_t size, int flags, int detaching, int resize_owner, off_t resize_target);
void vm_object_page_dirty_link(struct vm_object_page *page);
void vm_object_page_dirty_unlink(struct vm_object_page *page);
void vm_object_page_dirty_mark(struct vm_object_page *page);
void vm_object_page_store_mark(struct vm_object_page *page);

/*
 * Defined in object-fault.c, part of faults on object pages, page pins and
 * the mappings an object records.
 */
void vm_object_page_isync_drop(struct vm_object_page *page);
int vm_object_page_io_candidate(const struct vm_object *object);
ssize_t vm_object_file_read_fallback(void *argument, off_t offset, void *buffer, size_t length);

/*
 * Defined in object-cache.c, part of the object page cache: its counts,
 * pins and drains, the discard of a mount's objects and the reclaim of
 * clean object pages.
 */
int vm_object_cache_evict_one(struct mount *mount);
void vm_object_cache_mark_used_locked(struct vm_object *object);
int vm_object_mount_reserved(const struct vm_object *object);
void vm_object_cache_discard_prepared(struct vm_object_page **pages, unsigned count);
size_t vm_object_clock_reclaim(size_t target);
int vm_object_cache_read_missing(struct vm_object *object, off_t offset, void *buffer, size_t length, ssize_t *result, int *handled, int *stop);

/*
 * Defined in object-io.c, the page cache's own disk I/O: one run of object
 * pages moved to or from consecutive sectors as one request, by page list
 * or through one contiguous bounce, started without waiting and finished
 * in process context.
 */

/* The most bytes, and pages, one page-cache request moves. */
#define VM_OBJECT_IO_MAX_BYTES	(1024U * 1024U)
#define VM_OBJECT_IO_MAX_PAGES	(VM_OBJECT_IO_MAX_BYTES / PAGE_SIZE)

/* How many requests one read of object pages keeps in flight at once. */
#define VM_OBJECT_IO_READ_DEPTH	8U

/*
 * How many write-backs of a dirty page fail in a row before it is let go
 * clean.  One is enough on a volume that takes no writes any more.
 */
#define VM_OBJECT_WRITE_FAILURES_MAX	3U

/*
 * The pages of a write that takes a page which failed once, and how many
 * such writes may fail in a row before the writes grow again.
 */
#define VM_OBJECT_WRITE_NARROW_PAGES	16U
#define VM_OBJECT_WRITE_NARROW_FAILURES	2U

/* How many requests one write-back of object pages keeps in flight at once. */
#define VM_OBJECT_IO_WRITE_DEPTH	8U

/* The most pages one write-back of a file's adjacent dirty pages takes, 8 MiB. */
#define VM_OBJECT_WRITE_RUN_PAGES	(VM_OBJECT_IO_WRITE_DEPTH * VM_OBJECT_IO_MAX_PAGES)

/* The most pages a read that misses reads at once, 4 MiB, in requests kept in flight together. */
#define VM_OBJECT_READ_WINDOW_PAGES	1024U

/*
 * One page-cache request in flight, owned by its caller from
 * vm_object_io_start() until vm_object_io_finish() returns; the fields are
 * private to object-io.c.
 */
struct vm_object_io {
	struct disk_transfer transfer;
	struct disk *token;
	struct vm_object_page *pages[VM_OBJECT_IO_MAX_PAGES];
	uint64_t addresses[VM_OBJECT_IO_MAX_PAGES];
	struct kern_pmem bounce;
	enum bio_op op;
	unsigned page_count;
	unsigned started;
};

/* Reads length bytes of the file at offset into buffer the file's own way; bytes read or -errno. */
typedef ssize_t (*vm_object_read_fallback)(void *argument, off_t offset, void *buffer, size_t length);

/* Writes length bytes of buffer to the file at offset the file's own way; bytes written or -errno. */
typedef ssize_t (*vm_object_write_fallback)(void *argument, off_t offset, const void *buffer, size_t length);

unsigned vm_object_io_max_pages(struct disk *disk);
int vm_object_io_write_pages(struct inode *inode, off_t base, struct vm_object_page *const *pages, unsigned count, size_t length, const struct io_context *context, vm_object_write_fallback fallback, void *argument);
int vm_object_io_read_pages(struct inode *inode, off_t base, struct vm_object_page *const *pages, unsigned count, size_t length, const struct io_context *context, vm_object_read_fallback fallback, void *argument);
int vm_object_io_start(struct vm_object_io *io, struct disk *disk, enum bio_op op, uint64_t sector, struct vm_object_page *const *pages, unsigned page_count, const struct io_context *context);
int vm_object_io_finish(struct vm_object_io *io);

/*
 * Defined in object-prefetch.c, part of read-ahead of object pages:
 * preparing, completing and abandoning a prefetch.
 */
size_t vm_object_prefetch_consume(struct vm_object_page *page, size_t start, size_t length);
void vm_object_prefetch_retire(struct vm_object_page *page);

#endif

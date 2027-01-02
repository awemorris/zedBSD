/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * VM object
 *
 * Shared file-backed virtual-memory objects.
 */

#ifndef KERN_KERN_VM_OBJECT_H
#define KERN_KERN_VM_OBJECT_H

#include <kern/pmem.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <kern/waitq.h>
#include <kern/page-clock.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

struct file;
struct inode;
struct mount;
struct vm_page;
struct writeback_budget;
struct writeback_ticket;
struct vm_lock_range;

/*
 * A page's state.  BUSY: a transaction owns the page (a read filling it, a
 * write changing it, or a write-back pass revoking its mappings); no one else
 * uses it until it is let go.  FILL, only with BUSY: the owner is a read
 * putting the file's bytes in it, before the page is published.  WRITEBACK:
 * a write-back pass holds the page while it carries the bytes to the disk;
 * the bytes do not change meanwhile.  A pass that only writes back (no
 * invalidation, resize or teardown) keeps the page BUSY only while it revokes
 * its mappings, and WRITEBACK alone during the I/O: a reader may hold the
 * page, copy out of it and map it where the mapping cannot store, but a
 * writer, a store-capable mapping and a remover still wait for WRITEBACK to
 * end.  WRITE_FAILED, only with WRITEBACK: the pass that holds
 * the page failed to write it.  STORED, only with DIRTY: a store through a
 * mapping changed the page since it was last clean, so its write-back is the
 * file's content change and stamps the file's modification time; a page only
 * write() dirtied was stamped by that write() already.  ISYNCED: the page's
 * bytes have not changed since an executable mapping of it synchronized the
 * instruction stream, so a later executable mapping may tell the HAL so
 * (HAL_SPACE_ISYNCED).  Every change of the bytes drops it first; it is set
 * only after such a mapping, and never while a shared mapping that may store
 * into the object exists (vm_object_page_map_attr()).  It is a note, not a
 * use: a page with only ISYNCED (and ERROR) is idle and clean to reclaim.
 */
#define VM_OBJECT_PAGE_DIRTY	0x0001U
#define VM_OBJECT_PAGE_BUSY	0x0002U
#define VM_OBJECT_PAGE_WRITEBACK	0x0004U
#define VM_OBJECT_PAGE_ERROR	0x0008U
#define VM_OBJECT_PAGE_ORPHANED	0x0010U
#define VM_OBJECT_PAGE_FILL	0x0020U
#define VM_OBJECT_PAGE_WRITE_FAILED	0x0040U
#define VM_OBJECT_PAGE_STORED	0x0080U
#define VM_OBJECT_PAGE_ISYNCED	0x0100U

#define VM_OBJECT_RETAINED_WRITEBACK	0x00000001U

/*
 * The object is in final teardown.  An anonymous object also carries it when
 * its last mapping was released while pins were still held: it has no mapping
 * then and takes no new operation, and the end of its last pin frees it.
 */
#define VM_OBJECT_DETACHING	0x00000002U
#define VM_OBJECT_RESIZING	0x00000004U
#define VM_OBJECT_CONTENT	0x00000008U
#define VM_OBJECT_ANONYMOUS	0x00000010U
#define VM_OBJECT_CACHE_REFERENCE	0x00000020U
#define VM_OBJECT_REGISTERED	0x00000040U

/*
 * The last mapping of a file object was released while operations were still
 * in flight.  The object stays registered for those operations; when the last
 * one ends and the object is clean, it leaves the registry, and if it has
 * something to write back the reaper writes it back.  An object the cache
 * keeps carries the mark only while it has something to write back.
 */
#define VM_OBJECT_RELEASE_ON_IDLE	0x00000080U

/*
 * The object left the registry at the end of its last operation.  Its
 * destruction is done by the reaper thread, outside the lock context of
 * whoever dropped the last reference.
 */
#define VM_OBJECT_DESTROY_DEFERRED	0x00000100U

/*
 * A RELEASE_ON_IDLE object had something to write back (dirty pages, a
 * writeback failure or a writer handle) when its last operation ended.  The
 * reaper thread owns a queue entry that writes it back.
 */
#define VM_OBJECT_SYNC_QUEUED	0x00000200U

/* Caller-owned speculative fill; zero-initialize and never copy a live token.
 * Request whole pages; prepare clips the final page only at authoritative EOF. */
/* The pages of one prefetch: 1 MiB, for a file the page cache reads straight into its pages. */
#define VM_OBJECT_PREFETCH_PAGES 256U
struct disk;
struct vm_object;
struct vm_object_page;
struct vm_object_prefetch {
	struct vm_object *object;
	struct disk *disk;
	struct vm_object_page *pages[VM_OBJECT_PREFETCH_PAGES];
	off_t offset;
	size_t length;
	uint64_t size_generation;
	uint64_t content_generation;
	unsigned count;
	/* vm_object_prefetch_read() put the file's bytes in the pages themselves. */
	unsigned filled;
};
int vm_object_prefetch_prepare(struct inode *inode, off_t offset, size_t length, struct vm_object_prefetch *fill);
/* Reads the run straight into its pages; EOPNOTSUPP leaves it to a read into a buffer. */
int vm_object_prefetch_read(struct vm_object_prefetch *fill);
/* Valid completion consumes the token, including short/error/stale results. */
int vm_object_prefetch_complete(struct vm_object_prefetch *fill, const void *bytes, ssize_t received, size_t *published);
void vm_object_prefetch_abort(struct vm_object_prefetch *fill);

int vm_object_read_coherent_useful(struct inode *, off_t, void *, size_t, ssize_t *, size_t *);

size_t vm_object_reclaim_clean(size_t target);

struct vm_object_page {
	uint64_t prefetch_size_generation;
	unsigned prefetch_valid;
	unsigned prefetch_frontier;
	unsigned prefetch_used;
	/* Optional ordinary-write dirty ownership; separate from physical charge. */
	struct writeback_budget *writeback_budget;
	struct vm_object *owner;
	struct vm_object_page_slab *metadata_slab;
	off_t offset;
	struct kern_pmem pmem;
	unsigned flags;
	int error;
	unsigned mapping_count;

	/*
	 * Pins the page between fault lookup and page-table publication.
	 */
	unsigned hold_count;

	/*
	 * Subset of hold_count owned by page-vector/uaccess pins.
	 */
	unsigned pin_count;

	/*
	 * Nonzero while a locked range of some address space covers the page
	 * (object lock).
	 */
	unsigned locked;

	/*
	 * The file system holds storage for every byte of the page up to the
	 * end of file, so that a store through a mapping can be written back.
	 * Set by the owner of a fill before the page is published, or under
	 * the inode's I/O lock and the object lock; read under the object lock.
	 */
	unsigned backed;

	uint64_t dirty_generation;
	uint64_t write_generation;
	uint64_t write_dirty_generation;

	/* How many write-backs of the page have failed in a row (object lock). */
	uint16_t write_failures;

	/*
	 * The most pages a write that includes this page may take; 0 is no
	 * limit.  A write that fails for the page's own bytes makes it
	 * smaller (object lock).
	 */
	uint16_t write_limit;

	/*
	 * Counts the drops of ISYNCED (object lock), so that a mapping that
	 * synchronized the instruction stream sets it only if the bytes did
	 * not change while it mapped.
	 */
	unsigned isync_drops;

	uint64_t content_generation;
	struct vm_page *mappings;

	/*
	 * Links an orphan on its object's orphan list, a free descriptor on
	 * its slab, or a page in one caller's private batch.  A resident page
	 * is found only through the index below, never through this link.
	 */
	struct vm_object_page *next;

	/*
	 * The page's place on the clock of resident file pages, from its
	 * publication in the index to its removal from it (object-page.c).
	 */
	struct page_clock_node clock;

	/* Intrusive ordered lookup; page identity stays stable across rotations. */
	struct vm_object_page *index_left;
	struct vm_object_page *index_right;
	unsigned index_height;
	struct vm_object_page *dirty_previous;
	struct vm_object_page *dirty_next;
	unsigned dirty_linked;
};

/*
 * One page of storage carved into page descriptors (object-page.c).
 *
 * Descriptors are handed out from a slab's free list rather than allocated
 * one at a time, and a slab that still has a free descriptor stays on the
 * global list so the next allocation finds it without a search.
 */
struct vm_object_page_slab {
	struct kern_pmem memory;
	struct vm_object_page_slab *next;
	struct vm_object_page_slab *previous;
	struct vm_object_page *free_pages;
	unsigned used;
};

/*
 * Where the descriptors start in a slab: the header size rounded up so the
 * first descriptor is correctly aligned.
 */
#define VM_OBJECT_PAGE_SLAB_HEADER \
	((sizeof(struct vm_object_page_slab) + __alignof__(struct vm_object_page) - 1U) & \
	~(size_t)(__alignof__(struct vm_object_page) - 1U))

/*
 * How many descriptors a slab of the given page size holds: the walk that
 * carves the slab stops before the last descriptor that would not fit whole.
 * The commit books use it as the number of descriptors per metadata slab.
 */
#define VM_OBJECT_PAGE_SLAB_CAPACITY(page) \
	(((page) - VM_OBJECT_PAGE_SLAB_HEADER) / sizeof(struct vm_object_page))

struct vm_object {
	uint64_t registry_generation;

	/*
	 * When the object was last admitted or referenced, as a count under
	 * the registry lock; it breaks ties between equally cheap cache
	 * objects, the least recently used going first.
	 */
	uint64_t last_use;

	/*
	 * The cache's eviction floor when the object was last admitted or
	 * referenced, under the registry lock.  With the pages the object
	 * holds it ranks the object for eviction (object-cache.c).
	 */
	uint64_t cache_credit;
	/*
	 * One registry reference plus one reference for every mapped region.
	 */
	refcount_t refs;

	/*
	 * Protected by the VM object registry lock; zero permits retention.
	 */
	unsigned mapping_count;

	/*
	 * Operations in flight on the object.  Only an object that neither
	 * early release takes waits for them to end.  The last put of a
	 * registered file object leaves them; the end
	 * of the last operation then removes a marked object from the registry
	 * or hands it to the reaper.  The last put of an anonymous object
	 * leaves its pins as well, and the put of the last reference frees it.
	 */
	unsigned active_operations;

	/* Registry-protected subset owning only unpublished prefetch frames. */
	unsigned prefetch_operations;

	/*
	 * Lookup lifetime holds waiting for DETACHING to finish.
	 */
	unsigned registry_waiters;

	struct spinlock lock;
	struct wait_queue page_waitq;

	/*
	 * Under the object lock: the sleepers on page_waitq that a page's
	 * busy state alone keeps out (a reader's fault or copy, which a
	 * write-back of the page does not stop).  A pass that only writes
	 * back lets each page's busy state go before its I/O, and wakes the
	 * queue then only while one of them sleeps, so that the waiters for
	 * the end of the write-back do not wake for every page it takes.
	 */
	unsigned busy_waiters;

	/*
	 * Wakes inode lookups after final-mapping teardown leaves DETACHING.
	 */
	struct wait_queue registry_waitq;
	uint64_t generation;

	/*
	 * Authoritative EOF for faults/writeback while an object is published.
	 */
	off_t logical_size;

	uint64_t size_generation;
	uint64_t resize_generation;
	uint64_t content_generation;
	unsigned flags;

	/*
	 * Anonymous shared objects reserve their backing commitment once.  A
	 * fork adds mapping references without charging the same object again.
	 */
	size_t commit_size;
	/*
	 * file is retained for reads; write_file carries write capability.
	 */
	struct file *file;

	struct file *write_file;
	struct inode *inode;

	/* The resident pages, a balanced tree by offset; the only way to find them. */
	struct vm_object_page *page_index;

	/* How many pages page_index holds, under the object lock. */
	unsigned resident_pages;

	/*
	 * Under the object lock: the locked ranges that keep pages of the
	 * object (src/kern/vm/vm-lock-tree.h), how many of the resident pages
	 * they cover, and where the next search for a page to reclaim starts.
	 */
	struct vm_lock_range *lock_tree;
	unsigned locked_pages;
	uint64_t reclaim_offset;
	struct vm_object_page *dirty_pages;

	/*
	 * Under the object lock: the offsets every dirty page lies within,
	 * from the first byte of the lowest to the end of the highest.  They
	 * widen as pages join the dirty list and close only when it empties,
	 * so a page that left may still lie inside.
	 */
	off_t dirty_low;
	off_t dirty_high;

	/*
	 * Under the object lock: nonzero once a shared mapping that may be
	 * written has mapped one of the pages, until the last mapping goes.
	 * Without one, only a page on the dirty list has bytes to write.
	 */
	unsigned store_mapped;

	/*
	 * Resize-discarded pages retained only until pre-existing pins drain.
	 */
	struct vm_object_page *orphan_pages;

	int writeback_error;

	/*
	 * Under the object lock: how many times a page went clean with no
	 * barrier after its write, and how many of those a barrier has covered
	 * since.  While they differ, an msync() may not call the bytes durable.
	 */
	uint64_t unsettled;
	uint64_t settled;

	/* How many writes already made smaller have failed in a row (object lock). */
	unsigned write_fail_run;

	/*
	 * Under the object lock: why bytes were given up while a mapping could
	 * have stored them, until an msync() reports it.  Only the first
	 * msync() of all the mappings of the object is told.
	 */
	int lost_error;

	/*
	 * Under the object registry lock, for a shutdown that writes a mount's
	 * files: the number of the walk that last took the file, and how many
	 * walks have taken it, 0 for a file no walk has tried yet.
	 */
	unsigned shutdown_pass;
	unsigned shutdown_tries;

	/* The registry list: the next and previous published objects. */
	struct vm_object *next;
	struct vm_object *previous;

	/* The next object in the same inode hash bucket of the registry. */
	struct vm_object *hash_next;

	/*
	 * The next object in the reaper's write-back queue or destruction
	 * queue.  The registry lock protects it.
	 */
	struct vm_object *retire_next;
};

/*
 * One EOF-changing filesystem operation.  Begin/commit/abort are called with
 * inode->i_io_lock held.  Prepare is deliberately called without that lock:
 * it may wait for a fault or writeback which was already committed to taking
 * i_io_lock when begin published the transaction.
 */
struct vm_object_resize {
	struct inode *inode;
	off_t old_size;
	off_t target_size;
	uint64_t generation;
	unsigned active;
	unsigned prepared;
};

/*
 * A normal filesystem write and its resident MAP_SHARED cache update.  Begin
 * and finish run with inode->i_io_lock held.  Prepare drops that mutex while
 * it revokes PTEs and performs old-dirty writeback.  A positive backend result
 * is committed as exactly that prefix; a negative result is aborted.
 */
struct vm_object_content {
	/* Borrowed only during a successfully prepared delayed content commit. */
	struct writeback_ticket *writeback_ticket;
	struct inode *inode;
	struct vm_object_resize *resize_owner;
	off_t offset;
	size_t length;
	uint64_t generation;
	unsigned active;
	unsigned prepared;
};

struct backing_claim;
int vm_object_backing_busy(const struct backing_claim *);

/* Optional clean retention; prepare runs before inode/position locks. */
void vm_object_cache_prepare(struct file *file);
int vm_object_cache_pin(struct inode *inode, struct vm_object **result);
void vm_object_cache_unpin(struct vm_object *object);
/* Caller owns a cache pin and no page pointer; other page users exclude reclaim. */
size_t vm_object_cache_reclaim_pinned(struct vm_object *object, size_t target);
int vm_object_writeback_prepare(struct file *file, struct vm_object **result);
void vm_object_writeback_release(struct vm_object *object);
/*
 * The most pages a delayed write takes: a write that spans more goes to the
 * backend at once, and its caller need not prove the range's allocation.
 */
#define VM_OBJECT_DELAYED_PAGES 16U
/*
 * The most pages a delayed write takes on a file whose data the page cache
 * writes itself: one syscall chunk of 1 MiB, starting anywhere in a page.
 */
#define VM_OBJECT_DELAYED_PAGE_IO_PAGES 257U
/* The most pages a delayed write may take on the object. */
unsigned vm_object_delayed_pages(struct vm_object *object);
/* 1 when the page cache reads and writes the object's file data itself (the inode's data_map). */
int vm_object_page_io(struct vm_object *object);
int vm_object_content_prepare_delayed(struct vm_object_content *content, struct vm_object *object, struct writeback_ticket *ticket);
unsigned vm_object_cache_drain(struct mount *mount);
/* Drops an inode's idle cache-only object, as a removal leaves the inode without names. */
int vm_object_cache_discard_inode(struct inode *inode);
/* Closed admission required. NULL inode counts mount paths; otherwise inode paths. */
int vm_object_discard_mount_refs(struct mount *, struct inode *, unsigned *);
/* Commit only after closed admission and complete cross-layer preflight. */
int vm_object_discard_mount(struct mount *mount, uint64_t *dirty_bytes);

int
vm_object_get_shared(
	struct file *file,
	struct vm_object **result);

int
vm_object_create_anonymous(
	size_t size,
	struct vm_object **result);

void
vm_object_ref(
	struct vm_object *object);

void
vm_object_put(
	struct vm_object *object);

/*
 * What a store's reservation keeps while it holds no lock and no hold: a
 * mapping reference of the object and a reference of its write handle.
 */
struct vm_object_store_target {
	struct vm_object *object;
	struct file *file;
};

/*
 * Faults a page in and holds it.  store says the caller may store into the
 * page through what it does with the hold (a shared mapping that may be made
 * writable); such a fault also waits out a write-back, which a reader does not.
 * storable, unless NULL, reports whether a store into the held page has
 * storage to be written back to, as of the moment the hold was taken.
 */
int
vm_object_fault(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result);

/*
 * Pin object-page storage and its owner independently of reverse-mapping
 * metadata.  A page-vector uaccess pin may therefore survive concurrent
 * unmap/final vm_object_put.  Resize may orphan the old frame instead of
 * waiting for it; final detach waits for the accompanying operation/ref.
 * A pinned frame is read or modified through the helpers below so writes are
 * linearized against writeback/orphan publication.
 */
int
vm_object_page_pin(
	struct vm_object_page *page);

void
vm_object_page_unpin(
	struct vm_object_page *page);

int
vm_object_page_pin_read(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length);

int
vm_object_page_pin_write(
	struct vm_object_page *page,
	size_t offset,
	const void *buffer,
	size_t length);

/*
 * As vm_object_page_pin_read(), but EBUSY instead of waiting while a
 * transaction holds the page busy, as a write-back does while it revokes the
 * page's mappings; a page under write-back alone is copied at once.
 */
int
vm_object_page_pin_read_nowait(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length);

/*
 * Waits, holding a pin, until no transaction holds the page busy; a
 * write-back that only carries the page's bytes to the disk is not waited for.
 */
int
vm_object_page_pin_wait(
	struct vm_object_page *page);

/* Holds a cached page without waiting; store and storable are as for vm_object_fault(). */
int
vm_object_fault_resident(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result);

/*
 * Reports whether a store into a page has storage to be written back to,
 * and in *busy whether a transaction or a write-back holds the page.
 */
int
vm_object_page_storable(
	struct vm_object_page *page,
	int *busy);

/*
 * Reports whether a held page has to be mapped without write, so that the
 * first store into it faults and is counted as dirty data.
 */
int
vm_object_page_store_faults(
	struct vm_object_page *page);

/*
 * Counts a page a shared mapping is about to let stores into as dirty, and
 * returns the budget charged by this call, or NULL.  The caller holds the
 * page or the VM metadata lock.
 */
struct writeback_budget *
vm_object_store_note(
	struct vm_object_page *page);

/*
 * Takes what a store's reservation of an object's storage needs.  The caller
 * sees a region point at the object under the address space's lock; it does
 * not sleep.
 */
void
vm_object_store_target_take(
	struct vm_object *object,
	struct vm_object_store_target *target);

/* Gives a target back; it may sleep, so the caller holds nothing. */
void
vm_object_store_target_release(
	struct vm_object_store_target *target);

/*
 * Has the file system hold storage for the page at offset and notes it in
 * the resident pages it covers.  Reports the file system's errno when it
 * cannot, and ENXIO past the end of file.  The caller holds nothing but the
 * target.
 */
int
vm_object_store_reserve(
	const struct vm_object_store_target *target,
	off_t offset);

void
vm_object_fault_release(
	struct vm_object_page *page);

void
vm_object_mapping_add(
	struct vm_object_page *object_page,
	struct vm_page *mapping);

/*
 * Prepares the attributes of a mapping of a held object page: an executable
 * mapping of a page whose bytes the instruction stream already follows gets
 * HAL_SPACE_ISYNCED, and a mapping that may store into the page drops the
 * page's ISYNCED.  *stamp is what vm_object_page_map_done() checks.
 */
uint32_t
vm_object_page_map_attr(
	struct vm_object_page *page,
	uint32_t attr,
	unsigned *stamp);

/*
 * Records that a mapping prepared by vm_object_page_map_attr() was made:
 * an executable mapping that synchronized the instruction stream sets the
 * page's ISYNCED unless the bytes may have changed meanwhile.
 */
void
vm_object_page_map_done(
	struct vm_object_page *page,
	uint32_t attr,
	unsigned stamp);

void
vm_object_mapping_remove(
	struct vm_object_page *object_page,
	struct vm_page *mapping);
/*
 * VM reverse-mapping transactions use this only while vm_metadata and the
 * owning object's lock are both held.
 */
void
vm_object_mapping_remove_locked(
	struct vm_object_page *object_page,
	struct vm_page *mapping);

void
vm_object_mark_dirty(
	struct vm_object_page *page);

int
vm_object_sync_range(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags);

/* Lets the next msync() of a file tell that the file system gave up bytes written back before. */
void vm_object_content_lost(struct inode *inode, int error);

/* Caller-owned scratch allows an independent syncer to drain under pressure. */
int vm_object_sync_inode_buffer(struct inode *inode, void *scratch, size_t capacity);
int vm_object_sync_mount_buffer(struct mount *mount, void *scratch, size_t capacity);
/*
 * Background write-back of a mount's dirty pages for the device's writer:
 * no barrier per file (the caller syncs the mount after), objects with
 * nothing to write are passed over, and a file busy under its I/O lock is
 * left until the others are written, then waited for.
 */
int vm_object_writeback_mount(struct mount *mount, void *scratch, size_t capacity);
/*
 * Counts the dirty pages of a mount's files, for a shutdown that sees whether
 * a failing volume still takes any, and in *files the files that have one.
 */
uint64_t vm_object_mount_dirty_pages(struct mount *mount, uint64_t *files);

int
vm_object_sync_inode(
	struct inode *inode);

int
vm_object_write_inode_range(
	struct inode *inode,
	off_t offset,
	size_t size,
	int try_lock);

int
vm_object_inode_io_wait(
	struct inode *inode);

int
vm_object_inode_resize_active(
	struct inode *inode);

void
vm_object_write_hold(
	struct inode *inode);

int
vm_object_write_hold_wait(
	struct inode *inode);

void
vm_object_write_hold_end(
	struct inode *inode);

int
vm_object_content_read_begin(
	struct inode *inode);

void
vm_object_content_read_end(
	struct inode *inode);

/*
 * Registry snapshot used under i_io_lock to close the no-object fallback
 * race.  Returns one for a published cache, zero for none, or -errno.
 */
int
vm_object_cache_published(
	struct inode *inode);

int
vm_object_content_begin(
	struct file *file,
	off_t offset,
	size_t length,
	struct vm_object_resize *resize_owner,
	struct vm_object_content *content);

int
vm_object_content_prepare(
	struct vm_object_content *content);

void
vm_object_content_commit(
	struct vm_object_content *content,
	const void *buffer,
	size_t committed);

void
vm_object_content_abort(
	struct vm_object_content *content);
/*
 * Return ENOENT when no published cache exists; callers may then use the
 * backend while retaining i_io_lock.
 */
int
vm_object_read_coherent(
	struct inode *inode,
	off_t offset,
	void *buffer,
	size_t length,
	ssize_t *result);

int
vm_object_resize_begin(
	struct inode *inode,
	off_t target_size,
	struct vm_object_resize *resize);

int
vm_object_resize_prepare(
	struct vm_object_resize *resize);

void
vm_object_resize_commit(
	struct vm_object_resize *resize,
	off_t logical_size);

void
vm_object_resize_abort(
	struct vm_object_resize *resize);

int
vm_object_reclaim_one(void);

/*
 * Gives back one clean page of a file that nobody has used for a while,
 * mapped or not, without writing anything.
 *
 * A page in use loses its mappings first and is freed only if nobody came
 * back for it by the time the clock reaches it again.  Unless urgent is set a
 * new turn of the clock waits until some time after the last one began, so
 * that pages have a chance to be used between two looks.  Only the page-out
 * worker calls this, holding no lock.  Reports 0 when a page was freed and
 * ENOMEM when none was found within the call's bounds.
 */
int
vm_object_reclaim_mapped(
	int urgent);

unsigned
vm_object_count(void);

unsigned
vm_object_page_count(void);

/* Allocates one page-sized physical run for the VM layer. */
int vm_private_page_alloc(struct kern_pmem *memory);

#endif

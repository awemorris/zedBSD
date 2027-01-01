/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registry of shared objects and their lifetime: admission, lookup by
 * inode, references, generations and destruction.
 *
 * The last mapping of a registered file object is released even while
 * operations are in flight, because a pin held by another process does not end
 * with the releasing thread.  Unless the cache keeps a clean object, it stays
 * registered under the RELEASE_ON_IDLE mark.  When its last operation ends it
 * leaves the registry if it is clean, and the reaper thread then destroys it;
 * if it has something to write back, the reaper writes it back first.
 * No object's last put waits for another process's pin: an anonymous object
 * has no registry entry or write-back, so its last mapping is released at
 * once and the end of its last pin frees it.
 */

#include "kern/vm-object.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include "kern/vm-commit.h"
#include "kern/io-pool.h"
#include "kern/disk.h"
#include "kern/cache-memory.h"
#include "kern/writeback.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include "kern/lock.h"
#include "kern/swap.h"
#include <hal/hal.h>
#include <kern/pmem.h>
#include <limits.h>
#include "kern/sched.h"
#include "kern/clock.h"
#include "kern/thread.h"
#include "kern/process.h"
#include "kern/signal.h"
#include "kern/klog.h"
#include <uapi/signal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"

/*
 * The registry of shared objects, in most-recently-published order.
 *
 * A file-backed object lives here for as long as any mapping, cache
 * reference or write-back holds it, so a second mapping of the same inode
 * finds the object that already exists.
 */
struct vm_object *shared_objects VM_OBJECT_DATA;

/*
 * The registry's objects again, chained by the inode they cache.
 *
 * A file read or fault finds its inode's object here instead of walking
 * every published object with interrupts disabled.  The chains hold
 * exactly the objects of shared_objects, and change under the same lock.
 */
struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS] VM_OBJECT_DATA;

/*
 * How many objects the registry holds.
 */
unsigned object_count VM_OBJECT_DATA;

/*
 * The generation stamped on the object published next.
 *
 * It only ever increases, so a stale reference to a slot that has been
 * reused is recognized by the generation that came with it.
 */
uint64_t object_registry_generation VM_OBJECT_DATA;

/*
 * The use count stamped on an object each time it is admitted or referenced.
 *
 * It only ever increases under the registry lock, so the cache object with
 * the lowest stamp is the least recently used one.
 */
uint64_t object_use_generation VM_OBJECT_DATA;

/*
 * The cache's eviction floor: the rank of the last object it evicted.
 *
 * It only ever increases under the registry lock.  An object admitted or
 * referenced takes the floor as its credit, so its rank starts above that
 * of the object evicted last.
 */
uint64_t object_cache_floor VM_OBJECT_DATA;

/*
 * How many registry entries exist only because the page cache asked for them.
 *
 * These are bounded by VM_OBJECT_CACHE_OBJECTS: an optional admission is
 * refused once that many are already held.
 */
unsigned cache_objects VM_OBJECT_DATA;

/*
 * How many pages every object holds together.
 */
atomic_uint_t object_pages VM_OBJECT_DATA;

/*
 * The spin word that guards the registry above.
 *
 * It is taken raw rather than as a spinlock because the registry is walked
 * from contexts that must not block.
 */
static atomic_uint_t object_registry_lock VM_OBJECT_DATA;

/*
 * The objects waiting for the reaper to destroy them.
 *
 * An object joins this list when its last reference is put after it left the
 * registry under the DESTROY_DEFERRED mark, so that the destruction, which may
 * close files, never runs in the context of whoever put the reference.  The
 * list is chained through retire_next and the registry lock protects it.
 */
static struct vm_object *object_retire_list VM_OBJECT_DATA;

/*
 * The objects waiting for the reaper to write them back.
 *
 * An object joins this list when its last operation ends while it still has
 * something to write back; the list holds one reference for it.  The list is
 * chained through retire_next and the registry lock protects it.
 */
static struct vm_object *object_sync_list VM_OBJECT_DATA;

/*
 * The non-sleeping wakeup that tells the reaper one of the two lists above
 * has an entry.  It is registered once by the reaper's owner and the
 * registry lock protects it; NULL means nobody has registered yet.
 */
static void (*object_retire_notify)(void *) VM_OBJECT_DATA;

/*
 * The argument passed to object_retire_notify; valid for as long as the
 * notify function is registered.
 */
static void *object_retire_notify_argument VM_OBJECT_DATA;

/*
 * Optional collaborators.
 *
 * Each of these lives in a translation unit that some platforms leave out of
 * the kernel, so the reference is weak and every call site tests it first.
 */
extern bool hal_irq_disable(void) __attribute__((weak));
extern void hal_irq_enable(void) __attribute__((weak));
extern struct file *file_object_file(struct file *file) __attribute__((weak));

static int object_wait_registry_sequence(struct vm_object *object, uint64_t sequence);
static void object_wait_registry_waiters(struct vm_object *object);
static int object_reference_locked(struct vm_object *object, struct file *file, int cache_only);
static int vm_object_put_release_early_locked(struct vm_object *object);
static int vm_object_put_release_anonymous_locked(struct vm_object *object);
static unsigned object_release_idle_locked(struct vm_object *object);
static int object_sync_settle_locked(struct vm_object *object, int error, int record, struct file **writer);
static void object_sync_inode_end(struct vm_object *object, int error, int record);
static void object_destroy_now(struct vm_object *object);
static void object_retire_wake(void);
static void object_check_idle_locked(const struct vm_object *object);

/*
 * Admits shared mappings before a competing backing claim can be published.
 */
int
vm_object_get_shared(
	struct file *file,
	struct vm_object **result)
{
	struct backing_mutation_guard guard;
	struct inode *inode;
	int error;

	/* Validates the final content inode before reserving admission. */
	if (file == NULL || result == NULL)
		return EINVAL;

	/* Rejects files without an authoritative content inode. */
	inode = file_vm_inode(file);
	if (inode == NULL)
		return EINVAL;

	/* Keeps claim preparation out until the shared object becomes visible. */
	error = backing_mutation_begin_inode(inode, &guard);
	if (error != 0)
		return error;

	/* Publishes the mapping before releasing the admission reservation. */
	error = vm_object_get_shared_internal(file, result, 0);
	backing_mutation_end(&guard);

	/* Reports why the object could not be admitted. */
	if (error != 0)
		return error;

	/* Succeeded: the caller now holds the shared object. */
	return 0;
}

/*
 * Rejects cached shared objects that alias a retained backing-file claim.
 *
 * Admission is already closed by the claim before this registry inspection.
 */
int
vm_object_backing_busy(
	const struct backing_claim *claim)
{
	struct inode **inodes;
	struct vm_object *object;
	unsigned count;
	unsigned index;
	int error;
	int matched;
	bool enabled;

	/* Rejects incomplete queries before taking registry references. */
	if (claim == NULL)
		return EINVAL;

	/* Bounds temporary memory independently of concurrent registry growth. */
	inodes = kern_calloc(VM_OBJECT_BACKING_SNAPSHOT_MAX, sizeof(*inodes));
	if (inodes == NULL)
		return ENOMEM;

	/* Pins each content inode while its shared object remains registered. */
	count = 0;
	error = 0;
	enabled = vm_object_registry_lock();
	for (object = shared_objects; object != NULL; object = object->next) {
		/* Refuses an oversized snapshot instead of overlooking an alias. */
		if (count == VM_OBJECT_BACKING_SNAPSHOT_MAX) {
			error = EBUSY;
			break;
		}

		inodes[count] = object->inode;
		inode_ref(inodes[count]);
		count++;
	}

	vm_object_registry_unlock(enabled);

	/* Resolves sleeping FAT identities after dropping the registry spinlock. */
	for (index = 0; index < count && error == 0; index++) {
		/* Includes retained caches so stale writeback cannot cross formatting. */
		error = backing_claim_inode_matches(claim, inodes[index], &matched);
		if (error == 0 && matched)
			error = EBUSY;
	}

	/* Releases every inode even when an earlier comparison failed. */
	for (index = 0; index < count; index++)
		inode_release(inodes[index]);
	kern_free(inodes);

	/* Reports the alias that refused the admission. */
	if (error != 0)
		return error;

	/* Succeeded: no cached object aliases a retained claim. */
	return 0;
}

/*
 * Creates an anonymous shared object of a page-aligned size, charged
 * against the commit limit.
 */
int
vm_object_create_anonymous(
	size_t size,
	struct vm_object **result)
{
	struct vm_object *object;
	size_t offset_max;
	int error;

	/* The size must be a positive page multiple that an offset can hold. */
	if (sizeof(off_t) == sizeof(int64_t))
		offset_max = (size_t)INT64_MAX;
	else
		offset_max = (size_t)INT32_MAX;
	if (result == NULL ||
	    size == 0 ||
	    (size & (PAGE_SIZE - 1U)) != 0 ||
	    size > offset_max)
		return EINVAL;

	/* Charges the commitment and builds the object. */
	error = vm_commit_reserve(size);
	if (error != 0)
		return error;
	object = kern_calloc(1, sizeof(*object));
	if (object == NULL) {
		vm_commit_release(size);
		return ENOMEM;
	}

	/* Starts the object mapped once, empty, and at the first generation. */
	refcount_init(&object->refs, 1);
	object->mapping_count = 1;
	spin_init(&object->lock, LOCK_RANK_VM_OBJECT, "anonymous VM object");
	waitq_init(&object->page_waitq, "anonymous VM object page");
	waitq_init(&object->registry_waitq, "anonymous VM object lifetime");
	object->generation = 1;
	object->size_generation = 1;
	object->logical_size = (off_t)size;
	object->flags = VM_OBJECT_ANONYMOUS;
	object->commit_size = size;
	*result = object;

	/* Reports the new object. */
	return 0;
}

/*
 * Takes another mapping reference to a mapped object.
 */
void
vm_object_ref(
	struct vm_object *object)
{
	bool enabled;

	/* Ignores a missing object. */
	if (object == NULL)
		return;

	/* Only a mapped object can be shared further. */
	enabled = vm_object_registry_lock();
	if (object->mapping_count == 0)
		HAL_FATAL("referencing detached VM object");
	object->mapping_count++;
	refcount_get(&object->refs);
	vm_object_registry_unlock(enabled);
}

/* What vm_object_put_release_quiet_locked() decided. */
#define VM_OBJECT_QUIET_TEARDOWN	0
#define VM_OBJECT_QUIET_RELEASED	1
#define VM_OBJECT_QUIET_NEEDS_ROOM	2

/* How many times one put makes room in the cache before it waits. */
#define VM_OBJECT_PUT_ROOM_ATTEMPTS	2

/*
 * Releases the last mapping of a clean file object without teardown.
 *
 * The caller holds the registry lock and has seen one mapping and an
 * operation in flight.  When the object has nothing to write back (no
 * dirty page, no failure, no writer handle) and the cache keeps it, the
 * mapping goes at once and the object stays registered for the operations'
 * owners and for the next mapper.  Returns VM_OBJECT_QUIET_TEARDOWN,
 * changing nothing, when the cache does not take the object; the caller
 * then chooses between the early release and the final teardown, and keeps
 * the mapping's reference, which it puts after the registry lock.
 * Returns VM_OBJECT_QUIET_NEEDS_ROOM, also changing nothing, when the
 * object is clean and the cache would keep it but is full: the caller may
 * make room outside the lock and ask again.
 */
static int
vm_object_put_release_quiet_locked(
	struct vm_object *object)
{
	unsigned long irq;
	int quiet;
	int needs_room;
	int cacheable;

	/* Only a registered file object that no teardown has taken. */
	if (object->file == NULL ||
	    (object->flags & (VM_OBJECT_REGISTERED | VM_OBJECT_DETACHING)) !=
	    VM_OBJECT_REGISTERED)
		return VM_OBJECT_QUIET_TEARDOWN;

	/* An object the cache never keeps is torn down, held by it or not. */
	cacheable = vm_object_inode_cacheable(object->inode);
	if (!cacheable)
		return VM_OBJECT_QUIET_TEARDOWN;

	/* Without a cache hold nothing would ever retire the object. */
	needs_room = 0;
	if ((object->flags & VM_OBJECT_CACHE_REFERENCE) == 0) {
		/* A full cache keeps it only once an entry has gone. */
		if (cache_objects >= VM_OBJECT_CACHE_OBJECTS)
			needs_room = 1;
	}

	/* Anything to write back is the final teardown's work. */
	irq = spin_lock_irqsave(&object->lock);
	quiet = object->writeback_error == 0 &&
	    object->write_file == NULL &&
	    !vm_object_has_dirty_pages_locked(object);
	if (quiet && !needs_room) {
		object->store_mapped = 0;
		object->lost_error = 0;
	}
	spin_unlock_irqrestore(&object->lock, irq);
	if (!quiet)
		return VM_OBJECT_QUIET_TEARDOWN;

	/* A clean object waits for the cache to give up an entry. */
	if (needs_room)
		return VM_OBJECT_QUIET_NEEDS_ROOM;

	/* Drops the mapping, and admits the object to the cache if needed. */
	object->mapping_count = 0;
	if ((object->flags & VM_OBJECT_CACHE_REFERENCE) == 0) {
		object->flags |= VM_OBJECT_CACHE_REFERENCE;
		cache_objects++;
	}
	vm_object_cache_mark_used_locked(object);

	/* Reports the released mapping. */
	return VM_OBJECT_QUIET_RELEASED;
}

/*
 * Releases the last mapping of a registered file object without waiting.
 *
 * The caller holds the registry lock.  It has seen one mapping and an
 * operation in flight.  The operation may be a pin some other process holds,
 * a background pass, fsync, sync or the reaper's write-back, a pin of the
 * cache's read, a prefetch or a reclaim.  None of them ends with this
 * thread's progress, so waiting for it could never be interrupted.  The
 * mapping goes at once, whether or not the object has
 * something to write back, and the object stays registered under the
 * RELEASE_ON_IDLE mark; the end of its last operation decides whether it
 * leaves the registry or goes to the reaper to be written back.  An object
 * with a cache reference and nothing to write back needs no mark, because the
 * cache keeps it registered.  A writer handle stays open: the write-back that
 * needs it comes later, from the reaper after the last operation ends, from
 * the background passes, or from fsync, sync, unmount and reclaim.  A pin that
 * is still held therefore means that the last unmap does not itself write the
 * object back; the dirty pages of every mapping were already noted before
 * the mapping went, and a store through a pin marks its page dirty on its
 * own, so no mapped-store flag has to survive.  Every condition is read again
 * here, because the caller may have dropped the registry lock to make room
 * in the cache.  Returns 1 when the mapping was released and 0, changing
 * nothing, when the caller must wait or tear the object down.
 */
static int
vm_object_put_release_early_locked(
	struct vm_object *object)
{
	unsigned long irq;
	unsigned flags;
	int clean;

	/* Only a file object has an inode to be written back to. */
	if (object->file == NULL)
		return 0;

	/* Only a registered object that no teardown or earlier release has taken. */
	flags = object->flags;
	flags &= VM_OBJECT_ANONYMOUS | VM_OBJECT_REGISTERED |
	    VM_OBJECT_DETACHING | VM_OBJECT_RELEASE_ON_IDLE;
	if (flags != VM_OBJECT_REGISTERED)
		return 0;

	/* Only the last mapping, with an operation that this thread cannot end. */
	if (object->mapping_count != 1)
		return 0;
	if (object->active_operations == 0)
		return 0;

	/* Notes whether anything is left to write back; no mapping can store any more. */
	irq = spin_lock_irqsave(&object->lock);

	clean = object->writeback_error == 0 &&
	    object->write_file == NULL &&
	    !vm_object_has_dirty_pages_locked(object);
	object->store_mapped = 0;
	object->lost_error = 0;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Drops the mapping; the operations keep the object registered. */
	object->mapping_count = 0;

	/*
	 * A cache reference keeps a clean object that the cache may hold;
	 * anything else gets the mark.
	 */
	if ((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0 &&
	    vm_object_inode_cacheable(object->inode)) {
		vm_object_cache_mark_used_locked(object);
		if (!clean)
			object->flags |= VM_OBJECT_RELEASE_ON_IDLE;
	} else {
		object->flags |= VM_OBJECT_RELEASE_ON_IDLE;
	}

	/* Reports the released mapping. */
	return 1;
}

/*
 * Releases the last mapping of an anonymous object without waiting.
 *
 * The caller holds the registry lock and no object lock.  It has seen one
 * mapping and an operation in flight.  An operation left at the last mapping
 * of an anonymous object is a pin with a reference of its own, and a pin that
 * another process holds does not end with this thread's progress, so waiting
 * for it could never be interrupted.  The mapping goes at once and DETACHING
 * is set, which refuses new operations and pins.  No registry entry, mark,
 * write-back or file is involved, because an anonymous object has none, and
 * nothing is queued for the reaper: the end of the last pin drops the last
 * reference, and that put frees the pages and the commitment, which takes
 * spin locks only.  The reference of the mapping is the caller's to put: it
 * puts it under the registry lock, while the pins still hold theirs.  Returns 1 when the mapping was released and 0,
 * changing nothing, when the caller must tear the object down or drop one
 * mapping among others.
 */
static int
vm_object_put_release_anonymous_locked(
	struct vm_object *object)
{
	unsigned long irq;

	/* Only an anonymous object that no teardown has taken. */
	if ((object->flags & (VM_OBJECT_ANONYMOUS | VM_OBJECT_DETACHING)) !=
	    VM_OBJECT_ANONYMOUS)
		return 0;

	/* Only the last mapping, with an operation that this thread cannot end. */
	if (object->mapping_count != 1)
		return 0;
	if (object->active_operations == 0)
		return 0;

	/* No mapping can store into a page any more. */
	irq = spin_lock_irqsave(&object->lock);
	object->store_mapped = 0;
	object->lost_error = 0;
	spin_unlock_irqrestore(&object->lock, irq);

	/* Drops the mapping and refuses new operations while the pins last. */
	object->mapping_count = 0;
	object->flags |= VM_OBJECT_DETACHING;

	/* Reports the released mapping. */
	return 1;
}

/*
 * Drops a mapping reference, tearing the object down with the last.
 *
 * The final drop writes every dirty page back and then either unlinks
 * and destroys the object or retains it for a later writeback.
 */
void
vm_object_put(
	struct vm_object *object)
{
	struct file *write_file;
	int error;
	int removed;
	int anonymous;
	bool enabled;
	uint64_t sequence;
	unsigned long irq;
	int clean;
	int dirty;
	int destroyable;
	int last;
	int quiet;
	int room_attempts;
	int evicted;
	int released;

	/* Starts with nothing unlinked and no writer to close. */
	removed = 0;
	write_file = NULL;
	room_attempts = 0;

	/* Ignores a missing object. */
	if (object == NULL)
		return;
	anonymous = (object->flags & VM_OBJECT_ANONYMOUS) != 0;

retry_mapping:
	/*
	 * Keep the final mapping reference published while older metadata
	 * users drain.  A racing mapper may safely join this still-live
	 * object; in that case the retried put becomes an ordinary non-final
	 * reference drop.
	 */
	enabled = vm_object_registry_lock();
	if (object->mapping_count == 0)
		HAL_FATAL("VM object mapping reference underflow");

	/*
	 * A file object in the registry lets its last mapping go without
	 * waiting while any operation is in flight.  The quiet release drops
	 * the mapping of a clean object that the cache keeps, and the early
	 * release below drops the others.  No object waits for another
	 * process's pin.
	 */
	quiet = VM_OBJECT_QUIET_TEARDOWN;
	if (!anonymous && object->mapping_count == 1 &&
	    object->active_operations != 0)
		quiet = vm_object_put_release_quiet_locked(object);
	if (quiet == VM_OBJECT_QUIET_RELEASED) {
		vm_object_registry_unlock(enabled);
		if (refcount_put(&object->refs))
			HAL_FATAL("mapped VM object lost registry reference");
		return;
	}

	/*
	 * Only a full cache stands between this clean object and that early
	 * drop, and the operations in flight do not end with this thread.  One
	 * entry makes room, outside the registry lock as the eviction takes
	 * it, and the drop is asked again; a few rounds cover a racing mapper
	 * that takes the room first.
	 */
	if (quiet == VM_OBJECT_QUIET_NEEDS_ROOM &&
	    room_attempts < VM_OBJECT_PUT_ROOM_ATTEMPTS) {
		room_attempts++;
		vm_object_registry_unlock(enabled);
		evicted = vm_object_cache_evict_one(NULL);
		if (evicted)
			goto retry_mapping;
		enabled = vm_object_registry_lock();
	}

	/*
	 * A registered file object that the cache did not take lets its last
	 * mapping go as well, whether or not it has something to write back,
	 * and waits for no operation: the operations in flight do not end with
	 * this thread's progress.  The mark the file object keeps makes the end
	 * of its last operation take it out of the registry, or hand it to the
	 * reaper to be written back.  An anonymous object has nothing to write
	 * back and no registry entry, so it keeps no mark: its mapping goes,
	 * and the last reference, dropped by the end of the last pin, frees it.
	 */
	if (anonymous)
		released = vm_object_put_release_anonymous_locked(object);
	else
		released = vm_object_put_release_early_locked(object);
	if (released) {
		/*
		 * Under the registry lock: the pins still hold their own
		 * references, and after the lock the end of the last pin
		 * could make this put the last one.
		 */
		last = refcount_put(&object->refs);
		vm_object_registry_unlock(enabled);
		if (last)
			HAL_FATAL("mapped VM object lost its last reference early");
		return;
	}

	/*
	 * Waits for the operations in flight before releasing the last mapping.
	 * Neither early release takes an object that reaches this wait, so it
	 * is only a last resort.
	 */
	if (object->mapping_count == 1 && object->active_operations != 0) {
		sequence = waitq_sequence(&object->registry_waitq);
		vm_object_registry_unlock(enabled);
		error = object_wait_registry_sequence(object, sequence);
		if (error != 0 && error != EAGAIN)
			HAL_FATAL("VM object operation drain wait failed");
		goto retry_mapping;
	}

	/*
	 * An ordinary drop leaves the object mapped and alive.  Its reference
	 * goes with the mapping, under the registry lock: let go after the
	 * lock, another thread's drop of the last mapping could tear the
	 * object down in between and leave this reference the last one.
	 */
	object->mapping_count--;
	if (object->mapping_count != 0) {
		last = refcount_put(&object->refs);
		vm_object_registry_unlock(enabled);
		if (last)
			HAL_FATAL("mapped VM object lost registry reference");
		return;
	}

	if ((object->flags & VM_OBJECT_DETACHING) != 0)
		HAL_FATAL("VM object entered final teardown twice");

	/* A joining mapper clears the release mark, so a marked object never gets here. */
	if ((object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0)
		HAL_FATAL("released VM object entered final teardown");

	/* With the last mapping gone, no mapping can store into a page, and none is left to tell of a loss. */
	irq = spin_lock_irqsave(&object->lock);
	object->store_mapped = 0;
	object->lost_error = 0;
	spin_unlock_irqrestore(&object->lock, irq);

	/*
	 * Reclassify the last mapping reference as an explicit teardown hold.
	 * Registry lookup may now wait without either reviving this object
	 * during writeback or racing its destruction.
	 */
	object->flags |= VM_OBJECT_DETACHING;
	refcount_get(&object->refs);
	vm_object_registry_unlock(enabled);
	if (refcount_put(&object->refs))
		HAL_FATAL("VM object teardown lost registry reference");

	/*
	 * DETACHING excludes new mappings, so final writeback does not need
	 * the cross-vm metadata lock which a waiting mapper may already hold.
	 * An object with nothing dirty has nothing to write back, and the walk
	 * over its pages is skipped: a short process that only read a large
	 * library would otherwise pay for every page.  No page is busy either:
	 * the wait above left the object without an operation in flight, and
	 * DETACHING, set under the registry lock in the same step, keeps a new
	 * operation from starting.  A page is busy, written back or held only
	 * inside an operation, or inside a fault of a mapping, which a region
	 * keeps held; this object has neither, so the walk for one is made by a
	 * test kernel only, and object_destroy_now() stops on one in any kernel.
	 */
	irq = spin_lock_irqsave(&object->lock);
	dirty = vm_object_has_dirty_pages_locked(object);
	object_check_idle_locked(object);
	spin_unlock_irqrestore(&object->lock, irq);
	clean = 1;
	if (dirty)
		clean = 0;
	error = 0;
	if (!clean)
		error = vm_object_sync_range_internal(object, 0, SIZE_MAX, MS_SYNC, 1, 0, 0);

	/*
	 * A file object that its last mapping is leaving stays as a cache
	 * object, so the next process that maps the same file finds its pages;
	 * the cache object that is cheapest to lose makes room when the cache
	 * is full (vm_object_cache_evict_one).  An object without a read
	 * handle cannot be kept.
	 */
	if (!anonymous && error == 0 &&
	    (object->flags & VM_OBJECT_CACHE_REFERENCE) == 0 &&
	    object->file != NULL &&
	    vm_object_inode_cacheable(object->inode) &&
	    cache_objects >= VM_OBJECT_CACHE_OBJECTS)
		(void)vm_object_cache_evict_one(NULL);

	/* Unlinks a clean object, or retains one that still has dirty pages. */
	enabled = vm_object_registry_lock();
	if (object->mapping_count != 0 ||
	    (object->flags & VM_OBJECT_DETACHING) == 0)
		HAL_FATAL("VM object teardown state changed during writeback");

	/* Admits the leaving object to the cache when there is room for it. */
	destroyable = vm_object_can_destroy(object);
	if (!anonymous && error == 0 &&
	    (object->flags & VM_OBJECT_CACHE_REFERENCE) == 0 &&
	    object->file != NULL &&
	    cache_objects < VM_OBJECT_CACHE_OBJECTS &&
	    destroyable && vm_object_inode_cacheable(object->inode)) {
		object->flags |= VM_OBJECT_CACHE_REFERENCE;
		cache_objects++;
		vm_object_cache_mark_used_locked(object);
	}
	if (!anonymous && error == 0 && vm_object_cache_retainable(object)) {
		object->flags &= ~VM_OBJECT_DETACHING;
		write_file = object->write_file;
		object->write_file = NULL;
	} else if (error == 0 && vm_object_can_destroy(object)) {
		if (anonymous) {
			removed = 1;
		} else {
			removed = vm_object_unlink_locked(object);
			if (!removed)
				HAL_FATAL("detaching VM object left registry unexpectedly");
		}
	} else {
		if (anonymous)
			HAL_FATAL("anonymous VM object teardown could not complete");
		vm_object_retain(object, error);
		object->flags &= ~VM_OBJECT_DETACHING;
	}

	vm_object_registry_unlock(enabled);

	/* Releases the waiters, and drains them before the object disappears. */
	vm_object_wake_registry_waiters(object);
	if (removed)
		object_wait_registry_waiters(object);
	if (removed && !anonymous && refcount_put(&object->refs))
		HAL_FATAL("VM object registry reference was last unexpectedly");

	/* Closes the former mapping writer outside all registry and object locks. */
	if (write_file != NULL)
		(void)file_close(write_file);

	/* Drop the explicit teardown lifetime reference. */
	if (refcount_put(&object->refs))
		vm_object_destroy(object);
}

/*
 * Finds or creates the admitted shared object, taking a mapping reference.
 *
 * A writable file becomes the object's writeback file when it has none.
 * An object in final teardown is waited for and the lookup retried.
 */
int
vm_object_get_shared_internal(
	struct file *file,
	struct vm_object **result,
	int cache_only)
{
	struct vm_object *object;
	struct file *obj_file;
	struct inode *inode;
	int error;
	int file_flags;
	int file_writable;
	int writable;
	bool enabled;
	uint64_t sequence;
	struct vm_object *existing;
	unsigned bucket;
	unsigned mount_unsettled;

	/* Rejects a missing file or result, or a file without an inode. */
	if (file == NULL || result == NULL)
		return EINVAL;

	inode = file_vm_inode(file);
	if (inode == NULL)
		return EINVAL;

	/* An optional cache of data the filesystem keeps in memory would only hold a second copy. */
	if (cache_only && !vm_object_inode_cacheable(inode))
		return EOPNOTSUPP;

	/*
	 * Selects the keeper's plain handle when present so VM retention does
	 * not pin the guarded handle, while checking writability against the
	 * caller's own open flags.
	 */
	obj_file = file;
	if (file_object_file != NULL)
		obj_file = file_object_file(file);

	/* Notes whether this handle could serve as the object's writer. */
	file_flags = file_status_flags_get(file);
	file_writable = file_access_writable(file_flags);
	writable = 0;
	if (!cache_only &&
	    file_writable &&
	    obj_file != NULL &&
	    obj_file->f_ops != NULL &&
	    obj_file->f_ops->pwrite != NULL)
		writable = 1;

retry_lookup:
	/* Joins a published object, waiting out one that is detaching. */
	enabled = vm_object_registry_lock();
	for (object = object_hash[vm_object_hash_index(inode)]; object != NULL;
	     object = object->hash_next) {
		if (object->inode != inode)
			continue;
		if ((object->flags & VM_OBJECT_DETACHING) != 0) {
			sequence = waitq_sequence(&object->registry_waitq);

			/* Pins an object which may be unlinked before wakeup. */
			object->registry_waiters++;
			if (object->registry_waiters == 0)
				HAL_FATAL("VM object registry waiter overflow");

			refcount_get(&object->refs);

			vm_object_registry_unlock(enabled);

			error = vm_object_wait_registry_transition(object, sequence);
			if (error != 0 && error != EAGAIN)
				return error;

			goto retry_lookup;
		}

		error = object_reference_locked(object, file, cache_only);
		if (error == 0)
			*result = object;

		vm_object_registry_unlock(enabled);

		return error;
	}

	vm_object_registry_unlock(enabled);

	/* Builds a new object holding the registry and the caller's references. */
	object = kern_calloc(1, sizeof(*object));
	if (object == NULL)
		return ENOMEM;

	/* Starts at the first generation, holding the registry and the caller. */
	refcount_init(&object->refs, 2);
	object->mapping_count = cache_only ? 0 : 1;
	spin_init(&object->lock, LOCK_RANK_VM_OBJECT, "VM object");
	waitq_init(&object->page_waitq, "VM object page");
	waitq_init(&object->registry_waitq, "VM object registry");
	object->generation = 1;
	object->inode = inode;

	/* An optional cache opens its own read handle on the same inode. */
	if (cache_only) {
		if (file->f_path.p_inode == NULL) {
			vm_object_destroy(object);
			return EOPNOTSUPP;
		}

		error = file_open_resolved_class(&file->f_path,
		    O_RDONLY | O_NOFOLLOW, &object->file, 0);
		if (error != 0) {
			vm_object_destroy(object);
			return error;
		}

		/* Restarts when the handle no longer names the inode it did. */
		if (file_vm_inode(object->file) != inode) {
			vm_object_destroy(object);
			return EAGAIN;
		}
	} else {
		object->file = obj_file;
		file_ref(obj_file);
	}

	/* Keeps the caller's writer when the object may have to flush pages. */
	if (writable) {
		object->write_file = obj_file;
		file_ref(obj_file);
	}

	/* Another CPU may have published the inode while allocation slept. */
	enabled = vm_object_registry_lock();
	for (existing = object_hash[vm_object_hash_index(inode)]; existing != NULL;
	     existing = existing->hash_next) {
		if (existing->inode != inode)
			continue;

		if ((existing->flags & VM_OBJECT_DETACHING) != 0) {
			sequence = waitq_sequence(&existing->registry_waitq);
			existing->registry_waiters++;
			if (existing->registry_waiters == 0)
				HAL_FATAL("VM object registry waiter overflow");

			/* Waits out the transition the existing object is in, then looks again. */
			refcount_get(&existing->refs);
			vm_object_registry_unlock(enabled);
			vm_object_destroy(object);
			error = vm_object_wait_registry_transition(existing, sequence);
			if (error != 0 && error != EAGAIN)
				return error;

			goto retry_lookup;
		}

		error = object_reference_locked(existing, file, cache_only);
		vm_object_registry_unlock(enabled);
		vm_object_destroy(object);

		if (error == 0)
			*result = existing;

		return error;
	}

	/* Refuses optional admission before publishing any registry ownership. */
	if (cache_only && cache_objects == VM_OBJECT_CACHE_OBJECTS) {
		vm_object_registry_unlock(enabled);
		vm_object_destroy(object);
		return ENOMEM;
	}

	/* Refuses an unrepresentable registry identity before publication. */
	if (object_registry_generation == UINT64_MAX) {
		vm_object_registry_unlock(enabled);
		vm_object_destroy(object);
		return EOVERFLOW;
	}

	object->registry_generation = ++object_registry_generation;
	vm_object_cache_mark_used_locked(object);

	/* Takes over the barrier that the file's last object still owed, or may have owed before its inode left memory. */
	mount_unsettled = 0;
	if (inode->i_mount != NULL)
		mount_unsettled = __atomic_load_n(&inode->i_mount->m_vm_unsettled, __ATOMIC_ACQUIRE);
	if (inode->i_vm_unsettled != 0 || mount_unsettled != 0) {
		object->unsettled = 1;
		inode->i_vm_unsettled = 0;
	}

	/* Publishes the new object with the inode's current end of file. */
	vm_object_initialize_eof_locked(object, inode);
	if (cache_only) {
		object->flags |= VM_OBJECT_CACHE_REFERENCE;
		object->active_operations++;
		cache_objects++;
	}

	/* Links the object into the registry list. */
	bucket = vm_object_hash_index(inode);
	object->previous = NULL;
	object->next = shared_objects;
	if (shared_objects != NULL)
		shared_objects->previous = object;
	shared_objects = object;

	/* Links it into its inode's hash chain. */
	object->hash_next = object_hash[bucket];
	object_hash[bucket] = object;
	object->flags |= VM_OBJECT_REGISTERED;
	object_count++;
	vm_object_registry_unlock(enabled);
	*result = object;

	/* Reports the new object. */
	return 0;
}

/*
 * Takes the registry lock with interrupts disabled, reporting whether they
 * were enabled.
 */
bool
vm_object_registry_lock(
	void)
{
	bool enabled;

	/* Disables interrupts where the HAL provides the routine. */
	if (hal_irq_disable != NULL)
		enabled = hal_irq_disable();
	else
		enabled = false;

	/* Spins until the registry is this owner's. */
	while (!atomic_try_acquire_zero(&object_registry_lock))
		hal_compiler_barrier();

	/* Reports the interrupt state the unlock has to restore. */
	return enabled;
}

/*
 * Releases the registry lock and restores the interrupt state.
 */
void
vm_object_registry_unlock(
	bool enabled)
{
	atomic_store_release(&object_registry_lock, 0);
	if (enabled && hal_irq_enable != NULL)
		hal_irq_enable();
}

/*
 * Finds the object of an inode; the caller holds the registry lock.
 */
struct vm_object *
vm_object_find_by_inode_locked(
	struct inode *inode)
{
	struct vm_object *object;

	/* Walks the inode's hash chain to its object. */
	for (object = object_hash[vm_object_hash_index(inode)]; object != NULL;
	     object = object->hash_next) {
		if (object->inode == inode)
			return object;
	}

	/* Reports an inode the registry holds no object for. */
	return NULL;
}

/*
 * Waits for a teardown transition, then drops the waiter's pin taken under
 * the registry lock.
 */
int
vm_object_wait_registry_transition(
	struct vm_object *object,
	uint64_t sequence)
{
	int error;
	int wake;
	bool enabled;

	error = object_wait_registry_sequence(object, sequence);
	enabled = vm_object_registry_lock();
	if (object->registry_waiters == 0)
		HAL_FATAL("VM object registry waiter counter underflow");

	/* Keeps the waiter's lifetime pin through its final wakeup. */
	object->registry_waiters--;
	wake = object->registry_waiters == 0;
	vm_object_registry_unlock(enabled);

	if (wake)
		vm_object_wake_registry_waiters(object);
	if (refcount_put(&object->refs))
		vm_object_destroy(object);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Wakes everyone waiting on an object's registry state.
 */
void
vm_object_wake_registry_waiters(
	struct vm_object *object)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&object->lock);

	waitq_wake_all(&object->registry_waitq);

	spin_unlock_irqrestore(&object->lock, irq);
}

/*
 * Counts an operation on an object that is not detaching.
 */
int
vm_object_operation_begin(
	struct vm_object *object)
{
	bool enabled;

	/* Refuses to start work on an object that is tearing down. */
	enabled = vm_object_registry_lock();
	if ((object->flags & VM_OBJECT_DETACHING) != 0) {
		vm_object_registry_unlock(enabled);
		return EBUSY;
	}

	/* Counts this operation so that teardown waits for it. */
	object->active_operations++;
	if (object->active_operations == 0)
		HAL_FATAL("VM object operation counter overflow");
	vm_object_registry_unlock(enabled);

	/* Reports the started operation. */
	return 0;
}

/*
 * Counts an operation down, waking a final put waiting for the last.
 *
 * The end of the last operation of a marked object takes it out of the
 * registry, or queues it for the reaper to write back.
 */
void
vm_object_operation_end(
	struct vm_object *object)
{
	unsigned ended;
	bool enabled;

	/* Drops the operation, deciding the object's fate when it was the last. */
	enabled = vm_object_registry_lock();

	ended = vm_object_operation_end_locked(object);

	vm_object_registry_unlock(enabled);

	/* Finishes the work that has to happen outside every lock. */
	vm_object_operation_end_finish(object, ended);
}

/*
 * Counts an operation down under the registry lock.
 *
 * The caller holds the registry lock, and the inode's VM lock if it likes, but
 * no object lock.  When this was the last operation the function takes a
 * temporary reference that keeps the object alive until the finish step, and
 * lets a marked object leave the registry or join the reaper's queue.  The
 * return value says what the finish step owes: see VM_OBJECT_END_IDLE.
 */
unsigned
vm_object_operation_end_locked(
	struct vm_object *object)
{
	unsigned ended;

	/* Refuses to count an operation that nobody started. */
	if (object->active_operations == 0)
		HAL_FATAL("VM object operation counter underflow");

	/* Drops the operation; any operation left means nothing more to do. */
	object->active_operations--;
	if (object->active_operations != 0)
		return 0;

	/* Pins the object through the finish step, then lets a marked one retire. */
	refcount_get(&object->refs);

	ended = VM_OBJECT_END_IDLE;
	ended |= object_release_idle_locked(object);

	/* Reports what the finish step owes. */
	return ended;
}

/*
 * Completes an operation end outside every lock.
 *
 * It wakes the registry waiters, notifies the reaper of queued work, puts the
 * registry's reference of an object that left the registry, and puts the
 * temporary reference of the last operation.
 */
void
vm_object_operation_end_finish(
	struct vm_object *object,
	unsigned ended)
{
	/* Nothing is owed when other operations were still in flight. */
	if (ended == 0)
		return;

	/* Every other outcome starts with the last operation ending. */
	if ((ended & VM_OBJECT_END_IDLE) == 0)
		HAL_FATAL("VM object left the registry without its last operation");

	/* Releases whoever waited for the object to fall idle. */
	vm_object_wake_registry_waiters(object);

	/* Tells the reaper that the object waits for its write-back. */
	if ((ended & VM_OBJECT_END_QUEUED) != 0)
		object_retire_wake();

	/* The registry's reference goes with the registry entry. */
	if ((ended & VM_OBJECT_END_UNLINKED) != 0) {
		if (refcount_put(&object->refs))
			HAL_FATAL("VM object registry reference was last unexpectedly");
	}

	/* Drops the temporary reference of the last operation. */
	if (refcount_put(&object->refs))
		vm_object_destroy(object);
}

/*
 * Advances an object's generation, skipping zero; the caller holds the
 * object lock.
 */
uint64_t
vm_object_next_generation(
	struct vm_object *object)
{
	object->generation++;

	if (object->generation == 0)
		object->generation++;

	return object->generation;
}

/*
 * Advances an inode's resize generation, skipping zero.
 */
uint64_t
vm_object_next_inode_resize_generation_locked(
	struct inode *inode)
{
	inode->i_vm_resize_generation++;

	if (inode->i_vm_resize_generation == 0)
		inode->i_vm_resize_generation++;

	return inode->i_vm_resize_generation;
}

/*
 * Advances an inode's content generation, skipping zero.
 */
uint64_t
vm_object_next_inode_content_generation_locked(
	struct inode *inode)
{
	inode->i_vm_content_generation++;

	if (inode->i_vm_content_generation == 0)
		inode->i_vm_content_generation++;

	return inode->i_vm_content_generation;
}

/*
 * Checks that an unmapped object with no operation in flight has no busy page.
 *
 * A page is busy, under write-back or held only inside an operation (the
 * operation sets the state and clears it before it ends, and a pin counts as
 * one), or inside a fault of a mapping (the fault holds the page while the
 * region it runs in is held, and the region keeps the mapping).  An object
 * that is unmapped and has no operation has therefore nothing busy, and the
 * callers do not walk its pages to find out, which for a large object holds
 * the interrupts off for a long time.  A test kernel makes the walk and stops
 * on a page that breaks the rule, as a page freed with the object while it is
 * busy would be used afterwards; object_destroy_now() stops on it in any
 * kernel.  The caller holds the object lock.
 */
static void
object_check_idle_locked(
	const struct vm_object *object)
{
#ifdef KERN_TEST_CHECKPOINTS
	/* The rule rests on the mapping count, so a mapped object is no caller. */
	if (object->mapping_count != 0)
		HAL_FATAL("busy check of a mapped VM object");
	if (vm_object_has_busy_pages_locked(object))
		HAL_FATAL("idle VM object has a busy page");
#else
	(void)object;
#endif
}

/*
 * Tests whether an unmapped object is clean and idle enough to destroy.
 *
 * The caller holds the registry lock, which guards the count of operations.
 * An unmapped object without an operation in flight has no busy page (see
 * object_check_idle_locked); it is unmapped here, so only an object with an
 * operation has its pages walked.
 */
int
vm_object_can_destroy(
	struct vm_object *object)
{
	unsigned long irq;
	int result;

	/* A mapped object, or one holding a failure, is never destroyable. */
	if (object->mapping_count != 0 || object->writeback_error != 0)
		return 0;

	/* Requires every page to be clean and idle. */
	irq = spin_lock_irqsave(&object->lock);

	result = !vm_object_has_dirty_pages_locked(object);
	if (result) {
		if (object->active_operations == 0)
			object_check_idle_locked(object);
		else
			result = !vm_object_has_busy_pages_locked(object);
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports whether the object may be destroyed. */
	return result;
}

/*
 * Removes a destroyable object from the registry; the caller holds the
 * registry lock.
 */
int
vm_object_unlink_locked(
	struct vm_object *object)
{
	struct vm_object **link;
	unsigned long irq;
	unsigned bucket;

	/* Refuses to unlink an object that still owns work. */
	if (!vm_object_can_destroy(object))
		HAL_FATAL("destroying unsynchronized VM object");

	/* Reports an object the registry does not hold. */
	if ((object->flags & VM_OBJECT_REGISTERED) == 0)
		return 0;

	/* Leaves the inode the barrier the object still owes, for the next object. */
	irq = spin_lock_irqsave(&object->lock);

	if (object->settled < object->unsettled)
		object->inode->i_vm_unsettled = 1;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Splices the object out of the registry list. */
	if (object->previous != NULL)
		object->previous->next = object->next;
	else
		shared_objects = object->next;
	if (object->next != NULL)
		object->next->previous = object->previous;
	object->next = NULL;
	object->previous = NULL;

	/* Finds the link in the inode's hash chain that holds the object. */
	bucket = vm_object_hash_index(object->inode);
	link = &object_hash[bucket];
	while (*link != NULL && *link != object)
		link = &(*link)->hash_next;
	if (*link == NULL)
		HAL_FATAL("VM object missing from its hash chain");

	/* Splices it out of the chain. */
	*link = object->hash_next;
	object->hash_next = NULL;
	object->flags &= ~(VM_OBJECT_REGISTERED | VM_OBJECT_RELEASE_ON_IDLE);

	/* Discharges the object from the registry counters. */
	if (object_count == 0)
		HAL_FATAL("VM object counter underflow");
	object_count--;
	if ((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0) {
		if (cache_objects == 0)
			HAL_FATAL("VM cache reference counter underflow");
		cache_objects--;
		object->flags &= ~VM_OBJECT_CACHE_REFERENCE;
	}

	/* Reports the removal. */
	return 1;
}

/*
 * Names the registry hash bucket of an inode.
 *
 * Inodes are heap records at least 16 bytes apart, so the low bits carry
 * nothing; the rest is spread by Knuth's multiplicative constant.
 */
unsigned
vm_object_hash_index(
	const struct inode *inode)
{
	uint32_t key;
	uint32_t spread;

	/* Drops the alignment bits of the address. */
	key = (uint32_t)((uintptr_t)inode >> 4);

	/* Takes the top bits of the product as the bucket. */
	spread = key * 2654435761U;
	return (unsigned)(spread >> (32U - VM_OBJECT_HASH_BITS));
}

/*
 * Frees an object, its pages, its files, and its commitment.
 *
 * An object that left the registry at the end of its last operation is not
 * freed here, in the context of whoever put the last reference; it joins the
 * reaper's list instead, because closing its files may sleep or take locks
 * that context holds.
 */
void
vm_object_destroy(
	struct vm_object *object)
{
	bool enabled;

	/* Frees an ordinary object at once. */
	if ((object->flags & VM_OBJECT_DESTROY_DEFERRED) == 0) {
		object_destroy_now(object);
		return;
	}

	/* Hands the object to the reaper's list. */
	enabled = vm_object_registry_lock();

	object->retire_next = object_retire_list;
	object_retire_list = object;

	vm_object_registry_unlock(enabled);

	/* Wakes the reaper outside the registry lock. */
	object_retire_wake();
}

/*
 * Writes back the objects queued for it and destroys the retired ones.
 *
 * It runs on the calling thread, normally the reaper, and returns how many
 * objects it handled.  It takes each list whole before working through it,
 * so it is safe to call from several threads.
 */
unsigned
vm_object_retire_pending(void)
{
	struct vm_object *object;
	struct vm_object *next;
	struct inode *inode;
	unsigned handled;
	unsigned ended;
	unsigned flags;
	bool enabled;
	int error;
	int unnamed;

	handled = 0;

	/* Takes the whole write-back queue. */
	enabled = vm_object_registry_lock();

	object = object_sync_list;
	object_sync_list = NULL;

	vm_object_registry_unlock(enabled);

	/* Writes back each queued object, and looks at it again afterwards. */
	while (object != NULL) {
		/* Reads the link first: the object may be queued again below. */
		next = object->retire_next;
		object->retire_next = NULL;
		inode = object->inode;
		inode_ref(inode);

		/* Writes the object back; a failure is recorded by the sync itself. */
		error = vm_object_sync_inode_background(inode);

		/* Leaves the queue, and decides again if the object fell idle meanwhile. */
		ended = 0;
		enabled = vm_object_registry_lock();

		object->flags &= ~VM_OBJECT_SYNC_QUEUED;
		flags = object->flags;
		if ((flags & VM_OBJECT_RELEASE_ON_IDLE) != 0 &&
		    (flags & VM_OBJECT_REGISTERED) != 0 &&
		    object->mapping_count == 0 &&
		    object->active_operations == 0)
			ended = object_release_idle_locked(object);

		vm_object_registry_unlock(enabled);

		/* Tells the reaper about a new queue entry, or lets the registry's reference go. */
		if ((ended & VM_OBJECT_END_QUEUED) != 0)
			object_retire_wake();
		if ((ended & VM_OBJECT_END_UNLINKED) != 0) {
			if (refcount_put(&object->refs))
				HAL_FATAL("VM object registry reference was last unexpectedly");
		}

		/* Drops the queue's reference, destroying the object if it was the last. */
		if (refcount_put(&object->refs))
			vm_object_destroy(object);

		/* Frees the storage of a file that was removed in the meantime. */
		unnamed = vm_object_inode_unnamed(inode);
		if (error == 0 && unnamed)
			(void)vm_object_cache_discard_inode(inode);
		inode_release(inode);

		handled++;
		object = next;
	}

	/*
	 * Takes the destruction list only now, so that an object the write-back
	 * above retired and whose last reference it put is destroyed by this call.
	 */
	enabled = vm_object_registry_lock();

	object = object_retire_list;
	object_retire_list = NULL;

	vm_object_registry_unlock(enabled);

	/*
	 * Destroys each retired object.  The mark is left alone: flags are not
	 * written outside the registry lock, because the clock's sweep reads the
	 * same word under it.
	 */
	while (object != NULL) {
		next = object->retire_next;
		object->retire_next = NULL;

		object_destroy_now(object);

		handled++;
		object = next;
	}

	/* Reports how many objects were handled. */
	return handled;
}

/*
 * Registers the wakeup that tells the reaper an object waits for it.
 *
 * Work queued before the registration is announced at once, so that the
 * reaper starting late does not leave it unnoticed.
 */
void
vm_object_set_retire_notify(
	void (*notify)(void *),
	void *argument)
{
	bool pending;
	bool enabled;

	/* Publishes the wakeup, and notes whether work is already queued. */
	enabled = vm_object_registry_lock();

	object_retire_notify = notify;
	object_retire_notify_argument = argument;
	pending = object_retire_list != NULL || object_sync_list != NULL;

	vm_object_registry_unlock(enabled);

	/* Announces the queued work outside the registry lock. */
	if (pending && notify != NULL)
		notify(argument);
}

/* Wakes the reaper through the registered notification, if there is one. */
static void
object_retire_wake(void)
{
	void (*notify)(void *);
	void *argument;
	bool enabled;

	/* Reads the registered wakeup under the lock that protects it. */
	enabled = vm_object_registry_lock();

	notify = object_retire_notify;
	argument = object_retire_notify_argument;

	vm_object_registry_unlock(enabled);

	/* Calls it outside the registry lock; it never sleeps. */
	if (notify != NULL)
		notify(argument);
}

/* Frees an object, its pages, its files, and its commitment, now. */
static void
object_destroy_now(
	struct vm_object *object)
{
	struct vm_object_page *page;

	/* A locked range holds its object through its region, so none is left here. */
	if (object->lock_tree != NULL)
		HAL_FATAL("VM object freed with a locked range");

	/*
	 * Frees the live pages, taking each out of the page index (and so off
	 * the clock) and out of the dirty index first.
	 */
	page = object->page_index;
	while (page != NULL) {
		/*
		 * A page under I/O or held would be used by its owner after the
		 * free: a read's DMA writes into the frame, a reader copies out
		 * of it.  Nothing busy outlives the object's last operation and
		 * mapping, so stop here instead of corrupting memory.
		 */
		if ((page->flags & (VM_OBJECT_PAGE_BUSY |
		    VM_OBJECT_PAGE_WRITEBACK)) != 0 || page->hold_count != 0)
			HAL_FATAL("VM object freed with a busy page");
		vm_object_page_index_remove(object, page);
		vm_object_page_dirty_unlink(page);
		vm_object_free_page(page);
		page = object->page_index;
	}

	/* Frees the pages a resize orphaned. */
	page = object->orphan_pages;
	while (page != NULL) {
		if ((page->flags & (VM_OBJECT_PAGE_BUSY |
		    VM_OBJECT_PAGE_WRITEBACK)) != 0 || page->hold_count != 0)
			HAL_FATAL("VM object freed with a busy orphan page");
		object->orphan_pages = page->next;
		vm_object_free_page(page);
		page = object->orphan_pages;
	}

	/* Closes the files the object held. */
	if (object->file != NULL)
		(void)file_close(object->file);
	if (object->write_file != NULL)
		(void)file_close(object->write_file);

	/* Gives the commitment back and frees the record. */
	if (object->commit_size != 0)
		vm_commit_release(object->commit_size);
	kern_free(object);
}

/*
 * Keeps an unmapped object in the registry until its writeback succeeds.
 *
 * The caller holds the registry lock.  error is the failure of the write-back
 * that just ended, or 0 when it wrote everything it took: a writer that dirties
 * the object again before it is settled leaves work, not a failure.  Only a
 * failure is recorded, because fsync() and sync() report a recorded one.  The
 * RETAINED_WRITEBACK flag alone brings the next background pass back.
 */
void
vm_object_retain(
	struct vm_object *object,
	int error)
{
	unsigned long irq;

	/* Only an unmapped object is retained. */
	if (object->mapping_count != 0)
		HAL_FATAL("retaining referenced VM object");

	/* Records the failure, if there was one. */
	if (error != 0) {
		irq = spin_lock_irqsave(&object->lock);

		vm_object_record_writeback_error_locked(object, error);

		spin_unlock_irqrestore(&object->lock, irq);
	}

	/* Marks the object, so that a later pass looks at it again. */
	object->flags |= VM_OBJECT_RETAINED_WRITEBACK;
}

/*
 * Tests the bounded clean retention policy under the registry lock.
 */
int
vm_object_cache_retainable(
	struct vm_object *object)
{
	int retainable;

	/*
	 * Shared physical credits now bound clean retention across all objects.
	 */
	if ((object->flags & VM_OBJECT_CACHE_REFERENCE) == 0)
		return 0;

	/* A file that lost its name, or that the cache never keeps, is not retained. */
	if (!vm_object_inode_cacheable(object->inode))
		return 0;

	retainable = vm_object_can_destroy(object);

	return retainable;
}

/*
 * Settles an unmapped object after a whole-object sync, under the registry lock.
 *
 * The caller's sync counts one operation and holds one reference.  The
 * object stays in the cache, leaves the registry, or is retained.  An object
 * with the release mark is not retained for what is still left to write back:
 * the end of this sync's operation queues it for the reaper, and the retained
 * flag would hide it from that queue.  A busy object, and one without the
 * mark, is retained, because only the background passes look at them again.
 * No failure is recorded for one whose write-back succeeded, nor for one
 * that record is zero for: it is kept as a failed one is.  A writer handle
 * that the cache takes over is stored in *writer, which the caller closes.
 * Returns 1 when the object left the registry, and the caller then drops the
 * registry's reference.
 */
static int
object_sync_settle_locked(
	struct vm_object *object,
	int error,
	int record,
	struct file **writer)
{
	unsigned long irq;
	int recorded_error;
	int removed;

	removed = 0;

	/* Retires a resolved failure independently of optional clean retention. */
	if (error == 0) {
		irq = spin_lock_irqsave(&object->lock);
		if (object->writeback_error == 0 &&
		    !vm_object_has_dirty_pages_locked(object))
			object->flags &= ~VM_OBJECT_RETAINED_WRITEBACK;
		spin_unlock_irqrestore(&object->lock, irq);
	}

	/* Another holder of the object decides its fate. */
	if (object->mapping_count != 0 ||
	    object->active_operations != 1 ||
	    (object->flags & VM_OBJECT_DETACHING) != 0)
		return 0;

	/* Keeps clean cache ownership, or retires the old registry-only object. */
	if (error == 0 && vm_object_cache_retainable(object)) {
		*writer = object->write_file;
		object->write_file = NULL;
	} else if (error == 0 && vm_object_can_destroy(object)) {
		removed = vm_object_unlink_locked(object);
	} else if (error == 0 &&
	    (object->flags & VM_OBJECT_RELEASE_ON_IDLE) != 0 &&
	    !vm_object_has_busy_pages(object)) {
		/* The end of this operation queues the marked object. */
	} else {
		/* Keeps the object for another pass, with the failure if it is recorded. */
		recorded_error = 0;
		if (record)
			recorded_error = error;
		vm_object_retain(object, recorded_error);
	}

	return removed;
}

/* Settles the object a whole-object sync ran over, and lets go of what the sync took. */
static void
object_sync_inode_end(
	struct vm_object *object,
	int error,
	int record)
{
	struct file *write_file;
	bool enabled;
	int removed;

	write_file = NULL;

	/* Decides the object's fate under the registry lock. */
	enabled = vm_object_registry_lock();
	removed = object_sync_settle_locked(object, error, record, &write_file);
	vm_object_registry_unlock(enabled);

	/* Ends the operation and drops the reference this sync took. */
	if (removed && refcount_put(&object->refs))
		HAL_FATAL("VM object registry reference was last unexpectedly");
	vm_object_operation_end(object);
	if (refcount_put(&object->refs))
		vm_object_destroy(object);

	/* Releases the recovered writer without delaying the caller's last close. */
	if (write_file != NULL)
		(void)file_close(write_file);
}

/*
 * Ends a whole-object sync: settles the object, then releases the
 * operation and the reference the sync took.
 */
void
vm_object_sync_inode_end(
	struct vm_object *object,
	int error)
{
	/* Settles the object and records the failure, if there was one. */
	object_sync_inode_end(object, error, 1);
}

/*
 * Ends a sync as vm_object_sync_inode_end() does for a failure that nobody is
 * told of: the object is kept for another pass, and nothing is recorded.
 */
void
vm_object_sync_inode_end_unrecorded(
	struct vm_object *object,
	int error)
{
	/* Settles the object without a record of the failure. */
	object_sync_inode_end(object, error, 0);
}

/*
 * Tests whether a file has lost its last name.  Its storage goes back when
 * the last holder lets go, so an optional cache of it must not be one.
 */
int
vm_object_inode_unnamed(
	const struct inode *inode)
{
	/* An object without an inode names nothing to keep. */
	if (inode == NULL)
		return 0;

	/*
	 * Reports a removed inode.  The filesystems mark the last name's
	 * removal DEAD; the link count is not kept by all of them (FAT).
	 */
	return (inode->i_flags & INODE_DEAD) != 0;
}

/*
 * Tests whether a file's pages may be kept as an optional cache object.
 *
 * A file that has lost its last name is not kept, and neither is one whose
 * filesystem holds the data in memory itself: its page cache copy would only
 * take the memory a second time.  Stacked files report the inode that holds
 * the data, so a file over such a filesystem is excluded as well.
 */
int
vm_object_inode_cacheable(
	const struct inode *inode)
{
	const struct filesystem_type *type;

	/* An object without an inode names nothing that could be lost. */
	if (inode == NULL)
		return 1;

	/* A file without a name is not cached. */
	if ((inode->i_flags & INODE_DEAD) != 0)
		return 0;

	/* A file that belongs to no mount has no filesystem to judge by. */
	if (inode->i_mount == NULL || inode->i_mount->m_type == NULL)
		return 1;

	/* A filesystem that keeps the data in memory gains nothing from a cache copy. */
	type = inode->i_mount->m_type;
	if ((type->fs_flags & FILESYSTEM_MEMORY_DATA) != 0)
		return 0;

	/* Any other file may be cached. */
	return 1;
}

/* Sleeps on an object's registry queue for the sequence observed. */
static int
object_wait_registry_sequence(
	struct vm_object *object,
	uint64_t sequence)
{
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&object->lock);

	error = waitq_sleep(&object->registry_waitq, &object->lock, sequence, 0, 0);

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Waits until no registry waiter still pins an unlinked object. */
static void
object_wait_registry_waiters(
	struct vm_object *object)
{
	uint64_t sequence;
	int error;
	bool enabled;

	/* Sleeps until the object has no registry waiter left. */
	for (;;) {
		/* Returns as soon as the waiter count reaches zero. */
		enabled = vm_object_registry_lock();
		if (object->registry_waiters == 0) {
			vm_object_registry_unlock(enabled);
			return;
		}

		/* Waits for the registry to report progress on this object. */
		sequence = waitq_sequence(&object->registry_waitq);
		vm_object_registry_unlock(enabled);
		error = object_wait_registry_sequence(object, sequence);
		if (error != 0 && error != EAGAIN)
			HAL_FATAL("VM object registry waiter drain failed");
	}
}

/* Adds an operation or mapping reference while the registry lock is held. */
static int
object_reference_locked(
	struct vm_object *object,
	struct file *file,
	int cache_only)
{
	struct file *obj_file;
	int file_flags;
	int file_writable;

	/*
	 * Existing mapping objects keep their original close and retention
	 * policy.
	 */

	/*
	 * Adopts this handle as the one shared dirty pages are written back
	 * through.  That happens only when all of the following hold:
	 *
	 * - the caller is taking a mapping rather than a cache reference, so
	 *   the handle will outlive a transient read;
	 * - the caller's own handle was opened for writing;
	 * - the retained object handle has file operations at all;
	 * - those operations can write at an offset, which is how write-back
	 *   reaches the backend;
	 * - the object has no write handle yet, because an existing one is
	 *   kept for the life of the object.
	 */
	obj_file = file;
	if (file_object_file != NULL)
		obj_file = file_object_file(file);
	file_flags = file_status_flags_get(file);
	file_writable = file_access_writable(file_flags);
	if (!cache_only &&
	    file_writable &&
	    obj_file != NULL &&
	    obj_file->f_ops != NULL &&
	    obj_file->f_ops->pwrite != NULL &&
	    object->write_file == NULL) {
		file_ref(obj_file);
		object->write_file = obj_file;
	}

	/* Separates transient readers from region ownership. */
	if (cache_only) {
		object->active_operations++;
		if (object->active_operations == 0)
			HAL_FATAL("VM cache operation counter overflow");
	} else {
		object->flags &= ~VM_OBJECT_RETAINED_WRITEBACK;
		object->flags &= ~VM_OBJECT_RELEASE_ON_IDLE;
		object->mapping_count++;
		if (object->mapping_count == 0)
			HAL_FATAL("VM object mapping counter overflow");
	}

	refcount_get(&object->refs);

	/* Marks the object as the most recently used for the cache's eviction. */
	vm_object_cache_mark_used_locked(object);

	/* Reports the reference published with its registry ownership. */
	return 0;
}

/*
 * Decides the fate of a marked object whose last operation has ended.
 *
 * The caller holds the registry lock but no object lock, holds a reference
 * apart from the registry's, and has seen the object with no operation in
 * flight: either it just ended the last one, or the reaper looks again after
 * a write-back.  The checks run in this order for these reasons.  An object
 * that is already queued is not queued twice; the reaper looks at it again
 * when it leaves the queue.  A retained object, whose write-back failed or
 * which was busy at its end, is not queued again, or a broken device would keep
 * the reaper busy with it; the background passes, fsync, sync, unmount and the
 * next mapping deal with it.  A clean object leaves the registry and is destroyed by the
 * reaper, unless the cache holds it: the cache keeps a clean object, so the
 * mark is dropped, but one that still has a writer handle is queued like an
 * object with dirty pages, so that the write-back closes the handle.  An
 * object with something to write back is queued for the reaper.
 * No page of an object without an operation in flight is busy, so none of
 * these decisions looks for one.  Returns
 * VM_OBJECT_END_UNLINKED when the object left the registry,
 * VM_OBJECT_END_QUEUED when it joined the reaper's queue, and 0 otherwise.
 */
static unsigned
object_release_idle_locked(
	struct vm_object *object)
{
	unsigned long irq;
	unsigned flags;
	int pending;
	int destroyable;
	int removed;
	int writer;

	/* An object without the mark has nothing to retire. */
	if ((object->flags & VM_OBJECT_RELEASE_ON_IDLE) == 0)
		return 0;

	/* A marked object is registered and unmapped, and has no operation in flight. */
	flags = object->flags;
	flags &= VM_OBJECT_REGISTERED | VM_OBJECT_DETACHING |
	    VM_OBJECT_ANONYMOUS;
	if (flags != VM_OBJECT_REGISTERED)
		HAL_FATAL("released VM object lost its registered state");
	if (object->mapping_count != 0)
		HAL_FATAL("released VM object was mapped again");
	if (object->active_operations != 0)
		HAL_FATAL("released VM object has an operation in flight");

	/* An object that is already queued is looked at again when it leaves. */
	if ((object->flags & VM_OBJECT_SYNC_QUEUED) != 0)
		return 0;

	/*
	 * A retained object, whose write-back failed or which was busy at its
	 * end, is left to the background passes.  A cache that holds the object
	 * keeps it, so the mark is spent.
	 */
	if ((object->flags & VM_OBJECT_RETAINED_WRITEBACK) != 0) {
		if ((object->flags & VM_OBJECT_CACHE_REFERENCE) != 0)
			object->flags &= ~VM_OBJECT_RELEASE_ON_IDLE;
		return 0;
	}

	/*
	 * A clean object that the cache holds and may keep, and that has no
	 * writer handle, stays in the registry for the cache; the mark is
	 * spent.  One with a writer handle is queued below, and the write-back
	 * closes the handle.  A clean one the cache must not keep is retired
	 * below.
	 */
	destroyable = vm_object_can_destroy(object);
	if (destroyable && (object->flags & VM_OBJECT_CACHE_REFERENCE) != 0) {
		irq = spin_lock_irqsave(&object->lock);
		writer = object->write_file != NULL;
		spin_unlock_irqrestore(&object->lock, irq);

		if (writer) {
			destroyable = 0;
		} else if (vm_object_inode_cacheable(object->inode)) {
			object->flags &= ~VM_OBJECT_RELEASE_ON_IDLE;
			return 0;
		}
	}

	/* A clean object that no cache holds leaves the registry; the reaper destroys it. */
	if (destroyable) {
		removed = vm_object_unlink_locked(object);
		if (!removed)
			HAL_FATAL("released VM object left the registry unexpectedly");

		object->flags |= VM_OBJECT_DESTROY_DEFERRED;

		return VM_OBJECT_END_UNLINKED;
	}

	/*
	 * Finds out whether the object has something to write back.  No page
	 * of it is busy, as it is unmapped and no operation is in flight, and
	 * no walk over its pages is made for one: it is long for a large
	 * object and the registry lock is held.
	 */
	irq = spin_lock_irqsave(&object->lock);

	pending = object->writeback_error != 0 ||
	    object->write_file != NULL ||
	    vm_object_has_dirty_pages_locked(object);
	object_check_idle_locked(object);

	spin_unlock_irqrestore(&object->lock, irq);

	/* A clean object needs nothing. */
	if (!pending)
		return 0;

	/* Queues the object for the reaper, which holds a reference of its own. */
	object->flags |= VM_OBJECT_SYNC_QUEUED;
	refcount_get(&object->refs);
	object->retire_next = object_sync_list;
	object_sync_list = object;

	/* Reports the queue entry the reaper has to be told about. */
	return VM_OBJECT_END_QUEUED;
}

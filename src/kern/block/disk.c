/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The disk registry and block I/O submission.
 *
 * Disks live in a fixed table of slots named sdX or nvmeCnN.  A
 * partition is a child disk that maps its blocks onto an offset of its
 * parent, so every bio is resolved down to the leaf that owns the
 * storage before it is handed to that leaf's driver.  Direct transfers
 * bypass the buffer cache; filesystem reads and writes go through it.
 *
 * A flush that fails may lose writes the device had taken.  The leaf counts
 * such failures, whoever met them, and from then on bio_flush() answers EROFS
 * for the leaf and its partitions until the disk goes.
 */

#include "kern/disk.h"
#include "kern/io-stats.h"
#include "kern/backing-claim.h"
#include "kern/klog.h"
#include "kern/buf.h"
#include "kern/sched.h"
#include "kern/atomic.h"
#include "kern/test-checkpoint.h"
#include <kern/bio-async.h>
#include <kern/cache-memory.h>
#include <kern/io-pool.h>
#include <kern/inode.h>
#include <kern/thread.h>
#include <kern/page.h>
#include <uapi/errno.h>
#include <limits.h>
#include <hal/hal.h>
#include <kern/pmem.h>
#include <kern/vm-phys.h>
#include <uapi/block.h>
#include <uapi/sysctl.h>
#include "kern/clock.h"
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <uapi/system.h>

/* disk_cached_transfer()'s write that may stay in the cache for a raw writer. */
#define DISK_CACHED_WRITE_DELAYED 2
#define DISK_ALLOCATED		1U
#define DISK_LIVE		2U
#define DISK_GONE		3U
#define DISK_HIGH		__attribute__((section(".hightext")))

/*
 * How many counted failures of one thing use up its tries, and how long the
 * last one must have been over before the next sync's failure counts.
 */
#define DISK_FAILURES_MAX	3U
#define DISK_FAILURE_SPACING_MS	5000U

/* The most disks (a device and its partitions) whose going one removal posts (disk_media_gone). */
#define DISK_GONE_POST_MAX	32U

/*
 * The most old and the most new partitions whose going and coming one
 * partition reload posts (disk_reload_replace); any one event makes a
 * listener look at every disk again, so a longer table loses nothing.
 */
#define DISK_RELOAD_POST_MAX	32U
#define ASYNC_ENDPOINTS		4U
#define ASYNC_SLOTS		4U
#define ASYNC_QUEUE_LIMIT	2U
#define ASYNC_OFF		0U
#define ASYNC_BUILDING		1U
#define ASYNC_LIVE		2U
#define ASYNC_STOPPING		3U
#define REQUEST_FREE		0U
#define REQUEST_PREPARING	1U
#define REQUEST_READY		2U
#define REQUEST_QUEUED		3U
#define REQUEST_RUNNING		4U
#define REQUEST_DONE		5U
#define REQUEST_RELEASING	6U

struct bio_async_request {
	struct bio bio;
	struct bio_async_endpoint *endpoint;
	struct bio_async_request *next;
	struct backing_mutation_guard guard;
	const struct backing_claim *authorization;
	struct disk *disk;
	struct disk *cache_token;
	struct io_context context;
	refcount_t refs;
	void *payload;
	bio_async_callback callback;
	void *argument;
	uint64_t epoch;
	size_t transferred;
	int error;
	unsigned state;
	unsigned callback_active;
};

struct bio_async_endpoint {
	struct spinlock lock;
	struct wait_queue wake;
	struct disk *leaf;
	struct disk *cache_token;
	struct kern_pmem memory;
	struct bio_async_request *requests;
	struct bio_async_request *head;
	struct bio_async_request *tail;
	unsigned state;
	unsigned used;
	unsigned queued;
	unsigned started;
};

extern struct thread *thread_current(void) __attribute__((weak));
extern void shutdown_limit_request(uint64_t, int) __attribute__((weak));
extern void shutdown_limit_written(uint64_t) __attribute__((weak));
extern bool hal_irq_disable(void) __attribute__((weak));
extern void hal_irq_enable(void) __attribute__((weak));
extern void io_error_record(struct io_error_state *, int) __attribute__((weak));
extern void *io_pool_borrow(size_t, size_t *) __attribute__((weak));
extern void io_pool_release(void *) __attribute__((weak));

/*
 * The system's events (ws132-p002), which hear disks come and go.  Weak:
 * the host fixtures of the disk layer link without them.
 */
extern void kern_system_event_post(uint32_t, uint32_t, int32_t, const char *, const char *) __attribute__((weak));

static struct disk disks[DISK_MAX];
static uint8_t disk_used[DISK_MAX];
static struct disk *disk_head;
static unsigned live_count;
static unsigned admin_count;
static dev_t next_dev = 1;
static atomic_uint_t disk_registry_lock;

/*
 * The generation of the set of disks hw.diskstats lists (ws134-p006): one
 * more each time such a disk appears or goes, under the registry lock.
 * Zero until the first disk appears.
 */
static uint32_t disk_stats_generation;

/*
 * The generation of the live disk registry list (disk_head): incremented under
 * the registry lock whenever a disk or partition is added or removed.
 */
static uint32_t disk_table_generation;
struct bio_async_endpoint;
static atomic_uint_t async_initialized;
static struct spinlock async_registry;
static struct bio_async_endpoint async_endpoints[ASYNC_ENDPOINTS];

static void disk_write_accept(struct disk *leaf, struct bio *bio);
static void disk_write_retire(struct disk *leaf, struct bio *bio, int error, size_t transferred);
static void disk_persistence_invalidate_locked(struct disk *leaf);
static int disk_flush_note_locked(struct disk *leaf, int error);
static void disk_flush_tell(struct disk *leaf, int error);
static bool disk_lock(void);
static void disk_unlock(bool enabled);
static int disk_index(const struct disk *disk);
static void zero_bytes(void *p, size_t n);
static void disk_copy_name(char *field, size_t size, const void *text, size_t length);
static void disk_post_event(struct disk *disk, uint32_t action);
static int name_equal(const char *a, const char *b);
static int name_valid(const char name[DISK_NAME_MAX]);
static int sd_name(char name[DISK_NAME_MAX], unsigned number);
static int name_append_unsigned(char name[DISK_NAME_MAX], unsigned *at, unsigned value);
static void disk_copy_info(const struct disk *disk, struct disk_info *info);
static int bio_admit(struct disk *disk, struct bio *bio);
static uint64_t disk_stats_now_ns(void);
static uint64_t disk_stats_stamp(const struct disk *leaf);
static bool disk_lock_stamped(const struct disk *leaf, uint64_t *now);
static void disk_stats_start(struct disk *leaf, struct bio *bio, uint64_t now);
static void disk_stats_end(struct disk *leaf, const struct bio *bio, size_t transferred, int completed, uint64_t now);
static void disk_stats_gone(const struct disk *disk);
static int bio_dispatch(struct bio *bio);
static int disk_transfer_direct(struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, void *data, const struct backing_claim *claim, uint32_t *completed, const struct io_context *context);
static struct disk *disk_leaf(struct disk *disk);
static int disk_reload_idle(struct disk *parent);
static int disk_admin_idle(struct disk *target);
static int disk_admin_conflict_locked(struct disk *, uint64_t, uint64_t, int);
static int disk_media_idle_locked(struct disk *parent, unsigned extra);
static int disk_reload_replace_locked(struct disk *parent, struct disk **new_disks, unsigned count);
static int disk_cache_enter(struct disk *disk, struct disk **leaf_out);
static void disk_cache_leave(struct disk *disk);
static void bio_inflight_link(struct disk *leaf, struct bio *bio);
static void bio_inflight_unlink(struct disk *leaf, struct bio *bio);
static int disk_inflight_overlaps(const struct disk *leaf, uint64_t first, uint64_t count);
static int disk_transfer_pages_owned(struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, const struct backing_claim *claim, uint32_t *completed, const struct io_context *context);
static int pages_check(struct disk *disk, enum bio_op op, uint32_t count, const uint64_t *pages, uint32_t page_count);
static int pages_submit(struct bio *bio, struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, void *data, const struct io_context *child);
static int transfer_start(struct disk_transfer *transfer, struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, void *data, const struct backing_claim *claim, const struct io_context *child, int exclude);
static int pages_wait(struct bio *bio, size_t expected);
static int disk_cached_transfer(struct disk *disk, uint64_t block, uint32_t count, void *data, int write, struct buf_view *view, const struct io_context *context);
static int sector_whole_blocks(struct disk *disk, uint64_t block, uint32_t count, void *data, int write, int direct, const struct io_context *context);
static int async_initialize(void);
static void async_worker(void *argument);
static void async_complete(struct bio *bio);
static void async_unlink_locked(struct bio_async_endpoint *endpoint, struct bio_async_request *request);

_Static_assert(DISK_NAME_MAX >= sizeof("nvme0n4294967295"), "DISK_NAME_MAX must represent every 32-bit NVMe namespace ID");

/* Computes a canonical interval without acquiring a second registry lock.
 * Allocated prospective children are supported for namespace admission. */
static int
disk_admin_span(struct disk *disk, uint64_t block, uint64_t count,
	struct disk **leaf, uint64_t *first)
{
	struct disk *parent;
	unsigned depth = 0;

	if (disk == NULL || count == 0 || block >= disk->d_block_count ||
	    count > disk->d_block_count - block)
		return EINVAL;
	while (disk->d_parent != NULL) {
		parent = disk->d_parent;
		if (++depth > DISK_MAX || disk->d_block_size != parent->d_block_size ||
		    block > UINT64_MAX - disk->d_parent_offset)
			return EINVAL;
		block += disk->d_parent_offset;
		if (block >= parent->d_block_count || count > parent->d_block_count - block)
			return EINVAL;
		disk = parent;
	}
	*leaf = disk;
	*first = block;
	return 0;
}

/* A closed logical volume excludes every overlapping physical alias. */
static int
disk_admin_conflict_locked(struct disk *disk, uint64_t block, uint64_t count,
	int allow_owner)
{
	struct disk *leaf;
	struct disk *reserved_leaf;
	struct disk *reserved;
	uint64_t first;
	uint64_t reserved_first;
	struct thread *thread;

	/* Ordinary I/O pays no registry scan when administration is inactive. */
	if (admin_count == 0)
		return 0;
	if (disk_admin_span(disk, block, count, &leaf, &first) != 0)
		return EBUSY;
	thread = thread_current != NULL ? thread_current() : NULL;
	for (reserved = disk_head; reserved != NULL; reserved = reserved->d_next) {
		if (reserved->d_admin_owner == NULL)
			continue;
		if (disk_admin_span(reserved, 0, reserved->d_block_count,
		    &reserved_leaf, &reserved_first) != 0)
			return EBUSY;
		if (leaf != reserved_leaf || first >= reserved_first + reserved->d_block_count ||
		    reserved_first >= first + count)
			continue;
		if (!allow_owner || thread == NULL || reserved->d_admin_thread != thread ||
		    first < reserved_first || count > reserved->d_block_count - (first - reserved_first))
			return EBUSY;
	}
	return 0;
}

/* Requires one target description and no other overlapping volume owner. */
static int
disk_admin_idle(struct disk *target)
{
	struct disk *leaf;
	struct disk *other_leaf;
	struct disk *other;
	uint64_t first;
	uint64_t other_first;
	int overlapped;

	if (disk_admin_span(target, 0, target->d_block_count, &leaf, &first) != 0)
		return EINVAL;
	if (target == leaf)
		return disk_reload_idle(target);

	/*
	 * A transfer in flight on the target's blocks refuses it; a sibling's
	 * transfers elsewhere on the device do not.
	 */
	overlapped = disk_inflight_overlaps(leaf, first, target->d_block_count);
	if (overlapped)
		return EBUSY;

	/*
	 * Every disk over the target's blocks (the target, the physical device
	 * and any alias) must have no other opener and no cache user admitted
	 * through it; a sibling's cache users cannot reach the target.
	 */
	for (other = disk_head; other != NULL; other = other->d_next) {
		if (disk_admin_span(other, 0, other->d_block_count, &other_leaf, &other_first) != 0)
			return EBUSY;
		if (leaf != other_leaf || first >= other_first + other->d_block_count ||
		    other_first >= first + target->d_block_count)
			continue;
		if (other->d_open_count != (other == target ? 1U : 0U) ||
		    other->d_opening != 0 || other->d_closing != 0 ||
		    other->d_cache_entries != 0)
			return EBUSY;
		/* The physical parent's references include its nonoverlapping children. */
		if (other != target && other != leaf && refcount_load(&other->d_refs) != 1)
			return EBUSY;
	}
	return 0;
}

/* Closes new-open admission while one description owns the raw backing claim. */
int
disk_admin_begin(
	struct disk *parent,
	const struct backing_claim *owner)
{
	bool enabled;
	int error;

	/* Lets read-ahead on the device end, so that the idle check does not see it. */
	error = buf_readahead_stop(parent, 1);
	if (error != 0)
		return error;

	enabled = disk_lock();
	if (parent == NULL || owner == NULL || disk_index(parent) < 0) {
		error = EINVAL;
	} else if (parent->d_state != DISK_LIVE || disk_media_status(parent) != 0) {
		error = ENXIO;
	} else if (parent->d_media_backing != NULL ||
	    (parent->d_flags & DISK_FILE_BACKED) != 0 ||
	    (parent->d_parent != NULL &&
	    (parent->d_parent->d_parent != NULL || (parent->d_flags & DISK_PARTITION) == 0 ||
	    (parent->d_parent->d_flags & DISK_FILE_BACKED) != 0))) {
		error = EOPNOTSUPP;
	} else if (((parent->d_flags | disk_leaf(parent)->d_flags) & DISK_READ_ONLY) != 0) {
		error = EROFS;
	} else if (disk_leaf(parent)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(parent, 0, parent->d_block_count, 0) != 0) {
		error = EBUSY;
	} else {
		error = disk_admin_idle(parent);
		if (error == 0) {
			parent->d_admin_owner = owner;
			admin_count++;
		}
	}
	disk_unlock(enabled);

	/* Read-ahead may run again; the new owner keeps it off the disk. */
	buf_readahead_resume(parent);

	/* Reports why the disk could not be reserved. */
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the disk. */
	return 0;
}

/* Permits one serialized syscall to use the reserved disk and its cache. */
int
disk_admin_io_begin(
	struct disk *parent,
	const struct backing_claim *owner)
{
	struct thread *thread;
	bool enabled;
	int error;

	thread = thread_current != NULL ? thread_current() : NULL;
	enabled = disk_lock();
	if (parent == NULL || parent->d_state != DISK_LIVE || disk_media_status(parent) != 0) {
		error = ENXIO;
	} else if (owner == NULL || parent->d_admin_owner != owner || thread == NULL) {
		error = EINVAL;
	} else if (parent->d_admin_thread != NULL) {
		error = EBUSY;
	} else {
		parent->d_admin_thread = thread;
		error = 0;
	}
	disk_unlock(enabled);
	return error;
}

void
disk_admin_io_end(
	struct disk *parent,
	const struct backing_claim *owner)
{
	bool enabled;

	enabled = disk_lock();
	if (parent != NULL && parent->d_admin_owner == owner &&
	    thread_current != NULL && parent->d_admin_thread == thread_current())
		parent->d_admin_thread = NULL;
	disk_unlock(enabled);
}

/* Called only after the description's final operation has completed. */
void
disk_admin_end(
	struct disk *parent,
	const struct backing_claim *owner)
{
	bool enabled;

	enabled = disk_lock();
	if (parent != NULL && owner != NULL && parent->d_admin_owner == owner) {
		parent->d_admin_owner = NULL;
		admin_count--;
	}
	disk_unlock(enabled);
}

/*
 * Reserves one otherwise idle physical disk for partition-table reload.
 */
int
disk_reload_begin(
	struct disk *parent)
{
	return disk_reload_begin_claimed(parent, NULL);
}

int
disk_reload_begin_claimed(
	struct disk *parent,
	const struct backing_claim *claim)
{
	struct thread *owner;
	bool enabled;
	int error;

	/* Lets read-ahead on the device end, so that the idle check does not see it. */
	error = buf_readahead_stop(parent, 1);
	if (error != 0)
		return error;

	/* Pins the reload to the current thread under the registry lock. */
	owner = thread_current != NULL ? thread_current() : NULL;
	enabled = disk_lock();
	if (parent == NULL ||
	    disk_index(parent) < 0 ||
	    parent->d_state != DISK_LIVE ||
	    disk_media_status(parent) != 0 ||
	    parent->d_parent != NULL ||
	    (parent->d_flags & DISK_PARTITION) != 0 ||
	    owner == NULL) {
		error = EINVAL;
	} else if (parent->d_reload_owner != NULL ||
	    (parent->d_admin_owner != NULL && parent->d_admin_owner != claim) ||
	    disk_admin_conflict_locked(parent, 0, parent->d_block_count, 1) != 0) {
		error = EBUSY;
	} else {
		error = disk_reload_idle(parent);
		if (error == 0)
			parent->d_reload_owner = owner;
	}

	disk_unlock(enabled);

	/* Read-ahead may run again; the reload owner keeps it off the disk. */
	buf_readahead_resume(parent);

	/* Reports whether this caller acquired the admission gate. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases the current thread's partition reload reservation.
 */
void
disk_reload_end(
	struct disk *parent)
{
	bool enabled;

	/* Only the reserving thread may reopen ordinary disk admission. */
	enabled = disk_lock();
	if (parent != NULL &&
	    thread_current != NULL &&
	    parent->d_reload_owner == thread_current())
		parent->d_reload_owner = NULL;

	disk_unlock(enabled);
}

/*
 * Replaces an idle disk's complete child namespace in one checked commit.
 *
 * The system's events hear the old partitions go and the new ones come, so
 * that a volume daemon sees a table that was read after the disk itself was
 * published (BUG-258: a hot-plugged stick's partitions, read by its driver's
 * control worker, otherwise reached no listener).
 */
int
disk_reload_replace(
	struct disk *parent,
	struct disk **new_disks,
	unsigned count)
{
	struct disk *old_disks[DISK_RELOAD_POST_MAX];
	struct disk *added_disks[DISK_RELOAD_POST_MAX];
	struct disk *child;
	unsigned old_count;
	unsigned added_count;
	unsigned index;
	bool enabled;
	int error;

	/* Keeps validation and publication under one registry transaction. */
	enabled = disk_lock();

	/*
	 * Notes the current partitions before the commit unlinks them.  They are
	 * not pinned yet: the commit requires each to hold only its own reference.
	 */
	old_count = 0;
	for (child = disk_head;
	     child != NULL;
	     child = child->d_next) {
		/* Only this disk's partitions are replaced. */
		if (parent == NULL || child->d_parent != parent)
			continue;

		/* The rest of a longer table is not posted one by one. */
		if (old_count == DISK_RELOAD_POST_MAX)
			break;

		old_disks[old_count] = child;
		old_count++;
	}

	/* Commits the new partitions. */
	error = disk_reload_replace_locked(parent, new_disks, count);
	if (error != 0) {
		disk_unlock(enabled);
		return error;
	}

	/*
	 * Pins the old and the new partitions until their events are posted.
	 * The registry lock is still held, so none of them has been destroyed;
	 * the pins go before this function returns, while the reload still
	 * owns the disk, so the old ones can then be destroyed.
	 */
	for (index = 0; index < old_count; index++)
		refcount_get(&old_disks[index]->d_refs);

	/* The new partitions, as many as are posted. */
	added_count = 0;
	for (index = 0; index < count; index++) {
		/* The rest of a longer table is not posted one by one. */
		if (added_count == DISK_RELOAD_POST_MAX)
			break;

		refcount_get(&new_disks[index]->d_refs);
		added_disks[added_count] = new_disks[index];
		added_count++;
	}

	disk_unlock(enabled);

	/* Posts the old partitions' going, outside the registry lock. */
	for (index = 0; index < old_count; index++) {
		disk_post_event(old_disks[index], KERN_SYSTEM_EVENT_REMOVE);
		disk_release(old_disks[index]);
	}

	/* Posts the new partitions' coming. */
	for (index = 0; index < added_count; index++) {
		disk_post_event(added_disks[index], KERN_SYSTEM_EVENT_ADD);
		disk_release(added_disks[index]);
	}

	/* Succeeded: the namespace is replaced and its listeners told. */
	return 0;
}

/*
 * Allocates a registry slot for a disk that is not yet published.
 */
struct disk *
disk_alloc(
	void)
{
	unsigned i;
	bool enabled;

	enabled = disk_lock();

	/* Takes the first free slot and initializes it. */
	for (i = 0; i < DISK_MAX; i++) {
		if (disk_used[i])
			continue;
		disk_used[i] = 1;
		zero_bytes(&disks[i], sizeof(disks[i]));
		disks[i].d_state = DISK_ALLOCATED;
		refcount_init(&disks[i].d_refs, 1);
		spin_init(&disks[i].d_lock, LOCK_RANK_DISK, "disk");
		waitq_init(&disks[i].d_waitq, "disk state");
		disk_unlock(enabled);
		return &disks[i];
	}

	disk_unlock(enabled);

	/* Reports a full registry. */
	return NULL;
}

/*
 * Gives an allocated disk the first unused sdX name.
 */
int
disk_alloc_sd_name(
	struct disk *disk)
{
	char candidate[DISK_NAME_MAX];
	unsigned number;
	unsigned i;
	bool enabled;
	int used;

	/* Rejects a missing disk or one that is not merely allocated. */
	if (disk == NULL)
		return EINVAL;
	enabled = disk_lock();
	if (disk_index(disk) < 0 || disk->d_state != DISK_ALLOCATED) {
		disk_unlock(enabled);
		return EINVAL;
	}

	/* Tries each name in order until one is unused by another slot. */
	for (number = 0; number < DISK_MAX; number++) {
		used = 0;
		if (sd_name(candidate, number) != 0)
			break;
		for (i = 0; i < DISK_MAX; i++) {
			if (disk_used[i] && &disks[i] != disk &&
			    name_equal(disks[i].d_name, candidate)) {
				used = 1;
				break;
			}
		}

		if (!used) {
			for (i = 0; i < DISK_NAME_MAX; i++) {
				disk->d_name[i] = candidate[i];
				if (candidate[i] == '\0')
					break;
			}

			disk_unlock(enabled);
			return 0;
		}
	}

	disk_unlock(enabled);

	/* Reports that every name is taken. */
	return ENOSPC;
}

/*
 * Gives an allocated disk its nvmeCnN name.
 */
int
disk_alloc_nvme_name(
	struct disk *disk,
	unsigned controller,
	unsigned namespace_id)
{
	char candidate[DISK_NAME_MAX];
	unsigned at;
	unsigned i;
	bool enabled;

	at = 0;

	/* Rejects a missing disk or the reserved namespace zero. */
	if (disk == NULL || namespace_id == 0)
		return EINVAL;

	/* Builds the name from the controller and namespace numbers. */
	candidate[at++] = 'n';
	candidate[at++] = 'v';
	candidate[at++] = 'm';
	candidate[at++] = 'e';
	if (name_append_unsigned(candidate, &at, controller) != 0 ||
	    at + 1U >= DISK_NAME_MAX)
		return ENAMETOOLONG;
	candidate[at++] = 'n';
	if (name_append_unsigned(candidate, &at, namespace_id) != 0)
		return ENAMETOOLONG;
	candidate[at] = '\0';

	/* The disk must be merely allocated and the name unused. */
	enabled = disk_lock();
	if (disk_index(disk) < 0 || disk->d_state != DISK_ALLOCATED) {
		disk_unlock(enabled);
		return EINVAL;
	}

	for (i = 0; i < DISK_MAX; i++) {
		if (disk_used[i] && &disks[i] != disk &&
		    name_equal(disks[i].d_name, candidate)) {
			disk_unlock(enabled);
			return EEXIST;
		}
	}

	for (i = 0; i <= at; i++)
		disk->d_name[i] = candidate[i];
	disk_unlock(enabled);

	/* Reports the assigned name. */
	return 0;
}

/*
 * Publishes an allocated disk in the registry.
 *
 * A disk without a parent needs a driver that can submit I/O; a
 * partition inherits its parent's driver.
 */
int
disk_create(
	struct disk *disk)
{
	struct disk **tail;
	struct disk *found;
	bool enabled;

	/* Rejects an incomplete description. */
	if (disk == NULL ||
	    disk->d_state != DISK_ALLOCATED ||
	    !name_valid(disk->d_name) ||
	    disk->d_block_size == 0 ||
	    disk->d_block_count == 0 ||
	    (disk->d_parent == NULL &&
	     (disk->d_ops == NULL || disk->d_ops->submit == NULL)))
		return EINVAL;

	/* The disk must be merely allocated and its name unique. */
	enabled = disk_lock();
	if (disk_index(disk) < 0 || disk->d_state != DISK_ALLOCATED) {
		disk_unlock(enabled);
		return EINVAL;
	}

	/* A reload owns every child namespace change beneath its physical disk. */
	if (disk->d_media_backing != NULL &&
	    (disk->d_parent != NULL || disk_index(disk->d_media_backing) < 0 ||
	     disk->d_media_backing->d_state != DISK_LIVE ||
	     disk_media_status(disk->d_media_backing) != 0)) {
		disk_unlock(enabled);
		return ENXIO;
	}

	if (disk->d_parent != NULL && disk_media_status(disk->d_parent) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}

	if (disk->d_parent != NULL &&
	    (disk_leaf(disk)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(disk, 0, disk->d_block_count, 0) != 0)) {
		disk_unlock(enabled);
		return EBUSY;
	}

	for (found = disk_head; found != NULL; found = found->d_next) {
		if (name_equal(found->d_name, disk->d_name)) {
			disk_unlock(enabled);
			return EEXIST;
		}
	}

	if (next_dev == 0) {
		disk_unlock(enabled);
		return ENOSPC;
	}

	/* Assigns the device number and appends the disk to the live list. */
	disk->d_dev = next_dev++;
	disk->d_state = DISK_LIVE;
	disk->d_next = NULL;
	if (disk->d_parent != NULL)
		refcount_get(&disk->d_parent->d_refs);
	if (disk->d_media_backing != NULL)
		refcount_get(&disk->d_media_backing->d_refs);
	tail = &disk_head;
	while (*tail != NULL)
		tail = &(*tail)->d_next;
	*tail = disk;
	live_count++;
	disk_table_generation++;

	/* A disk hw.diskstats lists changes the set's generation and keeps the one it appeared in. */
	if (disk->d_stats_kind != 0U && disk->d_parent == NULL) {
		disk_stats_generation++;
		disk->d_stats_generation = disk_stats_generation;
	}

	/* The registry may change again. */
	disk_unlock(enabled);

	/* The desktop hears the new disk. */
	disk_post_event(disk, KERN_SYSTEM_EVENT_ADD);

	/* Reports the published disk. */
	return 0;
}

/*
 * Removes a disk from the registry after its hardware went away.
 *
 * The disk slot stays allocated until every reference is dropped and
 * disk_destroy() frees it.
 */
void
disk_gone(
	struct disk *disk)
{
	struct disk **link;
	struct backing_mutation_guard guard;
	bool enabled;
	bool removed;

	/* Ignores a missing disk or one whose backing cannot be quiesced. */
	if (disk == NULL ||
	    backing_mutation_begin_disk(disk,
					0,
					disk->d_block_count,
					NULL,
					&guard) != 0)
		return;

	/* Only a live disk is unlinked. */
	removed = false;
	enabled = disk_lock();
	if (disk_leaf(disk)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(disk, 0, disk->d_block_count, 0) != 0)
		goto out;
	if (disk->d_state == DISK_GONE)
		goto out;
	if (disk->d_state != DISK_LIVE)
		goto out;
	for (link = &disk_head; *link != NULL; link = &(*link)->d_next) {
		if (*link == disk) {
			*link = disk->d_next;
			live_count--;
			disk_table_generation++;
			break;
		}
	}

	disk->d_next = NULL;
	disk_persistence_invalidate(disk);
	disk->d_state = DISK_GONE;
	disk_stats_gone(disk);
	removed = true;

out:
	disk_unlock(enabled);
	backing_mutation_end(&guard);

	/* The desktop hears the disk go, when it went now. */
	if (removed)
		disk_post_event(disk, KERN_SYSTEM_EVENT_REMOVE);
}

/*
 * Removes a live disk from the registry when nothing uses it.
 *
 * Open handles, in-flight I/O, or outside references keep the disk with
 * EBUSY, resident buffers are flushed and invalidated first.
 */
DISK_HIGH int
disk_gone_if_idle(
	struct disk *disk)
{
	struct disk **link;
	struct backing_mutation_guard guard;
	bool enabled;
	int error;

	/* Rejects a missing disk. */
	if (disk == NULL)
		return EINVAL;

	/* Keeps read-ahead off the device; read-ahead still running makes it busy. */
	error = buf_readahead_stop(disk, 0);
	if (error != 0) {
		buf_readahead_resume(disk);
		return error;
	}

	/* Rejects a disk whose backing cannot be quiesced. */
	error = backing_mutation_begin_disk(disk, 0, disk->d_block_count, NULL,
					    &guard);
	if (error != 0) {
		buf_readahead_resume(disk);
		return error;
	}

	/* A first idle check avoids flushing a disk that is plainly busy. */
	enabled = disk_lock();
	if (disk == NULL ||
	    disk_index(disk) < 0 ||
	    disk->d_state != DISK_LIVE) {
		disk_unlock(enabled);
		error = ENXIO;
		goto out;
	}

	if (disk->d_open_count != 0 ||
	    disk->d_inflight != 0 ||
	    disk->d_opening != 0 ||
	    disk->d_closing != 0 ||
	    disk_leaf(disk)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(disk, 0, disk->d_block_count, 0) != 0) {
		disk_unlock(enabled);
		error = EBUSY;
		goto out;
	}

	disk_unlock(enabled);

	/*
	 * Resident buffers pin their leaf disk.  Flush and invalidate them
	 * before applying the final external-reference test.
	 */
	error = buf_invalidate_disk(disk, 0);
	if (error != 0)
		goto out;

	/* Unlinks the disk only when it is still live and unreferenced. */
	enabled = disk_lock();
	if (disk_index(disk) < 0 || disk->d_state != DISK_LIVE) {
		disk_unlock(enabled);
		error = ENXIO;
		goto out;
	}

	if (disk->d_open_count != 0 ||
	    disk->d_inflight != 0 ||
	    disk->d_opening != 0 ||
	    disk->d_closing != 0 ||
	    disk_leaf(disk)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(disk, 0, disk->d_block_count, 0) != 0 ||
	    refcount_load(&disk->d_refs) != 1) {
		disk_unlock(enabled);
		error = EBUSY;
		goto out;
	}

	for (link = &disk_head; *link != NULL; link = &(*link)->d_next) {
		if (*link == disk) {
			*link = disk->d_next;
			live_count--;
			disk_table_generation++;
			break;
		}
	}

	disk->d_next = NULL;
	disk_persistence_invalidate(disk);
	disk->d_state = DISK_GONE;
	disk_stats_gone(disk);
	disk_unlock(enabled);
	error = 0;

	/* The desktop hears the disk go. */
	disk_post_event(disk, KERN_SYSTEM_EVENT_REMOVE);

out:
	backing_mutation_end(&guard);
	buf_readahead_resume(disk);

	/* Reports why the removal failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Frees the registry slot of an unpublished or gone disk.
 */
DISK_HIGH int
disk_destroy(
	struct disk *disk)
{
	int i;
	struct disk *parent;
	bool enabled;

	enabled = disk_lock();

	/* Rejects an unknown slot, a live disk, or one still in use. */
	i = disk_index(disk);
	if (i < 0 || !disk_used[i]) {
		disk_unlock(enabled);
		return EINVAL;
	}

	if (disk->d_state == DISK_LIVE) {
		disk_unlock(enabled);
		return EBUSY;
	}

	if (disk->d_state != DISK_ALLOCATED && disk->d_state != DISK_GONE) {
		disk_unlock(enabled);
		return EINVAL;
	}

	if (disk->d_open_count != 0 ||
	    disk->d_inflight != 0 ||
	    disk->d_opening != 0 ||
	    disk->d_closing != 0 ||
	    refcount_load(&disk->d_refs) != 1) {
		disk_unlock(enabled);
		return EBUSY;
	}

	/* Drops the parent reference and clears the slot. */
	parent = disk->d_parent;
	if (disk->d_state == DISK_GONE && parent != NULL)
		(void)refcount_put_not_last(&parent->d_refs);
	if (disk->d_state == DISK_GONE && disk->d_media_backing != NULL)
		(void)refcount_put_not_last(&disk->d_media_backing->d_refs);
	zero_bytes(disk, sizeof(*disk));
	disk_used[i] = 0;
	disk_unlock(enabled);

	/* Reports the freed slot. */
	return 0;
}

/*
 * Looks up a live disk by name and takes a reference.
 */
struct disk *
disk_find(
	const char *name)
{
	struct disk *disk;
	bool enabled;

	/* Rejects a missing name. */
	if (name == NULL)
		return NULL;

	/* Searches the live list and references a match. */
	enabled = disk_lock();
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (name_equal(disk->d_name, name))
			break;
	}

	if (disk != NULL) {
		KERN_TEST_CHECKPOINT(KERN_TEST_DISK_LOOKUP_BEFORE_REF, disk);
		refcount_get(&disk->d_refs);
	}

	disk_unlock(enabled);

	/* Reports the referenced disk, or NULL. */
	return disk;
}

/*
 * Looks up a live disk by device number and takes a reference.
 */
struct disk *
disk_find_by_dev(
	dev_t dev)
{
	struct disk *disk;
	bool enabled;

	enabled = disk_lock();

	/* Searches the live list and references a match. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (disk->d_dev == dev)
			break;
	}

	if (disk != NULL)
		refcount_get(&disk->d_refs);

	disk_unlock(enabled);

	/* Reports the referenced disk, or NULL. */
	return disk;
}

/*
 * Counts the live disks.
 */
unsigned
disk_count(
	void)
{
	unsigned count;
	bool enabled;

	enabled = disk_lock();
	count = live_count;
	disk_unlock(enabled);

	/* Reports the sampled count. */
	return count;
}

/*
 * Counts the bios in flight across every live disk.
 */
unsigned
disk_inflight_count(
	void)
{
	struct disk *disk;
	unsigned count;
	bool enabled;
	unsigned long irq;

	count = 0;
	enabled = disk_lock();

	/* Sums each disk's in-flight count under its own lock. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		irq = spin_lock_irqsave(&disk->d_lock);
		count += disk->d_inflight;
		spin_unlock_irqrestore(&disk->d_lock, irq);
	}

	disk_unlock(enabled);

	/* Reports the sampled total. */
	return count;
}

/*
 * Takes a reference to the live disk at an index in registration order.
 */
struct disk *
disk_at(
	unsigned index)
{
	struct disk *disk;

	/* Looks up the live disk without reporting the registry generation. */
	disk = disk_at_generation(index, NULL);

	/* Reports the referenced disk, or NULL past the end. */
	return disk;
}

/*
 * Takes a reference to the live disk at an index in registration order,
 * and reports the registry generation sampled under the same lock.
 */
struct disk *
disk_at_generation(
	unsigned index,
	uint32_t *generation)
{
	struct disk *disk;
	bool enabled;

	enabled = disk_lock();

	/* Records the registry generation of this walk. */
	if (generation != NULL)
		*generation = disk_table_generation;

	/* Walks the live list to the requested position. */
	disk = disk_head;
	while (disk != NULL && index != 0) {
		disk = disk->d_next;
		index--;
	}

	if (disk != NULL)
		refcount_get(&disk->d_refs);

	disk_unlock(enabled);

	/* Reports the referenced disk, or NULL past the end. */
	return disk;
}

/*
 * Collects referenced pointers to up to capacity live disks in registration
 * order under a single hold of the registry lock.
 *
 * If more than capacity disks are registered, only the first capacity disks
 * are referenced and placed in out; the rest are left untouched.  Callers
 * passing an array of DISK_MAX entries always receive every live disk because
 * the registry holds at most DISK_MAX disks at once.
 */
unsigned
disk_snapshot(
	struct disk **out,
	unsigned capacity)
{
	struct disk *disk;
	unsigned count;
	bool enabled;

	if (out == NULL || capacity == 0U)
		return 0U;

	count = 0U;
	enabled = disk_lock();

	for (disk = disk_head;
	     disk != NULL && count < capacity;
	     disk = disk->d_next) {
		refcount_get(&disk->d_refs);
		out[count++] = disk;
	}

	disk_unlock(enabled);

	return count;
}

/*
 * Takes a reference to a registered disk.
 */
void
disk_ref(
	struct disk *disk)
{
	bool enabled;

	/* Ignores a missing or unknown disk. */
	enabled = disk_lock();
	if (disk != NULL && disk_index(disk) >= 0)
		refcount_get(&disk->d_refs);
	disk_unlock(enabled);
}

/*
 * Drops a reference to a registered disk.
 */
void
disk_release(
	struct disk *disk)
{
	bool enabled;

	/* Ignores a missing or unknown disk; the slot outlives the last reference. */
	enabled = disk_lock();
	if (disk != NULL && disk_index(disk) >= 0)
		(void)refcount_put_not_last(&disk->d_refs);
	disk_unlock(enabled);
}

/*
 * Acquires a separately counted resident-buffer pin before cache publication.
 */
int
disk_buffer_acquire(
	struct disk *disk)
{
	bool enabled;
	int error;

	/* Takes a cache reference on a live device with present media. */
	enabled = disk_lock();
	error = 0;
	if (disk == NULL || disk_index(disk) < 0 || disk->d_state != DISK_LIVE ||
	    disk_media_status(disk) != 0)
		error = ENXIO;
	else if (disk->d_buffer_refs == UINT_MAX)
		error = EOVERFLOW;
	else {
		disk->d_buffer_refs++;
		refcount_get(&disk->d_refs);
	}

	disk_unlock(enabled);

	/* Reports whether the reference was granted. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases one resident-buffer pin, including after medium revocation.
 */
void
disk_buffer_release(
	struct disk *disk)
{
	bool enabled;

	/* Gives one cache reference back. */
	enabled = disk_lock();

	if (disk == NULL || disk_index(disk) < 0 || disk->d_buffer_refs == 0)
		HAL_FATAL("disk buffer reference underflow");

	disk->d_buffer_refs--;

	(void)refcount_put_not_last(&disk->d_refs);

	disk_unlock(enabled);
}

/*
 * Empties the registry and the buffer cache.
 */
void
disk_registry_reset(
	void)
{
	unsigned i;
	bool enabled;

	/* Drops every buffer before the disks they reference vanish. */
	buf_reset();

	/*
	 * Clears every slot and restarts device numbering.
	 */

	enabled = disk_lock();

	zero_bytes(disks, sizeof(disks));
	for (i = 0; i < DISK_MAX; i++)
		disk_used[i] = 0;
	disk_head = NULL;
	live_count = 0;
	disk_table_generation++;
	admin_count = 0;
	next_dev = 1;

	disk_unlock(enabled);
}

/*
 * Copies the versioned geometry of a referenced live block device.
 */
DISK_HIGH int
disk_block_info(
	struct disk *disk,
	struct kern_block_info *info)
{
	bool enabled;
	unsigned i;

	/* Validates the caller's ABI and reserved fields before touching the disk. */
	if (info == NULL ||
	    info->version != KERN_BLOCK_VERSION ||
	    info->struct_size != sizeof(*info))
		return EINVAL;

	for (i = 0; i < 4; i++) {
		if (info->reserved[i] != 0)
			return EINVAL;
	}

	enabled = disk_lock();

	/* Rejects an absent disk while its publication state is locked. */
	if (disk == NULL ||
	    disk_index(disk) < 0 ||
	    disk->d_state != DISK_LIVE || disk_media_status(disk) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}

	/* Publishes one coherent device, parent and sector-geometry snapshot. */
	kern_memset(info, 0, sizeof(*info));
	info->version = KERN_BLOCK_VERSION;
	info->struct_size = sizeof(*info);
	info->device = (uint32_t)disk->d_dev;
	info->parent_device = disk->d_parent != NULL ? (uint32_t)disk->d_parent->d_dev : 0;
	info->flags = disk->d_flags & (DISK_READ_ONLY | DISK_REMOVABLE | DISK_PARTITION);

	/* Exposes the backing capability without leaking internal flag values. */
	if ((disk->d_flags & DISK_FILE_BACKED) != 0)
		info->flags |= KERN_BLOCK_FILE_BACKED;

	info->sector_size = disk->d_block_size;
	info->sector_count = disk->d_block_count;
	info->parent_offset = disk->d_parent_offset;
	kern_memcpy(info->name, disk->d_name, sizeof(info->name));

	disk_unlock(enabled);

	/* Reports the completed snapshot. */
	return 0;
}

/*
 * Copies the description of a live disk found by name.
 */
DISK_HIGH int
disk_get_info(
	const char *name,
	struct disk_info *result)
{
	struct disk *disk;
	bool enabled;

	/* Rejects a missing name or result. */
	if (name == NULL || result == NULL)
		return EINVAL;

	enabled = disk_lock();

	/* Copies the description of the first name match. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (name_equal(name, disk->d_name)) {
			disk_copy_info(disk, result);
			disk_unlock(enabled);
			return 0;
		}
	}

	disk_unlock(enabled);

	/* Reports an unknown name. */
	return ENOENT;
}

/*
 * Gives an allocated disk the kind of device it is, so that hw.diskstats
 * lists it and counts its work (ws134-p006).
 *
 * The driver of a physical whole disk calls it before disk_create(); a
 * disk without a kind (a partition, a loop disk, a file system's) is not
 * listed.
 */
DISK_HIGH void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	bool enabled;
	int index;

	/* Nothing to mark. */
	if (disk == NULL)
		return;

	/* Only a disk that is allocated and not yet published takes a kind. */
	enabled = disk_lock();

	/* A slot of the registry, not yet published. */
	index = disk_index(disk);
	if (index >= 0 && disk->d_state == DISK_ALLOCATED)
		disk->d_stats_kind = kind;

	/* The registry may change again. */
	disk_unlock(enabled);
}

/*
 * Names a disk's hardware for the block table: the vendor, the model and the
 * serial number, as the bytes the device reported.
 *
 * The driver of a physical whole disk calls it before disk_create(); a disk
 * already published keeps what it had.
 */
DISK_HIGH void
disk_set_identity(
	struct disk *disk,
	const struct disk_identity *identity)
{
	bool enabled;
	int index;

	/* Nothing to name. */
	if (disk == NULL || identity == NULL)
		return;

	/* Only a disk that is allocated and not yet published takes its names. */
	enabled = disk_lock();

	/* Stores each name, which stays unchanged from the publication on. */
	index = disk_index(disk);
	if (index >= 0 && disk->d_state == DISK_ALLOCATED) {
		disk_copy_name(disk->d_vendor, sizeof(disk->d_vendor), identity->vendor, identity->vendor_length);
		disk_copy_name(disk->d_model, sizeof(disk->d_model), identity->model, identity->model_length);
		disk_copy_name(disk->d_serial, sizeof(disk->d_serial), identity->serial, identity->serial_length);
	}

	/* The registry may change again. */
	disk_unlock(enabled);
}

/*
 * Records the kind of partition table a scan found on a disk ("gpt", "dos",
 * "mac", "sun"), or "" for none.
 *
 * A published disk takes it too, since its partitions may be read again.
 */
DISK_HIGH void
disk_set_table(
	struct disk *disk,
	const char *table)
{
	bool enabled;
	int index;
	size_t length;

	/* Nothing to record. */
	if (disk == NULL || table == NULL)
		return;

	/* Takes the length of the kind, no further than its field reaches. */
	for (length = 0; length + 1U < sizeof(disk->d_table); length++) {
		if (table[length] == '\0')
			break;
	}

	/* A reader of the block table takes the lock and sees one whole kind. */
	enabled = disk_lock();

	/* Stores it on a slot of the registry. */
	index = disk_index(disk);
	if (index >= 0)
		disk_copy_name(disk->d_table, sizeof(disk->d_table), table, length);

	/* The registry may change again. */
	disk_unlock(enabled);
}

/*
 * Copies the kind of partition table recorded on a disk into table, "" for
 * none and for a disk that is not in the registry.
 */
DISK_HIGH void
disk_copy_table(
	const struct disk *disk,
	char *table,
	size_t size)
{
	bool enabled;
	int index;
	size_t length;

	/* Refuses an output that cannot hold even the end of a text. */
	if (table == NULL || size == 0)
		return;

	/* Answers with no table when there is no disk. */
	table[0] = '\0';
	if (disk == NULL)
		return;

	/* A writer of the field holds the same lock. */
	enabled = disk_lock();

	/* Copies the recorded kind, cut to the output. */
	index = disk_index(disk);
	if (index >= 0) {
		length = sizeof(disk->d_table);
		if (length >= size)
			length = size - 1U;
		kern_memcpy(table, disk->d_table, length);
		table[length] = '\0';
	}

	/* The registry may change again. */
	disk_unlock(enabled);
}

/*
 * Writes hw.diskstats into output: the header and an entry for each
 * listed disk, in the order they appeared (ws134-p006).
 *
 * *needed is always the length the value takes.  With output NULL nothing
 * is written; with capacity smaller than *needed nothing is written and
 * ENOMEM is reported.  The registry lock is held throughout, so the
 * entries and the generation are of one moment.
 */
DISK_HIGH int
disk_stats_copy(
	void *output,
	size_t capacity,
	size_t *needed)
{
	struct disk_stats_header header;
	struct disk_stats_entry entry;
	struct disk *disk;
	uint8_t *place;
	uint32_t count;
	bool enabled;
	int error;

	/* The listed disks and the length they take, all under the registry lock. */
	enabled = disk_lock();

	/* The physical whole disks with a kind. */
	count = 0;
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (disk->d_stats_kind != 0U && disk->d_parent == NULL)
			count++;
	}

	/* The length, and nothing written without a buffer or with one too small. */
	*needed = sizeof(header) + (size_t)count * sizeof(entry);
	error = 0;
	if (output != NULL && capacity < *needed)
		error = ENOMEM;
	if (output == NULL || error != 0) {
		disk_unlock(enabled);
		return error;
	}

	/* The header. */
	zero_bytes(&header, sizeof(header));
	header.version = DISK_STATS_VERSION;
	header.struct_size = sizeof(header);
	header.element_size = sizeof(entry);
	header.count = count;
	header.generation = disk_stats_generation;
	place = output;
	kern_memcpy(place, &header, sizeof(header));
	place += sizeof(header);

	/* Each listed disk after it. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		/* Not a physical whole disk with a kind. */
		if (disk->d_stats_kind == 0U || disk->d_parent != NULL)
			continue;

		/* Its name, kind and flags, its id and generation. */
		zero_bytes(&entry, sizeof(entry));
		kern_memcpy(entry.name, disk->d_name, sizeof(entry.name));
		entry.name[sizeof(entry.name) - 1U] = '\0';
		entry.kind = disk->d_stats_kind;
		if ((disk->d_flags & DISK_READ_ONLY) != 0U)
			entry.flags |= DISK_STATS_READ_ONLY;
		if ((disk->d_flags & DISK_REMOVABLE) != 0U)
			entry.flags |= DISK_STATS_REMOVABLE;
		entry.id = (uint64_t)disk->d_dev;
		entry.generation = disk->d_stats_generation;

		/* Its work and what is outstanding. */
		entry.read_ops = disk->d_stats_read_ops;
		entry.write_ops = disk->d_stats_write_ops;
		entry.read_bytes = disk->d_stats_read_bytes;
		entry.write_bytes = disk->d_stats_write_bytes;
		entry.read_ns = disk->d_stats_read_ns;
		entry.write_ns = disk->d_stats_write_ns;
		entry.busy_ns = disk->d_stats_busy_ns;
		entry.inflight = disk->d_inflight;

		/* Into its place. */
		kern_memcpy(place, &entry, sizeof(entry));
		place += sizeof(entry);
	}

	/* The registry may change again. */
	disk_unlock(enabled);

	/* Succeeded: the value is written. */
	return 0;
}

/*
 * Copies the descriptions of every live disk.
 *
 * The count is always reported; the copy happens only when the array
 * can hold every entry.
 */
DISK_HIGH int
disk_registry_snapshot(
	struct disk_info *entries,
	unsigned capacity,
	unsigned *count_out)
{
	struct disk *disk;
	unsigned count;
	bool enabled;

	count = 0;

	/* Rejects a missing count or a capacity without an array. */
	if (count_out == NULL || (capacity != 0 && entries == NULL))
		return EINVAL;

	enabled = disk_lock();

	/* Counts the live disks, then copies them when they fit. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next)
		count++;
	*count_out = count;
	if (count > capacity) {
		disk_unlock(enabled);
		return ENOSPC;
	}
	count = 0;
	for (disk = disk_head; disk != NULL; disk = disk->d_next)
		disk_copy_info(disk, &entries[count++]);

	disk_unlock(enabled);

	/* Reports the copied snapshot. */
	return 0;
}

/*
 * Opens a live disk, calling the driver's open on every open.
 *
 * Each successful open holds a reference until the matching close.
 */
int
disk_open(
	struct disk *disk)
{
	int error;
	bool enabled;

	error = 0;

	enabled = disk_lock();

	/* Rejects a missing, unknown, or dead disk. */
	if (disk == NULL ||
	    disk_index(disk) < 0 ||
	    disk->d_state != DISK_LIVE || disk_media_status(disk) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}

	/* Holds a temporary lifetime reference across the driver call. */
	if (disk_leaf(disk)->d_reload_owner != NULL ||
	    disk_admin_conflict_locked(disk, 0, disk->d_block_count, 0) != 0) {
		disk_unlock(enabled);
		return EBUSY;
	}

	disk->d_opening++;
	refcount_get(&disk->d_refs);

	disk_unlock(enabled);

	if (disk->d_ops != NULL && disk->d_ops->open != NULL)
		error = disk->d_ops->open(disk);

	enabled = disk_lock();

	/* Counts the open only while the disk is still live. */
	disk->d_opening--;
	if (error == 0) {
		if (disk->d_state != DISK_LIVE || disk_media_status(disk) != 0) {
			error = ENXIO;
		} else {
			disk->d_open_count++;
			refcount_get(&disk->d_refs);
		}
	}
	(void)refcount_put_not_last(&disk->d_refs);

	disk_unlock(enabled);

	/* Undoes the driver open of a disk that died meanwhile. */
	if (error == ENXIO && disk->d_ops != NULL && disk->d_ops->close != NULL)
		disk->d_ops->close(disk);

	/* Reports why the open failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens a live disk found by device number.
 */
DISK_HIGH int
disk_open_by_dev(
	dev_t dev,
	struct disk **result)
{
	struct disk *disk;
	int error;
	bool enabled;

	/* Rejects a missing result. */
	if (result == NULL)
		return EINVAL;
	*result = NULL;

	/* Finds and references the disk. */
	enabled = disk_lock();
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (disk->d_dev == dev)
			break;
	}

	if (disk == NULL) {
		disk_unlock(enabled);
		return ENXIO;
	}

	refcount_get(&disk->d_refs);
	disk_unlock(enabled);

	/* Opens it and drops the lookup reference. */
	error = disk_open(disk);
	disk_release(disk);
	if (error == 0)
		*result = disk;

	/* Reports why the open failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Closes an open disk, calling the driver's close on every close.
 */
void
disk_close(
	struct disk *disk)
{
	bool enabled;

	/* Ignores a missing, unknown, or unopened disk. */
	enabled = disk_lock();
	if (disk == NULL || disk_index(disk) < 0 || disk->d_open_count == 0) {
		disk_unlock(enabled);
		return;
	}

	disk->d_open_count--;
	disk->d_closing++;
	disk_unlock(enabled);

	/* Tells the driver, then drops the open's reference. */
	if (disk->d_ops != NULL && disk->d_ops->close != NULL)
		disk->d_ops->close(disk);

	enabled = disk_lock();
	disk->d_closing--;
	disk_unlock(enabled);

	disk_release(disk);
}

/*
 * Forwards a control request to a live disk's driver.
 */
int
disk_ioctl(
	struct disk *disk,
	unsigned long request,
	void *argument)
{
	int error;
	bool enabled;

	enabled = disk_lock();

	/* Rejects a missing, unknown, or dead disk. */
	if (disk == NULL ||
	    disk_index(disk) < 0 ||
	    disk->d_state != DISK_LIVE || disk_media_status(disk) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}
	refcount_get(&disk->d_refs);

	disk_unlock(enabled);

	/* Forwards the request when the driver handles controls. */
	if (disk->d_ops == NULL || disk->d_ops->ioctl == NULL) {
		disk_release(disk);
		return EOPNOTSUPP;
	}

	error = disk->d_ops->ioctl(disk, request, argument);

	disk_release(disk);

	/* Reports why the driver's failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Invalidates proof without changing outstanding request ownership.
 */
void
disk_persistence_invalidate(
	struct disk *disk)
{
	struct disk *leaf;
	unsigned long irq;

	/* Invalidates the live object's physical ancestry under its state lock. */
	if (disk == NULL)
		return;

	leaf = disk_leaf(disk);

	irq = spin_lock_irqsave(&leaf->d_lock);

	disk_persistence_invalidate_locked(leaf);
	if (leaf->d_media_epoch != UINT64_MAX)
		leaf->d_media_epoch++;

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Retires durability proof while the same-medium command owner recovers.
 */
void
disk_persistence_forget(
	struct disk *disk)
{
	struct disk *leaf;
	unsigned long irq;

	/* Forgets the persistence record of the physical device. */
	if (disk == NULL)
		return;

	leaf = disk_leaf(disk);

	irq = spin_lock_irqsave(&leaf->d_lock);

	disk_persistence_invalidate_locked(leaf);

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Closes the original medium without touching its outstanding owners.
 */
void
disk_media_revoke(
	struct disk *disk)
{
	struct disk *leaf;
	bool enabled;

	/* Marks the media of the physical device gone, once. */
	if (disk == NULL)
		return;

	leaf = disk_leaf(disk);

	enabled = disk_lock();
	if (!atomic_raw_load_acquire(&leaf->d_media_revoked)) {
		atomic_raw_store_release(&leaf->d_media_revoked, 1U);
		disk_persistence_invalidate(leaf);
	}
	disk_unlock(enabled);
}

/*
 * Tells, once, that a physical device's medium is closed for good while it
 * may be in use (a mounted USB stick pulled out, or a device given up after
 * failures): revokes the medium if it is not revoked yet, and posts the
 * REMOVE of its live partitions and of itself to the system's events.  The
 * disks stay registered until they are idle and retired (disk_media_retire);
 * in the meantime every I/O and open fails with ENXIO, so a reader that
 * looks again sees them gone.
 */
void
disk_media_gone(
	struct disk *disk)
{
	struct disk *gone[DISK_GONE_POST_MAX];
	struct disk *leaf;
	struct disk *child;
	unsigned count;
	unsigned index;
	bool enabled;

	/* Nothing to do without a disk. */
	if (disk == NULL)
		return;

	/* The medium goes first: no I/O reaches it from here on. */
	leaf = disk_leaf(disk);
	disk_media_revoke(leaf);

	/* Its live partitions and itself, pinned, once. */
	count = 0;
	enabled = disk_lock();

	if (!leaf->d_media_gone_posted) {
		leaf->d_media_gone_posted = 1U;
		for (child = disk_head; child != NULL && count + 1U < DISK_GONE_POST_MAX; child = child->d_next) {
			/* A partition of this device. */
			if (child->d_parent != leaf)
				continue;
			refcount_get(&child->d_refs);
			gone[count] = child;
			count++;
		}

		/* The device itself, when it is still listed. */
		if (leaf->d_state == DISK_LIVE) {
			refcount_get(&leaf->d_refs);
			gone[count] = leaf;
			count++;
		}
	}

	disk_unlock(enabled);

	/* Posted outside the registry lock, the partitions before the device; the pins go. */
	for (index = 0; index < count; index++) {
		disk_post_event(gone[index], KERN_SYSTEM_EVENT_REMOVE);
		disk_release(gone[index]);
	}
}

/*
 * Retires unused revoked ancestry without writing its old buffers to media.
 */
int
disk_media_retire(
	struct disk *disk)
{
	struct backing_mutation_guard guard;
	struct disk **link, *child;
	bool enabled;
	int error, index;

	/* Keeps read-ahead off the device; read-ahead still running makes it busy. */
	error = buf_readahead_stop(disk, 0);
	if (error != 0) {
		buf_readahead_resume(disk);
		return error;
	}

	/* Excludes every claim on the device before retiring it. */
	error = backing_mutation_begin_retired_disk(disk, &guard);
	if (error != 0) {
		buf_readahead_resume(disk);
		return error;
	}

	enabled = disk_lock();

	/* Requires the device to be completely idle. */
	error = disk_media_idle_locked(disk, 0);
	if (error != 0) {
		disk_unlock(enabled);
		backing_mutation_end(&guard);
		buf_readahead_resume(disk);
		return error;
	}

	/* The extra pin also excludes a concurrent retirement attempt. */
	refcount_get(&disk->d_refs);

	disk_unlock(enabled);

	error = buf_discard_media(disk);
	enabled = disk_lock();

	if (error == 0)
		error = disk_media_idle_locked(disk, 1);

	if (error == 0 && disk->d_buffer_refs != 0)
		error = EBUSY;

	if (error == 0) {
		/* All fallible checks precede removal of any published child. */
		for (link = &disk_head; *link != NULL;) {
			child = *link;
			if (child != disk && child->d_parent != disk) {
				link = &child->d_next;
				continue;
			}

			*link = child->d_next;
			live_count--;
			disk_table_generation++;
			if (child == disk) {
				disk->d_next = NULL;
				disk->d_state = DISK_GONE;
			} else {
				index = disk_index(child);
				(void)refcount_put_not_last(&disk->d_refs);
				zero_bytes(child, sizeof(*child));
				disk_used[index] = 0;
			}
		}
	}

	(void)refcount_put_not_last(&disk->d_refs);

	disk_unlock(enabled);
	backing_mutation_end(&guard);
	buf_readahead_resume(disk);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tests media admission independently of reference ownership and transport.
 */
int
disk_media_status(
	const struct disk *disk)
{
	if (disk == NULL)
		return ENXIO;
	while (disk != NULL) {
		if (atomic_raw_load_acquire(&disk->d_media_revoked))
			return ENXIO;
		if (disk->d_parent != NULL)
			disk = disk->d_parent;
		else
			disk = disk->d_media_backing;
	}

	return 0;
}

/* Retains legacy refusal semantics: a refused synchronous BIO has no callback. */
int
bio_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct disk *leaf;
	uint64_t now;
	bool enabled;
	int error;

	/* Admits the request, which pins the device it names. */
	error = bio_admit(disk, bio);
	if (error != 0)
		return error;

	/* Hands it to the driver, undoing the admission on a refusal (the time read before the registry lock). */
	leaf = bio->b_leaf_disk;
	error = bio_dispatch(bio);
	if (error != 0) {
		disk_write_retire(leaf, bio, error, 0);
		enabled = disk_lock_stamped(leaf, &now);
		leaf->d_inflight--;
		bio_inflight_unlink(leaf, bio);
		disk_stats_end(leaf, bio, 0, 0, now);
		(void)refcount_put_not_last(&leaf->d_refs);
		bio->b_state = BIO_NEW;
		bio->b_leaf_disk = NULL;
		disk_unlock(enabled);
	}

	/* Reports why the submission failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Completes a submitted bio on behalf of its driver.
 *
 * Waiters are woken, the leaf is unpinned, and the completion callback
 * runs last without any lock held.
 */
void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	struct disk *leaf;
	uint64_t now;
	unsigned long bio_irq;
	bool enabled;
	void (*done)(struct bio *);

	/* Ignores a missing or never-submitted bio. */
	if (bio == NULL || !bio->b_initialized)
		return;

	/* Records the result once and wakes the waiters. */
	bio_irq = spin_lock_irqsave(&bio->b_lock);

	if (bio->b_state != BIO_SUBMITTED) {
		spin_unlock_irqrestore(&bio->b_lock, bio_irq);
		return;
	}

	leaf = bio->b_leaf_disk;
	if (leaf != NULL && disk_media_status(leaf) != 0) {
		error = ESTALE;
		transferred = 0;
	}

	if (error == 0 && leaf != NULL && bio->b_op == BIO_WRITE &&
	    transferred != (uint64_t)bio->b_block_count * leaf->d_block_size)
		error = EIO;

	io_stats_record(bio->b_op == BIO_FLUSH ?
			IO_COMPLETE_FLUSH :
			(bio->b_op == BIO_READ ?
			 IO_COMPLETE_READ :
			 IO_COMPLETE_WRITE),
			transferred);

	if (error != 0)
		io_stats_record(IO_COMPLETE_ERROR, transferred);

	if (error != 0 &&
	    leaf != NULL &&
	    bio->b_op != BIO_READ &&
	    io_error_record != NULL)
		io_error_record(&leaf->d_write_error, error);

	bio->b_error = error;
	bio->b_transferred = transferred;

	/* Captures all caller-owned fields before making storage reusable. */
	done = bio->b_done;
	disk_write_retire(leaf, bio, error, transferred);

	/* Unpins the leaf; the time for its statistics is read before the registry lock. */
	now = 0;
	if (leaf != NULL)
		now = disk_stats_stamp(leaf);
	enabled = disk_lock();
	if (leaf != NULL && leaf->d_inflight != 0) {
		leaf->d_inflight--;
		disk_stats_end(leaf, bio, transferred, 1, now);
	}
	if (leaf != NULL)
		bio_inflight_unlink(leaf, bio);

	/* The completion's pin on the leaf is dropped. */
	if (leaf != NULL)
		(void)refcount_put_not_last(&leaf->d_refs);
	disk_unlock(enabled);

	/* Publishes completion only after all leaf accounting is finished. */
	bio->b_state = BIO_COMPLETED;
	waitq_wake_all(&bio->b_waitq);

	spin_unlock_irqrestore(&bio->b_lock, bio_irq);

	/* Runs the completion callback unlocked. */
	if (done != NULL)
		done(bio);
}

/*
 * Maps a block range down the partition stack to its leaf disk.
 */
int
disk_resolve_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct disk **leaf_out,
	uint64_t *mapped_out)
{
	struct disk *leaf;
	uint64_t mapped;
	struct disk *parent;

	/* Rejects a missing operand, a dead disk, or a range outside it. */
	if (disk == NULL ||
	    leaf_out == NULL ||
	    mapped_out == NULL ||
	    count == 0)
		return EINVAL;
	if (disk->d_state != DISK_LIVE || disk_media_status(disk) != 0)
		return ENXIO;
	if (block >= disk->d_block_count || count > disk->d_block_count - block)
		return EOVERFLOW;

	/* Adds each level's offset, requiring a live parent of equal block size. */
	leaf = disk;
	mapped = block;
	while (leaf->d_parent != NULL) {
		parent = leaf->d_parent;
		if (parent->d_state != DISK_LIVE)
			return ENXIO;
		if (parent->d_block_size != leaf->d_block_size)
			return EOPNOTSUPP;
		if (mapped > UINT64_MAX - leaf->d_parent_offset)
			return EOVERFLOW;
		mapped += leaf->d_parent_offset;
		leaf = parent;
	}

	if (mapped >= leaf->d_block_count ||
	    count > leaf->d_block_count - mapped)
		return EOVERFLOW;

	*leaf_out = leaf;
	*mapped_out = mapped;

	/* Reports the resolved leaf range. */
	return 0;
}

/*
 * Waits for a submitted bio to complete.
 *
 * Without a current thread, as during early boot, the wait spins.
 */
int
bio_wait(
	struct bio *bio)
{
	struct thread *thread;
	unsigned long irq;
	int error;
	uint64_t sequence;

	/* Rejects a missing or never-submitted bio. */
	if (bio == NULL || !bio->b_initialized || bio->b_done != NULL)
		return EINVAL;

	/* Finds the current thread when the scheduler is linked in. */
	if (thread_current != NULL)
		thread = thread_current();
	else
		thread = NULL;

	/* A thread sleeps on the completion queue. */
	if (thread != NULL) {
		irq = spin_lock_irqsave(&bio->b_lock);
		while (bio->b_state == BIO_SUBMITTED) {
			sequence = waitq_sequence(&bio->b_waitq);
			error = waitq_sleep(&bio->b_waitq,
					    &bio->b_lock,
					    sequence,
					    0,
					    0);
			if (error != 0 && error != EAGAIN) {
				spin_unlock_irqrestore(&bio->b_lock, irq);
				return error;
			}
		}

		if (bio->b_state == BIO_COMPLETED)
			error = bio->b_error;
		else
			error = EINVAL;

		spin_unlock_irqrestore(&bio->b_lock, irq);

		/* A shutdown counts the time of a failed request; a successful one ends the count so far. */
		if (shutdown_limit_request != NULL)
			shutdown_limit_request(bio->b_submitted, error);

		/* What was written is said on the screen when the shutdown lasts. */
		if (shutdown_limit_written != NULL && error == 0 && bio->b_op == BIO_WRITE)
			shutdown_limit_written(bio->b_transferred);
		return error;
	}

	/* Without a thread the wait polls the state. */
	for (;;) {
		irq = spin_lock_irqsave(&bio->b_lock);
		if (bio->b_state != BIO_SUBMITTED)
			break;
		spin_unlock_irqrestore(&bio->b_lock, irq);
		hal_compiler_barrier();
	}

	if (bio->b_state == BIO_COMPLETED)
		error = bio->b_error;
	else
		error = EINVAL;

	spin_unlock_irqrestore(&bio->b_lock, irq);

	/* Reports why the completion failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Notes, with the leaf's lock held, a flush that the device was given and
 * failed.  Returns 1 when it is the first one that may have lost writes.
 */
static int
disk_flush_note_locked(
	struct disk *leaf,
	int error)
{
	int first;

	/* Nothing can be lost while the last good flush covers every write. */
	if (leaf->d_write_accepted == leaf->d_flush_covered)
		return 0;

	/* Leaves out the failures that never reached the device's cache. */
	switch (error) {
	case ENOMEM:
	case EINTR:
	case EAGAIN:
	case EBUSY:
	case EINVAL:
	case EOPNOTSUPP:
		return 0;
	default:
		break;
	}

	/* Any other failure, a timeout included, may have dropped the cache. */
	first = 0;
	if (leaf->d_flush_lost == 0)
		first = 1;
	atomic_raw_store_release(&leaf->d_flush_lost, leaf->d_flush_lost + 1U);

	/* Reports whether this is the first loss. */
	return first;
}

/* Says why the volumes of a disk stop, unless its medium is gone. */
static void
disk_flush_tell(
	struct disk *leaf,
	int error)
{
	int gone;

	/* A medium that is gone takes nothing anyway. */
	gone = disk_media_status(leaf);
	if (gone != 0)
		return;

	kern_logf("disk: %s: a cache flush failed (error %d): writes since the last good one may be lost, and fsync and read-write mounts of the disk fail until it is attached again or the system is restarted\n",
		  leaf->d_name,
		  error);
}

/*
 * Notes a flush that a driver made by itself and that failed, so that the
 * loss is answered as one of bio_flush() is.  The driver still keeps the
 * disk's next flush away.
 */
void
disk_flush_failed(
	struct disk *disk,
	int error)
{
	struct disk *leaf;
	unsigned long irq;
	int first;

	leaf = disk_leaf(disk);
	irq = spin_lock_irqsave(&leaf->d_lock);

	first = disk_flush_note_locked(leaf, error);

	spin_unlock_irqrestore(&leaf->d_lock, irq);

	/* Says it once. */
	if (first)
		disk_flush_tell(leaf, error);
}

/*
 * Notes a flush that a driver made by itself and that worked, so that the
 * writes it put on the medium are not taken for lost by a later failure: a
 * flush before a sleep is the one most likely to cover what a failing first
 * flush after the resume would otherwise be blamed for.
 */
void
disk_flush_succeeded(
	struct disk *disk)
{
	struct disk *leaf;
	unsigned long irq;

	leaf = disk_leaf(disk);
	irq = spin_lock_irqsave(&leaf->d_lock);

	/*
	 * The completed writes are those the device took before the flush: the
	 * caller keeps writes away from it since before the flush was given.  One
	 * that still waits for the driver is past them, and is not covered.
	 */
	if (leaf->d_write_completed > leaf->d_flush_covered)
		leaf->d_flush_covered = leaf->d_write_completed;

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/* Counts the failed flushes that may have lost writes of a disk's device. */
unsigned
disk_flush_lost(
	struct disk *disk)
{
	unsigned lost;

	/* The count is kept on the leaf, and never returns to 0. */
	lost = atomic_raw_load_acquire(&disk_leaf(disk)->d_flush_lost);

	/* Reports the count. */
	return lost;
}

/*
 * Flushes a disk's write cache, waits for the flush, and answers for every
 * write the device has taken since it was found.
 *
 * A later flush that works does not bring back what a failed one lost, so
 * after such a loss this answers EROFS until the disk goes: the cache may
 * still show the lost writes, and nobody can tell which they are.
 */
int
bio_flush(
	struct disk *disk)
{
	unsigned lost;
	int error;

	/* Reports why this flush failed. */
	error = bio_flush_device(disk);
	if (error != 0)
		return error;

	/* Refuses to answer for writes an earlier flush lost. */
	lost = disk_flush_lost(disk);
	if (lost != 0)
		return EROFS;

	/* Succeeded: every write the device has taken is on the medium. */
	return 0;
}

/*
 * Flushes a disk's write cache and waits for the flush, and answers for this
 * flush only.
 */
int
bio_flush_device(
	struct disk *disk)
{
	struct disk *leaf;
	struct bio bio;
	struct thread *thread;
	uint64_t target, epoch, sequence;
	uint64_t started, waited;
	unsigned long irq;
	int error, reusable, busy, issued, first;

	/* Retains reload admission even when a proof avoids physical I/O. */
	error = disk_cache_enter(disk, &leaf);
	if (error != 0)
		return error;

	thread = thread_current != NULL ? thread_current() : NULL;

	irq = spin_lock_irqsave(&leaf->d_lock);

	target = leaf->d_write_accepted;
	started = sched_ticks();
	busy = leaf->d_flush_busy;

	/* Waits for earlier flush ownership and holes in this captured prefix. */
	while (leaf->d_flush_busy || leaf->d_write_completed < target) {
		sequence = waitq_sequence(&leaf->d_waitq);
		if (thread == NULL) {
			spin_unlock_irqrestore(&leaf->d_lock, irq);
			hal_compiler_barrier();
			irq = spin_lock_irqsave(&leaf->d_lock);
		} else {
			error = waitq_sleep(&leaf->d_waitq, &leaf->d_lock, sequence, 0, 0);
			if (error != 0 && error != EAGAIN) {
				spin_unlock_irqrestore(&leaf->d_lock, irq);
				disk_cache_leave(disk);
				return error;
			}
		}
	}

	/* Uses only an explicit driver guarantee in the same unexpired epoch. */
	epoch = leaf->d_persist_epoch;
	reusable = (leaf->d_flags & DISK_FLUSH_PROOF) != 0 &&
		target != UINT64_MAX && epoch != UINT64_MAX &&
		leaf->d_stable_valid && leaf->d_stable_epoch == epoch &&
		leaf->d_write_stable >= target;

	/* Counts the call and its wait. */
	waited = sched_ticks();
	leaf->d_flush_calls++;
	leaf->d_flush_wait_ticks += waited - started;
	if (busy)
		leaf->d_flush_busy_waits++;
	if (reusable) {
		leaf->d_flush_proof_skips++;
		spin_unlock_irqrestore(&leaf->d_lock, irq);
		disk_cache_leave(disk);
		return 0;
	}

	leaf->d_flush_busy = 1;

	spin_unlock_irqrestore(&leaf->d_lock, irq);

	/* Issues a real barrier after the complete captured prefix. */
	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = BIO_FLUSH;
	issued = 0;
	error = bio_submit(disk, &bio);
	if (error == 0) {
		issued = 1;
		error = bio_wait(&bio);
	}

	/* Publishes this target only; later accepted writes need another barrier. */
	irq = spin_lock_irqsave(&leaf->d_lock);
	leaf->d_flush_request_ticks += sched_ticks() - waited;

	if (error == 0 && (leaf->d_flags & DISK_FLUSH_PROOF) != 0 &&
	    epoch == leaf->d_persist_epoch &&
	    epoch != UINT64_MAX && target != UINT64_MAX) {
		leaf->d_write_stable = target;
		leaf->d_stable_epoch = epoch;
		leaf->d_stable_valid = 1;
	} else {
		disk_persistence_invalidate_locked(leaf);
	}

	/* A flush the device completed restarts the count of failed flushes. */
	first = 0;
	if (error == 0) {
		leaf->d_flush_good++;
		leaf->d_flush_covered = target;
	} else if (issued) {
		first = disk_flush_note_locked(leaf, error);
	}

	leaf->d_flush_busy = 0;
	waitq_wake_all(&leaf->d_waitq);

	spin_unlock_irqrestore(&leaf->d_lock, irq);

	/* Says the first loss, while the disk is still held. */
	if (first)
		disk_flush_tell(leaf, error);

	disk_cache_leave(disk);

	/* Preserves the physical barrier result for upper dirty owners. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Samples the write frontier of the physical device behind a disk.
 *
 * Every write to the device, through a partition, the whole disk, the
 * buffer cache or a filesystem, is admitted here before it reaches the
 * driver, so a reader that compares two samples learns whether the
 * device's contents can have changed in between.
 */
void
disk_write_frontier_sample(
	struct disk *disk,
	struct disk_write_frontier *frontier)
{
	struct disk *leaf;
	unsigned long irq;

	/* Finds the physical device whose writes are counted. */
	leaf = disk_leaf(disk);

	/* Copies the counts and whether any admitted write is still in flight. */
	irq = spin_lock_irqsave(&leaf->d_lock);

	frontier->writes = leaf->d_write_accepted;
	frontier->media_epoch = leaf->d_media_epoch;
	frontier->settled = 0;
	if (leaf->d_write_completed == leaf->d_write_accepted &&
	    leaf->d_write_accepted != UINT64_MAX &&
	    leaf->d_media_epoch != UINT64_MAX)
		frontier->settled = 1;

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Reads blocks from a disk, bypassing the buffer cache.
 */
int
disk_read_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data)
{
	int error;

	/* Reports why the transfer failed. */
	error = disk_transfer_direct(disk, BIO_READ, block, count, data, NULL, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks to a disk, bypassing the buffer cache.
 */
int
disk_write_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	int error;

	/* Writes without an I/O context. */
	error = disk_write_direct_context(disk, block, count, data, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks from a disk, bypassing the buffer cache, under one I/O
 * context.
 *
 * The context describes the caller's ownership chain; a NULL context means
 * an unattributed write.
 */
int
disk_write_direct_context(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct io_context *context)
{
	int error;

	/* Reports why the transfer failed. */
	error = disk_transfer_direct(disk, BIO_WRITE, block, count, (void *)data,
				     NULL, NULL, context);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports only the prefix covered by completely successful direct BIOs.
 * A failing or short BIO contributes nothing, even if it reports some bytes.
 */
int
disk_transfer_progress(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	uint32_t *completed)
{
	int error;

	/* Transfers without an I/O context. */
	error = disk_transfer_progress_context(
		disk,
		op,
		block,
		count,
		data,
		completed,
		NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes back and flushes as disk_sync() does, but answers for the writes of
 * this call only, not for those an earlier flush lost.  A journal that keeps
 * what it wrote until the flush, and writes it again, needs no more.
 */
int
disk_sync_device(
	struct disk *disk)
{
	int error;

	/*
	 * Writes the buffers back before flushing the device.  One that the disk
	 * refuses does not keep the others in the cache of the device.
	 */
	error = buf_sync(disk);
	if (error == EIO)
		(void)bio_flush_device(disk);
	if (error != 0)
		return error;

	/* Reports why this flush failed. */
	error = bio_flush_device(disk);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports only the prefix covered by completely successful direct BIOs, under
 * one I/O context.
 *
 * A failing or short BIO contributes nothing, even if it reports some bytes.
 */
int
disk_transfer_progress_context(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	uint32_t *completed,
	const struct io_context *context)
{
	int error;

	/* Requires an output and a data operation. */
	if (completed == NULL)
		return EINVAL;
	*completed = 0;
	if (op != BIO_READ && op != BIO_WRITE)
		return EINVAL;

	/* Reports the transfer outcome independently of its confirmed prefix. */
	error = disk_transfer_direct(disk, op, block, count, data, NULL, completed, context);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks directly under a backing claim that authorizes them.
 */
int
disk_write_direct_claimed(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct backing_claim *claim)
{
	int error;

	/* Rejects a missing claim. */
	if (claim == NULL)
		return EINVAL;

	/* Reports why the transfer failed. */
	error = disk_transfer_direct(disk, BIO_WRITE, block, count, (void *)data,
				     claim, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes back every dirty buffer of a disk and flushes its cache.
 */
int
disk_sync(
	struct disk *disk)
{
	int error;

	/*
	 * Writes the buffers back before flushing the device.  One that the disk
	 * refuses does not keep the others in the cache of the device.
	 */
	error = buf_sync(disk);
	if (error == EIO)
		(void)bio_flush_device(disk);
	if (error != 0)
		return error;

	/* Reports why the flush failed. */
	error = bio_flush(disk);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether a failed write or flush counts against what was written.
 *
 * It counts when it says something of the bytes or of the device that a
 * later try does not change, on a disk whose medium is still there.
 * Returns 1 when it counts, 0 when it does not.
 */
int
disk_failure_counts(
	const struct disk *disk,
	int error)
{
	int status;

	/* Leaves out what passes by itself, what a later try may not meet, and what refuses the write. */
	switch (error) {
	case 0:
	case ENOMEM:
	case EBUSY:
	case EAGAIN:
	case EINTR:
	case EACCES:
	case ETIMEDOUT:
	case ENXIO:
	case EROFS:
	case EINVAL:
	case EBADF:
	case EOPNOTSUPP:
		return 0;
	default:
		break;
	}

	/* A medium that is gone has nothing left to count against. */
	status = disk_media_status(disk);
	if (status != 0)
		return 0;

	/* Succeeded: the failure counts. */
	return 1;
}

/*
 * Counts one more failure of a thing, and tells whether it used up its tries.
 *
 * A failure is not counted when the sync that met it began before the last
 * counted one had been over for five seconds, so that a burst of syncs is one
 * try.  Returns 1 at the last try and starts the count over, 0 otherwise.
 */
int
disk_failure_next(
	unsigned *failures,
	uint64_t *failed_at,
	uint64_t started)
{
	uint64_t spacing;

	/* Leaves out a failure too close to the last counted one. */
	spacing = kern_ms_to_ticks(DISK_FAILURE_SPACING_MS);
	if (*failures != 0 && started < *failed_at + spacing)
		return 0;

	/* Counts it and notes when. */
	(*failures)++;
	*failed_at = clock_ticks();

	/* The thing has tries left. */
	if (*failures < DISK_FAILURES_MAX)
		return 0;

	/* Succeeded: the tries are used up, and the count starts over. */
	*failures = 0;
	return 1;
}

/*
 * Forgets the cache flushes that failed on a disk, so that the volume that
 * comes after the one they were counted for starts from none.
 */
void
disk_failures_forget(
	struct disk *disk)
{
	struct disk *leaf;
	unsigned long irq;

	/* The count is kept on the disk synced, under its leaf's lock. */
	leaf = disk_leaf(disk);
	irq = spin_lock_irqsave(&leaf->d_lock);

	disk->d_flush_failures = 0;
	disk->d_flush_seen = leaf->d_flush_good;

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Writes a disk's dirty lines and flushes it, as one step of a sync that
 * counts what keeps failing.
 *
 * A flush that fails and counts, with no flush the device completed since
 * the last one, uses up its tries at the third and sets used_up.
 */
int
disk_sync_counted(
	struct disk *disk,
	struct disk_tries *tries)
{
	struct disk *leaf;
	unsigned long irq;
	int counts;
	int last;
	int error;

	/* Writes the buffers back before flushing the device. */
	error = buf_sync_counted(disk, tries);
	if (error != 0)
		return error;

	/* Flushes the device. */
	error = bio_flush(disk);
	if (error == 0)
		return 0;

	/* A failure that does not count is only told. */
	counts = disk_failure_counts(disk, error);
	if (!counts)
		return error;

	/* Counts it on this disk, starting over after a flush that succeeded. */
	leaf = disk_leaf(disk);
	irq = spin_lock_irqsave(&leaf->d_lock);

	if (disk->d_flush_seen != leaf->d_flush_good)
		disk->d_flush_failures = 0;
	disk->d_flush_seen = leaf->d_flush_good;
	last = disk_failure_next(&disk->d_flush_failures, &disk->d_flush_failed_at, tries->started);

	spin_unlock_irqrestore(&leaf->d_lock, irq);

	/* Tells the caller that the flush used up its tries. */
	if (last)
		tries->used_up = error;

	/* Reports why the flush failed. */
	return error;
}

/*
 * Reads blocks through the buffer cache.
 */
int
disk_read(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data)
{
	int error;

	/* Reports why the read failed. */
	error = disk_cached_transfer(disk, block, count, data, 0, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies metadata while retaining only bounded common-cache reference tokens.
 */
int
disk_read_view(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data,
	struct buf_view *view)
{
	int error;

	/* Applies the same lifecycle admission as ordinary cached I/O. */

	/* Reports the failure. */
	error = disk_cached_transfer(disk, block, count, data, 0, view, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Validates metadata copies only while their disk remains admitted and unchanged.
 */
int
disk_view_matches(
	struct disk *disk,
	const struct buf_view *view)
{
	struct disk *leaf;
	int matches;
	int error;

	/* Rejects a different mount/device lifetime or an inadmissible disk. */
	if (view == NULL || view->disk != disk)
		return 0;

	error = disk_cache_enter(disk, &leaf);
	if (error != 0)
		return 0;

	matches = buf_view_matches(view);
	disk_cache_leave(disk);

	/* Reports a valid copy at this observation point. */
	return matches;
}

/*
 * Writes blocks through the buffer cache under a backing mutation guard.
 */
int
disk_write(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	int error;

	/* Writes without an I/O context. */
	error = disk_write_context(disk, block, count, data, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks through the buffer cache under a backing mutation guard and
 * one I/O context.
 *
 * The context is validated before any range is claimed, so a malformed
 * context never reaches the cache.
 */
int
disk_write_context(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct io_context *context)
{
	struct backing_mutation_guard guard;
	int error;

	error = io_context_validate(context);
	if (error != 0)
		return error;

	/* Excludes conflicting claims on the range for the write. */
	error = backing_mutation_begin_disk(disk, block, count, NULL, &guard);
	if (error != 0)
		return error;
	error = disk_cached_transfer(disk, block, count, (void *)data, 1, NULL, context);
	backing_mutation_end(&guard);

	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks of a raw block device for its opener: left dirty in the
 * cache (buf_write_delayed()) while the opener alone uses the blocks, and
 * written through as disk_write() does otherwise.
 */
int
disk_write_delayed(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	struct backing_mutation_guard guard;
	int error;

	/* Shared blocks are written through. */
	if (!disk_readahead_private(disk, block, count)) {
		error = disk_write(disk, block, count, data);
		if (error != 0)
			return error;
		return 0;
	}

	/* Excludes conflicting claims on the range for the write. */
	error = backing_mutation_begin_disk(disk, block, count, NULL, &guard);
	if (error != 0)
		return error;
	error = disk_cached_transfer(disk, block, count, (void *)data, DISK_CACHED_WRITE_DELAYED, NULL, NULL);
	backing_mutation_end(&guard);
	if (error != 0)
		return error;

	/* Succeeded: the blocks wait in the cache. */
	return 0;
}

/*
 * Writes blocks through the buffer cache on behalf of a mounted filesystem.
 */
int
disk_write_filesystem(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	int error;

	/* Writes without an I/O context. */
	error = disk_write_filesystem_context(disk, block, count, data, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks through the buffer cache on behalf of a mounted filesystem,
 * under one I/O context.
 *
 * The context is validated before any range is claimed, so a malformed
 * context never reaches the cache.
 */
int
disk_write_filesystem_context(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct io_context *context)
{
	struct backing_mutation_guard guard;
	int error;

	error = io_context_validate(context);
	if (error != 0)
		return error;

	/* Excludes conflicting claims under the filesystem's own guard. */
	error = backing_mutation_begin_disk_filesystem(disk, block, count,
						       &guard);
	if (error != 0)
		return error;
	error = disk_cached_transfer(disk, block, count, (void *)data, 1, NULL, context);
	backing_mutation_end(&guard);

	/* Reports why the write failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Admits file-cache access under the block device lifecycle barrier.
 */
int
disk_cache_acquire(
	struct disk *disk,
	struct disk **token)
{
	struct disk *leaf;
	int error;

	/* Requires an output token before taking the device reference. */
	if (token == NULL)
		return EINVAL;
	*token = NULL;

	/* Admits the access through the disk it names, which is the token. */
	error = disk_cache_enter(disk, &leaf);
	if (error != 0)
		return error;

	/* Succeeded: the token is the admitted disk. */
	*token = disk;
	return 0;
}

/*
 * Releases a previously admitted file-cache access.
 */
void
disk_cache_release(
	struct disk *token)
{
	/* Ignores callers whose filesystem has no block backing. */
	if (token == NULL)
		return;

	/* Ends the admission made through the token's disk. */
	disk_cache_leave(token);
}

/*
 * Reports the physical device under an admission token, which stays the
 * same while the admission lasts.
 */
struct disk *
disk_cache_leaf(
	struct disk *token)
{
	struct disk *leaf;
	bool enabled;

	/* Follows the token's partition stack under the registry lock. */
	enabled = disk_lock();
	leaf = disk_leaf(token);
	disk_unlock(enabled);

	/* Succeeded: the physical device. */
	return leaf;
}

int
bio_async_enable(struct disk *disk)
{
	struct bio_async_endpoint *endpoint;
	struct bio_async_endpoint *candidate;
	struct disk *token;
	struct thread *thread;
	struct kern_pmem memory;
	size_t allocation_size;
	size_t allocation_pages;
	unsigned long registry_irq;
	unsigned long irq;
	unsigned index;
	size_t controls;
	int error;

	allocation_pages = 0;
	error = async_initialize();
	if (error != 0)
		return error;
	error = disk_cache_acquire(disk, &token);
	if (error != 0)
		return error;
	endpoint = NULL;
	registry_irq = spin_lock_irqsave(&async_registry);

	for (index = 0; index < ASYNC_ENDPOINTS; index++) {
		candidate = &async_endpoints[index];
		if (candidate->leaf == token && candidate->state != ASYNC_OFF) {
			error = candidate->state == ASYNC_LIVE ? 0 : EBUSY;
			spin_unlock_irqrestore(&async_registry, registry_irq);
			disk_cache_release(token);
			return error;
		}

		if (candidate->state == ASYNC_OFF && endpoint == NULL)
			endpoint = candidate;
	}

	if (endpoint == NULL) {
		spin_unlock_irqrestore(&async_registry, registry_irq);
		disk_cache_release(token);
		return EAGAIN;
	}

	irq = spin_lock_irqsave(&endpoint->lock);

	endpoint->leaf = token;
	endpoint->state = ASYNC_BUILDING;

	spin_unlock_irqrestore(&endpoint->lock, irq);
	spin_unlock_irqrestore(&async_registry, registry_irq);

	controls = (ASYNC_SLOTS * sizeof(struct bio_async_request) + KERN_PAGE_SIZE - 1U) &
	    ~(size_t)(KERN_PAGE_SIZE - 1U);

	allocation_size = controls + ASYNC_SLOTS * KERN_IO_BATCH_MAX;
	kern_memset(&memory, 0, sizeof(memory));

	/* Counts the pages as pinned kernel memory and claims them above the floor of the kernel. */
	allocation_pages = (allocation_size + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE;
	if (vm_phys_kernel_take(allocation_pages) != 0) {
		error = ENOMEM;
		goto failed_memory;
	}

	memory.size = allocation_size;
	error = hal_pmem_alloc(allocation_size, KERN_PAGE_SIZE,
			       &memory.paddr);
	if (error != HAL_OK) {
		vm_phys_kernel_cancel(allocation_pages);
		memory.size = 0;
		error = ENOMEM;
		goto failed_memory;
	}
	vm_phys_kernel_settle(allocation_pages);
	if (hal_pmem_to_kernel(memory.paddr) == NULL) {
		error = ENOMEM;
		goto failed_memory;
	}

	error = cache_memory_reserve(CACHE_MEMORY_IO_POOL, memory.size, 0);
	if (error != 0)
		goto failed_memory;
	cache_memory_commit(CACHE_MEMORY_IO_POOL, memory.size);
	kern_memset(hal_pmem_to_kernel(memory.paddr), 0, memory.size);
	if (!endpoint->started) {
		error = kthread_create(async_worker, endpoint, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0) {
			cache_memory_release(CACHE_MEMORY_IO_POOL, memory.size);
			goto failed_memory;
		}

		endpoint->started = 1;
		thread_start(thread);
	}

	registry_irq = spin_lock_irqsave(&async_registry);
	irq = spin_lock_irqsave(&endpoint->lock);

	endpoint->memory = memory;
	endpoint->cache_token = token;
	endpoint->requests = hal_pmem_to_kernel(memory.paddr);
	for (index = 0; index < ASYNC_SLOTS; index++) {
		endpoint->requests[index].endpoint = endpoint;
		endpoint->requests[index].payload = (char *)hal_pmem_to_kernel(memory.paddr) + controls + index * KERN_IO_BATCH_MAX;
	}

	endpoint->state = ASYNC_LIVE;

	spin_unlock_irqrestore(&endpoint->lock, irq);
	spin_unlock_irqrestore(&async_registry, registry_irq);

	return 0;

failed_memory:
	if (memory.size != 0 && hal_pmem_free(&memory.paddr, memory.size) != HAL_OK)
		HAL_FATAL("BIO endpoint rollback failed");
	if (memory.size != 0)
		vm_phys_kernel_freed(allocation_pages);
	registry_irq = spin_lock_irqsave(&async_registry);
	irq = spin_lock_irqsave(&endpoint->lock);

	endpoint->leaf = NULL;
	endpoint->state = ASYNC_OFF;

	spin_unlock_irqrestore(&endpoint->lock, irq);
	spin_unlock_irqrestore(&async_registry, registry_irq);

	disk_cache_release(token);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

int
bio_async_disable(struct disk *disk)
{
	struct bio_async_endpoint *endpoint;
	struct disk *leaf;
	struct disk *token;
	struct kern_pmem memory;
	unsigned long registry_irq;
	unsigned long irq;
	unsigned index;
	int error;

	if (disk == NULL || atomic_load_acquire(&async_initialized) != 2)
		return EINVAL;
	leaf = disk_leaf(disk);
	registry_irq = spin_lock_irqsave(&async_registry);

	for (index = 0; index < ASYNC_ENDPOINTS; index++) {
		endpoint = &async_endpoints[index];
		if (endpoint->leaf != leaf)
			continue;
		irq = spin_lock_irqsave(&endpoint->lock);
		if (endpoint->state != ASYNC_LIVE || endpoint->used != 0) {
			spin_unlock_irqrestore(&endpoint->lock, irq);
			spin_unlock_irqrestore(&async_registry, registry_irq);
			return EBUSY;
		}

		endpoint->state = ASYNC_STOPPING;
		memory = endpoint->memory;
		token = endpoint->cache_token;
		spin_unlock_irqrestore(&endpoint->lock, irq);
		spin_unlock_irqrestore(&async_registry, registry_irq);
		error = hal_pmem_free(&memory.paddr, memory.size);
		if (error == HAL_OK)
			vm_phys_kernel_freed((memory.size + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE);
		registry_irq = spin_lock_irqsave(&async_registry);
		irq = spin_lock_irqsave(&endpoint->lock);
		if (error != HAL_OK) {
			endpoint->state = ASYNC_LIVE;
			spin_unlock_irqrestore(&endpoint->lock, irq);
			spin_unlock_irqrestore(&async_registry, registry_irq);
			return EIO;
		}

		cache_memory_release(CACHE_MEMORY_IO_POOL, endpoint->memory.size);
		kern_memset(&endpoint->memory, 0, sizeof(endpoint->memory));
		endpoint->requests = NULL;
		endpoint->cache_token = NULL;
		endpoint->leaf = NULL;
		endpoint->state = ASYNC_OFF;
		spin_unlock_irqrestore(&endpoint->lock, irq);
		spin_unlock_irqrestore(&async_registry, registry_irq);
		disk_cache_release(token);
		return 0;
	}

	spin_unlock_irqrestore(&async_registry, registry_irq);

	return ENOENT;
}

int
bio_async_prepare(struct disk *disk, enum bio_op op, uint64_t block,
    uint32_t count, const void *write_data, const struct backing_claim *claim,
    const struct io_context *context, bio_async_callback callback, void *argument,
    struct bio_async_request **result)
{
	struct bio_async_request *request;
	struct bio_async_endpoint *endpoint;
	struct io_context inherited;
	struct disk *token;
	unsigned long irq;
	unsigned index;
	unsigned slot;
	size_t bytes;
	int error;

	if (result == NULL)
		return EINVAL;
	*result = NULL;
	if (disk == NULL || disk->d_block_size == 0 ||
	    (op != BIO_READ && op != BIO_WRITE && op != BIO_FLUSH) ||
	    (op == BIO_WRITE && write_data == NULL) ||
	    (op != BIO_WRITE && write_data != NULL) ||
	    (op == BIO_FLUSH ? count != 0 : count == 0) ||
	    count > KERN_IO_BATCH_MAX / disk->d_block_size)
		return EINVAL;
	error = io_context_child(&inherited, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;
	if (atomic_load_acquire(&async_initialized) != 2)
		return EOPNOTSUPP;
	error = disk_cache_acquire(disk, &token);
	if (error != 0)
		return error;
	if ((disk->d_max_transfer_blocks != 0 && count > disk->d_max_transfer_blocks) ||
	    (token->d_max_transfer_blocks != 0 && count > token->d_max_transfer_blocks)) {
		disk_cache_release(token);
		return E2BIG;
	}

	request = NULL;
	for (index = 0; index < ASYNC_ENDPOINTS && request == NULL; index++) {
		endpoint = &async_endpoints[index];
		irq = spin_lock_irqsave(&endpoint->lock);
		if (endpoint->state == ASYNC_LIVE && endpoint->leaf == token) {
			for (slot = 0; slot < ASYNC_SLOTS; slot++) {
				if (endpoint->requests[slot].state == REQUEST_FREE) {
					request = &endpoint->requests[slot];
					request->state = REQUEST_PREPARING;
					endpoint->used++;
					break;
				}
			}
		}

		spin_unlock_irqrestore(&endpoint->lock, irq);
	}

	if (request == NULL) {
		disk_cache_release(token);
		return EAGAIN;
	}

	endpoint = request->endpoint;
	refcount_init(&request->refs, 1);
	kern_memset(&request->bio, 0, sizeof(request->bio));
	kern_memset(&request->guard, 0, sizeof(request->guard));
	request->disk = disk;
	disk_ref(disk);
	request->cache_token = token;
	request->context = inherited;
	request->authorization = claim;
	if (inherited.origin_inode != NULL)
		inode_ref(inherited.origin_inode);
	backing_claim_ref(inherited.claim);
	backing_claim_ref(claim);
	request->callback = callback;
	request->argument = argument;
	request->next = NULL;
	request->error = 0;
	request->transferred = 0;
	request->callback_active = 0;
	irq = spin_lock_irqsave(&token->d_lock);

	request->epoch = token->d_media_epoch;

	spin_unlock_irqrestore(&token->d_lock, irq);

	if (request->epoch == UINT64_MAX) {
		bio_async_release(request);
		return EOVERFLOW;
	}

	if (op == BIO_WRITE) {
		error = backing_mutation_begin_disk(disk, block, count, claim, &request->guard);
		if (error != 0) {
			bio_async_release(request);
			return error;
		}
	}

	bytes = (size_t)count * disk->d_block_size;
	if (op == BIO_WRITE)
		kern_memcpy(request->payload, write_data, bytes);
	request->bio.b_context = inherited;
	request->bio.b_op = op;
	request->bio.b_block = block;
	request->bio.b_block_count = count;
	request->bio.b_data = op == BIO_FLUSH ? NULL : request->payload;
	request->bio.b_done = async_complete;
	irq = spin_lock_irqsave(&endpoint->lock);

	request->state = REQUEST_READY;

	spin_unlock_irqrestore(&endpoint->lock, irq);

	*result = request;
	return 0;
}

int
bio_async_submit(struct bio_async_request *request)
{
	struct bio_async_endpoint *endpoint;
	unsigned long irq;
	int error;

	if (request == NULL)
		return EINVAL;
	endpoint = request->endpoint;
	irq = spin_lock_irqsave(&endpoint->lock);

	if (request->state != REQUEST_READY || endpoint->state != ASYNC_LIVE) {
		spin_unlock_irqrestore(&endpoint->lock, irq);
		return EINVAL;
	}

	if (endpoint->queued == ASYNC_QUEUE_LIMIT) {
		spin_unlock_irqrestore(&endpoint->lock, irq);
		return EAGAIN;
	}

	error = bio_admit(request->disk, &request->bio);
	if (error != 0) {
		spin_unlock_irqrestore(&endpoint->lock, irq);
		return error;
	}

	bio_async_ref(request);
	request->state = REQUEST_QUEUED;
	if (endpoint->tail != NULL)
		endpoint->tail->next = request;
	else
		endpoint->head = request;
	endpoint->tail = request;
	endpoint->queued++;
	waitq_wake_all(&endpoint->wake);

	spin_unlock_irqrestore(&endpoint->lock, irq);

	return 0;
}

int
bio_async_cancel(struct bio_async_request *request)
{
	struct bio_async_endpoint *endpoint;
	unsigned long irq;
	int error;

	if (request == NULL)
		return EINVAL;
	endpoint = request->endpoint;
	irq = spin_lock_irqsave(&endpoint->lock);

	if (request->state != REQUEST_QUEUED) {
		error = request->state == REQUEST_DONE ? EALREADY : EBUSY;
		spin_unlock_irqrestore(&endpoint->lock, irq);
		return error;
	}

	async_unlink_locked(endpoint, request);
	request->state = REQUEST_RUNNING;

	spin_unlock_irqrestore(&endpoint->lock, irq);

	bio_complete(&request->bio, ECANCELED, 0);
	bio_async_release(request);
	return 0;
}

int
bio_async_wait(struct bio_async_request *request)
{
	struct bio_async_endpoint *endpoint;
	unsigned long irq;
	uint64_t sequence;
	int error;

	if (request == NULL)
		return EINVAL;
	endpoint = request->endpoint;
	irq = spin_lock_irqsave(&endpoint->lock);

	while (request->state != REQUEST_DONE) {
		if (request->state != REQUEST_QUEUED && request->state != REQUEST_RUNNING) {
			spin_unlock_irqrestore(&endpoint->lock, irq);
			return EINVAL;
		}

		sequence = waitq_sequence(&endpoint->wake);
		error = waitq_sleep(&endpoint->wake, &endpoint->lock, sequence, 0, 0);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&endpoint->lock, irq);
			return error;
		}
	}

	error = request->error;

	spin_unlock_irqrestore(&endpoint->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

int
bio_async_result(struct bio_async_request *request, const void **data, size_t *transferred)
{
	unsigned long irq;
	int error;

	if (request == NULL || data == NULL || transferred == NULL)
		return EINVAL;
	*data = NULL;
	*transferred = 0;
	irq = spin_lock_irqsave(&request->endpoint->lock);

	if (request->state != REQUEST_DONE) {
		spin_unlock_irqrestore(&request->endpoint->lock, irq);
		return EAGAIN;
	}

	error = request->error;
	*transferred = request->transferred;
	if (error == 0 && request->bio.b_op == BIO_READ)
		*data = request->payload;

	spin_unlock_irqrestore(&request->endpoint->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

void
bio_async_ref(struct bio_async_request *request)
{
	if (request != NULL)
		refcount_get(&request->refs);
}

void
bio_async_release(struct bio_async_request *request)
{
	struct bio_async_endpoint *endpoint;
	unsigned long irq;

	if (request == NULL || !refcount_put(&request->refs))
		return;
	endpoint = request->endpoint;
	irq = spin_lock_irqsave(&endpoint->lock);

	if (request->state == REQUEST_QUEUED || request->state == REQUEST_RUNNING)
		HAL_FATAL("releasing active BIO ownership");
	request->state = REQUEST_RELEASING;

	spin_unlock_irqrestore(&endpoint->lock, irq);

	backing_mutation_end(&request->guard);
	backing_claim_release((struct backing_claim *)request->authorization);
	backing_claim_release((struct backing_claim *)request->context.claim);
	if (request->context.origin_inode != NULL)
		inode_release(request->context.origin_inode);
	disk_release(request->disk);
	disk_cache_release(request->cache_token);
	irq = spin_lock_irqsave(&endpoint->lock);

	request->state = REQUEST_FREE;
	endpoint->used--;

	spin_unlock_irqrestore(&endpoint->lock, irq);
}

/* Keeps normal BIO admission, sequencing, claims and error-prefix semantics. */
int
disk_transfer_vector_context(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	const struct disk_vector *vectors,
	unsigned count,
	uint32_t *completed,
	const struct io_context *context)
{
	void *scratch;
	size_t total, capacity, offset, length, confirmed;
	uint32_t blocks, progress;
	unsigned index;
	int contiguous, error;

	if (completed == NULL)
		return EINVAL;
	*completed = 0;
	if (disk == NULL || vectors == NULL || count == 0 || count > DISK_VECTOR_MAX ||
	    (op != BIO_READ && op != BIO_WRITE) || disk->d_block_size == 0)
		return EINVAL;
	total = 0;
	contiguous = 1;
	for (index = 0; index < count; index++) {
		length = vectors[index].length;
		if (vectors[index].data == NULL || length == 0 ||
		    length % disk->d_block_size != 0 || length > KERN_IO_BATCH_MAX - total ||
		    length > UINTPTR_MAX - (uintptr_t)vectors[index].data)
			return EINVAL;
		if (index != 0 && (uintptr_t)vectors[index - 1U].data +
		    vectors[index - 1U].length != (uintptr_t)vectors[index].data)
			contiguous = 0;
		total += length;
	}

	blocks = (uint32_t)(total / disk->d_block_size);
	if (block >= disk->d_block_count || blocks > disk->d_block_count - block)
		return EINVAL;
	if (contiguous) {
		io_stats_record(IO_DISK_VECTOR_BATCH, total);
		return disk_transfer_progress_context(disk, op, block, blocks,
		    vectors[0].data, completed, context);
	}

	/* Normal admission uses one existing bounded scratch run, never an allocation. */
	scratch = NULL;
	capacity = 0;
	if (io_pool_borrow != NULL && io_pool_release != NULL)
		scratch = io_pool_borrow(total, &capacity);
	if (scratch != NULL && capacity < total) {
		io_pool_release(scratch);
		scratch = NULL;
	}

	if (scratch != NULL) {
		if (op == BIO_WRITE) {
			offset = 0;
			for (index = 0; index < count; index++) {
				kern_memcpy((char *)scratch + offset, vectors[index].data, vectors[index].length);
				offset += vectors[index].length;
			}
		}

		io_stats_record(IO_DISK_VECTOR_BATCH, total);
		error = disk_transfer_progress_context(disk, op, block, blocks,
		    scratch, completed, context);
		if (*completed > blocks)
			HAL_FATAL("disk vector confirmed prefix exceeds request");
		confirmed = (size_t)*completed * disk->d_block_size;
		if (op == BIO_READ) {
			offset = 0;
			for (index = 0; index < count && offset < confirmed; index++) {
				length = vectors[index].length;
				if (length > confirmed - offset)
					length = confirmed - offset;
				kern_memcpy(vectors[index].data, (char *)scratch + offset, length);
				offset += length;
			}
		}

		io_pool_release(scratch);
		return error;
	}

	/* Pool exhaustion retains progress through validated caller-owned spans. */
	io_stats_record(IO_DISK_VECTOR_SPLIT, total);
	for (index = 0; index < count; index++) {
		blocks = (uint32_t)(vectors[index].length / disk->d_block_size);
		error = disk_transfer_progress_context(disk, op, block + *completed,
		    blocks, vectors[index].data, &progress, context);
		if (progress > blocks)
			HAL_FATAL("disk vector split prefix exceeds request");
		*completed += progress;
		if (error != 0)
			return error;
		if (progress != blocks)
			return EIO;
	}

	return 0;
}

/* Checks external users separately from resident cache pins; registry locked. */
static int
disk_media_idle_locked(
	struct disk *parent,
	unsigned extra)
{
	struct disk *child;
	uint64_t expected;

	/* Only a live physical device whose media is gone may retire. */
	if (parent == NULL || disk_index(parent) < 0 ||
	    parent->d_state != DISK_LIVE || parent->d_parent != NULL ||
	    !atomic_raw_load_acquire(&parent->d_media_revoked))
		return EINVAL;

	/* Refuses a device that still has users or work in flight. */
	if (parent->d_open_count || parent->d_opening || parent->d_closing ||
	    parent->d_inflight || parent->d_cache_users || parent->d_reload_owner || parent->d_admin_owner)
		return EBUSY;

	/* Counts the references the caller is allowed to still hold. */
	expected = UINT64_C(1) + extra + parent->d_buffer_refs;
	for (child = disk_head; child != NULL; child = child->d_next) {
		if (child == parent || disk_leaf(child) != parent)
			continue;
		if (child->d_parent != parent || !(child->d_flags & DISK_PARTITION) ||
		    child->d_open_count || child->d_opening || child->d_closing ||
		    child->d_inflight || child->d_cache_users || child->d_buffer_refs ||
		    child->d_reload_owner || child->d_admin_owner || refcount_load(&child->d_refs) != 1)
			return EBUSY;
		expected++;
	}

	return refcount_load(&parent->d_refs) == expected ? 0 : EBUSY;
}

/* Retires a proof epoch; saturation never aliases a previously valid proof. */
static void
disk_persistence_invalidate_locked(
	struct disk *leaf)
{
	leaf->d_stable_valid = 0;
	if (leaf->d_persist_epoch != UINT64_MAX)
		leaf->d_persist_epoch++;
}

/* Appends an accepted write before the driver can complete it. */
static void
disk_write_accept(
	struct disk *leaf,
	struct bio *bio)
{
	unsigned long irq;

	/* Serializes the accepted frontier and intrusive outstanding order. */
	if (bio->b_op != BIO_WRITE)
		return;
	irq = spin_lock_irqsave(&leaf->d_lock);

	if (leaf->d_write_accepted != UINT64_MAX)
		leaf->d_write_accepted++;
	else
		disk_persistence_invalidate_locked(leaf);
	bio->b_write_sequence = leaf->d_write_accepted;
	bio->b_write_previous = leaf->d_write_tail;
	bio->b_write_next = NULL;
	if (leaf->d_write_tail != NULL)
		leaf->d_write_tail->b_write_next = bio;
	else
		leaf->d_write_head = bio;
	leaf->d_write_tail = bio;

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/* Removes caller-owned storage before completion publication, preserving holes. */
static void
disk_write_retire(
	struct disk *leaf,
	struct bio *bio,
	int error,
	size_t transferred)
{
	unsigned long irq;
	uint64_t expected;

	/* Treats every transport error as an uncertain persistence boundary. */
	irq = spin_lock_irqsave(&leaf->d_lock);

	expected = (uint64_t)bio->b_block_count * leaf->d_block_size;
	if (error != 0 || (bio->b_op == BIO_WRITE && transferred != expected))
		disk_persistence_invalidate_locked(leaf);

	/* Detaches the write even when later writes completed first. */
	if (bio->b_op == BIO_WRITE) {
		if (bio->b_write_previous != NULL)
			bio->b_write_previous->b_write_next = bio->b_write_next;
		else
			leaf->d_write_head = bio->b_write_next;
		if (bio->b_write_next != NULL)
			bio->b_write_next->b_write_previous = bio->b_write_previous;
		else
			leaf->d_write_tail = bio->b_write_previous;
		bio->b_write_previous = NULL;
		bio->b_write_next = NULL;
		if (leaf->d_write_head != NULL)
			leaf->d_write_completed = leaf->d_write_head->b_write_sequence - 1U;
		else
			leaf->d_write_completed = leaf->d_write_accepted;
		waitq_wake_all(&leaf->d_waitq);
	}

	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Submits a bio to the leaf disk that owns its blocks.
 *
 * The block range is checked at every level of the partition stack,
 * and the leaf's in-flight count and reference are held until
 * bio_complete().
 */
static int
bio_admit(
	struct disk *disk,
	struct bio *bio)
{
	struct disk *leaf;
	uint64_t mapped;
	uint64_t now;
	unsigned long context_irq;
	int error;
	bool enabled;

	/* Rejects a missing operand, a reused bio, or a dead disk. */
	if (disk == NULL ||
	    bio == NULL ||
	    (bio->b_op != BIO_READ && bio->b_op != BIO_WRITE && bio->b_op != BIO_FLUSH) ||
	    bio->b_state != BIO_NEW ||
	    disk->d_state != DISK_LIVE)
		return EINVAL;

	error = io_context_validate(&bio->b_context);
	if (error != 0)
		return error;

	/* Initializes the completion state on first use. */
	if (!bio->b_initialized) {
		spin_init(&bio->b_lock, LOCK_RANK_DISK, "bio");
		waitq_init(&bio->b_waitq, "bio completion");
		bio->b_initialized = 1;
	}

	/*
	 * A transfer names its data one way only: b_data, or a page list whose
	 * pages hold exactly its blocks.  A flush names neither.
	 */
	if (bio->b_op != BIO_FLUSH && bio->b_pages != NULL) {
		if (bio->b_data != NULL)
			return EINVAL;
		if (bio->b_page_count == 0 || disk->d_block_size == 0)
			return EINVAL;
		if ((uint64_t)bio->b_page_count * KERN_PAGE_SIZE !=
		    (uint64_t)bio->b_block_count * disk->d_block_size)
			return EINVAL;
	} else if (bio->b_op != BIO_FLUSH && bio->b_data == NULL) {
		return EINVAL;
	} else if (bio->b_op == BIO_FLUSH && bio->b_pages != NULL) {
		return EINVAL;
	}

	/* A transfer needs a range inside the disk; a flush needs none. */
	if (bio->b_op != BIO_FLUSH) {
		if (bio->b_block_count == 0)
			return EINVAL;
		if (bio->b_block >= disk->d_block_count ||
		    bio->b_block_count > disk->d_block_count - bio->b_block)
			return EOVERFLOW;
		if (bio->b_op == BIO_WRITE && (disk->d_flags & DISK_READ_ONLY))
			return EROFS;
	} else if (bio->b_block_count != 0 || bio->b_data != NULL) {
		return EINVAL;
	}

	/* Maps the range down through the partition stack to the leaf. */
	leaf = disk;
	mapped = bio->b_block;
	while (leaf->d_parent != NULL) {
		if (mapped >= leaf->d_block_count ||
		    bio->b_block_count > leaf->d_block_count - mapped ||
		    mapped > UINT64_MAX - leaf->d_parent_offset)
			return EOVERFLOW;
		mapped += leaf->d_parent_offset;
		leaf = leaf->d_parent;
		if (leaf->d_state != DISK_LIVE)
			return ENXIO;
	}

	if (leaf->d_ops == NULL || leaf->d_ops->submit == NULL)
		return EOPNOTSUPP;

	/* A page list reaches only a driver that moves pages itself. */
	if (bio->b_pages != NULL && (leaf->d_flags & DISK_PAGE_VECTOR) == 0)
		return EOPNOTSUPP;

	if (bio->b_op != BIO_FLUSH &&
	    (mapped >= leaf->d_block_count ||
	     bio->b_block_count > leaf->d_block_count - mapped))
		return EOVERFLOW;

	/* Marks the bio submitted and pins the leaf; the time is read before the registry lock. */
	enabled = disk_lock_stamped(leaf, &now);
	if (disk->d_state != DISK_LIVE || leaf->d_state != DISK_LIVE ||
	    disk_media_status(disk) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}

	/* Only the reload owner may issue direct I/O to the reserved physical disk. */
	if (disk_admin_conflict_locked(disk,
	    bio->b_op == BIO_FLUSH ? 0 : bio->b_block,
	    bio->b_op == BIO_FLUSH ? disk->d_block_count : bio->b_block_count, 1) != 0) {
		disk_unlock(enabled);
		return EBUSY;
	}
	if (leaf->d_reload_owner != NULL &&
	    (disk != leaf || thread_current == NULL ||
	     leaf->d_reload_owner != thread_current())) {
		disk_unlock(enabled);
		return EBUSY;
	}

	bio->b_disk = disk;
	bio->b_leaf_disk = leaf;
	bio->b_mapped_block = mapped;
	bio->b_transferred = 0;
	bio->b_error = 0;
	bio->b_state = BIO_SUBMITTED;
	bio->b_submitted = clock_ticks();
	leaf->d_inflight++;
	bio_inflight_link(leaf, bio);
	disk_stats_start(leaf, bio, now);
	refcount_get(&leaf->d_refs);
	disk_unlock(enabled);

	context_irq = spin_lock_irqsave(&leaf->d_lock);

	bio->b_context.media_disk = leaf;
	bio->b_context.media_generation = leaf->d_media_epoch;

	spin_unlock_irqrestore(&leaf->d_lock, context_irq);

	disk_write_accept(leaf, bio);

	return 0;
}

/* Driver dispatch is separated from admission for bounded worker queues. */
static int
bio_dispatch(
	struct bio *bio)
{
	struct disk *leaf;

	/* Refuses to reach a driver whose media is gone. */
	leaf = bio->b_leaf_disk;
	if (disk_media_status(leaf) != 0)
		return ESTALE;

	/* Counts the request and hands it to the driver. */
	io_stats_record(bio->b_op == BIO_FLUSH ? IO_DRIVER_FLUSH :
	    (bio->b_op == BIO_READ ? IO_DRIVER_READ : IO_DRIVER_WRITE),
	    bio->b_op == BIO_FLUSH ? 0 :
	    (uint64_t)bio->b_block_count * leaf->d_block_size);
	return leaf->d_ops->submit(leaf, bio);
}

/* Takes the registry lock with interrupts disabled, reporting whether they were enabled. */
/* Follows physical ancestry while the caller holds the registry lock. */
static struct disk *
disk_leaf(
	struct disk *disk)
{
	/* Loop/file consumers remain covered independently by backing claims. */
	while (disk->d_parent != NULL)
		disk = disk->d_parent;

	/* Reports the physical ancestor. */
	return disk;
}

/* Checks every ordinary owner excluded by a physical partition reload. */
static int
disk_reload_idle(
	struct disk *parent)
{
	struct disk *disk;

	/* The administrative open must be the physical disk's sole active user. */
	if (parent->d_open_count != 1 ||
	    parent->d_opening != 0 ||
	    parent->d_closing != 0 ||
	    parent->d_inflight != 0 ||
	    parent->d_cache_users != 0)
		return EBUSY;

	/* Refuses nested devices and every externally referenced direct child. */
	for (disk = disk_head; disk != NULL; disk = disk->d_next) {
		if (disk == parent || disk_leaf(disk) != parent)
			continue;
		if (disk->d_parent != parent ||
		    (disk->d_flags & DISK_PARTITION) == 0 ||
		    disk->d_open_count != 0 ||
		    disk->d_opening != 0 ||
		    disk->d_closing != 0 ||
		    refcount_load(&disk->d_refs) != 1)
			return EBUSY;
	}

	/* Reports that the complete ancestry is idle. */
	return 0;
}

/* Validates and commits replacement children with the registry already locked. */
static int
disk_reload_replace_locked(
	struct disk *parent,
	struct disk **new_disks,
	unsigned count)
{
	struct disk *disk;
	struct disk *other;
	struct disk **link;
	struct disk **tail;
	unsigned i;
	unsigned j;
	int error;

	/* Requires the active reload owner and a bounded candidate list. */
	if (parent == NULL ||
	    count > DISK_MAX ||
	    (count != 0 && new_disks == NULL) ||
	    thread_current == NULL ||
	    parent->d_reload_owner != thread_current())
		return EINVAL;
	error = disk_reload_idle(parent);
	if (error != 0)
		return error;
	if (next_dev == 0 || count > UINT32_MAX - (uint32_t)next_dev)
		return ENOSPC;

	/* Rejects malformed, colliding or out-of-range children before publication. */
	for (i = 0; i < count; i++) {
		disk = new_disks[i];
		if (disk == NULL ||
		    disk_index(disk) < 0 ||
		    disk->d_state != DISK_ALLOCATED ||
		    disk->d_parent != parent ||
		    (disk->d_flags & DISK_PARTITION) == 0 ||
		    disk->d_block_size != parent->d_block_size ||
		    !name_valid(disk->d_name) ||
		    disk->d_block_count == 0 ||
		    disk->d_parent_offset >= parent->d_block_count ||
		    disk->d_block_count > parent->d_block_count - disk->d_parent_offset)
			return EINVAL;

		/* Rejects duplicate candidates and names owned by another physical disk. */
		for (j = 0; j < i; j++) {
			if (name_equal(disk->d_name, new_disks[j]->d_name))
				return EEXIST;
		}

		for (other = disk_head; other != NULL; other = other->d_next) {
			if (other->d_parent != parent &&
			    name_equal(disk->d_name, other->d_name))
				return EEXIST;
		}
	}

	/* Retires old slots only after every fallible check has passed. */
	for (link = &disk_head; (disk = *link) != NULL;) {
		if (disk->d_parent != parent) {
			link = &disk->d_next;
			continue;
		}

		*link = disk->d_next;
		disk->d_next = NULL;
		disk_persistence_invalidate(disk);
	disk->d_state = DISK_GONE;
		live_count--;
		disk_table_generation++;
	}

	/* Appends new generations and takes their physical-parent references. */
	tail = link;
	for (i = 0; i < count; i++) {
		disk = new_disks[i];
		disk->d_dev = next_dev++;
		disk->d_state = DISK_LIVE;
		disk->d_next = NULL;
		refcount_get(&parent->d_refs);
		*tail = disk;
		tail = &disk->d_next;
		live_count++;
		disk_table_generation++;
	}

	parent->d_identity_valid = 0;

	/* Reports the complete namespace replacement. */
	return 0;
}

/* Puts an admitted request among its physical device's requests in flight. */
static void
bio_inflight_link(
	struct disk *leaf,
	struct bio *bio)
{
	/* Pushes the request at the head of the device's list. */
	bio->b_inflight_previous = NULL;
	bio->b_inflight_next = leaf->d_inflight_head;
	if (leaf->d_inflight_head != NULL)
		leaf->d_inflight_head->b_inflight_previous = bio;
	leaf->d_inflight_head = bio;
	bio->b_inflight_listed = 1;
}

/* Takes a request that has left the device off its list, once. */
static void
bio_inflight_unlink(
	struct disk *leaf,
	struct bio *bio)
{
	/* A request that was never listed, or is off already, has nothing to undo. */
	if (!bio->b_inflight_listed)
		return;

	/* Joins its neighbours around it. */
	if (bio->b_inflight_previous != NULL)
		bio->b_inflight_previous->b_inflight_next = bio->b_inflight_next;
	else
		leaf->d_inflight_head = bio->b_inflight_next;
	if (bio->b_inflight_next != NULL)
		bio->b_inflight_next->b_inflight_previous = bio->b_inflight_previous;
	bio->b_inflight_previous = NULL;
	bio->b_inflight_next = NULL;
	bio->b_inflight_listed = 0;
}

/*
 * Tells whether a transfer in flight on a physical device touches the
 * device's blocks first to first + count - 1.  A flush moves no blocks of
 * any range.  The caller holds the registry lock.
 */
static int
disk_inflight_overlaps(
	const struct disk *leaf,
	uint64_t first,
	uint64_t count)
{
	const struct bio *bio;
	uint64_t start;
	uint64_t end;

	/* Looks at each request in flight on the device. */
	for (bio = leaf->d_inflight_head; bio != NULL; bio = bio->b_inflight_next) {
		if (bio->b_op == BIO_FLUSH)
			continue;
		start = bio->b_mapped_block;
		end = start + bio->b_block_count;
		if (start < first + count && first < end)
			return 1;
	}

	/* No transfer reaches the range. */
	return 0;
}

/* Keeps cache hits under the same reload admission boundary as physical I/O. */
/* Admits a cached access under the disk's reload and lifetime barriers. */
static int
disk_cache_enter(
	struct disk *disk,
	struct disk **leaf_out)
{
	struct disk *leaf;
	bool enabled;

	/* Requires a live device with present media. */
	enabled = disk_lock();
	if (disk == NULL || disk->d_state != DISK_LIVE ||
	    disk_media_status(disk) != 0) {
		disk_unlock(enabled);
		return ENXIO;
	}

	/* Requires its physical device to be live as well. */
	leaf = disk_leaf(disk);
	if (leaf->d_state != DISK_LIVE) {
		disk_unlock(enabled);
		return ENXIO;
	}

	/* Excludes everyone but the thread that is reloading the partitions. */
	if (disk_admin_conflict_locked(disk, 0, disk->d_block_count, 1) != 0) {
		disk_unlock(enabled);
		return EBUSY;
	}
	if (leaf->d_reload_owner != NULL &&
	    (disk != leaf || thread_current == NULL ||
	     leaf->d_reload_owner != thread_current())) {
		disk_unlock(enabled);
		return EBUSY;
	}

	/*
	 * Admits the caller as a cache user of the physical device and counts
	 * the admission on the disk it came through, which it pins as well, so
	 * that a reservation sees which range the user can reach.
	 */
	leaf->d_cache_users++;
	refcount_get(&leaf->d_refs);
	disk->d_cache_entries++;
	if (disk != leaf)
		refcount_get(&disk->d_refs);
	disk_unlock(enabled);
	*leaf_out = leaf;

	/* Returns the admitted leaf identity. */
	return 0;
}

/* Releases one cached-access admission made through disk. */
static void
disk_cache_leave(
	struct disk *disk)
{
	struct disk *leaf;
	bool enabled;

	/* Takes the admission off the disk and its physical device. */
	enabled = disk_lock();

	leaf = disk_leaf(disk);
	disk->d_cache_entries--;
	if (disk != leaf)
		(void)refcount_put_not_last(&disk->d_refs);
	leaf->d_cache_users--;
	(void)refcount_put_not_last(&leaf->d_refs);

	disk_unlock(enabled);
}

/* Performs cached I/O without holding the registry lock over buffer operations. */
static int
disk_cached_transfer(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data,
	int write,
	struct buf_view *view,
	const struct io_context *context)
{
	struct disk *leaf;
	int error;

	/* Retains lifecycle admission even when no physical I/O is required. */
	error = disk_cache_enter(disk, &leaf);
	if (error != 0)
		return error;
	if (write == DISK_CACHED_WRITE_DELAYED)
		error = buf_write_delayed(disk, block, count, data);
	else if (write)
		error = buf_write_context(disk, block, count, data, context);
	else if (view != NULL)
		error = buf_read_view(disk, block, count, data, view);
	else
		error = buf_read(disk, block, count, data);
	disk_cache_leave(disk);

	/* Preserves the cache operation's result. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Guards the disk registry without sleeping, reporting the interrupt state. */
static bool
disk_lock(
	void)
{
	bool enabled;

	/* Disables interrupts when the HAL provides the routine. */
	if (hal_irq_disable != NULL)
		enabled = hal_irq_disable();
	else
		enabled = false;

	/* Spins until the registry lock is free. */
	while (!atomic_try_acquire_zero(&disk_registry_lock))
		hal_compiler_barrier();

	/* Reports the previous interrupt state. */
	return enabled;
}

/*
 * Takes the registry lock like disk_lock(), reading the statistics' time
 * for leaf once interrupts are off and before the wait for the lock.
 */
static bool
disk_lock_stamped(
	const struct disk *leaf,
	uint64_t *now)
{
	bool enabled;
	int acquired;

	/* Disables interrupts when the HAL provides the routine. */
	if (hal_irq_disable != NULL)
		enabled = hal_irq_disable();
	else
		enabled = false;

	/* Reads the time, then spins until the registry lock is free. */
	*now = disk_stats_stamp(leaf);
	acquired = atomic_try_acquire_zero(&disk_registry_lock);
	while (!acquired) {
		hal_compiler_barrier();
		acquired = atomic_try_acquire_zero(&disk_registry_lock);
	}

	/* Reports the previous interrupt state. */
	return enabled;
}

/* Releases the registry lock and restores the interrupt state. */
static void
disk_unlock(
	bool enabled)
{
	atomic_store_release(&disk_registry_lock, 0);
	if (enabled && hal_irq_enable != NULL)
		hal_irq_enable();
}

/* Reports the registry slot of a disk, or -1 for an unknown pointer. */
static int
disk_index(
	const struct disk *disk)
{
	unsigned i;

	for (i = 0; i < DISK_MAX; i++) {
		if (&disks[i] == disk)
			return (int)i;
	}

	return -1;
}

/* Stores a hardware's name, cut to fit a field and ending in NULs; a NULL text leaves it empty. */
static void
disk_copy_name(
	char *field,
	size_t size,
	const void *text,
	size_t length)
{
	/* Empties the field, so that every byte past the name is zero. */
	kern_memset(field, 0, size);
	if (text == NULL)
		return;

	/* Copies the name, keeping the last byte for the NUL. */
	if (length >= size)
		length = size - 1U;
	kern_memcpy(field, text, length);
}

/* Zeroes a memory range without depending on the C library. */
static void
zero_bytes(
	void *p,
	size_t n)
{
	uint8_t *q;

	q = p;
	while (n != 0) {
		*q = 0;
		q++;
		n--;
	}
}

/*
 * Posts a disk's ADD or REMOVE to the system's events: the disk's name, and
 * in the detail its parent, whether it is removable, and its size.
 */
static void
disk_post_event(
	struct disk *disk,
	uint32_t action)
{
	char detail[KERN_SYSTEM_EVENT_DETAIL_MAX];
	const struct disk *leaf;
	const char *parent;
	unsigned removable;

	/* A kernel without the system's events posts nothing. */
	if (kern_system_event_post == NULL)
		return;

	/* The parent of a partition, and the removable flag of its whole disk. */
	parent = "-";
	if (disk->d_parent != NULL)
		parent = disk->d_parent->d_name;
	leaf = disk_leaf(disk);
	removable = 0;
	if ((leaf->d_flags & DISK_REMOVABLE) != 0U)
		removable = 1;

	/* The detail, then the event. */
	kern_snprintf(detail, sizeof(detail), "parent=%s removable=%u block=%u blocks=%llu",
		      parent, removable, (unsigned)disk->d_block_size,
		      (unsigned long long)disk->d_block_count);
	kern_system_event_post(KERN_SYSTEM_EVENT_DISK, action, 0, disk->d_name, detail);
}

/* Compares two disk names for equality. */
static int
name_equal(
	const char *a,
	const char *b)
{
	/* Advances past the common prefix. */
	while (*a != '\0' && *a == *b) {
		a++;
		b++;
	}

	/* The names match when both ended together. */
	if (*a != *b)
		return 0;
	return 1;
}

/* Tests that a name is non-empty and terminated within the field. */
static int
name_valid(
	const char name[DISK_NAME_MAX])
{
	unsigned i;

	/* Rejects an empty name. */
	if (name[0] == '\0')
		return 0;

	/* The terminator must lie inside the field. */
	for (i = 0; i < DISK_NAME_MAX; i++) {
		if (name[i] == '\0')
			return 1;
	}

	return 0;
}

/* Formats the sdX name of a disk number, using letters as bijective base 26. */
static int
sd_name(
	char name[DISK_NAME_MAX],
	unsigned number)
{
	char reverse[DISK_NAME_MAX];
	unsigned count;
	unsigned at;
	unsigned i;

	count = 0;
	at = 2;

	/* Builds the letters least significant first. */
	name[0] = 's';
	name[1] = 'd';
	do {
		if (count >= sizeof(reverse))
			return ENAMETOOLONG;
		reverse[count++] = (char)('a' + number % 26U);
		number /= 26U;
		if (number != 0)
			number--;
	} while (number != 0);

	/* Copies them into the name in display order. */
	if (at + count >= DISK_NAME_MAX)
		return ENAMETOOLONG;
	for (i = 0; i < count; i++)
		name[at++] = reverse[count - i - 1U];
	name[at] = '\0';

	/* Reports the formatted name. */
	return 0;
}

/* Appends a decimal number to a name at a cursor. */
static int
name_append_unsigned(
	char name[DISK_NAME_MAX],
	unsigned *at,
	unsigned value)
{
	char reverse[10];
	unsigned count;
	unsigned i;

	count = 0;

	/* Builds the digits least significant first. */
	do {
		if (count == sizeof(reverse))
			return ENAMETOOLONG;
		reverse[count++] = (char)('0' + value % 10U);
		value /= 10U;
	} while (value != 0);

	/* Copies them into the name in display order. */
	if (*at + count >= DISK_NAME_MAX)
		return ENAMETOOLONG;
	for (i = 0; i < count; i++)
		name[(*at)++] = reverse[count - i - 1U];

	/* Reports the appended digits. */
	return 0;
}

/* Copies the public description of a disk. */
static void
disk_copy_info(
	const struct disk *disk,
	struct disk_info *info)
{
	unsigned i;

	/* Copies the public description of the device. */
	for (i = 0; i < DISK_NAME_MAX; i++)
		info->name[i] = disk->d_name[i];
	info->dev = disk->d_dev;
	info->flags = disk->d_flags;
	info->block_size = disk->d_block_size;
	info->block_count = disk->d_block_count;
}

/* Transfers blocks with direct bios, split at the driver's transfer limit. */
static int
disk_transfer_direct(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	const struct backing_claim *claim,
	uint32_t *completed,
	const struct io_context *context)
{
	struct io_context child;
	uint8_t *bytes;
	struct backing_mutation_guard guard;
	int guarded;
	int error;
	uint32_t chunk;
	struct bio bio;
	size_t expected;

	if (completed != NULL)
		*completed = 0;
	error = io_context_child(&child, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;
	bytes = data;
	guarded = 0;

	/* Rejects a missing operand or a byte count that overflows. */
	if (disk == NULL ||
	    data == NULL ||
	    count == 0 ||
	    disk->d_block_size == 0 ||
	    (size_t)count > SIZE_MAX / disk->d_block_size)
		return EINVAL;

	/* A write excludes conflicting claims on the range. */
	if (op == BIO_WRITE) {
		error = backing_mutation_begin_disk(disk, block, count,
						    claim, &guard);
		if (error != 0)
			return error;
		guarded = 1;
	}

	/* Transfers one chunk at a time, waiting for each. */
	while (count != 0) {
		chunk = count;
		if (disk->d_max_transfer_blocks != 0 &&
		    chunk > disk->d_max_transfer_blocks)
			chunk = disk->d_max_transfer_blocks;
		kern_memset(&bio, 0, sizeof(bio));
		bio.b_context = child;
		bio.b_op = op;
		bio.b_block = block;
		bio.b_block_count = chunk;
		bio.b_data = bytes;
		error = bio_submit(disk, &bio);
		if (error != 0) {
			if (guarded)
				backing_mutation_end(&guard);
			return error;
		}

		error = bio_wait(&bio);
		if (error != 0) {
			if (guarded)
				backing_mutation_end(&guard);
			return error;
		}

		/* A short transfer is an I/O error. */
		expected = (size_t)chunk * disk->d_block_size;
		if (bio.b_transferred != expected) {
			if (guarded)
				backing_mutation_end(&guard);
			return EIO;
		}

		if (completed != NULL)
			*completed += chunk;
		block += chunk;
		count -= chunk;
		bytes += expected;
	}

	if (guarded)
		backing_mutation_end(&guard);

	/* Reports the completed transfer. */
	return 0;
}

/*
 * Reports whether a disk's leaf moves physical page lists itself.
 */
int
disk_page_vector_supported(
	struct disk *disk)
{
	struct disk *leaf;
	bool enabled;
	int supported;

	/* A missing disk moves nothing. */
	if (disk == NULL)
		return 0;

	/* Walks to the leaf under the registry lock and reads its capability. */
	enabled = disk_lock();

	leaf = disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;
	supported = 0;
	if ((leaf->d_flags & DISK_PAGE_VECTOR) != 0)
		supported = 1;

	disk_unlock(enabled);

	/* Succeeded: reports the leaf's capability. */
	return supported;
}

/*
 * Reports whether reading ahead a block range of a disk can only be seen by
 * its one opener.
 *
 * A block read ahead stays in the cache, and writes that bypass the cache
 * (a filesystem's journal, swap) do not refresh it, so the range must not
 * belong to anything else that is open on the same device: a mounted
 * partition, a swap partition, or another reader.
 */
int
disk_readahead_private(
	struct disk *disk,
	uint64_t block,
	uint64_t count)
{
	struct disk *leaf;
	struct disk *other;
	struct disk *other_leaf;
	struct disk *ancestor;
	uint64_t first;
	uint64_t other_first;
	bool enabled;
	int private;

	/* A missing disk or an empty range is nobody's to read ahead. */
	if (disk == NULL || count == 0)
		return 0;

	enabled = disk_lock();

	/* The reader must be the disk's only opener of a live disk. */
	private = 1;
	if (disk_index(disk) < 0 ||
	    disk->d_state != DISK_LIVE ||
	    disk->d_open_count != 1 ||
	    disk->d_opening != 0)
		private = 0;
	if (private && disk_admin_span(disk, block, count, &leaf, &first) != 0)
		private = 0;

	/* Looks for another open disk of the same device that overlaps the range. */
	for (other = disk_head; private && other != NULL; other = other->d_next) {
		/* The disk itself was checked above. */
		if (other == disk)
			continue;

		/* An ancestor of the disk holds it, not a range of its own. */
		for (ancestor = disk->d_parent; ancestor != NULL; ancestor = ancestor->d_parent) {
			if (ancestor == other)
				break;
		}
		if (ancestor != NULL)
			continue;

		/* A disk that is not open, or that is elsewhere, is not in the way. */
		if (other->d_open_count == 0 && other->d_opening == 0)
			continue;
		if (disk_admin_span(other, 0, other->d_block_count, &other_leaf, &other_first) != 0)
			continue;
		if (other_leaf != leaf ||
		    first >= other_first + other->d_block_count ||
		    other_first >= first + count)
			continue;

		/* An open disk overlaps the range. */
		private = 0;
	}

	disk_unlock(enabled);

	/* Succeeded: reports whether the range is the opener's alone. */
	return private;
}

/*
 * Transfers blocks to or from whole physical pages, waiting for each request.
 */
int
disk_transfer_pages_context(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	uint32_t *completed,
	const struct io_context *context)
{
	/* Transfers under no claim of the caller's own. */
	return disk_transfer_pages_owned(disk, op, block, count, pages,
	    page_count, NULL, completed, context);
}

/*
 * Transfers blocks to or from whole physical pages under a backing claim
 * that may own the range, waiting for each request.
 */
int
disk_transfer_pages_claimed(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	const struct backing_claim *claim,
	uint32_t *completed)
{
	/* Transfers under the caller's claim. */
	return disk_transfer_pages_owned(disk, op, block, count, pages,
	    page_count, claim, completed, NULL);
}

/*
 * Reports the most blocks one started page transfer may move on a disk.
 */
uint32_t
disk_transfer_pages_limit(
	struct disk *disk)
{
	uint32_t blocks_per_page;
	uint32_t limit;
	int supported;

	/* A disk whose driver cannot move pages takes none. */
	supported = disk_page_vector_supported(disk);
	if (!supported)
		return 0;

	/* So does one whose blocks do not divide a page. */
	if (disk->d_block_size == 0 || disk->d_block_size > KERN_PAGE_SIZE)
		return 0;
	if (KERN_PAGE_SIZE % disk->d_block_size != 0)
		return 0;
	blocks_per_page = KERN_PAGE_SIZE / disk->d_block_size;

	/* The driver's limit, or the largest count without one, in whole pages. */
	limit = disk->d_max_transfer_blocks;
	if (limit == 0)
		limit = UINT32_MAX;
	limit -= limit % blocks_per_page;

	/* Reports the limit; zero for a driver limit below one page. */
	return limit;
}

/*
 * Starts one request moving whole physical pages without waiting for it.
 */
int
disk_transfer_pages_start(
	struct disk_transfer *transfer,
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	const struct backing_claim *claim,
	const struct io_context *context)
{
	struct io_context child;
	uint32_t limit;
	int error;

	/* Rejects a call that gives no record to keep the request in. */
	if (transfer == NULL)
		return EINVAL;
	kern_memset(transfer, 0, sizeof(*transfer));

	/* Refuses an operand the page path cannot take, before anything is sent. */
	error = pages_check(disk, op, count, pages, page_count);
	if (error != 0)
		return error;

	/* Leaves a request larger than one transfer to the caller's split. */
	limit = disk_transfer_pages_limit(disk);
	if (limit == 0)
		return EINVAL;
	if (count > limit)
		return E2BIG;

	/* Runs the request as a drain under the caller's context. */
	error = io_context_child(&child, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;

	/* Sends the request, excluding conflicting claims on a write's range. */
	error = transfer_start(transfer, disk, op, block, count, pages, page_count, NULL, claim, &child, 1);
	if (error != 0)
		return error;

	/* Succeeded: the request is in flight and the caller owes a finish. */
	return 0;
}

/*
 * Starts one request moving a contiguous kernel buffer without waiting for it.
 */
int
disk_transfer_data_start(
	struct disk_transfer *transfer,
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	const struct backing_claim *claim,
	const struct io_context *context)
{
	struct io_context child;
	int error;

	/* Rejects a call that gives no record to keep the request in. */
	if (transfer == NULL)
		return EINVAL;
	kern_memset(transfer, 0, sizeof(*transfer));

	/* Rejects a missing operand or an operation that moves no data. */
	if (disk == NULL || data == NULL || count == 0)
		return EINVAL;
	if (op != BIO_READ && op != BIO_WRITE)
		return EINVAL;
	if (disk->d_block_size == 0)
		return EINVAL;

	/* Leaves a request larger than the driver takes to the caller's split. */
	if (disk->d_max_transfer_blocks != 0 && count > disk->d_max_transfer_blocks)
		return E2BIG;

	/* Runs the request as a drain under the caller's context. */
	error = io_context_child(&child, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;

	/* Sends the request, excluding conflicting claims on a write's range. */
	error = transfer_start(transfer, disk, op, block, count, NULL, 0, data, claim, &child, 1);
	if (error != 0)
		return error;

	/* Succeeded: the request is in flight and the caller owes a finish. */
	return 0;
}

/*
 * Waits for a started transfer and reports its result.
 */
int
disk_transfer_finish(
	struct disk_transfer *transfer,
	uint32_t *completed)
{
	int error;

	/* Nothing is confirmed until the request is seen complete. */
	if (completed != NULL)
		*completed = 0;

	/* Rejects a record that holds no started request. */
	if (transfer == NULL || !transfer->t_submitted)
		return EINVAL;

	/* Waits for the driver's completion and checks it moved every block. */
	error = pages_wait(&transfer->t_bio, transfer->t_expected);

	/* Ends the write's exclusion whatever happened; the record is spent. */
	if (transfer->t_guarded)
		backing_mutation_end(&transfer->t_guard);
	transfer->t_guarded = 0;
	transfer->t_submitted = 0;

	/* Reports why the transfer failed. */
	if (error != 0)
		return error;

	/* Succeeded: every block moved. */
	if (completed != NULL)
		*completed = transfer->t_count;
	return 0;
}

/*
 * Admits a transfer that bypasses the cache but must first make the cache's
 * lines of its range agree with the disk, under the same reload and
 * lifetime barriers as a cached access.
 */
int
disk_direct_begin(
	struct disk *disk,
	struct disk **token)
{
	/* Admits the caller as a cache user, the token being the admitted disk. */
	return disk_cache_acquire(disk, token);
}

/* Releases an admission disk_direct_begin() gave. */
void
disk_direct_end(
	struct disk *token)
{
	/* Ends the admission made through the token's disk. */
	disk_cache_leave(token);
}

/*
 * Transfers whole physical pages, guarding a write under the caller's claim:
 * one started transfer at a time, each finished before the next, under one
 * exclusion of the whole range.
 */
static int
disk_transfer_pages_owned(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	const struct backing_claim *claim,
	uint32_t *completed,
	const struct io_context *context)
{
	struct io_context child;
	struct backing_mutation_guard guard;
	struct disk_transfer transfer;
	uint32_t blocks_per_page;
	uint32_t chunk;
	uint32_t chunk_pages;
	int guarded;
	int error;

	/* Nothing is confirmed until a request completes. */
	if (completed != NULL)
		*completed = 0;

	/* Refuses an operand the page path cannot take, before anything is sent. */
	error = pages_check(disk, op, count, pages, page_count);
	if (error != 0)
		return error;
	blocks_per_page = KERN_PAGE_SIZE / disk->d_block_size;

	/* Runs the requests as a drain under the caller's context. */
	error = io_context_child(&child, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;

	/* A write excludes conflicting claims on the range, as a direct write does. */
	guarded = 0;
	if (op == BIO_WRITE) {
		error = backing_mutation_begin_disk(disk, block, count, claim, &guard);
		if (error != 0)
			return error;
		guarded = 1;
	}

	/* Sends whole pages at a time, splitting where the driver asks. */
	while (count != 0) {
		chunk = count;
		if (disk->d_max_transfer_blocks != 0 &&
		    chunk > disk->d_max_transfer_blocks) {
			/* A split keeps whole pages; a limit below one page cannot be met. */
			chunk = disk->d_max_transfer_blocks - disk->d_max_transfer_blocks % blocks_per_page;
			if (chunk == 0) {
				error = EINVAL;
				break;
			}
		}
		chunk_pages = chunk / blocks_per_page;

		/*
		 * Starts the chunk as one transfer under the exclusion already
		 * held for the whole range, and finishes it before the next.
		 */
		kern_memset(&transfer, 0, sizeof(transfer));
		error = transfer_start(&transfer, disk, op, block, chunk, pages, chunk_pages, NULL, claim, &child, 0);
		if (error == 0)
			error = disk_transfer_finish(&transfer, NULL);
		if (error != 0)
			break;

		/* Confirms the chunk and moves past it. */
		if (completed != NULL)
			*completed += chunk;
		block += chunk;
		count -= chunk;
		pages += chunk_pages;
	}

	/* Ends the write's exclusion whatever happened. */
	if (guarded)
		backing_mutation_end(&guard);

	/* Reports why the transfer stopped. */
	if (error != 0)
		return error;

	/* Succeeded: every page moved. */
	return 0;
}

/*
 * Tests the operands of a page transfer: a disk whose driver moves pages,
 * a read or a write, and a page list that is exactly the blocks.  Reports
 * EOPNOTSUPP for a disk that cannot move pages, so that the caller may take
 * its other path, and EINVAL for anything else wrong.
 */
static int
pages_check(
	struct disk *disk,
	enum bio_op op,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count)
{
	uint32_t blocks_per_page;
	int supported;

	/* Rejects a missing operand or a page list that is not exactly the blocks. */
	if (disk == NULL || pages == NULL || count == 0 || page_count == 0)
		return EINVAL;
	if (op != BIO_READ && op != BIO_WRITE)
		return EINVAL;
	if (disk->d_block_size == 0 || disk->d_block_size > KERN_PAGE_SIZE)
		return EINVAL;
	if (KERN_PAGE_SIZE % disk->d_block_size != 0)
		return EINVAL;
	blocks_per_page = KERN_PAGE_SIZE / disk->d_block_size;
	if ((uint64_t)page_count * blocks_per_page != count)
		return EINVAL;

	/* Leaves a disk whose driver cannot move pages to the caller's other path. */
	supported = disk_page_vector_supported(disk);
	if (!supported)
		return EOPNOTSUPP;

	/* Succeeded: the operands describe a page transfer. */
	return 0;
}

/*
 * Describes one request by its pages, or by its contiguous buffer when
 * pages is NULL, and hands it to the driver without waiting.  Once a request
 * may have gone to the driver, a refusal is an I/O error: EOPNOTSUPP is kept
 * for the caller's sign that nothing was sent.
 */
static int
pages_submit(
	struct bio *bio,
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	void *data,
	const struct io_context *child)
{
	int error;

	/* Builds the request under the caller's drain context. */
	kern_memset(bio, 0, sizeof(*bio));
	bio->b_context = *child;
	bio->b_op = op;
	bio->b_block = block;
	bio->b_block_count = count;
	bio->b_pages = pages;
	bio->b_page_count = page_count;
	bio->b_data = data;

	/* Submits it; the completion only records the result. */
	error = bio_submit(disk, bio);
	if (error == EOPNOTSUPP)
		error = EIO;

	/* Reports a refused submission. */
	if (error != 0)
		return error;

	/* Succeeded: the request is the driver's until it completes. */
	return 0;
}

/*
 * Waits for a submitted page request and checks that it moved expected
 * bytes; a short transfer is an I/O error.
 */
static int
pages_wait(
	struct bio *bio,
	size_t expected)
{
	int error;

	/* Sleeps until the driver completes the request. */
	error = bio_wait(bio);
	if (error == EOPNOTSUPP)
		error = EIO;

	/* Reports the driver's failure. */
	if (error != 0)
		return error;

	/* A short transfer is an I/O error. */
	if (bio->b_transferred != expected)
		return EIO;

	/* Succeeded: the request moved every byte. */
	return 0;
}

/*
 * Starts a checked request into a zeroed transfer record under a drain
 * context the caller derived: a write's exclusion of conflicting claims
 * when exclude is set (a caller that already excludes a wider range clears
 * it), and the submission.  A failure holds nothing.
 */
static int
transfer_start(
	struct disk_transfer *transfer,
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	const uint64_t *pages,
	uint32_t page_count,
	void *data,
	const struct backing_claim *claim,
	const struct io_context *child,
	int exclude)
{
	int error;

	/* A write excludes conflicting claims on the range until the finish. */
	if (op == BIO_WRITE && exclude) {
		error = backing_mutation_begin_disk(disk, block, count, claim, &transfer->t_guard);
		if (error != 0)
			return error;
		transfer->t_guarded = 1;
	}

	/* Hands the request to the driver, giving the exclusion back if it refuses. */
	error = pages_submit(&transfer->t_bio, disk, op, block, count, pages, page_count, data, child);
	if (error != 0) {
		if (transfer->t_guarded)
			backing_mutation_end(&transfer->t_guard);
		transfer->t_guarded = 0;
		return error;
	}

	/* Records what the finish waits for and checks. */
	transfer->t_submitted = 1;
	transfer->t_count = count;
	transfer->t_expected = (size_t)count * disk->d_block_size;

	/* Succeeded: the request is the driver's until the finish. */
	return 0;
}

/* Initializes synchronization only; device buffers are allocated on enable. */
static int
async_initialize(void)
{
	unsigned expected;
	unsigned index;

	if (atomic_load_acquire(&async_initialized) == 2)
		return 0;
	expected = 0;
	if (!atomic_compare_exchange(&async_initialized, &expected, 1))
		return EAGAIN;
	spin_init(&async_registry, LOCK_RANK_BIO_REGISTRY, "BIO endpoint registry");
	for (index = 0; index < ASYNC_ENDPOINTS; index++) {
		spin_init(&async_endpoints[index].lock, LOCK_RANK_BIO_QUEUE, "BIO worker queue");
		waitq_init(&async_endpoints[index].wake, "BIO worker");
	}

	atomic_store_release(&async_initialized, 2);
	return 0;
}

static void
async_unlink_locked(struct bio_async_endpoint *endpoint, struct bio_async_request *request)
{
	struct bio_async_request **link;
	struct bio_async_request *previous;

	previous = NULL;
	link = &endpoint->head;
	while (*link != request) {
		if (*link == NULL)
			HAL_FATAL("missing queued BIO");
		previous = *link;
		link = &previous->next;
	}

	*link = request->next;
	if (endpoint->tail == request)
		endpoint->tail = previous;
	request->next = NULL;
	endpoint->queued--;
}

static void
async_complete(struct bio *bio)
{
	struct bio_async_request *request;
	struct bio_async_endpoint *endpoint;
	bio_async_callback callback;
	void *argument;
	unsigned long irq;
	int error;

	request = (struct bio_async_request *)bio;
	endpoint = request->endpoint;
	bio_async_ref(request);
	error = bio->b_error;
	if (error == 0 && bio->b_op != BIO_FLUSH &&
	    bio->b_transferred != (uint64_t)bio->b_block_count * request->disk->d_block_size)
		error = EIO;
	irq = spin_lock_irqsave(&request->cache_token->d_lock);

	if (error == 0 && (request->cache_token->d_state != DISK_LIVE ||
	    request->epoch != request->cache_token->d_media_epoch))
		error = ESTALE;

	spin_unlock_irqrestore(&request->cache_token->d_lock, irq);

	backing_mutation_end(&request->guard);
	irq = spin_lock_irqsave(&endpoint->lock);

	request->error = error;
	request->transferred = bio->b_transferred;
	callback = request->callback;
	argument = request->argument;
	request->callback_active = 1;
	request->state = REQUEST_DONE;
	waitq_wake_all(&endpoint->wake);

	spin_unlock_irqrestore(&endpoint->lock, irq);

	if (callback != NULL)
		callback(request, argument);
	/* The worker retains its reference until callback return and this handoff. */
	bio_async_release(request);
	irq = spin_lock_irqsave(&endpoint->lock);

	request->callback_active = 0;
	waitq_wake_all(&endpoint->wake);

	spin_unlock_irqrestore(&endpoint->lock, irq);
}

static void
async_worker(void *argument)
{
	struct bio_async_endpoint *endpoint;
	struct bio_async_request *request;
	unsigned long irq;
	unsigned long disk_irq;
	uint64_t sequence;
	int error;

	endpoint = argument;
	for (;;) {
		irq = spin_lock_irqsave(&endpoint->lock);
		while (endpoint->head == NULL) {
			sequence = waitq_sequence(&endpoint->wake);
			(void)waitq_sleep(&endpoint->wake, &endpoint->lock, sequence, 0, 0);
		}

		request = endpoint->head;
		async_unlink_locked(endpoint, request);
		request->state = REQUEST_RUNNING;
		spin_unlock_irqrestore(&endpoint->lock, irq);
		disk_irq = spin_lock_irqsave(&request->cache_token->d_lock);
		error = request->cache_token->d_state != DISK_LIVE ? ENXIO :
		    (request->epoch != request->cache_token->d_media_epoch ? ESTALE : 0);
		spin_unlock_irqrestore(&request->cache_token->d_lock, disk_irq);
		if (error == 0)
			error = bio_dispatch(&request->bio);
		if (error != 0)
			bio_complete(&request->bio, error, 0);
		irq = spin_lock_irqsave(&endpoint->lock);
		while (request->state != REQUEST_DONE || request->callback_active) {
			sequence = waitq_sequence(&endpoint->wake);
			(void)waitq_sleep(&endpoint->wake, &endpoint->lock, sequence, 0, 0);
		}

		spin_unlock_irqrestore(&endpoint->lock, irq);
		bio_async_release(request);
	}
}

/* The time for hw.diskstats, in nanoseconds: the monotonic counter, or the clock's ticks without one. */
static uint64_t
disk_stats_now_ns(
	void)
{
	uint64_t counter;
	uint64_t frequency;
	uint64_t seconds;
	uint64_t rest;
	uint64_t ticks;
	uint64_t nanoseconds;
	bool have;

	/* The counter, when the machine has one. */
	have = kern_rtc_read_counter(&counter, &frequency);
	if (!have || frequency == 0U) {
		/* Without a counter, the scheduler's ticks in nanoseconds. */
		ticks = sched_ticks();
		nanoseconds = kern_ticks_to_ns(ticks);
		return nanoseconds;
	}

	/* Whole seconds, then the rest, so the product does not overflow. */
	seconds = counter / frequency;
	rest = counter % frequency;

	/* Succeeded: the time. */
	return seconds * 1000000000ULL + rest * 1000000000ULL / frequency;
}

/*
 * The time for a request's statistics, read before the registry lock is
 * taken so that the lock is not held over the clock: zero for a disk
 * hw.diskstats does not list.  The caller reads it with interrupts off
 * (disk_lock_stamped, or under a bio's lock), so nothing runs between the
 * read and the lock but the wait for the lock.  A request admitted or
 * retired by another CPU in that wait moves a busy stretch's edge by that
 * little; every comparison below allows a time older than the one stored.
 */
static uint64_t
disk_stats_stamp(
	const struct disk *leaf)
{
	uint64_t now;

	/* A disk hw.diskstats does not list needs no time. */
	if (leaf->d_stats_kind == 0U)
		return 0;

	/* Reports the time read from the clock. */
	now = disk_stats_now_ns();
	return now;
}

/*
 * A request was admitted to a disk (its d_inflight just counted it, under
 * the registry lock): its submission's time, and the start of a busy
 * stretch when it is the only one outstanding.
 */
static void
disk_stats_start(
	struct disk *leaf,
	struct bio *bio,
	uint64_t now)
{
	/* A disk hw.diskstats does not list keeps no times. */
	bio->b_submitted_ns = 0;
	if (leaf->d_stats_kind == 0U)
		return;

	/* The request's start, and the disk's busy stretch's. */
	bio->b_submitted_ns = now;
	if (leaf->d_inflight == 1U)
		leaf->d_stats_busy_since_ns = now;
}

/*
 * A request left a disk (its d_inflight just dropped it, under the
 * registry lock): the end of a busy stretch when none is outstanding, and
 * for a completed read or write its count, bytes and time.  A request the
 * driver refused (completed 0) counts only toward the busy time.
 */
static void
disk_stats_end(
	struct disk *leaf,
	const struct bio *bio,
	size_t transferred,
	int completed,
	uint64_t now)
{
	uint64_t elapsed;

	/* A disk hw.diskstats does not list keeps no times. */
	if (leaf->d_stats_kind == 0U)
		return;

	/* The busy stretch ends with the last request outstanding. */
	if (leaf->d_inflight == 0U && now >= leaf->d_stats_busy_since_ns)
		leaf->d_stats_busy_ns += now - leaf->d_stats_busy_since_ns;

	/* A refused request did no work. */
	if (!completed)
		return;

	/* How long it was outstanding (none when its start was not kept). */
	elapsed = 0;
	if (bio->b_submitted_ns != 0U && now >= bio->b_submitted_ns)
		elapsed = now - bio->b_submitted_ns;

	/* A read or a write counts; a flush does not. */
	if (bio->b_op == BIO_READ) {
		leaf->d_stats_read_ops++;
		leaf->d_stats_read_bytes += transferred;
		leaf->d_stats_read_ns += elapsed;
	} else if (bio->b_op == BIO_WRITE) {
		leaf->d_stats_write_ops++;
		leaf->d_stats_write_bytes += transferred;
		leaf->d_stats_write_ns += elapsed;
	}
}

/* A disk left the registry (under its lock): a disk hw.diskstats listed changes the set's generation. */
static void
disk_stats_gone(
	const struct disk *disk)
{
	/* Only a listed disk. */
	if (disk->d_stats_kind == 0U)
		return;
	if (disk->d_parent != NULL)
		return;

	/* One more change of the set. */
	disk_stats_generation++;
}

/*
 * Moves sectors of 512 bytes (DISK_SECTOR_SIZE) of a disk, whatever the
 * size of its blocks.  A filesystem that numbers its volume in such
 * sectors (FAT, UFS, a swap file's extents) reads and writes through this
 * on a disk of 4096-byte blocks as on one of 512.
 *
 * On a disk of 512-byte blocks the sectors are the blocks and the call is
 * the block call itself.  On a larger one the sectors that fill whole
 * blocks go as those blocks; a block of which only some sectors are asked
 * for is read whole into a bounce buffer, and for a write the sectors are
 * put in it and the block is written back.  The caller excludes another
 * writer of the same block, as it excludes one of the same sectors.
 *
 * direct chooses the uncached calls (disk_read_direct and
 * disk_write_direct_context) over the cached ones (disk_read and
 * disk_write_filesystem_context).
 */
int
disk_sector_transfer(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	void *data,
	int write,
	int direct,
	const struct io_context *context)
{
	uint8_t *bytes;
	uint8_t *bounce;
	uint32_t per_block;
	uint32_t within;
	uint32_t part;
	uint32_t blocks;
	uint64_t block;
	int error;

	/* A call that names no disk or nothing to move. */
	if (disk == NULL || data == NULL)
		return EINVAL;

	/* A block that is not whole sectors, or more than a page of them. */
	error = disk_sector_supported(disk);
	if (error != 0)
		return error;

	/* A disk of 512-byte blocks takes the sectors as they are. */
	per_block = disk->d_block_size / DISK_SECTOR_SIZE;
	if (per_block == 1U) {
		error = sector_whole_blocks(disk, sector, count, data, write,
					    direct, context);
		return error;
	}

	/* Moves the whole blocks at once and the ends through the bounce buffer. */
	bytes = data;
	bounce = NULL;
	error = 0;
	while (count > 0U) {
		block = sector / per_block;
		within = (uint32_t)(sector % per_block);

		/* Sectors that start a block and fill it, as many blocks as they fill. */
		if (within == 0U && count >= per_block) {
			blocks = count / per_block;
			error = sector_whole_blocks(disk, block, blocks, bytes,
						    write, direct, context);
			if (error != 0)
				break;
			sector += (uint64_t)blocks * per_block;
			count -= blocks * per_block;
			bytes += (size_t)blocks * disk->d_block_size;
			continue;
		}

		/* The sectors of this block asked for: from within to its end, or fewer. */
		part = per_block - within;
		if (part > count)
			part = count;

		/* The bounce buffer, made once for the call. */
		if (bounce == NULL) {
			bounce = kern_malloc(disk->d_block_size);
			if (bounce == NULL) {
				error = ENOMEM;
				break;
			}
		}

		/* Reads the whole block. */
		error = sector_whole_blocks(disk, block, 1U, bounce, 0, direct,
					    NULL);
		if (error != 0)
			break;

		/* A read takes its sectors from the block. */
		if (!write) {
			kern_memcpy(bytes, bounce + (size_t)within * DISK_SECTOR_SIZE,
				    (size_t)part * DISK_SECTOR_SIZE);
		}

		/* A write puts its sectors in the block and writes the block back. */
		if (write) {
			kern_memcpy(bounce + (size_t)within * DISK_SECTOR_SIZE, bytes,
				    (size_t)part * DISK_SECTOR_SIZE);
			error = sector_whole_blocks(disk, block, 1U, bounce, 1,
						    direct, context);
			if (error != 0)
				break;
		}


		/* Moves past the sectors this block took. */
		sector += part;
		count -= part;
		bytes += (size_t)part * DISK_SECTOR_SIZE;
	}

	/* Gives the bounce buffer back. */
	if (bounce != NULL)
		kern_free(bounce);

	/* Reports how the transfer went. */
	return error;
}

/*
 * Whether a disk's blocks are whole 512-byte sectors that the sector calls
 * move: 512 bytes, or a larger power of two no larger than a page.  Returns
 * 0, or EOPNOTSUPP for another size.
 */
int
disk_sector_supported(
	const struct disk *disk)
{
	uint32_t size;

	/* A block smaller than a sector, or larger than a page. */
	size = disk->d_block_size;
	if (size < DISK_SECTOR_SIZE || size > KERN_PAGE_SIZE)
		return EOPNOTSUPP;

	/* A block that is not a power of two. */
	if ((size & (size - 1U)) != 0U)
		return EOPNOTSUPP;

	/* Succeeded. */
	return 0;
}

/* Moves whole blocks by the cached or the uncached calls. */
static int
sector_whole_blocks(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data,
	int write,
	int direct,
	const struct io_context *context)
{
	int error;

	/* An uncached read. */
	if (!write && direct) {
		error = disk_read_direct(disk, block, count, data);
		return error;
	}

	/* A cached read. */
	if (!write) {
		error = disk_read(disk, block, count, data);
		return error;
	}

	/* An uncached write. */
	if (direct) {
		error = disk_write_direct_context(disk, block, count, data,
						  context);
		return error;
	}

	/* A cached filesystem write. */
	error = disk_write_filesystem_context(disk, block, count, data,
					      context);
	return error;
}

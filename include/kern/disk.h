/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Disk (block device)
 */

#ifndef KERN_KERN_DISK_H
#define KERN_KERN_DISK_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <kern/waitq.h>

#define DISK_NAME_MAX	32U
#ifndef KERN_HEADER_DRIVER_ONLY
/* The registry's size; kernel only. */
/*
 * The disks the registry holds at once, partitions included.  A kernel for
 * a machine of a few MiB, with one or two disks, keeps fewer.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define DISK_MAX	32U
#else
#define DISK_MAX	80U
#endif
#endif
#define DISK_IDENTITY_TEXT_MAX	64U

#define DISK_READ_ONLY	0x00000001U
#define DISK_REMOVABLE	0x00000002U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Set by the partition layer. */
#define DISK_PARTITION	0x00000004U
#endif
/* Driver guarantees flush persistence and invalidates proofs across reset. */
#define DISK_FLUSH_PROOF	0x00000008U
#define DISK_FILE_BACKED	0x00000010U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Set by a file system for a write-cached mount. */
/*
 * Writes through the buffer cache stay dirty in memory and are written by
 * the flusher, fsync, sync or eviction rather than before the write
 * returns.  A filesystem sets it for a write-cached mount.
 */
#define DISK_WRITE_CACHED	0x00000020U
#endif
/*
 * The driver moves a transfer to and from a list of physical pages
 * (struct bio's b_pages) by DMA, without b_data.  Only a leaf disk's
 * driver sets it; the block layer refuses a page list for any other disk.
 */
#define DISK_PAGE_VECTOR	0x00000040U

#define DISK_IOCTL_GET_GEOMETRY	1UL

enum bio_op {
	BIO_READ,
	BIO_WRITE,
	BIO_FLUSH
};

enum bio_state {
	BIO_NEW,
	BIO_SUBMITTED,
	BIO_COMPLETED
};

struct buf_view;
struct disk;
struct bio;
struct thread;
struct backing_claim;
struct kern_block_info;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Block information for the kernel's own use. */
int disk_block_info(struct disk *, struct kern_block_info *);
#endif

struct disk_geometry {
	uint32_t cylinders;
	uint16_t heads;
	uint16_t sectors_per_track;
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Registry snapshot; kernel only. */
/*
 * Scalar registry snapshot.  It deliberately contains no disk pointer.
 */
struct disk_info {
	char name[DISK_NAME_MAX];
	dev_t dev;
	uint32_t flags;
	uint32_t block_size;
	uint64_t block_count;
};
#endif

/*
 * What a disk's driver does.
 *
 * submit answers a request through bio_complete().  EROFS on a write or a
 * flush says that the disk takes no more writes, and the file system stops
 * its volume; a disk need not answer both with it.  A driver that can no
 * longer read the medium either revokes it.
 */
struct disk_ops {
	int (*open)(struct disk *disk);
	void (*close)(struct disk *disk);
	int (*submit)(struct disk *disk, struct bio *bio);
	int (*ioctl)(struct disk *disk, unsigned long request, void *argument);
};

#include <kern/io-error.h>
#include <kern/io-context.h>
#include <kern/backing-claim.h>

/* The most runs of content one sync can report as given up. */
#define DISK_LOST_MAX	16U

/* Content the buffer cache gave up writing: where, whose, and why. */
struct disk_lost {
	uint64_t block;
	uint64_t owner;
	uint32_t count;
	int error;
};

/*
 * What one sync of a file system learns of the writes that keep failing.
 * The caller zeroes it, sets started, and passes it to each step of the
 * sync.
 */
struct disk_tries {
	/* When the sync began, in clock_ticks(). */
	uint64_t started;
	/* The errno of metadata or a flush that failed its last try, or 0. */
	int used_up;
	/* The first failure of content; no step returns it. */
	int content_error;
	/* Content is neither counted nor given up, as nobody here can tell its file. */
	int keep_content;
	/* The ticks the failed lines took in all the steps of the sync. */
	uint64_t failing;
	/* That time ended a pass while lines it did not try stayed dirty. */
	int unfinished;
	/* This sync already tried first the line the last one failed at. */
	int suspect_tried;
	/* The content given up. */
	unsigned lost_count;
	struct disk_lost lost[DISK_LOST_MAX];
};

struct disk {
	struct io_error_state d_write_error;
	/* Dirty buffer membership is protected by the buffer dirty-index guard. */
	struct buf *d_dirty_buffers;
	/* The same dirty buffers in block order, a balanced tree, under that guard. */
	struct buf *d_dirty_index;
	dev_t d_dev;
	char d_name[DISK_NAME_MAX];
	uint32_t d_flags;
	uint32_t d_block_size;
	uint64_t d_block_count;
	uint32_t d_max_transfer_blocks;
	const struct disk_ops *d_ops;
	void *d_data;
	struct disk *d_parent;
	/* Immutable non-address dependency, pinned from publication to destruction. */
	struct disk *d_media_backing;
	uint64_t d_parent_offset;
	unsigned d_open_count;
	refcount_t d_refs;
	struct spinlock d_lock;
	struct wait_queue d_waitq;
	unsigned d_state;
	unsigned d_inflight;
	unsigned d_opening;
	unsigned d_closing;
	unsigned d_cache_users;
	/*
	 * Cache admissions made through this disk itself (d_cache_users
	 * counts them on the physical device), and the requests in flight on
	 * a physical device, so that a partition's reservation can tell a
	 * sibling's work from work on its own range; registry lock.
	 */
	unsigned d_cache_entries;
	struct bio *d_inflight_head;
	/* Resident buffer pins are distinct from external users; registry lock. */
	unsigned d_buffer_refs;
	/*
	 * How many management operations have stopped the buffer cache's
	 * read-ahead on this physical device; the read-ahead lock protects it.
	 */
	unsigned d_readahead_stops;
	/* Protected by d_lock; outstanding links never retain completed BIOs. */
	struct bio *d_write_head;
	struct bio *d_write_tail;
	uint64_t d_write_accepted;
	uint64_t d_write_completed;
	uint64_t d_write_stable;
	uint64_t d_persist_epoch;
	/* Reset/media lifecycle is independent of ordinary write proof failures. */
	uint64_t d_media_epoch;
	/* Irreversible for this object; old references remain releasable. */
	volatile unsigned d_media_revoked;
	/* Dirty lines given up with the medium, and whether the loss was said; both under the cache's dirty index lock. */
	uint64_t d_lost_lines;
	unsigned d_lost_said;
	/* Whether its going (and its partitions') was posted to the system's events (disk_media_gone); registry lock. */
	unsigned d_media_gone_posted;
	uint64_t d_stable_epoch;
	unsigned d_stable_valid;
	/*
	 * bio_flush()'s counts on a leaf (BUG-623 S45, for the journal's
	 * seal): the calls, the ticks they waited for the writes accepted
	 * before them to complete and for another flush to end, the ticks the
	 * flush request itself took, the calls that found another flush under
	 * way, and the calls a driver's proof let skip the request.  d_lock.
	 */
	uint64_t d_flush_calls;
	uint64_t d_flush_wait_ticks;
	uint64_t d_flush_request_ticks;
	uint64_t d_flush_busy_waits;
	uint64_t d_flush_proof_skips;
	unsigned d_flush_busy;
	/*
	 * On a leaf, the flushes the device completed (d_flush_good).  On the
	 * disk a sync flushes, the count of d_flush_good seen at its last
	 * counted failure, when that failure was, and how many there were
	 * since a flush last succeeded.  The leaf's d_lock.
	 */
	uint64_t d_flush_good;
	uint64_t d_flush_seen;
	uint64_t d_flush_failed_at;
	unsigned d_flush_failures;
	/*
	 * On a leaf, how many failed flushes may have lost writes the device had
	 * taken (0: none, and never 0 again while the disk is there), and the
	 * writes the last good flush covered.  d_lock.
	 */
	volatile unsigned d_flush_lost;
	uint64_t d_flush_covered;
	/*
	 * Where the last buf_sync pass of this disk stopped for lack of time,
	 * and the block after the first line of metadata it failed to write
	 * (0: none).  The buffer cache's dirty-index guard.
	 */
	uint64_t d_sync_resume;
	uint64_t d_sync_suspect;
	/* Non-NULL only while the whole-disk replacement owner is admitted. */
	struct thread *d_reload_owner;
	/* Borrowed from the sole open description; registry lock protects it. */
	const struct backing_claim *d_admin_owner;
	/* Synchronous kernel call only; never retained across a syscall return. */
	struct thread *d_admin_thread;
	/*
	 * The identity block_identity_get() composed, under d_lock.  It stays
	 * current while the physical device's write frontier is the one
	 * recorded with it (struct disk_write_frontier).
	 */
	unsigned d_identity_valid;
	int d_identity_content_error;
	uint64_t d_identity_writes;
	uint64_t d_identity_media_epoch;
	uint32_t d_identity_flags;
	char d_identity_type[16];
	char d_identity_uuid[DISK_IDENTITY_TEXT_MAX];
	char d_identity_label[DISK_IDENTITY_TEXT_MAX];
	char d_identity_partuuid[DISK_IDENTITY_TEXT_MAX];
	char d_identity_partlabel[DISK_IDENTITY_TEXT_MAX];

	/*
	 * The names of the hardware, which the driver of a whole disk writes
	 * with disk_set_identity() before disk_create() and which never change
	 * afterwards: the bytes the device reported, cut to fit and always
	 * ending in a NUL.  d_table is the kind of partition table the last
	 * scan found, "" for none; the registry lock protects it.
	 */
	char d_vendor[12];
	char d_model[48];
	char d_serial[32];
	char d_table[8];
	struct disk *d_next;

	/*
	 * The work hw.diskstats reports (ws134-p006), counted only for a disk
	 * whose driver gave it a kind (DISK_STATS_KIND_*, a physical whole
	 * disk; zero for partitions, loop disks and file systems' disks).
	 * The registry lock protects them: the submission and the completion
	 * of a request change them where they change d_inflight.
	 * d_stats_generation is the set of disks' generation when the disk
	 * appeared; d_stats_busy_since_ns is when it last went from no request
	 * outstanding to one.
	 */
	uint32_t d_stats_kind;
	uint32_t d_stats_generation;
	uint64_t d_stats_read_ops;
	uint64_t d_stats_write_ops;
	uint64_t d_stats_read_bytes;
	uint64_t d_stats_write_bytes;
	uint64_t d_stats_read_ns;
	uint64_t d_stats_write_ns;
	uint64_t d_stats_busy_ns;
	uint64_t d_stats_busy_since_ns;
};

struct bio {
	struct io_context b_context;
	enum bio_op b_op;
	struct disk *b_disk;
	uint64_t b_block;
	uint32_t b_block_count;
	void *b_data;
	struct disk *b_leaf_disk;
	uint64_t b_mapped_block;
	size_t b_transferred;
	int b_error;
	/* Non-NULL transfers terminal ownership to the callback; do not bio_wait. */
	void (*b_done)(struct bio *bio);
	void *b_private;
	struct bio *b_write_previous;
	struct bio *b_write_next;
	uint64_t b_write_sequence;
	struct spinlock b_lock;
	struct wait_queue b_waitq;
	unsigned b_initialized;
	enum bio_state b_state;
	/* When the request was submitted, in nanoseconds, for its disk's hw.diskstats times (ws134-p006). */
	uint64_t b_submitted_ns;
	/*
	 * When the request was submitted, in ticks, kept for every disk, for
	 * the time a shutdown is charged for a request that failed.
	 */
	uint64_t b_submitted;
	/*
	 * The data as physical pages instead of b_data: the address of
	 * each KERN_PAGE_SIZE page in transfer order, b_page_count of them,
	 * together exactly b_block_count blocks.  Only for a disk whose leaf
	 * has DISK_PAGE_VECTOR; b_data is then NULL.  The caller owns the pages
	 * and leaves them alone until the request completes.
	 */
	const uint64_t *b_pages;
	uint32_t b_page_count;
	/* Its place among its physical device's requests in flight; registry lock. */
	struct bio *b_inflight_previous;
	struct bio *b_inflight_next;
	unsigned b_inflight_listed;
};

void disk_set_stats_kind(struct disk *disk, uint32_t kind);

/*
 * The names of a disk's hardware, as raw bytes with their lengths; a NULL
 * text leaves a field empty.  Longer texts are cut.
 */
struct disk_identity {
	const void *vendor;
	size_t vendor_length;
	const void *model;
	size_t model_length;
	const void *serial;
	size_t serial_length;
};

/* Names a disk's hardware before disk_create(). */
void disk_set_identity(struct disk *disk, const struct disk_identity *identity);

/* Records what partition table a scan found on a disk ("gpt", "dos"), "" for none. */
void disk_set_table(struct disk *disk, const char *table);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Transfers, claims and ranges; kernel only. */
int disk_stats_copy(void *output, size_t capacity, size_t *needed);
/* Copies the kind of partition table recorded on a disk, "" for none. */
void disk_copy_table(const struct disk *disk, char *table, size_t size);

int disk_write_context(struct disk *disk, uint64_t block, uint32_t count, const void *data, const struct io_context *context);
int disk_write_filesystem_context(struct disk *disk, uint64_t block, uint32_t count, const void *data, const struct io_context *context);
int disk_write_direct_context(struct disk *disk, uint64_t block, uint32_t count, const void *data, const struct io_context *context);
int disk_transfer_progress_context(struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, void *data, uint32_t *completed, const struct io_context *context);
/*
 * Moves whole physical pages by DMA when the disk's leaf has
 * DISK_PAGE_VECTOR; EOPNOTSUPP otherwise, before anything is sent.  The pages hold
 * exactly count blocks; completed reports the confirmed prefix in blocks.
 */
int disk_transfer_pages_context(struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, uint32_t *completed, const struct io_context *context);
/* The same under a backing claim that may own the range (a reserved raw device). */
int disk_transfer_pages_claimed(struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, const struct backing_claim *claim, uint32_t *completed);

/*
 * One request in flight that moves blocks to or from whole physical pages
 * or one contiguous kernel buffer, owned by the caller from its start until
 * disk_transfer_finish() returns.
 *
 * The request (and, for a write, the exclusion of conflicting claims on its
 * range) lives here, so that a caller may start several and finish them
 * later, in process context and in any order.  The driver's completion only
 * records the result; everything that may sleep happens in the finish.  The
 * fields are private to disk.c.
 */
struct disk_transfer {
	struct bio t_bio;
	struct backing_mutation_guard t_guard;
	unsigned t_guarded;
	unsigned t_submitted;
	uint32_t t_count;
	size_t t_expected;
};

/*
 * The most blocks one disk_transfer_pages_start() takes on a disk: its
 * driver's transfer limit cut to whole pages, or 0 when the disk cannot move
 * pages at all (no DISK_PAGE_VECTOR, or a limit below one page).
 */
uint32_t disk_transfer_pages_limit(struct disk *disk);
/*
 * Starts one request moving count blocks to or from whole physical pages and
 * returns without waiting for it.  The caller keeps the pages and the
 * transfer record until the finish, which it calls exactly once after a
 * start that succeeded.  A start that fails holds nothing and needs no
 * finish: EOPNOTSUPP (the disk cannot move pages) and E2BIG (more than
 * disk_transfer_pages_limit()) are reported before anything is sent.  claim
 * may own the range of a write, as for disk_transfer_pages_claimed().
 */
int disk_transfer_pages_start(struct disk_transfer *transfer, struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, const uint64_t *pages, uint32_t page_count, const struct backing_claim *claim, const struct io_context *context);
/*
 * The same for one contiguous kernel buffer of count blocks, on any disk;
 * E2BIG for more than the driver's transfer limit (d_max_transfer_blocks).
 */
int disk_transfer_data_start(struct disk_transfer *transfer, struct disk *disk, enum bio_op op, uint64_t block, uint32_t count, void *data, const struct backing_claim *claim, const struct io_context *context);
/*
 * Waits for a started transfer, ends a write's exclusion and reports the
 * result; completed is count on success and 0 otherwise.  Process context.
 */
int disk_transfer_finish(struct disk_transfer *transfer, uint32_t *completed);
/*
 * Admits a transfer that bypasses the cache under the reload and lifetime
 * barriers of a cached access, so that it may first bring the cache's lines
 * of its range in line with the disk; disk_direct_end() takes the token
 * (as disk_cache_acquire's) back.
 */
int disk_direct_begin(struct disk *disk, struct disk **token);
void disk_direct_end(struct disk *token);
int disk_page_vector_supported(struct disk *disk);
/*
 * Whether reading ahead a block range of a disk can only be seen by its one
 * opener: no other open disk on the same device overlaps the range.
 */
int disk_readahead_private(struct disk *disk, uint64_t block, uint64_t count);
int disk_write_delayed(struct disk *disk, uint64_t block, uint32_t count, const void *data);

#define DISK_VECTOR_MAX 32U
struct disk_vector {
	void *data;
	size_t length;
};
/* Synchronous contiguous-LBA vector adapter; callers retain every byte range.
 * Only the confirmed whole-BIO prefix is scattered back after a read error. */
int disk_transfer_vector_context(struct disk *disk, enum bio_op op, uint64_t block,
	const struct disk_vector *vectors, unsigned count, uint32_t *completed,
	const struct io_context *context);
#endif

#ifndef KERN_HEADER_DRIVER_ONLY
/* Persistence proof; kernel only. */
/* Retires persistence proof after reset or uncertain media/device state. */
void disk_persistence_invalidate(struct disk *disk);
#endif
/* A serialized, locally initiated transport reset retires durability proof.
 * The driver must revoke the medium separately if recovery makes identity uncertain. */
void disk_persistence_forget(struct disk *disk);
/* Closes old-medium admission without draining or flushing the current BIO. */
void disk_media_revoke(struct disk *disk);
/*
 * A physical device whose medium is closed for good while it may be in use
 * (pulled out, or given up after failures): revokes the medium and posts the
 * REMOVE of its partitions and of itself, once.
 */
void disk_media_gone(struct disk *disk);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Media retirement; kernel only. */
/* Retires idle revoked physical ancestry; caller then destroys the root slot. */
int disk_media_retire(struct disk *disk);
#endif
/* Caller retains the disk and its immutable physical ancestry. */
int disk_media_status(const struct disk *disk);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Counting of failed writes and flushes; kernel only. */
int disk_failure_counts(const struct disk *disk, int error);
int disk_failure_next(unsigned *failures, uint64_t *failed_at, uint64_t started);
void disk_failures_forget(struct disk *disk);
int disk_sync_counted(struct disk *disk, struct disk_tries *tries);
#endif
#ifndef KERN_HEADER_DRIVER_ONLY
/* Buffer pins; kernel only. */
int disk_buffer_acquire(struct disk *disk);
void disk_buffer_release(struct disk *disk);
#endif

struct disk *
disk_alloc(void);

/*
 * Allocate the next Linux-compatible sd name: sda, ..., sdz, sdaa, ... .
 */
int
disk_alloc_sd_name(
	struct disk *disk);

/* Assign a stable NVMe namespace name such as nvme0n1. */
int
disk_alloc_nvme_name(
	struct disk *disk,
	unsigned controller,
	unsigned namespace_id);

int
disk_create(
	struct disk *disk);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Disk removal; kernel only. */
void
disk_gone(
	struct disk *disk);
#endif

int
disk_gone_if_idle(
	struct disk *disk);

int
disk_destroy(
	struct disk *disk);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Registry and reload gates; kernel only. */
/* Whole-disk replacement gate. Caller holds the sole whole-disk open. */
int disk_reload_begin(struct disk *);
int disk_reload_begin_claimed(struct disk *, const struct backing_claim *);
int disk_admin_begin(struct disk *, const struct backing_claim *);
void disk_admin_end(struct disk *, const struct backing_claim *);
int disk_admin_io_begin(struct disk *, const struct backing_claim *);
void disk_admin_io_end(struct disk *, const struct backing_claim *);
void disk_reload_end(struct disk *);
int disk_reload_replace(struct disk *, struct disk **, unsigned);

struct disk *
disk_find(
	const char *name);

struct disk *
disk_find_by_dev(
	dev_t dev);

unsigned
disk_count(void);

unsigned
disk_inflight_count(void);

struct system_block_info;

struct disk *
disk_at(
	unsigned index);

struct disk *
disk_at_generation(
	unsigned index,
	uint32_t *generation);

int
block_table_describe(
	const struct system_block_info *request,
	struct system_block_info *response);

/*
 * Collects referenced pointers to up to capacity live disks in registration
 * order under a single hold of the registry lock.  Live disks beyond capacity
 * are neither referenced nor returned; callers sized to DISK_MAX always fit
 * every live disk because the registry holds at most DISK_MAX entries.  The
 * caller must release every returned reference with disk_release().
 */
unsigned
disk_snapshot(
	struct disk **out,
	unsigned capacity);

void
disk_ref(
	struct disk *disk);

void
disk_release(
	struct disk *disk);

void
disk_registry_reset(void);

int
disk_get_info(
	const char *name,
	struct disk_info *result);

int
disk_registry_snapshot(
	struct disk_info *entries,
	unsigned capacity,
	unsigned *count_out);

int
disk_open_by_dev(
	dev_t dev,
	struct disk **result);
#endif

int
disk_open(
	struct disk *disk);

void
disk_close(
	struct disk *disk);

int
disk_ioctl(
	struct disk *disk,
	unsigned long request,
	void *argument);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Request submission; kernel only. */
int
bio_submit(
	struct disk *disk,
	struct bio *bio);
#endif

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Cache, direct transfers and ranges; kernel only. */
int
bio_wait(
	struct bio *bio);

int
bio_flush(
	struct disk *disk);

/* Flushes as bio_flush() does, but answers for this flush only. */
int
bio_flush_device(
	struct disk *disk);

/*
 * Notes a flush the driver made by itself, and that failed.  A driver calls
 * it before the next flush of the disk can be given: a flush that succeeds
 * in between covers the writes this one lost, and the loss is not counted.
 */
void
disk_flush_failed(
	struct disk *disk,
	int error);

/*
 * Notes a flush the driver made by itself, and that worked: a later failure
 * does not count the writes it made safe.  It covers the writes completed
 * when it is called, so a driver may call it only if no write has reached the
 * device since before the flush was given to it, as when the driver still
 * holds the port or takes no request.
 */
void
disk_flush_succeeded(
	struct disk *disk);

/* Counts the failed flushes that may have lost writes of the disk's device. */
unsigned
disk_flush_lost(
	struct disk *disk);

/*
 * Pins cached file access against detach and partition reload.  The token
 * is the disk the access came through (a partition's reservation tells it
 * from a sibling's); disk_cache_leaf names its physical device.
 */
int disk_cache_acquire(struct disk *, struct disk **);
void disk_cache_release(struct disk *);
struct disk *disk_cache_leaf(struct disk *token);

/* Lifecycle-checked metadata copies and validation of their pinned cache identities. */
int disk_read_view(struct disk *, uint64_t, uint32_t, void *, struct buf_view *);
int disk_view_matches(struct disk *, const struct buf_view *);

/*
 * The write frontier of a physical device: the writes admitted to it
 * through any of its disks and the epoch of its media.  What was read from
 * the device stays current while both are unchanged.  settled is 1 when
 * every admitted write had also completed and neither count has saturated,
 * so that nothing in flight could still land under a reader.
 */
struct disk_write_frontier {
	uint64_t writes;
	uint64_t media_epoch;
	int settled;
};

void
disk_write_frontier_sample(
	struct disk *disk,
	struct disk_write_frontier *frontier);

/*
 * Uncached synchronous primitives for cache fill/writeback and swap only.
 */
int
disk_read_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data);

int
disk_write_direct(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data);

/* Only whole successful BIOs contribute to the confirmed block prefix. */
int
disk_transfer_progress(
	struct disk *disk,
	enum bio_op op,
	uint64_t block,
	uint32_t count,
	void *data,
	uint32_t *completed);

int
disk_write_direct_claimed(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct backing_claim *claim);

/* Trusted filesystem volume writes are distinct from raw block aliases. */
int
disk_write_filesystem(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data);

int
disk_resolve_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct disk **leaf_out,
	uint64_t *mapped_out);

int
disk_sync(
	struct disk *disk);

/* Syncs as disk_sync() does, but answers for this sync's writes only. */
int
disk_sync_device(
	struct disk *disk);
#endif


int
disk_read(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Writes and sector transfers; kernel only. */
int
disk_write(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data);

/*
 * Sectors of 512 bytes, the unit FAT, UFS and a swap file's extents number
 * a volume in, moved on a disk of any block size from 512 bytes to a page
 * (disk.c).
 */
#define DISK_SECTOR_SIZE	512U

int
disk_sector_transfer(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	void *data,
	int write,
	int direct,
	const struct io_context *context);

int
disk_sector_supported(
	const struct disk *disk);
#endif

#endif

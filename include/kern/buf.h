/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_BUF_H
#define KERN_KERN_BUF_H

#include <stddef.h>
#include <stdint.h>
#include <kern/pmem.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <kern/waitq.h>
#include <uapi/sysctl.h>

struct disk;
struct disk_tries;
struct io_context;
struct buf_reserve;

/* The most lines one write past the cache covers: a 64 KiB block that does not begin on a line. */
#define BUF_DIRECT_LINES	17U

/*
 * A write past the cache under way, from buf_direct_begin() to
 * buf_direct_end(): no line of its range is brought into the cache, and the
 * caller owns the lines the cache holds of it.  The caller holds the room.
 */
struct buf_direct {
	struct buf_direct *next;
	struct disk *disk;
	uint64_t first;
	uint64_t end;
	struct buf *lines[BUF_DIRECT_LINES];
	unsigned found;
	unsigned owned;
};

enum buf_io_state {
	BUF_IO_IDLE = 0,
	BUF_IO_READING,
	BUF_IO_WRITING,
};

#define BUF_VALID	0x0001U
#define BUF_DIRTY	0x0002U
#define BUF_ERROR	0x0004U
#define BUF_INVALID	0x0008U
#define BUF_GENERATION_EXHAUSTED 0x0010U
/* A line that the last writes of a volume that goes away tried and could not write. */
#define BUF_TRIED	0x0020U

#define BUF_INVALIDATE_DISCARD	0x0001U
#define BUF_RECLAIM_WRITE	0x0001U

/* The file owners a line's content record tells apart. */
#define BUF_OWNERS		2U

struct buf {
	struct disk *b_disk;
	uint64_t b_block;
	uint32_t b_block_count;
	size_t b_size;
	struct kern_pmem b_memory;
	void *b_data;
	refcount_t b_refs;
	struct spinlock b_lock;
	struct wait_queue b_waitq;
	enum buf_io_state b_io_state;
	unsigned b_flags;
	unsigned b_busy;
	uint64_t b_generation;
	uint64_t b_dirty_generation;
	int b_error;
	unsigned b_io_inflight;
	unsigned b_on_lru;
	struct buf *b_hash_next;
	struct buf *b_lru_prev;
	struct buf *b_lru_next;
	void *b_slab;
	unsigned b_slab_slot;
	/*
	 * The share of its reserve a reserved line belongs to (enum
	 * buf_reserve_share); here in what would be padding.
	 */
	unsigned b_reserve_share;
	struct buf *b_dirty_previous;
	struct buf *b_dirty_next;
	struct buf *b_device_dirty_previous;
	struct buf *b_device_dirty_next;
	unsigned b_dirty_linked;
	/*
	 * The buffer's place in its disk's dirty index (d_dirty_index), a
	 * balanced tree in block order, while b_dirty_linked is set.
	 */
	struct buf *b_dirty_index_left;
	struct buf *b_dirty_index_right;
	unsigned b_dirty_index_height;
	/* The scheduler tick at which the buffer last became dirty. */
	uint64_t b_dirty_tick;
	/*
	 * Held by a filesystem journal: the buffer stays dirty and is not
	 * written back until the journal has committed it and unpins it.
	 * Zero is no pin; otherwise it is the tag (the journal's transaction
	 * sequence) the last buf_write_pinned() gave, and only buf_unpin() with
	 * the same tag clears it, so that a later transaction's write keeps the
	 * line home-bound until its own commit (ws073-p051).
	 */
	uint64_t b_journal_pin;
	/*
	 * The blocks of the line that ordinary writes, outside any journal,
	 * left and the disk does not have yet: a bit each, the line's first
	 * block lowest (kern/buf-unjournaled.h).  A journal's pinned write
	 * over a block takes its bit out; a clean write-back clears them all.
	 * Under b_lock, changed by the busy owner (ws073-p053, BUG-163).
	 */
	uint32_t b_unjournaled;
	/*
	 * Whose bytes wait to be written, a bit a block: b_metadata for what is
	 * no file's content, and b_owned[n] for the content of b_owner[n].
	 * Under b_lock, changed by the busy owner.
	 */
	uint32_t b_metadata;
	uint32_t b_owned[BUF_OWNERS];
	uint64_t b_owner[BUF_OWNERS];
	/*
	 * The counted failures of the line's write and when the last of them
	 * was: [0] of its metadata, [1] of its content, counted apart so that
	 * one kind's failures do not reset the other's.  The busy owner only.
	 */
	unsigned b_failures[2];
	uint64_t b_failed_at[2];
	/*
	 * A mask of the blocks whose copy in the line may be older than the
	 * disk's: another claim's owner may have written them beneath the
	 * cache.  They are never blocks that wait to be written (b_metadata,
	 * b_owned, b_unjournaled).  While it is not zero the whole line is not
	 * written, only the blocks that wait, and a line made clean loses
	 * BUF_VALID.  Also the blocks given up that were not read from the disk
	 * again, whether the read failed or was not tried.  Every read of these
	 * blocks goes to the disk.  Under b_lock, changed by the busy owner.
	 */
	uint32_t b_skipped;
	/*
	 * The reserve the line belongs to (b_reserve_share names the share),
	 * or NULL for an ordinary line.  Set when the reserve is made and
	 * kept for the life of the line.
	 */
	struct buf_reserve *b_reserve;
};

/* The two shares of a journal's reserved lines. */
enum buf_reserve_share {
	BUF_RESERVE_OPERATION,
	BUF_RESERVE_COMMIT,
	BUF_RESERVE_SHARES
};

/*
 * What a thread may take when memory is refused: the volume's reserve, a
 * share of it, and whether it took any.  It lives on the stack of the thread
 * that entered it, from buf_reserve_enter() to buf_reserve_leave().
 */
struct buf_reserve_use {
	struct buf_reserve *reserve;
	enum buf_reserve_share share;
	/* The lines taken since the use began. */
	unsigned taken;
	/* The leaf disk whose lines the thread does not wait for memory for, or NULL. */
	const struct disk *no_wait;
	/* The thread's use before this one. */
	struct buf_reserve_use *outer;
};

/*
 * Sets aside lines of a disk for a journal: operation and commit lines of
 * one page each, header and memory.  A thread that entered the reserve takes
 * one of them when the cache is refused memory for a line it needs now; the
 * line returns to the reserve as soon as only the cache holds it and it is
 * clean, unpinned and not being written.  ENOMEM sets aside nothing;
 * EOPNOTSUPP is a disk whose blocks are larger than a page.
 */
int
buf_reserve_open(
	struct disk *disk,
	unsigned operation,
	unsigned commit,
	struct buf_reserve **result);

/*
 * Gives a reserve up.  Lines still in the cache are freed with the reserve
 * when the last of them returns; the call does not wait.
 */
void
buf_reserve_close(
	struct buf_reserve *reserve);

/*
 * Lets the calling thread take lines of a share of the reserve until
 * buf_reserve_leave(), in place of what it could before; a NULL reserve lets
 * it take none.
 */
void
buf_reserve_enter(
	struct buf_reserve_use *use,
	struct buf_reserve *reserve,
	enum buf_reserve_share share);

/*
 * Enters what the thread could take before, waiting for memory for no line
 * of this one disk; for a caller that can read the disk without a line.
 */
void
buf_reserve_no_wait(
	struct buf_reserve_use *use,
	struct disk *disk);

/* Ends a use buf_reserve_enter() began and restores the one before it. */
void
buf_reserve_leave(
	struct buf_reserve_use *use);

/* Reports how many lines of a share are away from the reserve. */
unsigned
buf_reserve_busy(
	struct buf_reserve *reserve,
	enum buf_reserve_share share);

#ifdef KERN_TEST_CHECKPOINTS
/* Stops a test build that left an idle reserved line in the cache. */
void
buf_reserve_check(
	struct buf_reserve *reserve);
#endif

/*
 * Waiting for lines to return.  The reserve's queue is guarded by the cache
 * lock: a waiter reads the sequence before it counts what is free, and
 * buf_reserve_sleep() does not sleep when a line returned or
 * buf_reserve_wake() was called since.  The sleep also ends at the deadline
 * in scheduler ticks.  The caller keeps the reserve open while it sleeps.
 */
uint64_t
buf_reserve_sequence(
	struct buf_reserve *reserve);
void
buf_reserve_sleep(
	struct buf_reserve *reserve,
	uint64_t observed,
	uint64_t deadline);
void
buf_reserve_wake(
	struct buf_reserve *reserve);

/* What a volume that goes away leaves in a disk's dirty lines, in bytes. */
struct buf_left {
	/* Not tried, as the writes ended early. */
	uint64_t untried;
	/* Why they ended early: 0 when they did not, or BUF_LEFT_TIME or BUF_LEFT_GONE. */
	int ended;
	/* The requests that failed. */
	unsigned failed;
	/* Set when a want of memory alone kept lines from being written. */
	int no_memory;
	/* The errno of the flush after the last writes, or 0. */
	int flush_error;
	/* Given up: files' content, the volume's own blocks, and blocks a journal had pinned. */
	uint64_t content;
	uint64_t metadata;
	uint64_t journal;
};

/* The failing writes had taken all their time; the disk takes no writes at all. */
#define BUF_LEFT_TIME	1
#define BUF_LEFT_GONE	2

/* What the failing writes of a volume that goes away may take together. */
#define BUF_LAST_WRITE_MS	60000U

/* Zero-initialize before first use. Pins common cache lines, never their busy state. */
#define BUF_VIEW_MAX_LINES 17U
struct buf_view {
	struct disk *disk;
	struct buf *lines[BUF_VIEW_MAX_LINES];
	uint64_t generations[BUF_VIEW_MAX_LINES];
	unsigned count;
	unsigned valid;
};

int buf_read_view(struct disk *, uint64_t, uint32_t, void *, struct buf_view *);
int buf_view_matches(const struct buf_view *);
void buf_view_release(struct buf_view *);

int
buf_init(void);

/*
 * Starts the thread that writes out aged dirty buffers of write-cached
 * disks; later calls do nothing.
 */
int
buf_flusher_start(void);

/*
 * Writes into the cache and pins the lines: they stay dirty and nothing
 * writes them to the disk until buf_unpin() releases them.  For a journal,
 * whose blocks may reach their home only after the journal holds them.
 * The pin is a nonzero tag, the journal's transaction; a line pinned by an
 * earlier transaction takes the new tag.
 */
int
buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin);

/*
 * Releases the pins buf_write_pinned() set on a range with the same tag;
 * those lines are then ordinary dirty lines.  A line a later transaction
 * pinned again keeps its pin; *kept, when given, is raised by the number of
 * such lines, so that the journal knows the cache will not write the
 * range's home until that transaction commits.
 */
int
buf_unpin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	uint64_t pin,
	unsigned *kept);

/*
 * Writes the dirty lines of a range back to the disk, leaving a line a
 * journal pins alone; the device is not flushed.
 */
int
buf_writeback_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count);

/*
 * Writes the dirty lines of a range that the cache holds back to the disk,
 * without bringing a missing line in and without flushing the device.  A
 * line a journal pins keeps its journaled blocks for the commit, while the
 * blocks of the range that ordinary writes left in it are written beneath
 * the cache.  For a file's sync, which writes its own blocks and no others
 * (BUG-307).
 */
int
buf_writeback_cached(
	struct disk *disk,
	uint64_t block,
	uint32_t count);

/*
 * Reports whether the cache holds a dirty line, written back or not yet,
 * over any block of a range: 1 when it does, 0 when the disk's copy of the
 * whole range is the newest one, and -errno for a range the disk does not
 * have.
 */
int
buf_range_dirty(
	struct disk *disk,
	uint64_t block,
	uint32_t count);

/*
 * Writes, beneath the cache, the blocks of a disk's dirty lines that
 * ordinary writes left and the disk does not have yet, and no other block
 * of those lines: a line a journal pins keeps its journaled blocks back for
 * the journal's commit, while its ordinary data reaches the disk now
 * (ws073-p053, BUG-163).  Does not flush the device.
 */
int
buf_write_unjournaled(
	struct disk *disk);

/*
 * Brings the cache's lines of a range in line with the disk before a
 * transfer that bypasses the cache: writes the dirty ones back and, with
 * invalidate, leaves every line of the range to be read again (EBUSY when
 * a journal still pins one).  Does not flush the device.
 */
int
buf_direct_prepare(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	int invalidate);

/*
 * Does the same with invalidate, and tells in *pinned whether an EBUSY is
 * that of a line a journal pins (1) or the device's own (0).
 */
int
buf_direct_drop(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	int *pinned);

/*
 * Readies a range of at most BUF_DIRECT_LINES lines for a write past the
 * cache and holds it until buf_direct_end(): the lines the cache holds are
 * written and dropped as buf_direct_prepare() does, and stay owned, and a
 * line of the range that is not there cannot be brought in meanwhile, so
 * that no copy of the old bytes can be made and written back over the new
 * ones.  EBUSY when a journal pins a line, with nothing held.
 */
int
buf_direct_begin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct buf_direct *direct);

/* Lets the lines of a write past the cache go, after it wrote. */
void
buf_direct_end(
	struct buf_direct *direct);

/*
 * Registers a function the flusher calls on every interval, before it
 * writes aged buffers; NULL removes it.  One slot per argument.
 */
int
buf_flusher_hook(
	void (*hook)(void *),
	void *argument,
	int add);
int
buf_read(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data);
int
buf_write(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data);
int
buf_get(
	struct disk *disk,
	uint64_t block,
	struct buf **result);
void
buf_release(
	struct buf *buffer);
void
buf_mark_dirty(
	struct buf *buffer);
int buf_writeback_context(struct buf *buffer, const struct io_context *context);
int buf_write_context(struct disk *disk, uint64_t block, uint32_t count, const void *data, const struct io_context *context);

int
buf_writeback(
	struct buf *buffer);
int
buf_sync(
	struct disk *disk);
/*
 * Writes a disk's dirty lines one at a time, for a volume that will write
 * nothing later.  A line that fails ends nothing, but once the failures have
 * taken limit_ms together, or the disk refuses every write, no request is
 * begun any more: only the one under way then goes past the limit.  Blocks a
 * journal pinned are left.  Flushes the disk's cache when anything was
 * written and the writes did not end early.  Nothing is asked of a disk that
 * takes no I/O any more (its medium lost, or it is not live), and what waits
 * there counts as untried.
 */
void buf_write_left(struct disk *disk, uint64_t limit_ms, struct buf_left *left);
/*
 * Gives up what a disk's dirty lines still have to write; those blocks are
 * read from the disk again.  A line shared with a neighbouring partition
 * keeps the neighbour's blocks.  Waits for the writes under way and begins
 * none.  Takes the record buf_write_left() filled in: a disk whose last writes
 * or flush failed is not read either.  The lines of a disk that takes no I/O
 * any more are given up too, and nothing of it is read.
 */
int buf_discard_dirty(struct disk *disk, struct buf_left *left);
/*
 * Gives up what the blocks of a range have still to write and drops their
 * cache lines, without writing and without waiting.  A block at an edge of
 * the range that a neighbour's line shares stays in that line's cache with the
 * neighbour's blocks, which are written later; the range's blocks are read
 * from the disk again.  A line of the range's blocks alone, a clean one and
 * one a journal pinned are dropped.  A line in use is left as it is, the rest
 * of the range goes on, and EBUSY is reported.  When the read of an edge line
 * fails it is recorded in left, and later calls given the same record read
 * the disk no more.  A disk whose medium is gone or that is not live answers
 * an error and keeps everything.  The caller uses one record for all its
 * calls and zeroes it before the first.
 */
int buf_discard_range(struct disk *disk, uint64_t block, uint32_t count, struct buf_left *left);
/* Counts the dirty lines of a disk's range, those a journal holds too. */
uint64_t buf_dirty_lines(struct disk *disk);
/* Takes the count of the blocks a removed medium lost, once for a disk. */
uint64_t buf_take_lost_lines(struct disk *disk);
/*
 * One pass of buf_sync() and of buf_write_unjournaled() as a step of a
 * sync that counts what keeps failing (see struct disk_tries).
 */
int buf_sync_counted(struct disk *disk, struct disk_tries *tries);
int buf_write_unjournaled_counted(struct disk *disk, struct disk_tries *tries);
int
buf_invalidate(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	unsigned flags);
int
buf_invalidate_disk(
	struct disk *disk,
	unsigned flags);
/* Retirement-only: caller excludes external users of the revoked physical disk.
 * Never submits writeback; referenced/in-flight buffers remain owned on EBUSY. */
int buf_discard_media(struct disk *disk);

/*
 * Read-ahead of raw block devices.
 *
 * observe records a completed read of an open block device (owner is the
 * open description) and reads ahead of a sequential reader; forget drops
 * the owner's stream when it closes.  stop keeps read-ahead off a disk's
 * physical device until the matching resume; with wait it sleeps until the
 * read-ahead running there has ended, otherwise it reports EBUSY while
 * some does.
 */
void buf_readahead_observe(const void *owner, struct disk *disk, uint64_t block, uint32_t count);
void buf_readahead_forget(const void *owner);
uint32_t buf_prefetch(struct disk *disk, uint64_t block, uint32_t count);
int buf_write_delayed(struct disk *disk, uint64_t block, uint32_t count, const void *data);
uint64_t buf_prefetch_window(void);
int buf_readahead_stop(struct disk *disk, int wait);
void buf_readahead_resume(struct disk *disk);
size_t
buf_reclaim(
	size_t target_bytes,
	unsigned flags);
void
buf_get_stats(
	struct bufcache_stats *stats);
int
buf_set_max_bytes(
	uint64_t value);
void
buf_reset(void);

#endif

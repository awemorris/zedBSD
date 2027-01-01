/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The buffer cache.
 *
 * Every cached line covers one page or one block, whichever is larger,
 * of a leaf disk.  Buffer headers live in page-sized slabs and the data
 * in page-aligned physical memory, both accounted against a hard byte
 * cap that reclaim keeps by evicting clean buffers from the LRU tail
 * and writing back dirty ones.  Writes go through to the disk before
 * they return.
 *
 * A dirty line records whose bytes wait in each of its blocks: a file's
 * content (struct io_context's content_owner), or anything else, which is
 * metadata.  A line whose write fails with EIO or EFBIG is written again
 * one kind at a time, so that which of them cannot be written is known,
 * and only a block that failed when it was written by itself is ever given
 * up; the others are written, the same owner's too.  Content that three
 * syncs could not write is given up and reported with its owner's number,
 * and the sync still writes the rest and flushes.  Metadata that three
 * syncs could not write marks the sync's tries used up, for the file
 * system to judge.
 *
 * A sync makes one pass over a disk's dirty lines and goes past the ones
 * that fail.  The lines that fail may take BUF_SYNC_FAILING_MS of a sync
 * in all its steps.  A pass that ends for that with lines left dirty says
 * so.  The next pass goes on where a pass ended early, for time or for an
 * error that says nothing of the bytes, after trying first the line of
 * metadata the last one failed at.  A sync of a partition judges only its
 * own blocks of a line it shares with its neighbour.
 *
 * A volume that will write nothing later has its own two steps: its dirty
 * lines are written one at a time, going past the ones that fail, until the
 * failures have taken their time or the disk refuses every write
 * (buf_write_left()), and what is still dirty is then given up
 * (buf_discard_dirty()).
 *
 * A journal may set lines of its disk aside (buf_reserve_open()), so that
 * its metadata goes on when memory is refused.  A thread that entered the
 * reserve takes one only then; the line is an ordinary line of the disk in
 * the same hash, so a block still has one copy.  It is never taken over or
 * reclaimed, and it goes back to the reserve as soon as only the cache holds
 * it and it is clean, unpinned and not being written.  No view keeps it.
 */

#include "kern/backing-claim.h"
#include "kern/buf.h"
#include "kern/buf-unjournaled.h"
#include "kern/buf-slab.h"
#include "kern/buf-readahead.h"
#include "kern/kmem.h"
#include "kern/io-stats.h"
#include "kern/io-pool.h"
#include "kern/disk.h"
#include "kern/page.h"
#include "kern/cache-memory.h"
#include "kern/clock.h"
#include "kern/klog.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include "kern/vm-lock.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-phys.h"
#include <uapi/errno.h>
#include <kern/kcrt.h>
#include <hal/hal.h>

/*
 * The hash table's size: 2^16 buckets.  The cache holds an eighth of memory
 * in page-sized lines (16384 lines for 512 MiB, 65536 for 2 GiB), and a lookup
 * walks one chain under the cache lock on every cached read and file fault,
 * so the chains must stay short (BUG-033).  A kernel for a machine of a
 * few MiB caches a few hundred lines, which 2^10 buckets keep as short.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define BUF_HASH_BITS		10U
#else
#define BUF_HASH_BITS		16U
#endif
#define BUF_HASH_BUCKETS	(1U << BUF_HASH_BITS)
#define BUF_MIN_BYTES		(1024U * 1024U)
#define BUF_SLAB_BYTES		KERN_PAGE_SIZE
#define BUF_RUN_LINES		(KERN_IO_BATCH_MAX / KERN_PAGE_SIZE)

/*
 * The longest run, in page-sized lines, sent as one physical page list to a
 * disk whose driver moves pages itself (DISK_PAGE_VECTOR): 1 MiB.  Dirty
 * lines written back together (a cluster) are bounded the same way.
 */
#define BUF_RUN_PAGE_LINES	256U

/*
 * Delayed writes of write-cached disks.
 *
 * A write to a DISK_WRITE_CACHED disk only dirties its buffers.  The
 * flusher wakes every BUF_FLUSH_INTERVAL ticks and writes each buffer that
 * has been dirty for BUF_FLUSH_AGE ticks, oldest first, then flushes the
 * devices it wrote to (at most BUF_FLUSH_LEAVES of them, and at most
 * BUF_FLUSH_PASS_MAX buffers a pass).  A line whose write fails goes to the
 * end of the dirty list, as though dirtied then, and the pass goes on.  A
 * short-lived file is usually gone before then.
 *
 * Dirty memory is bounded by a 1/BUF_DIRTY_SHARE part of the cache, so it
 * never fills a small cache, and by BUF_DIRTY_SMALL as well for a write to a
 * disk that writes one line at a time (no page lists), so that such a disk
 * is not left with more to write at a sync than before.  Past half of the
 * bound the read-ahead workers
 * also write the oldest dirty lines back while they have no read to do,
 * down to a quarter of the bound; past the bound a writer first writes some
 * back itself, and only when it can write none goes through at once, so
 * dirty memory stays bounded however fast a writer is.  A writer helps only
 * with its own device; the workers skip a device read-ahead is stopped on
 * and lines whose last write failed (the flusher retries those), and leave
 * the device flush to the flusher.  Write-back sends the adjacent dirty
 * lines of a line along with it, as one page list, gathered at most
 * BUF_GATHER_HOLD at a time under the cache lock, and looks at
 * BUF_WRITEBACK_SCAN lines from the oldest for one to start at.  The flusher
 * goes over at most BUF_DIRTY_HOLD lines of a disk it leaves at a time under
 * the dirty list's lock, which holds interrupts off.
 */
#define BUF_FLUSH_INTERVAL	kern_ms_to_ticks(1000U)
#define BUF_FLUSH_AGE		kern_ms_to_ticks(2000U)
#define BUF_DIRTY_SHARE		4U
#define BUF_DIRTY_SMALL		(UINT64_C(32) * 1024U * 1024U)
#define BUF_WRITEBACK_SCAN	1024U
#define BUF_GATHER_HOLD		64U
#define BUF_DIRTY_HOLD		256U

/* The lines of the largest block of a volume, and one more for a block that begins inside a line. */
#define BUF_PINNED_LINES	17U
#define BUF_FLUSH_LEAVES	8U
#define BUF_FLUSH_PASS_MAX	65536U

/*
 * The time the failing lines may take of one sync, in all its steps, or of
 * one pass of the flusher before a disk that fails again is left for it.
 */
#define BUF_SYNC_FAILING_MS	10000U

/*
 * How many lines one eviction for reclaim looks at, from the LRU tail,
 * before it gives up.  The walk holds the cache lock with interrupts off,
 * and a cache whose lines are all dirty or in use has none to give: a walk
 * over all of them on every refused allocation keeps every processor on
 * the lock.  The lines it passes go to the head, so the next eviction
 * looks at the ones after them.
 */
#define BUF_EVICT_SCAN		256U

/*
 * The lines that fail with nothing written before the last writes of a volume
 * ask the disk whether it takes reads at all.
 */
#define LAST_WRITE_PROBE_LINES	8U

/* The number of functions the flusher can call each interval. */
#define BUF_FLUSHER_HOOKS	8U

#ifndef CONFIG_BUF_CACHE_KIB
#define CONFIG_BUF_CACHE_KIB 0
#endif

/*
 * Read-ahead of raw block devices.
 *
 * A sequential reader of an open block device gets up to
 * BUF_READAHEAD_BYTES past its last read (an eighth of the cache at most),
 * and a file system may ask for BUF_FS_READAHEAD_BYTES of its own blocks
 * past its reader (buf_prefetch()),
 * read by BUF_READAHEAD_WORKERS threads, one run of BUF_READAHEAD_RUN_LINES lines
 * a job, so that the device reads the next runs while the reader copies.
 * BUF_READAHEAD_QUEUE jobs wait at most, BUF_READAHEAD_STREAMS readers are
 * followed at once, and a log line sums up every BUF_READAHEAD_LOG_EVERY
 * jobs.
 */
#define BUF_READAHEAD_BYTES	(2U * 1024U * 1024U)
#define BUF_FS_READAHEAD_BYTES	(4U * 1024U * 1024U)
#define BUF_READAHEAD_WORKERS	4U
#define BUF_READAHEAD_QUEUE	32U
#define BUF_READAHEAD_STREAMS	8U
#define BUF_READAHEAD_LOG_EVERY	1024U
#define BUF_READAHEAD_RUN_LINES	64U
#define BUF_READAHEAD_RUN_BYTES	((uint64_t)BUF_READAHEAD_RUN_LINES * KERN_PAGE_SIZE)
#define BUF_READAHEAD_SPLIT_MAX	(BUF_READAHEAD_BYTES / BUF_READAHEAD_RUN_BYTES + 1U)

/* How many lines from the LRU tail a miss in a full cache looks at to take one over. */
#define BUF_RECYCLE_LOOK	8U

/*
 * How many times a line the caller needs now, refused memory even past the
 * cap, makes memory and looks again before the refusal is reported.  Each
 * time frees idle clean lines, writes back a dirty line of the disk, or
 * waits for the page-out worker at most its short wait, so that the bound
 * is about two seconds of waiting.
 */
#define BUF_NEEDED_RELIEF_TRIES	200U

/*
 * One page of buffer headers.
 *
 * The record comes first, so the slab index (kern/buf-slab.h) and the slab
 * name the same address.  The page lives while a header in it is in use,
 * or while the index keeps it as a spare empty slab.
 */
struct buf_slab {
	struct buf_slab_record record;
	struct kern_pmem memory;
};

/*
 * The bookkeeping of one long run sent as a page list.
 *
 * It is too large for the kernel stack of every port, so one is taken from
 * the heap for each such run and given back when the run ends.
 */
struct buf_run_scratch {
	struct buf *lines[BUF_RUN_PAGE_LINES];
	uint64_t generations[BUF_RUN_PAGE_LINES];
	uint64_t pages[BUF_RUN_PAGE_LINES];
};

/*
 * Dirty lines written back together: the slots hold the lines before the
 * first one taken (from the middle down), it, and the lines after it, so
 * that the taken run is contiguous in the slots; lines points at its first
 * line, own at the line the caller owns.  Taken from the heap for each
 * cluster, too large for every port's kernel stack.
 */
struct buf_cluster {
	struct buf *slots[2U * BUF_RUN_PAGE_LINES - 1U];
	uint64_t generations[BUF_RUN_PAGE_LINES];
	uint64_t pages[BUF_RUN_PAGE_LINES];
	struct buf **lines;
	unsigned count;
	unsigned own;
};

/*
 * The lines a journal set aside of one leaf disk (buf_reserve_open()).
 *
 * Each line is a header and a page of kernel memory.  A line is on the free
 * list of its share, linked by b_hash_next, or in the cache; busy counts the
 * lines of a share that are away.  Once closing, the last line to return
 * frees them all and the reserve.  The cache lock guards everything but the
 * disk, which does not change.
 */
struct buf_reserve {
	struct disk *disk;
	struct buf *free[BUF_RESERVE_SHARES];
	unsigned busy[BUF_RESERVE_SHARES];
	unsigned closing;
	/* Waiters for a line to return; guarded by the cache lock. */
	struct wait_queue returned;
};

/*
 * What one pass of a sync carries from line to line: the leaf disk, the
 * sync's tries (NULL for a plain sync), the time its failed lines took
 * (in tries, or in alone_failing without them), the block after the first
 * line of metadata that failed (0: none), the first failure to report,
 * whether each line is written by itself, and the blocks of the disk
 * synced, which a shared line holds more than.
 */
struct buf_pass {
	struct disk *leaf;
	struct disk_tries *tries;
	uint64_t *failing;
	uint64_t alone_failing;
	uint64_t suspect;
	uint64_t start;
	uint64_t end;
	int first_error;
	int alone;
};

/* The state of the last writes of a volume that goes away. */
struct last_writes {
	struct disk *disk;
	/* The ticks the failed requests took, and how many they may take. */
	uint64_t failing;
	uint64_t limit;
	unsigned failed;
	/* The lines that failed since the start, and whether any write succeeded. */
	unsigned failed_lines;
	int written;
	/* The lines whose last try found no memory. */
	unsigned short_lines;
	/* Why nothing more is begun: 0, BUF_LEFT_TIME or BUF_LEFT_GONE. */
	int ended;
};

/*
 * One reader followed by read-ahead: the open description it reads through
 * (owner, NULL for a free entry), the disk it opened and that disk's
 * physical device, its stream, and when it last read (for reuse).
 */
struct buf_readahead_entry {
	const void *owner;
	struct disk *disk;
	struct disk *leaf;
	struct buf_readahead_stream stream;
	uint64_t used;
};

/*
 * One run to read ahead: count blocks at block of the disk an owner opened,
 * proposed by the owner's stream in a generation.  The job holds a
 * reference to the disk.
 */
struct buf_readahead_job {
	const void *owner;
	struct disk *disk;
	struct disk *leaf;
	uint64_t block;
	uint32_t count;
	uint64_t generation;
	uint64_t queued_ns;
};

/*
 * One read-ahead thread: its run bookkeeping, and the physical device of
 * the job it holds (NULL while it waits for one).
 */
struct buf_readahead_worker {
	struct thread *thread;
	struct buf_run_scratch *scratch;
	struct disk *running;
};

/* XXX: これはincludeに置き換えできるかも？. */
struct thread;

/*
 * XXX: 説明を入れる。
 */
static struct spinlock cache_lock;

/* The writes past the cache under way, and the threads they keep from a line (both under cache_lock). */
static struct buf_direct *direct_writes;
static struct wait_queue direct_ended;

/*
 * XXX: 説明を入れる。
 */
static struct spinlock dirty_index_lock;

/*
 * XXX: 説明を入れる。
 */
static struct buf *dirty_head;

/*
 * XXX: 説明を入れる。
 */
static struct buf *dirty_tail;

/*
 * The flusher's walk over the dirty list (dirty_requeue_failed()): the next
 * line it goes to and the last one, or NULL for both when none is under way.
 * It lets dirty_index_lock go between its steps, so a line that leaves its
 * place in the list meanwhile moves them (dirty_walk_leave()).
 * dirty_index_lock guards both; the flusher is the only walker.
 */
static struct buf *dirty_walk_next;
static struct buf *dirty_walk_last;

/*
 * XXX: 説明を入れる。
 */
static struct mutex cache_control;

/*
 * Keeps another allocator from consuming space reclaimed for an admission.
 * Held only across component accounting and clean eviction, never backend I/O,
 * shared-cache reclaim, or physical allocation. Resize has its own control lock.
 */
static struct mutex cache_admission;

/*
 * XXX: 説明を入れる。
 */
static struct buf *cache_hash[BUF_HASH_BUCKETS];

/*
 * XXX: 説明を入れる。
 */
static struct buf *lru_head;

/*
 * XXX: 説明を入れる。
 */
static struct buf *lru_tail;

/*
 * The header slabs that have a free slot.
 *
 * Changed only under cache_lock.  A full slab is on no list; its headers
 * lead back to it.  Zero is an index with no slab.
 */
static struct buf_slab_index slab_index;

/*
 * XXX: 説明を入れる。
 */
static uint64_t cache_max_bytes;

/*
 * XXX: 説明を入れる。
 */
static uint64_t cache_current_bytes;

/*
 * XXX: 説明を入れる。
 */
static uint64_t cache_reserved_bytes;

/*
 * XXX: 説明を入れる。
 */
static uint64_t cache_data_bytes;

/*
 * XXX: 説明を入れる。
 */
static uint64_t cache_metadata_bytes;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t cache_dirty_bytes;

/*
 * The bound of dirty memory, a 1/BUF_DIRTY_SHARE part of the cache's cap;
 * written under cache_lock with the cap, read atomically.
 */
static volatile uint64_t dirty_limit_bytes;

/*
 * The flusher's thread.
 *
 * It is made by the first buf_flusher_start() and runs until the machine
 * stops; NULL until then.
 */
static struct thread *flusher_thread;

/*
 * Whether a caller has claimed the making of the flusher.
 *
 * The first buf_flusher_start() sets it and makes the thread; it is cleared
 * again only when the thread could not be made, so that a later call tries.
 */
static atomic_uint_t flusher_started;

/*
 * Serializes the hook registry against the flusher's calls.
 *
 * The flusher holds it while it calls the hooks, so a hook removed under
 * it has made its last call.  Hooks take filesystem locks, so it ranks
 * below them.
 */
static struct mutex flusher_hooks_lock;

/* Whether flusher_hooks_lock has been initialized; set once, never cleared. */
static atomic_uint_t flusher_hooks_ready;

/*
 * The functions the flusher calls each interval before it writes aged
 * buffers, and the argument each is called with.
 *
 * A slot is empty when its function is NULL.  Both arrays change only
 * under flusher_hooks_lock; a filesystem fills a slot while its journal
 * is in service and empties it before the journal goes.
 */
static void (*flusher_hooks[BUF_FLUSHER_HOOKS])(void *);
static void *flusher_hook_arguments[BUF_FLUSHER_HOOKS];

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_buffers;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_hits;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_misses;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_read_bios;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_write_bios;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_evictions;

#ifndef KERN_TEST_CHECKPOINTS
/* Whether an empty reserve share was logged: once for the life of the system. */
static atomic_uint_t reserve_exhausted;
#endif

/* Counts hard-cap admission and physical allocation failures independently. */
static volatile uint64_t stat_capacity_failures;
static volatile uint64_t stat_physical_failures;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_waits;

/*
 * XXX: 説明を入れる。
 */
static volatile uint64_t stat_writeback_errors;

/*
 * XXX: 説明を入れる。
 */
static unsigned cache_initialized;

/*
 * Guards the read-ahead streams, the job queue, the workers' running
 * devices and every disk's d_readahead_stops.  Nothing else is taken under
 * it, and it is never taken under the disk registry's lock.
 */
static struct spinlock readahead_lock;

/* The workers sleep here for a job; readahead_lock. */
static struct wait_queue readahead_work;

/* A stopper sleeps here for a worker to finish its job; readahead_lock. */
static struct wait_queue readahead_changed;

/* The readers followed; readahead_lock. */
static struct buf_readahead_entry readahead_streams[BUF_READAHEAD_STREAMS];

/* Counts reads, to find the entry used longest ago; readahead_lock. */
static uint64_t readahead_clock;

/* The jobs waiting, a ring from readahead_queue_head; readahead_lock. */
static struct buf_readahead_job readahead_queue[BUF_READAHEAD_QUEUE];
static unsigned readahead_queue_head;
static unsigned readahead_queue_count;

/* The workers; the first readahead_ready of them run.  readahead_lock. */
static struct buf_readahead_worker readahead_workers[BUF_READAHEAD_WORKERS];
static unsigned readahead_ready;

/* Whether a reader has claimed the making of the workers; set once. */
static atomic_uint_t readahead_started;

/*
 * The page a read-ahead run reads the blocks of lines already in the cache
 * into, so that a few cached lines do not cut the run into small commands.
 * What lands there is never read.  Made with the workers, before any job;
 * readahead_bucket_ready says it is there, and it is never freed.
 */
static struct kern_pmem readahead_bucket;
static unsigned readahead_bucket_ready;

/*
 * Whether the workers are asked to write the oldest dirty lines back, and
 * whether a thread is gathering a cluster (others wait on
 * readahead_changed, so that two do not split one run); readahead_lock.
 */
static volatile unsigned writeback_wanted;
static unsigned cluster_picking;

/* The devices the workers wrote to since the flusher's last interval, referenced; readahead_lock. */
static struct disk *writeback_unflushed[BUF_FLUSH_LEAVES];
static unsigned writeback_unflushed_count;

/*
 * What read-ahead did, for its log line: jobs queued and finished, bytes
 * read, and jobs that read nothing because the queue was full, read-ahead
 * was stopped, the stream had moved on, the first line was already there,
 * the disk refused cached access, or the device failed.
 */
static volatile uint64_t readahead_queued;
static volatile uint64_t readahead_finished;
static volatile uint64_t readahead_read_bytes;
static volatile uint64_t readahead_full;
static volatile uint64_t readahead_stopped;
static volatile uint64_t readahead_stale;
static volatile uint64_t readahead_present;
static volatile uint64_t readahead_refused;
static volatile uint64_t readahead_errors;

/*
 * Why jobs read nothing: the run's shape, no memory for a line, a line in
 * use, a line already there (counted by the run path that gave up).
 */
static volatile uint64_t readahead_skip_geometry;
static volatile uint64_t readahead_skip_memory;
static volatile uint64_t readahead_skip_busy;
static volatile uint64_t readahead_skip_hit;

/*
 * Where a prefetch's time goes, in nanoseconds since the last log line:
 * taking and allocating its lines, and the device transfer.
 */
static uint64_t readahead_prepare_ns;
static uint64_t readahead_transfer_ns;

/*
 * How long jobs waited in the queue and ran, in nanoseconds, summed and at
 * most, over the jobs since the last log line; readahead_lock.
 */
static uint64_t readahead_wait_ns;
static uint64_t readahead_wait_max_ns;
static uint64_t readahead_run_ns;
static uint64_t readahead_run_max_ns;

/* XXX: これはincludeで解決するかも？. */
struct thread *thread_current(void);

/*
 * Shared cache budget entry points.
 *
 * Standalone host tests link buf.c without cache.c.  Declaring these weak
 * lets those builds link without stubs; a null pointer means the shared
 * budget or that individual operation is absent and its step is skipped.
 */
extern int cache_memory_reserve(enum cache_memory_kind, size_t, int) __attribute__((weak));
extern void cache_memory_commit(enum cache_memory_kind, size_t) __attribute__((weak));
extern void cache_memory_cancel(enum cache_memory_kind, size_t) __attribute__((weak));
extern void cache_memory_release(enum cache_memory_kind, size_t) __attribute__((weak));
extern size_t cache_memory_reclaim(size_t) __attribute__((weak));
extern int cache_memory_above_floor(size_t) __attribute__((weak));

/*
 * Forward declaration
 */
static unsigned buf_hash_key(const struct disk *disk, uint64_t block);
static size_t slab_header_size(void);
static struct buf * slab_slot(struct buf_slab *slab, unsigned slot);
static void lru_remove_locked(struct buf *buffer);
static void lru_add_locked(struct buf *buffer);
static void hash_remove_locked(struct buf *buffer);
static struct buf * hash_find_locked(struct disk *disk, uint64_t block);
static void stat_add(volatile uint64_t *counter, uint64_t value);
static void flusher(void *argument);
static struct buf *oldest_aged(uint64_t cutoff, struct disk *const *skipped, unsigned count);
static int flush_aged(uint64_t cutoff);
static int writes_delayed(const struct disk *disk, const struct io_context *context, int raw);
static int write_range(struct disk *disk, uint64_t block, uint32_t count, const void *data, const struct io_context *context, int raw);
static int writeback_line(struct buf *buffer, const struct io_context *context, int delayed);
static int writeback_line_whole(struct buf *buffer, const struct io_context *drain, int delayed);
static int writeback_line_runs(struct buf *buffer, const struct io_context *drain);
static int write_lines(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
static void flusher_hooks_init(void);
static int reserve_bytes(size_t size, int metadata, int needed);
static void cancel_reservation(size_t size, int metadata);
static void commit_reservation(size_t size, int metadata);
static int alloc_pmem(size_t size, struct kern_pmem *memory, int metadata, int needed);
static int slab_grow(int needed);
static struct buf * alloc_metadata(int needed);
static void free_metadata(struct buf *buffer);
static void free_buffer(struct buf *buffer);
static struct buf *reserve_take(const struct disk *disk);
static void reserve_broken(const struct disk *disk);
static void reserve_give_back(struct buf *buffer);
static void reserve_destroy(struct buf_reserve *reserve);
static int reserve_return_locked(struct buf *buffer);
static int reserve_idle(struct buf *buffer);
static void put_reference_locked(struct buf *buffer, struct buf **returned);
static void release_returned(struct buf *returned);
static int direct_prepare(struct disk *disk, uint64_t block, uint32_t count, int invalidate, int *pinned);
static int busy_acquire(struct buf *buffer);
static void drop_caller_reference(struct buf *buffer);
static int pinned_lines_hold(struct disk *disk, uint64_t block, uint32_t count, struct buf **lines, unsigned *held);
static int read_buffer(struct buf *buffer);
static int read_skipped(struct buf *buffer, uint64_t offset, uint64_t count);
static int acquire_line(struct disk *disk, uint64_t block, int read_data, struct buf **result);
static int reference_line(struct disk *disk, uint64_t block, int needed, struct buf **result);
static int direct_claims_locked(const struct disk *disk, uint64_t block);
static int direct_wait_locked(unsigned long *irq);
static void relieve_needed_line(struct disk *disk, size_t line_bytes, unsigned *relief, int *writeback_failed);
static struct buf *relief_dirty_reference(struct disk *disk);
static int transfer_run(struct disk *disk, uint64_t block, uint64_t remaining, void *data, int write, uint32_t *transferred, const struct io_context *context);
static int transfer_run_lines(struct disk *disk, uint64_t block, uint64_t remaining, void *data, int write, uint32_t *transferred, const struct io_context *context, struct buf **lines, uint64_t *generations, uint64_t *pages, unsigned limit, int prefetch);
static void run_record(int prefetch, enum io_stat_event event, uint64_t bytes);
static void finish_unread_line(struct buf *buffer);
static void release_run(struct buf **lines, unsigned count, unsigned busy);
static void finish_run_line(struct buf *buffer, uint64_t generation, int write, int error);
static int disk_cache_range(struct disk *disk, struct disk **leaf_out, uint64_t *start_out, uint64_t *end_out);
static int disk_left_range(struct disk *disk, struct disk **leaf_out, uint64_t *start_out, uint64_t *end_out);
static uint64_t count_dirty_lines(struct disk *leaf, uint64_t start, uint64_t end);
static int evict_one(unsigned flags, size_t *freed);
static int evict_take_locked(struct buf *buffer, unsigned flags, int range);
static size_t evict_finish(struct buf *buffer);
static int drop_range(struct disk *leaf, uint64_t start, uint64_t end, unsigned flags);
static int drop_lines(struct disk *leaf, uint64_t start, uint64_t end, unsigned flags, unsigned *dropped);
static int drop_buckets(struct disk *leaf, uint64_t start, uint64_t end, unsigned flags, unsigned *dropped);
static int idle_take_locked(struct buf *buffer);
static int line_waits(struct buf *buffer);
static int discard_line(struct disk *leaf, uint64_t line_start, uint64_t start, uint64_t end, struct buf_left *left);
static int writeback_one_reclaimable(void);
static void dirty_link(struct buf *buffer);
static void mark_dirty(struct buf *buffer, uint64_t offset, uint64_t count, int pinned, uint64_t owner);
static uint64_t context_owner(const struct io_context *context);
static uint32_t line_content(const struct buf *buffer);
static void origin_note_locked(struct buf *buffer, uint64_t offset, uint64_t count, uint64_t owner);
static void origin_clear_locked(struct buf *buffer);
static void line_clean_locked(struct buf *buffer, unsigned flags);
static struct buf *unjournaled_reference(struct disk *disk, uint64_t start, uint64_t end, uint64_t after);
static int unjournaled_write_line(struct buf *buffer, uint64_t start, uint64_t end);
static unsigned line_kind(const struct buf *buffer, uint32_t block);
static void line_leave_claimed(struct buf *buffer, const struct backing_claim *writer);
static int line_claimed(const struct buf *buffer, uint32_t block);
static int line_write_run(struct buf *buffer, uint32_t first, uint32_t run);
static int line_write_blocks(struct buf *buffer, uint32_t record, uint64_t until, uint32_t *bad, struct last_writes *last);
static int line_write_range(struct buf *buffer, uint64_t start, uint64_t end);
static uint64_t failing_until(uint64_t failing, uint64_t began);
static void line_lose(struct buf *buffer, struct disk_tries *tries, uint32_t lost, int error);
static void line_read_left(struct buf *buffer, uint32_t left);
static uint32_t line_range_bits(const struct buf *buffer, uint64_t start, uint64_t end);
static int line_failed(struct buf *buffer, struct disk *leaf, struct disk_tries *tries, uint32_t failed, uint32_t own, uint64_t until);
static struct buf *dirty_next(struct disk *leaf, uint64_t after, uint64_t end, int pinned);
static void last_failed(struct last_writes *last, uint64_t began, int error);
static void last_probe(struct last_writes *last);
static int busy_try(struct buf *buffer);
static uint32_t line_left(const struct buf *buffer, uint64_t start, uint64_t end);
static int line_write_left(struct buf *buffer, uint64_t start, uint64_t end, struct last_writes *last, int retry);
static void write_left_pass(struct disk *leaf, uint64_t start, uint64_t end, int failed, int leap, struct last_writes *last);
static void line_discard(struct buf *buffer, uint64_t start, uint64_t end, int readable, struct buf_left *left);
static uint64_t blocks_in(uint32_t bits);
static int pass_line(struct buf_pass *pass, struct buf *buffer);
static void dirty_clear(struct buf *buffer);
static void dirty_requeue(struct buf *buffer);
static void dirty_requeue_failed(struct disk *const *skipped, unsigned count);
static void dirty_requeue_locked(struct buf *buffer);
static void dirty_walk_leave(struct buf *buffer);
static void dirty_unlink_locked(struct buf *buffer);
static struct buf *dirty_reference(struct disk *disk, uint64_t start, uint64_t end, int reclaim);
static int dirty_index_before(const struct buf *left, const struct buf *right);
static unsigned dirty_index_height(const struct buf *buffer);
static void dirty_index_update(struct buf *buffer);
static struct buf *dirty_index_rotate_left(struct buf *buffer);
static struct buf *dirty_index_rotate_right(struct buf *buffer);
static struct buf *dirty_index_balance(struct buf *buffer);
static struct buf *dirty_index_insert(struct buf *root, struct buf *buffer);
static struct buf *dirty_index_extract_min(struct buf *root, struct buf **minimum);
static struct buf *dirty_index_remove(struct buf *root, struct buf *buffer);
static struct buf *dirty_index_at_or_after(struct disk *disk, uint64_t block);
static struct disk *readahead_leaf(struct disk *disk);
static int readahead_start(void);
static struct buf_readahead_entry *readahead_entry(const void *owner, struct disk *disk, struct disk *leaf);
static struct buf_readahead_entry *readahead_current(const void *owner, uint64_t generation);
static void readahead_worker(void *argument);
static void readahead_run(struct buf_readahead_worker *worker, const struct buf_readahead_job *job);
static int readahead_running(struct disk *leaf);
static uint64_t readahead_now_ns(void);
static void readahead_account(uint64_t *sum, uint64_t value);
static uint32_t copy_cached_lines(struct disk *disk, uint64_t block, uint64_t remaining, uint8_t *out);
static uint32_t write_cached_lines(const struct disk *disk, struct disk *leaf, uint64_t block, uint64_t remaining, const uint8_t *in, uint64_t owner);
static struct buf *recycle_line_locked(struct disk *disk, uint64_t line_block, uint64_t line_blocks, uint64_t line_bytes, int needed);
static uint64_t dirty_limit_for(uint64_t cap);
static int cluster_line_locked(const struct buf *buffer, uint64_t line_blocks);
static int cluster_take(struct buf *buffer, uint64_t line_blocks);
static int cluster_pick_begin(void);
static void cluster_pick_end(void);
static void cluster_gather(struct buf *buffer, struct buf_cluster *cluster, uint64_t line_blocks);
static void cluster_release(struct buf_cluster *cluster);
static int cluster_write(struct buf_cluster *cluster, uint64_t line_blocks, int *sent);
static int writeback_cluster(struct buf *buffer);
static int leaf_takes_pages(const struct disk *disk);
static uint64_t dirty_limit_of(const struct disk *disk);
static struct buf *writeback_oldest(struct disk *leaf, int worker);
static void writeback_flush_note(struct disk *leaf);
static void writeback_flush_noted(void);
static int writeback_oldest_cluster(struct disk *leaf, struct buf_readahead_worker *worker);
static void writeback_assist(const struct disk *disk, struct disk *leaf, const struct io_context *context, int raw);
static void writeback_kick(const struct disk *disk);
static void writeback_background(struct buf_readahead_worker *worker);

/*
 * Initializes the buffer cache with its default byte cap.
 *
 * The cap is the configured size, or an eighth of physical memory,
 * clamped to the built-in minimum and maximum.
 */
int
buf_init(
	void)
{
	uint64_t value;
#if CONFIG_BUF_CACHE_KIB == 0
	uint64_t total;
#endif
	int error;

	/* Initializes only once. */
	if (cache_initialized)
		return 0;

	/* Sets up the spin locks and the flusher's hook registry. */
	spin_init(&cache_lock, LOCK_RANK_BUFCACHE, "buffer cache");
	waitq_init(&direct_ended, "buffer direct write");
	direct_writes = NULL;
	spin_init(&dirty_index_lock, LOCK_RANK_DIRTY_INDEX, "dirty buffer index");
	spin_init(&readahead_lock, LOCK_RANK_DISK, "buffer read-ahead");
	waitq_init(&readahead_work, "buffer read-ahead work");
	waitq_init(&readahead_changed, "buffer read-ahead stop");
	flusher_hooks_init();

	/* Sets up the lock that serializes changes to the cache's size. */
	error = mutex_init(&cache_control, LOCK_RANK_BUFCACHE, "buffer cache control");
	if (error != 0)
		return ENOMEM;

	/* Sets up the lock that serializes admission of new buffers. */
	error = mutex_init(&cache_admission, LOCK_RANK_BUFCACHE, "buffer cache admission");
	if (error != 0)
		return ENOMEM;

	/* Empties the hash table. */
	kern_memset(cache_hash, 0, sizeof(cache_hash));

	/* Sizes the cache. */
#if CONFIG_BUF_CACHE_KIB > 0
	value = (uint64_t)CONFIG_BUF_CACHE_KIB * 1024U;
#else
	total = hal_pmem_get_total_size();
	value = total / 8U;
#endif
	if (value < BUF_MIN_BYTES)
		value = BUF_MIN_BYTES;
	value &= ~(uint64_t)(KERN_PAGE_SIZE - 1U);
	cache_max_bytes = value;
	atomic_u64_store_release(&dirty_limit_bytes, dirty_limit_for(value));

	/* Allocates the first header slab. */
	cache_initialized = 1;
	error = slab_grow(0);
	if (error != 0) {
		cache_initialized = 0;
		return ENOMEM;
	}

	/* Reports the initialized cache. */
	return 0;
}

/*
 * Gets the buffer holding a block, reading it in when necessary.
 *
 * The buffer is returned busy and referenced; buf_release() gives it
 * back.
 */
int
buf_get(
	struct disk *disk,
	uint64_t block,
	struct buf **result)
{
	struct disk *leaf;
	uint64_t mapped;
	int error;

	/* Resolves the block to its leaf disk, then acquires the line. */
	error = disk_resolve_range(disk, block, 1, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Reports why the acquisition failed. */
	error = acquire_line(leaf, mapped, 1, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases a buffer acquired by buf_get().
 *
 * The buffer returns to the LRU when the caller held its last reference.
 */
void
buf_release(
	struct buf *buffer)
{
	unsigned long irq;

	/* Ignores a missing buffer. */
	if (buffer == NULL)
		return;

	/* Clears the busy flag and wakes any waiter. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_busy = 0;
	waitq_wake_all(&buffer->b_waitq);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Drops the reference, making the buffer evictable when it was the last. */
	drop_caller_reference(buffer);
}

/*
 * Marks a buffer's data modified.
 *
 * The dirty generation lets a writeback that raced a later modification
 * leave the buffer dirty.
 */
void
buf_mark_dirty(
	struct buf *buffer)
{
	/* Marks the buffer dirty, leaving its record of unjournaled blocks as it is. */
	mark_dirty(buffer, 0, 0, 0, 0);
}

/*
 * Marks a buffer dirty after a write of count blocks from the line's block
 * offset, and records them in the same step: an ordinary write's blocks as
 * unjournaled, a journal's pinned write's blocks as the journal's
 * and whose bytes they are.  A count of zero leaves the unjournaled record
 * as it is and takes the whole line for metadata.
 */
static void
mark_dirty(
	struct buf *buffer,
	uint64_t offset,
	uint64_t count,
	int pinned,
	uint64_t owner)
{
	unsigned long irq;

	/* Ignores a missing buffer. */
	if (buffer == NULL)
		return;

	/* Records the written blocks and whose bytes they are, under the line's lock. */
	irq = spin_lock_irqsave(&buffer->b_lock);
	if (count != 0) {
		buffer->b_unjournaled = buf_unjournaled_after_write(buffer->b_unjournaled, offset, count, pinned);
		origin_note_locked(buffer, offset, count, owner);
	} else {
		origin_note_locked(buffer, 0, buffer->b_block_count, 0);
	}

	/* Advances the generation, skipping zero, and sets the flags. */
	if (buffer->b_generation == UINT64_MAX)
		buffer->b_flags |= BUF_GENERATION_EXHAUSTED;

	buffer->b_generation++;
	if (buffer->b_generation == 0)
		buffer->b_generation++;

	buffer->b_dirty_generation = buffer->b_generation;

	/* Publishes the new contents and counts the buffer as dirty once. */
	buffer->b_flags |= BUF_VALID;
	if (!(buffer->b_flags & BUF_DIRTY)) {
		buffer->b_flags |= BUF_DIRTY;
		buffer->b_dirty_tick = sched_ticks();
		stat_add(&cache_dirty_bytes, buffer->b_size);
		dirty_link(buffer);
	}

	spin_unlock_irqrestore(&buffer->b_lock, irq);
}

/* Reports the number a write's content is known by, or 0 when it is no file's content. */
static uint64_t
context_owner(
	const struct io_context *context)
{
	/* A write without provenance is metadata. */
	if (context == NULL)
		return 0;

	/* Succeeded: the owner the file system named. */
	return context->content_owner;
}

/* Reports the blocks of a line that wait to be written and hold a file's content. */
static uint32_t
line_content(
	const struct buf *buffer)
{
	uint32_t content;
	unsigned slot;

	/* Adds up every owner's blocks. */
	content = 0;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		content |= buffer->b_owned[slot];

	/* Succeeded: the content's blocks. */
	return content;
}

/* Notes whose bytes a write left in blocks of a line: a file's content, or anything else (owner 0). */
static void
origin_note_locked(
	struct buf *buffer,
	uint64_t offset,
	uint64_t count,
	uint64_t owner)
{
	uint32_t bits;
	unsigned slot;

	/* The blocks hold the new bytes only, so they leave every record first. */
	bits = buf_unjournaled_bits(offset, count);
	buffer->b_skipped &= ~bits;
	buffer->b_metadata &= ~bits;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~bits;

	/* Bytes that are no file's content are metadata. */
	if (owner == 0) {
		buffer->b_metadata |= bits;
		return;
	}

	/* Joins the owner's record, when the line has one. */
	for (slot = 0; slot < BUF_OWNERS; slot++) {
		if (buffer->b_owned[slot] != 0 && buffer->b_owner[slot] == owner) {
			buffer->b_owned[slot] |= bits;
			return;
		}
	}

	/* Else takes a free record. */
	for (slot = 0; slot < BUF_OWNERS; slot++) {
		if (buffer->b_owned[slot] == 0) {
			buffer->b_owner[slot] = owner;
			buffer->b_owned[slot] = bits;
			return;
		}
	}

	/* A third owner shares the first record, whose owner is then nobody in particular. */
	buffer->b_owner[0] = IO_CONTENT_UNKNOWN;
	buffer->b_owned[0] |= bits;
}

/* Forgets whose bytes a line held, once they are all on the disk. */
static void
origin_clear_locked(
	struct buf *buffer)
{
	unsigned slot;

	/* Empties every record. */
	buffer->b_metadata = 0;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] = 0;
}

/*
 * Makes a dirty line clean once none of its blocks waits to be written,
 * clearing the flags given as well; a line a journal pins stays as it is.
 * The caller is the line's busy owner and holds b_lock.
 */
static void
line_clean_locked(
	struct buf *buffer,
	unsigned flags)
{
	uint32_t content;

	/* A pinned line, or one with blocks still to write, stays dirty. */
	content = line_content(buffer);
	if (buffer->b_journal_pin != 0 || buffer->b_metadata != 0 || content != 0)
		return;
	if ((buffer->b_flags & BUF_DIRTY) == 0)
		return;

	/* The blocks of another claim that were left out are read from the disk again. */
	if (buffer->b_skipped != 0)
		flags |= BUF_VALID;
	buffer->b_skipped = 0;

	/* Publishes the line as clean and takes it out of the dirty memory. */
	buffer->b_failures[0] = 0;
	buffer->b_failures[1] = 0;
	buffer->b_flags &= ~(BUF_DIRTY | BUF_ERROR | flags);
	buffer->b_error = 0;
	buffer->b_unjournaled = 0;
	dirty_clear(buffer);
	stat_add(&cache_dirty_bytes, (uint64_t)-(int64_t)buffer->b_size);
}

/*
 * Writes a dirty buffer to its disk.
 *
 * A modification during the write leaves the buffer dirty; a failed
 * write keeps it dirty and marks the error.
 */
int
buf_writeback(
	struct buf *buffer)
{
	int error;

	/* Writes the line back on behalf of whoever dirtied it earlier, with its dirty neighbours. */
	error = writeback_cluster(buffer);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Executes the synchronous operation with explicit inherited provenance. */
int
buf_writeback_context(
	struct buf *buffer,
	const struct io_context *context)
{
	int error;

	/* Writes the line inside the caller's own write. */
	error = writeback_line(buffer, context, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases a metadata copy's bounded cache pins and disk lifetime reference.
 */
void
buf_view_release(
	struct buf_view *view)
{
	unsigned index;

	/* Drops references without changing another caller's busy ownership. */
	if (view == NULL)
		return;
	for (index = 0; index < view->count; index++)
		drop_caller_reference(view->lines[index]);
	if (view->disk != NULL)
		disk_release(view->disk);
	kern_memset(view, 0, sizeof(*view));
}

/*
 * Checks the content generations of pinned cache identities without performing I/O.
 */
int
buf_view_matches(
	const struct buf_view *view)
{
	struct buf *buffer;
	unsigned index;
	unsigned long irq;
	int matches;

	/* Rejects an unpublished copy token. */
	if (view == NULL || !view->valid || view->count == 0)
		return 0;

	/* Every matching generation remained unchanged since before the original copy. */
	for (index = 0; index < view->count; index++) {
		buffer = view->lines[index];
		irq = spin_lock_irqsave(&buffer->b_lock);
		matches = !buffer->b_busy && !buffer->b_io_inflight &&
		    buffer->b_generation == view->generations[index] &&
		    (buffer->b_flags & BUF_VALID) != 0 &&
		    (buffer->b_flags & (BUF_INVALID | BUF_ERROR | BUF_DIRTY |
		     BUF_GENERATION_EXHAUSTED)) == 0;
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		if (!matches)
			return 0;
	}

	/* Reports an unchanged cached copy at this observation point. */
	return 1;
}

/*
 * Copies a bounded metadata range and retains a generation-checked common-cache view.
 * Resource pressure falls back to the ordinary cache read with no persistent pins.
 */
int
buf_read_view(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data,
	struct buf_view *view)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t end;
	unsigned index;
	unsigned long irq;
	int eligible;
	int error;

	/* Clears an old token and validates this range before preparing any pins. */
	if (view == NULL)
		return EINVAL;
	buf_view_release(view);
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;
	if (data == NULL || count == 0)
		return EINVAL;
	if (leaf->d_block_size == 0 || count > KERN_IO_BATCH_MAX / leaf->d_block_size) {
		error = buf_read(disk, block, count, data);
		return error;
	}

	view->disk = disk;
	disk_ref(disk);
	end = mapped + count;

	/* Prepares all references without holding any line busy over allocation or reclaim. */
	while (mapped < end && view->count < BUF_VIEW_MAX_LINES) {
		error = reference_line(leaf, mapped, view->count == 0, &buffer);
		if (error != 0)
			break;

		/* A reserved line is not kept in a view: the range is only copied. */
		if (buffer->b_reserve != NULL) {
			drop_caller_reference(buffer);
			break;
		}
		view->lines[view->count++] = buffer;
		mapped = buffer->b_block + buffer->b_block_count;
	}

	if (mapped < end) {
		buf_view_release(view);
		error = buf_read(disk, block, count, data);
		return error;
	}

	/* Samples generations before copying so concurrent modification cannot be hidden. */
	eligible = 1;
	for (index = 0; index < view->count; index++) {
		buffer = view->lines[index];
		irq = spin_lock_irqsave(&buffer->b_lock);
		view->generations[index] = buffer->b_generation;
		if (buffer->b_busy || buffer->b_io_inflight)
			eligible = 0;
		spin_unlock_irqrestore(&buffer->b_lock, irq);
	}

	error = buf_read(disk, block, count, data);
	if (error != 0) {
		buf_view_release(view);

		/* Drops optional pins before one ordinary retry under nested-cache pressure. */
		if (error == ENOMEM)
			error = buf_read(disk, block, count, data);
		return error;
	}

	view->valid = eligible;
	if (!buf_view_matches(view))
		buf_view_release(view);

	/* Returns the copied bytes even when no reusable token could be retained. */
	return 0;
}

/*
 * Reads blocks through the cache.
 */
int
buf_read(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *data)
{
	struct disk *leaf;
	uint64_t mapped;
	uint64_t end;
	uint8_t *out;
	int error;
	struct buf *buffer;
	uint64_t offset_blocks;
	uint64_t amount_blocks;
	uint32_t run_blocks;

	out = data;

	/* Rejects a missing buffer or an empty range. */
	if (data == NULL || count == 0)
		return EINVAL;

	/* Resolves the range to the leaf disk. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	io_stats_record(IO_BUF_READ, (uint64_t)count * leaf->d_block_size);

	/* Copies out of each cached line in turn. */
	end = mapped + count;
	while (mapped < end) {
		/* Copies a run of lines already in the cache, a few at a time. */
		run_blocks = copy_cached_lines(leaf, mapped, end - mapped, out);
		if (run_blocks != 0) {
			mapped += run_blocks;
			out += (size_t)run_blocks * leaf->d_block_size;
			continue;
		}

		error = transfer_run(leaf, mapped, end - mapped, out, 0, &run_blocks, NULL);
		if (error != 0)
			return error;
		if (run_blocks != 0) {
			mapped += run_blocks;
			out += (size_t)run_blocks * leaf->d_block_size;
			continue;
		}

		error = acquire_line(leaf, mapped, 1, &buffer);
		if (error != 0)
			return error;
		offset_blocks = mapped - buffer->b_block;
		amount_blocks = buffer->b_block_count - offset_blocks;
		if (amount_blocks > end - mapped)
			amount_blocks = end - mapped;
		error = read_skipped(buffer, offset_blocks, amount_blocks);
		if (error != 0) {
			buf_release(buffer);
			return error;
		}
		kern_memcpy_ram(out, (uint8_t *)buffer->b_data +
		    offset_blocks * leaf->d_block_size,
		    (size_t)(amount_blocks * leaf->d_block_size));
		buf_release(buffer);
		out += amount_blocks * leaf->d_block_size;
		mapped += amount_blocks;
	}

	/* Reports the completed read. */
	return 0;
}

/*
 * Writes blocks through the cache, writing each line to the disk.
 *
 * A line that is overwritten in full is not read in first.
 */
int
buf_write(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	int error;

	/* Reports the failure. */
	error = buf_write_context(disk, block, count, data, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Executes the synchronous operation with explicit inherited provenance. */
int
buf_write_context(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct io_context *context)
{
	int error;

	/* Writes as the disk's own delay allows. */
	error = write_range(disk, block, count, data, context, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks of a raw block device that its opener alone uses, leaving
 * them dirty in the cache as a write-cached disk's would be (the flusher,
 * the write-back workers, fsync and the last close write them), so that a
 * writer's copies and the device's writes overlap.
 */
int
buf_write_delayed(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data)
{
	int error;

	/* Writes with the delay a raw writer may have. */
	error = write_range(disk, block, count, data, NULL, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes blocks through the cache: delayed on a write-cached disk, or for a
 * raw writer (raw), and otherwise written through.
 */
static int
write_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	const struct io_context *context,
	int raw)
{
	struct disk *leaf;
	uint64_t mapped;
	uint64_t end;
	const uint8_t *in;
	int error;
	struct buf *buffer;
	uint64_t line_bytes;
	uint64_t line_blocks;
	uint64_t line_start;
	uint64_t offset_blocks;
	uint64_t amount_blocks;
	int full;
	int delayed;
	int apart;
	unsigned batch_wait;
	uint32_t run_blocks;
	uint64_t owner;

	in = data;
	batch_wait = 0;

	/* Rejects a missing buffer, an empty range, or a read-only disk. */
	if (data == NULL || count == 0)
		return EINVAL;
	if (disk->d_flags & DISK_READ_ONLY)
		return EROFS;

	error = io_context_validate(context);
	if (error != 0)
		return error;

	/* Resolves the range to the leaf disk. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	io_stats_record(IO_BUF_WRITE, (uint64_t)count * leaf->d_block_size);

	/* Every line the write touches holds bytes of the same owner. */
	owner = context_owner(context);

	/* Copies into each line in turn and writes it back. */
	end = mapped + count;
	while (mapped < end) {
		/*
		 * A write-cached disk takes the write into its lines, which
		 * stay dirty; only a write-through one sends a run straight
		 * to the device.
		 */
		run_blocks = 0;
		writeback_assist(disk, leaf, context, raw);
		delayed = writes_delayed(disk, context, raw);
		error = 0;
		if (!delayed)
			error = transfer_run(leaf, mapped, end - mapped, (void *)in, 1, &run_blocks, context);
		if (error != 0)
			return error;
		if (run_blocks != 0) {
			mapped += run_blocks;
			in += (size_t)run_blocks * leaf->d_block_size;
			continue;
		}

		/*
		 * A delayed write of whole lines takes several at once, under
		 * one hold of the cache lock to look them up and one to give
		 * them back.  When it cannot (the cache has room to allocate, a
		 * line is busy, the start is inside a line), the next
		 * BUF_RUN_LINES lines go one at a time before it is tried again,
		 * so that a cache with room does not pay for both.
		 */
		if (delayed && batch_wait == 0) {
			run_blocks = write_cached_lines(disk, leaf, mapped, end - mapped, in, owner);
			if (run_blocks == 0)
				batch_wait = BUF_RUN_LINES;
		}
		if (run_blocks != 0) {
			mapped += run_blocks;
			in += (size_t)run_blocks * leaf->d_block_size;
			writeback_kick(disk);
			continue;
		}

		if (leaf->d_block_size > KERN_PAGE_SIZE)
			line_bytes = leaf->d_block_size;
		else
			line_bytes = KERN_PAGE_SIZE;
		line_blocks = line_bytes / leaf->d_block_size;
		line_start = mapped - mapped % line_blocks;
		offset_blocks = mapped - line_start;
		amount_blocks = line_blocks - offset_blocks;
		if (amount_blocks > end - mapped)
			amount_blocks = end - mapped;

		/* A whole line inside the disk needs no read before the write. */
		full = 0;
		if (offset_blocks == 0 &&
		    amount_blocks == line_blocks &&
		    line_start + line_blocks <= leaf->d_block_count)
			full = 1;

		error = acquire_line(leaf, mapped, !full, &buffer);
		if (error != 0)
			return error;

		kern_memcpy_ram((uint8_t *)buffer->b_data +
		       offset_blocks * leaf->d_block_size, in,
		       (size_t)(amount_blocks * leaf->d_block_size));

		/*
		 * A write-cached disk keeps the line dirty for the flusher,
		 * unless dirty memory is already at its bound.  The blocks are
		 * recorded as written outside any journal, which a journal's
		 * pin on the line would otherwise hold back (ws073-p053).
		 */
		mark_dirty(buffer, offset_blocks, amount_blocks, 0, owner);
		delayed = writes_delayed(disk, context, raw);
		if (!delayed && ((disk->d_flags & DISK_WRITE_CACHED) != 0 || raw)) {
			writeback_assist(disk, leaf, context, raw);
			delayed = writes_delayed(disk, context, raw);
		}
		error = 0;
		if (!delayed)
			error = buf_writeback_context(buffer, context);

		/*
		 * A write through of part of a line that failed with the rest
		 * of the line writes its own blocks alone: what else waits in
		 * the line is not this write's to answer for.  A write under a
		 * claim keeps its own way.
		 */
		apart = 0;
		if ((error == EIO || error == EFBIG) && amount_blocks != buffer->b_block_count) {
			if (context == NULL || context->claim == NULL)
				apart = 1;
		}
		if (apart) {
			error = line_write_range(buffer,
						 buffer->b_block + offset_blocks,
						 buffer->b_block + offset_blocks + amount_blocks);
		}

		buf_release(buffer);
		if (delayed)
			writeback_kick(disk);

		if (error != 0)
			return error;

		in += amount_blocks * leaf->d_block_size;
		mapped += amount_blocks;

		/* One more line has gone one at a time before the next batch. */
		if (batch_wait != 0)
			batch_wait--;
	}

	/* Reports the completed write. */
	return 0;
}

/*
 * Writes back every dirty buffer of a disk.
 */
int
buf_sync(
	struct disk *disk)
{
	int error;

	/* Makes one pass that counts nothing. */
	error = buf_sync_counted(disk, NULL);
	if (error != 0)
		return error;

	/* Succeeded: every line the pass met is on its way to the disk. */
	return 0;
}

/*
 * Writes back the dirty lines of a disk, one pass in the order of their
 * blocks, going on past the lines that fail for their own bytes.
 *
 * The line of metadata the last pass failed at comes first, once a sync,
 * so that every sync judges it, however slow the lines before it are; then
 * the pass goes on where the last one ended, if that one ran out of time or
 * met an error that says nothing of the bytes.  With tries, a failed line is
 * judged against its count (see struct disk_tries); without them, it stays
 * dirty and its error is reported.
 */
int
buf_sync_counted(
	struct disk *disk,
	struct disk_tries *tries)
{
	struct buf_pass pass;
	struct buf *buffer;
	uint64_t budget;
	uint64_t suspect;
	uint64_t start;
	uint64_t end;
	uint64_t from;
	uint64_t after;
	uint64_t limit;
	uint64_t line_blocks;
	uint64_t spent;
	uint64_t keep;
	unsigned long irq;
	int unfinished;
	int first;
	int met;
	int alone;
	int round;
	int cut;
	int error;

	/* Sets up the pass, with the failing time of the sync's tries when there are any. */
	kern_memset(&pass, 0, sizeof(pass));
	pass.tries = tries;
	pass.failing = &pass.alone_failing;
	if (tries != NULL)
		pass.failing = &tries->failing;

	/* Resolves the disk's block range on its leaf. */
	error = disk_cache_range(disk, &pass.leaf, &start, &end);
	if (error != 0)
		return error;
	pass.start = start;
	pass.end = end;

	/* A disk may begin inside a line, which is found by its own first block. */
	if (pass.leaf->d_block_size < KERN_PAGE_SIZE) {
		line_blocks = KERN_PAGE_SIZE / pass.leaf->d_block_size;
		start -= start % line_blocks;
	}

	/* The steps of the sync before may have spent all the time; nothing is begun then. */
	budget = kern_ms_to_ticks(BUF_SYNC_FAILING_MS);
	if (*pass.failing >= budget && tries != NULL) {
		tries->unfinished = 1;
		return 0;
	}

	/* A disk that takes page lists writes neighbouring lines together until one fails. */
	pass.alone = 1;
	if (leaf_takes_pages(pass.leaf))
		pass.alone = 0;

	/* Takes what the last pass of this disk left for this one. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	from = disk->d_sync_resume;
	suspect = disk->d_sync_suspect;
	disk->d_sync_resume = 0;
	disk->d_sync_suspect = 0;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* A position outside the disk starts the pass at its beginning. */
	if (from <= start || from >= end)
		from = start;

	/* Only the first step of a sync tries the last failed line first. */
	first = 1;
	if (tries != NULL) {
		if (tries->suspect_tried)
			first = 0;
		tries->suspect_tried = 1;
	}

	/*
	 * Writes that line first and by itself; its time is not counted against
	 * the pass, so that slow lines before it cannot keep it from being
	 * judged.
	 */
	error = 0;
	met = 0;
	if (suspect != 0 && first) {
		buffer = dirty_next(pass.leaf, suspect - 1U, suspect, 0);
		if (buffer != NULL) {
			met = 1;
			spent = *pass.failing;
			alone = pass.alone;
			pass.alone = 1;
			error = pass_line(&pass, buffer);
			pass.alone = alone;
			*pass.failing = spent;
		}
	}

	/* Writes the lines from the resume position to the end, then those before it. */
	after = from;
	limit = end;
	round = 0;
	cut = 0;
	while (error == 0) {
		/* Takes the next line, going around to the disk's beginning once. */
		buffer = dirty_next(pass.leaf, after, limit, 0);
		if (buffer == NULL) {
			if (round != 0 || from == start)
				break;
			round = 1;
			after = start;
			limit = from;
			continue;
		}
		after = buffer->b_block + buffer->b_block_count;

		/* The line tried first that failed again is not written twice. */
		if (buffer->b_block + 1U == suspect) {
			met = 1;
			if (pass.suspect == suspect) {
				drop_caller_reference(buffer);
				continue;
			}
		}

		error = pass_line(&pass, buffer);

		/* The failed lines have had their time: the rest is for the next pass. */
		if (error == 0 && *pass.failing >= budget) {
			cut = 1;
			break;
		}
	}

	/* A pass cut with lines left that it did not try says so. */
	unfinished = 0;
	if (cut) {
		buffer = dirty_next(pass.leaf, after, limit, 0);
		if (buffer == NULL && round == 0 && from != start)
			buffer = dirty_next(pass.leaf, start, from, 0);
		if (buffer != NULL) {
			drop_caller_reference(buffer);
			unfinished = 1;
		}
	}
	if (unfinished && tries != NULL)
		tries->unfinished = 1;
	if (unfinished && tries == NULL && pass.first_error == 0)
		pass.first_error = EIO;

	/*
	 * Keeps the first failed line of metadata for the next sync, or the old
	 * one when this pass did not meet it, and where a pass that ended
	 * early, cut or by an error, goes on.
	 */
	keep = pass.suspect;
	if (keep == 0 && !met)
		keep = suspect;
	irq = spin_lock_irqsave(&dirty_index_lock);

	disk->d_sync_suspect = keep;
	if (cut || error != 0)
		disk->d_sync_resume = after;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* An error that says nothing of the bytes ended the pass. */
	if (error != 0)
		return error;

	/* Reports the first line that did not reach the disk. */
	if (pass.first_error != 0)
		return pass.first_error;

	/* Succeeded: every line the pass met is on its way to the disk. */
	return 0;
}

/*
 * Frees cache memory by evicting unreferenced buffers.
 *
 * With BUF_RECLAIM_WRITE a dirty buffer is written back so that it can
 * be evicted next.  Reports how many bytes were freed.
 */
size_t
buf_reclaim(
	size_t target_bytes,
	unsigned flags)
{
	size_t total;
	size_t freed;

	total = 0;

	/* Evicts from the LRU tail until enough is freed or nothing is evictable. */
	while (total < target_bytes) {
		freed = 0;
		if (evict_one(0, &freed) != 0) {
			if (!(flags & BUF_RECLAIM_WRITE) ||
			    writeback_one_reclaimable() != 0)
				break;
			continue;
		}

		total += freed;
	}

	/* Reports the freed bytes. */
	return total;
}

/*
 * Drops every buffer overlapping a block range.
 *
 * Dirty buffers are written back first unless BUF_INVALIDATE_DISCARD is
 * set.  A buffer in use is left as it is: every other one of the range is
 * dropped first, and then EBUSY is reported.
 */
int
buf_invalidate(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	unsigned flags)
{
	struct disk *leaf;
	uint64_t start;
	uint64_t end;
	int error;

	/* Rejects an empty or oversized range. */
	if (count == 0 || count > UINT32_MAX)
		return EINVAL;

	/* Resolves the range to the leaf disk. */
	error = disk_resolve_range(disk, block, (uint32_t)count, &leaf, &start);
	if (error != 0)
		return error;
	end = start + count;

	/* Writes the dirty data back unless it is to be discarded. */
	if (!(flags & BUF_INVALIDATE_DISCARD)) {
		error = buf_sync(disk);
		if (error != 0)
			return error;
	}

	/* Drops every overlapping buffer. */
	error = drop_range(leaf, start, end, flags);
	if (error != 0)
		return error;

	/* Succeeded: the cache holds nothing of the range. */
	return 0;
}

/*
 * Gives up what the blocks of a range still have to write, and drops their
 * lines.
 *
 * A line in which a neighbour's blocks still wait to be written stays, with
 * the range's blocks read from the disk again.  A line in use is left as it
 * is and the rest of the range goes on; EBUSY is reported at the end.  The
 * record left carries a failed read from call to call, so that a disk that
 * stopped answering is read once.  A disk that is gone or not live keeps
 * everything.
 */
int
buf_discard_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct buf_left *left)
{
	struct disk *leaf;
	uint64_t start;
	uint64_t end;
	uint64_t line_start;
	uint64_t line_blocks;
	int result;
	int error;

	/* Rejects an empty range. */
	if (count == 0)
		return EINVAL;

	/* Resolves the range to the leaf disk, which must be there to take I/O. */
	error = disk_resolve_range(disk, block, count, &leaf, &start);
	if (error != 0)
		return error;
	end = start + count;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* Gives up line by line, from the line the range begins in, past any in use. */
	result = 0;
	line_start = start - start % line_blocks;
	while (line_start < end) {
		error = discard_line(leaf, line_start, start, end, left);
		if (error != 0)
			result = error;
		line_start += line_blocks;
	}

	/* Reports a line that stayed in use. */
	if (result != 0)
		return result;

	/* Succeeded: no line waits to write a block of the range. */
	return 0;
}

/*
 * Discards a revoked physical medium without ordinary I/O admission.
 *
 * The retirement owner excludes external disk users before calling this.
 * Raw physical geometry belongs to the retained object, never a new medium.
 */
int
buf_discard_media(
	struct disk *disk)
{
	struct buf *buffer;
	unsigned bucket;
	unsigned long irq;
	unsigned long birq;
	unsigned long dirty_irq;
	uint64_t blocks;
	int error;

	/* Only a whole device whose media is gone may be discarded. */
	if (disk == NULL || disk->d_parent != NULL ||
	    !atomic_raw_load_acquire(&disk->d_media_revoked))
		return EINVAL;

	/*
	 * Refuse before any dirty data is discarded.  The caller keeps users
	 * excluded across this check and eviction; this scan alone is not an
	 * admission gate.
	 */
	irq = spin_lock_irqsave(&cache_lock);
	for (bucket = 0; bucket < BUF_HASH_BUCKETS; bucket++) {
		for (buffer = cache_hash[bucket]; buffer != NULL;
		     buffer = buffer->b_hash_next) {
			if (buffer->b_disk != disk)
				continue;
			birq = spin_lock_irqsave(&buffer->b_lock);
			dirty_irq = spin_lock_irqsave(&dirty_index_lock);
			error = refcount_load(&buffer->b_refs) != 1 ||
			    buffer->b_busy || buffer->b_io_inflight ? EBUSY : 0;
			spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
			spin_unlock_irqrestore(&buffer->b_lock, birq);
			if (error != 0) {
				spin_unlock_irqrestore(&cache_lock, irq);
				return error;
			}
		}
	}
	spin_unlock_irqrestore(&cache_lock, irq);

	/* Discards every buffer of the disk. */
	error = drop_range(disk, 0, disk->d_block_count, BUF_INVALIDATE_DISCARD);
	if (error != 0)
		return error;

	/* Says how much the medium never took, unless that was said already. */
	blocks = buf_take_lost_lines(disk);
	if (blocks != 0) {
		kern_logf("disk: %s: the medium is gone; blocks of its cache lost: %llu\n",
			  disk->d_name,
			  (unsigned long long)blocks);
	}

	/* Succeeded: the cache holds nothing of the disk. */
	return 0;
}

/*
 * Drops every buffer of a disk.
 */
int
buf_invalidate_disk(
	struct disk *disk,
	unsigned flags)
{
	struct disk *leaf;
	uint64_t start;
	uint64_t end;
	int error;

	/* Resolves the disk's block range on its leaf. */
	error = disk_cache_range(disk, &leaf, &start, &end);
	if (error != 0)
		return error;

	/* Writes the dirty data back unless it is to be discarded. */
	if (!(flags & BUF_INVALIDATE_DISCARD)) {
		error = buf_sync(disk);
		if (error != 0)
			return error;
	}

	/* Drops every buffer of the disk. */
	error = drop_range(leaf, start, end, flags);
	if (error != 0)
		return error;

	/* Succeeded: the cache holds nothing of the disk. */
	return 0;
}

/*
 * Writes a disk's dirty lines one at a time, for a volume that will write
 * nothing later, and reports what it could not try.
 */
void
buf_write_left(
	struct disk *disk,
	uint64_t limit_ms,
	struct buf_left *left)
{
	struct last_writes last;
	struct disk *leaf;
	struct buf *buffer;
	uint64_t start;
	uint64_t end;
	uint64_t head;
	uint64_t after;
	uint32_t record;
	unsigned long irq;
	unsigned flags;
	int failed;
	int leap;
	int round;
	int error;

	/* Starts with nothing failed. */
	kern_memset(left, 0, sizeof(*left));
	kern_memset(&last, 0, sizeof(last));
	last.disk = disk;
	last.limit = kern_ms_to_ticks(limit_ms);

	/*
	 * A disk that takes no I/O any more, its medium lost or not live, gets
	 * no request; what waits on it is only counted.
	 */
	error = disk_cache_range(disk, &leaf, &start, &end);
	if (error != 0) {
		last.ended = BUF_LEFT_GONE;
		error = disk_left_range(disk, &leaf, &start, &end);
		if (error != 0) {
			left->ended = BUF_LEFT_GONE;
			return;
		}
	}

	/* A disk may begin inside a line, which is found by its own first block. */
	head = start;
	if (leaf->d_block_size < KERN_PAGE_SIZE)
		head -= head % (KERN_PAGE_SIZE / leaf->d_block_size);

	/* Forgets the marks of an earlier try. */
	after = head;
	for (;;) {
		buffer = dirty_next(leaf, after, end, 1);
		if (buffer == NULL)
			break;
		after = buffer->b_block + buffer->b_block_count;

		irq = spin_lock_irqsave(&buffer->b_lock);

		buffer->b_flags &= ~BUF_TRIED;

		spin_unlock_irqrestore(&buffer->b_lock, irq);

		drop_caller_reference(buffer);
	}

	/* Goes over the lines that had not failed, then over those that had, jumping first and then all. */
	for (round = 0; round < 4; round++) {
		if (last.ended != 0)
			break;
		failed = 0;
		if (round >= 2)
			failed = 1;
		leap = 0;
		if (round % 2 == 0)
			leap = 1;
		write_left_pass(leaf, start, end, failed, leap, &last);
	}

	/* Counts the blocks that wait in lines never tried, when the writes ended early. */
	after = head;
	while (last.ended != 0) {
		buffer = dirty_next(leaf, after, end, 1);
		if (buffer == NULL)
			break;
		after = buffer->b_block + buffer->b_block_count;

		irq = spin_lock_irqsave(&buffer->b_lock);

		flags = buffer->b_flags;
		record = line_left(buffer, start, end);

		spin_unlock_irqrestore(&buffer->b_lock, irq);

		if ((flags & BUF_TRIED) == 0)
			left->untried += blocks_in(record) * leaf->d_block_size;
		drop_caller_reference(buffer);
	}

	/* Makes what was written durable, unless the disk was given up. */
	if (last.written && last.ended == 0)
		left->flush_error = bio_flush(leaf);

	left->ended = last.ended;
	left->failed = last.failed;

	/* The disk did not refuse what only memory was wanted for. */
	if (last.ended == 0 && last.short_lines != 0)
		left->no_memory = 1;
	else if (last.ended == BUF_LEFT_TIME && last.failed == 0)
		left->no_memory = 1;
}

/*
 * Gives up what a disk's dirty lines still have to write, and adds up in left
 * what that was.
 */
int
buf_discard_dirty(
	struct disk *disk,
	struct buf_left *left)
{
	struct disk *leaf;
	struct disk *io_leaf;
	struct buf *buffer;
	uint64_t start;
	uint64_t end;
	uint64_t head;
	uint64_t after;
	uint64_t io_start;
	uint64_t io_end;
	unsigned long irq;
	int taken;
	int waiting;
	int readable;
	int error;

	/* The record of the writes stays; only what is given up is counted afresh. */
	left->content = 0;
	left->metadata = 0;
	left->journal = 0;

	/* Resolves the disk's block range on its leaf, whether it takes I/O or not. */
	error = disk_left_range(disk, &leaf, &start, &end);
	if (error != 0)
		return error;

	/* A disk may begin inside a line, which is found by its own first block. */
	head = start;
	if (leaf->d_block_size < KERN_PAGE_SIZE)
		head -= head % (KERN_PAGE_SIZE / leaf->d_block_size);

	/* First the lines nobody holds, then the others, waiting for their writes. */
	for (waiting = 0; waiting < 2; waiting++) {
		after = head;
		for (;;) {
			buffer = dirty_next(leaf, after, end, 1);
			if (buffer == NULL)
				break;
			after = buffer->b_block + buffer->b_block_count;

			taken = busy_try(buffer);
			if (!taken && !waiting) {
				drop_caller_reference(buffer);
				continue;
			}
			if (!taken) {
				error = busy_acquire(buffer);
				if (error != 0) {
					drop_caller_reference(buffer);
					return error;
				}
			}

			/* Nothing is read of a disk that takes no I/O any more. */
			readable = 0;
			if (disk_cache_range(disk, &io_leaf, &io_start, &io_end) == 0)
				readable = 1;
			line_discard(buffer, start, end, readable, left);
			buf_release(buffer);
		}
	}

	/* The volume that comes next starts with nothing failed on this disk. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	disk->d_sync_suspect = 0;
	disk->d_sync_resume = 0;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	disk_failures_forget(disk);

	/* Succeeded: nothing of the disk's waits to be written. */
	return 0;
}

/* Counts the dirty lines of a disk's range, those a journal holds too. */
uint64_t
buf_dirty_lines(
	struct disk *disk)
{
	struct disk *leaf;
	uint64_t start;
	uint64_t end;
	uint64_t count;
	unsigned long irq;
	int error;

	/* A disk that is not there has none. */
	error = disk_cache_range(disk, &leaf, &start, &end);
	if (error != 0)
		return 0;

	/* Counts them under the lock of the dirty index. */
	irq = spin_lock_irqsave(&dirty_index_lock);
	count = count_dirty_lines(leaf, start, end);
	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Succeeded: the lines counted. */
	return count;
}

/*
 * Takes, for the caller to say, the number of blocks of the cache a removed
 * medium lost: those given up with it and those still dirty.  The number of
 * a disk is taken once; reports 0 after that, and where there is none.
 */
uint64_t
buf_take_lost_lines(
	struct disk *disk)
{
	struct disk *leaf;
	uint64_t start;
	uint64_t end;
	uint64_t count;
	unsigned long irq;
	int error;

	/* A range that does not resolve has none. */
	error = disk_left_range(disk, &leaf, &start, &end);
	if (error != 0)
		return 0;

	/* Adds both and marks the disk in one hold of the dirty index's lock. */
	count = 0;
	irq = spin_lock_irqsave(&dirty_index_lock);
	if (!leaf->d_lost_said) {
		count = leaf->d_lost_lines + count_dirty_lines(leaf, start, end);
		if (count != 0)
			leaf->d_lost_said = 1;
	}
	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Succeeded: the number is the caller's to say. */
	return count;
}

/*
 * Copies the cache statistics.
 */
void
buf_get_stats(
	struct bufcache_stats *stats)
{
	unsigned long irq;

	/* Ignores a missing result. */
	if (stats == NULL)
		return;

	/* Samples the accounting under the lock and the counters atomically. */
	kern_memset(stats, 0, sizeof(*stats));
	irq = spin_lock_irqsave(&cache_lock);

	stats->max_bytes = cache_max_bytes;
	stats->current_bytes = cache_current_bytes;
	stats->data_bytes = cache_data_bytes;
	stats->metadata_bytes = cache_metadata_bytes;

	spin_unlock_irqrestore(&cache_lock, irq);

	stats->dirty_bytes = atomic_u64_load_acquire(&cache_dirty_bytes);
	stats->buffers = atomic_u64_load_acquire(&stat_buffers);
	stats->hits = atomic_u64_load_acquire(&stat_hits);
	stats->misses = atomic_u64_load_acquire(&stat_misses);
	stats->read_bios = atomic_u64_load_acquire(&stat_read_bios);
	stats->write_bios = atomic_u64_load_acquire(&stat_write_bios);
	stats->evictions = atomic_u64_load_acquire(&stat_evictions);
	stats->waits = atomic_u64_load_acquire(&stat_waits);
	stats->writeback_errors =
	    atomic_u64_load_acquire(&stat_writeback_errors);
	stats->capacity_failures = atomic_u64_load_acquire(&stat_capacity_failures);
	stats->physical_failures = atomic_u64_load_acquire(&stat_physical_failures);
}

/*
 * Changes the cache byte cap, shrinking the cache to fit.
 *
 * When the cache cannot be shrunk enough the old cap is restored and
 * EBUSY reported.
 */
int
buf_set_max_bytes(
	uint64_t value)
{
	uint64_t total;
	uint64_t old;
	int result;
	unsigned long irq;
	uint64_t current;

	total = hal_pmem_get_total_size();
	result = 0;

	/* Rejects a cap below the minimum, above half of memory, or unaligned. */
	if (value < BUF_MIN_BYTES ||
	    value > total / 2U ||
	    value > SIZE_MAX ||
	    (value & (KERN_PAGE_SIZE - 1U)) != 0)
		return EINVAL;

	/* Installs the new cap under the control mutex. */
	mutex_lock(&cache_control);
	irq = spin_lock_irqsave(&cache_lock);

	old = cache_max_bytes;
	cache_max_bytes = value;
	atomic_u64_store_release(&dirty_limit_bytes, dirty_limit_for(value));

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Reclaims until the usage fits, restoring the old cap on failure. */
	for (;;) {
		irq = spin_lock_irqsave(&cache_lock);
		current = cache_current_bytes + cache_reserved_bytes;
		spin_unlock_irqrestore(&cache_lock, irq);
		if (current <= value)
			break;
		if (buf_reclaim((size_t)(current - value), BUF_RECLAIM_WRITE) == 0) {
			irq = spin_lock_irqsave(&cache_lock);
			cache_max_bytes = old;
			atomic_u64_store_release(&dirty_limit_bytes, dirty_limit_for(old));
			spin_unlock_irqrestore(&cache_lock, irq);
			result = EBUSY;
			break;
		}
	}

	mutex_unlock(&cache_control);

	/* Reports the resize result. */
	return result;
}

/*
 * Discards every evictable buffer.
 */
void
buf_reset(
	void)
{
	size_t freed;

	/* Ignores a cache that was never initialized. */
	if (!cache_initialized)
		return;

	/* Evicts, discarding dirty data, until nothing is evictable. */
	for (;;) {
		if (evict_one(BUF_INVALIDATE_DISCARD, &freed) != 0)
			break;
	}
}

/*
 * Starts the thread that writes out aged dirty buffers of write-cached
 * disks; later calls do nothing.
 */
int
buf_flusher_start(
	void)
{
	int first;
	int error;

	/* Prepares the hook registry the flusher reads. */
	flusher_hooks_init();

	/* Only the first caller makes the thread. */
	first = atomic_try_acquire_zero(&flusher_started);
	if (!first)
		return 0;

	/* Makes the thread; a failure lets a later caller try again. */
	error = kthread_create(flusher, NULL, SCHED_PRIORITY_DEFAULT, &flusher_thread);
	if (error != 0) {
		atomic_store_release(&flusher_started, 0);
		return error;
	}

	/* Runs the flusher from here on. */
	thread_start(flusher_thread);

	/* Succeeded: the flusher runs. */
	return 0;
}

/*
 * Adds or removes a function the flusher calls each interval.
 *
 * A removal returns only after the function's last call has finished.
 */
int
buf_flusher_hook(
	void (*hook)(void *),
	void *argument,
	int add)
{
	unsigned index;
	int error;

	/* Prepares the registry on first use. */
	flusher_hooks_init();

	/* Changes the registry while no hook runs. */
	mutex_lock(&flusher_hooks_lock);

	/* Finds the slot to change; a full registry, or one without the hook, has none. */
	error = ENOSPC;
	for (index = 0; index < BUF_FLUSHER_HOOKS; index++) {
		/* An addition takes the first empty slot. */
		if (add && flusher_hooks[index] == NULL) {
			flusher_hooks[index] = hook;
			flusher_hook_arguments[index] = argument;
			error = 0;
			break;
		}

		/* A removal empties the slot that holds the hook and its argument. */
		if (!add &&
		    flusher_hooks[index] == hook &&
		    flusher_hook_arguments[index] == argument) {
			flusher_hooks[index] = NULL;
			flusher_hook_arguments[index] = NULL;
			error = 0;
			break;
		}
	}

	mutex_unlock(&flusher_hooks_lock);

	/* Reports why the registry could not change. */
	if (error != 0)
		return error;

	/* Succeeded: the registry changed. */
	return 0;
}

/*
 * Writes into the cache and pins the lines for a journal: they stay dirty
 * and nothing writes them to the disk until buf_unpin() with the same tag
 * releases them.
 */
int
buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	struct buf *lines[BUF_PINNED_LINES];
	unsigned held;
	unsigned index;
	int error;

	/* A pin of zero would mean no pin at all. */
	if (pin == 0)
		return EINVAL;

	/*
	 * Brings every line in before the first one changes: a line refused
	 * after that would leave the ones before it pinned with bytes the
	 * caller takes for not written.
	 */
	held = 0;
	error = pinned_lines_hold(disk, block, count, lines, &held);

	/* Writes the lines, pinned and dirty, without writing them back. */
	if (error == 0)
		error = write_lines(disk, block, count, data, pin);

	/* Lets the lines go; the pin keeps them from here on. */
	for (index = 0; index < held; index++)
		drop_caller_reference(lines[index]);

	/* Reports a write that changed nothing. */
	if (error != 0)
		return error;

	/* Succeeded: the lines hold the data until they are unpinned. */
	return 0;
}

/*
 * Releases the journal pins of the lines a range covers, where the pin
 * carries the given tag; those lines are then ordinary dirty lines.  The
 * lines a later tag holds are counted in *kept when the caller asks.
 */
int
buf_unpin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	uint64_t pin,
	unsigned *kept)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_blocks;
	uint64_t line_start;
	unsigned long irq;
	int error;

	/* An empty range has no lines to unpin. */
	if (count == 0)
		return 0;

	/* Resolves the range to the leaf disk the lines belong to. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* Clears the pin of each line the range covers. */
	end = mapped + count;
	line_start = mapped - mapped % line_blocks;
	while (line_start < end) {
		/*
		 * Takes the line only if the cache holds it: a pinned line is
		 * dirty and stays cached, so one that is missing has no pin, and
		 * looking it up needs no memory.
		 */
		irq = spin_lock_irqsave(&cache_lock);

		buffer = hash_find_locked(leaf, line_start);
		if (buffer != NULL) {
			refcount_get(&buffer->b_refs);
			lru_remove_locked(buffer);
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/* A missing line of a medium that is gone reports it, as reading it would. */
		if (buffer == NULL) {
			error = disk_media_status(leaf);
			if (error != 0)
				return ENXIO;
			line_start += line_blocks;
			continue;
		}

		/*
		 * Clears the pin: write-back and the flusher, which left the
		 * line alone while the journal held it, may write it home now.
		 * A line a later transaction pinned again stays pinned for that
		 * transaction's own commit.
		 */
		irq = spin_lock_irqsave(&buffer->b_lock);
		if (buffer->b_journal_pin == pin)
			buffer->b_journal_pin = 0;
		else if (buffer->b_journal_pin != 0 && kept != NULL)
			(*kept)++;
		spin_unlock_irqrestore(&buffer->b_lock, irq);

		/* Lets the line go and steps to the next one. */
		drop_caller_reference(buffer);
		line_start += line_blocks;
	}

	/* Succeeded: the lines are ordinary dirty lines now. */
	return 0;
}

/*
 * Writes, beneath the cache, the unjournaled blocks of a disk's dirty
 * lines (ws073-p053, BUG-163): what ordinary writes left, which the
 * journal does not carry, so that a line the journal pins does not hold it
 * back.  Each line is visited once, in the order of its block; the busy
 * owner of a line is the only one that changes its data and its record,
 * so a run written here is the line's newest content of those blocks, and
 * a later write-back of the whole line writes the same or newer.
 */
int
buf_write_unjournaled(
	struct disk *disk)
{
	int error;

	/* Makes one pass that counts nothing. */
	error = buf_write_unjournaled_counted(disk, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the unjournaled blocks are on their way to the disk. */
	return 0;
}

/*
 * buf_write_unjournaled() as a step of a sync: a line that fails for its
 * own bytes is judged and gone past, and its failing time counts against
 * the sync's, as in buf_sync_counted().  Reports the first failure after
 * every line it could try.
 */
int
buf_write_unjournaled_counted(
	struct disk *disk,
	struct disk_tries *tries)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t *failing;
	uint64_t alone_failing;
	uint64_t budget;
	uint64_t began;
	uint64_t now;
	uint64_t until;
	uint64_t start;
	uint64_t end;
	uint64_t after;
	int first_error;
	int error;

	/* Resolves the disk's block range on its leaf. */
	error = disk_cache_range(disk, &leaf, &start, &end);
	if (error != 0)
		return error;

	/* The failing time of the sync's tries when there are any, else of this pass. */
	alone_failing = 0;
	failing = &alone_failing;
	if (tries != NULL)
		failing = &tries->failing;
	budget = kern_ms_to_ticks(BUF_SYNC_FAILING_MS);

	/* Takes the lines with unjournaled blocks one at a time, in the order of their blocks. */
	first_error = 0;
	after = start;
	for (;;) {
		buffer = unjournaled_reference(leaf, start, end, after);
		if (buffer == NULL)
			break;

		/* The failed lines have had their time: the lines left are not written. */
		if (*failing >= budget) {
			drop_caller_reference(buffer);
			if (tries != NULL)
				tries->unfinished = 1;
			else if (first_error == 0)
				first_error = EIO;
			break;
		}
		after = buffer->b_block + buffer->b_block_count;

		/* Writes its unjournaled blocks as its busy owner. */
		began = clock_ticks();
		error = busy_acquire(buffer);
		if (error == 0)
			error = unjournaled_write_line(buffer, start, end);

		/* A line that fails for its bytes is written apart and judged. */
		if (error == EIO || error == EFBIG) {
			until = failing_until(*failing, began);
			error = line_failed(buffer, leaf, tries, buffer->b_unjournaled,
					    line_range_bits(buffer, start, end), until);
			now = clock_ticks();
			*failing += now - began;
		}
		buf_release(buffer);

		/* An error that says nothing of the bytes ends the pass. */
		if (error != 0 && error != EIO && error != EFBIG)
			return error;

		/* Keeps the first failure to report after the other lines. */
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Reports the first line that did not reach the disk. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: the unjournaled blocks are on their way to the disk. */
	return 0;
}

/*
 * Writes the dirty lines of a range back to the disk, leaving a line a
 * journal pins alone and not flushing the device.  A journal uses it to
 * send a committed transaction's homes on their way (ws073-p051).
 */
int
buf_writeback_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_blocks;
	uint64_t line_start;
	unsigned long irq;
	int error;

	/* An empty range has no lines to write. */
	if (count == 0)
		return 0;

	/* Resolves the range to the leaf disk the lines belong to. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* Writes each line the range covers that is dirty and not pinned. */
	end = mapped + count;
	line_start = mapped - mapped % line_blocks;
	while (line_start < end) {
		/*
		 * Takes the line only when the cache holds it: a missing line has
		 * nothing to write, and bringing one in could fail for memory.
		 */
		irq = spin_lock_irqsave(&cache_lock);

		buffer = hash_find_locked(leaf, line_start);
		if (buffer != NULL) {
			refcount_get(&buffer->b_refs);
			lru_remove_locked(buffer);
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/* Steps over a line the cache does not hold. */
		if (buffer == NULL) {
			line_start += line_blocks;
			continue;
		}

		/* Becomes the line's busy owner, so that its data holds still. */
		error = busy_acquire(buffer);
		if (error != 0) {
			drop_caller_reference(buffer);
			return error;
		}

		/* Writes it back as its own dirtier would; a clean or pinned line is left as it is. */
		error = buf_writeback(buffer);

		/* A line that fails as one answers only for the range's blocks in it. */
		if (error == EIO || error == EFBIG)
			error = line_write_range(buffer, mapped, end);
		buf_release(buffer);

		/* Reports why the line could not be written. */
		if (error != 0)
			return error;

		/* Steps to the next line. */
		line_start += line_blocks;
	}

	/* Succeeded: the range's dirty lines are on their way to the disk. */
	return 0;
}

/*
 * Writes the dirty lines of a range that the cache holds back to the disk
 * (BUG-307).  A missing line has nothing to write and is not brought in, so
 * a large file's sync takes no memory for the blocks it does not have in
 * the cache.  A line a journal pins keeps its journaled blocks for the
 * commit; the blocks of the range that ordinary writes left in it are
 * written beneath the cache, as buf_write_unjournaled() writes them.  The
 * device is not flushed.
 */
int
buf_writeback_cached(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_blocks;
	uint64_t line_start;
	unsigned long irq;
	int error;

	/* An empty range has no lines to write. */
	if (count == 0)
		return 0;

	/* Resolves the range to the leaf disk the lines belong to. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/*
	 * Writes each dirty line of the range, in block order, found through
	 * the disk's dirty index: a clean line and a line the cache does not
	 * hold have nothing waiting to be written, and a large file's range
	 * holds far more of them than dirty lines.
	 */
	end = mapped + count;
	line_start = mapped - mapped % line_blocks;
	while (line_start < end) {
		/* Takes the next dirty line at or after the position, while it is still in the index. */
		irq = spin_lock_irqsave(&dirty_index_lock);

		buffer = dirty_index_at_or_after(leaf, line_start);

		/* A dirty line past the range's end is not the range's. */
		if (buffer != NULL) {
			if (buffer->b_block >= end)
				buffer = NULL;
		}

		/* Pins it before letting the index go, and steps the position past it. */
		if (buffer != NULL) {
			refcount_get(&buffer->b_refs);
			line_start = buffer->b_block + line_blocks;
		}

		spin_unlock_irqrestore(&dirty_index_lock, irq);

		/* The range has no dirty line left. */
		if (buffer == NULL)
			break;

		/* Takes it off the LRU under the lower-ranked cache lock, as a lookup does. */
		irq = spin_lock_irqsave(&cache_lock);
		lru_remove_locked(buffer);
		spin_unlock_irqrestore(&cache_lock, irq);

		/* Becomes the line's busy owner, so that its data holds still. */
		error = busy_acquire(buffer);
		if (error != 0) {
			drop_caller_reference(buffer);
			return error;
		}

		/*
		 * Writes the whole line when no journal pins it; a pinned line
		 * is left whole, and only the range's ordinary blocks in it are
		 * written beneath the cache.  After a whole write the line is
		 * clean and has no such blocks left.
		 */
		error = buf_writeback(buffer);

		/* A line that fails as one answers only for the range's blocks in it. */
		if (error == EIO || error == EFBIG)
			error = line_write_range(buffer, mapped, end);
		if (error == 0)
			error = unjournaled_write_line(buffer, mapped, end);
		buf_release(buffer);

		/* Reports why the line could not be written. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the range's cached dirty blocks are on their way to the disk. */
	return 0;
}

/*
 * Reports whether a dirty line of the cache covers any block of a range.
 *
 * A line stays dirty, and in the disk's dirty index, from the write that
 * changed it until its write-back has completed, and a line a journal pins
 * stays dirty until the commit writes it home.  So a range with no dirty
 * line is one the disk already holds the newest copy of, for as long as no
 * one writes to it: the caller keeps writers of the range out.
 */
int
buf_range_dirty(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t line_blocks;
	uint64_t line_start;
	unsigned long irq;
	int dirty;
	int error;

	/* An empty range has no line. */
	if (count == 0)
		return 0;

	/* Resolves the range to the leaf disk the lines belong to. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return -error;

	/* Measures a line in blocks, as buf_writeback_cached() does. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* The first dirty line at or after the line holding the range's first block. */
	line_start = mapped - mapped % line_blocks;
	irq = spin_lock_irqsave(&dirty_index_lock);

	buffer = dirty_index_at_or_after(leaf, line_start);
	dirty = 0;
	if (buffer != NULL && buffer->b_block < mapped + count)
		dirty = 1;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Reports whether it falls inside the range. */
	if (dirty)
		return 1;

	/* The disk holds the newest copy of the whole range. */
	return 0;
}

/*
 * Brings the cache's lines of a range in line with the disk before a
 * transfer that bypasses the cache (O_DIRECT).
 *
 * Every dirty line the range touches is written back first; a line a
 * journal pins keeps its journaled blocks, and only the range's ordinary
 * blocks in it are written beneath the cache, as buf_writeback_cached()
 * does.  With invalidate, every line of the range is also made invalid, so
 * that the next cached read reads what the transfer wrote; a line a
 * journal still pins cannot be, and the range is refused with EBUSY.  A
 * line in transfer is waited for, one line at a time, owning no other.
 * A line the cache does not hold costs one hash lookup, BUF_GATHER_HOLD
 * of them to a hold of the cache lock.  The device is not flushed.
 */
int
buf_direct_prepare(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	int invalidate)
{
	int pinned;
	int error;

	/* A caller that only needs to know that the range is refused takes either EBUSY. */
	error = direct_prepare(disk, block, count, invalidate, &pinned);
	if (error != 0)
		return error;

	/* Succeeded: the disk holds everything the cache held of the range. */
	return 0;
}

/*
 * Writes back and drops every line of a range as buf_direct_prepare() does
 * with invalidate, and tells its two EBUSYs apart: *pinned is 1 when a line
 * a journal still pins was left, and 0 when the device answered that it
 * cannot take a write now.
 */
int
buf_direct_drop(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	int *pinned)
{
	int error;

	error = direct_prepare(disk, block, count, 1, pinned);
	if (error != 0)
		return error;

	/* Succeeded: the disk holds everything, and the cache nothing, of the range. */
	return 0;
}

/* The work of buf_direct_prepare(); *pinned tells whether EBUSY names a pinned line. */
static int
direct_prepare(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	int invalidate,
	int *pinned)
{
	struct buf *lines[BUF_GATHER_HOLD];
	struct disk *leaf;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_blocks;
	uint64_t line_start;
	unsigned found;
	unsigned held;
	unsigned index;
	unsigned long irq;
	uint64_t sequence;
	int error;

	/* No pinned line was met yet. */
	*pinned = 0;

	/* An empty range has no lines. */
	if (count == 0)
		return 0;

	/* Resolves the range to the leaf disk the lines belong to. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	end = mapped + count;
	line_start = mapped - mapped % line_blocks;
	error = 0;
	while (line_start < end) {
		/* References the lines the cache holds among the next ones. */
		found = 0;
		irq = spin_lock_irqsave(&cache_lock);

		for (held = 0; held < BUF_GATHER_HOLD && line_start < end; held++) {
			lines[found] = hash_find_locked(leaf, line_start);
			if (lines[found] != NULL) {
				refcount_get(&lines[found]->b_refs);
				lru_remove_locked(lines[found]);
				found++;
			}
			line_start += line_blocks;
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/* Brings each held line in line with the disk, one at a time. */
		for (index = 0; index < found; index++) {
			if (error != 0) {
				drop_caller_reference(lines[index]);
				continue;
			}

			/* Owns the line and waits until no transfer of it is in flight. */
			error = busy_acquire(lines[index]);
			if (error != 0) {
				drop_caller_reference(lines[index]);
				continue;
			}
			irq = spin_lock_irqsave(&lines[index]->b_lock);
			while (lines[index]->b_io_inflight) {
				sequence = waitq_sequence(&lines[index]->b_waitq);
				(void)waitq_sleep(&lines[index]->b_waitq,
				    &lines[index]->b_lock, sequence, 0, 0);
			}
			spin_unlock_irqrestore(&lines[index]->b_lock, irq);

			/* Writes what the line holds that the disk does not have yet. */
			error = buf_writeback(lines[index]);
			if (error == 0)
				error = unjournaled_write_line(lines[index], mapped, end);

			/* Leaves the line to be read again, when it holds nothing unwritten. */
			if (error == 0 && invalidate) {
				irq = spin_lock_irqsave(&lines[index]->b_lock);

				if ((lines[index]->b_flags & BUF_DIRTY) != 0) {
					error = EBUSY;
					*pinned = 1;
				} else {
					lines[index]->b_flags &= ~(BUF_VALID | BUF_ERROR);
					if (lines[index]->b_generation == UINT64_MAX)
						lines[index]->b_flags |= BUF_GENERATION_EXHAUSTED;
					lines[index]->b_generation++;
					if (lines[index]->b_generation == 0)
						lines[index]->b_generation++;
				}

				spin_unlock_irqrestore(&lines[index]->b_lock, irq);
			}
			buf_release(lines[index]);
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the disk holds everything the cache held of the range. */
	return 0;
}

/*
 * Holds a range for a write past the cache (struct buf_direct).
 *
 * The write is listed first, under cache_lock, so that from then on no line
 * of the range can be brought in; the lines already there are referenced in
 * the same hold.  They are then owned one after another in ascending block
 * order, the order every such write takes them in, so that two of them over
 * the same lines cannot wait for each other; a line's other owners never
 * wait for a second line while they own one.  Each is written as
 * buf_direct_prepare() writes it and left invalid.
 */
int
buf_direct_begin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct buf_direct *direct)
{
	struct buf *buffer;
	struct disk *leaf;
	uint64_t mapped;
	uint64_t line_blocks;
	uint64_t line_start;
	uint64_t sequence;
	unsigned long irq;
	unsigned index;
	int error;

	if (direct == NULL || count == 0)
		return EINVAL;
	kern_memset(direct, 0, sizeof(*direct));

	/* Resolves the range to the leaf disk, and to whole lines. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;
	direct->disk = leaf;
	direct->first = mapped - mapped % line_blocks;
	direct->end = mapped + count;
	if ((direct->end - direct->first + line_blocks - 1U) / line_blocks > BUF_DIRECT_LINES)
		return EINVAL;

	/* Lists the write and references the lines that are there, in one hold. */
	irq = spin_lock_irqsave(&cache_lock);
	direct->next = direct_writes;
	direct_writes = direct;
	for (line_start = direct->first; line_start < direct->end; line_start += line_blocks) {
		buffer = hash_find_locked(leaf, line_start);
		if (buffer != NULL) {
			refcount_get(&buffer->b_refs);
			lru_remove_locked(buffer);
			direct->lines[direct->found++] = buffer;
		}
	}
	spin_unlock_irqrestore(&cache_lock, irq);

	/* Owns each line, writes what it holds, and drops it. */
	for (index = 0; index < direct->found && error == 0; index++) {
		buffer = direct->lines[index];
		error = busy_acquire(buffer);
		if (error != 0)
			break;
		direct->owned = index + 1U;

		irq = spin_lock_irqsave(&buffer->b_lock);
		while (buffer->b_io_inflight) {
			sequence = waitq_sequence(&buffer->b_waitq);
			(void)waitq_sleep(&buffer->b_waitq, &buffer->b_lock, sequence, 0, 0);
		}
		spin_unlock_irqrestore(&buffer->b_lock, irq);

		error = buf_writeback(buffer);
		if (error == 0)
			error = unjournaled_write_line(buffer, mapped, direct->end);
		if (error == 0) {
			irq = spin_lock_irqsave(&buffer->b_lock);
			if ((buffer->b_flags & BUF_DIRTY) != 0) {
				error = EBUSY;
			} else {
				buffer->b_flags &= ~(BUF_VALID | BUF_ERROR);
				if (buffer->b_generation == UINT64_MAX)
					buffer->b_flags |= BUF_GENERATION_EXHAUSTED;
				buffer->b_generation++;
				if (buffer->b_generation == 0)
					buffer->b_generation++;
			}
			spin_unlock_irqrestore(&buffer->b_lock, irq);
		}
	}

	/* A line that cannot be dropped lets the whole range go. */
	if (error != 0) {
		buf_direct_end(direct);
		return error;
	}

	/* Succeeded: the range is the caller's to write. */
	return 0;
}

/*
 * Lets go of the lines of a write past the cache, unlists it and wakes the
 * threads it kept from bringing a line in; they read the disk's new bytes.
 */
void
buf_direct_end(
	struct buf_direct *direct)
{
	struct buf_direct **link;
	unsigned long irq;
	unsigned index;

	if (direct == NULL || direct->disk == NULL)
		return;

	/* Releases the owned lines and drops the references of the rest. */
	for (index = 0; index < direct->found; index++) {
		if (index < direct->owned)
			buf_release(direct->lines[index]);
		else
			drop_caller_reference(direct->lines[index]);
	}

	/* Unlists the write. */
	irq = spin_lock_irqsave(&cache_lock);
	for (link = &direct_writes; *link != NULL; link = &(*link)->next) {
		if (*link == direct) {
			*link = direct->next;
			break;
		}
	}
	waitq_wake_all(&direct_ended);
	spin_unlock_irqrestore(&cache_lock, irq);
	direct->disk = NULL;
}

/*
 * Records a completed read of an open block device and reads ahead of a
 * sequential reader.
 *
 * Only a disk whose driver moves pages itself is read ahead, only where
 * nothing else that is open on the device can see the blocks, and never
 * while a management operation has stopped read-ahead on the device.  The
 * reader never waits: a full queue just reads less ahead.
 */
void
buf_readahead_observe(
	const void *owner,
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	uint64_t bounds[BUF_READAHEAD_SPLIT_MAX + 1U];
	struct buf_readahead_job *job;
	struct buf_readahead_entry *entry;
	struct disk *leaf;
	struct disk *resolved;
	uint64_t window;
	uint64_t unit;
	uint64_t start;
	uint64_t length;
	uint64_t mapped;
	uint64_t position;
	uint64_t end;
	uint64_t boundary;
	uint64_t generation;
	uint64_t lines;
	uint64_t now;
	unsigned job_count;
	unsigned queued;
	unsigned slot;
	unsigned index;
	unsigned long irq;
	int supported;
	int private;
	int error;

	/* Reads ahead only of a page-or-smaller block size that divides a page. */
	if (!cache_initialized || owner == NULL || disk == NULL || count == 0)
		return;
	if (disk->d_block_size == 0 ||
	    disk->d_block_size > KERN_PAGE_SIZE ||
	    KERN_PAGE_SIZE % disk->d_block_size != 0)
		return;

	/* Sizes the window in whole runs, an eighth of the cache at most. */
	window = BUF_READAHEAD_BYTES;
	if (window > cache_max_bytes / 8U)
		window = cache_max_bytes / 8U;
	window -= window % BUF_READAHEAD_RUN_BYTES;
	if (window == 0)
		return;
	window /= disk->d_block_size;
	unit = BUF_READAHEAD_RUN_BYTES / disk->d_block_size;

	/* Reads ahead only through a driver that moves pages itself. */
	supported = disk_page_vector_supported(disk);
	if (!supported)
		return;

	/* Makes the workers on the first sequential reader's first read. */
	error = readahead_start();
	if (error != 0)
		return;

	/* Plans in the reader's stream what to read ahead. */
	leaf = readahead_leaf(disk);
	irq = spin_lock_irqsave(&readahead_lock);

	entry = readahead_entry(owner, disk, leaf);
	buf_readahead_plan(&entry->stream, block, count, disk->d_block_count,
	    window, unit, &start, &length);
	generation = entry->stream.generation;
	if (length != 0 && leaf->d_readahead_stops != 0) {
		buf_readahead_rewind(&entry->stream);
		length = 0;
	}
	if (length != 0)
		buf_readahead_taken(&entry->stream, start + length);

	spin_unlock_irqrestore(&readahead_lock, irq);

	if (length == 0)
		return;

	/* Reads ahead only where the blocks are the reader's alone. */
	private = disk_readahead_private(disk, start, length);
	error = 0;
	if (private)
		error = disk_resolve_range(disk, start, (uint32_t)length, &resolved, &mapped);
	if (!private || error != 0) {
		irq = spin_lock_irqsave(&readahead_lock);

		entry = readahead_current(owner, generation);
		if (entry != NULL)
			buf_readahead_rewind(&entry->stream);

		spin_unlock_irqrestore(&readahead_lock, irq);
		return;
	}

	/*
	 * Splits the window at the device's run boundaries, as a reader's runs
	 * fall, from the first whole line on.
	 */
	job_count = 0;
	end = start + length;
	position = start;
	lines = KERN_PAGE_SIZE / disk->d_block_size;
	if (mapped % lines != 0)
		position += lines - mapped % lines;
	bounds[0] = position;
	while (position < end && job_count < BUF_READAHEAD_SPLIT_MAX) {
		boundary = mapped + (position - start);
		boundary = boundary - boundary % unit + unit;
		position += boundary - (mapped + (position - start));
		if (position > end)
			position = end;
		job_count++;
		bounds[job_count] = position;
	}

	/* Each job holds the disk, taken outside the read-ahead lock. */
	for (index = 0; index < job_count; index++)
		disk_ref(disk);

	/* Queues what fits while the stream and the device still want it. */
	queued = 0;
	now = readahead_now_ns();
	irq = spin_lock_irqsave(&readahead_lock);

	entry = readahead_current(owner, generation);
	while (entry != NULL &&
	    queued < job_count &&
	    readahead_queue_count < BUF_READAHEAD_QUEUE &&
	    leaf->d_readahead_stops == 0) {
		slot = (readahead_queue_head + readahead_queue_count) % BUF_READAHEAD_QUEUE;
		job = &readahead_queue[slot];
		job->owner = owner;
		job->disk = disk;
		job->leaf = leaf;
		job->block = bounds[queued];
		job->count = (uint32_t)(bounds[queued + 1U] - bounds[queued]);
		job->generation = generation;
		job->queued_ns = now;
		readahead_queue_count++;
		queued++;
	}
	if (entry != NULL && queued < job_count)
		buf_readahead_rewind_to(&entry->stream, bounds[queued]);
	if (queued != 0)
		waitq_wake_all(&readahead_work);

	spin_unlock_irqrestore(&readahead_lock, irq);

	/* Gives back the disk for every job that did not fit. */
	for (index = queued; index < job_count; index++)
		disk_release(disk);
	stat_add(&readahead_queued, queued);
	stat_add(&readahead_full, job_count - queued);
}

/*
 * How far ahead of its reader a file system should read: BUF_FS_READAHEAD_BYTES,
 * an eighth of the cache at most, in whole runs; zero when the cache is too
 * small for read-ahead.
 */
uint64_t
buf_prefetch_window(
	void)
{
	uint64_t window;

	/* Takes the smaller bound, in whole runs. */
	window = BUF_FS_READAHEAD_BYTES;
	if (window > cache_max_bytes / 8U)
		window = cache_max_bytes / 8U;
	window -= window % BUF_READAHEAD_RUN_BYTES;

	/* Succeeded: the window. */
	return window;
}

/*
 * Reads ahead blocks a file system knows hold data it is about to read: up
 * to count blocks of disk from block, as read-ahead jobs of whole runs.
 * The blocks are the file system's own, read through the cache as its
 * reads are, so the reader-private check of a raw device does not apply;
 * a stopped device, a full queue or a disk without page lists reads less.
 * Reports how many blocks from block were queued.
 */
uint32_t
buf_prefetch(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	struct buf_readahead_job *job;
	struct disk *leaf;
	struct disk *resolved;
	uint64_t mapped;
	uint64_t unit;
	uint64_t position;
	uint64_t end;
	uint64_t next;
	uint64_t now;
	unsigned long irq;
	int error;
	int fits;

	/* Reads ahead only of a page-or-smaller block size, through a driver that moves pages. */
	if (!cache_initialized || disk == NULL || count == 0 ||
	    disk->d_block_size == 0 ||
	    disk->d_block_size > KERN_PAGE_SIZE ||
	    KERN_PAGE_SIZE % disk->d_block_size != 0 ||
	    !leaf_takes_pages(disk))
		return 0;
	error = disk_resolve_range(disk, block, count, &resolved, &mapped);
	if (error != 0 || readahead_start() != 0)
		return 0;
	leaf = readahead_leaf(disk);
	unit = BUF_READAHEAD_RUN_BYTES / disk->d_block_size;

	/* Queues one job a run of the device, until the queue is full. */
	now = readahead_now_ns();
	position = block;
	end = block + count;
	while (position < end) {
		next = position + (unit - (mapped + (position - block)) % unit);
		if (next > end)
			next = end;

		/* Each job holds the disk, taken outside the read-ahead lock. */
		disk_ref(disk);

		irq = spin_lock_irqsave(&readahead_lock);

		fits = readahead_queue_count < BUF_READAHEAD_QUEUE && leaf->d_readahead_stops == 0;
		if (fits) {
			job = &readahead_queue[(readahead_queue_head + readahead_queue_count) % BUF_READAHEAD_QUEUE];
			job->owner = NULL;
			job->disk = disk;
			job->leaf = leaf;
			job->block = position;
			job->count = (uint32_t)(next - position);
			job->generation = 0;
			job->queued_ns = now;
			readahead_queue_count++;
			waitq_wake_all(&readahead_work);
		}

		spin_unlock_irqrestore(&readahead_lock, irq);

		if (!fits) {
			disk_release(disk);
			stat_add(&readahead_full, 1);
			break;
		}
		stat_add(&readahead_queued, 1);
		position = next;
	}

	/* Succeeded: the blocks queued. */
	return (uint32_t)(position - block);
}

/*
 * Drops an open description's read-ahead stream when the description closes.
 *
 * Its queued jobs become stale and read nothing.
 */
void
buf_readahead_forget(
	const void *owner)
{
	unsigned index;
	unsigned long irq;

	/* Nothing was followed before the cache was set up. */
	if (!cache_initialized || owner == NULL)
		return;

	irq = spin_lock_irqsave(&readahead_lock);

	/* Frees the owner's entry and makes its jobs stale. */
	for (index = 0; index < BUF_READAHEAD_STREAMS; index++) {
		if (readahead_streams[index].owner != owner)
			continue;
		buf_readahead_restart(&readahead_streams[index].stream);
		readahead_streams[index].owner = NULL;
		readahead_streams[index].disk = NULL;
		readahead_streams[index].leaf = NULL;
		readahead_streams[index].used = 0;
	}

	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Stops read-ahead on a disk's physical device until buf_readahead_resume().
 *
 * The device's queued jobs are dropped and its streams restarted.  With
 * wait the caller sleeps, interruptibly, until no job runs on the device;
 * without it EBUSY reports a job still running.  Either way the stop stays
 * until the caller resumes, even when this reports an error, except that an
 * interrupted wait takes its stop back.  The caller must not hold the disk
 * registry's lock.
 */
int
buf_readahead_stop(
	struct disk *disk,
	int wait)
{
	struct disk *dropped[BUF_READAHEAD_QUEUE];
	struct buf_readahead_job *job;
	struct disk *leaf;
	unsigned dropped_count;
	unsigned kept;
	unsigned index;
	unsigned slot;
	unsigned long irq;
	uint64_t sequence;
	int busy;
	int error;

	/* A missing disk, or a cache not yet set up, has no read-ahead. */
	if (!cache_initialized || disk == NULL)
		return 0;

	/* Stops the device and takes its waiting jobs out of the queue. */
	leaf = readahead_leaf(disk);
	dropped_count = 0;
	error = 0;
	irq = spin_lock_irqsave(&readahead_lock);

	leaf->d_readahead_stops++;
	kept = 0;
	for (index = 0; index < readahead_queue_count; index++) {
		slot = (readahead_queue_head + index) % BUF_READAHEAD_QUEUE;
		job = &readahead_queue[slot];
		if (job->leaf == leaf) {
			dropped[dropped_count] = job->disk;
			dropped_count++;
			continue;
		}
		readahead_queue[(readahead_queue_head + kept) % BUF_READAHEAD_QUEUE] = *job;
		kept++;
	}
	readahead_queue_count = kept;

	/* Restarts the device's streams, so that their issued jobs are stale. */
	for (index = 0; index < BUF_READAHEAD_STREAMS; index++) {
		if (readahead_streams[index].owner != NULL &&
		    readahead_streams[index].leaf == leaf)
			buf_readahead_restart(&readahead_streams[index].stream);
	}

	/* Waits for, or reports, a job still running on the device. */
	busy = readahead_running(leaf);
	while (busy && wait) {
		sequence = waitq_sequence(&readahead_changed);
		error = waitq_sleep(&readahead_changed, &readahead_lock, sequence, 0,
		    WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			leaf->d_readahead_stops--;
			break;
		}
		error = 0;
		busy = readahead_running(leaf);
	}
	if (busy && !wait)
		error = EBUSY;

	spin_unlock_irqrestore(&readahead_lock, irq);

	/* Gives back the disks the dropped jobs held. */
	for (index = 0; index < dropped_count; index++)
		disk_release(dropped[index]);
	stat_add(&readahead_stopped, dropped_count);

	/* Reports a job still running, or an interrupted wait. */
	if (error != 0)
		return error;

	/* Succeeded: nothing reads ahead on the device until it resumes. */
	return 0;
}

/*
 * Lets read-ahead on a disk's physical device run again after
 * buf_readahead_stop().
 */
void
buf_readahead_resume(
	struct disk *disk)
{
	struct disk *leaf;
	unsigned long irq;

	/* A missing disk, or a cache not yet set up, has no read-ahead. */
	if (!cache_initialized || disk == NULL)
		return;

	leaf = readahead_leaf(disk);
	irq = spin_lock_irqsave(&readahead_lock);

	if (leaf->d_readahead_stops != 0)
		leaf->d_readahead_stops--;

	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Sets lines of a disk aside for a journal.
 *
 * The lines are kernel memory, counted as pinned, and no part of the
 * cache's cap until one is taken.
 */
int
buf_reserve_open(
	struct disk *disk,
	unsigned operation,
	unsigned commit,
	struct buf_reserve **result)
{
	struct disk *leaf;
	struct buf_reserve *reserve;
	struct buf *line;
	uint64_t mapped;
	unsigned counts[BUF_RESERVE_SHARES];
	unsigned share;
	unsigned index;
	int error;

	/* Rejects a missing disk or result. */
	if (disk == NULL || result == NULL)
		return EINVAL;
	*result = NULL;

	/* The lines are of the leaf disk that holds the blocks, and a page each. */
	error = disk_resolve_range(disk, 0, 1, &leaf, &mapped);
	if (error != 0)
		return error;
	if (leaf->d_block_size == 0 || leaf->d_block_size > KERN_PAGE_SIZE ||
	    KERN_PAGE_SIZE % leaf->d_block_size != 0)
		return EOPNOTSUPP;

	/* Makes the reserve with no line yet. */
	reserve = kern_calloc(1, sizeof(*reserve));
	if (reserve == NULL)
		return ENOMEM;
	reserve->disk = leaf;
	waitq_init(&reserve->returned, "buffer reserve");

	/* Allocates each share's lines, a header and a page at a time; a failure frees what was made. */
	counts[BUF_RESERVE_OPERATION] = operation;
	counts[BUF_RESERVE_COMMIT] = commit;
	for (share = 0; share < BUF_RESERVE_SHARES; share++) {
		for (index = 0; index < counts[share]; index++) {
			line = kern_calloc(1, sizeof(*line));
			if (line == NULL) {
				reserve_destroy(reserve);
				return ENOMEM;
			}

			error = kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &line->b_memory);
			if (error != 0) {
				kern_free(line);
				reserve_destroy(reserve);
				return ENOMEM;
			}

			line->b_data = hal_pmem_to_kernel(line->b_memory.paddr);
			line->b_reserve = reserve;
			line->b_reserve_share = share;
			line->b_hash_next = reserve->free[share];
			reserve->free[share] = line;
		}
	}

	*result = reserve;

	/* Succeeded: every line is in the reserve. */
	return 0;
}

/*
 * Gives a reserve up, freeing it now when every line is back, and otherwise
 * when the last one returns.
 */
void
buf_reserve_close(
	struct buf_reserve *reserve)
{
	unsigned long irq;
	unsigned away;

	/* Ignores a missing reserve. */
	if (reserve == NULL)
		return;

	/* Marks it closing, so that the last line to return frees it. */
	irq = spin_lock_irqsave(&cache_lock);

	reserve->closing = 1;
	away = reserve->busy[BUF_RESERVE_OPERATION] + reserve->busy[BUF_RESERVE_COMMIT];

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Frees it at once when no line is away. */
	if (away == 0)
		reserve_destroy(reserve);
}

/*
 * Lets the calling thread take lines of a share of a reserve, or none.
 */
void
buf_reserve_enter(
	struct buf_reserve_use *use,
	struct buf_reserve *reserve,
	enum buf_reserve_share share)
{
	struct thread *thread;

	/* Records what the thread may take from now on. */
	use->reserve = reserve;
	use->share = share;
	use->taken = 0;
	use->no_wait = NULL;
	use->outer = NULL;

	/* Before there are threads nothing is taken. */
	thread = thread_current();
	if (thread == NULL)
		return;

	/* Puts it over the thread's use before. */
	use->outer = thread->buf_reserve_use;
	thread->buf_reserve_use = use;
}

/*
 * Lets the calling thread wait for no line of a disk, taking what it could.
 */
void
buf_reserve_no_wait(
	struct buf_reserve_use *use,
	struct disk *disk)
{
	struct disk *leaf;
	uint64_t mapped;
	int error;

	/* Goes on with the reserve and the share of the use before. */
	buf_reserve_enter(use, NULL, BUF_RESERVE_OPERATION);
	if (use->outer != NULL) {
		use->reserve = use->outer->reserve;
		use->share = use->outer->share;
	}

	/* Names the leaf disk, whose lines the cache holds; one not found is waited for. */
	error = disk_resolve_range(disk, 0, 1, &leaf, &mapped);
	if (error == 0)
		use->no_wait = leaf;
}

/*
 * Ends a use and restores the thread's use before it.
 */
void
buf_reserve_leave(
	struct buf_reserve_use *use)
{
	struct thread *thread;

	/* Before there are threads nothing was entered. */
	thread = thread_current();
	if (thread == NULL)
		return;

	/* Lines taken without waiting are the use's before, which goes on. */
	if (use->no_wait != NULL && use->outer != NULL)
		use->outer->taken += use->taken;

	thread->buf_reserve_use = use->outer;
}

/*
 * Reports how many lines of a share are away from a reserve.
 */
unsigned
buf_reserve_busy(
	struct buf_reserve *reserve,
	enum buf_reserve_share share)
{
	unsigned long irq;
	unsigned busy;

	/* A missing reserve has no line away. */
	if (reserve == NULL)
		return 0;

	/* Reads the count under the lock that changes it. */
	irq = spin_lock_irqsave(&cache_lock);

	busy = reserve->busy[share];

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Reports the lines away. */
	return busy;
}

#ifdef KERN_TEST_CHECKPOINTS
/*
 * Stops a test build that left in the cache a reserved line which only the
 * cache holds and which is clean, unpinned and not being written: it has to
 * go back to its reserve at once.
 */
void
buf_reserve_check(
	struct buf_reserve *reserve)
{
	struct buf *buffer;
	unsigned long irq;
	unsigned long references;
	unsigned bucket;
	int idle;

	/* A missing reserve has no lines. */
	if (reserve == NULL)
		return;

	irq = spin_lock_irqsave(&cache_lock);

	for (bucket = 0; bucket < BUF_HASH_BUCKETS; bucket++) {
		for (buffer = cache_hash[bucket]; buffer != NULL; buffer = buffer->b_hash_next) {
			if (buffer->b_reserve != reserve || (buffer->b_flags & BUF_INVALID) != 0)
				continue;
			references = hal_atomic_load_relaxed(&buffer->b_refs.value);
			if (references != 1U)
				continue;
			idle = reserve_idle(buffer);
			if (idle)
				HAL_FATAL("an idle reserved line stayed in the cache");
		}
	}

	spin_unlock_irqrestore(&cache_lock, irq);
}
#endif

/*
 * Reads the sequence of a reserve's waits, before the caller looks at what
 * it would wait for.
 */
uint64_t
buf_reserve_sequence(
	struct buf_reserve *reserve)
{
	uint64_t sequence;

	/* Reads it; returns and wakes advance it under the cache lock. */
	sequence = waitq_sequence(&reserve->returned);

	/* Reports the sequence. */
	return sequence;
}

/*
 * Sleeps until a line returns to the reserve, buf_reserve_wake() is called
 * or the deadline passes, unless one of the first two happened since the
 * sequence observed.
 */
void
buf_reserve_sleep(
	struct buf_reserve *reserve,
	uint64_t observed,
	uint64_t deadline)
{
	unsigned long irq;

	/* Sleeps under the lock the returns wake under; a later sequence refuses the sleep. */
	irq = spin_lock_irqsave(&cache_lock);

	(void)waitq_sleep(&reserve->returned, &cache_lock, observed, deadline, 0);

	spin_unlock_irqrestore(&cache_lock, irq);
}

/*
 * Wakes the threads waiting for a reserve's lines, for a change they wait
 * for that returns no line.
 */
void
buf_reserve_wake(
	struct buf_reserve *reserve)
{
	unsigned long irq;

	/* Ignores a missing reserve. */
	if (reserve == NULL)
		return;

	/* Advances the sequence and wakes under the cache lock. */
	irq = spin_lock_irqsave(&cache_lock);

	waitq_wake_all(&reserve->returned);

	spin_unlock_irqrestore(&cache_lock, irq);
}

/*
 * Hashes a disk and block to a bucket.
 *
 * A line starts at a multiple of the blocks it holds, so the low bits of its
 * block are zero; multiplying by the golden ratio and keeping the top bits
 * spreads such keys over every bucket.
 */
static unsigned
buf_hash_key(
	const struct disk *disk,
	uint64_t block)
{
	uint64_t key;

	/* Mixes the disk into the block and keeps the product's top bits. */
	key = block ^ (uint64_t)((uintptr_t)disk >> 4);
	key *= 0x9e3779b97f4a7c15ULL;

	/* Reports the bucket the product's top bits name. */
	return (unsigned)(key >> (64U - BUF_HASH_BITS));
}

/* Reports the slab header size rounded to pointer alignment. */
static size_t
slab_header_size(
	void)
{
	size_t alignment;

	alignment = sizeof(void *);
	return (sizeof(struct buf_slab) + alignment - 1U) & ~(alignment - 1U);
}

/* Locates a buffer header slot inside a slab. */
static struct buf *
slab_slot(
	struct buf_slab *slab,
	unsigned slot)
{
	return (struct buf *)((uint8_t *)slab + slab_header_size()) + slot;
}

/* Unlinks a buffer from the LRU list. */
static void
lru_remove_locked(
	struct buf *buffer)
{
	/* Ignores a buffer that is not on the list. */
	if (!buffer->b_on_lru)
		return;

	/* Splices the buffer out, fixing the ends. */
	if (buffer->b_lru_prev != NULL)
		buffer->b_lru_prev->b_lru_next = buffer->b_lru_next;
	else
		lru_head = buffer->b_lru_next;
	if (buffer->b_lru_next != NULL)
		buffer->b_lru_next->b_lru_prev = buffer->b_lru_prev;
	else
		lru_tail = buffer->b_lru_prev;
	buffer->b_lru_prev = NULL;
	buffer->b_lru_next = NULL;
	buffer->b_on_lru = 0;
}

/* Puts a buffer at the recently-used head of the LRU list. */
static void
lru_add_locked(
	struct buf *buffer)
{
	/* Moves a listed buffer rather than linking it twice. */
	if (buffer->b_on_lru)
		lru_remove_locked(buffer);

	/* Links at the head. */
	buffer->b_lru_prev = NULL;
	buffer->b_lru_next = lru_head;
	if (lru_head != NULL)
		lru_head->b_lru_prev = buffer;
	else
		lru_tail = buffer;
	lru_head = buffer;
	buffer->b_on_lru = 1;
}

/* Unlinks a buffer from its hash bucket. */
static void
hash_remove_locked(
	struct buf *buffer)
{
	struct buf **link;
	unsigned bucket;

	bucket = buf_hash_key(buffer->b_disk, buffer->b_block);
	for (link = &cache_hash[bucket]; *link != NULL;
	     link = &(*link)->b_hash_next) {
		if (*link == buffer) {
			*link = buffer->b_hash_next;
			buffer->b_hash_next = NULL;
			return;
		}
	}
}

/* Finds the live buffer for a disk block in the hash table. */
static struct buf *
hash_find_locked(
	struct disk *disk,
	uint64_t block)
{
	struct buf *buffer;
	unsigned bucket;

	/* Searches the bucket, skipping buffers being evicted. */
	bucket = buf_hash_key(disk, block);
	for (buffer = cache_hash[bucket]; buffer != NULL;
	     buffer = buffer->b_hash_next) {
		if (buffer->b_disk == disk &&
		    buffer->b_block == block &&
		    !(buffer->b_flags & BUF_INVALID))
			return buffer;
	}

	return NULL;
}

/* Adds to a statistics counter atomically. */
static void
stat_add(
	volatile uint64_t *counter,
	uint64_t value)
{
	(void)atomic_u64_fetch_add_relaxed(counter, value);
}

/*
 * Reserves bytes under the cap, reclaiming once when they do not fit.
 *
 * Bytes a reader or writer needs now (needed) are admitted past the cap
 * and past the shared budget's limit under memory pressure, so that the
 * pressure slows cached I/O instead of failing it; reclaim trims the cache
 * again once the line is idle.
 */
static int
reserve_bytes(
	size_t size,
	int metadata,
	int needed)
{
	enum cache_memory_kind kind;
	size_t reclaimed;
	int error;
	int above_floor;
	unsigned attempt;
	unsigned long irq;

	/* Reserves shared ownership before the component cap and physical allocation. */
	kind = metadata ? CACHE_MEMORY_BUF_META : CACHE_MEMORY_BUF_DATA;
	if (cache_memory_reserve != NULL) {
		error = cache_memory_reserve(kind, size, !needed);

		/* Retries once after general clean-cache reclaim frees bytes. */
		if (error != 0 && cache_memory_reclaim != NULL) {
			reclaimed = cache_memory_reclaim(size);
			if (reclaimed != 0)
				error = cache_memory_reserve(kind, size, !needed);
		}

		/*
		 * General reclaim retires clean file pages first, which leaves
		 * an exhausted buffer share stuck while total cache stays above
		 * the soft target.  When free memory still clears the physical
		 * floor, evict clean buffer lines directly before taking
		 * cache_admission and try one last time.  Skip direct eviction
		 * when below the floor (or when the floor query is absent),
		 * because freeing a line would still be refused and would only
		 * drain the cache; a concurrent drop in free memory between
		 * the check and the retry costs at most one line.
		 */
		if (error != 0 && !needed && cache_memory_above_floor != NULL) {
			above_floor = cache_memory_above_floor(size);
			if (above_floor) {
				reclaimed = buf_reclaim(size, 0);
				if (reclaimed != 0)
					error = cache_memory_reserve(kind, size, 1);
			}
		}

		/* Gives up when the shared budget still refuses admission. */
		if (error != 0)
			return error;
	}

	/* Reserves reclaimed space before another allocator can claim it. */
	mutex_lock(&cache_admission);

	/* Tries before and after one clean reclaim pass; never waits on busy buffers. */
	for (attempt = 0; attempt < 2U; attempt++) {
		irq = spin_lock_irqsave(&cache_lock);
		if (needed ||
		    (cache_current_bytes <= cache_max_bytes &&
		    cache_reserved_bytes <= cache_max_bytes - cache_current_bytes &&
		    (uint64_t)size <= cache_max_bytes - cache_current_bytes -
		    cache_reserved_bytes)) {
			cache_reserved_bytes += size;
			spin_unlock_irqrestore(&cache_lock, irq);
			mutex_unlock(&cache_admission);
			return 0;
		}

		spin_unlock_irqrestore(&cache_lock, irq);
		if (buf_reclaim(size, 0) == 0)
			break;
	}

	mutex_unlock(&cache_admission);

	/* Returns shared credit when the component cap cannot admit ownership. */
	if (cache_memory_cancel != NULL)
		cache_memory_cancel(kind, size);

	/* Reports that the bytes do not fit. */
	stat_add(&stat_capacity_failures, 1);
	return ENOMEM;
}

/* Gives back a reservation that was not committed. */
static void
cancel_reservation(
	size_t size,
	int metadata)
{
	enum cache_memory_kind kind;
	unsigned long irq;

	/* Takes the bytes off the cache's own reservation. */
	irq = spin_lock_irqsave(&cache_lock);

	if (cache_reserved_bytes >= size)
		cache_reserved_bytes -= size;

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Names the budget the bytes were reserved from. */
	kind = CACHE_MEMORY_BUF_DATA;
	if (metadata)
		kind = CACHE_MEMORY_BUF_META;

	/* Tells the shared budget that the reservation is gone. */
	if (cache_memory_cancel != NULL)
		cache_memory_cancel(kind, size);
}

/* Converts a reservation into data or metadata usage. */
static void
commit_reservation(
	size_t size,
	int metadata)
{
	enum cache_memory_kind kind;
	unsigned long irq;

	/* Moves the bytes from reserved to resident in the cache. */
	irq = spin_lock_irqsave(&cache_lock);

	cache_reserved_bytes -= size;
	cache_current_bytes += size;
	if (metadata)
		cache_metadata_bytes += size;
	else
		cache_data_bytes += size;

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Names the budget the bytes were reserved from. */
	kind = CACHE_MEMORY_BUF_DATA;
	if (metadata)
		kind = CACHE_MEMORY_BUF_META;

	/* Tells the shared budget that the reservation became memory. */
	if (cache_memory_commit != NULL)
		cache_memory_commit(kind, size);
}

/* Allocates page-aligned physical memory reserved against the cap (past it when needed). */
static int
alloc_pmem(
	size_t size,
	struct kern_pmem *memory,
	int metadata,
	int needed)
{
	size_t reserved;
	int error;

	/* Reserves the page-rounded size first. */
	if (size > SIZE_MAX - (KERN_PAGE_SIZE - 1U))
		return ENOMEM;
	reserved = (size + KERN_PAGE_SIZE - 1U) &
	    ~(size_t)(KERN_PAGE_SIZE - 1U);
	error = reserve_bytes(reserved, metadata, needed);
	if (error != 0)
		return ENOMEM;
	memory->size = reserved;

	/* Claims the pages above the floor of the frames, which a line is as much as a user's frame. */
	if (vm_phys_take(reserved / KERN_PAGE_SIZE, VM_PHYS_FLOOR_FRAME) != 0) {
		cancel_reservation(reserved, metadata);
		stat_add(&stat_physical_failures, 1);
		return ENOMEM;
	}
	error = hal_pmem_alloc(reserved, KERN_PAGE_SIZE, &memory->paddr);
	if (error != HAL_OK) {
		vm_phys_cancel(reserved / KERN_PAGE_SIZE);
		cancel_reservation(reserved, metadata);
		if (error == HAL_ERR_NOMEM) {
			stat_add(&stat_physical_failures, 1);
			return ENOMEM;
		}

		/* Any other failure is the memory's, not the demand's. */
		return EIO;
	}

	vm_phys_settle(reserved / KERN_PAGE_SIZE);

	/*
	 * HAL reports the actual page-rounded allocation.  Keep the hard cap
	 * exact even for a host fixture or architecture with different
	 * rounding.
	 */
	if (memory->size > reserved) {
		error = reserve_bytes(memory->size - reserved, metadata, needed);
		if (error != 0) {
			if (hal_pmem_free(&memory->paddr, memory->size) != HAL_OK)
				HAL_FATAL("buffer allocation rollback failed");
			vm_phys_freed(memory->size / KERN_PAGE_SIZE);
			cancel_reservation(reserved, metadata);
			return ENOMEM;
		}
	} else if (memory->size < reserved) {
		cancel_reservation(reserved - memory->size, metadata);
	}

	/* Reports the reserved allocation. */
	return 0;
}

/* Adds one slab of buffer headers, past the cap when a line is needed now. */
static int
slab_grow(
	int needed)
{
	struct kern_pmem memory;
	struct buf_slab *slab;
	size_t header;
	size_t charged;
	unsigned capacity;
	int error;
	int inserted;
	unsigned long irq;

	header = slab_header_size();

	/* Rejects a failed allocation or a slab the free mask cannot cover. */
	error = alloc_pmem(BUF_SLAB_BYTES, &memory, 1, needed);
	if (error != 0)
		return error;
	charged = memory.size;
	capacity = (unsigned)((BUF_SLAB_BYTES - header) / sizeof(struct buf));
	if (capacity == 0 || capacity > BUF_SLAB_SLOTS_MAX) {
		if (hal_pmem_free(&memory.paddr, memory.size) != HAL_OK)
			HAL_FATAL("buffer slab rollback failed");
		vm_phys_freed(memory.size / KERN_PAGE_SIZE);
		cancel_reservation(charged, 1);
		return EOVERFLOW;
	}

	/* Clears the page and records the memory the slab came from. */
	kern_memset(hal_pmem_to_kernel(memory.paddr), 0, BUF_SLAB_BYTES);
	slab = hal_pmem_to_kernel(memory.paddr);
	slab->memory = memory;

	/* Counts the page as the cache's metadata. */
	commit_reservation(memory.size, 1);

	/* Publishes the slab with every slot free; the capacity was checked above. */
	irq = spin_lock_irqsave(&cache_lock);

	inserted = buf_slab_insert(&slab_index, &slab->record, capacity);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* A capacity the index refuses cannot happen after the check above. */
	if (inserted != 0)
		HAL_FATAL("buffer slab capacity refused");

	/* Succeeded: the slab's headers can be taken. */
	return 0;
}

/* Takes a zeroed buffer header from the slabs, growing them when full (past the cap when needed). */
static struct buf *
alloc_metadata(
	int needed)
{
	struct buf_slab_record *record;
	struct buf_slab *slab;
	struct buf *buffer;
	unsigned long irq;
	unsigned slot;
	int taken;
	int error;

	/* Retries after growing until a slot is taken or growth fails. */
	for (;;) {
		/* Takes a free slot from the first slab that has one, in a constant number of steps. */
		irq = spin_lock_irqsave(&cache_lock);

		taken = buf_slab_take(&slab_index, &record, &slot);

		spin_unlock_irqrestore(&cache_lock, irq);

		/* A slot was taken: the header in it is the caller's. */
		if (taken == 0)
			break;

		/* No slab has a free slot: adds one, or gives up when memory is short. */
		error = slab_grow(needed);
		if (error != 0)
			return NULL;
	}

	/* Clears the header and records the slot it came from. */
	slab = (struct buf_slab *)record;
	buffer = slab_slot(slab, slot);
	kern_memset(buffer, 0, sizeof(struct buf));
	buffer->b_slab = slab;
	buffer->b_slab_slot = slot;

	/* Succeeded: a zeroed header. */
	return buffer;
}

/* Returns a buffer header to its slab, retiring a slab the index lets go of. */
static void
free_metadata(
	struct buf *buffer)
{
	struct buf_slab *slab;
	unsigned slot;
	struct kern_pmem release;
	int free_slab;
	size_t released_bytes;
	unsigned long irq;

	slab = buffer->b_slab;
	slot = buffer->b_slab_slot;

	/* Ignores a header that is not in a slab. */
	if (slab == NULL)
		return;

	/*
	 * Gives the slot back; a slab left with no header in use beyond the
	 * spare the index keeps has left the index, and its page is retired.
	 */
	irq = spin_lock_irqsave(&cache_lock);

	free_slab = buf_slab_put(&slab_index, &slab->record, slot);
	if (free_slab == 1) {
		release = slab->memory;
		cache_current_bytes -= release.size;
		cache_metadata_bytes -= release.size;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Releases the slab memory unlocked. */
	if (free_slab == 1) {
		released_bytes = release.size;
		if (hal_pmem_free(&release.paddr, release.size) != HAL_OK)
			HAL_FATAL("buffer metadata retirement failed");
		vm_phys_freed(release.size / KERN_PAGE_SIZE);
		if (cache_memory_release != NULL)
			cache_memory_release(CACHE_MEMORY_BUF_META, released_bytes);
	}
}

/* Frees a buffer's data, disk reference, and header. */
static void
free_buffer(
	struct buf *buffer)
{
	struct kern_pmem memory;
	size_t size;
	struct disk *disk;
	unsigned long irq;

	/* A reserved line keeps its header and page for its reserve. */
	if (buffer->b_reserve != NULL) {
		reserve_give_back(buffer);
		return;
	}

	memory = buffer->b_memory;
	size = memory.size;
	disk = buffer->b_disk;

	/* Frees the data and un-accounts it. */
	if (size != 0) {
		if (hal_pmem_free(&memory.paddr, memory.size) != HAL_OK)
			HAL_FATAL("buffer data retirement failed");
		vm_phys_freed(size / KERN_PAGE_SIZE);
		if (cache_memory_release != NULL)
			cache_memory_release(CACHE_MEMORY_BUF_DATA, size);
		irq = spin_lock_irqsave(&cache_lock);
		cache_current_bytes -= size;
		cache_data_bytes -= size;
		spin_unlock_irqrestore(&cache_lock, irq);
	}

	/* Drops the disk pin and the header. */
	if (disk != NULL)
		disk_buffer_release(disk);
	free_metadata(buffer);
}

/* Marks a buffer busy, waiting for the current holder to release it. */
static int
busy_acquire(
	struct buf *buffer)
{
	unsigned long irq;
	uint64_t sequence;
	int error;

	/* Retries until the busy flag is taken. */
	for (;;) {
		irq = spin_lock_irqsave(&buffer->b_lock);
		if (!buffer->b_busy) {
			buffer->b_busy = 1;
			spin_unlock_irqrestore(&buffer->b_lock, irq);
			return 0;
		}

		stat_add(&stat_waits, 1);

		/* A thread sleeps for the release; early boot spins. */
		if (thread_current() != NULL) {
			sequence = waitq_sequence(&buffer->b_waitq);
			error = waitq_sleep(&buffer->b_waitq, &buffer->b_lock,
			    sequence, 0, 0);
			spin_unlock_irqrestore(&buffer->b_lock, irq);
			if (error != 0 && error != EAGAIN)
				return error;
		} else {
			spin_unlock_irqrestore(&buffer->b_lock, irq);
			hal_compiler_barrier();
		}
	}
}

/*
 * Brings in the lines of a range that is to be written pinned, and holds a
 * reference to each, so that none leaves the cache before the write.  A
 * line the range does not cover whole is read.  A range in one line, or in
 * more than BUF_PINNED_LINES, is left to the write itself.  The caller
 * drops the *held references whatever this answers.
 */
static int
pinned_lines_hold(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct buf **lines,
	unsigned *held)
{
	struct disk *leaf;
	struct buf *buffer;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_blocks;
	uint64_t line_start;
	int full;
	int error;

	/* Resolves the range to the leaf disk. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;
	line_start = mapped - mapped % line_blocks;
	end = mapped + count;

	/* One line is written whole or not at all; too many are not held. */
	if (end - line_start <= line_blocks || end - line_start > BUF_PINNED_LINES * line_blocks)
		return 0;

	/* Holds each line, read first unless the range covers all of it. */
	for (; line_start < end; line_start += line_blocks) {
		full = 0;
		if (line_start >= mapped && line_start + line_blocks <= end)
			full = 1;
		error = acquire_line(leaf, line_start, !full, &buffer);
		if (error != 0)
			return error;
		refcount_get(&buffer->b_refs);
		buf_release(buffer);
		lines[*held] = buffer;
		*held += 1U;
	}

	/* Succeeded: the write finds every line. */
	return 0;
}

/* Drops a caller reference without touching the busy flag. */
static void
drop_caller_reference(
	struct buf *buffer)
{
	struct buf *returned;
	unsigned long irq;

	returned = NULL;
	irq = spin_lock_irqsave(&cache_lock);

	put_reference_locked(buffer, &returned);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* A reserved line left idle goes back to its reserve. */
	release_returned(returned);
}

/* Reads a buffer's data from the disk unless it is already valid. */
static int
read_buffer(
	struct buf *buffer)
{
	int error;
	unsigned long irq;

	/* A valid buffer needs no read. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	if (buffer->b_flags & BUF_VALID) {
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		return 0;
	}

	/* Reads unlocked with the I/O state published. */
	buffer->b_io_state = BUF_IO_READING;
	buffer->b_io_inflight = 1;

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	stat_add(&stat_read_bios, 1);
	error = disk_read_direct(buffer->b_disk, buffer->b_block,
	    buffer->b_block_count, buffer->b_data);

	/* Records the outcome and wakes the waiters. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_io_state = BUF_IO_IDLE;
	buffer->b_io_inflight = 0;
	buffer->b_error = error;
	if (error == 0) {
		buffer->b_flags |= BUF_VALID;
		buffer->b_flags &= ~BUF_ERROR;
	} else {
		buffer->b_flags &= ~BUF_VALID;
		buffer->b_flags |= BUF_ERROR;
	}

	waitq_wake_all(&buffer->b_waitq);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports why the read failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads from the disk the blocks of count from offset whose copy in a valid
 * line may be older than the disk's (b_skipped).  They stay marked: a claim's
 * owner may write them again, and the line is written without them.  The
 * caller is the line's busy owner.
 */
static int
read_skipped(
	struct buf *buffer,
	uint64_t offset,
	uint64_t count)
{
	uint8_t *data;
	uint32_t skipped;
	uint32_t first;
	uint32_t run;
	int error;

	/* Most lines have none. */
	if (buffer->b_skipped == 0)
		return 0;

	/* Reads each run into its place; none of these blocks waits to be written. */
	skipped = buffer->b_skipped & buf_unjournaled_bits(offset, count);
	first = 0;
	for (;;) {
		run = buf_unjournaled_next_run(skipped, &first);
		if (run == 0)
			break;
		data = (uint8_t *)buffer->b_data + (size_t)first * buffer->b_disk->d_block_size;
		error = disk_read_direct(buffer->b_disk, buffer->b_block + first, run, data);
		if (error != 0)
			return error;
		first += run;
	}

	/* Succeeded: the blocks read as the disk has them. */
	return 0;
}

/*
 * Reports whether a write past the cache holds the line that begins at a
 * block of a disk.  The caller holds cache_lock.
 */
static int
direct_claims_locked(
	const struct disk *disk,
	uint64_t block)
{
	const struct buf_direct *direct;

	for (direct = direct_writes; direct != NULL; direct = direct->next) {
		if (direct->disk == disk && block >= direct->first && block < direct->end)
			return 1;
	}

	/* No write holds it. */
	return 0;
}

/*
 * Waits for a write past the cache to end; early boot spins.  The caller
 * holds cache_lock with *irq, and holds it again on return.
 */
static int
direct_wait_locked(
	unsigned long *irq)
{
	uint64_t sequence;
	int error;

	stat_add(&stat_waits, 1);
	if (thread_current() == NULL) {
		spin_unlock_irqrestore(&cache_lock, *irq);
		hal_compiler_barrier();
		*irq = spin_lock_irqsave(&cache_lock);
		return 0;
	}
	sequence = waitq_sequence(&direct_ended);
	error = waitq_sleep(&direct_ended, &cache_lock, sequence, 0, 0);
	if (error != 0 && error != EAGAIN)
		return error;

	/* Succeeded: a write ended. */
	return 0;
}

/* Acquires one referenced line, with no other line ownership while waiting. */
static int
acquire_line(
	struct disk *disk,
	uint64_t block,
	int read_data,
	struct buf **result)
{
	struct buf *buffer;
	int error;

	/* Prepares the reference before taking busy ownership; the caller needs this line now. */
	error = reference_line(disk, block, 1, &buffer);
	if (error != 0)
		return error;
	error = busy_acquire(buffer);
	if (error != 0) {
		drop_caller_reference(buffer);
		return error;
	}

	/* Fills a missing line only when the caller needs its previous contents. */
	if (read_data) {
		error = read_buffer(buffer);
		if (error != 0) {
			buf_release(buffer);
			return error;
		}
	}

	*result = buffer;

	/* Returns the single busy line. */
	return 0;
}

/*
 * Pins a line without taking busy ownership or performing its data I/O.
 *
 * A line the caller needs now (needed) is not refused for memory pressure:
 * when the cache cannot grow, an idle clean line is taken over, and
 * without one the line is allocated past the cap.  Only the physical
 * allocation failing still reports ENOMEM.
 */
static int
reference_line(
	struct disk *disk,
	uint64_t block,
	int needed,
	struct buf **result)
{
	struct buf *buffer;
	struct buf *candidate;
	uint64_t line_bytes;
	uint64_t line_blocks;
	uint64_t line_block;
	uint64_t remaining;
	int error;
	unsigned bucket;
	unsigned long irq;
	struct kern_pmem memory;
	int pressed;
	int reserved;
	unsigned relief;
	int writeback_failed;

	candidate = NULL;
	pressed = 0;
	relief = 0;
	writeback_failed = 0;

	/* Rejects a missing disk or result, or a disk without a block size. */
	if (disk == NULL || result == NULL || disk->d_block_size == 0)
		return EINVAL;

	/* Lines are one page or one block; the block size must divide evenly. */
	if (disk->d_block_size > KERN_PAGE_SIZE)
		line_bytes = disk->d_block_size;
	else
		line_bytes = KERN_PAGE_SIZE;
	if ((disk->d_block_size & (disk->d_block_size - 1U)) != 0 ||
	    line_bytes % disk->d_block_size != 0)
		return EOPNOTSUPP;
	line_blocks = line_bytes / disk->d_block_size;
	line_block = block - block % line_blocks;
	remaining = disk->d_block_count - line_block;
	if (remaining < line_blocks)
		line_blocks = remaining;

	/* Looks the line up, inserting a new one when it is missing. */
	for (;;) {
		irq = spin_lock_irqsave(&cache_lock);
		buffer = hash_find_locked(disk, line_block);
		if (buffer != NULL) {
			/* A hit: references it and discards any prepared candidate. */
			refcount_get(&buffer->b_refs);
			lru_remove_locked(buffer);
			spin_unlock_irqrestore(&cache_lock, irq);
			stat_add(&stat_hits, 1);
			if (candidate != NULL)
				free_buffer(candidate);
			*result = buffer;
			return 0;
		}

		/* A write past the cache holds the line's place: no copy of it is made until it ends. */
		if (direct_claims_locked(disk, line_block)) {
			error = direct_wait_locked(&irq);
			spin_unlock_irqrestore(&cache_lock, irq);
			if (error != 0) {
				if (candidate != NULL)
					free_buffer(candidate);
				return error;
			}
			continue;
		}

		/*
		 * A miss in a full cache takes over the least recently used
		 * idle line of the same disk and size instead of freeing one
		 * line and allocating another.
		 */
		if (candidate == NULL) {
			buffer = recycle_line_locked(disk, line_block, line_blocks, line_bytes, pressed);
			if (buffer != NULL) {
				spin_unlock_irqrestore(&cache_lock, irq);
				stat_add(&stat_misses, 1);
				stat_add(&stat_evictions, 1);
				*result = buffer;
				return 0;
			}
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/*
		 * A miss: prepares a candidate line unlocked.  A needed line
		 * refused for memory goes around once more under pressure, to
		 * take over an idle line or to allocate past the cap.  A thread
		 * that entered a journal's reserve takes one of its lines, header
		 * and memory, when both are refused.
		 */
		if (candidate == NULL) {
			reserved = 0;
			candidate = alloc_metadata(pressed);
			if (candidate == NULL && needed && !pressed) {
				pressed = 1;
				continue;
			}

			/* A needed line refused a header under pressure takes a reserved line, if the thread may. */
			if (candidate == NULL && needed) {
				candidate = reserve_take(disk);
				if (candidate != NULL)
					reserved = 1;
			}

			/* A needed line refused a header even under pressure makes memory and looks again, a bounded number of times. */
			if (candidate == NULL && needed && relief < BUF_NEEDED_RELIEF_TRIES) {
				relief++;
				relieve_needed_line(disk, (size_t)line_bytes, &relief, &writeback_failed);
				continue;
			}

			/* Reports that no header could be had even under pressure. */
			if (candidate == NULL)
				return ENOMEM;

			/* A reserved line has its memory; another allocates the memory it will hold. */
			error = 0;
			if (!reserved) {
				error = alloc_pmem(
					(size_t)(line_blocks * disk->d_block_size),
					&memory,
					0,
					pressed);

				/* Gives the header back when the line's memory could not be had. */
				if (error != 0) {
					free_metadata(candidate);
					candidate = NULL;
				}
			}

			/* A needed line refused for memory goes around once more under pressure. */
			if (error == ENOMEM && needed && !pressed) {
				pressed = 1;
				continue;
			}

			/* A needed line refused memory under pressure takes a reserved line, if the thread may. */
			if (error == ENOMEM && needed) {
				candidate = reserve_take(disk);
				if (candidate != NULL) {
					reserved = 1;
					error = 0;
				}
			}

			/* A needed line refused memory even under pressure makes memory and looks again, a bounded number of times. */
			if (error == ENOMEM && needed && relief < BUF_NEEDED_RELIEF_TRIES) {
				relief++;
				relieve_needed_line(disk, (size_t)line_bytes, &relief, &writeback_failed);
				continue;
			}

			/* Reports why the line's memory could not be had. */
			if (error != 0)
				return error;

			/* Accounts the memory of an ordinary line; a reserved line's is its reserve's. */
			if (!reserved) {
				commit_reservation(memory.size, 0);
				candidate->b_size = memory.size;
				candidate->b_memory = memory;
				candidate->b_data = hal_pmem_to_kernel(memory.paddr);
			}

			candidate->b_block = line_block;
			candidate->b_block_count = (uint32_t)line_blocks;
			error = disk_buffer_acquire(disk);
			if (error != 0) {
				free_buffer(candidate);
				return error;
			}

			candidate->b_disk = disk;
			refcount_init(&candidate->b_refs, 2);
			spin_init(&candidate->b_lock, LOCK_RANK_BUF, "buffer");
			waitq_init(&candidate->b_waitq, "buffer state");
			candidate->b_busy = 0;
		}

		/* Inserts the candidate unless another thread won the race or a write past the cache came. */
		irq = spin_lock_irqsave(&cache_lock);
		if (hash_find_locked(disk, line_block) != NULL ||
		    direct_claims_locked(disk, line_block)) {
			spin_unlock_irqrestore(&cache_lock, irq);
			continue;
		}

		bucket = buf_hash_key(disk, line_block);
		candidate->b_hash_next = cache_hash[bucket];
		cache_hash[bucket] = candidate;
		spin_unlock_irqrestore(&cache_lock, irq);
		stat_add(&stat_misses, 1);
		stat_add(&stat_buffers, 1);
		*result = candidate;
		return 0;
	}
}

/*
 * Makes memory for a line the caller needs now, after the cache could
 * neither take over an idle line nor allocate one even past the cap.
 *
 * Frees idle clean lines near the LRU tail, whose memory the line can
 * take; failing that writes back a dirty idle line of the same disk, which
 * the next look takes over once it is clean; failing that wakes the
 * page-out worker and waits for memory to be freed, at most the worker's
 * short wait.  The caller may hold a file system's locks (a journal
 * commit holds the mount's), so nothing here waits for a file's pages to
 * be written: the line written back is one of the disk the caller writes
 * itself, and the wait ends on time when the worker, which frees private
 * pages to swap first, is held up writing a file.  A write-back that fails
 * is not tried again for the same line (*writeback_failed), so that a
 * failing disk does not take a synchronous write on every try.  A caller
 * that owns the VM metadata lock, which the worker needs, that runs before
 * threads, or that is the worker itself does not wait.  One that entered
 * buf_reserve_no_wait() for the disk only frees idle clean lines, and *relief
 * ends its tries after the next look.
 */
static void
relieve_needed_line(
	struct disk *disk,
	size_t line_bytes,
	unsigned *relief,
	int *writeback_failed)
{
	struct thread *thread;
	struct buf *dirty;
	size_t freed;
	int owned;
	int worker;
	int error;

	/* Frees idle clean lines, whose memory a new line can take. */
	freed = buf_reclaim(line_bytes, 0);

	/* A thread that does not wait looks once more and no further. */
	thread = thread_current();
	if (thread != NULL && thread->buf_reserve_use != NULL && thread->buf_reserve_use->no_wait == disk) {
		*relief = BUF_NEEDED_RELIEF_TRIES;
		return;
	}

	/* The next look takes what was freed. */
	if (freed != 0)
		return;

	/* Takes a dirty idle line of the disk that can be written, unless a write-back failed already. */
	dirty = NULL;
	if (!*writeback_failed)
		dirty = relief_dirty_reference(disk);

	/* Writes it back, so that the next look takes it over or frees it. */
	if (dirty != NULL) {
		error = busy_acquire(dirty);
		if (error != 0) {
			drop_caller_reference(dirty);
			*writeback_failed = 1;
			return;
		}

		error = buf_writeback(dirty);
		buf_release(dirty);
		if (error == 0)
			return;
		*writeback_failed = 1;
	}

	/* Does not wait under the VM metadata lock, which the page-out worker needs. */
	owned = vm_metadata_owned();
	if (owned)
		return;

	/* Does not wait before there are threads to sleep. */
	if (thread == NULL)
		return;

	/* Does not wait for itself: the page-out worker reclaiming a file's page can come here. */
	worker = vm_reclaim_current_is_pageout();
	if (worker)
		return;

	/* Wakes the page-out worker and waits briefly for it to free memory. */
	vm_reclaim_wait_free();
}

/*
 * References a dirty line of the disk that a write-back could make clean
 * now: idle, unpinned, not being written, and not marked with an earlier
 * write's error, on a disk whose medium is still there.  Looks at no more
 * than BUF_WRITEBACK_SCAN lines, in the order they became dirty.
 */
static struct buf *
relief_dirty_reference(
	struct disk *disk)
{
	struct buf *candidate;
	unsigned long irq;
	unsigned seen;

	/* A disk whose medium is gone takes no write. */
	if (disk->d_media_revoked != 0)
		return NULL;

	/* Walks the disk's dirty lines for one a write-back can take; the fields are hints until it is busy. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	candidate = disk->d_dirty_buffers;
	for (seen = 0; candidate != NULL && seen < BUF_WRITEBACK_SCAN; seen++) {
		if (candidate->b_journal_pin == 0 &&
		    refcount_load(&candidate->b_refs) == 1 &&
		    !candidate->b_busy &&
		    !candidate->b_io_inflight &&
		    (candidate->b_flags & BUF_ERROR) == 0) {
			refcount_get(&candidate->b_refs);
			break;
		}
		candidate = candidate->b_device_dirty_next;
	}
	if (seen == BUF_WRITEBACK_SCAN)
		candidate = NULL;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Nothing can be written now. */
	if (candidate == NULL)
		return NULL;

	/* Takes the line off the LRU, as dirty_reference() does, under the lower-ranked cache lock. */
	irq = spin_lock_irqsave(&cache_lock);

	lru_remove_locked(candidate);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Succeeded: the caller holds a reference to the line. */
	return candidate;
}

/* Drops busy ownership before releasing every prepared reference. */
static void
release_run(
	struct buf **lines,
	unsigned count,
	unsigned busy)
{
	unsigned index;

	/*
	 * Releases acquired lines and then the references without ownership.
	 * A NULL slot is a cached line a prefetch reads into the bucket page;
	 * the run holds nothing of it.
	 */
	for (index = 0; index < count; index++) {
		if (lines[index] == NULL)
			continue;
		if (index < busy)
			buf_release(lines[index]);
		else
			drop_caller_reference(lines[index]);
	}
}

/* Publishes one line's confirmed completion or retains its retryable contents. */
static void
finish_run_line(
	struct buf *buffer,
	uint64_t generation,
	int write,
	int error)
{
	unsigned long irq;

	/* Changes completion state while preserving a newer dirty generation. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_io_state = BUF_IO_IDLE;
	buffer->b_io_inflight = 0;
	buffer->b_error = error;
	if (write) {
		if (error == 0 && generation == buffer->b_dirty_generation) {
			buffer->b_flags &= ~(BUF_DIRTY | BUF_ERROR);
			buffer->b_unjournaled = 0;
			origin_clear_locked(buffer);
			buffer->b_failures[0] = 0;
			buffer->b_failures[1] = 0;
			buffer->b_skipped = 0;
			dirty_clear(buffer);
			stat_add(&cache_dirty_bytes, (uint64_t)-(int64_t)buffer->b_size);
		} else if (error != 0) {
			buffer->b_flags |= BUF_DIRTY | BUF_VALID | BUF_ERROR;
			stat_add(&stat_writeback_errors, 1);
		}
	} else if (error == 0) {
		buffer->b_flags |= BUF_VALID;
		buffer->b_flags &= ~BUF_ERROR;
	} else {
		buffer->b_flags &= ~BUF_VALID;
		buffer->b_flags |= BUF_ERROR;
	}

	waitq_wake_all(&buffer->b_waitq);

	spin_unlock_irqrestore(&buffer->b_lock, irq);
}

/*
 * Transfers full adjacent lines using caller storage, without a staging pool.
 *
 * A disk whose driver moves physical pages gets runs of up to
 * BUF_RUN_PAGE_LINES lines sent straight to and from the lines' own pages;
 * any other disk, or a run whose bookkeeping cannot be allocated, gets the
 * runs of up to BUF_RUN_LINES lines through the caller's storage as before.
 */
static int
transfer_run(
	struct disk *disk,
	uint64_t block,
	uint64_t remaining,
	void *data,
	int write,
	uint32_t *transferred,
	const struct io_context *context)
{
	struct buf *lines[BUF_RUN_LINES];
	uint64_t generations[BUF_RUN_LINES];
	struct buf_run_scratch *scratch;
	uint64_t line_blocks;
	int supported;
	int error;

	/*
	 * A range shorter than two whole page-sized lines goes by the
	 * single-line path, so it neither asks the driver about page lists
	 * (the disk registry lock) nor takes run bookkeeping from the heap.
	 * Larger lines and odd sizes are left to transfer_run_lines.
	 */
	if (disk->d_block_size != 0 && disk->d_block_size <= KERN_PAGE_SIZE &&
	    (disk->d_block_size & (disk->d_block_size - 1U)) == 0) {
		line_blocks = KERN_PAGE_SIZE / disk->d_block_size;
		if (block % line_blocks != 0 || remaining / line_blocks < 2U) {
			*transferred = 0;
			run_record(0, IO_BUF_SINGLE_GEOMETRY, 0);
			return 0;
		}
	}

	/* Asks whether the disk's driver moves page lists itself. */
	supported = 0;
	if (disk->d_block_size != 0 && disk->d_block_size <= KERN_PAGE_SIZE)
		supported = disk_page_vector_supported(disk);

	/* Takes the bookkeeping of a long page-list run, when there is memory for it. */
	scratch = NULL;
	if (supported)
		scratch = kern_malloc(sizeof(*scratch));

	/* Runs the transfer the way the disk and the memory allow. */
	if (scratch != NULL) {
		error = transfer_run_lines(disk, block, remaining, data, write, transferred, context,
		    scratch->lines, scratch->generations, scratch->pages, BUF_RUN_PAGE_LINES, 0);
		kern_free(scratch);
	} else {
		error = transfer_run_lines(disk, block, remaining, data, write, transferred, context,
		    lines, generations, NULL, BUF_RUN_LINES, 0);
	}

	/* Reports why the run failed. */
	if (error != 0)
		return error;

	/* Succeeded: *transferred blocks moved, or zero for the single-line path. */
	return 0;
}

/*
 * Transfers up to limit full adjacent lines, as a page list when pages is
 * not NULL and through the caller's storage otherwise.
 *
 * A prefetch reads missing lines into the cache for a reader to come: it
 * has no caller storage (data is NULL), goes only as a page list, starts
 * only at a missing line, leaves a line it could not read missing rather
 * than failed, and records nothing in the I/O statistics.  With the bucket
 * page it reads over lines already in the cache inside its run (their slots
 * are NULL and their blocks go to the bucket page), so that cached lines
 * scattered by random reads do not cut it into small commands.
 */
static int
transfer_run_lines(
	struct disk *disk,
	uint64_t block,
	uint64_t remaining,
	void *data,
	int write,
	uint32_t *transferred,
	const struct io_context *context,
	struct buf **lines,
	uint64_t *generations,
	uint64_t *pages,
	unsigned limit,
	int prefetch)
{
	uint64_t line_bytes;
	uint32_t line_blocks;
	uint32_t completed;
	unsigned count;
	unsigned index;
	unsigned acquired;
	unsigned skipped;
	unsigned skip_max;
	unsigned long irq;
	int error;
	int line_error;
	int bucket;
	uint8_t *bytes;
	uint64_t started_ns;
	uint64_t sent_ns;
	uint64_t owner;

	/* Times a prefetch for the read-ahead log. */
	started_ns = 0;
	if (prefetch)
		started_ns = readahead_now_ns();

	/* Leaves partial lines and small requests to the single-line path. */
	*transferred = 0;
	line_bytes = disk->d_block_size > KERN_PAGE_SIZE ?
	    disk->d_block_size : KERN_PAGE_SIZE;
	if (disk->d_block_size == 0 ||
	    (disk->d_block_size & (disk->d_block_size - 1U)) != 0 ||
	    line_bytes > KERN_IO_BATCH_MAX / 2U) {
		run_record(prefetch, IO_BUF_SINGLE_GEOMETRY, 0);
		return 0;
	}

	line_blocks = (uint32_t)(line_bytes / disk->d_block_size);
	if (block % line_blocks != 0 || remaining / line_blocks < 2U) {
		run_record(prefetch, IO_BUF_SINGLE_GEOMETRY, 0);
		return 0;
	}

	/* A page list carries whole page-sized lines only, and a prefetch has no other way. */
	if (line_bytes != KERN_PAGE_SIZE)
		pages = NULL;
	if (prefetch && (pages == NULL || write))
		return 0;
	if (pages == NULL && limit > KERN_IO_BATCH_MAX / line_bytes)
		limit = (unsigned)(KERN_IO_BATCH_MAX / line_bytes);

	count = (unsigned)(remaining / line_blocks > limit ?
	    limit : remaining / line_blocks);

	/*
	 * A prefetch reads over cached lines inside its run, up to half of it,
	 * into the bucket page: one command for the run costs the device less
	 * than one for each gap between them.  The first line stays a missing
	 * one, as a prefetch starts only there.
	 */
	bucket = 0;
	if (prefetch && !write && pages != NULL && readahead_bucket_ready)
		bucket = 1;
	skipped = 0;
	skip_max = count / 2U;

	/* Pins and allocates all lines before acquiring any busy ownership. */
	for (index = 0; index < count; index++) {
		error = reference_line(
			disk,
			block + (uint64_t)index * line_blocks,
			0,
			&lines[index]);

		/* A run that already has two lines ends before the line that could not be had. */
		if (error != 0 && index >= 2U) {
			count = index;
			break;
		}
		if (error != 0) {
			release_run(lines, index, 0);
			run_record(prefetch, IO_BUF_SINGLE_MEMORY, 0);
			return 0;
		}

		/* Avoids preparing cold successors when this read already reaches a hit. */
		if (!write) {
			irq = spin_lock_irqsave(&lines[index]->b_lock);
			line_error = (lines[index]->b_flags & BUF_VALID) != 0;
			spin_unlock_irqrestore(&lines[index]->b_lock, irq);
			if (line_error) {
				drop_caller_reference(lines[index]);

				/* Reads a cached line inside the run into the bucket page. */
				if (bucket && index != 0U && skipped < skip_max) {
					lines[index] = NULL;
					skipped++;
					continue;
				}

				count = index;
				break;
			}
		}
	}

	/* Ends the run at its last line to read, not at a cached one. */
	while (count != 0U && lines[count - 1U] == NULL)
		count--;

	/*
	 * Never waits for another line while owning one.  A read that already
	 * owns two lines ends before a line in use (one being read ahead, say);
	 * any other conflict shortens to the single-line path.
	 */
	acquired = 0;
	for (index = 0; index < count; index++) {
		/* A cached line read into the bucket page is not taken; its slot counts as held. */
		if (lines[index] == NULL) {
			acquired++;
			continue;
		}

		irq = spin_lock_irqsave(&lines[index]->b_lock);
		if ((lines[index]->b_busy || lines[index]->b_io_inflight) &&
		    !write && index >= 2U) {
			spin_unlock_irqrestore(&lines[index]->b_lock, irq);
			release_run(lines + index, count - index, 0);
			count = index;
			break;
		}
		if (lines[index]->b_busy || lines[index]->b_io_inflight) {
			spin_unlock_irqrestore(&lines[index]->b_lock, irq);
			release_run(lines, count, acquired);
			run_record(prefetch, IO_BUF_SINGLE_BUSY, 0);
			return 0;
		}

		lines[index]->b_busy = 1;
		acquired++;

		/* Ends a cold read run before its first cache hit. */
		if (!write && (lines[index]->b_flags & BUF_VALID)) {
			spin_unlock_irqrestore(&lines[index]->b_lock, irq);
			release_run(lines + index, count - index, 1);
			count = index;
			acquired = index;
			break;
		}

		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
	}

	/* Ends a run shortened above at its last line to read again. */
	while (count != 0U && lines[count - 1U] == NULL)
		count--;
	if (acquired > count)
		acquired = count;

	if (count < 2U) {
		release_run(lines, count, acquired);
		run_record(prefetch, IO_BUF_SINGLE_HIT, 0);
		return 0;
	}

	/* Copies accepted writes into their durable retry owner before submitting. */
	bytes = data;
	owner = context_owner(context);
	for (index = 0; index < count; index++) {
		/* A line read into the bucket page keeps its state. */
		if (lines[index] == NULL)
			continue;

		if (write) {
			kern_memcpy_ram(lines[index]->b_data, bytes + index * line_bytes, (size_t)line_bytes);
			buf_mark_dirty(lines[index]);
		}

		irq = spin_lock_irqsave(&lines[index]->b_lock);
		/* A whole line written holds the writer's bytes alone. */
		if (write)
			origin_note_locked(lines[index], 0, line_blocks, owner);
		generations[index] = lines[index]->b_dirty_generation;
		lines[index]->b_io_state = write ? BUF_IO_WRITING : BUF_IO_READING;
		lines[index]->b_io_inflight = 1;
		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
	}

	/* Names each line's own page, when the run goes as a page list. */
	if (pages != NULL) {
		for (index = 0; index < count; index++) {
			if (lines[index] == NULL) {
				/* The device's bytes for a cached line go to the bucket page. */
				pages[index] = readahead_bucket.paddr;
			} else if (lines[index]->b_memory.size != KERN_PAGE_SIZE) {
				/* A line not of one page cannot go as a page list. */
				pages = NULL;
				break;
			} else {
				pages[index] = lines[index]->b_memory.paddr;
			}
		}
	}

	/* A prefetch that cannot go as a page list leaves its lines missing. */
	if (prefetch && pages == NULL) {
		for (index = 0; index < count; index++) {
			if (lines[index] != NULL)
				finish_unread_line(lines[index]);
		}
		release_run(lines, count, count);
		return 0;
	}

	/*
	 * Sends the lines' pages to the device, or carries the contiguous
	 * caller buffer to the device's splitting boundary.  A driver that
	 * turns the page list down before sending anything gets the caller
	 * buffer instead; a write's caller buffer still holds what the lines
	 * hold.
	 */
	stat_add(write ? &stat_write_bios : &stat_read_bios, 1);
	run_record(prefetch, write ? IO_BUF_RUN_WRITE : IO_BUF_RUN_READ, count * line_bytes);
	sent_ns = 0;
	if (prefetch) {
		sent_ns = readahead_now_ns();
		if (sent_ns >= started_ns)
			readahead_account(&readahead_prepare_ns, sent_ns - started_ns);
	}
	completed = 0;
	error = EOPNOTSUPP;
	if (pages != NULL) {
		error = disk_transfer_pages_context(disk, write ? BIO_WRITE : BIO_READ, block,
		    count * line_blocks, pages, count, &completed, context);
	}
	if (error == EOPNOTSUPP && completed == 0 && !prefetch) {
		pages = NULL;
		error = disk_transfer_progress_context(disk, write ? BIO_WRITE : BIO_READ, block,
		    count * line_blocks, data, &completed, context);
	}
	if (prefetch) {
		started_ns = readahead_now_ns();
		if (started_ns >= sent_ns)
			readahead_account(&readahead_transfer_ns, started_ns - sent_ns);
	}

	/*
	 * Publishes only complete lines in the confirmed prefix; uncertainty
	 * stays dirty.  A read that went to the lines' pages is copied out to
	 * the caller; one that went to the caller's buffer is copied into the
	 * lines.
	 */
	for (index = 0; index < count; index++) {
		/* The bucket page's bytes are nobody's. */
		if (lines[index] == NULL)
			continue;

		line_error = error;
		if ((index + 1U) * line_blocks <= completed) {
			line_error = 0;
			if (prefetch) {
				/* A prefetch leaves the data in the line for its reader. */
			} else if (!write && pages != NULL) {
				kern_memcpy_ram(bytes + index * line_bytes, lines[index]->b_data,
				    (size_t)line_bytes);
			} else if (!write) {
				kern_memcpy_ram(lines[index]->b_data, bytes + index * line_bytes,
				    (size_t)line_bytes);
			}
		} else if (line_error == 0) {
			line_error = EIO;
		}

		/* A line a prefetch could not read stays missing, for its reader to read. */
		if (prefetch && line_error != 0)
			finish_unread_line(lines[index]);
		else
			finish_run_line(lines[index], generations[index], write, line_error);
	}

	release_run(lines, count, count);
	if (error != 0)
		return error;
	*transferred = count * line_blocks;

	/* Reports the complete run. */
	return 0;
}

/* Resolves the whole block range of a disk on its leaf. */
static int
disk_cache_range(
	struct disk *disk,
	struct disk **leaf_out,
	uint64_t *start_out,
	uint64_t *end_out)
{
	struct disk *leaf;
	uint64_t start;
	int error;

	/* Rejects a missing or empty disk. */
	if (disk == NULL || disk->d_block_count == 0)
		return EINVAL;

	/* Maps the first block, then extends by the disk's size. */
	error = disk_resolve_range(disk, 0, 1, &leaf, &start);
	if (error != 0)
		return error;
	if (disk->d_block_count > UINT64_MAX - start)
		return EOVERFLOW;
	*leaf_out = leaf;
	*start_out = start;
	*end_out = start + disk->d_block_count;

	/* Reports the resolved range. */
	return 0;
}

/*
 * Finds where the lines of a disk lie on its leaf, whatever the state of the
 * disk and of its medium: the lines of a disk that takes no I/O any more
 * stay in the cache until they are given up.  The parents are followed
 * without their state, which holds only while a holder of the disk, as a
 * mount's open, keeps them.
 */
static int
disk_left_range(
	struct disk *disk,
	struct disk **leaf_out,
	uint64_t *start_out,
	uint64_t *end_out)
{
	struct disk *leaf;
	uint64_t start;

	/* Rejects a missing disk. */
	if (disk == NULL)
		return EINVAL;

	/* Adds each level's offset. */
	leaf = disk;
	start = 0;
	while (leaf->d_parent != NULL) {
		if (start > UINT64_MAX - leaf->d_parent_offset)
			return EOVERFLOW;
		start += leaf->d_parent_offset;
		leaf = leaf->d_parent;
	}

	/* The whole range has to lie on the leaf. */
	if (start > leaf->d_block_count ||
	    disk->d_block_count > leaf->d_block_count - start)
		return EOVERFLOW;
	*leaf_out = leaf;
	*start_out = start;
	*end_out = start + disk->d_block_count;

	/* Reports the resolved range. */
	return 0;
}

/*
 * Counts the dirty lines of a leaf that reach into a range.  The caller holds
 * dirty_index_lock.
 */
static uint64_t
count_dirty_lines(
	struct disk *leaf,
	uint64_t start,
	uint64_t end)
{
	struct buf *buffer;
	uint64_t count;

	/* Walks the leaf's dirty lines. */
	count = 0;
	for (buffer = leaf->d_dirty_buffers; buffer != NULL; buffer = buffer->b_device_dirty_next) {
		/* Leaves out a line outside the range, as a neighbour partition's. */
		if (buffer->b_block + buffer->b_block_count <= start)
			continue;
		if (buffer->b_block >= end)
			continue;
		count++;
	}

	/* Succeeded: the lines counted. */
	return count;
}

/* Evicts the least recently used evictable buffer, for reclaim or a reset. */
static int
evict_one(
	unsigned flags,
	size_t *freed)
{
	struct buf *candidate;
	unsigned long irq;
	struct buf *buffer;
	struct buf *previous;
	struct buf *last;
	unsigned scanned;
	int taken;
	int kept;

	candidate = NULL;
	irq = spin_lock_irqsave(&cache_lock);

	/*
	 * Walks the LRU from the tail for an unreferenced, idle buffer.  The
	 * walk moves the lines it cannot take because they are dirty or being
	 * written to the head (evict_take_locked), and ends at the line that
	 * was the head when it began; one for reclaim ends after
	 * BUF_EVICT_SCAN lines too, while one that discards everything walks
	 * them all.
	 */
	last = lru_head;
	scanned = 0;
	for (buffer = lru_tail; buffer != NULL; buffer = previous) {
		previous = buffer->b_lru_prev;

		/*
		 * A reserved line is left for its reserve, unless everything is
		 * given up.  It goes to the head, as a dirty line does: pinned
		 * reserved lines at the tail would otherwise end every walk
		 * before it reached a line it can take.
		 */
		kept = 0;
		if (buffer->b_reserve != NULL && (flags & BUF_INVALIDATE_DISCARD) == 0) {
			kept = 1;
			lru_add_locked(buffer);
		}

		/* Takes the line when nobody holds, writes or needs it. */
		taken = 0;
		if (!kept && refcount_load(&buffer->b_refs) == 1)
			taken = evict_take_locked(buffer, flags, 0);
		if (taken) {
			candidate = buffer;
			break;
		}

		/* The walk has seen every line that was on the list when it began. */
		if (buffer == last)
			break;

		/* A walk that discards everything sees every line. */
		scanned++;
		if ((flags & BUF_INVALIDATE_DISCARD) != 0)
			continue;

		/* A walk for reclaim has looked at as many lines as it may. */
		if (scanned >= BUF_EVICT_SCAN)
			break;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	if (candidate == NULL)
		return ENOENT;

	/* Frees the candidate and updates the statistics. */
	*freed = evict_finish(candidate);

	/* Reports the eviction. */
	return 0;
}

/*
 * Takes an LRU line for eviction when it is idle: unlinks it from the dirty
 * index, the LRU and the hash table and drops the cache's reference, and
 * reports 1.  A line that is referenced, busy, being written or dirty (and
 * not to be discarded) is left, and an unranged walk moves it to the head,
 * so that the lines a writer keeps dirty at the tail are not walked over
 * again by every eviction.  This gives such a line a second turn through
 * the LRU: once written it is evicted after the clean lines that were
 * older than it.  cache_lock is held.
 */
static int
evict_take_locked(
	struct buf *buffer,
	unsigned flags,
	int range)
{
	unsigned long birq;
	unsigned long dirty_irq;
	unsigned revoked;
	int busy;

	/* Looks at the line's state under its own lock and the dirty index's. */
	birq = spin_lock_irqsave(&buffer->b_lock);
	dirty_irq = spin_lock_irqsave(&dirty_index_lock);
	busy = 0;
	if (refcount_load(&buffer->b_refs) != 1 ||
	    buffer->b_busy ||
	    buffer->b_io_inflight ||
	    ((buffer->b_flags & BUF_DIRTY) &&
	     !(flags & BUF_INVALIDATE_DISCARD)))
		busy = 1;
	if (busy) {
		spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
		spin_unlock_irqrestore(&buffer->b_lock, birq);

		/* A line kept dirty goes to the head, out of the next walk's way. */
		if (!range)
			lru_add_locked(buffer);
		return 0;
	}

	/*
	 * A dirty line of a removed medium is counted as it leaves the dirty
	 * index.  A discard of a range no longer wanted that was under way as
	 * the medium went adds its lines too: the number may say too many.
	 */
	revoked = atomic_raw_load_acquire(&buffer->b_disk->d_media_revoked);
	if (buffer->b_dirty_linked && revoked)
		buffer->b_disk->d_lost_lines++;

	/* Invalidates the idle line and takes it out of every index. */
	dirty_unlink_locked(buffer);
	buffer->b_flags |= BUF_INVALID;
	spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
	spin_unlock_irqrestore(&buffer->b_lock, birq);
	lru_remove_locked(buffer);
	hash_remove_locked(buffer);
	(void)refcount_put(&buffer->b_refs);

	/* Succeeded: the caller frees the line. */
	return 1;
}

/*
 * Frees a line taken out of every index, updates the statistics, and reports
 * the bytes it held.
 */
static size_t
evict_finish(
	struct buf *buffer)
{
	size_t freed;

	/* A dirty line discarded with its range leaves the dirty count. */
	if (buffer->b_flags & BUF_DIRTY)
		stat_add(&cache_dirty_bytes, (uint64_t)-(int64_t)buffer->b_size);

	/* Counts the eviction and returns the line's memory. */
	freed = buffer->b_memory.size;
	stat_add(&stat_buffers, UINT64_MAX);
	stat_add(&stat_evictions, 1);
	free_buffer(buffer);

	/* Succeeded: the bytes freed. */
	return freed;
}

/*
 * Drops every line of a range that nobody uses, and reports EBUSY when some
 * stayed.  The lines are looked up by their addresses when the range has
 * fewer of them than the hash table has buckets, else the table is walked
 * once.  While a line was in use in a pass that dropped something, another
 * pass follows, as the line may have been let go meanwhile.
 */
static int
drop_range(
	struct disk *leaf,
	uint64_t start,
	uint64_t end,
	unsigned flags)
{
	uint64_t line_blocks;
	unsigned dropped;
	int error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* Makes passes until no line was in use or a pass dropped nothing. */
	for (;;) {
		dropped = 0;
		if ((end - start) / line_blocks < BUF_HASH_BUCKETS)
			error = drop_lines(leaf, start, end, flags, &dropped);
		else
			error = drop_buckets(leaf, start, end, flags, &dropped);
		if (error == 0 || dropped == 0)
			break;
	}

	/* Reports a line that stayed. */
	if (error != 0)
		return error;

	/* Succeeded: the cache holds nothing of the range. */
	return 0;
}

/*
 * One pass over a range that looks each line up, BUF_GATHER_HOLD at most
 * under one hold of the cache lock.  Each line taken is freed outside the lock
 * before the next is looked up, and counted in *dropped.  Reports EBUSY when a
 * line in use was left.
 */
static int
drop_lines(
	struct disk *leaf,
	uint64_t start,
	uint64_t end,
	unsigned flags,
	unsigned *dropped)
{
	struct buf *candidate;
	struct buf *buffer;
	uint64_t line_start;
	uint64_t line_blocks;
	unsigned long irq;
	unsigned looked;
	int taken;
	int error;

	/* Measures a line in blocks: a page, or one block larger than a page. */
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (leaf->d_block_size > KERN_PAGE_SIZE)
		line_blocks = 1;

	/* Goes over the range from the line it begins in. */
	error = 0;
	line_start = start - start % line_blocks;
	while (line_start < end) {
		irq = spin_lock_irqsave(&cache_lock);

		candidate = NULL;
		for (looked = 0; looked < BUF_GATHER_HOLD && line_start < end; looked++) {
			buffer = hash_find_locked(leaf, line_start);
			line_start += line_blocks;
			if (buffer == NULL)
				continue;
			taken = evict_take_locked(buffer, flags, 1);
			if (taken) {
				candidate = buffer;
				break;
			}
			error = EBUSY;
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/* Frees the line taken, without the lock. */
		if (candidate != NULL) {
			(void)evict_finish(candidate);
			(*dropped)++;
		}
	}

	/* Reports a line that stayed in use. */
	if (error != 0)
		return error;

	/* Succeeded: every line met was dropped. */
	return 0;
}

/*
 * One pass over the hash table that takes the lines of a range, one bucket at
 * most under one hold of the cache lock.  A bucket a line was taken from is
 * looked at again; the line is freed outside the lock and counted in *dropped.
 * Reports EBUSY when a line in use was left.
 */
static int
drop_buckets(
	struct disk *leaf,
	uint64_t start,
	uint64_t end,
	unsigned flags,
	unsigned *dropped)
{
	struct buf *candidate;
	struct buf *buffer;
	unsigned long irq;
	unsigned bucket;
	int taken;
	int error;

	/* Looks at every bucket. */
	error = 0;
	bucket = 0;
	while (bucket < BUF_HASH_BUCKETS) {
		irq = spin_lock_irqsave(&cache_lock);

		candidate = NULL;
		for (buffer = cache_hash[bucket]; buffer != NULL; buffer = buffer->b_hash_next) {
			if (buffer->b_disk != leaf ||
			    buffer->b_block >= end ||
			    buffer->b_block + buffer->b_block_count <= start)
				continue;
			taken = evict_take_locked(buffer, flags, 1);
			if (taken) {
				candidate = buffer;
				break;
			}
			error = EBUSY;
		}

		spin_unlock_irqrestore(&cache_lock, irq);

		/* The chain changed under a line taken: the bucket is seen again. */
		if (candidate != NULL) {
			(void)evict_finish(candidate);
			(*dropped)++;
			continue;
		}
		bucket++;
	}

	/* Reports a line that stayed in use. */
	if (error != 0)
		return error;

	/* Succeeded: every line met was dropped. */
	return 0;
}

/*
 * Takes a line that nobody holds or writes, as its busy owner with a
 * reference of the caller's, and reports whether it did.  cache_lock is held.
 */
static int
idle_take_locked(
	struct buf *buffer)
{
	unsigned long birq;
	unsigned long dirty_irq;
	unsigned references;
	int taken;

	/* Looks at the line's state under its own lock and the dirty index's. */
	birq = spin_lock_irqsave(&buffer->b_lock);
	dirty_irq = spin_lock_irqsave(&dirty_index_lock);

	taken = 0;
	references = refcount_load(&buffer->b_refs);
	if (references == 1 && !buffer->b_busy && !buffer->b_io_inflight) {
		buffer->b_busy = 1;
		refcount_get(&buffer->b_refs);
		taken = 1;
	}

	spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
	spin_unlock_irqrestore(&buffer->b_lock, birq);

	/* A held line is off the LRU. */
	if (taken)
		lru_remove_locked(buffer);

	/* Reports whether the line is the caller's now. */
	return taken;
}

/* Reports whether a line still has blocks waiting to be written. */
static int
line_waits(
	struct buf *buffer)
{
	unsigned long irq;
	int waits;

	/* Reads the line's state under its lock. */
	irq = spin_lock_irqsave(&buffer->b_lock);
	waits = 0;
	if ((buffer->b_flags & BUF_DIRTY) != 0)
		waits = 1;
	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports what was read. */
	return waits;
}

/*
 * Gives up the range's blocks in the line at line_start and drops the line,
 * unless a neighbour's blocks still wait in it.  Reports EBUSY for a line in
 * use, which is left as it is.  Nothing is waited for.
 */
static int
discard_line(
	struct disk *leaf,
	uint64_t line_start,
	uint64_t start,
	uint64_t end,
	struct buf_left *left)
{
	struct buf *buffer;
	unsigned long irq;
	int taken;
	int waits;

	/* Takes the line when it is cached and idle. */
	irq = spin_lock_irqsave(&cache_lock);

	taken = 0;
	buffer = hash_find_locked(leaf, line_start);
	if (buffer != NULL)
		taken = idle_take_locked(buffer);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* A line the cache does not hold has nothing to give up; one in use stays. */
	if (buffer == NULL)
		return 0;
	if (!taken)
		return EBUSY;

	/* Gives up the range's blocks, and reads a line that stays dirty again. */
	line_discard(buffer, start, end, 1, left);
	buf_release(buffer);

	/* Finds the line again, as it may have gone once it was let go. */
	irq = spin_lock_irqsave(&cache_lock);

	taken = 0;
	waits = 0;
	buffer = hash_find_locked(leaf, line_start);
	if (buffer != NULL) {
		taken = evict_take_locked(buffer, 0, 1);
		if (!taken)
			waits = line_waits(buffer);
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Frees a clean line that was taken. */
	if (taken) {
		(void)evict_finish(buffer);
		return 0;
	}

	/* A line kept for no dirty block of a neighbour's is in use. */
	if (buffer != NULL && !waits)
		return EBUSY;

	/* Succeeded: the line is gone, or stays for its neighbour. */
	return 0;
}

/* Writes back the least recently used dirty buffer that reclaim could then evict. */
static int
writeback_one_reclaimable(
	void)
{
	struct buf *candidate;
	int error;

	/* Pins an indexed dirty candidate before dropping the index guard. */
	candidate = dirty_reference(NULL, 0, 0, 1);
	if (candidate == NULL)
		return ENOENT;

	/* Writes it back and drops the reference. */
	error = busy_acquire(candidate);
	if (error == 0)
		error = buf_writeback(candidate);
	buf_release(candidate);

	/* Reports why the writeback failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Publishes a first dirty transition while the caller holds the buffer lock. */
static void
dirty_link(
	struct buf *buffer)
{
	unsigned long irq;

	/* Inserts into the global age list and the owning device's list in O(1). */
	irq = spin_lock_irqsave(&dirty_index_lock);

	if (buffer->b_dirty_linked)
		HAL_FATAL("dirty buffer linked twice");
	buffer->b_dirty_previous = dirty_tail;
	buffer->b_dirty_next = NULL;
	if (dirty_tail != NULL)
		dirty_tail->b_dirty_next = buffer;
	else
		dirty_head = buffer;
	dirty_tail = buffer;
	buffer->b_device_dirty_previous = NULL;
	buffer->b_device_dirty_next = buffer->b_disk->d_dirty_buffers;
	if (buffer->b_device_dirty_next != NULL)
		buffer->b_device_dirty_next->b_device_dirty_previous = buffer;
	buffer->b_disk->d_dirty_buffers = buffer;

	/* Places it in the device's block-ordered index as well. */
	buffer->b_dirty_index_left = NULL;
	buffer->b_dirty_index_right = NULL;
	buffer->b_dirty_index_height = 1;
	buffer->b_disk->d_dirty_index = dirty_index_insert(buffer->b_disk->d_dirty_index, buffer);
	buffer->b_dirty_linked = 1;

	spin_unlock_irqrestore(&dirty_index_lock, irq);
}

/* Removes a resolved dirty transition while the caller holds the buffer lock. */
static void
dirty_clear(
	struct buf *buffer)
{
	unsigned long irq;

	/* Serializes clean publication against dirty-candidate reference acquisition. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	dirty_unlink_locked(buffer);

	spin_unlock_irqrestore(&dirty_index_lock, irq);
}

/*
 * Moves a buffer still dirty to the end of the global list, as though it were
 * dirtied now.
 */
static void
dirty_requeue(
	struct buf *buffer)
{
	unsigned long irq;

	/* A buffer cleaned meanwhile is on no list. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	if (buffer->b_dirty_linked)
		dirty_requeue_locked(buffer);

	spin_unlock_irqrestore(&dirty_index_lock, irq);
}

/*
 * Moves every buffer of the count skipped physical disks whose last write
 * failed to the end of the global list, keeping their order, so that they go
 * behind the buffers of those disks not tried yet.  It walks the whole list
 * once, BUF_DIRTY_HOLD lines at a time with the index guard held, so a pass
 * calls it only when it skipped a disk.  Only the flusher calls it.
 */
static void
dirty_requeue_failed(
	struct disk *const *skipped,
	unsigned count)
{
	struct buf *listed;
	struct disk *leaf;
	unsigned long irq;
	unsigned index;
	unsigned seen;

	irq = spin_lock_irqsave(&dirty_index_lock);

	/* Stops at the tail of now; the buffers moved past it are not met again. */
	dirty_walk_next = dirty_head;
	dirty_walk_last = dirty_tail;
	seen = 0;
	while (dirty_walk_next != NULL) {
		/* Lets interrupts and the other users of the list in, after enough lines. */
		if (seen == BUF_DIRTY_HOLD) {
			spin_unlock_irqrestore(&dirty_index_lock, irq);
			irq = spin_lock_irqsave(&dirty_index_lock);
			seen = 0;
			continue;
		}

		/* Goes past the line before it may move. */
		listed = dirty_walk_next;
		dirty_walk_leave(listed);
		seen++;

		/* The failure flag is read without the buffer's lock: it only orders. */
		if ((listed->b_flags & BUF_ERROR) == 0)
			continue;

		/* Moves the line when its disk is among those skipped. */
		leaf = readahead_leaf(listed->b_disk);
		for (index = 0; index < count; index++) {
			if (skipped[index] == leaf) {
				dirty_requeue_locked(listed);
				break;
			}
		}
	}

	spin_unlock_irqrestore(&dirty_index_lock, irq);
}

/*
 * Takes the flusher's walk off a line that is about to leave its place in the
 * list, with the index guard held: the walk goes on at the line behind it, or
 * ends one line earlier, and is over when the line was all that was left.
 */
static void
dirty_walk_leave(
	struct buf *buffer)
{
	/* The only line left ends the walk. */
	if (buffer == dirty_walk_next && buffer == dirty_walk_last) {
		dirty_walk_next = NULL;
		dirty_walk_last = NULL;
		return;
	}

	/* The next line, or else the last one, gives way to its neighbour inside the walk. */
	if (buffer == dirty_walk_next)
		dirty_walk_next = buffer->b_dirty_next;
	else if (buffer == dirty_walk_last)
		dirty_walk_last = buffer->b_dirty_previous;
}

/* Moves a linked buffer to the end of the global list, with the index guard held. */
static void
dirty_requeue_locked(
	struct buf *buffer)
{
	/*
	 * The age keeps the list in order.  Only a buffer not yet linked has
	 * its age set elsewhere.
	 */
	buffer->b_dirty_tick = sched_ticks();
	if (buffer == dirty_tail)
		return;

	/* A walk of the list that stands at it goes on past it. */
	dirty_walk_leave(buffer);

	/* Unlinks it, which leaves a buffer behind it to be the next one. */
	if (buffer->b_dirty_previous != NULL)
		buffer->b_dirty_previous->b_dirty_next = buffer->b_dirty_next;
	else
		dirty_head = buffer->b_dirty_next;
	buffer->b_dirty_next->b_dirty_previous = buffer->b_dirty_previous;

	/* Links it at the end.  The device's list and index do not change. */
	buffer->b_dirty_previous = dirty_tail;
	buffer->b_dirty_next = NULL;
	dirty_tail->b_dirty_next = buffer;
	dirty_tail = buffer;
}

/* Detaches both memberships with the index guard already held. */
static void
dirty_unlink_locked(
	struct buf *buffer)
{
	/* Clean or never-published buffers have no membership to remove. */
	if (!buffer->b_dirty_linked)
		return;

	/* A walk of the list that stands at it goes on past it. */
	dirty_walk_leave(buffer);

	/* Repairs the global age list before clearing the descriptor links. */
	if (buffer->b_dirty_previous != NULL)
		buffer->b_dirty_previous->b_dirty_next = buffer->b_dirty_next;
	else
		dirty_head = buffer->b_dirty_next;
	if (buffer->b_dirty_next != NULL)
		buffer->b_dirty_next->b_dirty_previous = buffer->b_dirty_previous;
	else
		dirty_tail = buffer->b_dirty_previous;

	/* Repairs the device index without scanning its other dirty buffers. */
	if (buffer->b_device_dirty_previous != NULL)
		buffer->b_device_dirty_previous->b_device_dirty_next = buffer->b_device_dirty_next;
	else
		buffer->b_disk->d_dirty_buffers = buffer->b_device_dirty_next;
	if (buffer->b_device_dirty_next != NULL)
		buffer->b_device_dirty_next->b_device_dirty_previous = buffer->b_device_dirty_previous;

	/* Takes it out of the device's block-ordered index. */
	buffer->b_disk->d_dirty_index = dirty_index_remove(buffer->b_disk->d_dirty_index, buffer);
	buffer->b_dirty_index_left = NULL;
	buffer->b_dirty_index_right = NULL;
	buffer->b_dirty_index_height = 0;

	buffer->b_dirty_previous = NULL;
	buffer->b_dirty_next = NULL;
	buffer->b_device_dirty_previous = NULL;
	buffer->b_device_dirty_next = NULL;
	buffer->b_dirty_linked = 0;
}

/*
 * Orders two dirty buffers of a disk in its dirty index: by block, and two
 * buffers of the same block by their place in memory, so that every buffer
 * has a place of its own.
 */
static int
dirty_index_before(
	const struct buf *left,
	const struct buf *right)
{
	/* The lower block comes first. */
	if (left->b_block < right->b_block)
		return 1;
	if (left->b_block > right->b_block)
		return 0;

	/* Of the same block, the lower address comes first. */
	if ((uintptr_t)left < (uintptr_t)right)
		return 1;
	return 0;
}

/* Reports a subtree's height, zero for a missing one. */
static unsigned
dirty_index_height(
	const struct buf *buffer)
{
	if (buffer == NULL)
		return 0;

	return buffer->b_dirty_index_height;
}

/* Refreshes a node's height after its children change. */
static void
dirty_index_update(
	struct buf *buffer)
{
	unsigned left;
	unsigned right;

	/* The node is one level above its taller child. */
	left = dirty_index_height(buffer->b_dirty_index_left);
	right = dirty_index_height(buffer->b_dirty_index_right);
	if (left > right)
		buffer->b_dirty_index_height = 1U + left;
	else
		buffer->b_dirty_index_height = 1U + right;
}

/* Rotates a right-heavy subtree; returns its new root. */
static struct buf *
dirty_index_rotate_left(
	struct buf *buffer)
{
	struct buf *root;

	/* The right child rises, and takes the node as its left child. */
	root = buffer->b_dirty_index_right;
	buffer->b_dirty_index_right = root->b_dirty_index_left;
	root->b_dirty_index_left = buffer;
	dirty_index_update(buffer);
	dirty_index_update(root);
	return root;
}

/* Rotates a left-heavy subtree; returns its new root. */
static struct buf *
dirty_index_rotate_right(
	struct buf *buffer)
{
	struct buf *root;

	/* The left child rises, and takes the node as its right child. */
	root = buffer->b_dirty_index_left;
	buffer->b_dirty_index_left = root->b_dirty_index_right;
	root->b_dirty_index_right = buffer;
	dirty_index_update(buffer);
	dirty_index_update(root);
	return root;
}

/* Restores the balance of a subtree after one insertion or removal under it. */
static struct buf *
dirty_index_balance(
	struct buf *buffer)
{
	unsigned left;
	unsigned right;

	/* Measures the children. */
	dirty_index_update(buffer);
	left = dirty_index_height(buffer->b_dirty_index_left);
	right = dirty_index_height(buffer->b_dirty_index_right);

	/* A left side two levels taller rotates right, first its child left when that leans inward. */
	if (left > right + 1U) {
		if (dirty_index_height(buffer->b_dirty_index_left->b_dirty_index_right) >
		    dirty_index_height(buffer->b_dirty_index_left->b_dirty_index_left))
			buffer->b_dirty_index_left = dirty_index_rotate_left(buffer->b_dirty_index_left);
		return dirty_index_rotate_right(buffer);
	}

	/* The mirror case. */
	if (right > left + 1U) {
		if (dirty_index_height(buffer->b_dirty_index_right->b_dirty_index_left) >
		    dirty_index_height(buffer->b_dirty_index_right->b_dirty_index_right))
			buffer->b_dirty_index_right = dirty_index_rotate_right(buffer->b_dirty_index_right);
		return dirty_index_rotate_left(buffer);
	}

	/* Balanced as it is. */
	return buffer;
}

/* Inserts a buffer into a subtree; returns the subtree's new root. */
static struct buf *
dirty_index_insert(
	struct buf *root,
	struct buf *buffer)
{
	/* An empty place takes the buffer as a leaf. */
	if (root == NULL)
		return buffer;

	/* Descends on the buffer's side, and rebalances on the way back. */
	if (dirty_index_before(buffer, root))
		root->b_dirty_index_left = dirty_index_insert(root->b_dirty_index_left, buffer);
	else
		root->b_dirty_index_right = dirty_index_insert(root->b_dirty_index_right, buffer);
	return dirty_index_balance(root);
}

/* Takes the lowest node out of a subtree; returns the subtree's new root. */
static struct buf *
dirty_index_extract_min(
	struct buf *root,
	struct buf **minimum)
{
	/* A node without a left child is the lowest; its right subtree takes its place. */
	if (root->b_dirty_index_left == NULL) {
		*minimum = root;
		return root->b_dirty_index_right;
	}

	/* Descends to the left, and rebalances on the way back. */
	root->b_dirty_index_left = dirty_index_extract_min(root->b_dirty_index_left, minimum);
	return dirty_index_balance(root);
}

/* Removes a buffer from a subtree; returns the subtree's new root. */
static struct buf *
dirty_index_remove(
	struct buf *root,
	struct buf *buffer)
{
	struct buf *successor;
	struct buf *right;

	/* A buffer missing from its disk's index means the index is broken. */
	if (root == NULL)
		HAL_FATAL("dirty buffer missing from its disk's index");

	/* Descends to the buffer, and rebalances on the way back. */
	if (root != buffer) {
		if (dirty_index_before(buffer, root))
			root->b_dirty_index_left = dirty_index_remove(root->b_dirty_index_left, buffer);
		else
			root->b_dirty_index_right = dirty_index_remove(root->b_dirty_index_right, buffer);
		return dirty_index_balance(root);
	}

	/* A node with at most one child is replaced by that child. */
	if (root->b_dirty_index_left == NULL)
		return root->b_dirty_index_right;
	if (root->b_dirty_index_right == NULL)
		return root->b_dirty_index_left;

	/* Otherwise its successor takes its place. */
	right = dirty_index_extract_min(root->b_dirty_index_right, &successor);
	successor->b_dirty_index_left = root->b_dirty_index_left;
	successor->b_dirty_index_right = right;
	return dirty_index_balance(successor);
}

/*
 * Finds the dirty buffer of a disk with the lowest block at or after a
 * block, or none; the caller holds the dirty-index guard.
 */
static struct buf *
dirty_index_at_or_after(
	struct disk *disk,
	uint64_t block)
{
	struct buf *node;
	struct buf *result;

	/* Descends, keeping the lowest buffer not below the block. */
	result = NULL;
	node = disk->d_dirty_index;
	while (node != NULL) {
		if (node->b_block >= block) {
			result = node;
			node = node->b_dirty_index_left;
		} else {
			node = node->b_dirty_index_right;
		}
	}

	/* The buffer, or none past the last one. */
	return result;
}

/* Pins one dirty member before exposing it outside the index guard. */
static struct buf *
dirty_reference(
	struct disk *disk,
	uint64_t start,
	uint64_t end,
	int reclaim)
{
	struct buf *buffer;
	unsigned long irq;

	/* Scans only dirty membership, never unrelated clean cache hash buckets. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	buffer = disk != NULL ? disk->d_dirty_buffers : dirty_head;
	while (buffer != NULL) {
		if (!buffer->b_journal_pin &&
		    (!reclaim || refcount_load(&buffer->b_refs) == 1) &&
		    (disk == NULL || (buffer->b_block < end &&
		    buffer->b_block + buffer->b_block_count > start))) {
			refcount_get(&buffer->b_refs);
			break;
		}

		buffer = disk != NULL ? buffer->b_device_dirty_next : buffer->b_dirty_next;
	}

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Takes the lower-ranked cache lock only after releasing the index guard. */
	if (buffer != NULL) {
		irq = spin_lock_irqsave(&cache_lock);
		lru_remove_locked(buffer);
		spin_unlock_irqrestore(&cache_lock, irq);
	}

	return buffer;
}

/*
 * References the dirty line of a disk's range [start, end) with
 * unjournaled blocks whose block is the lowest at or after after, or
 * returns NULL when there is none.
 */
static struct buf *
unjournaled_reference(
	struct disk *disk,
	uint64_t start,
	uint64_t end,
	uint64_t after)
{
	struct buf *buffer;
	struct buf *found;
	unsigned long irq;

	/* Scans the disk's dirty lines for the lowest one at or after the mark. */
	found = NULL;
	irq = spin_lock_irqsave(&dirty_index_lock);
	for (buffer = disk->d_dirty_buffers; buffer != NULL; buffer = buffer->b_device_dirty_next) {
		/* Leaves out a line without unjournaled blocks. */
		if (buffer->b_unjournaled == 0U)
			continue;

		/* Leaves out a line outside the range or before the mark. */
		if (buffer->b_block + buffer->b_block_count <= start)
			continue;
		if (buffer->b_block >= end)
			continue;
		if (buffer->b_block < after && buffer->b_block + buffer->b_block_count <= after)
			continue;

		/* Keeps the lowest. */
		if (found == NULL || buffer->b_block < found->b_block)
			found = buffer;
	}

	/* References the line found before the index is let go. */
	if (found != NULL)
		refcount_get(&found->b_refs);
	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Takes the lower-ranked cache lock only after releasing the index guard. */
	if (found != NULL) {
		irq = spin_lock_irqsave(&cache_lock);
		lru_remove_locked(found);
		spin_unlock_irqrestore(&cache_lock, irq);
	}

	/* The line, or none. */
	return found;
}

/*
 * Writes a line's unjournaled blocks within [start, end) beneath the cache,
 * as the filesystem writes a delayed line, and takes them out of the
 * record.  The caller is the line's busy owner, so neither its data nor
 * its record changes meanwhile; no other block of the line is written, so
 * the blocks a journal pinned wait for its commit.  A run that crosses an
 * end of the range is cut to it, so that a narrow range (one file's
 * blocks, one sector of a journal) still has its own blocks written; the
 * rest of the run keeps its record for a later write.  A block of another
 * owner's claim (a swap file's, a loop image's) is left for that owner, as
 * writeback_line() leaves it.
 */
static int
unjournaled_write_line(
	struct buf *buffer,
	uint64_t start,
	uint64_t end)
{
	struct backing_mutation_guard guard;
	unsigned long irq;
	uint64_t block;
	uint64_t low;
	uint64_t high;
	uint32_t record;
	uint32_t written;
	uint32_t first;
	uint32_t offset;
	uint32_t count;
	uint32_t run;
	unsigned slot;
	int error;

	/* Reads the record; a line written clean meanwhile has none. */
	irq = spin_lock_irqsave(&buffer->b_lock);
	record = buffer->b_unjournaled;
	if ((buffer->b_flags & BUF_DIRTY) == 0U)
		record = 0;
	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Leaves the blocks of other claims to their owners. */
	if (record != 0) {
		line_leave_claimed(buffer, NULL);
		record = buffer->b_unjournaled;
	}

	/* Writes each run of unjournaled blocks. */
	written = 0;
	first = 0;
	for (;;) {
		/* The next run, within the line and the range. */
		run = buf_unjournaled_next_run(record, &first);
		if (run == 0)
			break;
		if (first + run > buffer->b_block_count)
			run = buffer->b_block_count - first;
		block = buffer->b_block + first;

		/* Cuts the run to the range. */
		low = block;
		if (low < start)
			low = start;
		high = block + run;
		if (high > end)
			high = end;

		/* Leaves a run wholly outside the range as it is. */
		if (low >= high) {
			first += run;
			continue;
		}

		/* Writes the run's part in the range as the filesystem, beneath the cache. */
		offset = (uint32_t)(low - buffer->b_block);
		count = (uint32_t)(high - low);
		error = backing_mutation_begin_disk_filesystem(buffer->b_disk, low, count, &guard);
		if (error != 0)
			return error;
		error = disk_write_direct_context(buffer->b_disk, low, count,
						  (uint8_t *)buffer->b_data + (size_t)offset * buffer->b_disk->d_block_size,
						  NULL);
		backing_mutation_end(&guard);

		/* Reports why the run could not be written. */
		if (error != 0)
			return error;

		/* Counts what was written and steps past the run. */
		io_stats_record(IO_BUF_UNJOURNALED_WRITE, (uint64_t)count * buffer->b_disk->d_block_size);
		written |= buf_unjournaled_bits(offset, count);
		first += run;
	}

	/* Takes the written blocks out of the record: they no longer wait to be written. */
	irq = spin_lock_irqsave(&buffer->b_lock);
	buffer->b_unjournaled &= ~written;
	buffer->b_metadata &= ~written;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~written;
	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Succeeded: the line's unjournaled blocks are written. */
	return 0;
}

/* Tells which of a line's records a block is in: 0 none, 1 metadata, 2 and on an owner's. */
static unsigned
line_kind(
	const struct buf *buffer,
	uint32_t block)
{
	uint32_t bit;
	unsigned slot;

	/* Looks for the block among the metadata, then among each owner's. */
	bit = buf_unjournaled_bits(block, 1);
	if ((buffer->b_metadata & bit) != 0)
		return 1;
	for (slot = 0; slot < BUF_OWNERS; slot++) {
		if ((buffer->b_owned[slot] & bit) != 0)
			return slot + 2U;
	}

	/* Succeeded: the block waits for no write. */
	return 0;
}

/*
 * Leaves the blocks of claims other than the writer's to their owners.
 *
 * An owner writes its blocks beneath the cache, so the line's copy of them
 * may be older than the disk's: they are noted (b_skipped), and wait for no
 * write any more, whatever becomes of the claims.  When the claim seen on
 * the line is gone before its blocks are found, every block that waits for
 * no write may have been its.  What a journal pinned stays the journal's to
 * write.  The caller is the line's busy owner.
 */
static void
line_leave_claimed(
	struct buf *buffer,
	const struct backing_claim *writer)
{
	const struct backing_claim *owner;
	unsigned long irq;
	uint32_t claimed;
	uint32_t block;
	unsigned slot;
	int error;

	/* Most lines hold no other claim's block. */
	error = backing_claim_find_extent_owner(buffer->b_disk, buffer->b_block, buffer->b_block_count, writer, &owner);
	if (error != 0 || owner == NULL)
		return;

	/* Finds the claimed blocks. */
	claimed = 0;
	for (block = 0; block < buffer->b_block_count; block++) {
		error = backing_claim_find_extent_owner(buffer->b_disk, buffer->b_block + block, 1, writer, &owner);
		if (error == 0 && owner != NULL)
			claimed |= buf_unjournaled_bits(block, 1);
	}

	irq = spin_lock_irqsave(&buffer->b_lock);

	/* The claim seen is gone: every block that waits for no write may have been its. */
	if (claimed == 0)
		claimed = buf_unjournaled_bits(0, buffer->b_block_count) &
		    ~(buffer->b_metadata | line_content(buffer) | buffer->b_unjournaled);

	/* What a journal pinned is left to the journal to write. */
	if (buffer->b_journal_pin != 0)
		claimed &= buffer->b_unjournaled | ~buffer->b_metadata;

	/* Notes the blocks left to their owners. */
	buffer->b_skipped |= claimed;

	/* They wait for no write any more. */
	buffer->b_unjournaled &= ~claimed;
	buffer->b_metadata &= ~claimed;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~claimed;

	spin_unlock_irqrestore(&buffer->b_lock, irq);
}

/* Tells whether a block of a line belongs to a claim, whose owner alone writes it. */
static int
line_claimed(
	const struct buf *buffer,
	uint32_t block)
{
	const struct backing_claim *foreign;
	int error;

	/* Asks who holds the block; a lookup that fails leaves the write to be judged. */
	foreign = NULL;
	error = backing_claim_find_extent_owner(buffer->b_disk, buffer->b_block + block, 1, NULL, &foreign);
	if (error != 0)
		return 0;
	if (foreign == NULL)
		return 0;

	/* Succeeded: another claim holds it. */
	return 1;
}

/* Writes a run of a line's blocks beneath the cache, as the filesystem; the caller is its busy owner. */
static int
line_write_run(
	struct buf *buffer,
	uint32_t first,
	uint32_t run)
{
	struct backing_mutation_guard guard;
	const uint8_t *data;
	int error;

	/* Admits the write as the filesystem's. */
	error = backing_mutation_begin_disk_filesystem(buffer->b_disk, buffer->b_block + first, run, &guard);
	if (error != 0)
		return error;

	/* Sends the run's bytes from their place in the line. */
	data = (const uint8_t *)buffer->b_data + (size_t)first * buffer->b_disk->d_block_size;
	error = disk_write_direct_context(buffer->b_disk, buffer->b_block + first, run, data, NULL);
	backing_mutation_end(&guard);
	if (error != 0)
		return error;

	/* Succeeded: the run is on its way to the disk. */
	return 0;
}

/*
 * Writes the blocks of a line that a record names, and takes what was
 * written out of the line's records, leaving the line clean when nothing
 * waits in it any more.  The caller is the line's busy owner.
 *
 * A run holds one owner's bytes and is claimed or not as one.  A run of
 * two blocks or more that fails for its bytes is written a block at a
 * time, and the blocks that fail when written by themselves are reported
 * in *bad.  Claimed blocks are left to their owner.  After a failure
 * nothing new is begun past the time until, but a failed run has at least
 * one of its blocks tested.  Returns 0 when every named block was written,
 * else the first failure; a failure that says nothing of the bytes ends
 * the writing and is returned.
 *
 * With last, the last writes of a volume that goes away, until is not looked
 * at: every request is timed there, and none is begun once last says that
 * the writes ended, the first block of a failed run too.
 */
static int
line_write_blocks(
	struct buf *buffer,
	uint32_t record,
	uint64_t until,
	uint32_t *bad,
	struct last_writes *last)
{
	uint64_t now;
	uint64_t began;
	unsigned long irq;
	uint32_t written;
	uint32_t skipped;
	uint32_t bit;
	uint32_t block;
	uint32_t first;
	uint32_t next;
	uint32_t run;
	unsigned kind;
	unsigned next_kind;
	unsigned slot;
	int claimed;
	int next_claimed;
	int failure;
	int error;

	*bad = 0;
	written = 0;
	skipped = 0;
	failure = 0;
	began = 0;

	/* Writes each run of the record's blocks in turn. */
	for (first = 0; first < buffer->b_block_count; first += run) {
		run = 1;
		bit = buf_unjournaled_bits(first, 1);
		if ((record & bit) == 0)
			continue;

		/* After a failure, nothing new is begun past the line's time. */
		if (last != NULL) {
			if (last->ended != 0)
				break;
		} else if (failure != 0) {
			now = clock_ticks();
			if (now >= until)
				break;
		}

		/* Cuts the run where the owner or the claim changes. */
		claimed = line_claimed(buffer, first);
		kind = line_kind(buffer, first);
		for (next = first + 1U; next < buffer->b_block_count; next++) {
			bit = buf_unjournaled_bits(next, 1);
			if ((record & bit) == 0)
				break;
			next_kind = line_kind(buffer, next);
			if (next_kind != kind)
				break;
			next_claimed = line_claimed(buffer, next);
			if (next_claimed != claimed)
				break;
		}
		run = next - first;

		/* Another claim's blocks are its owner's to write. */
		if (claimed) {
			written |= buf_unjournaled_bits(first, run);
			skipped |= buf_unjournaled_bits(first, run);
			continue;
		}

		/* Writes the run at once. */
		if (last != NULL)
			began = clock_ticks();
		error = line_write_run(buffer, first, run);
		if (error == 0) {
			written |= buf_unjournaled_bits(first, run);
			if (last != NULL)
				last->written = 1;
			continue;
		}
		if (last != NULL)
			last_failed(last, began, error);
		if (failure == 0)
			failure = error;

		/* An error that says nothing of the bytes ends the writing. */
		if (error != EIO && error != EFBIG) {
			failure = error;
			break;
		}

		/* A block that fails when written by itself is bad. */
		if (run == 1) {
			*bad |= buf_unjournaled_bits(first, 1);
			continue;
		}

		/* Writes a failed run a block at a time, the first of them whatever the time unless last ended. */
		for (block = first; block < next; block++) {
			if (last != NULL) {
				if (last->ended != 0)
					break;
			} else if (block != first) {
				now = clock_ticks();
				if (now >= until)
					break;
			}
			if (last != NULL)
				began = clock_ticks();
			error = line_write_run(buffer, block, 1);
			if (error == 0) {
				written |= buf_unjournaled_bits(block, 1);
				if (last != NULL)
					last->written = 1;
				continue;
			}
			if (last != NULL)
				last_failed(last, began, error);
			if (error != EIO && error != EFBIG)
				break;
			*bad |= buf_unjournaled_bits(block, 1);
		}
		if (error != 0 && error != EIO && error != EFBIG) {
			failure = error;
			break;
		}
	}

	/* Runs whose blocks could all be written one by one did not fail. */
	if ((failure == EIO || failure == EFBIG) && (record & ~written) == 0)
		failure = 0;

	/* Takes what was written out of the line's records. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_skipped |= skipped;
	buffer->b_metadata &= ~written;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~written;
	buffer->b_unjournaled &= ~written;
	line_clean_locked(buffer, 0);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports why a named block was not written. */
	if (failure != 0)
		return failure;

	/* Succeeded: every named block was written or left to its owner. */
	return 0;
}

/* Writes what waits in a line of a range by itself, after the line failed as one; the rest stays dirty. */
static int
line_write_range(
	struct buf *buffer,
	uint64_t start,
	uint64_t end)
{
	uint64_t now;
	uint64_t until;
	uint32_t record;
	uint32_t content;
	uint32_t bad;
	int error;

	/* Takes the range's blocks that wait to be written. */
	content = line_content(buffer);
	record = buffer->b_metadata | content | buffer->b_unjournaled;
	record &= line_range_bits(buffer, start, end);

	/* Writes them, with the time a line may fail in. */
	now = clock_ticks();
	until = failing_until(0, now);
	error = line_write_blocks(buffer, record, until, &bad, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the range's blocks are on their way to the disk. */
	return 0;
}

/* Reports the time up to which a line that began to fail at began may still begin another write. */
static uint64_t
failing_until(
	uint64_t failing,
	uint64_t began)
{
	uint64_t budget;

	/* A sync out of time gives the line no more than its first tries. */
	budget = kern_ms_to_ticks(BUF_SYNC_FAILING_MS);
	if (failing >= budget)
		return began;

	/* Succeeded: what is left of the sync's time, from when the line began. */
	return began + (budget - failing);
}

/*
 * Gives up blocks of a line that will not be written: notes each run and its
 * owner in the sync's tries and takes it out of the line's records.  A run
 * the tries have no room for stays, for a later sync to give up and report.
 */
static void
line_lose(
	struct buf *buffer,
	struct disk_tries *tries,
	uint32_t lost,
	int error)
{
	struct disk_lost *entry;
	unsigned long irq;
	unsigned flags;
	uint32_t left;
	uint32_t record;
	uint32_t noted;
	uint32_t whole;
	uint32_t first;
	uint32_t run;
	unsigned slot;

	irq = spin_lock_irqsave(&buffer->b_lock);
	left = buffer->b_skipped;

	/* Notes each owner's runs of the lost blocks, as far as there is room. */
	noted = 0;
	for (slot = 0; slot < BUF_OWNERS; slot++) {
		record = buffer->b_owned[slot] & lost;
		first = 0;
		while (tries->lost_count < DISK_LOST_MAX) {
			run = buf_unjournaled_next_run(record, &first);
			if (run == 0)
				break;
			entry = &tries->lost[tries->lost_count];
			entry->block = buffer->b_block + first;
			entry->count = run;
			entry->owner = buffer->b_owner[slot];
			entry->error = error;
			tries->lost_count++;
			noted |= buf_unjournaled_bits(first, run);
			first += run;
		}
	}

	/* Only what was noted is given up. */
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~noted;
	buffer->b_unjournaled &= ~noted;
	buffer->b_failures[1] = 0;

	/*
	 * A line given up whole holds nothing worth reading.  Part of one stays
	 * valid: a disk that cannot read the bad block could not bring back the
	 * rest of the line either.
	 */
	flags = 0;
	whole = buf_unjournaled_bits(0, buffer->b_block_count);
	if (noted == whole)
		flags = BUF_VALID;
	line_clean_locked(buffer, flags);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* The blocks left to other claims are all that the line has to read again. */
	line_read_left(buffer, left);
}

/*
 * Makes a line that has just become clean valid again by reading only the
 * blocks left to other claims, since the disk may not read its other blocks.
 * A line whose blocks cannot be read stays to be read whole.  The caller is
 * the line's busy owner.
 */
static void
line_read_left(
	struct buf *buffer,
	uint32_t left)
{
	uint8_t *data;
	unsigned long irq;
	uint32_t first;
	uint32_t run;
	int error;

	/* A line that still waits keeps its marks, and one without them needs nothing. */
	if (left == 0 || (buffer->b_flags & BUF_DIRTY) != 0)
		return;

	/* Reads each run into its place. */
	first = 0;
	for (;;) {
		run = buf_unjournaled_next_run(left, &first);
		if (run == 0)
			break;
		data = (uint8_t *)buffer->b_data + (size_t)first * buffer->b_disk->d_block_size;
		error = disk_read_direct(buffer->b_disk, buffer->b_block + first, run, data);
		if (error != 0)
			return;
		first += run;
	}

	/* Every block of the line is known again. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_flags |= BUF_VALID;

	spin_unlock_irqrestore(&buffer->b_lock, irq);
}

/*
 * Adds a failed request of the last writes: its time, and whether it ends
 * them, as the disk refuses every write or the failures used up their time.
 */
static void
last_failed(
	struct last_writes *last,
	uint64_t began,
	int error)
{
	uint64_t now;
	int status;

	/* Charges the time the request took. */
	now = clock_ticks();
	last->failing += now - began;

	/* A want of memory says nothing of the disk. */
	if (error != ENOMEM)
		last->failed++;

	/* A disk that refuses the write, or is gone, takes nothing more. */
	status = disk_media_status(last->disk);
	if (error == ENXIO ||
	    error == EROFS ||
	    error == EOPNOTSUPP ||
	    status != 0) {
		last->ended = BUF_LEFT_GONE;
		return;
	}

	/* The failures have had their time. */
	if (last->failing >= last->limit)
		last->ended = BUF_LEFT_TIME;
}

/*
 * Reads the volume's first block once, after many lines failed with nothing
 * written: a disk that cannot read it either takes nothing more.
 */
static void
last_probe(
	struct last_writes *last)
{
	uint64_t began;
	void *data;
	int error;

	/* Without memory for the block the question is left out. */
	data = kern_malloc(last->disk->d_block_size);
	if (data == NULL)
		return;

	/* Asks the disk, and counts a failed answer as a failed request. */
	began = clock_ticks();
	error = disk_read_direct(last->disk, 0, 1, data);
	kern_free(data);
	if (error == 0)
		return;
	last_failed(last, began, error);
	last->ended = BUF_LEFT_GONE;
}

/* Takes a buffer's busy flag if nobody holds it, without waiting; reports whether it did. */
static int
busy_try(
	struct buf *buffer)
{
	unsigned long irq;
	int taken;

	/* Takes the flag when it is free. */
	taken = 0;
	irq = spin_lock_irqsave(&buffer->b_lock);

	if (!buffer->b_busy) {
		buffer->b_busy = 1;
		taken = 1;
	}

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports whether the line is the caller's now. */
	return taken;
}

/*
 * Reports the blocks of a range in a line that still wait to be written and
 * may be: all that wait, or, in a line a journal pins, only those that
 * ordinary writes left.  The caller holds b_lock.
 */
static uint32_t
line_left(
	const struct buf *buffer,
	uint64_t start,
	uint64_t end)
{
	uint32_t waiting;
	uint32_t bits;

	/* A clean line, or one that holds nothing valid, has nothing to write. */
	if ((buffer->b_flags & (BUF_DIRTY | BUF_VALID)) != (BUF_DIRTY | BUF_VALID))
		return 0;

	/* Takes what waits, leaving the journal's own blocks of a pinned line. */
	waiting = buffer->b_unjournaled;
	if (buffer->b_journal_pin == 0)
		waiting = buffer->b_metadata | line_content(buffer) | buffer->b_unjournaled;

	/* Succeeded: the range's part of it. */
	bits = line_range_bits(buffer, start, end);
	return waiting & bits;
}

/*
 * Writes what a line of a range has left as part of the last writes.  A line
 * that fails is marked as tried, unless it failed for want of memory and may
 * be tried once more.  The caller is the line's busy owner.
 */
static int
line_write_left(
	struct buf *buffer,
	uint64_t start,
	uint64_t end,
	struct last_writes *last,
	int retry)
{
	unsigned long irq;
	uint32_t record;
	uint32_t bad;
	int error;

	/* Takes the blocks that wait and may be written. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	record = line_left(buffer, start, end);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	if (record == 0)
		return 0;

	/* Writes them, timing every request. */
	error = line_write_blocks(buffer, record, 0, &bad, last);
	if (error == 0)
		return 0;

	/* Marks the line as failed, and as tried unless memory was short and it may go again. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_flags |= BUF_ERROR;
	if (error != ENOMEM || !retry)
		buffer->b_flags |= BUF_TRIED;

	/* Counts a line that memory was short for to the last. */
	if (error == ENOMEM && !retry)
		last->short_lines++;

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports why the line was not written. */
	return error;
}

/*
 * One round of the last writes over the lines of a disk from start to end in
 * the order of their blocks: the lines that failed before (failed set) or
 * the others.  With leap, a line that fails is followed by a jump over 1, 3,
 * 7 and more lines, since bad blocks lie together and a slow one would use
 * up the time before the good ones behind them are reached; the last line
 * jumped over is tried when the round ends.
 */
static void
write_left_pass(
	struct disk *leaf,
	uint64_t start,
	uint64_t end,
	int failed,
	int leap,
	struct last_writes *last)
{
	struct buf *buffer;
	uint64_t after;
	uint64_t limit;
	uint64_t passed;
	uint64_t began;
	uint64_t skip;
	uint64_t stride;
	uint32_t record;
	unsigned flags;
	unsigned long irq;
	int has_failed;
	int waited;
	int taken;
	int error;

	/* Begins at the head of the first line, which a disk may start inside. */
	after = start;
	if (leaf->d_block_size < KERN_PAGE_SIZE)
		after -= after % (KERN_PAGE_SIZE / leaf->d_block_size);
	limit = end;
	skip = 0;
	stride = 0;
	passed = 0;

	/* Takes the lines in block order, jumping over some after a failure. */
	for (;;) {
		/* At the end, goes back for the last line jumped over. */
		buffer = dirty_next(leaf, after, limit, 1);
		if (buffer == NULL) {
			if (passed == 0 || last->ended != 0)
				break;
			after = passed - 1U;
			limit = passed;
			passed = 0;
			skip = 0;
			continue;
		}
		after = buffer->b_block + buffer->b_block_count;

		/* Leaves out a line already tried, of the other kind, or with nothing to write. */
		irq = spin_lock_irqsave(&buffer->b_lock);

		flags = buffer->b_flags;
		record = line_left(buffer, start, end);

		spin_unlock_irqrestore(&buffer->b_lock, irq);

		has_failed = 0;
		if ((flags & BUF_ERROR) != 0)
			has_failed = 1;
		if ((flags & BUF_TRIED) != 0 || has_failed != failed || record == 0) {
			drop_caller_reference(buffer);
			continue;
		}

		/* Jumps over the lines behind a failure. */
		if (leap && skip > 0) {
			skip--;
			passed = buffer->b_block + 1U;
			drop_caller_reference(buffer);
			continue;
		}

		/* Nothing more is begun once the writes ended. */
		if (last->ended != 0) {
			drop_caller_reference(buffer);
			break;
		}

		/* Takes the line, waiting for another holder's write. */
		waited = 0;
		began = 0;
		taken = busy_try(buffer);
		if (!taken) {
			began = clock_ticks();
			error = busy_acquire(buffer);
			if (error != 0) {
				drop_caller_reference(buffer);
				continue;
			}
			waited = 1;
		}

		/* A write waited for that left the line failed counts with the failures. */
		if (waited) {
			irq = spin_lock_irqsave(&buffer->b_lock);

			flags = buffer->b_flags;
			record = line_left(buffer, start, end);

			spin_unlock_irqrestore(&buffer->b_lock, irq);

			if (record != 0 && (flags & BUF_ERROR) != 0) {
				last_failed(last, began, EIO);
				if (last->ended != 0) {
					buf_release(buffer);
					break;
				}
			}
		}

		/* Writes the line and lets it go. */
		error = line_write_left(buffer, start, end, last, !failed);
		buf_release(buffer);

		/* A failure widens the jump, a success ends it. */
		if (error == 0)
			stride = 0;
		else
			stride = stride * 2U + 1U;
		skip = stride;
		passed = 0;

		/* Many lines failing with nothing written ask the disk whether it is there. */
		if (error != 0 && error != ENOMEM && error != EBUSY && !last->written) {
			last->failed_lines++;
			if (last->failed_lines == LAST_WRITE_PROBE_LINES && last->ended == 0)
				last_probe(last);
		}
	}
}

/*
 * Gives up what a line of a range still has to write, and reads it from the
 * disk again when the line stays dirty for its neighbour's blocks, the disk
 * is readable (takes I/O) and has not failed.  The caller is the line's busy
 * owner.
 */
static void
line_discard(
	struct buf *buffer,
	uint64_t start,
	uint64_t end,
	int readable,
	struct buf_left *left)
{
	uint8_t *data;
	unsigned long irq;
	uint32_t own;
	uint32_t journal;
	uint32_t content;
	uint32_t metadata;
	uint32_t lost;
	uint32_t first;
	uint32_t run;
	unsigned slot;
	int dirty;
	int error;

	irq = spin_lock_irqsave(&buffer->b_lock);

	/* A line written meanwhile has nothing to give up. */
	if ((buffer->b_flags & BUF_DIRTY) == 0) {
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		return;
	}

	/* Sorts the range's waiting blocks by what they are. */
	own = line_range_bits(buffer, start, end);
	journal = 0;
	if (buffer->b_journal_pin != 0)
		journal = buffer->b_metadata & ~buffer->b_unjournaled & own;
	content = line_content(buffer) & own;
	metadata = buffer->b_metadata & own & ~journal;
	lost = (buffer->b_metadata | line_content(buffer) | buffer->b_unjournaled) & own;

	/* Takes them out of the line's records, with the failures counted for them. */
	buffer->b_metadata &= ~own;
	for (slot = 0; slot < BUF_OWNERS; slot++)
		buffer->b_owned[slot] &= ~own;
	buffer->b_unjournaled &= ~own;
	if (lost != 0) {
		buffer->b_failures[0] = 0;
		buffer->b_failures[1] = 0;
	}

	/*
	 * A journal's pin that only the range's blocks held goes with them.  It
	 * stays while another journaled block remains, even a neighbour's
	 * committed one under the range's own pin, which then waits until the
	 * neighbour commits the line again, as the pin does not say whose it is.
	 */
	if ((buffer->b_metadata & ~buffer->b_unjournaled) == 0)
		buffer->b_journal_pin = 0;

	/* The blocks are read from the disk before anyone believes them again. */
	buffer->b_skipped |= lost;
	buffer->b_flags &= ~BUF_TRIED;
	line_clean_locked(buffer, BUF_VALID);
	dirty = 0;
	if ((buffer->b_flags & BUF_DIRTY) != 0)
		dirty = 1;

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/*
	 * A line that stays for its neighbour reads the given-up blocks again,
	 * unless the disk takes no I/O, or failed a write or a flush: it is not
	 * waited for twice.
	 */
	first = 0;
	while (dirty &&
	       readable &&
	       left->ended == 0 &&
	       left->failed == 0 &&
	       left->flush_error == 0) {
		run = buf_unjournaled_next_run(lost, &first);
		if (run == 0)
			break;
		data = (uint8_t *)buffer->b_data + (size_t)first * buffer->b_disk->d_block_size;
		error = disk_read_direct(buffer->b_disk, buffer->b_block + first, run, data);
		if (error != 0) {
			left->ended = BUF_LEFT_TIME;
			break;
		}

		/* The run reads as the disk has it. */
		irq = spin_lock_irqsave(&buffer->b_lock);

		buffer->b_skipped &= ~buf_unjournaled_bits(first, run);

		spin_unlock_irqrestore(&buffer->b_lock, irq);

		first += run;
	}

	/* Adds up what was given up. */
	left->content += blocks_in(content) * buffer->b_disk->d_block_size;
	left->metadata += blocks_in(metadata) * buffer->b_disk->d_block_size;
	left->journal += blocks_in(journal) * buffer->b_disk->d_block_size;
}

/* Reports how many blocks a line's bits name. */
static uint64_t
blocks_in(
	uint32_t bits)
{
	uint64_t count;
	uint32_t first;
	uint32_t run;

	/* Adds up the runs. */
	count = 0;
	first = 0;
	for (;;) {
		run = buf_unjournaled_next_run(bits, &first);
		if (run == 0)
			break;
		count += run;
		first += run;
	}

	/* Succeeded: the number of blocks. */
	return count;
}

/* Reports the bits of a line's blocks that lie from start to end on the leaf. */
static uint32_t
line_range_bits(
	const struct buf *buffer,
	uint64_t start,
	uint64_t end)
{
	uint64_t low;
	uint64_t high;

	/* Places the range inside the line. */
	low = 0;
	if (start > buffer->b_block)
		low = start - buffer->b_block;
	high = buffer->b_block_count;
	if (end < buffer->b_block + buffer->b_block_count)
		high = end - buffer->b_block;

	/* Succeeded: the range's blocks of the line. */
	return buf_unjournaled_bits(low, high - low);
}

/*
 * Judges a line whose write failed for its bytes, for the blocks failed
 * names among own, the blocks of the disk being synced: writes its
 * metadata and then its content apart, so that a file's bad sector is not
 * taken for the volume's, and counts the failure.  The other blocks, which
 * a neighbouring partition shares the line with, stay as they are for its
 * syncs, and so does the count while they wait.
 *
 * Without tries the failure is only reported.  Content that used up its
 * tries is given up, only the blocks that failed when written by
 * themselves; the others wait for a later sync.  Returns 0 when the line
 * needs no further report (written, or its content noted in tries), else
 * the failure of the metadata or, without tries, of what was not written.
 */
static int
line_failed(
	struct buf *buffer,
	struct disk *leaf,
	struct disk_tries *tries,
	uint32_t failed,
	uint32_t own,
	uint64_t until)
{
	unsigned long irq;
	uint32_t metadata;
	uint32_t content;
	uint32_t bad;
	unsigned kind;
	int metadata_left;
	int counts;
	int last;
	int error;

	/* The bad block may be one nobody wrote, or another kind's: the metadata goes first. */
	failed &= own;
	bad = 0;
	metadata_left = 0;
	error = 0;
	metadata = buffer->b_metadata & failed;
	if (metadata != 0)
		error = line_write_blocks(buffer, metadata, until, &bad, NULL);
	if (error != 0 && error != EIO && error != EFBIG)
		return error;
	if (error != 0)
		metadata_left = 1;

	/* The content goes once all the metadata is on the disk. */
	if (!metadata_left) {
		/* A line with no metadata left to write has no failures of metadata to go on counting. */
		if (buffer->b_metadata == 0)
			buffer->b_failures[0] = 0;

		content = line_content(buffer) & failed;
		bad = 0;
		if (content != 0)
			error = line_write_blocks(buffer, content, until, &bad, NULL);
		if (error != 0 && error != EIO && error != EFBIG)
			return error;

		/* Everything was written: the failure was no block of these. */
		if (error == 0) {
			irq = spin_lock_irqsave(&buffer->b_lock);

			if ((buffer->b_metadata & ~own) == 0 && (buffer->b_metadata & own & ~failed) == 0)
				buffer->b_failures[0] = 0;
			if ((line_content(buffer) & ~own) == 0)
				buffer->b_failures[1] = 0;
			line_clean_locked(buffer, 0);

			spin_unlock_irqrestore(&buffer->b_lock, irq);
			return 0;
		}
	}

	/* A plain sync only reports it. */
	if (tries == NULL)
		return error;

	/* Content whose file nobody here can tell is neither counted nor given up. */
	if (tries->keep_content && !metadata_left) {
		if (tries->content_error == 0)
			tries->content_error = error;
		return 0;
	}

	/* Counts the failure in the count of the kind that failed. */
	last = 0;
	kind = 0;
	if (!metadata_left)
		kind = 1;
	counts = disk_failure_counts(leaf, error);
	if (counts)
		last = disk_failure_next(&buffer->b_failures[kind], &buffer->b_failed_at[kind], tries->started);

	/* Metadata that used up its tries is the file system's to judge. */
	if (metadata_left) {
		if (last)
			tries->used_up = error;
		return error;
	}

	/* Content is told of, and at its last try the blocks tested alone are given up. */
	if (tries->content_error == 0)
		tries->content_error = error;
	if (!last)
		return 0;
	line_lose(buffer, tries, bad, error);

	/* What was not tested, or found no room, is given up at the next sync that fails it. */
	content = line_content(buffer) & failed;
	if (content != 0)
		buffer->b_failures[1] = 2;
	return 0;
}

/*
 * Takes the dirty line of a disk at or after a block and before end,
 * referenced; a line a journal pins is taken only when pinned is set.
 */
static struct buf *
dirty_next(
	struct disk *leaf,
	uint64_t after,
	uint64_t end,
	int pinned)
{
	struct buf *buffer;
	unsigned long irq;

	/* Steps over the pinned lines in block order, unless they are asked for. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	for (;;) {
		buffer = dirty_index_at_or_after(leaf, after);
		if (buffer == NULL || buffer->b_block >= end) {
			buffer = NULL;
			break;
		}
		if (buffer->b_journal_pin == 0 || pinned) {
			refcount_get(&buffer->b_refs);
			break;
		}
		after = buffer->b_block + buffer->b_block_count;
	}

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* No line is left. */
	if (buffer == NULL)
		return NULL;

	/* Takes it off the LRU under the lower-ranked cache lock, as a lookup does. */
	irq = spin_lock_irqsave(&cache_lock);

	lru_remove_locked(buffer);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Succeeded: the line, the caller's to let go. */
	return buffer;
}

/*
 * Writes one line of a pass and lets it go.  A line that fails for its bytes
 * is judged, its blocks of the disk synced only, and its time added to the
 * pass's failing time.  Returns an error that ends the pass, or 0.
 */
static int
pass_line(
	struct buf_pass *pass,
	struct buf *buffer)
{
	uint64_t began;
	uint64_t until;
	uint64_t now;
	uint32_t own;
	int bytes_failed;
	int error;

	/* Writes the line as its busy owner, with its neighbours unless one of them failed. */
	began = clock_ticks();
	bytes_failed = 0;
	error = busy_acquire(buffer);
	if (error == 0 && buffer->b_journal_pin == 0) {
		if (pass->alone) {
			error = writeback_line(buffer, NULL, 1);
		} else {
			error = buf_writeback(buffer);

			/* A run of lines fails as one: each line answers for itself. */
			if (error == EIO || error == EFBIG)
				error = writeback_line(buffer, NULL, 1);
		}

		/* A line that fails by itself is written apart and judged. */
		if (error == EIO || error == EFBIG)
			bytes_failed = 1;
	}
	if (bytes_failed) {
		own = line_range_bits(buffer, pass->start, pass->end);
		until = failing_until(*pass->failing, began);
		error = line_failed(buffer, pass->leaf, pass->tries, UINT32_MAX, own, until);
		now = clock_ticks();
		*pass->failing += now - began;

		/* The first line of metadata that failed is tried first by the next sync. */
		if ((error == EIO || error == EFBIG) && pass->suspect == 0 && (buffer->b_metadata & own) != 0)
			pass->suspect = buffer->b_block + 1U;
	}
	buf_release(buffer);

	/* Keeps the first failure for the pass to report. */
	if (error != 0 && pass->first_error == 0)
		pass->first_error = error;

	/* An error that says nothing of the bytes ends the pass. */
	if (error != 0 && error != EIO && error != EFBIG)
		return error;

	/* Succeeded: the pass goes on. */
	return 0;
}

/* Writes out aged dirty buffers every interval, forever. */
static void
flusher(
	void *argument)
{
	uint64_t now;
	unsigned index;

	/* The flusher takes no argument. */
	(void)argument;

	/* Sleeps an interval, then writes what has been dirty long enough. */
	for (;;) {
		/* Waits for the next interval. */
		now = sched_ticks();
		sched_sleep(now + BUF_FLUSH_INTERVAL);

		/*
		 * Lets each registered filesystem commit first, under the
		 * registry lock, so that no hook is removed while it runs.
		 */
		mutex_lock(&flusher_hooks_lock);

		/* Calls every registered hook with its argument. */
		for (index = 0; index < BUF_FLUSHER_HOOKS; index++) {
			if (flusher_hooks[index] != NULL)
				flusher_hooks[index](flusher_hook_arguments[index]);
		}

		mutex_unlock(&flusher_hooks_lock);

		/* Writes the buffers that have been dirty for longer than the age. */
		now = sched_ticks();
		if (now > BUF_FLUSH_AGE)
			(void)flush_aged(now - BUF_FLUSH_AGE);

		/* Makes what the workers wrote durable. */
		writeback_flush_noted();
	}
}

/*
 * Takes a reference to the oldest dirty buffer a journal does not pin,
 * when it has been dirty since the cutoff tick or earlier.  A buffer of one
 * of the count skipped physical disks met on the way goes to the end of the
 * list, so that it is met only once.  After BUF_DIRTY_HOLD such buffers the
 * index guard is let go for a moment and the walk starts again at the head,
 * where none of them is any more.
 */
static struct buf *
oldest_aged(
	uint64_t cutoff,
	struct disk *const *skipped,
	unsigned count)
{
	struct buf *candidate;
	struct buf *next;
	struct disk *leaf;
	unsigned long irq;
	unsigned index;
	unsigned moved;

	/*
	 * Walks the dirty list, which is in the order buffers became dirty,
	 * past the old buffers a journal pins.
	 */
	irq = spin_lock_irqsave(&dirty_index_lock);

	candidate = dirty_head;
	moved = 0;
	while (candidate != NULL && candidate->b_dirty_tick <= cutoff) {
		next = candidate->b_dirty_next;
		if (!candidate->b_journal_pin) {
			/* Looks the buffer's physical disk up among those skipped. */
			leaf = readahead_leaf(candidate->b_disk);
			for (index = 0; index < count; index++) {
				if (skipped[index] == leaf)
					break;
			}

			/* A disk that is not skipped gives the buffer. */
			if (index == count)
				break;

			dirty_requeue_locked(candidate);
			moved++;
		}
		candidate = next;

		/* Lets interrupts and the other users of the list in, after enough moves. */
		if (moved == BUF_DIRTY_HOLD) {
			spin_unlock_irqrestore(&dirty_index_lock, irq);
			irq = spin_lock_irqsave(&dirty_index_lock);
			candidate = dirty_head;
			moved = 0;
		}
	}

	/* Holds a buffer old enough to write; a younger one is not taken. */
	if (candidate != NULL && candidate->b_dirty_tick <= cutoff) {
		refcount_get(&candidate->b_refs);
	} else {
		candidate = NULL;
	}

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Reports the buffer, or NULL when none is old enough. */
	return candidate;
}

/*
 * Writes back every buffer dirty since the cutoff tick or earlier, then
 * flushes the devices written to.
 *
 * The global dirty list is in the order buffers became dirty, so the pass
 * stops at the first younger one.  A buffer whose write fails goes to the
 * end of the list and the pass goes on.  An error that says nothing of the
 * bytes skips the rest of that physical disk for the pass.  Once the failed
 * writes of the pass have taken BUF_SYNC_FAILING_MS, any further failure
 * skips its disk the same way, so that the lines of the other disks are
 * still written.  After a pass that skipped a disk, that disk's failed lines
 * go behind its lines not tried, which the next pass so takes first.
 * Returns the first failure.
 */
static int
flush_aged(
	uint64_t cutoff)
{
	struct disk *leaves[BUF_FLUSH_LEAVES];
	struct disk *skipped[BUF_FLUSH_LEAVES];
	struct buf *candidate;
	unsigned long irq;
	uint64_t began;
	uint64_t failing;
	uint64_t budget;
	unsigned count;
	unsigned skips;
	unsigned index;
	unsigned written;
	int first_error;
	int error;
	int known;

	/*
	 * Writes the oldest dirty buffer while it is old enough.  A buffer
	 * rewritten during its own write stays first, so a pass is bounded.
	 */
	count = 0;
	skips = 0;
	first_error = 0;
	failing = 0;
	budget = kern_ms_to_ticks(BUF_SYNC_FAILING_MS);
	for (written = 0; written < BUF_FLUSH_PASS_MAX; written++) {
		/* Takes the oldest buffer; the pass ends when none is old enough. */
		candidate = oldest_aged(cutoff, skipped, skips);
		if (candidate == NULL)
			break;

		/* Looks the buffer's device up among those already written to. */
		known = 0;
		for (index = 0; index < count; index++) {
			if (leaves[index] == candidate->b_disk)
				known = 1;
		}

		/* Remembers a new device, so that it is flushed after the pass. */
		if (!known && count < BUF_FLUSH_LEAVES) {
			leaves[count] = candidate->b_disk;
			count++;
		}

		/* Takes the buffer off the reclaim list while it is written. */
		irq = spin_lock_irqsave(&cache_lock);

		lru_remove_locked(candidate);

		spin_unlock_irqrestore(&cache_lock, irq);

		/* Writes the buffer, which leaves the dirty list when clean. */
		began = clock_ticks();
		error = busy_acquire(candidate);
		if (error == 0)
			error = buf_writeback(candidate);
		if (error == 0) {
			buf_release(candidate);
			continue;
		}

		if (first_error == 0)
			first_error = error;
		failing += clock_ticks() - began;

		/* It is tried again when its turn comes round. */
		dirty_requeue(candidate);

		/*
		 * The other buffers of a disk that fails for no reason of the
		 * bytes would meet the same, and a disk that still fails after
		 * the time for failures is left for this pass.
		 */
		if ((error != EIO && error != EFBIG) || failing >= budget) {
			if (skips == BUF_FLUSH_LEAVES) {
				buf_release(candidate);
				break;
			}
			skipped[skips] = readahead_leaf(candidate->b_disk);
			skips++;
		}
		buf_release(candidate);
	}

	/* A skipped disk's failed lines go behind its lines not tried. */
	if (skips != 0)
		dirty_requeue_failed(skipped, skips);

	/* Makes the written buffers durable on each device. */
	for (index = 0; index < count; index++)
		(void)bio_flush(leaves[index]);

	/* Reports the first write that failed. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every aged buffer was written. */
	return 0;
}

/*
 * Asks whether a write to a disk may stay in the cache: the disk is
 * write-cached, the write is not made under a backing claim, and dirty
 * memory is within its bound.
 */
static int
writes_delayed(
	const struct disk *disk,
	const struct io_context *context,
	int raw)
{
	uint64_t dirty;

	/* A write-through disk sends every write to the device, but for a raw writer's. */
	if ((disk->d_flags & DISK_WRITE_CACHED) == 0 && !raw)
		return 0;

	/*
	 * A write made under a backing claim (a formatter's lease, a loop
	 * device's file) goes to the device while the claim authorizes it: a
	 * later write-back carries no claim, and the claimed range refuses it.
	 */
	if (context != NULL && context->claim != NULL)
		return 0;

	/* Past the bound a write goes through at once, which bounds dirty memory. */
	dirty = atomic_u64_load_acquire(&cache_dirty_bytes);
	if (dirty > dirty_limit_of(disk))
		return 0;

	/* Succeeded: reports that the write may wait in the cache. */
	return 1;
}

/*
 * Copies a range into its lines and marks them dirty without writing
 * them back; with a nonzero pin, the lines are also pinned for a journal
 * under that tag.
 */
static int
write_lines(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	struct disk *leaf;
	struct buf *buffer;
	const uint8_t *in;
	uint64_t mapped;
	uint64_t end;
	uint64_t line_bytes;
	uint64_t line_blocks;
	uint64_t line_start;
	uint64_t offset_blocks;
	uint64_t amount_blocks;
	unsigned long irq;
	int full;
	int error;

	/* Rejects a missing buffer or an empty range. */
	in = data;
	if (data == NULL || count == 0)
		return EINVAL;

	/* Refuses a read-only disk. */
	if ((disk->d_flags & DISK_READ_ONLY) != 0)
		return EROFS;

	/* Resolves the range to the leaf disk. */
	error = disk_resolve_range(disk, block, count, &leaf, &mapped);
	if (error != 0)
		return error;

	/* Counts the write. */
	io_stats_record(IO_BUF_WRITE, (uint64_t)count * leaf->d_block_size);

	/* Copies into each line in turn, leaving it dirty. */
	end = mapped + count;
	while (mapped < end) {
		/* Measures the line: a page, or one block larger than a page. */
		if (leaf->d_block_size > KERN_PAGE_SIZE)
			line_bytes = leaf->d_block_size;
		else
			line_bytes = KERN_PAGE_SIZE;

		/* Finds the part of the line the range covers. */
		line_blocks = line_bytes / leaf->d_block_size;
		line_start = mapped - mapped % line_blocks;
		offset_blocks = mapped - line_start;
		amount_blocks = line_blocks - offset_blocks;

		/* Stops the part at the end of the range. */
		if (amount_blocks > end - mapped)
			amount_blocks = end - mapped;

		/* A whole line inside the disk needs no read before the write. */
		full = 0;
		if (offset_blocks == 0 &&
		    amount_blocks == line_blocks &&
		    line_start + line_blocks <= leaf->d_block_count)
			full = 1;

		/* Takes the line, read first unless the write covers all of it. */
		error = acquire_line(leaf, mapped, !full, &buffer);
		if (error != 0)
			return error;

		/*
		 * Pins the line for the journal before it is dirty, so that no
		 * writer sees it dirty and unpinned: write-back and the flusher
		 * leave a pinned line alone until buf_unpin() with this tag.  A
		 * line an earlier transaction pinned takes the new tag, so that
		 * the earlier commit's unpin leaves it to this one (ws073-p051).
		 */
		if (pin != 0) {
			irq = spin_lock_irqsave(&buffer->b_lock);
			buffer->b_journal_pin = pin;
			spin_unlock_irqrestore(&buffer->b_lock, irq);
		}

		/*
		 * Copies the data into the line and leaves it dirty; the blocks
		 * are the journal's now, no longer unjournaled (ws073-p053).
		 */
		kern_memcpy_ram((uint8_t *)buffer->b_data + offset_blocks * leaf->d_block_size,
			    in,
			    (size_t)(amount_blocks * leaf->d_block_size));
		mark_dirty(buffer, offset_blocks, amount_blocks, 1, 0);
		buf_release(buffer);

		/* Steps past the part written. */
		in += amount_blocks * leaf->d_block_size;
		mapped += amount_blocks;
	}

	/* Succeeded: the lines hold the data. */
	return 0;
}

/*
 * Initializes the hook registry once.  Hooks take filesystem locks, so the
 * registry ranks below them.
 */
static void
flusher_hooks_init(
	void)
{
	int first;

	/* Only the first caller initializes the lock. */
	first = atomic_try_acquire_zero(&flusher_hooks_ready);
	if (first)
		(void)mutex_init(&flusher_hooks_lock, LOCK_RANK_WRITEBACK_CONTROL, "buffer flusher hooks");
}

/*
 * Writes one dirty line to its disk.
 *
 * A delayed write-back (the flusher, a sync) runs apart from the write that
 * dirtied the line and holds no filesystem guard of its own; it writes as
 * the filesystem, since the data was admitted when it was written.  An
 * immediate write-back runs inside its writer's guard and inherits it.
 */
static int
writeback_line(
	struct buf *buffer,
	const struct io_context *context,
	int delayed)
{
	uint64_t generation;
	struct io_context drain;
	const struct backing_claim *writer;
	int error;
	unsigned long irq;

	/* Rejects a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Rejects unsupported provenance before changing buffer completion state. */
	error = io_context_child(&drain, context, IO_CONTEXT_DRAIN);
	if (error != 0)
		return error;

	/* A clean buffer needs nothing; an invalid dirty one cannot be written. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	/* A clean buffer has nothing to write. */
	if (!(buffer->b_flags & BUF_DIRTY)) {
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		return 0;
	}

	/* A journal's pinned buffer waits for its commit. */
	if (buffer->b_journal_pin) {
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		return 0;
	}

	/* An invalid buffer holds nothing that could be written. */
	if (!(buffer->b_flags & BUF_VALID)) {
		spin_unlock_irqrestore(&buffer->b_lock, irq);
		return EIO;
	}

	/* Writes the data unlocked, remembering which generation it was. */
	generation = buffer->b_dirty_generation;
	buffer->b_io_state = BUF_IO_WRITING;
	buffer->b_io_inflight = 1;

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* The writer's own claim, if it has one, may write its own blocks. */
	writer = NULL;
	if (context != NULL)
		writer = context->claim;

	/*
	 * A line wider than a FAT cluster can hold another owner's claimed
	 * blocks (a swap file's, a loop image's) beside the ones that were
	 * changed.  Those blocks are written only by their owner, straight to
	 * the device, so the line's copy of them is not the one to write: such
	 * a line is written in runs that leave them out, and goes on being
	 * written so once the claim is gone, until it is clean.
	 */
	line_leave_claimed(buffer, writer);

	/* Writes the whole line, or only the blocks that wait and are its own to write. */
	stat_add(&stat_write_bios, 1);
	if (buffer->b_skipped == 0)
		error = writeback_line_whole(buffer, &drain, delayed);
	else
		error = writeback_line_runs(buffer, &drain);

	/* Records the outcome; only an unmodified buffer becomes clean. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	/* Clears the dirty record on a write nothing raced, and keeps it on a failure. */
	buffer->b_io_state = BUF_IO_IDLE;
	buffer->b_io_inflight = 0;
	buffer->b_error = error;
	if (error == 0 && generation == buffer->b_dirty_generation) {
		buffer->b_flags &= ~(BUF_DIRTY | BUF_ERROR);
		buffer->b_unjournaled = 0;
		origin_clear_locked(buffer);
		buffer->b_failures[0] = 0;
		buffer->b_failures[1] = 0;
		dirty_clear(buffer);
		stat_add(&cache_dirty_bytes,
		    (uint64_t)-(int64_t)buffer->b_size);

		/*
		 * The skipped blocks may have changed on the device under
		 * their owner, so the next reader reads the line again.
		 */
		if (buffer->b_skipped != 0)
			buffer->b_flags &= ~BUF_VALID;
		buffer->b_skipped = 0;
	} else if (error != 0) {
		buffer->b_flags |= BUF_ERROR | BUF_DIRTY | BUF_VALID;
		stat_add(&stat_writeback_errors, 1);
	}

	waitq_wake_all(&buffer->b_waitq);

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports why the write failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* The bound of dirty memory for a cache whose cap is cap bytes: a share of it, in whole pages. */
static uint64_t
dirty_limit_for(
	uint64_t cap)
{
	uint64_t limit;

	/* Takes the share, at least one page. */
	limit = cap / BUF_DIRTY_SHARE;
	limit &= ~(uint64_t)(KERN_PAGE_SIZE - 1U);
	if (limit < KERN_PAGE_SIZE)
		limit = KERN_PAGE_SIZE;

	/* Succeeded: the bound. */
	return limit;
}

/* Reports whether a disk's physical device takes page lists; read without the registry lock. */
static int
leaf_takes_pages(
	const struct disk *disk)
{
	const struct disk *leaf;

	/* Walks up the partitions, which stay while the disk is referenced. */
	leaf = disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;

	/* Succeeded: the device's capability. */
	return (leaf->d_flags & DISK_PAGE_VECTOR) != 0;
}

/* The bound of dirty memory a delayed write to a disk is held to. */
static uint64_t
dirty_limit_of(
	const struct disk *disk)
{
	uint64_t limit;

	/* A disk that writes one line at a time keeps the small bound. */
	limit = atomic_u64_load_acquire(&dirty_limit_bytes);
	if (!leaf_takes_pages(disk) && limit > BUF_DIRTY_SMALL)
		limit = BUF_DIRTY_SMALL;

	/* Succeeded: the bound. */
	return limit;
}

/*
 * Reports whether a line can go in a cluster: one whole page, dirty and
 * valid, pinned by no journal, not failed at its last write, holding no
 * blocks a claim's owner may have written beneath it, and not being read or
 * written; b_lock is held.
 */
static int
cluster_line_locked(
	const struct buf *buffer,
	uint64_t line_blocks)
{
	/* A line of another shape, or one not ready to write, goes alone. */
	if (buffer->b_block_count != line_blocks ||
	    buffer->b_memory.size != KERN_PAGE_SIZE ||
	    (buffer->b_flags & (BUF_DIRTY | BUF_VALID | BUF_ERROR)) != (BUF_DIRTY | BUF_VALID) ||
	    buffer->b_journal_pin != 0 ||
	    buffer->b_skipped != 0 ||
	    buffer->b_io_inflight)
		return 0;

	/* Succeeded: the line can be written with others. */
	return 1;
}

/* Takes a line's busy ownership for a cluster when nobody has it and it fits, without waiting. */
static int
cluster_take(
	struct buf *buffer,
	uint64_t line_blocks)
{
	unsigned long irq;
	int taken;

	/* Takes the line only as it is now. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	taken = !buffer->b_busy && cluster_line_locked(buffer, line_blocks);
	if (taken)
		buffer->b_busy = 1;

	spin_unlock_irqrestore(&buffer->b_lock, irq);

	/* Reports whether the line joined. */
	return taken;
}

/*
 * Becomes the only thread gathering a cluster, so that two writers do not
 * split one run of dirty lines between them.  The gatherer never waits, so
 * the wait is short.  Reports EINTR when the wait is interrupted.
 */
static int
cluster_pick_begin(
	void)
{
	uint64_t sequence;
	unsigned long irq;
	int error;

	/* Waits for the gatherer before this one. */
	irq = spin_lock_irqsave(&readahead_lock);

	while (cluster_picking) {
		sequence = waitq_sequence(&readahead_changed);
		error = waitq_sleep(&readahead_changed, &readahead_lock, sequence, 0, 0);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&readahead_lock, irq);
			return error;
		}
	}
	cluster_picking = 1;

	spin_unlock_irqrestore(&readahead_lock, irq);

	/* Succeeded: this thread gathers. */
	return 0;
}

/* Lets the next gatherer in. */
static void
cluster_pick_end(
	void)
{
	unsigned long irq;

	/* Clears the mark and wakes whoever waits for it. */
	irq = spin_lock_irqsave(&readahead_lock);

	cluster_picking = 0;
	waitq_wake_all(&readahead_changed);

	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Gathers the dirty lines on both sides of a line the caller owns: up to
 * BUF_RUN_PAGE_LINES adjacent lines of its disk, those before it first, so
 * that a run is written from its start.  The neighbours are referenced
 * under one hold of the cache lock and taken nearest first without
 * waiting; the first that cannot join ends that side.
 */
static void
cluster_gather(
	struct buf *buffer,
	struct buf_cluster *cluster,
	uint64_t line_blocks)
{
	struct buf *line;
	uint64_t block;
	unsigned middle;
	unsigned before;
	unsigned after;
	unsigned taken_before;
	unsigned taken_after;
	unsigned index;
	unsigned held;
	unsigned long irq;
	int ended;

	/*
	 * References the dirty neighbours the cache holds, before and then
	 * after, BUF_GATHER_HOLD lookups to a hold of the cache lock.  The
	 * dirty flag is only a hint here; cluster_take() looks again.
	 */
	middle = BUF_RUN_PAGE_LINES - 1U;
	cluster->slots[middle] = buffer;
	block = buffer->b_block;
	before = 0;
	after = 0;
	ended = 0;
	while (!ended && before < BUF_RUN_PAGE_LINES - 1U) {
		irq = spin_lock_irqsave(&cache_lock);

		for (held = 0; held < BUF_GATHER_HOLD && before < BUF_RUN_PAGE_LINES - 1U; held++) {
			line = NULL;
			if (block >= (uint64_t)(before + 1U) * line_blocks)
				line = hash_find_locked(buffer->b_disk, block - (uint64_t)(before + 1U) * line_blocks);
			if (line == NULL || (line->b_flags & BUF_DIRTY) == 0) {
				ended = 1;
				break;
			}
			refcount_get(&line->b_refs);
			lru_remove_locked(line);
			cluster->slots[middle - 1U - before] = line;
			before++;
		}

		spin_unlock_irqrestore(&cache_lock, irq);
	}
	ended = 0;
	while (!ended && before + after < BUF_RUN_PAGE_LINES - 1U) {
		irq = spin_lock_irqsave(&cache_lock);

		for (held = 0; held < BUF_GATHER_HOLD && before + after < BUF_RUN_PAGE_LINES - 1U; held++) {
			line = hash_find_locked(buffer->b_disk, block + (uint64_t)(after + 1U) * line_blocks);
			if (line == NULL || (line->b_flags & BUF_DIRTY) == 0) {
				ended = 1;
				break;
			}
			refcount_get(&line->b_refs);
			lru_remove_locked(line);
			cluster->slots[middle + 1U + after] = line;
			after++;
		}

		spin_unlock_irqrestore(&cache_lock, irq);
	}

	/* Takes the neighbours nearest first, and lets go of those past the first that cannot join. */
	for (taken_before = 0; taken_before < before; taken_before++) {
		if (!cluster_take(cluster->slots[middle - 1U - taken_before], line_blocks))
			break;
	}
	for (index = taken_before; index < before; index++)
		drop_caller_reference(cluster->slots[middle - 1U - index]);
	for (taken_after = 0; taken_after < after; taken_after++) {
		if (!cluster_take(cluster->slots[middle + 1U + taken_after], line_blocks))
			break;
	}
	for (index = taken_after; index < after; index++)
		drop_caller_reference(cluster->slots[middle + 1U + index]);

	/* Succeeded: the run of taken lines. */
	cluster->lines = &cluster->slots[middle - taken_before];
	cluster->count = taken_before + 1U + taken_after;
	cluster->own = taken_before;
}

/* Gives back the lines of a cluster other than the caller's own. */
static void
cluster_release(
	struct buf_cluster *cluster)
{
	unsigned index;

	/* Releases each neighbour's ownership and reference. */
	for (index = 0; index < cluster->count; index++) {
		if (index != cluster->own)
			buf_release(cluster->lines[index]);
	}
}

/*
 * Writes a cluster's lines to the disk as one page list, as the filesystem
 * would (a delayed write-back), and publishes each line's outcome.  When
 * nothing could be sent (the range is guarded, or the driver turned the
 * page list down) the lines are left as they were and *sent is zero.
 * Reports the outcome of the caller's own line.
 */
static int
cluster_write(
	struct buf_cluster *cluster,
	uint64_t line_blocks,
	int *sent)
{
	struct backing_mutation_guard guard;
	struct disk *disk;
	uint64_t start;
	uint64_t blocks;
	uint32_t completed;
	unsigned index;
	unsigned long irq;
	int error;
	int line_error;
	int own_error;

	/* Marks every line as being written, remembering the data's generation. */
	*sent = 0;
	disk = cluster->lines[0]->b_disk;
	start = cluster->lines[0]->b_block;
	blocks = (uint64_t)cluster->count * line_blocks;
	for (index = 0; index < cluster->count; index++) {
		irq = spin_lock_irqsave(&cluster->lines[index]->b_lock);
		cluster->generations[index] = cluster->lines[index]->b_dirty_generation;
		cluster->lines[index]->b_io_state = BUF_IO_WRITING;
		cluster->lines[index]->b_io_inflight = 1;
		cluster->pages[index] = cluster->lines[index]->b_memory.paddr;
		spin_unlock_irqrestore(&cluster->lines[index]->b_lock, irq);
	}

	/* Sends the run under the filesystem's guard, as one line's write-back would be. */
	completed = 0;
	error = backing_mutation_begin_disk_filesystem(disk, start, blocks, &guard);
	if (error == 0) {
		stat_add(&stat_write_bios, 1);
		io_stats_record(IO_BUF_RUN_WRITE, blocks * disk->d_block_size);
		error = disk_transfer_pages_context(disk, BIO_WRITE, start, (uint32_t)blocks,
		    cluster->pages, cluster->count, &completed, NULL);
		backing_mutation_end(&guard);
		if (error != EOPNOTSUPP || completed != 0)
			*sent = 1;
	}

	/* Nothing went: the lines are as they were, for the caller's other path. */
	if (!*sent) {
		for (index = 0; index < cluster->count; index++) {
			irq = spin_lock_irqsave(&cluster->lines[index]->b_lock);
			cluster->lines[index]->b_io_state = BUF_IO_IDLE;
			cluster->lines[index]->b_io_inflight = 0;
			waitq_wake_all(&cluster->lines[index]->b_waitq);
			spin_unlock_irqrestore(&cluster->lines[index]->b_lock, irq);
		}
		return error;
	}

	/* Publishes the confirmed prefix as clean; the rest stays dirty with the error. */
	own_error = 0;
	for (index = 0; index < cluster->count; index++) {
		line_error = 0;
		if ((uint64_t)(index + 1U) * line_blocks > completed)
			line_error = error != 0 ? error : EIO;
		finish_run_line(cluster->lines[index], cluster->generations[index], 1, line_error);
		if (index == cluster->own)
			own_error = line_error;
	}

	/* Reports the caller's line. */
	return own_error;
}

/*
 * Writes back a dirty line the caller owns, with the dirty lines beside it
 * as one page list when its disk takes page lists, and alone otherwise (a
 * line of another shape, a journal's pinned line, blocks another claim
 * owns, early boot).
 */
static int
writeback_cluster(
	struct buf *buffer)
{
	struct buf_cluster *cluster;
	const struct backing_claim *foreign;
	struct disk *disk;
	uint64_t line_blocks;
	unsigned long irq;
	int eligible;
	int error;
	int sent;

	/* Takes the cluster path only for a page-list disk and a thread that may wait. */
	disk = buffer->b_disk;
	if (thread_current() == NULL ||
	    disk->d_block_size == 0 ||
	    disk->d_block_size > KERN_PAGE_SIZE ||
	    KERN_PAGE_SIZE % disk->d_block_size != 0 ||
	    !leaf_takes_pages(disk))
		return writeback_line(buffer, NULL, 1);
	line_blocks = KERN_PAGE_SIZE / disk->d_block_size;

	/* A line that cannot be in a cluster goes the line's own way. */
	irq = spin_lock_irqsave(&buffer->b_lock);
	eligible = cluster_line_locked(buffer, line_blocks);
	spin_unlock_irqrestore(&buffer->b_lock, irq);
	if (!eligible)
		return writeback_line(buffer, NULL, 1);

	/* Gathers the neighbours, one gatherer at a time. */
	cluster = kern_malloc(sizeof(*cluster));
	if (cluster == NULL)
		return writeback_line(buffer, NULL, 1);
	if (cluster_pick_begin() != 0) {
		kern_free(cluster);
		return writeback_line(buffer, NULL, 1);
	}
	cluster_gather(buffer, cluster, line_blocks);
	cluster_pick_end();

	/* A lone line, or a run with blocks another claim owns (BUG-073), goes the line's own way. */
	foreign = NULL;
	error = 0;
	if (cluster->count > 1U)
		error = backing_claim_find_extent_owner(disk, cluster->lines[0]->b_block,
		    (uint64_t)cluster->count * line_blocks, NULL, &foreign);
	if (cluster->count == 1U || error != 0 || foreign != NULL) {
		cluster_release(cluster);
		kern_free(cluster);
		return writeback_line(buffer, NULL, 1);
	}

	/* Writes the run; when nothing could be sent, the line goes its own way. */
	error = cluster_write(cluster, line_blocks, &sent);
	cluster_release(cluster);
	kern_free(cluster);
	if (!sent)
		return writeback_line(buffer, NULL, 1);

	/* Reports the caller's line. */
	return error;
}

/*
 * Takes the oldest dirty line of a device (of any, when leaf is NULL) that
 * no journal pins, nobody uses and whose last write did not fail, busy and
 * referenced, looking at BUF_WRITEBACK_SCAN lines from the oldest (lines
 * being written stay on the list until they are clean).  A worker also
 * passes over a device whose medium is gone or whose read-ahead is
 * stopped.  NULL when there is none.
 */
static struct buf *
writeback_oldest(
	struct disk *leaf,
	int worker)
{
	struct buf *candidate;
	struct disk *device;
	unsigned long irq;
	unsigned seen;
	int taken;

	/* Walks a dirty list, in the order lines became dirty; the fields read are only hints here. */
	irq = spin_lock_irqsave(&dirty_index_lock);

	candidate = leaf != NULL ? leaf->d_dirty_buffers : dirty_head;
	for (seen = 0; candidate != NULL && seen < BUF_WRITEBACK_SCAN; seen++) {
		device = candidate->b_disk;
		if (candidate->b_journal_pin == 0 &&
		    !candidate->b_busy &&
		    !candidate->b_io_inflight &&
		    (candidate->b_flags & BUF_ERROR) == 0 &&
		    (!worker || (device->d_media_revoked == 0 && device->d_readahead_stops == 0))) {
			refcount_get(&candidate->b_refs);
			break;
		}
		candidate = leaf != NULL ? candidate->b_device_dirty_next : candidate->b_dirty_next;
	}
	if (seen == BUF_WRITEBACK_SCAN)
		candidate = NULL;

	spin_unlock_irqrestore(&dirty_index_lock, irq);

	/* Nothing is free to write. */
	if (candidate == NULL)
		return NULL;

	/* Takes the line off the reclaim list, then its ownership without waiting. */
	irq = spin_lock_irqsave(&cache_lock);

	lru_remove_locked(candidate);

	spin_unlock_irqrestore(&cache_lock, irq);

	irq = spin_lock_irqsave(&candidate->b_lock);

	taken = !candidate->b_busy && (candidate->b_flags & BUF_ERROR) == 0;
	if (taken)
		candidate->b_busy = 1;

	spin_unlock_irqrestore(&candidate->b_lock, irq);

	/* Another thread took it meanwhile, or its write failed meanwhile. */
	if (!taken) {
		drop_caller_reference(candidate);
		return NULL;
	}

	/* Succeeded: the line, owned. */
	return candidate;
}

/*
 * Remembers a device a worker wrote to, so that the flusher flushes it at
 * its next interval; the list holds a reference to each device.  A device
 * that does not fit is flushed here.
 */
static void
writeback_flush_note(
	struct disk *leaf)
{
	unsigned long irq;
	unsigned index;
	int kept;

	/* Takes a reference for the list before the lock. */
	disk_ref(leaf);
	kept = 0;

	irq = spin_lock_irqsave(&readahead_lock);

	for (index = 0; index < writeback_unflushed_count; index++) {
		if (writeback_unflushed[index] == leaf)
			kept = 2;
	}
	if (kept == 0 && writeback_unflushed_count < BUF_FLUSH_LEAVES) {
		writeback_unflushed[writeback_unflushed_count++] = leaf;
		kept = 1;
	}

	spin_unlock_irqrestore(&readahead_lock, irq);

	/* A device already listed keeps one reference; one that did not fit is flushed now. */
	if (kept == 0)
		(void)bio_flush(leaf);
	if (kept != 1)
		disk_release(leaf);
}

/* Flushes the devices the workers wrote to since the last interval; the flusher calls it. */
static void
writeback_flush_noted(
	void)
{
	struct disk *leaves[BUF_FLUSH_LEAVES];
	unsigned long irq;
	unsigned count;
	unsigned index;

	/* Takes the list over. */
	irq = spin_lock_irqsave(&readahead_lock);

	count = writeback_unflushed_count;
	for (index = 0; index < count; index++)
		leaves[index] = writeback_unflushed[index];
	writeback_unflushed_count = 0;

	spin_unlock_irqrestore(&readahead_lock, irq);

	/* Flushes each device and gives its reference back. */
	for (index = 0; index < count; index++) {
		(void)bio_flush(leaves[index]);
		disk_release(leaves[index]);
	}
}

/*
 * Writes back the oldest dirty line that can be written (of one device, or
 * of any), with its neighbours.  A worker marks the device as the one it
 * runs on while it writes, so that a stopper waits for it, and gives up a
 * line of a device stopped meanwhile.  ENOENT when there is nothing to
 * write.
 */
static int
writeback_oldest_cluster(
	struct disk *leaf,
	struct buf_readahead_worker *worker)
{
	struct buf *buffer;
	struct disk *device;
	unsigned long irq;
	int stopped;
	int error;

	/* Takes the line. */
	buffer = writeback_oldest(leaf, worker != NULL);
	if (buffer == NULL)
		return ENOENT;
	device = buffer->b_disk;

	/* A worker runs on the device only while it is not stopped. */
	if (worker != NULL) {
		irq = spin_lock_irqsave(&readahead_lock);

		stopped = device->d_readahead_stops != 0;
		if (!stopped)
			worker->running = device;

		spin_unlock_irqrestore(&readahead_lock, irq);

		if (stopped) {
			buf_release(buffer);
			return ENOENT;
		}
	}

	/* Writes the line and its neighbours, then gives it back. */
	error = writeback_cluster(buffer);
	buf_release(buffer);

	/* Lets a stopper go on, and leaves the device flush to the flusher. */
	if (worker != NULL) {
		irq = spin_lock_irqsave(&readahead_lock);

		worker->running = NULL;
		waitq_wake_all(&readahead_changed);

		spin_unlock_irqrestore(&readahead_lock, irq);

		if (error == 0)
			writeback_flush_note(device);
	}

	/* Reports the outcome. */
	return error;
}

/*
 * Before or after a delayed write past the dirty bound, writes back some
 * of the oldest dirty lines of the writer's own device in the writer's
 * thread, down to seven eighths of the bound, so that the write can stay
 * in the cache.  The writer may own one line here; it never waits for
 * another.  A failure is left to the flusher (the lines stay dirty and
 * marked); the writer's own write is not failed by it.
 */
static void
writeback_assist(
	const struct disk *disk,
	struct disk *leaf,
	const struct io_context *context,
	int raw)
{
	uint64_t limit;
	unsigned written;

	/* Only a write that would stay in the cache helps, on a device that takes page lists. */
	if (((disk->d_flags & DISK_WRITE_CACHED) == 0 && !raw) ||
	    (context != NULL && context->claim != NULL) ||
	    !leaf_takes_pages(leaf) ||
	    thread_current() == NULL)
		return;

	/* Writes clusters while dirty memory is past the mark, a bounded number of them. */
	limit = dirty_limit_of(disk);
	if (atomic_u64_load_acquire(&cache_dirty_bytes) <= limit)
		return;
	for (written = 0; written < BUF_FLUSH_LEAVES; written++) {
		if (atomic_u64_load_acquire(&cache_dirty_bytes) <= limit - limit / 8U)
			break;
		if (writeback_oldest_cluster(leaf, NULL) != 0)
			break;
	}
}

/*
 * Asks the read-ahead workers to write the oldest dirty lines back once
 * dirty memory is past half of its bound, making the workers if there are
 * none yet.  The caller owns no line and holds no lock.
 */
static void
writeback_kick(
	const struct disk *disk)
{
	unsigned long irq;

	/* Below half of the bound, or already asked, there is nothing to do. */
	if (writeback_wanted ||
	    atomic_u64_load_acquire(&cache_dirty_bytes) <= dirty_limit_of(disk) / 2U ||
	    thread_current() == NULL)
		return;

	/* The workers are made by the first read-ahead or write-back. */
	if (readahead_start() != 0)
		return;

	/* Wakes the workers once. */
	irq = spin_lock_irqsave(&readahead_lock);

	if (!writeback_wanted) {
		writeback_wanted = 1;
		waitq_wake_all(&readahead_work);
	}

	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Writes back the oldest dirty lines in a worker until dirty memory is a
 * quarter of its bound, nothing can be written, a write fails, or a
 * read-ahead job waits.
 */
static void
writeback_background(
	struct buf_readahead_worker *worker)
{
	unsigned long irq;
	int waiting;
	int error;

	/* Writes clusters from the oldest. */
	error = 0;
	while (atomic_u64_load_acquire(&cache_dirty_bytes) >
	       atomic_u64_load_acquire(&dirty_limit_bytes) / 4U) {
		/* A read-ahead job goes first. */
		irq = spin_lock_irqsave(&readahead_lock);
		waiting = readahead_queue_count != 0;
		spin_unlock_irqrestore(&readahead_lock, irq);
		if (waiting)
			return;

		error = writeback_oldest_cluster(NULL, worker);
		if (error != 0)
			break;
	}

	/* Stops asking; the next delayed write past half of the bound asks again. */
	irq = spin_lock_irqsave(&readahead_lock);
	writeback_wanted = 0;
	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Writes a whole line to its disk.
 *
 * A delayed write-back writes it as the filesystem, because a raw write
 * would be refused on a volume where a file is leased; an immediate one
 * inherits its writer's guard.
 */
static int
writeback_line_whole(
	struct buf *buffer,
	const struct io_context *drain,
	int delayed)
{
	struct backing_mutation_guard guard;
	int error;

	/* A delayed write-back takes the filesystem's guard itself. */
	kern_memset(&guard, 0, sizeof(guard));
	error = 0;
	if (delayed) {
		error = backing_mutation_begin_disk_filesystem(buffer->b_disk,
							       buffer->b_block,
							       buffer->b_block_count,
							       &guard);
	}

	/* Sends the line to the device once the write is admitted. */
	if (error == 0) {
		error = disk_write_direct_context(buffer->b_disk,
						  buffer->b_block,
						  buffer->b_block_count,
						  buffer->b_data,
						  drain);
	}

	/* Ends the filesystem's write a delayed write-back took. */
	if (delayed)
		backing_mutation_end(&guard);

	/* Reports why the write failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the blocks of a line that wait to be written, in runs.
 *
 * The line holds blocks that were left to another claim's owner
 * (line_leave_claimed()), which the disk may have in a newer form, so a
 * block that waits for no write is not written either.
 *
 * Each run is written as the filesystem under a guard of its own, so the
 * claim registry still judges every block that is written: a run that
 * came to touch another claim meanwhile is refused as before.
 */
static int
writeback_line_runs(
	struct buf *buffer,
	const struct io_context *drain)
{
	struct backing_mutation_guard guard;
	const uint8_t *data;
	uint32_t waiting;
	uint32_t first;
	uint32_t run;
	int error;

	/* Writes each run in turn. */
	waiting = buffer->b_metadata | line_content(buffer) | buffer->b_unjournaled;
	first = 0;
	for (;;) {
		run = buf_unjournaled_next_run(waiting, &first);
		if (run == 0)
			break;

		/* Writes the run as the filesystem. */
		error = backing_mutation_begin_disk_filesystem(buffer->b_disk,
							       buffer->b_block + first,
							       run,
							       &guard);
		if (error != 0)
			return error;
		data = (const uint8_t *)buffer->b_data + (size_t)first * buffer->b_disk->d_block_size;
		error = disk_write_direct_context(buffer->b_disk,
						  buffer->b_block + first,
						  run,
						  data,
						  drain);
		backing_mutation_end(&guard);
		if (error != 0)
			return error;
		first += run;
	}

	/* Succeeded: every block that waited was written. */
	return 0;
}

/* Records a run's outcome in the I/O statistics, unless it is a prefetch. */
static void
run_record(
	int prefetch,
	enum io_stat_event event,
	uint64_t bytes)
{
	/* A prefetch is no reader's I/O; it only says why it read nothing. */
	if (prefetch) {
		if (event == IO_BUF_SINGLE_GEOMETRY)
			stat_add(&readahead_skip_geometry, 1);
		else if (event == IO_BUF_SINGLE_MEMORY)
			stat_add(&readahead_skip_memory, 1);
		else if (event == IO_BUF_SINGLE_BUSY)
			stat_add(&readahead_skip_busy, 1);
		else if (event == IO_BUF_SINGLE_HIT)
			stat_add(&readahead_skip_hit, 1);
		return;
	}

	io_stats_record(event, bytes);
}

/* Ends a prefetch's I/O on a line it could not read, leaving the line missing. */
static void
finish_unread_line(
	struct buf *buffer)
{
	unsigned long irq;

	/* Neither valid nor failed: the next reader reads the line itself. */
	irq = spin_lock_irqsave(&buffer->b_lock);

	buffer->b_io_state = BUF_IO_IDLE;
	buffer->b_io_inflight = 0;
	buffer->b_error = 0;
	buffer->b_flags &= ~(BUF_VALID | BUF_ERROR);
	waitq_wake_all(&buffer->b_waitq);

	spin_unlock_irqrestore(&buffer->b_lock, irq);
}

/* Finds a disk's physical device; the caller holds the disk, which pins its parents. */
static struct disk *
readahead_leaf(
	struct disk *disk)
{
	struct disk *leaf;

	/* Walks up the partitions. */
	leaf = disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;

	/* Succeeded: the physical device. */
	return leaf;
}

/* Makes the read-ahead workers once, each with its run bookkeeping. */
static int
readahead_start(
	void)
{
	struct buf_readahead_worker *worker;
	struct buf_run_scratch *scratch;
	struct thread *thread;
	unsigned long irq;
	unsigned index;
	int first;
	int error;

	/* Only the first caller makes them; later callers use what it made. */
	first = atomic_try_acquire_zero(&readahead_started);
	if (!first) {
		if (readahead_ready == 0)
			return ENOMEM;
		return 0;
	}

	/*
	 * Takes the page that cached lines inside a run are read into; without
	 * it a run ends at its first cached line, as it always did.
	 */
	error = kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &readahead_bucket);
	if (error == 0)
		readahead_bucket_ready = 1;

	/* Makes each worker; one that cannot be made is simply not there. */
	for (index = 0; index < BUF_READAHEAD_WORKERS; index++) {
		worker = &readahead_workers[index];
		scratch = kern_malloc(sizeof(*scratch));
		if (scratch == NULL)
			break;
		worker->scratch = scratch;
		worker->running = NULL;
		error = kthread_create(readahead_worker, worker, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0) {
			kern_free(scratch);
			worker->scratch = NULL;
			break;
		}
		worker->thread = thread;

		irq = spin_lock_irqsave(&readahead_lock);

		readahead_ready++;

		spin_unlock_irqrestore(&readahead_lock, irq);

		thread_start(thread);
	}

	/* Reports that no worker could be made. */
	if (readahead_ready == 0)
		return ENOMEM;

	/* Succeeded: the workers wait for jobs. */
	return 0;
}

/*
 * Finds the entry following an owner's reads of a disk, taking the entry
 * used longest ago when there is none; readahead_lock is held.
 */
static struct buf_readahead_entry *
readahead_entry(
	const void *owner,
	struct disk *disk,
	struct disk *leaf)
{
	struct buf_readahead_entry *entry;
	struct buf_readahead_entry *oldest;
	unsigned index;

	/* Looks for the owner's entry, remembering the oldest one. */
	readahead_clock++;
	oldest = &readahead_streams[0];
	for (index = 0; index < BUF_READAHEAD_STREAMS; index++) {
		entry = &readahead_streams[index];
		if (entry->owner == owner && entry->disk == disk) {
			entry->used = readahead_clock;
			return entry;
		}
		if (entry->used < oldest->used)
			oldest = entry;
	}

	/* Takes the oldest entry over, making its old jobs stale. */
	buf_readahead_restart(&oldest->stream);
	oldest->owner = owner;
	oldest->disk = disk;
	oldest->leaf = leaf;
	oldest->used = readahead_clock;

	/* Succeeded: a fresh entry for the owner. */
	return oldest;
}

/* Finds an owner's entry while its stream is still in a generation; readahead_lock is held. */
static struct buf_readahead_entry *
readahead_current(
	const void *owner,
	uint64_t generation)
{
	unsigned index;

	/* Looks for the owner's entry in that generation. */
	for (index = 0; index < BUF_READAHEAD_STREAMS; index++) {
		if (readahead_streams[index].owner == owner &&
		    readahead_streams[index].stream.generation == generation)
			return &readahead_streams[index];
	}

	/* The owner has gone or moved on. */
	return NULL;
}

/* Reports whether a worker runs a job on a physical device; readahead_lock is held. */
static int
readahead_running(
	struct disk *leaf)
{
	unsigned index;

	/* Looks at every worker's job. */
	for (index = 0; index < BUF_READAHEAD_WORKERS; index++) {
		if (readahead_workers[index].running == leaf)
			return 1;
	}

	/* No job runs there. */
	return 0;
}

/* Runs read-ahead jobs one after another. */
static void
readahead_worker(
	void *argument)
{
	struct buf_readahead_worker *worker;
	struct buf_readahead_job job;
	struct buf_readahead_entry *entry;
	uint64_t sequence;
	uint64_t started;
	uint64_t ended;
	unsigned long irq;
	int current;

	/* Takes each job, runs it unless it went stale, and gives back its disk. */
	worker = argument;
	for (;;) {
		irq = spin_lock_irqsave(&readahead_lock);

		while (readahead_queue_count == 0 && !writeback_wanted) {
			sequence = waitq_sequence(&readahead_work);
			(void)waitq_sleep(&readahead_work, &readahead_lock, sequence, 0, 0);
		}

		/* With no read to do, writes dirty lines back as asked. */
		if (readahead_queue_count == 0) {
			spin_unlock_irqrestore(&readahead_lock, irq);
			writeback_background(worker);
			continue;
		}
		job = readahead_queue[readahead_queue_head];
		readahead_queue_head = (readahead_queue_head + 1U) % BUF_READAHEAD_QUEUE;
		readahead_queue_count--;

		/* The job runs only while its stream and its device still want it. */
		current = 0;
		entry = NULL;
		if (job.owner != NULL)
			entry = readahead_current(job.owner, job.generation);
		if ((job.owner == NULL || entry != NULL) && job.leaf->d_readahead_stops == 0)
			current = 1;
		worker->running = job.leaf;

		spin_unlock_irqrestore(&readahead_lock, irq);

		/* Reads the run, or counts the stale job. */
		started = readahead_now_ns();
		if (current)
			readahead_run(worker, &job);
		else
			stat_add(&readahead_stale, 1);
		ended = readahead_now_ns();

		/* Gives back the disk before a stopper can see the device idle. */
		disk_release(job.disk);

		irq = spin_lock_irqsave(&readahead_lock);

		worker->running = NULL;
		waitq_wake_all(&readahead_changed);
		if (started >= job.queued_ns && ended >= started) {
			readahead_wait_ns += started - job.queued_ns;
			if (started - job.queued_ns > readahead_wait_max_ns)
				readahead_wait_max_ns = started - job.queued_ns;
			readahead_run_ns += ended - started;
			if (ended - started > readahead_run_max_ns)
				readahead_run_max_ns = ended - started;
		}

		spin_unlock_irqrestore(&readahead_lock, irq);
	}
}

/* Reads one job's run into the cache, under the disk's cached-access admission. */
static void
readahead_run(
	struct buf_readahead_worker *worker,
	const struct buf_readahead_job *job)
{
	struct disk *token;
	struct disk *leaf;
	uint64_t mapped;
	uint64_t finished;
	uint64_t wait_ns;
	uint64_t wait_max_ns;
	uint64_t run_ns;
	uint64_t run_max_ns;
	uint64_t prepare_ns;
	uint64_t transfer_ns;
	uint32_t transferred;
	uint32_t step;
	uint64_t done;
	uint64_t line_blocks;
	unsigned long irq;
	int error;

	/* Enters the disk as a cached reader would; a reserved or gone disk refuses. */
	error = disk_cache_acquire(job->disk, &token);
	if (error != 0) {
		stat_add(&readahead_refused, 1);
		return;
	}

	/*
	 * Reads the missing lines of the run straight into their pages.  A
	 * file system's job steps over lines already there (its reader's own
	 * reads may have made the first ones) to the first missing one.
	 */
	transferred = 0;
	error = disk_resolve_range(job->disk, job->block, job->count, &leaf, &mapped);
	done = 0;
	line_blocks = KERN_PAGE_SIZE / job->disk->d_block_size;
	while (error == 0 && done < job->count) {
		step = 0;
		error = transfer_run_lines(leaf, mapped + done, job->count - done, NULL, 0, &step, NULL,
		    worker->scratch->lines, worker->scratch->generations, worker->scratch->pages,
		    BUF_RUN_PAGE_LINES, 1);
		transferred += step;
		if (job->owner != NULL)
			break;
		done += step != 0 ? step : line_blocks - (mapped + done) % line_blocks;
	}
	disk_cache_release(token);

	/* Counts what the job did. */
	if (error != 0)
		stat_add(&readahead_errors, 1);
	else if (transferred == 0)
		stat_add(&readahead_present, 1);
	else
		stat_add(&readahead_read_bytes, (uint64_t)transferred * job->disk->d_block_size);

	/* Sums read-ahead up in the log now and then. */
	finished = atomic_u64_fetch_add_relaxed(&readahead_finished, 1) + 1U;
	if (finished % BUF_READAHEAD_LOG_EVERY == 0) {
		irq = spin_lock_irqsave(&readahead_lock);

		wait_ns = readahead_wait_ns;
		wait_max_ns = readahead_wait_max_ns;
		run_ns = readahead_run_ns;
		run_max_ns = readahead_run_max_ns;
		readahead_wait_ns = 0;
		readahead_wait_max_ns = 0;
		readahead_run_ns = 0;
		readahead_run_max_ns = 0;
		prepare_ns = readahead_prepare_ns;
		transfer_ns = readahead_transfer_ns;
		readahead_prepare_ns = 0;
		readahead_transfer_ns = 0;

		spin_unlock_irqrestore(&readahead_lock, irq);

		kern_logf("buf: readahead %llu jobs: queued %llu read %llu MiB, "
			  "full %llu stopped %llu stale %llu present %llu (geometry %llu memory %llu busy %llu hit %llu) "
			  "refused %llu errors %llu, "
			  "queue wait avg %llu us max %llu us, run avg %llu us max %llu us "
			  "(prepare %llu us transfer %llu us)\n",
			  (unsigned long long)finished,
			  (unsigned long long)readahead_queued,
			  (unsigned long long)(readahead_read_bytes / (1024U * 1024U)),
			  (unsigned long long)readahead_full,
			  (unsigned long long)readahead_stopped,
			  (unsigned long long)readahead_stale,
			  (unsigned long long)readahead_present,
			  (unsigned long long)readahead_skip_geometry,
			  (unsigned long long)readahead_skip_memory,
			  (unsigned long long)readahead_skip_busy,
			  (unsigned long long)readahead_skip_hit,
			  (unsigned long long)readahead_refused,
			  (unsigned long long)readahead_errors,
			  (unsigned long long)(wait_ns / BUF_READAHEAD_LOG_EVERY / 1000U),
			  (unsigned long long)(wait_max_ns / 1000U),
			  (unsigned long long)(run_ns / BUF_READAHEAD_LOG_EVERY / 1000U),
			  (unsigned long long)(run_max_ns / 1000U),
			  (unsigned long long)(prepare_ns / BUF_READAHEAD_LOG_EVERY / 1000U),
			  (unsigned long long)(transfer_ns / BUF_READAHEAD_LOG_EVERY / 1000U));
	}
}

/* Reads the time in nanoseconds for read-ahead's log; zero without a counter. */
static uint64_t
readahead_now_ns(
	void)
{
	uint64_t counter;
	uint64_t frequency;
	bool have;

	/* Reads the counter; a machine without one is not measured. */
	have = kern_rtc_read_counter(&counter, &frequency);
	if (!have || frequency == 0U)
		return 0;

	/* Succeeded: whole seconds, then the rest, so the product does not overflow. */
	return (counter / frequency) * 1000000000ULL +
	    (counter % frequency) * 1000000000ULL / frequency;
}

/*
 * Copies out the valid whole lines at the start of a range, up to
 * BUF_RUN_LINES of them, and reports the blocks copied.
 *
 * The lines are looked up and given back under one hold of the cache lock
 * each; a line that is missing, not valid, holding blocks that may be older
 * than the disk's (b_skipped), or in use ends the run without waiting, and
 * zero leaves the range to the paths that read and wait.
 */
static uint32_t
copy_cached_lines(
	struct disk *disk,
	uint64_t block,
	uint64_t remaining,
	uint8_t *out)
{
	struct buf *returned;
	struct buf *lines[BUF_RUN_LINES];
	uint64_t line_blocks;
	unsigned count;
	unsigned found;
	unsigned copied;
	unsigned index;
	unsigned long irq;
	int usable;

	/* Takes whole page-sized lines only, from a line's start. */
	if (disk->d_block_size == 0 || disk->d_block_size > KERN_PAGE_SIZE)
		return 0;
	line_blocks = KERN_PAGE_SIZE / disk->d_block_size;
	if (block % line_blocks != 0 || remaining < line_blocks)
		return 0;
	count = BUF_RUN_LINES;
	if (remaining / line_blocks < count)
		count = (unsigned)(remaining / line_blocks);

	/* References the lines that are there, from the first, under one hold. */
	found = 0;
	irq = spin_lock_irqsave(&cache_lock);

	for (index = 0; index < count; index++) {
		lines[index] = hash_find_locked(disk, block + index * line_blocks);
		if (lines[index] == NULL)
			break;
		refcount_get(&lines[index]->b_refs);
		lru_remove_locked(lines[index]);
		found++;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Copies each valid idle line while owning it, stopping at the first other one. */
	copied = 0;
	for (index = 0; index < found; index++) {
		irq = spin_lock_irqsave(&lines[index]->b_lock);
		usable = 0;
		if (!lines[index]->b_busy &&
		    !lines[index]->b_io_inflight &&
		    (lines[index]->b_flags & BUF_VALID) != 0 &&
		    lines[index]->b_skipped == 0 &&
		    lines[index]->b_block_count == line_blocks &&
		    lines[index]->b_memory.size == KERN_PAGE_SIZE) {
			lines[index]->b_busy = 1;
			usable = 1;
		}
		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
		if (!usable)
			break;

		kern_memcpy_ram(out + (size_t)index * KERN_PAGE_SIZE, lines[index]->b_data, KERN_PAGE_SIZE);

		irq = spin_lock_irqsave(&lines[index]->b_lock);

		lines[index]->b_busy = 0;
		waitq_wake_all(&lines[index]->b_waitq);

		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
		copied++;
	}

	/* Nothing was there: the caller reads. */
	if (found == 0)
		return 0;

	/* Gives every reference back under one hold. */
	returned = NULL;
	irq = spin_lock_irqsave(&cache_lock);

	for (index = 0; index < found; index++)
		put_reference_locked(lines[index], &returned);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Reserved lines left idle go back to their reserve. */
	release_returned(returned);

	/* Succeeded: the blocks of the lines copied. */
	stat_add(&stat_hits, copied);
	return (uint32_t)(copied * line_blocks);
}

/*
 * Writes the whole lines at the start of a range into the cache and leaves
 * them dirty, up to BUF_RUN_LINES of them, and reports the blocks written;
 * the caller has found the write delayed.
 *
 * The lines are looked up, or taken over from idle clean lines when the
 * cache is full, under one hold of the cache lock, and given back under
 * one more.  A line that is in use, of another shape, or missing while the
 * cache still has room ends the run without waiting, and zero leaves the
 * range to the path that writes a line at a time.  The run is taken only
 * while it keeps dirty memory within the disk's bound, so that a write
 * past the bound still goes through at once.
 */
static uint32_t
write_cached_lines(
	const struct disk *disk,
	struct disk *leaf,
	uint64_t block,
	uint64_t remaining,
	const uint8_t *in,
	uint64_t owner)
{
	struct buf *returned;
	struct buf *lines[BUF_RUN_LINES];
	uint64_t line_blocks;
	uint64_t line_block;
	uint64_t dirty;
	uint64_t limit;
	unsigned count;
	unsigned found;
	unsigned taken;
	unsigned recycled;
	unsigned index;
	unsigned long irq;
	int usable;

	/* Takes whole page-sized lines only, from a line's start. */
	if (leaf->d_block_size == 0 || leaf->d_block_size > KERN_PAGE_SIZE)
		return 0;
	line_blocks = KERN_PAGE_SIZE / leaf->d_block_size;
	if (block % line_blocks != 0 || remaining < 2U * line_blocks)
		return 0;
	count = BUF_RUN_LINES;
	if (remaining / line_blocks < count)
		count = (unsigned)(remaining / line_blocks);

	/* Leaves out a line the disk's end cuts short. */
	if (block >= leaf->d_block_count)
		return 0;
	if ((leaf->d_block_count - block) / line_blocks < count)
		count = (unsigned)((leaf->d_block_count - block) / line_blocks);
	if (count < 2U)
		return 0;

	/* Keeps the run within the bound of dirty memory. */
	dirty = atomic_u64_load_acquire(&cache_dirty_bytes);
	limit = dirty_limit_of(disk);
	if (dirty > limit)
		return 0;
	if ((limit - dirty) / KERN_PAGE_SIZE < count)
		count = (unsigned)((limit - dirty) / KERN_PAGE_SIZE);
	if (count < 2U)
		return 0;

	/* References the lines that are there, or takes over idle ones, under one hold. */
	found = 0;
	recycled = 0;
	irq = spin_lock_irqsave(&cache_lock);

	for (index = 0; index < count; index++) {
		line_block = block + index * line_blocks;
		lines[index] = hash_find_locked(leaf, line_block);
		if (lines[index] != NULL) {
			/* A hit: referenced and kept out of the LRU while it is written. */
			refcount_get(&lines[index]->b_refs);
			lru_remove_locked(lines[index]);
		} else {
			/* A write past the cache holds the line's place: the run ends before it. */
			if (direct_claims_locked(leaf, line_block))
				break;

			/* A miss: an idle line of a full cache comes back hashed, invalid and referenced. */
			lines[index] = recycle_line_locked(leaf, line_block, line_blocks, KERN_PAGE_SIZE, 0);
			if (lines[index] == NULL)
				break;
			recycled++;
		}
		found++;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Counts the lookups as the line-at-a-time path does. */
	stat_add(&stat_hits, found - recycled);
	stat_add(&stat_misses, recycled);
	stat_add(&stat_evictions, recycled);

	/* Takes each idle line of the page's shape in turn, stopping at the first other one. */
	taken = 0;
	for (index = 0; index < found; index++) {
		irq = spin_lock_irqsave(&lines[index]->b_lock);
		usable = 0;
		if (!lines[index]->b_busy &&
		    !lines[index]->b_io_inflight &&
		    lines[index]->b_block_count == line_blocks &&
		    lines[index]->b_memory.size == KERN_PAGE_SIZE) {
			lines[index]->b_busy = 1;
			usable = 1;
		}
		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
		if (!usable)
			break;
		taken++;
	}

	/*
	 * Copies the caller's bytes into each line taken and marks it dirty,
	 * its blocks written outside any journal, as the line-at-a-time path
	 * does, then lets it go.
	 */
	for (index = 0; index < taken; index++) {
		kern_memcpy_ram(lines[index]->b_data, in + (size_t)index * KERN_PAGE_SIZE, KERN_PAGE_SIZE);
		mark_dirty(lines[index], 0, line_blocks, 0, owner);

		irq = spin_lock_irqsave(&lines[index]->b_lock);

		lines[index]->b_busy = 0;
		waitq_wake_all(&lines[index]->b_waitq);

		spin_unlock_irqrestore(&lines[index]->b_lock, irq);
	}

	/* Nothing was looked up: the caller writes a line at a time. */
	if (found == 0)
		return 0;

	/*
	 * Gives every reference back under one hold.  A line taken over but
	 * not written stays hashed, invalid and idle, as a line whose read
	 * has not started would.
	 */
	returned = NULL;
	irq = spin_lock_irqsave(&cache_lock);

	for (index = 0; index < found; index++)
		put_reference_locked(lines[index], &returned);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Reserved lines left idle go back to their reserve. */
	release_returned(returned);

	/* Succeeded: the blocks of the lines written. */
	return (uint32_t)(taken * line_blocks);
}

/*
 * Takes over an idle line for another block when the cache is full;
 * cache_lock is held and the block is known to be missing.
 *
 * Only a clean, unreferenced line of the same disk and the same size near
 * the LRU tail is taken, so that its memory, its accounting and its disk
 * pin carry over unchanged.  The line comes back hashed under its new
 * block, invalid, with the cache's reference and the caller's.
 */
static struct buf *
recycle_line_locked(
	struct disk *disk,
	uint64_t line_block,
	uint64_t line_blocks,
	uint64_t line_bytes,
	int needed)
{
	struct buf *buffer;
	struct buf *previous;
	struct buf saved;
	unsigned long birq;
	unsigned long dirty_irq;
	unsigned bucket;
	unsigned looked;
	int idle;

	/* Recycles only when another line would not fit under the cap, or memory refused a needed one. */
	if (!needed &&
	    cache_current_bytes <= cache_max_bytes &&
	    cache_reserved_bytes <= cache_max_bytes - cache_current_bytes &&
	    line_bytes <= cache_max_bytes - cache_current_bytes - cache_reserved_bytes)
		return NULL;

	/* A disk whose medium is gone takes no new line; the caller's admission reports it. */
	if (disk_media_status(disk) != 0)
		return NULL;

	/*
	 * Looks at a few lines from the LRU tail for an idle one of this disk
	 * and size.  A dirty one is moved to the head, as evict_one() does, so
	 * that the next look sees other lines.
	 */
	looked = 0;
	for (buffer = lru_tail; buffer != NULL && looked < BUF_RECYCLE_LOOK; buffer = previous) {
		previous = buffer->b_lru_prev;
		looked++;
		/* A reserved line stays for its reserve, and goes out of the next look's way. */
		if (buffer->b_reserve != NULL) {
			lru_add_locked(buffer);
			continue;
		}
		if (buffer->b_disk != disk ||
		    buffer->b_block_count != line_blocks ||
		    buffer->b_memory.size != line_bytes ||
		    refcount_load(&buffer->b_refs) != 1)
			continue;

		/* A line kept dirty goes to the head, out of the next look's way. */
		if ((buffer->b_flags & BUF_DIRTY) != 0 || buffer->b_dirty_linked) {
			lru_add_locked(buffer);
			continue;
		}

		/* An idle, clean line is taken out of the LRU and the hash table. */
		birq = spin_lock_irqsave(&buffer->b_lock);
		dirty_irq = spin_lock_irqsave(&dirty_index_lock);
		idle = 1;
		if (refcount_load(&buffer->b_refs) != 1 ||
		    buffer->b_busy ||
		    buffer->b_io_inflight ||
		    (buffer->b_flags & BUF_DIRTY) ||
		    buffer->b_dirty_linked ||
		    buffer->b_journal_pin != 0)
			idle = 0;
		spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
		spin_unlock_irqrestore(&buffer->b_lock, birq);
		if (!idle)
			continue;
		lru_remove_locked(buffer);
		hash_remove_locked(buffer);

		/* Starts the header afresh, keeping its slab slot, memory, disk and generation. */
		saved = *buffer;
		kern_memset(buffer, 0, sizeof(*buffer));
		buffer->b_disk = disk;
		buffer->b_size = saved.b_size;
		buffer->b_memory = saved.b_memory;
		buffer->b_data = saved.b_data;
		buffer->b_slab = saved.b_slab;
		buffer->b_slab_slot = saved.b_slab_slot;
		buffer->b_generation = saved.b_generation;
		buffer->b_flags = saved.b_flags & BUF_GENERATION_EXHAUSTED;
		buffer->b_block = line_block;
		buffer->b_block_count = (uint32_t)line_blocks;
		refcount_init(&buffer->b_refs, 2);
		spin_init(&buffer->b_lock, LOCK_RANK_BUF, "buffer");
		waitq_init(&buffer->b_waitq, "buffer state");

		/* Publishes it under the new block. */
		bucket = buf_hash_key(disk, line_block);
		buffer->b_hash_next = cache_hash[bucket];
		cache_hash[bucket] = buffer;

		/* Succeeded: the line is the caller's to fill. */
		return buffer;
	}

	/* No line near the tail could be taken over. */
	return NULL;
}

/* Adds a prefetch's time to a read-ahead log sum under the read-ahead lock. */
static void
readahead_account(
	uint64_t *sum,
	uint64_t value)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&readahead_lock);

	*sum += value;

	spin_unlock_irqrestore(&readahead_lock, irq);
}

/*
 * Takes a free line of the share the calling thread may take, for a line of
 * the disk refused memory, or NULL.  The header is made fresh, keeping the
 * line's memory, reserve and generation.
 */
static struct buf *
reserve_take(
	const struct disk *disk)
{
	struct thread *thread;
	struct buf_reserve_use *use;
	struct buf_reserve *reserve;
	struct buf *line;
	struct buf saved;
	unsigned long irq;

	/* Only a thread that entered this disk's reserve takes from it. */
	thread = thread_current();
	if (thread == NULL)
		return NULL;
	use = thread->buf_reserve_use;
	if (use == NULL)
		return NULL;
	reserve = use->reserve;
	if (reserve == NULL || reserve->disk != disk)
		return NULL;

	/* Takes a free line of the share. */
	irq = spin_lock_irqsave(&cache_lock);

	line = reserve->free[use->share];
	if (line != NULL) {
		reserve->free[use->share] = line->b_hash_next;
		reserve->busy[use->share]++;
		use->taken++;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* The journal counts its lines before it takes them, so an empty share is a fault. */
	if (line == NULL) {
		reserve_broken(disk);
		return NULL;
	}

	/* Makes the header fresh, as a line taken over is (recycle_line_locked()). */
	saved = *line;
	kern_memset(line, 0, sizeof(*line));
	line->b_memory = saved.b_memory;
	line->b_size = saved.b_memory.size;
	line->b_data = saved.b_data;
	line->b_reserve = reserve;
	line->b_reserve_share = saved.b_reserve_share;
	line->b_generation = saved.b_generation;
	line->b_flags = saved.b_flags & BUF_GENERATION_EXHAUSTED;

	/* Succeeded: the caller publishes it as a new line. */
	return line;
}

/* Reports that a journal's share of reserved lines ran out; a test build stops. */
static void
reserve_broken(
	const struct disk *disk)
{
#ifdef KERN_TEST_CHECKPOINTS
	HAL_FATAL("buffer reserve exhausted");
	(void)disk;
#else
	unsigned expected;
	int first;

	/* Says it once; the line then waits for memory as an unreserved one does. */
	expected = 0;
	first = atomic_compare_exchange(&reserve_exhausted, &expected, 1U);
	if (first)
		kern_logf("buf: %s: the journal's reserved buffers ran out\n", disk->d_name);
#endif
}

/* Puts a line the cache no longer holds back on its reserve's free list. */
static void
reserve_give_back(
	struct buf *buffer)
{
	struct buf_reserve *reserve;
	unsigned long irq;
	unsigned share;
	int destroy;

	reserve = buffer->b_reserve;
	share = buffer->b_reserve_share;

	/* Drops the disk pin a published line took. */
	if (buffer->b_disk != NULL) {
		disk_buffer_release(buffer->b_disk);
		buffer->b_disk = NULL;
	}

	/* Returns it and wakes the waiters; a closing reserve's last line frees it. */
	irq = spin_lock_irqsave(&cache_lock);

	buffer->b_hash_next = reserve->free[share];
	reserve->free[share] = buffer;
	reserve->busy[share]--;
	destroy = 0;
	if (reserve->closing &&
	    reserve->busy[BUF_RESERVE_OPERATION] == 0 &&
	    reserve->busy[BUF_RESERVE_COMMIT] == 0)
		destroy = 1;
	waitq_wake_all(&reserve->returned);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Frees the closed reserve. */
	if (destroy)
		reserve_destroy(reserve);
}

/* Frees a reserve's free lines and the reserve; no line is away. */
static void
reserve_destroy(
	struct buf_reserve *reserve)
{
	struct buf *line;
	unsigned share;
	int error;

	/* Frees each line's page and header. */
	for (share = 0; share < BUF_RESERVE_SHARES; share++) {
		while (reserve->free[share] != NULL) {
			line = reserve->free[share];
			reserve->free[share] = line->b_hash_next;
			error = kern_pmem_free(&line->b_memory);
			if (error != 0)
				HAL_FATAL("buffer reserve retirement failed");
			kern_free(line);
		}
	}

	kern_free(reserve);
}

/*
 * Takes a reserved line that only the cache still holds out of the cache when
 * it is clean, unpinned and not being written, and reports 1; the caller
 * gives it back after the lock.  cache_lock is held.
 */
static int
reserve_return_locked(
	struct buf *buffer)
{
	int idle;

	/* An ordinary line stays for the LRU. */
	if (buffer->b_reserve == NULL)
		return 0;

	/* A line still in use or unwritten stays cached. */
	idle = reserve_idle(buffer);
	if (!idle)
		return 0;

	/* Takes it out of every index and drops the cache's reference. */
	lru_remove_locked(buffer);
	hash_remove_locked(buffer);
	(void)refcount_put(&buffer->b_refs);

	/* Succeeded: the line is the caller's to give back. */
	return 1;
}

/*
 * Reports whether a line only the cache holds may go back to its reserve: it
 * is not busy, not being read or written, clean and unpinned.  An idle one is
 * marked invalid, so that no lookup finds it.  cache_lock is held.
 */
static int
reserve_idle(
	struct buf *buffer)
{
	unsigned long birq;
	unsigned long dirty_irq;
	int idle;

	/* Looks at the line's state under its own lock and the dirty index's. */
	birq = spin_lock_irqsave(&buffer->b_lock);
	dirty_irq = spin_lock_irqsave(&dirty_index_lock);

	/*
	 * The references are looked at again under the dirty index's lock: a
	 * holder of the index takes one without cache_lock.
	 */
	idle = 1;
	if (refcount_load(&buffer->b_refs) != 1 ||
	    buffer->b_busy ||
	    buffer->b_io_inflight ||
	    (buffer->b_flags & BUF_DIRTY) != 0 ||
	    buffer->b_dirty_linked ||
	    buffer->b_journal_pin != 0)
		idle = 0;
	if (idle)
		buffer->b_flags |= BUF_INVALID;

	spin_unlock_irqrestore(&dirty_index_lock, dirty_irq);
	spin_unlock_irqrestore(&buffer->b_lock, birq);

	/* Reports what was found. */
	return idle;
}

/*
 * Drops a caller's reference; a line only the cache holds then goes to the
 * LRU, or, an idle reserved one, onto the list returned (by b_hash_next).
 * cache_lock is held.
 */
static void
put_reference_locked(
	struct buf *buffer,
	struct buf **returned)
{
	int only;
	int back;

	/* Only the last caller's reference changes where the line is. */
	only = refcount_put_not_last(&buffer->b_refs);
	if (only != 1)
		return;

	/* An idle reserved line leaves the cache. */
	back = reserve_return_locked(buffer);
	if (back) {
		buffer->b_hash_next = *returned;
		*returned = buffer;
		return;
	}

	lru_add_locked(buffer);
}

/* Gives back the reserved lines taken out of the cache; no lock is held. */
static void
release_returned(
	struct buf *returned)
{
	struct buf *buffer;

	/* Counts each out of the cache and returns it. */
	while (returned != NULL) {
		buffer = returned;
		returned = buffer->b_hash_next;
		buffer->b_hash_next = NULL;
		stat_add(&stat_buffers, UINT64_MAX);
		free_buffer(buffer);
	}
}

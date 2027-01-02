/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 4BSD-derived UFS file system.
 *
 * One unit holds everything that was once a separate translation unit: the
 * on-disk layout and its byte-order helpers, the superblock and the
 * consistency rules that guard it, the block and inode allocators, the
 * directory namespace, extended attributes, the redo journal, and the
 * snapshot device.  They share enough state -- the mount, its journal, and
 * the buffer cache underneath both -- that they are kept together until a
 * better boundary is found.
 *
 * Every mutation that spans more than one sector goes through the journal, so
 * a failure leaves either the whole change or none of it.
 */

#include "kern/clock.h"
#include "kern/disk.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/io-error.h"
#include "kern/io-stats.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include "kern/pipe.h"
#include "kern/quota.h"
#include "kern/test-fault.h"
#include "kern/ufs.h"
#include "kern/vm-object.h"
#include <kern/boot.h>
#include <kern/buf.h>
#include <kern/cache-memory.h>
#include <kern/io-pool.h>
#include <kern/page.h>
#include <kern/sched.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/writeback.h>
#include <kern/platform.h>
#include <kern/pmem.h>
#include <kern/inode.h>
#include <kern/quota.h>
#include <kern/kcrt.h>
#include <hal/hal.h>

#include <uapi/errno.h>
#include <limits.h>
#include <uapi/limits.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/statvfs.h>
#include <uapi/blkid.h>
#include <uapi/quota.h>
#include <uapi/snapshot.h>
#include "kern/panic.h"
#include "ufs-ordered.h"
#include "ufs-j3-gate.h"
#include "ufs-j3-pace.h"

#define UFS_SECTOR_SIZE			512U
/* The boot parameter that keeps the page cache from reading the files from the disk itself. */
#define UFS_PAGE_IO_OFF_TOKEN		"ufs.pageio=0"
#define UFS_SBLOCK_OFFSET		65536U
#define UFS_SBLOCK_SIZE			8192U
#define UFS_FS_STRUCT_SIZE		1376U
#define UFS_MAGIC			0x19540119U
#define UFS_DINODE_SIZE			256U
#define UFS_ROOT_INO			2U
/* The files with blocks past their end that a mount's reclaim worker holds at once. */
#define UFS_TAILS			64U
/* The files out of memory a mount remembers a loss of content of. */
#define UFS_LOST_FILES			32U
/* How many free blocks that took no zeroes a mount passes over, and how many of them one allocation tries. */
#define UFS_UNWRITABLE_BLOCKS		16U
#define UFS_UNWRITABLE_TRIES		4U

#define UFS_NDADDR			12U
#define UFS_NIADDR			3U
#define UFS_DIRBLKSIZ			512U

/* The most of a directory block a lookup reads at once: a page, a whole number of record chunks. */
#define UFS_LOOKUP_PIECE		4096U
#define UFS_NXADDR			2U

/* Native UFS extended-attribute record format. */
#define UFS_EXTATTR_NAMESPACE_USER	1U
#define UFS_EXTATTR_NAMESPACE_SYSTEM	2U
#define UFS_EXTATTR_HEADER_SIZE		7U

/* Canonical struct fs offsets for the unified UFS codec. */
#define UFS_FS_SBLKNO			8U
#define UFS_FS_CBLKNO			12U
#define UFS_FS_IBLKNO			16U
#define UFS_FS_DBLKNO			20U
#define UFS_FS_NCG			44U
#define UFS_FS_BSIZE			48U
#define UFS_FS_FSIZE			52U
#define UFS_FS_FRAG			56U
#define UFS_FS_BSHIFT			80U
#define UFS_FS_FSHIFT			84U
#define UFS_FS_FRAGSHIFT		96U
#define UFS_FS_FSBTODB			100U
#define UFS_FS_SBSIZE			104U
#define UFS_FS_NINDIR			116U
#define UFS_FS_INOPB			120U
#define UFS_FS_ID			144U
#define UFS_FS_CSSIZE			156U
#define UFS_FS_CGSIZE			160U
#define UFS_FS_IPG			184U
#define UFS_FS_FPG			188U
#define UFS_FS_CLEAN			209U
#define UFS_FS_VOLNAME			680U
#define UFS_FS_VOLNAME_SIZE		32U
#define UFS_FS_SBLOCKLOC		1000U
#define UFS_FS_CSTOTAL_NDIR		1008U
#define UFS_FS_CSTOTAL_NBFREE		1016U
#define UFS_FS_CSTOTAL_NIFREE		1024U
#define UFS_FS_CSTOTAL_NFFREE		1032U
#define UFS_FS_SIZE			1080U
#define UFS_FS_DSIZE			1088U
#define UFS_FS_CSADDR			1096U
#define UFS_FS_FLAGS			1312U
/*
 * The bit of the superblock's flags that marks a volume whose metadata may
 * be inconsistent until fsck checks it: set when a volume that crashed
 * without a journal is mounted read-write, cleared only by fsck.
 *
 * Value referenced: FreeBSD main sys/ufs/ffs/fs.h (FS_NEEDSFSCK)
 */
#define UFS_FS_FLAG_CHECK_NEEDED	0x00000004U
#define UFS_FS_MAXSYMLINKLEN		1320U
#define UFS_FS_MAXFILESIZE		1328U
#define UFS_FS_MAGIC			1372U

/* Canonical struct ufs_dinode offsets. */
#define UFS_DI_MODE			0U
#define UFS_DI_NLINK			2U
#define UFS_DI_UID			4U
#define UFS_DI_GID			8U
#define UFS_DI_BLKSIZE			12U
#define UFS_DI_SIZE			16U
#define UFS_DI_BLOCKS			24U
#define UFS_DI_ATIME			32U
#define UFS_DI_MTIME			40U
#define UFS_DI_CTIME			48U
#define UFS_DI_BIRTHTIME		56U
#define UFS_DI_MTIMENSEC		64U
#define UFS_DI_ATIMENSEC		68U
#define UFS_DI_CTIMENSEC		72U
#define UFS_DI_BIRTHNSEC		76U
#define UFS_DI_GEN			80U
#define UFS_DI_KERNFLAGS		84U
#define UFS_DI_FLAGS			88U
#define UFS_DI_EXTSIZE			92U
#define UFS_DI_EXTB			96U
#define UFS_DI_DB			112U
#define UFS_DI_IB			208U
#define UFS_DI_MODREV			232U

/* struct cg remains the canonical FFS cylinder-group format. */
#define UFS_CG_MAGIC_VALUE		0x00090255U
#define UFS_CG_MAGIC			4U
#define UFS_CG_CGX			12U
#define UFS_CG_NDBLK			20U
#define UFS_CG_NDIR			24U
#define UFS_CG_NBFREE			28U
#define UFS_CG_NIFREE			32U
#define UFS_CG_NFFREE			36U
#define UFS_CG_IUSEDOFF			92U
#define UFS_CG_FREEOFF			96U
#define UFS_CG_NEXTFREEOFF		100U

#define UFS_SNAPSHOT_EMPTY UINT64_MAX

#define UFS_IFMT			0170000U
#define UFS_IFIFO			0010000U
#define UFS_IFCHR			0020000U
#define UFS_IFDIR			0040000U
#define UFS_IFBLK			0060000U
#define UFS_IFREG			0100000U
#define UFS_IFLNK			0120000U
#define UFS_IFSOCK			0140000U

#define UFS_QUOTA_XATTR			"system.zedbsd.quota"

/*
 * The most one allocation run of a file write covers: the blocks it
 * allocates, records in the cylinder group and the inode, and publishes
 * together, so that a long write updates them once a run.
 */
#define UFS_ALLOCATION_BLOCKS		128U
#define UFS_ALLOCATION_BYTES		(1024U * 1024U)

#define SECTOR_SIZE			512U

#define DESC_MAGIC			0x4a534655U	 /* UFSJ */
#define COMMIT_MAGIC			0x434a4655U /* UFJC */
#define JOURNAL_VERSION			2U
#define GROUP_VERSION			JOURNAL_VERSION
#define GROUP_HEADER			32U
#define GROUP_ENTRY			16U
#define IMAGE_READERS_CLOSED		(UINT32_C(1) << 31)
#define SNAPSHOT_VERSION		1U
#define SNAPSHOT_ACTIVE			1U
#define RECORD_MAGIC			0x52534e5aU

/*
 * Bounded multi-target redo is the sole journal format.
 * The owner serializes non-view calls and replays after initialization before
 * mutation. Payloads remain immutable through commitv. A nonempty slot returns
 * EBUSY; a commit error turns into success only when the immediate recovery
 * writes that very group home and flushes it.
 */
#define UFS_JOURNAL_EXTENTS 30U
#define UFS_JOURNAL_GROUP_SECTORS 128U
#define UFS_JOURNAL_IMAGE_BYTES ((UFS_JOURNAL_GROUP_SECTORS + 1U) * 512U)

/*
 * The batched metadata journal (v3).
 *
 * Metadata writes are pinned in the buffer cache and gathered into a
 * running transaction; a commit writes their current contents into one of
 * two slots of a journal file, flushes, writes a commit record, flushes,
 * and unpins them for the flusher to write home.
 *
 * The name of the journal file, which the root directory keeps to itself.
 */
#define J3_NAME			".ufs-journal"
/* The largest journal a volume gets without a size mkfs recorded, and at all. */
#define J3_DEFAULT_MAX_MIB	128U
#define J3_MAX_MIB		1024U
/* The bounds of the ranges one transaction may name. */
#define J3_RANGES_MIN		2048U
#define J3_RANGES_LIMIT		65536U
/* The fixed part of a descriptor and of a header, and one entry of each. */
#define J3_DESC_HEADER		64U
#define J3_DESC_ENTRY		16U
#define J3_HEADER_FIXED		64U
#define J3_EXTENT_ENTRY		16U
/* The sectors a commit or a replay moves at a time. */
#define J3_STAGING_SECTORS	128U
/* How many more commits a sync makes while a held range's home is owed (ws073-p051). */
#define UFS_SYNC_OWED_ROUNDS	2U
/*
 * The staging buffers of a mount's scratch pool: the deepest undoing of a
 * change holds four at once (a directory block and its original, an inode
 * block and the superblock's summaries), two more let a writer of file
 * data's inode go on beside it, two stand in when the heap refuses a
 * file's partial block or an indirect block, and one stands in for a
 * truncate's walk of the indirect blocks and its tail block.
 */
#define UFS_SCRATCH_SLOTS	9U

/* What the sectors of a write are. */
enum ufs_write_kind {
	UFS_WRITE_METADATA,
	/* A file's bytes, which never take the journal's reserved lines. */
	UFS_WRITE_CONTENT,
	/*
	 * A file's bytes the caller can take back: when a line cannot be had
	 * the write is refused rather than sent past the cache.
	 */
	UFS_WRITE_CONTENT_REFUSABLE
};

/*
 * The mount's staging buffers, one role each.  A role's buffer is used
 * only under the lock it names, so no two threads use it at once and no
 * memory is asked for.
 */
enum ufs_stage {
	/* The superblock's summaries, under the mount lock. */
	UFS_STAGE_SUPER,
	/* An inode's block, under the mount lock. */
	UFS_STAGE_INODE,
	/* Three directory blocks, under the namespace lock: a new name's two and a grown directory's one. */
	UFS_STAGE_DIRECTORY,
	UFS_STAGE_ORIGINAL,
	UFS_STAGE_GROW,
	/* A pinned run merged into whole disk blocks, under the journal lock. */
	UFS_STAGE_MERGE,
	/* A file's partial block, under the content staging lock, when the heap gives none. */
	UFS_STAGE_CONTENT,
	/* An indirect block, under the pointer staging lock, when the heap gives none. */
	UFS_STAGE_POINTER,
	/*
	 * A truncate's indirect block of each level and its tail block, under
	 * the truncate staging lock, when the heap gives none.  Only this
	 * role's buffer is UFS_NIADDR + 1 blocks long.
	 */
	UFS_STAGE_TRUNC
};
/*
 * How often, in milliseconds, a shortage of memory that keeps the commits
 * from going through is said again.
 */
#define J3_SHORT_LOG_MS		60000U
/*
 * The slots of the set of freed blocks, a power of two: the larger set a
 * journal takes when it opens, and the smaller one when memory is short.
 * A set holds blocks up to half its slots, which keeps every probe short.
 */
#define J3_FREED_LARGE		65536U
#define J3_FREED_SMALL		16384U
/*
 * How long a begin that closed the transaction for room waits after a
 * want of memory before it tries again, in milliseconds: the first time,
 * and at most, the wait doubling after each try that fails.  A commit
 * holds the mount lock while it closes, so the tries are spaced out.
 */
#define J3_ROOM_RETRY_MS	50U
#define J3_ROOM_RETRY_MAX_MS	500U
/*
 * How long a begin waits, in milliseconds, while the commits cannot get
 * memory, before it reports the want of memory: an ordinary one, and one
 * that waits longer (J3_BEGIN_PERSIST), whose steps share that time.
 */
#define J3_BEGIN_ENOMEM_MS	2000U
#define J3_BEGIN_PERSIST_MS	10000U
/*
 * How long an unlink waits for room in the reclaim queue, and an unmount
 * for the queue to empty, while the reclaim worker cannot get memory.
 */
#define J3_RECLAIM_SHORT_MS	10000U
/*
 * How long an allocation that found no free block waits for the reclaim
 * worker to end the entries it was given before it, before it commits to give
 * the blocks the journal holds back as freed (j3_retry_nospace).
 */
#define J3_NOSPACE_WAIT_MS	5000U
/*
 * The blocks the worker must have freed past files' ends before such an
 * allocation stops waiting for it, while files are still to be worked on.
 */
#define J3_NOSPACE_TAIL_BLOCKS	256U
/* The entries users' unlinks may leave queued for the reclaim worker before an unlink waits. */
#define J3_RECLAIM_QUEUE_MAX	1024U
/* How many times, and how far apart, a discard after a stop tries again to drop busy lines. */
#define J3_DISCARD_RETRY	100U
#define J3_DISCARD_WAIT_MS	10U
#define J3_DISCARD_LAST_RETRY	3000U
/*
 * How long a wait of the operation gate or the reclaim worker sleeps at
 * most before it looks again at the stop, which wakes nothing.
 */
#define J3_GATE_POLL_MS		100U
/*
 * A begin that reports EAGAIN where it would wait, one that waits longer
 * while the commits cannot get memory, and one that does not wait for
 * memory at all: a page write-back's, which the memory may be waiting for.
 */
#define J3_BEGIN_TRY		0x1U
#define J3_BEGIN_PERSIST	0x2U
#define J3_BEGIN_NOSHORT	0x4U
/* The ordered runs a transaction's table starts with, and the most it grows to. */
#define J3_ORDERED_INITIAL	64U
#define J3_ORDERED_MAX		16384U
/* The bytes of zeroes a seal writes at a time over the pages no data reached. */
#define J3_ORDERED_ZERO_BYTES	(64U * 1024U)
/*
 * The writes of zeroes a seal keeps in flight at once, each of
 * J3_ORDERED_ZERO_BYTES at most, and the stretches of pages they may cover.
 */
#define J3_ORDERED_ZERO_INFLIGHT	32U
#define J3_ORDERED_ZERO_STRETCHES	64U
/*
 * How long the flusher's interval waits for a seal under way to end
 * before it closes the transaction itself, rather than leave it to grow
 * until a begin runs short of room.
 */
#define J3_INTERVAL_SEAL_WAIT_MS	200U
/* The closers a transaction is counted by. */
#define J3_CLOSE_OTHER		0U
#define J3_CLOSE_INTERVAL	1U
#define J3_CLOSE_ROOM		2U
#define J3_CLOSE_SEALED		3U
/* The sectors of an ordered run whose cache lines a seal writes at a time. */
#define J3_ORDERED_FLUSH_SECTORS	65536U
/* The magic numbers of the header, a descriptor, a commit record, the locator and the request. */
#define J3_HEADER_MAGIC		0x334a555aU	/* "ZUJ3" */
/* Marks a header whose slots the disk refused a write of ("ZUJX"): the next mount makes the journal again. */
#define J3_HEADER_REFUSED	0x584a555aU
/* Where the mark lies in the header: past the checked words, zero in a header without it. */
#define J3_HEADER_MARK		56U
#define J3_DESC_MAGIC		0x33444a5aU	/* "ZJD3" */
#define J3_COMMIT_MAGIC		0x33434a5aU	/* "ZJC3" */
#define J3_LOCATOR_MAGIC	0x4c334a5aU	/* "ZJ3L" */
#define J3_REQUEST_MAGIC	0x52334a5aU	/* "ZJ3R" */
/* The format versions of the journal's records and of the request. */
#define J3_VERSION		2U
#define J3_REQUEST_VERSION	1U
/* The byte offsets in the superblock of the locator and the request (spare words). */
#define J3_LOCATOR_OFFSET	1220U
#define J3_REQUEST_OFFSET	1248U

struct ufs_super {
	uint32_t sblkno;
	uint32_t cblkno;
	uint32_t iblkno;
	uint32_t dblkno;
	uint32_t cgoffset;
	uint32_t cgmask;
	uint32_t ncg;
	uint32_t bsize;
	uint32_t fsize;
	uint32_t frag;
	uint32_t bshift;
	uint32_t fshift;
	uint32_t fragshift;
	uint32_t fsbtodb;
	uint32_t sbsize;
	uint32_t nindir;
	uint32_t inopb;
	uint32_t ipg;
	uint32_t fpg;
	uint32_t cssize;
	uint32_t cgsize;
	uint64_t sblockloc;
	uint64_t size;
	uint64_t dsize;
	uint64_t csaddr;
	uint64_t cstotal_ndir;
	uint64_t cstotal_nbfree;
	uint64_t cstotal_nifree;
	uint64_t cstotal_nffree;
	uint32_t flags;
	uint32_t maxsymlinklen;
	uint64_t maxfilesize;
	uint8_t clean;
	int swapped;
};

struct ufs_journal_io {
	void *context;
	int (*read)(void *, uint64_t, uint32_t, void *);
	int (*write)(void *, uint64_t, uint32_t, const void *);
	int (*flush)(void *);
};

struct ufs_journal {
	struct ufs_journal_io io;
	uint64_t first_sector;
	uint32_t sector_count;
	uint64_t next_sequence;
	int poisoned;
	uint64_t home_sectors;
	uint64_t pending_sequence;
	uint32_t pending_digest;
	unsigned pending_ready;
	unsigned pending_clearing;
	uint64_t committed_sequence;
	uint32_t committed_digest;
	uint8_t *image;
	unsigned image_valid;
	uint32_t image_readers;
};

/*
 * A zero-initialized, noncopyable pin owns immutable bytes until view_release.
 */
struct ufs_journal_view {
	struct ufs_journal *journal;
	const uint8_t *image;
	uint64_t sequence;
	uint64_t home_sectors;
};

struct ufs_journal_extent {
	uint64_t target;
	uint32_t sectors;
	const void *payload;
};

struct ufs_snapshot_entry {
	uint64_t sector;
	uint32_t record;
	uint32_t reserved;
};

struct ufs_snapshot {
	struct ufs_journal_io io;
	uint64_t volume_sectors;
	uint64_t first_sector;
	uint32_t sector_count;
	uint32_t max_records;
	uint32_t next_record;
	struct ufs_snapshot_entry *map;
	size_t map_count;
	unsigned active;
};

struct ufs_io_owner {
	struct disk *disk;
	const struct io_context *context;
	/* The disk's count of lost flushes at the last flush of the journal. */
	unsigned lost;
};

/* One range of a running transaction; a hold is pinned but not logged. */
struct ufs_j3_range {
	uint64_t lba;
	uint32_t count;
	uint32_t hold;
};

/* One run of the journal file's sectors on the disk. */
struct ufs_j3_extent {
	uint64_t file_sector;
	uint64_t lba;
	uint32_t count;
};

/*
 * The run of disk sectors a file's sync has gathered from the file's block
 * map and not yet written back (BUG-307).  It lives on the sync's stack for
 * one walk of the map; adjacent blocks extend it, and a block elsewhere on
 * the disk first sends it to the cache's write-back.  A count of zero is
 * an empty run.
 */
struct ufs_sync_run {
	struct mount *mountp;
	uint64_t lba;
	uint32_t count;
};

struct ufs_inode_info;

/*
 * The closers of the batched journal's running transaction (j3_commit): the
 * flusher's interval, a begin without room, and a sync or an unmount.
 */
enum ufs_j3_commit_how {
	J3_COMMIT_INTERVAL = 0,
	J3_COMMIT_ROOM,
	J3_COMMIT_SEALED,
	J3_COMMIT_NOSPACE
};

/*
 * One metadata operation in flight on the batched journal (ufs-j3-gate.h).
 * It lives on its caller's stack from j3_op_begin() to j3_op_end(), linked
 * into the journal's list of operations, and holds what is left of the
 * room its kind reserved.  A nested begin of the same thread takes no room
 * of its own: it names the outer operation, which its writes charge.
 * soft_fail marks an operation whose logical failures are reported to its
 * caller without stopping the volume's writes (the reclaim of an orphan
 * the mount's scan queued).  Under the journal lock, but for the fields
 * only its own thread reads.
 */
struct ufs_j3_op {
	struct ufs_j3_op *next;
	struct thread *thread;
	struct ufs_j3_op *outer;
	enum ufs_j3_op_kind kind;
	unsigned depth;
	struct ufs_j3_budget left;
	int active;
	int soft_fail;
	/*
	 * The ticks a J3_BEGIN_PERSIST begin may still wait while the commits
	 * cannot get memory, which the steps of one truncate share; its caller
	 * sets it before the first step, and each begin takes its wait off it.
	 */
	uint64_t shortage_left;
	/* The thread's mark on the journal's reserve while the operation is in flight (not a nested one). */
	struct buf_reserve_use use;
};

/*
 * A begin that waits for its turn, on its own stack, in the journal's list
 * of waiters in arrival order, sleeping on a queue of its own.  The end of
 * an operation and the end of a drain admit as many waiters as fit from
 * the first on, on their behalf, and wake them; a waiter that does not fit
 * stays first and holds its budget back from later begins.
 */
struct ufs_j3_waiter {
	struct ufs_j3_waiter *next;
	struct thread *thread;
	enum ufs_j3_op_kind kind;
	struct ufs_j3_op *op;
	struct ufs_j3_budget budget;
	struct wait_queue wake;
	/* Set by the thread that admitted the waiter on its behalf (j3_admit_waiters). */
	int admitted;
	/* Set while the waiter sleeps on the reserve's queue for lines to return. */
	int returning;
};

/*
 * An inode whose last name and last reference are gone, queued for the
 * reclaim worker: the fields of the in-core inode (or of the disk inode,
 * for an orphan the mount's scan found) the reclaim writes back and frees.
 * It is taken by the operation that drops the inode's last link, kept on
 * the inode (ufs_inode_info's reclaim_entry), and moved to the journal's
 * queue when the last reference goes.
 */
struct ufs_j3_reclaim {
	struct ufs_j3_reclaim *next;
	uint64_t ino;
	uint32_t generation;
	mode_t mode;
	enum inode_type type;
	uid_t uid;
	gid_t gid;
	off_t size;
	dev_t rdev;
	struct inode_time atime;
	struct inode_time mtime;
	struct inode_time ctime;
	uint64_t blocks;
	uint32_t disk_flags;
	uint64_t direct[UFS_NDADDR];
	uint64_t indirect[UFS_NIADDR];
	uint64_t extattr[UFS_NXADDR];
	uint32_t extattr_size;
	uint8_t shortlink[120];
	/* The mount's scan queued it: its logical failures leave it for the next mount. */
	int from_scan;
};

/*
 * The reclaim worker's control block, taken apart from the mount's state
 * so that the worker can say it ended without touching the state after:
 * it holds two references, the worker's and the teardown's, and the last
 * one let go gives it back.  The private inode the worker reclaims through
 * is taken once, with the block.  The worker is handed the block itself,
 * and finds the mount's state through it: the teardown may take the block
 * off the journal before the worker first runs, and the state lives until
 * the worker says it ended.
 */
struct ufs_j3_worker {
	struct ufs_mount_state *ms;
	struct mutex lock;
	struct wait_queue done;
	unsigned refs;
	int exited;
	struct ufs_inode_info *owner;
};

/*
 * What the operation gate counts, for gdbstub to read: no interface shows
 * them.  The waits are in microseconds.  Under the journal lock.
 */
struct ufs_j3_stats {
	uint64_t ops_begun;
	uint64_t nested;
	uint64_t drains;
	uint64_t drain_wait_max;
	uint64_t begin_wait_max;
	uint64_t begin_wait_room;
	uint64_t begin_wait_reserve;
	uint64_t empty_admit;
	uint64_t overrun[J3_OP_KINDS];
	uint64_t outside_meta;
	uint64_t outside_content;
	uint64_t fallback_commit_op;
	uint64_t fallback_commit_outside;
	uint64_t fallback_refused;
	uint64_t close_ops_inflight;
	uint64_t commits;
	uint64_t logged_total;
	uint64_t trunc_steps;
	uint64_t trunc_yield;
	uint64_t trunc_no_progress;
	uint64_t discard_busy;
	uint64_t stopped_discard;
	uint64_t reclaim_queued;
	uint64_t reclaim_done;
	uint64_t reclaim_retry;
	uint64_t reclaim_lost;
	/* The blocks the worker freed past files' ends, the files it finished, and those it let go. */
	uint64_t tail_blocks;
	uint64_t tail_done;
	uint64_t tail_lost;
	uint64_t scan_queued;
	uint64_t scan_inline;
	uint64_t scan_overlap;
	uint64_t seal_zero_pages;
	uint64_t freed_small;
	uint64_t closer_in_op;
	uint64_t closer_in_op_sealed;
	uint64_t begin_wait_max_kind;
	uint64_t begin_wait_max_flags;
	uint64_t seal_wait_max;
	uint64_t reclaim_closed_pages;
	/*
	 * The closes by closer (the flusher's interval, a begin short of
	 * room, a sync or an unmount, and a commit in place), and the pages a
	 * seal wrote zeroes over by the closer that closed its transaction.
	 */
	uint64_t closes_interval;
	uint64_t closes_room;
	uint64_t closes_sealed;
	uint64_t closes_other;
	uint64_t seal_zero_interval;
	uint64_t seal_zero_room;
	uint64_t seal_zero_sealed;
	uint64_t seal_zero_other;
	/*
	 * The flusher's interval that gave way to a seal under way or to
	 * another closer's drain, and that waited for a seal and then closed.
	 */
	uint64_t interval_skip_closing;
	uint64_t interval_skip_drain;
	uint64_t interval_seal_waits;
	/* The flusher's interval that waited out the pace of a slow device. */
	uint64_t interval_skip_pace;
	/* The microseconds the seals took in all, and the part spent writing zeroes. */
	uint64_t seal_time_total;
	uint64_t seal_zero_time_total;
	/* The files the flusher's write-back passed over rather than wait for their I/O lock. */
	uint64_t ordered_busy_skip;
	/* The begins whose commit failed after they were admitted on their behalf: they began. */
	uint64_t room_fail_admitted;
	/* The failures a sync after the stop left to the log, reporting success. */
	uint64_t sync_stopped_errors;
	/* The truncate steps that stopped because the next block would not fit what was left. */
	uint64_t trunc_budget_stops;
	/* The truncate steps that stopped after a block had taken a reserved line. */
	uint64_t trunc_reserve_stops;
	/* The first waiter's sleeps for lines of the reserve to return. */
	uint64_t begin_wait_return;
	/*
	 * The allocations that found no free block and committed to give the
	 * freed blocks back (and the ones that waited for the reclaim worker
	 * first), the blocks the allocators passed over as freed by a commit
	 * not yet durable, the groups they passed over whole, and the content
	 * that still landed in such a block (none is expected).
	 */
	uint64_t enospc_retry;
	uint64_t enospc_wait;
	uint64_t pending_skips;
	uint64_t pending_group_skips;
	uint64_t freed_content;
	/* The microseconds the seals spent bringing the data to the disk, writing the record, and sending the homes. */
	uint64_t seal_prepare_time_total;
	uint64_t seal_record_time_total;
	uint64_t seal_home_time_total;
	/*
	 * The record's part, in four: the descriptor's write, the slot's
	 * write-back, the flush that makes the slot, the ordered data and
	 * the homes before durable, and the commit record's write and flush.
	 */
	uint64_t seal_desc_time_total;
	uint64_t seal_slot_time_total;
	uint64_t seal_durable_time_total;
	uint64_t seal_mark_time_total;
	/*
	 * The slot's durable part in two: a whole disk's write-back, which
	 * the seal no longer makes (so these stay zero), and the device's
	 * flush; and what the write-back wrote.
	 */
	uint64_t seal_bufsync_time_total;
	uint64_t seal_flush_time_total;
	uint64_t seal_bufsync_run_writes;
	uint64_t seal_bufsync_run_bytes;
	uint64_t seal_bufsync_unjournaled_bytes;
	/*
	 * The slot's flush in two (the device's counts, bio_flush): the wait
	 * for the writes accepted before it and for another flush, and the
	 * flush request; and the flushes that found another under way.
	 */
	uint64_t seal_flush_wait_time_total;
	uint64_t seal_flush_request_time_total;
	uint64_t seal_flush_busy_waits;
	/* The writes and freed blocks refused, with the volume stopped, because the transaction had no physical room left (P4). */
	uint64_t physical_refused;
};

/*
 * The batched metadata journal of one mount.
 *
 * It lives from the mount to the unmount inside the mount's state.  The
 * layout (extents, sizes, identity) is fixed once the journal is loaded or
 * made; the running transaction (ranges, index, freed set) changes under
 * lock and is emptied by each commit.
 */
struct ufs_j3 {
	/* The journal carries the metadata writes of the mount. */
	int active;
	/* The volume has a v3 journal: a locator names a valid header. */
	int present;
	/* The disk refused a write of a slot; the header says so, for the next mount. */
	int refused;
	/* The journal's own handling of its file may look the name up. */
	int creating;
	/* Serializes the running transaction and its commit. */
	struct mutex lock;
	/* The fragment of the header block, which the locator names. */
	uint64_t header_fragment;
	/* The journal's identity, which every record repeats. */
	uint64_t nonce;
	/* The sequence of the last commit written home and so recorded. */
	uint64_t applied;
	/* The sequence of the running transaction; its low bit picks the slot. */
	uint64_t sequence;
	/* The layout: the file's size, a block, the header and a slot, in sectors. */
	uint64_t total_sectors;
	uint32_t block_sectors;
	uint32_t header_sectors;
	uint32_t slot_sectors;
	/*
	 * The most sectors, ranges and descriptor sectors the layout has room
	 * for.  A writer takes less of them on a disk of blocks larger than a
	 * sector (geometry, j3_writer_limits()).
	 */
	uint32_t payload_max;
	uint32_t ranges_max;
	uint32_t desc_sectors_max;
	/* The sectors in a block of the disk the volume lives on, one on a disk of 512-byte blocks. */
	uint32_t disk_sectors;
	/* The runs of disk sectors the file occupies, in file order. */
	struct ufs_j3_extent *extents;
	unsigned extent_count;
	/* The running transaction's ranges and the sectors it logs. */
	struct ufs_j3_range *ranges;
	unsigned range_count;
	uint32_t logged_sectors;
	/* An open-addressed index over the ranges: position plus one, zero empty. */
	unsigned *index;
	/* The blocks the running transaction freed, plus one, zero empty. */
	uint64_t *freed;
	unsigned freed_count;
	/*
	 * How many of the running and of the closed transaction's freed
	 * blocks each cylinder group holds (pending_groups groups, by
	 * fragment / fpg), so that the allocators pass over a group whose
	 * free blocks are all held back.  They change places as the freed
	 * sets do.  Under the journal lock.
	 */
	uint32_t *pending;
	uint32_t *closed_pending;
	uint32_t pending_groups;
	/*
	 * The ticks the last seal's record took in each of its parts
	 * (j3_commit_seal: the descriptor, the slot's write-back, the flush
	 * before the record, the record; a whole write-back before the flush
	 * and what it wrote, which the seal no longer makes), and the flush's
	 * counts, for the finisher's counts.
	 */
	uint64_t seal_part[6];
	uint64_t seal_io_part[3];
	uint64_t seal_flush_part[3];
	/* The buffer a commit copies metadata through. */
	uint8_t *staging;
	/* The mount the flusher's hook commits for, while it is registered. */
	struct mount *mountp;

	/*
	 * The closed transaction (ws073-p051, BUG-135).  A commit is done in
	 * two steps: j3_close_transaction() copies the payload into the slot
	 * and moves the running transaction here under the mount lock and the
	 * journal lock, and j3_finish_commit() seals it -- the device's
	 * flushes -- with both locks let go.  closing is set from the close to
	 * the end of the finish; the closed side belongs to the finisher
	 * meanwhile, and the next close waits on commit_idle for it to end.
	 * The ranges stay pinned under closed_sequence until the seal is
	 * durable; the freed blocks keep content out of their old owners'
	 * blocks until then.  A descriptor left here after closing drops to
	 * zero is a commit whose sealing failed, to be tried again.
	 */
	int closing;
	struct wait_queue commit_idle;
	uint64_t closed_sequence;
	struct ufs_j3_range *closed_ranges;
	unsigned closed_count;
	uint64_t *closed_freed;
	unsigned closed_freed_count;
	uint8_t *closed_descriptor;
	uint32_t closed_desc_sectors;
	/* The buffer the finisher copies a range home through; staging is the close's. */
	uint8_t *closed_staging;
	/*
	 * home_owed is set when a finish left a held range (content in a
	 * block an earlier transaction freed, with no copy in the slot)
	 * unwritten because a later transaction pinned its line again, and
	 * stays set until a finish leaves no line pinned by a later
	 * transaction: the line's next owner then wrote it whole.  A sync sees
	 * it to commit again before it returns (ws073-p051).  Under the
	 * journal lock.
	 */
	int home_owed;

	/*
	 * The ordered runs (ufs-ordered.h): the new blocks of the running
	 * transaction and of the closed one, whose data, or zeroes, reach
	 * the disk before the seal of the commit that publishes them.  The
	 * tables change places when a transaction closes, as the ranges do;
	 * the closed table empties when its commit is sealed.  overflow
	 * marks a transaction a cache run could not be added to, whose seal
	 * first writes every ordinary dirty line of the disk.  ordered_zero
	 * is the zeroes a seal writes over the pages no data reached, taken
	 * with the first page run.  ordered_idle wakes the threads that wait
	 * for a write or a zeroing of a run to end.  Under the journal lock.
	 */
	struct ufs_ordered *ordered;
	unsigned ordered_count;
	unsigned ordered_max;
	int ordered_overflow;
	struct ufs_ordered *closed_ordered;
	unsigned closed_ordered_count;
	unsigned closed_ordered_max;
	int closed_ordered_overflow;
	uint8_t *ordered_zero;
	struct ufs_j3_zero_batch *ordered_zero_batch;
	struct wait_queue ordered_idle;
	/*
	 * ordered_pages is set while a page run may be in either table, so
	 * that a read of a file asks the tables only then.  Written under the
	 * journal lock, read without it.
	 */
	int ordered_pages;
	/* The times a seal found a line in use where zeroes were to be written; atomic. */
	uint64_t seal_zero_busy;
	/*
	 * The closer of the transaction a close is making (close_kind, set by
	 * j3_commit() for the close it makes, J3_CLOSE_OTHER otherwise) and of
	 * the closed transaction (closed_kind), for the counts of the seal's
	 * zeroes.  Under the journal lock.
	 */
	unsigned close_kind;
	unsigned closed_kind;

	/*
	 * short_since is the tick, plus one, at which the commits began to wait
	 * for memory, and zero while none is waiting so: the start the begins'
	 * bounds are counted from.  Such a failure leaves the transaction to be
	 * committed again, for as long as it takes; short_logged is the tick
	 * the wait was last said at.  Both under the journal lock.
	 */
	uint64_t short_since;
	uint64_t short_logged;

	/*
	 * How many times in a row, and when last, a commit failed for a reason
	 * that passes by itself other than a want of memory: the disk was
	 * busy, or did not answer in time.  The transaction is then kept and
	 * committed again as in a shortage, but disk_failure_next()'s last
	 * try stops the volume.  Zero once a commit went through.  Both under
	 * the journal lock.
	 */
	unsigned busy_failures;
	uint64_t busy_failed_at;

	/*
	 * The pace of the flusher's interval (ufs-j3-pace.h): the tick at
	 * which the last commit ended and the microseconds it took, valid
	 * once a commit has ended.  Under the journal lock.
	 */
	int pace_valid;
	uint64_t pace_end_ticks;
	uint64_t pace_last_us;

	/*
	 * A descriptor of the largest size, in whole blocks of the disk, taken
	 * when the journal opens: every close builds its descriptor here, so
	 * that a commit takes no memory.  One commit is closed at a time, and
	 * closed_descriptor points here while it waits for its seal.  Under
	 * the journal lock.
	 */
	uint8_t *descriptor_stage;

	/*
	 * A block of the disk the commit record is written with, when the disk's
	 * blocks are larger than a sector, so that its write takes no memory.
	 * The finisher's, as closed_staging is.
	 */
	uint8_t *record_block;

	/*
	 * The operation gate (ufs-j3-gate.h).  gate is set while begins are
	 * admitted and charged; geometry and budget are worked out when the
	 * journal opens.  reserved is the room the operations in flight (ops,
	 * ops_active of them) still hold back.  drain is set while a closer
	 * (closer) waits for the operations to end, and new begins wait;
	 * drain_done wakes the closers that wait for another, op_idle the
	 * closer once no operation is left.  The begins that wait do so in
	 * arrival order from admit_head, each on a queue of its own, and only
	 * the first is woken; head_budget is what the first waiter holds back
	 * from later begins while it waits for room to come back or closes
	 * the transaction for it.  Every wake is made under the journal lock,
	 * and every wait looks again at the stop at least every
	 * J3_GATE_POLL_MS.  freed_max is the slots of each set of freed blocks.
	 */
	int gate;
	struct ufs_j3_geometry geometry;
	struct ufs_j3_budget budget[J3_OP_KINDS];
	struct ufs_j3_budget reserved;
	struct ufs_j3_op *ops;
	unsigned ops_active;
	int drain;
	struct thread *closer;
	struct wait_queue drain_done;
	struct wait_queue op_idle;
	struct ufs_j3_waiter *admit_head;
	struct ufs_j3_waiter *admit_tail;
	struct ufs_j3_budget head_budget;
	unsigned freed_max;
	/* The lines set aside for the journal (buf_reserve_open()), and whether the volume starts on a line. */
	struct buf_reserve *reserve;
	int lines_aligned;
	/* What the tables of ranges and the descriptor were taken for (j3_tables_alloc()). */
	uint32_t ranges_room;
	uint32_t desc_room;

	/*
	 * The reclaim worker and its queue.  reclaim_count entries wait from
	 * reclaim_head, reclaim_user of them from users' unlinks (the mount's
	 * scan queues the others); reclaim_running is set while the worker
	 * reclaims one, and reclaim_generation counts the entries it ended.
	 * reclaim_stop asks the worker to end; reclaim_lost marks an entry
	 * dropped, whose orphan the next mount finds (the volume is not marked
	 * clean).  reclaim_wake wakes the worker, reclaim_idle the threads
	 * that wait for the queue to shrink or empty.  hooked is set while
	 * the flusher's hook is registered.  read_poisoned is set once a
	 * discard after a stop was tried: the cache may hold some lines of
	 * the discarded transaction and not others, so the volume's metadata
	 * and data maps are refused.  clean_written is set once the unmount
	 * marked the volume clean.
	 */
	struct ufs_j3_reclaim *reclaim_head;
	struct ufs_j3_reclaim *reclaim_tail;
	unsigned reclaim_count;
	unsigned reclaim_user;
	unsigned reclaim_running;
	uint64_t reclaim_generation;
	/*
	 * The tick, plus one, at which the worker began to put entries back for
	 * want of memory, and zero once one ended; under the journal lock.
	 */
	uint64_t reclaim_short_since;
	int reclaim_stop;
	int reclaim_lost;
	struct wait_queue reclaim_wake;
	struct wait_queue reclaim_idle;
	struct ufs_j3_worker *worker;
	/*
	 * The named files with blocks past their end, which the worker frees
	 * a step at a time once its queue is empty; each holds a namespace
	 * reference.  tail_running is set while the worker works on one, and
	 * tail_hold once an unmount stops further steps.  tail_stalled marks
	 * a round in which no file got further, after which the next one waits
	 * until tail_retry_at.
	 */
	struct inode *tails[UFS_TAILS];
	unsigned tail_count;
	unsigned tail_running;
	int tail_hold;
	int tail_stalled;
	uint64_t tail_retry_at;
	int hooked;
	int read_poisoned;
	int clean_written;
	struct ufs_j3_stats stats;
};

/*
 * A range of one file whose pages a commit writes back ahead of its close
 * (j3_ordered_write): the file's number and generation, and the bytes from
 * offset up to end.  It lives for one such write.
 */
struct ufs_j3_ordered_file {
	uint64_t ino;
	uint32_t generation;
	uint64_t offset;
	uint64_t end;
};

/*
 * The zeroes a seal has in flight over the pages no data reached: the
 * writes started and not yet finished, the first error one of them
 * reported, and the stretches of pages they cover, which are settled once
 * every write is finished.  Each stretch's run is held (zeroing) until
 * then.  Taken with the zeroes themselves, and used by one seal at a time.
 */
struct ufs_j3_zero_stretch {
	unsigned run;
	unsigned pages;
	uint64_t sector;
	uint64_t sectors;
};
struct ufs_j3_zero_batch {
	struct disk_transfer transfer[J3_ORDERED_ZERO_INFLIGHT];
	unsigned started;
	int error;
	struct ufs_j3_zero_stretch stretch[J3_ORDERED_ZERO_STRETCHES];
	unsigned stretches;
};

/*
 * The mount's recovery of orphaned inodes (orphan_recover).  A crash can stop
 * a reclaim between any two of its ordered steps, so the recovery finds steps
 * already done: a block or an inode number the groups already call free, a
 * directory the group's count no longer holds, an inode whose type is gone.
 * The directory count is counted afresh on every volume.  The other shapes
 * are taken as steps done only on a volume whose last session ran the batched
 * journal (its locator was found by this mount's replay): there each step's
 * writes reached the disk in order.  Without that journal a crash leaves any
 * part of the delayed writes, so those shapes are left for fsck instead.
 */
struct ufs_orphan_state {
	/* The scan is running, on the private mount before it is published. */
	int recovering;
	/* And steps a crash already did are passed over (the batched journal is present). */
	int lenient;
	/*
	 * An orphan, or an orphan's blocks, were left to fsck, or a reclaim
	 * since the mount left one: the volume is not marked clean.
	 */
	int left;
	/* The device failed a read, a write or a flush of the current orphan's recovery. */
	int device_error;
	/* The current orphan names a block the free map calls free (orphan_check_blocks). */
	int names_free_block;
	/* The blocks and inode numbers the scan found already free. */
	uint32_t blocks_already_free;
	uint32_t numbers_already_free;
	/*
	 * The scan lists, rather than reclaims, the orphans whose blocks are
	 * all allocated and named by no other orphan listed, for the batched
	 * journal's reclaim worker (listing).  list_head holds them in scan
	 * order; claims holds, per cylinder group, a bit for each block a
	 * listed orphan names; scan_ndir the directories the scan counted in
	 * each group, the listed ones included.  listed_current is set when
	 * the scan listed the orphan it just handled; overlap once two
	 * orphans were found to name one block, which sends the whole list
	 * back to be reclaimed in the scan.
	 */
	int listing;
	struct ufs_j3_reclaim *list_head;
	struct ufs_j3_reclaim *list_tail;
	unsigned list_count;
	uint8_t **claims;
	uint32_t *scan_ndir;
	int listed_current;
	int overlap;
	/*
	 * Whether this mount's replay found the batched journal's locator,
	 * kept from the replay on: opening the journal makes it again.  The
	 * scan's choices are counted (scan_queued, scan_inline, scan_overlap);
	 * inline_done is set when the scan reclaimed an orphan itself, which
	 * may have freed a block a listed orphan names.
	 */
	int journal_was_present;
	unsigned scan_queued;
	unsigned scan_inline;
	unsigned scan_overlap;
	int inline_done;
	/*
	 * The numbers of the named files the scan found blocks past the end
	 * of, for the reclaim worker to free (j3_tail_collect()); overflow is
	 * set when one could not be noted.
	 */
	uint32_t tails[UFS_TAILS];
	unsigned tail_count;
	int tail_overflow;
};

/*
 * A file that lost content while it was not in memory.
 *
 * The failure is kept here until the file is loaded again, and then goes to
 * the record its fsync() reads.  An entry whose error is 0 is free.
 */
struct ufs_lost_file {
	uint32_t number;
	uint32_t generation;
	int error;
};

/* Share internal object layouts with production-linked lifetime fixtures. */
struct ufs_mount_state {
	/* Guards the read-ahead state of the mount's inodes (ra_*); nothing is taken under it. */
	struct spinlock readahead_lock;
	/*
	 * The files that lost content while out of memory; lost_lock guards
	 * both and nothing is taken under it.
	 * lost_next is the entry given up next when none is free.
	 */
	struct spinlock lost_lock;
	struct ufs_lost_file lost_files[UFS_LOST_FILES];
	unsigned lost_next;
	/* Each borrowed context is protected by its corresponding I/O lock. */
	struct ufs_io_owner journal_io;
	struct ufs_io_owner snapshot_io;
	struct ufs_super super;
	struct mutex namespace_lock;

	/*
	 * The namespace's shared side (ws073-p045, BUG-135).  A name's lookup
	 * and the journal's periodic commit share the namespace: each counts
	 * itself in namespace_readers (under namespace_guard) after a brief
	 * pass through namespace_lock, so a lookup no longer waits for a
	 * commit's disk writes and cache flushes.  A namespace change holds
	 * namespace_lock and waits on namespace_drained until the count is
	 * zero, so it still runs alone against both.  load_lock admits one
	 * shared loader at a time to the in-core inode table, which the
	 * exclusive namespace_lock used to do for every loader.
	 */
	struct spinlock namespace_guard;
	unsigned namespace_readers;
	struct wait_queue namespace_drained;
	struct mutex load_lock;

	struct mutex lock;
	struct mutex journal_lock;
	uint8_t *cg;
	/*
	 * The metadata writers' staging buffers (enum ufs_stage), taken at
	 * mount, each scratch_bytes long (a block, or the superblock when that
	 * is larger) but the truncate's.  The undoing of a change writes inodes, directory blocks,
	 * cylinder groups and the superblock's summaries back, and must not
	 * need fresh memory to do it, so no writer asks the kernel for one.
	 * scratch_held tells a test build whether a role is in use.
	 */
	uint8_t *scratch[UFS_SCRATCH_SLOTS];
	size_t scratch_bytes;
	uint8_t scratch_held[UFS_SCRATCH_SLOTS];
	/*
	 * Who holds the truncate, the content and the pointer staging.  Their
	 * holders wait only for the device and the mount's inner locks, and
	 * begin no journal operation: truncate before content before pointer,
	 * all after the inode's locks and before the mount lock.
	 */
	struct mutex trunc_stage_lock;
	struct mutex content_stage_lock;
	struct mutex pointer_stage_lock;
	/* A block of zeroes for new blocks, only read. */
	uint8_t *zero;
	/* The mount thread's use of the journal's reserve, while mount_marked. */
	struct buf_reserve_use mount_use;
	int mount_marked;
	struct buf_view cg_view;
	unsigned cg_valid;
	unsigned cg_dirty;
	uint32_t cg_iusedoff;
	uint32_t cg_freeoff;
	uint32_t cg_nextfreeoff;
	uint32_t active_cg;
	uint32_t rotor_cg;
	/*
	 * Where the last allocation run ended (a group and the fragment in it),
	 * so that the next run's search of that group starts there instead of
	 * walking the blocks it has just used from the group's start.  Only a
	 * starting point: a search that finds nothing past it goes on from the
	 * start, so a block freed below it is still found.
	 */
	uint32_t alloc_hint_cg;
	uint32_t alloc_hint_fragment;
	/*
	 * The free blocks whose zeroes the disk refused on a volume that writes
	 * through, named by their first fragment (0 in an entry not used), which
	 * the allocation of a single block passes over for the life of the
	 * mount; unwritable_next is the entry a further one takes.  ms->lock
	 * guards both.
	 */
	uint64_t unwritable[UFS_UNWRITABLE_BLOCKS];
	unsigned unwritable_next;
	struct ufs_journal journal;
	struct kern_pmem journal_memory;
	struct ufs_snapshot snapshot;
	struct ufs_snapshot_entry *snapshot_map;
	struct disk *snapshot_disk;
	struct mutex snapshot_lock;
	struct quota_state quota;
	int journal_enabled;
	/* The volume's writes are delayed in the buffer cache (DISK_WRITE_CACHED). */
	int write_cached;
	/* The batched metadata journal. */
	struct ufs_j3 j3;
	int snapshot_available;
	int writable;
	/* The page cache reads the regular files' data from the disk itself (ufs_data_map). */
	int page_io;
	/* The mount's scan for orphaned inodes, and what it left behind (orphan_recover). */
	struct ufs_orphan_state orphan;
};

struct ufs_inode_info {
	struct inode inode;
	uint64_t extattr[UFS_NXADDR];
	uint32_t extattr_size;
	uint64_t direct[UFS_NDADDR];
	uint64_t indirect[UFS_NIADDR];
	uint32_t disk_flags;
	uint64_t blocks;
	uint32_t generation;
	uint8_t shortlink[120];
	/*
	 * The seconds of the modification and change times that the inode was
	 * last written with, or read with from the disk (ufs_touched()); under
	 * the inode's lock.
	 */
	time_t disk_mtime;
	time_t disk_ctime;
	/*
	 * The file's sequential reader, for read-ahead: where its last read
	 * ended, how far ahead blocks were asked for, and how many reads in a
	 * row were near the last; under the mount's readahead_lock.
	 */
	uint64_t ra_next;
	uint64_t ra_issued;
	unsigned ra_sequential;
	/*
	 * The entry the reclaim worker takes the inode up with once its last
	 * reference goes, taken by the operation that drops its last link
	 * (ufs_j3_reclaim); under the inode's lock.  trunc_active is set while
	 * a truncate frees the file's blocks step by step, for the flusher's
	 * commit to pass the file over rather than wait for its I/O lock.
	 * gate_waiting counts the threads that wait at the journal's gate for
	 * an operation on the file, which hold its I/O lock while they wait:
	 * the flusher's commit passes the file over too.  Both are atomic.
	 */
	struct ufs_j3_reclaim *reclaim_entry;
	int trunc_active;
	int gate_waiting;
	/*
	 * What may lie past the end of a regular file: blocks attached past
	 * it (past_end_blocks), or bytes past it in the last block that the
	 * disk does not hold as zeroes (past_end_bytes).  While either is set,
	 * the file's length is not raised before past_end_settle() has cleared
	 * it.  1 is possibly, 0 is known not; both are 1 for an inode read
	 * from the disk.  Under the inode's I/O lock, atomic.
	 */
	int past_end_blocks;
	int past_end_bytes;
};

/*
 * The indirect sectors one mapping walk has read, one for each of the first
 * UFS_BMAP_MEMO_LEVELS levels of indirection, so that a run of consecutive
 * blocks reads each sector of pointers once instead of once a block.  It
 * lives for one read, one read-ahead request or one write, as long as the
 * pointers it read could be used anyway; a write that allocates forgets it.
 */
#define UFS_BMAP_MEMO_LEVELS 2U
struct ufs_bmap_memo {
	uint64_t lba[UFS_BMAP_MEMO_LEVELS];
	unsigned valid[UFS_BMAP_MEMO_LEVELS];
	uint8_t sector[UFS_BMAP_MEMO_LEVELS][UFS_SECTOR_SIZE];
};

enum ufs_initial_block_kind {
	UFS_INITIAL_XATTR,
	UFS_INITIAL_DIRECTORY,
	UFS_INITIAL_SYMLINK
};

/*
 * One step of a truncate (truncate_step): the file, its operation, the
 * staging of each indirect level and of the tail block, the first block
 * kept (keep), the first block from which the step freed everything
 * (lowest, UINT64_MAX before the first), the blocks it freed, whether it
 * stops before its next block, and whether its logical failures are only
 * reported (soft_fail).  For the step's stop, the indirect block walked at
 * each depth (holder, depth 1 first) and the entry of it under way
 * (index), the depth of the level walked (top, 0 for the direct blocks),
 * and the fragment of the inode's block.  It lives on the step's stack.
 */
struct ufs_truncate_walk {
	struct inode *inode;
	struct ufs_mount_state *ms;
	struct ufs_j3_op *op;
	uint8_t *staging;
	uint64_t keep;
	uint64_t lowest;
	uint32_t freed;
	int stop;
	int soft_fail;
	uint64_t holder[UFS_NIADDR];
	unsigned index[UFS_NIADDR];
	unsigned top;
	uint64_t inode_block;
};

/* What a mount's start of the batched journal found (write_cached_start). */
#define UFS_CACHED_THROUGH	0	/* the writes go through: not to be delayed, or no flusher */
#define UFS_CACHED_JOURNAL	1	/* the journal is in service and the writes are delayed */
#define UFS_CACHED_DECLINED	2	/* no journal while the volume stays as it is */
#define UFS_CACHED_FAILED	3	/* no journal this time (memory, the worker, the journal's file) */

/* What a mount does about the batched journal (j3_plan). */
enum ufs_j3_plan_kind {
	J3_PLAN_NONE,		/* go on without one; the reason says why */
	J3_PLAN_KEEP,		/* use the journal the volume has */
	J3_PLAN_MAKE		/* make one of the given size */
};

/*
 * One decision about the batched journal, taken from the volume as it is at
 * a mount.  It changes nothing by itself and lives on its caller's stack.
 */
struct ufs_j3_plan {
	enum ufs_j3_plan_kind kind;
	uint64_t sectors;	/* the journal's size, 0 for none */
	const char *reason;	/* why there is none, for the log; NULL otherwise */
};

/* A truncate of the reclaim worker, and one whose logical failures leave the volume writing. */
#define J3_TRUNC_WORKER		0x1U
#define J3_TRUNC_SOFT		0x2U

/*
 * One truncate (ufs_truncate_driver): the caller's flags and the most
 * blocks to free before the operation that reaches it is the last (0 for no
 * limit), then what the driver did: the blocks freed, whether the file has
 * the new size (settled) and whether it stopped at the limit with blocks
 * left past the end (unfinished).
 */
struct ufs_truncate_run {
	unsigned flags;
	uint64_t allowance;
	uint64_t freed;
	int settled;
	int unfinished;
	/* Remaining ticks of memory-shortage wait shared with a caller such as past_end_settle(). */
	uint64_t shortage_left;
	int has_shortage_left;
};

/* What one step of the worker over a file's end came to (j3_tail_step). */
enum ufs_tail_result {
	UFS_TAIL_DONE,		/* Nothing is left past the end. */
	UFS_TAIL_PROGRESS,	/* Blocks were freed, and more are left. */
	UFS_TAIL_BUSY,		/* The file or the memory could not be had now. */
	UFS_TAIL_STOPPED,	/* The volume takes no writes. */
	UFS_TAIL_FAILED		/* The blocks cannot be freed. */
};

/*
 * Immediate compatibility scope; p011 adds bounded deferred metadata ownership.
 */
struct ufs_allocation {
	struct mount *mountp;
	uid_t uid;
	gid_t gid;
	unsigned active;
};

struct ufs_transaction_outcome {
	unsigned committed;
	unsigned uncertain;
};

/* Owns one editable image per physical block during a metadata operation. */
struct ufs_metadata_images {
	struct mount *mountp;
	uint8_t *memory;
	size_t capacity;
	unsigned count;
	struct ufs_journal_extent extents[UFS_JOURNAL_EXTENTS];
};

struct ufs_allocation_run {
	struct ufs_inode_info image;
	struct quota_charge charges[UFS_ALLOCATION_BLOCKS];
	uint8_t *memory;
	uint8_t *old_cg;
	uint8_t *old_leaf;
	uint8_t *new_leaf;
	uint8_t *dinode;
	uint8_t *summaries;
	uint8_t *tree_memory;
	uint8_t *tree_images[UFS_NIADDR];
	uint64_t tree_targets[UFS_NIADDR];
	unsigned tree_indices[UFS_NIADDR];
	unsigned tree_count;
	unsigned missing_nodes;
	unsigned missing_root;
	unsigned root_level;
	uint64_t leaf;
	uint64_t first;
	uint64_t old_total;
	unsigned index;
	unsigned count;
	unsigned reserved;
	unsigned published;
	unsigned grouped;
	unsigned committed;
	unsigned uncertain;
};

struct ufs_inode_metadata_images {
	struct ufs_inode_info image;
	uint8_t *memory;
	uint8_t *cg[UFS_NXADDR];
	uint8_t *dinode;
	uint8_t *summaries;
	uint8_t *data;
	uint32_t groups[UFS_NXADDR];
	unsigned group_count;
};

struct ufs_initial_allocation {
	struct ufs_inode_metadata_images images;
	struct ufs_transaction_outcome outcome;
	struct quota_charge charge;
	uint64_t fragment;
	uint32_t cg;
};

/* -*- mode: c; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */
struct ufs_release_group {
	struct ufs_inode_info image;
	uint8_t *memory;
	uint8_t *cg;
	uint8_t *dinode;
	uint8_t *parent;
	uint8_t *summaries;
};

struct ufs_inode_reservation {
	struct ufs_release_group images;
	struct ufs_transaction_outcome outcome;
	struct quota_charge charge;
};

struct ufs_remove_group {
	struct ufs_inode_info image;
	struct ufs_inode_info parent_image;
	struct ufs_transaction_outcome outcome;
	uint8_t *memory;
	uint8_t *directory;
	uint8_t *dinode;
	uint8_t *parent_dinode;
};

/*
 * What adding a name to a directory changed, so that a failure can undo it.
 * It lives on the stack of one addition, under the directory's lock.
 */
struct dir_addition {
	uint64_t fragment;	/* the block the record was written to */
	uint64_t old_direct;	/* that block's pointer before the addition */
	uint64_t allocated;	/* a block taken for the record, or 0 */
	uint64_t old_blocks;	/* the directory's block count before */
	off_t old_size;		/* the directory's size before */
	uint32_t edited;	/* the index of the block written */
	int fresh;		/* the block held no records before */
	int written;		/* a write of the block was attempted */
};

struct ufs_link_group {
	struct ufs_metadata_images images;
	struct ufs_inode_info directory_image;
	struct ufs_inode_info target_image;
	struct ufs_transaction_outcome outcome;
	uint8_t *memory;
	uint8_t *directory;
};

struct ufs_rename_group {
	struct ufs_metadata_images images;
	struct ufs_transaction_outcome outcome;
	struct ufs_inode_info old_image;
	struct ufs_inode_info new_image;
	struct ufs_inode_info target_image;
	uint8_t *memory;
	uint32_t old_index;	/* the old parent's block holding the old name */
	uint32_t new_index;	/* the new parent's block the new name goes in */
};

struct ufs_orphan_scan {
	struct ufs_inode_info inode;
	uint8_t *bitmap;
	uint8_t *block;
};

static const struct inode_ops ufs_inode_ops;
static const struct file_ops ufs_regular_ops;
static const struct file_ops ufs_directory_ops;
static unsigned snapshot_disk_sequence;

extern void io_error_record(struct io_error_state *, int) __attribute__((weak));
extern void vm_object_content_lost(struct inode *inode, int error) __attribute__((weak));

/*
 * XXX: The following should be privatized. Dependent tests should be removed.
 */
uint16_t ufs_get16(const void *buffer, size_t offset, int swapped);
uint32_t ufs_get32(const void *buffer, size_t offset, int swapped);
uint64_t ufs_get64(const void *buffer, size_t offset, int swapped);
void ufs_put16(void *buffer, size_t offset, uint16_t value, int swapped);
void ufs_put32(void *buffer, size_t offset, uint32_t value, int swapped);
void ufs_put64(void *buffer, size_t offset, uint64_t value, int swapped);
int ufs_journal_init(struct ufs_journal *journal, const struct ufs_journal_io *io, uint64_t first, uint32_t count, uint64_t home_sectors);
int ufs_journal_bind_image(struct ufs_journal *journal, void *image, size_t bytes);
int ufs_journal_publishv(struct ufs_journal *journal, const struct ufs_journal_extent *extents, unsigned count);
int ufs_journal_commitv(struct ufs_journal *journal, const struct ufs_journal_extent *extents, unsigned count);
int ufs_journal_checkpoint(struct ufs_journal *journal);
int ufs_journal_drain(struct ufs_journal *journal);
int ufs_journal_commit(struct ufs_journal *journal, uint64_t target, const void *payload, uint32_t sectors);
int ufs_journal_replay(struct ufs_journal *journal);
int ufs_journal_read(struct ufs_journal *journal, uint64_t first, uint32_t count, void *buffer);
int ufs_journal_committed(const struct ufs_journal *journal, uint64_t sequence, uint32_t digest);
void ufs_journal_views_close(struct ufs_journal *journal);
int ufs_journal_views_busy(const struct ufs_journal *journal);
int ufs_journal_view_acquire(struct ufs_journal *journal, struct ufs_journal_view *view);
int ufs_journal_view_copy(const struct ufs_journal_view *view, uint64_t first, uint32_t count, void *buffer);
void ufs_journal_view_release(struct ufs_journal_view *view);
int ufs_snapshot_init(struct ufs_snapshot *snapshot, const struct ufs_journal_io *io, uint64_t volume, uint64_t first, uint32_t sectors, struct ufs_snapshot_entry *map, size_t map_count);
int ufs_snapshot_open(struct ufs_snapshot *snapshot);
int ufs_snapshot_create(struct ufs_snapshot *snapshot);
int ufs_snapshot_preserve(struct ufs_snapshot *snapshot, uint64_t first, uint32_t count);
int ufs_snapshot_read(struct ufs_snapshot *snapshot, uint64_t first, uint32_t count, void *buffer);
int ufs_snapshot_delete(struct ufs_snapshot *snapshot);
int ufs_super_decode(const void *buffer, size_t length, uint64_t sectors, struct ufs_super *super);

static int ufs_identify(struct disk *disk, struct block_identity *identity);
static int ufs_writeback_range(struct file *file, off_t offset, size_t length);
static int ufs_writeback_default(struct mount *mountp);
static int ufs_data_allocate(struct inode *inode, off_t offset, uint64_t length, unsigned begin_flags, const struct io_context *context, struct inode_data_extent *extent);
static int ufs_data_allocate_once(struct inode *inode, off_t offset, uint64_t length, unsigned begin_flags, const struct io_context *context, struct inode_data_extent *extent);
static int inode_size_values(const uint8_t *raw, const struct ufs_super *super, uint64_t *size, uint64_t *blocks);
static int journal_image_alloc(struct ufs_mount_state *ms);
static void journal_image_free(struct ufs_mount_state *ms);
static int journal_read(void *context, uint64_t lba, uint32_t count, void *buffer);
static int journal_write(void *context, uint64_t lba, uint32_t count, const void *buffer);
static int journal_flush(void *context);
static ssize_t pwrite_inode(struct inode *inode, const void *buffer, size_t length, off_t offset);
static ssize_t pwrite_inode_context(struct inode *inode, const void *buffer, size_t length, off_t offset, const struct io_context *context);
static int pwrite_retry_nospace(struct ufs_mount_state *ms, struct inode *inode, struct ufs_j3_op *op, int *op_held, uint64_t blocks_before);
static void pwrite_undo(struct ufs_mount_state *ms, struct inode *inode, uint64_t fragment, uint8_t *scratch, uint64_t block_start, off_t old_size, int grows, int allocated, uint32_t map, size_t within, size_t amount, const struct io_context *context);
static ssize_t ufs_pwrite_context(struct file *file, const void *buffer, size_t length, off_t offset, unsigned flags, const struct ucred *credential, const struct io_context *context);
static int write_sectors_impl(struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer, const struct io_context *context, enum ufs_write_kind kind);
static int write_content_sectors_context(struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer, const struct io_context *context, uint64_t owner, enum ufs_write_kind kind);
static uint64_t content_owner(const struct inode *inode);
static void content_lost(struct mount *mountp, const struct disk_tries *tries);
static void lost_file_keep(struct ufs_mount_state *ms, uint32_t number, uint32_t generation, int error);
static void lost_file_tell(struct inode *inode);
static int write_sectors_context(struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer, const struct io_context *context);
static int write_sectors(struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer);
static int observed_disk_read(struct disk *disk, uint64_t block, uint32_t count, void *buffer);
static uint64_t ufs_disk_sectors(const struct disk *disk);
static void ufs_sector_blocks(const struct disk *disk, uint64_t sector, uint32_t count, uint64_t *block, uint32_t *blocks);
static int ufs_disk_read_view(struct disk *disk, uint64_t sector, uint32_t count, void *buffer, struct buf_view *view);
static int ufs_buf_write_pinned(struct ufs_mount_state *ms, struct disk *disk, uint64_t sector, uint32_t count, const void *data, uint64_t pin);
static int ufs_buf_unpin(struct disk *disk, uint64_t sector, uint32_t count, uint64_t pin, unsigned *kept);
static int ufs_buf_writeback_range(struct disk *disk, uint64_t sector, uint32_t count);
static int ufs_buf_writeback_cached(struct disk *disk, uint64_t sector, uint32_t count);
static int ufs_write_beneath(struct disk *disk, uint64_t sector, uint32_t count, void *data);
static uint32_t ufs_buf_prefetch(struct disk *disk, uint64_t sector, uint32_t count);
static int ufs_sync(struct mount *mountp);
static int ufs_sync_volume(struct mount *mountp, int tell_content);
static int ufs_stopped(struct mount *mountp);
static int ufs_sync_journal(struct ufs_mount_state *ms, struct mount *mountp);
static int ufs_sync_commit(struct ufs_mount_state *ms, struct mount *mountp);
static int journal_checkpoint_locked(struct mount *mountp);
static uint32_t locator_get32(const uint8_t *p);
static uint64_t locator_get64(const uint8_t *p);
static uint32_t locator_digest(const uint8_t *p, size_t length);
static void journal_wait_readers(struct ufs_mount_state *ms);
static int journal_discover(struct mount *mountp, struct ufs_mount_state *ms);
static int snapshot_discover(struct mount *mountp, struct ufs_mount_state *ms);
static int ufs_lookup(struct inode *, const struct componentname *, struct inode **);
static int persist_inode(struct inode *);
static int reclaim_unlinked_inode(struct inode *inode);
static int discard_reserved_inode(struct inode *inode);
static int creation_unlink_group(struct inode *inode);
static int scratch_pool_init(struct ufs_mount_state *ms);
static void scratch_pool_free(struct ufs_mount_state *ms);
static uint8_t *scratch_take(struct ufs_mount_state *ms, enum ufs_stage stage, int zero);
static void scratch_give(struct ufs_mount_state *ms, enum ufs_stage stage);
static struct mutex *stage_lock(struct ufs_mount_state *ms, enum ufs_stage stage);
static uint8_t *stage_borrow(struct ufs_mount_state *ms, enum ufs_stage stage);
static void stage_return(struct ufs_mount_state *ms, enum ufs_stage stage);
static uint8_t *stage_take(struct ufs_mount_state *ms, enum ufs_stage stage);
static void stage_give(struct ufs_mount_state *ms, enum ufs_stage stage, uint8_t *block);
#ifdef KERN_TEST_CHECKPOINTS
static void scratch_check(struct ufs_mount_state *ms, enum ufs_stage stage, int taking);
#endif
static int j3_lines_aligned(struct mount *mountp);
static int persist_inode_locked(struct inode *);
static int prepare_inode_locked(struct inode *inode, uint8_t *block, uint64_t *location);
static uint64_t inode_fragment(struct inode *inode);
static int next_generation(struct inode *inode);
static void encode_inode_locked(struct inode *inode, uint8_t *block);
static ssize_t ufs_getxattr(struct inode *, const char *, void *, size_t);
static int ufs_setxattr(struct inode *, const char *, const void *, size_t, unsigned);
static struct ufs_mount_state *state(const struct mount *mountp);
static void stop_writing(struct mount *mountp, const char *reason, int error);
static struct ufs_inode_info *info(const struct inode *inode);
static int journal_read_image(struct ufs_mount_state *ms, uint64_t first, uint32_t count, void *buffer);
static int read_metadata_sectors(struct mount *mountp, uint64_t first, uint32_t count, void *buffer);
static int read_block(struct mount *mountp, uint64_t fragment, void *buffer);
static int write_block(struct mount *mountp, uint64_t fragment, const void *buffer);
static size_t content_run_bytes(struct inode *inode, uint64_t logical, uint64_t first, size_t remaining, int writing, int *mapping_error, struct ufs_bmap_memo *memo);
static int bmap_memo(struct inode *inode, uint64_t logical, uint64_t *result, struct ufs_bmap_memo *memo);
static int indirect_entry_memo(struct mount *mountp, uint64_t fragment, uint32_t index, uint64_t *result, struct ufs_bmap_memo *memo, unsigned level);
static int read_content_block(struct mount *mountp, uint64_t fragment, void *buffer, uint32_t *map);
static int write_content_block(struct mount *mountp, uint64_t fragment, const void *buffer, uint64_t owner);
static int write_content_context(struct mount *mountp, uint64_t fragment, const void *buffer, const struct io_context *context, uint64_t owner);
static int write_content_pages(struct mount *mountp, uint64_t fragment, const uint8_t *block, size_t within, size_t amount, const struct io_context *context, uint64_t owner);
static int bit_test(const uint8_t *map, uint32_t bit);
static int cg_block_free(const uint8_t *map, uint32_t fragment, uint32_t frag);
static uint32_t cg_free_blocks(const struct ufs_super *super, const uint8_t *map, uint32_t start, uint32_t end, uint32_t want, uint32_t *found);
static uint32_t cg_search_start(const struct ufs_mount_state *ms, uint32_t cg, uint32_t base, uint32_t end);
static void bit_set(uint8_t *map, uint32_t bit);
static void bit_clear(uint8_t *map, uint32_t bit);
static uint64_t cgstart(const struct ufs_super *super, uint32_t cg);
static uint32_t cg_ndblk(const struct ufs_super *super, uint32_t cg);
static void cg_search_range(const struct ufs_super *super, uint64_t fragment, uint32_t *first, uint32_t *end);
static int load_cg_image(struct mount *mountp, uint32_t cg, uint64_t fragment);
static int cg_header_check(struct ufs_mount_state *ms, uint32_t cg, uint32_t ndblk);
static int load_cg_locked(struct mount *mountp, uint32_t cg);
static int valid_inode_fragment(const struct ufs_super *super, uint64_t fragment);
static int prepare_super_summaries(struct mount *mountp, uint8_t *buffer);
static int write_super_summaries(struct mount *mountp);
static int write_cg(struct mount *mountp);
static int write_cg_rollback(struct mount *mountp, int original_error);
static int adjust_directory_count(struct mount *mountp, uint32_t ino, int delta);
static uint64_t quota_now(void);
static int zero_new_block(struct mount *mountp, struct ufs_mount_state *ms, uint64_t fragment);
static int zero_block(struct mount *mountp, struct ufs_mount_state *ms, uint64_t fragment);
static int zeroes_go_through(struct mount *mountp, const struct ufs_mount_state *ms);
static void zeroes_give_up(struct mount *mountp, struct ufs_mount_state *ms, uint64_t fragment);
static void sectors_give_up(struct mount *mountp, uint64_t sector, uint32_t count);
static int block_unwritable(const struct ufs_mount_state *ms, uint64_t fragment);
static void block_unwritable_add(struct ufs_mount_state *ms, uint64_t fragment);
static int allocate_block_compat(struct mount *mountp, uid_t uid, gid_t gid, uint64_t *result);
static void allocation_begin(struct ufs_allocation *context, struct mount *mountp, uid_t uid, gid_t gid);
static int allocation_allocate(struct ufs_allocation *context, uint64_t *result);
static void allocation_commit(struct ufs_allocation *context);
static void allocation_abort(struct ufs_allocation *context);
static int allocate_block(struct mount *mountp, uid_t uid, gid_t gid, uint64_t *result);
static int allocate_indirect_block(struct inode *inode, uint64_t *result);
static int fragment_in_volume(const struct ufs_super *super, uint64_t fragment);
static int free_block(struct mount *mountp, uint64_t fragment, uid_t uid, gid_t gid);
static int free_block_probe(struct mount *mountp);
static int allocate_inode_number(struct mount *mountp, uid_t uid, gid_t gid, uint32_t *number);
static int free_inode_number(struct mount *mountp, uint32_t number, uid_t uid, gid_t gid);
static int release_inode_number(struct mount *mountp, uint32_t number, uid_t uid, gid_t gid, int credit);
static int indirect_entry(struct mount *mountp, uint64_t fragment, uint32_t index, uint64_t *result);
static int bmap(struct inode *inode, uint64_t logical, uint64_t *result);
static int ufs_backing_block(struct mount *mountp, uint64_t fragment);
static int ufs_backing_map(struct inode *inode, uint64_t logical, uint64_t *result);
static int ufs_file_extents(struct file *file, file_extent_cb callback, void *context);
static int ufs_backing_identity(struct inode *inode, struct disk **disk, uint64_t *object);
static int ufs_backing_lock(struct file *file, struct ufs_mount_state **result);
static int ufs_metadata_tree(struct mount *mountp, uint64_t fragment, unsigned depth, uint64_t blocks, file_metadata_extent_cb callback, void *context);
static int ufs_file_metadata_extents(struct file *file, file_metadata_extent_cb callback, void *context);
static int bmap_ensure(struct inode *inode, uint64_t logical, uint64_t *result);
static int pread_edge(struct inode *inode, uint64_t fragment, size_t within, size_t wanted, uint8_t *buffer, size_t *amount);
static ssize_t pread_inode(struct inode *inode, void *buffer, size_t length, off_t offset);
static ssize_t pread_inode_memo(struct inode *inode, void *buffer, size_t length, off_t offset, struct ufs_bmap_memo *memo);
static void read_ahead(struct inode *inode, uint64_t offset, size_t length);
static int ufs_data_map(struct inode *inode, off_t offset, uint64_t length, unsigned how, const struct io_context *context, struct inode_data_extent *extent);
static void ufs_data_written(struct inode *inode, const struct inode_data_extent *extent, int error);
static void page_io_start(struct mount *mountp, struct ufs_mount_state *ms);
static void metadata_images_init(struct ufs_metadata_images *images, struct mount *mountp, uint8_t *memory, size_t bytes);
static int metadata_image_get(struct ufs_metadata_images *images, uint64_t fragment, uint8_t **result);
static int metadata_image_inode(struct ufs_metadata_images *images, struct inode *prepared);
static int metadata_group_commit(struct mount *mountp, const struct ufs_journal_extent *extents, unsigned count, const struct io_context *context, struct ufs_transaction_outcome *outcome);
static int allocation_missing_path(struct ufs_allocation_run *run, const struct ufs_super *super, uint64_t logical, unsigned depth);
static int allocation_group_commit(struct inode *inode, struct ufs_allocation_run *run, const struct io_context *context);
static int allocation_run_leaf(struct inode *inode, uint64_t logical, unsigned *count, struct ufs_allocation_run *run);
static int allocation_run_reserve(struct inode *inode, struct ufs_allocation_run *run);
static int allocation_run_abort(struct inode *inode, struct ufs_allocation_run *run);
static void allocation_run_release(struct ufs_allocation_run *run, int retained);
static ssize_t allocation_write_run(struct inode *inode, const void *buffer, size_t length, uint64_t logical, const struct io_context *context);
static int xattr_release_location(const struct ufs_super *super, uint64_t child, uint32_t *group, uint32_t *local);
static int xattr_existing_locked(struct inode *inode, struct ufs_inode_metadata_images *group, unsigned count, const uint8_t *area, size_t length);
static int xattr_existing_group(struct inode *inode, const uint8_t *area, size_t length, int *handled);
static int xattr_release_group(struct inode *inode, int *handled);
static int initial_block_candidate(struct inode *inode, struct ufs_initial_allocation *group);
static int initial_block_locked(struct inode *inode, enum ufs_initial_block_kind kind, const uint8_t *area, size_t length, struct ufs_initial_allocation *group);
static int initial_block_group(struct inode *inode, enum ufs_initial_block_kind kind, const uint8_t *area, size_t length, int *handled);
static int directory_backing_group(struct inode *inode, int *handled);
static int xattr_allocate_group(struct inode *inode, const uint8_t *area, size_t length, int *handled);
static uint64_t indirect_span(const struct ufs_super *super, unsigned depth);
static int release_group_locked(struct inode *inode, uint64_t parent, unsigned index, uint64_t child, struct ufs_release_group *group);
static int release_group(struct inode *inode, uint64_t parent, unsigned index, uint64_t child, int *handled);
static int detach_inode_block(struct inode *inode, uint64_t *pointer, int soft_fail);
static void truncate_walk_note(struct ufs_truncate_walk *walk, uint64_t logical);
static int truncate_new_block(const struct ufs_mount_state *ms, uint64_t fragment);
static int truncate_new_group(const struct ufs_mount_state *ms, uint64_t fragment);
static int truncate_walk_take(struct ufs_truncate_walk *walk, unsigned depth);
static int truncate_release_entry(struct ufs_truncate_walk *walk, uint64_t root, uint8_t *block, unsigned index, uint64_t child);
static int truncate_release_journaled(struct ufs_truncate_walk *walk, uint64_t root, uint8_t *block, unsigned index, uint64_t child);
static int truncate_walk(struct ufs_truncate_walk *walk, uint64_t root, unsigned depth, uint64_t base, int *empty);
static int truncate_clear_tail(struct inode *inode, off_t length, uint8_t *block, int *clear);
static uint32_t truncate_tail_start(uint32_t bsize, uint32_t keep);
static int truncate_tail_zero(uint8_t *block, uint32_t bsize, uint32_t start, uint32_t keep, uint32_t map);
static int truncate_tail_cached(struct inode *inode, uint64_t fragment, uint8_t *block, uint32_t keep, uint32_t start);
static int truncate_commit_size(struct inode *inode, off_t size, uint8_t *block, int *settled, int *clear);
static int truncate_step(struct inode *inode, off_t size, uint8_t *staging, struct ufs_j3_op *op, int soft_fail, int probe, uint64_t *freed, int *done);
static int ufs_truncate_driver(struct inode *inode, off_t size, struct ufs_truncate_run *run);
static void truncate_note_failure(struct inode *inode, int same_size, int settled, int error);
static int j3_tail_give(struct inode *inode);
static int j3_tail_persist(struct ufs_mount_state *ms);
static void past_end_set(struct inode *inode, int blocks, int bytes);
static int past_end_settle(struct inode *inode);
static int past_end_found(struct mount *mountp, const uint64_t *direct, const uint64_t *indirect, uint64_t keep, uint8_t *block, int *present);
static int reclaim_retire(struct inode *inode);
static int truncate_tail_direct(struct mount *mountp, uint64_t fragment, uint8_t *block, uint32_t keep, uint32_t map, int *done);
static int ufs_truncate(struct inode *inode, off_t size);
static enum inode_type mode_type(uint16_t mode);
static int decode_inode_raw(struct inode *inode, const uint8_t *raw, uint32_t number, int orphan);
static int load_inode_locked(struct mount *mountp, uint32_t number, struct inode **result);
static int load_inode(struct mount *mountp, uint32_t number, struct inode **result);
static int load_inode_admitted(struct mount *mountp, uint32_t number, struct inode **result);
static void namespace_enter(struct ufs_mount_state *ms);
static void namespace_leave(struct ufs_mount_state *ms);
static void namespace_share(struct ufs_mount_state *ms);
static void namespace_unshare(struct ufs_mount_state *ms);
static int next_dirent(struct inode *directory, off_t *cursor, uint32_t *number, uint8_t *type, char name[NAME_MAX + 1U], struct file_readdir_window *window);
static ssize_t dirent_bytes(struct inode *directory, off_t cursor, size_t wanted, struct file_readdir_window *window, uint8_t *local, const uint8_t **bytes);
static uint16_t dir_minimum(uint8_t length);
static uint8_t dir_type(enum inode_type type);
static int restore_directory_block(struct inode *directory, uint64_t fragment, const uint8_t *original, int original_error);
static int dir_check_size(struct inode *directory);
static uint32_t dir_block_count(struct inode *directory);
static int dir_block_fragment(struct inode *directory, uint32_t index, uint64_t *fragment);
static int dir_grow_mapped(struct inode *directory, uint32_t index, uint64_t *fragment);
static uint32_t dir_block_length(struct inode *directory, uint32_t index);
static int dir_check_record(const struct ufs_mount_state *ms, const uint8_t *block, uint32_t length, uint32_t pos);
static int dir_find_in_block(const struct ufs_mount_state *ms, const uint8_t *block, uint32_t length, const struct componentname *name, uint32_t *offset, uint32_t *previous, uint32_t *number);
static int dir_find_record(struct inode *directory, const struct componentname *name, uint8_t *block, uint32_t *index, uint32_t *offset, uint32_t *previous, uint32_t *number);
static int dir_find_slack(const struct ufs_mount_state *ms, const uint8_t *block, uint32_t length, uint16_t need, uint32_t *offset);
static void dir_put_record(const struct ufs_mount_state *ms, uint8_t *block, uint32_t at, uint32_t number, uint16_t reclen, uint8_t type, const struct componentname *name);
static int dir_add(struct inode *directory, const struct componentname *name, uint32_t number, uint8_t type);
static int dir_add_place(struct inode *directory, const struct componentname *name, uint32_t number, uint8_t type, uint8_t *block, uint8_t *original, struct dir_addition *change);
static int dir_add_finish(struct inode *directory, const struct dir_addition *change, const uint8_t *original, int error);
static int directory_next_block(struct inode *inode, uint32_t *slot);
static int directory_insert_block(struct inode *directory, const struct componentname *name, uint8_t *scratch, uint32_t *index, int *grow);
static int directory_insert_prepare(struct inode *directory, const struct componentname *name, uint32_t *index);
static int rename_blocks_prepare(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, struct inode *target, struct ufs_rename_group *group);
static int dir_remove(struct inode *directory, const struct componentname *name, uint32_t *number);
static int dir_replace(struct inode *directory, const struct componentname *name, uint32_t number, uint8_t type, uint32_t *old_number, uint8_t *old_type);
static int name_is_dot(const struct componentname *name);
static void detach_new_socket_special(struct inode *inode);
static int discard_new_inode(struct inode *inode, int directory_counted);
static int discard_new_inode_after_error(struct inode *inode, int directory_counted, int original_error);
static int reserve_inode_locked(struct inode *inode, const struct inode_creation_request *request, struct ufs_inode_reservation *group);
static int reserve_inode_group(struct inode *inode, const struct inode_creation_request *request);
static int new_inode(struct inode *directory, const struct inode_creation_request *request, nlink_t links, struct inode **result);
static int ufs_lookup_locked(struct inode *directory, const struct componentname *component, struct inode **result);
static int ufs_lookup_scan(struct inode *directory, const struct componentname *component, struct inode **result, int shared);
static int remove_group_locked(struct inode *directory, const struct componentname *name, struct inode *target, struct ufs_remove_group *group);
static int remove_group(struct inode *directory, const struct componentname *name, struct inode *target, int *handled);
static int directory_image_insert(struct inode *directory, const struct componentname *name, struct inode *target, uint8_t *block, uint32_t index);
static int link_group_locked(struct inode *directory, const struct componentname *name, struct inode *target, struct ufs_link_group *group, uint32_t index);
static int link_group(struct inode *directory, const struct componentname *name, struct inode *target, int *handled);
static int directory_image_change(struct inode *directory, uint8_t *block, uint32_t index, const struct componentname *name, uint32_t expected, uint32_t replacement, uint8_t type);
static int rename_group_locked(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, struct inode *source, struct inode *target, struct ufs_rename_group *group);
static int rename_group(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, struct inode *source, struct inode *target, int *handled);
static int creation_group_locked(struct inode *directory, const struct componentname *name, struct inode *target, struct ufs_link_group *group, uint32_t index);
static int creation_group(struct inode *directory, const struct componentname *name, struct inode *target, struct ufs_transaction_outcome *outcome);
static int creation_publish(struct inode *directory, const struct componentname *name, struct inode *target, struct inode **result);
static int ufs_create(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_create_retry(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_mkdir_retry(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_mknod_retry(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_symlink_retry(struct inode *directory, const struct componentname *name, const char *target, const struct inode_creation_request *request, struct inode **result);
static int ufs_link_retry(struct inode *directory, const struct componentname *name, struct inode *target);
static int ufs_rename_retry(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, unsigned flags);
static int ufs_setxattr_retry(struct inode *inode, const char *name, const void *value, size_t size, unsigned flags);
static int ufs_mkdir(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_mknod(struct inode *directory, const struct componentname *name, const struct inode_creation_request *request, struct inode **result);
static int ufs_unlink(struct inode *directory, const struct componentname *name);
static int directory_empty(struct inode *directory);
static int ufs_rmdir(struct inode *directory, const struct componentname *name);
static int ufs_rename(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, unsigned flags);
static int ufs_link(struct inode *directory, const struct componentname *name, struct inode *target);
static int ufs_symlink(struct inode *directory, const struct componentname *name, const char *target, const struct inode_creation_request *request, struct inode **result);
static ssize_t ufs_read(struct file *file, void *buffer, size_t length);
static ssize_t ufs_pread(struct file *file, void *buffer, size_t length, off_t offset);
static ssize_t ufs_write(struct file *file, const void *buffer, size_t length);
static ssize_t ufs_pwrite(struct file *file, const void *buffer, size_t length, off_t offset);
static int ufs_readdir(struct file *file, struct dirent *entry, int *eof);
static ssize_t ufs_readlink(struct inode *inode, char *buffer, size_t length);
static size_t extattr_align(size_t value);
static int extattr_name(const char *name, uint8_t *name_space, const char **stored, size_t *stored_length);
static int extattr_load(struct inode *inode, uint8_t **result, size_t *length);
static int extattr_find(struct inode *inode, const uint8_t *area, size_t area_length, uint8_t name_space, const char *name, size_t name_length, size_t *at, size_t *record_length, size_t *content_at, size_t *content_length);
static int extattr_publish(struct inode *inode, const uint8_t *area, size_t length);
static ssize_t ufs_listxattr(struct inode *inode, char *list, size_t size);
static int ufs_removexattr(struct inode *inode, const char *name);
static int ufs_getattr(struct inode *inode, struct stat *status);
static int valid_disk_time(time_t seconds, long nanoseconds);
static int ufs_setattr(struct inode *inode, const struct stat *status, unsigned mask);
static int ufs_inode_sync(struct inode *inode);
static void ufs_touched(struct inode *inode);
static int retire_inode_locked(struct inode *inode, struct ufs_release_group *group);
static int retire_inode_group(struct inode *inode, int *handled);
static void ufs_reclaim(struct inode *inode);
static int ufs_file_sync(struct file *file);
static int file_writeback_locked(struct inode *inode);
static int sync_tree(struct ufs_sync_run *run, uint64_t fragment, unsigned depth, uint64_t blocks, uint8_t *sectors);
static int sync_run_add(struct ufs_sync_run *run, uint64_t fragment);
static int sync_run_write(struct ufs_sync_run *run);
static int ufs_alloc_inode(struct mount *mountp, struct inode **result);
static void ufs_free_inode(struct inode *inode);
static int ufs_read_super(struct disk *disk, struct ufs_super *super);
static char ufs_identity_hex(unsigned value);
static void ufs_identity_hex32(char output[8], uint32_t value);
static void ufs_identity_label(char *output, size_t capacity, const uint8_t *input, size_t length);
static int ufs_write_clean(struct mount *mountp, uint8_t clean);
static int order_barrier(struct mount *mountp);
static int write_cached_start(struct mount *mountp, struct ufs_mount_state *ms, struct inode *root);
static int write_cached_without_journal(struct mount *mountp, struct ufs_mount_state *ms, int reason);
static int write_cached_intended(const struct mount *mountp, const struct ufs_mount_state *ms);
static uint64_t j3_sector(const struct ufs_j3 *j3, uint64_t file_sector, uint32_t *run);
static int j3_io(struct mount *mountp, const struct ufs_j3 *j3, uint64_t file_sector, uint32_t count, void *buffer, int write);
static int j3_writeback(struct mount *mountp, const struct ufs_j3 *j3, uint64_t file_sector, uint32_t count);
static int j3_durable(struct mount *mountp);
static unsigned j3_hash(uint64_t key, unsigned size);
static void j3_range_add(struct ufs_j3 *j3, uint64_t lba, uint32_t count, uint32_t hold);
static int j3_range_present(const struct ufs_j3 *j3, uint64_t lba, uint32_t count, uint32_t hold);
static int j3_freed_test(const uint64_t *set, unsigned slots, uint64_t fragment);
static int j3_writable(struct ufs_mount_state *ms);
static void j3_gate_wake_all(struct ufs_mount_state *ms);
static void j3_wake_head(struct ufs_j3 *j3);
static void j3_gate_sleep(struct ufs_j3 *j3, struct wait_queue *queue, uint64_t deadline);
static int j3_begin_shortage(struct ufs_j3 *j3, unsigned flags, const struct ufs_j3_op *op, uint64_t start, uint64_t slept);
static int j3_begin_sleep(struct ufs_j3 *j3, struct wait_queue *queue, uint64_t deadline, unsigned flags, const struct ufs_j3_op *op, uint64_t start, uint64_t *slept);
static struct ufs_j3_op *j3_op_find(struct ufs_j3 *j3);
static void j3_used(const struct ufs_j3 *j3, struct ufs_j3_budget *used);
static void j3_waiter_join(struct ufs_j3 *j3, struct ufs_j3_waiter *waiter);
static void j3_waiter_leave(struct ufs_j3 *j3, struct ufs_j3_waiter *waiter);
static void j3_op_admit(struct ufs_j3 *j3, enum ufs_j3_op_kind kind, struct ufs_j3_op *op, struct thread *thread);
static void j3_admit_waiters(struct ufs_mount_state *ms);
static int j3_op_begin_flags(struct ufs_mount_state *ms, struct mount *mountp, enum ufs_j3_op_kind kind, unsigned flags, struct ufs_j3_op *op);
static int j3_op_begin(struct ufs_mount_state *ms, struct mount *mountp, enum ufs_j3_op_kind kind, struct ufs_j3_op *op);
static int j3_op_begin_relock(struct ufs_mount_state *ms, struct mount *mountp, enum ufs_j3_op_kind kind, unsigned flags, struct ufs_j3_op *op, struct inode *inode, int *relocked);
static void j3_op_end(struct ufs_mount_state *ms, struct ufs_j3_op *op);
static int j3_charge(struct ufs_j3 *j3, uint32_t sectors, uint32_t ranges, uint32_t freed, int content, int force);
static int j3_reseal_stopped(struct ufs_mount_state *ms, struct mount *mountp);
static int j3_commit(struct ufs_mount_state *ms, struct mount *mountp, enum ufs_j3_commit_how how);
static int j3_write_room(struct ufs_mount_state *ms, struct mount *mountp, uint64_t lba, uint32_t count, int hold, int content);
static void j3_worker_put(struct ufs_j3_worker *worker);
static void j3_reclaim_fill(struct ufs_j3_reclaim *entry, struct inode *inode);
static void j3_reclaim_owner(struct mount *mountp, struct ufs_inode_info *owner, const struct ufs_j3_reclaim *entry);
static void j3_reclaim_store(struct ufs_j3_reclaim *entry, const struct ufs_inode_info *owner);
static int j3_reclaim_one(struct ufs_mount_state *ms, struct mount *mountp, struct ufs_j3_worker *worker, struct ufs_j3_reclaim *entry);
static void j3_reclaim_main(void *argument);
static int j3_worker_start(struct ufs_mount_state *ms);
static int j3_reclaim_queue(struct ufs_mount_state *ms, struct inode *inode, struct ufs_j3_reclaim *entry);
static int j3_reclaim_reserve(struct ufs_mount_state *ms, struct inode *inode);
static void j3_reclaim_unreserve(struct inode *inode);
static int j3_reclaim_shortage(struct ufs_j3 *j3, uint64_t start);
static int j3_reclaim_backpressure(struct ufs_mount_state *ms);
static int j3_reclaim_wait_empty(struct ufs_mount_state *ms);
static void j3_teardown(struct ufs_mount_state *ms);
static void j3_gate_close(struct ufs_mount_state *ms);
static int j3_discard(struct mount *mountp, struct ufs_mount_state *ms, int last);
static int j3_gate_shape(struct ufs_mount_state *ms, uint64_t sectors, unsigned freed_slots, struct ufs_j3_geometry *geometry, uint32_t *ranges, uint32_t *desc_sectors);
static void j3_disk_shape(struct mount *mountp, struct ufs_j3 *j3);
static int j3_reserve_memory(struct mount *mountp, struct ufs_mount_state *ms);
static void j3_release_memory(struct ufs_mount_state *ms);
static int j3_tables_alloc(struct ufs_mount_state *ms, uint32_t ranges, uint32_t desc_sectors);
static void j3_tables_free(struct ufs_j3 *j3);
static int j3_freed_alloc(struct ufs_j3 *j3, uint32_t groups);
static void j3_gate_setup(struct ufs_mount_state *ms);
static void j3_freed_add(struct ufs_mount_state *ms, uint64_t fragment);
static uint32_t j3_pending_in_group(struct ufs_mount_state *ms, uint32_t cg);
static int j3_block_pending(struct ufs_mount_state *ms, uint64_t fragment);
static int j3_group_held_back(struct ufs_mount_state *ms, uint32_t cg);
static int j3_retry_nospace(struct ufs_mount_state *ms, struct mount *mountp);
static int j3_content_freed(const struct ufs_mount_state *ms, uint64_t lba, uint32_t count);
static int j3_ordered_reserve(struct ufs_j3 *j3, unsigned slots, int pages);
static void j3_ordered_add_cached(struct ufs_mount_state *ms, uint64_t sector, uint64_t count);
static int j3_ordered_new_run(struct inode *inode, struct ufs_mount_state *ms, uint64_t logical, uint64_t first, size_t bytes, int cached);
static void j3_ordered_wait_zeroing(struct ufs_j3 *j3, uint64_t sector, uint64_t count);
static uint32_t j3_ordered_unwritten_map(const struct ufs_j3 *j3, uint64_t sector, uint64_t sectors);
static int ufs_ordered_pages_marked(const struct ufs_j3 *j3);
static uint32_t ufs_unwritten_map(struct ufs_mount_state *ms, uint64_t sector, uint64_t sectors);
static void ufs_unwritten_find(struct ufs_mount_state *ms, uint64_t sector, uint64_t sectors, uint64_t *skip, uint64_t *length);
static void j3_ordered_line_busy(struct mount *mountp, struct ufs_j3 *j3);
static void j3_ordered_settle_all(struct ufs_j3 *j3, uint64_t sector, uint64_t count);
static void j3_ordered_writeback_begin(struct ufs_j3 *j3, uint64_t sector, uint64_t count, struct inode_data_extent *extent);
static void j3_ordered_write(struct ufs_mount_state *ms, struct mount *mountp, int try_lock);
static int j3_ordered_seal_prepare(struct ufs_mount_state *ms, struct mount *mountp);
static void j3_zero_batch_finish(struct ufs_j3_zero_batch *batch);
static void j3_zero_batch_end(struct ufs_j3 *j3, struct ufs_j3_zero_batch *batch);
static int j3_zero_batch_start(struct mount *mountp, struct ufs_j3 *j3, struct ufs_j3_zero_batch *batch, uint64_t sector, uint32_t count);
static int j3_ordered_zero(struct mount *mountp, struct ufs_j3 *j3, uint64_t sector, uint32_t count);
static int j3_ordered_flush_run(struct mount *mountp, uint64_t sector, uint64_t count);
static void j3_ordered_release(struct ufs_j3 *j3);
static int j3_room(const struct ufs_j3 *j3, uint64_t lba, uint32_t count, int hold);
static uint32_t j3_record_sectors(const struct ufs_j3 *j3);
static void j3_writer_limits(const struct ufs_j3 *j3, struct ufs_j3_geometry *geometry);
static int j3_slot_write(struct mount *mountp, struct ufs_j3 *j3, uint64_t file_sector, uint32_t count, void *buffer);
static int j3_record_write(struct mount *mountp, struct ufs_j3 *j3, uint64_t base, uint8_t commit[SECTOR_SIZE]);
static int j3_commit_pending(const struct ufs_j3 *j3);
static int j3_write(struct ufs_mount_state *ms, struct mount *mountp, uint64_t lba, uint32_t count, const void *buffer, const struct io_context *context, enum ufs_write_kind kind);
static int j3_content_direct(struct disk *disk, uint64_t sector, uint32_t count, const void *buffer, const struct io_context *context);
static int j3_content_line(struct disk *disk, uint64_t sector, uint32_t count, const void *buffer, const struct io_context *context);
static int ufs_line_bounds(struct disk *disk, uint64_t sector, uint32_t *before, uint32_t *after);
static int ufs_read_line_beneath(struct mount *mountp, uint64_t sector, uint32_t count, void *buffer);
static int read_content_lines(struct mount *mountp, uint64_t fragment, void *buffer, uint32_t map);
static int indirect_sector_by_line(struct mount *mountp, uint64_t fragment, uint64_t lba, uint8_t *sector);
static int j3_geometry(struct ufs_j3 *j3);
static int j3_write_header(struct mount *mountp, struct ufs_j3 *j3);
static uint32_t j3_logged_ranges(const struct ufs_j3 *j3);
static int j3_copy_range(struct mount *mountp, struct ufs_j3 *j3, const struct ufs_j3_range *range, uint64_t cursor, uint32_t *sum);
static int j3_commit_payload(struct mount *mountp, struct ufs_j3 *j3, uint8_t *descriptor, uint32_t desc_sectors);
static int j3_commit_seal(struct mount *mountp, struct ufs_j3 *j3, uint8_t *descriptor, uint32_t desc_sectors, uint64_t sequence);
static void j3_flush_counts(struct disk *disk, uint64_t counts[3]);
static void j3_unpin_ranges(struct mount *mountp, const struct ufs_j3_range *ranges, unsigned count, uint64_t pin);
static int j3_home_direct(struct mount *mountp, struct ufs_j3 *j3, const struct ufs_j3_range *range, uint64_t cursor);
static int j3_close_transaction(struct ufs_mount_state *ms, struct mount *mountp, int *closed);
static void j3_header_mark(struct mount *mountp, struct ufs_j3 *j3);
static int j3_finish_commit(struct ufs_mount_state *ms, struct mount *mountp);
static int j3_error_passes(int error);
static void j3_commit_failed(struct mount *mountp, struct ufs_j3 *j3, const char *reason, int error);
static void j3_commit_went_through(struct mount *mountp, struct ufs_j3 *j3);
static void j3_commit_wait(struct ufs_j3 *j3);
static int j3_commit_now(struct ufs_mount_state *ms, struct mount *mountp);
static void j3_hook(void *argument);
static int j3_super_read(struct mount *mountp, uint8_t sector[SECTOR_SIZE]);
static int j3_locator_parse(const uint8_t sector[SECTOR_SIZE], uint64_t *fragment, uint64_t *nonce);
static int j3_request_parse(const uint8_t sector[SECTOR_SIZE], uint32_t *mib);
static int j3_header_check(const uint8_t *header, uint64_t nonce, uint32_t block_sectors, uint32_t block_bytes, uint32_t *count);
static int j3_extents_read(struct mount *mountp, struct ufs_j3 *j3, const uint8_t *header, uint32_t count, uint64_t *total);
static int j3_load(struct mount *mountp, struct ufs_mount_state *ms, uint64_t fragment, uint64_t nonce);
static uint64_t j3_slot_sequence(struct mount *mountp, struct ufs_j3 *j3, unsigned slot, uint32_t *desc_sectors, uint32_t *desc_sum);
static int j3_descriptor_check(const struct ufs_j3 *j3, const uint8_t *descriptor, uint32_t desc_sectors, uint64_t sequence, uint32_t desc_sum, uint32_t *entries);
static int j3_payload_sum(struct mount *mountp, struct ufs_j3 *j3, uint64_t cursor, uint32_t count, uint8_t *payload, uint32_t *sum);
static int j3_payload_home(struct mount *mountp, struct ufs_j3 *j3, uint64_t cursor, uint64_t lba, uint32_t count, uint8_t *payload);
static int j3_payload_apply(struct mount *mountp, struct ufs_j3 *j3, const uint8_t *descriptor, uint32_t entries, uint64_t first, uint8_t *payload);
static int j3_replay_slot(struct mount *mountp, struct ufs_j3 *j3, unsigned slot, uint64_t sequence, uint32_t desc_sectors, uint32_t desc_sum);
static int j3_replay_sealed(struct mount *mountp, struct ufs_j3 *j3, unsigned slot, uint64_t sequence, uint32_t desc_sectors, uint32_t desc_sum);
static int j3_replay(struct mount *mountp, struct ufs_mount_state *ms);
static int j3_wanted_sectors(struct mount *mountp, struct ufs_mount_state *ms, uint64_t extra_blocks, uint64_t *target, uint64_t *sectors);
static int j3_locator_write(struct mount *mountp, struct ufs_j3 *j3);
static unsigned mountp_disk_cached(struct mount *mountp);
static int j3_file_open(struct ufs_mount_state *ms, struct inode *root, struct inode **inode);
static int j3_file_matches(struct ufs_mount_state *ms, struct inode *root, int *matches);
static int j3_locator_erase(struct mount *mountp);
static int j3_file_fill(struct ufs_mount_state *ms, struct inode *inode, uint64_t blocks, struct ufs_j3_extent *extents, unsigned capacity, unsigned *count);
static int j3_allocate(struct ufs_mount_state *ms, struct inode *root, uint64_t sectors, int *held);
static int j3_probe(struct mount *mountp, struct ufs_j3 *j3);
static int j3_make(struct mount *mountp, struct ufs_mount_state *ms, struct inode *root, uint64_t sectors);
static int j3_size_fits(struct ufs_mount_state *ms, uint64_t sectors);
static int j3_plan(struct mount *mountp, struct ufs_mount_state *ms, struct inode *root, uint64_t extra_blocks, struct ufs_j3_plan *plan);
static int j3_open(struct mount *mountp, struct ufs_mount_state *ms, struct inode *root, int *permanent);
static int j3_record_applied(struct mount *mountp, struct ufs_mount_state *ms, uint64_t *sequence);
static int j3_close(struct mount *mountp, struct ufs_mount_state *ms, int commit);
static int j3_hidden(const struct inode *directory, const struct componentname *component);
static int ufs_probe(struct disk *disk);
static int ufs_quota_rebuild(struct mount *mountp);
static int ufs_quota_load(struct mount *mountp, struct inode *root, int *configured);
static int snapshot_disk_submit(struct disk *disk, struct bio *bio);
static int snapshot_disk_publish(struct ufs_mount_state *ms);
static int snapshot_disk_remove(struct ufs_mount_state *ms);
static void ufs_state_free(struct ufs_mount_state *ms);
static int ufs_quota_persist(struct mount *mountp);
static int orphan_recover_one(struct mount *mountp, uint32_t number, const uint8_t *raw, struct ufs_inode_info *owner);
static int orphan_scan_locked(struct mount *mountp, struct ufs_orphan_scan *scan);
static void orphan_tail_check(struct mount *mountp, struct ufs_orphan_scan *scan, uint32_t number, const uint8_t *raw);
static uint64_t orphan_tail_full(const struct ufs_super *super, uint64_t keep, uint32_t extattr_size);
static void j3_tail_collect(struct mount *mountp, struct ufs_mount_state *ms);
static void j3_tail_drop_all(struct ufs_mount_state *ms);
static void j3_tail_work(struct ufs_mount_state *ms, unsigned *next, unsigned *stuck);
static enum ufs_tail_result j3_tail_step(struct inode *inode, uint64_t *freed, int *error);
static int orphan_recover(struct mount *mountp);
static void orphan_note_device_error(struct ufs_mount_state *ms, int error);
static int orphan_lenient_allowed(const struct ufs_mount_state *ms);
static int ufs_write_check_needed(struct mount *mountp);
static int orphan_release_untyped(struct mount *mountp, uint32_t number, const uint8_t *raw);
static int orphan_keep(struct mount *mountp, uint32_t number, int error);
static int orphan_recount_directories(struct mount *mountp, uint32_t cg, uint32_t counted);
static int orphan_block_free(struct mount *mountp, uint64_t fragment, int *is_free);
static int orphan_check_tree(struct mount *mountp, uint32_t number, uint64_t fragment, unsigned depth);
static int orphan_check_blocks(struct mount *mountp, struct inode *inode);
static int orphan_claim_mark(struct mount *mountp, uint64_t fragment, int *overlaps);
static int orphan_claim_tree(struct mount *mountp, uint64_t fragment, unsigned depth, int claim, int *names_free, int *overlaps);
static int orphan_claim_blocks(struct mount *mountp, struct inode *inode, int claim, int *names_free, int *overlaps);
static int orphan_list_one(struct mount *mountp, struct inode *inode, int *listed);
static int orphan_list_reclaim(struct mount *mountp, struct ufs_inode_info *owner, struct ufs_j3_reclaim *entry);
static int orphan_list_reclaim_all(struct mount *mountp, struct ufs_inode_info *owner);
static int orphan_list_settle(struct mount *mountp, struct ufs_inode_info *owner);
static int orphan_list_inline(struct mount *mountp);
static void orphan_list_free(struct ufs_mount_state *ms);
static void orphan_list_queue(struct ufs_mount_state *ms);
static int ufs_mount_impl(struct mount *mountp);
static int ufs_mount_steps(struct mount *mountp, const char **step);
static void mount_restore_clean(struct mount *mountp);
static int ufs_statvfs(struct mount *mountp, struct statvfs *result);
static int ufs_quotactl(struct mount *mountp, struct quota_control *request);
static int ufs_snapshotctl(struct mount *mountp, struct snapshot_control *request);
static int ufs_prepare_unmount(struct mount *mountp);
static int ufs_prepare_unmount_revoked(struct mount *mountp);
static void ufs_commit_unmount_revoked(struct mount *mountp);
static void ufs_unmount(struct mount *mountp);
static uint32_t checksum(const void *buffer, size_t length);
static void put32(uint8_t *p, uint32_t v);
static void put64(uint8_t *p, uint64_t v);
static uint32_t get32(const uint8_t *p);
static uint64_t get64(const uint8_t *p);
static int clear_record(struct ufs_journal *journal, uint64_t sector);
static uint32_t group_checksum(uint8_t *descriptor);
static int journal_finish(struct ufs_journal *journal);
static int group_validate(struct ufs_journal *journal, uint8_t *descriptor);
static int journal_replay(struct ufs_journal *journal, uint64_t expected_sequence, uint32_t expected_digest, int apply, uint8_t *view);
static void journal_close_views(struct ufs_journal *journal);
static int journal_view_transfer(const struct ufs_journal_view *view, uint64_t first, uint32_t count, void *buffer, int copy);
static void snapshot_put32(uint8_t *p, uint32_t v);
static void snapshot_put64(uint8_t *p, uint64_t v);
static uint32_t snapshot_get32(const uint8_t *p);
static uint64_t snapshot_get64(const uint8_t *p);
static uint32_t digest(const void *buffer, size_t length);
static size_t hash_sector(uint64_t sector, size_t count);
static struct ufs_snapshot_entry *map_find(struct ufs_snapshot *snapshot, uint64_t sector, int insert);
static void map_clear(struct ufs_snapshot *snapshot);
static int snapshot_give_up(struct ufs_snapshot *snapshot);
static int write_control(struct ufs_snapshot *snapshot, unsigned active, uint32_t next);
static int power2(uint32_t value);

/*
 * UFS
 */

static const struct inode_ops ufs_inode_ops = {
	.lookup = ufs_lookup,
	.create = ufs_create_retry,
	.mkdir = ufs_mkdir_retry,
	.mknod = ufs_mknod_retry,
	.unlink = ufs_unlink,
	.rmdir = ufs_rmdir,
	.rename = ufs_rename_retry,
	.link = ufs_link_retry,
	.symlink = ufs_symlink_retry,
	.readlink = ufs_readlink,
	.getattr = ufs_getattr,
	.setattr = ufs_setattr,
	.truncate = ufs_truncate,
	.sync = ufs_inode_sync,
	.touched = ufs_touched,
	.getxattr = ufs_getxattr,
	.setxattr = ufs_setxattr_retry,
	.listxattr = ufs_listxattr,
	.removexattr = ufs_removexattr,
	.reclaim = ufs_reclaim,
	.data_map = ufs_data_map,
	.data_written = ufs_data_written
};

static const struct file_ops ufs_regular_ops = {
	.read = ufs_read,
	.write = ufs_write,
	.pread = ufs_pread,
	.pwrite = ufs_pwrite,
	.pwrite_internal =
	ufs_pwrite_context,
	.fsync = ufs_file_sync};

static const struct file_ops ufs_directory_ops = {
	.readdir = ufs_readdir,
	.fsync = ufs_file_sync
};

static const struct disk_ops snapshot_disk_ops = {
	.submit = snapshot_disk_submit
};

const struct filesystem_type ufs_filesystem_type = {
	.file_backing_identity = ufs_backing_identity,
	.file_extents = ufs_file_extents,
	.file_metadata_extents = ufs_file_metadata_extents,
	.writeback_range = ufs_writeback_range,
	.writeback_default = ufs_writeback_default,
	.fs_name = "ufs",
	.probe = ufs_probe,
	.identify = ufs_identify,
	.mount = ufs_mount_impl,
	.sync = ufs_sync,
	.stop = stop_writing,
	.stopped = ufs_stopped,
	.statvfs = ufs_statvfs,
	.quotactl = ufs_quotactl,
	.snapshotctl = ufs_snapshotctl,
	.prepare_unmount = ufs_prepare_unmount,
	.prepare_unmount_revoked = ufs_prepare_unmount_revoked,
	.commit_unmount_revoked = ufs_commit_unmount_revoked,
	.unmount = ufs_unmount,
	.alloc_inode = ufs_alloc_inode,
	.free_inode = ufs_free_inode,
};

/*
 * Initializes the bounded multi-target journal using checked volume geometry.
 */
int
ufs_journal_init(
	struct ufs_journal *journal,
	const struct ufs_journal_io *io,
	uint64_t first,
	uint32_t count,
	uint64_t home_sectors)
{
	/* A call that names no journal has nothing to initialize. */
	if (journal == NULL)
		return EINVAL;	/* Failed. */

	/* The journal reaches its sectors only through the given interface. */
	if (io == NULL || io->read == NULL || io->write == NULL ||
	    io->flush == NULL)
		return EINVAL;	/* Failed. */

	/* A descriptor, a payload and a commit are the least it holds. */
	if (count < 3U)
		return EINVAL;	/* Failed. */

	/* A journal whose last sector would wrap has no end to write to. */
	if (first > UINT64_MAX - count)
		return EINVAL;	/* Failed. */

	/* A volume with no home sectors gives the journal nothing to serve. */
	if (home_sectors == 0)
		return EINVAL;	/* Failed. */

	/* And the journal has to sit past the home area, never inside it. */
	if (home_sectors >= first)
		return EINVAL;	/* Failed. */

	/* Records the geometry and the device this journal runs over. */
	kern_memset(journal, 0, sizeof(*journal));
	journal->io = *io;
	journal->first_sector = first;
	journal->sector_count = count;
	journal->next_sequence = 1;
	journal->home_sectors = home_sectors;
	journal->image_readers = IMAGE_READERS_CLOSED;

	/* Succeeded. */
	return 0;
}

/*
 * Binds owner-accounted redo storage before any transaction is admitted.
 */
int
ufs_journal_bind_image(
	struct ufs_journal *journal,
	void *image,
	size_t bytes)
{
	int busy;

	/*
	 * Rejects incomplete storage and live ownership without changing the
	 * binding.
	 */
	if (journal == NULL)
		return EINVAL;	/* Failed. */

	/* Unbinding names no image, so it may not name a size either. */
	if (image == NULL && bytes != 0)
		return EINVAL;	/* Failed. */

	/* An image too small to hold a whole group could not serve one. */
	if (image != NULL && bytes < UFS_JOURNAL_IMAGE_BYTES)
		return EINVAL;	/* Failed. */

	/* A slot that already holds a group cannot take an image. */
	if (journal->pending_sequence != 0)
		return EBUSY;

	journal_close_views(journal);

	/* Asks whether any reader still holds a view of the old image. */
	busy = ufs_journal_views_busy(journal);

	/* A reader still holding a view would see the image change. */
	if (busy)
		return EBUSY;

	journal->image = image;
	journal->image_valid = 0;

	/*
	 * Reports exclusive storage ready for the next publication or boot
	 * replay.
	 */
	return 0;
}

/*
 * Publishes durable redo without installing any home extent.
 */
int
ufs_journal_publishv(
	struct ufs_journal *journal,
	const struct ufs_journal_extent *extents,
	unsigned count)
{
	uint8_t descriptor[SECTOR_SIZE];
	uint8_t commit[SECTOR_SIZE];
	uint8_t *entry;
	uint64_t cursor;
	uint32_t total;
	uint32_t stamp;
	unsigned index;
	int busy;
	int error;

	/*
	 * Validates every extent and the complete footprint before modifying
	 * the slot.
	 */
	if (journal == NULL ||
	    extents == NULL ||
	    count == 0 ||
	    count > UFS_JOURNAL_EXTENTS) {
		/* Failed. */
		return EINVAL;
	}

	/* A poisoned journal may no longer be written to. */
	if (journal->poisoned)
		return EIO;

	/* A slot that already holds a group cannot take another. */
	if (journal->pending_sequence != 0)
		return EBUSY;

	/* Asks whether any reader still holds a view of the slot. */
	busy = ufs_journal_views_busy(journal);

	/* A reader still holding a view would see the slot change. */
	if (busy)
		return EBUSY;

	/* Refuses a sequence number the journal could not record. */
	if (journal->next_sequence == 0 || journal->next_sequence == UINT64_MAX)
		return EOVERFLOW;

	/* Builds the descriptor that names the group and its targets. */
	kern_memset(descriptor, 0, sizeof(descriptor));

	/* The magic word and version a reader identifies the group by. */
	put32(descriptor, DESC_MAGIC);
	put32(descriptor + 4, GROUP_VERSION);

	/* The sequence number this group is published under. */
	put64(descriptor + 8, journal->next_sequence);

	/* And how many targets follow it. */
	put32(descriptor + 16, count);

	total = 0;

	/* Refuses a target the caller did not fully describe. */
	for (index = 0; index < count; index++) {
		/* A target needs both a payload and somewhere to write it. */
		if (extents[index].payload == NULL ||
		    extents[index].sectors == 0 ||
		    extents[index].sectors >
		    UFS_JOURNAL_GROUP_SECTORS - total) {
			/* Failed. */
			return EINVAL;
		}

		entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
		put64(entry, extents[index].target);
		put32(entry + 8, extents[index].sectors);
		total += extents[index].sectors;
	}

	put32(descriptor + 20, total);
	put32(descriptor + 28, group_checksum(descriptor));

	/* Refuses a descriptor that does not hold together. */
	error = group_validate(journal, descriptor);
	if (error != 0)
		return EINVAL;

	/*
	 * Refuses a live slot instead of overwriting committed or unresolved
	 * ownership.
	 */
	error = journal->io.read(journal->io.context, journal->first_sector, 1,
				 commit);
	if (error != 0)
		return error;

	/* The first word of an unused commit record is zero. */
	stamp = get32(commit);

	/* A commit record that is not empty means the slot is still in use. */
	if (stamp != 0)
		return EBUSY;

	/*
	 * Binds each payload only after all addresses and lengths have passed
	 * validation.
	 */
	for (index = 0; index < count; index++) {
		entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
		put32(entry + 12,
		      checksum(extents[index].payload,
			       (size_t)extents[index].sectors * SECTOR_SIZE));
	}

	/* Seals the descriptor with a checksum over everything it names. */
	put32(descriptor + 28, group_checksum(descriptor));

	kern_memset(commit, 0, sizeof(commit));

	/* The magic word and version a reader identifies the commit by. */
	put32(commit, COMMIT_MAGIC);
	put32(commit + 4, GROUP_VERSION);

	/* The sequence number, which this publication now consumes. */
	put64(commit + 8, journal->next_sequence++);

	/* The descriptor checksum, which ties the commit to that one group. */
	put32(commit + 16, get32(descriptor + 28));

	/* And a checksum of the commit record itself. */
	put32(commit + 24, checksum(commit, 24));

	/*
	 * Retains uncertain ownership before the first write can reach media.
	 */
	journal->pending_sequence = get64(descriptor + 8);
	journal->pending_digest = get32(descriptor + 28);
	journal->pending_ready = 0;
	journal->image_valid = 0;

	/*
	 * Makes old commit evidence unreachable before publishing immutable
	 * redo bytes.
	 */
	error = clear_record(journal, journal->first_sector +
			     journal->sector_count - 1U);
	if (error == 0) {
		error = journal->io.write(journal->io.context,
					  journal->first_sector,
					  1,
					  descriptor);
	}

	cursor = journal->first_sector + 1U;

	/* Writes the payload of every target into the journal. */
	for (index = 0; error == 0 && index < count; index++) {
		error = journal->io.write(journal->io.context, cursor,
					  extents[index].sectors,
					  extents[index].payload);
		cursor += extents[index].sectors;
	}

	if (error == 0)
		error = journal->io.flush(journal->io.context);

	/* The payload has to reach the device before the commit does. */
	if (error == 0) {
		error = journal->io.write(journal->io.context,
					  journal->first_sector +
					  journal->sector_count - 1U,
					  1, commit);
	}

	if (error == 0)
		error = journal->io.flush(journal->io.context);

	/*
	 * Confirms this exact commit before exposing redo to metadata readers.
	 */
	if (error == 0) {
		error = journal_replay(journal,
				       journal->pending_sequence,
				       journal->pending_digest,
				       0,
				       NULL);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Publishes and checkpoints one group for synchronous callers.
 */
int
ufs_journal_commitv(
	struct ufs_journal *journal,
	const struct ufs_journal_extent *extents,
	unsigned count)
{
	uint64_t sequence;
	int replayed;
	int error;

	/*
	 * Never recover a different caller's already pending group as a side
	 * effect.
	 */
	if (journal != NULL && journal->pending_sequence != 0) {
		/* A poisoned journal will never let that group finish. */
		if (journal->poisoned)
			return EIO;	/* Failed. */

		/* Otherwise the caller may retry once the group commits. */
		return EBUSY;	/* Failed. */
	}

	/*
	 * Preserves the operation error when recovery only establishes a safe
	 * slot without the group.  A group the second try writes home succeeds
	 * even after a failed flush: with this journal every write of this
	 * volume's content and metadata goes through a group, and a group is
	 * flushed before the next begins, so the flush can only have lost this
	 * group's writes, which the second try writes and flushes again.
	 */
	error = ufs_journal_publishv(journal, extents, count);
	if (error == 0)
		error = ufs_journal_checkpoint(journal);
	if (error != 0 && journal != NULL && journal->pending_sequence != 0) {
		/* Tries to write out the group the slot still holds. */
		sequence = journal->pending_sequence;
		replayed = ufs_journal_replay(journal);

		/* A group this second try wrote home is committed, not failed. */
		if (replayed == 0 && journal->committed_sequence == sequence)
			error = 0;

		/* A slot that cannot be recovered may never be reused. */
		if (replayed != 0) {
			journal->poisoned = 1;
			journal_close_views(journal);
		}
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Installs a verified pending group while retaining its witness on failure.
 */
int
ufs_journal_checkpoint(
	struct ufs_journal *journal)
{
	int error;

	/*
	 * Requires recovery to resolve an interrupted publication before normal
	 * reuse.
	 */
	if (journal == NULL)
		return EINVAL;

	/* A slot with no group has nothing to check point. */
	if (journal->pending_sequence == 0)
		return 0;

	/* A group that is not ready yet must not be written out. */
	if (!journal->pending_ready)
		return EBUSY;

	/* A group already written only has its slot to retire. */
	if (journal->pending_clearing) {
		/* Retires the slot the group was published in. */
		error = journal_finish(journal);

		/* Failed. */
		return error;
	}

	/* Writes the group out and then retires its slot. */
	error = journal_replay(journal, journal->pending_sequence,
			       journal->pending_digest, 1, NULL);

	/* Reports how the check point went. */
	return error;
}

/*
 * Resolves retained checkpoint work without hiding an initial device failure.
 */
int
ufs_journal_drain(
	struct ufs_journal *journal)
{
	int replayed;
	int error;

	/*
	 * A poisoned owner requires remount recovery, even if no slot is
	 * pending.
	 */
	if (journal == NULL)
		return EINVAL;

	/* A poisoned journal can no longer be drained. */
	if (journal->poisoned)
		return EIO;

	/* Writes out whatever the slot still holds. */
	error = ufs_journal_checkpoint(journal);
	if (error != 0 && journal->pending_sequence != 0) {
		/* Tries to write out the group the slot still holds. */
		replayed = ufs_journal_replay(journal);

		/* A slot that cannot be recovered may never be reused. */
		if (replayed != 0) {
			journal->poisoned = 1;
			journal_close_views(journal);
		}
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Uses the grouped durability protocol for a single extent.
 */
int
ufs_journal_commit(
	struct ufs_journal *journal,
	uint64_t target,
	const void *payload,
	uint32_t sectors)
{
	int error;
	struct ufs_journal_extent extent;

	/*
	 * Shares validation, ordering and recovery with multi-target callers.
	 */
	extent.target = target;
	extent.sectors = sectors;
	extent.payload = payload;

	/* One target is committed as a group of one. */
	error = ufs_journal_commitv(journal, &extent, 1);

	/* Reports how the commit went. */
	return error;
}

/*
 * Replays a committed group, validating every byte before touching homes.
 */
int
ufs_journal_replay(
	struct ufs_journal *journal)
{
	uint64_t sequence;
	uint32_t digest;
	int error;

	/*
	 * Boot recovery may discard incomplete redo without claiming a new
	 * commit.
	 */
	if (journal == NULL)
		return EINVAL;

	/* A group already written only has its slot to retire. */
	if (journal->pending_clearing) {
		/* Retires the slot the group was published in. */
		error = journal_finish(journal);

		/* Failed. */
		return error;
	}

	/* An unprepared group is replayed under no sequence of its own. */
	sequence = 0;
	digest = 0;
	if (journal->pending_ready) {
		sequence = journal->pending_sequence;
		digest = journal->pending_digest;
	}

	/* Writes the group out and then retires its slot. */
	error = journal_replay(journal, sequence, digest, 1, NULL);

	/* Reports how the replay went. */
	return error;
}

/*
 * Reads coherent home sectors through a verified pending redo group.
 */
int
ufs_journal_read(
	struct ufs_journal *journal,
	uint64_t first,
	uint32_t count,
	void *buffer)
{
	int bytes_read;
	uint8_t descriptor[SECTOR_SIZE];
	const uint8_t *entry;
	uint64_t cursor;
	uint64_t current;
	uint64_t source;
	uint64_t target;
	uint32_t sectors;
	uint32_t done;
	uint32_t run;
	unsigned index;
	int error;

	/* A call that names no journal or nowhere to read into. */
	if (journal == NULL || buffer == NULL)
		return EINVAL;	/* Failed. */

	/* A read of no sectors, or of more than a group can carry. */
	if (count == 0 || count > UFS_JOURNAL_GROUP_SECTORS)
		return EINVAL;	/* Failed. */

	/* A read starting past the home area has nothing to return. */
	if (first >= journal->home_sectors)
		return EINVAL;	/* Failed. */

	/* Nor may one that starts inside it run off the end. */
	if (count > journal->home_sectors - first)
		return EINVAL;	/* Failed. */

	/* A poisoned journal can no longer be trusted to answer a read. */
	if (journal->poisoned)
		return EIO;

	/* With no group pending, the device holds the current contents. */
	if (journal->pending_sequence == 0 || journal->pending_clearing) {
		/* Reads straight from the device. */
		bytes_read = journal->io.read(journal->io.context, first,
					      count, buffer);

		/* Reports how the device read went. */
		return bytes_read;
	}

	/* A group that is not ready yet has nothing to serve from. */
	if (!journal->pending_ready)
		return EBUSY;

	/*
	 * Validates the entire pending group before exposing any of its
	 * payloads.
	 */
	error = journal_replay(journal, journal->pending_sequence,
			       journal->pending_digest, 0, descriptor);
	if (error != 0)
		return error;

	/*
	 * Coalesces each home gap or redo extent instead of issuing one read
	 * per sector.
	 */
	done = 0;
	while (done < count) {
		current = first + done;
		source = current;
		run = count - done;
		cursor = journal->first_sector + 1U;
		/*
		 * Walks the targets of the pending group for one that covers
		 * the read.
		 */
		for (index = 0; index < get32(descriptor + 16); index++) {
			entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
			target = get64(entry);

			/* The sectors this target covers. */
			sectors = get32(entry + 8);
			if (current >= target && current - target < sectors) {
				source = cursor + current - target;

				/*
				 * Clamps the run to what this target actually
				 * holds.
				 */
				if (run > sectors - (current - target)) {
					run = (uint32_t)(sectors -
							 (current - target));
				}

				break;
			}

			/* A target that starts inside the run shortens it. */
			if (target > current && target - current < run)
				run = (uint32_t)(target - current);
			cursor += sectors;
		}

		/* A bound image serves the payload instead of the device. */
		if (journal->image_valid &&
		    source >= journal->first_sector + 1U) {
			kern_memcpy((uint8_t *)buffer + (size_t)done * SECTOR_SIZE,
			       journal->image +
			       (size_t)(source -
					journal->first_sector) *
			       SECTOR_SIZE,
			       (size_t)run * SECTOR_SIZE);
		} else {
			/* Reads the payload out of the pending group. */
			error = journal->io.read(
				journal->io.context, source, run,
				(uint8_t *)buffer + (size_t)done * SECTOR_SIZE);
			if (error != 0)
				return error;
		}

		done += run;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads a 16-bit field out of a raw on-disk structure.
 */
uint16_t
ufs_get16(
	const void *buffer,
	size_t offset,
	int swapped)
{
	const uint8_t *p = (const uint8_t *)buffer + offset;
	uint16_t value;

	/* A swapped volume stores the most significant byte first. */
	if (swapped) {
		value = (uint16_t)((uint16_t)p[0] << 8);
		value = (uint16_t)(value | p[1]);
	} else {
		value = p[0];
		value = (uint16_t)(value | ((uint16_t)p[1] << 8));
	}

	/* The assembled halfword. */
	return value;
}

/*
 * Reads a 32-bit field out of a raw on-disk structure.
 */
uint32_t
ufs_get32(
	const void *buffer,
	size_t offset,
	int swapped)
{
	const uint8_t *p = (const uint8_t *)buffer + offset;
	uint32_t value;

	/* A swapped volume stores the most significant byte first. */
	if (swapped) {
		value = (uint32_t)p[0] << 24;
		value |= (uint32_t)p[1] << 16;
		value |= (uint32_t)p[2] << 8;
		value |= p[3];
	} else {
		value = p[0];
		value |= (uint32_t)p[1] << 8;
		value |= (uint32_t)p[2] << 16;
		value |= (uint32_t)p[3] << 24;
	}

	/* The assembled word. */
	return value;
}

/*
 * Reads a 64-bit field out of a raw on-disk structure.
 */
uint64_t
ufs_get64(
	const void *buffer,
	size_t offset,
	int swapped)
{
	uint64_t low;
	uint64_t high;

	/* A swapped volume stores both halves the other way round. */
	if (swapped) {
		high = ufs_get32(buffer, offset, 1);
		low = ufs_get32(buffer, offset + 4U, 1);
	} else {
		low = ufs_get32(buffer, offset, 0);
		high = ufs_get32(buffer, offset + 4U, 0);
	}

	/* The two halves assembled into one value. */
	return low | (high << 32);
}

/*
 * Writes a 16-bit field into a raw on-disk structure.
 */
void
ufs_put16(
	void *buffer,
	size_t offset,
	uint16_t value,
	int swapped)
{
	uint8_t *p = (uint8_t *)buffer + offset;

	/* A swapped volume stores the bytes the other way round. */
	if (swapped) {
		p[0] = value >> 8;
		p[1] = value;
	} else {
		p[0] = value;
		p[1] = value >> 8;
	}
}

/*
 * Writes a 32-bit field into a raw on-disk structure.
 */
void
ufs_put32(
	void *buffer,
	size_t offset,
	uint32_t value,
	int swapped)
{
	uint8_t *p = (uint8_t *)buffer + offset;

	/* A swapped volume stores the bytes the other way round. */
	if (swapped) {
		p[0] = value >> 24;
		p[1] = value >> 16;
		p[2] = value >> 8;
		p[3] = value;
	} else {
		p[0] = value;
		p[1] = value >> 8;
		p[2] = value >> 16;
		p[3] = value >> 24;
	}
}

/*
 * Writes a 64-bit field into a raw on-disk structure.
 */
void
ufs_put64(
	void *buffer,
	size_t offset,
	uint64_t value,
	int swapped)
{
	/* A swapped volume stores both halves the other way round. */
	if (swapped) {
		ufs_put32(buffer, offset, (uint32_t)(value >> 32), 1);
		ufs_put32(buffer, offset + 4U, (uint32_t)value, 1);
	} else {
		ufs_put32(buffer, offset, (uint32_t)value, 0);
		ufs_put32(buffer, offset + 4U, (uint32_t)(value >> 32), 0);
	}
}

/*
 * Reports positive commit proof independently of the current pending slot.
 */
int
ufs_journal_committed(
	const struct ufs_journal *journal,
	uint64_t sequence,
	uint32_t digest)
{
	/*
	 * Rejects absent and unissued witnesses without confusing them with a
	 * commit.
	 */
	if (journal == NULL || sequence == 0)
		return 0;

	/* A different sequence is not the commit the caller asked about. */
	if (journal->committed_sequence != sequence)
		return 0;

	/* The same sequence with a different digest is a different group. */
	if (journal->committed_digest != digest)
		return 0;

	/* Reports that this exact group did commit. */
	return 1;
}

/*
 * Stops admission for an owner that will drain readers before
 * destroying backing.
 */
void
ufs_journal_views_close(
	struct ufs_journal *journal)
{
	/* Closing a journal that is not there does nothing. */
	if (journal != NULL)
		journal_close_views(journal);
}

/*
 * Reports backing ownership independently of whether the durable slot is empty.
 */
int
ufs_journal_views_busy(
	const struct ufs_journal *journal)
{
	uint32_t readers;

	/* A journal that is not there holds no views. */
	if (journal == NULL)
		return 0;

	readers = __atomic_load_n(&journal->image_readers, __ATOMIC_ACQUIRE);

	/* The closed flag is not a reader, so it does not count as busy. */
	return (readers & ~IMAGE_READERS_CLOSED) != 0;
}

/*
 * Pins one validated generation without waiting for checkpoint device I/O.
 */
int
ufs_journal_view_acquire(
	struct ufs_journal *journal,
	struct ufs_journal_view *view)
{
	uint32_t readers;
	int taken;

	/*
	 * Requires a fresh handle so repeated acquisition cannot lose a
	 * reference.
	 */
	if (journal == NULL || view == NULL)
		return EINVAL;

	/* A view that already holds a journal must be released first. */
	if (view->journal != NULL)
		return EBUSY;
	readers = __atomic_load_n(&journal->image_readers, __ATOMIC_ACQUIRE);
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* A closed image gives out no more views. */
		if ((readers & IMAGE_READERS_CLOSED) != 0)
			return ENOENT;

		/* Refuses a view the reader count could not hold. */
		if (readers == IMAGE_READERS_CLOSED - 1U)
			return EOVERFLOW;

		/*
		 * Takes the view only if nothing else changed the count
		 * meanwhile.
		 */
		taken = __atomic_compare_exchange_n(&journal->image_readers,
						    &readers, readers + 1U, 0,
						    __ATOMIC_ACQUIRE,
						    __ATOMIC_RELAXED);
		if (taken)
			break;
	}

	/* The acquired count prevents pointer rebinding and payload reuse. */
	view->journal = journal;
	view->image = journal->image;
	view->sequence = get64(view->image + 8);
	view->home_sectors = journal->home_sectors;

	/* Succeeded. */
	return 0;
}

/*
 * Copies a fully covered range, leaving the destination intact on refusal.
 */
int
ufs_journal_view_copy(
	const struct ufs_journal_view *view,
	uint64_t first,
	uint32_t count,
	void *buffer)
{
	int error;

	/* A view that holds no journal has nothing to copy out of. */
	if (view == NULL || view->journal == NULL || buffer == NULL)
		return EINVAL;	/* Failed. */

	/* A copy of no sectors, or of more than a group can carry. */
	if (count == 0 || count > UFS_JOURNAL_GROUP_SECTORS)
		return EINVAL;	/* Failed. */

	/* A copy starting past the home area has nothing to return. */
	if (first >= view->home_sectors)
		return EINVAL;	/* Failed. */

	/* Nor may one that starts inside it run off the end. */
	if (count > view->home_sectors - first)
		return EINVAL;	/* Failed. */

	/* Copies the sectors the caller asked for out of the view. */
	error = journal_view_transfer(view, first, count, buffer, 0);
	if (error != 0)
		return error;

	/* Reports the failure. */
	error = journal_view_transfer(view, first, count, buffer, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases backing only after the caller's last immutable copy has completed.
 */
void
ufs_journal_view_release(
	struct ufs_journal_view *view)
{
	struct ufs_journal *journal;

	/* Releasing a view that holds no journal does nothing. */
	if (view == NULL || view->journal == NULL)
		return;
	journal = view->journal;
	kern_memset(view, 0, sizeof(*view));
	(void)__atomic_fetch_sub(&journal->image_readers, 1U, __ATOMIC_RELEASE);
}

/*
 * Binds a snapshot to the area of the volume it lives in.
 */
int
ufs_snapshot_init(
	struct ufs_snapshot *snapshot,
	const struct ufs_journal_io *io,
	uint64_t volume,
	uint64_t first,
	uint32_t sectors,
	struct ufs_snapshot_entry *map,
	size_t map_count)
{
	uint32_t records;

	/* A call that names no snapshot has nothing to initialize. */
	if (snapshot == NULL)
		return EINVAL;	/* Failed. */

	/* The snapshot reaches its sectors only through the given interface. */
	if (io == NULL || io->read == NULL || io->write == NULL ||
	    io->flush == NULL)
		return EINVAL;	/* Failed. */

	/* A volume of no sectors has nothing worth preserving. */
	if (volume == 0)
		return EINVAL;	/* Failed. */

	/* A control sector and one preserved pair are the least it holds. */
	if (sectors < 3U)
		return EINVAL;	/* Failed. */

	/* The map of preserved sectors is the caller's to provide. */
	if (map == NULL || map_count < 2U)
		return EINVAL;	/* Failed. */

	/* One sector holds the control record; the rest hold pairs. */
	records = (sectors - 1U) / 2U;
	if (records == 0 || map_count < (size_t)records * 2U)
		return EINVAL;
	kern_memset(snapshot, 0, sizeof(*snapshot));
	snapshot->io = *io;
	snapshot->volume_sectors = volume;
	snapshot->first_sector = first;
	snapshot->sector_count = sectors;
	snapshot->max_records = records;
	snapshot->map = map;
	snapshot->map_count = map_count;
	map_clear(snapshot);

	/* Succeeded. */
	return 0;
}

/*
 * Rebuilds a snapshot's map from what its area holds.
 */
int
ufs_snapshot_open(
	struct ufs_snapshot *snapshot)
{
	struct ufs_snapshot_entry *entry;
	uint64_t target;
	uint64_t volume_sectors;
	uint8_t control[SECTOR_SIZE];
	uint8_t header[SECTOR_SIZE];
	uint8_t data[SECTOR_SIZE];
	uint32_t count;
	uint32_t record;
	uint32_t version;
	uint32_t records;
	uint32_t control_state;
	uint32_t stored_digest;
	uint32_t computed_digest;
	int signature;
	int error;

	/* Rejects a call that names no snapshot. */
	if (snapshot == NULL)
		return EINVAL;
	map_clear(snapshot);
	snapshot->active = 0;
	snapshot->next_record = 0;

	/* Reads the control sector the snapshot is described by. */
	error = snapshot->io.read(snapshot->io.context, snapshot->first_sector,
				  1, control);
	if (error != 0)
		return error;

	/* Compares the sector against the snapshot control signature. */
	signature = kern_memcmp(control, "ZSN1", 4);

	/* A sector without the signature carries no snapshot. */
	if (signature != 0)
		return 0;

	/* The format version the control sector was written by. */
	version = snapshot_get32(control + 4);
	if (version != SNAPSHOT_VERSION) {
		/* Failed. */
		return EIO;
	}

	/* How many preserved sectors the control sector says it can hold. */
	records = snapshot_get32(control + 16);
	if (records != snapshot->max_records) {
		/* Failed. */
		return EIO;
	}

	/* The size of the volume the snapshot was taken against. */
	volume_sectors = snapshot_get64(control + 24);
	if (volume_sectors != snapshot->volume_sectors) {
		/* Failed. */
		return EIO;
	}

	/* The checksum that covers the state the control sector carries. */
	stored_digest = snapshot_get32(control + 32);
	computed_digest = digest(control, 32);
	if (stored_digest != computed_digest) {
		/* Failed. */
		return EIO;
	}

	/* The state word that says whether a snapshot is in progress. */
	control_state = snapshot_get32(control + 8);

	/* A control sector with no state has never been written. */
	if (control_state == 0)
		return 0;

	/* A snapshot that is not active has nothing to open. */
	if (control_state != SNAPSHOT_ACTIVE)
		return EIO;

	/* The number of records the snapshot holds. */
	count = snapshot_get32(control + 12);
	if (count > snapshot->max_records)
		return EIO;
	/* Reads every record into the map the reads will use. */
	for (record = 0; record < count; record++) {
		/* Reads one record header. */
		error = snapshot->io.read(snapshot->io.context,
					  snapshot->first_sector + 1U +
					  (uint64_t)record * 2U,
					  1, header);
		if (error == 0) {
			error = snapshot->io.read(snapshot->io.context,
						  snapshot->first_sector + 2U +
						  (uint64_t)record * 2U,
						  1, data);
		}
		if (error != 0)
			return error;

		/* The magic word that marks a preserved-sector record. */
		version = snapshot_get32(header);
		if (version != RECORD_MAGIC) {
			/* Failed. */
			return EIO;
		}

		/* The format version this record was written by. */
		version = snapshot_get32(header + 4);
		if (version != SNAPSHOT_VERSION) {
			/* Failed. */
			return EIO;
		}

		/* The volume sector this record stands in for. */
		target = snapshot_get64(header + 8);
		if (target >= snapshot->volume_sectors) {
			/* Failed. */
			return EIO;
		}

		/* The checksum that covers the preserved contents. */
		stored_digest = snapshot_get32(header + 16);
		computed_digest = digest(data, sizeof(data));
		if (stored_digest != computed_digest) {
			/* Failed. */
			return EIO;
		}

		/* The checksum that covers the record header itself. */
		stored_digest = snapshot_get32(header + 20);
		computed_digest = digest(header, 20);
		if (stored_digest != computed_digest) {
			/* Failed. */
			return EIO;
		}

		/* Takes the map slot the preserved sector belongs in. */
		entry = map_find(snapshot, target, 1);
		if (entry == NULL) {
			/* Failed. */
			return EIO;
		}

		/*
		 * Two records standing in for one sector cannot both be right.
		 */
		if (entry->sector != UFS_SNAPSHOT_EMPTY) {
			/* Failed. */
			return EIO;
		}
		entry->sector = target;
		entry->record = record;
	}

	snapshot->next_record = count;
	snapshot->active = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Starts a snapshot, from which nothing is preserved yet.
 */
int
ufs_snapshot_create(
	struct ufs_snapshot *snapshot)
{
	int error;

	/* Rejects a call that names no snapshot. */
	if (snapshot == NULL)
		return EINVAL;

	/* A snapshot that is already active cannot be created again. */
	if (snapshot->active)
		return EBUSY;

	/* Publishes the control record that makes the snapshot active. */
	error = write_control(snapshot, 1, 0);
	if (error == 0) {
		map_clear(snapshot);
		snapshot->next_record = 0;
		snapshot->active = 1;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies sectors aside before a write overwrites them.
 */
int
ufs_snapshot_preserve(
	struct ufs_snapshot *snapshot,
	uint64_t first,
	uint32_t count)
{
	uint64_t target;
	uint32_t record;
	struct ufs_snapshot_entry *entry;
	uint8_t data[SECTOR_SIZE];
	uint8_t header[SECTOR_SIZE];
	uint32_t n;
	int error = 0;

	/* Rejects a call that names no snapshot or no sectors. */
	if (snapshot == NULL || count == 0 ||
	    first >= snapshot->volume_sectors ||
	    count > snapshot->volume_sectors - first) {
		/* Failed. */
		return EINVAL;
	}

	/* Succeeded: an inactive snapshot preserves nothing. */
	if (!snapshot->active)
		return 0;
	/* Preserves each sector the caller is about to overwrite. */
	for (n = 0; n < count; n++) {
		target = first + n;

		/*
		 * Finds the record this sector would occupy, creating it if
		 * free.
		 */
		entry = map_find(snapshot, target, 1);
		if (entry == NULL) {
			error = snapshot_give_up(snapshot);
			return error;
		}

		/*
		 * Succeeded: a sector already preserved is not preserved twice.
		 */
		if (entry->sector == target)
			continue;

		/*
		 * A snapshot with no records left cannot preserve another
		 * sector.
		 */
		if (snapshot->next_record >= snapshot->max_records) {
			error = snapshot_give_up(snapshot);
			return error;
		}
		record = snapshot->next_record;

		/*
		 * Reads the sector as it stands, before the caller changes it.
		 */
		error = snapshot->io.read(snapshot->io.context, target, 1,
					  data);
		if (error != 0)
			return error;

		/* Writes that copy into the snapshot. */
		error = snapshot->io.write(snapshot->io.context,
					   snapshot->first_sector + 2U +
					   (uint64_t)record * 2U,
					   1, data);
		if (error == 0)
			error = snapshot->io.flush(snapshot->io.context);
		kern_memset(header, 0, sizeof(header));

		/* The magic word and version a reader identifies it by. */
		snapshot_put32(header, RECORD_MAGIC);
		snapshot_put32(header + 4, SNAPSHOT_VERSION);

		/* Which volume sector this record stands in for. */
		snapshot_put64(header + 8, target);

		/* A checksum of the sector contents that were preserved. */
		snapshot_put32(header + 16, digest(data, sizeof(data)));

		/* And one of the header itself, written over the rest of it. */
		snapshot_put32(header + 20, digest(header, 20));
		if (error == 0) {
			error = snapshot->io.write(snapshot->io.context,
						   snapshot->first_sector + 1U +
						   (uint64_t)record *
						   2U,
						   1, header);
		}
		if (error == 0)
			error = snapshot->io.flush(snapshot->io.context);
		if (error == 0)
			error = write_control(snapshot, 1, record + 1U);
		if (error != 0)
			return error;
		entry->sector = target;
		entry->record = record;
		snapshot->next_record = record + 1U;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads sectors as they stood when the snapshot was taken.
 */
int
ufs_snapshot_read(
	struct ufs_snapshot *snapshot,
	uint64_t first,
	uint32_t count,
	void *buffer)
{
	struct ufs_snapshot_entry *entry;
	uint64_t source;
	uint8_t *bytes = buffer;
	uint32_t n;
	int error;

	/* A call that names no snapshot or nowhere to read into. */
	if (snapshot == NULL || buffer == NULL)
		return EINVAL;	/* Failed. */

	/* A read of no sectors asks for nothing. */
	if (count == 0)
		return EINVAL;	/* Failed. */

	/* A snapshot that was never taken preserves nothing to read. */
	if (!snapshot->active)
		return EINVAL;	/* Failed. */

	/* A read starting past the volume has nothing to return. */
	if (first >= snapshot->volume_sectors)
		return EINVAL;	/* Failed. */

	/* Nor may one that starts inside it run off the end. */
	if (count > snapshot->volume_sectors - first)
		return EINVAL;	/* Failed. */

	/* Reads each sector from the record that preserved it. */
	for (n = 0; n < count; n++) {
		entry = map_find(snapshot, first + n, 0);
		if (entry == NULL) {
			/* Nothing preserved it, so it is still in place. */
			source = first + n;
		} else {
			/* The record that preserved the sector holds it. */
			source = snapshot->first_sector + 2U +
				(uint64_t)entry->record * 2U;
		}

		/* Reads one preserved sector. */
		error = snapshot->io.read(snapshot->io.context, source, 1,
					  bytes + (size_t)n * SECTOR_SIZE);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Ends a snapshot and lets its area be reused.
 */
int
ufs_snapshot_delete(
	struct ufs_snapshot *snapshot)
{
	int error;

	/* Rejects a call that names no snapshot. */
	if (snapshot == NULL)
		return EINVAL;

	/* A snapshot that is not active has nothing to delete. */
	if (!snapshot->active)
		return ENOENT;

	/* Publishes the control record that makes the snapshot inactive. */
	error = write_control(snapshot, 0, 0);
	if (error == 0) {
		snapshot->active = 0;
		snapshot->next_record = 0;
		map_clear(snapshot);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Decodes a superblock and refuses one that does not describe a volume.
 *
 * The buffer is the raw sector run the superblock was read from.  Every field
 * is taken out one at a time, in the byte order the magic number revealed,
 * and then checked: the geometry has to be self-consistent, it has to fit on
 * the medium the caller measured, and the summary counts have to be within
 * what the geometry allows.  A volume that fails any of those is refused here
 * rather than being mounted and trusted later.
 */
int
ufs_super_decode(
	const void *buffer,
	size_t length,
	uint64_t sectors,
	struct ufs_super *super)
{
	uint64_t last_cg_start;
	uint64_t inode_fragments;
	uint64_t medium_fragments;
	uint64_t inodes_total;
	uint32_t magic;
	uint32_t swapped_magic;
	int power_of_two;
	int swapped;

	/* Rejects a buffer too small to hold a superblock. */
	if (buffer == NULL || super == NULL || length < UFS_FS_STRUCT_SIZE)
		return EINVAL;	/* Failed. */

	/*
	 * The magic number tells the byte order as well as the format: it
	 * reads correctly one way round on a native volume and the other way
	 * round on one written by a machine of the opposite endianness.
	 */
	magic = ufs_get32(buffer, UFS_FS_MAGIC, 0);
	swapped_magic = ufs_get32(buffer, UFS_FS_MAGIC, 1);
	if (magic == UFS_MAGIC) {
		swapped = 0;
	} else if (swapped_magic == UFS_MAGIC) {
		swapped = 1;
	} else {
		/* Failed. */
		return EOPNOTSUPP;
	}

	kern_memset(super, 0, sizeof(*super));

	/* Where the superblock itself sits inside a cylinder group. */
	super->sblkno = ufs_get32(buffer, UFS_FS_SBLKNO, swapped);

	/* Where that group's own bookkeeping block sits. */
	super->cblkno = ufs_get32(buffer, UFS_FS_CBLKNO, swapped);

	/* Where that group's inode table starts. */
	super->iblkno = ufs_get32(buffer, UFS_FS_IBLKNO, swapped);

	/* Where that group's data blocks start. */
	super->dblkno = ufs_get32(buffer, UFS_FS_DBLKNO, swapped);

	/* How many cylinder groups the volume is divided into. */
	super->ncg = ufs_get32(buffer, UFS_FS_NCG, swapped);

	/* The block size, which is the unit a whole file is written in. */
	super->bsize = ufs_get32(buffer, UFS_FS_BSIZE, swapped);

	/* The fragment size, which is the unit a file's tail is written in. */
	super->fsize = ufs_get32(buffer, UFS_FS_FSIZE, swapped);

	/* How many fragments make up one block. */
	super->frag = ufs_get32(buffer, UFS_FS_FRAG, swapped);

	/* The base-two logarithm of the block size. */
	super->bshift = ufs_get32(buffer, UFS_FS_BSHIFT, swapped);

	/* The base-two logarithm of the fragment size. */
	super->fshift = ufs_get32(buffer, UFS_FS_FSHIFT, swapped);

	/* The base-two logarithm of the fragments-per-block count. */
	super->fragshift = ufs_get32(buffer, UFS_FS_FRAGSHIFT, swapped);

	/* The shift that turns a fragment number into a 512-byte sector. */
	super->fsbtodb = ufs_get32(buffer, UFS_FS_FSBTODB, swapped);

	/* How many bytes of the volume the superblock occupies. */
	super->sbsize = ufs_get32(buffer, UFS_FS_SBSIZE, swapped);

	/* How many block pointers one indirect block holds. */
	super->nindir = ufs_get32(buffer, UFS_FS_NINDIR, swapped);

	/* How many inodes one block holds. */
	super->inopb = ufs_get32(buffer, UFS_FS_INOPB, swapped);

	/* How many bytes the summary area occupies. */
	super->cssize = ufs_get32(buffer, UFS_FS_CSSIZE, swapped);

	/* How many bytes one cylinder group's bookkeeping occupies. */
	super->cgsize = ufs_get32(buffer, UFS_FS_CGSIZE, swapped);

	/* How many inodes one cylinder group holds. */
	super->ipg = ufs_get32(buffer, UFS_FS_IPG, swapped);

	/* How many fragments one cylinder group holds. */
	super->fpg = ufs_get32(buffer, UFS_FS_FPG, swapped);

	/* The byte offset the superblock was written at. */
	super->sblockloc = ufs_get64(buffer, UFS_FS_SBLOCKLOC, swapped);

	/* How many directories the volume holds, by its own count. */
	super->cstotal_ndir = ufs_get64(buffer, UFS_FS_CSTOTAL_NDIR,
					swapped);

	/* How many whole blocks are free, by its own count. */
	super->cstotal_nbfree = ufs_get64(buffer, UFS_FS_CSTOTAL_NBFREE,
					  swapped);

	/* How many inodes are free, by its own count. */
	super->cstotal_nifree = ufs_get64(buffer, UFS_FS_CSTOTAL_NIFREE,
					  swapped);

	/* How many fragments are free, by its own count. */
	super->cstotal_nffree = ufs_get64(buffer, UFS_FS_CSTOTAL_NFFREE,
					  swapped);

	/* How many fragments the whole volume spans. */
	super->size = ufs_get64(buffer, UFS_FS_SIZE, swapped);

	/* How many of those fragments hold file data. */
	super->dsize = ufs_get64(buffer, UFS_FS_DSIZE, swapped);

	/* Where the summary area starts, as a fragment number. */
	super->csaddr = ufs_get64(buffer, UFS_FS_CSADDR, swapped);

	/* The feature flags the volume was written with. */
	super->flags = ufs_get32(buffer, UFS_FS_FLAGS, swapped);

	/* The longest symbolic link this volume stores inside an inode. */
	super->maxsymlinklen = ufs_get32(buffer, UFS_FS_MAXSYMLINKLEN,
					 swapped);

	/* The largest file this volume can address. */
	super->maxfilesize = ufs_get64(buffer, UFS_FS_MAXFILESIZE, swapped);

	/* The clean flag is one byte and needs no byte order. */
	super->clean = *((const uint8_t *)buffer + UFS_FS_CLEAN);

	/* Every field read above was read in this order. */
	super->swapped = swapped;

	/* A fragment smaller than a sector could not be addressed. */
	if (super->fsize < UFS_SECTOR_SIZE)
		return EINVAL;	/* Failed. */

	/* Nor could one that is not a whole number of sectors. */
	if (super->fsize % UFS_SECTOR_SIZE != 0)
		return EINVAL;	/* Failed. */

	/* How many fragments the medium the caller measured could hold. */
	medium_fragments = sectors / (super->fsize / UFS_SECTOR_SIZE);

	/*
	 * Where the last cylinder group starts.  A volume claiming no groups
	 * gets a start beyond any size, so the check below refuses it.
	 */
	if (super->ncg == 0)
		last_cg_start = UINT64_MAX;
	else
		last_cg_start = (uint64_t)(super->ncg - 1U) * super->fpg;

	/*
	 * How many fragments one group's inode table occupies.  A volume
	 * claiming no inodes per block gets a size beyond any group, so the
	 * check below refuses it.
	 */
	if (super->inopb == 0)
		inode_fragments = UINT64_MAX;
	else
		inode_fragments = ((uint64_t)super->ipg + super->inopb - 1U) /
		    super->inopb * super->frag;

	/* How many inodes the volume holds, over every group. */
	inodes_total = (uint64_t)super->ncg * super->ipg;

	/* A block size that is not a power of two cannot be shifted. */
	power_of_two = power2(super->bsize);
	if (!power_of_two)
		return EINVAL;	/* Failed. */

	/* Nor can a fragment size that is not a power of two. */
	power_of_two = power2(super->fsize);
	if (!power_of_two)
		return EINVAL;	/* Failed. */

	/* A fragment is a part of a block, never larger than one. */
	if (super->bsize < super->fsize)
		return EINVAL;	/* Failed. */

	/* This driver reads blocks of at most 64 KiB. */
	if (super->bsize > 65536U)
		return EINVAL;	/* Failed. */

	/*
	 * A block of less than 4096 bytes cannot hold the longest symbolic
	 * link target the system promises (SYMLINK_MAX), and FreeBSD does not
	 * make such a volume either (MINBSIZE).
	 */
	if (super->bsize < 4096U)
		return EINVAL;	/* Failed. */

	/* A shift of 32 or more would be undefined on a 32-bit value. */
	if (super->bshift >= 32U || super->fshift >= 32U ||
	    super->fragshift >= 32U || super->fsbtodb >= 32U)
		return EINVAL;	/* Failed. */

	/* The block shift has to be the logarithm of the block size. */
	if ((UINT64_C(1) << super->bshift) != super->bsize)
		return EINVAL;	/* Failed. */

	/* The fragment shift has to be the logarithm of the fragment size. */
	if ((UINT64_C(1) << super->fshift) != super->fsize)
		return EINVAL;	/* Failed. */

	/* The fragment-count shift has to match the fragments per block. */
	if ((UINT64_C(1) << super->fragshift) != super->frag)
		return EINVAL;	/* Failed. */

	/* The sector shift has to turn 512 bytes into one fragment. */
	if ((UINT64_C(512) << super->fsbtodb) != super->fsize)
		return EINVAL;	/* Failed. */

	/* And the fragments per block have to divide the block exactly. */
	if (super->bsize / super->fsize != super->frag)
		return EINVAL;	/* Failed. */

	/* An indirect block holds one 64-bit pointer per slot. */
	if (super->nindir != super->bsize / sizeof(uint64_t))
		return EINVAL;	/* Failed. */

	/* A block holds whole inodes of the fixed on-disk size. */
	if (super->inopb != super->bsize / UFS_DINODE_SIZE)
		return EINVAL;	/* Failed. */

	/* A superblock smaller than its own fields is truncated. */
	if (super->sbsize < UFS_FS_STRUCT_SIZE)
		return EINVAL;	/* Failed. */

	/* One larger than the space reserved for it is corrupt. */
	if (super->sbsize > UFS_SBLOCK_SIZE)
		return EINVAL;	/* Failed. */

	/* A volume is divided into at least one cylinder group. */
	if (super->ncg == 0)
		return EINVAL;	/* Failed. */

	/* A group holds at least the three inodes the format reserves. */
	if (super->ipg < 3U)
		return EINVAL;	/* Failed. */

	/* An inode count that near the limit would wrap when rounded up. */
	if (super->ipg > UINT32_MAX - 7U)
		return EINVAL;	/* Failed. */

	/* A group holds at least one fragment. */
	if (super->fpg == 0)
		return EINVAL;	/* Failed. */

	/* A fragment count that near the limit would wrap when rounded up. */
	if (super->fpg > UINT32_MAX - 7U)
		return EINVAL;	/* Failed. */

	/* An inode number is 32 bits, so the total has to fit in one. */
	if (inodes_total > UINT32_MAX)
		return EINVAL;	/* Failed. */

	/* A volume of no fragments holds nothing. */
	if (super->size == 0)
		return EINVAL;	/* Failed. */

	/* The data area is part of the volume, never larger than it. */
	if (super->dsize > super->size)
		return EINVAL;	/* Failed. */

	/* Nor may the volume be larger than the medium it was found on. */
	if (super->size > medium_fragments)
		return EINVAL;	/* Failed. */

	/* The superblock has to say it was written where it was found. */
	if (super->sblockloc != UFS_SBLOCK_OFFSET)
		return EINVAL;	/* Failed. */

	/* A cylinder group's bookkeeping occupies at least something. */
	if (super->cgsize == 0)
		return EINVAL;	/* Failed. */

	/* And at most one block, because that is how it is read. */
	if (super->cgsize > super->bsize)
		return EINVAL;	/* Failed. */

	/*
	 * Inside a group the four areas follow one another in a fixed order:
	 * the superblock copy, the bookkeeping block, the inode table, and
	 * then the data blocks.
	 */
	if (super->sblkno >= super->cblkno)
		return EINVAL;	/* Failed. */
	if (super->cblkno >= super->iblkno)
		return EINVAL;	/* Failed. */
	if (super->iblkno >= super->dblkno)
		return EINVAL;	/* Failed. */

	/* The inode table has to fit between its start and the data blocks. */
	if (inode_fragments > super->dblkno - super->iblkno)
		return EINVAL;	/* Failed. */

	/* The last cylinder group has to start inside the volume. */
	if (last_cg_start >= super->size)
		return EINVAL;	/* Failed. */

	/* And what is left after it cannot be more than one whole group. */
	if (super->size - last_cg_start > super->fpg)
		return EINVAL;	/* Failed. */

	/* That last group still has to have room for its own data blocks. */
	if (super->dblkno >= super->size - last_cg_start)
		return EINVAL;	/* Failed. */

	/* The volume cannot hold more directories than it holds inodes. */
	if (super->cstotal_ndir > inodes_total)
		return EINVAL;	/* Failed. */

	/* Nor more free inodes than it holds inodes. */
	if (super->cstotal_nifree > inodes_total)
		return EINVAL;	/* Failed. */

	/* Nor more free blocks than the data area is blocks. */
	if (super->cstotal_nbfree > super->dsize / super->frag)
		return EINVAL;	/* Failed. */

	/* Nor more free fragments than the data area is fragments. */
	if (super->cstotal_nffree > super->dsize)
		return EINVAL;	/* Failed. */

	/*
	 * Succeeded: the superblock describes a volume this driver can mount.
	 */
	return 0;
}

/*
 * Reports what file system a disk carries, if it carries UFS.
 *
 * The caller offers every disk to every driver in turn, so this has to reject
 * a disk that is not UFS without treating it as a damaged one.
 */
static int
ufs_identify(
	struct disk *disk,
	struct block_identity *identity)
{
	struct ufs_super super;
	uint8_t *buffer;
	uint32_t first;
	uint32_t second;
	uint64_t first_block;
	uint64_t block_count;
	uint64_t disk_sectors;
	int unsupported;
	int error;

	/* Rejects a call that names no disk or nowhere to report. */
	if (disk == NULL || identity == NULL)
		return EINVAL;

	/* This driver reads disks whose blocks are whole sectors. */
	unsupported = disk_sector_supported(disk);
	if (unsupported != 0)
		return EOPNOTSUPP;
	first_block = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;

	/* The superblock sits at a fixed offset, in whole sectors. */
	block_count = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	disk_sectors = ufs_disk_sectors(disk);
	if (disk_sectors < first_block + block_count)
		return EOPNOTSUPP;

	/* Takes the staging the superblock is read into. */
	buffer = kern_malloc(UFS_SBLOCK_SIZE);
	if (buffer == NULL)
		return ENOMEM;

	/* Reads the superblock, which is where every field below lives. */
	error = disk_sector_transfer(disk, first_block, (uint32_t)block_count,
				     buffer, 0, 1, NULL);
	if (error == 0) {
		error = ufs_super_decode(buffer, UFS_SBLOCK_SIZE,
					 disk_sectors, &super);
	}

	/* A fragment smaller than the disk's block was not written on it. */
	if (error == 0 && super.fsize < disk->d_block_size)
		error = EOPNOTSUPP;

	/* Reports why the superblock could not be taken. */
	if (error != 0) {
		kern_free(buffer);

		/* Failed. */
		return error;
	}

	kern_strcpy(identity->type, "ufs");
	identity->flags |= KERN_BLKID_TYPE;
	first = ufs_get32(buffer, UFS_FS_ID, super.swapped);

	/* The two halves of the volume identifier. */
	second = ufs_get32(buffer, UFS_FS_ID + 4U, super.swapped);
	if (first != 0U || second != 0U) {
		ufs_identity_hex32(identity->uuid, first);
		ufs_identity_hex32(identity->uuid + 8U, second);
		identity->uuid[16] = '\0';
		identity->flags |= KERN_BLKID_UUID;
	}

	ufs_identity_label(identity->label, sizeof(identity->label),
			   buffer + UFS_FS_VOLNAME, UFS_FS_VOLNAME_SIZE);

	/* Reports the volume label when the superblock carries one. */
	if (identity->label[0] != '\0')
		identity->flags |= KERN_BLKID_LABEL;
	kern_free(buffer);

	/* Succeeded. */
	return 0;
}

/*
 * Caller owns journal_lock; no borrowed operation context survives this drain.
 */
static int
journal_checkpoint_locked(
	struct mount *mountp)
{
	struct ufs_mount_state *ms = mountp->m_data;
	struct io_context child;
	int error;

	/* A volume without a journal has nothing to check point. */
	if (!ms->journal_enabled)
		return 0;

	/* Opens an ordered child context, so the group is written in order. */
	error = io_context_child(&child, NULL, IO_CONTEXT_ORDERED);
	if (error != 0)
		return error;
	ms->journal_io.context = &child;
	error = ufs_journal_drain(&ms->journal);
	ms->journal_io.context = NULL;
	if (error != 0 && io_error_record != NULL) {
		io_error_record(&mountp->m_metadata_error, error);
		io_error_record(&mountp->m_write_error, error);
	}

	/* A poisoned journal leaves the volume unwritable. */
	if (ms->journal.poisoned)
		stop_writing(mountp, "the journal could not be checkpointed", error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * How many 512-byte sectors a disk holds, whatever the size of its blocks:
 * the unit every address of the volume is in (fsbtodb).
 */
static uint64_t
ufs_disk_sectors(
	const struct disk *disk)
{
	uint64_t per_block;

	/* The sectors in one of the disk's blocks. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;

	/* A count that would not fit is as large as can be told. */
	if (disk->d_block_count > UINT64_MAX / per_block)
		return UINT64_MAX;
	return disk->d_block_count * per_block;
}

/*
 * The disk's blocks that a run of sectors lies in: the first and how many,
 * so that a guard over blocks covers every sector of the run.
 */
static void
ufs_sector_blocks(
	const struct disk *disk,
	uint64_t sector,
	uint32_t count,
	uint64_t *block,
	uint32_t *blocks)
{
	uint32_t per_block;
	uint64_t last;

	/* The sectors in one of the disk's blocks. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;

	/* The block of the first sector, and the one of the last. */
	*block = sector / per_block;
	last = (sector + count + per_block - 1U) / per_block;
	*blocks = (uint32_t)(last - *block);
}

/*
 * Reads whole blocks of the volume into a view of the buffer cache.  The
 * run is in sectors; on a disk of larger blocks it has to start and end on
 * the disk's blocks, which a group's block does on a volume whose
 * fragments are no smaller than them (ufs_read_super).
 */
static int
ufs_disk_read_view(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	void *buffer,
	struct buf_view *view)
{
	uint32_t per_block;
	int error;

	/* The sectors in one of the disk's blocks. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;

	/* A run that is not whole blocks cannot be a view of them. */
	if (sector % per_block != 0U || count % per_block != 0U)
		return EIO;

	/* Reads the blocks themselves. */
	error = disk_read_view(disk, sector / per_block, count / per_block,
			       buffer, view);
	return error;
}

/*
 * Writes a run of sectors into the cache and pins its lines under a
 * journal's tag.  The cache counts in the disk's blocks; on a disk of
 * larger blocks a run that starts or ends inside a block is merged into
 * the block's current content first.  Such a block has no other owner:
 * a fragment is never smaller than the disk's block (ufs_read_super), and
 * the journal's lock, which the caller holds, orders the metadata writes
 * that share it.
 */
static int
ufs_buf_write_pinned(
	struct ufs_mount_state *ms,
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	uint8_t *staging;
	uint64_t block;
	uint64_t first;
	uint32_t blocks;
	uint32_t per_block;
	size_t bytes;
	int error;

	/* The disk's blocks the run lies in. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	first = block * per_block;

	/* A run of whole blocks goes into the cache as it is. */
	if (sector == first && count == blocks * per_block) {
		/* Pins the blocks the run fills. */
		error = buf_write_pinned(disk, block, blocks, data, pin);
		if (error != 0)
			return error;

		/* Succeeded: the run waits pinned in the cache. */
		return 0;
	}

	/*
	 * The covering blocks are merged in the journal's staging.  Every
	 * write is of whole fragments, which are no smaller than a disk block,
	 * so a run that is not whole blocks is less than a block of the
	 * volume.
	 */
	bytes = (size_t)blocks * disk->d_block_size;
	if (bytes > ms->scratch_bytes) {
#ifdef KERN_TEST_CHECKPOINTS
		HAL_FATAL("ufs: a pinned run does not fit its staging");
#endif
		return EIO;
	}
	staging = scratch_take(ms, UFS_STAGE_MERGE, 0);

	/* Reads the covering blocks as the cache holds them now. */
	error = observed_disk_read(disk, first, blocks * per_block, staging);
	if (error != 0) {
		scratch_give(ms, UFS_STAGE_MERGE);
		return error;
	}

	/* Lays the run into its place and pins the whole blocks. */
	kern_memcpy(staging + (size_t)(sector - first) * UFS_SECTOR_SIZE,
		    data,
		    (size_t)count * UFS_SECTOR_SIZE);
	error = buf_write_pinned(disk, block, blocks, staging, pin);
	scratch_give(ms, UFS_STAGE_MERGE);

	/* Reports why the merged blocks could not be pinned. */
	if (error != 0)
		return error;

	/* Succeeded: the run waits pinned in the cache. */
	return 0;
}

/* Releases a journal's pins on the cache lines a run of sectors lies in. */
static int
ufs_buf_unpin(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	uint64_t pin,
	unsigned *kept)
{
	uint64_t block;
	uint32_t blocks;
	int error;

	/* Unpins the disk's blocks the run lies in. */
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	error = buf_unpin(disk, block, blocks, pin, kept);
	if (error != 0)
		return error;

	/* Succeeded: the lines are ordinary dirty lines again. */
	return 0;
}

/* Writes back the dirty cache lines a run of sectors lies in. */
static int
ufs_buf_writeback_range(
	struct disk *disk,
	uint64_t sector,
	uint32_t count)
{
	uint64_t block;
	uint32_t blocks;
	int error;

	/* Writes back the disk's blocks the run lies in. */
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	error = buf_writeback_range(disk, block, blocks);
	if (error != 0)
		return error;

	/* Succeeded: the lines are on their way to the device. */
	return 0;
}

/* Writes back the dirty lines the cache holds of a run of sectors. */
static int
ufs_buf_writeback_cached(
	struct disk *disk,
	uint64_t sector,
	uint32_t count)
{
	uint64_t block;
	uint32_t blocks;
	int error;

	/* Writes back the cached blocks the run lies in. */
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	error = buf_writeback_cached(disk, block, blocks);
	if (error != 0)
		return error;

	/* Succeeded: the lines are on their way to the device. */
	return 0;
}

/*
 * Writes a run of sectors beneath the buffer cache as the filesystem.  The
 * volume may hold a claimed file (a swap file, a loop image), and a write
 * that is not marked as the filesystem's is then refused all over the volume.
 */
static int
ufs_write_beneath(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	void *data)
{
	struct backing_mutation_guard guard;
	uint64_t block;
	uint32_t blocks;
	int error;

	/* Admits the write as the filesystem's; the device's own guard takes that over. */
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	error = backing_mutation_begin_disk_filesystem(disk, block, blocks, &guard);
	if (error != 0)
		return error;
	error = disk_sector_transfer(disk, sector, count, data, 1, 1, NULL);
	backing_mutation_end(&guard);

	/* Reports why the run could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the run is on the device. */
	return 0;
}

/* Reads ahead a run of sectors; reports how many sectors were queued. */
static uint32_t
ufs_buf_prefetch(
	struct disk *disk,
	uint64_t sector,
	uint32_t count)
{
	uint64_t block;
	uint32_t blocks;
	uint32_t queued;
	uint32_t per_block;

	/* Asks for the disk's blocks the run lies in. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	queued = buf_prefetch(disk, block, blocks);

	/* All of the run was queued. */
	if (queued == blocks)
		return count;

	/* Reports the sectors of the blocks that were queued. */
	return queued * per_block;
}

/* Counts filesystem disk requests, including metadata and journal traffic. */
static int
observed_disk_read(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	void *buffer)
{
	uint64_t bytes;
	int error;

	/* A request with no disk behind it moves nothing. */
	bytes = 0;
	if (disk != NULL)
		bytes = (uint64_t)count * UFS_SECTOR_SIZE;

	io_stats_record(IO_UFS_READ, bytes);

	/*
	 * Reads the sectors through the disk's cache, so the fault injection
	 * sees it, on a disk of 512-byte blocks or of larger ones.
	 */
	error = disk_sector_transfer(disk, block, count, buffer, 0, 0, NULL);

	/* Reports how the read went. */
	return error;
}

/* Reads sectors of the journal through the mount's disk. */
static int
journal_read(
	void *context,
	uint64_t lba,
	uint32_t count,
	void *buffer)
{
	int error;
	struct ufs_io_owner *owner = context;

	/* Reads through the disk the journal was published on. */
	error = observed_disk_read(owner->disk, lba, count, buffer);

	/* Reports how the read went. */
	return error;
}

/* Writes sectors of the journal through the mount's disk. */
static int
journal_write(
	void *context,
	uint64_t lba,
	uint32_t count,
	const void *buffer)
{
	int bytes_written;
	struct ufs_io_owner *owner = context;
	struct io_context child;
	int error;

	/*
	 * Opens an ordered child context, so the sectors are written in order.
	 */
	error = io_context_child(&child, owner->context, IO_CONTEXT_ORDERED);
	if (error != 0)
		return error;

	/* A record of the log or a copy of a snapshot is no file's content, whoever's write made it. */
	child.content_owner = 0;
	io_stats_record(IO_UFS_WRITE, (uint64_t)count * UFS_SECTOR_SIZE);

	/* Writes the sectors through that context. */
	bytes_written = disk_sector_transfer(owner->disk, lba, count,
					     (void *)buffer, 1, 0, &child);

	/* Reports how many bytes reached the disk. */
	return bytes_written;
}

/* Makes the journal's own writes durable. */
static int
journal_flush(
	void *context)
{
	struct ufs_io_owner *owner;
	unsigned lost;
	int error;

	/* The journal is only durable once the device has it. */
	owner = context;
	error = disk_sync_device(owner->disk);

	/*
	 * Another's flush that failed since the last one of this journal may
	 * have lost what was written for it, though this flush worked: the
	 * group is written again.
	 */
	lost = disk_flush_lost(owner->disk);
	if (error == 0 && lost != owner->lost)
		error = EIO;
	owner->lost = lost;

	/* Reports how the flush went. */
	return error;
}

/* Reads a 32-bit field of a locator sector. */
static uint32_t
locator_get32(
	const uint8_t *p)
{
	/* A locator is stored little-endian, whatever the volume is. */
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
		(uint32_t)p[3] << 24;
}

/* Reads a 64-bit field of a locator sector. */
static uint64_t
locator_get64(
	const uint8_t *p)
{
	uint64_t value;

	/* The two halves assembled into one value. */
	value = locator_get32(p) | (uint64_t)locator_get32(p + 4)
		<< 32;

	/* Reports the assembled value. */
	return value;
}

/* Computes the checksum a locator sector carries. */
static uint32_t
locator_digest(
	const uint8_t *p,
	size_t length)
{
	uint32_t value = 2166136261U;
	size_t n;

	/* Folds every byte into the running value. */
	for (n = 0; n < length; n++) {
		value ^= p[n];
		value *= 16777619U;
	}

	/* Reports the digest. */
	return value;
}

/*
 * Drains short immutable copies before the serialized writer reuses their
 * backing.
 */
static void
journal_wait_readers(
	struct ufs_mount_state *ms)
{
	int busy;

	/*
	 * Readers release their pins without acquiring the writer's journal
	 * mutex.
	 */
	for (;;) {
		/* Asks whether any reader still holds a view. */
		busy = ufs_journal_views_busy(&ms->journal);
		if (!busy)
			break;

		sched_yield();
	}
}

/*
 * Reserves and accounts immutable redo storage before journal
 * recovery/admission.
 */
static int
journal_image_alloc(
	struct ufs_mount_state *ms)
{
	struct kern_pmem memory;
	int released;
	int error;

	/*
	 * Obtains backing without holding a metadata or journal mutation lock.
	 */
	kern_memset(&memory, 0, sizeof(memory));

	/* Takes the physical memory the journal image lives in. */
	error = kern_pmem_alloc(UFS_JOURNAL_IMAGE_BYTES, KERN_PAGE_SIZE,
				&memory);
	if (error != 0 || kern_pmem_to_kernel(memory.paddr) == NULL) {
		/*
		 * Gives the memory back when it is not the size that was asked
		 * for.
		 */
		if (memory.size != 0) {
			released = kern_pmem_free(&memory);
			if (released != 0)
				KERN_FATAL("ufs journal rollback failed");
		}

		/* Failed. */
		return ENOMEM;
	}

	/*
	 * Charges the allocator's complete rounded backing to shared metadata
	 * memory.
	 */

	/* Charges the image against the metadata cache budget. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_META, memory.size, 0);
	if (error != 0) {
		/* Gives the memory back when the budget refused it. */
		released = kern_pmem_free(&memory);
		if (released != 0)
			KERN_FATAL("ufs journal reservation rollback failed");

		/* Failed. */
		return error;
	}

	cache_memory_commit(CACHE_MEMORY_BUF_META, memory.size);
	ms->journal_memory = memory;

	/* Publishes the image to the journal. */
	error = ufs_journal_bind_image(&ms->journal, kern_pmem_to_kernel(memory.paddr),
				       memory.size);
	if (error != 0)
		journal_image_free(ms);

	/*
	 * Reports a complete immutable-image owner or a fully unwound failure.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases backing only after the mount owner has excluded every journal
 * caller.
 */
static void
journal_image_free(
	struct ufs_mount_state *ms)
{
	size_t bytes;
	int released;

	/*
	 * Failed mount recovery may retain durable redo, but has no admitted
	 * readers.
	 */

	/* The size the image was charged against the cache budget for. */
	bytes = ms->journal_memory.size;
	if (bytes == 0)
		return;
	ufs_journal_views_close(&ms->journal);
	journal_wait_readers(ms);

	/* A memory release that fails leaves the budget charged. */
	released = kern_pmem_free(&ms->journal_memory);
	if (released != 0)
		KERN_FATAL("ufs journal backing release failed");
	cache_memory_release(CACHE_MEMORY_BUF_META, bytes);
	kern_memset(&ms->journal_memory, 0, sizeof(ms->journal_memory));
	ms->journal.image = NULL;
	ms->journal.image_valid = 0;
}

/* Finds the journal a volume carries, and replays it. */
static int
journal_discover(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct ufs_journal_io io;
	uint8_t locator[UFS_SECTOR_SIZE];
	uint64_t end = ms->super.size << ms->super.fsbtodb;
	uint64_t start;
	uint32_t sectors;
	uint32_t version;
	uint32_t stored_digest;
	uint32_t computed_digest;
	uint64_t disk_sectors;
	int old_signature;
	int signature;
	int error;

	/* A volume too small to hold the locator carries no journal. */
	disk_sectors = ufs_disk_sectors(mountp->m_disk);
	if (end >= disk_sectors)
		return 0;

	/* Reads the last sector, where the locator lives. */
	error = observed_disk_read(mountp->m_disk, end, 1, locator);
	if (error != 0)
		return error;

	/* Compares the sector against the old and the current signature. */
	old_signature = kern_memcmp(locator, "ZUJ", 3);
	signature = kern_memcmp(locator, "ZUJ2", 4);

	/* Refuses a journal written by a version this driver cannot read. */
	if (old_signature == 0 && signature != 0)
		return EINVAL;

	/* A sector without the signature carries no journal. */
	if (signature != 0)
		return 0;

	/* The format version the locator was written by. */
	version = locator_get32(locator + 4);
	if (version != 2U) {
		/* Failed. */
		return EINVAL;
	}

	/* The volume position the locator says it describes. */
	start = locator_get64(locator + 12);
	if (start != end) {
		/* Failed. */
		return EINVAL;
	}

	/* The checksum that covers the rest of the locator. */
	stored_digest = locator_get32(locator + 24);
	computed_digest = locator_digest(locator, 24);
	if (stored_digest != computed_digest) {
		/* Failed. */
		return EINVAL;
	}

	/* The number of sectors the journal spans. */
	sectors = locator_get32(locator + 8);

	/* A journal shorter than its own bookkeeping cannot work. */
	if (sectors < 18U) {
		/* Failed. */
		return EINVAL;
	}

	/* Nor can one that would reach past the end of the volume. */
	if ((uint64_t)sectors + 1U > disk_sectors - end) {
		/* Failed. */
		return EINVAL;
	}
	ms->journal_io.disk = mountp->m_disk;
	ms->journal_io.lost = disk_flush_lost(mountp->m_disk);
	io.context = &ms->journal_io;
	io.read = journal_read;
	io.write = journal_write;
	io.flush = journal_flush;

	/* Publishes the journal the locator described. */
	error = ufs_journal_init(&ms->journal, &io, end + 1U, sectors, end);
	if (error == 0)
		error = journal_image_alloc(ms);
	if (error == 0) {
		ms->journal_enabled = 1;
		error = ufs_journal_replay(&ms->journal);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Finds the snapshot a volume carries, and opens it. */
static int
snapshot_discover(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct ufs_journal_io io;
	uint8_t locator[UFS_SECTOR_SIZE];
	uint64_t end = ms->super.size << ms->super.fsbtodb, cursor = end;
	uint64_t start;
	uint32_t sectors;
	uint32_t max_records;
	uint32_t version;
	uint32_t stored_digest;
	uint32_t computed_digest;
	size_t map_count;
	uint64_t disk_sectors;
	int signature;
	int error;

	/* A volume too small to hold the locator carries no snapshot. */
	disk_sectors = ufs_disk_sectors(mountp->m_disk);
	if (end >= disk_sectors)
		return 0;

	/* Reads the last sector, where the locator lives. */
	error = observed_disk_read(mountp->m_disk, end, 1, locator);
	if (error != 0)
		return error;

	/* Compares the sector against the journal signature. */
	signature = kern_memcmp(locator, "ZUJ2", 4);

	/* A journal locator sits in front of the snapshot one. */
	if (signature == 0) {
		/* The format version the journal locator was written by. */
		version = locator_get32(locator + 4);
		if (version != 2U) {
			/* Failed. */
			return EINVAL;
		}

		/* The volume position that locator says it describes. */
		start = locator_get64(locator + 12);
		if (start != end) {
			/* Failed. */
			return EINVAL;
		}

		/* The number of sectors the journal spans. */
		sectors = locator_get32(locator + 8);

		/* A journal reaching past the volume names nothing real. */
		if (sectors > disk_sectors - end - 1U) {
			/* Failed. */
			return EINVAL;
		}

		/* Steps back over the journal to reach the snapshot locator. */
		cursor = end + 1U + sectors;
	}

	/* A locator pointing past the volume names nothing. */
	if (cursor >= disk_sectors)
		return 0;

	/* Reads the sector the locator points at. */
	error = observed_disk_read(mountp->m_disk, cursor, 1, locator);
	if (error != 0)
		return error;

	/* Compares the sector against the snapshot locator signature. */
	signature = kern_memcmp(locator, "ZSL1", 4);

	/* A sector without the signature carries no snapshot. */
	if (signature != 0)
		return 0;

	/* The format version the locator was written by. */
	version = locator_get32(locator + 4);
	if (version != 1U) {
		/* Failed. */
		return EINVAL;
	}

	/* The volume position the locator says it sits at. */
	start = locator_get64(locator + 16);
	if (start != cursor) {
		/* Failed. */
		return EINVAL;
	}

	/* The end of the file system the snapshot was taken against. */
	start = locator_get64(locator + 24);
	if (start != end) {
		/* Failed. */
		return EINVAL;
	}

	/* The checksum that covers the rest of the locator. */
	stored_digest = locator_get32(locator + 32);
	computed_digest = locator_digest(locator, 32);
	if (stored_digest != computed_digest) {
		/* Failed. */
		return EINVAL;
	}

	/* The number of sectors the snapshot area spans. */
	sectors = locator_get32(locator + 8);

	/* An area too small to hold a control sector and one record. */
	if (sectors < 3U) {
		/* Failed. */
		return EINVAL;
	}

	/* Nor may the area reach past the end of the volume. */
	if ((uint64_t)sectors + 1U > disk_sectors - cursor) {
		/* Failed. */
		return EINVAL;
	}
	max_records = (sectors - 1U) / 2U;

#if SIZE_MAX == UINT32_MAX
	/* Refuses a record count whose map could not be allocated. */
	if (max_records > SIZE_MAX / (2U * sizeof(*ms->snapshot_map)))
		return EOVERFLOW;
#endif

	map_count = (size_t)max_records * 2U;
	ms->snapshot_map = kern_calloc(map_count, sizeof(*ms->snapshot_map));

	/* Gives up before publishing anything when there is no map. */
	if (ms->snapshot_map == NULL)
		return ENOMEM;
	ms->snapshot_io.disk = mountp->m_disk;
	ms->snapshot_io.lost = disk_flush_lost(mountp->m_disk);
	io.context = &ms->snapshot_io;
	io.read = journal_read;
	io.write = journal_write;
	io.flush = journal_flush;

	/* Publishes the snapshot the locator described. */
	error = ufs_snapshot_init(&ms->snapshot, &io, end, cursor + 1U,
				  sectors, ms->snapshot_map, map_count);
	if (error == 0)
		error = ufs_snapshot_open(&ms->snapshot);
	if (error != 0) {
		kern_free(ms->snapshot_map);
		ms->snapshot_map = NULL;

		/* Failed. */
		return error;
	}

	ms->snapshot_available = 1;

	/* Succeeded. */
	return 0;
}

/* Writes sectors, preserving what a snapshot still needs. */
static int
write_sectors_impl(
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer,
	const struct io_context *context,
	enum ufs_write_kind kind)
{
	struct ufs_mount_state *ms;
	int snapshot_locked = 0;
	int error;

	/* A write that names no mount has no snapshot state to consult. */
	ms = NULL;
	if (mountp != NULL)
		ms = mountp->m_data;

	/* A snapshot has to keep the old contents of what is overwritten. */
	if (ms != NULL && ms->snapshot_available) {
		mutex_lock(&ms->snapshot_lock);
		snapshot_locked = 1;
		ms->snapshot_io.context = context;
		error = ufs_snapshot_preserve(&ms->snapshot, lba, count);
		ms->snapshot_io.context = NULL;

		/* Reports why the old contents could not be preserved. */
		if (error != 0) {
			mutex_unlock(&ms->snapshot_lock);

			/* Failed: nothing has been written yet. */
			return error;
		}
	}

	/* The batched journal takes the write into its running transaction. */
	if (ms != NULL && ms->j3.active) {
		error = j3_write(ms, mountp, lba, count, buffer, context, kind);

		/* Releases the snapshot hold the preservation took. */
		if (snapshot_locked)
			mutex_unlock(&ms->snapshot_lock);

		/* Reports why the journal could not take the write. */
		if (error != 0)
			return error;

		/* Succeeded: the journal holds the write. */
		return 0;
	}

	/*
	 * A journalled volume checkpoints before writing outside the journal.
	 */
	if (ms != NULL && ms->journal_enabled) {
		mutex_lock(&ms->journal_lock);

		/* Runs the checkpoint the write has to follow. */
		error = journal_checkpoint_locked(mountp);
		if (error == 0) {
			journal_wait_readers(ms);
			ms->journal_io.context = context;
			error = ufs_journal_commit(&ms->journal, lba,
						   buffer, count);
			ms->journal_io.context = NULL;
		}
		if (error != 0 && ms->journal.poisoned)
			stop_writing(mountp, "a journal commit failed", error);
		mutex_unlock(&ms->journal_lock);

		/* Releases the snapshot hold the preservation took. */
		if (snapshot_locked)
			mutex_unlock(&ms->snapshot_lock);

		/* Failed: reports why the checkpoint could not run. */
		return error;
	}

	io_stats_record(IO_UFS_WRITE, (uint64_t)count * UFS_SECTOR_SIZE);

	error = disk_sector_transfer(mountp->m_disk, lba, count, (void *)buffer,
				     1, 0, context);

	/* Releases the snapshot hold the preservation took. */
	if (snapshot_locked)
		mutex_unlock(&ms->snapshot_lock);

	/* Reports how the write itself went. */
	return error;
}

/* Retains the logical write owner across snapshot and journal completion. */
static int
write_sectors_context(
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer,
	const struct io_context *context)
{
	struct io_context child;
	int error;

	/*
	 * Opens an ordered child context, so the sectors are written in order.
	 */
	error = io_context_child(&child, context, IO_CONTEXT_ORDERED);
	if (error != 0)
		return error;

	/* Metadata is no file's content, whatever context the caller passed. */
	child.content_owner = 0;

	/* Writes the sectors inside the mount's write epoch. */
	io_epoch_begin(&mountp->m_write_epoch);
	error = write_sectors_impl(mountp, lba, count, buffer, &child, UFS_WRITE_METADATA);
	io_epoch_end(&mountp->m_write_epoch);

	/* Tells the recovery of an orphan that the device failed it. */
	orphan_note_device_error(state(mountp), error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes file content, which a batched journal does not carry, in the
 * caller's ordering context.  owner names the file the bytes are of
 * (content_owner()), or is 0 for bytes that are no file's content.  kind is
 * UFS_WRITE_CONTENT, or UFS_WRITE_CONTENT_REFUSABLE for a write that may
 * report ENOMEM instead of going past the cache.
 */
static int
write_content_sectors_context(
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer,
	const struct io_context *context,
	uint64_t owner,
	enum ufs_write_kind kind)
{
	struct io_context child;
	int error;

	/* Opens an ordered child context, so the sectors are written in order. */
	error = io_context_child(&child, context, IO_CONTEXT_ORDERED);
	if (error != 0)
		return error;

	/* Tells the buffer cache whose content the bytes are. */
	child.content_owner = owner;

	/* Writes the sectors as content inside the mount's write epoch. */
	io_epoch_begin(&mountp->m_write_epoch);
	error = write_sectors_impl(mountp, lba, count, buffer, &child, kind);
	io_epoch_end(&mountp->m_write_epoch);

	/* Reports why the content could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the content is written. */
	return 0;
}

/* Writes sectors through the mount's own ordering context. */
static int
write_sectors(
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer)
{
	int error;

	/* Writes through a context of its own. */
	error =
		write_sectors_context(mountp, lba, count, buffer, NULL);

	/* Reports how the write went. */
	return error;
}

/* Names a file to the buffer cache, so that a bad sector of its data is the file's own loss. */
static uint64_t
content_owner(
	const struct inode *inode)
{
	uint64_t owner;

	/*
	 * A directory's or a symbolic link's blocks are the volume's own: they
	 * have no owner, and a write that keeps failing is the volume's.
	 */
	if (inode->i_type != INODE_REG)
		return 0;

	/* The generation tells the file from a later one given the same number. */
	owner = (uint64_t)info(inode)->generation << 32 | (uint32_t)inode->i_ino;

	/* Succeeded: the file's name in the cache. */
	return owner;
}

/*
 * Records the content the buffer cache gave up against the files it was of,
 * and against the volume.  It looks the inodes up, so no mount lock is held.
 */
static void
content_lost(
	struct mount *mountp,
	const struct disk_tries *tries)
{
	const struct disk_lost *lost;
	struct inode *inode;
	uint32_t number;
	uint32_t generation;
	unsigned index;
	int error;

	/* Tells of each run of blocks given up. */
	for (index = 0; index < tries->lost_count; index++) {
		lost = &tries->lost[index];
		number = (uint32_t)lost->owner;
		generation = (uint32_t)(lost->owner >> 32);

		/*
		 * The loss is kept for the file before the file is looked up:
		 * one that is being loaded meanwhile finds it there.
		 */
		inode = NULL;
		error = ENOENT;
		if (lost->owner != IO_CONTENT_UNKNOWN) {
			lost_file_keep(state(mountp), number, generation, lost->error);
			error = inode_get(mountp, (ino_t)number, &inode);
		}

		/* A file in memory is told now. */
		if (error == 0) {
			lost_file_tell(inode);
			inode_release(inode);
		}

		/* The volume is told too, so that the next sync of it says so. */
		if (io_error_record != NULL)
			io_error_record(&mountp->m_write_error, lost->error);

		/* Content whose file could not be kept track of names no inode. */
		if (lost->owner == IO_CONTENT_UNKNOWN) {
			kern_logf("ufs: %s: %u blocks of a file that cannot be told, at block %llu of the device, given up, as they could not be written (error %d)\n",
				  mountp->m_disk->d_name,
				  (unsigned)lost->count,
				  (unsigned long long)lost->block,
				  lost->error);
			continue;
		}

		/* Names what was given up. */
		kern_logf("ufs: %s: %u blocks of inode %llu at block %llu of the device given up, as they could not be written (error %d)\n",
			  mountp->m_disk->d_name,
			  (unsigned)lost->count,
			  (unsigned long long)number,
			  (unsigned long long)lost->block,
			  lost->error);
	}
}

/* Keeps a loss of content of a file until the file can be told. */
static void
lost_file_keep(
	struct ufs_mount_state *ms,
	uint32_t number,
	uint32_t generation,
	int error)
{
	struct ufs_lost_file *entry;
	unsigned long irq;
	unsigned index;
	unsigned place;

	irq = spin_lock_irqsave(&ms->lost_lock);

	/* Looks for the file's own entry, or else for a free one. */
	place = UFS_LOST_FILES;
	for (index = 0; index < UFS_LOST_FILES; index++) {
		entry = &ms->lost_files[index];
		if (entry->error == 0) {
			if (place == UFS_LOST_FILES)
				place = index;
			continue;
		}
		if (entry->number == number && entry->generation == generation) {
			place = index;
			break;
		}
	}

	/* A full table gives up one entry, each in its turn; the volume's record still has that failure. */
	if (place == UFS_LOST_FILES) {
		place = ms->lost_next;
		ms->lost_next = (ms->lost_next + 1U) % UFS_LOST_FILES;
	}

	/* Notes the file and why its content was lost. */
	entry = &ms->lost_files[place];
	entry->number = number;
	entry->generation = generation;
	entry->error = error;

	spin_unlock_irqrestore(&ms->lost_lock, irq);
}

/*
 * Records a kept loss of content against the file it is of, which is in
 * memory now.  A later file given the number is not told: its generation is
 * another one.
 */
static void
lost_file_tell(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_lost_file *entry;
	unsigned long irq;
	unsigned index;
	int error;

	/* Takes the file's entry out of the table. */
	ms = state(inode->i_mount);
	error = 0;
	irq = spin_lock_irqsave(&ms->lost_lock);

	for (index = 0; index < UFS_LOST_FILES; index++) {
		entry = &ms->lost_files[index];
		if (entry->error == 0)
			continue;
		if (entry->number != (uint32_t)inode->i_ino)
			continue;
		if (entry->generation != info(inode)->generation)
			continue;
		error = entry->error;
		entry->error = 0;
		break;
	}

	spin_unlock_irqrestore(&ms->lost_lock, irq);

	/* Nothing of the file was lost. */
	if (error == 0)
		return;

	/* The next fsync() of the file says so, and the next msync() of a mapping of it. */
	if (io_error_record != NULL)
		io_error_record(&inode->i_write_error, error);
	if (vm_object_content_lost != NULL)
		vm_object_content_lost(inode, error);
}

/* Takes the private state this driver keeps beside a mount. */
static struct ufs_mount_state *
state(
	const struct mount *mountp)
{
	/* A mount that has gone away carries no state. */
	if (mountp == NULL)
		return NULL;

	/* Reports the state this mount was given when it was set up. */
	return mountp->m_data;
}

/*
 * Refuses every later write to the volume, and says why the first time.
 *
 * A volume stops taking writes when a rollback, a quota credit or a journal
 * step leaves its on-disk state uncertain, since a later write would build
 * on that state.  Until the next mount the volume answers EROFS, and
 * without this report nothing says why.  Only the transition is
 * reported, so a volume that keeps failing does not flood the log.
 */
static void
stop_writing(
	struct mount *mountp,
	const char *reason,
	int error)
{
	struct ufs_mount_state *ms;
	const char *volume;
	int was_writable;

	/* A mount that has gone away has nothing left to stop. */
	ms = state(mountp);
	if (ms == NULL)
		return;

	/* A volume already refusing writes has been reported. */
	was_writable = j3_writable(ms);
	if (!was_writable)
		return;

	/*
	 * Records the stop against the mount, so that the next sync(2),
	 * unmount or shutdown says once that something was lost, whoever met
	 * the failure: the flusher's commit has no caller to tell.  The record
	 * comes before the flag, so that a sync that finds the volume stopped
	 * finds the record too.
	 */
	if (io_error_record != NULL)
		io_error_record(&mountp->m_write_error, EIO);

	/*
	 * Clears the flag every write path tests before it touches the disk.
	 * No wait queue of the journal is touched without its lock: whatever
	 * waits on the gate or the worker sees the stop within
	 * J3_GATE_POLL_MS.  The reserve's queue has a lock of its own.
	 */
	was_writable = __atomic_exchange_n(&ms->writable, 0, __ATOMIC_ACQ_REL);

	/* Another thread stopped it meanwhile, and says so. */
	if (!was_writable)
		return;

	/* A begin waiting for lines sees the stop at once. */
	buf_reserve_wake(ms->j3.reserve);

	/* Names the disk the volume lives on. */
	volume = "(no disk)";
	if (mountp->m_disk != NULL)
		volume = mountp->m_disk->d_name;

	/* Reports the transition and its cause. */
	kern_logf("ufs: %s: the volume refuses writes until it is mounted again: %s (error %d)\n",
		  volume,
		  reason,
		  error);
}

/* Takes the private inode this driver keeps beside a kernel one. */
static struct ufs_inode_info *
info(
	const struct inode *inode)
{
	/* The generic inode is embedded first, so the two convert directly. */
	return (struct ufs_inode_info *)(uintptr_t)inode;
}

/*
 * Copies a fully covered committed image without joining checkpoint device I/O.
 */
static int
journal_read_image(
	struct ufs_mount_state *ms,
	uint64_t first,
	uint32_t count,
	void *buffer)
{
	struct ufs_journal_view view = {0};
	int error;

	/*
	 * Acquires a generation whose storage cannot be retired underneath the
	 * copy.
	 */
	if (!ms->journal_enabled)
		return ENOENT;

	/* Takes a view of the pending group, if there is one. */
	error = ufs_journal_view_acquire(&ms->journal, &view);
	if (error != 0)
		return error;
	error = ufs_journal_view_copy(&view, first, count, buffer);
	ufs_journal_view_release(&view);

	/*
	 * Releases before any caller falls back to the serialized home-read
	 * path.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads metadata at any sector granularity through the committed redo owner. */
static int
read_metadata_sectors(
	struct mount *mountp,
	uint64_t first,
	uint32_t count,
	void *buffer)
{
	struct ufs_mount_state *ms;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* A volume whose journal was discarded after a stop reads nothing (j3_discard). */
	if (ms->j3.read_poisoned)
		return EIO;

	/* A pending group holds the current contents of these sectors. */
	error = journal_read_image(ms, first, count, buffer);
	if (error != ENOENT)
		return error;

	/* Only a journalled volume can have a pending group. */
	if (ms->journal_enabled)
		mutex_lock(&ms->journal_lock);

	/*
	 * A group that no longer covers the sectors sends the read to the disk.
	 */
	if (ms->journal_enabled &&
	    (ms->journal.pending_sequence != 0 || ms->journal.poisoned)) {
		error = ufs_journal_read(&ms->journal, first, count,
					 buffer);
	} else {
		error = observed_disk_read(mountp->m_disk, first, count,
					   buffer);
	}

	/* A journalled volume reads metadata through the journal. */
	if (ms->journal_enabled)
		mutex_unlock(&ms->journal_lock);

	/* Tells the recovery of an orphan that the device failed it. */
	orphan_note_device_error(ms, error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads one file system block off the volume. */
static int
read_block(
	struct mount *mountp,
	uint64_t fragment,
	void *buffer)
{
	int error;
	const struct ufs_super *s = &state(mountp)->super;

	/* A fragment of zero names a hole, which reads as zeroes. */
	if (fragment == 0) {
		kern_memset(buffer, 0, s->bsize);

		/* Succeeded. */
		return 0;
	}

	/* Refuses a fragment that reaches past the end of the volume. */
	if (fragment >= s->size || s->frag > s->size - fragment)
		return EIO;

	/* Reads the sectors the fragment covers. */
	error =
		read_metadata_sectors(mountp, fragment << s->fsbtodb,
				      s->bsize / UFS_SECTOR_SIZE, buffer);

	/* Reports how the read went. */
	return error;
}

/* Writes one file system block to the volume. */
static int
write_block(
	struct mount *mountp,
	uint64_t fragment,
	const void *buffer)
{
	int error;
	const struct ufs_super *s = &state(mountp)->super;

	/* Refuses a fragment that names no block of this volume. */
	if (fragment == 0 || fragment >= s->size ||
	    s->frag > s->size - fragment) {
		/* Failed. */
		return EIO;
	}

	/* Writes the sectors the fragment covers. */
	error = write_sectors(mountp,
			      (uint64_t)fragment << s->fsbtodb,
			      s->bsize / UFS_SECTOR_SIZE,
			      buffer);

	/* Reports how the write went. */
	return error;
}

/*
 * Counts populated content blocks separately from metadata operations.  A
 * page no write has reached yet reads as zeroes, like a hole; map, when it
 * is given, takes those pages.
 */
static int
read_content_block(
	struct mount *mountp,
	uint64_t fragment,
	void *buffer,
	uint32_t *map)
{
	struct buf_reserve_use use;
	uint32_t unwritten;
	int error;
	const struct ufs_super *s = &state(mountp)->super;

	/* A fragment outside the volume reads as a hole rather than failing. */
	unwritten = 0;
	if (fragment != 0 && fragment < s->size &&
	    s->frag <= s->size - fragment) {
		io_stats_record(IO_UFS_CONTENT_READ, s->bsize);
		unwritten = ufs_unwritten_map(state(mountp), fragment << s->fsbtodb, s->bsize / UFS_SECTOR_SIZE);
	}
	if (map != NULL)
		*map = unwritten;

	/* Reads the block the fragment names; a file's bytes take no reserved line. */
	buf_reserve_enter(&use, NULL, BUF_RESERVE_OPERATION);
	if (unwritten != 0) {
		error = read_content_lines(mountp, fragment, buffer, unwritten);
	} else {
		error = read_block(mountp, fragment, buffer);
		if (error == ENOMEM && state(mountp)->j3.active)
			error = read_content_lines(mountp, fragment, buffer, 0);
	}
	buf_reserve_leave(&use);

	/* Reports how the read went. */
	return error;
}

/*
 * Reads a block of a file a line of the leaf disk at a time, when the cache
 * refused a line of it: each through the cache, and past it only a line the
 * cache is refused.  A line the cache holds may be newer than the disk, so
 * the block is never read past the cache whole.  The pages of map are zeroes
 * and are not read.
 */
static int
read_content_lines(
	struct mount *mountp,
	uint64_t fragment,
	void *buffer,
	uint32_t map)
{
	const struct ufs_super *s;
	uint8_t *bytes;
	uint64_t sector;
	uint32_t count;
	uint32_t done;
	uint32_t piece;
	uint32_t before;
	uint32_t after;
	int error;

	s = &state(mountp)->super;
	bytes = buffer;
	sector = fragment << s->fsbtodb;
	count = s->bsize / UFS_SECTOR_SIZE;

	/* Takes the block's lines one at a time. */
	for (done = 0; done < count; done += piece) {
		error = ufs_line_bounds(mountp->m_disk, sector + done, &before, &after);
		if (error != 0)
			return error;
		piece = count - done;
		if (piece > after)
			piece = after;

		/* A page of the map is zeroes. */
		if ((map & ((uint32_t)1U << (done / UFS_ORDERED_PAGE_SECTORS))) != 0) {
			kern_memset(bytes + (size_t)done * UFS_SECTOR_SIZE, 0, (size_t)piece * UFS_SECTOR_SIZE);
			continue;
		}

		/* Through the cache, and past it only when it refuses the line. */
		error = read_metadata_sectors(mountp, sector + done, piece, bytes + (size_t)done * UFS_SECTOR_SIZE);
		if (error == ENOMEM)
			error = ufs_read_line_beneath(mountp, sector + done, piece, bytes + (size_t)done * UFS_SECTOR_SIZE);
		if (error != 0)
			return error;
	}

	/* Succeeded: the block is read. */
	return 0;
}

/*
 * Reports how many sectors of the line of the leaf disk that holds a sector
 * lie before it, and how many from it to the line's end.
 */
static int
ufs_line_bounds(
	struct disk *disk,
	uint64_t sector,
	uint32_t *before,
	uint32_t *after)
{
	struct disk *leaf;
	uint64_t mapped;
	uint64_t at;
	uint32_t per_block;
	uint32_t line_sectors;
	int error;

	/* Where the sector falls on the leaf disk. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;
	error = disk_resolve_range(disk, sector / per_block, 1U, &leaf, &mapped);
	if (error != 0)
		return error;

	/* A line is a page of the leaf disk, and no block of a disk is larger (disk_sector_supported()). */
	at = mapped * per_block + sector % per_block;
	line_sectors = KERN_PAGE_SIZE / UFS_SECTOR_SIZE;
	*before = (uint32_t)(at % line_sectors);
	*after = line_sectors - *before;

	/* Succeeded. */
	return 0;
}

/*
 * Reads sectors of one line of the leaf disk past the cache, when the cache
 * is refused the line: it holds no copy of the line then, or a clean one once
 * written back, so the device has its newest bytes.  Only the owner of the
 * sectors (under its inode's locks) may ask, so that no write of them comes
 * meanwhile.
 */
static int
ufs_read_line_beneath(
	struct mount *mountp,
	uint64_t sector,
	uint32_t count,
	void *buffer)
{
	struct ufs_mount_state *ms;
	uint64_t block;
	uint32_t blocks;
	int error;

	/* A volume whose journal was discarded after a stop reads nothing. */
	ms = state(mountp);
	if (ms->j3.read_poisoned)
		return EIO;

	/* Writes back what a line holds meanwhile, then reads beneath it. */
	ufs_sector_blocks(mountp->m_disk, sector, count, &block, &blocks);
	error = buf_direct_prepare(mountp->m_disk, block, blocks, 0);
	if (error == 0) {
		io_stats_record(IO_UFS_READ, (uint64_t)count * UFS_SECTOR_SIZE);
		error = disk_sector_transfer(mountp->m_disk, sector, count, buffer, 0, 1, NULL);
	}

	/* Tells the recovery of an orphan that the device failed it. */
	orphan_note_device_error(ms, error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes one block of file content to the volume. */
static int
write_content_block(
	struct mount *mountp,
	uint64_t fragment,
	const void *buffer,
	uint64_t owner)
{
	int error;
	const struct ufs_super *s = &state(mountp)->super;

	/* Refuses a fragment that names no block of this volume. */
	if (fragment == 0 || fragment >= s->size ||
	    s->frag > s->size - fragment) {
		/* Failed. */
		return EIO;
	}

	/* Counts the block among the content writes. */
	io_stats_record(IO_UFS_CONTENT_WRITE, s->bsize);

	/* Writes the block the fragment names as content. */
	error = write_content_sectors_context(mountp,
					      (uint64_t)fragment << s->fsbtodb,
					      s->bsize / UFS_SECTOR_SIZE,
					      buffer,
					      NULL,
					      owner,
					      UFS_WRITE_CONTENT);
	if (error != 0)
		return error;

	/* Succeeded: the block is written. */
	return 0;
}

/* Writes one block of content in the caller's ordering context. */
static int
write_content_context(
	struct mount *mountp,
	uint64_t fragment,
	const void *buffer,
	const struct io_context *context,
	uint64_t owner)
{
	int error;
	const struct ufs_super *super;

	/* Takes the geometry the fragment is measured against. */
	super = &state(mountp)->super;
	if (fragment == 0 ||
	    fragment >= super->size ||
	    super->frag > super->size - fragment) {
		/* Failed. */
		return EIO;
	}
	io_stats_record(IO_UFS_CONTENT_WRITE, super->bsize);

	/* Writes the sectors the fragment covers. */
	error = write_content_sectors_context(
		mountp,
		fragment << super->fsbtodb,
		super->bsize / UFS_SECTOR_SIZE,
		buffer,
		context,
		owner,
		UFS_WRITE_CONTENT);
	if (error != 0)
		return error;

	/* Succeeded: the block is written. */
	return 0;
}

/*
 * Writes the pages of a block that a write of amount bytes at within
 * touches, and leaves the others to their own write.
 */
static int
write_content_pages(
	struct mount *mountp,
	uint64_t fragment,
	const uint8_t *block,
	size_t within,
	size_t amount,
	const struct io_context *context,
	uint64_t owner)
{
	int error;
	const struct ufs_super *super;
	size_t from;
	size_t to;

	/* Takes the geometry the fragment is measured against. */
	super = &state(mountp)->super;
	if (fragment == 0 ||
	    fragment >= super->size ||
	    super->frag > super->size - fragment) {
		/* Failed. */
		return EIO;
	}

	/* Rounds the bytes out to whole pages of the block. */
	from = within - within % KERN_PAGE_SIZE;
	to = within + amount + KERN_PAGE_SIZE - 1U;
	to -= to % KERN_PAGE_SIZE;
	io_stats_record(IO_UFS_CONTENT_WRITE, to - from);

	/* Writes the sectors of those pages. */
	error = write_content_sectors_context(
		mountp,
		(fragment << super->fsbtodb) + from / UFS_SECTOR_SIZE,
		(uint32_t)((to - from) / UFS_SECTOR_SIZE),
		block + from,
		context,
		owner,
		UFS_WRITE_CONTENT);
	if (error != 0)
		return error;

	/* Succeeded: the pages are written. */
	return 0;
}

/* Asks whether one bit of a bitmap is set. */
static int
bit_test(
	const uint8_t *map,
	uint32_t bit)
{
	/* The map is a bit per object, eight to a byte. */
	return (map[bit >> 3] & (uint8_t)(1U << (bit & 7U))) != 0;
}

/* Sets one bit of a bitmap. */
static void
bit_set(
	uint8_t *map,
	uint32_t bit)
{
	map[bit >> 3] |= (uint8_t)(1U << (bit & 7U));
}

/* Clears one bit of a bitmap. */
static void
bit_clear(
	uint8_t *map,
	uint32_t bit)
{
	map[bit >> 3] &= (uint8_t)~(1U << (bit & 7U));
}

/* Asks whether every fragment of the block at fragment is free in a group's map. */
static int
cg_block_free(
	const uint8_t *map,
	uint32_t fragment,
	uint32_t frag)
{
	uint32_t n;
	int free_bit;

	/* Looks at each fragment of the block in turn. */
	for (n = 0; n < frag; n++) {
		/* A used fragment means the block cannot be taken. */
		free_bit = bit_test(map, fragment + n);
		if (!free_bit)
			return 0;
	}

	/* Succeeded: the whole block is free. */
	return 1;
}

/*
 * Finds the first whole free block of a group's free map from start, a
 * fragment on the group's block grid, to end, and counts the free blocks
 * that follow it unbroken, up to want.  Reports that count with the
 * block's fragment in found, or zero when the range has no free block.
 */
static uint32_t
cg_free_blocks(
	const struct ufs_super *super,
	const uint8_t *map,
	uint32_t start,
	uint32_t end,
	uint32_t want,
	uint32_t *found)
{
	uint32_t fragment;
	uint32_t count;
	int bytewise;
	int free_block;

	/*
	 * A block of eight fragments that starts on a byte boundary is one
	 * byte of the map, all of whose bits are set when it is free.
	 */
	bytewise = 0;
	if (super->frag == 8U && start % 8U == 0)
		bytewise = 1;

	/* Walks the blocks for the first one with every fragment free. */
	for (fragment = start;
	     fragment < end && super->frag <= end - fragment;
	     fragment += super->frag) {
		if (bytewise) {
			/* The block's byte says it at once. */
			free_block = 0;
			if (map[fragment >> 3] == 0xffU)
				free_block = 1;
		} else {
			/* The block's fragments are asked one by one. */
			free_block = cg_block_free(map, fragment, super->frag);
		}
		if (free_block)
			break;
	}

	/* The range has no whole free block left. */
	if (fragment >= end || super->frag > end - fragment)
		return 0;

	/* Counts the free blocks that follow it, up to the number wanted. */
	count = 1;
	while (count < want &&
	       super->frag <= end - fragment - count * super->frag) {
		/* A block with a used fragment ends the run. */
		free_block = cg_block_free(map, fragment + count * super->frag, super->frag);
		if (!free_block)
			break;

		count++;
	}

	*found = fragment;

	/* Succeeded: the run's length in blocks. */
	return count;
}

/*
 * Reports where an allocation run's search of a group starts: where the
 * last run in the same group ended, when that is inside the group and on
 * its block grid from base, and otherwise base.
 */
static uint32_t
cg_search_start(
	const struct ufs_mount_state *ms,
	uint32_t cg,
	uint32_t base,
	uint32_t end)
{
	/* Another group starts from its beginning. */
	if (cg != ms->alloc_hint_cg)
		return base;

	/* A hint outside the group's data, or off its block grid, is not used. */
	if (ms->alloc_hint_fragment <= base ||
	    ms->alloc_hint_fragment >= end ||
	    (ms->alloc_hint_fragment - base) % ms->super.frag != 0)
		return base;

	/* Succeeded: the search resumes where the last run ended. */
	return ms->alloc_hint_fragment;
}

/* Reports the fragment a cylinder group begins at. */
static uint64_t
cgstart(
	const struct ufs_super *super,
	uint32_t cg)
{
	/* A cylinder group starts one group further in than the last. */
	return (uint64_t)cg * super->fpg + (uint64_t)super->cgoffset * (cg & ~super->cgmask);
}

/* Reports how many data fragments a cylinder group holds. */
static uint32_t
cg_ndblk(
	const struct ufs_super *super,
	uint32_t cg)
{
	uint64_t start;
	uint64_t remaining;

	start = cgstart(super, cg);

	/* A group that starts past the end of the volume holds nothing. */
	remaining = 0;
	if (start < super->size)
		remaining = super->size - start;

	/* A full group is the most this cylinder group can hold. */
	if (remaining > super->fpg)
		return super->fpg;

	/* The last group holds only what is left of the volume. */
	return (uint32_t)remaining;
}

/*
 * Names the cylinder groups a fragment can belong to, as FIRST up to END.
 *
 * Groups follow one another fpg fragments apart, so only the group the
 * fragment divided by fpg falls in can hold it; a volume grown to many groups
 * would otherwise be searched group by group for every block pointer.
 * A volume that staggers its group metadata (cgoffset under a cgmask that
 * leaves bits) moves where each group starts, so there every group is still
 * a candidate and the caller searches them all, as before.
 */
static void
cg_search_range(
	const struct ufs_super *super,
	uint64_t fragment,
	uint32_t *first,
	uint32_t *end)
{
	uint64_t group;

	/* A staggered volume leaves every group a candidate. */
	if (super->cgoffset != 0 && ~super->cgmask != 0U) {
		*first = 0;
		*end = super->ncg;
		return;
	}

	/* A fragment past the last group belongs to none of them. */
	group = fragment / super->fpg;
	if (group >= super->ncg) {
		*first = super->ncg;
		*end = super->ncg;
		return;
	}

	/* Otherwise the one group the fragment falls in is the only candidate. */
	*first = (uint32_t)group;
	*end = (uint32_t)group + 1U;
}

/*
 * Resolves the CG through immutable redo before considering cached home bytes.
 */
static int
load_cg_image(
	struct mount *mountp,
	uint32_t cg,
	uint64_t fragment)
{
	struct ufs_mount_state *ms;
	int cached;
	int error;

	/*
	 * Drops the home-view identity when committed redo supplies the working
	 * image.
	 */
	ms = state(mountp);

	/* A pending group holds the current contents of this group. */
	error = journal_read_image(ms, fragment << ms->super.fsbtodb,
				   ms->super.bsize / UFS_SECTOR_SIZE, ms->cg);
	if (error == 0) {
		buf_view_release(&ms->cg_view);
		io_stats_record(IO_UFS_CG_HIT, ms->super.bsize);

		/* Succeeded. */
		return 0;
	}

	/* A failure other than an absent group ends the read. */
	if (error != ENOENT)
		return error;

	/*
	 * Serializes uncovered/uncertain reads and cache identity with
	 * checkpoint writes.
	 */
	if (ms->journal_enabled)
		mutex_lock(&ms->journal_lock);

	/* A journalled volume reads the group through the journal. */
	if (ms->journal_enabled &&
	    (ms->journal.pending_sequence != 0 || ms->journal.poisoned)) {
		buf_view_release(&ms->cg_view);
		error = ufs_journal_read(
			&ms->journal, fragment << ms->super.fsbtodb,
			ms->super.bsize / UFS_SECTOR_SIZE, ms->cg);
	} else {
		/* Asks whether the cached group is still the one wanted. */
		cached = 0;
		if (ms->cg_valid && ms->active_cg == cg)
			cached = disk_view_matches(mountp->m_disk,
						   &ms->cg_view);

		if (cached) {
			io_stats_record(IO_UFS_CG_HIT, ms->super.bsize);

			/* The cached bytes are still the current ones. */
			error = 0;
		} else {
			buf_view_release(&ms->cg_view);
			io_stats_record(IO_UFS_CG_MISS, ms->super.bsize);
			io_stats_record(IO_UFS_READ, ms->super.bsize);

			/* Reads the group off the volume itself. */
			error = ufs_disk_read_view(mountp->m_disk,
						   fragment << ms->super.fsbtodb,
						   ms->super.bsize /
						   UFS_SECTOR_SIZE,
						   ms->cg, &ms->cg_view);
		}
	}

	/* A journalled volume keeps the image it read from. */
	if (ms->journal_enabled)
		mutex_unlock(&ms->journal_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Checks that a cylinder group header agrees with itself and the volume.
 *
 * The header says where its own bitmaps live inside the group block, so a
 * header that disagrees with itself would send every later map read outside
 * the buffer.  The offsets are therefore checked against each other, and the
 * free counts against the geometry, before anything reads through them.  The
 * checks are made in the order the fields depend on one another: a difference
 * of two offsets is only taken once they have been proved ordered.
 */
static int
cg_header_check(
	struct ufs_mount_state *ms,
	uint32_t cg,
	uint32_t ndblk)
{
	uint32_t inode_map_bytes;
	uint32_t free_map_bytes;
	uint32_t magic;
	uint32_t recorded_cg;
	uint32_t recorded_ndblk;
	uint32_t ndir;
	uint32_t nbfree;
	uint32_t nifree;
	uint32_t nffree;

	/* The magic number that marks the start of a cylinder group. */
	magic = ufs_get32(ms->cg, UFS_CG_MAGIC, ms->super.swapped);

	/* A group without its magic number means the volume is corrupt. */
	if (magic != UFS_CG_MAGIC_VALUE)
		return EINVAL;	/* Failed. */

	/* Which of the volume's groups the header says this one is. */
	recorded_cg = ufs_get32(ms->cg, UFS_CG_CGX, ms->super.swapped);

	/* A header naming another group is not the one that was read. */
	if (recorded_cg != cg)
		return EINVAL;	/* Failed. */

	/* How many data fragments the header says the group holds. */
	recorded_ndblk = ufs_get32(ms->cg, UFS_CG_NDBLK,
				   ms->super.swapped);

	/* That has to agree with what the volume geometry gives. */
	if (recorded_ndblk != ndblk)
		return EINVAL;	/* Failed. */

	/* The used-inode map has to start inside the group block. */
	if (ms->cg_iusedoff >= ms->super.bsize)
		return EINVAL;	/* Failed. */

	/* And the free-fragment map has to end inside it. */
	if (ms->cg_freeoff > ms->super.bsize)
		return EINVAL;	/* Failed. */

	/* Nothing the header describes may reach past the group size. */
	if (ms->cg_nextfreeoff > ms->super.cgsize)
		return EINVAL;	/* Failed. */

	/* The used-inode map comes before the free-fragment map. */
	if (ms->cg_iusedoff > ms->cg_freeoff)
		return EINVAL;	/* Failed. */

	/* One bit per inode of the group, which is what fits between them. */
	inode_map_bytes = (ms->super.ipg + 7U) / 8U;

	/* A map the room between the two offsets could not hold is wrong. */
	if (inode_map_bytes > ms->cg_freeoff - ms->cg_iusedoff)
		return EINVAL;	/* Failed. */

	/* The free-fragment map in turn comes before whatever follows it. */
	if (ms->cg_freeoff > ms->cg_nextfreeoff)
		return EINVAL;	/* Failed. */

	/* One bit per fragment of the group, which is what fits after it. */
	free_map_bytes = (ms->super.fpg + 7U) / 8U;

	/* A map that room could not hold is wrong in the same way. */
	if (free_map_bytes > ms->cg_nextfreeoff - ms->cg_freeoff)
		return EINVAL;	/* Failed. */

	/* How many of the group's inodes name directories. */
	ndir = ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);

	/* A group cannot hold more directories than it holds inodes. */
	if (ndir > ms->super.ipg)
		return EINVAL;	/* Failed. */

	/* How many of the group's inode numbers are still free. */
	nifree = ufs_get32(ms->cg, UFS_CG_NIFREE, ms->super.swapped);

	/* Nor can more of its inodes be free than it has. */
	if (nifree > ms->super.ipg)
		return EINVAL;	/* Failed. */

	/* How many whole blocks of the group are still free. */
	nbfree = ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);

	/* Nor more whole blocks than the data area is divided into. */
	if (nbfree > ndblk / ms->super.frag)
		return EINVAL;	/* Failed. */

	/* How many loose fragments outside those blocks are free. */
	nffree = ufs_get32(ms->cg, UFS_CG_NFFREE, ms->super.swapped);

	/* Nor more loose fragments than the data area holds at all. */
	if (nffree > ndblk)
		return EINVAL;	/* Failed. */

	/* And the two free counts together still have to fit in the group. */
	if ((uint64_t)nbfree * ms->super.frag + nffree > ndblk)
		return EINVAL;	/* Failed. */

	/* Succeeded. */
	return 0;
}

/* Reads one cylinder group into the mount buffer and checks it. */
static int
load_cg_locked(
	struct mount *mountp,
	uint32_t cg)
{
	struct ufs_mount_state *ms;
	uint32_t ndblk;
	uint64_t fragment;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* Refuses a group number this volume has not got. */
	if (cg >= ms->super.ncg)
		return EINVAL;

	/* The fragment the cylinder group starts at. */
	fragment = cgstart(&ms->super, cg) + ms->super.cblkno;

	/* A group starting past the end of the volume is not there. */
	if (fragment >= ms->super.size) {
		/* Failed. */
		return EINVAL;
	}

	/* Nor is one whose block would run off the end of the volume. */
	if (ms->super.frag > ms->super.size - fragment) {
		/* Failed. */
		return EINVAL;
	}

	/* Reads the group into the mount buffer. */
	error = load_cg_image(mountp, cg, fragment);
	if (error != 0) {
		ms->cg_valid = 0;

		/* Failed. */
		return error;
	}

	/* Nothing may be read through the buffer until it has been checked. */
	ms->cg_valid = 0;

	/* How many data fragments the geometry gives this group. */
	ndblk = cg_ndblk(&ms->super, cg);

	/* Where the used-inode map starts inside the group block. */
	ms->cg_iusedoff = ufs_get32(ms->cg, UFS_CG_IUSEDOFF,
				    ms->super.swapped);

	/* Where the free-fragment map starts, just past that map. */
	ms->cg_freeoff = ufs_get32(ms->cg, UFS_CG_FREEOFF,
				   ms->super.swapped);

	/* And where everything the group header describes ends. */
	ms->cg_nextfreeoff = ufs_get32(ms->cg, UFS_CG_NEXTFREEOFF,
				       ms->super.swapped);

	/* Refuses a header whose own fields do not hold together. */
	error = cg_header_check(ms, cg, ndblk);
	if (error != 0) {
		buf_view_release(&ms->cg_view);

		/* Failed. */
		return error;
	}

	ms->active_cg = cg;
	ms->cg_valid = 1;
	ms->cg_dirty = 0;

	/* Succeeded. */
	return 0;
}

/* Tests whether a pointer names a data block of this volume. */
static int
valid_inode_fragment(
	const struct ufs_super *super,
	uint64_t fragment)
{
	uint64_t start;
	uint32_t ndblk;
	uint32_t cg;
	uint32_t end;

	/* A fragment of zero names no block. */
	if (fragment == 0)
		return 1;

	/* Finds the cylinder group the fragment would live in. */
	cg_search_range(super, fragment, &cg, &end);
	for (; cg < end; cg++) {
		start = cgstart(super, cg);

		/* The data blocks of a group end where its metadata begins. */
		ndblk = cg_ndblk(super, cg);
		if (fragment >= start + super->dblkno &&
		    fragment < start + ndblk &&
		    super->frag <= start + ndblk - fragment) {
			/*
			 * Reports that the fragment names a block of this
			 * volume.
			 */
			return 1;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Builds the superblock image the volume totals are written in. */
static int
prepare_super_summaries(
	struct mount *mountp,
	uint8_t *buffer)
{
	struct ufs_mount_state *ms;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* Reads the superblock the summaries are written into. */
	error = read_metadata_sectors(mountp,
				      UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
				      UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE,
				      buffer);
	if (error == 0) {
		/* How many directories the whole volume holds. */
		ufs_put64(buffer, UFS_FS_CSTOTAL_NDIR,
			  ms->super.cstotal_ndir, ms->super.swapped);

		/* How many whole blocks of it are still free. */
		ufs_put64(buffer, UFS_FS_CSTOTAL_NBFREE,
			  ms->super.cstotal_nbfree, ms->super.swapped);

		/* How many inode numbers are still free. */
		ufs_put64(buffer, UFS_FS_CSTOTAL_NIFREE,
			  ms->super.cstotal_nifree, ms->super.swapped);

		/* And how many loose fragments outside whole blocks. */
		ufs_put64(buffer, UFS_FS_CSTOTAL_NFFREE,
			  ms->super.cstotal_nffree, ms->super.swapped);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes an independently prepared summary for synchronous metadata callers. */
static int
write_super_summaries(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	uint8_t *buffer;
	int error;

	/* Takes the superblock's staging; the mount lock is held. */
	ms = state(mountp);
	buffer = scratch_take(ms, UFS_STAGE_SUPER, 0);

	/* Fills it with the summaries as they now stand. */
	error = prepare_super_summaries(mountp, buffer);
	if (error == 0) {
		error = write_sectors(
			mountp, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
			UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	}

	/* Gives the staging back. */
	scratch_give(ms, UFS_STAGE_SUPER);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the mount-owned CG image immediately; failed ownership remains
 * explicit.
 */
static int
write_cg(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	struct kern_test_fault_result fault;
	int error;

	/*
	 * Releases optional copy pins before writing or entering nested cache
	 * paths.
	 */
	ms = state(mountp);
	ms->cg_valid = 0;
	ms->cg_dirty = 1;
	buf_view_release(&ms->cg_view);

	/* The injected fault stands in for a cylinder-group write failure. */
	if (KERN_TEST_FAULT(KERN_TEST_FAULT_UFS_CG_WRITE,
			    UINT32_MAX,
			    UINT32_MAX,
			    &fault)) {
		/* Reports the injected error, or a device error by default. */
		if (fault.error != 0)
			return fault.error;	/* Failed. */

		return EIO;	/* Failed. */
	}

	/* Writes the cylinder group back. */
	error = write_sectors(mountp,
			      (cgstart(&ms->super, ms->active_cg) + ms->super.cblkno)
			      << ms->super.fsbtodb,
			      ms->super.bsize / UFS_SECTOR_SIZE,
			      ms->cg);
	if (error == 0)
		error = write_super_summaries(mountp);
	if (error == 0)
		ms->cg_dirty = 0;

	/* Preserves the immediate writer's original error convention. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Caller holds ms->lock and has already restored the in-memory CG image. */
static int
write_cg_rollback(
	struct mount *mountp,
	int original_error)
{
	int rollback;

	rollback = write_cg(mountp);

	/* A failed rollback leaves the volume unwritable. */
	if (rollback != 0) {
		stop_writing(mountp, "a cylinder group could not be rolled back", rollback);

		/* Failed. */
		return rollback;
	}

	/* Reports the failure that made the rollback necessary. */
	return original_error;
}

/* Adds or takes one directory from the counts a group keeps. */
static int
adjust_directory_count(
	struct mount *mountp,
	uint32_t ino,
	int delta)
{
	struct ufs_mount_state *ms;
	uint32_t count;
	uint32_t new_count;
	uint32_t cg;
	uint64_t old_total;
	uint64_t new_total;
	int error;

	ms = state(mountp);
	cg = ino / ms->super.ipg;

	mutex_lock(&ms->lock);

	/* Reads the cylinder group the count belongs to. */
	error = load_cg_locked(mountp, cg);
	if (error != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return error;
	}

	count = ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);
	old_total = ms->super.cstotal_ndir;

	/* Refuses a change the count could not hold. */
	if ((delta < 0 && count == 0) || (delta > 0 && count == UINT32_MAX)) {
		error = EIO;
	} else {
		if (delta < 0) {
			/* One directory has left the cylinder group. */
			new_count = count - 1U;
			new_total = old_total - 1U;
		} else {
			/* One directory has joined the cylinder group. */
			new_count = count + 1U;
			new_total = old_total + 1U;
		}

		ufs_put32(ms->cg, UFS_CG_NDIR, new_count, ms->super.swapped);

		ms->super.cstotal_ndir = new_total;

		/* Writes the cylinder group back with its new count. */
		error = write_cg(mountp);
		if (error != 0) {
			ufs_put32(ms->cg, UFS_CG_NDIR, count,
				  ms->super.swapped);
			ms->super.cstotal_ndir = old_total;
			error = write_cg_rollback(mountp, error);
		}
	}

	mutex_unlock(&ms->lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the current time as the quota records measure it. */
static uint64_t
quota_now(
	void)
{
	time_t seconds = 0;
	long nanoseconds = 0;

	clock_realtime(&seconds, &nanoseconds);
	(void)nanoseconds;

	/* A timestamp before the epoch is stored as the epoch itself. */
	if (seconds > 0)
		return (uint64_t)seconds;

	return 0;
}

/*
 * Zeroes a newly allocated block, because a caller may read it before
 * writing.  The zeroes are content: a journal need not log them, and they
 * reach the device before the commit that makes the block reachable.  The
 * journal's own file, which nothing reads, is not zeroed here; its
 * indirect blocks, which a lookup does read, are zeroed where they are
 * taken (allocate_indirect_block).
 */
static int
zero_new_block(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	int error;

	/* Leaves the journal's own blocks as they are. */
	if (ms->j3.creating)
		return 0;

	/* Writes zeroes over the whole block. */
	error = zero_block(mountp, ms, fragment);
	if (error != 0)
		return error;

	/* Succeeded: the block reads as zeroes. */
	return 0;
}

/*
 * Writes zeroes over one block, as content.
 *
 * Zeroes that could not be written through are given up here: every caller
 * gives the block back, and zeroes left waiting in the cache would fail the
 * next barrier, which belongs to another change.
 */
static int
zero_block(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	int error;

	/* Writes the mount's block of zeroes over the new block; zeroes are no file's content. */
	error = write_content_block(mountp, fragment, ms->zero, 0);

	/* Reports why the block could not be zeroed, and leaves none of the zeroes waiting. */
	if (error != 0) {
		zeroes_give_up(mountp, ms, fragment);

		/* Failed. */
		return error;
	}

	/* Succeeded: the block reads as zeroes. */
	return 0;
}

/*
 * Tells whether zeroes go to the volume's own blocks on the disk as they are
 * written.  They wait in the cache on a volume whose writes are delayed, and
 * go through the journal on one with the tail journal.
 */
static int
zeroes_go_through(
	struct mount *mountp,
	const struct ufs_mount_state *ms)
{
	/* The cache keeps them for the flusher or a commit. */
	if ((mountp->m_disk->d_flags & DISK_WRITE_CACHED) != 0)
		return 0;

	/* The tail journal writes them first, and stops the volume when it cannot. */
	if (ms->journal_enabled)
		return 0;

	/* Succeeded: the disk has answered for them. */
	return 1;
}

/* Drops the zeroes a block could not take from the cache, as the block goes back. */
static void
zeroes_give_up(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	/* Leaves them where the disk was not asked yet. */
	if (!zeroes_go_through(mountp, ms))
		return;

	/* Drops the whole block. */
	sectors_give_up(mountp, fragment << ms->super.fsbtodb, ms->super.bsize / UFS_SECTOR_SIZE);
}

/* Drops from the cache what a run of sectors, which nothing names, still has to write. */
static void
sectors_give_up(
	struct mount *mountp,
	uint64_t sector,
	uint32_t count)
{
	struct buf_left left;
	uint64_t block;
	uint32_t blocks;

	/* A line in use keeps its bytes, and a later write of the line tries them again. */
	kern_memset(&left, 0, sizeof(left));
	ufs_sector_blocks(mountp->m_disk, sector, count, &block, &blocks);
	(void)buf_discard_range(mountp->m_disk, block, blocks, &left);
}

/* Asks whether the disk refused the zeroes of a free block during this mount; ms->lock is held. */
static int
block_unwritable(
	const struct ufs_mount_state *ms,
	uint64_t fragment)
{
	unsigned index;

	/* Looks the block up among those remembered. */
	for (index = 0; index < UFS_UNWRITABLE_BLOCKS; index++) {
		if (ms->unwritable[index] == fragment)
			return 1;
	}

	/* Reports that nothing is known against the block. */
	return 0;
}

/* Remembers a free block that took no zeroes, in place of the oldest one; ms->lock is held. */
static void
block_unwritable_add(
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	ms->unwritable[ms->unwritable_next] = fragment;
	ms->unwritable_next = (ms->unwritable_next + 1U) % UFS_UNWRITABLE_BLOCKS;
}

/*
 * Takes one block, charging it to an owner's quota.
 *
 * On a volume that writes through, a block the disk refuses the zeroes of is
 * left free and the next one is tried; EIO is reported when as many as
 * UFS_UNWRITABLE_TRIES in one call took none.
 */
static int
allocate_block_compat(
	struct mount *mountp,
	uid_t uid,
	gid_t gid,
	uint64_t *result)
{
	uint64_t absolute;
	uint32_t ndblk;
	struct ufs_mount_state *ms;
	uint8_t *map;
	struct quota_charge charge;
	uint32_t fragment;
	uint32_t n;
	uint32_t cg;
	uint32_t attempt;
	uint64_t old_total;
	unsigned refused;
	int unwritable;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* Charges the block against the owner quota before taking it. */
	error = quota_reserve(&ms->quota, uid, gid, 1, 0, quota_now(), &charge);
	if (error != 0)
		return error;
	error = ENOSPC;
	refused = 0;

	mutex_lock(&ms->lock);

	/* Tries every cylinder group, starting at the preferred one. */
	for (attempt = 0; attempt < ms->super.ncg; attempt++) {
		cg = (ms->rotor_cg + attempt) % ms->super.ncg;

		/* Reads the cylinder group being searched. */
		error = load_cg_locked(mountp, cg);
		if (error != 0)
			break;

		error = ENOSPC;
		map = ms->cg + ms->cg_freeoff;
		ndblk = cg_ndblk(&ms->super, cg);

		/* A group whose free blocks a commit not yet durable all freed has none to give. */
		if (j3_group_held_back(ms, cg))
			continue;

		/*
		 * Walks the group for a run of free fragments a whole block
		 * wide; a block a commit not yet durable freed is passed over,
		 * and so is one that took no zeroes before.
		 */
		for (fragment = (ms->super.dblkno + ms->super.frag - 1U) &
			     ~(ms->super.frag - 1U);
		     fragment + ms->super.frag <= ndblk;
		     fragment += ms->super.frag) {
			uint32_t free;

			/* Counts the free fragments that follow this one. */
			for (n = 0;
			     n < ms->super.frag && bit_test(map, fragment + n);
			     n++)
				;

			/* A run shorter than a block cannot hold one. */
			if (n != ms->super.frag)
				continue;
			absolute = cgstart(&ms->super, cg) + fragment;
			if (j3_block_pending(ms, absolute))
				continue;
			if (block_unwritable(ms, absolute))
				continue;

			/* Marks every fragment of the run as used. */
			for (n = 0; n < ms->super.frag; n++)
				bit_clear(map, fragment + n);

			old_total = ms->super.cstotal_nbfree;

			/* The group has no free blocks left to count down. */
			free = ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);
			if (free == 0) {
				/*
				 * Puts the run back when the counts could not
				 * be lowered.
				 */
				for (n = 0; n < ms->super.frag; n++)
					bit_set(map, fragment + n);
				break;
			}

			ufs_put32(ms->cg,
				  UFS_CG_NBFREE, free - 1U,
				  ms->super.swapped);

			ms->super.cstotal_nbfree = old_total - 1U;

			/*
			 * Writes the cylinder group back with its new free map.
			 */
			error = write_cg(mountp);

			/* Zeroes the block once the group records it as used. */
			unwritable = 0;
			if (error == 0) {
				error = zero_new_block(mountp, ms, absolute);
				if (error == EIO && zeroes_go_through(mountp, ms))
					unwritable = 1;
			}

			/*
			 * Puts the run back when the group could not be written
			 * or the block could not be zeroed.
			 */
			if (error != 0) {
				for (n = 0; n < ms->super.frag; n++)
					bit_set(map, fragment + n);
				ufs_put32(ms->cg, UFS_CG_NBFREE,
					  ufs_get32(ms->cg,
						    UFS_CG_NBFREE,
						    ms->super.swapped) +
					  1U,
					  ms->super.swapped);
				ms->super.cstotal_nbfree = old_total;
				error = write_cg_rollback(mountp, error);

				/*
				 * Goes on to the next free block past one that
				 * took no zeroes, while the volume takes writes.
				 */
				if (unwritable && j3_writable(ms)) {
					block_unwritable_add(ms, absolute);
					refused++;
					if (refused < UFS_UNWRITABLE_TRIES) {
						error = ENOSPC;
						continue;
					}
				}
			} else {
				*result = absolute;
				ms->rotor_cg = cg;

				/* Orders the zeroes in the cache before the commit that publishes the block. */
				if (ms->j3.active)
					j3_ordered_add_cached(ms, absolute << ms->super.fsbtodb,
					    ms->super.bsize / UFS_SECTOR_SIZE);
			}

			break;
		}

		/* A failure other than a full group ends the search. */
		if (error != ENOSPC)
			break;
	}

	mutex_unlock(&ms->lock);

	/* Gives the quota charge back when no block was taken. */
	if (error == 0)
		quota_commit(&charge);
	else
		quota_rollback(&charge);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Opens an allocation scope without reserving memory or delaying metadata. */
static void
allocation_begin(
	struct ufs_allocation *context,
	struct mount *mountp,
	uid_t uid,
	gid_t gid)
{
	context->mountp = mountp;
	context->uid = uid;
	context->gid = gid;
	context->active = 1;
	io_stats_record(IO_UFS_ALLOC_BEGIN, 0);
}

/*
 * Uses the unchanged allocation/zero/rollback implementation in this initial
 * stage.
 */
static int
allocation_allocate(
	struct ufs_allocation *context,
	uint64_t *result)
{
	int error;

	/* A context that was never opened allocates nothing. */
	if (!context->active)
		return EINVAL;

	io_stats_record(IO_UFS_ALLOCATE, state(context->mountp)->super.bsize);

	/* Reports the failure. */
	error = allocate_block_compat(context->mountp, context->uid,
				      context->gid, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Closes an already-persisted allocation; there is no deferred state in p010.
 */
static void
allocation_commit(
	struct ufs_allocation *context)
{
	context->active = 0;
	io_stats_record(IO_UFS_ALLOC_COMMIT, 0);
}

/* Ends a failed scope whose compatibility allocator already owns rollback. */
static void
allocation_abort(
	struct ufs_allocation *context)
{
	context->active = 0;
	io_stats_record(IO_UFS_ALLOC_ABORT, 0);
}

/* Routes every block allocation through the explicit immediate scope. */
static int
allocate_block(
	struct mount *mountp,
	uid_t uid,
	gid_t gid,
	uint64_t *result)
{
	struct ufs_allocation context;
	int error;

	allocation_begin(&context, mountp, uid, gid);

	/* Takes one block through a context of its own. */
	error = allocation_allocate(&context, result);
	if (error != 0) {
		allocation_abort(&context);

		/* Failed. */
		return error;
	}

	allocation_commit(&context);

	/* Succeeded. */
	return 0;
}

/*
 * Takes a block for an indirect level of a file.
 *
 * A lookup takes every non-zero entry of an indirect block for a block of
 * the file, so a new one has to read as zeroes.  The allocator zeroes every
 * block except the journal's own, whose data nothing reads; an indirect
 * block of the journal is zeroed here.  Without it, the entries the block
 * kept from its former owner were followed as blocks of the journal, and
 * cutting the journal later failed on them (BUG-294).
 */
static int
allocate_indirect_block(
	struct inode *inode,
	uint64_t *result)
{
	struct ufs_mount_state *ms;
	uint64_t fragment;
	uint64_t sector;
	uint32_t sectors;
	int rollback;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(inode->i_mount);

	/* Takes the block, charged to the file's owner. */
	error = allocate_block(inode->i_mount, inode->i_uid, inode->i_gid, &fragment);
	if (error != 0)
		return error;

	/*
	 * Zeroes it when the allocator, filling the journal, left it as it was.
	 * The zeroes go to the disk before anything names the block: left in
	 * the cache, ones the disk refuses would be found out only once the
	 * file's inode names the block.
	 */
	if (ms->j3.creating) {
		sector = fragment << ms->super.fsbtodb;
		sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		error = zero_block(inode->i_mount, ms, fragment);
		if (error == 0)
			error = ufs_buf_writeback_cached(inode->i_mount->m_disk, sector, sectors);
		if (error != 0) {
			sectors_give_up(inode->i_mount, sector, sectors);

			/* Nothing names the block yet, so it is given straight back. */
			rollback = free_block(inode->i_mount, fragment, inode->i_uid, inode->i_gid);
			if (rollback != 0)
				stop_writing(inode->i_mount, "an indirect block that could not be zeroed could not be freed", rollback);

			/* Failed: reports why the block could not be zeroed. */
			return error;
		}
	}

	/* Succeeded: the block is the caller's, and reads as zeroes. */
	*result = fragment;
	return 0;
}

/* Asks whether a fragment names a whole block inside the volume. */
static int
fragment_in_volume(
	const struct ufs_super *super,
	uint64_t fragment)
{
	/* The fragment past the last one of the volume. */
	if (fragment >= super->size)
		return 0;

	/* A block that would run past the end of the volume. */
	if (super->frag > super->size - fragment)
		return 0;

	/* Succeeded: the block lies inside the volume. */
	return 1;
}

/* Gives one block back, crediting its owner's quota. */
static int
free_block(
	struct mount *mountp,
	uint64_t fragment,
	uid_t uid,
	gid_t gid)
{
	uint64_t start;
	uint32_t ndblk;
	struct ufs_mount_state *ms;
	uint8_t *map;
	uint32_t n;
	uint32_t free;
	uint32_t cg;
	uint32_t end;
	uint32_t local;
	uint64_t old_total;
	uint32_t free_fragments;
	int already_free;
	int released;
	int error;

	ms = state(mountp);
	local = 0;

	/* Finds the cylinder group the block being freed lives in. */
	cg_search_range(&ms->super, fragment, &cg, &end);
	for (; cg < end; cg++) {
		start = cgstart(&ms->super, cg);

		/* The data blocks of a group end where its metadata begins. */
		ndblk = cg_ndblk(&ms->super, cg);
		if (fragment >= start + ms->super.dblkno &&
		    fragment + ms->super.frag <= start + ndblk) {
			local = (uint32_t)(fragment - start);
			break;
		}
	}

	/* A block that belongs to no group means the pointer is corrupt. */
	if (cg == end)
		return EIO;

	mutex_lock(&ms->lock);

	/* Reads that cylinder group so its free map can be changed. */
	error = load_cg_locked(mountp, cg);
	if (error != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return error;
	}

	/* Counts the fragments of the block the free map already calls free. */
	map = ms->cg + ms->cg_freeoff;
	free_fragments = 0;
	for (n = 0; n < ms->super.frag; n++) {
		/* Asks the free map whether it already holds this fragment. */
		already_free = bit_test(map, local + n);
		if (already_free)
			free_fragments++;
	}

	/*
	 * The recovery of an orphan finds the block wholly free when a crash
	 * cut the reclaim after the block's release: that step is done, and
	 * nothing else owns a free block.  The quota is not credited twice.
	 */
	if (ms->orphan.lenient && free_fragments == ms->super.frag) {
		ms->orphan.blocks_already_free++;
		mutex_unlock(&ms->lock);

		/* Succeeded: the block was already given back. */
		return 0;
	}

	/* Otherwise a block that is already free, even in part, must not be freed twice. */
	if (free_fragments != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return EIO;
	}

	/* Reads the free-block count this release raises. */
	free = ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);
	if (free == UINT32_MAX) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return EIO;
	}

	old_total = ms->super.cstotal_nbfree;

	/*
	 * With the batched journal, the writes that can be refused come
	 * before anything changes.
	 */
	if (ms->j3.active) {
		error = free_block_probe(mountp);
		if (error != 0) {
			mutex_unlock(&ms->lock);

			/* Failed: nothing changed. */
			return error;
		}
	}

	/* Marks every fragment of the block as free. */
	for (n = 0; n < ms->super.frag; n++)
		bit_set(map, local + n);

	ufs_put32(ms->cg, UFS_CG_NBFREE, free + 1U, ms->super.swapped);

	ms->super.cstotal_nbfree = old_total + 1U;

	/* Writes the cylinder group back with its new free map. */
	error = write_cg(mountp);
	if (error != 0) {
		/*
		 * Puts the block back in use when the group could not be
		 * written.
		 */
		for (n = 0; n < ms->super.frag; n++)
			bit_clear(map, local + n);
		ufs_put32(ms->cg, UFS_CG_NBFREE, free, ms->super.swapped);
		ms->super.cstotal_nbfree = old_total;
		error = write_cg_rollback(mountp, error);
	}

	/*
	 * Keeps a block freed by the running transaction from reaching disk
	 * with a new owner's content before the free is committed.
	 */
	if (error == 0 && ms->j3.active)
		j3_freed_add(ms, fragment);

	mutex_unlock(&ms->lock);

	/* Gives the block back to the owner quota. */
	if (error == 0) {
		released = quota_release(&ms->quota, uid, gid, 1, 0);

		/* An account that cannot be credited must not be written to. */
		if (released != 0) {
			stop_writing(mountp, "a freed block could not be credited to its quota", released);

			/* Failed. */
			return EIO;
		}
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the loaded cylinder group and the superblock's summaries as they
 * are when the running transaction does not hold them yet, so that a want
 * of room, or of a snapshot record, is met while nothing has changed and
 * the write after the change cannot be refused for it.  The caller holds
 * the mount lock.
 */
static int
free_block_probe(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	uint64_t fragment;
	int held;
	int error;

	ms = state(mountp);
	fragment = cgstart(&ms->super, ms->active_cg) + ms->super.cblkno;

	/* Asks what the transaction holds. */
	mutex_lock(&ms->j3.lock);
	held = !truncate_new_block(ms, fragment);
	if (held)
		held = j3_range_present(&ms->j3, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE, UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, 0);
	mutex_unlock(&ms->j3.lock);
	if (held)
		return 0;

	/* Writes both unchanged. */
	error = write_cg(mountp);
	if (error != 0)
		return error;

	/* Succeeded: the transaction holds them. */
	return 0;
}

/* Takes one free inode number, charging it to an owner. */
static int
allocate_inode_number(
	struct mount *mountp,
	uid_t uid,
	gid_t gid,
	uint32_t *number)
{
	uint32_t free;
	struct ufs_mount_state *ms;
	struct quota_charge charge;
	uint8_t *map;
	uint32_t ino;
	uint32_t cg;
	uint32_t attempt;
	uint64_t old_total;
	int used;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* Charges the inode against the owner quota before taking it. */
	error = quota_reserve(&ms->quota, uid, gid, 0, 1, quota_now(), &charge);
	if (error != 0)
		return error;

	error = ENOSPC;
	mutex_lock(&ms->lock);

	/* Tries every cylinder group, starting at the preferred one. */
	for (attempt = 0; attempt < ms->super.ncg; attempt++) {
		cg = (ms->rotor_cg + attempt) % ms->super.ncg;

		/* Reads the cylinder group being searched. */
		error = load_cg_locked(mountp, cg);
		if (error != 0)
			break;

		error = ENOSPC;

		/* Walks the group for an inode number that is free. */
		map = ms->cg + ms->cg_iusedoff;
		for (ino = cg == 0 ? UFS_ROOT_INO + 1U : 0U;
		     ino < ms->super.ipg;
		     ino++) {
			/* Asks the used map whether this number is taken. */
			used = bit_test(map, ino);

			/* A clear bit in the used map is a free number. */
			if (!used) {
				/*
				 * Reads the free-inode count this allocation
				 * lowers.
				 */
				free = ufs_get32(ms->cg,
						 UFS_CG_NIFREE,
						 ms->super.swapped);
				if (free == 0)
					break;

				old_total = ms->super.cstotal_nifree;
				bit_set(map, ino);

				ufs_put32(ms->cg,
					  UFS_CG_NIFREE,
					  free - 1U,
					  ms->super.swapped);

				ms->super.cstotal_nifree = old_total - 1U;

				/*
				 * Writes the cylinder group back with its new
				 * used map.
				 */
				error = write_cg(mountp);
				if (error != 0) {
					bit_clear(map, ino);
					ufs_put32(ms->cg, UFS_CG_NIFREE,
						  free, ms->super.swapped);
					ms->super.cstotal_nifree = old_total;
					error = write_cg_rollback(mountp,
								  error);
				} else {
					*number = cg * ms->super.ipg + ino;
					ms->rotor_cg = cg;
				}

				break;
			}
		}

		/* A failure other than a full group ends the search. */
		if (error != ENOSPC)
			break;
	}

	mutex_unlock(&ms->lock);

	/* Gives the quota charge back when no number was taken. */
	if (error == 0)
		quota_commit(&charge);
	else
		quota_rollback(&charge);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives one inode number back, crediting its owner. */
static int
free_inode_number(
	struct mount *mountp,
	uint32_t number,
	uid_t uid,
	gid_t gid)
{
	int error;

	/* Releases the number and credits the owner's quota with it. */
	error = release_inode_number(mountp, number, uid, gid, 1);

	/* Reports how the release went. */
	return error;
}

/*
 * Gives one inode number back, crediting its owner when credit is set.  An
 * inode without a type was never charged: the quota's count passes it over
 * (ufs_quota_rebuild), so its release credits nothing.
 */
static int
release_inode_number(
	struct mount *mountp,
	uint32_t number,
	uid_t uid,
	gid_t gid,
	int credit)
{
	struct ufs_mount_state *ms = state(mountp);
	uint8_t *map;
	uint32_t free, cg = number / ms->super.ipg, local = number % ms->super.ipg;
	uint64_t old_total;
	int used;
	int released;
	int error;

	/* Refuses the root, or a number outside this volume. */
	if (number <= UFS_ROOT_INO || cg >= ms->super.ncg)
		return EIO;
	mutex_lock(&ms->lock);

	/* Reads the cylinder group the number lives in. */
	error = load_cg_locked(mountp, cg);
	if (error != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return error;
	}

	/* The used map this release clears a bit in. */
	map = ms->cg + ms->cg_iusedoff;

	/* Asks the used map whether this number was ever handed out. */
	used = bit_test(map, local);

	/*
	 * The recovery of an orphan finds the number free when a crash cut the
	 * reclaim after its last step: the number is already given back.
	 */
	if (!used && ms->orphan.lenient) {
		ms->orphan.numbers_already_free++;
		mutex_unlock(&ms->lock);

		/* Succeeded: the number was already given back. */
		return 0;
	}

	/* Otherwise releasing a number that is already free would corrupt the count. */
	if (!used) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return EIO;
	}

	/* Reads the free-inode count this release raises. */
	free = ufs_get32(ms->cg, UFS_CG_NIFREE, ms->super.swapped);
	if (free == UINT32_MAX) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return EIO;
	}

	old_total = ms->super.cstotal_nifree;
	bit_clear(map, local);
	ufs_put32(ms->cg, UFS_CG_NIFREE, free + 1U, ms->super.swapped);
	ms->super.cstotal_nifree = old_total + 1U;

	/* Writes the cylinder group back with its new used map. */
	error = write_cg(mountp);
	if (error != 0) {
		bit_set(map, local);
		ufs_put32(ms->cg, UFS_CG_NIFREE, free, ms->super.swapped);
		ms->super.cstotal_nifree = old_total;
		error = write_cg_rollback(mountp, error);
	}

	mutex_unlock(&ms->lock);

	/* Gives the inode back to the owner quota, when it was charged. */
	if (error == 0 && credit) {
		released = quota_release(&ms->quota, uid, gid, 0, 1);

		/* An account that cannot be credited must not be written to. */
		if (released != 0) {
			stop_writing(mountp, "a freed inode could not be credited to its quota", released);

			/* Failed. */
			return EIO;
		}
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one pointer through the common bounded cache with sector-sized stack
 * scratch.
 */
static int
indirect_entry(
	struct mount *mountp,
	uint64_t fragment,
	uint32_t index,
	uint64_t *result)
{
	int error;

	/* Reads without a memo. */
	error = indirect_entry_memo(mountp, fragment, index, result, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one pointer as indirect_entry() does; with a memo, the sector of a
 * level (counted from the inode's pointer, the first levels only) is read
 * once and kept for the next pointer in it.
 */
static int
indirect_entry_memo(
	struct mount *mountp,
	uint64_t fragment,
	uint32_t index,
	uint64_t *result,
	struct ufs_bmap_memo *memo,
	unsigned level)
{
	const struct ufs_super *super;
	struct buf_reserve_use use;
	uint8_t sector[UFS_SECTOR_SIZE];
	uint64_t byte_offset;
	uint64_t lba;
	int past_cache;
	int error;

	/* Rejects invalid mappings before calculating the containing sector. */
	super = &state(mountp)->super;

	/* A level that is not there names a hole. */
	if (fragment == 0) {
		*result = 0;
		/* Succeeded. */
		return 0;
	}

	/* Refuses an index or a fragment this volume could not address. */
	if (index >= super->nindir || fragment >= super->size ||
	    super->frag > super->size - fragment) {
		/* Failed. */
		return EIO;
	}
	byte_offset = (uint64_t)index * 8U;
	lba = ((uint64_t)fragment << super->fsbtodb) +
		byte_offset / UFS_SECTOR_SIZE;
	/* A sector the memo holds needs no read. */
	if (memo != NULL && level < UFS_BMAP_MEMO_LEVELS &&
	    memo->valid[level] && memo->lba[level] == lba) {
		*result = ufs_get64(memo->sector[level],
					(size_t)(byte_offset % UFS_SECTOR_SIZE),
					super->swapped);
		return 0;
	}
	io_stats_record(IO_UFS_INDIRECT_WINDOW, sizeof(sector));

	/* Reads the sector the entry lives in; short of memory, by its whole line, which needs no wait for one. */
	past_cache = state(mountp)->j3.active;
	if (past_cache)
		buf_reserve_no_wait(&use, mountp->m_disk);
	error = read_metadata_sectors(mountp, lba, 1, sector);
	if (error == ENOMEM && past_cache)
		error = indirect_sector_by_line(mountp, fragment, lba, sector);
	if (past_cache)
		buf_reserve_leave(&use);
	if (error == 0) {
		*result = ufs_get64(sector,
					(size_t)(byte_offset % UFS_SECTOR_SIZE),
					super->swapped);
		if (memo != NULL && level < UFS_BMAP_MEMO_LEVELS) {
			kern_memcpy(memo->sector[level], sector, UFS_SECTOR_SIZE);
			memo->lba[level] = lba;
			memo->valid[level] = 1;
		}
	}

	/*
	 * Releases the common cache pin inside disk_read before returning the
	 * pointer.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one sector of an indirect block when reading it alone ran out of
 * memory: the part of its line in the block is read through the cache into
 * the pointer staging, and past it only when the cache is refused the line.
 * On a disk whose blocks are larger than a sector a single sector needs a
 * buffer of its own even when the cache holds the line, and only the cache
 * has the pointers the journal has not yet written home, so the device is
 * read only for a line the cache does not hold.
 */
static int
indirect_sector_by_line(
	struct mount *mountp,
	uint64_t fragment,
	uint64_t lba,
	uint8_t *sector)
{
	struct ufs_mount_state *ms;
	uint8_t *stage;
	uint64_t first;
	uint64_t start;
	uint64_t end;
	uint32_t before;
	uint32_t after;
	int error;

	ms = state(mountp);
	error = ufs_line_bounds(mountp->m_disk, lba, &before, &after);
	if (error != 0)
		return error;

	/* The line's sectors that lie in the indirect block. */
	first = fragment << ms->super.fsbtodb;
	start = first;
	if (lba - first > before)
		start = lba - before;
	end = lba + after;
	if (end > first + ms->super.bsize / UFS_SECTOR_SIZE)
		end = first + ms->super.bsize / UFS_SECTOR_SIZE;

	/* Reads them into the staging in whole blocks and takes the sector. */
	stage = stage_borrow(ms, UFS_STAGE_POINTER);
	error = read_metadata_sectors(mountp, start, (uint32_t)(end - start), stage);
	if (error == ENOMEM)
		error = ufs_read_line_beneath(mountp, start, (uint32_t)(end - start), stage);
	if (error == 0)
		kern_memcpy(sector, stage + (size_t)(lba - start) * UFS_SECTOR_SIZE, UFS_SECTOR_SIZE);
	stage_return(ms, UFS_STAGE_POINTER);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Inode numbers stay stable while a claim excludes unlink and reuse. */
static int
ufs_backing_identity(struct inode *inode, struct disk **disk, uint64_t *object)
{
	if (inode == NULL || disk == NULL || object == NULL)
		return EINVAL;
	if (inode->i_type != INODE_REG || inode->i_mount == NULL ||
	    inode->i_mount->m_disk == NULL || inode->i_mount->m_type == NULL ||
	    inode->i_mount->m_type->file_backing_identity != ufs_backing_identity)
		return EOPNOTSUPP;
	/* A virtual file-backed disk is not a canonical physical swap volume. */
	if ((inode->i_mount->m_disk->d_flags & DISK_FILE_BACKED) != 0)
		return EOPNOTSUPP;
	if (inode->i_ino == 0)
		return EIO;
	*disk = inode->i_mount->m_disk;
	*object = inode->i_ino;
	return 0;
}

/* Validates one fully allocated block before exporting or following it. */
static int
ufs_backing_block(struct mount *mountp, uint64_t fragment)
{
	struct ufs_mount_state *ms;
	const struct ufs_super *super;
	uint64_t group;
	uint64_t summary_fragments;
	uint32_t local;
	uint32_t n;
	int error;

	ms = state(mountp);
	super = &ms->super;
	if (fragment == 0 || fragment >= super->size ||
	    super->frag > super->size - fragment)
		return EIO;
	group = fragment / super->fpg;
	local = (uint32_t)(fragment % super->fpg);
	if (group >= super->ncg || local < super->dblkno ||
	    local % super->frag != 0 || super->frag > super->fpg - local)
		return EIO;

	/* Cylinder summaries occupy otherwise data-addressable fragments. */
	summary_fragments = ((uint64_t)super->cssize + super->fsize - 1U) /
	    super->fsize;
	if (summary_fragments != 0 &&
	    (super->csaddr >= super->size ||
	    summary_fragments > super->size - super->csaddr))
		return EIO;
	if (summary_fragments != 0 && fragment < super->csaddr + summary_fragments &&
	    super->csaddr < fragment + super->frag)
		return EIO;

	/* Every fragment must already belong to an allocation. */
	error = load_cg_locked(mountp, (uint32_t)group);
	if (error != 0)
		return error;
	for (n = 0; n < super->frag; n++) {
		if (bit_test(ms->cg + ms->cg_freeoff, local + n))
			return EIO;
	}
	return 0;
}

/* Follows only allocated indirect blocks; ordinary reads keep their own path. */
static int
ufs_backing_map(struct inode *inode, uint64_t logical, uint64_t *result)
{
	const struct ufs_super *super;
	struct ufs_inode_info *ui;
	uint64_t span;
	uint64_t fragment;
	uint64_t divisor;
	uint32_t index;
	unsigned level;
	unsigned depth;
	unsigned n;
	int error;

	super = &state(inode->i_mount)->super;
	ui = info(inode);
	if (logical < UFS_NDADDR) {
		fragment = ui->direct[logical];
	} else {
		logical -= UFS_NDADDR;
		span = super->nindir;
		for (level = 0; level < UFS_NIADDR; level++) {
			if (logical < span)
				break;
			logical -= span;
			if (span > UINT64_MAX / super->nindir)
				return EOVERFLOW;
			span *= super->nindir;
		}
		if (level == UFS_NIADDR)
			return EFBIG;
		fragment = ui->indirect[level];
		for (depth = level + 1U; depth != 0; depth--) {
			error = ufs_backing_block(inode->i_mount, fragment);
			if (error != 0)
				return error;
			divisor = 1;
			for (n = 1; n < depth; n++)
				divisor *= super->nindir;
			index = (uint32_t)(logical / divisor);
			logical %= divisor;
			error = indirect_entry(inode->i_mount, fragment, index, &fragment);
			if (error != 0)
				return error;
		}
	}
	error = ufs_backing_block(inode->i_mount, fragment);
	if (error != 0)
		return error;
	*result = fragment;
	return 0;
}

/* Shares geometry and snapshot admission for data and owned metadata. */
static int
ufs_backing_lock(struct file *file, struct ufs_mount_state **result)
{
	struct inode *inode;
	struct mount *mountp;
	struct ufs_mount_state *ms;
	const struct ufs_super *super;
	int unsupported;

	if (file == NULL || file->f_inode == NULL)
		return EINVAL;
	inode = file->f_inode;
	mountp = inode->i_mount;
	if (inode->i_type != INODE_REG || mountp == NULL ||
	    mountp->m_type == NULL || mountp->m_type->file_extents != ufs_file_extents ||
	    mountp->m_disk == NULL)
		return EOPNOTSUPP;
	ms = state(mountp);
	if (ms == NULL)
		return EIO;
	super = &ms->super;
	unsupported = disk_sector_supported(mountp->m_disk);
	if (unsupported != 0)
		return EOPNOTSUPP;
	if (super->cgoffset != 0)
		return EOPNOTSUPP;
	if (super->bsize == 0 || super->bsize % UFS_SECTOR_SIZE != 0 ||
	    super->fsize < UFS_SECTOR_SIZE || super->fsize % UFS_SECTOR_SIZE != 0 ||
	    super->frag == 0 || super->fpg == 0 || super->nindir == 0)
		return EIO;
	if (inode->i_size <= 0 || (uint64_t)inode->i_size % UFS_SECTOR_SIZE != 0)
		return EINVAL;

	/* A prepared claim keeps the layout fixed between count/fill traversals. */
	mutex_lock(&ms->lock);
	if (ms->snapshot.active) {
		mutex_unlock(&ms->lock);
		return EBUSY;
	}
	*result = ms;
	return 0;
}

/* Exports ordered sector runs without allocating or changing the backing file. */
static int
ufs_file_extents(struct file *file, file_extent_cb callback, void *context)
{
	struct inode *inode;
	struct mount *mountp;
	struct ufs_mount_state *ms;
	const struct ufs_super *super;
	uint64_t remaining;
	uint64_t logical;
	uint64_t fragment;
	uint64_t physical;
	uint64_t run_logical;
	uint64_t run_physical;
	uint32_t count;
	uint32_t run_count;
	uint64_t disk_sectors;
	int error;

	if (callback == NULL)
		return EINVAL;
	error = ufs_backing_lock(file, &ms);
	if (error != 0)
		return error;
	inode = file->f_inode;
	mountp = inode->i_mount;
	super = &ms->super;
	disk_sectors = ufs_disk_sectors(mountp->m_disk);
	remaining = (uint64_t)inode->i_size / UFS_SECTOR_SIZE;
	logical = 0;
	run_logical = 0;
	run_physical = 0;
	run_count = 0;
	error = 0;
	while (remaining != 0) {
		error = ufs_backing_map(inode, logical /
		    (super->bsize / UFS_SECTOR_SIZE), &fragment);
		if (error != 0)
			break;
		if (fragment > UINT64_MAX / (super->fsize / UFS_SECTOR_SIZE)) {
			error = EOVERFLOW;
			break;
		}
		physical = fragment * (super->fsize / UFS_SECTOR_SIZE);
		count = super->bsize / UFS_SECTOR_SIZE;
		if (remaining < count)
			count = (uint32_t)remaining;
		if (physical >= disk_sectors ||
		    count > disk_sectors - physical) {
			error = EIO;
			break;
		}
		if (run_count != 0 && (physical != run_physical + run_count ||
		    count > UINT32_MAX - run_count)) {
			error = callback(run_logical, run_physical, run_count, context);
			if (error != 0)
				break;
			run_count = 0;
		}
		if (run_count == 0) {
			run_logical = logical;
			run_physical = physical;
		}
		run_count += count;
		logical += count;
		remaining -= count;
	}
	if (error == 0 && run_count != 0)
		error = callback(run_logical, run_physical, run_count, context);
	mutex_unlock(&ms->lock);
	return error;
}

/* Reports owned indirect blocks, limited by EOF and at most three levels. */
static int
ufs_metadata_tree(struct mount *mountp, uint64_t fragment, unsigned depth,
	uint64_t blocks, file_metadata_extent_cb callback, void *context)
{
	const struct ufs_super *super;
	uint64_t physical;
	uint64_t span;
	uint64_t child;
	uint64_t used;
	uint32_t index;
	uint32_t sectors;
	uint64_t disk_sectors;
	unsigned level;
	int error;

	if (depth == 0 || depth > UFS_NIADDR || blocks == 0)
		return EINVAL;
	super = &state(mountp)->super;
	error = ufs_backing_block(mountp, fragment);
	if (error != 0)
		return error;
	if (fragment > UINT64_MAX / (super->fsize / UFS_SECTOR_SIZE))
		return EOVERFLOW;
	physical = fragment * (super->fsize / UFS_SECTOR_SIZE);
	sectors = super->bsize / UFS_SECTOR_SIZE;
	disk_sectors = ufs_disk_sectors(mountp->m_disk);
	if (physical >= disk_sectors ||
	    sectors > disk_sectors - physical)
		return EIO;
	error = callback(physical, sectors, context);
	if (error != 0 || depth == 1U)
		return error;

	span = 1;
	for (level = 1; level < depth; level++) {
		if (span > UINT64_MAX / super->nindir)
			return EOVERFLOW;
		span *= super->nindir;
	}
	index = 0;
	while (blocks != 0) {
		if (index >= super->nindir)
			return EIO;
		used = blocks < span ? blocks : span;
		error = indirect_entry(mountp, fragment, index, &child);
		if (error != 0)
			return error;
		error = ufs_metadata_tree(mountp, child, depth - 1U, used, callback, context);
		if (error != 0)
			return error;
		blocks -= used;
		index++;
	}
	return 0;
}

/* These ranges protect the layout and are not logical file contents. */
static int
ufs_file_metadata_extents(struct file *file, file_metadata_extent_cb callback,
	void *context)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	const struct ufs_super *super;
	uint64_t blocks;
	uint64_t span;
	uint64_t used;
	unsigned level;
	int error;

	if (callback == NULL)
		return EINVAL;
	error = ufs_backing_lock(file, &ms);
	if (error != 0)
		return error;
	super = &ms->super;
	ui = info(file->f_inode);
	blocks = ((uint64_t)file->f_inode->i_size - 1U) / super->bsize + 1U;
	blocks = blocks > UFS_NDADDR ? blocks - UFS_NDADDR : 0;
	span = super->nindir;
	for (level = 0; level < UFS_NIADDR && blocks != 0; level++) {
		used = blocks < span ? blocks : span;
		error = ufs_metadata_tree(file->f_inode->i_mount, ui->indirect[level],
		    level + 1U, used, callback, context);
		if (error != 0)
			break;
		blocks -= used;
		if (blocks != 0) {
			if (span > UINT64_MAX / super->nindir) {
				error = EOVERFLOW;
				break;
			}
			span *= super->nindir;
		}
	}
	if (error == 0 && blocks != 0)
		error = EFBIG;
	mutex_unlock(&ms->lock);
	return error;
}

/* Turns a position in a file into the fragment holding it. */
static int
bmap(
	struct inode *inode,
	uint64_t logical,
	uint64_t *result)
{
	int error;

	/* Maps without a memo. */
	error = bmap_memo(inode, logical, result, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Maps a file's logical block to a fragment, as bmap() does, reading the
 * indirect sectors through memo when there is one.
 */
static int
bmap_memo(
	struct inode *inode,
	uint64_t logical,
	uint64_t *result,
	struct ufs_bmap_memo *memo)
{
	uint64_t divisor;
	uint32_t index;
	unsigned n;
	struct ufs_inode_info *ui = info(inode);
	const struct ufs_super *s = &state(inode->i_mount)->super;
	uint64_t span = s->nindir;
	uint64_t fragment;
	unsigned level;
	unsigned depth;
	int error;

	/* The first blocks of a file are named by the inode itself. */
	if (logical < UFS_NDADDR) {
		*result = ui->direct[logical];
		/* Succeeded. */
		return 0;
	}

	logical -= UFS_NDADDR;
	/* Finds which indirect level covers the block. */
	for (level = 0; level < UFS_NIADDR; level++) {
		/* The level whose span reaches this block is the one to use. */
		if (logical < span)
			break;

		logical -= span;

		/*
		 * A span this wide cannot be represented, let alone addressed.
		 */
		if (span > UINT64_MAX / s->nindir)
			return EOVERFLOW;

		span *= s->nindir;
	}

	/* A block past the last indirect level is past the largest file. */
	if (level == UFS_NIADDR)
		return EFBIG;

	fragment = ui->indirect[level];

	/* Walks down one indirect level per pass, to the fragment itself. */
	for (depth = level + 1U; depth != 0; depth--) {
		divisor = 1;

		/*
		 * The entry to follow is the logical block divided by the span.
		 */
		for (n = 1; n < depth; n++)
			divisor *= s->nindir;
		index = (uint32_t)(logical / divisor);
		logical %= divisor;

		/* Reads the entry this level names. */
		error = indirect_entry_memo(inode->i_mount,
					    fragment,
					    index,
					    &fragment,
					    memo,
					    level + 1U - depth);
		if (error != 0 || fragment == 0)
			break;
	}

	*result = fragment;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Resolves a logical block to a fragment, allocating whatever is missing.
 *
 * The first UFS_NDADDR blocks are named directly by the inode; the rest are
 * reached through one, two or three levels of indirect blocks.  Every
 * allocation on the way is made reachable before it is used, so a failure
 * leaves no block that is allocated but unnamed.
 */
static int
bmap_ensure(
	struct inode *inode,
	uint64_t logical,
	uint64_t *result)
{
	uint64_t allocated_value;
	int rollback_value;
	int rollback_error;
	uint8_t *block;
	uint64_t divisor;
	uint32_t index;
	uint64_t next;
	unsigned n;
	struct ufs_inode_info *ui = info(inode);
	const struct ufs_super *s = &state(inode->i_mount)->super;
	uint64_t span = s->nindir;
	uint64_t *root;
	uint64_t fragment;
	unsigned level;
	unsigned depth;
	int inside;
	int error;

	/* The first blocks of a file are named by the inode itself. */
	if (logical < UFS_NDADDR) {
		if (ui->direct[logical] == 0) {
			/*
			 * Takes a block for the hole this read or write found.
			 */
			error = allocate_block(inode->i_mount,
					       inode->i_uid,
					       inode->i_gid,
					       &allocated_value);
			if (error != 0)
				return error;	/* Failed. */

			ui->direct[logical] = allocated_value;
			ui->blocks += s->bsize / UFS_SECTOR_SIZE;

			/*
			 * Make the allocation reachable before user data I/O.
			 */
			error = persist_inode(inode);
			if (error != 0) {
				ui->direct[logical] = 0;
				ui->blocks -= s->bsize / UFS_SECTOR_SIZE;

				/*
				 * Failure can follow a committed write
				 * (including replay).  Confirm pointer removal
				 * before recycling the allocation.
				 */
				rollback_value = persist_inode(inode);
				if (rollback_value == 0) {
					rollback_value = order_barrier(
						inode->i_mount);
				}

				/* Only an unreachable block may be freed. */
				if (rollback_value == 0) {
					rollback_value = free_block(
						inode->i_mount, allocated_value,
						inode->i_uid, inode->i_gid);
				}

				/*
				 * The block may still be reachable and is now
				 * unaccounted, so nothing more may be written.
				 */
				if (rollback_value != 0)
					stop_writing(inode->i_mount, "a block allocation could not be rolled back", rollback_value);

				return error;	/* Failed. */
			}
		}

		/* Succeeded: the direct pointer names the fragment. */
		*result = ui->direct[logical];

		return 0;
	}

	/*
	 * Finds which indirect level covers the block.  Each level spans
	 * nindir times as much as the one below it.
	 */
	logical -= UFS_NDADDR;
	for (level = 0; level < UFS_NIADDR; level++) {
		if (logical < span)
			break;

		logical -= span;

		/*
		 * A span this wide cannot be represented, let alone addressed.
		 */
		if (span > UINT64_MAX / s->nindir)
			return EOVERFLOW;	/* Failed. */

		span *= s->nindir;
	}

	/* A block past the last indirect level is past the largest file. */
	if (level == UFS_NIADDR)
		return EFBIG;	/* Failed. */

	/* The root of that level may itself still have to be allocated. */
	root = &ui->indirect[level];
	if (*root == 0) {
		error = allocate_indirect_block(inode, &allocated_value);
		if (error != 0)
			return error;	/* Failed. */

		*root = allocated_value;
		ui->blocks += s->bsize / UFS_SECTOR_SIZE;

		/* Make the allocation reachable before user data I/O. */
		error = persist_inode(inode);
		if (error != 0) {
			*root = 0;
			ui->blocks -= s->bsize / UFS_SECTOR_SIZE;

			/*
			 * Failure can follow a committed write (including
			 * replay).  Confirm pointer removal before recycling
			 * the allocation.
			 */
			rollback_value = persist_inode(inode);
			if (rollback_value == 0)
				rollback_value =
					order_barrier(inode->i_mount);

			/* Only an unreachable block may be freed. */
			if (rollback_value == 0) {
				rollback_value = free_block(inode->i_mount,
							    allocated_value,
							    inode->i_uid,
							    inode->i_gid);
			}

			/*
			 * The block may still be reachable and is now
			 * unaccounted, so nothing more may be written.
			 */
			if (rollback_value != 0)
				stop_writing(inode->i_mount, "a block allocation could not be rolled back", rollback_value);

			return error;	/* Failed. */
		}
	}

	/* Walks down one indirect level per pass, to the fragment itself. */
	fragment = *root;
	for (depth = level + 1U; depth != 0; depth--) {
		/*
		 * The entry to follow is the logical block divided by the span.
		 */
		divisor = 1;
		for (n = 1; n < depth; n++)
			divisor *= s->nindir;
		index = (uint32_t)(logical / divisor);
		logical %= divisor;

		/* Reads the indirect block this level is named by. */
		block = stage_take(state(inode->i_mount), UFS_STAGE_POINTER);

		error = read_block(inode->i_mount, fragment, block);
		if (error != 0) {
			stage_give(state(inode->i_mount), UFS_STAGE_POINTER, block);

			return error;	/* Failed. */
		}

		/* An empty entry is a hole this pass has to fill. */
		next = ufs_get64(block, (size_t)index * 8U, s->swapped);
		if (next == 0) {
			allocated_value = 0;

			/*
			 * Takes a block: an indirect block for a level above
			 * the last, else the file's own block.
			 */
			if (depth > 1U) {
				error = allocate_indirect_block(inode, &next);
			} else {
				error = allocate_block(inode->i_mount, inode->i_uid,
						       inode->i_gid, &next);
			}

			/* Publishes the block into the entry. */
			if (error == 0) {
				allocated_value = next;

				ufs_put64(block,
					  (size_t)index * 8U,
					  next,
					  s->swapped);

				error = write_block(inode->i_mount,
						    fragment,
						    block);
			}

			if (error != 0) {
				if (allocated_value != 0) {
					/*
					 * A short write may have published the
					 * pointer even though write_block()
					 * reported EIO.  Make it unreachable
					 * before returning its block.
					 */
					ufs_put64(block, (size_t)index * 8U, 0, s->swapped);
					rollback_error = write_block(inode->i_mount, fragment, block);
					if (rollback_error == 0) {
						rollback_error = order_barrier(inode->i_mount);
					}

					/*
					 * Only an unreachable block may be
					 * freed.
					 */
					if (rollback_error == 0) {
						rollback_error = free_block(inode->i_mount,
									    allocated_value,
									    inode->i_uid,
									    inode->i_gid);
					}

					if (rollback_error != 0) {
						/*
						 * The block may remain reachable.  Never free
						 * uncertain storage or continue writable.
						 */
						ui->blocks += s->bsize / UFS_SECTOR_SIZE;
						stop_writing(inode->i_mount, "an indirect block allocation could not be rolled back", rollback_error);
					}
				}

				stage_give(state(inode->i_mount), UFS_STAGE_POINTER, block);

				/* Failed. */
				return error;
			}

			ui->blocks += s->bsize / UFS_SECTOR_SIZE;
		}

		/*
		 * Refuses an entry that names no block of the volume: the
		 * indirect block is corrupt, and its entry must not be taken
		 * for a block of the file (BUG-294).
		 */
		inside = fragment_in_volume(s, next);
		if (!inside) {
			kern_logf("ufs: %s: inode %llu: indirect block %llu names block %llu at entry %u, outside the volume\n",
				  inode->i_mount->m_disk->d_name,
				  (unsigned long long)inode->i_ino,
				  (unsigned long long)fragment,
				  (unsigned long long)next,
				  (unsigned)index);
			stage_give(state(inode->i_mount), UFS_STAGE_POINTER, block);

			/* Failed: the file's block map is corrupt. */
			return EIO;
		}

		/* Follows the entry down to the next level. */
		stage_give(state(inode->i_mount), UFS_STAGE_POINTER, block);
		fragment = next;
	}

	/* Succeeded: the walk ended on the fragment the caller asked for. */
	*result = fragment;
	return 0;
}

/*
 * Measures an existing physical run without changing allocation or publishing
 * size.
 */
static size_t
content_run_bytes(
	struct inode *inode,
	uint64_t logical,
	uint64_t first,
	size_t remaining,
	int writing,
	int *mapping_error,
	struct ufs_bmap_memo *memo)
{
	const struct ufs_super *super;
	struct ufs_mount_state *ms;
	uint64_t boundary;
	uint64_t maximum;
	uint64_t blocks;
	uint64_t next;
	int error;
	uint64_t journal_blocks;

	/*
	 * Bounds the mapping scan to one indirect leaf and the common byte
	 * limit.
	 */
	*mapping_error = 0;

	/* Takes the geometry the run is measured against. */
	super = &state(inode->i_mount)->super;
	if (first == 0 || first >= super->size ||
	    super->frag > super->size - first) {
		/* Succeeded. */
		return 0;
	}

	/* The run cannot be longer than what the caller still wants. */
	maximum = remaining / super->bsize;
	if (maximum > KERN_IO_BATCH_MAX / super->bsize)
		maximum = KERN_IO_BATCH_MAX / super->bsize;

	/* A run inside the direct blocks stops at the last of them. */
	if (logical < UFS_NDADDR)
		boundary = UFS_NDADDR - logical;
	else
		boundary =
			super->nindir - (logical - UFS_NDADDR) % super->nindir;

	/* Nor may it cross the indirect boundary it started inside. */
	if (maximum > boundary)
		maximum = boundary;

	/* Nor may it run past the end of the volume. */
	if (maximum > (super->size - first) / super->frag)
		maximum = (super->size - first) / super->frag;

	/* Takes the mount state the journal geometry is read from. */
	ms = state(inode->i_mount);

	/* Preserves the existing journal's per-transaction payload capacity. */
	if (writing && ms->journal_enabled) {
		journal_blocks = ms->journal.sector_count;
		journal_blocks = journal_blocks > 2U ? journal_blocks - 2U : 0;
		journal_blocks /= super->bsize / UFS_SECTOR_SIZE;

		/* Nor may it be wider than the journal could carry. */
		if (maximum > journal_blocks)
			maximum = journal_blocks;
	}

	/* Stops before a hole, discontinuity or a failed optional lookahead. */
	if (maximum == 0)
		return 0;

	/* Extends the run while the blocks stay contiguous. */
	for (blocks = 1; blocks < maximum; blocks++) {
		/* Resolves the block that would continue the run. */
		error = bmap_memo(inode, logical + blocks, &next, memo);
		if (error != 0) {
			*mapping_error = error;
			break;
		}

		/* A hole or a gap ends the run. */
		if (next == 0 || next != first + blocks * super->frag)
			break;
	}

	/* Returns only the validated contiguous byte span. */
	return (size_t)blocks * super->bsize;
}

/*
 * Follows the sequential reader of a file and asks the buffer cache to read
 * the file's next blocks ahead of it (buf_prefetch()).
 *
 * A read that starts within the window of the last read's end counts as
 * sequential (the VM's own read-ahead reads a little ahead of its reader,
 * through here too); from the second such read on, the blocks from where
 * the last request stopped up to a window past this read are mapped and
 * asked for in runs of contiguous blocks.  Holes, a mapping error or a
 * full queue end the request early; the next read goes on from there.
 */
static void
read_ahead(
	struct inode *inode,
	uint64_t offset,
	size_t length)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	const struct ufs_super *super;
	struct ufs_bmap_memo *memo;
	uint64_t window;
	uint64_t end;
	uint64_t from;
	uint64_t to;
	uint64_t logical;
	uint64_t last;
	uint64_t fragment;
	uint64_t run_first;
	uint64_t run_blocks;
	uint64_t reached;
	uint64_t run_max;
	uint32_t sectors;
	uint32_t queued;
	unsigned long irq;
	int full;

	/* Reads ahead only where the cache can hold a window. */
	window = buf_prefetch_window();
	if (window == 0 || length == 0)
		return;
	ms = state(inode->i_mount);
	ui = info(inode);
	super = &ms->super;
	end = offset + length;

	/* Follows the stream and plans the request. */
	from = 0;
	to = 0;
	irq = spin_lock_irqsave(&ms->readahead_lock);

	if (ui->ra_sequential != 0 && offset + window >= ui->ra_next && offset <= ui->ra_next + window) {
		if (ui->ra_sequential < 2U)
			ui->ra_sequential++;
	} else {
		ui->ra_sequential = 1;
		ui->ra_issued = end;
	}
	if (end > ui->ra_next || ui->ra_sequential == 1U)
		ui->ra_next = end;
	if (ui->ra_sequential >= 2U) {
		from = ui->ra_issued > end ? ui->ra_issued : end;
		to = end + window;
		if (to > (uint64_t)inode->i_size)
			to = (uint64_t)inode->i_size;
		/* Asks again only once a run's worth has been read since. */
		if (to <= from || to - from < window / 4U)
			to = from;
		else
			ui->ra_issued = to;
	}

	spin_unlock_irqrestore(&ms->readahead_lock, irq);

	if (to <= from)
		return;

	/* Maps the whole blocks of [from, to) and asks for each contiguous run. */
	memo = kern_malloc(sizeof(*memo));
	if (memo != NULL)
		kern_memset(memo->valid, 0, sizeof(memo->valid));
	logical = (from + super->bsize - 1U) / super->bsize;
	last = (to + super->bsize - 1U) / super->bsize;
	run_max = KERN_IO_BATCH_MAX * 4U / super->bsize;
	run_first = 0;
	run_blocks = 0;
	reached = logical;
	full = 0;
	for (; logical < last && !full; logical++) {
		if (bmap_memo(inode, logical, &fragment, memo) != 0 || fragment == 0)
			break;

		/* A block with a page no write has reached yet ends the request like a hole. */
		if (ufs_unwritten_map(ms, fragment << super->fsbtodb, super->bsize / UFS_SECTOR_SIZE) != 0)
			break;
		if (run_blocks != 0 && fragment == run_first + run_blocks * super->frag && run_blocks < run_max) {
			run_blocks++;
			continue;
		}
		if (run_blocks != 0) {
			sectors = (uint32_t)(run_blocks * super->bsize / UFS_SECTOR_SIZE);
			queued = ufs_buf_prefetch(inode->i_mount->m_disk, run_first << super->fsbtodb, sectors);
			if (queued != sectors)
				full = 1;
			else
				reached = logical;
		}
		run_first = fragment;
		run_blocks = 1;
	}
	if (!full && run_blocks != 0) {
		sectors = (uint32_t)(run_blocks * super->bsize / UFS_SECTOR_SIZE);
		queued = ufs_buf_prefetch(inode->i_mount->m_disk, run_first << super->fsbtodb, sectors);
		if (queued == sectors)
			reached = logical;
		else
			full = 1;
	}

	kern_free(memo);

	/* What was not asked for is asked for by a later read. */
	if (reached * super->bsize < to) {
		irq = spin_lock_irqsave(&ms->readahead_lock);
		if (ui->ra_issued == to)
			ui->ra_issued = reached * super->bsize;
		spin_unlock_irqrestore(&ms->readahead_lock, irq);
	}
}

/*
 * Maps one run of a regular file's bytes for the page cache, which then
 * reads them from the disk itself, or writes its pages back over them (the
 * inode's data_map): the bytes from offset to the end of a run of holes, or
 * of blocks that lie one after another on the volume, at most length bytes
 * and never past the end of file.  No block is allocated, unless the run
 * is to be written (INODE_DATA_ALLOCATE, or INODE_DATA_ALLOCATE_WRITEBACK
 * from a page write-back; ufs_data_allocate()).
 *
 * A run to be written back is marked to go through the file's write when
 * the volume keeps a snapshot, which has to preserve the old contents of
 * what is overwritten, or when the batched journal has to carry it: its
 * blocks were freed by the running or the closed transaction, and a crash
 * that undoes the free has to find the old owner's block untouched.
 *
 * A run is marked as sharing a cache line when its first sector, or the
 * end of the fragments the file owns in its last block, is not on a page
 * of the volume: the rest of that page can be another owner's (another
 * file's fragments), and only the buffer cache keeps two owners of one
 * line apart.  The caller holds the inode's I/O lock, as a read does, so
 * the block pointers hold still.
 */
static int
ufs_data_map(
	struct inode *inode,
	off_t offset,
	uint64_t length,
	unsigned how,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	struct ufs_mount_state *ms;
	const struct ufs_super *super;
	struct ufs_bmap_memo *memo;
	uint64_t logical;
	uint64_t within;
	uint64_t wanted;
	uint64_t blocks;
	uint64_t first;
	uint64_t next;
	uint64_t run;
	uint64_t last;
	uint64_t owned;
	uint64_t start;
	uint64_t sectors;
	uint64_t skip;
	uint64_t unwritten;
	unsigned begin_flags;
	int error;

	(void)context;

	/* Leaves a volume whose data does not go through the page cache to the file's read and write. */
	ms = state(inode->i_mount);
	if (ms == NULL || !ms->page_io)
		return EOPNOTSUPP;

	/*
	 * A volume that takes no write refuses the page cache's write-backs and
	 * allocations too, and says so before it says its maps are refused.
	 */
	if (!ms->writable &&
	    (how == INODE_DATA_ALLOCATE ||
	     how == INODE_DATA_ALLOCATE_WRITEBACK ||
	     how == INODE_DATA_WRITEBACK))
		return EROFS;

	/* A volume whose journal was discarded after a stop maps nothing (j3_discard). */
	if (ms->j3.read_poisoned)
		return EIO;

	/* Refuses a kind of mapping nothing here knows. */
	if (how != INODE_DATA_READ &&
	    how != INODE_DATA_ALLOCATE &&
	    how != INODE_DATA_ALLOCATE_WRITEBACK &&
	    how != INODE_DATA_WRITEBACK)
		return EOPNOTSUPP;

	/*
	 * A run to be written allocates its holes first; a page write-back's
	 * allocation does not wait for memory.
	 */
	if (how == INODE_DATA_ALLOCATE || how == INODE_DATA_ALLOCATE_WRITEBACK) {
		begin_flags = 0;
		if (how == INODE_DATA_ALLOCATE_WRITEBACK)
			begin_flags = J3_BEGIN_NOSHORT;
		error = ufs_data_allocate(inode, offset, length, begin_flags, context, extent);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/* Rejects a run that is not a regular file's, or not on a sector, or past the end. */
	if (extent == NULL || inode->i_type != INODE_REG || offset < 0 ||
	    length == 0 || offset % UFS_SECTOR_SIZE != 0 || offset >= inode->i_size)
		return EINVAL;
	if (length > (uint64_t)(inode->i_size - offset))
		length = (uint64_t)(inode->i_size - offset);

	/* The block the run starts in, and the blocks the request reaches into. */
	super = &ms->super;
	logical = (uint64_t)offset / super->bsize;
	within = (uint64_t)offset % super->bsize;
	wanted = (within + length + super->bsize - 1U) / super->bsize;

	/* Maps the first block, reading each sector of pointers once for the run. */
	memo = kern_malloc(sizeof(*memo));
	if (memo != NULL)
		kern_memset(memo->valid, 0, sizeof(memo->valid));
	error = bmap_memo(inode, logical, &first, memo);
	if (error != 0) {
		kern_free(memo);
		return error;
	}

	/* Refuses a block that lies outside the volume. */
	if (first != 0 && (first >= super->size || super->frag > super->size - first)) {
		kern_free(memo);
		return EIO;
	}

	/*
	 * Extends the run while the next block is a hole too, or lies right
	 * after the last on the volume; a block that cannot be mapped ends
	 * the run, and the next call reports it.
	 */
	for (blocks = 1; blocks < wanted; blocks++) {
		error = bmap_memo(inode, logical + blocks, &next, memo);
		if (error != 0)
			break;
		if (first == 0) {
			if (next != 0)
				break;
		} else if (next != first + blocks * super->frag ||
		    next >= super->size || super->frag > super->size - next) {
			break;
		}
	}
	kern_free(memo);

	/* The bytes the run covers, from offset. */
	run = blocks * super->bsize - within;
	if (run > length)
		run = length;
	extent->offset = offset;
	extent->length = run;
	extent->flags = 0;

	/* A hole is all of its blocks. */
	if (first == 0) {
		extent->kind = INODE_DATA_HOLE;
		extent->sector = 0;
		return 0;
	}

	/* A mapped run starts at its first block's sector. */
	extent->kind = INODE_DATA_MAPPED;
	start = (first << super->fsbtodb) + within / UFS_SECTOR_SIZE;
	extent->sector = start;

	/*
	 * The file owns its last block only up to the fragment that holds its
	 * end, when that block is one of the direct ones.
	 */
	owned = run;
	if ((uint64_t)offset + run == (uint64_t)inode->i_size) {
		last = ((uint64_t)inode->i_size - 1U) / super->bsize;
		owned = (uint64_t)inode->i_size - last * super->bsize;
		if (last < UFS_NDADDR)
			owned = (owned + super->fsize - 1U) / super->fsize * super->fsize;
		else
			owned = super->bsize;
		owned += (last - logical) * super->bsize - within;
	}

	/* A run that does not start and end on pages of the volume shares its lines. */
	if ((start * UFS_SECTOR_SIZE) % KERN_PAGE_SIZE != 0 ||
	    (start * UFS_SECTOR_SIZE + owned) % KERN_PAGE_SIZE != 0)
		extent->flags |= INODE_DATA_SHARED_LINE;

	/* Pages no write has reached yet read as a hole does; the run ends where they begin or end. */
	if (how == INODE_DATA_READ) {
		ufs_unwritten_find(ms, start, (run + UFS_SECTOR_SIZE - 1U) / UFS_SECTOR_SIZE, &skip, &unwritten);
		if (unwritten != 0 && skip != 0) {
			extent->length = skip * UFS_SECTOR_SIZE;
		} else if (unwritten != 0) {
			extent->kind = INODE_DATA_HOLE;
			extent->sector = 0;
			extent->flags = 0;
			if (unwritten * UFS_SECTOR_SIZE < run)
				extent->length = unwritten * UFS_SECTOR_SIZE;
		}

		/* Succeeded: a run read needs nothing more. */
		return 0;
	}

	/* A snapshot preserves what is overwritten, in the file's write. */
	if (ms->snapshot_available)
		extent->flags |= INODE_DATA_THROUGH_FILE;

	/*
	 * A run over new blocks a commit waits for is noted, so that the
	 * commit neither seals before the write ends nor writes zeroes over
	 * it (j3_ordered_writeback_begin).  No block of a file lies among the
	 * blocks a commit not yet durable freed: the allocators hold those
	 * back.
	 */
	if (ms->j3.active) {
		sectors = (run + UFS_SECTOR_SIZE - 1U) / UFS_SECTOR_SIZE;
		mutex_lock(&ms->j3.lock);
		j3_ordered_writeback_begin(&ms->j3, start, sectors, extent);
		mutex_unlock(&ms->j3.lock);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Ends the page cache's own write of a run that ufs_data_map() noted over
 * ordered runs (INODE_DATA_ORDERED): the pages it carried need nothing
 * more when the write reached the disk (error 0), and still need their
 * bytes when it failed or went on to the file's write instead (which
 * settles them as its bytes enter the buffer cache).  Wakes a seal that
 * waits for the write.
 */
static void
ufs_data_written(
	struct inode *inode,
	const struct inode_data_extent *extent,
	int error)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	uint64_t sectors;

	/* Only a run the mapping noted has a write to end. */
	ms = state(inode->i_mount);
	if (ms == NULL || extent == NULL || (extent->flags & INODE_DATA_ORDERED) == 0)
		return;

	/* Ends the write over both transactions' runs, under the journal lock. */
	j3 = &ms->j3;
	sectors = (extent->length + UFS_SECTOR_SIZE - 1U) / UFS_SECTOR_SIZE;
	mutex_lock(&j3->lock);
	ufs_ordered_write_end(j3->ordered, j3->ordered_count, extent->sector, sectors, error == 0);
	ufs_ordered_write_end(j3->closed_ordered, j3->closed_ordered_count, extent->sector, sectors, error == 0);
	waitq_wake_all(&j3->ordered_idle);
	mutex_unlock(&j3->lock);
}

/*
 * Decides whether the page cache may read the volume's files from the disk
 * itself: not with the tail journal, whose committed images of the blocks
 * are read through it; not when a block is smaller than a page; not when
 * the volume does not start on a page of the disk under it, where every
 * page of data would share a line with the next; and not when the boot
 * parameters turn it off (ufs.pageio=0).
 */
static void
page_io_start(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct disk *leaf;
	const char *line;
	uint64_t mapped;
	int error;
	int off;

	/* Leaves the files to their own reads unless every condition holds. */
	ms->page_io = 0;
	line = kern_boot_handoff("boot.command-line");
	off = 0;
	if (line != NULL)
		off = kern_boot_parameters_token_present(line, UFS_PAGE_IO_OFF_TOKEN);
	if (off)
		return;
	if (ms->journal_enabled)
		return;
	if (ms->super.bsize < KERN_PAGE_SIZE || ms->super.bsize % KERN_PAGE_SIZE != 0)
		return;

	/* Finds where the volume starts on the disk that holds its lines. */
	error = disk_resolve_range(mountp->m_disk, 0, 1, &leaf, &mapped);
	if (error != 0)
		return;
	if (leaf->d_block_size == 0 || mapped > UINT64_MAX / leaf->d_block_size ||
	    mapped * leaf->d_block_size % KERN_PAGE_SIZE != 0) {
		kern_logf("ufs: %s: the volume does not start on a page of %s; its files are read through the buffer cache\n",
			  mountp->m_disk->d_name, leaf->d_name);
		return;
	}

	/* Succeeded: the page cache reads the files' data itself. */
	ms->page_io = 1;
}

/*
 * Reads a file's bytes, mapping its blocks with one memo of indirect
 * sectors for the whole read (without one when there is no memory for it).
 */
static ssize_t
pread_inode(
	struct inode *inode,
	void *buffer,
	size_t length,
	off_t offset)
{
	struct ufs_bmap_memo *memo;
	ssize_t result;

	/* A volume whose journal was discarded after a stop reads nothing (j3_discard). */
	if (state(inode->i_mount)->j3.read_poisoned)
		return -EIO;

	/* Reads with a fresh memo. */
	memo = kern_malloc(sizeof(*memo));
	if (memo != NULL)
		kern_memset(memo->valid, 0, sizeof(memo->valid));
	result = pread_inode_memo(inode, buffer, length, offset, memo);
	kern_free(memo);

	/* Reports what the read did. */
	return result;
}

/*
 * Reads full mapped runs directly and retains block scratch for edges and
 * holes.
 */
static ssize_t
pread_inode_memo(
	struct inode *inode,
	void *buffer,
	size_t length,
	off_t offset,
	struct ufs_bmap_memo *memo)
{
	const struct ufs_super *super;
	uint8_t *scratch;
	size_t done;
	size_t within;
	size_t amount;
	uint64_t position;
	uint64_t logical;
	uint64_t fragment;
	uint64_t skip;
	uint64_t unwritten;
	int error;
	int mapping_error;

	/* Clips the request to the current file contents. */
	super = &state(inode->i_mount)->super;

	/* Rejects an offset before the start of the file. */
	if (offset < 0)
		return -EINVAL;

	/* Succeeded: a read at or past the end returns nothing. */
	if (offset >= inode->i_size || length == 0)
		return 0;

	/* Clamps the run to what is left of the file. */
	if ((uint64_t)length > (uint64_t)inode->i_size - (uint64_t)offset)
		length = (size_t)((uint64_t)inode->i_size - (uint64_t)offset);

	/* Asks for the blocks a sequential reader of a file reads next. */
	if (inode->i_type == INODE_REG)
		read_ahead(inode, (uint64_t)offset, length);

	/*
	 * Uses caller storage for complete blocks in each validated mapped run.
	 */
	scratch = NULL;
	done = 0;
	while (done < length) {
		position = (uint64_t)offset + done;
		logical = position / super->bsize;
		within = (size_t)(position % super->bsize);

		/* Resolves the block this offset falls in. */
		error = bmap_memo(inode, logical, &fragment, memo);
		if (error != 0) {
			kern_free(scratch);

			/* A short read reports what it did transfer. */
			if (done != 0)
				return (ssize_t)done;

			return -error;	/* Failed. */
		}

		mapping_error = 0;

		/* A whole block is read straight into the caller buffer. */
		amount = within == 0 ?
			content_run_bytes(inode, logical, fragment, length - done, 0, &mapping_error, memo) :
			0;

		/* The run stops before a block with a page no write has reached yet, which is read by itself. */
		if (amount != 0) {
			ufs_unwritten_find(state(inode->i_mount), (uint64_t)fragment << super->fsbtodb,
			    amount / UFS_SECTOR_SIZE, &skip, &unwritten);
			if (skip < amount / UFS_SECTOR_SIZE) {
				amount = (size_t)skip * UFS_SECTOR_SIZE;
				amount -= amount % super->bsize;
			}
		}
		if (amount != 0) {
			io_stats_record(IO_UFS_CONTENT_READ, amount);
			error = observed_disk_read(
				inode->i_mount->m_disk,
				(uint64_t)fragment << super->fsbtodb,
				(uint32_t)(amount / UFS_SECTOR_SIZE),
				(uint8_t *)buffer + done);
		} else if (fragment != 0 &&
		    pread_edge(inode, fragment, within,
		    length - done, (uint8_t *)buffer + done, &amount) == 0) {
			/* A few sectors of a block were read without staging. */
			error = 0;
		} else {
			/*
			 * Allocates edge scratch only when the request needs
			 * it.
			 */
			if (scratch == NULL) {
				/*
				 * Takes the staging a partial block is read
				 * through.
				 */
				scratch = kern_malloc(super->bsize);
				if (scratch == NULL) {
					return done != 0 ? (ssize_t)done
						: -ENOMEM;
				}
			}

			/* A partial block is read to the end of that block. */
			amount = super->bsize - within;
			if (amount > length - done)
				amount = length - done;

			/* Reads the block the run continues in. */
			error = read_content_block(inode->i_mount, fragment,
						   scratch, NULL);
			if (error == 0) {
				kern_memcpy((uint8_t *)buffer + done,
				       scratch + within, amount);
			}
		}
		if (error != 0) {
			kern_free(scratch);

			/* A short read reports what it did transfer. */
			if (done != 0)
				return (ssize_t)done;

			return -error;	/* Failed. */
		}

		done += amount;

		/* A mapping failure leaves the read short rather than wrong. */
		if (mapping_error != 0)
			break;
	}

	kern_free(scratch);

	/* Reports the successfully read prefix. */
	return (ssize_t)done;
}

/*
 * Reads a short piece of one block, only the sectors it covers, into the
 * caller's buffer.  Reports ENOSPC when the piece spans more sectors than
 * it stages on the stack, or the block has a page no write has reached yet,
 * for the caller's whole-block path.
 */
static int
pread_edge(
	struct inode *inode,
	uint64_t fragment,
	size_t within,
	size_t wanted,
	uint8_t *buffer,
	size_t *amount)
{
	const struct ufs_super *super;
	uint8_t edge[4U * UFS_SECTOR_SIZE];
	size_t first;
	size_t sectors;
	size_t length;
	int error;

	/* Clips the piece to the end of its block and counts its sectors. */
	super = &state(inode->i_mount)->super;
	length = super->bsize - within;
	if (length > wanted)
		length = wanted;
	first = within / UFS_SECTOR_SIZE;
	sectors = (within + length + UFS_SECTOR_SIZE - 1U) / UFS_SECTOR_SIZE -
	    first;
	if (sectors * UFS_SECTOR_SIZE > sizeof(edge))
		return ENOSPC;
	if (ufs_unwritten_map(state(inode->i_mount), fragment << super->fsbtodb, super->bsize / UFS_SECTOR_SIZE) != 0)
		return ENOSPC;

	/* Reads the covering sectors and copies the piece out. */
	io_stats_record(IO_UFS_CONTENT_READ, sectors * UFS_SECTOR_SIZE);
	error = read_metadata_sectors(inode->i_mount,
	    (fragment << super->fsbtodb) + first, (uint32_t)sectors, edge);
	if (error != 0)
		return error;
	kern_memcpy(buffer, edge + within % UFS_SECTOR_SIZE, length);
	*amount = length;

	/* Succeeded. */
	return 0;
}

/* Locates the shared on-disk block containing a dinode. */
static uint64_t
inode_fragment(
	struct inode *inode)
{
	uint64_t fragment;
	struct ufs_mount_state *ms;
	uint32_t number;
	uint32_t cg;
	uint32_t index;

	ms = state(inode->i_mount);
	number = (uint32_t)inode->i_ino;
	cg = number / ms->super.ipg;
	index = number % ms->super.ipg;

	/* The fragment the inode block starts at. */
	fragment = cgstart(&ms->super, cg) + ms->super.iblkno + (index / ms->super.inopb) * ms->super.frag;

	/* Reports that fragment. */
	return fragment;
}

/* Patches only one prepared dinode into a caller-owned shared block image. */
static void
encode_inode_locked(
	struct inode *inode,
	uint8_t *block)
{
	struct ufs_inode_info *ui;
	struct ufs_mount_state *ms;
	uint32_t index;
	uint8_t *raw;
	unsigned n;

	ui = info(inode);
	ms = state(inode->i_mount);
	index = (uint32_t)inode->i_ino % ms->super.ipg;

	/* Where inside the shared block this one inode is written. */
	raw = block + (index % ms->super.inopb) * UFS_DINODE_SIZE;

	/* The file type and the permission bits, as one stored mode word. */
	ufs_put16(raw, UFS_DI_MODE, (uint16_t)inode->i_mode,
		  ms->super.swapped);

	/* How many names in the file system point at this inode. */
	ufs_put16(raw, UFS_DI_NLINK, (uint16_t)inode->i_linkcount,
		  ms->super.swapped);

	/* Which file of those that had this number in turn the inode is. */
	ufs_put32(raw, UFS_DI_GEN, ui->generation, ms->super.swapped);

	/* The length of the file, in bytes. */
	ufs_put64(raw, UFS_DI_SIZE, (uint64_t)inode->i_size,
		  ms->super.swapped);

	/* When the contents were last read, in seconds and nanoseconds. */
	ufs_put64(raw, UFS_DI_ATIME, (uint64_t)inode->i_atime.tv_sec,
		  ms->super.swapped);
	ufs_put32(raw, UFS_DI_ATIMENSEC, (uint32_t)inode->i_atime.tv_nsec,
		  ms->super.swapped);

	/* When they were last written. */
	ufs_put64(raw, UFS_DI_MTIME, (uint64_t)inode->i_mtime.tv_sec,
		  ms->super.swapped);
	ufs_put32(raw, UFS_DI_MTIMENSEC, (uint32_t)inode->i_mtime.tv_nsec,
		  ms->super.swapped);

	/* And when the inode itself last changed. */
	ufs_put64(raw, UFS_DI_CTIME, (uint64_t)inode->i_ctime.tv_sec,
		  ms->super.swapped);
	ufs_put32(raw, UFS_DI_CTIMENSEC, (uint32_t)inode->i_ctime.tv_nsec,
		  ms->super.swapped);

	/* Notes the times written, for ufs_touched(). */
	ui->disk_mtime = inode->i_mtime.tv_sec;
	ui->disk_ctime = inode->i_ctime.tv_sec;

	/* How many bytes of extended attributes the inode carries. */
	ufs_put32(raw, UFS_DI_EXTSIZE, ui->extattr_size, ms->super.swapped);

	/* And the blocks those attributes live in. */
	for (n = 0; n < UFS_NXADDR; n++) {
		ufs_put64(raw,
			  UFS_DI_EXTB + n * 8U,
			  ui->extattr[n],
			  ms->super.swapped);
	}

	/* A device inode keeps its number where the first block would be. */
	if (inode->i_type == INODE_CHAR || inode->i_type == INODE_BLOCK) {
		kern_memset(raw + UFS_DI_DB, 0, 120U);

		ufs_put64(raw,
			  UFS_DI_DB,
			  (uint64_t)inode->i_rdev,
			  ms->super.swapped);

		/* A device inode has no indirect blocks to write. */
		for (n = 0; n < UFS_NIADDR; n++) {
			ufs_put64(raw,
				  UFS_DI_IB + n * 8U,
				  0,
				  ms->super.swapped);
		}
	} else if (inode->i_type == INODE_SYMLINK &&
		   (uint64_t)inode->i_size <= ms->super.maxsymlinklen &&
		   inode->i_size <= 120) {
		kern_memset(raw + UFS_DI_DB, 0, 120U);
		kern_memcpy(raw + UFS_DI_DB, ui->shortlink, (size_t)inode->i_size);
	} else {
		/* Writes the direct block pointers. */
		for (n = 0; n < UFS_NDADDR; n++) {
			ufs_put64(raw,
				  UFS_DI_DB + n * 8U,
				  ui->direct[n],
				  ms->super.swapped);
		}

		/* Writes the indirect block pointers. */
		for (n = 0; n < UFS_NIADDR; n++) {
			ufs_put64(raw,
				  UFS_DI_IB + n * 8U,
				  ui->indirect[n],
				  ms->super.swapped);
		}
	}

	/* How many 512-byte sectors the file and its attributes occupy. */
	ufs_put64(raw, UFS_DI_BLOCKS, ui->blocks, ms->super.swapped);

	/* And the two identities the file is accounted against. */
	ufs_put32(raw, UFS_DI_UID, inode->i_uid, ms->super.swapped);
	ufs_put32(raw, UFS_DI_GID, inode->i_gid, ms->super.swapped);
}

/* Loads shared bytes once before encoding a private or public inode image. */
static int
prepare_inode_locked(
	struct inode *inode,
	uint8_t *block,
	uint64_t *location)
{
	int error;

	*location = inode_fragment(inode);

	/* Reads the block the inode lives in. */
	error = read_block(inode->i_mount, *location, block);
	if (error != 0)
		return error;

	encode_inode_locked(inode, block);

	/* Succeeded. */
	return 0;
}

/* Takes the scratch pool's buffers for a mount being set up. */
static int
scratch_pool_init(
	struct ufs_mount_state *ms)
{
	size_t bytes;
	unsigned n;

	/* Sizes a slot for a block, or for the superblock when that is larger. */
	ms->scratch_bytes = ms->super.bsize;
	if (ms->scratch_bytes < UFS_SBLOCK_SIZE)
		ms->scratch_bytes = UFS_SBLOCK_SIZE;
	kern_memset(ms->scratch_held, 0, sizeof(ms->scratch_held));

	/* Takes each role's buffer. */
	for (n = 0; n < UFS_SCRATCH_SLOTS; n++) {
		/* The truncate's holds a block of each indirect level and the tail block. */
		bytes = ms->scratch_bytes;
		if (n == (unsigned)UFS_STAGE_TRUNC)
			bytes = (size_t)(UFS_NIADDR + 1U) * ms->super.bsize;
		ms->scratch[n] = kern_malloc(bytes);
		if (ms->scratch[n] == NULL)
			return ENOMEM;
	}

	/* Takes the block of zeroes new blocks are written from. */
	ms->zero = kern_calloc(1, ms->super.bsize);
	if (ms->zero == NULL)
		return ENOMEM;

	/* Succeeded: every role's buffer is free. */
	return 0;
}

/* Gives the scratch pool's buffers back with the mount. */
static void
scratch_pool_free(
	struct ufs_mount_state *ms)
{
	unsigned n;

	/* Frees each slot that was taken; kern_free() ignores an empty one. */
	for (n = 0; n < UFS_SCRATCH_SLOTS; n++) {
		kern_free(ms->scratch[n]);
		ms->scratch[n] = NULL;
	}
	kern_free(ms->zero);
	ms->zero = NULL;
}

/*
 * Takes the staging buffer of a role, cleared when zero.  The caller holds
 * the role's lock, under which the buffer is its alone, and gives it back
 * before letting the lock go.
 */
static uint8_t *
scratch_take(
	struct ufs_mount_state *ms,
	enum ufs_stage stage,
	int zero)
{
#ifdef KERN_TEST_CHECKPOINTS
	scratch_check(ms, stage, 1);
#endif
	ms->scratch_held[stage] = 1;

	/* Clears it when the caller wants it so. */
	if (zero)
		kern_memset(ms->scratch[stage], 0, ms->scratch_bytes);

	/* Succeeded: the buffer is the caller's until scratch_give(). */
	return ms->scratch[stage];
}

/* The lock of the truncate, the content or the pointer staging. */
static struct mutex *
stage_lock(
	struct ufs_mount_state *ms,
	enum ufs_stage stage)
{
	if (stage == UFS_STAGE_TRUNC)
		return &ms->trunc_stage_lock;
	if (stage == UFS_STAGE_CONTENT)
		return &ms->content_stage_lock;
	return &ms->pointer_stage_lock;
}

/*
 * Takes the volume's own truncate, content or pointer staging, waiting for
 * the one holder's device I/O at most.  Given back with stage_return() before any
 * journal operation begins.
 */
static uint8_t *
stage_borrow(
	struct ufs_mount_state *ms,
	enum ufs_stage stage)
{
	uint8_t *block;

	mutex_lock(stage_lock(ms, stage));
	block = scratch_take(ms, stage, 0);

	/* Succeeded: the block is the caller's. */
	return block;
}

/* Gives a borrowed truncate, content or pointer staging back. */
static void
stage_return(
	struct ufs_mount_state *ms,
	enum ufs_stage stage)
{
	scratch_give(ms, stage);
	mutex_unlock(stage_lock(ms, stage));
}

/*
 * Takes a block to stage a file's partial block or an indirect block in: from
 * the heap, or, when that is refused, the volume's own.  Given back with
 * stage_give().
 */
static uint8_t *
stage_take(
	struct ufs_mount_state *ms,
	enum ufs_stage stage)
{
	uint8_t *block;

	block = kern_malloc(ms->super.bsize);
	if (block == NULL)
		block = stage_borrow(ms, stage);

	/* Succeeded: the block is the caller's. */
	return block;
}

/* Gives back a block stage_take() took. */
static void
stage_give(
	struct ufs_mount_state *ms,
	enum ufs_stage stage,
	uint8_t *block)
{
	if (block != ms->scratch[stage]) {
		kern_free(block);
		return;
	}
	stage_return(ms, stage);
}

/* Gives a role's staging buffer back. */
static void
scratch_give(
	struct ufs_mount_state *ms,
	enum ufs_stage stage)
{
#ifdef KERN_TEST_CHECKPOINTS
	scratch_check(ms, stage, 0);
#endif
	ms->scratch_held[stage] = 0;
}

#ifdef KERN_TEST_CHECKPOINTS
/* Stops a test build that takes a role twice, or without its lock. */
static void
scratch_check(
	struct ufs_mount_state *ms,
	enum ufs_stage stage,
	int taking)
{
	struct mutex *lock;
	int owned;

	lock = &ms->namespace_lock;
	if (stage == UFS_STAGE_SUPER || stage == UFS_STAGE_INODE)
		lock = &ms->lock;
	if (stage == UFS_STAGE_MERGE)
		lock = &ms->j3.lock;
	if (stage == UFS_STAGE_TRUNC || stage == UFS_STAGE_CONTENT || stage == UFS_STAGE_POINTER)
		lock = stage_lock(ms, stage);

	owned = mutex_owned(lock);
	if (!owned)
		HAL_FATAL("ufs: a staging buffer is used without its lock");
	if (taking && ms->scratch_held[stage])
		HAL_FATAL("ufs: a staging buffer is taken twice");
}
#endif

/* Reports whether the volume starts on a line of the disk that holds its lines. */
static int
j3_lines_aligned(
	struct mount *mountp)
{
	struct disk *leaf;
	uint64_t mapped;
	uint64_t off_line;
	int error;

	/* A volume that cannot be placed counts as off a line, which takes more lines. */
	error = disk_resolve_range(mountp->m_disk, 0, 1, &leaf, &mapped);
	if (error != 0 || leaf->d_block_size == 0)
		return 0;

	/* The bytes of its start past a line. */
	off_line = mapped % KERN_PAGE_SIZE * leaf->d_block_size % KERN_PAGE_SIZE;
	if (off_line != 0)
		return 0;

	/* It starts on a line. */
	return 1;
}

/* Writes one prepared shared-dinode image while preserving mount exclusion. */
static int
persist_inode_locked(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint64_t fragment;
	int error;

	/* Takes the inode block's staging; the mount lock is held. */
	ms = state(inode->i_mount);
	block = scratch_take(ms, UFS_STAGE_INODE, 0);

	/* Fills it with the inode as it now stands. */
	error = prepare_inode_locked(inode, block, &fragment);
	if (error == 0)
		error = write_block(inode->i_mount, fragment, block);

	/* Gives the staging back. */
	scratch_give(ms, UFS_STAGE_INODE);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Protects shared dinode blocks for ordinary metadata callers. */
static int
persist_inode(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	int error;

	/* Serialize the complete shared-block read/modify/write operation. */
	ms = state(inode->i_mount);

	mutex_lock(&ms->lock);
	error = persist_inode_locked(inode);
	mutex_unlock(&ms->lock);

	/* Report the original serialization result. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Serializes snapshot preservation, exact commit outcome and metadata
 * durability.
 */
static int
metadata_group_commit(
	struct mount *mountp,
	const struct ufs_journal_extent *extents,
	unsigned count,
	const struct io_context *context,
	struct ufs_transaction_outcome *outcome)
{
	struct ufs_mount_state *ms;
	struct io_context child;
	uint64_t sequence;
	unsigned n;
	int error;
	int deferred;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	kern_memset(outcome, 0, sizeof(*outcome));

	/*
	 * Carries the logical owner through every snapshot and journal
	 * durability step.
	 */

	/* Opens an ordered child context, so the group is written in order. */
	error = io_context_child(&child, context, IO_CONTEXT_ORDERED);
	if (error != 0)
		return error;

	/*
	 * Policy-off drains under ms->lock after closing this admission query.
	 */
	deferred = context == NULL && writeback_mount_active(mountp);
	io_epoch_begin(&mountp->m_write_epoch);

	/*
	 * A snapshot has to keep the old contents of everything being written.
	 */
	if (ms->snapshot_available) {
		mutex_lock(&ms->snapshot_lock);
		ms->snapshot_io.context = &child;

		/*
		 * Preserves all original homes before a grouped checkpoint may
		 * overwrite any.
		 */
		for (n = 0; n < count; n++) {
			/*
			 * Preserves the sectors the group is about to
			 * overwrite.
			 */
			error = ufs_snapshot_preserve(&ms->snapshot,
						      extents[n].target,
						      extents[n].sectors);
			if (error != 0)
				break;
		}

		ms->snapshot_io.context = NULL;
	}

	/* Writes the group straight out when no journal carries it. */
	if (error == 0) {
		mutex_lock(&ms->journal_lock);
		error = journal_checkpoint_locked(mountp);

		/*
		 * Takes the sequence the journal will publish the group under.
		 */
		sequence = 0;
		if (error == 0) {
			journal_wait_readers(ms);
			ms->journal_io.context = &child;
			sequence = ms->journal.next_sequence;

			/*
			 * A deferred group is published now and written by the
			 * checkpoint.
			 */
			if (deferred) {
				/*
				 * Publishes the whole group into the journal.
				 */
				error = ufs_journal_publishv(&ms->journal, extents, count);
				if (error != 0 && ms->journal.pending_sequence != 0) {
					(void)ufs_journal_drain(&ms->journal);

					/* A group the drain wrote home is committed, not failed. */
					if (ms->journal.pending_sequence == 0 && ms->journal.committed_sequence == sequence)
						error = 0;
				}
			} else {
				error = ufs_journal_commitv(&ms->journal, extents, count);
			}
		}

		/*
		 * Sequence identity is unique until init; inspect before
		 * releasing admission.
		 */
		outcome->committed = sequence != 0 && ms->journal.committed_sequence == sequence;
		outcome->uncertain = ms->journal.poisoned ||
			(ms->journal.pending_sequence != 0 && !(error == 0 && outcome->committed && ms->journal.pending_ready));

		/* An uncertain outcome leaves the volume unwritable. */
		if (outcome->uncertain)
			stop_writing(mountp, "a metadata group commit has an uncertain outcome", error);

		ms->journal_io.context = NULL;
		mutex_unlock(&ms->journal_lock);
	}

	/* Releases the snapshot hold the preservation took. */
	if (ms->snapshot_available)
		mutex_unlock(&ms->snapshot_lock);

	io_epoch_end(&mountp->m_write_epoch);

	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Bounds a caller-owned image set by both memory and journal capacity. */
static void
metadata_images_init(
	struct ufs_metadata_images *images,
	struct mount *mountp,
	uint8_t *memory,
	size_t bytes)
{
	struct ufs_mount_state *ms;
	size_t sectors;

	/*
	 * Initializes an empty owner without allocating or publishing metadata.
	 */
	kern_memset(images, 0, sizeof(*images));
	ms = state(mountp);
	images->mountp = mountp;
	images->memory = memory;
	sectors = bytes / UFS_SECTOR_SIZE;

	/*
	 * Restricts admission to the active journal's payload and descriptor
	 * limits.
	 */
	if (sectors > UFS_JOURNAL_GROUP_SECTORS)
		sectors = UFS_JOURNAL_GROUP_SECTORS;

	/* A journal too small to hold a group carries none. */
	if (ms->journal.sector_count <= 2U)
		sectors = 0;
	else if (sectors > ms->journal.sector_count - 2U)
		sectors = ms->journal.sector_count - 2U;
	images->capacity = sectors * UFS_SECTOR_SIZE / ms->super.bsize;

	/* Bounds the images to what one journal group may name. */
	if (images->capacity > UFS_JOURNAL_EXTENTS)
		images->capacity = UFS_JOURNAL_EXTENTS;
}

/* Returns the unique private image of a block without losing earlier edits. */
static int
metadata_image_get(
	struct ufs_metadata_images *images,
	uint64_t fragment,
	uint8_t **result)
{
	struct ufs_mount_state *ms;
	struct ufs_journal_extent *extent;
	uint8_t *block;
	uint64_t sector;
	uint32_t sectors;
	unsigned n;
	int error;

	/*
	 * Validates the physical extent before matching it against existing
	 * owners.
	 */
	*result = NULL;
	ms = state(images->mountp);
	sectors = ms->super.bsize / UFS_SECTOR_SIZE;

	/* Refuses a fragment this volume geometry could not address. */
	if (fragment == 0 || ms->super.fsbtodb >= 64U ||
	    fragment > (UINT64_MAX >> ms->super.fsbtodb)) {
		/* Failed. */
		return EIO;
	}

	/* The sector that fragment starts at. */
	sector = fragment << ms->super.fsbtodb;
	if (sector > UINT64_MAX - sectors)
		return EIO;

	/*
	 * Reuses identical blocks and rejects aliasing through a partial
	 * overlap.
	 */
	for (n = 0; n < images->count; n++) {
		/* Looks for an extent this block already belongs to. */
		extent = &images->extents[n];
		if (extent->target == sector) {
			*result = images->memory + n * ms->super.bsize;
			/* Succeeded. */
			return 0;
		}

		/* The block falls inside an extent the group already holds. */
		if (sector < extent->target + extent->sectors &&
		    extent->target < sector + sectors) {
			/* Failed. */
			return EIO;
		}
	}

	/*
	 * Reads a new image only when its full block fits the reserved
	 * transaction.
	 */
	if (images->count >= images->capacity)
		return ENOSPC;

	block = images->memory + images->count * ms->super.bsize;

	/* Reads the block into the extent the group just took. */
	error = read_block(images->mountp, fragment, block);
	if (error != 0)
		return error;

	/*
	 * Admits only successfully loaded bytes and keeps the extent order
	 * stable.
	 */
	extent = &images->extents[images->count];
	extent->target = sector;
	extent->sectors = sectors;
	extent->payload = block;
	images->count++;
	*result = block;

	/*
	 * Returns the image for in-place private preparation under the mount
	 * lock.
	 */
	return 0;
}

/* Merges a prepared dinode into the unique image of its containing block. */
static int
metadata_image_inode(
	struct ufs_metadata_images *images,
	struct inode *prepared)
{
	uint8_t *block;
	int error;

	/* Rejects a foreign inode before interpreting its physical location. */
	if (prepared->i_mount != images->mountp)
		return EXDEV;

	/*
	 * Preserves any sibling edits already present in this private block.
	 * Stages the block the inode lives in.
	 */
	error = metadata_image_get(images, inode_fragment(prepared), &block);
	if (error != 0)
		return error;

	encode_inode_locked(prepared, block);

	/*
	 * Leaves live inode publication to the operation's committed outcome.
	 */
	return 0;
}

/* Commits allocation ownership and references under one exact journal owner. */
static int
allocation_group_commit(
	struct inode *inode,
	struct ufs_allocation_run *run,
	const struct io_context *context)
{
	struct mount *mountp;
	struct ufs_mount_state *ms;
	struct ufs_journal_extent extents[3 + UFS_NIADDR];
	struct kern_test_fault_result fault;
	struct ufs_transaction_outcome outcome;
	uint64_t fragment;
	unsigned count;
	unsigned n;
	int error;

	/*
	 * Prepares only this operation's dinode while the shared mount lock is
	 * held.
	 */
	mountp = inode->i_mount;
	ms = state(mountp);

	/* Stages the inode as it will stand once the run is published. */
	error = prepare_inode_locked(&run->image.inode, run->dinode, &fragment);
	if (error != 0)
		return error;

	/* Stages the superblock summaries the run changes. */
	error = prepare_super_summaries(mountp, run->summaries);
	if (error != 0)
		return error;

	/* The injected fault stands in for a cylinder-group write failure. */
	if (KERN_TEST_FAULT(KERN_TEST_FAULT_UFS_CG_WRITE, UINT32_MAX,
			    UINT32_MAX, &fault)) {
		/* Reports the injected error, or a device error by default. */
		if (fault.error != 0)
			return fault.error;	/* Failed. */

		/* Failed. */
		return EIO;
	}

	/*
	 * Describes disjoint shared blocks; core validation precedes every redo
	 * write.
	 */
	extents[0].target = (cgstart(&ms->super, ms->active_cg) + ms->super.cblkno) << ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = ms->cg;
	extents[1].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
	extents[1].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	extents[1].payload = run->summaries;
	extents[2].target = fragment << ms->super.fsbtodb;
	extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[2].payload = run->dinode;
	count = 3;

	/* Stages the tree nodes the run had to create. */
	if (run->tree_count != 0) {
		/*
		 * Includes every newly initialized node and its changed
		 * existing parent.
		 */
		for (n = 0; n < run->tree_count; n++) {
			extents[count].target = run->tree_targets[n]
				<< ms->super.fsbtodb;
			extents[count].sectors =
				ms->super.bsize / UFS_SECTOR_SIZE;
			extents[count].payload = run->tree_images[n];
			count++;
		}
	} else if (run->leaf != 0) {
		extents[3].target = run->leaf << ms->super.fsbtodb;
		extents[3].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		extents[3].payload = run->new_leaf;
		count++;
	}

	error = metadata_group_commit(mountp, extents, count, context, &outcome);
	run->committed = outcome.committed;
	run->uncertain = outcome.uncertain;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Prepares an absent suffix without installing empty nodes or live references.
 */
static int
allocation_missing_path(
	struct ufs_allocation_run *run,
	const struct ufs_super *super,
	uint64_t logical,
	unsigned depth)
{
	uint64_t divisor;
	unsigned n;
	unsigned slot;

	/* Allocates all private path images before quota or bitmap mutation. */
	run->tree_memory = kern_malloc(UFS_NIADDR * super->bsize);

	/* A run with no tree staging cannot record a path. */
	if (run->tree_memory == NULL)
		return ENOMEM;

	kern_memset(run->tree_memory, 0, UFS_NIADDR * super->bsize);

	/* Starts out with no level of the path recorded. */
	for (n = 0; n < UFS_NIADDR; n++)
		run->tree_images[n] = run->tree_memory + n * super->bsize;

	/* A path already recorded is not recorded twice. */
	if (run->tree_count != 0)
		kern_memcpy(run->tree_images[0], run->old_leaf, super->bsize);

	run->missing_nodes = depth;

	/*
	 * Records the pointer slot in each missing level, ending at a private
	 * leaf.
	 */
	while (depth != 0) {
		divisor = 1;

		/* The span this level covers. */
		for (n = 1; n < depth; n++)
			divisor *= super->nindir;

		slot = run->tree_count++;
		run->tree_indices[slot] = (unsigned)(logical / divisor);
		logical %= divisor;
		depth--;
	}

	run->index = run->tree_indices[run->tree_count - 1U];
	run->new_leaf = run->tree_images[run->tree_count - 1U];

	/*
	 * Leaves every physical address and inode root unpublished until
	 * reservation.
	 */
	return 0;
}

/*
 * Locates a leaf or prepares its missing path without publishing empty nodes.
 */
static int
allocation_run_leaf(
	struct inode *inode,
	uint64_t logical,
	unsigned *count,
	struct ufs_allocation_run *run)
{
	const struct ufs_super *super;
	struct ufs_inode_info *ui;
	uint64_t span;
	uint64_t divisor;
	uint64_t fragment;
	uint64_t entry;
	unsigned level;
	unsigned depth;
	unsigned index;
	unsigned n;
	uint64_t parent = 0;
	unsigned parent_index = 0;
	int error;

	/* Limit direct allocations to the current array of zero pointers. */
	super = &state(inode->i_mount)->super;
	ui = info(inode);

	/* A run inside the direct blocks needs no indirect walk. */
	if (logical < UFS_NDADDR) {
		run->index = (unsigned)logical;
		/* Counts how many of the direct blocks the run can cover. */
		for (n = 0; n < *count; n++) {
			/*
			 * The run stops at the last direct block, or at a
			 * filled one.
			 */
			if (logical + n >= UFS_NDADDR ||
			    ui->direct[logical + n] != 0)
				break;
		}

		*count = n;

		/* Succeeded. */
		return 0;
	}

	/* Select the indirect root and its checked logical range. */
	logical -= UFS_NDADDR;
	span = super->nindir;

	/* Finds which indirect level covers the block the run starts at. */
	for (level = 0; level < UFS_NIADDR; level++) {
		/* The level whose span reaches this block is the one to use. */
		if (logical < span)
			break;

		logical -= span;

		/*
		 * A span this wide cannot be represented, let alone addressed.
		 */
		if (span > UINT64_MAX / super->nindir)
			return EOVERFLOW;

		span *= super->nindir;
	}

	/*
	 * Traverses existing nodes, preparing an absent suffix only for grouped
	 * owners.
	 */
	if (level == UFS_NIADDR)
		return EFBIG;

	fragment = ui->indirect[level];

	/* Walks down one indirect level per pass, to the leaf itself. */
	for (depth = level + 1U; depth != 0; depth--) {
		/* A level that is not there yet has to be allocated. */
		if (fragment == 0) {
			/* Only a grouped run may allocate the path it walks. */
			if (!run->grouped) {
				*count = 0;

				/* Succeeded. */
				return 0;
			}

			run->root_level = level;
			run->missing_root = parent == 0;

			/*
			 * Remembers the block that will name the level being
			 * created.
			 */
			if (parent != 0) {
				run->tree_count = 1;
				run->tree_targets[0] = parent;
				run->tree_indices[0] = parent_index;
			}

			/* Records every level the run still has to allocate. */
			error = allocation_missing_path(run, super, logical, depth);
			if (error != 0)
				return error;

			/* The run stops at the end of the leaf it reached. */
			if (*count > super->nindir - run->index)
				*count = super->nindir - run->index;

			/* Succeeded. */
			return 0;
		}

		/* Reads the leaf so the entries around the run survive. */
		error = read_block(inode->i_mount, fragment, run->old_leaf);
		if (error != 0)
			return error;

		/*
		 * Consume one level while retaining the last leaf's original
		 * bytes.
		 */
		divisor = 1;

		/*
		 * The entry to follow is the logical block divided by the span.
		 */
		for (n = 1; n < depth; n++)
			divisor *= super->nindir;

		index = (unsigned)(logical / divisor);
		logical %= divisor;

		/* The last level is the leaf the run writes into. */
		if (depth == 1) {
			run->leaf = fragment;
			run->index = index;
			break;
		}

		parent = fragment;
		parent_index = index;
		fragment = ufs_get64(run->old_leaf, index * 8U, super->swapped);
	}

	/* Stop at an occupied pointer or the end of this leaf. */
	for (n = 0; n < *count; n++) {
		/* The run stops at the end of the leaf. */
		if (run->index + n >= super->nindir)
			break;

		/* Reads the entry the run would have to extend over. */
		entry = ufs_get64(run->old_leaf,
				  (run->index + n) * 8U,
				  super->swapped);

		/* A filled entry ends the run, because it is not a hole. */
		if (entry != 0)
			break;
	}

	*count = n;

	kern_memcpy(run->new_leaf, run->old_leaf, super->bsize);

	/* Report a private, unpublished leaf image. */
	return 0;
}

/* Reserve one contiguous prefix while retaining the mount allocator lock. */
static int
allocation_run_reserve(
	struct inode *inode,
	struct ufs_allocation_run *run)
{
	struct ufs_mount_state *ms;
	uint8_t *map;
	uint32_t cg;
	uint32_t attempt;
	uint32_t fragment;
	uint32_t ndblk;
	uint32_t free_blocks;
	uint32_t limit;
	uint32_t pending;
	unsigned count;
	unsigned n;
	int wrapped;
	int error;

	/*
	 * Search groups without exposing pending changes to another allocator.
	 */

	ms = state(inode->i_mount);

	/* Tries every cylinder group, starting at the preferred one. */
	for (attempt = 0; attempt < ms->super.ncg; attempt++) {
		cg = (ms->rotor_cg + attempt) % ms->super.ncg;

		/* Reads the cylinder group being searched. */
		error = load_cg_locked(inode->i_mount, cg);
		if (error != 0)
			return error;

		map = ms->cg + ms->cg_freeoff;
		ndblk = cg_ndblk(&ms->super, cg);

		/* A group whose free blocks a commit not yet durable all freed has none to give. */
		if (j3_group_held_back(ms, cg))
			continue;
		pending = j3_pending_in_group(ms, cg);

		/*
		 * Finds the first complete free block and its bounded
		 * contiguous run: from where the last run in this group ended,
		 * and when nothing is free past that, from the group's start up
		 * to where the first search began.
		 */
		fragment = cg_search_start(ms, cg, ms->super.dblkno, ndblk);
		limit = ndblk;
		wrapped = 0;
		if (fragment == ms->super.dblkno)
			wrapped = 1;
		for (;;) {
			/* Finds the next free block and the free blocks after it. */
			count = cg_free_blocks(&ms->super, map, fragment, limit, run->reserved, &fragment);

			/* Nothing is free past the hint: the start of the group is searched once. */
			if (count == 0 && !wrapped) {
				wrapped = 1;
				limit = fragment;
				fragment = ms->super.dblkno;
				continue;
			}

			/* The group has no free block left. */
			if (count == 0)
				break;

			/*
			 * The run ends before the first block a commit not yet
			 * durable freed; a run that starts with one goes on
			 * past it.
			 */
			if (pending != 0) {
				for (n = 0; n < count; n++) {
					if (j3_block_pending(ms, cgstart(&ms->super, cg) + fragment + n * ms->super.frag))
						break;
				}
				if (n == 0) {
					fragment += ms->super.frag;
					continue;
				}
				count = n;
			}

			/*
			 * A group that cannot cover the tree is no use to this
			 * run.
			 */
			if (count <= run->missing_nodes) {
				fragment += ms->super.frag;
				continue;
			}

			/*
			 * Save the entire current group before changing its
			 * ownership.
			 */

			/*
			 * Reads the free-block count this reservation lowers.
			 */
			free_blocks = ufs_get32(ms->cg, UFS_CG_NBFREE,
						ms->super.swapped);
			if (free_blocks < count ||
			    ms->super.cstotal_nbfree < count) {
				/* Failed. */
				return EIO;
			}

			kern_memcpy(run->old_cg, ms->cg, ms->super.bsize);
			run->old_total = ms->super.cstotal_nbfree;
			run->count = count;
			run->first = cgstart(&ms->super, cg) + fragment;

			/*
			 * Remove the run from the single group and its global
			 * summary.
			 */
			for (n = 0; n < count * ms->super.frag; n++)
				bit_clear(map, fragment + n);

			ufs_put32(ms->cg, UFS_CG_NBFREE,
				  free_blocks - count, ms->super.swapped);

			ms->super.cstotal_nbfree -= count;

			/* The group's next search starts past this run. */
			ms->alloc_hint_cg = cg;
			ms->alloc_hint_fragment = fragment + count * ms->super.frag;

			/* Succeeded. */
			return 0;
		}
	}

	/* Report exhaustion without changing allocation ownership. */
	return ENOSPC;
}

/*
 * Confirm pointer removal before returning any uncertain allocation to the CG.
 */
static int
allocation_run_abort(
	struct inode *inode,
	struct ufs_allocation_run *run)
{
	struct ufs_mount_state *ms;
	int error;

	/*
	 * Restore original reachability when a metadata write may have landed.
	 */
	ms = state(inode->i_mount);

	/* Starts out with nothing to report. */
	error = 0;
	if (run->published) {
		/* Puts back the leaf entries the run had filled. */
		if (run->leaf != 0) {
			error = write_block(inode->i_mount, run->leaf,
					    run->old_leaf);
		}
		if (error == 0)
			error = persist_inode_locked(inode);
		if (error == 0)
			error = order_barrier(inode->i_mount);
	}

	/*
	 * Keep allocations charged and stop writes if reachability is
	 * uncertain.
	 */
	if (error != 0) {
		stop_writing(inode->i_mount, "an allocation run could not be undone", error);

		/* Failed. */
		return error;
	}

	/*
	 * Restore allocation summaries only after no durable pointer can refer
	 * here.
	 */
	kern_memcpy(ms->cg, run->old_cg, ms->super.bsize);
	ms->super.cstotal_nbfree = run->old_total;

	/* Writes the cylinder group back with the blocks freed. */
	error = write_cg(inode->i_mount);
	if (error == 0)
		error = order_barrier(inode->i_mount);
	if (error != 0)
		stop_writing(inode->i_mount, "the blocks of an aborted allocation could not be freed", error);

	/*
	 * Let the caller retain charges when rollback durability remains
	 * uncertain.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* The running transaction orders nothing over the blocks given back. */
	mutex_lock(&ms->j3.lock);

	if (ms->j3.active) {
		ufs_ordered_settle(ms->j3.ordered, ms->j3.ordered_count,
				   run->first << ms->super.fsbtodb,
				   (uint64_t)run->count * (ms->super.bsize / UFS_SECTOR_SIZE));
	}

	mutex_unlock(&ms->j3.lock);

	/* Succeeded. */
	return 0;
}

/* End every quota reservation and release private working memory. */
static void
allocation_run_release(
	struct ufs_allocation_run *run,
	int retained)
{
	unsigned n;

	/*
	 * Commit only actual retained blocks and roll back unused prefix
	 * charges.
	 */
	for (n = 0; n < run->reserved; n++) {
		/* A retained block stays allocated and is not released. */
		if (retained && n < run->count)
			quota_commit(&run->charges[n]);
		else
			quota_rollback(&run->charges[n]);
	}

	kern_free(run->tree_memory);
	kern_free(run->memory);
	kern_free(run);
}

/*
 * Initialize full new blocks before publishing a bounded private pointer image.
 *
 * Without a buffer the run's blocks are allocated and published but not
 * written: the page cache holds their bytes and writes them back itself,
 * every byte of every block of the run, which the caller covers whole.  Only
 * a volume with the batched journal asks for that: its commit zeroes what
 * the page cache has not written yet.
 */
static ssize_t
allocation_write_run(
	struct inode *inode,
	const void *buffer,
	size_t length,
	uint64_t logical,
	const struct io_context *context)
{
	struct ufs_mount_state *ms;
	struct ufs_allocation_run *run;
	struct ufs_inode_info *ui;
	size_t bytes;
	size_t staging;
	unsigned count;
	unsigned n;
	unsigned next;
	int error;
	int rollback;
	int retained;
	int refused;
	int committed;

	/*
	 * Bound content by the current transfer and journal payload contracts.
	 */
	ms = state(inode->i_mount);

	/* Bounds one pass to what a single allocation run may cover. */
	bytes = length < UFS_ALLOCATION_BYTES ? length : UFS_ALLOCATION_BYTES;
	if (ms->journal_enabled &&
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U)
		bytes = (ms->journal.sector_count - 2U) * UFS_SECTOR_SIZE;

	/*
	 * The tail journal commits the run's content as one group, which
	 * holds at most UFS_JOURNAL_GROUP_SECTORS.
	 */
	if (ms->journal_enabled &&
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS)
		bytes = (size_t)UFS_JOURNAL_GROUP_SECTORS * UFS_SECTOR_SIZE;

	/* Counts the whole blocks that many bytes reach. */
	count = (unsigned)(bytes / ms->super.bsize);
	if (count > UFS_ALLOCATION_BLOCKS)
		count = UFS_ALLOCATION_BLOCKS;

	/* A run shorter than one block is written by the ordinary path. */
	if (count == 0)
		return 0;

	/*
	 * Declines an oversized group before changing either quota or
	 * allocation state.
	 */
	if (ms->journal_enabled) {
		/*
		 * Reserves room for the leaf, its tree and the superblock
		 * image.
		 */
		bytes = 3U * ms->super.bsize + UFS_SBLOCK_SIZE;
		if (bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
		    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
			/* Succeeded. */
			return 0;
		}
	}

	/*
	 * Decline optimization before reservation when bounded memory is
	 * unavailable.
	 */

	/* Describes the run this pass will allocate and write. */
	run = kern_calloc(1, sizeof(*run));
	if (run == NULL)
		return 0;

	/* A grouped run also stages the tree and a superblock image. */
	run->grouped = ms->journal_enabled;
	if (run->grouped)
		staging = 4U * ms->super.bsize + UFS_SBLOCK_SIZE;
	else
		staging = 3U * ms->super.bsize;

	/* Gives up before touching the volume when there is no staging. */
	run->memory = kern_malloc(staging);
	if (run->memory == NULL) {
		kern_free(run);

		/* Succeeded. */
		return 0;
	}

	run->old_cg = run->memory;
	run->old_leaf = run->memory + ms->super.bsize;
	run->new_leaf = run->old_leaf + ms->super.bsize;

	/* A grouped run holds the journal open until it commits. */
	if (run->grouped) {
		run->dinode = run->new_leaf + ms->super.bsize;
		run->summaries = run->dinode + ms->super.bsize;
	}

	/*
	 * Owns shared path images from their first read through publication or
	 * rollback.
	 */
	mutex_lock(&ms->lock);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		mutex_unlock(&ms->lock);
		allocation_run_release(run, 0);

		/* Failed. */
		return -EROFS;
	}

	/*
	 * A run whose bytes the page cache writes later is ordered before the
	 * commit that publishes it (j3_ordered_new_run); without room for it,
	 * the ordinary path takes the write.
	 */
	if (buffer == NULL && ms->j3.active) {
		mutex_lock(&ms->j3.lock);
		error = j3_ordered_reserve(&ms->j3, 1, 1);
		mutex_unlock(&ms->j3.lock);
		if (error != 0) {
			mutex_unlock(&ms->lock);
			allocation_run_release(run, 0);

			/* Succeeded: nothing was allocated. */
			return 0;
		}
	}

	/* Finds the leaf the run starts at and how many blocks it spans. */
	error = allocation_run_leaf(inode, logical, &count, run);
	if (error != 0 || count == 0) {
		mutex_unlock(&ms->lock);
		allocation_run_release(run, 0);

		/* Failed: the caller expects a negative error here. */
		return -error;
	}

	/*
	 * Preflights every changed path block before reserving quota or
	 * allocation.
	 */
	if (run->tree_count != 0) {
		/*
		 * Widens the reservation to the tree the leaf turned out to
		 * need.
		 */
		bytes = (2U + run->tree_count) * ms->super.bsize + UFS_SBLOCK_SIZE;
		if (bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
		    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
			mutex_unlock(&ms->lock);
			allocation_run_release(run, 0);

			/* Succeeded. */
			return 0;
		}

		/* Refuses a run that would outgrow the allocation image. */
		if (count > UFS_ALLOCATION_BLOCKS - run->missing_nodes)
			count = UFS_ALLOCATION_BLOCKS - run->missing_nodes;

		count += run->missing_nodes;
	}

	/*
	 * Reserve quotas individually so a hard limit still permits a valid
	 * prefix.
	 */

	/* Charges every block of the run against the owner quota. */
	for (n = 0; n < count; n++) {
		/* Charges one block against the owner quota. */
		error = quota_reserve(&ms->quota,
				      inode->i_uid,
				      inode->i_gid, 1,
				      0,
				      quota_now(),
				      &run->charges[n]);
		if (error != 0)
			break;

		run->reserved++;
	}

	/* Undoes the quota charge when only tree nodes were reserved. */
	if (run->reserved <= run->missing_nodes) {
		mutex_unlock(&ms->lock);
		allocation_run_release(run, 0);

		/* Failed: the caller expects a negative error here. */
		return -error;
	}

	/*
	 * Reserves bitmap ownership under the same lock as the prepared
	 * reference path.
	 */

	/* Takes every block the run needs, as one reservation. */
	error = allocation_run_reserve(inode, run);
	if (error != 0) {
		mutex_unlock(&ms->lock);
		if (error == ENOSPC && run->missing_nodes != 0)
			error = 0;

		allocation_run_release(run, 0);

		/* Failed: the caller expects a negative error here. */
		return -error;
	}

	io_stats_record(IO_UFS_ALLOC_BEGIN, 0);
	bytes = (run->count - run->missing_nodes) * ms->super.bsize;

	/* Publishes each allocated block into the run image. */
	for (n = 0; n < run->count; n++)
		io_stats_record(IO_UFS_ALLOCATE, ms->super.bsize);

	/*
	 * Keeps grouped allocation private until initialized data is durable.
	 */
	if (run->grouped) {
		ms->cg_valid = 0;
		ms->cg_dirty = 1;
		buf_view_release(&ms->cg_view);
		error = 0;
	} else {
		error = write_cg(inode->i_mount);
	}

	/* Writes the content of the run out to the volume, when the caller gave it. */
	refused = 0;
	if (error == 0 && buffer != NULL) {
		io_stats_record(IO_UFS_CONTENT_WRITE, bytes);
		error = write_content_sectors_context(inode->i_mount,
					      run->first << ms->super.fsbtodb,
					      (uint32_t)(bytes / UFS_SECTOR_SIZE),
					      buffer,
					      context,
					      content_owner(inode),
					      UFS_WRITE_CONTENT_REFUSABLE);
		refused = error == ENOMEM;
	}

	/* Orders the run's new blocks before the commit that publishes them. */
	if (error == 0 && ms->j3.active) {
		error = j3_ordered_new_run(inode, ms, logical, run->first,
		    (size_t)bytes, buffer != NULL);
		refused = error == ENOMEM;
	}

	if (error == 0)
		error = order_barrier(inode->i_mount);

	/*
	 * Prepare the new inode and leaf without changing the published inode.
	 */

	ui = info(inode);
	kern_memcpy(&run->image, ui, sizeof(run->image));

	/* A run that grew the tree publishes its new nodes as well. */
	if (run->tree_count != 0) {
		next = run->count - run->missing_nodes;

		/*
		 * Assigns reserved metadata addresses only to the private path
		 * images.
		 */

		/* Publishes each new tree node. */
		for (n = 0; n < run->tree_count; n++) {
			/*
			 * A node the reservation did not fill stays out of the
			 * image.
			 */
			if (run->tree_targets[n] == 0) {
				run->tree_targets[n] =
					run->first + next++ * ms->super.frag;
			}
		}

		/* Links each node to the one below it. */
		for (n = 0; n + 1U < run->tree_count; n++) {
			ufs_put64(
				run->tree_images[n], run->tree_indices[n] * 8U,
				run->tree_targets[n + 1U], ms->super.swapped);
		}

		/* A new root is published into the inode itself. */
		if (run->missing_root) {
			run->image.indirect[run->root_level] =
				run->tree_targets[0];
		}

		run->leaf = run->tree_targets[run->tree_count - 1U];
	}

	/* Publishes the leaf blocks the run allocated. */
	for (n = 0; n < run->count - run->missing_nodes; n++) {
		/*
		 * A run that reached an existing leaf writes into it directly.
		 */
		if (run->leaf != 0) {
			ufs_put64(run->new_leaf, (run->index + n) * 8U,
				  run->first + n * ms->super.frag,
				  ms->super.swapped);
		} else {
			run->image.direct[run->index + n] =
				run->first + n * ms->super.frag;
		}
	}

	run->image.blocks += (uint64_t)run->count * ms->super.bsize / UFS_SECTOR_SIZE;

	/* Grows the recorded size to cover what the run just wrote. */
	if ((uint64_t)run->image.inode.i_size < logical * ms->super.bsize + bytes) {
		run->image.inode.i_size = (off_t)(logical * ms->super.bsize + bytes);
	}

	/*
	 * Publish initialized pointers, retaining the old image until the flush
	 * passes.
	 */
	if (error == 0 && run->grouped) {
		error = allocation_group_commit(inode, run, context);
	} else if (error == 0) {
		run->published = 1;

		/* Writes the caller data into the leaf the run reached. */
		if (run->leaf != 0)
			error = write_block(inode->i_mount, run->leaf, run->new_leaf);

		if (error == 0)
			error = persist_inode_locked(&run->image.inode);

		if (error == 0)
			error = order_barrier(inode->i_mount);
	}

	/*
	 * Publish in-memory state only after a durable private metadata image.
	 */
	retained = 1;

	/*
	 * A committed group is durable even when the write reported an error.
	 */
	if (error == 0 || run->committed) {
		kern_memcpy(ui->direct, run->image.direct, sizeof(ui->direct));
		kern_memcpy(ui->indirect, run->image.indirect, sizeof(ui->indirect));
		ui->blocks = run->image.blocks;
		inode->i_size = run->image.inode.i_size;
		ms->rotor_cg = ms->active_cg;

		/* Closes the journal group this run held open. */
		if (run->grouped)
			ms->cg_dirty = run->uncertain;

		io_stats_record(IO_UFS_ALLOC_COMMIT, 0);
	} else if (run->grouped) {
		/*
		 * Uncommitted private ownership needs no compensating disk
		 * transaction.
		 */
		if (!run->uncertain) {
			kern_memcpy(ms->cg, run->old_cg, ms->super.bsize);
			ms->super.cstotal_nbfree = run->old_total;
			ms->cg_dirty = 0;
			retained = 0;
		}

		io_stats_record(IO_UFS_ALLOC_ABORT, 0);
	} else {
		/* An ungrouped run undoes its reservation on the volume. */
		rollback = allocation_run_abort(inode, run);
		retained = rollback != 0;
		io_stats_record(IO_UFS_ALLOC_ABORT, 0);
	}

	mutex_unlock(&ms->lock);

	committed = run->committed;
	allocation_run_release(run, retained);

	/*
	 * A run refused memory for its content or its order, and taken back, is
	 * not taken: the ordinary path writes it a block at a time, and does
	 * not hold the mount lock while its content goes past the cache.
	 */
	if (refused && error == ENOMEM && !retained)
		return 0;

	/*
	 * Return only completely initialized and published content; a
	 * committed group is both, whatever its write reported afterwards.
	 */
	if (error != 0 && !committed)
		return -error;

	/* Succeeded: reports how many bytes the run carried. */
	return (ssize_t)bytes;
}

/* Validates an attribute block and returns its allocation-group coordinates. */
static int
xattr_release_location(
	const struct ufs_super *super,
	uint64_t child,
	uint32_t *group,
	uint32_t *local)
{
	uint64_t start;
	uint32_t ndblk;
	uint32_t cg;
	uint32_t end;

	/*
	 * Finds one complete aligned data block within the filesystem geometry.
	 */
	cg_search_range(super, child, &cg, &end);
	for (; cg < end; cg++) {
		/* Where this cylinder group starts on the volume. */
		start = cgstart(super, cg);

		/* How many data fragments this group holds. */
		ndblk = cg_ndblk(super, cg);

		/* A block outside this group's data area belongs to another. */
		if (child < start || child - start < super->dblkno ||
		    child - start >= ndblk)
			continue;

		*local = (uint32_t)(child - start);

		/* Refuses a block that is not aligned to a whole block. */
		if (*local % super->frag != 0 ||
		    super->frag > ndblk - *local) {
			/* Failed. */
			return EIO;
		}
		*group = cg;
		/* Succeeded. */
		return 0;
	}

	/* Refuses a pointer outside every allocation group. */
	return EIO;
}

/* Publishes an existing attribute area and releases any dropped backing. */
static int
xattr_existing_locked(
	struct inode *inode,
	struct ufs_inode_metadata_images *group,
	unsigned count,
	const uint8_t *area,
	size_t length)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_transaction_outcome outcome;
	struct ufs_journal_extent extents[UFS_NXADDR + 3U];
	uint64_t child;
	uint64_t fragment;
	uint32_t cg;
	uint32_t local;
	uint32_t free_blocks;
	unsigned keep;
	unsigned released;
	unsigned extent_count;
	unsigned index;
	unsigned slot;
	unsigned n;
	int already_free;
	int error;
	int quota_error;

	/*
	 * Validates the complete inode owner before changing private allocation
	 * maps.
	 */
	ms = state(inode->i_mount);
	ui = info(inode);
	keep = length != 0;
	released = count - keep;

	/* Refuses to release attributes on a volume that is not writable. */
	if (!ms->writable)
		return EROFS;

	/*
	 * A block count below the attribute blocks means the inode is corrupt.
	 */
	if (ui->blocks < (uint64_t)count * (ms->super.bsize / UFS_SECTOR_SIZE) ||
	    ms->super.cstotal_nbfree > UINT64_MAX - released) {
		/* Failed. */
		return EIO;
	}

	/*
	 * Verifies the retained payload block remains allocated before
	 * replacing it.
	 */
	if (keep != 0) {
		/*
		 * Locates the cylinder group the first attribute block lives
		 * in.
		 */
		error = xattr_release_location(&ms->super,
					       ui->extattr[0],
					       &cg,
					       &local);
		if (error != 0)
			return error;

		/*
		 * Reads that cylinder group so its free map can be inspected.
		 */
		error = load_cg_locked(inode->i_mount, cg);
		if (error != 0)
			return error;

		/* Refuses a block the free map already calls free. */
		for (n = 0; n < ms->super.frag; n++) {
			/* Asks the free map whether it already holds this. */
			already_free = bit_test(ms->cg + ms->cg_freeoff, local + n);

			/* A free block must not be released twice. */
			if (already_free)
				return EIO;
		}

		kern_memset(group->data, 0, ms->super.bsize);
		kern_memcpy(group->data, area, length);
	}

	/*
	 * Loads each affected CG once and removes only allocated, distinct
	 * blocks.
	 */
	/* Walks the attribute blocks this release will give back. */
	for (index = keep; index < count; index++) {
		child = ui->extattr[index];

		/* Refuses a block that appears twice in the inode. */
		for (n = 0; n < index; n++) {
			/* The same block named twice would be freed twice. */
			if (ui->extattr[n] == child)
				return EIO;
		}

		/* Locates the cylinder group this block lives in. */
		error = xattr_release_location(&ms->super, child, &cg, &local);
		if (error != 0)
			return error;

		/* Reuses a group this release has already loaded. */
		for (slot = 0; slot < group->group_count; slot++) {
			/* This group is one the release already holds. */
			if (group->groups[slot] == cg)
				break;
		}

		/* Loads a group the release has not seen yet. */
		if (slot == group->group_count) {
			/*
			 * Reads that cylinder group so its free map can be
			 * inspected.
			 */
			error = load_cg_locked(inode->i_mount, cg);
			if (error != 0)
				return error;
			kern_memcpy(group->cg[slot], ms->cg, ms->super.bsize);
			group->groups[slot] = cg;
			group->group_count++;
		}

		/*
		 * Reads offsets from this CG image because different CG layouts
		 * may differ.
		 */
		n = ufs_get32(group->cg[slot], UFS_CG_FREEOFF,
			      ms->super.swapped);

		/* Refuses a block the free map already calls free. */
		for (cg = 0; cg < ms->super.frag; cg++) {
			/* Asks the free map whether it already holds this. */
			already_free = bit_test(group->cg[slot] + n, local + cg);

			/* A free block must not be released twice. */
			if (already_free)
				return EIO;

			bit_set(group->cg[slot] + n, local + cg);
		}

		/* Reads the free-block count this release will adjust. */
		free_blocks = ufs_get32(group->cg[slot], UFS_CG_NBFREE, ms->super.swapped);
		if (free_blocks == UINT32_MAX)
			return EIO;

		ufs_put32(group->cg[slot],
			  UFS_CG_NBFREE,
			  free_blocks + 1U,
			  ms->super.swapped);
	}

	/*
	 * Prepares the complete new serialized area and its remaining block
	 * ownership.
	 */
	kern_memcpy(&group->image, ui, sizeof(group->image));
	kern_memset(group->image.extattr, 0, sizeof(group->image.extattr));

	/* Keeps whichever attribute blocks the caller asked to retain. */
	if (keep != 0)
		group->image.extattr[0] = ui->extattr[0];

	group->image.extattr_size = (uint32_t)length;
	group->image.blocks -= (uint64_t)released * (ms->super.bsize / UFS_SECTOR_SIZE);

	/* Stages the inode as it will stand once the blocks are gone. */
	error = prepare_inode_locked(&group->image.inode, group->dinode,
				     &fragment);
	if (error != 0)
		return error;

	/* Stages the superblock summaries the release changes. */
	if (released != 0) {
		/* Stages the superblock summaries the release changes. */
		error = prepare_super_summaries(inode->i_mount,
						group->summaries);
		if (error != 0)
			return error;

		ufs_put64(group->summaries,
			  UFS_FS_CSTOTAL_NBFREE,
			  ms->super.cstotal_nbfree + released,
			  ms->super.swapped);
	}

	/*
	 * Publishes only changed maps plus the payload, dinode and changed
	 * totals.
	 */
	extent_count = 0;

	/* Stages every cylinder group the release touches. */
	for (n = 0; n < group->group_count; n++) {
		extents[extent_count].target = (cgstart(&ms->super, group->groups[n]) + ms->super.cblkno) << ms->super.fsbtodb;
		extents[extent_count].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		extents[extent_count].payload = group->cg[n];
		extent_count++;
	}

	/* Publishes the whole release as one journal group. */
	if (released != 0) {
		extents[extent_count].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
		extents[extent_count].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
		extents[extent_count].payload = group->summaries;
		extent_count++;
	}

	/* A retained block leaves the inode still owning attributes. */
	if (keep != 0) {
		extents[extent_count].target = ui->extattr[0] << ms->super.fsbtodb;
		extents[extent_count].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		extents[extent_count].payload = group->data;
		extent_count++;
	}

	/* Adds the inode itself as the last target of the group. */
	extents[extent_count].target = fragment << ms->super.fsbtodb;
	extents[extent_count].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[extent_count].payload = group->dinode;
	extent_count++;

	ms->cg_valid = 0;

	buf_view_release(&ms->cg_view);

	error = metadata_group_commit(inode->i_mount,
				      extents,
				      extent_count,
				      NULL,
				      &outcome);

	/*
	 * Publishes live attribute ownership and releases quota only after
	 * proven commit.
	 */
	if (outcome.committed) {
		kern_memcpy(ui->extattr, group->image.extattr, sizeof(ui->extattr));
		ui->extattr_size = group->image.extattr_size;
		ui->blocks = group->image.blocks;
		ms->super.cstotal_nbfree += released;

		/* Gives the freed blocks back to the owner quota. */
		quota_error = 0;
		if (released != 0) {
			quota_error = quota_release(&ms->quota,
						    inode->i_uid,
						    inode->i_gid,
						    released,
						    0);
		}
		if (quota_error != 0) {
			stop_writing(inode->i_mount, "an extended attribute could not be credited to its quota", quota_error);

			/* Only a committed release may give the quota back. */
			if (error == 0)
				error = quota_error;
		}
	}

	/* An uncertain group leaves the volume unwritable. */
	if (outcome.committed || outcome.uncertain)
		ms->cg_dirty = outcome.uncertain;

	/*
	 * Returns the original errno without compensating writes or repeated
	 * frees.
	 */

	/* Failed: reports why the release could not finish. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reserves bounded storage while the caller retains the inode lock. */
static int
xattr_existing_group(
	struct inode *inode,
	const uint8_t *area,
	size_t length,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_inode_metadata_images *group;
	size_t bytes;
	uint32_t groups[UFS_NXADDR];
	uint32_t local;
	unsigned keep;
	unsigned unique;
	unsigned j;
	unsigned count;
	unsigned n;
	int error;

	/*
	 * Bounds the complete serialized area before accepting this operation.
	 */
	ms = state(inode->i_mount);
	ui = info(inode);
	*handled = 0;

	/*
	 * A volume without a journal releases attributes one block at a time.
	 */
	if (!ms->journal_enabled)
		return 0;

	*handled = 1;

	/* A caller with data keeps the first block and releases the rest. */
	keep = length != 0;
	if (length > ms->super.bsize || (keep != 0 && area == NULL))
		return EINVAL;

	/* Refuses an attribute length no inode could hold. */
	if ((uint64_t)ui->extattr_size > (uint64_t)UFS_NXADDR * ms->super.bsize)
		return EIO;

	/* Refuses an inode whose pointers disagree with its length. */
	count = (ui->extattr_size + ms->super.bsize - 1U) / ms->super.bsize;
	for (n = 0; n < UFS_NXADDR; n++) {
		/*
		 * A pointer must be filled exactly for the blocks the length
		 * covers.
		 */
		if ((n < count) != (ui->extattr[n] != 0))
			return EIO;
	}

	/* An inode with no attribute blocks has nothing to release. */
	if (count == 0) {
		/* A caller with data still needs a block to write it into. */
		if (keep != 0)
			*handled = 0;
		/* Succeeded. */
		return 0;
	}

	unique = 0;

	/*
	 * Reserves the actual deduplicated footprint before admitting the
	 * group.
	 */
	for (n = keep; n < count; n++) {
		/* Locates the cylinder group each released block lives in. */
		error = xattr_release_location(&ms->super,
					       ui->extattr[n],
					       &groups[n],
					       &local);
		if (error != 0)
			return error;

		/* Counts the cylinder groups the release actually touches. */
		for (j = keep; j < n; j++) {
			/* A group already counted is not staged twice. */
			if (groups[j] == groups[n])
				break;
		}

		/* This block lives in a group the release has not seen yet. */
		if (j == n)
			unique++;
	}

	/* Sizes the staging from the groups and the inode it will hold. */
	bytes = (unique + 1U + keep) * ms->super.bsize;
	if (count > keep)
		bytes += UFS_SBLOCK_SIZE;

	/* A journal too small for the group cannot carry the release. */
	if (ms->journal.sector_count <= 2U ||
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		*handled = 0;
		/* Succeeded. */
		return 0;
	}

	/*
	 * Allocates the changed maps, dinode, optional payload and optional
	 * totals.
	 */

	/* Takes the staging the whole release is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;

	/* Gives up before touching the volume when there is no staging. */
	group->memory = kern_malloc(bytes);
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	/* Points each group image at its slice of the staging. */
	for (n = 0; n < unique; n++)
		group->cg[n] = group->memory + n * ms->super.bsize;

	group->dinode = group->memory + unique * ms->super.bsize;
	group->data = group->dinode + ms->super.bsize;
	group->summaries = group->data + keep * ms->super.bsize;

	mutex_lock(&ms->lock);
	error = xattr_existing_locked(inode, group, count, area, length);
	mutex_unlock(&ms->lock);

	kern_free(group->memory);
	kern_free(group);

	/* Reports only the admitted operation's outcome. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Clears all existing attribute backing through the shared update owner. */
static int
xattr_release_group(
	struct inode *inode,
	int *handled)
{
	int error;

	/* Keeps the clear caller's explicit handled/result convention. */

	/* Reports the failure. */
	error = xattr_existing_group(inode, NULL, 0, handled);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Selects one free block and edits only its private allocation map. */
static int
initial_block_candidate(
	struct inode *inode,
	struct ufs_initial_allocation *group)
{
	struct ufs_mount_state *ms;
	uint32_t attempt;
	uint32_t cg;
	uint32_t local;
	uint32_t ndblk;
	uint32_t free_blocks;
	uint8_t *map;
	unsigned n;
	int free_bit;
	int error;

	/*
	 * Scans valid allocation groups while the caller excludes other
	 * allocators.
	 */
	ms = state(inode->i_mount);

	/* Tries every cylinder group, starting at the preferred one. */
	for (attempt = 0; attempt < ms->super.ncg; attempt++) {
		cg = (ms->rotor_cg + attempt) % ms->super.ncg;

		/* Reads the cylinder group being searched. */
		error = load_cg_locked(inode->i_mount, cg);
		if (error != 0)
			return error;

		ndblk = cg_ndblk(&ms->super, cg);
		map = ms->cg + ms->cg_freeoff;
		local = (ms->super.dblkno + ms->super.frag - 1U) & ~(ms->super.frag - 1U);

		/*
		 * Requires a complete free filesystem block, without consuming
		 * fragments.
		 */
		while (local < ndblk && ms->super.frag <= ndblk - local) {
			/*
			 * Looks for a run of free fragments a whole block wide.
			 */
			for (n = 0; n < ms->super.frag; n++) {
				/* Asks whether this fragment is free. */
				free_bit = bit_test(map, local + n);

				/* A used fragment ends the run. */
				if (!free_bit)
					break;
			}

			/* The whole block is free, so this is the candidate. */
			if (n == ms->super.frag) {
				free_blocks = ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);

				/*
				 * A group with no free blocks left cannot give
				 * one up.
				 */
				if (free_blocks == 0 ||
				    ms->super.cstotal_nbfree == 0) {
					/* Failed. */
					return EIO;
				}

				kern_memcpy(group->images.cg[0], ms->cg,
				       ms->super.bsize);

				/*
				 * Reserves only private bitmap bytes until the
				 * entire group commits.
				 */
				for (n = 0; n < ms->super.frag; n++) {
					bit_clear(group->images.cg[0] +
						  ms->cg_freeoff,
						  local + n);
				}

				/* Takes the block out of the private counts. */
				ufs_put32(group->images.cg[0],
					  UFS_CG_NBFREE, free_blocks - 1U,
					  ms->super.swapped);

				group->fragment = cgstart(&ms->super, cg) + local;
				group->cg = cg;

				/* Succeeded. */
				return 0;
			}

			local += ms->super.frag;
		}
	}

	/*
	 * Reports exhausted full-block capacity without changing live
	 * accounting.
	 */
	return ENOSPC;
}

/*
 * Publishes allocation, initialized metadata and its inode reference together.
 */
static int
initial_block_locked(
	struct inode *inode,
	enum ufs_initial_block_kind kind,
	const uint8_t *area,
	size_t length,
	struct ufs_initial_allocation *group)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_inode_metadata_images *images;
	struct ufs_journal_extent extents[4];
	uint64_t dinode_fragment;
	uint32_t slot;
	int error;

	/*
	 * Checks the requested owner before selecting backing for its first
	 * block.
	 */
	ms = state(inode->i_mount);
	ui = info(inode);
	images = &group->images;
	slot = 0;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* Refuses a block count that would wrap once one block is added. */
	if (ui->blocks > UINT64_MAX - ms->super.bsize / UFS_SECTOR_SIZE)
		return EIO;

	/* An attribute block is only the first if the inode holds none. */
	if (kind == UFS_INITIAL_XATTR) {
		/*
		 * An inode that already names attributes is not at its first
		 * block.
		 */
		if (ui->extattr_size != 0 || ui->extattr[0] != 0 ||
		    ui->extattr[1] != 0) {
			/* Failed. */
			return EIO;
		}
	} else if (kind == UFS_INITIAL_SYMLINK) {
		/*
		 * A new link names no block yet and has no size: its target
		 * goes into the first slot.
		 */
		if (ui->direct[0] != 0 || inode->i_size != 0)
			return EIO;
	} else {
		/* A directory block is the one after the blocks its size covers. */
		error = directory_next_block(inode, &slot);
		if (error != 0)
			return error;
	}

	/* Picks the block this allocation will take. */
	error = initial_block_candidate(inode, group);
	if (error != 0)
		return error;

	/*
	 * Prepares a fully initialized payload and a private reference to its
	 * reservation.
	 */
	kern_memset(images->data, 0, ms->super.bsize);

	/* A caller with data writes it into the block before publishing. */
	if (length != 0)
		kern_memcpy(images->data, area, length);

	kern_memcpy(&images->image, ui, sizeof(images->image));

	/* An attribute block records its own length in the inode. */
	if (kind == UFS_INITIAL_XATTR) {
		images->image.extattr[0] = group->fragment;
		images->image.extattr_size = (uint32_t)length;
	} else {
		images->image.direct[slot] = group->fragment;
	}

	/*
	 * A link's size goes into the image before it is encoded: the encoder
	 * decides from the size whether the inode holds the target itself or
	 * names a block, and without it the block pointer would not reach the
	 * disk.
	 */
	if (kind == UFS_INITIAL_SYMLINK)
		images->image.inode.i_size = (off_t)length;

	images->image.blocks += ms->super.bsize / UFS_SECTOR_SIZE;

	/* Stages the inode pointing at the new block. */
	error = prepare_inode_locked(&images->image.inode,
				     images->dinode,
				     &dinode_fragment);
	if (error != 0)
		return error;

	/* Stages the superblock summaries the allocation changes. */
	error = prepare_super_summaries(inode->i_mount, images->summaries);
	if (error != 0)
		return error;

	ufs_put64(images->summaries,
		  UFS_FS_CSTOTAL_NBFREE,
		  ms->super.cstotal_nbfree - 1U,
		  ms->super.swapped);

	/* Orders every home mutation behind one validated commit record. */
	extents[0].target = (cgstart(&ms->super, group->cg) + ms->super.cblkno) << ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = images->cg[0];
	extents[1].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
	extents[1].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	extents[1].payload = images->summaries;
	extents[2].target = group->fragment << ms->super.fsbtodb;
	extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[2].payload = images->data;
	extents[3].target = dinode_fragment << ms->super.fsbtodb;
	extents[3].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[3].payload = images->dinode;
	ms->cg_valid = 0;

	buf_view_release(&ms->cg_view);

	error = metadata_group_commit(inode->i_mount,
				      extents,
				      4,
				      NULL,
				      &group->outcome);

	/*
	 * Makes the initialized area visible in RAM only after positive commit.
	 */
	if (group->outcome.committed) {
		kern_memcpy(ms->cg, images->cg[0], ms->super.bsize);
		ms->super.cstotal_nbfree--;
		ms->rotor_cg = group->cg;

		/* Publishes the attribute length the group committed. */
		if (kind == UFS_INITIAL_XATTR) {
			ui->extattr[0] = group->fragment;
			ui->extattr_size = (uint32_t)length;
		} else {
			ui->direct[slot] = group->fragment;

			/* Publishes the size the group committed with the block. */
			if (kind == UFS_INITIAL_SYMLINK)
				inode->i_size = (off_t)length;
		}

		ui->blocks = images->image.blocks;
	}

	/* An uncertain group leaves the volume unwritable. */
	if (group->outcome.committed || group->outcome.uncertain)
		ms->cg_dirty = group->outcome.uncertain;

	/*
	 * Preserves the original errno and its separately recorded ownership
	 * outcome.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reserves memory and quota before admitting the first metadata block. */
static int
initial_block_group(
	struct inode *inode,
	enum ufs_initial_block_kind kind,
	const uint8_t *area,
	size_t length,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_initial_allocation *group;
	size_t bytes;
	int error;

	/*
	 * Declines only unsupported profiles before any quota or disk mutation.
	 */
	ms = state(inode->i_mount);
	*handled = 0;

	/* A volume without a journal takes the block one step at a time. */
	if (!ms->journal_enabled)
		return 0;

	*handled = 1;

	/* An attribute block carries the caller data into the new block. */
	if (kind == UFS_INITIAL_XATTR) {
		/* Rejects a value no attribute block could hold. */
		if (area == NULL || length == 0 || length > ms->super.bsize)
			return EINVAL;
	} else if (kind == UFS_INITIAL_SYMLINK) {
		/* Rejects a target that is empty or does not fit one block. */
		if (area == NULL || length == 0 || length >= ms->super.bsize)
			return EINVAL;
	} else if (kind != UFS_INITIAL_DIRECTORY || area != NULL ||
		   length != 0) {
		/* Failed. */
		return EINVAL;
	}

	/* Sizes the staging from the images the group will hold. */
	bytes = 3U * ms->super.bsize + UFS_SBLOCK_SIZE;
	if (ms->journal.sector_count <= 2U ||
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		*handled = 0;
		/* Succeeded. */
		return 0;
	}

	/*
	 * Allocates all private images before reserving quota.
	 */

	/* Takes the staging the whole allocation is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;

	/* Gives up before touching the volume when there is no staging. */
	group->images.memory = kern_malloc(bytes);
	if (group->images.memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	group->images.cg[0] = group->images.memory;
	group->images.dinode = group->images.memory + ms->super.bsize;
	group->images.data = group->images.dinode + ms->super.bsize;
	group->images.summaries = group->images.data + ms->super.bsize;

	/* Charges the block against the owner quota before taking it. */
	error = quota_reserve(&ms->quota,
			      inode->i_uid,
			      inode->i_gid,
			      1,
			      0,
			      quota_now(),
			      &group->charge);
	if (error == 0) {
		mutex_lock(&ms->lock);
		error = initial_block_locked(inode, kind, area, length, group);

		/*
		 * Retains quota for a possibly committed allocation until
		 * recovery settles it.
		 */
		if (group->outcome.committed || group->outcome.uncertain)
			quota_commit(&group->charge);
		else
			quota_rollback(&group->charge);

		mutex_unlock(&ms->lock);
	}

	kern_free(group->images.memory);
	kern_free(group);

	/*
	 * Returns an admitted failure without retrying the compatibility
	 * allocator.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Allocates initialized attribute backing through the common first-block owner.
 */
static int
xattr_allocate_group(
	struct inode *inode,
	const uint8_t *area,
	size_t length,
	int *handled)
{
	int error;

	/*
	 * Preserves the xattr caller's admission and errno contract.
	 */

	/* Reports the failure. */
	error = initial_block_group(inode, UFS_INITIAL_XATTR, area, length,
				    handled);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Finds the slot of the block a directory grows into next.
 *
 * A directory grows by whole blocks once its size fills the ones it has, so
 * the next block is the one its size would reach: every slot before it is
 * filled, it and every slot after it are empty, and no indirect block is
 * named.  A block past the direct blocks is added by dir_grow_mapped.
 */
static int
directory_next_block(
	struct inode *inode,
	uint32_t *slot)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint32_t next;
	uint32_t n;

	/* Takes the mount state and the private inode. */
	ms = state(inode->i_mount);
	ui = info(inode);

	/* Only a directory whose size fills whole blocks grows by one. */
	if (inode->i_type != INODE_DIR || inode->i_size < 0)
		return EIO;
	if ((uint64_t)inode->i_size % ms->super.bsize != 0)
		return EIO;

	/* Refuses a directory that has used every direct block. */
	next = (uint32_t)((uint64_t)inode->i_size / ms->super.bsize);
	if (next >= UFS_NDADDR)
		return ENOSPC;

	/* The slots before the next one are filled, the rest are empty. */
	for (n = 0; n < UFS_NDADDR; n++) {
		/* A filled slot must be before the next one, an empty one not. */
		if (n < next && ui->direct[n] == 0)
			return EIO;
		if (n >= next && ui->direct[n] != 0)
			return EIO;
	}

	/* Refuses an inode that already names indirect blocks. */
	for (n = 0; n < UFS_NIADDR; n++) {
		/* A directory here never names one. */
		if (ui->indirect[n] != 0)
			return EIO;
	}

	/* Reports the slot the next block takes. */
	*slot = next;
	return 0;
}

/*
 * Allocates the next empty block of a directory without publishing any
 * directory entry.
 */
static int
directory_backing_group(
	struct inode *inode,
	int *handled)
{
	int error;

	/*
	 * Leaves size and link counts untouched until a later namespace
	 * operation.
	 */

	/* Reports the failure. */
	error = initial_block_group(inode,
				    UFS_INITIAL_DIRECTORY,
				    NULL,
				    0,
				    handled);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}


/*
 * Gives an iteration of a file's write that found no free block a second
 * try: writes the inode when the iteration's allocation changed its count
 * of blocks, ends the operation it holds, and with the inode's lock let go
 * asks the journal to give blocks back (j3_retry_nospace), then takes the
 * lock again.  Reports 1 when the iteration should start again.  The
 * caller holds the inode's lock and its I/O lock.
 */
static int
pwrite_retry_nospace(
	struct ufs_mount_state *ms,
	struct inode *inode,
	struct ufs_j3_op *op,
	int *op_held,
	uint64_t blocks_before)
{
	int retry;

	/* Only a journal with its gate open holds blocks back. */
	if (!ms->j3.gate)
		return 0;

	/* Ends the iteration's operation with the inode as its allocation left it. */
	if (*op_held) {
		if (info(inode)->blocks != blocks_before)
			(void)persist_inode(inode);
		j3_op_end(ms, op);
		*op_held = 0;
	}

	/* Asks for the blocks with the inode's lock let go. */
	mutex_unlock(&inode->i_lock);
	retry = j3_retry_nospace(ms, inode->i_mount);
	mutex_lock(&inode->i_lock);

	/* Reports whether to try again. */
	return retry;
}
/*
 * Takes back an iteration of a file's write that failed after it began to
 * change the file, so that what memory holds is what the journal holds.
 * Puts the size back.  Where the iteration was growing the file, zeroes the
 * block from the old end on and writes it again, so that growing the file
 * later shows no byte of the failed write; a write that fails here stops
 * nothing, and a volume that stopped is not written.  Where it allocated,
 * writes the inode once more in the operation still held, so that the
 * pointers and the count of blocks it set reach the journal.  The caller
 * holds the inode's lock, its I/O lock, and the operation.
 */
static void
pwrite_undo(
	struct ufs_mount_state *ms,
	struct inode *inode,
	uint64_t fragment,
	uint8_t *scratch,
	uint64_t block_start,
	off_t old_size,
	int grows,
	int allocated,
	uint32_t map,
	size_t within,
	size_t amount,
	const struct io_context *context)
{
	size_t from;

	inode->i_size = old_size;

	/* Zeroes what the block holds from the old end on. */
	if (grows && scratch != NULL && j3_writable(ms)) {
		from = 0;
		if ((uint64_t)old_size > block_start)
			from = (size_t)((uint64_t)old_size - block_start);
		kern_memset(scratch + from, 0, ms->super.bsize - from);
		if (map != 0) {
			(void)write_content_pages(inode->i_mount, fragment,
						  scratch, within, amount,
						  context,
						  content_owner(inode));
		} else {
			(void)write_content_context(inode->i_mount, fragment,
						    scratch, context,
						    content_owner(inode));
		}
	}

	/* Records what the allocation set; a failure leaves the count of blocks short. */
	if (allocated)
		(void)persist_inode(inode);
}

/*
 * Writes a file's bytes, block by block.  An iteration that fills a hole or
 * grows the file does so in an operation of its own, which it begins before
 * changing anything, and counts in the answer only once the inode that names
 * what it did is in the journal; one that fails takes back what it changed
 * (pwrite_undo).  An iteration that only writes over bytes of the file
 * changes nothing the journal holds.  Existing full blocks are batched.
 */
static ssize_t
pwrite_inode_context(
	struct inode *inode,
	const void *buffer,
	size_t length,
	off_t offset,
	const struct io_context *context)
{
	struct ufs_mount_state *ms;
	struct ufs_bmap_memo *memo;
	uint8_t *scratch;
	uint8_t *stage;
	size_t done;
	size_t within;
	size_t amount;
	size_t eligible;
	size_t reach;
	uint64_t position;
	uint64_t logical;
	uint64_t fragment;
	uint32_t map;
	struct ufs_j3_op op;
	enum ufs_j3_op_kind op_kind;
	enum ufs_j3_op_kind wanted;
	uint64_t blocks_before;
	off_t old_size;
	int error;
	int final_error;
	int mapping_error;
	int metadata_dirty;
	int op_held;
	int relocked;
	int nospace_tried;
	int grows;
	int fresh;
	int stage_borrowed;
	ssize_t allocated;
	off_t entry_size;
	int past;

	/*
	 * Validates the request before taking the inode's mutation lock.
	 */

	/* Takes the mount the write runs against. */
	ms = state(inode->i_mount);
	if (!ms->writable)
		return -EROFS;

	/* Rejects an offset that is negative or that would wrap. */
	if (offset < 0 || (uint64_t)offset + length < (uint64_t)offset)
		return -EINVAL;

	/* Refuses a write past the largest file this volume can hold. */
	if ((uint64_t)offset + length > ms->super.maxfilesize ||
	    (uint64_t)offset + length >
	    (sizeof(off_t) == 8 ? INT64_MAX : INT32_MAX)) {
		/* Failed. */
		return -EFBIG;
	}

	/* A write that raises the length has what lies past the end cleared first. */
	entry_size = inode->i_size;
	past = (uint64_t)offset + length > (uint64_t)entry_size;
	if (past) {
		error = past_end_settle(inode);
		if (error != 0)
			return -error;
	}

	scratch = NULL;
	done = 0;
	final_error = 0;
	metadata_dirty = 0;
	op_held = 0;
	op_kind = J3_OP_INODE;
	blocks_before = 0;
	nospace_tried = 0;

	/*
	 * Reads each sector of pointers once for the blocks of the write it
	 * names; without the memory for it, each block reads its own pointer.
	 * An allocation below changes the pointers, and forgets the sectors.
	 */
	memo = kern_malloc(sizeof(*memo));
	if (memo != NULL)
		kern_memset(memo->valid, 0, sizeof(memo->valid));
	mutex_lock(&inode->i_lock);

	/*
	 * Limits direct runs to already published file bytes and allocated
	 * blocks.
	 */
	while (done < length) {
		position = (uint64_t)offset + done;
		logical = position / ms->super.bsize;
		within = (size_t)(position % ms->super.bsize);

		/*
		 * Resolves the block this offset falls in, without allocating.
		 */
		error = bmap_memo(inode, logical, &fragment, memo);
		if (error != 0) {
			final_error = error;
			break;
		}

		/* Whether this iteration reaches past the file's recorded end. */
		reach = ms->super.bsize - within;
		if (reach > length - done)
			reach = length - done;
		grows = position + reach > (uint64_t)inode->i_size;

		/*
		 * A hole is allocated, and a file grown, inside an operation of its
		 * own.  A begin that had to wait let the inode's lock go, so the
		 * iteration starts again and reads the file afresh, which may leave
		 * it needing another operation, or none.
		 */
		wanted = fragment == 0 ? J3_OP_ALLOC : J3_OP_INODE;
		if (op_held && ((fragment != 0 && !grows) || op_kind != wanted)) {
			j3_op_end(ms, &op);
			op_held = 0;
		}
		if ((fragment == 0 || grows) && !op_held) {
			error = j3_op_begin_relock(ms, inode->i_mount, wanted, 0, &op, inode, &relocked);
			if (error != 0) {
				final_error = error;
				break;
			}
			op_held = 1;
			op_kind = wanted;
			blocks_before = info(inode)->blocks;
			if (relocked) {
				if (memo != NULL)
					kern_memset(memo->valid, 0, sizeof(memo->valid));
				continue;
			}
		}

		/*
		 * Puts the inode's block into the operation before anything of the
		 * file changes, so that writing it after the allocation needs no
		 * read and no line of the cache it does not have.
		 */
		if (fragment == 0 && ms->j3.active) {
			error = persist_inode(inode);
			if (error != 0) {
				final_error = error;
				break;
			}
		}

		/*
		 * Initialize new full blocks with a private
		 * allocation/publication batch.
		 */
		if (fragment == 0 && within == 0) {
			/*
			 * Offers the run to the allocating path, which may take
			 * it whole.
			 */
			allocated = allocation_write_run(
				inode, (const uint8_t *)buffer + done,
				length - done, logical, context);
			if (memo != NULL)
				kern_memset(memo->valid, 0, sizeof(memo->valid));

			/* No free block: once, the journal may give blocks back, and the iteration starts again. */
			if (allocated == -ENOSPC && !nospace_tried) {
				nospace_tried = 1;
				if (pwrite_retry_nospace(ms, inode, &op, &op_held, blocks_before))
					continue;
			}
			if (allocated < 0) {
				final_error = (int)-allocated;
				break;
			}

			/*
			 * The allocating path carried this part of the write,
			 * and published the size and the blocks with it.
			 */
			if (allocated > 0) {
				done += (size_t)allocated;
				metadata_dirty = 0;
				j3_op_end(ms, &op);
				op_held = 0;
				continue;
			}
		}

		/* No block is allocated for this iteration yet. */
		fresh = 0;
		map = 0;
		stage = NULL;
		stage_borrowed = 0;

		/*
		 * A whole-block run may be written straight from the caller
		 * buffer.
		 */
		eligible = 0;
		if (within == 0 && position < (uint64_t)inode->i_size) {
			/* The rest of the request is eligible for that run. */
			eligible = length - done;
			if (eligible > (uint64_t)inode->i_size - position) {
				eligible = (size_t)((uint64_t)inode->i_size - position);
			}
		}

		/*
		 * Measures how much of the request one contiguous run covers.
		 */
		amount = content_run_bytes(inode,
					   logical,
					   fragment,
					   eligible,
					   1,
					   &mapping_error,
					   memo);
		if (amount != 0) {
			io_stats_record(IO_UFS_CONTENT_WRITE, amount);
			error = write_content_sectors_context(
				inode->i_mount,
				(uint64_t)fragment << ms->super.fsbtodb,
				(uint32_t)(amount / UFS_SECTOR_SIZE),
				(const uint8_t *)buffer + done,
				context,
				content_owner(inode),
				UFS_WRITE_CONTENT);
		} else {
			/*
			 * Keeps the established allocation/zero and
			 * partial-block path.
			 */
			if (scratch == NULL) {
				/*
				 * Takes the staging a partial block is edited
				 * in.
				 */
				scratch = kern_malloc(ms->super.bsize);
			}

			/* Without heap for it, borrows the volume's own for this block alone. */
			stage = scratch;
			if (stage == NULL) {
				stage = stage_borrow(ms, UFS_STAGE_CONTENT);
				stage_borrowed = 1;
			}

			/*
			 * A partial block is filled to the end of that block.
			 */
			amount = ms->super.bsize - within;
			if (amount > length - done)
				amount = length - done;

			/*
			 * A hole has to be filled before it can be written
			 * into.
			 */
			if (fragment == 0) {
				/* Allocates the block this offset falls in. */
				error = bmap_ensure(inode, logical, &fragment);
				if (memo != NULL)
					kern_memset(memo->valid, 0, sizeof(memo->valid));

				/* A borrowed staging is given back before a begin or an error. */
				if (error != 0 && stage_borrowed) {
					stage_return(ms, UFS_STAGE_CONTENT);
					stage_borrowed = 0;
				}

				/* No free block: once, the journal may give blocks back, and the iteration starts again. */
				if (error == ENOSPC && !nospace_tried) {
					nospace_tried = 1;
					if (pwrite_retry_nospace(ms, inode, &op, &op_held, blocks_before))
						continue;
				}
				if (error != 0) {
					final_error = error;
					break;
				}

				fresh = 1;
				kern_memset(stage, 0, ms->super.bsize);
			} else if (within != 0 || amount != ms->super.bsize) {
				/*
				 * Reads the block so the untouched bytes
				 * survive the write.
				 */
				error = read_content_block(inode->i_mount,
							   fragment, stage, &map);
				if (error != 0) {
					if (stage_borrowed) {
						stage_return(ms, UFS_STAGE_CONTENT);
						stage_borrowed = 0;
					}
					final_error = error;
					break;
				}
			}

			/* Lays the bytes into the block and writes it. */
			kern_memcpy(stage + within, (const uint8_t *)buffer + done,
			       amount);
			if (map != 0) {
				error = write_content_pages(inode->i_mount, fragment,
							    stage, within, amount, context,
							    content_owner(inode));
			} else {
				error = write_content_context(inode->i_mount, fragment,
							      stage, context,
							      content_owner(inode));
			}
		}
		old_size = inode->i_size;
		if (error != 0) {
			/* A write that fails may have landed in part, past the old end too. */
			grows = position + amount > (uint64_t)old_size;
			if (grows || fresh) {
				pwrite_undo(ms, inode, fragment, stage,
					    position - within, old_size,
					    grows, fresh, map, within, amount,
					    context);
			}
			if (stage_borrowed) {
				stage_return(ms, UFS_STAGE_CONTENT);
				stage_borrowed = 0;
			}
			final_error = error;
			break;
		}

		/* Grows the recorded size to cover what the write reached. */
		grows = position + amount > (uint64_t)old_size;
		if (grows)
			inode->i_size = (off_t)(position + amount);

		/*
		 * An iteration that grew the file or allocated writes the inode in
		 * its operation before its bytes count.  When that fails, what it
		 * wrote over below the old end of a block the file already had is
		 * in the file all the same, and is counted.
		 */
		if (grows || fresh) {
			error = persist_inode(inode);
			if (error != 0) {
				pwrite_undo(ms, inode, fragment, stage,
					    position - within, old_size,
					    grows, fresh, map, within, amount,
					    context);
				if (!fresh && (uint64_t)old_size > position) {
					done += (size_t)((uint64_t)old_size - position);
					metadata_dirty = 1;
				}
				if (stage_borrowed) {
					stage_return(ms, UFS_STAGE_CONTENT);
					stage_borrowed = 0;
				}
				final_error = error;
				break;
			}
			metadata_dirty = 0;
		} else {
			metadata_dirty = 1;
		}
		if (stage_borrowed) {
			stage_return(ms, UFS_STAGE_CONTENT);
			stage_borrowed = 0;
		}
		done += amount;
		if (op_held) {
			j3_op_end(ms, &op);
			op_held = 0;
		}

		/* A mapping failure leaves the recorded size untrustworthy. */
		if (mapping_error != 0) {
			final_error = mapping_error;
			break;
		}
	}

	/*
	 * Writes the inode for the iterations since the last one, which only
	 * wrote over bytes of the file: what changed with them is the time of
	 * writing, which stays in memory and goes with the inode's next write,
	 * so a failure here is not the call's.  It does not wait while the
	 * commits get no memory.
	 */
	if (done != 0 && metadata_dirty) {
		/* Begins the inode's operation, unless a failed iteration's is still held. */
		if (!op_held) {
			error = j3_op_begin_relock(ms, inode->i_mount, J3_OP_INODE, J3_BEGIN_NOSHORT, &op, inode, &relocked);
			if (error == 0)
				op_held = 1;
		}
		if (op_held)
			(void)persist_inode(inode);
	}

	/* Ends the operation still held. */
	if (op_held)
		j3_op_end(ms, &op);

	mutex_unlock(&inode->i_lock);

	kern_free(scratch);
	kern_free(memo);

	/* A write past the end that failed may have left blocks and bytes past it. */
	if (past && final_error != 0 && inode->i_type == INODE_REG)
		past_end_set(inode, 1, 1);

	/*
	 * Reports only the completed prefix, or the first error without
	 * progress.
	 */
	if (done != 0)
		return (ssize_t)done;

	return -final_error;	/* Failed. */
}

/* Reports how many blocks one indirect level reaches over. */
static uint64_t
indirect_span(
	const struct ufs_super *super,
	unsigned depth)
{
	uint64_t span = 1;

	/* Each level spans nindir times as much as the one below. */
	while (depth-- != 0)
		span *= super->nindir;

	/* Reports the span of that level. */
	return span;
}

/*
 * Prepares a private pointer removal and free map under mount mutation
 * ownership.
 */
static int
release_group_locked(
	struct inode *inode,
	uint64_t parent,
	unsigned index,
	uint64_t child,
	struct ufs_release_group *group)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_journal_extent extents[4];
	struct ufs_transaction_outcome outcome;
	uint64_t start;
	uint64_t fragment;
	uint64_t current;
	uint32_t cg;
	uint32_t end;
	uint32_t local;
	uint32_t ndblk;
	uint32_t free_blocks;
	unsigned n;
	unsigned count;
	int already_free;
	int error;
	int quota_error;

	ms = state(inode->i_mount);
	ui = info(inode);
	local = 0;

	/*
	 * Refuses malformed accounting before preparing any reusable
	 * allocation.
	 */
	if (!ms->writable)
		return EROFS;

	/* A block count below one block means the inode is corrupt. */
	if (ui->blocks < ms->super.bsize / UFS_SECTOR_SIZE)
		return EIO;

	/* Finds the cylinder group the block being released lives in. */
	cg_search_range(&ms->super, child, &cg, &end);
	for (; cg < end; cg++) {
		/* Locates where this group starts on the volume. */
		start = cgstart(&ms->super, cg);

		/* How many data fragments this group holds. */
		ndblk = cg_ndblk(&ms->super, cg);

		/* A block outside this group's data area belongs to another. */
		if (child < start || child - start < ms->super.dblkno ||
		    child - start >= ndblk)
			continue;

		/* The block position inside its own group. */
		local = (uint32_t)(child - start);

		/* Refuses a block that is not aligned to a whole block. */
		if (local % ms->super.frag != 0 ||
		    ms->super.frag > ndblk - local) {
			/* Failed. */
			return EIO;
		}
		break;
	}

	/* A block that belongs to no group means the pointer is corrupt. */
	if (cg == end)
		return EIO;

	/* Reads that cylinder group so its free map can be inspected. */
	error = load_cg_locked(inode->i_mount, cg);
	if (error != 0)
		return error;

	kern_memcpy(group->cg, ms->cg, ms->super.bsize);

	/* Refuses a block the free map already calls free. */
	for (n = 0; n < ms->super.frag; n++) {
		/* Asks the free map whether it already holds this fragment. */
		already_free = bit_test(group->cg + ms->cg_freeoff, local + n);

		/* A block that is already free must not be released twice. */
		if (already_free)
			return EIO;
	}

	/* Refuses a count the summaries could not hold once raised. */
	free_blocks = ufs_get32(group->cg, UFS_CG_NBFREE, ms->super.swapped);
	if (free_blocks == UINT32_MAX || ms->super.cstotal_nbfree == UINT64_MAX)
		return EIO;

	/*
	 * Validates the current reference and changes only a private inode or
	 * parent.
	 */
	kern_memcpy(&group->image, ui, sizeof(group->image));

	/* A block named by an indirect block is cleared inside it. */
	if (parent != 0) {
		/* An index past the block cannot name an entry in it. */
		if (index >= ms->super.nindir)
			return EIO;

		/* Reads the indirect block the pointer lives in. */
		error = read_block(inode->i_mount, parent, group->parent);
		if (error != 0)
			return error;
		current = ufs_get64(group->parent, index * 8U,
				    ms->super.swapped);
		ufs_put64(group->parent, index * 8U, 0, ms->super.swapped);
	} else if (index < UFS_NDADDR) {
		current = group->image.direct[index];
		group->image.direct[index] = 0;
	} else {
		/* An index past the indirect levels names nothing. */
		if (index - UFS_NDADDR >= UFS_NIADDR)
			return EIO;
		current = group->image.indirect[index - UFS_NDADDR];
		group->image.indirect[index - UFS_NDADDR] = 0;
	}

	/* The pointer does not name the block this release was given. */
	if (current != child)
		return EIO;
	group->image.blocks -= ms->super.bsize / UFS_SECTOR_SIZE;

	/* Stages the inode as it will stand once the block is gone. */
	error = prepare_inode_locked(&group->image.inode, group->dinode,
				     &fragment);
	if (error != 0)
		return error;

	/* Stages the superblock summaries the release changes. */
	error = prepare_super_summaries(inode->i_mount, group->summaries);
	if (error != 0)
		return error;

	/* Keeps the live free map unchanged until the release has committed. */
	for (n = 0; n < ms->super.frag; n++)
		bit_set(group->cg + ms->cg_freeoff, local + n);

	/* Gives the block back to the counts the group and volume keep. */
	ufs_put32(group->cg, UFS_CG_NBFREE, free_blocks + 1U, ms->super.swapped);
	ufs_put64(group->summaries, UFS_FS_CSTOTAL_NBFREE, ms->super.cstotal_nbfree + 1U, ms->super.swapped);
	extents[0].target = (cgstart(&ms->super, cg) + ms->super.cblkno) << ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = group->cg;
	extents[1].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
	extents[1].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	extents[1].payload = group->summaries;
	extents[2].target = fragment << ms->super.fsbtodb;
	extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[2].payload = group->dinode;
	count = 3;

	/* Stages the indirect block with the pointer cleared. */
	if (parent != 0) {
		extents[3].target = parent << ms->super.fsbtodb;
		extents[3].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		extents[3].payload = group->parent;
		count++;
	}

	/*
	 * Releases optional home-cache pins before the journal installs that
	 * block.
	 */
	ms->cg_valid = 0;
	buf_view_release(&ms->cg_view);
	error = metadata_group_commit(inode->i_mount, extents, count, NULL,
				      &outcome);

	/* Only a committed release may give the quota back. */
	if (outcome.committed) {
		kern_memcpy(ms->cg, group->cg, ms->super.bsize);
		ms->super.cstotal_nbfree++;
		kern_memcpy(ui->direct, group->image.direct, sizeof(ui->direct));
		kern_memcpy(ui->indirect, group->image.indirect,
		       sizeof(ui->indirect));
		ui->blocks = group->image.blocks;

		/* Gives the freed block back to the owner quota. */
		quota_error = quota_release(&ms->quota, inode->i_uid,
					    inode->i_gid, 1, 0);
		if (quota_error != 0) {
			stop_writing(inode->i_mount, "a released block could not be credited to its quota", quota_error);

			/* Publishes the inode as the group committed it. */
			if (error == 0)
				error = quota_error;
		}
	}

	/* An uncertain group leaves the volume unwritable. */
	if (outcome.committed || outcome.uncertain) {
		ms->cg_valid = 0;
		ms->cg_dirty = outcome.uncertain;
		buf_view_release(&ms->cg_view);
	}

	/*
	 * Preserves errno separately from any release that recovery
	 * established.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reserves bounded private storage before a journal-backed pointer release. */
static int
release_group(
	struct inode *inode,
	uint64_t parent,
	unsigned index,
	uint64_t child,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_release_group *group;
	size_t bytes;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(inode->i_mount);

	/*
	 * Keeps oversized or non-journal releases on the existing ordered path.
	 */
	*handled = 0;

	/* Sizes the staging from the images the group will hold. */
	bytes = (parent != 0 ? 3U : 2U) * ms->super.bsize + UFS_SBLOCK_SIZE;
	if (!ms->journal_enabled)
		return 0;

	/* A group too wide for the journal cannot be carried by it. */
	if (bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		/* Succeeded. */
		return 0;
	}
	*handled = 1;

	/* Takes the staging the whole release is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(3U * ms->super.bsize + UFS_SBLOCK_SIZE);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	group->cg = group->memory;
	group->dinode = group->cg + ms->super.bsize;
	group->parent = group->dinode + ms->super.bsize;
	group->summaries = group->parent + ms->super.bsize;
	mutex_lock(&ms->lock);

	error = release_group_locked(inode, parent, index, child, group);

	mutex_unlock(&ms->lock);

	kern_free(group->memory);
	kern_free(group);

	/* Reports a complete bounded release or its original failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Detach one inode-owned pointer durably before making its block reusable (the
 * recovery of an orphan frees first, see below). On uncertain metadata I/O keep
 * the allocation and stop further mutations, unless soft_fail asks for the
 * failure to be only reported.
 */
static int
detach_inode_block(
	struct inode *inode,
	uint64_t *pointer,
	int soft_fail)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint64_t fragment;
	unsigned sectors;
	unsigned index;
	int error;
	int handled;

	ms = state(inode->i_mount);
	ui = info(inode);
	fragment = *pointer;
	sectors = ms->super.bsize / UFS_SECTOR_SIZE;

	/* A pointer that names no block has nothing to detach. */
	if (fragment == 0)
		return 0;

	/* A block count below one block means the inode is corrupt. */
	if (ui->blocks < sectors)
		return EIO;
	/* Finds which direct pointer is being cleared. */
	for (index = 0; index < UFS_NDADDR; index++) {
		/* This is the direct pointer the caller named. */
		if (pointer == &ui->direct[index])
			break;
	}

	/* A pointer that is not direct must be one of the indirect roots. */
	if (index == UFS_NDADDR) {
		/* Finds which indirect root is being cleared. */
		for (index = 0; index < UFS_NIADDR; index++) {
			/* This is the indirect root the caller named. */
			if (pointer == &ui->indirect[index])
				break;
		}

		index += UFS_NDADDR;
	}

	/* Asks whether the journal path has already carried the release out. */
	error = release_group(inode, 0, index, fragment, &handled);
	if (handled)
		return error;

	/*
	 * The batched journal commits the pointer and the free together, so
	 * the block is freed first: the writes that can be refused come before
	 * anything changes, and the inode, which the transaction holds, is
	 * written after.  Only a failure of that write leaves a pointer to a
	 * free block, which stops the volume.
	 */
	if (ms->j3.active && !ms->orphan.lenient) {
		error = free_block(inode->i_mount, fragment, inode->i_uid, inode->i_gid);
		if (error != 0)
			return error;
		*pointer = 0;
		ui->blocks -= sectors;
		error = persist_inode(inode);
		if (error != 0) {
			stop_writing(inode->i_mount, "a block could not be detached from its inode", error);
			return error;
		}

		/* Succeeded: the block is detached and free. */
		return 0;
	}

	if (ms->orphan.lenient) {
		/*
		 * The recovery of an orphan frees the block first and clears the
		 * pointer after: the private mount takes no block in between,
		 * and a crash between the two leaves a pointer to a free block,
		 * which the next recovery passes over (free_block), where the
		 * other order would leave the block lost.
		 */
		error = free_block(inode->i_mount, fragment, inode->i_uid,
				   inode->i_gid);
		if (error == 0)
			error = order_barrier(inode->i_mount);
		if (error == 0) {
			*pointer = 0;
			ui->blocks -= sectors;
			error = persist_inode(inode);
		}
	} else {
		*pointer = 0;
		ui->blocks -= sectors;

		/* Publishes the inode with the pointer cleared. */
		error = persist_inode(inode);
		if (error == 0)
			error = order_barrier(inode->i_mount);
		if (error == 0) {
			error = free_block(inode->i_mount, fragment, inode->i_uid,
					   inode->i_gid);
		}
	}
	if (error != 0 && !soft_fail)
		stop_writing(inode->i_mount, "a block could not be detached from its inode", error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Counts one block a truncate step freed and decides whether the step
 * stops before its next block once a closer waits for the operations to
 * end.  Whether the next block fits what the operation has left is asked
 * before it is freed (truncate_walk_take).  A step outside the gate never
 * stops.
 */
static void
truncate_walk_note(
	struct ufs_truncate_walk *walk,
	uint64_t logical)
{
	struct ufs_j3 *j3;
	int stop;

	/* Counts the block, and where the freed blocks now begin. */
	walk->freed++;
	if (logical < walk->keep)
		logical = walk->keep;
	if (logical < walk->lowest)
		walk->lowest = logical;

	/* A step outside the gate frees everything. */
	if (!walk->op->active || walk->op->outer != NULL)
		return;

	j3 = &walk->ms->j3;
	mutex_lock(&j3->lock);

	/* Gives way to a closer. */
	stop = 0;
	if (j3->drain) {
		stop = 1;
		j3->stats.trunc_yield++;
	}

	mutex_unlock(&j3->lock);

	/* The step goes on to the next block, or ends once the chain under way is detached. */
	if (stop)
		walk->stop = 1;
}

/*
 * Asks whether the running transaction does not hold a metadata block
 * yet, so that writing it would take new room.  Called with the journal
 * lock.
 */
static int
truncate_new_block(
	const struct ufs_mount_state *ms,
	uint64_t fragment)
{
	uint32_t sectors;

	/* A metadata block is written whole, as one range. */
	sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	if (j3_range_present(&ms->j3, fragment << ms->super.fsbtodb, sectors, 0))
		return 0;

	/* The block would be new to the transaction. */
	return 1;
}

/*
 * Asks whether freeing the block at fragment would write a cylinder group
 * the running transaction does not hold yet; a volume whose groups are
 * staggered counts every group as new.  Called with the journal lock.
 */
static int
truncate_new_group(
	const struct ufs_mount_state *ms,
	uint64_t fragment)
{
	uint32_t first;
	uint32_t end;

	/* Finds the one group the block falls in. */
	cg_search_range(&ms->super, fragment, &first, &end);
	if (end != first + 1U)
		return 1;

	/* The group's block, as write_cg() writes it. */
	return truncate_new_block(ms, cgstart(&ms->super, first) + ms->super.cblkno);
}

/*
 * Asks, before a truncate step frees its next block of data, whether the
 * release fits what the step's operation has left: the block's pointer
 * holder (the indirect block of depth 1, or the inode's block for a direct
 * block) and group, and, when the release empties its indirect block, the
 * chain up the levels the walk stands on, each level's holder and the
 * emptied block's group, counting only what the running transaction does
 * not hold yet, and the entries the block and the chain free
 * (ufs-j3-gate.h).  An indirect level is emptied when no entry before the
 * one under way names a block.  The first block of a step is always taken:
 * the budget's floor covers it and its chain.  A step outside the gate
 * takes everything.  walk->index holds the entry under way at each depth.
 */
static int
truncate_walk_take(
	struct ufs_truncate_walk *walk,
	unsigned depth)
{
	const struct ufs_mount_state *ms;
	const uint8_t *image;
	struct ufs_j3 *j3;
	uint64_t holder;
	uint64_t child;
	uint32_t blocks;
	uint32_t freed;
	unsigned level;
	unsigned entry;
	int emptied;
	int fits;

	/* The first block, and every block outside the gate, is taken. */
	if (walk->freed == 0 || !walk->op->active || walk->op->outer != NULL)
		return 1;

	ms = walk->ms;
	j3 = &walk->ms->j3;
	mutex_lock(&j3->lock);

	/* A step that had to take a reserved line ends before the next block. */
	if (walk->op->use.taken != 0) {
		j3->stats.trunc_reserve_stops++;
		mutex_unlock(&j3->lock);
		return 0;
	}

	/* The block's holder and group. */
	if (depth == 0) {
		holder = walk->inode_block;
		child = info(walk->inode)->direct[walk->index[0]];
	} else {
		holder = walk->holder[0];
		image = walk->staging;
		child = ufs_get64(image, (size_t)walk->index[0] * 8U, ms->super.swapped);
	}
	blocks = (uint32_t)truncate_new_block(ms, holder) + (uint32_t)truncate_new_group(ms, child);
	freed = 1U;

	/* The chain the release may empty, level by level up to the inode. */
	emptied = depth != 0;
	for (level = 1; emptied && level <= walk->top; level++) {
		/* A level with an entry before the one under way keeps a block. */
		image = walk->staging + (size_t)(level - 1U) * ms->super.bsize;
		for (entry = 0; entry < walk->index[level - 1U]; entry++) {
			if (ufs_get64(image, (size_t)entry * 8U, ms->super.swapped) != 0) {
				emptied = 0;
				break;
			}
		}
		if (!emptied)
			break;

		/* The emptied block's own holder (the level above, or the inode) and its group. */
		holder = walk->inode_block;
		if (level < walk->top)
			holder = walk->holder[level];
		blocks += (uint32_t)truncate_new_block(ms, holder);
		blocks += (uint32_t)truncate_new_group(ms, walk->holder[level - 1U]);
		freed++;
	}

	/* The release fits what is left, or the step stops before it. */
	fits = j3_gate_trunc_next_fits(&j3->geometry, &walk->op->left, walk->freed, blocks, freed);
	if (!fits)
		j3->stats.trunc_budget_stops++;

	mutex_unlock(&j3->lock);
	return fits;
}

/*
 * Releases one entry of an indirect block: clears the entry and frees the
 * block it named, in the order the volume's profile needs.  block is the
 * indirect block's image, which the entry is cleared in.
 */
static int
truncate_release_entry(
	struct ufs_truncate_walk *walk,
	uint64_t root,
	uint8_t *block,
	unsigned index,
	uint64_t child)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct inode *inode;
	unsigned sectors;
	int handled;
	int error;

	inode = walk->inode;
	ms = walk->ms;
	ui = info(inode);
	sectors = ms->super.bsize / UFS_SECTOR_SIZE;

	/* A block count below what is being freed means the inode is corrupt. */
	if (ui->blocks < sectors)
		return EIO;

	/* Asks whether the journal path has already carried the release out. */
	error = release_group(inode, root, index, child, &handled);
	if (handled) {
		/* Reports why the block could not be released. */
		if (error != 0)
			return error;
		ufs_put64(block, (size_t)index * 8U, 0, ms->super.swapped);

		/* Succeeded. */
		return 0;
	}

	/* The batched journal frees the block before it clears the entry (see detach_inode_block()). */
	if (ms->j3.active && !ms->orphan.lenient) {
		error = truncate_release_journaled(walk, root, block, index, child);
		if (error != 0)
			return error;

		/* Succeeded: the entry is cleared and its block free. */
		return 0;
	}

	if (ms->orphan.lenient) {
		/*
		 * The recovery of an orphan frees the block before it clears the
		 * entry, as detach_inode_block() does, so a crash between the two
		 * loses no block.
		 */
		error = free_block(inode->i_mount, child, inode->i_uid,
				   inode->i_gid);
		if (error == 0)
			error = order_barrier(inode->i_mount);
		if (error == 0) {
			ufs_put64(block, (size_t)index * 8U, 0, ms->super.swapped);
			ui->blocks -= sectors;
			error = write_block(inode->i_mount, root, block);
		}
	} else {
		ufs_put64(block, (size_t)index * 8U, 0, ms->super.swapped);

		/* Writes the indirect block back with the entry cleared. */
		error = write_block(inode->i_mount, root, block);
		if (error == 0)
			error = order_barrier(inode->i_mount);
		if (error == 0) {
			ui->blocks -= sectors;
			error = free_block(inode->i_mount, child, inode->i_uid,
					   inode->i_gid);
		}
	}
	if (error != 0) {
		/* Names the file, the indirect block, the entry and the block it named. */
		kern_logf("ufs: %s: inode %llu: entry %u of indirect block %llu, naming block %llu, could not be released (error %d)\n",
			  inode->i_mount->m_disk->d_name,
			  (unsigned long long)inode->i_ino,
			  index,
			  (unsigned long long)root,
			  (unsigned long long)child,
			  error);
		if (!walk->soft_fail)
			stop_writing(inode->i_mount, "an indirect block could not be truncated", error);
		return error;
	}

	/* Succeeded: the entry is cleared and its block free. */
	return 0;
}

/*
 * Releases one entry of an indirect block of the batched journal, in the
 * order that keeps every failure before the free harmless: the indirect
 * block is written unchanged when the transaction does not hold it, the
 * block is freed, and the entry is cleared and written.  Only that last
 * write failing leaves an entry naming a free block, which stops the
 * volume.
 */
static int
truncate_release_journaled(
	struct ufs_truncate_walk *walk,
	uint64_t root,
	uint8_t *block,
	unsigned index,
	uint64_t child)
{
	struct ufs_mount_state *ms;
	struct inode *inode;
	int new_holder;
	int error;

	inode = walk->inode;
	ms = walk->ms;

	/* Has the indirect block in the transaction before anything changes. */
	mutex_lock(&ms->j3.lock);
	new_holder = truncate_new_block(ms, root);
	mutex_unlock(&ms->j3.lock);
	error = 0;
	if (new_holder)
		error = write_block(inode->i_mount, root, block);

	/* Frees the block; a refusal here changed nothing. */
	if (error == 0)
		error = free_block(inode->i_mount, child, inode->i_uid, inode->i_gid);
	if (error != 0) {
		kern_logf("ufs: %s: inode %llu: entry %u of indirect block %llu, naming block %llu, could not be released (error %d)\n",
			  inode->i_mount->m_disk->d_name,
			  (unsigned long long)inode->i_ino,
			  index,
			  (unsigned long long)root,
			  (unsigned long long)child,
			  error);
		return error;
	}

	/* Clears the entry of the free block. */
	ufs_put64(block, (size_t)index * 8U, 0, ms->super.swapped);
	info(inode)->blocks -= ms->super.bsize / UFS_SECTOR_SIZE;
	error = write_block(inode->i_mount, root, block);
	if (error != 0) {
		stop_writing(inode->i_mount, "an indirect block could not be truncated", error);
		return error;
	}

	/* Succeeded: the entry is cleared and its block free. */
	return 0;
}

/*
 * Frees, from the end, the blocks an indirect block of depth levels names
 * at or past the step's end, children before their parent: a child is
 * never freed while its parent still names it on disk, except by the
 * recovery of an orphan, which nothing else can allocate from.  Once the
 * step stops, the indirect blocks the last block emptied are still freed
 * on the way up, so that no empty indirect block is left past the end.
 * *empty reports an indirect block that names nothing any more.
 */
static int
truncate_walk(
	struct ufs_truncate_walk *walk,
	uint64_t root,
	unsigned depth,
	uint64_t base,
	int *empty)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint64_t child;
	uint64_t child_base;
	uint64_t child_span;
	unsigned index;
	int removed;
	int error;

	/* Each level reads its indirect block into its own staging. */
	ms = walk->ms;
	block = walk->staging + (size_t)(depth - 1U) * ms->super.bsize;
	child_span = indirect_span(&ms->super, depth - 1U);
	walk->holder[depth - 1U] = root;
	*empty = 1;

	/* Reads the indirect block this level is named by. */
	error = read_block(walk->inode->i_mount, root, block);
	if (error != 0)
		return error;

	/* Walks the entries from the last, the file's end first. */
	for (index = ms->super.nindir; index-- > 0;) {
		child = ufs_get64(block, (size_t)index * 8U, ms->super.swapped);
		child_base = base + (uint64_t)index * child_span;

		/* An empty entry names nothing to free. */
		if (child == 0)
			continue;

		/* An entry wholly below the end, or any once the step stopped, is kept, and so is every entry before it. */
		if (walk->stop || child_base + child_span <= walk->keep) {
			*empty = 0;
			break;
		}

		/* A block of data is freed only when its release fits what the step has left. */
		walk->index[depth - 1U] = index;
		if (depth == 1U && !truncate_walk_take(walk, 1U)) {
			walk->stop = 1;
			*empty = 0;
			break;
		}

		/* A block of data is freed; a lower indirect block is walked first. */
		removed = 1;
		if (depth > 1U) {
			error = truncate_walk(walk, child, depth - 1U, child_base, &removed);
			if (error != 0)
				return error;
		}

		/* A lower indirect block that still names blocks is kept. */
		if (!removed) {
			*empty = 0;
			continue;
		}

		/* Clears the entry and frees its block. */
		error = truncate_release_entry(walk, root, block, index, child);
		if (error != 0)
			return error;
		truncate_walk_note(walk, child_base);
	}

	/* Succeeded: *empty says whether the indirect block still names anything. */
	return 0;
}

/*
 * Clears the bytes past length in the block length falls in: the one zero
 * fill of a shrink, run once the new length is recorded.  A page no write
 * has reached yet holds nothing of the file, so it is taken as zeroes, and
 * a range with such a page is always written.  The writes cover from the
 * page length falls in to the end of the block, so that no other page of
 * the block races its write-back.  *clear is set when the bytes
 * past length are known to read zero, and left clear when nothing was
 * tried: a resize has to be under way, so that no page of the file is
 * written back while its block is read and written.  block is a block of
 * staging.  The caller holds the inode's lock and an operation.
 */
static int
truncate_clear_tail(
	struct inode *inode,
	off_t length,
	uint8_t *block,
	int *clear)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	unsigned long irq;
	uint64_t fragment;
	uint64_t sector;
	uint64_t sectors;
	uint32_t keep;
	uint32_t start;
	uint32_t map;
	int resizing;
	int journaled;
	int done;
	int error;

	ms = state(inode->i_mount);
	*clear = 0;

	/* A length on a block's edge leaves no bytes past it in a block. */
	if (length == 0 || length % ms->super.bsize == 0) {
		*clear = 1;
		return 0;
	}

	/* Resolves the block the new end of file falls in. */
	fragment = 0;
	error = bmap(inode, (uint64_t)length / ms->super.bsize, &fragment);
	if (error != 0)
		return error;

	/* A hole at the new end has nothing to clear. */
	if (fragment == 0) {
		*clear = 1;
		return 0;
	}

	/* Without a resize under way a page's write-back could run beside the block's rewrite. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);
	resizing = inode->i_vm_resize_active != 0;
	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
	if (!resizing)
		return 0;

	/* The range written: from the page the length falls in to the block's end. */
	keep = (uint32_t)((uint64_t)length % ms->super.bsize);
	start = truncate_tail_start(ms->super.bsize, keep);
	sector = (fragment << ms->super.fsbtodb) + start / UFS_SECTOR_SIZE;
	sectors = (ms->super.bsize - start) / UFS_SECTOR_SIZE;

	/*
	 * A file the page cache writes itself has the range cleared beneath
	 * the buffer cache, so that its data keeps no line there.
	 */
	j3 = &ms->j3;
	journaled = j3->active;
	done = 0;
	if (ms->page_io && inode->i_type == INODE_REG && !ms->snapshot_available) {
		/* Takes the pages not written yet, and holds a commit's zeroes off the range meanwhile. */
		map = 0;
		if (journaled) {
			mutex_lock(&j3->lock);
			j3_ordered_wait_zeroing(j3, sector, sectors);
			map = j3_ordered_unwritten_map(j3, sector, sectors);
			(void)ufs_ordered_write_begin(j3->ordered, j3->ordered_count, sector, sectors);
			(void)ufs_ordered_write_begin(j3->closed_ordered, j3->closed_ordered_count, sector, sectors);
			mutex_unlock(&j3->lock);
		}
		error = truncate_tail_direct(inode->i_mount, fragment, block, keep, map, &done);

		/* Ends the mark on every way out; the pages still need their bytes. */
		if (journaled) {
			mutex_lock(&j3->lock);
			ufs_ordered_write_end(j3->ordered, j3->ordered_count, sector, sectors, 0);
			ufs_ordered_write_end(j3->closed_ordered, j3->closed_ordered_count, sector, sectors, 0);
			waitq_wake_all(&j3->ordered_idle);
			mutex_unlock(&j3->lock);
		}
		if (error != 0)
			return error;
	}

	/* Otherwise through the buffer cache, as the volume's other content. */
	if (!done) {
		error = truncate_tail_cached(inode, fragment, block, keep, start);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes past the length read zero. */
	*clear = 1;
	return 0;
}

/* Where the range of a block's tail begins: the page keep falls in, or the block's start. */
static uint32_t
truncate_tail_start(
	uint32_t bsize,
	uint32_t keep)
{
	/* A block smaller than a page is written whole. */
	if (bsize < KERN_PAGE_SIZE)
		return 0;

	/* Succeeded: the start of the page keep falls in. */
	return keep - keep % KERN_PAGE_SIZE;
}

/*
 * Clears a block read for its tail: the pages of map, counted from start,
 * which no write has reached yet, and every byte from keep on.  Reports 1
 * when the range from start on has to be written, for a page of map or a
 * byte past keep that was not zero.
 */
static int
truncate_tail_zero(
	uint8_t *block,
	uint32_t bsize,
	uint32_t start,
	uint32_t keep,
	uint32_t map)
{
	uint32_t at;
	unsigned page;
	int write;

	/* A page no write reached holds nothing of the file. */
	write = 0;
	if (map != 0)
		write = 1;

	/* Looks for a byte past the new end that is not zero, before any is cleared. */
	for (at = keep; !write && at < bsize; at++) {
		if (block[at] != 0)
			write = 1;
	}

	/* Clears the pages no write reached. */
	for (page = 0; map != 0; page++) {
		if ((map & 1U) != 0)
			kern_memset(block + start + page * KERN_PAGE_SIZE, 0, KERN_PAGE_SIZE);
		map >>= 1;
	}

	/* Clears the bytes past the new end. */
	kern_memset(block + keep, 0, bsize - keep);

	/* Succeeded: says whether the range has to be written. */
	return write;
}

/*
 * Clears a block's tail through the buffer cache, for truncate_clear_tail():
 * the block is read, cleared from keep on and in the pages not written yet,
 * and the range from start on written when the disk has to read otherwise.
 */
static int
truncate_tail_cached(
	struct inode *inode,
	uint64_t fragment,
	uint8_t *block,
	uint32_t keep,
	uint32_t start)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	uint64_t sector;
	uint32_t sectors;
	uint32_t map;
	int write;
	int error;

	ms = state(inode->i_mount);
	j3 = &ms->j3;
	sector = (fragment << ms->super.fsbtodb) + start / UFS_SECTOR_SIZE;
	sectors = (ms->super.bsize - start) / UFS_SECTOR_SIZE;

	/* Takes the pages not written yet before the block is read. */
	map = 0;
	if (j3->active) {
		mutex_lock(&j3->lock);
		j3_ordered_wait_zeroing(j3, sector, sectors);
		map = j3_ordered_unwritten_map(j3, sector, sectors);
		mutex_unlock(&j3->lock);
	}

	/* Reads the block so the bytes before the new end survive. */
	error = read_content_block(inode->i_mount, fragment, block, NULL);
	if (error != 0)
		return error;

	/* Clears it; a range that reads zero already is left as it is. */
	write = truncate_tail_zero(block, ms->super.bsize, start, keep, map);
	if (!write)
		return 0;

	/* Writes the range back cleared. */
	io_stats_record(IO_UFS_CONTENT_WRITE, ms->super.bsize - start);
	error = write_content_sectors_context(inode->i_mount, sector, sectors, block + start, NULL, content_owner(inode), UFS_WRITE_CONTENT);
	if (error != 0)
		return error;

	/*
	 * The zeroes wait in the buffer cache: the commit that writes the new
	 * size writes them first, as it writes a new block's data.
	 */
	if (j3->active) {
		mutex_lock(&ms->lock);
		j3_ordered_add_cached(ms, sector, sectors);
		mutex_unlock(&ms->lock);
	}

	/* Succeeded: the tail reads as zeroes. */
	return 0;
}

/*
 * The first operation of a truncate of a regular file records the new size,
 * which is what a power cut or a later failure leaves, and then clears what
 * a shrink left past it in the last block.  A failure before the size is
 * recorded changes nothing and is reported; one of the zero fill is not.
 * *settled is set once the inode's image holds the new size, and *clear
 * once the bytes past it are known to read zero.  The caller holds the
 * inode's lock and an operation.
 */
static int
truncate_commit_size(
	struct inode *inode,
	off_t size,
	uint8_t *block,
	int *settled,
	int *clear)
{
	struct ufs_mount_state *ms;
	off_t old_size;
	int error;

	ms = state(inode->i_mount);

	/*
	 * Writes the inode as it is first: its block is then in the
	 * transaction, and the writes that follow cannot be refused for want
	 * of room.
	 */
	if (ms->j3.active) {
		error = persist_inode(inode);
		if (error != 0)
			return error;
	}

	/* Records the new size: the file has it from here on. */
	old_size = inode->i_size;
	inode->i_size = size;
	error = persist_inode(inode);
	if (error != 0) {
		inode->i_size = old_size;

		/*
		 * A write through that failed keeps the new size in the cache's
		 * line, to be written later: the old one is put back over it,
		 * whether or not that reaches the disk now.
		 */
		(void)persist_inode(inode);
		return error;
	}
	*settled = 1;

	/* Clears what a shrink left past the new end, as far as it can. */
	if (size < old_size)
		(void)truncate_clear_tail(inode, size, block, clear);

	/* Succeeded: the file has the new size. */
	return 0;
}

/*
 * One step of a truncate, under the inode's lock and inside its operation:
 * frees from the file's end, found from the pointers whatever the size,
 * the blocks at or past the new end until the step stops, then writes the
 * inode.  A regular file has had its new size since the first operation;
 * any other file shrinks as its blocks go, its size covering what is left,
 * and has the new size once nothing is.  A step that fails writes the inode
 * the same way.  probe asks for the inode to be written as it is first.
 * *freed gains the blocks freed, and *done reports that nothing is left
 * past the new end.
 */
static int
truncate_step(
	struct inode *inode,
	off_t size,
	uint8_t *staging,
	struct ufs_j3_op *op,
	int soft_fail,
	int probe,
	uint64_t *freed,
	int *done)
{
	struct ufs_truncate_walk walk;
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint64_t base[UFS_NIADDR];
	uint64_t span;
	unsigned n;
	int empty;
	int error;
	int persisted;
	int stops;

	ms = state(inode->i_mount);
	ui = info(inode);
	*done = 0;

	/* Describes the step: what is kept, the staging, the operation. */
	walk.inode = inode;
	walk.ms = ms;
	walk.op = op;
	walk.staging = staging;
	walk.keep = ((uint64_t)size + ms->super.bsize - 1U) / ms->super.bsize;
	walk.freed = 0;
	walk.stop = 0;
	walk.lowest = UINT64_MAX;
	walk.soft_fail = soft_fail;
	walk.top = 0;
	walk.inode_block = inode_fragment(inode);
	error = 0;

	/*
	 * A later operation writes the inode as it is first, so that the write
	 * of what it frees cannot be refused for want of room.
	 */
	if (probe && ms->j3.active) {
		error = persist_inode(inode);
		if (error != 0)
			return error;
	}

	/* Where each indirect level's blocks begin. */
	base[0] = UFS_NDADDR;
	for (n = 1; n < UFS_NIADDR; n++)
		base[n] = base[n - 1U] + indirect_span(&ms->super, n);

	/* Walks the indirect levels from the deepest, which reach furthest. */
	for (n = UFS_NIADDR; error == 0 && n-- > 0;) {
		/* A level that is not there, or the step that stopped, has nothing more. */
		if (ui->indirect[n] == 0 || walk.stop)
			continue;

		/* A level wholly below the end is kept, and so is everything before it. */
		span = indirect_span(&ms->super, n + 1U);
		if (base[n] + span <= walk.keep)
			break;

		/* Frees the level's blocks past the end, and the level itself once empty. */
		walk.top = n + 1U;
		error = truncate_walk(&walk, ui->indirect[n], n + 1U, base[n], &empty);
		if (error == 0 && empty) {
			error = detach_inode_block(inode, &ui->indirect[n], soft_fail);
			if (error == 0)
				truncate_walk_note(&walk, base[n]);
		}
	}

	/* Then the direct blocks past the end, the last first. */
	for (n = UFS_NDADDR; error == 0 && !walk.stop && n-- > 0;) {
		/* A block below the end is kept, and so is every one before it. */
		if ((uint64_t)n < walk.keep)
			break;
		if (ui->direct[n] == 0)
			continue;

		/* Detaches and frees it, when its release fits what the step has left. */
		walk.top = 0;
		walk.index[0] = n;
		if (!truncate_walk_take(&walk, 0U)) {
			walk.stop = 1;
			break;
		}
		error = detach_inode_block(inode, &ui->direct[n], soft_fail);
		if (error == 0)
			truncate_walk_note(&walk, n);
	}

	/* Nothing is left past the new end once the step went to the end. */
	*freed += walk.freed;
	if (error == 0 && !walk.stop)
		*done = 1;

	/*
	 * A file that is not a regular one is left a size that covers what is
	 * left: the new size once nothing is past it, else the start of the
	 * blocks the step freed.
	 */
	if (inode->i_type != INODE_REG) {
		if (*done) {
			inode->i_size = size;
		} else if (walk.lowest != UINT64_MAX &&
			   walk.lowest * ms->super.bsize > (uint64_t)size) {
			inode->i_size = (off_t)(walk.lowest * ms->super.bsize);
		} else if (walk.lowest != UINT64_MAX) {
			inode->i_size = size;
		}
	}
	/*
	 * With the batched journal a block the step freed is still named by the
	 * inode on a failed write, which stops the volume; a step that freed
	 * nothing changed nothing.
	 */
	persisted = persist_inode(inode);
	stops = !soft_fail;
	if (ms->j3.active && !ms->orphan.lenient)
		stops = walk.freed != 0;
	if (persisted != 0 && stops)
		stop_writing(inode->i_mount, "a truncated inode could not be written", persisted);
	if (error == 0)
		error = persisted;

	/* A step that freed nothing and did not end would never end: refuses it. */
	if (error == 0 && !*done && walk.freed == 0) {
		ms->j3.stats.trunc_no_progress++;
		kern_logf("ufs: %s: inode %llu: a truncate step freed nothing\n",
			  inode->i_mount->m_disk->d_name,
			  (unsigned long long)inode->i_ino);
		error = EIO;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: *done says whether the truncate is over. */
	return 0;
}

/*
 * Truncates a file a step at a time, each step one operation of its own
 * (J3_OP_TRUNC), so that a large file's truncate never holds a closer up
 * for long nor needs a transaction larger than a step.  Without the gate
 * the truncate is one step.  A regular file records its new size in the
 * first operation (truncate_commit_size()), and the later ones only free
 * the blocks past it: a failure from there on leaves them for the next
 * mount.  The staging is the heap's, or, when that is refused, the volume's
 * own, borrowed inside each step's operation and given back before the next
 * begins.  run->flags: J3_TRUNC_WORKER for the reclaim worker, which
 * reports a want of memory rather than waiting it out and notes its own
 * failures, and J3_TRUNC_SOFT for an orphan the mount's scan queued, whose
 * logical failures do not stop the volume.  The caller holds no lock of the
 * volume and no operation.
 */
static int
ufs_truncate_driver(
	struct inode *inode,
	off_t size,
	struct ufs_truncate_run *run)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_j3_op op;
	uint8_t *own;
	uint8_t *staging;
	off_t entry_size;
	unsigned begin_flags;
	int regular;
	int first;
	int done;
	int soft_fail;
	int clear;
	int error;

	ms = state(inode->i_mount);
	ui = info(inode);
	run->freed = 0;
	run->settled = 0;
	run->unfinished = 0;
	regular = inode->i_type == INODE_REG;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		if (regular)
			past_end_set(inode, 1, 1);

		/* Failed. */
		return EROFS;
	}

	/* Refuses a size no file on this volume could have. */
	if (size < 0 || (uint64_t)size > ms->super.maxfilesize) {
		if (regular)
			past_end_set(inode, 1, 1);

		/* Failed. */
		return EFBIG;
	}

	/* A file that grows has what lies past its end cleared first. */
	if (regular && size > inode->i_size) {
		error = past_end_settle(inode);
		if (error != 0) {
			past_end_set(inode, 1, 1);

			/* Failed: the file keeps its size. */
			return error;
		}
	}

	/* Asks the heap for the staging once; a refusal borrows the volume's own in each step. */
	own = kern_malloc((size_t)(UFS_NIADDR + 1U) * ms->super.bsize);

	/* The worker waits for memory as any begin does; the inode's truncate waits longer. */
	begin_flags = J3_BEGIN_PERSIST;
	if ((run->flags & J3_TRUNC_WORKER) != 0)
		begin_flags = 0;
	soft_fail = 0;
	if ((run->flags & J3_TRUNC_SOFT) != 0)
		soft_fail = 1;

	/* The steps share the longer wait, which counts only the waits for memory. */
	if (run->has_shortage_left)
		op.shortage_left = run->shortage_left;
	else
		op.shortage_left = kern_ms_to_ticks(J3_BEGIN_PERSIST_MS);

	/* Marks the file for the flusher's commit, which then passes it over. */
	entry_size = inode->i_size;
	__atomic_store_n(&ui->trunc_active, 1, __ATOMIC_RELEASE);

	/* Steps until nothing is left past the new end. */
	error = 0;
	first = 1;
	done = 0;
	clear = 0;
	while (!done) {
		/* Begins the step's operation. */
		op.soft_fail = soft_fail;
		error = j3_op_begin_flags(ms, inode->i_mount, J3_OP_TRUNC, begin_flags, &op);
		if (error != 0)
			break;

		mutex_lock(&inode->i_lock);

		/* The volume's own staging is held only under the operation and the inode's lock. */
		staging = own;
		if (staging == NULL)
			staging = stage_borrow(ms, UFS_STAGE_TRUNC);

		/* The first operation of a regular file records its new size. */
		if (first && regular)
			error = truncate_commit_size(inode, size, staging + (size_t)UFS_NIADDR * ms->super.bsize, &run->settled, &clear);

		/* A file that grows has nothing past its new end to free. */
		if (first && regular && size > entry_size)
			done = 1;
		else if (error == 0)
			error = truncate_step(inode, size, staging, &op, soft_fail, !first || !regular, &run->freed, &done);

		if (own == NULL)
			stage_return(ms, UFS_STAGE_TRUNC);

		mutex_unlock(&inode->i_lock);

		j3_op_end(ms, &op);
		ms->j3.stats.trunc_steps++;
		first = 0;
		if (error != 0)
			break;

		/* A caller with a limit stops once it freed that many blocks. */
		if (!done && run->allowance != 0 && run->freed >= run->allowance) {
			run->unfinished = 1;
			break;
		}
	}

	/* The file is no longer being truncated. */
	__atomic_store_n(&ui->trunc_active, 0, __ATOMIC_RELEASE);
	run->shortage_left = op.shortage_left;
	run->has_shortage_left = 1;
	kern_free(own);

	/*
	 * Records what a regular file may now have past its end: anything
	 * after a failure or a step limit; the bytes a cut to the same size
	 * left alone, or a shrink could not clear; nothing otherwise.
	 */
	if (regular) {
		if (error != 0 || run->unfinished)
			past_end_set(inode, 1, 1);
		else if (size > entry_size)
			past_end_set(inode, 0, 0);
		else if (size == entry_size)
			past_end_set(inode, 0, size % ms->super.bsize != 0);
		else
			past_end_set(inode, 0, !clear);
	}

	/* Reports the failure, noting what it may have left. */
	if (error != 0) {
		if (regular && (run->flags & J3_TRUNC_WORKER) == 0)
			truncate_note_failure(inode, size == entry_size, run->settled, error);
		return error;
	}

	/* Succeeded: the file has the new size. */
	return 0;
}

/*
 * Notes a truncate that failed on a named file: the next mount looks for the
 * blocks it may have left past the end.  Before the new size was recorded
 * that can only happen to a cut to the same size, whose blocks past the end
 * were there before; after it, it is also reported.  A file whose size was
 * not recorded goes to the reclaim worker first, as its caller may end it
 * where the disk does not.
 */
static void
truncate_note_failure(
	struct inode *inode,
	int same_size,
	int settled,
	int error)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	nlink_t links;
	int given;

	ms = state(inode->i_mount);
	j3 = &ms->j3;

	/* Only the batched journal's mounts keep such a note. */
	if (!j3->active)
		return;

	/* A file with no name is an orphan the next mount frees whole. */
	mutex_lock(&inode->i_lock);
	links = inode->i_linkcount;
	mutex_unlock(&inode->i_lock);
	if (links == 0)
		return;

	/* The worker writes the size the file is left with, and frees what lies past it. */
	if (!settled) {
		given = j3_tail_give(inode);
		if (given)
			return;
	}

	/* A shrink that changed nothing left nothing behind. */
	if (!settled && !same_size)
		return;

	mutex_lock(&j3->lock);
	j3->reclaim_lost = 1;
	j3->stats.reclaim_lost++;
	mutex_unlock(&j3->lock);

	/* The file has its new size; the blocks past it stay until the next mount. */
	if (settled)
		kern_logf("ufs: %s: inode %llu: the blocks past the new end of a truncate were not all freed (error %d)\n",
			  inode->i_mount->m_disk->d_name,
			  (unsigned long long)inode->i_ino,
			  error);
}

/* Records what may lie past the end of a regular file (past_end_blocks, past_end_bytes). */
static void
past_end_set(
	struct inode *inode,
	int blocks,
	int bytes)
{
	__atomic_store_n(&info(inode)->past_end_blocks, blocks, __ATOMIC_RELEASE);
	__atomic_store_n(&info(inode)->past_end_bytes, bytes, __ATOMIC_RELEASE);
}

/*
 * Clears what may lie past the end of a regular file before its length is
 * raised: blocks past it are freed by a truncate to the length it has, and
 * the bytes past it in the last block are filled with zeroes on the disk.
 * A failure leaves the file as it is, and its caller does not raise the
 * length.  The caller holds the inode's I/O lock, inside a resize of the
 * file, and no lock of the volume and no operation of its own.
 */
static int
past_end_settle(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_truncate_run run;
	struct ufs_j3_op op;
	uint8_t *own;
	uint8_t *block;
	uint64_t keep;
	int blocks;
	int bytes;
	int present;
	int clear;
	int truncated;
	int error;

	/* Only a regular file's end is left to be used again. */
	if (inode->i_type != INODE_REG)
		return 0;
	ui = info(inode);
	blocks = __atomic_load_n(&ui->past_end_blocks, __ATOMIC_ACQUIRE);
	bytes = __atomic_load_n(&ui->past_end_bytes, __ATOMIC_ACQUIRE);
	if (!blocks && !bytes)
		return 0;

	ms = state(inode->i_mount);
	own = kern_malloc(ms->super.bsize);

	/* Looks, frees the blocks if there are any, then clears the bytes. */
	op.shortage_left = kern_ms_to_ticks(J3_BEGIN_PERSIST_MS);
	truncated = 0;
	for (;;) {
		/* Marks the file for the flusher's commit, which then passes it over. */
		__atomic_store_n(&ui->trunc_active, 1, __ATOMIC_RELEASE);

		op.soft_fail = 0;
		error = j3_op_begin_flags(ms, inode->i_mount, J3_OP_INODE, J3_BEGIN_PERSIST, &op);
		if (error != 0)
			break;
		mutex_lock(&inode->i_lock);

		block = own;
		if (block == NULL)
			block = stage_borrow(ms, UFS_STAGE_TRUNC);

		/* Whether any block is left past the end. */
		present = 0;
		blocks = __atomic_load_n(&ui->past_end_blocks, __ATOMIC_ACQUIRE);
		if (blocks) {
			keep = ((uint64_t)inode->i_size + ms->super.bsize - 1U) / ms->super.bsize;
			error = past_end_found(inode->i_mount, ui->direct, ui->indirect, keep, block, &present);
			if (error == 0 && !present)
				__atomic_store_n(&ui->past_end_blocks, 0, __ATOMIC_RELEASE);
		}

		/* The bytes are cleared once no block is left: freeing one sets them again. */
		bytes = __atomic_load_n(&ui->past_end_bytes, __ATOMIC_ACQUIRE);
		if (error == 0 && !present && bytes) {
			error = truncate_clear_tail(inode, inode->i_size, block, &clear);
			if (error == 0 && clear)
				__atomic_store_n(&ui->past_end_bytes, 0, __ATOMIC_RELEASE);
			else if (error == 0)
				error = EIO;
		}

		if (own == NULL)
			stage_return(ms, UFS_STAGE_TRUNC);
		mutex_unlock(&inode->i_lock);
		j3_op_end(ms, &op);

		if (error != 0 || !present)
			break;

		/* The truncate to the length the file has frees them, once. */
		if (truncated) {
			error = EIO;
			break;
		}
		truncated = 1;
		kern_memset(&run, 0, sizeof(run));
		run.shortage_left = op.shortage_left;
		run.has_shortage_left = 1;
		error = ufs_truncate_driver(inode, inode->i_size, &run);
		op.shortage_left = run.shortage_left;
		if (error != 0)
			break;
	}

	__atomic_store_n(&ui->trunc_active, 0, __ATOMIC_RELEASE);
	kern_free(own);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: nothing lies past the end. */
	return 0;
}

/*
 * Looks, from the pointers of a file, for any block at or past keep blocks:
 * a direct block, a whole indirect level, or an entry of the indirect blocks
 * on the path to keep.  block is a block of staging, and *present says
 * whether there is one.  The caller holds the lock the pointers are read
 * under.
 */
static int
past_end_found(
	struct mount *mountp,
	const uint64_t *direct,
	const uint64_t *indirect,
	uint64_t keep,
	uint8_t *block,
	int *present)
{
	struct ufs_mount_state *ms;
	uint64_t base;
	uint64_t span;
	uint64_t child_span;
	uint64_t offset;
	uint64_t node;
	uint64_t entry;
	uint32_t index;
	uint32_t within;
	unsigned level;
	unsigned depth;
	unsigned n;
	int error;

	ms = state(mountp);
	*present = 0;

	/* The direct blocks past the end. */
	for (n = 0; n < UFS_NDADDR; n++) {
		if ((uint64_t)n >= keep && direct[n] != 0) {
			*present = 1;
			return 0;
		}
	}

	/* Each indirect level, whole past the end or cut by it. */
	base = UFS_NDADDR;
	for (level = 0; level < UFS_NIADDR; level++) {
		span = indirect_span(&ms->super, level + 1U);
		node = indirect[level];
		if (node != 0 && base >= keep) {
			*present = 1;
			return 0;
		}

		/* The level the end cuts: walks the path down to the end. */
		if (node != 0 && base + span > keep) {
			offset = keep - base;
			for (depth = level + 1U;; depth--) {
				error = read_block(mountp, node, block);
				if (error != 0)
					return error;
				child_span = indirect_span(&ms->super, depth - 1U);
				index = (uint32_t)(offset / child_span);
				within = offset % child_span != 0;

				/* Every entry after the one the end falls in names blocks past it. */
				for (n = index + within; n < ms->super.nindir; n++) {
					entry = ufs_get64(block, (size_t)n * 8U, ms->super.swapped);
					if (entry != 0) {
						*present = 1;
						return 0;
					}
				}

				/* An end on an entry's edge leaves nothing below that entry past it. */
				if (!within)
					break;
				node = ufs_get64(block, (size_t)index * 8U, ms->super.swapped);
				if (node == 0)
					break;
				offset %= child_span;
			}
		}
		base += span;
	}

	/* Succeeded: *present says whether anything lies past the end. */
	return 0;
}

/* Changes the size of a file. */
static int
ufs_truncate(
	struct inode *inode,
	off_t size)
{
	struct ufs_truncate_run run;
	int error;

	/* Truncates a step at a time, waiting a while for memory. */
	kern_memset(&run, 0, sizeof(run));
	error = ufs_truncate_driver(inode, size, &run);

	/* Once the new size is recorded the file has it, whatever else failed. */
	if (error != 0 && !run.settled)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Clears a block's bytes from keep on beneath the buffer cache, for a file
 * whose data the page cache writes itself: the cache's lines over the
 * block are written, dropped and held until the end (buf_direct_begin()),
 * the range from the page keep falls in to the block's end is read from the
 * disk, cleared (from keep on, and in the pages of map, counted from that
 * page, which no write reached yet) and written back when it has to read
 * otherwise.  The caller resized the file's pages first, so that no page
 * from the new end on is cached.  *done is 0, with nothing written, when a
 * journal pins a line of the block; the buffer cache's way then clears it.
 */
static int
truncate_tail_direct(
	struct mount *mountp,
	uint64_t fragment,
	uint8_t *block,
	uint32_t keep,
	uint32_t map,
	int *done)
{
	const struct ufs_super *super;
	struct buf_direct direct;
	uint64_t sector;
	uint64_t disk_block;
	uint32_t disk_blocks;
	uint32_t start;
	int write;
	int error;

	/* The block's sectors, and the page the new end falls in. */
	*done = 0;
	super = &state(mountp)->super;
	sector = fragment << super->fsbtodb;
	start = truncate_tail_start(super->bsize, keep);

	/* Holds the cache's lines over the block, written and dropped, until it is written. */
	ufs_sector_blocks(mountp->m_disk, sector, super->bsize / UFS_SECTOR_SIZE, &disk_block, &disk_blocks);
	error = buf_direct_begin(mountp->m_disk, disk_block, disk_blocks, &direct);
	if (error == EBUSY)
		return 0;
	if (error != 0)
		return error;

	/* Reads the range, whose bytes before the new end survive. */
	io_stats_record(IO_UFS_CONTENT_READ, super->bsize - start);
	error = disk_sector_transfer(mountp->m_disk, sector + start / UFS_SECTOR_SIZE,
	    (super->bsize - start) / UFS_SECTOR_SIZE, block + start, 0, 1, NULL);
	write = 0;
	if (error == 0)
		write = truncate_tail_zero(block, super->bsize, start, keep, map);

	/* Writes the range back cleared. */
	if (write) {
		io_stats_record(IO_UFS_CONTENT_WRITE, super->bsize - start);
		error = ufs_write_beneath(mountp->m_disk, sector + start / UFS_SECTOR_SIZE,
		    (super->bsize - start) / UFS_SECTOR_SIZE, block + start);
	}
	buf_direct_end(&direct);
	if (error != 0)
		return error;

	/* Succeeded: the block's tail reads as zeroes on the disk. */
	*done = 1;
	return 0;
}

/*
 * Renders the file-type field of a stored mode as an inode type.
 *
 * A field this kernel does not define reads as no type at all, which is what
 * makes a corrupt inode refuse to be used rather than be taken for a file.
 */
static enum inode_type
mode_type(
	uint16_t mode)
{
	/*
	 * The type is the top bits of the mode, in the format's own encoding.
	 */
	switch (mode & UFS_IFMT) {
	case UFS_IFREG:
		return INODE_REG;
	case UFS_IFDIR:
		return INODE_DIR;
	case UFS_IFLNK:
		return INODE_SYMLINK;
	case UFS_IFCHR:
		return INODE_CHAR;
	case UFS_IFBLK:
		return INODE_BLOCK;
	case UFS_IFIFO:
		return INODE_FIFO;
	case UFS_IFSOCK:
		return INODE_SOCKET;
	default:
		return INODE_NONE;
	}
}

/* Rejects disk values that the active VFS ABI cannot represent. */
static int
inode_size_values(
	const uint8_t *raw,
	const struct ufs_super *super,
	uint64_t *size,
	uint64_t *blocks)
{
	uint64_t disk_size;
	uint64_t disk_blocks;

	disk_size = ufs_get64(raw, UFS_DI_SIZE, super->swapped);
	disk_blocks = ufs_get64(raw, UFS_DI_BLOCKS, super->swapped);

	/* Refuses a size no file on this volume could have. */
	if (disk_size >
	    (sizeof(off_t) == 8 ? (uint64_t)INT64_MAX : (uint64_t)INT32_MAX)) {
		/* Failed. */
		return EFBIG;
	}

	/* Refuses a block count no file on this volume could have. */
	if (disk_blocks >
	    (sizeof(blkcnt_t) == 8 ? (uint64_t)INT64_MAX
	     : (uint64_t)INT32_MAX)) {
		/* Failed. */
		return EOVERFLOW;
	}
	*size = disk_size;
	*blocks = disk_blocks;
	/* Succeeded. */
	return 0;
}

/*
 * Decodes one private identity, keeping namespace and recovery admission
 * distinct.
 */
static int
decode_inode_raw(
	struct inode *inode,
	const uint8_t *raw,
	uint32_t number,
	int orphan)
{
	int needed;
	const struct ufs_super *s = &state(inode->i_mount)->super;
	struct ufs_inode_info *ui;
	uint64_t disk_size;
	uint64_t disk_blocks;
	enum inode_type type;
	uint16_t mode;
	unsigned n;
	int valid;
	int error;

	/*
	 * Validates the disk representation before populating the private
	 * inode.
	 */

	/* Renders the stored mode as the type and permissions of the inode. */
	mode = ufs_get16(raw, UFS_DI_MODE, s->swapped);
	type = mode_type(mode);

	/* A mode this driver has no file kind for cannot be represented. */
	if (type == INODE_NONE)
		return EOPNOTSUPP;

	/* Reads the size and block count, refusing values that disagree. */
	error = inode_size_values(raw, s, &disk_size, &disk_blocks);
	if (error != 0)
		return error;
	ui = info(inode);

	/* The kind of file, its permissions, and the number it was read as. */
	inode->i_type = type;
	inode_set_number(inode, number);
	inode->i_mode = mode;

	/* How many names in the file system point at this inode. */
	inode->i_linkcount = ufs_get16(raw, UFS_DI_NLINK, s->swapped);

	/* The length of the file, already checked against the block count. */
	inode->i_size = (off_t)disk_size;

	/* The two identities the file is accounted against. */
	inode->i_uid = ufs_get32(raw, UFS_DI_UID, s->swapped);
	inode->i_gid = ufs_get32(raw, UFS_DI_GID, s->swapped);

	/* When the contents were last read, in seconds and nanoseconds. */
	inode->i_atime.tv_sec = (time_t)ufs_get64(raw, UFS_DI_ATIME, s->swapped);
	inode->i_atime.tv_nsec = ufs_get32(raw, UFS_DI_ATIMENSEC, s->swapped);

	/* When they were last written. */
	inode->i_mtime.tv_sec = (time_t)ufs_get64(raw, UFS_DI_MTIME, s->swapped);
	inode->i_mtime.tv_nsec = ufs_get32(raw, UFS_DI_MTIMENSEC, s->swapped);

	/* And when the inode itself last changed. */
	inode->i_ctime.tv_sec = (time_t)ufs_get64(raw, UFS_DI_CTIME, s->swapped);
	inode->i_ctime.tv_nsec = ufs_get32(raw, UFS_DI_CTIMENSEC, s->swapped);

	/* Notes the times read, for ufs_touched(). */
	ui->disk_mtime = inode->i_mtime.tv_sec;
	ui->disk_ctime = inode->i_ctime.tv_sec;

	/* How many bytes of extended attributes the inode carries. */
	ui->extattr_size = ufs_get32(raw, UFS_DI_EXTSIZE, s->swapped);

	/* And the blocks those attributes live in. */
	for (n = 0; n < UFS_NXADDR; n++) {
		ui->extattr[n] =
			ufs_get64(raw, UFS_DI_EXTB + n * 8U, s->swapped);
	}

	/* A device inode keeps its number where the first block would be. */
	if (inode->i_type == INODE_CHAR || inode->i_type == INODE_BLOCK) {
		inode->i_rdev =
			(dev_t)ufs_get64(raw, UFS_DI_DB, s->swapped);
	} else if (inode->i_type == INODE_SYMLINK &&
		   (uint64_t)inode->i_size <= s->maxsymlinklen &&
		   inode->i_size <= 120) {
		kern_memcpy(ui->shortlink, raw + UFS_DI_DB, sizeof(ui->shortlink));
	} else {
		/* Reads the direct block pointers. */
		for (n = 0; n < UFS_NDADDR; n++) {
			ui->direct[n] = ufs_get64(raw, UFS_DI_DB + n * 8U,
						  s->swapped);
		}

		/* Reads the indirect block pointers. */
		for (n = 0; n < UFS_NIADDR; n++) {
			ui->indirect[n] = ufs_get64(raw, UFS_DI_IB + n * 8U,
						    s->swapped);
		}
	}

	ui->disk_flags = ufs_get32(raw, UFS_DI_FLAGS, s->swapped);
	ui->blocks = disk_blocks;
	ui->generation = ufs_get32(raw, UFS_DI_GEN, s->swapped);

	/* An orphan is on the list precisely because nothing links to it. */
	if (orphan && inode->i_linkcount != 0) {
		/* Failed. */
		return EIO;
	}

	/* A live inode is reachable, so at least one name must point at it. */
	if (!orphan && inode->i_linkcount == 0) {
		/* Failed. */
		return EIO;
	}

	/* A negative size is not a length this file system can store. */
	if (inode->i_size < 0)
		return EIO;	/* Failed. */

	/* Nor one longer than the volume geometry could ever address. */
	if ((uint64_t)inode->i_size > s->maxfilesize)
		return EIO;	/* Failed. */

	/* The attributes cannot span more blocks than an inode has pointers. */
	if (ui->extattr_size > UFS_NXADDR * s->bsize)
		return EIO;	/* Failed. */

	/* A time whose nanoseconds overflow into seconds was never written. */
	if (inode->i_atime.tv_nsec >= 1000000000L)
		return EIO;	/* Failed. */

	if (inode->i_mtime.tv_nsec >= 1000000000L)
		return EIO;	/* Failed. */

	if (inode->i_ctime.tv_nsec >= 1000000000L)
		return EIO;	/* Failed. */

	/* A live directory holds at least the block that names dot. */
	if (inode->i_type == INODE_DIR && !orphan &&
	    (uint64_t)inode->i_size < UFS_DIRBLKSIZ)
		return EIO;	/* Failed. */

	/* And every directory is a whole number of record blocks long. */
	if (inode->i_type == INODE_DIR &&
	    (uint64_t)inode->i_size % UFS_DIRBLKSIZ != 0)
		return EIO;	/* Failed. */

	/* Refuses an attribute pointer that disagrees with the length. */
	for (n = 0; n < UFS_NXADDR; n++) {
		/*
		 * A pointer is needed exactly for the blocks the length covers.
		 */
		needed = ui->extattr_size > n * s->bsize;

		/* A block the length covers must have a pointer to it. */
		if (needed && ui->extattr[n] == 0) {
			/* Failed. */
			return EIO;
		}

		/* And a block it does not cover must have none. */
		if (!needed && ui->extattr[n] != 0) {
			/* Failed. */
			return EIO;
		}

		/* Asks whether the pointer names a block of this volume. */
		valid = 1;
		if (needed)
			valid = valid_inode_fragment(s, ui->extattr[n]);

		/* A pointer outside the data area means corruption. */
		if (!valid) {
			/* Failed. */
			return EIO;
		}
	}

	/* A short symbolic link keeps its target where the blocks would be. */
	if (!(inode->i_type == INODE_SYMLINK &&
	      (uint64_t)inode->i_size <= s->maxsymlinklen &&
	      inode->i_size <= 120)) {
		/*
		 * Refuses a direct pointer that names no block of this volume.
		 */
		for (n = 0; n < UFS_NDADDR; n++) {
			/*
			 * Asks whether the pointer names a block of this
			 * volume.
			 */
			valid = valid_inode_fragment(s, ui->direct[n]);

			/* A pointer outside the data area means corruption. */
			if (!valid) {
				return EIO;
			}
		}

		/*
		 * Refuses an indirect pointer that names no block of this
		 * volume.
		 */
		for (n = 0; n < UFS_NIADDR; n++) {
			/*
			 * Asks whether the pointer names a block of this
			 * volume.
			 */
			valid = valid_inode_fragment(s, ui->indirect[n]);

			/* A pointer outside the data area means corruption. */
			if (!valid) {
				return EIO;
			}
		}
	}

	inode->i_op = &ufs_inode_ops;

	/* Which file operations apply follows from the kind of file it is. */
	switch (inode->i_type) {
	case INODE_DIR:
		inode->i_fop = &ufs_directory_ops;
		break;
	case INODE_REG:
		inode->i_fop = &ufs_regular_ops;
		break;
	case INODE_FIFO:
		inode->i_fop = &fifo_file_ops;
		break;
	default:
		/* A device or socket is served by the node it names. */
		inode->i_fop = NULL;
		break;
	}

	/* An inode read from the disk may have anything past its end (past_end_settle()). */
	past_end_set(inode, 1, 1);

	/* Returns a validated identity without adding it to the inode cache. */
	return 0;
}

/* Reads one inode off the volume, with the mount lock held. */
static int
load_inode_locked(
	struct mount *mountp,
	uint32_t number,
	struct inode **result)
{
	const struct ufs_super *s = &state(mountp)->super;
	struct inode *inode;
	uint8_t *block;
	uint8_t *raw;
	uint32_t cg;
	uint32_t index;
	uint64_t fragment;
	uint64_t disk_size;
	uint64_t disk_blocks;
	enum inode_type type;
	uint16_t mode;
	int cached;
	int error;

	/* Refuses a number outside the range this volume defines. */
	if (number < UFS_ROOT_INO || number >= s->ncg * s->ipg)
		return EIO;

	/* Asks the inode cache whether this number is already in core. */
	cached = inode_get(mountp, number, result);

	/* Succeeded: an inode already in core is handed back as it is. */
	if (cached == 0)
		return 0;

	cg = number / s->ipg;
	index = number % s->ipg;
	fragment = cgstart(s, cg) + s->iblkno + (index / s->inopb) * s->frag;

	/* Takes the staging the inode block is read into. */
	block = kern_malloc(s->bsize);
	if (block == NULL)
		return ENOMEM;

	/* Reads the block the inode lives in. */
	error = read_block(mountp, fragment, block);
	if (error != 0) {
		kern_free(block);

		/* Failed. */
		return error;
	}

	raw = block + (index % s->inopb) * UFS_DINODE_SIZE;

	/* Refuses an inode whose type field this kernel does not define. */
	mode = ufs_get16(raw, UFS_DI_MODE, s->swapped);
	type = mode_type(mode);
	if (type == INODE_NONE) {
		kern_free(block);

		/* Failed. */
		return EOPNOTSUPP;
	}

	/* Reads the size and block count, refusing values that disagree. */
	error = inode_size_values(raw, s, &disk_size, &disk_blocks);
	if (error != 0) {
		kern_free(block);

		/* Failed. */
		return error;
	}

	/* Takes the in-core inode the file will be described by. */
	error = inode_alloc(mountp, &inode);
	if (error != 0) {
		kern_free(block);

		/* Failed. */
		return error;
	}

	/* Fills it from the raw inode just read. */
	error = decode_inode_raw(inode, raw, number, 0);
	if (error != 0) {
		inode->i_flags |= INODE_DEAD;
		inode_release(inode);
		kern_free(block);

		/* Failed. */
		return error;
	}

	kern_free(block);

	/* Content it lost while it was out of memory is the file's to tell. */
	lost_file_tell(inode);

	*result = inode;
	/* Succeeded. */
	return 0;
}

/*
 * Creation already holds this gate. Miss, allocation and initialization must
 * form one admission so aliases cannot publish duplicate in-core objects.
 */
static int
load_inode(
	struct mount *mountp,
	uint32_t number,
	struct inode **result)
{
	struct ufs_mount_state *ms;
	int owned;
	int error;

	/* A caller that holds the namespace alone loads with no other loader about. */
	ms = state(mountp);
	owned = mutex_owned(&ms->namespace_lock);
	if (owned) {
		error = load_inode_locked(mountp, number, result);
	} else {
		/* Any other caller shares the namespace and is admitted as the one loader. */
		namespace_share(ms);
		error = load_inode_admitted(mountp, number, result);
		namespace_unshare(ms);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the directory record that follows a cursor.  With a window, the
 * directory blocks it reads are kept there for the next record.
 */
static int
next_dirent(
	struct inode *directory,
	off_t *cursor,
	uint32_t *number,
	uint8_t *type,
	char name[NAME_MAX + 1U],
	struct file_readdir_window *window)
{
	uint16_t reclen;
	uint8_t namelen;
	ssize_t count;
	size_t wanted;
	struct ufs_mount_state *ms;
	uint8_t local[8U + NAME_MAX];
	const uint8_t *record;
	int error;

	ms = state(directory->i_mount);
	error = 0;

	/*
	 * Refuses namespace bytes after unresolved journal I/O invalidated
	 * cache state.
	 */
	if (ms->journal_enabled) {
		mutex_lock(&ms->journal_lock);

		/*
		 * A poisoned journal can no longer be trusted to serve a read.
		 */
		if (ms->journal.poisoned)
			error = EIO;
		mutex_unlock(&ms->journal_lock);
	}

	if (error != 0)
		return error;

	/* Walks the entries of the directory from the cursor. */
	while (*cursor < directory->i_size) {
		/*
		 * A record header that would straddle a block means it is
		 * corrupt.
		 */
		if ((uint64_t)*cursor % UFS_DIRBLKSIZ > UFS_DIRBLKSIZ - 8U)
			return EIO;

		/*
		 * Reads the record header and as much of a name as the rest
		 * of the directory block can hold, in one read.
		 */
		wanted = UFS_DIRBLKSIZ - (size_t)((uint64_t)*cursor % UFS_DIRBLKSIZ);
		if (wanted > sizeof(local))
			wanted = sizeof(local);
		count = dirent_bytes(directory, *cursor, wanted, window, local, &record);
		if (count < 8)
			return EIO;
		*number = ufs_get32(record, 0, ms->super.swapped);
		reclen = ufs_get16(record, 4, ms->super.swapped);
		*type = record[6];

		/* The name length the header declares. */
		namelen = record[7];

		/* A record shorter than its own header cannot be one. */
		if (reclen < 8U)
			return EIO;	/* Failed. */

		/* Every record length is a multiple of four bytes. */
		if ((reclen & 3U) != 0)
			return EIO;	/* Failed. */

		/* The name it declares has to fit inside it. */
		if (8U + namelen > reclen)
			return EIO;	/* Failed. */

		/* A record may not straddle two directory blocks. */
		if ((uint64_t)*cursor % UFS_DIRBLKSIZ + reclen > UFS_DIRBLKSIZ)
			return EIO;	/* Failed. */

		/* Nor run past the end of the directory itself. */
		if ((uint64_t)reclen >
		    (uint64_t)directory->i_size - (uint64_t)*cursor)
			return EIO;	/* Failed. */

		/* A name the record promised must be there in full. */
		if ((size_t)count < 8U + namelen)
			return EIO;	/* Failed. */

		/* Takes the name that follows the header. */
		kern_memcpy(name, record + 8, namelen);
		name[namelen] = '\0';
		*cursor += reclen;

		/* Stops at the first record that names an inode. */
		if (*number != 0)
			return 0;
	}

	/* Failed. */
	return ENOENT;
}

/*
 * Finds the bytes of a directory from a cursor on: in the window when it
 * holds them, else read into the window (or into local without one).
 * Reports how many of the wanted bytes there are, or -errno.
 */
static ssize_t
dirent_bytes(
	struct inode *directory,
	off_t cursor,
	size_t wanted,
	struct file_readdir_window *window,
	uint8_t *local,
	const uint8_t **bytes)
{
	off_t start;
	size_t within;
	ssize_t count;

	/* Without a window, the bytes are read for this record alone. */
	if (window == NULL) {
		*bytes = local;
		count = pread_inode(directory, local, wanted, cursor);
		return count;
	}

	/*
	 * Reads the window of whole directory blocks the cursor falls in
	 * unless the window already holds it.
	 */
	start = cursor - (off_t)((uint64_t)cursor % FILE_READDIR_WINDOW_BYTES);
	within = (size_t)(cursor - start);
	if (window->fw_length == 0 || window->fw_offset != start ||
	    within >= window->fw_length) {
		window->fw_length = 0;
		count = pread_inode(directory, window->fw_bytes,
				    sizeof(window->fw_bytes), start);
		if (count < 0)
			return count;
		window->fw_offset = start;
		window->fw_length = (size_t)count;
		if (within >= window->fw_length)
			return 0;
	}

	/* Hands out what the window holds from the cursor on. */
	*bytes = window->fw_bytes + within;
	count = (ssize_t)(window->fw_length - within);
	if ((size_t)count > wanted)
		count = (ssize_t)wanted;
	return count;
}

/* Reports the smallest record that could hold a name that long. */
static uint16_t
dir_minimum(
	uint8_t length)
{
	/* A record is the header, the name, and padding to four bytes. */
	return (uint16_t)((8U + length + 3U) & ~3U);
}

/* Renders a file kind as the type byte a record stores. */
static uint8_t
dir_type(
	enum inode_type type)
{
	uint8_t encoded;

	/* The type field of a directory record has its own encoding. */
	switch (type) {
	case INODE_FIFO:
		encoded = 1U;
		break;
	case INODE_DIR:
		encoded = 4U;
		break;
	case INODE_REG:
		encoded = 8U;
		break;
	case INODE_SYMLINK:
		encoded = 10U;
		break;
	case INODE_SOCKET:
		encoded = 12U;
		break;
	default:
		/* A kind the record encoding has no number for. */
		encoded = 0U;
		break;
	}

	/* The encoded type. */
	return encoded;
}

/* Puts a directory block back the way a failed change found it. */
static int
restore_directory_block(
	struct inode *directory,
	uint64_t fragment,
	const uint8_t *original,
	int original_error)
{
	int rollback;

	rollback = write_block(directory->i_mount, fragment, original);

	/* A failed restore leaves the volume unwritable. */
	if (rollback != 0) {
		stop_writing(directory->i_mount, "a directory block could not be restored", rollback);

		/* Failed. */
		return rollback;
	}

	/* Reports the failure that made the restore necessary. */
	return original_error;
}

/*
 * Checks that a directory's recorded size is one it can be edited at.
 *
 * A directory grows by whole record chunks, through its direct blocks and
 * then, as any file does, through its indirect blocks (4.4BSD's
 * ufs_direnter grows it with UFS_BALLOC): its size is bounded by the
 * largest file and by the blocks a 32-bit block index counts.
 */
static int
dir_check_size(
	struct inode *directory)
{
	struct ufs_mount_state *ms;
	uint64_t limit;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);
	limit = (uint64_t)UINT32_MAX * ms->super.bsize;
	if (ms->super.maxfilesize < limit)
		limit = ms->super.maxfilesize;

	/* Refuses a size no run of whole record chunks could have. */
	if (directory->i_size < 0)
		return EIO;
	if ((uint64_t)directory->i_size % UFS_DIRBLKSIZ != 0)
		return EIO;

	/* Refuses a directory larger than any file of the volume. */
	if ((uint64_t)directory->i_size > limit)
		return EIO;

	/* The size is one the directory can be edited at. */
	return 0;
}

/* Reports how many blocks a directory's recorded size covers. */
static uint32_t
dir_block_count(
	struct inode *directory)
{
	struct ufs_mount_state *ms;
	uint64_t size;

	/* Rounds the size up to whole blocks. */
	ms = state(directory->i_mount);
	size = (uint64_t)directory->i_size;

	/* Reports the whole blocks the size reaches into. */
	return (uint32_t)((size + ms->super.bsize - 1U) / ms->super.bsize);
}

/*
 * Finds the fragment holding one block of a directory, through its direct
 * or its indirect blocks; 0 names a block that is not there.
 */
static int
dir_block_fragment(
	struct inode *directory,
	uint32_t index,
	uint64_t *fragment)
{
	int error;

	/* Maps the block as any file's. */
	error = bmap(directory, index, fragment);
	if (error != 0)
		return error;

	/* Succeeded: the fragment, or 0 for a hole. */
	return 0;
}

/*
 * Adds a block past the direct blocks to a directory, empty and past its
 * size, as the next block it grows into: the indirect blocks that reach it
 * are taken and published first (bmap_ensure), then the block is written
 * empty.  A later name goes into it; a name that fails to go in leaves it
 * there for the next one, as a direct block added in a group of its own
 * is left.  With the batched journal the writes go into the running
 * operation; without it each allocation is made reachable before it is
 * used.  The caller holds the directory's lock.
 */
static int
dir_grow_mapped(
	struct inode *directory,
	uint32_t index,
	uint64_t *fragment)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint64_t blocks_before;
	int persisted;
	int error;

	/* Only a block the indirect blocks name is added here. */
	ms = state(directory->i_mount);
	if (index < UFS_NDADDR)
		return EINVAL;
	blocks_before = info(directory)->blocks;

	/* Takes the staging the empty block is written from; the namespace lock is held. */
	block = scratch_take(ms, UFS_STAGE_GROW, 1);

	/* Takes the block and the indirect blocks that reach it. */
	error = bmap_ensure(directory, index, fragment);

	/* Writes the block empty, so that no old contents lie past the size. */
	if (error == 0) {
		kern_memset(block, 0, ms->super.bsize);
		error = write_block(directory->i_mount, *fragment, block);
	}

	/*
	 * Publishes the directory's count of blocks, also when a deeper step
	 * failed after the indirect blocks above it were taken.
	 */
	if (error == 0 || info(directory)->blocks != blocks_before) {
		persisted = persist_inode(directory);
		if (error == 0)
			error = persisted;
	}
	scratch_give(ms, UFS_STAGE_GROW);

	/* Reports why the block could not be added. */
	if (error != 0)
		return error;

	/* Succeeded: the empty block is the directory's. */
	return 0;
}

/* Reports how many bytes of one directory block hold records. */
static uint32_t
dir_block_length(
	struct inode *directory,
	uint32_t index)
{
	struct ufs_mount_state *ms;
	uint64_t start;
	uint64_t remaining;

	/* Measures what is left of the directory from the block's start. */
	ms = state(directory->i_mount);
	start = (uint64_t)index * ms->super.bsize;
	remaining = (uint64_t)directory->i_size - start;

	/* A block before the last is full. */
	if (remaining > ms->super.bsize)
		return ms->super.bsize;

	/* The last block holds what remains. */
	return (uint32_t)remaining;
}

/*
 * Checks the record at one position of a directory block.
 *
 * The record must fit its header and name, keep to a multiple of four bytes,
 * stay within its record chunk and end before the block's records do.
 */
static int
dir_check_record(
	const struct ufs_mount_state *ms,
	const uint8_t *block,
	uint32_t length,
	uint32_t pos)
{
	uint16_t reclen;
	uint8_t nlen;

	/* A header that would straddle a chunk or the end is corrupt. */
	if (length - pos < 8U)
		return EIO;
	if (pos % UFS_DIRBLKSIZ > UFS_DIRBLKSIZ - 8U)
		return EIO;

	/* The record length and the name length the header declares. */
	reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
	nlen = block[pos + 7U];

	/* A record shorter than its own header cannot be one. */
	if (reclen < 8U)
		return EIO;

	/* Every record length is a multiple of four bytes. */
	if ((reclen & 3U) != 0)
		return EIO;

	/* A record may not straddle two record chunks. */
	if (pos % UFS_DIRBLKSIZ + reclen > UFS_DIRBLKSIZ)
		return EIO;

	/* Nor run past the records of the block. */
	if (reclen > length - pos)
		return EIO;

	/* And the name it declares has to fit inside it. */
	if (8U + nlen > reclen)
		return EIO;

	/* The record is well formed. */
	return 0;
}

/* Looks through one directory block for the record of a name. */
static int
dir_find_in_block(
	const struct ufs_mount_state *ms,
	const uint8_t *block,
	uint32_t length,
	const struct componentname *name,
	uint32_t *offset,
	uint32_t *previous,
	uint32_t *number)
{
	uint32_t ino;
	uint32_t pos;
	uint32_t prev;
	uint16_t reclen;
	uint8_t nlen;
	int difference;
	int error;

	/* Starts the walk at the first record, with nothing before it. */
	pos = 0;
	prev = UINT32_MAX;

	/* Walks the records of the block looking for the name. */
	while (pos < length) {
		/* Refuses a record that is not well formed. */
		error = dir_check_record(ms, block, length, pos);
		if (error != 0)
			return error;

		/* The inode number, the record length and the name length. */
		ino = ufs_get32(block, pos, ms->super.swapped);
		reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
		nlen = block[pos + 7U];

		/* Compares the record name only when it could possibly match. */
		difference = 1;
		if (ino != 0 && nlen == name->cn_namelen)
			difference = kern_memcmp(block + pos + 8U, name->cn_nameptr, nlen);

		/* The record matches on its inode number and its name together. */
		if (difference == 0) {
			*offset = pos;
			*previous = prev;
			*number = ino;

			/* Succeeded. */
			return 0;
		}

		/* Moves on to the next record. */
		prev = pos;
		pos += reclen;
	}

	/* The name is not in this block. */
	return ENOENT;
}

/*
 * Looks through the blocks of a directory for the record of one name.
 *
 * The block holding the record is left in the buffer; its index among the
 * directory's blocks is reported with the record's offset inside it and the
 * offset of the record before it in the same block.
 */
static int
dir_find_record(
	struct inode *directory,
	const struct componentname *name,
	uint8_t *block,
	uint32_t *index,
	uint32_t *offset,
	uint32_t *previous,
	uint32_t *number)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint64_t fragment;
	uint32_t count;
	uint32_t current;
	uint32_t length;
	int error;

	/* Takes the mount state and the private inode. */
	ms = state(directory->i_mount);
	ui = info(directory);

	/* Refuses a directory whose size or first block is not usable. */
	error = dir_check_size(directory);
	if (error != 0)
		return error;
	if (ui->direct[0] == 0)
		return EIO;

	/* Searches the blocks in order. */
	count = dir_block_count(directory);
	for (current = 0; current < count; current++) {
		/* A block inside the size must have been allocated. */
		error = dir_block_fragment(directory, current, &fragment);
		if (error != 0)
			return error;
		if (fragment == 0)
			return EIO;

		/* Reads the block. */
		error = read_block(directory->i_mount, fragment, block);
		if (error != 0)
			return error;

		/* Looks for the name among the block's records. */
		length = dir_block_length(directory, current);
		error = dir_find_in_block(ms, block, length, name, offset, previous, number);
		if (error == 0) {
			*index = current;

			/* Succeeded. */
			return 0;
		}

		/* Anything but a miss ends the search. */
		if (error != ENOENT)
			return error;
	}

	/* No block holds the name. */
	return ENOENT;
}

/*
 * Looks through one directory block for a record with room after its own
 * name for a new record of a given size.
 */
static int
dir_find_slack(
	const struct ufs_mount_state *ms,
	const uint8_t *block,
	uint32_t length,
	uint16_t need,
	uint32_t *offset)
{
	uint32_t pos;
	uint16_t reclen;
	uint16_t minimum;
	uint8_t nlen;
	int error;

	/* Walks the records of the block looking for room. */
	pos = 0;
	while (pos < length) {
		/* Refuses a record that is not well formed. */
		error = dir_check_record(ms, block, length, pos);
		if (error != 0)
			return error;

		/* Measures what the record needs and what it has. */
		reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
		nlen = block[pos + 7U];
		minimum = dir_minimum(nlen);

		/* A record with enough slack after its name can be split. */
		if (reclen - minimum >= need) {
			*offset = pos;

			/* Succeeded. */
			return 0;
		}

		/* Moves on to the next record. */
		pos += reclen;
	}

	/* The block has no room for the record. */
	return ENOENT;
}

/* Writes one record into a directory block at an offset. */
static void
dir_put_record(
	const struct ufs_mount_state *ms,
	uint8_t *block,
	uint32_t at,
	uint32_t number,
	uint16_t reclen,
	uint8_t type,
	const struct componentname *name)
{
	/* The header, then the name. */
	ufs_put32(block, at, number, ms->super.swapped);
	ufs_put16(block, at + 4U, reclen, ms->super.swapped);
	block[at + 6U] = type;
	block[at + 7U] = (uint8_t)name->cn_namelen;
	kern_memcpy(block + at + 8U, name->cn_nameptr, name->cn_namelen);
}

/*
 * Adds one name to a directory.
 *
 * The name goes into the first record with room after it, in any block.
 * With no such record, a new record chunk is added after the last one, in
 * the last block when it has room, or else in a new block: a direct block
 * (under the tail journal in a group of its own), or one past them reached
 * through the indirect blocks (dir_grow_mapped).
 */
static int
dir_add(
	struct inode *directory,
	const struct componentname *name,
	uint32_t number,
	uint8_t type)
{
	struct ufs_mount_state *ms;
	struct dir_addition change;
	uint8_t *block;
	uint8_t *original;
	uint32_t pos;
	int error;

	/* A name of nothing, or one longer than a record can hold. */
	if (name->cn_namelen == 0 || name->cn_namelen > 255U)
		return EINVAL;

	/* Rejects a component that holds a byte no name may contain. */
	for (pos = 0; pos < name->cn_namelen; pos++) {
		/* A separator is the one byte a component may not hold. */
		if (name->cn_nameptr[pos] == '/')
			return EINVAL;
	}

	/* Takes the staging the directory block is edited in; the namespace lock is held. */
	ms = state(directory->i_mount);
	block = scratch_take(ms, UFS_STAGE_DIRECTORY, 1);
	original = scratch_take(ms, UFS_STAGE_ORIGINAL, 0);

	/* Places the record and publishes it, or undoes it, under the lock. */
	mutex_lock(&directory->i_lock);

	/* Notes the directory as it is, then places and publishes the record. */
	kern_memset(&change, 0, sizeof(change));
	change.old_size = directory->i_size;
	change.old_blocks = info(directory)->blocks;
	error = dir_check_size(directory);
	if (error == 0)
		error = dir_add_place(directory, name, number, type, block, original, &change);
	error = dir_add_finish(directory, &change, original, error);

	/* The directory's records, size and blocks are settled. */
	mutex_unlock(&directory->i_lock);

	/* Gives the staging back. */
	scratch_give(ms, UFS_STAGE_ORIGINAL);
	scratch_give(ms, UFS_STAGE_DIRECTORY);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Places a new record in a directory and writes the block it goes into.
 *
 * What it changes is noted in the addition, so that a failure of the write
 * or of the inode's publication can be undone.
 */
static int
dir_add_place(
	struct inode *directory,
	const struct componentname *name,
	uint32_t number,
	uint8_t type,
	uint8_t *block,
	uint8_t *original,
	struct dir_addition *change)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint32_t count;
	uint32_t current;
	uint32_t length;
	uint32_t pos;
	uint32_t at;
	uint16_t need;
	uint16_t reclen;
	uint16_t minimum;
	int found;
	int handled;
	int error;

	/* Takes the mount state, the private inode, and the room needed. */
	ms = state(directory->i_mount);
	ui = info(directory);
	need = dir_minimum((uint8_t)name->cn_namelen);
	found = 0;
	pos = 0;

	/* Looks for a record with room after it, block by block. */
	count = dir_block_count(directory);
	for (current = 0; current < count; current++) {
		/* A block inside the size must have been allocated. */
		error = dir_block_fragment(directory, current, &change->fragment);
		if (error != 0)
			return error;
		if (change->fragment == 0)
			return EIO;

		/* Reads the block. */
		error = read_block(directory->i_mount, change->fragment, block);
		if (error != 0)
			return error;

		/* Looks for room among the block's records. */
		length = dir_block_length(directory, current);
		error = dir_find_slack(ms, block, length, need, &pos);
		if (error == 0) {
			found = 1;
			change->edited = current;
			break;
		}

		/* Anything but a block without room ends the search. */
		if (error != ENOENT)
			return error;
	}

	/* Splits the record that has room, giving the new name its slack. */
	if (found) {
		kern_memcpy(original, block, ms->super.bsize);
		if (change->edited < UFS_NDADDR)
			change->old_direct = ui->direct[change->edited];
		reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
		minimum = dir_minimum(block[pos + 7U]);
		at = pos + minimum;
		ufs_put16(block, pos + 4U, minimum, ms->super.swapped);
		dir_put_record(ms, block, at, number, reclen - minimum, type, name);
		change->written = 1;

		/* Reports how the write went. */
		return write_block(directory->i_mount, change->fragment, block);
	}

	/* A last block with room takes a new record chunk after its last. */
	if ((uint64_t)directory->i_size % ms->super.bsize != 0) {
		change->edited = count - 1U;
		if (change->edited < UFS_NDADDR)
			change->old_direct = ui->direct[change->edited];
		kern_memcpy(original, block, ms->super.bsize);
		pos = (uint32_t)((uint64_t)directory->i_size % ms->super.bsize);
		dir_put_record(ms, block, pos, number, UFS_DIRBLKSIZ, type, name);
		directory->i_size += UFS_DIRBLKSIZ;
		change->written = 1;

		/* Reports how the write went. */
		return write_block(directory->i_mount, change->fragment, block);
	}

	/* Otherwise the record chunk starts a new block. */
	change->edited = count;

	/*
	 * A block past the direct blocks is added first, empty and past the
	 * size, and kept if the name fails to go in; one kept from such a
	 * failure is used as it is.
	 */
	if (count >= UFS_NDADDR) {
		error = dir_block_fragment(directory, count, &change->fragment);
		if (error != 0)
			return error;
		if (change->fragment == 0) {
			error = dir_grow_mapped(directory, count, &change->fragment);
			if (error != 0)
				return error;
		}

		/* The added block is not undone with the name. */
		change->old_blocks = ui->blocks;

		/* Writes the block with the one record chunk the name starts. */
		change->fresh = 1;
		kern_memset(block, 0, ms->super.bsize);
		dir_put_record(ms, block, 0, number, UFS_DIRBLKSIZ, type, name);
		directory->i_size += UFS_DIRBLKSIZ;
		change->written = 1;

		/* Reports how the write went. */
		return write_block(directory->i_mount, change->fragment, block);
	}

	/* Notes the pointer the new block's slot holds now. */
	change->old_direct = ui->direct[count];

	/* The journal path may add the block itself, in a group of its own. */
	if (ui->direct[count] == 0) {
		error = directory_backing_group(directory, &handled);
		if (handled) {
			/* Reports why the block could not be added. */
			if (error != 0)
				return error;

			/* Keeps the committed empty block if the entry fails. */
			change->old_direct = ui->direct[count];
			change->old_blocks = ui->blocks;
		}
	}

	/* Takes a new block when there is none. */
	if (ui->direct[count] == 0) {
		error = allocate_block(directory->i_mount, directory->i_uid, directory->i_gid, &ui->direct[count]);
		if (error != 0)
			return error;

		/* Counts the block as the directory's. */
		change->allocated = ui->direct[count];
		ui->blocks += ms->super.bsize / UFS_SECTOR_SIZE;
	}

	/* Writes the block with the one record chunk the name starts. */
	change->fresh = 1;
	change->fragment = ui->direct[count];
	kern_memset(block, 0, ms->super.bsize);
	dir_put_record(ms, block, 0, number, UFS_DIRBLKSIZ, type, name);
	directory->i_size += UFS_DIRBLKSIZ;
	change->written = 1;

	/* Reports how the write went. */
	return write_block(directory->i_mount, change->fragment, block);
}

/*
 * Publishes a directory after a new record was placed, or undoes the
 * placement when it or the publication failed.
 *
 * Undoing puts back the block's records, then the inode's size and block,
 * and gives back a block taken for the record once the old size is on disk.
 * A volume that cannot be put back is left unwritable.
 */
static int
dir_add_finish(
	struct inode *directory,
	const struct dir_addition *change,
	const uint8_t *original,
	int error)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	int rollback;

	/* A placement that wrote nothing changed nothing. */
	if (!change->written)
		return error;

	/* Publishes the directory with its new size. */
	ms = state(directory->i_mount);
	ui = info(directory);
	if (error == 0)
		error = persist_inode(directory);
	if (error == 0)
		return 0;

	/* Puts the block's records back unless the block is new. */
	rollback = error;
	if (!change->fresh)
		rollback = restore_directory_block(directory, change->fragment, original, error);

	/* Puts the inode back and publishes it; a block past the direct ones stays. */
	directory->i_size = change->old_size;
	if (change->edited < UFS_NDADDR)
		ui->direct[change->edited] = change->old_direct;
	ui->blocks = change->old_blocks;
	error = persist_inode(directory);
	if (error == 0)
		error = order_barrier(directory->i_mount);
	if (error != 0) {
		stop_writing(directory->i_mount, "a directory addition could not be undone", error);

		/* Reports why the volume could not be put back. */
		return error;
	}

	/* Gives a new block back once the old size is published. */
	if (ms->writable && change->allocated != 0) {
		error = free_block(directory->i_mount, change->allocated, directory->i_uid, directory->i_gid);
		if (error != 0) {
			stop_writing(directory->i_mount, "the block of an undone directory addition could not be freed", error);

			/* Reports why the block could not be given back. */
			return error;
		}
	}

	/* Reports why the change was undone. */
	return rollback;
}

/* Takes one name out of a directory. */
static int
dir_remove(
	struct inode *directory,
	const struct componentname *name,
	uint32_t *number)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint8_t *original;
	uint64_t fragment;
	uint32_t index;
	uint32_t offset;
	uint32_t previous;
	uint16_t reclen;
	uint16_t prior;
	int error;

	/* Takes the staging the directory block is edited in; the namespace lock is held. */
	ms = state(directory->i_mount);
	block = scratch_take(ms, UFS_STAGE_DIRECTORY, 0);
	original = scratch_take(ms, UFS_STAGE_ORIGINAL, 0);

	/* Edits the record under the directory's lock. */
	mutex_lock(&directory->i_lock);

	/* Finds the record the name occupies, and the one before it. */
	error = dir_find_record(directory, name, block, &index, &offset, &previous, number);
	if (error == 0)
		error = dir_block_fragment(directory, index, &fragment);
	if (error == 0) {
		kern_memcpy(original, block, ms->super.bsize);
		reclen = ufs_get16(block, offset + 4U, ms->super.swapped);

		/* The preceding record in the same chunk absorbs the one removed. */
		if (previous != UINT32_MAX && previous / UFS_DIRBLKSIZ == offset / UFS_DIRBLKSIZ) {
			prior = ufs_get16(block, previous + 4U, ms->super.swapped);
			ufs_put16(block, previous + 4U, prior + reclen, ms->super.swapped);
		} else {
			ufs_put32(block, offset, 0, ms->super.swapped);
		}

		/* Writes the block back with the record gone. */
		error = write_block(directory->i_mount, fragment, block);
		if (error != 0)
			error = restore_directory_block(directory, fragment, original, error);
	}

	/* The block holds the edited record, or its old one again. */
	mutex_unlock(&directory->i_lock);

	/* Gives the staging back. */
	scratch_give(ms, UFS_STAGE_ORIGINAL);
	scratch_give(ms, UFS_STAGE_DIRECTORY);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Points one name at another inode. */
static int
dir_replace(
	struct inode *directory,
	const struct componentname *name,
	uint32_t number,
	uint8_t type,
	uint32_t *old_number,
	uint8_t *old_type)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint8_t *original;
	uint64_t fragment;
	uint32_t index;
	uint32_t offset;
	uint32_t previous;
	int error;

	/* Takes the staging the directory block is edited in; the namespace lock is held. */
	ms = state(directory->i_mount);
	block = scratch_take(ms, UFS_STAGE_DIRECTORY, 0);
	original = scratch_take(ms, UFS_STAGE_ORIGINAL, 0);

	/* Edits the record under the directory's lock. */
	mutex_lock(&directory->i_lock);

	/* Finds the record the name occupies. */
	error = dir_find_record(directory, name, block, &index, &offset, &previous, old_number);
	if (error == 0)
		error = dir_block_fragment(directory, index, &fragment);
	if (error == 0) {
		kern_memcpy(original, block, ms->super.bsize);
		*old_type = block[offset + 6U];

		/* Points the record at the new inode. */
		ufs_put32(block, offset, number, ms->super.swapped);
		block[offset + 6U] = type;

		/* Writes the block back with the record pointing elsewhere. */
		error = write_block(directory->i_mount, fragment, block);
		if (error != 0)
			error = restore_directory_block(directory, fragment, original, error);
	}

	/* The block holds the edited record, or its old one again. */
	mutex_unlock(&directory->i_lock);

	/* Gives the staging back. */
	scratch_give(ms, UFS_STAGE_ORIGINAL);
	scratch_give(ms, UFS_STAGE_DIRECTORY);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Tests whether a name is the directory itself or its parent. */
static int
name_is_dot(
	const struct componentname *name)
{
	/* The two names every directory holds for itself and its parent. */
	return (name->cn_namelen == 1U && name->cn_nameptr[0] == '.') ||
		(name->cn_namelen == 2U && name->cn_nameptr[0] == '.' &&
		 name->cn_nameptr[1] == '.');
}

/* Takes the socket a half-made inode still holds. */
static void
detach_new_socket_special(
	struct inode *inode)
{
	/*
	 * The pathname socket endpoint in a creation request is borrowed.  On
	 * any failed publication, detach it before releasing a possibly cached
	 * inode.  This also makes a name retained by an unsuccessful directory
	 * rollback inert instead of exposing a future dangling endpoint.
	 */
	if (inode == NULL)
		return;

	mutex_lock(&inode->i_lock);

	/* A socket keeps no storage of its own once it is detached. */
	if (inode->i_type == INODE_SOCKET) {
		inode->i_special = NULL;
		inode->i_special_destroy = NULL;
	}

	mutex_unlock(&inode->i_lock);
}

/* Undoes a creation that could not be finished. */
static int
discard_new_inode(
	struct inode *inode,
	int directory_counted)
{
	int discarded;
	struct ufs_mount_state *ms = state(inode->i_mount);
	struct ufs_inode_info *ui = info(inode);
	uint64_t block = ui->direct[0], extattr[UFS_NXADDR];
	uint32_t number = (uint32_t)inode->i_ino,
		old_extattr_size = ui->extattr_size;
	mode_t old_mode = inode->i_mode;
	enum inode_type old_type = inode->i_type;
	nlink_t old_links = inode->i_linkcount;
	off_t old_size = inode->i_size;
	uint64_t old_blocks = ui->blocks;
	uid_t uid = inode->i_uid;
	gid_t gid = inode->i_gid;
	unsigned n;
	uint32_t group_sectors;
	int grouped;
	int error = 0, cleanup;

	/* How many sectors undoing the creation as one group would take. */
	group_sectors = (2U * ms->super.bsize + UFS_SBLOCK_SIZE) /
		UFS_SECTOR_SIZE;

	/* Whether the journal could carry a group of that size at all. */
	grouped = 0;
	if (ms->journal_enabled && ms->journal.sector_count > 2U &&
	    group_sectors <= UFS_JOURNAL_GROUP_SECTORS &&
	    group_sectors <= ms->journal.sector_count - 2U)
		grouped = 1;

	/* A directory is undone as a group only once its link is counted. */
	if (inode->i_type == INODE_DIR && !directory_counted)
		grouped = 0;

	/* A journalled volume undoes the whole creation as one group. */
	if (grouped) {
		/* Gives the reserved inode back. */
		discarded = discard_reserved_inode(inode);

		/* Reports whether the reservation could be given back. */
		return discarded;
	}

	detach_new_socket_special(inode);
	/* Takes the direct blocks the creation had already allocated. */
	for (n = 1; n < UFS_NDADDR; n++) {
		/* A direct pointer that was filled has a block to free. */
		if (ui->direct[n] != 0) {
			stop_writing(inode->i_mount, "a new inode with direct blocks could not be discarded", 0);
			inode_release(inode);

			/* Failed. */
			return EIO;
		}
	}

	/* Takes the indirect roots the creation had already allocated. */
	for (n = 0; n < UFS_NIADDR; n++) {
		/* An indirect pointer that was filled has a block to free. */
		if (ui->indirect[n] != 0) {
			stop_writing(inode->i_mount, "a new inode with indirect blocks could not be discarded", 0);
			inode_release(inode);

			/* Failed. */
			return EIO;
		}
	}

	/* Takes the attribute blocks the creation had already allocated. */
	for (n = 0; n < UFS_NXADDR; n++) {
		extattr[n] = ui->extattr[n];
		ui->extattr[n] = 0;
	}

	/* Empties the inode so nothing it held is pointed at any more. */
	inode->i_mode = 0;
	inode->i_type = INODE_NONE;
	inode->i_linkcount = 0;
	inode->i_size = 0;
	ui->direct[0] = 0;
	ui->extattr_size = 0;
	ui->blocks = 0;

	/* Publishes the emptied inode before any block is freed. */
	cleanup = persist_inode(inode);
	if (cleanup == 0)
		cleanup = order_barrier(inode->i_mount);

	/* A failed write leaves the volume unwritable. */
	if (cleanup != 0) {
		inode->i_mode = old_mode;
		inode->i_type = old_type;
		inode->i_linkcount = old_links;
		inode->i_size = old_size;
		ui->direct[0] = block;
		ui->extattr_size = old_extattr_size;
		/* Frees the attribute blocks the inode has given up. */
		for (n = 0; n < UFS_NXADDR; n++)
			ui->extattr[n] = extattr[n];
		ui->blocks = old_blocks;
		stop_writing(inode->i_mount, "a new inode could not be cleared", cleanup);
		inode_release(inode);

		/* Failed. */
		return cleanup;
	}

	/* A directory that was counted is taken back off the count. */
	if (directory_counted) {
		/* Takes the new directory back off the directory count. */
		cleanup = adjust_directory_count(inode->i_mount, number, -1);
		if (error == 0 && cleanup != 0)
			error = cleanup;
	}

	/* Frees the block the creation had allocated. */
	if (block != 0) {
		/* Frees the block the creation had allocated. */
		cleanup = free_block(inode->i_mount, block, uid, gid);
		if (error == 0 && cleanup != 0)
			error = cleanup;
	}

	/* Frees each attribute block the creation had allocated. */
	for (n = 0; n < UFS_NXADDR; n++) {
		/* An attribute pointer that was filled has a block to free. */
		if (extattr[n] != 0) {
			/* Frees one attribute block. */
			cleanup = free_block(inode->i_mount, extattr[n], uid,
					     gid);
			if (error == 0 && cleanup != 0)
				error = cleanup;
		}
	}

	/* Gives the inode number itself back. */
	cleanup = free_inode_number(inode->i_mount, number, uid, gid);
	if (error == 0 && cleanup != 0)
		error = cleanup;
	if (error != 0)
		stop_writing(inode->i_mount, "the storage of a new inode could not be given back", error);
	inode_set_number(inode, 0);
	inode->i_flags |= INODE_DEAD;
	inode_release(inode);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Undoes a creation and reports the error that caused it. */
static int
discard_new_inode_after_error(
	struct inode *inode,
	int directory_counted,
	int original_error)
{
	struct ufs_mount_state *ms;
	int cleanup;

	/* Takes the mount state this call runs against. */
	ms = state(inode->i_mount);

	/* A volume that is no longer writable cannot be unwound. */
	if (!ms->writable) {
		detach_new_socket_special(inode);
		inode_release(inode);

		/* Reports the failure that made the unwind necessary. */
		return original_error;
	}

	cleanup = discard_new_inode(inode, directory_counted);

	/*
	 * A failed cleanup is the more serious of the two, because it leaves
	 * the volume in a state the original error did not.
	 */
	if (cleanup != 0)
		return cleanup;	/* Failed. */

	return original_error;	/* Failed. */
}

/*
 * Reserves a number with initialized zero-link identity and directory
 * accounting.
 */
static int
reserve_inode_locked(
	struct inode *inode,
	const struct inode_creation_request *request,
	struct ufs_inode_reservation *group)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *image;
	struct ufs_journal_extent extents[3];
	uint8_t *raw;
	uint64_t fragment;
	uint32_t cg;
	uint32_t attempt;
	uint32_t local;
	uint32_t free_inodes;
	uint32_t directories;
	uint32_t generation;
	mode_t kind;
	int is_directory;
	int used;
	int found;
	int error;

	/*
	 * Validates the requested kind before selecting an unowned inode slot.
	 */

	/* Takes the mount the reservation runs against. */
	ms = state(inode->i_mount);
	if (!ms->writable)
		return EROFS;

	/* Renders the requested type as the mode bits the format stores. */
	kind = inode_type_mode(request->type);
	if (kind == 0 || inode->i_ino != 0)
		return EINVAL;

	/* Finds a free number while excluding all allocation-map mutations. */
	found = 0;
	cg = local = 0;
	is_directory = request->type == INODE_DIR;
	for (attempt = 0; attempt < ms->super.ncg; attempt++) {
		cg = (ms->rotor_cg + attempt) % ms->super.ncg;

		/* Reads the cylinder group the search starts in. */
		error = load_cg_locked(inode->i_mount, cg);
		if (error != 0)
			return error;
		local = cg == 0 ? UFS_ROOT_INO + 1U : 0U;
		/* Walks the group looking for an inode number that is free. */
		for (; local < ms->super.ipg; local++) {
			/* Asks the used map whether this number is taken. */
			used = bit_test(ms->cg + ms->cg_iusedoff, local);

			/* A clear bit in the used map is a free number. */
			if (!used) {
				found = 1;
				break;
			}
		}

		/* The group holds a number this reservation can take. */
		if (found)
			break;
	}

	/* No group holds a free inode number. */
	if (!found)
		return ENOSPC;
	free_inodes = ufs_get32(ms->cg, UFS_CG_NIFREE, ms->super.swapped);

	/* Reads the counts this reservation will adjust. */
	directories = ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);

	/* A group that calls no inode free has none to hand out. */
	if (free_inodes == 0 || ms->super.cstotal_nifree == 0)
		return EIO;	/* Failed. */

	/* Nor may a directory count be raised past what it can hold. */
	if (is_directory && (directories == UINT32_MAX ||
			     ms->super.cstotal_ndir == UINT64_MAX))
		return EIO;	/* Failed. */

	/*
	 * Initializes all persistent ownership fields before making the slot
	 * allocated.
	 */
	image = &group->images.image;
	kern_memcpy(image, info(inode), sizeof(*image));
	inode_set_number(&image->inode, (uint64_t)cg * ms->super.ipg + local);
	image->inode.i_type = request->type;
	image->inode.i_mode = kind | (request->mode & 07777U);
	image->inode.i_uid = request->uid;
	image->inode.i_gid = request->gid;
	image->inode.i_rdev = request->rdev;
	image->inode.i_linkcount = 0;
	image->inode.i_size = 0;
	image->blocks = 0;
	image->extattr_size = 0;
	kern_memset(image->direct, 0, sizeof(image->direct));
	kern_memset(image->indirect, 0, sizeof(image->indirect));
	kern_memset(image->extattr, 0, sizeof(image->extattr));
	kern_memset(image->shortlink, 0, sizeof(image->shortlink));
	fragment = inode_fragment(&image->inode);

	/* Reads the block the chosen inode lives in. */
	error = read_block(inode->i_mount, fragment, group->images.dinode);
	if (error != 0)
		return error;
	raw = group->images.dinode +
		(local % ms->super.inopb) * UFS_DINODE_SIZE;

	/* A reused inode number gets a new generation, so old handles fail. */
	generation = ufs_get32(raw, UFS_DI_GEN, ms->super.swapped) + 1U;
	if (generation == 0)
		generation = 1;
	kern_memset(raw, 0, UFS_DINODE_SIZE);
	image->generation = generation;
	encode_inode_locked(&image->inode, group->images.dinode);
	ufs_put32(raw, UFS_DI_GEN, generation, ms->super.swapped);

	/* Stages the superblock summaries the reservation changes. */
	error = prepare_super_summaries(inode->i_mount,
					group->images.summaries);
	if (error != 0)
		return error;

	/*
	 * Couples the new identity with inode and directory allocation totals.
	 */
	kern_memcpy(group->images.cg, ms->cg, ms->super.bsize);
	bit_set(group->images.cg + ms->cg_iusedoff, local);
	ufs_put32(group->images.cg, UFS_CG_NIFREE, free_inodes - 1U,
		  ms->super.swapped);
	ufs_put64(group->images.summaries, UFS_FS_CSTOTAL_NIFREE,
		  ms->super.cstotal_nifree - 1U, ms->super.swapped);

	/* A directory also raises the count its group keeps. */
	if (is_directory) {
		ufs_put32(group->images.cg, UFS_CG_NDIR, directories + 1U,
			  ms->super.swapped);
		ufs_put64(group->images.summaries, UFS_FS_CSTOTAL_NDIR,
			  ms->super.cstotal_ndir + 1U, ms->super.swapped);
	}

	/* Names the group counts, the summaries and the inode block. */
	extents[0].target = (cgstart(&ms->super, cg) + ms->super.cblkno)
		<< ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = group->images.cg;
	extents[1].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
	extents[1].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	extents[1].payload = group->images.summaries;
	extents[2].target = fragment << ms->super.fsbtodb;
	extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[2].payload = group->images.dinode;
	ms->cg_valid = 0;
	buf_view_release(&ms->cg_view);
	error = metadata_group_commit(inode->i_mount, extents, 3, NULL,
				      &group->outcome);

	/*
	 * Publishes only established identity without copying mutexes or
	 * reference state.
	 */
	if (group->outcome.committed) {
		kern_memcpy(ms->cg, group->images.cg, ms->super.bsize);
		ms->super.cstotal_nifree--;

		/* Publishes the directory count the group committed. */
		if (is_directory)
			ms->super.cstotal_ndir++;
		ms->rotor_cg = cg;
		inode_set_number(inode, image->inode.i_ino);
		inode->i_type = image->inode.i_type;
		inode->i_mode = image->inode.i_mode;
		inode->i_uid = image->inode.i_uid;
		inode->i_gid = image->inode.i_gid;
		inode->i_rdev = image->inode.i_rdev;
		info(inode)->generation = generation;
	}

	/* An uncertain group leaves the volume unwritable. */
	if (group->outcome.committed || group->outcome.uncertain)
		ms->cg_dirty = group->outcome.uncertain;

	/*
	 * Preserves original errors separately from durable identity ownership.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Owns quota and private images for a supported zero-link inode reservation. */
static int
reserve_inode_group(
	struct inode *inode,
	const struct inode_creation_request *request)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_reservation *group;
	size_t bytes;
	int error;

	/*
	 * Allocates all staging memory before reserving quota or entering the
	 * mount.
	 */
	ms = state(inode->i_mount);
	bytes = 2U * ms->super.bsize + UFS_SBLOCK_SIZE;

	/* Takes the staging the whole reservation is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->images.memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->images.memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	group->images.cg = group->images.memory;
	group->images.dinode = group->images.cg + ms->super.bsize;
	group->images.summaries = group->images.dinode + ms->super.bsize;

	/* Charges the inode against the owner quota before taking it. */
	error = quota_reserve(&ms->quota, request->uid, request->gid, 0, 1,
			      quota_now(), &group->charge);
	if (error == 0) {
		mutex_lock(&inode->i_lock);
		mutex_lock(&ms->lock);
		error = reserve_inode_locked(inode, request, group);

		/*
		 * Holds quota for every possibly committed reservation until
		 * recovery.
		 */
		if (group->outcome.committed || group->outcome.uncertain)
			quota_commit(&group->charge);
		else
			quota_rollback(&group->charge);
		mutex_unlock(&ms->lock);
		mutex_unlock(&inode->i_lock);
	}

	kern_free(group->images.memory);
	kern_free(group);

	/*
	 * Leaves failure cleanup and final name publication to the creation
	 * owner.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Gives a new inode the generation after the one its number had before, so
 * that what still names the earlier file does not find this one.
 */
static int
next_generation(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint32_t index;
	uint32_t generation;
	int error;

	/* Reads the block the inode is in. */
	ms = state(inode->i_mount);
	block = kern_malloc(ms->super.bsize);
	if (block == NULL)
		return ENOMEM;
	error = read_block(inode->i_mount, inode_fragment(inode), block);
	if (error != 0) {
		kern_free(block);
		return error;
	}

	/* Takes the next generation; zero is not one. */
	index = (uint32_t)inode->i_ino % ms->super.ipg;
	generation = ufs_get32(block + (index % ms->super.inopb) * UFS_DINODE_SIZE,
			       UFS_DI_GEN, ms->super.swapped) + 1U;
	if (generation == 0)
		generation = 1;
	info(inode)->generation = generation;

	kern_free(block);

	/* Succeeded: the first write of the inode records it. */
	return 0;
}

static int
new_inode(
	struct inode *directory,
	const struct inode_creation_request *request,
	nlink_t links,
	struct inode **result)
{
	int discarded;
	struct mount *mountp;
	struct inode *inode;
	uint32_t number = 0;
	int error;
	int alloc_error;
	int grouped = 0;
	int directory_counted = 0;
	size_t reservation_bytes;
	struct ufs_mount_state *ms;

	/* Rejects a call that leaves the creation underspecified. */
	if (directory == NULL || request == NULL || result == NULL)
		return EINVAL;
	*result = NULL;
	mountp = directory->i_mount;
	ms = state(mountp);

	/*
	 * Admit the complete preparation chain, including first directory
	 * backing.
	 */
	reservation_bytes = 3U * ms->super.bsize + UFS_SBLOCK_SIZE;

	/* A journalled volume publishes the whole creation as one group. */
	grouped = ms->journal_enabled && ms->journal.sector_count > 2U &&
		reservation_bytes / UFS_SECTOR_SIZE <=
		UFS_JOURNAL_GROUP_SECTORS &&
		reservation_bytes / UFS_SECTOR_SIZE <=
		ms->journal.sector_count - 2U;
	if (grouped) {
		/* Takes the in-core inode the new file will be described by. */
		error = inode_alloc(mountp, &inode);
		if (error != 0)
			return error;
		inode->i_op = &ufs_inode_ops;

		/* Reserves the inode number and its blocks as one group. */
		error = reserve_inode_group(inode, request);
		if (error != 0) {
			inode->i_flags |= INODE_DEAD;
			inode_release(inode);

			/* Failed. */
			return error;
		}

		number = (uint32_t)inode->i_ino;
		directory_counted = request->type == INODE_DIR;
	} else {
		/* Takes an inode number the ordinary way. */
		error = allocate_inode_number(mountp, request->uid,
					      request->gid, &number);
		if (error)
			return error;

		/* Takes the in-core inode the new file will be described by. */
		alloc_error = inode_alloc(mountp, &inode);
		if (alloc_error != 0) {
			/*
			 * Gives the number back when no inode could be taken.
			 */
			error = free_inode_number(mountp, number, request->uid,
						  request->gid);
			if (error != 0) {
				stop_writing(mountp, "an inode number could not be given back", error);

				/* Failed. */
				return error;
			}

			/* Failed. */
			return alloc_error;
		}
	}

	inode_set_number(inode, number);
	inode->i_type = request->type;
	inode->i_linkcount = grouped ? 0 : links;
	inode->i_op = &ufs_inode_ops;

	/* Which file operations apply follows from the kind of file it is. */
	switch (request->type) {
	case INODE_DIR:
		inode->i_fop = &ufs_directory_ops;
		break;
	case INODE_REG:
		inode->i_fop = &ufs_regular_ops;
		break;
	case INODE_FIFO:
		inode->i_fop = &fifo_file_ops;
		break;
	default:
		/* A device or socket is served by the node it names. */
		inode->i_fop = NULL;
		break;
	}

	/* A grouped creation has already given the file its generation. */
	if (!grouped) {
		error = next_generation(inode);
		if (error != 0) {
			/* Undoes the creation of a file whose place could not be read. */
			discarded = discard_new_inode_after_error(
				inode, directory_counted, error);

			/* Reports why the creation failed, or could not be undone. */
			return discarded;
		}
	}

	/* Lets the generic layer apply the request to the new inode. */
	error = inode_creation_prepare(directory, inode, request);
	if (error != 0) {
		/*
		 * Undoes the whole creation when the request could not be
		 * applied.
		 */
		discarded = discard_new_inode_after_error(
			inode, directory_counted, error);

		/*
		 * Reports why the creation could not be undone, or why it
		 * failed.
		 */
		return discarded;
	}

	/* Publishes the new inode before anything can name it. */
	error = persist_inode(inode);
	if (error) {
		/*
		 * Undoes the whole creation when the inode could not be
		 * written.
		 */
		discarded = discard_new_inode_after_error(
			inode, directory_counted, error);

		/*
		 * Reports why the creation could not be undone, or why it
		 * failed.
		 */
		return discarded;
	}

	/* A new directory is added to the count its group keeps. */
	if (request->type == INODE_DIR && !directory_counted) {
		/* Adds the new directory to the directory count. */
		error = adjust_directory_count(mountp, number, 1);
		if (error != 0) {
			/*
			 * Undoes the whole creation when the count could not be
			 * raised.
			 */
			discarded = discard_new_inode_after_error(
				inode, directory_counted, error);

			/*
			 * Reports why the creation could not be undone, or why
			 * it failed.
			 */
			return discarded;
		}
	}

	*result = inode;

	/* Succeeded. */
	return 0;
}

/* Loads an inode as the one admitted loader, with the namespace shared (ws073-p045). */
static int
load_inode_admitted(
	struct mount *mountp,
	uint32_t number,
	struct inode **result)
{
	struct ufs_mount_state *ms;
	int error;

	/* One shared loader at a time publishes into the in-core inode table. */
	ms = state(mountp);
	mutex_lock(&ms->load_lock);
	error = load_inode_locked(mountp, number, result);
	mutex_unlock(&ms->load_lock);

	/* Reports why the inode could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: the inode is in core. */
	return 0;
}

/*
 * Holds the namespace alone for a change: takes the namespace lock, then
 * waits until no lookup or commit shares the namespace (ws073-p045).
 */
static void
namespace_enter(
	struct ufs_mount_state *ms)
{
	unsigned long irq;
	uint64_t sequence;

	/* The lock keeps new sharers out from here on. */
	mutex_lock(&ms->namespace_lock);

	/* Waits for the sharers already in to leave. */
	irq = spin_lock_irqsave(&ms->namespace_guard);
	while (ms->namespace_readers != 0U) {
		sequence = waitq_sequence(&ms->namespace_drained);
		(void)waitq_sleep(&ms->namespace_drained, &ms->namespace_guard, sequence, 0, 0);
	}
	spin_unlock_irqrestore(&ms->namespace_guard, irq);
}

/* Lets the namespace go after a change. */
static void
namespace_leave(
	struct ufs_mount_state *ms)
{
	/* Sharers and the next change may come in. */
	mutex_unlock(&ms->namespace_lock);
}

/*
 * Shares the namespace with other lookups and the journal's commit: waits
 * out a change that holds it alone, then counts this caller in.
 */
static void
namespace_share(
	struct ufs_mount_state *ms)
{
	unsigned long irq;

	/* A brief pass through the lock waits for a change under way. */
	mutex_lock(&ms->namespace_lock);

	/* The count a change waits on, which this sharer joins. */
	irq = spin_lock_irqsave(&ms->namespace_guard);
	ms->namespace_readers++;
	spin_unlock_irqrestore(&ms->namespace_guard, irq);
	mutex_unlock(&ms->namespace_lock);
}

/* Stops sharing the namespace; the last sharer out wakes a change that waits. */
static void
namespace_unshare(
	struct ufs_mount_state *ms)
{
	unsigned long irq;

	/* The count goes down, and a change waiting for zero is woken. */
	irq = spin_lock_irqsave(&ms->namespace_guard);
	ms->namespace_readers--;
	if (ms->namespace_readers == 0U)
		waitq_wake_all(&ms->namespace_drained);
	spin_unlock_irqrestore(&ms->namespace_guard, irq);
}

/* Resolves one name under a directory, with the namespace held alone. */
static int
ufs_lookup_locked(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result)
{
	int error;

	/* The scan loads the inode it finds as the namespace's only user. */
	error = ufs_lookup_scan(directory, component, result, 0);

	/* Reports the inode, or why it could not be found or read. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Resolves one name under a directory: the namespace is held alone, or
 * shared (shared) by a lookup, which then loads the inode it finds as the
 * admitted loader (ws073-p045).
 *
 * Each block of the directory is read once, through the metadata path the
 * directory's edits write through, and its records are searched in memory:
 * reading the directory record by record took the journal lock and a
 * buffer of the cache for every record, which made an open in a directory
 * of thousands of files cost a millisecond and serialized the threads
 * opening files in it.
 */
static int
ufs_lookup_scan(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result,
	int shared)
{
	struct ufs_mount_state *ms;
	struct ufs_bmap_memo *memo;
	uint8_t *block;
	uint64_t logical;
	uint64_t blocks;
	uint64_t fragment;
	uint64_t remaining;
	uint32_t length;
	uint32_t within;
	uint32_t piece;
	uint32_t sectors;
	uint32_t offset;
	uint32_t previous;
	uint32_t number;
	int looked_up;
	int error;

	ms = state(directory->i_mount);
	error = 0;

	/*
	 * Refuses namespace bytes after unresolved journal I/O invalidated
	 * cache state.
	 */
	if (ms->journal_enabled) {
		mutex_lock(&ms->journal_lock);

		/*
		 * A poisoned journal can no longer be trusted to serve a read.
		 */
		if (ms->journal.poisoned)
			error = EIO;
		mutex_unlock(&ms->journal_lock);
	}

	if (error != 0)
		return error;

	/* Takes room for one piece of a block and the memo of the blocks' mapping. */
	block = kern_malloc(UFS_LOOKUP_PIECE);
	memo = kern_malloc(sizeof(*memo));
	if (block == NULL || memo == NULL) {
		kern_free(block);
		kern_free(memo);
		return ENOMEM;
	}
	kern_memset(memo->valid, 0, sizeof(memo->valid));

	/* Searches the blocks of the directory in order. */
	error = ENOENT;
	blocks = ((uint64_t)directory->i_size + ms->super.bsize - 1U) / ms->super.bsize;
	for (logical = 0; logical < blocks; logical++) {
		/* The block and how many of its bytes the directory holds. */
		error = bmap_memo(directory, logical, &fragment, memo);
		if (error != 0)
			break;
		remaining = (uint64_t)directory->i_size - logical * ms->super.bsize;
		length = ms->super.bsize;
		if (remaining < length)
			length = (uint32_t)remaining;

		/* A hole holds no records: a directory with one is corrupt. */
		if (fragment == 0) {
			error = EIO;
			break;
		}

		/* Reads the block a piece at a time (no record crosses a record chunk) and searches each piece's records. */
		for (within = 0; within < length; within += piece) {
			piece = length - within;
			if (piece > UFS_LOOKUP_PIECE)
				piece = UFS_LOOKUP_PIECE;
			sectors = (piece + UFS_SECTOR_SIZE - 1U) / UFS_SECTOR_SIZE;
			error = read_metadata_sectors(directory->i_mount,
						      (fragment << ms->super.fsbtodb) + within / UFS_SECTOR_SIZE,
						      sectors,
						      block);
			if (error != 0)
				break;

			/* Looks for the name among the piece's records; a miss goes on to the next piece. */
			error = dir_find_in_block(ms, block, piece, component, &offset, &previous, &number);
			if (error != ENOENT)
				break;
		}
		if (error != ENOENT)
			break;
	}
	kern_free(block);
	kern_free(memo);

	/* Reports why the name could not be found. */
	if (error != 0)
		return error;

	/* Reads the inode the record names (a shared lookup as the admitted loader). */
	if (shared) {
		looked_up = load_inode_admitted(directory->i_mount, number, result);
	} else {
		looked_up = load_inode(directory->i_mount, number, result);
	}

	/* Reports the inode, or why it could not be read. */
	if (looked_up != 0)
		return looked_up;

	/* Succeeded: the inode the name names. */
	return 0;
}

/* Resolves one name under a directory. */
static int
ufs_lookup(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result)
{
	struct ufs_mount_state *ms;
	int hidden;
	int owned;
	int error;

	/* The journal file is the volume's own and no one else's to name. */
	hidden = j3_hidden(directory, component);
	if (hidden)
		return EPERM;

	/*
	 * A caller that holds the namespace alone looks up inside its change;
	 * any other shares the namespace with other lookups and the journal's
	 * commit (ws073-p045, BUG-135: a commit's cache flush no longer holds
	 * up stat() and open()).
	 */
	ms = state(directory->i_mount);
	owned = mutex_owned(&ms->namespace_lock);
	if (owned) {
		error = ufs_lookup_locked(directory, component, result);
	} else {
		namespace_share(ms);
		error = ufs_lookup_scan(directory, component, result, 1);
		namespace_unshare(ms);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Prepares one namespace removal and its target link count under shared
 * ownership.
 */
static int
remove_group_locked(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	struct ufs_remove_group *group)
{
	struct ufs_mount_state *ms;
	struct ufs_journal_extent extents[3];
	uint64_t fragment;
	uint64_t parent_fragment;
	uint64_t directory_fragment;
	unsigned count;
	int removing_directory;
	uint32_t index;
	uint32_t offset;
	uint32_t previous;
	uint32_t number;
	uint16_t length;
	uint16_t prior;
	int error;

	ms = state(directory->i_mount);
	count = 2;
	removing_directory = target->i_type == INODE_DIR;

	/*
	 * Validates the locked name-to-inode relation before editing private
	 * bytes.
	 */
	if (!ms->writable)
		return EROFS;

	/* Refuses an inode whose link count could not lose another link. */
	if (target->i_linkcount == 0 ||
	    (removing_directory && directory->i_linkcount == 0)) {
		/* Failed. */
		return EIO;
	}

	/* Finds the record the name occupies, and the one before it. */
	error = dir_find_record(directory, name, group->directory, &index,
				&offset, &previous, &number);
	if (error != 0)
		return error;

	/* The record does not name the inode this removal was given. */
	if (number != (uint32_t)target->i_ino)
		return EIO;

	/* The block the record is in, through the direct or the indirect blocks. */
	error = dir_block_fragment(directory, index, &directory_fragment);
	if (error != 0)
		return error;
	if (directory_fragment == 0)
		return EIO;
	length =
		ufs_get16(group->directory, offset + 4U, ms->super.swapped);

	/* The preceding record absorbs the one being removed. */
	if (previous != UINT32_MAX &&
	    previous / UFS_DIRBLKSIZ == offset / UFS_DIRBLKSIZ) {
		prior = ufs_get16(group->directory, previous + 4U,
				  ms->super.swapped);
		ufs_put16(group->directory, previous + 4U, prior + length,
			  ms->super.swapped);
	} else {
		ufs_put32(group->directory, offset, 0, ms->super.swapped);
	}

	kern_memcpy(&group->image, info(target), sizeof(group->image));

	/* A directory also takes its parent link away. */
	if (removing_directory)
		group->image.inode.i_linkcount = 0;
	else
		group->image.inode.i_linkcount--;

	/* Stages the inode with its new link count. */
	error = prepare_inode_locked(&group->image.inode, group->dinode,
				     &fragment);
	if (error != 0)
		return error;

	/*
	 * Merges parent accounting with the target when both share a dinode
	 * block.
	 */
	if (removing_directory) {
		kern_memcpy(&group->parent_image, info(directory),
		       sizeof(group->parent_image));
		group->parent_image.inode.i_linkcount--;

		/*
		 * The parent inode changes too, so its block is staged as well.
		 */
		parent_fragment = inode_fragment(directory);
		if (parent_fragment == fragment) {
			encode_inode_locked(&group->parent_image.inode,
					    group->dinode);
		} else {
			/* Stages the parent inode with its new link count. */
			error = prepare_inode_locked(&group->parent_image.inode,
						     group->parent_dinode,
						     &parent_fragment);
			if (error != 0)
				return error;
			extents[2].target = parent_fragment
				<< ms->super.fsbtodb;
			extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
			extents[2].payload = group->parent_dinode;
			count++;
		}
	}

	/*
	 * Publishes directory bytes and all changed dinodes in one durable
	 * transaction.
	 */
	extents[0].target = directory_fragment << ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = group->directory;
	extents[1].target = fragment << ms->super.fsbtodb;
	extents[1].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[1].payload = group->dinode;
	error = metadata_group_commit(directory->i_mount, extents, count, NULL,
				      &group->outcome);

	/* Publishes the inodes as the group committed them. */
	if (group->outcome.committed) {
		target->i_linkcount = group->image.inode.i_linkcount;

		/* A removed directory takes a link off its parent. */
		if (removing_directory) {
			directory->i_linkcount =
				group->parent_image.inode.i_linkcount;
		}

		/* An inode with no links left is retired. */
		if (target->i_linkcount == 0)
			target->i_flags |= INODE_DEAD;
	}

	/* Keeps the original errno even when recovery established removal. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Owns bounded private storage and error-path namespace cache publication. */
static int
remove_group(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_remove_group *group;
	uint64_t directory_fragment;
	uint64_t target_fragment;
	size_t bytes;
	int dot;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	/*
	 * Declines only before admission, independently of callback error
	 * values.
	 */
	*handled = 0;
	/* A volume without a journal removes the name one step at a time. */
	if (!ms->journal_enabled)
		return 0;

	/* Asks whether the name is the directory itself or its parent. */
	dot = name_is_dot(name);

	/* Refuses a removal whose parent and target are the same inode. */
	if (directory == target || dot) {
		*handled = 1;
		/* Failed. */
		return EINVAL;
	}

	/* Sizes the staging from the images the group will hold. */
	bytes = 2U * ms->super.bsize;

	/* Locates the shared blocks the two inodes are written in. */
	directory_fragment = inode_fragment(directory);
	target_fragment = inode_fragment(target);

	/* A directory in a block of its own needs one image more. */
	if (target->i_type == INODE_DIR &&
	    directory_fragment != target_fragment)
		bytes += ms->super.bsize;

	/* A group too wide for the journal cannot be carried by it. */
	if (bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		/* Succeeded. */
		return 0;
	}
	*handled = 1;

	/* Takes the staging the whole removal is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	/* Carves the staging into the images this group will hold. */
	group->directory = group->memory;
	group->dinode = group->memory + ms->super.bsize;
	group->parent_dinode = group->dinode + ms->super.bsize;
	mutex_lock(&directory->i_lock);
	mutex_lock(&target->i_lock);
	mutex_lock(&ms->lock);

	error = remove_group_locked(directory, name, target, group);

	mutex_unlock(&ms->lock);
	mutex_unlock(&target->i_lock);
	mutex_unlock(&directory->i_lock);

	/*
	 * Generic VFS invalidates only on success; uncertain/error outcomes
	 * need this.
	 */
	if (error != 0 &&
	    (group->outcome.committed || group->outcome.uncertain)) {
		namecache_remove(directory, name);
		inode_dir_changed(directory);
	}

	kern_free(group->memory);
	kern_free(group);

	/*
	 * Reports the original group outcome after releasing all transient
	 * ownership.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Inserts a name into one block of a private directory image.
 *
 * The name takes the first free record long enough for it, or the slack after
 * a record's own name.  With no room in the block, a new record chunk is added
 * after the last one when this is the directory's last block and it has room.
 * The block's records are all checked first, and a name the block already
 * holds is refused.
 */
static int
directory_image_insert(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	uint8_t *block,
	uint32_t index)
{
	struct ufs_mount_state *ms;
	uint64_t start;
	uint32_t length;
	uint32_t pos;
	uint32_t at;
	uint32_t number;
	uint16_t need;
	uint16_t reclen;
	uint16_t minimum;
	uint16_t available;
	uint8_t namesize;
	unsigned n;
	int difference;
	int error;

	/* Starts with no record chosen for the name. */
	ms = state(directory->i_mount);
	at = UINT32_MAX;
	available = 0;

	/* Bounds the name before modifying private bytes. */
	if (name->cn_namelen == 0 || name->cn_namelen > 255U)
		return EINVAL;

	/* Rejects a component that holds a byte no name may contain. */
	for (n = 0; n < name->cn_namelen; n++) {
		/* A separator is the one byte a component may not hold. */
		if (name->cn_nameptr[n] == '/')
			return EINVAL;
	}

	/* Refuses a size the directory could not be edited at. */
	error = dir_check_size(directory);
	if (error != 0)
		return error;

	/* Refuses a block that starts past the directory's end. */
	start = (uint64_t)index * ms->super.bsize;
	if (start > (uint64_t)directory->i_size)
		return EIO;

	/* Measures the block's records and the room the name needs. */
	length = dir_block_length(directory, index);
	need = dir_minimum((uint8_t)name->cn_namelen);

	/* Checks every record while choosing the first one with room. */
	pos = 0;
	while (pos < length) {
		/* Refuses a record that is not well formed. */
		error = dir_check_record(ms, block, length, pos);
		if (error != 0)
			return error;

		/* The inode number, the record length and the name length. */
		number = ufs_get32(block, pos, ms->super.swapped);
		reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
		namesize = block[pos + 7U];
		minimum = dir_minimum(namesize);

		/* Compares the record name only when it could possibly match. */
		difference = 1;
		if (number != 0 && namesize == name->cn_namelen)
			difference = kern_memcmp(block + pos + 8U, name->cn_nameptr, namesize);

		/* Refuses a name the block already holds. */
		if (difference == 0)
			return EEXIST;

		/* Remembers the first record that has room for the new name. */
		if (at == UINT32_MAX) {
			/* A free record long enough takes the new name whole. */
			if (number == 0 && reclen >= need) {
				at = pos;
				available = reclen;
			} else if (reclen - minimum >= need) {
				at = pos + minimum;
				available = reclen - minimum;
			}
		}

		/* Moves on to the next record. */
		pos += reclen;
	}

	/* With no room, a last block with space takes a new record chunk. */
	if (at == UINT32_MAX) {
		/* Refuses when this is not the last block or the block is full. */
		if (start + length != (uint64_t)directory->i_size)
			return ENOSPC;
		if (length + UFS_DIRBLKSIZ > ms->super.bsize)
			return ENOSPC;

		/* The name takes the whole new chunk. */
		at = length;
		available = UFS_DIRBLKSIZ;
		directory->i_size += UFS_DIRBLKSIZ;
	} else {
		/* Shortens an occupied record in front of the new one. */
		pos = 0;
		while (pos < at) {
			/* Steps over one record, cutting the one the name splits. */
			reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
			if (pos + reclen > at) {
				ufs_put16(block, pos + 4U, (uint16_t)(at - pos), ms->super.swapped);
				break;
			}

			/* Moves on to the next record. */
			pos += reclen;
		}
	}

	/* Writes the new record. */
	ufs_put32(block, at, (uint32_t)target->i_ino, ms->super.swapped);
	ufs_put16(block, at + 4U, available, ms->super.swapped);
	block[at + 6U] = dir_type(target->i_type);
	block[at + 7U] = (uint8_t)name->cn_namelen;
	kern_memcpy(block + at + 8U, name->cn_nameptr, name->cn_namelen);

	/* The insertion is complete in the private images. */
	return 0;
}

/*
 * Chooses the block of a directory a new name goes into.
 *
 * Every block is read: a name any block already holds is refused, and the
 * first block with a record that has room is chosen.  With none, the last
 * block is chosen when it has room for another record chunk, or else the
 * block the directory would grow into; the caller adds that one first.
 */
static int
directory_insert_block(
	struct inode *directory,
	const struct componentname *name,
	uint8_t *scratch,
	uint32_t *index,
	int *grow)
{
	struct ufs_mount_state *ms;
	uint64_t fragment;
	uint32_t count;
	uint32_t current;
	uint32_t length;
	uint32_t chosen;
	uint32_t offset;
	uint32_t previous;
	uint32_t number;
	uint16_t need;
	int error;

	/* Takes the mount state, the private inode and the room needed. */
	ms = state(directory->i_mount);
	need = dir_minimum((uint8_t)name->cn_namelen);
	chosen = UINT32_MAX;
	*grow = 0;

	/* Refuses a directory whose size it could not be edited at. */
	error = dir_check_size(directory);
	if (error != 0)
		return error;

	/* Reads every block, looking for the name and for room. */
	count = dir_block_count(directory);
	for (current = 0; current < count; current++) {
		/* A block inside the size must have been allocated. */
		error = dir_block_fragment(directory, current, &fragment);
		if (error != 0)
			return error;
		if (fragment == 0)
			return EIO;

		/* Reads the block. */
		error = read_block(directory->i_mount, fragment, scratch);
		if (error != 0)
			return error;

		/* Refuses a name the block already holds. */
		length = dir_block_length(directory, current);
		error = dir_find_in_block(ms, scratch, length, name, &offset, &previous, &number);
		if (error == 0)
			return EEXIST;
		if (error != ENOENT)
			return error;

		/* Keeps the first block with a record that has room. */
		if (chosen == UINT32_MAX) {
			error = dir_find_slack(ms, scratch, length, need, &offset);
			if (error == 0)
				chosen = current;
			else if (error != ENOENT)
				return error;
		}
	}

	/* A block with room takes the name. */
	if (chosen != UINT32_MAX) {
		*index = chosen;

		/* Succeeded. */
		return 0;
	}

	/* A last block with space takes a new record chunk. */
	if ((uint64_t)directory->i_size % ms->super.bsize != 0) {
		*index = count - 1U;

		/* Succeeded. */
		return 0;
	}

	/* Otherwise the name starts the next block: asks the caller to add it. */
	*index = count;
	*grow = 1;

	/* Succeeded: the caller adds the block first. */
	return 0;
}

/*
 * Chooses the block a new name goes into and, when every block is full, adds
 * the next block to the directory in a group of its own.
 *
 * The directory's lock is held and the mount's is not.  A directory with no
 * block yet is grown the same way; a block already there (kept after an
 * earlier name failed to go in) is used as it is.
 */
static int
directory_insert_prepare(
	struct inode *directory,
	const struct componentname *name,
	uint32_t *index)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint8_t *scratch;
	uint64_t fragment;
	int grow;
	int handled;
	int error;

	/* Takes the staging the blocks are read into. */
	ms = state(directory->i_mount);
	ui = info(directory);
	scratch = kern_malloc(ms->super.bsize);
	if (scratch == NULL)
		return ENOMEM;

	/* Chooses the block, reading the directory. */
	grow = 0;
	error = directory_insert_block(directory, name, scratch, index, &grow);

	/* Gives the staging back. */
	kern_free(scratch);

	/* Reports why no block could be chosen. */
	if (error != 0)
		return error;

	/* Adds the next block when the name starts it and it is not there yet. */
	if (grow && *index < UFS_NDADDR && ui->direct[*index] == 0) {
		error = directory_backing_group(directory, &handled);
		if (error == 0 && !handled)
			error = EOPNOTSUPP;
	} else if (grow) {
		/* A block past the direct blocks is added through the indirect blocks. */
		error = dir_block_fragment(directory, *index, &fragment);
		if (error == 0 && fragment == 0)
			error = dir_grow_mapped(directory, *index, &fragment);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Merges shared dinodes and publishes a hard-link insertion as one group. */
static int
link_group_locked(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	struct ufs_link_group *group,
	uint32_t index)
{
	struct ufs_mount_state *ms;
	uint64_t fragment;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* The block the name goes into must be there. */
	error = dir_block_fragment(directory, index, &fragment);
	if (error != 0)
		return error;
	if (fragment == 0)
		return EIO;

	/* Refuses a link the target link count could not hold. */
	if (target->i_linkcount == UINT16_MAX)
		return EMLINK;

	kern_memcpy(&group->directory_image, info(directory), sizeof(group->directory_image));
	kern_memcpy(&group->target_image, info(target), sizeof(group->target_image));

	group->target_image.inode.i_linkcount++;

	/* Stages the block the new name goes into. */
	error = metadata_image_get(&group->images,
				   fragment,
				   &group->directory);
	if (error != 0)
		return error;

	/* Writes the new name into that block. */
	error = directory_image_insert(&group->directory_image.inode,
				       name,
				       target, group->directory, index);
	if (error != 0)
		return error;

	/*
	 * Encodes all changed dinodes into unique, shared physical block
	 * images.
	 */

	/* Stages the target inode with its new link count. */
	error = metadata_image_inode(&group->images,
				     &group->directory_image.inode);
	if (error != 0)
		return error;

	/* Stages the target inode with its new link count. */
	error = metadata_image_inode(&group->images,
				     &group->target_image.inode);
	if (error != 0)
		return error;

	error = metadata_group_commit(directory->i_mount, group->images.extents,
				      group->images.count, NULL,
				      &group->outcome);

	/*
	 * Publishes the target inode as the group committed it.  The count
	 * in memory follows what reached the disk, whether the group
	 * reported success or not, so that no reader of the inode sees a
	 * count the disk does not hold.
	 */
	if (group->outcome.committed) {
		directory->i_size = group->directory_image.inode.i_size;
		target->i_linkcount = group->target_image.inode.i_linkcount;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Owns private hard-link preparation through its live namespace outcome. */
static int
link_group(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_link_group *group;
	struct ufs_inode_info *ui;
	uint64_t directory_fragment;
	uint64_t target_fragment;
	uint32_t index;
	unsigned images;
	size_t bytes;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	*handled = 0;

	/* Takes the private inode the directory block pointer lives in. */
	ui = info(directory);

	/* A volume without a journal links one step at a time. */
	if (!ms->journal_enabled || ui->direct[0] == 0)
		return 0;

	/* Locates the shared blocks the two inodes are written in. */
	directory_fragment = inode_fragment(directory);
	target_fragment = inode_fragment(target);

	/* Two inodes in the same block need one image, not two. */
	images = 3U;
	if (directory_fragment == target_fragment)
		images = 2U;

	bytes = images * ms->super.bsize;
	if (bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		/* Succeeded. */
		return 0;
	}
	*handled = 1;

	/* Takes the staging the whole link is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	metadata_images_init(&group->images, directory->i_mount, group->memory,
			     bytes);

	/* Chooses the block the name goes into and links it, under the locks. */
	mutex_lock(&directory->i_lock);

	/* Chooses the block, adding one when all are full, then links the name. */
	error = directory_insert_prepare(directory, name, &index);
	if (error == 0) {
		mutex_lock(&target->i_lock);
		mutex_lock(&ms->lock);
		error = link_group_locked(directory, name, target, group, index);
		mutex_unlock(&ms->lock);
		mutex_unlock(&target->i_lock);
	}

	/* The name is published, or the group left nothing behind. */
	mutex_unlock(&directory->i_lock);

	/* A group that could not be assembled leaves nothing behind. */
	if (error != 0 &&
	    (group->outcome.committed || group->outcome.uncertain)) {
		namecache_remove(directory, name);
		inode_dir_changed(directory);
	}

	kern_free(group->memory);
	kern_free(group);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Replaces or removes one name in one block of a private directory image.
 *
 * Every record of the block is checked first; the name must be there once and
 * name the inode the change expects.  A replacement points the record at
 * another inode; a removal joins the record to the one before it in the same
 * record chunk, or frees it when it is the chunk's first.
 */
static int
directory_image_change(
	struct inode *directory,
	uint8_t *block,
	uint32_t index,
	const struct componentname *name,
	uint32_t expected,
	uint32_t replacement,
	uint8_t type)
{
	struct ufs_mount_state *ms;
	uint32_t length;
	uint32_t pos;
	uint32_t previous;
	uint32_t found;
	uint32_t prior;
	uint32_t number;
	uint16_t reclen;
	uint8_t namesize;
	int difference;
	int error;

	/* Refuses a size the directory could not be edited at. */
	ms = state(directory->i_mount);
	error = dir_check_size(directory);
	if (error != 0)
		return error;
	if ((uint64_t)index * ms->super.bsize >= (uint64_t)directory->i_size)
		return EIO;

	/* Finds the one record of the name, checking every record. */
	length = dir_block_length(directory, index);
	pos = 0;
	previous = UINT32_MAX;
	found = UINT32_MAX;
	prior = UINT32_MAX;
	while (pos < length) {
		/* Refuses a record that is not well formed. */
		error = dir_check_record(ms, block, length, pos);
		if (error != 0)
			return error;

		/* The inode number, the record length and the name length. */
		number = ufs_get32(block, pos, ms->super.swapped);
		reclen = ufs_get16(block, pos + 4U, ms->super.swapped);
		namesize = block[pos + 7U];

		/* Compares the record name only when it could possibly match. */
		difference = 1;
		if (number != 0 && namesize == name->cn_namelen)
			difference = kern_memcmp(block + pos + 8U, name->cn_nameptr, namesize);

		/* Refuses a second record of the name, or one naming another inode. */
		if (difference == 0) {
			if (found != UINT32_MAX || number != expected)
				return EIO;

			/* Remembers the record and the one before it. */
			found = pos;
			prior = previous;
		}

		/* Moves on to the next record. */
		previous = pos;
		pos += reclen;
	}

	/* Refuses a stale lookup without modifying its private directory. */
	if (found == UINT32_MAX)
		return ENOENT;

	/* Replaces the reference, or joins the removed record to its predecessor. */
	if (replacement != 0) {
		ufs_put32(block, found, replacement, ms->super.swapped);
		block[found + 6U] = type;
	} else if (prior != UINT32_MAX && prior / UFS_DIRBLKSIZ == found / UFS_DIRBLKSIZ) {
		reclen = ufs_get16(block, found + 4U, ms->super.swapped);
		reclen += ufs_get16(block, prior + 4U, ms->super.swapped);
		ufs_put16(block, prior + 4U, reclen, ms->super.swapped);
	} else {
		ufs_put32(block, found, 0, ms->super.swapped);
	}

	/* Every changed byte stays private until the group commits. */
	return 0;
}

/*
 * Prepares both names, directory ancestry and link accounting as one operation.
 */
static int
rename_group_locked(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	struct inode *source,
	struct inode *target,
	struct ufs_rename_group *group)
{
	static const struct componentname dotdot = {"..", 2, 0};
	struct ufs_mount_state *ms;
	struct inode *old_image;
	struct inode *new_image;
	uint8_t *old_block;
	uint8_t *new_block;
	uint8_t *child_block;
	uint64_t old_fragment;
	uint64_t new_fragment;
	int moving_directory;
	int error;

	/*
	 * Copies only locked inode state and keeps a single image for identical
	 * parents.
	 */

	/* Takes the mount and the two directory images the rename touches. */
	ms = state(old_directory->i_mount);
	if (!ms->writable)
		return EROFS;
	kern_memcpy(&group->old_image, info(old_directory),
	       sizeof(group->old_image));
	kern_memcpy(&group->new_image, info(new_directory),
	       sizeof(group->new_image));
	old_image = &group->old_image.inode;

	/* A rename that stays inside one directory edits a single image. */
	if (old_directory == new_directory)
		new_image = old_image;
	else
		new_image = &group->new_image.inode;

	moving_directory = source->i_type == INODE_DIR;

	/* Validates all link transitions before editing namespace bytes. */
	if (source->i_linkcount == 0 ||
	    (target != NULL && target->i_linkcount == 0)) {
		/* Failed. */
		return EIO;
	}

	/* A directory that moves takes its parent link with it. */
	if (moving_directory && old_directory != new_directory) {
		/* A parent with no links left cannot lose another one. */
		if (old_image->i_linkcount == 0)
			return EIO;

		/* Refuses a link count the new parent cannot hold. */
		if (target == NULL && new_image->i_linkcount == UINT16_MAX)
			return EMLINK;
		old_image->i_linkcount--;

		/* The new parent gains the link the moved directory brings. */
		if (target == NULL)
			new_image->i_linkcount++;
	} else if (moving_directory && target != NULL) {
		/* A parent with no links left cannot lose another one. */
		if (old_image->i_linkcount == 0)
			return EIO;
		old_image->i_linkcount--;
	}

	/* A replaced inode loses the link the old name held. */
	if (target != NULL) {
		kern_memcpy(&group->target_image, info(target),
		       sizeof(group->target_image));

		/* A replaced directory also loses its own parent link. */
		if (moving_directory)
			group->target_image.inode.i_linkcount = 0;
		else
			group->target_image.inode.i_linkcount--;
	}

	/*
	 * Removes the old name first so a full same-parent directory can reuse
	 * its space.
	 */

	/* The blocks the old and the new name live in, through the direct or the indirect blocks. */
	error = dir_block_fragment(old_directory, group->old_index, &old_fragment);
	if (error == 0)
		error = dir_block_fragment(new_directory, group->new_index, &new_fragment);
	if (error != 0)
		return error;
	if (old_fragment == 0 || new_fragment == 0)
		return EIO;

	/* Stages the block the old name lives in. */
	error = metadata_image_get(&group->images,
				   old_fragment, &old_block);
	if (error != 0)
		return error;

	/* Removes the old name from that block. */
	error = directory_image_change(old_image, old_block, group->old_index,
				       old_name, (uint32_t)source->i_ino, 0, 0);
	if (error != 0)
		return error;

	/* Stages the block the new name lives in. */
	error = metadata_image_get(&group->images,
				   new_fragment, &new_block);
	if (error != 0)
		return error;

	/* Points the existing entry at the inode being renamed. */
	if (target != NULL) {
		error = directory_image_change(new_image,
					       new_block,
					       group->new_index,
					       new_name,
					       (uint32_t)target->i_ino,
					       (uint32_t)source->i_ino,
					       dir_type(source->i_type));
	} else {
		error = directory_image_insert(new_image,
					       new_name,
					       source,
					       new_block,
					       group->new_index);
	}
	if (error != 0)
		return error;

	/*
	 * Reparents a moved directory in the same transaction as its visible
	 * names.
	 */
	if (moving_directory && old_directory != new_directory) {
		/*
		 * Stages the block the moved directory keeps its parent link
		 * in.
		 */
		error = metadata_image_get(&group->images, info(source)->direct[0], &child_block);
		if (error != 0)
			return error;

		/* Repoints that parent link at the new parent. */
		error = directory_image_change(source,
					       child_block,
					       0,
					       &dotdot,
					       (uint32_t)old_directory->i_ino,
					       (uint32_t)new_directory->i_ino,
					       4);
		if (error != 0)
			return error;
	}

	/*
	 * Merges all changed dinodes without reloading shared physical blocks.
	 */

	/* Stages the old parent inode with its new link count. */
	error = metadata_image_inode(&group->images, old_image);
	if (error != 0)
		return error;

	/* Stages the new parent as well when it is a different inode. */
	if (new_image != old_image) {
		/* Stages the new parent inode with its new link count. */
		error = metadata_image_inode(&group->images, new_image);
		if (error != 0)
			return error;
	}

	/* Stages the replaced inode with its new link count. */
	if (target != NULL) {
		/* Stages the replaced inode with its new link count. */
		error = metadata_image_inode(&group->images,
					     &group->target_image.inode);
		if (error != 0)
			return error;
	}

	error = metadata_group_commit(old_directory->i_mount,
				      group->images.extents,
				      group->images.count,
				      NULL,
				      &group->outcome);

	/*
	 * Publishes only the live fields whose persistent images are proven
	 * committed.
	 */
	if (group->outcome.committed) {
		old_directory->i_size = old_image->i_size;
		old_directory->i_linkcount = old_image->i_linkcount;
		new_directory->i_size = new_image->i_size;
		new_directory->i_linkcount = new_image->i_linkcount;

		/* Publishes the replaced inode as the group committed it. */
		if (target != NULL) {
			target->i_linkcount = group->target_image.inode.i_linkcount;

			/* A replaced inode with no links left is retired. */
			if (target->i_linkcount == 0)
				target->i_flags |= INODE_DEAD;
		}
	}

	/*
	 * Preserves an error even when recovery establishes that the rename
	 * committed.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Finds the block the old name is in and the block the new name goes into,
 * adding the new directory's next block when every block of it is full.
 *
 * The inodes' locks are held and the mount's is not.  A rename inside one
 * full directory reuses the old name's block: the old name leaves room there.
 */
static int
rename_blocks_prepare(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	struct inode *target,
	struct ufs_rename_group *group)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	uint8_t *scratch;
	uint64_t fragment;
	uint32_t offset;
	uint32_t previous;
	uint32_t number;
	int grow;
	int handled;
	int error;

	/* Takes the staging the blocks are read into. */
	ms = state(old_directory->i_mount);
	ui = info(new_directory);
	scratch = kern_malloc(ms->super.bsize);
	if (scratch == NULL)
		return ENOMEM;

	/* Finds the block the old name is in. */
	grow = 0;
	error = dir_find_record(old_directory, old_name, scratch, &group->old_index, &offset, &previous, &number);

	/* A replaced name keeps its block; a new one is given a block. */
	if (error == 0 && target != NULL) {
		error = dir_find_record(new_directory, new_name, scratch, &group->new_index, &offset, &previous, &number);
	} else if (error == 0) {
		error = directory_insert_block(new_directory, new_name, scratch, &group->new_index, &grow);

		/* A full directory the name stays in takes it where it was. */
		if (error == ENOSPC && old_directory == new_directory) {
			group->new_index = group->old_index;
			error = 0;
		}
	}

	/* Gives the staging back. */
	kern_free(scratch);

	/* Adds the next block when the new name starts it and it is not there yet. */
	if (error == 0 && grow && group->new_index < UFS_NDADDR &&
	    ui->direct[group->new_index] == 0) {
		error = directory_backing_group(new_directory, &handled);
		if (error == 0 && !handled)
			error = EOPNOTSUPP;
	} else if (error == 0 && grow) {
		/* A block past the direct blocks is added through the indirect blocks. */
		error = dir_block_fragment(new_directory, group->new_index, &fragment);
		if (error == 0 && fragment == 0)
			error = dir_grow_mapped(new_directory, group->new_index, &fragment);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Owns unique inode locks, exact image capacity and rename cache publication.
 */
static int
rename_group(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	struct inode *source,
	struct inode *target,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_rename_group *group;
	struct ufs_inode_info *ui;
	struct inode *locks[4];
	uint64_t fragments[6];
	size_t bytes;
	unsigned count;
	unsigned unique;
	unsigned lock_count;
	unsigned n;
	unsigned j;
	int error;

	/*
	 * Declines unsupported backing before admission and never falls back on
	 * errno.
	 */
	ms = state(old_directory->i_mount);
	*handled = 0;

	/* Takes the private inode the directory block pointer lives in. */
	ui = info(new_directory);

	/* A volume without a journal renames one step at a time. */
	if (!ms->journal_enabled || ui->direct[0] == 0)
		return 0;

	*handled = 1;
	/* Refuses a rename whose ends are the directories themselves. */
	if (source == old_directory || source == new_directory ||
	    target == old_directory || target == new_directory) {
		/* Failed. */
		return EINVAL;
	}

	/*
	 * Counts distinct blocks so shared dinodes do not unnecessarily exhaust
	 * a slot.
	 */
	/*
	 * The blocks of the two names are chosen once the inodes are locked,
	 * so they are counted as two blocks no inode shares.
	 */
	fragments[0] = UINT64_MAX;
	fragments[1] = UINT64_MAX - 1U;
	fragments[2] = inode_fragment(old_directory);
	fragments[3] = inode_fragment(new_directory);

	/* Counts the blocks the rename touches, before removing duplicates. */
	count = 4;
	if (source->i_type == INODE_DIR && old_directory != new_directory)
		fragments[count++] = info(source)->direct[0];

	/* A replaced inode adds its own block to that count. */
	if (target != NULL)
		fragments[count++] = inode_fragment(target);
	unique = 0;

	/*
	 * Deduplicates the bounded footprint before allocating any private
	 * image.
	 */
	for (n = 0; n < count; n++) {
		/* Counts the blocks the rename actually touches. */
		for (j = 0; j < n; j++) {
			/* A block already counted is not staged twice. */
			if (fragments[j] == fragments[n])
				break;
		}

		/* This block is one the rename has not seen yet. */
		if (j == n)
			unique++;
	}

	/* Sizes the staging from the blocks it will hold. */
	bytes = unique * ms->super.bsize;
	if (ms->journal.sector_count <= 2U ||
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		*handled = 0;
		/* Succeeded. */
		return 0;
	}

	/* Allocates the operation and its exact private block storage. */

	/* Takes the staging the whole rename is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	metadata_images_init(&group->images, old_directory->i_mount,
			     group->memory, bytes);
	locks[0] = old_directory;

	/* Locks the inodes the rename changes, in a fixed order. */
	lock_count = 1;
	if (new_directory != old_directory)
		locks[lock_count++] = new_directory;
	locks[lock_count++] = source;

	/* A replaced inode that is not the source is locked as well. */
	if (target != NULL && target != source)
		locks[lock_count++] = target;

	/*
	 * Retains namespace exclusion from the caller while locking each inode
	 * once.
	 */
	for (n = 0; n < lock_count; n++)
		mutex_lock(&locks[n]->i_lock);

	/* Finds the blocks of both names, adding one when the new name needs it. */
	error = rename_blocks_prepare(old_directory, old_name, new_directory, new_name, target, group);

	/* Renames the name with every inode of the rename held. */
	if (error == 0) {
		mutex_lock(&ms->lock);
		error = rename_group_locked(old_directory,
					    old_name,
					    new_directory,
					    new_name,
					    source,
					    target,
					    group);
		mutex_unlock(&ms->lock);
	}

	/*
	 * Releases inode ownership before cache publication, including error
	 * outcomes.
	 */
	while (lock_count != 0)
		mutex_unlock(&locks[--lock_count]->i_lock);

	/* A group that could not be assembled leaves nothing behind. */
	if (error != 0 &&
	    (group->outcome.committed || group->outcome.uncertain)) {
		namecache_remove(old_directory, old_name);
		namecache_remove(new_directory, new_name);
		inode_dir_changed(old_directory);

		/* Releases the second directory when the two differ. */
		if (new_directory != old_directory)
			inode_dir_changed(new_directory);

		/*
		 * A directory that moved has its parent link changed as well.
		 */
		if (source->i_type == INODE_DIR &&
		    old_directory != new_directory)
			inode_dir_changed(source);
	}

	kern_free(group->memory);
	kern_free(group);

	/*
	 * Returns the original transaction result after releasing transient
	 * ownership.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Publishes a prepared zero-link child and its parent name in one redo group.
 */
static int
creation_group_locked(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	struct ufs_link_group *group,
	uint32_t index)
{
	struct ufs_mount_state *ms;
	uint64_t fragment;
	mode_t kind;
	int error;
	int is_directory;

	/*
	 * Rejects stale identities before editing either private dinode.
	 */

	/* Takes the mount the creation runs against. */
	ms = state(directory->i_mount);
	if (!ms->writable)
		return EROFS;

	/* The stored mode this kind of file is written to disk as. */
	kind = inode_type_mode(target->i_type);

	/* A name can only be added to something that is a directory. */
	if (directory->i_type != INODE_DIR)
		return EIO;	/* Failed. */

	/* A target a name already points at is not a fresh inode. */
	if (target->i_linkcount != 0)
		return EIO;	/* Failed. */

	/* Nor is the root, nor a number the on-disk record could not hold. */
	if (target->i_ino <= UFS_ROOT_INO || target->i_ino > UINT32_MAX)
		return EIO;	/* Failed. */

	/* A kind with no stored mode could not be written to the volume. */
	if (kind == 0)
		return EIO;	/* Failed. */

	/* And the parent has to have the block the name goes into. */
	error = dir_block_fragment(directory, index, &fragment);
	if (error != 0)
		return error;
	if (fragment == 0)
		return EIO;	/* Failed. */

	/* A new directory brings a link to its parent with it. */
	is_directory = target->i_type == INODE_DIR;
	if (is_directory && directory->i_linkcount == UINT16_MAX)
		return EMLINK;

	/*
	 * Keeps all prepared content while changing only the final link
	 * relationship.
	 */
	kern_memcpy(&group->directory_image, info(directory),
	       sizeof(group->directory_image));
	kern_memcpy(&group->target_image, info(target), sizeof(group->target_image));
	group->target_image.inode.i_linkcount = is_directory ? 2 : 1;

	/* A new directory starts with the two links it names itself by. */
	if (is_directory)
		group->directory_image.inode.i_linkcount++;

	/* Stages the block the new name goes into. */
	error = metadata_image_get(&group->images, fragment,
				   &group->directory);
	if (error != 0)
		return error;

	/* Writes the new name into that block. */
	error = directory_image_insert(&group->directory_image.inode, name,
				       target, group->directory, index);
	if (error != 0)
		return error;

	/*
	 * Merges shared parent and child slots before issuing any home
	 * mutation.
	 */

	/* Stages the parent inode with its new link count. */
	error = metadata_image_inode(&group->images,
				     &group->directory_image.inode);
	if (error != 0)
		return error;

	/* Stages the new inode itself. */
	error = metadata_image_inode(&group->images,
				     &group->target_image.inode);
	if (error != 0)
		return error;
	error = metadata_group_commit(directory->i_mount, group->images.extents,
				      group->images.count, NULL,
				      &group->outcome);

	/*
	 * Reflects a proven publication even when its checkpoint returned an
	 * error.
	 */
	if (group->outcome.committed) {
		directory->i_size = group->directory_image.inode.i_size;
		directory->i_linkcount =
			group->directory_image.inode.i_linkcount;
		target->i_linkcount = group->target_image.inode.i_linkcount;
	}

	/* Returns the original I/O result separately from durable ownership. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Owns initial parent backing and private final publication under namespace
 * exclusion.
 */
static int
creation_group(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	struct ufs_transaction_outcome *outcome)
{
	struct ufs_mount_state *ms;
	struct ufs_link_group *group;
	uint32_t index;
	size_t bytes;
	int error;

	/*
	 * Establishes an unambiguous unpublished outcome before allocating
	 * resources.
	 */
	kern_memset(outcome, 0, sizeof(*outcome));

	/* Refuses a creation whose parent and target are the same inode. */
	if (directory == target || directory->i_mount != target->i_mount)
		return EINVAL;
	ms = state(directory->i_mount);

	/* Sizes the staging from the images the group will hold. */
	bytes = 3U * ms->super.bsize;
	if (!ms->journal_enabled || ms->journal.sector_count <= 2U ||
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		/* Failed. */
		return EOPNOTSUPP;
	}

	/* Takes the staging the whole creation is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	/*
	 * Prepares recoverable empty parent backing before publishing the new
	 * name.
	 */
	metadata_images_init(&group->images, directory->i_mount, group->memory,
			     bytes);
	mutex_lock(&directory->i_lock);

	/* Chooses the block the name goes into, adding one when all are full. */
	error = directory_insert_prepare(directory, name, &index);
	if (error == 0) {
		mutex_lock(&target->i_lock);
		mutex_lock(&ms->lock);
		error = creation_group_locked(directory, name, target, group, index);
		mutex_unlock(&ms->lock);
		mutex_unlock(&target->i_lock);
	}

	mutex_unlock(&directory->i_lock);

	*outcome = group->outcome;

	/*
	 * Invalidates stale names when the generic caller cannot report
	 * success.
	 */
	if (error != 0 && (outcome->committed || outcome->uncertain)) {
		namecache_remove(directory, name);
		inode_dir_changed(directory);
	}

	kern_free(group->memory);
	kern_free(group);

	/*
	 * Preserves the admitted error without falling back to independent
	 * writes.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Finishes all grouped creation kinds without discarding a possibly named
 * child.
 */
static int
creation_publish(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target,
	struct inode **result)
{
	struct ufs_transaction_outcome outcome;
	int error;

	/* Returns ownership to the generic successful-creation wrapper. */
	*result = NULL;

	/* Publishes the whole creation as one journal group. */
	error = creation_group(directory, name, target, &outcome);
	if (error == 0) {
		*result = target;
		/* Succeeded. */
		return 0;
	}

	/*
	 * Leaves committed or unresolved names for ordinary lifetime and mount
	 * recovery.
	 */
	if (outcome.committed || outcome.uncertain) {
		detach_new_socket_special(target);
		inode_release(target);

		/* Failed. */
		return error;
	}

	/*
	 * Reclaims only a child whose name publication was definitely not
	 * admitted.
	 */

	/* Reports the failure. */
	error = discard_new_inode_after_error(
		target, target->i_type == INODE_DIR, error);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

static int
ufs_create(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	struct inode *existing;
	struct inode *inode;
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	*result = NULL;
	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;
	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Refuses a name the directory already holds. */
	error = ufs_lookup(directory, name, &existing);
	if (error == 0) {
		inode_release(existing);
		error = EEXIST;
		goto out;
	}
	if (error != ENOENT)
		goto out;

	/* Creates the inode the new name will refer to. */
	error = new_inode(directory, request, 1, &inode);
	if (error)
		goto out;

	/* A grouped creation has already published the name as well. */
	if (inode->i_linkcount == 0) {
		error = creation_publish(directory, name, inode, result);
		goto out;
	}

	/* Writes the entry that names the new inode. */
	error = dir_add(directory, name, (uint32_t)inode->i_ino, 8);
	if (error) {
		error = discard_new_inode_after_error(inode, 0, error);
		goto out;
	}

	*result = inode;
out:

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Creates a directory. */
static int
ufs_mkdir(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int cleanup;
	int name_removed;
	struct inode *existing;
	struct inode *inode;
	struct componentname dot = {".", 1, 0}, dotdot = {"..", 2, 0};
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	uint32_t removed;
	nlink_t old_directory_links;
	int error;
	int rollback_error;

	ms = state(directory->i_mount);
	removed = 0;

	*result = NULL;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Refuses a name the directory already holds. */
	error = ufs_lookup(directory, name, &existing);
	if (error == 0) {
		inode_release(existing);
		error = EEXIST;
		goto out;
	}
	if (error != ENOENT)
		goto out;

	/* Creates the inode, with the two links every directory starts with. */
	error = new_inode(directory, request, 2, &inode);
	if (error)
		goto out;

	/* Writes the entry that names the new directory itself. */
	error = dir_add(inode, &dot, (uint32_t)inode->i_ino, 4);

	if (error == 0)
		error = dir_add(inode, &dotdot, (uint32_t)directory->i_ino, 4);

	if (error == 0 && inode->i_linkcount == 0) {
		error = creation_publish(directory, name, inode, result);
		goto out;
	}

	if (error == 0)
		error = dir_add(directory, name, (uint32_t)inode->i_ino, 4);

	if (error) {
		error = discard_new_inode_after_error(inode, 1, error);
		goto out;
	}

	mutex_lock(&directory->i_lock);

	old_directory_links = directory->i_linkcount;
	directory->i_linkcount++;
	error = persist_inode(directory);

	mutex_unlock(&directory->i_lock);

	/* Publishes the new directory in its parent. */
	if (error == 0) {
		*result = inode;
	} else {
		name_removed = 0;

		/*
		 * Takes the name back out when the parent could not be
		 * published.
		 */
		rollback_error = dir_remove(directory, name, &removed);
		if (rollback_error == 0) {
			name_removed = 1;

			/*
			 * The entry that was removed was not the one just
			 * created.
			 */
			if (removed != (uint32_t)inode->i_ino)
				rollback_error = EIO;

			/* Puts the parent's link count back as well. */
			mutex_lock(&directory->i_lock);
			directory->i_linkcount = old_directory_links;
			if (rollback_error == 0)
				rollback_error = persist_inode(directory);
			mutex_unlock(&directory->i_lock);
		}

		/*
		 * A name that could not be removed leaves the volume
		 * unwritable.
		 */
		if (!name_removed) {
			stop_writing(directory->i_mount, "the name of a failed new directory could not be removed", rollback_error);
			inode_release(inode);
		} else {
			/*
			 * Undoes the creation now that nothing names the inode.
			 */
			cleanup = discard_new_inode(inode, 1);
			if (rollback_error == 0 && cleanup != 0)
				rollback_error = cleanup;
			if (rollback_error != 0)
				stop_writing(directory->i_mount, "a failed new directory could not be undone", rollback_error);
		}
		if (rollback_error != 0)
			error = rollback_error;
	}

out:

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Creates a device, socket or named pipe. */
static int
ufs_mknod(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	struct inode *existing;
	struct inode *inode;
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	/* A call that names no request has nothing to create. */
	if (request == NULL)
		return EOPNOTSUPP;	/* Failed. */

	/* Only these four kinds of node are made through this entry point. */
	if (request->type != INODE_FIFO && request->type != INODE_SOCKET &&
	    request->type != INODE_CHAR && request->type != INODE_BLOCK)
		return EOPNOTSUPP;	/* Failed. */
	*result = NULL;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Refuses a name the directory already holds. */
	error = ufs_lookup(directory, name, &existing);
	if (error == 0) {
		inode_release(existing);
		error = EEXIST;
		goto out;
	}
	if (error != ENOENT)
		goto out;

	/* Creates the inode the new name will refer to. */
	error = new_inode(directory, request, 1, &inode);
	if (error != 0)
		goto out;

	/* A grouped creation has already published the name as well. */
	if (inode->i_linkcount == 0) {
		error = creation_publish(directory, name, inode, result);
		goto out;
	}

	/* Writes the entry that names the new inode. */
	error = dir_add(directory, name, (uint32_t)inode->i_ino,
			dir_type(request->type));
	if (error != 0) {
		error = discard_new_inode_after_error(inode, 0, error);
		goto out;
	}

	*result = inode;
out:

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Removes a name that does not belong to a directory. */
static int
ufs_unlink(
	struct inode *directory,
	const struct componentname *name)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	struct inode *target;
	uint32_t number;
	int error;
	int rollback_error;
	int removed;
	int handled;
	nlink_t old_links;
	unsigned old_flags;

	/* Starts with nothing taken and nothing to put back. */
	ms = state(directory->i_mount);
	target = NULL;
	number = 0;
	removed = 0;
	old_links = 0;
	old_flags = 0;

	/* Waits while the reclaim worker has too much left from earlier unlinks. */
	error = j3_reclaim_backpressure(ms);
	if (error != 0)
		return error;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Resolves the name being removed. */
	error = ufs_lookup(directory, name, &target);
	if (error)
		goto out;

	/* Refuses a name that is a directory. */
	if (target->i_type == INODE_DIR) {
		error = EISDIR;
		goto out;
	}

	/* Takes the reclaim worker's entry for an inode about to lose its last link. */
	if (target->i_linkcount <= 1) {
		error = j3_reclaim_reserve(ms, target);
		if (error != 0)
			goto out;
	}

	error = remove_group(directory, name, target, &handled);

	/* The journal path has already carried the removal out. */
	if (handled)
		goto out;

	old_links = target->i_linkcount;
	old_flags = target->i_flags;

	/* Takes the name out of its directory. */
	error = dir_remove(directory, name, &number);
	if (error == 0) {
		removed = 1;
		mutex_lock(&target->i_lock);

		/* An inode with no links left is reclaimed. */
		if (target->i_linkcount == 0) {
			error = EIO;
		} else {
			target->i_linkcount--;
			error = persist_inode(target);

			/* An inode with no links left is reclaimed. */
			if (target->i_linkcount == 0)
				target->i_flags |= INODE_DEAD;
		}

		mutex_unlock(&target->i_lock);
	}

	/* Puts the name back when the inode could not be published. */
	if (error != 0 && removed) {
		mutex_lock(&target->i_lock);
		target->i_linkcount = old_links;
		target->i_flags = old_flags;
		rollback_error = persist_inode(target);
		mutex_unlock(&target->i_lock);
		if (rollback_error == 0) {
			rollback_error = dir_add(directory, name, number,
						 dir_type(target->i_type));
		}
		if (rollback_error != 0)
			stop_writing(directory->i_mount, "a failed unlink could not be undone", rollback_error);
	}

out:
	j3_reclaim_unreserve(target);
	inode_release(target);

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Asks whether a directory holds anything but dot and dot-dot. */
static int
directory_empty(
	struct inode *directory)
{
	off_t cursor = 0;
	uint32_t number;
	uint8_t type;
	char name[NAME_MAX + 1U];
	int dot;
	int dotdot;
	int error;

	/* Walks the directory looking for anything but dot and dot-dot. */
	for (;;) {
		/* Reads the next entry the directory holds. */
		error = next_dirent(directory, &cursor, &number, &type, name, NULL);
		if (error != 0)
			break;

		/* Compares the name against the two every directory carries. */
		dot = kern_strcmp(name, ".");
		dotdot = kern_strcmp(name, "..");

		/* Any other name means the directory still holds something. */
		if (dot != 0 && dotdot != 0)
			return 0;
	}

	/*
	 * Succeeded: nothing of that name is present, which is what was asked.
	 */
	if (error == ENOENT)
		return 1;

	/* Failed: the search itself did not finish. */
	return -error;
}

/* Removes an empty directory. */
static int
ufs_rmdir(
	struct inode *directory,
	const struct componentname *name)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	struct inode *target;
	uint32_t number;
	int dot;
	int empty;
	int error;
	int rollback_error;
	int removed;
	int handled;
	nlink_t old_target_links;
	nlink_t old_directory_links;
	unsigned old_target_flags;

	/* Starts with nothing taken and nothing to put back. */
	ms = state(directory->i_mount);
	target = NULL;
	number = 0;
	removed = 0;
	old_target_links = 0;
	old_directory_links = 0;
	old_target_flags = 0;

	/* Asks whether the name is the directory itself or its parent. */
	dot = name_is_dot(name);

	/* Refuses to remove the directory itself or its parent link. */
	if (dot)
		return EINVAL;
	/* Waits while the reclaim worker has too much left from earlier unlinks. */
	error = j3_reclaim_backpressure(ms);
	if (error != 0)
		return error;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Resolves the name being removed. */
	error = ufs_lookup(directory, name, &target);
	if (error)
		goto out;

	/* Refuses a name that is not a directory. */
	if (target->i_type != INODE_DIR) {
		error = ENOTDIR;
		goto out;
	}

	/* Asks whether the directory still holds anything. */
	empty = directory_empty(target);
	if (empty <= 0) {
		if (empty == 0) {
			/* The directory still holds names of its own. */
			error = ENOTEMPTY;
		} else {
			/* The scan failed, reporting its error negated. */
			error = -empty;
		}

		goto out;
	}

	/* Takes the reclaim worker's entry for the directory about to lose its links. */
	error = j3_reclaim_reserve(ms, target);
	if (error != 0)
		goto out;

	error = remove_group(directory, name, target, &handled);

	/* The journal path has already carried the removal out. */
	if (handled)
		goto out;

	old_target_links = target->i_linkcount;
	old_target_flags = target->i_flags;
	old_directory_links = directory->i_linkcount;

	/* Takes the name out of its parent. */
	error = dir_remove(directory, name, &number);
	if (error == 0) {
		removed = 1;
		mutex_lock(&target->i_lock);
		target->i_linkcount = 0;
		target->i_flags |= INODE_DEAD;
		error = persist_inode(target);
		mutex_unlock(&target->i_lock);
		mutex_lock(&directory->i_lock);

		/* The parent loses the link the removed directory held. */
		if (directory->i_linkcount > 0)
			directory->i_linkcount--;

		/* Publishes the parent with its new link count. */
		if (error == 0)
			error = persist_inode(directory);

		mutex_unlock(&directory->i_lock);
	}

	/* A removal that failed puts both inodes and the name back. */
	if (error != 0 && removed) {
		mutex_lock(&target->i_lock);
		target->i_linkcount = old_target_links;
		target->i_flags = old_target_flags;
		rollback_error = persist_inode(target);
		mutex_unlock(&target->i_lock);
		mutex_lock(&directory->i_lock);
		directory->i_linkcount = old_directory_links;
		if (rollback_error == 0)
			rollback_error = persist_inode(directory);
		mutex_unlock(&directory->i_lock);
		if (rollback_error == 0)
			rollback_error = dir_add(directory, name, number, 4);
		if (rollback_error != 0)
			stop_writing(directory->i_mount, "a failed rmdir could not be undone", rollback_error);
	}

out:
	j3_reclaim_unreserve(target);
	inode_release(target);

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Renames or moves a name. */
static int
ufs_rename(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	unsigned flags)
{
	uint32_t ignored;
	uint8_t ignored_type;
	static const struct componentname dotdot = {"..", 2, 0};
	uint32_t old_parent;
	uint8_t old_parent_type;
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	struct inode *source;
	struct inode *target;
	uint32_t removed;
	uint32_t replaced;
	uint8_t replaced_type;
	nlink_t old_target_links;
	nlink_t old_old_directory_links;
	nlink_t old_new_directory_links;
	unsigned old_target_flags;
	int target_exists;
	int namespace_committed;
	int dotdot_changed;
	int old_dot;
	int new_dot;
	int difference;
	int restored;
	int persisted;
	int empty;
	int error;
	int rollback_error;
	int handled;

	/* Starts with nothing taken and nothing to put back. */
	ms = state(old_directory->i_mount);
	source = NULL;
	target = NULL;
	removed = 0;
	replaced = 0;
	replaced_type = 0;
	old_target_links = 0;
	old_old_directory_links = 0;
	old_new_directory_links = 0;
	old_target_flags = 0;
	target_exists = 0;
	namespace_committed = 0;
	dotdot_changed = 0;
	rollback_error = 0;

	/* Rejects a flag word this file system does not define. */
	if (flags != 0)
		return EINVAL;

	/* Refuses a rename that would cross file systems. */
	if (old_directory->i_mount != new_directory->i_mount)
		return EXDEV;

	/* Asks whether either name is the directory itself or its parent. */
	old_dot = name_is_dot(old_name);
	new_dot = name_is_dot(new_name);

	/* Refuses a rename of the directory itself or of its parent link. */
	if (old_dot || new_dot)
		return EINVAL;

	/* Compares the two names byte for byte; names of two lengths differ. */
	difference = 1;
	if (old_name->cn_namelen == new_name->cn_namelen) {
		difference = kern_memcmp(old_name->cn_nameptr, new_name->cn_nameptr,
				    old_name->cn_namelen);
	}

	/* Succeeded: renaming a name onto itself changes nothing. */
	if (old_directory == new_directory && difference == 0) {
		/* Succeeded. */
		return 0;
	}

	/* Waits while the reclaim worker has too much left from earlier unlinks. */
	error = j3_reclaim_backpressure(ms);
	if (error != 0)
		return error;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, old_directory->i_mount, J3_OP_RENAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Resolves the name being renamed. */
	error = ufs_lookup(old_directory, old_name, &source);
	if (error != 0)
		goto out;

	/* Resolves whatever the new name already refers to, if anything. */
	error = ufs_lookup(new_directory, new_name, &target);
	if (error == 0) {
		target_exists = 1;

		/* Succeeded: both names already refer to the same inode. */
		if (target->i_ino == source->i_ino) {
			error = 0;
			goto out;
		}

		/* A directory may only be renamed onto a directory. */
		if (source->i_type == INODE_DIR &&
		    target->i_type != INODE_DIR) {
			error = ENOTDIR;
			goto out;
		}

		/* A file may only be renamed onto a file. */
		if (source->i_type != INODE_DIR &&
		    target->i_type == INODE_DIR) {
			error = EISDIR;
			goto out;
		}

		/* A directory being replaced has to be empty first. */
		if (target->i_type == INODE_DIR) {
			/*
			 * Asks whether the directory that would be replaced is
			 * empty.
			 */
			empty = directory_empty(target);
			if (empty <= 0) {
				if (empty == 0) {
					/* It still holds names of its own. */
					error = ENOTEMPTY;
				} else {
					/* The scan failed, reported negated. */
					error = -empty;
				}

				goto out;
			}
		}
	} else if (error == ENOENT) {
		/* A name that is not there yet is what a rename wants. */
		error = 0;
	} else {
		goto out;
	}

	/* Takes the reclaim worker's entry for a replaced inode about to lose its last link. */
	if (target_exists &&
	    (target->i_type == INODE_DIR || target->i_linkcount <= 1)) {
		error = j3_reclaim_reserve(ms, target);
		if (error != 0)
			goto out;
	}

	/* Renames the name in one group, or reports that it could not. */
	error = rename_group(old_directory, old_name, new_directory, new_name,
			     source, target, &handled);

	/* The journal path has already carried the whole rename out. */
	if (handled)
		goto out;
	old_old_directory_links = old_directory->i_linkcount;
	old_new_directory_links = new_directory->i_linkcount;

	/* Takes the link counts the unwind below has to put back. */
	if (target_exists) {
		old_target_links = target->i_linkcount;
		old_target_flags = target->i_flags;
	}

	/* Drops the link the replaced directory held on its parent. */
	if (target_exists) {
		error = dir_replace(
			new_directory, new_name, (uint32_t)source->i_ino,
			dir_type(source->i_type), &replaced, &replaced_type);
	} else {
		error = dir_add(new_directory, new_name,
				(uint32_t)source->i_ino,
				dir_type(source->i_type));
	}
	if (error != 0)
		goto out;

	/* Takes the old name out of its directory. */
	error = dir_remove(old_directory, old_name, &removed);
	if (error != 0) {
		/* Puts the replaced entry back if the removal failed. */
		if (target_exists) {
			restored = dir_replace(new_directory, new_name,
					       replaced, replaced_type,
					       &ignored, &ignored_type);
		} else {
			restored = dir_remove(new_directory, new_name,
					      &ignored);
		}

		/* A name that stays in both places leaves the volume unwritable. */
		if (restored != 0)
			stop_writing(old_directory->i_mount, "a failed rename could not be undone", restored);

		goto out;
	}

	/* The entry that was removed was not the one being renamed. */
	if (removed != (uint32_t)source->i_ino) {
		error = EIO;
		stop_writing(old_directory->i_mount, "a failed rename could not be undone", error);
		goto out;
	}

	namespace_committed = 1;

	/*
	 * A directory that moved has to point its parent link at the new
	 * parent.
	 */
	if (source->i_type == INODE_DIR && old_directory != new_directory) {
		/* Repoints the parent link of the directory that moved. */
		error = dir_replace(source, &dotdot,
				    (uint32_t)new_directory->i_ino, 4,
				    &old_parent, &old_parent_type);
		if (error != 0)
			goto out;
		dotdot_changed = 1;
		(void)old_parent;
		(void)old_parent_type;
	}

	/* Gives the replaced inode its links back on the unwind path. */
	if (target_exists) {
		mutex_lock(&target->i_lock);

		/* A replaced directory also gets its parent link back. */
		if (target->i_type == INODE_DIR)
			target->i_linkcount = 0;
		else if (target->i_linkcount != 0)
			target->i_linkcount--;
		else
			error = EIO;
		if (error == 0)
			error = persist_inode(target);

		/* A replaced inode with no links left is retired. */
		if (target->i_linkcount == 0)
			target->i_flags |= INODE_DEAD;
		mutex_unlock(&target->i_lock);
	}

	/* A directory that moved changes the link counts of both parents. */
	if (error == 0 && source->i_type == INODE_DIR) {
		/* The old parent loses the link the moved directory held. */
		if (old_directory != new_directory) {
			mutex_lock(&old_directory->i_lock);

			/*
			 * Writes the old parent back with its new link count.
			 */
			if (old_directory->i_linkcount != 0)
				old_directory->i_linkcount--;
			error = persist_inode(old_directory);
			mutex_unlock(&old_directory->i_lock);
			if (error == 0) {
				mutex_lock(&new_directory->i_lock);
				new_directory->i_linkcount++;

				/*
				 * Publishes the replaced inode with its new
				 * link count.
				 */
				if (target_exists &&
				    target->i_type == INODE_DIR &&
				    new_directory->i_linkcount != 0)
					new_directory->i_linkcount--;
				error = persist_inode(new_directory);
				mutex_unlock(&new_directory->i_lock);
			}
		} else if (target_exists && target->i_type == INODE_DIR) {
			mutex_lock(&old_directory->i_lock);

			/*
			 * Writes the old parent back with its new link count.
			 */
			if (old_directory->i_linkcount != 0)
				old_directory->i_linkcount--;
			error = persist_inode(old_directory);
			mutex_unlock(&old_directory->i_lock);
		}
	}

out:
	if (error != 0 && namespace_committed) {
		/*
		 * Puts the parent link back when the rename could not be
		 * finished.
		 */
		if (dotdot_changed) {
			restored = dir_replace(source, &dotdot,
					       (uint32_t)old_directory->i_ino,
					       4, &ignored, &ignored_type);

			/* A failed restore leaves the volume unwritable. */
			if (restored != 0)
				rollback_error = EIO;
		}

		/*
		 * Puts the replaced entry back when the rename could not be
		 * finished.
		 */
		if (target_exists) {
			/* Puts the entry the rename had replaced back. */
			restored = dir_replace(new_directory, new_name,
					       (uint32_t)target->i_ino,
					       dir_type(target->i_type),
					       &ignored, &ignored_type);

			/* A failed restore leaves the volume unwritable. */
			if (restored != 0)
				rollback_error = EIO;
		} else {
			/* Takes the entry the rename had added away again. */
			restored = dir_remove(new_directory, new_name,
					      &ignored);

			/* A failed removal leaves the volume unwritable. */
			if (restored != 0)
				rollback_error = EIO;
		}

		/*
		 * Puts the old name back when the rename could not be finished.
		 */
		restored = dir_add(old_directory, old_name,
				   (uint32_t)source->i_ino,
				   dir_type(source->i_type));

		/* A failed restore leaves the volume unwritable. */
		if (restored != 0)
			rollback_error = EIO;

		/*
		 * Publishes the replaced inode as it stood before the rename.
		 */
		if (target_exists) {
			mutex_lock(&target->i_lock);
			target->i_linkcount = old_target_links;
			target->i_flags = old_target_flags;

			/* Writes the inode back as it stood before. */
			persisted = persist_inode(target);

			/* A failed write leaves the volume unwritable. */
			if (persisted != 0)
				rollback_error = EIO;

			mutex_unlock(&target->i_lock);
		}

		mutex_lock(&old_directory->i_lock);
		old_directory->i_linkcount = old_old_directory_links;

		/* Writes the directory back as it stood before. */
		persisted = persist_inode(old_directory);

		/* A failed write leaves the volume unwritable. */
		if (persisted != 0)
			rollback_error = EIO;

		mutex_unlock(&old_directory->i_lock);

		/* A rename across directories writes both of them back. */
		if (new_directory != old_directory) {
			mutex_lock(&new_directory->i_lock);
			new_directory->i_linkcount = old_new_directory_links;

			/* Writes the directory back as it stood before. */
			persisted = persist_inode(new_directory);

			/* A failed write leaves the volume unwritable. */
			if (persisted != 0)
				rollback_error = EIO;

			mutex_unlock(&new_directory->i_lock);
		}
		if (rollback_error != 0)
			stop_writing(old_directory->i_mount, "a failed rename could not be undone", rollback_error);
	}

	j3_reclaim_unreserve(target);
	inode_release(target);
	inode_release(source);

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Adds a second name for an inode that already has one. */
static int
ufs_link(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	struct inode *existing;
	uint32_t removed;
	int error;
	int rollback_error;
	int handled;

	/* Takes the mount state this call runs against. */
	ms = state(directory->i_mount);

	/* Refuses a link whose target is on another file system. */
	if (target == NULL || target->i_mount != directory->i_mount)
		return EXDEV;

	/* Refuses a link to a directory. */
	if (target->i_type == INODE_DIR)
		return EPERM;
	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	mutex_lock(&target->i_lock);

	/* Refuses a link the target link count could not hold. */
	if (target->i_linkcount == UINT16_MAX) {
		mutex_unlock(&target->i_lock);
		error = EMLINK;
		goto out;
	}

	mutex_unlock(&target->i_lock);

	/* Refuses a name the directory already holds. */
	error = ufs_lookup(directory, name, &existing);
	if (error == 0) {
		inode_release(existing);
		error = EEXIST;
		goto out;
	}
	if (error != ENOENT)
		goto out;

	/* Asks whether the journal path has already carried the link out. */
	error = link_group(directory, name, target, &handled);
	if (handled)
		goto out;

	/* Writes the entry that names the target. */
	error = dir_add(directory, name, (uint32_t)target->i_ino,
			dir_type(target->i_type));
	if (error == 0) {
		/*
		 * The count is raised and written under the inode's lock, so
		 * that no write of the inode in between can put the old count
		 * back on disk.  It stays raised when the write succeeds and
		 * is taken back, with the name, when it fails.
		 */
		mutex_lock(&target->i_lock);
		target->i_linkcount++;
		error = persist_inode(target);
		if (error != 0)
			target->i_linkcount--;
		mutex_unlock(&target->i_lock);
		if (error != 0) {
			mutex_lock(&target->i_lock);
			rollback_error = persist_inode(target);
			mutex_unlock(&target->i_lock);
			if (rollback_error == 0) {
				rollback_error =
					dir_remove(directory, name, &removed);
			}
			if (rollback_error != 0)
				stop_writing(directory->i_mount, "a failed link could not be undone", rollback_error);
		}
	}

out:

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes a link's target into a block of its own without the group commit:
 * for a volume without a journal, or one whose journal cannot hold the group.
 */
static int
symlink_block_ungrouped(
	struct inode *directory,
	struct inode *inode,
	const char *target,
	size_t length)
{
	struct ufs_mount_state *ms;
	uint8_t *ufs_block;
	int error;

	ms = state(directory->i_mount);

	/* Takes the block the target is written to, zero filled; the namespace lock is held. */
	ufs_block = scratch_take(ms, UFS_STAGE_DIRECTORY, 1);

	/* Allocates the block, charged to the owner of the link. */
	error = allocate_block(directory->i_mount, inode->i_uid,
			       inode->i_gid, &info(inode)->direct[0]);
	if (error != 0) {
		scratch_give(ms, UFS_STAGE_DIRECTORY);
		return error;
	}

	/*
	 * Counts the block and the size before anything can fail: the encoder
	 * decides from the size whether the inode holds the target or names a
	 * block, and a discard writes the inode as it is in memory, so
	 * without them the block pointer would not reach the disk and a crash
	 * would leak the block.
	 */
	info(inode)->blocks += ms->super.bsize / UFS_SECTOR_SIZE;
	inode->i_size = (off_t)length;

	/*
	 * Writes the target; on the disk the inode names the block only
	 * afterwards (in memory it holds the pointer from the allocation on).
	 */
	kern_memcpy(ufs_block, target, length);
	error = write_block(directory->i_mount, info(inode)->direct[0],
			    ufs_block);
	scratch_give(ms, UFS_STAGE_DIRECTORY);
	return error;
}

/* Creates a symbolic link. */
static int
ufs_symlink(
	struct inode *directory,
	const struct componentname *name,
	const char *target,
	const struct inode_creation_request *request,
	struct inode **result)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	struct inode *existing;
	struct inode *inode;
	size_t length;
	int long_target;
	int handled;
	int error;

	ms = state(directory->i_mount);
	length = kern_strlen(target);

	/* Refuses a target that no single block of this volume could hold. */
	if (length >= ms->super.bsize || length > KERN_PATH_BUFFER_BYTES - 1U) {
		/* Failed. */
		return ENAMETOOLONG;
	}

	/* A target the inode cannot hold is written to a block of its own. */
	long_target = length > ms->super.maxsymlinklen || length > 120U;

	*result = NULL;

	/* Begins the operation, before any lock of the volume: its writes go into one transaction. */
	error = j3_op_begin(ms, directory->i_mount, J3_OP_NAME, &op);
	if (error != 0)
		return error;

	namespace_enter(ms);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		error = EROFS;
		goto out;
	}

	/* Refuses a name the directory already holds. */
	error = ufs_lookup(directory, name, &existing);
	if (error == 0) {
		inode_release(existing);
		error = EEXIST;
		goto out;
	}
	if (error != ENOENT)
		goto out;

	/* Creates the inode the link will be stored in. */
	error = new_inode(directory, request, 1, &inode);
	if (error)
		goto out;

	/* A short target is kept in the inode itself. */
	if (!long_target) {
		inode->i_size = (off_t)length;
		kern_memcpy(info(inode)->shortlink, target, length);
	} else {
		/*
		 * A journalled volume takes the block, the target and the
		 * inode that names them in one commit, as a directory's first
		 * block is: separate commits could leave the block allocated
		 * with no inode naming it after a crash.
		 */
		handled = 0;
		error = initial_block_group(inode, UFS_INITIAL_SYMLINK,
					    (const uint8_t *)target, length,
					    &handled);
		if (handled) {
			if (error != 0) {
				error = discard_new_inode_after_error(inode, 0,
								      error);
				goto out;
			}
		} else {
			error = symlink_block_ungrouped(directory, inode,
							target, length);
			if (error != 0) {
				error = discard_new_inode_after_error(inode, 0,
								      error);
				goto out;
			}
		}
	}

	/* Publishes the inode with the target written into it. */
	error = persist_inode(inode);
	if (error == 0 && inode->i_linkcount == 0) {
		error = creation_publish(directory, name, inode, result);
		goto out;
	}
	if (error == 0)
		error = dir_add(directory, name, (uint32_t)inode->i_ino, 10);
	if (error) {
		error = discard_new_inode_after_error(inode, 0, error);
		goto out;
	}

	*result = inode;

out:

	namespace_leave(ms);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes at a position of an inode's own content. */
static ssize_t
pwrite_inode(
	struct inode *inode,
	const void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t written;

	/* Writes through a context of its own. */
	written = pwrite_inode_context(inode, buffer, length, offset, NULL);

	/* Reports how many bytes were written. */
	return written;
}

/* Reads at the file position and advances it. */
static ssize_t
ufs_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	ssize_t n;

	n = pread_inode(file->f_inode, buffer, length, file->f_offset);

	/* A read that moved bytes advances the file offset. */
	if (n > 0)
		file->f_offset += n;

	/* Reports how many bytes were read. */
	return n;
}

/* Reads at a position, without moving the file position. */
static ssize_t
ufs_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t read_bytes;

	/* Reads at the offset the caller named. */
	read_bytes = pread_inode(file->f_inode, buffer, length, offset);

	/* Reports how many bytes were read. */
	return read_bytes;
}

/* Writes at the file position and advances it. */
static ssize_t
ufs_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	ssize_t n;

	n = pwrite_inode(file->f_inode, buffer, length, file->f_offset);

	/* A write that moved bytes advances the file offset. */
	if (n > 0)
		file->f_offset += n;

	/* Reports how many bytes were written. */
	return n;
}

/* Writes at a position, without moving the file position. */
static ssize_t
ufs_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t written;

	/* Writes at the offset the caller named. */
	written = pwrite_inode(file->f_inode, buffer, length, offset);

	/* Reports how many bytes were written. */
	return written;
}

/* Writes at a position in the caller's ordering context. */
static ssize_t
ufs_pwrite_context(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned flags,
	const struct ucred *credential,
	const struct io_context *context)
{
	ssize_t written;
	int error;

	(void)flags;
	(void)credential;

	/* Refuses a context this write could not run under. */
	error = io_context_validate(context);
	if (error != 0)
		return -error;

	/* Writes at the offset the caller named. */
	written = pwrite_inode_context(file->f_inode,
				       buffer,
				       length,
				       offset,
				       context);

	/* Reports how many bytes were written. */
	return written;
}

/* Reads the next directory entry. */
static int
ufs_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	uint32_t number;
	uint8_t type;
	char name[NAME_MAX + 1U];
	struct componentname component;
	int hidden;
	int error = next_dirent(file->f_inode,
				&file->f_offset,
				&number,
				&type,
				name,
				file->f_readdir_window);

	/* Steps over the journal file, which the volume keeps to itself. */
	if (error == 0) {
		component.cn_nameptr = name;
		component.cn_namelen = kern_strlen(name);
		component.cn_flags = 0;
		hidden = j3_hidden(file->f_inode, &component);
		if (hidden) {
			error = next_dirent(file->f_inode,
					    &file->f_offset,
					    &number,
					    &type,
					    name,
					    file->f_readdir_window);
		}
	}

	/* Succeeded: the walk reached the end of the directory. */
	if (error == ENOENT) {
		*eof = 1;

		/* Succeeded. */
		return 0;
	}

	/* Failed: reports why the entry could not be read. */
	if (error)
		return error;

	/* Renders the record as the entry the caller reads. */
	kern_memset(entry, 0, sizeof(*entry));
	entry->d_ino = number;

	/* The type byte of a record has its own encoding. */
	switch (type) {
	case 1:
		entry->d_type = INODE_FIFO;
		break;
	case 4:
		entry->d_type = INODE_DIR;
		break;
	case 8:
		entry->d_type = INODE_REG;
		break;
	case 10:
		entry->d_type = INODE_SYMLINK;
		break;
	case 12:
		entry->d_type = INODE_SOCKET;
		break;
	default:
		/* A kind this record encoding has no number for. */
		entry->d_type = INODE_NONE;
		break;
	}

	kern_strcpy(entry->d_name, name);
	*eof = 0;

	/* Succeeded. */
	return 0;
}

/* Reads the target a symbolic link names. */
static ssize_t
ufs_readlink(
	struct inode *inode,
	char *buffer,
	size_t length)
{
	ssize_t read_bytes;
	size_t n;
	struct ufs_mount_state *ms;

	/* Takes the mount state this call runs against. */
	ms = state(inode->i_mount);

	/* Refuses an inode that is not a symbolic link. */
	if (inode->i_type != INODE_SYMLINK)
		return -EINVAL;

	/* A short target is stored in the inode instead of in a block. */
	if ((uint64_t)inode->i_size <= ms->super.maxsymlinklen &&
	    inode->i_size <= 120) {
		/* The target is as long as the recorded size says. */
		n = (size_t)inode->i_size;
		if (n > length)
			n = length;
		kern_memcpy(buffer, info(inode)->shortlink, n);

		/* Succeeded: reports how many bytes the target has. */
		return (ssize_t)n;
	}

	/* A longer target is read from the blocks like any other file. */
	read_bytes = pread_inode(inode, buffer, length, 0);

	/* Reports how many bytes were read, or why the read failed. */
	return read_bytes;
}

/* Rounds a length up to the boundary a record starts on. */
static size_t
extattr_align(
	size_t value)
{
	/* Every attribute record starts on an eight-byte boundary. */
	return (value + 7U) & ~(size_t)7U;
}

/* Splits an attribute name into its namespace and the rest. */
static int
extattr_name(
	const char *name,
	uint8_t *name_space,
	const char **stored,
	size_t *stored_length)
{
	const char *part;
	int user_prefix;
	int system_prefix;
	int security_prefix;

	/* Rejects a call that names nothing to split. */
	if (name == NULL || name_space == NULL || stored == NULL ||
	    stored_length == NULL) {
		/* Failed. */
		return EINVAL;
	}

	/* Compares the name against each namespace prefix in turn. */
	user_prefix = kern_strncmp(name, "user.", 5);
	system_prefix = kern_strncmp(name, "system.", 7);
	security_prefix = kern_strncmp(name, "security.", 9);

	/* The prefix decides which namespace the attribute lives in. */
	if (user_prefix == 0) {
		*name_space = UFS_EXTATTR_NAMESPACE_USER;
		part = name + 5;
	} else if (system_prefix == 0) {
		*name_space = UFS_EXTATTR_NAMESPACE_SYSTEM;
		part = name + 7;

		/* A name may not reach the security namespace this way. */
		security_prefix = kern_strncmp(part, "security.", 9);
		if (security_prefix == 0)
			return EINVAL;
	} else if (security_prefix == 0) {
		*name_space = UFS_EXTATTR_NAMESPACE_SYSTEM;
		part = name;
	} else {
		/* Failed. */
		return EOPNOTSUPP;
	}

	*stored_length = kern_strlen(part);

	/* Refuses a name the record header could not hold. */
	if (*stored_length == 0 || *stored_length > 255U)
		return EINVAL;

	*stored = part;

	/* Succeeded. */
	return 0;
}

/* Reads and validates the whole attribute area of an inode. */
static int
extattr_load(
	struct inode *inode,
	uint8_t **result,
	size_t *length)
{
	int error;
	uint32_t record;
	uint8_t name_length;
	uint8_t padding;
	size_t base;
	struct ufs_inode_info *ui;
	struct ufs_mount_state *ms;
	uint8_t *area;
	unsigned block_count;
	unsigned index;
	size_t offset;

	ui = info(inode);
	ms = state(inode->i_mount);
	offset = 0;

	/* Rejects a call that names nowhere to report the area. */
	if (result == NULL || length == NULL)
		return EINVAL;

	*result = NULL;
	*length = ui->extattr_size;

	/* Succeeded: an inode with no attributes has an empty area. */
	if (ui->extattr_size == 0)
		return 0;

	/* Refuses a length no inode could hold in its attribute blocks. */
	block_count = (ui->extattr_size + ms->super.bsize - 1U) / ms->super.bsize;
	if (block_count == 0 || block_count > UFS_NXADDR)
		return EIO;

	/* Takes the staging the whole area is read into. */
	area = kern_calloc(block_count, ms->super.bsize);
	if (area == NULL)
		return ENOMEM;

	/* Reads each attribute block into its place in the area. */
	for (index = 0; index < block_count; index++) {
		/* Reads one attribute block. */
		error = read_block(inode->i_mount, ui->extattr[index],
				   area + index * ms->super.bsize);
		if (error != 0) {
			kern_free(area);

			/* Failed. */
			return error;
		}
	}
	while (offset < ui->extattr_size) {
		/*
		 * A record whose header runs past the area means it is corrupt.
		 */
		if (ui->extattr_size - offset < UFS_EXTATTR_HEADER_SIZE)
			goto invalid;

		record = ufs_get32(area, offset, ms->super.swapped);
		padding = area[offset + 5U];
		name_length = area[offset + 6U];

		/* Measures the record this name occupies. */
		base = extattr_align(UFS_EXTATTR_HEADER_SIZE + name_length);

		/* A record shorter than its header and name is malformed. */
		if (record < base)
			goto invalid;

		/* Every record starts on an eight-byte boundary. */
		if ((record & 7U) != 0)
			goto invalid;

		/* A record may not run past the end of the attribute area. */
		if (record > ui->extattr_size - offset)
			goto invalid;

		/* Nor may its padding claim more than the record has spare. */
		if (padding > record - base)
			goto invalid;

		/* And the namespace has to be one this file system defines. */
		if (area[offset + 4U] < UFS_EXTATTR_NAMESPACE_USER ||
		    area[offset + 4U] > UFS_EXTATTR_NAMESPACE_SYSTEM)
			goto invalid;

		offset += record;
	}

	*result = area;

	/* Succeeded. */
	return 0;

invalid:
	kern_free(area);

	/* Failed. */
	return EIO;
}

/* Finds one attribute record inside a loaded area. */
static int
extattr_find(
	struct inode *inode,
	const uint8_t *area,
	size_t area_length,
	uint8_t name_space,
	const char *name,
	size_t name_length,
	size_t *at,
	size_t *record_length,
	size_t *content_at,
	size_t *content_length)
{
	uint32_t record;
	uint8_t disk_name_length;
	size_t base;
	struct ufs_mount_state *ms;
	size_t offset;
	int difference;

	ms = state(inode->i_mount);
	offset = 0;

	/* Walks the records of the area looking for the name. */
	while (offset < area_length) {
		record = ufs_get32(area, offset, ms->super.swapped);
		disk_name_length = area[offset + 6U];
		base = extattr_align(UFS_EXTATTR_HEADER_SIZE + disk_name_length);

		/*
		 * Compares the record name only when it could possibly match.
		 */
		difference = 1;
		if (area[offset + 4U] == name_space &&
		    disk_name_length == name_length) {
			difference = kern_memcmp(area + offset +
					    UFS_EXTATTR_HEADER_SIZE,
					    name,
					    name_length);
		}

		/* A record matches on its namespace and its name together. */
		if (difference == 0) {
			/* Reports where the record starts. */
			if (at != NULL)
				*at = offset;

			/* Reports how long the whole record is. */
			if (record_length != NULL)
				*record_length = record;

			/* Reports where the value inside it starts. */
			if (content_at != NULL)
				*content_at = offset + base;

			/* Reports how long that value is. */
			if (content_length != NULL)
				*content_length = record - base - area[offset + 5U];

			/* Succeeded. */
			return 0;
		}

		offset += record;
	}

	/* Failed. */
	return ENODATA;
}

/* Writes a new attribute area, moving blocks as that needs. */
static int
extattr_publish(
	struct inode *inode,
	const uint8_t *area,
	size_t length)
{
	struct ufs_inode_info *ui;
	struct ufs_mount_state *ms;
	uint64_t old_ext[UFS_NXADDR];
	uint64_t new_fragment;
	uint64_t old_blocks;
	uint32_t old_size;
	uint8_t *block;
	uint8_t *old_area;
	size_t old_area_length;
	unsigned old_count;
	unsigned index;
	int persisted;
	int error;
	int handled;
	int rollback;

	/* Remembers what the inode held, so the change can be undone. */
	ui = info(inode);
	ms = state(inode->i_mount);
	new_fragment = 0;
	old_size = ui->extattr_size;
	block = NULL;
	old_area = NULL;
	old_area_length = 0;
	error = 0;

	/* Refuses an attribute block larger than the file system uses. */
	if (length > ms->super.bsize)
		return ENOSPC;
	old_ext[0] = ui->extattr[0];
	old_ext[1] = ui->extattr[1];
	old_blocks = ui->blocks;

	/* Counts the blocks the inode currently spends on attributes. */
	if (old_size == 0)
		old_count = 0U;
	else
		old_count = (old_size + ms->super.bsize - 1U) / ms->super.bsize;

	if ((uint64_t)old_count * (ms->super.bsize / UFS_SECTOR_SIZE) > old_blocks) {
		/* Failed. */
		return EIO;
	}

	/* Reads the attribute block that is being replaced. */
	if (old_size != 0)
		error = extattr_load(inode, &old_area, &old_area_length);
	if (error == 0 && old_area_length != old_size)
		error = EIO;
	if (error != 0)
		return error;

	/*
	 * Puts the inode's block into the operation before anything changes, so
	 * that writing the inode after a change, or as it was, reads nothing.
	 */
	if (ms->j3.active && !ms->orphan.lenient) {
		error = persist_inode(inode);
		if (error != 0) {
			kern_free(old_area);
			return error;
		}
	}

	/* Gives up before touching the volume when there is no staging. */
	if (area == NULL)
		length = 0;

	/* An empty attribute releases the blocks instead of writing one. */
	if (length == 0) {
		error = xattr_release_group(inode, &handled);

		/* The journal path has already carried the release out. */
		if (handled) {
			kern_free(old_area);

			/* Failed. */
			return error;
		}

		/*
		 * The batched journal commits the inode and the free together, so
		 * the block is freed first: the reads and writes that can be
		 * refused come before anything changes.  The inode's block is put
		 * into the operation before, so that writing it after the free
		 * reads nothing.
		 */
		if (ms->j3.active && !ms->orphan.lenient && old_count == 1U && old_ext[0] != 0) {
			error = free_block(inode->i_mount, old_ext[0], inode->i_uid, inode->i_gid);
			if (error == 0) {
				ui->extattr_size = 0;
				ui->extattr[0] = 0;
				ui->blocks = old_blocks - ms->super.bsize / UFS_SECTOR_SIZE;
				error = persist_inode(inode);
				if (error != 0)
					stop_writing(inode->i_mount, "an extended attribute block could not be detached from its inode", error);
			}
			kern_free(old_area);

			/* Reports the failure, or that the attributes are gone. */
			return error;
		}

		/* Drops every attribute block the inode used to point at. */
		ui->extattr_size = 0;
		ui->extattr[0] = 0;
		ui->extattr[1] = 0;
		ui->blocks = old_blocks - (uint64_t)old_count * (ms->super.bsize / UFS_SECTOR_SIZE);

		/* Publishes the inode with its attribute blocks gone. */
		error = persist_inode(inode);
		if (error == 0)
			error = order_barrier(inode->i_mount);
		if (error != 0) {
			ui->extattr_size = old_size;
			ui->extattr[0] = old_ext[0];
			ui->extattr[1] = old_ext[1];
			ui->blocks = old_blocks;

			/* Writes the inode back as it stood before. */
			persisted = persist_inode(inode);

			/* A failed write leaves the volume unwritable. */
			if (persisted != 0)
				stop_writing(inode->i_mount, "an inode could not be restored after an extended attribute change", persisted);

			kern_free(old_area);

			/* Failed. */
			return error;
		}

		/* Frees each attribute block the inode has given up. */
		for (index = 0; index < old_count; index++) {
			/* Gives one attribute block back to the volume. */
			rollback = free_block(inode->i_mount,
					      old_ext[index],
					      inode->i_uid,
					      inode->i_gid);

			/* A block that cannot be freed leaves it unwritable. */
			if (rollback != 0) {
				stop_writing(inode->i_mount, "an extended attribute block could not be freed", rollback);
				error = rollback;
				break;
			}
		}

		kern_free(old_area);

		/* Failed. */
		return error;
	}

	error = xattr_existing_group(inode, area, length, &handled);

	/* The journal path has already carried the publication out. */
	if (handled) {
		kern_free(old_area);

		/* Failed. */
		return error;
	}

	/* A first attribute on a journalled volume is published as a group. */
	if (ms->journal_enabled && old_size == 0) {
		error = xattr_allocate_group(inode, area, length, &handled);

		/* The journal path has already carried the publication out. */
		if (handled) {
			kern_free(old_area);

			/* Failed. */
			return error;
		}
	}

	/* Builds the block the attribute will live in. */
	block = kern_calloc(1, ms->super.bsize);
	if (block == NULL) {
		kern_free(old_area);

		/* Failed. */
		return ENOMEM;
	}

	kern_memcpy(block, area, length);

	/* A first attribute needs a block of its own. */
	if (old_ext[0] == 0) {
		/* Takes the block the attribute will live in. */
		error = allocate_block(inode->i_mount,
				       inode->i_uid,
				       inode->i_gid,
				       &new_fragment);
		if (error != 0)
			goto out;
	} else {
		new_fragment = old_ext[0];
	}

	/* Writes the attribute out before the inode names it. */
	error = write_block(inode->i_mount, new_fragment, block);
	if (error != 0)
		goto rollback_data;

	ui->extattr_size = (uint32_t)length;
	ui->extattr[0] = new_fragment;
	ui->extattr[1] = 0;
	ui->blocks = old_blocks - (uint64_t)old_count * (ms->super.bsize / UFS_SECTOR_SIZE) + ms->super.bsize / UFS_SECTOR_SIZE;

	/* Publishes the inode pointing at the new block. */
	error = persist_inode(inode);
	if (error == 0)
		error = order_barrier(inode->i_mount);
	if (error != 0)
		goto rollback_metadata;

	/* Frees the blocks the old attribute spanned beyond the first. */
	if (old_count > 1U) {
		/* Gives the second attribute block back to the volume. */
		rollback = free_block(inode->i_mount, old_ext[1],
				      inode->i_uid, inode->i_gid);

		/* A block that cannot be freed leaves it unwritable. */
		if (rollback != 0) {
			stop_writing(inode->i_mount, "the second extended attribute block could not be freed", rollback);
			error = rollback;
		}
	}

	goto out;

rollback_metadata:
	ui->extattr_size = old_size;
	ui->extattr[0] = old_ext[0];
	ui->extattr[1] = old_ext[1];
	ui->blocks = old_blocks;

	/* Puts the inode back the way the failed publication found it. */
	rollback = persist_inode(inode);
	if (rollback == 0)
		rollback = order_barrier(inode->i_mount);

	/* A failed restore leaves the volume unwritable. */
	if (rollback != 0) {
		/*
		 * The new pointer may still be committed: keep its allocation.
		 */
		stop_writing(inode->i_mount, "an extended attribute area could not be restored", rollback);
		goto out;
	}

rollback_data:
	/* A block this publication allocated is given back. */
	if (old_ext[0] == 0) {
		if (ms->writable && new_fragment != 0) {
			/* Gives the block this publication took back. */
			rollback = free_block(inode->i_mount, new_fragment,
					      inode->i_uid, inode->i_gid);

			/* A block that cannot be freed leaves it unwritable. */
			if (rollback != 0)
				stop_writing(inode->i_mount, "a new extended attribute block could not be freed", rollback);
		}
	} else if (old_area != NULL) {
		/* Puts the previous attribute area back where it was. */
		rollback = write_block(inode->i_mount, old_ext[0], old_area);

		/* A write that fails leaves the volume unwritable. */
		if (rollback != 0)
			stop_writing(inode->i_mount, "the previous extended attribute area could not be written back", rollback);
	}

out:
	kern_free(old_area);
	kern_free(block);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads the value of one extended attribute. */
static ssize_t
ufs_getxattr(
	struct inode *inode,
	const char *name,
	void *value,
	size_t size)
{
	uint8_t name_space;
	uint8_t *area = NULL;
	const char *stored;
	size_t stored_length;
	size_t area_length;
	size_t content_at;
	size_t content_length;
	int error;

	/* Splits the name into the namespace and the stored form. */
	error = extattr_name(name, &name_space, &stored, &stored_length);
	if (error != 0)
		return -error;

	mutex_lock(&inode->i_lock);

	/* Reads the attribute area as it stands. */
	error = extattr_load(inode, &area, &area_length);
	if (error == 0) {
		error = extattr_find(inode, area, area_length, name_space,
				     stored, stored_length, NULL, NULL,
				     &content_at, &content_length);
	}
	if (error == 0 && value != NULL && size < content_length)
		error = ERANGE;
	if (error == 0 && value != NULL && content_length != 0)
		kern_memcpy(value, area + content_at, content_length);

	mutex_unlock(&inode->i_lock);

	kern_free(area);

	/*
	 * Failed: reports the error as a negative value, as the caller expects.
	 */
	if (error != 0)
		return -(ssize_t)error;

	/* Succeeded: reports how many bytes the attribute holds. */
	return (ssize_t)content_length;
}

/* Writes, adds or replaces one extended attribute. */
static int
ufs_setxattr(
	struct inode *inode,
	const char *name,
	const void *value,
	size_t size,
	unsigned flags)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	uint8_t name_space;
	uint8_t *area;
	uint8_t *updated;
	const char *stored;
	size_t stored_length;
	size_t area_length;
	size_t at;
	size_t old_record;
	size_t replaced;
	size_t base;
	size_t new_record;
	size_t new_length;
	size_t padding;
	int found;
	int error;

	/* Starts with no area read and no record found in one. */
	ms = state(inode->i_mount);
	area = NULL;
	updated = NULL;
	area_length = 0;
	at = 0;
	old_record = 0;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* Rejects a call that names a length but no value. */
	if (value == NULL && size != 0)
		return EINVAL;

	/* Splits the name into the namespace and the stored form. */
	error = extattr_name(name, &name_space, &stored, &stored_length);
	if (error != 0)
		return error;

	/* Measures the record this attribute will occupy. */
	base = extattr_align(UFS_EXTATTR_HEADER_SIZE + stored_length);
	if (size > ms->super.bsize || base > ms->super.bsize - size)
		return E2BIG;

	new_record = extattr_align(base + size);
	padding = new_record - base - size;

	/* Begins the operation that writes the attributes. */
	error = j3_op_begin(ms, inode->i_mount, J3_OP_XATTR, &op);
	if (error != 0)
		return error;

	mutex_lock(&inode->i_lock);

	/* Reads the attribute area as it stands. */
	error = extattr_load(inode, &area, &area_length);
	if (error != 0)
		goto out;

	/* Looks for a record this name already has. */
	found = extattr_find(inode, area, area_length, name_space, stored,
			     stored_length, &at, &old_record, NULL, NULL) == 0;
	if ((flags & INODE_XATTR_CREATE) != 0 && found) {
		error = EEXIST;
		goto out;
	}

	/* A replace of a name that is not there fails. */
	if ((flags & INODE_XATTR_REPLACE) != 0 && !found) {
		error = ENODATA;
		goto out;
	}

	/* A record that is being replaced gives its bytes back first. */
	replaced = 0U;
	if (found)
		replaced = old_record;

	/* Measures the area once the record is added or replaced. */
	new_length = area_length - replaced + new_record;
	if (new_length > ms->super.bsize) {
		error = ENOSPC;
		goto out;
	}

	/* Takes the staging the new area is assembled in. */
	updated = kern_calloc(1, ms->super.bsize);
	if (updated == NULL) {
		error = ENOMEM;
		goto out;
	}

	/* Copies the records that precede the one being written. */
	if (at != 0)
		kern_memcpy(updated, area, at);

	ufs_put32(updated, at, (uint32_t)new_record, ms->super.swapped);
	updated[at + 4U] = name_space;
	updated[at + 5U] = (uint8_t)padding;
	updated[at + 6U] = (uint8_t)stored_length;
	kern_memcpy(updated + at + UFS_EXTATTR_HEADER_SIZE, stored, stored_length);

	/* Writes the new record into the staging. */
	if (size != 0)
		kern_memcpy(updated + at + base, value, size);

	/* Copies the records that follow the one being written. */
	if (area_length > at + replaced) {
		kern_memcpy(updated + at + new_record, area + at + replaced,
		       area_length - at - replaced);
	}

	error = extattr_publish(inode, updated, new_length);

out:
	mutex_unlock(&inode->i_lock);
	j3_op_end(ms, &op);

	kern_free(updated);
	kern_free(area);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the names of every attribute an inode carries. */
static ssize_t
ufs_listxattr(
	struct inode *inode,
	char *list,
	size_t size)
{
	uint32_t record;
	uint8_t ns;
	uint8_t nlen;
	const char *prefix;
	const uint8_t *disk_name;
	size_t prefix_length;
	struct ufs_mount_state *ms;
	uint8_t *area;
	size_t area_length;
	size_t offset;
	size_t needed;
	int security;
	int error;

	ms = state(inode->i_mount);
	area = NULL;
	offset = 0;
	needed = 0;

	mutex_lock(&inode->i_lock);

	/* Reads the attribute area as it stands. */
	error = extattr_load(inode, &area, &area_length);
	if (error != 0)
		goto out;

	/* Walks the records of the area. */
	while (offset < area_length) {
		record = ufs_get32(area, offset, ms->super.swapped);
		ns = area[offset + 4U];
		nlen = area[offset + 6U];

		disk_name = area + offset + UFS_EXTATTR_HEADER_SIZE;

		/*
		 * Only the user namespace is reported through this interface.
		 */

		/* Compares the stored name against the security prefix. */
		security = 1;
		if (nlen >= 9U)
			security = kern_memcmp(disk_name, "security.", 9);

		/* The prefix a name is reported with follows its namespace. */
		if (ns == UFS_EXTATTR_NAMESPACE_USER) {
			prefix = "user.";
			prefix_length = 5U;
		} else if (security == 0) {
			prefix = "";
			prefix_length = 0;
		} else {
			prefix = "system.";
			prefix_length = 7U;
		}

		/* Refuses to write past the end of the caller buffer. */
		if (list != NULL &&
		    (needed > size ||
		     prefix_length + nlen + 1U > size - needed)) {
			error = ERANGE;
			goto out;
		}

		/* Copies the name out when the caller asked for the names. */
		if (list != NULL) {
			kern_memcpy(list + needed, prefix, prefix_length);
			kern_memcpy(list + needed + prefix_length, disk_name, nlen);
			list[needed + prefix_length + nlen] = '\0';
		}

		needed += prefix_length + nlen + 1U;
		offset += record;
	}

out:
	mutex_unlock(&inode->i_lock);

	kern_free(area);

	/*
	 * Failed: reports the error as a negative value, as the caller expects.
	 */
	if (error != 0)
		return -(ssize_t)error;

	/* Succeeded: reports how much room the list needs. */
	return (ssize_t)needed;
}

/* Takes one extended attribute away. */
static int
ufs_removexattr(
	struct inode *inode,
	const char *name)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	uint8_t name_space;
	uint8_t *area;
	uint8_t *updated;
	const char *stored;
	size_t stored_length;
	size_t area_length;
	size_t at;
	size_t record;
	size_t new_length;
	int error;

	ms = state(inode->i_mount);
	area = NULL;
	updated = NULL;

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/* Splits the name into the namespace and the stored form. */
	error = extattr_name(name, &name_space, &stored, &stored_length);
	if (error != 0)
		return error;

	/* Begins the operation that writes the attributes. */
	error = j3_op_begin(ms, inode->i_mount, J3_OP_XATTR, &op);
	if (error != 0)
		return error;

	mutex_lock(&inode->i_lock);

	/* Reads the attribute area as it stands. */
	error = extattr_load(inode, &area, &area_length);
	if (error != 0)
		goto out;

	/* Refuses a name the area does not hold. */
	error = extattr_find(inode, area, area_length, name_space, stored,
			     stored_length, &at, &record, NULL, NULL);
	if (error != 0)
		goto out;

	/* Measures the area once the record is gone. */
	new_length = area_length - record;
	if (new_length != 0) {
		/* Takes the staging the new area is assembled in. */
		updated = kern_calloc(1, ms->super.bsize);
		if (updated == NULL) {
			error = ENOMEM;
			goto out;
		}

		/* Copies the records that precede the one being removed. */
		if (at != 0)
			kern_memcpy(updated, area, at);

		/* Copies the records that follow the one being removed. */
		if (area_length > at + record) {
			kern_memcpy(updated + at, area + at + record,
			       area_length - at - record);
		}
	}

	error = extattr_publish(inode, updated, new_length);

out:
	mutex_unlock(&inode->i_lock);
	j3_op_end(ms, &op);

	kern_free(updated);
	kern_free(area);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports what a caller may know about an inode. */
static int
ufs_getattr(
	struct inode *inode,
	struct stat *status)
{
	struct ufs_inode_info *ui;

	/* Takes the UFS half of the inode. */
	ui = info(inode);

	/* Renders the in-core inode as the attributes a caller sees. */
	kern_memset(status, 0, sizeof(*status));
	status->st_dev = inode->i_mount->m_disk->d_dev;
	status->st_ino = inode->i_ino;
	status->st_mode = inode->i_mode;
	status->st_nlink = inode->i_linkcount;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;
	status->st_rdev = inode->i_rdev;
	status->st_size = inode->i_size;
	status->st_atime = inode->i_atime.tv_sec;
	status->st_mtime = inode->i_mtime.tv_sec;
	status->st_ctime = inode->i_ctime.tv_sec;

	/* Preserve the precision needed by stat-based attribute copying. */
	status->st_atim.tv_nsec = inode->i_atime.tv_nsec;
	status->st_mtim.tv_nsec = inode->i_mtime.tv_nsec;
	status->st_ctim.tv_nsec = inode->i_ctime.tv_nsec;

	status->st_blksize = state(inode->i_mount)->super.bsize;
	status->st_blocks = ui->blocks;

	/* Succeeded. */
	return 0;
}

/* Tests whether a time is one the on-disk format can hold. */
static int
valid_disk_time(
	time_t seconds,
	long nanoseconds)
{
	(void)seconds;

	/* A negative fraction of a second names no time. */
	if (nanoseconds < 0)
		return 0;

	/* Nor does one that is a whole second or more. */
	if (nanoseconds >= 1000000000L)
		return 0;

	/* Reports that the fraction is one a timestamp can hold. */
	return 1;
}

/* Changes the mode, owner or times of an inode. */
static int
ufs_setattr(
	struct inode *inode,
	const struct stat *status,
	unsigned mask)
{
	uid_t new_uid;
	gid_t new_gid;
	struct quota_transfer quota_transfer_state;
	mode_t old_mode;
	uid_t old_uid;
	gid_t old_gid;
	struct inode_time old_atime;
	struct inode_time old_mtime;
	struct inode_time old_ctime;
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	long atime_nsec = 0, mtime_nsec = 0, ctime_nsec = 0;
	int representable;
	int error;
	int quota_moved = 0;

	kern_memset(&quota_transfer_state, 0, sizeof(quota_transfer_state));

	atime_nsec = status->st_atim.tv_nsec;
	mtime_nsec = status->st_mtim.tv_nsec;
	ctime_nsec = status->st_ctim.tv_nsec;

	/* Refuses an access time this on-disk format cannot hold. */
	if ((mask & INODE_ATTR_ATIME) != 0) {
		representable = valid_disk_time(status->st_atime, atime_nsec);
		if (!representable) {
			/* Failed. */
			return EOVERFLOW;
		}
	}

	/* Refuses a modification time this on-disk format cannot hold. */
	if ((mask & INODE_ATTR_MTIME) != 0) {
		representable = valid_disk_time(status->st_mtime, mtime_nsec);
		if (!representable) {
			/* Failed. */
			return EOVERFLOW;
		}
	}

	/* Refuses a change time this on-disk format cannot hold. */
	if ((mask & INODE_ATTR_CTIME) != 0) {
		representable = valid_disk_time(status->st_ctime, ctime_nsec);
		if (!representable) {
			/* Failed. */
			return EOVERFLOW;
		}
	}

	/* A size change is carried out by the truncate path first. */
	if ((mask & INODE_ATTR_SIZE) != 0) {
		/* Truncates or extends the file to the requested size. */
		error = ufs_truncate(inode, status->st_size);
		if (error != 0)
			return error;
	}

	/* Begins the operation that writes the inode. */
	ms = state(inode->i_mount);
	error = j3_op_begin(ms, inode->i_mount, J3_OP_INODE, &op);
	if (error != 0)
		return error;

	mutex_lock(&inode->i_lock);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable) {
		mutex_unlock(&inode->i_lock);
		j3_op_end(ms, &op);

		/* Failed. */
		return EROFS;
	}

	/* Remembers what the inode held, so the change can be undone. */
	old_mode = inode->i_mode;
	old_uid = inode->i_uid;
	old_gid = inode->i_gid;
	old_atime = inode->i_atime;
	old_mtime = inode->i_mtime;
	old_ctime = inode->i_ctime;

	/* A change of owner moves the file between quota accounts. */
	if ((mask & (INODE_ATTR_UID | INODE_ATTR_GID)) != 0) {
		/* Only the identities the mask names actually change. */
		new_uid = old_uid;
		if ((mask & INODE_ATTR_UID) != 0)
			new_uid = status->st_uid;

		new_gid = old_gid;
		if ((mask & INODE_ATTR_GID) != 0)
			new_gid = status->st_gid;

		/*
		 * Opens the quota transfer, which the publication below
		 * commits.
		 */
		error = quota_transfer_begin(
			&state(inode->i_mount)->quota, old_uid, old_gid,
			new_uid, new_gid,
			info(inode)->blocks /
			(state(inode->i_mount)->super.bsize /
			 UFS_SECTOR_SIZE),
			1, quota_now(), &quota_transfer_state);
		if (error != 0) {
			mutex_unlock(&inode->i_lock);
		j3_op_end(ms, &op);

			/* Failed. */
			return error;
		}

		quota_moved = old_uid != new_uid || old_gid != new_gid;
	}

	/* Applies the requested permission bits. */
	if (mask & INODE_ATTR_MODE) {
		inode->i_mode =
			(inode->i_mode & S_IFMT) | (status->st_mode & ~S_IFMT);
	}

	/* Applies the requested owner. */
	if (mask & INODE_ATTR_UID)
		inode->i_uid = status->st_uid;

	/* Applies the requested group. */
	if (mask & INODE_ATTR_GID)
		inode->i_gid = status->st_gid;

	/* Applies the requested access time. */
	if (mask & INODE_ATTR_ATIME) {
		inode->i_atime.tv_sec = status->st_atime;
		inode->i_atime.tv_nsec = atime_nsec;
	}

	/* Applies the requested modification time. */
	if (mask & INODE_ATTR_MTIME) {
		inode->i_mtime.tv_sec = status->st_mtime;
		inode->i_mtime.tv_nsec = mtime_nsec;
	}

	/* Applies the requested change time. */
	if (mask & INODE_ATTR_CTIME) {
		inode->i_ctime.tv_sec = status->st_ctime;
		inode->i_ctime.tv_nsec = ctime_nsec;
	}

	/* Publishes the inode with the new attributes. */
	error = persist_inode(inode);
	if (error != 0) {
		/*
		 * Closes the quota transfer, keeping it only if the write
		 * succeeded.
		 */
		if (quota_moved)
			quota_transfer_rollback(&quota_transfer_state);

		/* A change that failed puts every field back as it was. */
		inode->i_mode = old_mode;
		inode->i_uid = old_uid;
		inode->i_gid = old_gid;
		inode->i_atime = old_atime;
		inode->i_mtime = old_mtime;
		inode->i_ctime = old_ctime;
	} else if (quota_moved) {
		quota_transfer_commit(&quota_transfer_state);
	}

	mutex_unlock(&inode->i_lock);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes one inode back to the volume. */
static int
ufs_inode_sync(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	int error;

	/* Begins the operation that writes the inode. */
	ms = state(inode->i_mount);
	error = j3_op_begin(ms, inode->i_mount, J3_OP_INODE, &op);
	if (error != 0 && error != EROFS)
		return error;

	mutex_lock(&inode->i_lock);

	/*
	 * A retired or not-yet-bound cache object has no persistent inode
	 * identity.
	 */
	if (inode->i_ino == 0) {
		mutex_unlock(&inode->i_lock);
		j3_op_end(ms, &op);

		/* Succeeded. */
		return 0;
	}

	/* Writes the inode, unless the volume no longer takes writes. */
	if (ms->writable) {
		/* Writes the inode back to the volume. */
		error = persist_inode(inode);
	} else if ((inode->i_mount->m_flags & MOUNT_READ_ONLY) != 0) {
		/* A volume mounted read-only was never going to be written. */
		error = 0;
	} else {
		/* The volume lost write access after it was mounted. */
		error = EROFS;
	}

	mutex_unlock(&inode->i_lock);
	j3_op_end(ms, &op);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes an inode whose modification or change time moved on in memory after
 * its last write, which nothing else would write before the inode leaves
 * memory or the volume is unmounted: a write over a file's own bytes changes
 * nothing else of it, and a change of names writes the directory before its
 * time is set.
 *
 * The times on the disk stay behind by less than a second, so that a file
 * written again and again has its inode written once a second.  A failure is
 * not the caller's, whose own change is made, and it does not wait while the
 * commits get no memory: the next change writes the time.
 */
static void
ufs_touched(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_j3_op op;
	int relocked;
	int error;

	ms = state(inode->i_mount);
	ui = info(inode);

	mutex_lock(&inode->i_lock);

	/* Leaves an inode without an identity, one written in this second, and a volume that takes no write. */
	if (inode->i_ino == 0 || !ms->writable ||
	    (ui->disk_mtime == inode->i_mtime.tv_sec && ui->disk_ctime == inode->i_ctime.tv_sec)) {
		mutex_unlock(&inode->i_lock);
		return;
	}

	/* Writes the inode in an operation of its own; the wait for it may have let the lock go. */
	error = j3_op_begin_relock(ms, inode->i_mount, J3_OP_INODE, J3_BEGIN_NOSHORT, &op, inode, &relocked);
	if (error == 0) {
		if (inode->i_ino != 0 && ms->writable)
			(void)persist_inode(inode);
		j3_op_end(ms, &op);
	}

	mutex_unlock(&inode->i_lock);
}

/* Retires an empty zero-link inode and its allocation accounting together. */
static int
retire_inode_locked(
	struct inode *inode,
	struct ufs_release_group *group)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_journal_extent extents[3];
	struct ufs_transaction_outcome outcome;
	uint64_t fragment;
	uint32_t cg;
	uint32_t local;
	uint32_t free_inodes;
	uint32_t directories;
	unsigned n;
	int is_directory;
	int used;
	int error;
	int quota_error;

	/*
	 * Refuses reuse while any persistent block owner or namespace link
	 * remains.
	 */
	ms = state(inode->i_mount);
	ui = info(inode);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/*
	 * Refuses to retire the root, or an inode number the volume has not
	 * got.
	 */
	if (inode->i_ino <= UFS_ROOT_INO)
		return EIO;	/* Failed. */

	/* Nor one the volume never had an inode number for. */
	if ((uint64_t)inode->i_ino >= (uint64_t)ms->super.ncg * ms->super.ipg)
		return EIO;	/* Failed. */

	/* An inode a name still points at is not finished with. */
	if (inode->i_linkcount != 0)
		return EIO;	/* Failed. */

	/* Nor is one that still has content the caller did not truncate. */
	if (inode->i_size != 0 || ui->blocks != 0)
		return EIO;	/* Failed. */

	/* Nor one whose attributes still occupy a block. */
	if (ui->extattr_size != 0)
		return EIO;	/* Failed. */

	/* Refuses an inode that still names direct blocks. */
	for (n = 0; n < UFS_NDADDR; n++) {
		/*
		 * A direct pointer that is still filled means the file was not
		 * truncated.
		 */
		if (ui->direct[n] != 0)
			return EIO;
	}

	/* Refuses an inode that still names indirect blocks. */
	for (n = 0; n < UFS_NIADDR; n++) {
		/* An indirect pointer that is still filled means the same. */
		if (ui->indirect[n] != 0)
			return EIO;
	}

	/* Refuses an inode that still names attribute blocks. */
	for (n = 0; n < UFS_NXADDR; n++) {
		/* An attribute pointer that is still filled means the same. */
		if (ui->extattr[n] != 0)
			return EIO;
	}

	/*
	 * Copies the allocated inode map and validates totals before private
	 * edits.
	 */
	cg = inode->i_ino / ms->super.ipg;
	local = inode->i_ino % ms->super.ipg;

	/* Reads the cylinder group the inode number lives in. */
	error = load_cg_locked(inode->i_mount, cg);
	if (error != 0)
		return error;

	/* Asks the used map whether the number is still handed out. */
	used = bit_test(ms->cg + ms->cg_iusedoff, local);

	/* An inode the group already calls free must not be retired twice. */
	if (!used)
		return EIO;

	free_inodes = ufs_get32(ms->cg, UFS_CG_NIFREE, ms->super.swapped);
	directories = ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);

	/* A directory also comes off the count its group keeps. */
	is_directory = inode->i_type == INODE_DIR;

	/* A group that already calls every inode free cannot free another. */
	if (free_inodes >= ms->super.ipg)
		return EIO;	/* Failed. */

	/* Nor can the volume total be raised any further. */
	if (ms->super.cstotal_nifree == UINT64_MAX)
		return EIO;	/* Failed. */

	/* A directory count of zero has no directory left to take away. */
	if (is_directory && (directories == 0 || ms->super.cstotal_ndir == 0))
		return EIO;	/* Failed. */

	kern_memcpy(group->cg, ms->cg, ms->super.bsize);
	kern_memcpy(&group->image, ui, sizeof(group->image));
	group->image.inode.i_mode = 0;
	group->image.inode.i_type = INODE_NONE;

	/* Stages the emptied inode. */
	error = prepare_inode_locked(&group->image.inode, group->dinode,
				     &fragment);
	if (error != 0)
		return error;

	/* Stages the superblock summaries the retirement changes. */
	error = prepare_super_summaries(inode->i_mount, group->summaries);
	if (error != 0)
		return error;

	/*
	 * Makes the inode reusable only in the same group that retires its old
	 * kind.
	 */
	bit_clear(group->cg + ms->cg_iusedoff, local);
	ufs_put32(group->cg, UFS_CG_NIFREE, free_inodes + 1U,
		  ms->super.swapped);
	ufs_put64(group->summaries, UFS_FS_CSTOTAL_NIFREE,
		  ms->super.cstotal_nifree + 1U, ms->super.swapped);

	/* Stages the directory count the group keeps. */
	if (is_directory) {
		ufs_put32(group->cg, UFS_CG_NDIR, directories - 1U,
			  ms->super.swapped);
		ufs_put64(group->summaries, UFS_FS_CSTOTAL_NDIR,
			  ms->super.cstotal_ndir - 1U, ms->super.swapped);
	}

	/* Names the group counts, the summaries and the inode block. */
	extents[0].target = (cgstart(&ms->super, cg) + ms->super.cblkno) << ms->super.fsbtodb;
	extents[0].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[0].payload = group->cg;
	extents[1].target = UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE;
	extents[1].sectors = UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE;
	extents[1].payload = group->summaries;
	extents[2].target = fragment << ms->super.fsbtodb;
	extents[2].sectors = ms->super.bsize / UFS_SECTOR_SIZE;
	extents[2].payload = group->dinode;
	ms->cg_valid = 0;
	buf_view_release(&ms->cg_view);
	error = metadata_group_commit(inode->i_mount, extents, 3, NULL, &outcome);

	/*
	 * Publishes positive retirement and releases quota once, even on
	 * recovered error.
	 */
	if (outcome.committed) {
		kern_memcpy(ms->cg, group->cg, ms->super.bsize);
		ms->super.cstotal_nifree++;

		/* Publishes the directory count the group keeps. */
		if (is_directory)
			ms->super.cstotal_ndir--;

		inode->i_mode = 0;
		inode->i_type = INODE_NONE;

		/*
		 * Prevents final-reference retry from writing an already
		 * reusable identity.
		 */
		inode_set_number(inode, 0);

		/* Gives the inode back to the owner quota. */
		quota_error = quota_release(&ms->quota, inode->i_uid,
					    inode->i_gid, 0, 1);
		if (quota_error != 0) {
			stop_writing(inode->i_mount, "a retired inode could not be credited to its quota", quota_error);

			/*
			 * Only a committed retirement may give the quota back.
			 */
			if (error == 0)
				error = quota_error;
		}
	}

	/* An uncertain group leaves the volume unwritable. */
	if (outcome.committed || outcome.uncertain)
		ms->cg_dirty = outcome.uncertain;

	/*
	 * Preserves the original failure independently of established
	 * retirement.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Owns private retirement storage and exclusion after data and xattr teardown.
 */
static int
retire_inode_group(
	struct inode *inode,
	int *handled)
{
	struct ufs_mount_state *ms;
	struct ufs_release_group *group;
	size_t bytes;
	int error;

	/* Declines unsupported profiles before any metadata mutation. */
	ms = state(inode->i_mount);
	*handled = 0;

	/* Sizes the staging from the images the group will hold. */
	bytes = 2U * ms->super.bsize + UFS_SBLOCK_SIZE;
	if (!ms->journal_enabled || ms->journal.sector_count <= 2U ||
	    bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	    bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U) {
		/* Succeeded. */
		return 0;
	}
	*handled = 1;

	/* Takes the staging the whole retirement is assembled in. */
	group = kern_calloc(1, sizeof(*group));
	if (group == NULL)
		return ENOMEM;
	group->memory = kern_malloc(bytes);

	/* Gives up before touching the volume when there is no staging. */
	if (group->memory == NULL) {
		kern_free(group);

		/* Failed. */
		return ENOMEM;
	}

	group->cg = group->memory;
	group->dinode = group->cg + ms->super.bsize;
	group->summaries = group->dinode + ms->super.bsize;
	mutex_lock(&inode->i_lock);
	mutex_lock(&ms->lock);

	error = retire_inode_locked(inode, group);

	mutex_unlock(&ms->lock);
	mutex_unlock(&inode->i_lock);

	kern_free(group->memory);
	kern_free(group);

	/*
	 * Returns the admitted result without a second compensating retirement.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Releases every owner of an unlinked inode and reports the first failure. */
static int
reclaim_unlinked_inode(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_truncate_run run;
	struct ufs_j3_op op;
	int error;

	/* Requires a nonreserved, unlinked identity on a writable mount. */

	/* Only an unlinked inode other than the root is reclaimed. */
	if (inode->i_linkcount != 0 || inode->i_ino <= UFS_ROOT_INO)
		return EINVAL;

	/* Takes the mount state this inode belongs to. */
	ms = state(inode->i_mount);

	/* Refuses to write to a volume that is no longer writable. */
	if (!ms->writable)
		return EROFS;

	/*
	 * Keeps every remaining reference reachable until its own release
	 * commits.
	 */

	/* Frees every block the file still holds. */
	kern_memset(&run, 0, sizeof(run));
	error = ufs_truncate_driver(inode, 0, &run);
	if (error != 0)
		return error;

	/* Then the attribute blocks, the directory count, the type and the number, in one operation. */
	error = j3_op_begin(ms, inode->i_mount, J3_OP_RECLAIM, &op);
	if (error != 0)
		return error;
	error = reclaim_retire(inode);
	j3_op_end(ms, &op);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Retires an unlinked inode whose blocks are freed: its attribute blocks,
 * its directory count, its type and its number.
 */
static int
reclaim_retire(
	struct inode *inode)
{
	struct ufs_inode_info *ui;
	struct ufs_mount_state *ms;
	int handled;
	int error;

	ui = info(inode);
	ms = state(inode->i_mount);

	mutex_lock(&inode->i_lock);

	error = extattr_publish(inode, NULL, 0);

	mutex_unlock(&inode->i_lock);

	/* Failed: the inode keeps its blocks until they can be freed. */
	if (error != 0)
		return error;

	/* Asks whether the journal path has already retired the inode. */
	error = retire_inode_group(inode, &handled);
	if (handled)
		return error;

	/*
	 * Preserves the ordered retirement path for profiles outside group
	 * admission.
	 */
	/*
	 * A directory also comes off the count its group keeps.  The recovery
	 * of an orphan counts the group's directories afresh instead
	 * (orphan_recount_directories): a crash may have cut an earlier reclaim
	 * of the same directory after this step, and a second step would take
	 * one directory off twice.
	 */
	if (inode->i_type == INODE_DIR && !ms->orphan.recovering) {
		error = adjust_directory_count(inode->i_mount,
					       (uint32_t)inode->i_ino, -1);
		if (error != 0)
			return error;
	}

	inode->i_mode = 0;
	inode->i_type = INODE_NONE;
	ui->blocks = 0;

	/* Publishes the emptied inode. */
	error = persist_inode(inode);
	if (error != 0)
		return error;

	/* The reclaim is only durable once the device has it. */
	error = order_barrier(inode->i_mount);
	if (error != 0)
		return error;
	error = free_inode_number(inode->i_mount, (uint32_t)inode->i_ino,
				  inode->i_uid, inode->i_gid);

	/*
	 * Returns actual retirement failure to explicit cleanup and recovery
	 * callers.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Preserves the VFS final-reference callback while sharing checked reclamation.
 */
static void
ufs_reclaim(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_j3_reclaim *entry;
	int queued;
	int error;

	/* Takes the mount state this inode belongs to, and the entry its last unlink took. */
	ms = state(inode->i_mount);
	ui = info(inode);
	entry = ui->reclaim_entry;
	ui->reclaim_entry = NULL;

	/*
	 * Ignores identities whose lifetime does not permit filesystem
	 * retirement.
	 */
	if (inode->i_linkcount != 0 || inode->i_ino <= UFS_ROOT_INO ||
	    !ms->writable) {
		/* Nothing more can be done once the volume is unwritable. */
		kern_free(entry);
		return;
	}

	/* The batched journal's worker reclaims the inode, with no lock held. */
	queued = j3_reclaim_queue(ms, inode, entry);
	if (queued)
		return;

	/* A reclaim after the volume was marked clean marks it unclean first. */
	if (ms->j3.clean_written) {
		(void)ufs_write_clean(inode->i_mount, 0);
		ms->j3.clean_written = 0;
	}

	/* The callback has no errno channel; explicit owners call the checked helper. */
	error = reclaim_unlinked_inode(inode);
	if (error == 0)
		return;

	/*
	 * The inode and its blocks stay allocated without a name.  The next
	 * mount frees them: with the tail journal it always looks for such
	 * inodes, and without one only on a volume not marked clean.
	 */
	if (!ms->journal_enabled)
		ms->orphan.left = 1;
	kern_logf("ufs: %s: inode %llu could not be reclaimed (error %d); it is left for the next mount\n",
		  inode->i_mount->m_disk->d_name,
		  (unsigned long long)inode->i_ino,
		  error);
}

/*
 * Marks a confirmed unpublished inode unlinked without discarding its
 * resources.
 */
static int
creation_unlink_group(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *image;
	struct ufs_transaction_outcome outcome;
	struct ufs_journal_extent extent;
	uint8_t *block;
	uint64_t fragment;
	int error;

	/* Reserves one dinode image before acquiring metadata ownership. */

	/* Takes the mount the unwind runs against. */
	ms = state(inode->i_mount);
	if (inode->i_ino <= UFS_ROOT_INO)
		return EINVAL;

	/* Takes the staging the inode image is assembled in. */
	image = kern_malloc(sizeof(*image) + ms->super.bsize);
	if (image == NULL)
		return ENOMEM;
	block = (uint8_t *)(image + 1);
	kern_memset(&outcome, 0, sizeof(outcome));
	mutex_lock(&inode->i_lock);
	mutex_lock(&ms->lock);

	kern_memcpy(image, info(inode), sizeof(*image));
	image->inode.i_linkcount = 0;

	/* A writable volume publishes the unwind; a read-only one cannot. */
	if (ms->writable)
		error = prepare_inode_locked(&image->inode, block, &fragment);
	else
		error = EROFS;

	/* Publishes the emptied inode as one group of its own. */
	if (error == 0) {
		extent.target = fragment << ms->super.fsbtodb;
		extent.sectors = ms->super.bsize / UFS_SECTOR_SIZE;
		extent.payload = block;
		error = metadata_group_commit(inode->i_mount, &extent, 1, NULL,
					      &outcome);
	}

	/*
	 * Makes a proven zero-link owner eligible for checked resource
	 * reclamation.
	 */
	if (outcome.committed) {
		inode->i_linkcount = 0;
		inode->i_flags |= INODE_DEAD;
	}

	mutex_unlock(&ms->lock);
	mutex_unlock(&inode->i_lock);

	kern_free(image);

	/*
	 * Retains references and the original errno on an unsuccessful
	 * transition.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Discards an unpublished journal-backed creation through checked release
 * owners.
 */
static int
discard_reserved_inode(
	struct inode *inode)
{
	int error;

	/*
	 * Detaches borrowed endpoints before any final-reference destruction is
	 * possible.
	 */
	detach_new_socket_special(inode);

	/* Undoes the reservation as one journal group. */
	error = creation_unlink_group(inode);
	if (error == 0)
		error = reclaim_unlinked_inode(inode);
	if (error == 0) {
		inode_set_number(inode, 0);
		inode->i_flags |= INODE_DEAD;
	}

	inode_release(inode);

	/*
	 * Reports incomplete cleanup without hiding which persistent owners
	 * remain.
	 */

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes everything a file has written durable (BUG-307).
 *
 * On a volume whose metadata the batched journal carries, only the file's
 * own blocks are written from the cache, and then the running transaction
 * is committed, which holds the file's inode, its indirect blocks and the
 * allocation records of its blocks.  The commit writes, before it seals,
 * the data of the blocks it makes reachable (its ordered runs), so that
 * no such block is read back with its old owner's bytes; it writes
 * nothing else of the other files, whose writes wait for the flusher
 * instead of being chased through the whole cache again and again.  A
 * namespace change made before the sync (a new name, a rename) is in the
 * same transaction and is committed with it.  A volume without the batched
 * journal is synced whole, as before.
 */
static int
ufs_file_sync(
	struct file *file)
{
	struct inode *inode;
	struct mount *mountp;
	struct ufs_mount_state *ms;
	unsigned lost;
	int journaled;
	int writable;
	int own_error;
	int error;

	/* A call without a file has nothing to flush. */
	if (file == NULL)
		return EINVAL;
	inode = file->f_inode;
	mountp = inode->i_mount;

	/* Puts the inode as it now stands into the volume's metadata. */
	error = inode_sync(inode);
	if (error != 0)
		return error;

	/* Reads whether the batched journal carries the volume's metadata. */
	ms = state(mountp);
	mutex_lock(&ms->lock);

	journaled = ms->j3.active;

	mutex_unlock(&ms->lock);

	/*
	 * Without the batched journal the metadata is written where it lives
	 * or through the tail journal, which a whole sync drains; a volume
	 * that writes through has little left for it to write.
	 */
	if (!journaled) {
		/*
		 * The file's own blocks that wait in the cache are written
		 * first, for its own answer: the volume's sync below does not
		 * say whose content could not be written.
		 */
		mutex_lock(&inode->i_lock);

		own_error = file_writeback_locked(inode);

		mutex_unlock(&inode->i_lock);

		error = ufs_sync_volume(mountp, 0);
		if (error != 0)
			return error;

		/* A volume that stopped since it was mounted writes nothing: the file cannot be made durable. */
		writable = j3_writable(ms);
		if (!writable && (mountp->m_flags & MOUNT_READ_ONLY) == 0)
			return EROFS;

		/* A read-only volume may show what a flush of its disk lost. */
		lost = disk_flush_lost(mountp->m_disk);
		if (lost != 0)
			return EROFS;

		/* Reports why the file's blocks could not be written. */
		if (own_error != 0)
			return own_error;

		/* Succeeded: the volume is durable, and the file with it. */
		return 0;
	}

	/*
	 * Writes the file's own blocks that wait in the cache, before the
	 * commit seals the metadata that names them.
	 */
	mutex_lock(&inode->i_lock);

	error = file_writeback_locked(inode);

	mutex_unlock(&inode->i_lock);

	/* Reports why the file's blocks could not be written. */
	if (error != 0)
		return error;

	/* Commits the running transaction, and again while a held home is owed. */
	error = ufs_sync_journal(ms, mountp);
	if (error != 0)
		return error;

	/* A volume that stopped commits nothing: the file cannot be made durable. */
	if (!j3_writable(ms))
		return EROFS;

	/*
	 * Flushes the device: the commit's seal made the file's blocks and its
	 * metadata durable, and the content a commit holds in a block freed
	 * before it reaches its home only after the seal.
	 */
	error = bio_flush(mountp->m_disk);
	if (error != 0)
		return error;

	/* Succeeded: the file's data and metadata are on the device. */
	return 0;
}

/*
 * Writes the blocks of a regular file that wait in the cache, the inode's
 * lock held so that the block map holds still (BUG-307).  The indirect
 * blocks are metadata, which the journal carries, and are not written here.
 */
static int
file_writeback_locked(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	struct ufs_sync_run run;
	uint8_t sectors[UFS_NIADDR * UFS_SECTOR_SIZE];
	uint64_t blocks;
	uint64_t direct_blocks;
	uint64_t span;
	uint64_t used;
	uint64_t n;
	unsigned level;
	int error;

	/*
	 * Only a regular file keeps content in its blocks; a directory's
	 * blocks are metadata.  An inode without a home on the volume has no
	 * blocks of its own to write.
	 */
	if (inode->i_type != INODE_REG)
		return 0;
	if (inode->i_ino == 0)
		return 0;

	/* Counts the blocks the file's size reaches. */
	ms = state(inode->i_mount);
	ui = info(inode);
	blocks = 0;
	if (inode->i_size > 0)
		blocks = ((uint64_t)inode->i_size - 1U) / ms->super.bsize + 1U;

	/* Starts with no run gathered. */
	run.mountp = inode->i_mount;
	run.lba = 0;
	run.count = 0;

	/* Gathers the blocks the inode names itself. */
	direct_blocks = blocks;
	if (direct_blocks > UFS_NDADDR)
		direct_blocks = UFS_NDADDR;
	error = 0;
	for (n = 0; n < direct_blocks && error == 0; n++) {
		/* A hole has no block to write. */
		if (ui->direct[n] != 0)
			error = sync_run_add(&run, ui->direct[n]);
	}

	/* Reports why a direct block could not be gathered. */
	if (error != 0)
		return error;

	/* A file of direct blocks only has nothing more to walk. */
	blocks -= direct_blocks;
	if (blocks != 0) {
		/*
		 * Walks each indirect level the size reaches, each nindir times
		 * wider, reading entries into a sector of each level on the
		 * stack, so that a sync has no allocation to fail.
		 */
		span = ms->super.nindir;
		for (level = 0; level < UFS_NIADDR && blocks != 0 && error == 0; level++) {
			/* Walks the blocks of this level's tree. */
			used = blocks;
			if (used > span)
				used = span;
			error = sync_tree(&run, ui->indirect[level], level + 1U, used, sectors);
			blocks -= used;

			/* Widens the span for the next level, unless it cannot be represented. */
			if (error == 0 && blocks != 0) {
				if (span > UINT64_MAX / ms->super.nindir)
					error = EOVERFLOW;
				else
					span *= ms->super.nindir;
			}
		}

		/* Reports why the tree could not be walked. */
		if (error != 0)
			return error;

		/* A size past the last indirect level names more than a file can hold. */
		if (blocks != 0)
			return EFBIG;
	}

	/* Writes the last run gathered. */
	error = sync_run_write(&run);
	if (error != 0)
		return error;

	/* Succeeded: the file's cached blocks are on their way to the device. */
	return 0;
}

/*
 * Gathers the data blocks under one indirect block of the given depth (one
 * names data blocks), at most blocks of them, reading its entries a sector
 * at a time into the depth's sector of sectors.
 */
static int
sync_tree(
	struct ufs_sync_run *run,
	uint64_t fragment,
	unsigned depth,
	uint64_t blocks,
	uint8_t *sectors)
{
	const struct ufs_super *super;
	uint8_t *sector;
	uint64_t span;
	uint64_t child;
	uint64_t used;
	uint64_t lba;
	uint32_t index;
	uint32_t per_sector;
	unsigned level;
	int error;

	/* A level that is not there is a hole, with no blocks under it. */
	if (fragment == 0)
		return 0;

	/* Refuses a depth the walk does not reach and a block the volume could not hold. */
	super = &state(run->mountp)->super;
	if (depth == 0 || depth > UFS_NIADDR)
		return EINVAL;
	if (fragment >= super->size || super->frag > super->size - fragment)
		return EIO;

	/* Measures how many data blocks one entry of this level reaches. */
	span = 1;
	for (level = 1; level < depth; level++) {
		if (span > UINT64_MAX / super->nindir)
			return EOVERFLOW;
		span *= super->nindir;
	}

	/* Follows each entry the blocks reach, reading the entries a sector at a time. */
	sector = sectors + (size_t)(depth - 1U) * UFS_SECTOR_SIZE;
	per_sector = UFS_SECTOR_SIZE / 8U;
	index = 0;
	while (blocks != 0) {
		/* An indirect block names no more than nindir entries. */
		if (index >= super->nindir)
			return EIO;

		/* Reads the sector the next entries live in when the walk enters it. */
		if (index % per_sector == 0) {
			lba = (fragment << super->fsbtodb) + index / per_sector;
			error = read_metadata_sectors(run->mountp, lba, 1, sector);
			if (error != 0)
				return error;
		}

		/* Takes the entry and the blocks it reaches. */
		child = ufs_get64(sector, (size_t)(index % per_sector) * 8U, super->swapped);
		used = blocks;
		if (used > span)
			used = span;

		/* Gathers a data block, or walks the indirect block below. */
		error = 0;
		if (depth == 1U) {
			/* A hole has no block to write. */
			if (child != 0)
				error = sync_run_add(run, child);
		} else {
			error = sync_tree(run, child, depth - 1U, used, sectors);
		}

		/* Reports why the entry's blocks could not be gathered. */
		if (error != 0)
			return error;

		/* Steps to the next entry. */
		blocks -= used;
		index++;
	}

	/* Succeeded: every block under the indirect block is gathered. */
	return 0;
}

/*
 * Adds one data block to the run, first writing the run gathered so far
 * when the block does not follow it on the disk.  A block that the volume
 * could not hold is a damaged map.
 */
static int
sync_run_add(
	struct ufs_sync_run *run,
	uint64_t fragment)
{
	const struct ufs_super *super;
	uint64_t lba;
	uint64_t fragments;
	uint32_t sectors;
	int error;

	/* Refuses a block outside the volume. */
	super = &state(run->mountp)->super;
	if (fragment >= super->size)
		return EIO;

	/*
	 * Takes the whole block, or what the volume has of it: a file's last
	 * block may be fragments, and a write-back of the cache's lines past
	 * them writes only what is waiting there anyway.
	 */
	fragments = super->frag;
	if (fragments > super->size - fragment)
		fragments = super->size - fragment;
	lba = fragment << super->fsbtodb;
	sectors = (uint32_t)(fragments << super->fsbtodb);

	/* Extends the run when the block follows it and the count still fits. */
	if (run->count != 0 &&
	    run->lba + run->count == lba &&
	    run->count <= UINT32_MAX - sectors) {
		run->count += sectors;

		/* Succeeded: the block joined the run. */
		return 0;
	}

	/* Writes the run so far, since the block starts another. */
	error = sync_run_write(run);
	if (error != 0)
		return error;

	/* Starts the next run at the block. */
	run->lba = lba;
	run->count = sectors;

	/* Succeeded: the block starts the run. */
	return 0;
}

/* Writes the run's lines that wait in the cache, and empties the run. */
static int
sync_run_write(
	struct ufs_sync_run *run)
{
	int error;

	/* An empty run has nothing to write. */
	if (run->count == 0)
		return 0;

	/* Writes the cached dirty lines the run covers, leaving the device unflushed. */
	error = ufs_buf_writeback_cached(run->mountp->m_disk, run->lba, run->count);
	run->count = 0;
	if (error != 0)
		return error;

	/* Succeeded: the run is on its way to the device. */
	return 0;
}

/* Takes the storage of a new inode, which comes from the kernel heap. */
static int
ufs_alloc_inode(
	struct mount *mountp,
	struct inode **result)
{
	struct inode *allocated;

	(void)mountp;

	/* Takes the inode's storage from the heap. */
	allocated =
		(struct inode *)kern_calloc(1, sizeof(struct ufs_inode_info));
	if (allocated == NULL)
		return ENOMEM;

	/* Succeeded: the new inode. */
	*result = allocated;
	return 0;
}

/* Gives an inode slot back. */
static void
ufs_free_inode(
	struct inode *inode)
{
	/* Gives back a reclaim entry nothing queued, then the inode. */
	kern_free(info(inode)->reclaim_entry);
	kern_free(inode);
}

/* Reads and decodes the superblock of a volume. */
static int
ufs_read_super(
	struct disk *disk,
	struct ufs_super *super)
{
	uint8_t *buffer;
	uint64_t disk_sectors;
	int unsupported;
	int error;

	/* This driver reads disks whose blocks are whole sectors. */
	if (disk == NULL)
		return EOPNOTSUPP;
	unsupported = disk_sector_supported(disk);
	if (unsupported != 0)
		return EOPNOTSUPP;

	/* Takes the staging the superblock is read into. */
	buffer = kern_malloc(UFS_SBLOCK_SIZE);
	if (buffer == NULL)
		return ENOMEM;

	/* Reads the superblock from its fixed offset. */
	error = observed_disk_read(disk, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
				   UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	if (error == 0) {
		disk_sectors = ufs_disk_sectors(disk);
		error = ufs_super_decode(buffer, UFS_SBLOCK_SIZE,
					 disk_sectors, super);
	}

	/* A fragment smaller than the disk's block was not written on it. */
	if (error == 0 && super->fsize < disk->d_block_size)
		error = EOPNOTSUPP;

	kern_free(buffer);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Renders one nibble as a hexadecimal character. */
static char
ufs_identity_hex(
	unsigned value)
{
	/* The first ten values are digits. */
	if (value < 10U)
		return (char)('0' + value);

	/* The rest are the upper-case letters that follow them. */
	return (char)('A' + value - 10U);
}

/* Renders a 32-bit value as eight hexadecimal characters. */
static void
ufs_identity_hex32(
	char output[8],
	uint32_t value)
{
	unsigned index;

	/* Renders the value as eight hexadecimal digits. */
	for (index = 0; index < 8U; index++) {
		output[index] = ufs_identity_hex((value >> (28U - index * 4U)) & 15U);
	}
}

/* Copies a volume label out, replacing what it cannot show. */
static void
ufs_identity_label(
	char *output,
	size_t capacity,
	const uint8_t *input,
	size_t length)
{
	size_t end = length;
	size_t index;

	/* Trims the padding the format stores a label with. */
	while (end != 0U && (input[end - 1U] == ' ' || input[end - 1U] == 0U))
		end--;

	/* Refuses a label the caller buffer could not hold. */
	if (end >= capacity)
		end = capacity - 1U;

	/* Copies the trimmed label out. */
	for (index = 0; index < end; index++) {
		/* A byte outside printable ASCII is not shown as itself. */
		if (input[index] >= 0x20U && input[index] <= 0x7eU)
			output[index] = (char)input[index];
		else
			output[index] = '_';
	}

	output[end] = '\0';
}

/* Marks the volume clean or dirty in its superblock. */
static int
ufs_write_clean(
	struct mount *mountp,
	uint8_t clean)
{
	struct ufs_mount_state *ms;
	uint8_t *buffer;
	int marked;
	int passes;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);
	marked = 0;

	mutex_lock(&ms->lock);
	mutex_lock(&ms->journal_lock);

	error = journal_checkpoint_locked(mountp);

	mutex_unlock(&ms->journal_lock);

	/* The superblock is written from its staging: marking the volume asks for no memory. */
	buffer = scratch_take(ms, UFS_STAGE_SUPER, 0);

	/* Publishes the clean flag the next mount reads. */
	if (error == 0) {
		error = observed_disk_read(
			mountp->m_disk, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
			UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	}
	if (error == 0) {
		buffer[UFS_FS_CLEAN] = clean;
		if (clean != 0)
			marked = 1;
		error = write_sectors(
			mountp, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
			UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	}
	if (error == 0)
		error = disk_sync(mountp->m_disk);
	if (error == 0)
		ms->super.clean = clean;

	/*
	 * An unmount refused by an error that passes leaves the volume in use:
	 * the mark goes back, or a later stop or crash would be taken for a
	 * clean end.  The buffer holds the superblock only once it was marked.
	 */
	passes = io_error_passes(error);
	if (passes && marked) {
		buffer[UFS_FS_CLEAN] = 0;
		(void)write_sectors(
			mountp, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
			UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	}

	scratch_give(ms, UFS_STAGE_SUPER);
	mutex_unlock(&ms->lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Asks whether a disk carries a volume this driver can mount. */
static int
ufs_probe(
	struct disk *disk)
{
	int error;
	struct ufs_super s;

	/* A disk carries UFS only if its superblock reads. */
	error = ufs_read_super(disk, &s);

	/* Reports whether it did. */
	return error;
}

/* Counts every inode's usage to rebuild the quota records. */
static int
ufs_quota_rebuild(
	struct mount *mountp)
{
	uint64_t fragment;
	uint64_t loaded;
	uint64_t blocks;
	uint8_t *raw;
	uint16_t mode;
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint32_t cg;
	uint32_t index;
	int used;
	int error;

	ms = state(mountp);
	error = 0;

	/*
	 * No inode block is staged yet.  Fragment zero holds the boot area,
	 * never an inode block, so it cannot be mistaken for a staged one.
	 */
	loaded = 0;

	/* Takes the staging each inode block is read into. */
	block = kern_malloc(ms->super.bsize);
	if (block == NULL)
		return ENOMEM;
	/* Walks every cylinder group, charging the inodes it holds. */
	for (cg = 0; cg < ms->super.ncg && error == 0; cg++) {
		/* Reads the cylinder group being walked. */
		error = load_cg_locked(mountp, cg);
		if (error != 0)
			break;

		/* Walks the inodes of that group. */
		for (index = 0; index < ms->super.ipg; index++) {
			/*
			 * Asks the used map whether this number is handed out.
			 */
			used = bit_test(ms->cg + ms->cg_iusedoff, index);

			/* A clear bit in the used map names no inode. */
			if (!used)
				continue;
			fragment = cgstart(&ms->super, cg) + ms->super.iblkno +
				(index / ms->super.inopb) * ms->super.frag;

			/*
			 * Reads the block the inode lives in, once for all the
			 * inodes it holds: this walk only reads, so the staged
			 * copy stays what the disk holds.
			 */
			if (fragment != loaded) {
				error = read_block(mountp, fragment, block);
				if (error != 0)
					break;
				loaded = fragment;
			}
			raw = block +
				(index % ms->super.inopb) * UFS_DINODE_SIZE;

			/* Validates the selected mode. */
			mode = ufs_get16(raw, UFS_DI_MODE,
					 ms->super.swapped);
			if (mode == 0)
				continue;

			/* Reads the block count this inode is charged for. */
			blocks = ufs_get64(raw, UFS_DI_BLOCKS,
					   ms->super.swapped);
			if (blocks % (ms->super.bsize / UFS_SECTOR_SIZE) != 0) {
				error = EIO;
				break;
			}

			/* Charges the inode and its blocks to its owner. */
			error = quota_rebuild_add(
				&ms->quota,
				ufs_get32(raw, UFS_DI_UID,
					  ms->super.swapped),
				ufs_get32(raw, UFS_DI_GID,
					  ms->super.swapped),
				blocks / (ms->super.bsize / UFS_SECTOR_SIZE),
				1);
			if (error != 0)
				break;
		}
	}

	kern_free(block);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the quota configuration the root inode carries.  *configured
 * tells whether the volume has one at all.
 */
static int
ufs_quota_load(
	struct mount *mountp,
	struct inode *root,
	int *configured)
{
	struct ufs_mount_state *ms;
	uint8_t *buffer;
	ssize_t length;
	ssize_t loaded;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);
	*configured = 0;

	/* Asks how long the stored quota configuration is. */
	length = ufs_getxattr(root, UFS_QUOTA_XATTR, NULL, 0);
	if (length == -ENODATA)
		return 0;
	*configured = 1;

	/* Failed: reports why the attribute could not be read. */
	if (length < 0)
		return (int)-length;

	/* A volume with no configuration, or one too long, loads nothing. */
	if (length == 0 || (size_t)length > ms->super.bsize)
		return EINVAL;

	/* Takes the staging the configuration is read into. */
	buffer = kern_malloc((size_t)length);
	if (buffer == NULL)
		return ENOMEM;

	loaded = ufs_getxattr(root, UFS_QUOTA_XATTR, buffer, (size_t)length);
	if (loaded == length) {
		/* Parses the configuration the attribute held. */
		error = quota_import_config(&ms->quota, buffer,
					    (size_t)length);
	} else if (loaded < 0) {
		/* The read failed, reporting its error negated. */
		error = (int)-loaded;
	} else {
		/* A short read means the attribute was truncated. */
		error = EIO;
	}
	kern_free(buffer);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Serves one request against the snapshot's own disk. */
static int
snapshot_disk_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct ufs_mount_state *ms;
	size_t moved;
	int error;

	/* A request that names no disk has no mount state behind it. */
	ms = NULL;
	if (disk != NULL)
		ms = disk->d_data;

	/* Rejects a call that names no mount or no request. */
	if (ms == NULL || bio == NULL)
		return EINVAL;

	/* The callback context owns a disk pointer; it is not itself a disk. */
	if (bio->b_op == BIO_FLUSH)
		error = disk_sync(ms->snapshot_io.disk);
	else if (bio->b_op != BIO_READ) {
		error = EROFS;
	} else {
		mutex_lock(&ms->snapshot_lock);
		error = ufs_snapshot_read(&ms->snapshot,
					  bio->b_mapped_block,
					  bio->b_block_count, bio->b_data);
		mutex_unlock(&ms->snapshot_lock);
	}

	/* Only a read that succeeded has moved any bytes into the buffer. */
	moved = 0;
	if (error == 0 && bio->b_op == BIO_READ)
		moved = (size_t)bio->b_block_count * UFS_SECTOR_SIZE;

	bio_complete(bio, error, moved);

	/* Succeeded. */
	return 0;
}

/* Publishes the snapshot as a read-only disk of its own. */
static int
snapshot_disk_publish(
	struct ufs_mount_state *ms)
{
	struct disk *disk;
	unsigned number;
	int error;
	unsigned attempt;

	/* Succeeded: the snapshot device is already published. */
	if (ms->snapshot_disk != NULL)
		return 0;

	/* Tries each free disk slot in turn. */
	for (attempt = 0; attempt < DISK_MAX; attempt++) {
		disk = disk_alloc();
		number = snapshot_disk_sequence++;

		/* A slot that holds no disk cannot be taken. */
		if (disk == NULL)
			return ENOSPC;
		kern_memcpy(disk->d_name, "ufssnap", 7);

		/* The name has room for two digits and no more. */
		if (number >= 100U)
			number %= 100U;

		/* Renders the slot number into the device name. */
		if (number >= 10U) {
			disk->d_name[7] = (char)('0' + number / 10U);
			disk->d_name[8] = (char)('0' + number % 10U);
			disk->d_name[9] = '\0';
		} else {
			disk->d_name[7] = (char)('0' + number);
			disk->d_name[8] = '\0';
		}

		/* Describes it as a read-only disk of the same size. */
		disk->d_flags = DISK_READ_ONLY;
		disk->d_block_size = UFS_SECTOR_SIZE;
		disk->d_block_count = ms->snapshot.volume_sectors;
		disk->d_max_transfer_blocks = 128;
		disk->d_ops = &snapshot_disk_ops;
		disk->d_data = ms;

		/* Publishes the snapshot as a disk of its own. */
		error = disk_create(disk);
		if (error == 0) {
			ms->snapshot_disk = disk;

			/* Succeeded. */
			return 0;
		}

		(void)disk_destroy(disk);

		/* A name already taken is tried again with the next number. */
		if (error != EEXIST)
			return error;
	}

	/* Failed. */
	return ENOSPC;
}

/* Takes that snapshot disk back out of service. */
static int
snapshot_disk_remove(
	struct ufs_mount_state *ms)
{
	struct disk *disk = ms->snapshot_disk;
	int error;

	/* A device that was never published has nothing to remove. */
	if (disk == NULL)
		return 0;

	/* Takes the device out of service, if nothing is using it. */
	error = disk_gone_if_idle(disk);
	if (error != 0)
		return error;

	/* Destroys the device now that nothing can reach it. */
	error = disk_destroy(disk);
	if (error == 0)
		ms->snapshot_disk = NULL;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives a mount's private state and everything it holds back. */
static void
ufs_state_free(
	struct ufs_mount_state *ms)
{
	/* Freeing a mount that was never set up does nothing. */
	if (ms == NULL)
		return;

	/* Gives back what the scan for orphans left. */
	orphan_list_free(ms);
	kern_free(ms->orphan.scan_ndir);

	journal_image_free(ms);
	buf_view_release(&ms->cg_view);
	kern_free(ms->j3.extents);
	kern_free(ms->snapshot_map);
	kern_free(ms->cg);
	j3_release_memory(ms);
	scratch_pool_free(ms);
	kern_free(ms);
}

/* Writes the quota records back to the volume. */
static int
ufs_quota_persist(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_op op;
	uint8_t *buffer;
	size_t length;
	int error;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* A read-only volume, or one without a root, stores nothing. */
	if (!ms->writable || mountp->m_root == NULL)
		return EROFS;

	/* Takes the staging the configuration is written from. */
	buffer = kern_malloc(ms->super.bsize);
	if (buffer == NULL)
		return ENOMEM;

	/* Begins the operation the attribute's write nests in. */
	error = j3_op_begin(ms, mountp, J3_OP_QUOTA, &op);
	if (error != 0) {
		kern_free(buffer);
		return error;
	}

	/* Renders the configuration as the attribute stores it. */
	error = quota_export_config(&ms->quota, buffer, ms->super.bsize, &length);
	if (error == 0) {
		error = ufs_setxattr(mountp->m_root, UFS_QUOTA_XATTR, buffer, length, 0);
	}
	j3_op_end(ms, &op);
	if (error == 0)
		error = disk_sync(mountp->m_disk);
	kern_free(buffer);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Asks whether the recovery of orphans may pass over steps a crash already
 * did: only on a volume whose last session ran the batched journal (its
 * locator was found by this mount's replay) and that no mount marked as
 * needing a check since it last crashed without a journal.  Orphans such a
 * session left stay until fsck has checked the volume.
 */
static int
orphan_lenient_allowed(
	const struct ufs_mount_state *ms)
{
	/* Without the journal at the replay, nothing is passed over. */
	if (!ms->orphan.journal_was_present)
		return 0;

	/* Nor while the volume waits for fsck. */
	if ((ms->super.flags & UFS_FS_FLAG_CHECK_NEEDED) != 0)
		return 0;

	/* Succeeded: steps already done may be passed over. */
	return 1;
}

/*
 * Marks the volume as needing a check by fsck, through to the device:
 * a crash without a journal left its metadata in any part of its delayed
 * writes.  Only fsck clears the mark.
 */
static int
ufs_write_check_needed(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	uint8_t *buffer;
	uint32_t flags;
	int error;

	/* A volume already marked needs nothing written. */
	ms = state(mountp);
	if ((ms->super.flags & UFS_FS_FLAG_CHECK_NEEDED) != 0)
		return 0;

	/* Takes the staging the superblock is written from. */
	buffer = kern_malloc(UFS_SBLOCK_SIZE);
	if (buffer == NULL)
		return ENOMEM;

	mutex_lock(&ms->lock);

	/* Reads the superblock and sets the mark in its flags. */
	error = observed_disk_read(mountp->m_disk, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
				   UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	if (error == 0) {
		flags = ufs_get32(buffer, UFS_FS_FLAGS, ms->super.swapped);
		flags |= UFS_FS_FLAG_CHECK_NEEDED;
		ufs_put32(buffer, UFS_FS_FLAGS, flags, ms->super.swapped);
		error = write_sectors(mountp, UFS_SBLOCK_OFFSET / UFS_SECTOR_SIZE,
				      UFS_SBLOCK_SIZE / UFS_SECTOR_SIZE, buffer);
	}

	/* Makes the mark durable before any orphan is touched. */
	if (error == 0)
		error = disk_sync(mountp->m_disk);
	if (error == 0)
		ms->super.flags |= UFS_FS_FLAG_CHECK_NEEDED;

	mutex_unlock(&ms->lock);

	kern_free(buffer);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the volume waits for fsck. */
	kern_logf("ufs: %s: the volume crashed without a journal and is marked as needing fsck; orphans it cannot vouch for are left until then\n",
		  mountp->m_disk->d_name);
	return 0;
}

/*
 * Tells the recovery of an orphan that the device failed one of its reads,
 * writes or flushes.  A lack of memory is not the device's failure.
 */
static void
orphan_note_device_error(
	struct ufs_mount_state *ms,
	int error)
{
	/* Only a failure during the recovery is noted. */
	if (ms == NULL || !ms->orphan.recovering)
		return;

	/* Nor is a lack of memory or a success. */
	if (error == 0 || error == ENOMEM)
		return;

	ms->orphan.device_error = error;
}

/*
 * Reclaims one validated zero-link identity without publishing a cache object.
 */
static int
orphan_recover_one(
	struct mount *mountp,
	uint32_t number,
	const uint8_t *raw,
	struct ufs_inode_info *owner)
{
	struct ufs_mount_state *ms;
	size_t bytes;
	uint16_t mode;
	int listed;
	int error;

	/*
	 * Requires grouped release and retirement before permitting recovery
	 * mutations.
	 */
	ms = state(mountp);

	/*
	 * An inode whose type is already gone was cut after the reclaim
	 * published it empty: only its number is left to give back.  Without
	 * the batched journal it is refused below like any inode without a
	 * type, and so left for fsck (orphan_keep).
	 */
	mode = ufs_get16(raw, UFS_DI_MODE, ms->super.swapped);
	if (mode == 0 && ms->orphan.lenient) {
		error = orphan_release_untyped(mountp, number, raw);

		/* Reports how the release went. */
		return error;
	}

	/*
	 * Sizes the staging from the images the recovery will hold, on a
	 * volume with the tail journal, whose grouped retirement needs the
	 * room; another volume retires the inode by the ordered steps of a
	 * write-through volume (ws073-p054).
	 */
	bytes = 3U * ms->super.bsize + UFS_SBLOCK_SIZE;
	if (ms->journal_enabled &&
	    (ms->journal.sector_count <= 2U ||
	     bytes / UFS_SECTOR_SIZE > UFS_JOURNAL_GROUP_SECTORS ||
	     bytes / UFS_SECTOR_SIZE > ms->journal.sector_count - 2U)) {
		/* Failed. */
		return EOPNOTSUPP;
	}

	kern_memset(owner, 0, sizeof(*owner));
	owner->inode.i_mount = mountp;

	(void)mutex_init(&owner->inode.i_lock, LOCK_RANK_INODE, "ufs orphan");

	/* Decodes the raw inode, allowing the zero link count of an orphan. */
	error = decode_inode_raw(&owner->inode, raw, number, 1);
	if (error != 0)
		return error;

	/*
	 * Without the batched journal a block the orphan names may already be
	 * free, and the reclaim would stop at it halfway: such an orphan is
	 * refused before anything is changed, and so left for fsck.
	 */
	if (!ms->orphan.lenient) {
		error = orphan_check_blocks(mountp, &owner->inode);
		if (error != 0)
			return error;
	}

	/* Lists the orphan for the batched journal's worker when it may be reclaimed later. */
	if (ms->orphan.listing) {
		error = orphan_list_one(mountp, &owner->inode, &listed);
		if (error != 0)
			return error;
		if (listed) {
			ms->orphan.listed_current = 1;
			return 0;
		}
		ms->orphan.scan_inline++;
		ms->orphan.inline_done = 1;
	}

	/*
	 * Reuses checked pointer/xattr/bitmap owners and their conservative
	 * outcomes.
	 */
	error = reclaim_unlinked_inode(&owner->inode);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports in is_free whether the free map calls any fragment of a block free. */
static int
orphan_block_free(
	struct mount *mountp,
	uint64_t fragment,
	int *is_free)
{
	struct ufs_mount_state *ms;
	uint64_t start;
	uint32_t ndblk;
	uint32_t cg;
	uint32_t end;
	uint32_t local;
	uint32_t n;
	int bit;
	int error;

	ms = state(mountp);
	local = 0;
	*is_free = 0;

	/* Finds the cylinder group the block lives in. */
	cg_search_range(&ms->super, fragment, &cg, &end);
	for (; cg < end; cg++) {
		start = cgstart(&ms->super, cg);

		/* The data blocks of a group end where its metadata begins. */
		ndblk = cg_ndblk(&ms->super, cg);
		if (fragment >= start + ms->super.dblkno &&
		    fragment + ms->super.frag <= start + ndblk) {
			local = (uint32_t)(fragment - start);
			break;
		}
	}

	/* A block that belongs to no group means the pointer is corrupt. */
	if (cg == end)
		return EIO;

	mutex_lock(&ms->lock);

	/* Reads that cylinder group's free map. */
	error = load_cg_locked(mountp, cg);
	if (error != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return error;
	}

	/* Asks the free map about every fragment of the block. */
	for (n = 0; n < ms->super.frag; n++) {
		bit = bit_test(ms->cg + ms->cg_freeoff, local + n);
		if (bit)
			*is_free = 1;
	}

	mutex_unlock(&ms->lock);

	/* Succeeded. */
	return 0;
}

/*
 * Refuses an orphan's block, or one an indirect block of depth levels names
 * under it, that the free map calls free.
 */
static int
orphan_check_tree(
	struct mount *mountp,
	uint32_t number,
	uint64_t fragment,
	unsigned depth)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint64_t child;
	unsigned index;
	int is_free;
	int error;

	ms = state(mountp);

	/* A pointer that names no block has nothing to check. */
	if (fragment == 0)
		return 0;

	/* Asks the free map about the block itself. */
	error = orphan_block_free(mountp, fragment, &is_free);
	if (error != 0)
		return error;

	/* A block the free map calls free is owned by no one: the orphan is refused. */
	if (is_free) {
		ms->orphan.names_free_block = 1;
		kern_logf("ufs: %s: orphaned inode %u names block %llu, which is already free\n",
			  mountp->m_disk->d_name,
			  number,
			  (unsigned long long)fragment);

		/* Failed. */
		return EIO;
	}

	/* A data block names nothing below it. */
	if (depth == 0)
		return 0;

	/* Takes the staging the indirect block is read into. */
	block = kern_malloc(ms->super.bsize);
	if (block == NULL)
		return ENOMEM;

	/* Reads the indirect block. */
	error = read_block(mountp, fragment, block);

	/* Checks every block it names, one level down. */
	for (index = 0; error == 0 && index < ms->super.nindir; index++) {
		child = ufs_get64(block, (size_t)index * 8U, ms->super.swapped);
		error = orphan_check_tree(mountp, number, child, depth - 1U);
	}

	kern_free(block);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Refuses an orphan that names a block the free map already calls free. */
static int
orphan_check_blocks(
	struct mount *mountp,
	struct inode *inode)
{
	struct ufs_inode_info *ui;
	uint32_t number;
	unsigned n;
	int error;

	ui = info(inode);
	number = (uint32_t)inode->i_ino;

	/* Checks the direct blocks. */
	for (n = 0; n < UFS_NDADDR; n++) {
		error = orphan_check_tree(mountp, number, ui->direct[n], 0);
		if (error != 0)
			return error;
	}

	/* The trees under the indirect pointers, one level deeper each. */
	for (n = 0; n < UFS_NIADDR; n++) {
		error = orphan_check_tree(mountp, number, ui->indirect[n], n + 1U);
		if (error != 0)
			return error;
	}

	/* And the attribute blocks. */
	for (n = 0; n < UFS_NXADDR; n++) {
		error = orphan_check_tree(mountp, number, ui->extattr[n], 0);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Gives back the number of an orphan whose type is already gone.  A reclaim
 * publishes the inode without a type only after it freed the inode's blocks,
 * so such an inode names none; one that still names blocks did not come from
 * a reclaim, and those blocks may belong to another file now.  That inode is
 * left as it is, its blocks and its number, for fsck to judge with all of it
 * in hand, and the volume is not marked clean.  The quota's count passed the
 * inode over, so the release credits nothing.
 */
static int
orphan_release_untyped(
	struct mount *mountp,
	uint32_t number,
	const uint8_t *raw)
{
	struct ufs_mount_state *ms;
	uint64_t pointer;
	uid_t uid;
	gid_t gid;
	unsigned n;
	int names_blocks;
	int error;

	ms = state(mountp);
	names_blocks = 0;

	/* Asks whether any direct pointer is still set. */
	for (n = 0; n < UFS_NDADDR; n++) {
		pointer = ufs_get64(raw, UFS_DI_DB + n * 8U, ms->super.swapped);
		if (pointer != 0)
			names_blocks = 1;
	}

	/* Or any indirect one. */
	for (n = 0; n < UFS_NIADDR; n++) {
		pointer = ufs_get64(raw, UFS_DI_IB + n * 8U, ms->super.swapped);
		if (pointer != 0)
			names_blocks = 1;
	}

	/* Or any pointer to an attribute block. */
	for (n = 0; n < UFS_NXADDR; n++) {
		pointer = ufs_get64(raw, UFS_DI_EXTB + n * 8U, ms->super.swapped);
		if (pointer != 0)
			names_blocks = 1;
	}

	/* Leaves an inode that still names blocks to fsck, untouched. */
	if (names_blocks) {
		kern_logf("ufs: %s: orphaned inode %u has no type but still names blocks; it is left for fsck\n",
			  mountp->m_disk->d_name,
			  number);
		ms->orphan.left = 1;

		/* Succeeded: the mount goes on without it. */
		return 0;
	}

	/* Gives the number back without a quota credit. */
	uid = ufs_get32(raw, UFS_DI_UID, ms->super.swapped);
	gid = ufs_get32(raw, UFS_DI_GID, ms->super.swapped);
	error = release_inode_number(mountp, number, uid, gid, 0);

	/* Reports how the release went. */
	return error;
}

/*
 * Decides whether the mount goes on past an orphan it could not recover:
 * reports zero to keep the orphan and go on, or the error that fails the
 * mount.  A failure of the device fails the mount, as does a recovery that
 * stopped the volume's writes (its on-disk state is then uncertain), and an
 * orphan that names a block the free map calls free: the mount would hand
 * that block to another file, and a later recovery of the orphan would free
 * it from under that file.  Any other failure leaves the orphan as it is, an
 * inode nothing names whose blocks stay in use, for fsck or the next mount:
 * it costs space but no other file, and one bad orphan must not keep the
 * root from being mounted read-write.
 */
static int
orphan_keep(
	struct mount *mountp,
	uint32_t number,
	int error)
{
	struct ufs_mount_state *ms;

	ms = state(mountp);

	/* A failure of the device fails the mount. */
	if (ms->orphan.device_error != 0)
		return ms->orphan.device_error;

	/* So does a recovery that left the volume refusing writes. */
	if (!ms->writable)
		return error;

	/* And an orphan whose blocks may be handed out again. */
	if (ms->orphan.names_free_block)
		return error;

	/* Keeps the orphan, says so, and leaves the volume unclean. */
	kern_logf("ufs: %s: orphaned inode %u could not be recovered (error %d); it is left for fsck\n",
		  mountp->m_disk->d_name,
		  number,
		  error);
	ms->orphan.left = 1;

	/* Succeeded: the mount goes on. */
	return 0;
}

/*
 * Marks a block a listed orphan names in the scan's claims, and reports in
 * *overlaps a block an orphan already claimed (another one, or the same
 * one twice).  The claims hold a bit for each block of a cylinder group,
 * taken when the group is first needed.
 */
static int
orphan_claim_mark(
	struct mount *mountp,
	uint64_t fragment,
	int *overlaps)
{
	struct ufs_mount_state *ms;
	uint8_t *claims;
	uint64_t local;
	uint64_t start;
	uint32_t ndblk;
	uint32_t cg;
	uint32_t end;
	uint32_t blocks;
	int claimed;

	/* Finds the group the block lives in, and the block's place in it. */
	ms = state(mountp);
	local = 0;
	cg_search_range(&ms->super, fragment, &cg, &end);
	for (; cg < end; cg++) {
		start = cgstart(&ms->super, cg);
		ndblk = cg_ndblk(&ms->super, cg);
		if (fragment >= start + ms->super.dblkno &&
		    fragment + ms->super.frag <= start + ndblk) {
			local = (fragment - start) / ms->super.frag;
			break;
		}
	}

	/* A block that belongs to no group means the pointer is corrupt. */
	if (cg == end)
		return EIO;
	blocks = ms->super.fpg / ms->super.frag;

	/* Takes the group's claims the first time. */
	claims = ms->orphan.claims[cg];
	if (claims == NULL) {
		claims = kern_calloc(1, (blocks + 7U) / 8U);
		if (claims == NULL)
			return ENOMEM;
		ms->orphan.claims[cg] = claims;
	}

	/* A block already claimed is named twice; otherwise it is claimed now. */
	claimed = bit_test(claims, (uint32_t)local);
	if (claimed)
		*overlaps = 1;
	else
		bit_set(claims, (uint32_t)local);

	/* Succeeded. */
	return 0;
}

/*
 * Walks, reading only, the whole tree of blocks an orphan's pointer names
 * at depth levels of indirection: reports in *names_free a block the free
 * map calls free (whose contents are not walked), and with claim marks
 * every other block in the scan's claims, reporting in *overlaps one
 * already claimed.
 */
static int
orphan_claim_tree(
	struct mount *mountp,
	uint64_t fragment,
	unsigned depth,
	int claim,
	int *names_free,
	int *overlaps)
{
	struct ufs_mount_state *ms;
	uint8_t *block;
	uint64_t child;
	unsigned index;
	int is_free;
	int error;

	ms = state(mountp);

	/* A pointer that names no block has nothing to walk. */
	if (fragment == 0)
		return 0;

	/* Asks the free map about the block itself. */
	error = orphan_block_free(mountp, fragment, &is_free);
	if (error != 0)
		return error;

	/* A free block is noted, and what it holds is nobody's. */
	if (is_free) {
		*names_free = 1;
		return 0;
	}

	/* Claims the block. */
	if (claim) {
		error = orphan_claim_mark(mountp, fragment, overlaps);
		if (error != 0)
			return error;
	}

	/* A data block names nothing below it. */
	if (depth == 0)
		return 0;

	/* Takes the staging the indirect block is read into. */
	block = kern_malloc(ms->super.bsize);
	if (block == NULL)
		return ENOMEM;

	/* Reads the indirect block, and walks every block it names, one level down. */
	error = read_block(mountp, fragment, block);
	for (index = 0; error == 0 && index < ms->super.nindir; index++) {
		child = ufs_get64(block, (size_t)index * 8U, ms->super.swapped);
		error = orphan_claim_tree(mountp, child, depth - 1U, claim, names_free, overlaps);
	}

	kern_free(block);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Walks every block an orphan's inode names (orphan_claim_tree). */
static int
orphan_claim_blocks(
	struct mount *mountp,
	struct inode *inode,
	int claim,
	int *names_free,
	int *overlaps)
{
	struct ufs_inode_info *ui;
	unsigned n;
	int error;

	/* Nothing noted yet. */
	ui = info(inode);
	*names_free = 0;
	*overlaps = 0;

	/* The direct blocks. */
	for (n = 0; n < UFS_NDADDR; n++) {
		error = orphan_claim_tree(mountp, ui->direct[n], 0, claim, names_free, overlaps);
		if (error != 0)
			return error;
	}

	/* The trees under the indirect pointers, one level deeper each. */
	for (n = 0; n < UFS_NIADDR; n++) {
		error = orphan_claim_tree(mountp, ui->indirect[n], n + 1U, claim, names_free, overlaps);
		if (error != 0)
			return error;
	}

	/* And the attribute blocks. */
	for (n = 0; n < UFS_NXADDR; n++) {
		error = orphan_claim_tree(mountp, ui->extattr[n], 0, claim, names_free, overlaps);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Decides, for an orphan with a type, whether the scan lists it for the
 * batched journal's worker rather than reclaim it now: only an orphan
 * whose blocks are all allocated, and named by no other orphan, may be
 * reclaimed after the mount is published, when a block the free map calls
 * free could be another file's.  Reports in *listed whether it was listed.
 * An orphan two orphans share a block with sends every listed orphan back
 * to the scan (orphan_list_settle).  Without the journal's leniency the
 * claims go on being made after that, so that every later orphan that
 * shares a block with one already met is left too (EBUSY): none of the
 * shared blocks is freed, and none goes to another file.
 */
static int
orphan_list_one(
	struct mount *mountp,
	struct inode *inode,
	int *listed)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_reclaim *entry;
	int names_free;
	int overlaps;
	int error;

	ms = state(mountp);
	*listed = 0;

	/* Once two orphans shared a block, with leniency every orphan is reclaimed in the scan. */
	if (ms->orphan.overlap && ms->orphan.lenient)
		return 0;

	/* Walks the whole tree, claiming its blocks. */
	error = orphan_claim_blocks(mountp, inode, 1, &names_free, &overlaps);

	/* Without memory for the claims the orphan cannot be checked, and is reclaimed now. */
	if (error == ENOMEM)
		return 0;
	if (error != 0)
		return error;

	/* Two orphans name one block: nothing is listed from here on. */
	if (overlaps) {
		ms->orphan.overlap = 1;
		ms->orphan.scan_overlap++;

		/* Without the journal's leniency, neither may be reclaimed: they are left for fsck. */
		if (!ms->orphan.lenient)
			return EBUSY;
		return 0;
	}

	/* An orphan that names a free block is reclaimed now, while nothing else takes blocks. */
	if (names_free)
		return 0;

	/* Lists the orphan from its disk inode; without memory for the entry it is reclaimed now. */
	entry = kern_calloc(1, sizeof(*entry));
	if (entry == NULL)
		return 0;
	j3_reclaim_fill(entry, inode);
	entry->from_scan = 1;
	if (ms->orphan.list_tail != NULL)
		ms->orphan.list_tail->next = entry;
	else
		ms->orphan.list_head = entry;
	ms->orphan.list_tail = entry;
	ms->orphan.list_count++;
	ms->orphan.scan_queued++;
	*listed = 1;

	/* Succeeded: the worker will reclaim it. */
	return 0;
}

/*
 * Reclaims a listed orphan in the scan: the mount is private, its
 * recovery flags are set.  A directory reclaimed so leaves its group one
 * directory fewer than the scan counted, which is written.
 */
static int
orphan_list_reclaim(
	struct mount *mountp,
	struct ufs_inode_info *owner,
	struct ufs_j3_reclaim *entry)
{
	struct ufs_mount_state *ms;
	uint32_t cg;
	int error;

	/* Makes the private inode, and reclaims it. */
	ms = state(mountp);
	j3_reclaim_owner(mountp, owner, entry);
	ms->orphan.device_error = 0;
	ms->orphan.names_free_block = 0;
	ms->orphan.scan_inline++;
	error = reclaim_unlinked_inode(&owner->inode);
	if (error != 0) {
		/* Decides whether the mount goes on without it. */
		error = orphan_keep(mountp, (uint32_t)entry->ino, error);

		/* Reports a failure that fails the mount. */
		if (error != 0)
			return error;

		/* Succeeded: the orphan is left, and still counted. */
		return 0;
	}
	ms->orphan.inline_done = 1;

	/* A reclaimed directory leaves its group one fewer. */
	if (entry->type == INODE_DIR && ms->orphan.scan_ndir != NULL) {
		cg = (uint32_t)(entry->ino / ms->super.ipg);
		ms->orphan.scan_ndir[cg]--;
		error = orphan_recount_directories(mountp, cg, ms->orphan.scan_ndir[cg]);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reclaims every listed orphan in the scan, the recovery's flags set by
 * the caller, and empties the list.
 */
static int
orphan_list_reclaim_all(
	struct mount *mountp,
	struct ufs_inode_info *owner)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_reclaim *entry;
	int error;

	/* Takes the entries one at a time from the head. */
	ms = state(mountp);
	error = 0;
	while (ms->orphan.list_head != NULL && error == 0) {
		entry = ms->orphan.list_head;
		ms->orphan.list_head = entry->next;
		ms->orphan.list_count--;
		error = orphan_list_reclaim(mountp, owner, entry);
		kern_free(entry);
	}

	/* An orphan taken off the list and not reclaimed is left for a later scan. */
	if (error != 0)
		ms->orphan.left = 1;
	if (ms->orphan.list_head == NULL)
		ms->orphan.list_tail = NULL;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the list is empty. */
	return 0;
}

/*
 * Settles the list at the end of the scan, its flags still set.  Once two
 * orphans were found to share a block, every listed orphan is reclaimed
 * now, the journal's leniency passing over a block freed twice, or, on a
 * volume without it, left for fsck.  Then, as long as the scan reclaimed an
 * orphan itself, every listed orphan is walked again: an orphan reclaimed
 * now may have freed a block a listed one names, and a listed orphan that
 * names a free block is reclaimed now too.
 */
static int
orphan_list_settle(
	struct mount *mountp,
	struct ufs_inode_info *owner)
{
	struct ufs_mount_state *ms;
	struct ufs_j3_reclaim **link;
	struct ufs_j3_reclaim *entry;
	struct ufs_j3_reclaim *previous;
	int names_free;
	int overlaps;
	int error;

	ms = state(mountp);

	/* Nothing listed, nothing to settle. */
	if (ms->orphan.list_head == NULL)
		return 0;

	/* Orphans that share blocks are all reclaimed now, or all left. */
	if (ms->orphan.overlap) {
		if (ms->orphan.lenient) {
			error = orphan_list_reclaim_all(mountp, owner);
			if (error != 0)
				return error;

			/* Succeeded. */
			return 0;
		}
		kern_logf("ufs: %s: orphaned inodes name the same blocks; %u of them are left for fsck\n",
			  mountp->m_disk->d_name,
			  ms->orphan.list_count);
		orphan_list_free(ms);
		ms->orphan.left = 1;

		/* Succeeded: the orphans stay as they are. */
		return 0;
	}

	/* Walks the list again while the scan reclaimed orphans itself. */
	while (ms->orphan.inline_done) {
		ms->orphan.inline_done = 0;
		previous = NULL;
		link = &ms->orphan.list_head;
		while (*link != NULL) {
			/* Asks whether the listed orphan now names a free block. */
			entry = *link;
			j3_reclaim_owner(mountp, owner, entry);
			error = orphan_claim_blocks(mountp, &owner->inode, 0, &names_free, &overlaps);
			if (error != 0)
				return error;
			if (!names_free) {
				previous = entry;
				link = &entry->next;
				continue;
			}

			/* Takes it off the list and reclaims it now. */
			*link = entry->next;
			if (ms->orphan.list_tail == entry)
				ms->orphan.list_tail = previous;
			ms->orphan.list_count--;
			ms->orphan.scan_queued--;
			error = orphan_list_reclaim(mountp, owner, entry);
			kern_free(entry);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: every listed orphan names allocated blocks only. */
	return 0;
}

/*
 * Reclaims every listed orphan on a mount whose batched journal did not
 * open, before its writes are delayed: the private mount, the recovery's
 * flags set again as the scan had them.
 */
static int
orphan_list_inline(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *owner;
	int error;

	/* Nothing listed. */
	ms = state(mountp);
	if (ms->orphan.list_head == NULL)
		return 0;

	/* Takes the private inode the reclaims go through. */
	owner = kern_calloc(1, sizeof(*owner));
	if (owner == NULL)
		return ENOMEM;

	/* Reclaims them as the scan would have. */
	namespace_enter(ms);
	ms->orphan.recovering = 1;
	ms->orphan.lenient = orphan_lenient_allowed(ms);
	error = orphan_list_reclaim_all(mountp, owner);
	ms->orphan.recovering = 0;
	ms->orphan.lenient = 0;
	namespace_leave(ms);

	kern_free(owner);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: no orphan is left listed. */
	return 0;
}

/* Gives back the scan's list, its claims and its directory counts. */
static void
orphan_list_free(
	struct ufs_mount_state *ms)
{
	struct ufs_j3_reclaim *entry;
	uint32_t cg;

	/* The listed entries. */
	while (ms->orphan.list_head != NULL) {
		entry = ms->orphan.list_head;
		ms->orphan.list_head = entry->next;
		kern_free(entry);
	}
	ms->orphan.list_tail = NULL;
	ms->orphan.list_count = 0;

	/* The claims of each group. */
	if (ms->orphan.claims != NULL) {
		for (cg = 0; cg < ms->super.ncg; cg++)
			kern_free(ms->orphan.claims[cg]);
		kern_free(ms->orphan.claims);
		ms->orphan.claims = NULL;
	}
}

/*
 * Hands the scan's list to the batched journal's reclaim worker, once the
 * mount can no longer fail, and counts the scan's choices.
 */
static void
orphan_list_queue(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct ufs_j3_reclaim *entry;

	j3 = &ms->j3;
	mutex_lock(&j3->lock);

	/* Counts what the scan did with the orphans. */
	j3->stats.scan_queued = ms->orphan.scan_queued;
	j3->stats.scan_inline = ms->orphan.scan_inline;
	j3->stats.scan_overlap = ms->orphan.scan_overlap;

	/* Moves the entries to the end of the queue: they do not count against the users' unlinks. */
	while (ms->orphan.list_head != NULL && j3->worker != NULL) {
		entry = ms->orphan.list_head;
		ms->orphan.list_head = entry->next;
		entry->next = NULL;
		if (j3->reclaim_tail != NULL)
			j3->reclaim_tail->next = entry;
		else
			j3->reclaim_head = entry;
		j3->reclaim_tail = entry;
		j3->reclaim_count++;
		j3->stats.reclaim_queued++;
	}
	if (ms->orphan.list_head == NULL) {
		ms->orphan.list_tail = NULL;
		ms->orphan.list_count = 0;
	}

	/* Entries no worker takes are let go by the caller: their orphans are the next mount's. */
	if (ms->orphan.list_head != NULL) {
		j3->reclaim_lost = 1;
		j3->stats.reclaim_lost++;
	}
	waitq_wake_all(&j3->reclaim_wake);

	mutex_unlock(&j3->lock);
}

/*
 * Sets a cylinder group's directory count to what the scan counted: the used
 * inodes whose type is a directory, the root included and the link count not
 * asked.  A crash can cut a directory's reclaim after its count was lowered
 * and before its number was freed, so the count cannot be lowered again by
 * the recovery; it is counted instead.
 */
static int
orphan_recount_directories(
	struct mount *mountp,
	uint32_t cg,
	uint32_t counted)
{
	struct ufs_mount_state *ms;
	uint32_t recorded;
	uint64_t old_total;
	int error;

	ms = state(mountp);

	mutex_lock(&ms->lock);

	/* Reads the cylinder group the count belongs to. */
	error = load_cg_locked(mountp, cg);
	if (error != 0) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return error;
	}

	/* A count that agrees needs nothing written. */
	recorded = ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);
	if (recorded == counted) {
		mutex_unlock(&ms->lock);

		/* Succeeded. */
		return 0;
	}

	/* Refuses a volume total that could not have held the group's count. */
	old_total = ms->super.cstotal_ndir;
	if (old_total < recorded) {
		mutex_unlock(&ms->lock);

		/* Failed. */
		return EIO;
	}

	kern_logf("ufs: %s: cylinder group %u records %u directories but holds %u; the count is corrected\n",
		  mountp->m_disk->d_name,
		  cg,
		  recorded,
		  counted);

	/* Writes the counted number to the group and the difference to the total. */
	ufs_put32(ms->cg, UFS_CG_NDIR, counted, ms->super.swapped);
	ms->super.cstotal_ndir = old_total - recorded + counted;
	error = write_cg(mountp);
	if (error != 0) {
		ufs_put32(ms->cg, UFS_CG_NDIR, recorded, ms->super.swapped);
		ms->super.cstotal_ndir = old_total;
		error = write_cg_rollback(mountp, error);
	}

	mutex_unlock(&ms->lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Scans a private mount using stable candidate bits and freshly read dinodes.
 * Each group's directories are counted on the way, the orphans recovered
 * left out, and the group's count is set to that number.
 */
static int
orphan_scan_locked(
	struct mount *mountp,
	struct ufs_orphan_scan *scan)
{
	struct ufs_mount_state *ms;
	uint8_t *raw;
	uint64_t number;
	uint64_t fragment;
	uint64_t loaded;
	uint32_t cg;
	uint32_t index;
	uint32_t directories;
	uint16_t links;
	uint16_t mode;
	size_t map_bytes;
	int used;
	int is_directory;
	int error;

	/*
	 * Saves each candidate map before reclaim can change the mount's CG
	 * buffer.
	 */
	ms = state(mountp);
	map_bytes = ((size_t)ms->super.ipg + 7U) / 8U;

	/*
	 * No inode block is staged yet.  Fragment zero holds the boot area,
	 * never an inode block, so it cannot be mistaken for a staged one.
	 */
	loaded = 0;

	/* Walks every cylinder group looking for unlinked inodes. */
	for (cg = 0; cg < ms->super.ncg; cg++) {
		/* Reads the cylinder group being scanned. */
		error = load_cg_locked(mountp, cg);
		if (error != 0)
			return error;

		kern_memcpy(scan->bitmap, ms->cg + ms->cg_iusedoff, map_bytes);
		directories = 0;

		/*
		 * Leaves reserved slots and linked namespace owners untouched.
		 */
		for (index = 0; index < ms->super.ipg; index++) {
			/* Asks the candidate map whether this number is set. */
			used = bit_test(scan->bitmap, index);

			/* A clear bit in the used map names no inode. */
			if (!used)
				continue;

			/* The inode number this bit stands for. */
			number = (uint64_t)cg * ms->super.ipg + index;

			/*
			 * Refuses a number the on-disk format could not record.
			 */
			if (number > UINT32_MAX)
				return EOVERFLOW;

			fragment = cgstart(&ms->super, cg) + ms->super.iblkno + (index / ms->super.inopb) * ms->super.frag;

			/*
			 * Reads the block the inode lives in, once for the run of
			 * inodes it holds.  The private mount has no other writer,
			 * and a recovery below drops the staged copy, so every
			 * dinode tested is still what the disk holds.
			 */
			if (fragment != loaded) {
				error = read_block(mountp, fragment, scan->block);
				if (error != 0)
					return error;
				loaded = fragment;
			}

			/* Takes the raw inode out of that block. */
			raw = scan->block + (index % ms->super.inopb) * UFS_DINODE_SIZE;

			/* The type and link count the stored inode still carries. */
			mode = ufs_get16(raw, UFS_DI_MODE, ms->super.swapped);
			links = ufs_get16(raw, UFS_DI_NLINK, ms->super.swapped);
			is_directory = 0;
			if (mode_type(mode) == INODE_DIR)
				is_directory = 1;

			/*
			 * The root and the reserved numbers are never recovered,
			 * and an inode a name still points at is not an orphan:
			 * both are counted as they are.
			 */
			if (number <= UFS_ROOT_INO || links != 0) {
				if (is_directory)
					directories++;

				/* A named file may hold blocks a truncate left past its end. */
				if (number > UFS_ROOT_INO && ms->orphan.lenient && mode_type(mode) == INODE_REG)
					orphan_tail_check(mountp, scan, (uint32_t)number, raw);
				continue;
			}

			/*
			 * Recovers the inode when it turns out to be an orphan.
			 */
			ms->orphan.device_error = 0;
			ms->orphan.names_free_block = 0;
			ms->orphan.listed_current = 0;
			error = orphan_recover_one(mountp, (uint32_t)number, raw, &scan->inode);

			/* A directory listed for the worker is still there, and counts. */
			if (error == 0 && ms->orphan.listed_current && is_directory)
				directories++;
			if (error != 0) {
				/* Decides whether the mount goes on without it. */
				error = orphan_keep(mountp, (uint32_t)number, error);
				if (error != 0)
					return error;

				/* A directory kept as it is still counts. */
				if (is_directory)
					directories++;
			}

			/* The recovery wrote inodes; the next one is read afresh. */
			loaded = 0;
		}

		/* Sets the group's directory count to what was counted, and keeps it for a later reclaim. */
		error = orphan_recount_directories(mountp, cg, directories);
		if (error != 0)
			return error;
		if (ms->orphan.scan_ndir != NULL)
			ms->orphan.scan_ndir[cg] = directories;
	}

	/*
	 * Completes all bounded per-inode reclamations before mount
	 * publication.
	 */
	return 0;
}

/*
 * Looks, in the inode block, at a named regular file the scan passes over for
 * blocks past its end, and notes its number for the reclaim worker.  Indirect
 * blocks are read only where the inode cannot tell: a file that holds as many
 * blocks as a file of its length without a hole is taken to have none, which
 * misses blocks only where a hole is as large as what is left past the end;
 * those are freed when the file next grows, shrinks or goes.
 */
static void
orphan_tail_check(
	struct mount *mountp,
	struct ufs_orphan_scan *scan,
	uint32_t number,
	const uint8_t *raw)
{
	struct ufs_mount_state *ms;
	const struct ufs_super *super;
	uint64_t direct[UFS_NDADDR];
	uint64_t indirect[UFS_NIADDR];
	uint64_t size;
	uint64_t keep;
	uint64_t base;
	uint64_t blocks;
	uint32_t extattr_size;
	unsigned n;
	int present;
	int error;

	ms = state(mountp);
	super = &ms->super;

	/* A length past the largest the volume holds is left to fsck. */
	size = ufs_get64(raw, UFS_DI_SIZE, super->swapped);
	if (size > super->maxfilesize)
		return;
	keep = (size + super->bsize - 1U) / super->bsize;

	/* The pointers the inode holds. */
	present = 0;
	for (n = 0; n < UFS_NDADDR; n++) {
		direct[n] = ufs_get64(raw, UFS_DI_DB + n * 8U, super->swapped);
		if ((uint64_t)n >= keep && direct[n] != 0)
			present = 1;
	}
	base = UFS_NDADDR;
	for (n = 0; n < UFS_NIADDR; n++) {
		indirect[n] = ufs_get64(raw, UFS_DI_IB + n * 8U, super->swapped);
		if (indirect[n] != 0 && base >= keep)
			present = 1;
		base += indirect_span(super, n + 1U);
	}

	/* The level the end cuts is read only when the count of blocks does not settle it. */
	if (!present && keep > UFS_NDADDR) {
		blocks = ufs_get64(raw, UFS_DI_BLOCKS, super->swapped);
		extattr_size = ufs_get32(raw, UFS_DI_EXTSIZE, super->swapped);
		if (blocks != orphan_tail_full(super, keep, extattr_size)) {
			error = past_end_found(mountp, direct, indirect, keep, scan->block + super->bsize, &present);
			if (error != 0) {
				ms->orphan.tail_overflow = 1;
				kern_logf("ufs: %s: inode %llu: its blocks past the end could not be looked for (error %d)\n",
					  mountp->m_disk->d_name,
					  (unsigned long long)number,
					  error);
				return;
			}
		}
	}
	if (!present)
		return;

	/* Notes the file, or that one more was found than the table holds. */
	if (ms->orphan.tail_count < UFS_TAILS) {
		ms->orphan.tails[ms->orphan.tail_count] = number;
		ms->orphan.tail_count++;
	} else {
		ms->orphan.tail_overflow = 1;
	}
}

/*
 * The count of blocks, in sectors, of a file of keep blocks without a hole,
 * with its indirect blocks and the blocks of its attributes.  keep is past
 * the direct blocks.
 */
static uint64_t
orphan_tail_full(
	const struct ufs_super *super,
	uint64_t keep,
	uint32_t extattr_size)
{
	uint64_t blocks;
	uint64_t data;
	uint64_t span;

	/* The data blocks and the single indirect block over the first of them. */
	blocks = keep + 1U;
	data = keep - UFS_NDADDR;

	/* The double indirect block and the blocks under it. */
	span = super->nindir;
	if (data > span) {
		data -= span;
		span *= super->nindir;
		blocks += 1U + ((data < span ? data : span) + super->nindir - 1U) / super->nindir;

		/* The triple indirect block and the two levels under it. */
		if (data > span) {
			data -= span;
			blocks += 1U + (data + span - 1U) / span + (data + super->nindir - 1U) / super->nindir;
		}
	}

	/* The blocks the extended attributes take. */
	blocks += ((uint64_t)extattr_size + super->bsize - 1U) / super->bsize;
	return blocks * (super->bsize / UFS_SECTOR_SIZE);
}

/*
 * Recovers journal-owned orphans after validation and quota rebuild on a
 * private mount.
 */
static int
orphan_recover(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	struct ufs_orphan_scan *scan;
	int error;

	/* Keeps a read-only mount free of orphan-reclamation writes. */
	ms = state(mountp);
	if (!ms->writable)
		return 0;

	/*
	 * A volume with the tail journal is scanned at every mount.  Another
	 * one -- the batched journal's (v3) or none -- only when its last
	 * session did not end clean: a file that lost its last name, or was
	 * still open when it did, is retired later than its unlink, in another
	 * transaction of the batched journal, so a crash between the two
	 * leaves an allocated inode nothing names (ws073-p054, BUG-164).  The
	 * scan runs before the batched journal opens and before the writes are
	 * delayed, so each retirement goes through in its ordered steps.
	 */
	if (!ms->journal_enabled && ms->super.clean != 0)
		return 0;

	/* A mount that already has a root has been recovered already. */
	if (mountp->m_root != NULL)
		return EBUSY;

	/* Takes the staging the scan reads inodes through. */
	scan = kern_calloc(1, sizeof(*scan) + 3U * ms->super.bsize);
	if (scan == NULL)
		return ENOMEM;

	scan->bitmap = (uint8_t *)(scan + 1);
	scan->block = scan->bitmap + ms->super.bsize;

	/*
	 * Lists, rather than reclaims, the orphans the batched journal's worker
	 * may reclaim later, when the mount may open the journal.
	 */
	ms->orphan.listing = 0;
	if (write_cached_intended(mountp, ms) && (mountp->m_flags & MOUNT_NO_JOURNAL) == 0) {
		ms->orphan.scan_ndir = kern_calloc(ms->super.ncg, sizeof(uint32_t));
		ms->orphan.claims = kern_calloc(ms->super.ncg, sizeof(uint8_t *));
		if (ms->orphan.scan_ndir != NULL && ms->orphan.claims != NULL)
			ms->orphan.listing = 1;
	}

	/*
	 * A volume that crashed without any journal is marked as needing fsck
	 * before anything is reclaimed: the orphans it may hold are of no shape
	 * a later mount may pass over.
	 */
	if (!ms->journal_enabled && !ms->orphan.journal_was_present && ms->super.clean == 0) {
		error = ufs_write_check_needed(mountp);
		if (error != 0) {
			orphan_list_free(ms);
			kern_free(scan);
			return error;
		}
	}

	/*
	 * Excludes namespace users while each checked owner takes its metadata
	 * locks.
	 */
	namespace_enter(ms);

	/*
	 * Walks the volume for inodes nothing names, steps already done not
	 * being errors where the journal was there at the replay and no mount
	 * marked the volume as needing fsck, then settles what was listed.
	 */
	ms->orphan.recovering = 1;
	ms->orphan.lenient = orphan_lenient_allowed(ms);
	error = orphan_scan_locked(mountp, scan);
	if (error == 0 && ms->orphan.listing)
		error = orphan_list_settle(mountp, &scan->inode);
	ms->orphan.listing = 0;
	ms->orphan.recovering = 0;
	ms->orphan.lenient = 0;
	if (error != 0)
		stop_writing(mountp, "the scan for orphaned inodes failed", error);

	namespace_leave(ms);

	/* An orphan left for fsck marks the volume as needing it, so that no later mount passes it over. */
	if (error == 0 && ms->orphan.left) {
		error = ufs_write_check_needed(mountp);
		if (error != 0)
			stop_writing(mountp, "the volume could not be marked as needing fsck", error);
	}

	/* Says how many steps a crash had already done. */
	if (ms->orphan.blocks_already_free != 0 || ms->orphan.numbers_already_free != 0) {
		kern_logf("ufs: %s: the recovery of orphaned inodes found %u blocks and %u inode numbers already free\n",
			  mountp->m_disk->d_name,
			  ms->orphan.blocks_already_free,
			  ms->orphan.numbers_already_free);
	}

	kern_free(scan);

	/*
	 * Returns failure with persistent remaining ownership for the next
	 * mount attempt.
	 */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Mounts a volume (the file system type's mount operation): the steps of
 * ufs_mount_steps(), and on a failure one log line naming the step that
 * failed (BUG-312: a volume that could not be mounted after a power cut
 * left nothing in the log).  A disk without a UFS superblock is not
 * logged: the root probe and "auto" try every partition.
 */
static int
ufs_mount_impl(
	struct mount *mountp)
{
	const char *step;
	const char *volume;
	const char *access;
	int error;

	/* The steps, each naming itself before it runs. */
	step = "reading the superblock";
	error = ufs_mount_steps(mountp, &step);

	/* A failure is logged with its step, unless the disk holds no UFS volume at all. */
	if (error != 0 && error != EOPNOTSUPP && mountp != NULL) {
		volume = "(no disk)";
		if (mountp->m_disk != NULL)
			volume = mountp->m_disk->d_name;
		access = "read-write";
		if ((mountp->m_flags & MOUNT_READ_ONLY) != 0)
			access = "read-only";
		kern_logf("ufs: %s: the volume cannot be mounted %s: %s (error %d)\n", volume, access, step, error);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * The steps of a mount: the superblock, the journals and their replay,
 * the snapshot, the cylinder groups and the summaries, the root directory,
 * the quota and the orphans, and the clean flag.  *step names the step
 * running, for the log of a failure.
 */
static int
ufs_mount_steps(
	struct mount *mountp,
	const char **step)
{
	uint8_t *free_map;
	uint32_t fragment;
	uint32_t ndblk;
	struct ufs_mount_state *ms;
	struct inode *root;
	int error;
	uint64_t total_ndir = 0, total_nbfree = 0, total_nifree = 0,
		total_nffree = 0;
	uint32_t cg;
	int summaries_rebuilt = 0;
	int quota_configured;
	int free_bit;
	int difference;
	int cached;
	int read_only;
	int started;
	uint8_t was_clean = 0;
	const char *volume;
	off_t cursor = 0;
	uint32_t number;
	uint8_t type;
	char name[NAME_MAX + 1U];

	/* Refuses a mount that names no disk to read. */
	if (mountp == NULL || mountp->m_disk == NULL)
		return EINVAL;

	/* Takes the state this mount will be described by. */
	ms = kern_calloc(1, sizeof(*ms));
	if (ms == NULL)
		return ENOMEM;

	/* Reads and validates the superblock. */
	error = ufs_read_super(mountp->m_disk, &ms->super);
	if (error) {
		kern_free(ms);

		/* Failed. */
		return error;
	}

	mountp->m_data = ms;
	(void)mutex_init(&ms->journal_lock, LOCK_RANK_DEVICE, "ufs journal");
	(void)mutex_init(&ms->j3.lock, LOCK_RANK_DEVICE, "ufs batched journal");
	waitq_init(&ms->j3.commit_idle, "ufs batched journal commit");
	waitq_init(&ms->j3.ordered_idle, "ufs batched journal ordered data");
	waitq_init(&ms->j3.drain_done, "ufs batched journal admit");
	waitq_init(&ms->j3.op_idle, "ufs batched journal drained");
	waitq_init(&ms->j3.reclaim_wake, "ufs batched journal reclaim");
	waitq_init(&ms->j3.reclaim_idle, "ufs batched journal reclaim idle");
	(void)mutex_init(&ms->snapshot_lock, LOCK_RANK_DEVICE, "ufs snapshot");

	/* Finds the journal, if this volume carries one. */
	*step = "finding the journal";
	error = journal_discover(mountp, ms);

	/* Applies the last commit of a batched journal before reading metadata. */
	if (error == 0 && !ms->journal_enabled) {
		*step = "replaying the batched journal";
		error = j3_replay(mountp, ms);
	}

	/* Keeps whether the replay found the journal: the orphans' leniency rests on it. */
	ms->orphan.journal_was_present = ms->j3.present;

	/* Gives the mount up when a journal could not be read or applied. */
	if (error != 0) {
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return error;
	}

	/* Finds the snapshot device, if this volume carries one. */
	*step = "finding the snapshot";
	error = snapshot_discover(mountp, ms);
	if (error != 0) {
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return error;
	}

	(void)mutex_init(&ms->namespace_lock, LOCK_RANK_NAMESPACE, "ufs namespace");
	spin_init(&ms->namespace_guard, LOCK_RANK_NAMESPACE, "ufs namespace readers");
	spin_init(&ms->readahead_lock, LOCK_RANK_DISK, "ufs read-ahead");
	spin_init(&ms->lost_lock, LOCK_RANK_DISK, "ufs lost files");
	ms->namespace_readers = 0;
	waitq_init(&ms->namespace_drained, "ufs namespace drained");
	(void)mutex_init(&ms->load_lock, LOCK_RANK_INODE_IO, "ufs inode load");
	(void)mutex_init(&ms->lock, LOCK_RANK_INODE, "ufs mount");
	(void)mutex_init(&ms->trunc_stage_lock, LOCK_RANK_INODE, "ufs truncate staging");
	(void)mutex_init(&ms->content_stage_lock, LOCK_RANK_INODE, "ufs content staging");
	(void)mutex_init(&ms->pointer_stage_lock, LOCK_RANK_INODE, "ufs pointer staging");
	quota_state_init(&ms->quota);
	ms->cg = kern_malloc(ms->super.bsize);

	/* Takes the buffer every cylinder group is read into. */
	if (ms->cg == NULL) {
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return ENOMEM;
	}

	/* Takes the scratch pool the metadata writers fall back on when memory is short. */
	error = scratch_pool_init(ms);
	if (error != 0) {
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return error;
	}

	/* Walks every cylinder group to rebuild the free counts. */
	*step = "reading the cylinder groups";
	for (cg = 0; cg < ms->super.ncg; cg++) {
		/* Reads one cylinder group. */
		error = load_cg_locked(mountp, cg);
		if (error != 0)
			break;

		ndblk = cg_ndblk(&ms->super, cg);
		free_map = ms->cg + ms->cg_freeoff;

		/* Counts the free fragments inside the data area. */
		for (fragment = 0;
		     fragment < ms->super.dblkno && fragment < ndblk;
		     fragment++) {
			/* Asks the free map whether this fragment is free. */
			free_bit = bit_test(free_map, fragment);

			/* A free fragment inside the metadata area is wrong. */
			if (free_bit) {
				*step = "a cylinder group marks a fragment of its metadata area free";
				error = EINVAL;
				break;
			}
		}

		/* Counts the free fragments past the last data block. */
		for (fragment = ndblk;
		     error == 0 && fragment < ms->super.fpg;
		     fragment++) {
			/* Asks the free map whether this fragment is free. */
			free_bit = bit_test(free_map, fragment);

			/* A free fragment past the last data block is wrong. */
			if (free_bit) {
				*step = "a cylinder group marks a fragment past its last data block free";
				error = EINVAL;
				break;
			}
		}
		if (error != 0)
			break;

		/*
		 * The first group also carries the inodes the superblock
		 * counts.
		 */
		if (cg == 0) {
			/* Asks the used map whether the root inode is there. */
			free_bit = bit_test(ms->cg + ms->cg_iusedoff, UFS_ROOT_INO);

			/* A volume without a root inode cannot be mounted. */
			if (!free_bit) {
				*step = "the root inode is not allocated";
				error = EINVAL;
				break;
			}
		}

		/* Adds this group's counts to the totals being checked. */
		total_ndir += ufs_get32(ms->cg, UFS_CG_NDIR, ms->super.swapped);
		total_nbfree += ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);
		total_nifree += ufs_get32(ms->cg, UFS_CG_NIFREE, ms->super.swapped);
		total_nffree += ufs_get32(ms->cg, UFS_CG_NFFREE, ms->super.swapped);
	}

	/* Rebuilds the summaries when what was counted disagrees with them. */
	if (error == 0 &&
	    (total_ndir != ms->super.cstotal_ndir ||
	     total_nbfree != ms->super.cstotal_nbfree ||
	     total_nifree != ms->super.cstotal_nifree ||
	     total_nffree != ms->super.cstotal_nffree)) {
		/*
		 * The groups' own counts are the truth: a write-cached mount
		 * can leave the totals behind them at a crash, and either
		 * journal's replay leaves them as the groups say.  A batched
		 * journal's volume was mounted write-cached when it crashed,
		 * whatever this mount is, and a read-only mount only reports
		 * the totals (BUG-312: the root probe's read-only mount of a
		 * volume that crashed was refused, so the root was not found).
		 * Only a read-write mount of a volume without any journal, not
		 * write-cached, must find them clean.
		 */
		cached = write_cached_intended(mountp, ms);
		read_only = (mountp->m_flags & MOUNT_READ_ONLY) != 0;
		if (!ms->journal_enabled && !ms->j3.present && !cached && !read_only) {
			*step = "the summary totals differ from the cylinder groups on a volume without a journal";
			error = EINVAL;
		} else {
			volume = mountp->m_disk->d_name;
			kern_logf("ufs: %s: the summary totals (%llu directories, %llu blocks, %llu inodes, %llu fragments free) differ from the cylinder groups' (%llu, %llu, %llu, %llu); the groups' are used\n",
				  volume,
				  (unsigned long long)ms->super.cstotal_ndir,
				  (unsigned long long)ms->super.cstotal_nbfree,
				  (unsigned long long)ms->super.cstotal_nifree,
				  (unsigned long long)ms->super.cstotal_nffree,
				  (unsigned long long)total_ndir,
				  (unsigned long long)total_nbfree,
				  (unsigned long long)total_nifree,
				  (unsigned long long)total_nffree);
			ms->super.cstotal_ndir = total_ndir;
			ms->super.cstotal_nbfree = total_nbfree;
			ms->super.cstotal_nifree = total_nifree;
			ms->super.cstotal_nffree = total_nffree;
			summaries_rebuilt = 1;
		}
	}

	/* Puts the first group back in the mount's group buffer. */
	if (error == 0)
		error = load_cg_locked(mountp, 0);
	if (error != 0) {
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return error;
	}

	/*
	 * Preserve the ordinary persistent upper's validated reopen policy.
	 * Private root mounts remain mounted through shutdown sync, so a dirty
	 * marker alone is not proof of damaged metadata. Keep the structural,
	 * allocation-summary and root checks as mount admission gates.
	 */
	if ((mountp->m_flags & MOUNT_READ_ONLY) == 0) {
		/*
		 * A read-only disk is mounted read-only whatever the volume
		 * says.
		 */
		if ((mountp->m_disk->d_flags & DISK_READ_ONLY) != 0) {
			*step = "the disk is read-only";
			mountp->m_data = NULL;
			ufs_state_free(ms);

			/* Failed. */
			return EROFS;
		}

		ms->writable = 1;

		/*
		 * Takes the batched journal's memory before the mount writes
		 * anything, so that a mount refused it leaves the volume as it
		 * was.  The mount's writes come before the gate opens: its
		 * thread takes from the reserve until the mount ends.
		 */
		cached = write_cached_intended(mountp, ms);
		if (cached && (mountp->m_flags & MOUNT_NO_JOURNAL) == 0) {
			*step = "reserving the journal's memory";
			error = j3_reserve_memory(mountp, ms);
			if (error != 0) {
				mountp->m_data = NULL;
				ufs_state_free(ms);

				/* Failed: nothing was written. */
				return error;
			}
			if (ms->j3.reserve != NULL) {
				buf_reserve_enter(&ms->mount_use, ms->j3.reserve, BUF_RESERVE_OPERATION);
				ms->mount_marked = 1;
			}
		}

		/*
		 * Writes the rebuilt summaries back before anything else runs.
		 */
		if (summaries_rebuilt) {
			/* Writes the rebuilt summaries back. */
			*step = "writing the rebuilt summary totals";
			mutex_lock(&ms->lock);
			error = write_super_summaries(mountp);
			mutex_unlock(&ms->lock);
			if (error != 0) {
				mountp->m_data = NULL;
				ufs_state_free(ms);

				/* Failed. */
				return error;
			}
		}
	}

	/* Reads the root inode, which every walk starts from. */
	*step = "reading the root directory's inode";
	error = load_inode(mountp, UFS_ROOT_INO, &root);
	if (error || root->i_type != INODE_DIR) {
		/* Publishes the root inode as the mount point. */
		if (!error) {
			root->i_flags |= INODE_DEAD;
			inode_release(root);
		}

		mountp->m_data = NULL;
		ufs_state_free(ms);

		/*
		 * Reports why the mount failed, or a device error by default.
		 */
		if (error != 0)
			return error;	/* Failed. */

		return EIO;	/* Failed. */
	}

	/*
	 * A malformed root must not become the namespace anchor.  Validate the
	 * mandatory entries while the mount is still private and unpublished.
	 */
	*step = "the root directory's . and .. entries";
	error = next_dirent(root, &cursor, &number, &type, name, NULL);
	if (error == 0) {
		/* The first entry of every directory names the directory. */
		difference = kern_strcmp(name, ".");
		if (number != UFS_ROOT_INO || difference != 0)
			error = EIO;
	}

	if (error == 0)
		error = next_dirent(root, &cursor, &number, &type, name, NULL);
	if (error == 0) {
		/* The second names the parent, which for the root is itself. */
		difference = kern_strcmp(name, "..");
		if (number != UFS_ROOT_INO || difference != 0)
			error = EIO;
	}

	/* Loads the quota configuration and recovers any orphaned inodes. */
	quota_configured = 0;
	if (error == 0) {
		*step = "loading the quota configuration";
		error = ufs_quota_load(mountp, root, &quota_configured);
	}

	/*
	 * Counts every inode's usage only for a volume that has a quota
	 * configuration: the usage is not stored, so counting walks every
	 * inode block, which on a slow machine is a large part of the mount.
	 * A volume without one is left uncounted; it takes no charges, and
	 * a configuration set on it takes effect from the next mount, which
	 * counts it (as BSD runs quotacheck on a quiet volume before quotaon).
	 */
	if (error == 0 && quota_configured) {
		*step = "rebuilding the quota usage";
		error = ufs_quota_rebuild(mountp);
		if (error == 0)
			error = load_cg_locked(mountp, 0);
	}
	if (error == 0 && !quota_configured)
		quota_set_counted(&ms->quota, 0);

	/* The orphans after the quota, which their retirement credits. */
	if (error == 0) {
		*step = "recovering orphaned inodes";
		error = orphan_recover(mountp);
	}
	if (error != 0) {
		root->i_flags |= INODE_DEAD;
		inode_release(root);
		mountp->m_data = NULL;
		ufs_state_free(ms);

		/* Failed. */
		return error;
	}

	/*
	 * Do not dirty an image until every read-only mount validation,
	 * including the root inode, has succeeded.
	 */
	if (ms->writable) {
		/* Marks the volume clean now that the mount has finished. */
		*step = "writing the clean flag";
		was_clean = ms->super.clean;
		error = ufs_write_clean(mountp, 0);
		if (error) {
			root->i_flags |= INODE_DEAD;
			inode_release(root);
			mountp->m_data = NULL;
			ufs_state_free(ms);

			/* Failed. */
			return error;
		}

		/* Delays the volume's writes from here on, when the mount allows it. */
		*step = "starting the batched journal";
		started = write_cached_start(mountp, ms, root);
		error = 0;
		if (started < 0)
			error = -started;
		else if (started != UFS_CACHED_JOURNAL)
			error = write_cached_without_journal(mountp, ms, started);

		/* A volume that goes on without a journal keeps none of its memory. */
		if (error == 0 && started != UFS_CACHED_JOURNAL)
			j3_release_memory(ms);
		if (error != 0) {
			if (ms->j3.active)
				(void)j3_close(mountp, ms, 0);
			if (ms->write_cached)
				mountp->m_disk->d_flags &= ~DISK_WRITE_CACHED;

			/* A volume left as the mount found it stays clean, unless orphans were left for a scan. */
			if (was_clean && ms->orphan.list_head == NULL && !ms->orphan.left)
				mount_restore_clean(mountp);
			root->i_flags |= INODE_DEAD;
			inode_release(root);
			mountp->m_data = NULL;
			ufs_state_free(ms);

			/* Failed. */
			return error;
		}
	}

	/* Lets the page cache read the files' data itself, when the volume allows it. */
	page_io_start(mountp, ms);

	/* Publishes the root inode as the mount's root. */
	root->i_flags |= INODE_ROOT;
	mountp->m_root = root;

	/* Publishes the snapshot device, if this volume carries one. */
	if (ms->snapshot.active) {
		/* Gives the snapshot a device of its own to be read through. */
		*step = "publishing the snapshot device";
		error = snapshot_disk_publish(ms);
		if (error != 0) {
			mountp->m_root = NULL;
			root->i_flags |= INODE_DEAD;
			inode_release(root);

			/* Takes the journal, its hook and its worker down before the state goes. */
			if (ms->j3.active)
				(void)j3_close(mountp, ms, 0);
			if (ms->write_cached)
				mountp->m_disk->d_flags &= ~DISK_WRITE_CACHED;
			if (was_clean && ms->orphan.list_head == NULL && !ms->orphan.left)
				mount_restore_clean(mountp);
			mountp->m_data = NULL;
			ufs_state_free(ms);

			/* Failed. */
			return error;
		}
	}

	/*
	 * Hands the orphans the scan listed to the batched journal's worker,
	 * now that the mount cannot fail: until then nothing of the worker's
	 * is in the running transaction.  A list left without a journal goes.
	 */
	if (ms->j3.active)
		orphan_list_queue(ms);
	orphan_list_free(ms);
	kern_free(ms->orphan.scan_ndir);
	ms->orphan.scan_ndir = NULL;

	/* The mount's thread gives up its use of the reserved lines. */
	if (ms->mount_marked) {
		buf_reserve_leave(&ms->mount_use);
		ms->mount_marked = 0;
	}

	/* Keeps the files the scan found blocks past the end of, for the worker. */
	j3_tail_collect(mountp, ms);

	/* Succeeded. */
	return 0;
}

/*
 * Holds, for the reclaim worker, the files the scan found blocks past the end
 * of.  No block is freed here: the mount does not wait for that.  A file that
 * cannot be held leaves the volume unclean, so that the next mount finds it.
 * The mount can no longer fail, and no lock of the volume is held.
 */
static void
j3_tail_collect(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct inode *inode;
	uint32_t number;
	unsigned count;
	unsigned n;
	int lost;
	int held;
	int error;

	j3 = &ms->j3;
	count = ms->orphan.tail_count;
	lost = ms->orphan.tail_overflow;
	ms->orphan.tail_count = 0;
	ms->orphan.tail_overflow = 0;
	if (count == 0 && !lost)
		return;

	/* Without the journal's worker there is nothing to free them. */
	if (!j3->active || j3->worker == NULL) {
		if (j3->active) {
			mutex_lock(&j3->lock);
			j3->reclaim_lost = 1;
			mutex_unlock(&j3->lock);
		}
		return;
	}

	/* Takes each file and holds it. */
	for (n = 0; n < count; n++) {
		number = ms->orphan.tails[n];
		error = load_inode(mountp, number, &inode);
		if (error != 0) {
			kern_logf("ufs: %s: inode %llu: the blocks past its end are left for the next mount (error %d)\n",
				  mountp->m_disk->d_name,
				  (unsigned long long)number,
				  error);
			lost = 1;
			continue;
		}

		/* The worker's reference does not keep the volume busy. */
		held = inode->i_type == INODE_REG && inode->i_linkcount != 0;
		if (held)
			inode_namespace_ref(inode);
		if (held) {
			mutex_lock(&j3->lock);
			j3->tails[j3->tail_count] = inode;
			j3->tail_count++;
			mutex_unlock(&j3->lock);
		}
		inode_release(inode);
	}

	mutex_lock(&j3->lock);
	if (lost) {
		j3->reclaim_lost = 1;
		j3->stats.tail_lost++;
	}
	waitq_wake_all(&j3->reclaim_wake);
	mutex_unlock(&j3->lock);
}

/*
 * Gives a named file to the reclaim worker, which truncates it to the size it
 * has once its I/O lock is free: that writes the size and frees the blocks
 * past it.  Returns 1 when the worker holds the file, and 0 when it cannot
 * take it.  The caller holds the inode's I/O lock, and no lock of the volume.
 */
static int
j3_tail_give(
	struct inode *inode)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	unsigned n;
	int writable;
	int held;
	int taken;

	/* A stopped volume takes no size. */
	ms = state(inode->i_mount);
	writable = j3_writable(ms);
	if (!writable)
		return 0;

	/* The worker's reference does not keep the volume busy. */
	j3 = &ms->j3;
	inode_namespace_ref(inode);

	/* Puts the file in the worker's table. */
	mutex_lock(&j3->lock);

	/* A file it holds already stays, unless the worker may be letting it go just now. */
	held = 0;
	for (n = 0; n < j3->tail_count; n++) {
		if (j3->tails[n] == inode && j3->tail_running == 0)
			held = 1;
	}

	/* Takes the file while there is a worker and room in its table. */
	taken = 0;
	if (!held && j3->worker != NULL && !j3->reclaim_stop && j3->tail_count < UFS_TAILS) {
		j3->tails[j3->tail_count] = inode;
		j3->tail_count++;
		taken = 1;
		waitq_wake_all(&j3->reclaim_wake);
	}

	mutex_unlock(&j3->lock);

	/* The table keeps the reference of a file it took. */
	if (!taken)
		inode_namespace_release(inode);

	/* Reports whether the worker holds the file. */
	if (held || taken)
		return 1;

	return 0;
}

/*
 * Writes the inode of every file the worker holds, for an unmount that does
 * not wait for it: the size of one may not be on the disk yet.  Nobody uses
 * the volume and the worker takes no step, so the table stays as it is.  A
 * file whose inode cannot be written is left as it is, but for a want of
 * memory, which is returned.
 */
static int
j3_tail_persist(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct inode *inode;
	unsigned n;
	int error;

	/* Writes the files one by one, with no lock held. */
	j3 = &ms->j3;
	for (n = 0; n < UFS_TAILS; n++) {
		/* Takes the next file of the table, if there is one. */
		inode = NULL;
		mutex_lock(&j3->lock);

		if (n < j3->tail_count)
			inode = j3->tails[n];

		mutex_unlock(&j3->lock);

		/* Ends after the last one. */
		if (inode == NULL)
			break;

		/* The next mount cannot tell a size that was not written. */
		error = ufs_inode_sync(inode);
		if (error == ENOMEM)
			return error;

		/* Any other failure leaves the file to what the disk says of it. */
		if (error != 0) {
			kern_logf("ufs: %s: inode %llu: its size could not be written (error %d)\n",
				  inode->i_mount->m_disk->d_name,
				  (unsigned long long)inode->i_ino,
				  error);
		}
	}

	/* Succeeded: the sizes are in the running transaction. */
	return 0;
}

/*
 * Lets go of every file the worker still holds: its blocks past the end are
 * the next mount's.  No lock of the volume is held.
 */
static void
j3_tail_drop_all(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct inode *inode;

	j3 = &ms->j3;
	for (;;) {
		/* Takes the last file off the table. */
		mutex_lock(&j3->lock);
		if (j3->tail_count == 0) {
			mutex_unlock(&j3->lock);
			break;
		}
		j3->tail_count--;
		inode = j3->tails[j3->tail_count];
		j3->tails[j3->tail_count] = NULL;
		j3->reclaim_lost = 1;
		j3->stats.tail_lost++;
		mutex_unlock(&j3->lock);

		/* The last reference of an unlinked file reclaims it here. */
		inode_namespace_release(inode);
	}
}

/* Marks clean again a volume whose mount failed after marking it unclean. */
static void
mount_restore_clean(
	struct mount *mountp)
{
	int error;

	/*
	 * Everything the mount wrote has to be on the disk before the volume
	 * may say it is clean: a line still delayed in the cache would
	 * otherwise reach the disk after the mark.
	 */
	error = disk_sync(mountp->m_disk);
	if (error == 0)
		error = ufs_write_clean(mountp, 1);
	if (error != 0) {
		kern_logf("ufs: %s: the volume could not be marked clean again after the failed mount (error %d)\n",
			  mountp->m_disk->d_name,
			  error);
	}
}

/*
 * Excludes metadata admission until all previously published homes are durable.
 */
static int
ufs_sync(
	struct mount *mountp)
{
	int error;

	/* A sync of the volume answers for every file's content. */
	error = ufs_sync_volume(mountp, 1);
	if (error != 0)
		return error;

#ifdef KERN_TEST_CHECKPOINTS
	/* What the sync wrote has left the reserve. */
	if (state(mountp) != NULL)
		buf_reserve_check(state(mountp)->j3.reserve);
#endif

	/* Succeeded. */
	return 0;
}

/*
 * Writes out and flushes the whole volume.  tell_content is 0 for one file's
 * sync, which answers for its own blocks itself: content of another file that
 * could not be written is that file's and the next volume sync's to tell.
 *
 * The volume's metadata and its flushes are counted as they fail; a write
 * that fails three tries apart stops the volume.  Content never does.
 */
static int
ufs_sync_volume(
	struct mount *mountp,
	int tell_content)
{
	struct ufs_mount_state *ms;
	struct disk_tries tries;
	int stopped;
	int last;
	int writable;
	int journal_error;
	int written;
	int error;

	/* A call that names no mount has nothing to flush. */
	if (mountp == NULL)
		return EINVAL;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);
	if (ms == NULL)
		return EINVAL;

	/* Notes whether the volume had stopped before this sync, or never took writes. */
	stopped = !j3_writable(ms);

	/* The unmount of a stopped volume writes what is left itself. */
	last = 0;
	if (stopped)
		last = mountp->m_unmount_last;

	/* Notes when this sync began: its steps count a failed write once between them. */
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();

	/* Commits the running transaction, and again while a held home is owed. */
	journal_error = 0;
	if (last == 0) {
		journal_error = ufs_sync_journal(ms, mountp);
	} else if (last == UNMOUNT_LAST_JOURNAL) {
		/* Seals the closed transaction once more; only memory is worth another unmount. */
		error = j3_reseal_stopped(ms, mountp);
		if (error == ENOMEM)
			return error;
	}

	/*
	 * A commit that failed and left the volume writable does not keep the
	 * rest of the volume off the disk, nor the failing writes of it from
	 * being counted.
	 */
	written = 0;
	writable = j3_writable(ms);

	/*
	 * Writes the dirty lines, then the content a journal's pin still holds
	 * back: on a volume whose start is not aligned to a cache line, a line
	 * spans two blocks, and a transaction that pins one block's metadata
	 * pins the other block's content with it, again and again while the
	 * metadata keeps changing.  The content's own blocks are written
	 * beneath the cache; the journaled ones wait for their commit.  On an
	 * aligned volume no pinned line holds content, and nothing more is
	 * written.
	 *
	 * These steps write on past a block that cannot be written; content
	 * that fails for good is given up and noted in tries.
	 */
	if (last == 0 && (journal_error == 0 || writable)) {
		written = buf_sync_counted(mountp->m_disk, &tries);
		if (written == 0)
			written = buf_write_unjournaled_counted(mountp->m_disk, &tries);

		/*
		 * The mount is only durable once the device has it.  The writes
		 * and the device's cache flush need no mount lock: a slow flush
		 * under the lock held every change of the volume for seconds.
		 */
		if (written == 0)
			written = disk_sync_counted(mountp->m_disk, &tries);
	}

	/* Tells the files, and the volume, of the content given up; no mount lock is held. */
	content_lost(mountp, &tries);

	/* The first failure of the sync is the one told. */
	error = journal_error;
	if (error == 0)
		error = written;

	/* Content that did not reach the disk fails a volume's sync, though the rest went. */
	if (error == 0 && tell_content)
		error = tries.content_error;

	/* A sync cut short for the time its failures took has not written everything. */
	if (error == 0 && tries.unfinished)
		error = EIO;

	/*
	 * Metadata, or the disk's flush, that failed its last try is not going
	 * to be written: the volume stops rather than fail every later sync.
	 * stop_writing() leaves a volume alone that had stopped already.
	 */
	if (tries.used_up != 0 && !stopped)
		stop_writing(mountp, "the same write kept failing", tries.used_up);

	/*
	 * A disk that refuses writes takes none until it is mounted again: the
	 * volume stops, or its syncs would fail for ever and it could never be
	 * unmounted.
	 */
	if ((error == EROFS || written == EROFS) && !stopped) {
		stop_writing(mountp, "the disk refuses writes", EROFS);
		if (error == EROFS)
			error = EIO;
	}

	/*
	 * A volume that had stopped before this sync was reported when it
	 * stopped, and a read-only one has nothing to lose: what fails after
	 * that is said once in the log and the sync reports success, so that an
	 * unmount or a shutdown goes on.  A file's sync still reports the stop
	 * (EROFS).  A volume that stopped during this sync fails it.
	 */
	writable = j3_writable(ms);
	if (error != 0 && stopped) {
		mutex_lock(&ms->j3.lock);
		ms->j3.stats.sync_stopped_errors++;
		if (ms->j3.stats.sync_stopped_errors == 1U) {
			/* A read-only mount has not stopped, and is not said to have. */
			if ((mountp->m_flags & MOUNT_READ_ONLY) != 0) {
				kern_logf("ufs: %s: a sync of the read-only volume failed; the volume has nothing to write (error %d)\n",
					  mountp->m_disk->d_name,
					  error);
			} else {
				kern_logf("ufs: %s: a sync after the volume stopped taking writes could not write everything (error %d)\n",
					  mountp->m_disk->d_name,
					  error);
			}
		}
		mutex_unlock(&ms->j3.lock);
		error = 0;
	} else if (error == 0 && !stopped && !writable) {
		error = EIO;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Commits the running transaction for a sync.  A held range a finish could
 * not write, because a later transaction pinned its line again, reaches
 * its home with the commit of that later transaction, so the sync commits
 * again while a home is owed, at most UFS_SYNC_OWED_ROUNDS more times
 * (ws073-p051).  A volume's sync and a file's sync both commit this way.
 */
static int
ufs_sync_journal(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	unsigned round;
	int owed;
	int error;

	/* Commits the running transaction, then again while a home is owed. */
	error = ufs_sync_commit(ms, mountp);
	for (round = 0; round < UFS_SYNC_OWED_ROUNDS && error == 0; round++) {
		/* Reads whether a home is owed. */
		mutex_lock(&ms->j3.lock);
		owed = ms->j3.home_owed;
		mutex_unlock(&ms->j3.lock);

		/* Stops once every held range is on its way home. */
		if (!owed)
			break;

		/* Commits the transaction that holds the owed line. */
		error = ufs_sync_commit(ms, mountp);
	}

	/* Reports why the transaction could not be committed. */
	if (error != 0)
		return error;

	/* Succeeded: the running transaction is committed. */
	return 0;
}

/*
 * One commit of a sync (ws073-p051): checks the tail journal's point under
 * the mount lock, then closes the batched journal's running transaction
 * between operations and seals it (j3_commit), so that what ran before the
 * sync is sealed before it reports success.  A stopped volume commits
 * nothing and reports success: the stop was reported when it came.
 */
static int
ufs_sync_commit(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	int active;
	int writable;
	int error;

	/*
	 * Checks the tail journal's point under the mount lock.  A journal the
	 * stop left poisoned is the next mount's to replay.
	 */
	error = 0;
	mutex_lock(&ms->lock);
	mutex_lock(&ms->journal_lock);
	writable = j3_writable(ms);
	if (!ms->journal.poisoned || writable)
		error = journal_checkpoint_locked(mountp);
	mutex_unlock(&ms->journal_lock);
	active = ms->j3.active;
	mutex_unlock(&ms->lock);

	/* A failed check point ends the sync. */
	if (error != 0)
		return error;

	/* A batched journal out of service has nothing to commit. */
	if (!active)
		return 0;

	/* Closes and seals the running transaction. */
	error = j3_commit(ms, mountp, J3_COMMIT_SEALED);
	if (error != 0)
		return error;

	/* Succeeded: the running transaction is committed, or there was none. */
	return 0;
}

/* Reports how much of the volume is used and how much is free. */
static int
ufs_statvfs(
	struct mount *mountp,
	struct statvfs *result)
{
	struct ufs_mount_state *ms;
	uint64_t nbfree;
	uint64_t nffree;
	uint64_t nifree;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/* Rejects a call that names no mount or nowhere to report. */
	if (ms == NULL || result == NULL)
		return EINVAL;
	mutex_lock(&ms->lock);

	/* Renders the volume's own counts as the fields statvfs defines. */
	nbfree = ms->super.cstotal_nbfree;
	nffree = ms->super.cstotal_nffree;
	nifree = ms->super.cstotal_nifree;
	kern_memset(result, 0, sizeof(*result));
	result->f_bsize = ms->super.bsize;
	result->f_frsize = ms->super.fsize;
	result->f_blocks = ms->super.dsize;
	result->f_bfree = (uint64_t)nbfree * ms->super.frag + nffree;
	result->f_bavail = result->f_bfree;
	result->f_files = (uint64_t)ms->super.ncg * ms->super.ipg;
	result->f_ffree = nifree;
	result->f_favail = nifree;
	result->f_namemax = NAME_MAX;

	mutex_unlock(&ms->lock);

	/* Succeeded. */
	return 0;
}

/* Serves one quota request against this mount. */
static int
ufs_quotactl(
	struct mount *mountp,
	struct quota_control *request)
{
	int applied;
	struct ufs_mount_state *ms;
	struct quota_record record;
	enum quota_type type;
	uint8_t *saved;
	size_t saved_length;
	int enabled;
	int restored;
	int error;
	int mutating;

	ms = state(mountp);
	saved = NULL;
	saved_length = 0;
	mutating = 0;

	/* Rejects a call that names no mount or no known quota type. */
	if (ms == NULL || request == NULL || request->type > KERN_QUOTA_GROUP)
		return EINVAL;

	type = request->type == KERN_QUOTA_USER ? QUOTA_USER : QUOTA_GROUP;

	/* Runs the operation the request names. */
	switch (request->command) {
	case KERN_QUOTA_GET:

		/* Reads the record the caller asked about. */
		error = quota_get(&ms->quota, type, request->id, &record);
		if (error != 0)
			return error;

		/* Reports whether quotas are switched on for that type. */
		error = quota_enabled(&ms->quota, type, &enabled);
		if (error != 0)
			return error;
		request->flags = enabled ? KERN_QUOTA_F_ENABLED : 0;
		request->block_soft = record.block_soft;
		request->block_hard = record.block_hard;
		request->inode_soft = record.inode_soft;
		request->inode_hard = record.inode_hard;
		request->blocks = record.blocks;
		request->inodes = record.inodes;
		request->block_deadline = record.block_deadline;
		request->inode_deadline = record.inode_deadline;

		/* Reads the grace period the caller asked about. */
		applied = quota_get_grace(&ms->quota, &request->grace_seconds);

		/* Reports the grace period, or why it could not be read. */
		return applied;
	case KERN_QUOTA_SET:
		/* Refuses to write to a volume that is no longer writable. */
		if (!ms->writable)
			return EROFS;
		mutating = 1;
		break;
	case KERN_QUOTA_ENABLE:
	case KERN_QUOTA_DISABLE:
		/* Refuses to write to a volume that is no longer writable. */
		if (!ms->writable)
			return EROFS;
		mutating = 1;
		break;
	case KERN_QUOTA_SYNC:
		if (!ms->writable) {
			/* A read-only volume only has to be flushed. */
			applied = disk_sync(mountp->m_disk);
		} else {
			/* A writable volume writes the records back first. */
			applied = ufs_quota_persist(mountp);
		}

		/* Reports whether the change reached the volume. */
		return applied;
	default:
		/* Failed. */
		return EINVAL;
	}

	/* A change is staged so it can be put back if the write fails. */
	if (mutating) {
		/* Takes the staging the old configuration is saved in. */
		saved = kern_malloc(ms->super.bsize);
		if (saved == NULL)
			return ENOMEM;

		/* Saves the configuration as it stands before the change. */
		error = quota_export_config(&ms->quota, saved, ms->super.bsize,
					    &saved_length);
		if (error != 0) {
			kern_free(saved);

			/* Failed. */
			return error;
		}
	}

	/* Runs the operation the request names. */
	switch (request->command) {
	case KERN_QUOTA_SET:
		/* Builds the record out of the limits the caller named. */
		kern_memset(&record, 0, sizeof(record));
		record.id = request->id;
		record.block_soft = request->block_soft;
		record.block_hard = request->block_hard;
		record.inode_soft = request->inode_soft;
		record.inode_hard = request->inode_hard;

		/* Applies the record the caller asked for. */
		error = quota_set(&ms->quota, type, &record);
		if (error == 0 && request->grace_seconds != 0) {
			error = quota_set_grace(&ms->quota,
						request->grace_seconds);
		}

		break;
	case KERN_QUOTA_ENABLE:
		/* Switches accounting on for the type the request names. */
		error = quota_enable(&ms->quota, type, 1);
		break;
	case KERN_QUOTA_DISABLE:
		/* And off again for that same type. */
		error = quota_enable(&ms->quota, type, 0);
		break;
	default:
		/* A command this driver has no handler for. */
		error = EINVAL;
		break;
	}

	/* A change is only made when it also reaches the volume. */
	if (error == 0)
		error = ufs_quota_persist(mountp);
	if (error != 0) {
		/* Puts the configuration that was in force back. */
		restored = quota_import_config(&ms->quota, saved,
					       saved_length);

		/* A configuration that cannot be restored ends writing. */
		if (restored != 0)
			stop_writing(mountp, "the quota configuration could not be restored", restored);
	}
	kern_free(saved);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Serves one snapshot request against this mount. */
static int
ufs_snapshotctl(
	struct mount *mountp,
	struct snapshot_control *request)
{
	struct ufs_mount_state *ms;
	struct backing_mutation_guard guard;
	int error;

	ms = state(mountp);
	error = 0;

	/* Rejects a call that names no mount or no request. */
	if (ms == NULL || request == NULL)
		return EINVAL;

	kern_memset(request->device, 0, sizeof(request->device));

	/* A volume without snapshot storage has nothing to control. */
	if (!ms->snapshot_available)
		return EOPNOTSUPP;

	/* Runs the operation the request names. */
	switch (request->command) {
	case KERN_SNAPSHOT_CREATE:
		/* Refuses to write to a volume that is no longer writable. */
		if (!ms->writable)
			return EROFS;
		/* Excludes existing and newly preparing file backing across aliases. */
		error = backing_mutation_begin_disk(mountp->m_disk, 0,
		    mountp->m_disk->d_block_count, NULL, &guard);
		if (error != 0)
			return error;
		mutex_lock(&ms->lock);
		mutex_lock(&ms->snapshot_lock);
		mutex_lock(&ms->journal_lock);
		error = journal_checkpoint_locked(mountp);
		mutex_unlock(&ms->journal_lock);
		if (error == 0)
			error = disk_sync(mountp->m_disk);
		if (error == 0)
			error = ufs_snapshot_create(&ms->snapshot);
		mutex_unlock(&ms->snapshot_lock);
		mutex_unlock(&ms->lock);
		if (error != 0)
			goto create_finished;
		if (error == 0)
			error = snapshot_disk_publish(ms);
		if (error != 0 && ms->snapshot.active) {
			mutex_lock(&ms->snapshot_lock);
			(void)ufs_snapshot_delete(&ms->snapshot);
			mutex_unlock(&ms->snapshot_lock);
		}
create_finished:
		backing_mutation_end(&guard);
		break;
	case KERN_SNAPSHOT_DELETE:
		/* Refuses to write to a volume that is no longer writable. */
		if (!ms->writable)
			return EROFS;

		/* Nothing is left to delete without a snapshot and without the disk of a lost one. */
		if (!ms->snapshot.active && ms->snapshot_disk == NULL)
			return ENOENT;

		/*
		 * Takes the snapshot device out of service before deleting it.
		 */
		error = snapshot_disk_remove(ms);
		if (error != 0)
			return error;
		mutex_lock(&ms->snapshot_lock);
		if (ms->snapshot.active)
			error = ufs_snapshot_delete(&ms->snapshot);
		mutex_unlock(&ms->snapshot_lock);
		if (error != 0)
			(void)snapshot_disk_publish(ms);
		break;
	case KERN_SNAPSHOT_STATUS:
		break;
	default:
		/* Failed. */
		return EINVAL;
	}

	/* Failed: reports why the snapshot could not be deleted. */
	if (error != 0)
		return error;

	request->flags = ms->snapshot.active ? KERN_SNAPSHOT_F_ACTIVE : 0;
	request->captured_sectors = ms->snapshot.next_record;
	request->capacity_sectors = ms->snapshot.max_records;

	/* Publishes the snapshot device the request created. */
	if (ms->snapshot_disk != NULL) {
		kern_memcpy(request->device, ms->snapshot_disk->d_name,
		       sizeof(request->device));
	}

	/* Succeeded. */
	return 0;
}

/* Refuses an unmount the volume is not ready for. */
static int
ufs_prepare_unmount(
	struct mount *mountp)
{
	struct buf_reserve_use use;
	int error;
	struct ufs_mount_state *ms;
	uint8_t clean;
	int writable;
	int passes;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);

	/*
	 * A snapshot in service keeps a volume that takes writes mounted until
	 * it is deleted.  One that takes none cannot delete it, so its device
	 * goes with the mount, unless it is in use; the snapshot stays on the
	 * disk, for the next mount.  So does the device of a snapshot that was
	 * lost.
	 */
	if (ms != NULL && ms->snapshot_disk != NULL) {
		writable = j3_writable(ms);
		if (writable && ms->snapshot.active)
			return EBUSY;
		error = snapshot_disk_remove(ms);
		if (error != 0)
			return error;
	}

#ifdef KERN_TEST_CHECKPOINTS
	/* Nothing idle may have stayed out of the reserve. */
	if (ms != NULL)
		buf_reserve_check(ms->j3.reserve);
#endif

	/*
	 * Takes the journal out of service with everything committed and
	 * home.  A failure after the journal went out of service (the last
	 * commit, the homes or the header) leaves the volume mounted without
	 * it, and so writing through: delayed writes without the journal
	 * would leave a crash's shapes a later mount takes for a reclaim's.
	 * A failure before leaves the journal in service, as it was.
	 */
	if (ms != NULL && ms->j3.active) {
		error = j3_close(mountp, ms, 1);
		if (error != 0) {
			if (!ms->j3.active && ms->write_cached) {
				mountp->m_disk->d_flags &= ~DISK_WRITE_CACHED;
				ms->write_cached = 0;
			}

			/* A disk that refuses writes stops the volume, so that the next unmount ends. */
			if (error == EROFS) {
				stop_writing(mountp, "the disk refuses writes", error);
				error = EIO;
			}

			return error;
		}
	}

	/* With the journal closed, this thread alone takes the operations' lines. */
	buf_reserve_enter(&use, ms != NULL ? ms->j3.reserve : NULL, BUF_RESERVE_OPERATION);

	/* Lets the volume's writes go through from here on. */
	if (ms != NULL && ms->write_cached)
		mountp->m_disk->d_flags &= ~DISK_WRITE_CACHED;

	/*
	 * Marks a writable volume clean on the way out; the clean marker's
	 * sync writes out what was delayed.
	 */
	error = 0;
	if (ms != NULL && ms->writable) {
		/*
		 * A volume whose mount left an orphan for fsck, or whose reclaim
		 * worker left one for the next mount, is not marked clean.
		 */
		clean = 1;
		if (ms->orphan.left || ms->j3.reclaim_lost)
			clean = 0;
		error = ufs_write_clean(mountp, clean);
		if (error == 0 && clean)
			ms->j3.clean_written = 1;
	}

	/*
	 * A volume that stays mounted after its clean mark failed goes on
	 * writing through: its journal is closed, and delayed writes without
	 * it would leave a crash's shapes a later mount takes for a reclaim's.
	 */
	if (error != 0 && ms != NULL)
		ms->write_cached = 0;
	buf_reserve_leave(&use);

	/*
	 * A disk that does not take the mark stops the volume, so that the next
	 * unmount ends.  An error that passes by itself is worth another try.
	 */
	passes = io_error_passes(error);
	if (error != 0 && !passes) {
		stop_writing(mountp, "the volume could not be marked clean", error);
		error = EIO;
	}

	/* Reports why the volume could not be left clean. */
	if (error != 0)
		return error;

	/* Succeeded: the volume is left clean. */
	return 0;
}

/*
 * Checks local ownership without marking a lost medium clean, and takes the
 * snapshot's device away.  The device goes last: nothing refuses the unmount
 * after it, so a refused one leaves the volume with its device.
 */
static int
ufs_prepare_unmount_revoked(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;
	int error;

	/* Only an initialized mount on an irrevocably lost medium is eligible. */
	if (mountp == NULL)
		return EINVAL;
	if (mountp->m_disk == NULL)
		return EINVAL;
	if (disk_media_status(mountp->m_disk) == 0)
		return EINVAL;
	ms = state(mountp);
	if (ms == NULL)
		return EINVAL;

	/* A reader of the journal's image keeps the volume. */
	if (ufs_journal_views_busy(&ms->journal))
		return EBUSY;

	/*
	 * A snapshot on a lost medium cannot be deleted, so its device goes with
	 * the mount, unless it is in use.  It is read-only and so has nothing to
	 * write back: the medium gets no request.  The commit, which checks once
	 * more, finds it gone.
	 */
	error = snapshot_disk_remove(ms);
	if (error != 0)
		return error;

	/* The caller still owns all namespace, inode and cache preparation. */
	return 0;
}

/* Disables backend reclaim before any final file or inode owner is released. */
static void
ufs_commit_unmount_revoked(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	if (ufs_prepare_unmount_revoked(mountp) != 0)
		KERN_FATAL("UFS revoked commit without eligible owners");
	if (mountp->m_state != MOUNT_STATE_DYING)
		KERN_FATAL("UFS revoked commit without closed admission");

	/* This is local disposal, not an on-disk read-only or clean transition. */
	ms = state(mountp);
	ufs_journal_views_close(&ms->journal);
	__atomic_store_n(&ms->writable, 0, __ATOMIC_RELEASE);

	/* The worker ends, letting go of the files it holds, which outlive the mount otherwise. */
	if (ms->j3.active)
		j3_teardown(ms);
}

/* Takes a mount out of service and gives its state back. */
static void
ufs_unmount(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	/* A mount that was never set up has nothing to release. */
	if (mountp == NULL)
		return;
	if (mountp->m_data == NULL)
		return;

	/*
	 * Drops a journal still in service without a commit; an orderly
	 * unmount has already taken it out of service with everything home.
	 */
	ms = state(mountp);
	if (ms->j3.active)
		(void)j3_close(mountp, ms, 0);

	/* Lets the disk's writes go through again. */
	if (ms->write_cached && mountp->m_disk != NULL)
		mountp->m_disk->d_flags &= ~DISK_WRITE_CACHED;

	/* Gives the mount's state back. */
	ufs_state_free(ms);
	mountp->m_data = NULL;
}

/*
 * Allocates the holes of the first run of a range the page cache is about
 * to write, and maps that run (the inode's data_map with
 * INODE_DATA_ALLOCATE or INODE_DATA_ALLOCATE_WRITEBACK).
 *
 * The run starts at offset: a hole at the start of a block at or past the
 * end of file, with at least a block of the range left, takes a run of
 * whole blocks that are allocated and published but not written (the page
 * cache's pages hold every byte of them; a write that does not complete
 * cuts the file back to its old end); any other hole takes its one block,
 * which the allocator zeroes.  A block that is already allocated is only mapped.
 * The file's size grows to the end of the run, at most the end of the
 * range, in the same journal as the pointers, so that no allocated block
 * lies past the recorded end.  The run reported is at most the range and
 * never longer than the blocks the call allocated or found; its kind is
 * NEW when this call allocated its first block.
 *
 * A file whose last block is a part of a block (another system's fragment
 * tail) and that the range would grow past it is refused (EOPNOTSUPP): the
 * file's own write moves the fragments.  The caller holds the inode's I/O
 * lock.  One try (ufs_data_allocate() tries once more when no block was
 * free and the journal could give blocks back).
 */
static int
ufs_data_allocate_once(
	struct inode *inode,
	off_t offset,
	uint64_t length,
	unsigned begin_flags,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	struct ufs_mount_state *ms;
	struct ufs_inode_info *ui;
	const struct ufs_super *super;
	uint64_t logical;
	uint64_t within;
	uint64_t last;
	uint64_t owned;
	uint64_t end;
	uint64_t run;
	uint64_t fragment;
	uint64_t blocks;
	struct ufs_j3_op op;
	unsigned kind;
	ssize_t allocated;
	off_t before;
	int relocked;
	int begun;
	int record;
	int published;
	int remap;
	int error;

	/* Refuses a volume that takes no write, and a run that is not a regular file's. */
	ms = state(inode->i_mount);
	if (!ms->writable)
		return EROFS;
	if (extent == NULL || inode->i_type != INODE_REG || offset < 0 || length == 0)
		return EINVAL;
	if ((uint64_t)offset + length < (uint64_t)offset)
		return EINVAL;

	/* Refuses a range past the largest file the volume can hold. */
	end = (uint64_t)offset + length;
	if (end > ms->super.maxfilesize || end > (uint64_t)INT64_MAX)
		return EFBIG;

	/*
	 * Leaves to the file's write a range that reaches past a last block
	 * the file owns only in part.
	 */
	super = &ms->super;
	if (inode->i_size > 0 && end > (uint64_t)inode->i_size) {
		last = ((uint64_t)inode->i_size - 1U) / super->bsize;
		owned = (uint64_t)inode->i_size - last * super->bsize;
		owned = (owned + super->fsize - 1U) / super->fsize * super->fsize;
		if (last < UFS_NDADDR && owned < super->bsize &&
		    end > last * super->bsize + owned)
			return EOPNOTSUPP;
	}

	/* The block the run starts in, and where in it. */
	ui = info(inode);
	logical = (uint64_t)offset / super->bsize;
	within = (uint64_t)offset % super->bsize;
	run = 0;
	kind = INODE_DATA_MAPPED;
	record = 0;

	/*
	 * Looks the block up.  A block already allocated inside the recorded
	 * size is only mapped, and changes nothing: no operation is begun for
	 * it.  Anything else begins the operation the allocation and the
	 * inode's write go into, and looks again when the wait let the lock
	 * go.
	 */
	begun = 0;
	mutex_lock(&inode->i_lock);
	for (;;) {
		error = bmap(inode, logical, &fragment);
		if (error != 0)
			break;
		if (fragment != 0) {
			run = super->bsize - within;
			if (run > length)
				run = length;
			if ((uint64_t)offset + run <= (uint64_t)inode->i_size)
				break;
			run = 0;
		}
		if (begun)
			break;
		error = j3_op_begin_relock(ms, inode->i_mount, J3_OP_ALLOC, begin_flags, &op, inode, &relocked);
		if (error != 0)
			break;
		begun = 1;
		if (!relocked)
			break;
	}
	if (error != 0 || !begun) {
		mutex_unlock(&inode->i_lock);
		if (begun)
			j3_op_end(ms, &op);
		if (error != 0)
			return error;
		extent->offset = offset;
		extent->length = run;
		extent->sector = (fragment << super->fsbtodb) + within / UFS_SECTOR_SIZE;
		extent->kind = kind;
		extent->flags = 0;
		if (ms->snapshot_available)
			extent->flags |= INODE_DATA_THROUGH_FILE;

		/* Succeeded: the allocated block is mapped. */
		return 0;
	}

	/*
	 * Puts the inode's block into the operation before a hole is
	 * allocated, so that writing it afterwards needs no read and no line
	 * of the cache it does not have.
	 */
	before = inode->i_size;
	published = 0;
	if (fragment == 0 && ms->j3.active)
		error = persist_inode(inode);

	/*
	 * A hole at the start of a block at or past the end of file, with a
	 * whole block to go, takes a run of whole blocks that are not written
	 * here.  A hole inside the file is zeroed by the allocator, so that a
	 * write that does not complete leaves a hole's zeroes there.  A volume
	 * with a snapshot zeroes every new block in the allocator too: a seal
	 * that writes zeroes over the pages of a run no data reached writes
	 * beneath the snapshot's preservation.  So does a volume without the
	 * batched journal, where nothing writes those zeroes before the
	 * pointers reach the disk: a run whose data never came would show
	 * what its blocks held before.
	 */
	if (error == 0 && fragment == 0 && within == 0 && length >= super->bsize &&
	    (uint64_t)offset >= (uint64_t)inode->i_size && !ms->snapshot_available && ms->j3.active) {
		allocated = allocation_write_run(inode, NULL, (size_t)length, logical, context);
		if (allocated < 0) {
			error = (int)-allocated;
		} else if (allocated > 0) {
			run = (uint64_t)allocated;
			kind = INODE_DATA_NEW;
			published = 1;
		}
	}

	/* Any other hole takes its one block; an allocated block is only mapped. */
	if (error == 0 && run == 0) {
		if (fragment == 0) {
			blocks = ui->blocks;
			error = bmap_ensure(inode, logical, &fragment);
			kind = INODE_DATA_NEW;

			/*
			 * A block beneath an indirect block reaches the disk
			 * through that block's entry alone, so the inode's
			 * count of blocks has to be written after it, even
			 * when the hole lies inside the file.
			 */
			if (error == 0 && ui->blocks != blocks)
				record = 1;
		}

		run = super->bsize - within;
		if (run > length)
			run = length;
	}

	/*
	 * Maps the run's first block again, wherever the allocation put it,
	 * before the size grows: nothing may fail once it is recorded.
	 */
	remap = error;
	if (remap == 0)
		remap = bmap(inode, logical, &fragment);
	if (remap == 0 && fragment == 0)
		remap = EIO;

	/* Grows the recorded size to the end of the run, with the pointers. */
	if (remap == 0 && (uint64_t)offset + run > (uint64_t)inode->i_size) {
		inode->i_size = (off_t)((uint64_t)offset + run);
		record = 1;
	}

	/* Writes the inode with the size and the count of blocks. */
	if (error == 0 && record)
		error = persist_inode(inode);
	if (error == 0)
		error = remap;

	/*
	 * A failure leaves the size as it was.  A run of whole blocks wrote
	 * the size it grew the file to itself, so the inode is written again
	 * with the one before; a volume that cannot take it back takes no
	 * more writes.  Otherwise, a write through that failed keeps the new
	 * size in the cache's line, so the old one is put back over it; a
	 * block left past the end is freed before the file's length is raised
	 * again (past_end_settle()), or by a truncate.
	 */
	if (error != 0 && inode->i_size != before) {
		inode->i_size = before;
		if (published) {
			if (persist_inode(inode) != 0)
				stop_writing(inode->i_mount, "a failed allocation could not be undone", error);
		} else {
			(void)persist_inode(inode);
		}
	}

	mutex_unlock(&inode->i_lock);
	j3_op_end(ms, &op);

	/* Reports why the run could not be allocated. */
	if (error != 0)
		return error;

	/* Describes the run from offset; a snapshot preserves what its write-back overwrites, in the file's write. */
	extent->offset = offset;
	extent->length = run;
	extent->sector = (fragment << super->fsbtodb) + within / UFS_SECTOR_SIZE;
	extent->kind = kind;
	extent->flags = 0;
	if (ms->snapshot_available)
		extent->flags |= INODE_DATA_THROUGH_FILE;

	/* Succeeded. */
	return 0;
}

/*
 * Allocates and maps the first run of a range the page cache is about to
 * write (ufs_data_allocate_once()), once more when no block was free and
 * the journal could give blocks back (j3_retry_nospace).  begin_flags are
 * the flags of the operation's begin (J3_BEGIN_NOSHORT for a write-back's).
 * The caller holds the inode's I/O lock and no lock of the volume.
 */
static int
ufs_data_allocate(
	struct inode *inode,
	off_t offset,
	uint64_t length,
	unsigned begin_flags,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	off_t entry_size;
	int past;
	int error;

	/* An allocation that raises the length has what lies past the end cleared first. */
	entry_size = inode->i_size;
	past = offset >= 0 && (uint64_t)offset + length > (uint64_t)entry_size;
	if (past) {
		error = past_end_settle(inode);
		if (error != 0)
			return error;
	}

	error = ufs_data_allocate_once(inode, offset, length, begin_flags, context, extent);
	if (error == ENOSPC && j3_retry_nospace(state(inode->i_mount), inode->i_mount))
		error = ufs_data_allocate_once(inode, offset, length, begin_flags, context, extent);

	/* A failed allocation past the end may have left blocks there. */
	if (past && error != 0 && inode->i_type == INODE_REG)
		past_end_set(inode, 1, 1);

	/* Reports how the allocation went. */
	return error;
}

/*
 * Reports whether a mount delays its files' page writes by default: a
 * writable volume whose writes are delayed in the cache (the batched
 * journal or none, not write-through) and whose data the page cache writes
 * itself.  The page cache's writes of such a volume go to its pages, and
 * only the device's write-back writes them home.
 */
static int
ufs_writeback_default(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	/* A mount that was never set up delays nothing. */
	if (mountp == NULL || mountp->m_data == NULL)
		return 0;
	ms = state(mountp);

	/* Only a writable volume writes anything. */
	if (!ms->writable)
		return 0;

	/* Only one whose writes are delayed in the cache. */
	if (!ms->write_cached)
		return 0;

	/* And whose data the page cache writes itself. */
	if (!ms->page_io)
		return 0;

	/* Succeeded: the mount delays its page writes. */
	return 1;
}

/* Validates existing blocks without allocating or publishing metadata. */
static int
ufs_writeback_range(
	struct file *file,
	off_t offset,
	size_t length)
{
	struct inode *inode;
	struct ufs_mount_state *ms;
	struct ufs_bmap_memo *memo;
	uint64_t logical;
	uint64_t last;
	uint64_t fragment;
	int error;
	int result;

	/* Rejects invalid ranges before inspecting the allocation map. */
	inode = file->f_inode;
	ms = state(inode->i_mount);

	/* Rejects a range this path cannot write back. */
	if (offset < 0 || length == 0 || inode->i_type != INODE_REG)
		return 0;

	/*
	 * Reads each sector of pointers once for the blocks it names; without
	 * the memory for it, each block reads its own pointer.
	 */
	memo = kern_malloc(sizeof(*memo));
	if (memo != NULL)
		kern_memset(memo->valid, 0, sizeof(memo->valid));

	/* Serializes the allocation proof with backend mutations. */
	mutex_lock(&inode->i_lock);

	/* A read-only volume, or a range past the end, writes nothing back. */
	result = 1;
	if (!ms->writable || offset > inode->i_size ||
	    (uint64_t)length > (uint64_t)(inode->i_size - offset))
		result = 0;

	/* Requires every touched block to have a published allocation. */
	logical = (uint64_t)offset / ms->super.bsize;
	last = ((uint64_t)offset + length - 1U) / ms->super.bsize;
	/* Walks the blocks the range covers. */
	for (; result == 1 && logical <= last; logical++) {
		/* Resolves the block this offset falls in. */
		error = bmap_memo(inode, logical, &fragment, memo);

		/* Failed: the caller expects a negative error here. */
		if (error != 0)
			result = -error;
		else if (fragment == 0)
			result = 0;
	}

	mutex_unlock(&inode->i_lock);

	kern_free(memo);

	/*
	 * Reports that every block of the range is mapped and written (1), that
	 * it is not (0), or why the map could not be read (negative).
	 */
	return result;
}

/* Computes the checksum a journal record carries. */
static uint32_t
checksum(
	const void *buffer,
	size_t length)
{
	const uint8_t *bytes = buffer;
	uint32_t value = 2166136261U;
	size_t index;

	/* Folds every byte into the running value. */
	for (index = 0; index < length; index++) {
		value ^= bytes[index];
		value *= 16777619U;
	}

	/* Reports the checksum. */
	return value;
}

/* Writes a 32-bit field of a journal record. */
static void
put32(
	uint8_t *p,
	uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* Writes a 64-bit field of a journal record. */
static void
put64(
	uint8_t *p,
	uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}

/* Reads a 32-bit field of a journal record. */
static uint32_t
get32(
	const uint8_t *p)
{
	/* A journal record is stored little-endian, whatever the volume is. */
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
		(uint32_t)p[3] << 24;
}

/* Reads a 64-bit field of a journal record. */
static uint64_t
get64(
	const uint8_t *p)
{
	uint64_t value;

	/* The two halves assembled into one value. */
	value = get32(p) | (uint64_t)get32(p + 4) << 32;

	/* Reports the assembled value. */
	return value;
}

/* Blanks one sector of the journal. */
static int
clear_record(
	struct ufs_journal *journal,
	uint64_t sector)
{
	int cleared;
	uint8_t zero[SECTOR_SIZE];
	int error;

	kern_memset(zero, 0, sizeof(zero));
	error = journal->io.write(journal->io.context, sector, 1, zero);

	/* The clear is only durable once the device has it. */
	if (error != 0)
		cleared = error;
	else
		cleared = journal->io.flush(journal->io.context);

	/* Reports how the clear went. */
	return cleared;
}

/* Checks the entire descriptor without including its own checksum field. */
static uint32_t
group_checksum(
	uint8_t *descriptor)
{
	uint32_t saved;
	uint32_t digest;

	/* Restores the immutable caller image after sampling its checksum. */
	saved = get32(descriptor + 28);
	put32(descriptor + 28, 0);
	digest = checksum(descriptor, SECTOR_SIZE);
	put32(descriptor + 28, saved);

	/* Reports the digest of the whole descriptor. */
	return digest;
}

/*
 * Rejects malformed, overlapping or out-of-volume redo before any home write.
 */
static int
group_validate(
	struct ufs_journal *journal,
	uint8_t *descriptor)
{
	uint64_t target;
	uint64_t previous;
	uint64_t sequence;
	uint32_t previous_sectors;
	uint32_t sectors;
	uint32_t total;
	uint32_t claimed_total;
	uint32_t count;
	uint32_t magic;
	uint32_t version;
	uint32_t stored_checksum;
	uint32_t computed_checksum;
	unsigned index;
	unsigned other;
	const uint8_t *entry;
	const uint8_t *prior;

	/* The magic word and version the descriptor identifies itself by. */
	magic = get32(descriptor);
	version = get32(descriptor + 4);

	/* The sequence number the group was published under. */
	sequence = get64(descriptor + 8);

	/* How many targets the descriptor says it carries. */
	count = get32(descriptor + 16);

	/* The checksum the descriptor was written with. */
	stored_checksum = get32(descriptor + 28);
	computed_checksum = group_checksum(descriptor);

	/* A sector without the magic word holds no descriptor at all. */
	if (magic != DESC_MAGIC)
		return EIO;	/* Failed. */

	/* Nor is a descriptor of another version one this driver can read. */
	if (version != GROUP_VERSION)
		return EIO;	/* Failed. */

	/* Sequence zero means unused, and the last value has no successor. */
	if (sequence == 0 || sequence == UINT64_MAX)
		return EIO;	/* Failed. */

	/* A group carries one target at least, and no more than fits. */
	if (count == 0 || count > UFS_JOURNAL_EXTENTS)
		return EIO;	/* Failed. */

	/* A checksum that disagrees means it was never fully written. */
	if (stored_checksum != computed_checksum)
		return EIO;	/* Failed. */

	/*
	 * Checks all addresses before reading payloads or changing persistent
	 * homes.
	 */
	total = 0;

	/* Walks the targets the descriptor claims. */
	for (index = 0; index < count; index++) {
		entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
		target = get64(entry);

		/* The sectors this target covers. */
		sectors = get32(entry + 8);
		if (sectors == 0 ||
		    sectors > UFS_JOURNAL_GROUP_SECTORS - total ||
		    target >= journal->home_sectors ||
		    sectors > journal->home_sectors - target) {
			/* Failed. */
			return EIO;
		}
		/* Refuses a target that overlaps one already in the group. */
		for (other = 0; other < index; other++) {
			prior = descriptor + GROUP_HEADER + other * GROUP_ENTRY;

			/* The first sector and length of the earlier target. */
			previous = get64(prior);
			previous_sectors = get32(prior + 8);

			/* Two targets that overlap cannot both be replayed. */
			if (target < previous + previous_sectors &&
			    previous < target + sectors) {
				/* Failed. */
				return EIO;
			}
		}

		total += sectors;
	}

	/* The total number of sectors the descriptor claims to carry. */
	claimed_total = get32(descriptor + 20);

	/* Refuses a descriptor whose totals disagree with its targets. */
	if (total != claimed_total ||
	    total > journal->sector_count - 2U) {
		/* Failed. */
		return EIO;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Requires a caller's committed identity when checkpoint follows publication.
 */
static int
journal_replay(
	struct ufs_journal *journal,
	uint64_t expected_sequence,
	uint32_t expected_digest,
	int apply,
	uint8_t *view)
{
	int finished;
	uint8_t descriptor[SECTOR_SIZE];
	uint8_t commit[SECTOR_SIZE];
	uint8_t sector[SECTOR_SIZE];
	const uint8_t *entry;
	uint64_t cursor;
	uint64_t sequence;
	uint64_t commit_sequence;
	uint32_t digest;
	uint32_t stored_digest;
	uint32_t descriptor_digest;
	uint32_t commit_magic;
	uint32_t commit_version;
	uint32_t commit_checksum;
	uint32_t computed_checksum;
	uint32_t count;
	uint32_t offset;
	uint32_t closed;
	unsigned index;
	unsigned part;
	unsigned byte;
	int busy;
	int error;

	/* Refuses a missing owner before reading its reserved slot. */
	if (journal == NULL)
		return EINVAL;

	/*
	 * Reuses only the immutable image of this owner's verified pending
	 * identity.
	 */
	if (journal->image_valid) {
		kern_memcpy(descriptor, journal->image, SECTOR_SIZE);

		/*
		 * Reads the sequence number the descriptor was written under.
		 */
		sequence = get64(descriptor + 8);

		/* And the checksum that stands for the group's identity. */
		descriptor_digest = get32(descriptor + 28);

		/* An image that is not the caller's own group is not usable. */
		if (sequence != expected_sequence ||
		    descriptor_digest != expected_digest) {
			/* Failed. */
			return EIO;
		}

		count = get32(descriptor + 16);
	} else {
		/*
		 * Retired readers still own the old bytes even after its slot
		 * was cleared.
		 */
		busy = ufs_journal_views_busy(journal);
		if (busy)
			return EBUSY;

		/*
		 * An empty descriptor is the durable terminal state of the
		 * slot.
		 */
		error = journal->io.read(journal->io.context,
					 journal->first_sector,
					 1,
					 descriptor);
		if (error != 0)
			return error;

		/* The first word of an unwritten descriptor is zero. */
		stored_digest = get32(descriptor);

		/*
		 * An empty descriptor means the slot holds no group to replay.
		 */
		if (stored_digest == 0) {
			/*
			 * A caller waiting for a sequence learns that it is not
			 * there.
			 */
			if (expected_sequence != 0)
				return EIO;

			journal->pending_sequence = 0;
			journal->pending_digest = 0;
			journal->pending_ready = 0;

			/* Succeeded. */
			return 0;
		}

		/* Refuses a group whose own record does not hold together. */
		error = group_validate(journal, descriptor);
		if (error != 0)
			return error;

		/*
		 * A writer must verify its own group, not merely any valid redo
		 * transaction.
		 */
		sequence = get64(descriptor + 8);

		/* And the checksum that stands for the group's identity. */
		descriptor_digest = get32(descriptor + 28);

		/* A caller naming a sequence must be given that one. */
		if (expected_sequence != 0 &&
		    (sequence != expected_sequence ||
		     descriptor_digest != expected_digest)) {
			/* Failed. */
			return EIO;
		}

		count = get32(descriptor + 16);

		/* Reads the payload the group promised to write. */
		error = journal->io.read(journal->io.context,
					 journal->first_sector +
					 journal->sector_count - 1U,
					 1, commit);
		if (error != 0)
			return error;

		/*
		 * Drops uncommitted redo, whose home blocks have never been
		 * installed.
		 */
		commit_magic = get32(commit);
		commit_version = get32(commit + 4);
		commit_sequence = get64(commit + 8);

		/* The group identity and the checksum the record carries. */
		stored_digest = get32(commit + 16);
		commit_checksum = get32(commit + 24);
		computed_checksum = checksum(commit, 24);
		/*
		 * A commit record that does not name this exact group, in this
		 * version, with a checksum of its own that holds, stands for
		 * redo that was never completed.
		 */
		if (commit_magic != COMMIT_MAGIC ||
		    commit_version != GROUP_VERSION ||
		    commit_sequence != sequence ||
		    stored_digest != descriptor_digest ||
		    commit_checksum != computed_checksum) {
			/*
			 * A caller waiting for a sequence learns which one is
			 * present.
			 */
			if (expected_sequence != 0)
				return EIO;

			/*
			 * Clears a slot whose group must not be replayed again.
			 */
			error = clear_record(journal, journal->first_sector);
			if (error == 0) {
				journal->pending_sequence = 0;
				journal->pending_digest = 0;
				journal->pending_ready = 0;
			}

			/* Failed. */
			return error;
		}

		/*
		 * Fetches one bounded immutable payload image when the owner
		 * supplied storage.
		 */
		if (journal->image != NULL) {
			/* Reads the descriptor the replay works from. */
			error = journal->io.read(journal->io.context,
						 journal->first_sector + 1U,
						 get32(descriptor + 20),
						 journal->image + SECTOR_SIZE);
			if (error != 0)
				return error;
		}

		/* Validates all payload extents before the first home write. */
		offset = SECTOR_SIZE;
		cursor = journal->first_sector + 1U;

		/*
		 * Checks every target of the group before writing any of them.
		 */
		for (index = 0; index < count; index++) {
			entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
			digest = 2166136261U;

			/* Walks the sectors this target covers. */
			for (part = 0; part < get32(entry + 8); part++) {
				/*
				 * A bound image serves the payload instead of
				 * the device.
				 */
				if (journal->image != NULL) {
					kern_memcpy(sector, journal->image + offset,
					       SECTOR_SIZE);
					offset += SECTOR_SIZE;
				} else {
					/* Reads one payload sector. */
					error = journal->io.read(
						journal->io.context, cursor++,
						1, sector);
					if (error != 0)
						return error;
				}

				/*
				 * Folds the sector into the digest the group
				 * recorded.
				 */
				for (byte = 0; byte < SECTOR_SIZE; byte++) {
					digest ^= sector[byte];
					digest *= 16777619U;
				}
			}

			/* The digest the entry recorded for its payload. */
			stored_digest = get32(entry + 12);

			/*
			 * A digest that disagrees means it was never written.
			 */
			if (digest != stored_digest)
				return EIO;
		}

		/*
		 * The disk may still hold the commit record in its cache
		 * alone: the flush after it failed, or the machine stopped
		 * before that flush.  It is written again and flushed ahead of
		 * the homes, or a power cut among them leaves a part of the
		 * group with no record to finish it by.  The redo it names was
		 * flushed before it was first written.
		 */
		if (apply && !journal->pending_ready) {
			error = journal->io.write(journal->io.context,
						  journal->first_sector + journal->sector_count - 1U,
						  1, commit);
			if (error == 0)
				error = journal->io.flush(journal->io.context);
			if (error != 0)
				return error;
		}

		/* A bound image serves the payload instead of the device. */
		if (journal->image != NULL) {
			kern_memcpy(journal->image, descriptor, SECTOR_SIZE);
			journal->image_valid = 1;
		}
	}

	/*
	 * Keeps the verified identity strict across any later failed home
	 * installation.
	 */
	journal->pending_sequence = sequence;
	journal->pending_digest = get32(descriptor + 28);
	journal->pending_ready = 1;
	journal->committed_sequence = sequence;
	journal->committed_digest = journal->pending_digest;

	/*
	 * Opens acquisition once, after every immutable byte and witness is
	 * validated.
	 */
	if (journal->image_valid && !journal->poisoned) {
		closed = IMAGE_READERS_CLOSED;

		(void)__atomic_compare_exchange_n(
			&journal->image_readers, &closed, 0, 0,
			__ATOMIC_RELEASE, __ATOMIC_RELAXED);
	}

	/* A validation-only pass stops once the group holds together. */
	if (!apply) {
		/* Releases the view the caller was given. */
		if (view != NULL)
			kern_memcpy(view, descriptor, SECTOR_SIZE);

		/* Succeeded. */
		return 0;
	}

	/*
	 * Installs checked homes, then releases the slot only after their flush
	 * succeeds.
	 */
	offset = SECTOR_SIZE;
	cursor = journal->first_sector + 1U;

	/* Writes every target of the group, now that all of them are sound. */
	for (index = 0; index < count; index++) {
		/* Takes the next target of the group. */
		entry = descriptor + GROUP_HEADER + index * GROUP_ENTRY;
		if (journal->image_valid) {
			/* Writes one target sector. */
			error = journal->io.write(
				journal->io.context, get64(entry),
				get32(entry + 8), journal->image + offset);
			if (error != 0)
				return error;
			offset += get32(entry + 8) * SECTOR_SIZE;
			continue;
		}

		/* Walks the sectors this target covers. */
		for (part = 0; part < get32(entry + 8); part++) {
			/* Reads one payload sector. */
			error = journal->io.read(journal->io.context, cursor++,
						 1, sector);
			if (error == 0) {
				error = journal->io.write(journal->io.context,
							  get64(entry) + part,
							  1, sector);
			}
			if (error != 0)
				return error;
		}
	}

	/* The replay is only durable once the device has it. */
	error = journal->io.flush(journal->io.context);
	if (error != 0)
		return error;

	/*
	 * Homes are durable even if clearing the descriptor has an uncertain
	 * result.
	 */
	journal->pending_clearing = 1;

	/* Retires the slot now that its group has been written out. */
	finished = journal_finish(journal);

	/* Reports whether the slot could be retired. */
	return finished;
}

/* Retries only slot retirement after home durability is already established. */
static int
journal_finish(
	struct ufs_journal *journal)
{
	int error;

	/*
	 * Keeps the home-durable witness until clearing also crosses its flush
	 * boundary.
	 */
	error = clear_record(journal, journal->first_sector);
	if (error != 0)
		return error;
	journal_close_views(journal);

	/* A sequence at or past the next one means the slot is corrupt. */
	if (journal->pending_sequence >= journal->next_sequence)
		journal->next_sequence = journal->pending_sequence + 1U;

	journal->pending_sequence = 0;
	journal->pending_digest = 0;
	journal->pending_ready = 0;
	journal->pending_clearing = 0;
	journal->image_valid = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Closes new acquisition without revoking readers that already own the image.
 */
static void
journal_close_views(
	struct ufs_journal *journal)
{
	(void)__atomic_fetch_or(&journal->image_readers, IMAGE_READERS_CLOSED,
				__ATOMIC_ACQ_REL);
}

/* Walks only immutable redo extents; uncovered home ranges never cause I/O. */
static int
journal_view_transfer(
	const struct ufs_journal_view *view,
	uint64_t first,
	uint32_t count,
	void *buffer,
	int copy)
{
	const uint8_t *entry;
	uint64_t current;
	uint64_t target;
	uint32_t done;
	uint32_t offset;
	uint32_t sectors;
	uint32_t run;
	unsigned index;

	/* Resolves every requested segment against the pinned generation. */
	done = 0;
	/* Walks the run the caller asked for, one target at a time. */
	while (done < count) {
		current = first + done;
		offset = SECTOR_SIZE;
		run = 0;
		/*
		 * Walks the targets of the group for one that covers the run.
		 */
		for (index = 0; index < get32(view->image + 16); index++) {
			entry = view->image + GROUP_HEADER +
				index * GROUP_ENTRY;
			target = get64(entry);

			/* The sectors this target covers. */
			sectors = get32(entry + 8);
			if (current >= target && current - target < sectors) {
				/*
				 * Clamps the run to what this target actually
				 * holds.
				 */
				run = sectors - (uint32_t)(current - target);
				if (run > count - done)
					run = count - done;
				offset += (uint32_t)(current - target) *
					SECTOR_SIZE;
				break;
			}

			offset += sectors * SECTOR_SIZE;
		}

		/* A target that covers nothing of the run is skipped. */
		if (run == 0)
			return ENOENT;

		/* Copies out only when the caller asked for the bytes. */
		if (copy) {
			kern_memcpy((uint8_t *)buffer + (size_t)done * SECTOR_SIZE,
			       view->image + offset, (size_t)run * SECTOR_SIZE);
		}

		done += run;
	}

	/* Succeeded. */
	return 0;
}

/* ZNSR */
static void
snapshot_put32(
	uint8_t *p,
	uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* Writes a 64-bit field of a snapshot record. */
static void
snapshot_put64(
	uint8_t *p,
	uint64_t v)
{
	snapshot_put32(p, (uint32_t)v);
	snapshot_put32(p + 4, (uint32_t)(v >> 32));
}

/* Reads a 32-bit field of a snapshot record. */
static uint32_t
snapshot_get32(
	const uint8_t *p)
{
	/* A snapshot record is stored little-endian, whatever the volume is. */
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
		(uint32_t)p[3] << 24;
}

/* Reads a 64-bit field of a snapshot record. */
static uint64_t
snapshot_get64(
	const uint8_t *p)
{
	uint64_t value;

	/* The two halves assembled into one value. */
	value = snapshot_get32(p) | (uint64_t)snapshot_get32(p + 4)
		<< 32;

	/* Reports the assembled value. */
	return value;
}

/* Computes the checksum a snapshot record carries. */
static uint32_t
digest(
	const void *buffer,
	size_t length)
{
	const uint8_t *p = buffer;
	uint32_t value = 2166136261U;
	size_t n;

	/* Folds every byte into the running value. */
	for (n = 0; n < length; n++) {
		value ^= p[n];
		value *= 16777619U;
	}

	/* Reports the digest. */
	return value;
}

/* Reports which map slot a volume sector hashes to. */
static size_t
hash_sector(
	uint64_t sector,
	size_t count)
{
	sector ^= sector >> 33;
	sector *= 0xff51afd7ed558ccdULL;
	sector ^= sector >> 33;

	/* The map is open-addressed, so a sector hashes to its first slot. */
	return (size_t)(sector % count);
}

/* Finds, or makes, the map entry that stands for one sector. */
static struct ufs_snapshot_entry *
map_find(
	struct ufs_snapshot *snapshot,
	uint64_t sector,
	int insert)
{
	struct ufs_snapshot_entry *entry;
	size_t start;
	size_t slot;

	start = hash_sector(sector, snapshot->map_count);
	slot = start;

	do {
		/* The slot this probe lands on. */
		entry = &snapshot->map[slot];
		if (entry->sector == sector)
			return entry;

		/* A free slot ends the probe. */
		if (entry->sector == UFS_SNAPSHOT_EMPTY) {
			/*
			 * An insertion claims the first free slot it reaches.
			 */
			if (insert)
				return entry;

			/*
			 * A lookup that reaches a free slot has not found it.
			 */
			return NULL;
		}
		slot = (slot + 1U) % snapshot->map_count;
	} while (slot != start);

	/* Reports that no result is available. */
	return NULL;
}

/* Empties the map of preserved sectors. */
static void
map_clear(
	struct ufs_snapshot *snapshot)
{
	size_t n;

	/* Marks every slot of the map free. */
	for (n = 0; n < snapshot->map_count; n++) {
		snapshot->map[n].sector = UFS_SNAPSHOT_EMPTY;
		snapshot->map[n].record = 0;
	}
}

/*
 * Ends a snapshot whose storage is full, so that the volume's own write goes
 * on: the volume's data comes before the snapshot of it.
 *
 * The control record says that there is no snapshot before the caller
 * overwrites a sector nothing keeps, so that no mount takes what is left for
 * one.  A record that cannot be written leaves the snapshot as it was, and
 * the caller's write fails.
 */
static int
snapshot_give_up(
	struct ufs_snapshot *snapshot)
{
	int error;

	/* Publishes the control record that makes the snapshot inactive. */
	error = write_control(snapshot, 0, 0);
	if (error != 0)
		return error;

	/* Nothing is preserved, and nothing can be read from it, from here on. */
	snapshot->active = 0;
	map_clear(snapshot);
	kern_logf("ufs: the snapshot's storage is full (%u sectors); the snapshot is lost, and the volume goes on\n",
		  snapshot->next_record);
	snapshot->next_record = 0;

	/* Succeeded: the caller may write. */
	return 0;
}

/* Writes the control sector that describes a snapshot. */
static int
write_control(
	struct ufs_snapshot *snapshot,
	unsigned active,
	uint32_t next)
{
	uint8_t sector[SECTOR_SIZE];
	int error;

	/* Builds the control sector the snapshot is described by. */
	kern_memset(sector, 0, sizeof(sector));

	/* The signature and version a reader identifies the sector by. */
	kern_memcpy(sector, "ZSN1", 4);
	snapshot_put32(sector + 4, SNAPSHOT_VERSION);

	/* Whether a snapshot is in progress at all. */
	snapshot_put32(sector + 8, active ? SNAPSHOT_ACTIVE : 0);

	/* How many records were written, and how many there is room for. */
	snapshot_put32(sector + 12, next);
	snapshot_put32(sector + 16, snapshot->max_records);

	/* The size of the volume the snapshot was taken against. */
	snapshot_put64(sector + 24, snapshot->volume_sectors);

	/* And a checksum over everything above. */
	snapshot_put32(sector + 32, digest(sector, 32));
	error = snapshot->io.write(snapshot->io.context, snapshot->first_sector,
				   1, sector);
	if (error != 0)
		return error;	/* Failed. */

	/* The control sector is only durable once the device has it. */
	error = snapshot->io.flush(snapshot->io.context);
	if (error != 0)
		return error;	/* Failed. */

	/* Succeeded. */
	return 0;
}

/* Tests whether a value is a power of two. */
static int
power2(
	uint32_t value)
{
	/* Zero is not a power of two. */
	if (value == 0)
		return 0;

	/* A power of two has exactly one bit, so clearing it leaves nothing. */
	if ((value & (value - 1U)) != 0)
		return 0;

	/* Reports that the value is a power of two. */
	return 1;
}

/*
 * Makes the writes so far durable before a write that depends on them.
 *
 * A write-through volume keeps its metadata consistent on the device at
 * every step, so that a crash leaves a volume that mounts.  A write-cached
 * volume gives that up for speed: the barrier is skipped, and fsync, sync
 * and unmount are what make its writes durable.
 */
static int
order_barrier(
	struct mount *mountp)
{
	struct disk_tries tries;
	int error;

	/* Skips the barrier while the volume's writes are delayed. */
	if ((mountp->m_disk->d_flags & DISK_WRITE_CACHED) != 0)
		return 0;

	/*
	 * Keeps the content that cannot be written for a sync to judge, as the
	 * barrier cannot tell its file: a bad sector of one file fails no change
	 * of another.
	 */
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	tries.keep_content = 1;

	/* Writes and flushes everything before the dependent write. */
	error = disk_sync_counted(mountp->m_disk, &tries);

	/*
	 * A barrier is a sync too: metadata or a flush that fails its last try
	 * in one stops the volume here, as the count of the line starts over.
	 */
	if (tries.used_up != 0)
		stop_writing(mountp, "the same write kept failing", tries.used_up);

	/* A barrier cut short has not made everything before it durable. */
	if (error == 0 && tries.unfinished)
		error = EIO;

	/* Tells the recovery of an orphan that the device failed it. */
	orphan_note_device_error(state(mountp), error);
	if (error != 0)
		return error;

	/* Succeeded: the earlier writes are on the device. */
	return 0;
}

/*
 * Delays a writable volume's writes in the cache from here on, with the
 * batched journal carrying the metadata, unless the mount asked for
 * write-through or the volume has the tail journal, whose records must
 * reach the device before the blocks they cover.  Reports what it found;
 * a mount whose journal did not open is finished by
 * write_cached_without_journal().  The orphans the mount's scan listed
 * for the journal's worker are reclaimed first when their blocks would
 * change what is done about the journal (kept, made or none, and its
 * size): that follows the free space.
 */
static int
write_cached_start(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	struct inode *root)
{
	struct ufs_j3_reclaim *entry;
	struct ufs_j3_plan now;
	struct ufs_j3_plan later;
	uint64_t listed;
	int permanent;
	int intended;
	int error;

	/* Leaves the writes going through when the mount is not to delay them. */
	intended = write_cached_intended(mountp, ms);
	if (!intended)
		return UFS_CACHED_THROUGH;

	/* Starts the flusher, without which delayed writes would never go out. */
	error = buf_flusher_start();
	if (error != 0) {
		kern_logf("ufs: %s: the writer of delayed blocks could not be started (error %d); the volume goes on without a batched journal\n",
			  mountp->m_disk->d_name,
			  error);
		return UFS_CACHED_THROUGH;
	}

	/* A mount that declines the journal keeps none. */
	if ((mountp->m_flags & MOUNT_NO_JOURNAL) != 0) {
		kern_logf("ufs: %s: mounted without a batched journal, as the mount asked\n",
			  mountp->m_disk->d_name);
		return UFS_CACHED_DECLINED;
	}

	/* Counts the blocks the listed orphans hold. */
	listed = 0;
	for (entry = ms->orphan.list_head; entry != NULL; entry = entry->next)
		listed += entry->blocks / (ms->super.bsize / SECTOR_SIZE);

	/* Reclaims them now when the space they hold would decide about the journal otherwise. */
	if (listed != 0) {
		error = j3_plan(mountp, ms, root, 0, &now);
		if (error == 0)
			error = j3_plan(mountp, ms, root, listed, &later);
		if (error != 0)
			return -error;
		if (now.kind != later.kind || now.sectors != later.sectors) {
			error = orphan_list_inline(mountp);
			if (error != 0)
				return -error;
		}
	}

	/* Opens or makes the journal. */
	error = j3_open(mountp, ms, root, &permanent);
	if (error == 0) {
		ms->write_cached = 1;
		mountp->m_disk->d_flags |= DISK_WRITE_CACHED;
		return UFS_CACHED_JOURNAL;
	}

	/* A volume too small or too full for a journal, or one whose budgets do not fit, keeps none while it stays so. */
	if (permanent)
		return UFS_CACHED_DECLINED;

	/* Refused memory, the mount fails rather than write without a journal. */
	if (error == ENOMEM)
		return -ENOMEM;

	/* Says why a volume large enough for a journal goes on without one this time. */
	kern_logf("ufs: %s: the batched journal could not be opened or made (error %d); the volume goes on writing through\n",
		  mountp->m_disk->d_name,
		  error);
	return UFS_CACHED_FAILED;
}

/*
 * Finishes the start of a mount whose batched journal did not open:
 * reclaims the orphans the scan listed, the mount still private and its
 * writes going through, then, for a volume that is to go on without the
 * journal for good, erases the journal's locator before its writes are
 * delayed.  A later mount then finds no journal, and does not take the
 * shapes a crash leaves without one for steps a reclaim did.  A volume
 * whose locator cannot be erased, or whose journal failed this time only,
 * goes on writing through.  A failure of the reclaims fails the mount.
 */
static int
write_cached_without_journal(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	int reason)
{
	int error;

	/* Reclaims the listed orphans as the scan would have. */
	error = orphan_list_inline(mountp);
	if (error != 0)
		return error;

	/* Only a volume that goes on without a journal for good delays its writes. */
	if (reason != UFS_CACHED_DECLINED)
		return 0;

	/* Erases the locator first; a volume where that fails writes through. */
	error = j3_locator_erase(mountp);
	if (error != 0) {
		kern_logf("ufs: %s: the batched journal's locator could not be erased (error %d); the volume goes on writing through\n",
			  mountp->m_disk->d_name,
			  error);
		return 0;
	}
	ms->j3.present = 0;

	/* Delays the volume's writes in the cache from here on, without a journal. */
	ms->write_cached = 1;
	mountp->m_disk->d_flags |= DISK_WRITE_CACHED;

	/* Succeeded. */
	return 0;
}

/*
 * Tests whether a writable mount is to delay its writes: a volume without
 * the tail journal, mounted without write-through, on a writable disk.
 */
static int
write_cached_intended(
	const struct mount *mountp,
	const struct ufs_mount_state *ms)
{
	/* A read-only mount writes nothing that could be delayed. */
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0)
		return 0;

	/* A write-through mount asked for every write to reach the device. */
	if ((mountp->m_flags & MOUNT_WRITE_THROUGH) != 0)
		return 0;

	/* A read-only disk takes no writes at all. */
	if ((mountp->m_disk->d_flags & DISK_READ_ONLY) != 0)
		return 0;

	/* The tail journal writes each change through itself, in order. */
	if (ms->journal_enabled)
		return 0;

	/* Succeeded: reports that the mount's writes are to be delayed. */
	return 1;
}

/*
 * The batched metadata journal (v3).
 *
 * The journal lives in the regular file `.ufs-journal` of the root
 * directory.  Its first block is a header naming the runs (extents) of
 * disk sectors the file occupies, which need not be contiguous; the
 * superblock's spare words name the header (the locator) and hold the size
 * mkfs recorded for it (the request).  Journal I/O goes to those sectors
 * directly, never through the file layer.
 *
 * After the header come two slots, used in turn by the sequence number of
 * the transaction they hold.  A slot is a descriptor listing the ranges the
 * transaction logged, the ranges' contents (the payload), and in its last
 * sector a commit record that seals the descriptor.  Replay applies the
 * newest sealed transaction the header has not recorded as applied.
 */

/* Names the disk sector of a sector of the journal file. */
static uint64_t
j3_sector(
	const struct ufs_j3 *j3,
	uint64_t file_sector,
	uint32_t *run)
{
	const struct ufs_j3_extent *extent;
	uint64_t offset;
	unsigned low;
	unsigned high;
	unsigned middle;

	/*
	 * Searches the extents, which are in file order, for the last one that
	 * starts at or before the sector.
	 */
	low = 0;
	high = j3->extent_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;

		/* Keeps the half that can still hold the sector. */
		if (j3->extents[middle].file_sector <= file_sector)
			low = middle;
		else
			high = middle;
	}

	/* Locates the sector inside that extent, and the sectors after it there. */
	extent = &j3->extents[low];
	offset = file_sector - extent->file_sector;
	*run = extent->count - (uint32_t)offset;

	/* Reports the disk sector. */
	return extent->lba + offset;
}

/* Reads or writes sectors of the journal file, an extent at a time. */
static int
j3_io(
	struct mount *mountp,
	const struct ufs_j3 *j3,
	uint64_t file_sector,
	uint32_t count,
	void *buffer,
	int write)
{
	uint8_t *bytes;
	uint64_t lba;
	uint32_t amount;
	int error;

	/* Refuses sectors past the end of the journal. */
	if (file_sector + count > j3->total_sectors)
		return EINVAL;

	/* Transfers the run inside each extent in turn. */
	bytes = buffer;
	while (count != 0) {
		/* Finds where the next sectors lie, and how many follow there. */
		lba = j3_sector(j3, file_sector, &amount);

		/* Takes no more of the run than the transfer still needs. */
		if (amount > count)
			amount = count;

		/* Moves the run between the buffer and the disk. */
		if (write) {
			error = disk_sector_transfer(
				mountp->m_disk,
				lba,
				amount,
				(void *)bytes,
				1,
				0,
				NULL);
		} else {
			error = observed_disk_read(
				mountp->m_disk,
				lba,
				amount,
				bytes);
		}

		/* Reports why the run could not be moved. */
		if (error != 0)
			return error;

		/* Steps past the run. */
		bytes += (size_t)amount * SECTOR_SIZE;
		file_sector += amount;
		count -= amount;
	}

	/* Succeeded: every sector was moved. */
	return 0;
}

/*
 * Writes the journal file's sectors that wait in the cache, an extent at a
 * time, the ones in a line a journal pins included: such a line, which a
 * journal's slot shares with a block the transaction logs on a volume
 * whose lines do not fall on its blocks, is left by a whole write-back
 * until the commit, while what the slot holds has to be on the device
 * before the commit record that seals it (BUG-307).  The device is not
 * flushed.
 */
static int
j3_writeback(
	struct mount *mountp,
	const struct ufs_j3 *j3,
	uint64_t file_sector,
	uint32_t count)
{
	uint64_t lba;
	uint32_t amount;
	int error;

	/* Refuses sectors past the end of the journal. */
	if (file_sector + count > j3->total_sectors)
		return EINVAL;

	/* Writes the run inside each extent in turn. */
	while (count != 0) {
		/* Finds where the next sectors lie, and how many follow there. */
		lba = j3_sector(j3, file_sector, &amount);

		/* Takes no more of the run than the write still needs. */
		if (amount > count)
			amount = count;

		/* Writes the run's cached dirty sectors. */
		error = ufs_buf_writeback_cached(mountp->m_disk, lba, amount);
		if (error != 0)
			return error;

		/* Steps past the run. */
		file_sector += amount;
		count -= amount;
	}

	/* Succeeded: the sectors are on their way to the device. */
	return 0;
}

/* Makes the writes so far durable on the device. */
static int
j3_durable(
	struct mount *mountp)
{
	int error;

	/* Writes the unpinned dirty buffers, then flushes the device. */
	error = disk_sync(mountp->m_disk);
	if (error != 0)
		return error;

	/* Succeeded: the writes so far are durable. */
	return 0;
}

/* Hashes a key into a power-of-two table. */
static unsigned
j3_hash(
	uint64_t key,
	unsigned size)
{
	unsigned mixed;

	/* Spreads neighbouring keys with a multiplicative hash. */
	mixed = (unsigned)((key * UINT64_C(0x9e3779b97f4a7c15)) >> 40);

	/* Reports the slot the hash names in the table. */
	return mixed & (size - 1U);
}

/* Adds a range to the running transaction, once for each exact range. */
static void
j3_range_add(
	struct ufs_j3 *j3,
	uint64_t lba,
	uint32_t count,
	uint32_t hold)
{
	struct ufs_j3_range *range;
	unsigned size;
	unsigned slot;
	unsigned position;

	/* Probes the index for the range already recorded, or an empty slot. */
	size = 2U * j3->ranges_max;
	slot = j3_hash(lba, size);
	for (;;) {
		/* An empty slot ends the probe: the range is new. */
		position = j3->index[slot];
		if (position == 0)
			break;

		/* The same range is already in the transaction. */
		range = &j3->ranges[position - 1U];
		if (range->lba == lba &&
		    range->count == count &&
		    range->hold == hold)
			return;

		/* Probes the next slot. */
		slot = (slot + 1U) & (size - 1U);
	}

	/*
	 * Records the new range.  The index holds the range's position plus
	 * one, so that zero marks an empty slot.
	 */
	range = &j3->ranges[j3->range_count];
	range->lba = lba;
	range->count = count;
	range->hold = hold;
	j3->range_count++;
	j3->index[slot] = j3->range_count;

	/* Counts the sectors the commit copies; a held range is only pinned. */
	if (!hold)
		j3->logged_sectors += count;
}

/* Asks whether the running transaction already holds a range, which a write of it again leaves as it is. */
static int
j3_range_present(
	const struct ufs_j3 *j3,
	uint64_t lba,
	uint32_t count,
	uint32_t hold)
{
	const struct ufs_j3_range *range;
	unsigned size;
	unsigned slot;
	unsigned position;

	/* Probes the index the way j3_range_add() does, up to an empty slot. */
	size = 2U * j3->ranges_max;
	slot = j3_hash(lba, size);
	for (;;) {
		/* An empty slot ends the probe: the range is not there. */
		position = j3->index[slot];
		if (position == 0)
			return 0;

		/* The same range is already in the transaction. */
		range = &j3->ranges[position - 1U];
		if (range->lba == lba &&
		    range->count == count &&
		    range->hold == hold)
			return 1;

		/* Probes the next slot. */
		slot = (slot + 1U) & (size - 1U);
	}
}

/* Asks whether a block is in a set of blocks a transaction freed. */
static int
j3_freed_test(
	const uint64_t *set,
	unsigned slots,
	uint64_t fragment)
{
	unsigned slot;

	/*
	 * Probes the open-addressed set from the block's hash.  The set holds
	 * each block plus one, so that zero marks an empty slot.
	 */
	slot = j3_hash(fragment, slots);
	while (set[slot] != 0) {
		/* The block is in the set. */
		if (set[slot] == fragment + 1U)
			return 1;

		/* Probes the next slot. */
		slot = (slot + 1U) & (slots - 1U);
	}

	/* The block is not in the set. */
	return 0;
}

/*
 * Records a block the running transaction freed, which keeps content out
 * of it until the commit is durable (j3_content_freed).  Every block is
 * kept: the set's room is a dimension of the operations' budgets
 * (ufs-j3-gate.h).  A set that has no room left for a block freed past a
 * budget or outside an operation stops the volume's writes, as
 * j3_write_room() does, and the block is not tracked: nothing is sealed
 * any more.  Without the gate the transaction is committed in place
 * first, as before the gate.  A stopped volume tracks nothing more.  The
 * caller holds the mount lock.
 */
static void
j3_freed_add(
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	struct ufs_j3 *j3;
	unsigned slot;
	int known;
	int error;

	/* Adds the block to the set under the journal lock. */
	j3 = &ms->j3;
	mutex_lock(&j3->lock);

	/*
	 * Only the running transaction's ordered runs give a freed block up.
	 * A closed transaction's runs keep it until that transaction is sealed.
	 */
	ufs_ordered_settle(j3->ordered, j3->ordered_count,
			   fragment << ms->super.fsbtodb, ms->super.bsize / UFS_SECTOR_SIZE);

	/* A journal out of service tracks nothing. */
	if (!j3->active || j3->freed == NULL) {
		mutex_unlock(&j3->lock);
		return;
	}

	/* A block already in the set takes no more room. */
	known = j3_freed_test(j3->freed, j3->freed_max, fragment);
	if (known) {
		mutex_unlock(&j3->lock);
		return;
	}

	/* Charges the entry; past the physical room the volume stops. */
	if (j3->gate) {
		error = j3_charge(j3, 0, 0, 1, 0, 0);
		if (error == EAGAIN) {
			if (j3_writable(ms) && j3->mountp != NULL) {
				j3->stats.physical_refused++;
				stop_writing(j3->mountp, "a j3 transaction had no room left for a freed block", EIO);
			} else {
				j3->stats.fallback_refused++;
			}
			mutex_unlock(&j3->lock);
			return;
		}
	}

	/* Without the gate, makes room by a commit in place. */
	error = 0;
	if (!j3->gate && j3->freed_count >= j3->freed_max / 2U)
		error = EAGAIN;
	while (error == EAGAIN) {
		/* Nothing is sealed after a stop: the block is not tracked. */
		if (!j3_writable(ms)) {
			j3->stats.fallback_refused++;
			mutex_unlock(&j3->lock);
			return;
		}

		/* Commits in place; a commit that failed leaves the block untracked, as before. */
		j3->stats.fallback_commit_outside++;
		error = j3_commit_now(ms, ms->j3.mountp);
		if (error != 0) {
			mutex_unlock(&j3->lock);
			return;
		}

		/* Looks again in the next transaction. */
		error = 0;
		if (j3->freed_count >= j3->freed_max / 2U)
			error = EAGAIN;
	}

	/* Finds the first empty slot of the block's probe and stores the block plus one. */
	slot = j3_hash(fragment, j3->freed_max);
	while (j3->freed[slot] != 0)
		slot = (slot + 1U) & (j3->freed_max - 1U);
	j3->freed[slot] = fragment + 1U;
	j3->freed_count++;
	if (fragment / ms->super.fpg < j3->pending_groups)
		j3->pending[fragment / ms->super.fpg]++;

	mutex_unlock(&j3->lock);
}

/*
 * Reports how many blocks of a cylinder group the running and the closed
 * transaction freed, which the allocators hold back until the commit that
 * freed them is durable: zero when the journal is out of service.
 */
static uint32_t
j3_pending_in_group(
	struct ufs_mount_state *ms,
	uint32_t cg)
{
	struct ufs_j3 *j3;
	uint32_t count;

	j3 = &ms->j3;
	count = 0;
	mutex_lock(&j3->lock);
	if (j3->active && j3->pending != NULL && cg < j3->pending_groups)
		count = j3->pending[cg] + j3->closed_pending[cg];
	mutex_unlock(&j3->lock);

	/* Reports the count. */
	return count;
}

/*
 * Asks whether the running or the closed transaction freed a block (its
 * first fragment), which no allocation may take before the commit that
 * freed it is durable: a crash would replay the free undone and leave the
 * block its old owner's, with the new owner's content in it.
 */
static int
j3_block_pending(
	struct ufs_mount_state *ms,
	uint64_t fragment)
{
	struct ufs_j3 *j3;
	int pending;

	j3 = &ms->j3;
	pending = 0;
	mutex_lock(&j3->lock);
	if (j3->active && j3->freed != NULL) {
		if (j3->freed_count != 0)
			pending = j3_freed_test(j3->freed, j3->freed_max, fragment);
		if (!pending && j3->closed_freed_count != 0)
			pending = j3_freed_test(j3->closed_freed, j3->freed_max, fragment);
		if (pending)
			j3->stats.pending_skips++;
	}
	mutex_unlock(&j3->lock);

	/* Reports whether the block is held back. */
	return pending;
}

/*
 * Asks whether every free block of the group the mount state holds (cg)
 * is held back as freed by a commit not yet durable, so that an
 * allocator passes the group over without walking its map.  The caller
 * holds the mount lock.
 */
static int
j3_group_held_back(
	struct ufs_mount_state *ms,
	uint32_t cg)
{
	uint32_t pending;
	uint32_t free_blocks;

	/* Nothing held back in the group: it is walked. */
	pending = j3_pending_in_group(ms, cg);
	if (pending == 0)
		return 0;

	/* Every free block held back: the group is passed over. */
	free_blocks = ufs_get32(ms->cg, UFS_CG_NBFREE, ms->super.swapped);
	if (free_blocks > pending)
		return 0;
	mutex_lock(&ms->j3.lock);
	ms->j3.stats.pending_group_skips++;
	mutex_unlock(&ms->j3.lock);
	return 1;
}

/* Asks whether content sectors fall in a block freed by the transaction. */
static int
j3_content_freed(
	const struct ufs_mount_state *ms,
	uint64_t lba,
	uint32_t count)
{
	uint64_t fragment;
	uint64_t last;
	uint64_t block;
	int freed;

	/* Visits each block the sectors touch, from the block of the first. */
	fragment = lba >> ms->super.fsbtodb;
	last = (lba + count - 1U) >> ms->super.fsbtodb;
	for (block = fragment - fragment % ms->super.frag;
	     block <= last;
	     block += ms->super.frag) {
		/* Content in a block the running transaction freed waits for its commit. */
		freed = 0;
		if (ms->j3.freed_count != 0)
			freed = j3_freed_test(ms->j3.freed, ms->j3.freed_max, block);
		if (freed)
			return 1;

		/*
		 * So does content in a block the closed transaction freed, until
		 * that commit is durable (ws073-p051).
		 */
		if (ms->j3.closed_freed_count != 0)
			freed = j3_freed_test(ms->j3.closed_freed, ms->j3.freed_max, block);
		if (freed)
			return 1;
	}

	/* No block of the range was freed. */
	return 0;
}

/*
 * Makes room in the running transaction's table of ordered runs for slots
 * more runs, and takes the zeroes a seal writes when the runs are page
 * runs.  The caller holds the journal lock; the table moves, so nothing
 * may keep a pointer into it across the call.
 */
static int
j3_ordered_reserve(
	struct ufs_j3 *j3,
	unsigned slots,
	int pages)
{
	struct ufs_ordered *table;
	unsigned max;

	/*
	 * A page run's pages may need zeroes at the seal; the record of the
	 * zeroes in flight is optional, a seal without it writing one piece
	 * at a time.
	 */
	if (pages && j3->ordered_zero == NULL) {
		j3->ordered_zero = kern_calloc(1, J3_ORDERED_ZERO_BYTES);
		if (j3->ordered_zero == NULL)
			return ENOMEM;
	}
	if (pages && j3->ordered_zero_batch == NULL)
		j3->ordered_zero_batch = kern_calloc(1, sizeof(*j3->ordered_zero_batch));

	/* A table with room left is kept as it is. */
	if (j3->ordered_count + slots <= j3->ordered_max)
		return 0;

	/* Doubles the table until the runs fit, up to the most it may hold. */
	max = j3->ordered_max * 2U;
	if (max < J3_ORDERED_INITIAL)
		max = J3_ORDERED_INITIAL;
	while (max < j3->ordered_count + slots && max <= J3_ORDERED_MAX)
		max *= 2U;
	if (max > J3_ORDERED_MAX)
		return ENOMEM;

	/* Takes the larger table. */
	table = kern_malloc(sizeof(*table) * max);
	if (table == NULL)
		return ENOMEM;

	/* Moves the runs over and gives the old table back. */
	if (j3->ordered_count != 0)
		kern_memcpy(table, j3->ordered, sizeof(*table) * j3->ordered_count);
	kern_free(j3->ordered);
	j3->ordered = table;
	j3->ordered_max = max;

	/* Succeeded: the table has room for the runs. */
	return 0;
}

/*
 * Adds a cache run to the running transaction: new blocks whose contents
 * went to the buffer cache.  A run that does not fit marks the transaction,
 * whose seal then writes every ordinary dirty line of the disk.  The caller
 * holds the mount lock, as the allocation that took the blocks does.
 */
static void
j3_ordered_add_cached(
	struct ufs_mount_state *ms,
	uint64_t sector,
	uint64_t count)
{
	struct ufs_j3 *j3;
	int error;

	/* Adds the run under the journal lock, while the journal is in service. */
	j3 = &ms->j3;
	mutex_lock(&j3->lock);
	if (j3->active) {
		/* Makes room for the run, then adds it. */
		error = j3_ordered_reserve(j3, 1, 0);
		if (error == 0 &&
		    ufs_ordered_add_cached(j3->ordered, &j3->ordered_count, j3->ordered_max, sector, count) != 0)
			error = ENOMEM;

		/* A run that could not be added is covered by a write of the whole cache. */
		if (error != 0)
			j3->ordered_overflow = 1;
	}
	mutex_unlock(&j3->lock);
}

/*
 * Orders the blocks a run of an allocation just took, before the run's
 * pointers are journaled: a cache run when the run's content went to the
 * buffer cache; else a page run, whose bytes the page cache writes later
 * and whose pages a seal zeroes beneath the journal if no data reached
 * them.  No block of the run lies among the blocks a commit not yet
 * durable freed (the allocators hold those back), so the zeroes never
 * reach an old owner's block a crash could give back.  The caller holds
 * the mount lock and has reserved the page run's slot
 * (j3_ordered_reserve).
 */
static int
j3_ordered_new_run(
	struct inode *inode,
	struct ufs_mount_state *ms,
	uint64_t logical,
	uint64_t first,
	size_t bytes,
	int cached)
{
	struct ufs_j3 *j3;
	uint64_t sector;
	int added;

	/* The run's sectors. */
	j3 = &ms->j3;
	sector = first << ms->super.fsbtodb;

	/* A run whose content went to the buffer cache is a cache run. */
	if (cached) {
		j3_ordered_add_cached(ms, sector, bytes / UFS_SECTOR_SIZE);
		return 0;
	}

	/*
	 * Adds the page run in the slot the caller reserved, or in one made
	 * now when a commit in between swapped the tables.
	 */
	mutex_lock(&j3->lock);
	added = -1;
	if (j3_ordered_reserve(j3, 1, 1) == 0)
		added = ufs_ordered_add_pages(j3->ordered, &j3->ordered_count, j3->ordered_max,
		    (uint64_t)inode->i_ino, info(inode)->generation, logical * ms->super.bsize,
		    sector, (unsigned)(bytes / KERN_PAGE_SIZE));
	if (added == 0)
		__atomic_store_n(&j3->ordered_pages, 1, __ATOMIC_RELEASE);
	mutex_unlock(&j3->lock);
	if (added != 0)
		return ENOMEM;

	/*
	 * Orders the mark before the block's address, which the caller stores
	 * next.  A store that follows the store-release above, or the unlock,
	 * may otherwise be seen first.  ufs_ordered_pages_marked() pairs with it.
	 */
	__atomic_thread_fence(__ATOMIC_RELEASE);

	/* Succeeded: the run is ordered before its commit. */
	return 0;
}

/*
 * Waits, with the journal lock yielded meanwhile, until no zeroes are
 * being written over an ordered run a range of sectors touches.  The
 * caller holds the journal lock.
 */
static void
j3_ordered_wait_zeroing(
	struct ufs_j3 *j3,
	uint64_t sector,
	uint64_t count)
{
	uint64_t sequence;
	int busy;

	/* Sleeps until the zeroing that touches the range ends. */
	for (;;) {
		busy = ufs_ordered_zeroing(j3->ordered, j3->ordered_count, sector, count);
		if (!busy)
			busy = ufs_ordered_zeroing(j3->closed_ordered, j3->closed_ordered_count, sector, count);
		if (!busy)
			return;

		sequence = waitq_sequence(&j3->ordered_idle);
		(void)mutex_wait(&j3->lock, &j3->ordered_idle, sequence, 0, 0);
	}
}

/* The pages of a range the runs of either transaction have no bytes for yet; under the journal lock. */
static uint32_t
j3_ordered_unwritten_map(
	const struct ufs_j3 *j3,
	uint64_t sector,
	uint64_t sectors)
{
	uint32_t map;

	/* The running transaction's runs, then the closed one's. */
	map = 0;
	(void)ufs_ordered_unwritten_map(j3->ordered, j3->ordered_count, sector, sectors, &map);
	(void)ufs_ordered_unwritten_map(j3->closed_ordered, j3->closed_ordered_count, sector, sectors, &map);

	/* Succeeded: bit n is the range's n-th page. */
	return map;
}

/*
 * Reports whether a page run may be in either table, to a reader that has
 * already loaded the address of the block it asks about.
 *
 * A reader of a page of a mapping need not hold the lock the address was
 * stored under, so the load of the address is ordered before the load of the
 * mark here; an acquire load of the mark alone orders only what follows it.
 */
static int
ufs_ordered_pages_marked(
	const struct ufs_j3 *j3)
{
	int marked;

	/* An address that is seen comes with the mark that was set before it. */
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	marked = __atomic_load_n(&j3->ordered_pages, __ATOMIC_ACQUIRE);

	/* Reports the mark. */
	return marked;
}

/*
 * The pages of a block no write has reached yet, bit n the block's n-th page;
 * none when no page run is waited for.
 */
static uint32_t
ufs_unwritten_map(
	struct ufs_mount_state *ms,
	uint64_t sector,
	uint64_t sectors)
{
	struct ufs_j3 *j3;
	uint32_t map;
	int marked;

	/* A block that does not begin on a page is a tail of fragments, which no page run holds. */
	if (sector % UFS_ORDERED_PAGE_SECTORS != 0)
		return 0;

	/* Asks the tables only while a page run may be in them. */
	j3 = &ms->j3;
	marked = ufs_ordered_pages_marked(j3);
	if (!marked)
		return 0;
	mutex_lock(&j3->lock);
	map = j3_ordered_unwritten_map(j3, sector, sectors);
	mutex_unlock(&j3->lock);

	/* Succeeded. */
	return map;
}

/*
 * Finds the first pages of a range no write has reached yet, as
 * ufs_ordered_unwritten_stretch() reports them.
 */
static void
ufs_unwritten_find(
	struct ufs_mount_state *ms,
	uint64_t sector,
	uint64_t sectors,
	uint64_t *skip,
	uint64_t *length)
{
	struct ufs_j3 *j3;
	int marked;

	/* Starts with the whole range skipped. */
	*skip = sectors;
	*length = 0;

	/* Asks the tables only while a page run may be in them. */
	j3 = &ms->j3;
	marked = ufs_ordered_pages_marked(j3);
	if (!marked)
		return;
	mutex_lock(&j3->lock);
	ufs_ordered_unwritten_stretch(j3->ordered, j3->ordered_count, sector, sectors, skip, length);
	ufs_ordered_unwritten_stretch(j3->closed_ordered, j3->closed_ordered_count, sector, sectors, skip, length);
	mutex_unlock(&j3->lock);
}

/*
 * Counts a seal that found a line in use where the zeroes of new blocks were
 * to go, which the blocks of a page run no data reached should not have, and
 * says so once.
 */
static void
j3_ordered_line_busy(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	uint64_t times;

	/* Counts the busy line and logs the first occurrence. */
	times = __atomic_add_fetch(&j3->seal_zero_busy, 1U, __ATOMIC_RELAXED);
	if (times == 1U) {
		kern_logf("ufs: %s: zeroes could not be written over new blocks whose cache lines are in use\n",
			  mountp->m_disk->d_name);
	}
}

/* Settles the pages of both transactions' runs a range of sectors touches; under the journal lock. */
static void
j3_ordered_settle_all(
	struct ufs_j3 *j3,
	uint64_t sector,
	uint64_t count)
{
	/* The running transaction's runs, then the closed one's. */
	ufs_ordered_settle(j3->ordered, j3->ordered_count, sector, count);
	ufs_ordered_settle(j3->closed_ordered, j3->closed_ordered_count, sector, count);
}

/*
 * Notes the page cache's write-back of a mapped run over ordered runs: a
 * run that goes through the file's write leaves the pages to that write,
 * which settles them as its bytes enter the buffer cache (j3_write); a run
 * the page cache writes itself waits out
 * zeroes being written there, marks the pages that still need their bytes
 * as being written, and asks the page cache to report the write's end
 * (INODE_DATA_ORDERED).  The caller holds the journal lock and the file's
 * I/O lock.
 */
static void
j3_ordered_writeback_begin(
	struct ufs_j3 *j3,
	uint64_t sector,
	uint64_t count,
	struct inode_data_extent *extent)
{
	unsigned marked;

	/* A transaction without ordered runs has nothing to note. */
	if (j3->ordered_count == 0 && j3->closed_ordered_count == 0)
		return;

	/*
	 * Bytes that go through the file's write settle the pages when they
	 * reach the buffer cache (j3_write); until then the pages still need
	 * their bytes, so that a seal before it writes zeroes there.
	 */
	if ((extent->flags & (INODE_DATA_SHARED_LINE | INODE_DATA_THROUGH_FILE)) != 0)
		return;

	/* Marks the pages that still need their bytes, once no zeroes are being written over them. */
	j3_ordered_wait_zeroing(j3, sector, count);
	marked = ufs_ordered_write_begin(j3->ordered, j3->ordered_count, sector, count);
	marked += ufs_ordered_write_begin(j3->closed_ordered, j3->closed_ordered_count, sector, count);

	/* Asks for the end of the write when it carries pages a seal waits for. */
	if (marked != 0)
		extent->flags |= INODE_DATA_ORDERED;
}

/*
 * Writes back, ahead of a commit's close, the pages of the running
 * transaction's page runs that still need their bytes, so that the seal
 * finds the data there and writes no zeroes.  The files are looked up
 * among the cached inodes by number and generation; a file no longer
 * cached has no pages to write.  With try_lock a file whose I/O lock is
 * taken is left to the seal's zeroes, for a sync that may hold another
 * file's I/O lock.  The caller holds no lock of the volume.
 */
static void
j3_ordered_write(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	int try_lock)
{
	struct ufs_j3_ordered_file *files;
	const struct ufs_ordered *run;
	struct ufs_j3 *j3;
	struct inode *inode;
	unsigned count;
	unsigned first;
	unsigned pages;
	unsigned n;
	unsigned f;
	int pending;
	int truncating;
	int gated;
	int error;

	/* Counts the page runs that still need bytes. */
	j3 = &ms->j3;
	files = NULL;
	count = 0;
	mutex_lock(&j3->lock);
	if (!j3->active) {
		mutex_unlock(&j3->lock);
		return;
	}
	for (n = 0; n < j3->ordered_count; n++) {
		if (ufs_ordered_unsettled(&j3->ordered[n], 0, &first, &pages))
			count++;
	}

	/* Copies their files' ranges, one range for runs that follow one another in a file. */
	if (count != 0)
		files = kern_malloc(sizeof(*files) * count);
	count = 0;
	for (n = 0; files != NULL && n < j3->ordered_count; n++) {
		run = &j3->ordered[n];
		pending = ufs_ordered_unsettled(run, 0, &first, &pages);
		if (!pending)
			continue;
		if (count != 0 &&
		    files[count - 1U].ino == run->ino &&
		    files[count - 1U].generation == run->generation &&
		    files[count - 1U].end == run->offset) {
			files[count - 1U].end = run->offset + (uint64_t)run->pages * KERN_PAGE_SIZE;
			continue;
		}
		files[count].ino = run->ino;
		files[count].generation = run->generation;
		files[count].offset = run->offset;
		files[count].end = run->offset + (uint64_t)run->pages * KERN_PAGE_SIZE;
		count++;
	}
	mutex_unlock(&j3->lock);

	/*
	 * Writes each range back through the page cache; a failure leaves it
	 * to the seal.  Without try_lock, a file whose I/O lock is taken is
	 * waited for, unless a truncate frees its blocks step by step or the
	 * lock's holder waits at the gate: either may wait for memory or room
	 * for long, and the file's pages are left to the seal's zeroes.
	 */
	for (f = 0; f < count; f++) {
		if (inode_get(mountp, (ino_t)files[f].ino, &inode) != 0)
			continue;
		if (info(inode)->generation == files[f].generation) {
			error = vm_object_write_inode_range(inode, (off_t)files[f].offset,
			    (size_t)(files[f].end - files[f].offset), 1);
			truncating = __atomic_load_n(&info(inode)->trunc_active, __ATOMIC_ACQUIRE);
			gated = __atomic_load_n(&info(inode)->gate_waiting, __ATOMIC_ACQUIRE);
			if (error == EBUSY && !try_lock && (truncating || gated != 0)) {
				mutex_lock(&j3->lock);
				j3->stats.ordered_busy_skip++;
				mutex_unlock(&j3->lock);
			} else if (error == EBUSY && !try_lock) {
				(void)vm_object_write_inode_range(inode, (off_t)files[f].offset,
				    (size_t)(files[f].end - files[f].offset), 0);
			}
		}
		inode_release(inode);
	}

	kern_free(files);
}

/*
 * Finishes every write of zeroes a seal has in flight, with no lock held,
 * keeping the first error any reported.
 */
static void
j3_zero_batch_finish(
	struct ufs_j3_zero_batch *batch)
{
	unsigned n;
	int error;

	/* Waits for each write in the order it was started. */
	for (n = 0; n < batch->started; n++) {
		error = disk_transfer_finish(&batch->transfer[n], NULL);
		if (error != 0 && batch->error == 0)
			batch->error = error;
	}
	batch->started = 0;
}

/*
 * Ends the stretches a seal's zeroes cover once every write is finished:
 * settles their pages and counts them by the closed transaction's closer
 * when no write failed, lets their runs go and wakes the writers that wait
 * for them.  Called with the journal lock, which is let go while the
 * writes are waited for.
 */
static void
j3_zero_batch_end(
	struct ufs_j3 *j3,
	struct ufs_j3_zero_batch *batch)
{
	struct ufs_j3_zero_stretch *stretch;
	struct ufs_ordered *run;
	uint64_t *counter;
	unsigned n;

	/* Finishes the writes with the lock let go; the stretches' runs stay held meanwhile. */
	mutex_unlock(&j3->lock);
	j3_zero_batch_finish(batch);
	mutex_lock(&j3->lock);

	/* The counter of the closer the zeroes are counted by. */
	switch (j3->closed_kind) {
	case J3_CLOSE_INTERVAL:
		counter = &j3->stats.seal_zero_interval;
		break;
	case J3_CLOSE_ROOM:
		counter = &j3->stats.seal_zero_room;
		break;
	case J3_CLOSE_SEALED:
		counter = &j3->stats.seal_zero_sealed;
		break;
	default:
		counter = &j3->stats.seal_zero_other;
		break;
	}

	/* Settles the stretches whose zeroes are on the disk, and lets every run go. */
	for (n = 0; n < batch->stretches; n++) {
		stretch = &batch->stretch[n];
		run = &j3->closed_ordered[stretch->run];
		if (batch->error == 0) {
			ufs_ordered_settle(run, 1, stretch->sector, stretch->sectors);
			j3->stats.seal_zero_pages += stretch->pages;
			*counter += stretch->pages;
		}
		run->zeroing = 0;
	}
	batch->stretches = 0;
	waitq_wake_all(&j3->ordered_idle);
}

/*
 * Starts the writes of zeroes beneath the buffer cache over a stretch of
 * pages of a page run no data reached, after the cache's lines there (a
 * former owner's, if any) are written and dropped, a piece at a time with
 * up to J3_ORDERED_ZERO_INFLIGHT pieces in flight; a piece the disk cannot
 * take as a request of its own is written at once.  A line a journal pins
 * carries its bytes in the commit, and is left so.  No lock is held.
 */
static int
j3_zero_batch_start(
	struct mount *mountp,
	struct ufs_j3 *j3,
	struct ufs_j3_zero_batch *batch,
	uint64_t sector,
	uint32_t count)
{
	struct backing_mutation_guard guard;
	struct disk *disk;
	uint64_t block;
	uint32_t blocks;
	uint32_t per_block;
	uint32_t done;
	uint32_t amount;
	int pinned;
	int error;

	/* Brings the cache's lines over the pages in line with the disk, and drops them. */
	disk = mountp->m_disk;
	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	error = buf_direct_drop(disk, block, blocks, &pinned);
	if (error == EBUSY && pinned) {
		j3_ordered_line_busy(mountp, j3);
		return 0;
	}

	/* A device that could not take a line leaves the pages to another try of the commit. */
	if (error != 0)
		return error;

	/* Starts the zeroes a piece at a time. */
	per_block = disk->d_block_size / UFS_SECTOR_SIZE;
	for (done = 0; done < count; done += amount) {
		amount = count - done;
		if (amount > J3_ORDERED_ZERO_BYTES / UFS_SECTOR_SIZE)
			amount = J3_ORDERED_ZERO_BYTES / UFS_SECTOR_SIZE;
		io_stats_record(IO_UFS_WRITE, (uint64_t)amount * UFS_SECTOR_SIZE);

		/* Finishes the pieces in flight when no more may be started. */
		if (batch->started == J3_ORDERED_ZERO_INFLIGHT)
			j3_zero_batch_finish(batch);
		if (batch->error != 0)
			return batch->error;

		/*
		 * A piece of whole disk blocks goes as a request of its own,
		 * started as the filesystem's write.  The transfer's guard takes
		 * that over as it is made, and is held until the transfer is
		 * finished, so this one ends once the piece is started.
		 */
		error = EINVAL;
		if (per_block != 0 &&
		    (sector + done) % per_block == 0 &&
		    amount % per_block == 0) {
			error = backing_mutation_begin_disk_filesystem(disk, (sector + done) / per_block,
			    amount / per_block, &guard);
			if (error == 0) {
				error = disk_transfer_data_start(&batch->transfer[batch->started], disk, BIO_WRITE,
				    (sector + done) / per_block, amount / per_block, j3->ordered_zero, NULL, NULL);
				backing_mutation_end(&guard);
			}
		}
		if (error == 0) {
			batch->started++;
			continue;
		}

		/* Any other piece is written and waited for at once. */
		error = ufs_write_beneath(disk, sector + done, amount, j3->ordered_zero);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stretch's zeroes are written or on their way. */
	return 0;
}

/*
 * Brings the closed transaction's ordered runs to the disk before its seal:
 * writes zeroes over the pages no data reached, once no write of the page
 * cache is in flight over their run, then writes the buffer cache's dirty
 * lines over every run (the cache runs, and the pages whose bytes went
 * through the file's write).  A transaction a cache run could not be added
 * to has every ordinary dirty line of the disk written.  Runs with the
 * journal lock taken only between the writes; the closed side is the
 * finisher's while closing is set, so the runs hold still.
 *
 * The zeroes of many stretches are in flight at once.  The runs they cover
 * are held (zeroing) until every write in flight is finished, so that no
 * write of the page cache starts over them meanwhile; a run whose pages
 * the page cache is writing is waited for only once no run is held, since
 * the thread writing it may wait for a held one.  Without the record of
 * the writes in flight, each stretch is written and waited for in turn.
 */
static int
j3_ordered_seal_prepare(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	struct ufs_j3_zero_batch *batch;
	struct ufs_j3_zero_stretch *stretch;
	struct ufs_ordered *run;
	struct ufs_j3 *j3;
	uint64_t sequence;
	uint64_t sector;
	uint64_t sectors;
	uint64_t *counter;
	uint64_t start;
	unsigned first;
	unsigned pages;
	unsigned page;
	unsigned n;
	int overflow;
	int pending;
	int error;

	/* Visits every run of the closed transaction. */
	j3 = &ms->j3;
	error = 0;
	start = clock_ticks();
	mutex_lock(&j3->lock);
	batch = j3->ordered_zero_batch;

	/*
	 * The last seal of a volume that goes away writes one piece at a time,
	 * so that a failing disk ends it with its first request.
	 */
	if (mountp->m_unmount_last == UNMOUNT_LAST_JOURNAL)
		batch = NULL;
	if (batch != NULL) {
		batch->started = 0;
		batch->error = 0;
		batch->stretches = 0;
	}
	for (n = 0; n < j3->closed_ordered_count && error == 0; n++) {
		run = &j3->closed_ordered[n];

		/* Zeroes each stretch of pages no data reached, once no write is in flight over the run. */
		page = 0;
		for (;;) {
			/* A write in flight over the run is waited out once no run is held. */
			if (ufs_ordered_writing(run)) {
				if (batch != NULL && batch->stretches != 0) {
					j3_zero_batch_end(j3, batch);
					error = batch->error;
					if (error != 0)
						break;
					continue;
				}
				sequence = waitq_sequence(&j3->ordered_idle);
				(void)mutex_wait(&j3->lock, &j3->ordered_idle, sequence, 0, 0);
				continue;
			}

			/* Finds the next stretch that needs its bytes. */
			pending = ufs_ordered_unsettled(run, page, &first, &pages);
			if (!pending)
				break;
			sector = run->sector + (uint64_t)first * UFS_ORDERED_PAGE_SECTORS;
			sectors = (uint64_t)pages * UFS_ORDERED_PAGE_SECTORS;

			/* Without the record, writes the zeroes and waits for them, holding off writers of the run meanwhile. */
			if (batch == NULL) {
				run->zeroing = 1;
				mutex_unlock(&j3->lock);
				error = j3_ordered_zero(mountp, j3, sector, (uint32_t)sectors);
				mutex_lock(&j3->lock);
				if (error == 0) {
					ufs_ordered_settle(run, 1, sector, sectors);
					j3->stats.seal_zero_pages += pages;
					counter = &j3->stats.seal_zero_other;
					if (j3->closed_kind == J3_CLOSE_INTERVAL)
						counter = &j3->stats.seal_zero_interval;
					else if (j3->closed_kind == J3_CLOSE_ROOM)
						counter = &j3->stats.seal_zero_room;
					else if (j3->closed_kind == J3_CLOSE_SEALED)
						counter = &j3->stats.seal_zero_sealed;
					*counter += pages;
				}
				run->zeroing = 0;
				waitq_wake_all(&j3->ordered_idle);
				if (error != 0)
					break;
				page = first + pages;
				continue;
			}

			/* A full record ends the stretches in flight first. */
			if (batch->stretches == J3_ORDERED_ZERO_STRETCHES) {
				j3_zero_batch_end(j3, batch);
				error = batch->error;
				if (error != 0)
					break;
				continue;
			}

			/* Holds the run and records the stretch, then starts its zeroes with the lock let go. */
			run->zeroing = 1;
			stretch = &batch->stretch[batch->stretches++];
			stretch->run = n;
			stretch->pages = pages;
			stretch->sector = sector;
			stretch->sectors = sectors;
			mutex_unlock(&j3->lock);
			error = j3_zero_batch_start(mountp, j3, batch, sector, (uint32_t)sectors);
			mutex_lock(&j3->lock);
			if (error != 0) {
				if (batch->error == 0)
					batch->error = error;
				break;
			}
			page = first + pages;
		}
	}

	/* Ends the stretches still in flight, whatever happened. */
	if (batch != NULL && (batch->stretches != 0 || batch->started != 0)) {
		j3_zero_batch_end(j3, batch);
		if (error == 0)
			error = batch->error;
	}
	j3->stats.seal_zero_time_total += kern_ticks_to_us(clock_ticks() - start);

	/* Writes the buffer cache's dirty lines over each run. */
	for (n = 0; n < j3->closed_ordered_count && error == 0; n++) {
		run = &j3->closed_ordered[n];
		sector = run->sector;
		sectors = run->sectors;
		mutex_unlock(&j3->lock);
		error = j3_ordered_flush_run(mountp, sector, sectors);
		mutex_lock(&j3->lock);
	}
	overflow = j3->closed_ordered_overflow;
	mutex_unlock(&j3->lock);

	/* A transaction that lost track of a cache run writes every ordinary dirty line. */
	if (error == 0 && overflow)
		error = buf_write_unjournaled(mountp->m_disk);

	/* Reports why the data could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: every ordered run is on the disk. */
	return 0;
}

/*
 * Writes zeroes beneath the buffer cache over pages of a page run no data
 * reached, after the cache's lines there (a former owner's, if any) are
 * written and dropped.  A line a journal pins carries its bytes in the
 * commit, and is left so.
 */
static int
j3_ordered_zero(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint64_t sector,
	uint32_t count)
{
	uint64_t block;
	uint32_t blocks;
	uint32_t done;
	uint32_t amount;
	int pinned;
	int error;

	/* Brings the cache's lines over the pages in line with the disk, and drops them. */
	ufs_sector_blocks(mountp->m_disk, sector, count, &block, &blocks);
	error = buf_direct_drop(mountp->m_disk, block, blocks, &pinned);
	if (error == EBUSY && pinned) {
		j3_ordered_line_busy(mountp, j3);
		return 0;
	}

	/* A device that could not take a line leaves the pages to another try of the commit. */
	if (error != 0)
		return error;

	/* Writes the zeroes a piece at a time, each piece completed before the next. */
	for (done = 0; done < count; done += amount) {
		amount = count - done;
		if (amount > J3_ORDERED_ZERO_BYTES / UFS_SECTOR_SIZE)
			amount = J3_ORDERED_ZERO_BYTES / UFS_SECTOR_SIZE;
		io_stats_record(IO_UFS_WRITE, (uint64_t)amount * UFS_SECTOR_SIZE);
		error = ufs_write_beneath(mountp->m_disk, sector + done, amount, j3->ordered_zero);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pages read as zeroes on the disk. */
	return 0;
}

/* Writes the buffer cache's dirty lines over an ordered run, a bounded piece at a time. */
static int
j3_ordered_flush_run(
	struct mount *mountp,
	uint64_t sector,
	uint64_t count)
{
	uint64_t done;
	uint32_t amount;
	int error;

	/* Writes each piece's dirty lines. */
	for (done = 0; done < count; done += amount) {
		amount = (uint32_t)(count - done);
		if (count - done > J3_ORDERED_FLUSH_SECTORS)
			amount = J3_ORDERED_FLUSH_SECTORS;

		/* Writes the run's unjournaled blocks too from a line the journal pins. */
		error = ufs_buf_writeback_cached(mountp->m_disk, sector + done, amount);
		if (error != 0)
			return error;
	}

	/* Succeeded: the run's lines are on the disk. */
	return 0;
}

/*
 * Gives back the tables of ordered runs and the zeroes, once no write of
 * the page cache is in flight over a run, as the journal goes out of
 * service.  The caller holds the journal lock.
 */
static void
j3_ordered_release(
	struct ufs_j3 *j3)
{
	uint64_t sequence;
	unsigned n;
	int busy;

	/* Waits out the writes in flight over a run of either table. */
	for (;;) {
		busy = 0;
		for (n = 0; n < j3->ordered_count && !busy; n++)
			busy = ufs_ordered_writing(&j3->ordered[n]);
		for (n = 0; n < j3->closed_ordered_count && !busy; n++)
			busy = ufs_ordered_writing(&j3->closed_ordered[n]);
		if (!busy)
			break;
		sequence = waitq_sequence(&j3->ordered_idle);
		(void)mutex_wait(&j3->lock, &j3->ordered_idle, sequence, 0, 0);
	}

	/* Gives the memory back and empties both tables. */
	kern_free(j3->ordered);
	kern_free(j3->closed_ordered);
	kern_free(j3->ordered_zero);
	kern_free(j3->ordered_zero_batch);
	j3->ordered = NULL;
	j3->closed_ordered = NULL;
	j3->ordered_zero = NULL;
	j3->ordered_zero_batch = NULL;
	j3->ordered_count = 0;
	j3->ordered_max = 0;
	j3->closed_ordered_count = 0;
	j3->closed_ordered_max = 0;
	j3->ordered_overflow = 0;
	j3->closed_ordered_overflow = 0;
	__atomic_store_n(&j3->ordered_pages, 0, __ATOMIC_RELEASE);
}

/* Asks whether the running transaction has room for a write of count sectors at lba. */
static int
j3_room(
	const struct ufs_j3 *j3,
	uint64_t lba,
	uint32_t count,
	int hold)
{
	int present;

	/*
	 * A range the transaction already holds takes no more of it: the write
	 * only changes the pinned sectors.  The undoing of a change that
	 * failed rewrites such ranges, and so needs no commit, which memory
	 * may be too short for.
	 */
	present = j3_range_present(j3, lba, count, (uint32_t)hold);
	if (present)
		return 1;

	/* The descriptor lists no more ranges. */
	if (j3->range_count >= j3->geometry.ranges_max)
		return 0;

	/* The slot's payload holds no more sectors; a held range is only pinned. */
	if (!hold && j3->logged_sectors + count > j3->geometry.payload_max)
		return 0;

	/* There is room. */
	return 1;
}

/* Asks whether a commit is still to be done: a transaction that runs, or a seal that failed. */
static int
j3_commit_pending(
	const struct ufs_j3 *j3)
{
	/* A commit whose sealing failed waits to be sealed again. */
	if (j3->closed_descriptor != NULL)
		return 1;

	/* A running transaction with ranges waits for its commit. */
	if (j3->range_count != 0)
		return 1;

	/* Nothing is to be committed. */
	return 0;
}

/*
 * Makes room in the running transaction for a write of count sectors at
 * lba and charges it (j3_charge): a range the transaction holds takes no
 * more.  A write that would take the transaction past its physical room
 * is refused and stops the volume's writes (EIO): the transaction is
 * never committed in the middle of the operations in flight, and the
 * budgets and the spare room are meant to leave no such write.  An empty
 * transaction takes the write however large it is; a stopped volume
 * refuses it (EROFS), since nothing is sealed after a stop.  Without the
 * gate (the mount's and the unmount's steps, no operation in flight) the
 * transaction is committed in place whenever it has no room, as it was
 * before the gate.  The journal lock is held, and the mount lock when the volume may
 * be changing.
 */
static int
j3_write_room(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	int hold,
	int content)
{
	struct ufs_j3 *j3;
	uint32_t sectors;
	int present;
	int room;
	int pending;
	int error;

	/* Without the gate: commits in place while there is no room, unless the volume stopped. */
	j3 = &ms->j3;
	if (!j3->gate) {
		error = 0;
		room = j3_room(j3, lba, count, hold);
		pending = j3_commit_pending(j3);
		while (!room && pending && error == 0) {
			if (!j3_writable(ms)) {
				j3->stats.fallback_refused++;
				return EROFS;
			}
			error = j3_commit_now(ms, mountp);
			room = j3_room(j3, lba, count, hold);
			pending = j3_commit_pending(j3);
		}

		/* Reports why the transaction could not make room. */
		if (error != 0)
			return error;

		/* Succeeded: the transaction has room for the write. */
		return 0;
	}

	/* A range the transaction already holds takes no more of it. */
	present = j3_range_present(j3, lba, count, (uint32_t)hold);
	if (present)
		return 0;

	/* Charges a new range, and its sectors unless it is only held. */
	sectors = count;
	if (hold)
		sectors = 0;
	error = j3_charge(j3, sectors, 1, 0, content, 0);
	if (error == EAGAIN) {
		/* Nothing is sealed after a stop, so no room is made. */
		if (!j3_writable(ms)) {
			j3->stats.fallback_refused++;
			return EROFS;
		}

		/* An empty transaction takes the write however large it is. */
		pending = j3_commit_pending(j3);
		if (!pending) {
			error = j3_charge(j3, sectors, 1, 0, content, 1);
		} else {
			/* Anything else past the physical room stops the volume's writes. */
			j3->stats.physical_refused++;
			stop_writing(mountp, "a j3 transaction had no room left for a write", EIO);
			return EIO;
		}
	}

	/* Reports why the write's room could not be charged. */
	if (error != 0)
		return error;

	/* Succeeded: the write's room is charged. */
	return 0;
}

/*
 * Takes a write into the running transaction.
 *
 * Metadata is pinned in the cache and logged.  Content goes to the cache
 * as an ordinary delayed write, unless it lands in a block the running
 * or the closed transaction freed: then it is pinned until the commit, so
 * that a crash that undoes the free finds the old owner's block untouched,
 * and logged like metadata, so that a crash after the commit's seal finds
 * the new content at home once replay has run, not the old owner's.  Only
 * content larger than a slot's payload is pinned without a copy in the
 * slot (held), and the cache writes it home after the seal.
 */
static int
j3_write(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	uint64_t lba,
	uint32_t count,
	const void *buffer,
	const struct io_context *context,
	enum ufs_write_kind kind)
{
	struct buf_reserve_use use;
	struct ufs_j3 *j3;
	uint64_t bytes;
	unsigned marked;
	int content;
	int ordered;
	int freed;
	int hold;
	int error;

	/* Takes the write under the journal lock. */
	j3 = &ms->j3;
	content = kind != UFS_WRITE_METADATA;
	bytes = (uint64_t)count * UFS_SECTOR_SIZE;
	mutex_lock(&j3->lock);

	/*
	 * Content over an ordered run waits out zeroes being written there,
	 * then takes the place of the zeroes: the seal writes the cache's
	 * lines over the run.
	 */
	ordered = content && (j3->ordered_count != 0 || j3->closed_ordered_count != 0);
	if (ordered)
		j3_ordered_wait_zeroing(j3, lba, count);

	/* Finds content that lands in a block the running or the closed transaction freed. */
	freed = 0;
	if (content && (j3->freed_count != 0 || j3->closed_freed_count != 0))
		freed = j3_content_freed(ms, lba, count);

	/*
	 * Such content is logged when one slot's payload can carry it; larger
	 * content is only held, which leaves its home to the cache after the
	 * seal.
	 */
	hold = 0;
	if (freed && count > j3->geometry.payload_max)
		hold = 1;

	/* Content in such a block means an allocator gave it out early: counted and said once. */
	if (freed) {
		j3->stats.freed_content++;
		if (j3->stats.freed_content == 1U) {
			kern_logf("ufs: %s: file content landed in a block a commit not yet durable freed\n",
				  mountp->m_disk->d_name);
		}
	}

	/* Writes other content as an ordinary delayed write, outside the journal. */
	if (content && !freed) {
		/*
		 * Over an ordered run the pages are being written until the
		 * bytes are in the buffer cache: a seal waits for them, and
		 * then writes the cache's lines rather than zeroes.
		 */
		marked = 0;
		if (ordered) {
			marked = ufs_ordered_write_begin(j3->ordered, j3->ordered_count, lba, count);
			marked += ufs_ordered_write_begin(j3->closed_ordered, j3->closed_ordered_count, lba, count);
		}
		mutex_unlock(&j3->lock);

		/*
		 * Writes the content in the caller's context, whose backing claim
		 * (a formatter's lease) authorizes the write; the buffer cache
		 * keeps it for the flusher unless the claim needs it written now.
		 * It takes no reserved line: refused a line, the content goes
		 * past the cache to the device, so that a write of a file is not
		 * refused for want of memory, unless the caller takes it back.
		 */
		io_stats_record(IO_UFS_WRITE, bytes);
		buf_reserve_enter(&use, NULL, BUF_RESERVE_OPERATION);
		error = disk_sector_transfer(mountp->m_disk, lba, count,
					     (void *)buffer, 1, 0, context);
		if (error == ENOMEM && kind != UFS_WRITE_CONTENT_REFUSABLE)
			error = j3_content_direct(mountp->m_disk, lba, count, buffer, context);
		buf_reserve_leave(&use);

		/* Settles the pages once their bytes are in the cache; a failure leaves them to the zeroes. */
		if (marked != 0) {
			mutex_lock(&j3->lock);
			ufs_ordered_write_end(j3->ordered, j3->ordered_count, lba, count, error == 0);
			ufs_ordered_write_end(j3->closed_ordered, j3->closed_ordered_count, lba, count, error == 0);
			waitq_wake_all(&j3->ordered_idle);
			mutex_unlock(&j3->lock);
		}
		if (error != 0)
			return error;

		/* Succeeded: the content waits in the cache. */
		return 0;
	}

	/* Charges the write's new room; past the physical room the volume stops (without the gate, a commit in place makes room). */
	error = j3_write_room(ms, mountp, lba, count, hold, content);

	/* Reports why the transaction could not make room. */
	if (error != 0) {
		mutex_unlock(&j3->lock);
		return error;
	}

	/*
	 * Pins the sectors in the cache under the running transaction's
	 * sequence, where they wait for its commit; a line a commit being
	 * written still holds now waits for this one instead.
	 */
	error = ufs_buf_write_pinned(ms, mountp->m_disk, lba, count, buffer, j3->sequence);
	if (error != 0) {
		mutex_unlock(&j3->lock);
		return error;
	}

	/* Settles the pages of the ordered runs under them, whose bytes are in the cache now. */
	if (ordered)
		j3_ordered_settle_all(j3, lba, count);

	/* Records the pinned sectors in the running transaction. */
	io_stats_record(IO_UFS_WRITE, bytes);
	j3_range_add(j3, lba, count, (uint32_t)hold);

	mutex_unlock(&j3->lock);

	/* Succeeded: the write is part of the running transaction. */
	return 0;
}

/*
 * Writes a file's bytes past the cache, a line of the leaf disk at a time,
 * when the cache is refused a line for them: the write needs no memory then
 * and waits only for the device.  The caller excludes other writers of the
 * sectors.
 */
static int
j3_content_direct(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	const void *buffer,
	const struct io_context *context)
{
	const uint8_t *bytes;
	uint32_t before;
	uint32_t after;
	uint32_t done;
	uint32_t piece;
	int error;

	bytes = buffer;
	for (done = 0; done < count; done += piece) {
		/* The part of the write in one line. */
		error = ufs_line_bounds(disk, sector + done, &before, &after);
		if (error != 0)
			return error;
		piece = count - done;
		if (piece > after)
			piece = after;

		/* Past the cache, or into the line the cache holds. */
		error = j3_content_line(disk, sector + done, piece, bytes + (size_t)done * UFS_SECTOR_SIZE, context);
		if (error != 0)
			return error;
	}

	/* Succeeded: every line has the bytes. */
	return 0;
}

/*
 * Writes the sectors of one line past the cache.  The line the cache may hold
 * is written, dropped and held until the write is on the disk, and no new
 * copy of it can be made meanwhile (buf_direct_begin()), so that a write of
 * another block of the line cannot put the old bytes back.  A line a journal
 * pins cannot be dropped: the cache holds it, so the write goes into it and
 * needs no memory.  Should the line leave the cache before that, the line is
 * tried again from the start; one of the two ways always goes through.
 */
static int
j3_content_line(
	struct disk *disk,
	uint64_t sector,
	uint32_t count,
	const void *buffer,
	const struct io_context *context)
{
	struct buf_direct direct;
	uint64_t block;
	uint32_t blocks;
	int error;

	ufs_sector_blocks(disk, sector, count, &block, &blocks);
	for (;;) {
		error = buf_direct_begin(disk, block, blocks, &direct);
		if (error == 0) {
			error = ufs_write_beneath(disk, sector, count, (void *)buffer);
			buf_direct_end(&direct);
			return error;
		}
		if (error != EBUSY)
			return error;

		/* A pinned line: writing into the cache's line takes no memory. */
		error = disk_sector_transfer(disk, sector, count, (void *)buffer, 1, 0, context);
		if (error != ENOMEM)
			return error;
	}
}

/*
 * Derives the slot layout from the journal's size: two slots after the
 * header, each a descriptor, a payload and a commit record.
 */
static int
j3_geometry(
	struct ufs_j3 *j3)
{
	uint64_t slot;
	uint32_t ranges;

	/* Refuses a journal too small for a header and two slots. */
	if (j3->total_sectors <= j3->header_sectors + 4U)
		return EINVAL;

	/* Splits what follows the header into two equal slots. */
	slot = (j3->total_sectors - j3->header_sectors) / 2U;

	/* Refuses a slot whose sectors cannot be counted in 32 bits. */
	if (slot > UINT32_MAX)
		return EINVAL;

	/*
	 * Lets a larger slot name more ranges: doubles them while the slot
	 * still has 32 sectors for each, up to the limit.
	 */
	ranges = J3_RANGES_MIN;
	while (ranges < J3_RANGES_LIMIT && (uint64_t)ranges * 2U * 16U <= slot)
		ranges *= 2U;

	/* Sizes the descriptor, in whole sectors, for that many ranges. */
	j3->ranges_max = ranges;
	j3->desc_sectors_max = (J3_DESC_HEADER + ranges * J3_DESC_ENTRY + SECTOR_SIZE - 1U) / SECTOR_SIZE;

	/* Refuses a slot with no payload after the descriptor and the commit record. */
	if (slot <= (uint64_t)j3->desc_sectors_max + 2U)
		return EINVAL;

	/* Gives the payload what the descriptor and the commit record leave. */
	j3->slot_sectors = (uint32_t)slot;
	j3->payload_max = j3->slot_sectors - j3->desc_sectors_max - 1U;

	/* Succeeded: the slots are laid out. */
	return 0;
}

/* Writes the header block: identity, the last applied commit, the extents. */
static int
j3_write_header(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	uint8_t *header;
	uint8_t *entry;
	size_t bytes;
	uint32_t sum;
	unsigned n;
	int error;

	/* Takes an image of the header's sectors. */
	bytes = (size_t)j3->header_sectors * SECTOR_SIZE;
	header = kern_malloc(bytes);
	if (header == NULL)
		return ENOMEM;

	/*
	 * Stores the fixed words: the magic and the version, the journal's
	 * identity (the nonce), the sequence of the last applied commit, the
	 * journal's size in sectors, the slot size, the number of extents,
	 * and the block and header sizes in sectors.
	 */
	kern_memset(header, 0, bytes);
	put32(header, J3_HEADER_MAGIC);
	put32(header + 4, J3_VERSION);
	put64(header + 8, j3->nonce);
	put64(header + 16, j3->applied);
	put64(header + 24, j3->total_sectors);
	put32(header + 32, j3->slot_sectors);
	put32(header + 36, j3->extent_count);
	put32(header + 40, j3->block_sectors);
	put32(header + 44, j3->header_sectors);

	/* Lists each extent: its first disk sector and its length. */
	for (n = 0; n < j3->extent_count; n++) {
		entry = header + J3_HEADER_FIXED + J3_EXTENT_ENTRY * n;
		put64(entry, j3->extents[n].lba);
		put32(entry + 8, j3->extents[n].count);
	}

	/* Seals the extent list, then the fixed words, each with a checksum. */
	sum = checksum(header + J3_HEADER_FIXED, (size_t)J3_EXTENT_ENTRY * j3->extent_count);
	put32(header + 48, sum);
	sum = checksum(header, 52);
	put32(header + 52, sum);

	/* Keeps the mark of a refused slot through every rewrite, a replay's included. */
	if (j3->refused)
		put32(header + J3_HEADER_MARK, J3_HEADER_REFUSED);

	/* Writes the header where the journal's first sectors lie. */
	error = j3_io(mountp, j3, 0, j3->header_sectors, header, 1);

	/* Gives the image back, written or not. */
	kern_free(header);

	/* Reports why the header could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the header is written, though not yet durable. */
	return 0;
}

/* Counts the ranges of the running transaction that a commit logs. */
static uint32_t
j3_logged_ranges(
	const struct ufs_j3 *j3)
{
	uint32_t logged;
	unsigned n;

	/* Counts every range that is not merely held. */
	logged = 0;
	for (n = 0; n < j3->range_count; n++) {
		if (!j3->ranges[n].hold)
			logged++;
	}

	/* Reports the count. */
	return logged;
}

/*
 * Reports the sectors the commit record is written with: the whole block of
 * the disk it lies in, when the slot ends on a block, so that the write
 * needs no bounce buffer; else the record's sector alone.
 */
static uint32_t
j3_record_sectors(
	const struct ufs_j3 *j3)
{
	/* A disk of 512-byte blocks writes the sector itself. */
	if (j3->disk_sectors <= 1U)
		return 1U;

	/* A slot that ends within a block shares its last block with what follows it. */
	if (j3->slot_sectors % j3->disk_sectors != 0)
		return 1U;

	/* Succeeded: the record is written with its whole block. */
	return j3->disk_sectors;
}

/*
 * The writer's limits of a transaction's ranges and payload, which the
 * budgets and the room of a write take; the layout (j3_geometry()) and
 * replay keep theirs.  On a disk of blocks larger than a sector, the
 * descriptor is rounded up to whole blocks, and the ranges stop short of the
 * ones that would round it past the sectors replay takes: with a power of
 * two of ranges_max, at least J3_RANGES_MIN, and a header of whole entries,
 * ranges_max less the header's entries fill a whole number of blocks.  A
 * record written with its whole block (j3_record_sectors()) keeps the
 * payload out of that block.
 */
static void
j3_writer_limits(
	const struct ufs_j3 *j3,
	struct ufs_j3_geometry *geometry)
{
	_Static_assert(J3_DESC_HEADER % J3_DESC_ENTRY == 0,
		       "the descriptor's header is not a whole number of entries");
	_Static_assert(J3_RANGES_MIN * J3_DESC_ENTRY % KERN_PAGE_SIZE == 0,
		       "the fewest ranges do not fill whole blocks of the largest block a disk has");

	/* The layout's limits. */
	geometry->payload_max = j3->payload_max - (j3_record_sectors(j3) - 1U);
	geometry->ranges_max = j3->ranges_max;

	/* The descriptor's rounding leaves fewer ranges. */
	if (j3->disk_sectors > 1U)
		geometry->ranges_max -= J3_DESC_HEADER / J3_DESC_ENTRY;
}

/*
 * Writes sectors into the journal's slot a staging buffer's worth at a
 * time, sending each part on to the device while lines of the commit's
 * share of the reserve are away, so that no more than the share holds is
 * ever waiting.
 */
static int
j3_slot_write(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint64_t file_sector,
	uint32_t count,
	void *buffer)
{
	uint8_t *bytes;
	uint32_t done;
	uint32_t amount;
	unsigned away;
	int error;

	/* Writes the run a part at a time. */
	bytes = buffer;
	for (done = 0; done < count; done += amount) {
		/* Takes no more than a staging buffer holds. */
		amount = count - done;
		if (amount > J3_STAGING_SECTORS)
			amount = J3_STAGING_SECTORS;

		/* Writes the part into the slot. */
		error = j3_io(mountp, j3, file_sector + done, amount, bytes + (size_t)done * SECTOR_SIZE, 1);
		if (error != 0)
			return error;

		/* Gives reserved lines back by writing the part out now. */
		away = buf_reserve_busy(j3->reserve, BUF_RESERVE_COMMIT);
		if (away == 0)
			continue;
		error = j3_writeback(mountp, j3, file_sector + done, amount);
		if (error != 0)
			return error;
	}

	/* Succeeded: every sector is written. */
	return 0;
}

/*
 * Writes the commit record into the last sector of the slot at base, with
 * its whole block where the slot ends on a block of the disk
 * (j3_record_sectors()), and sends it on to the device.
 */
static int
j3_record_write(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint64_t base,
	uint8_t commit[SECTOR_SIZE])
{
	uint64_t first;
	uint32_t sectors;
	uint8_t *block;
	int error;

	/* The record's sector alone, or the block that ends with it, zero before it. */
	sectors = j3_record_sectors(j3);
	first = base + j3->slot_sectors - sectors;
	block = commit;
	if (sectors > 1U) {
		block = j3->record_block;
		kern_memset(block, 0, (size_t)sectors * SECTOR_SIZE);
		kern_memcpy(block + (size_t)(sectors - 1U) * SECTOR_SIZE, commit, SECTOR_SIZE);
	}

	/* Writes it and sends it on. */
	error = j3_io(mountp, j3, first, sectors, block, 1);
	if (error != 0)
		return error;
	error = j3_writeback(mountp, j3, first, sectors);
	if (error != 0)
		return error;

	/* Succeeded: the record is on its way to the device. */
	return 0;
}

/*
 * Copies one range's current contents into the journal, a staging buffer
 * at a time, and reports the sum replay checks them by.
 */
static int
j3_copy_range(
	struct mount *mountp,
	struct ufs_j3 *j3,
	const struct ufs_j3_range *range,
	uint64_t cursor,
	uint32_t *sum)
{
	uint32_t done;
	uint32_t amount;
	uint32_t chunk_sum;
	int error;

	/* Moves the range through the staging buffer in chunks. */
	*sum = 0;
	for (done = 0; done < range->count; done += amount) {
		/* Takes no more than the staging buffer holds. */
		amount = range->count - done;
		if (amount > J3_STAGING_SECTORS)
			amount = J3_STAGING_SECTORS;

		/* Reads the sectors' current contents, which the cache holds pinned. */
		error = observed_disk_read(mountp->m_disk, range->lba + done, amount, j3->staging);
		if (error != 0)
			return error;

		/* Folds the chunk into the range's sum. */
		chunk_sum = checksum(j3->staging, (size_t)amount * SECTOR_SIZE);
		*sum = (*sum * 16777619U) ^ chunk_sum;

		/* Writes the chunk into the slot. */
		error = j3_slot_write(mountp, j3, cursor + done, amount, j3->staging);
		if (error != 0)
			return error;
	}

	/* Succeeded: the range is in the slot. */
	return 0;
}

/*
 * Copies every logged range into the slot of the running transaction and
 * fills in the descriptor that lists them.
 */
static int
j3_commit_payload(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint8_t *descriptor,
	uint32_t desc_sectors)
{
	const struct ufs_j3_range *range;
	uint8_t *entry;
	uint64_t cursor;
	uint32_t logged;
	uint32_t sum;
	unsigned n;
	int error;

	/* Places the payload after the descriptor, in the slot the sequence picks. */
	cursor = j3->header_sectors + (j3->sequence & 1U) * j3->slot_sectors + desc_sectors;
	logged = 0;
	for (n = 0; n < j3->range_count; n++) {
		/* A held range is pinned until the commit but not logged. */
		range = &j3->ranges[n];
		if (range->hold)
			continue;

		/* Copies the range after the ones before it. */
		error = j3_copy_range(mountp, j3, range, cursor, &sum);
		if (error != 0)
			return error;

		/* Lists the range: its home, its length and its sum. */
		entry = descriptor + J3_DESC_HEADER + J3_DESC_ENTRY * logged;
		put64(entry, range->lba);
		put32(entry + 8, range->count);
		put32(entry + 12, sum);
		logged++;
		cursor += range->count;
	}

	/*
	 * Stores the fixed words: the magic and the version, the sequence and
	 * the journal's identity, the number of ranges, the descriptor's
	 * sectors, and the payload's sectors.
	 */
	put32(descriptor, J3_DESC_MAGIC);
	put32(descriptor + 4, J3_VERSION);
	put64(descriptor + 8, j3->sequence);
	put64(descriptor + 16, j3->nonce);
	put32(descriptor + 24, logged);
	put32(descriptor + 28, desc_sectors);
	put32(descriptor + 32, j3->logged_sectors);

	/* Seals the list of ranges, then the fixed words, each with a checksum. */
	sum = checksum(descriptor + J3_DESC_HEADER, (size_t)logged * J3_DESC_ENTRY);
	put32(descriptor + 36, sum);
	sum = checksum(descriptor, 40);
	put32(descriptor + 40, sum);

	/* Succeeded: the payload is in the slot and the descriptor lists it. */
	return 0;
}

/*
 * Reads the flush counts of the device a disk lies on (bio_flush): the
 * ticks of the waits, the ticks of the requests, and the calls that found
 * another flush under way.  For the seal's counts.
 */
static void
j3_flush_counts(
	struct disk *disk,
	uint64_t counts[3])
{
	struct disk *leaf;
	unsigned long irq;

	/* The device at the bottom of the partitions. */
	leaf = disk;
	while (leaf->d_parent != NULL)
		leaf = leaf->d_parent;

	/* Reads the counts under the device's lock. */
	irq = spin_lock_irqsave(&leaf->d_lock);
	counts[0] = leaf->d_flush_wait_ticks;
	counts[1] = leaf->d_flush_request_ticks;
	counts[2] = leaf->d_flush_busy_waits;
	spin_unlock_irqrestore(&leaf->d_lock, irq);
}

/*
 * Seals the closed transaction of the given sequence: writes the descriptor
 * at the head of its slot, makes the slot durable, then writes and makes
 * durable the commit record in the slot's last sector.  From then on replay
 * applies it.
 */
static int
j3_commit_seal(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint8_t *descriptor,
	uint32_t desc_sectors,
	uint64_t sequence)
{
	uint8_t commit[SECTOR_SIZE];
	uint64_t base;
	uint64_t used;
	uint64_t mark;
	uint64_t before[3];
	uint64_t after[3];
	uint32_t desc_sum;
	uint32_t sum;
	int error;

	/* Writes the descriptor at the head of the slot the sequence picks, timing each part. */
	kern_memset(j3->seal_part, 0, sizeof(j3->seal_part));
	kern_memset(j3->seal_io_part, 0, sizeof(j3->seal_io_part));
	kern_memset(j3->seal_flush_part, 0, sizeof(j3->seal_flush_part));
	mark = clock_ticks();
	base = j3->header_sectors + (sequence & 1U) * j3->slot_sectors;
	error = j3_slot_write(mountp, j3, base, desc_sectors, descriptor);
	j3->seal_part[0] = clock_ticks() - mark;
	if (error != 0)
		return error;

	/* Counts the sectors the descriptor and the payloads after it take in the slot. */
	used = (uint64_t)desc_sectors + get32(descriptor + 32);

	/* A slot holds no more than what its commit record's write leaves. */
	if (used > (uint64_t)j3->slot_sectors - j3_record_sectors(j3))
		return EINVAL;

	/*
	 * Writes those sectors, the ones in a line a journal pins included,
	 * which an ordinary write-back leaves for the commit, so that the
	 * record never reaches the device before what it seals (BUG-307).
	 */
	mark = clock_ticks();
	error = j3_writeback(mountp, j3, base, (uint32_t)used);
	j3->seal_part[1] = clock_ticks() - mark;
	if (error != 0)
		return error;

	/*
	 * Makes durable, before the record is written, the three things the
	 * record seals or reuses, which this thread has written and seen
	 * complete: the slot (above), the closed transaction's ordered data
	 * (j3_ordered_seal_prepare(), and every ordinary dirty line when a
	 * run was not tracked), and the homes of the transaction before,
	 * which its finish wrote before this one closed.  A flush of the
	 * device covers every write completed before it, so the rest of the
	 * cache is not written here: the flusher writes it.
	 */
	mark = clock_ticks();
	j3_flush_counts(mountp->m_disk, before);
	error = bio_flush(mountp->m_disk);
	j3_flush_counts(mountp->m_disk, after);
	j3->seal_part[5] = clock_ticks() - mark;
	j3->seal_flush_part[0] = after[0] - before[0];
	j3->seal_flush_part[1] = after[1] - before[1];
	j3->seal_flush_part[2] = after[2] - before[2];
	j3->seal_part[2] = clock_ticks() - mark;
	if (error != 0)
		return error;

	/*
	 * Builds the commit record: the magic and the version, the sequence
	 * and the journal's identity, and the checksum and size of the
	 * descriptor it seals, all under a checksum of its own.
	 */
	desc_sum = get32(descriptor + 40);
	kern_memset(commit, 0, sizeof(commit));
	put32(commit, J3_COMMIT_MAGIC);
	put32(commit + 4, J3_VERSION);
	put64(commit + 8, sequence);
	put64(commit + 16, j3->nonce);
	put32(commit + 24, desc_sum);
	put32(commit + 28, desc_sectors);
	sum = checksum(commit, 32);
	put32(commit + 32, sum);

	/* Writes the record, which makes the transaction the current one. */
	mark = clock_ticks();
	error = j3_record_write(mountp, j3, base, commit);
	if (error != 0)
		return error;

	/*
	 * Makes the record durable.  Everything the record seals was made
	 * durable before it was written, so only the record's own line is
	 * written (j3_record_write() sends it on) and the device flushed: the
	 * rest of the cache, which writers keep dirtying meanwhile, waits for
	 * the flusher or the next commit.
	 */
	error = bio_flush(mountp->m_disk);
	j3->seal_part[3] = clock_ticks() - mark;
	if (error != 0)
		return error;

	/* Succeeded: the transaction is committed. */
	return 0;
}

/* Releases the pins a transaction of the given sequence set on its ranges. */
static void
j3_unpin_ranges(
	struct mount *mountp,
	const struct ufs_j3_range *ranges,
	unsigned count,
	uint64_t pin)
{
	unsigned n;

	/*
	 * Lets the flusher write each range home from here on; a line a later
	 * transaction pinned again stays with that transaction.
	 */
	for (n = 0; n < count; n++)
		(void)ufs_buf_unpin(mountp->m_disk, ranges[n].lba, ranges[n].count, pin, NULL);
}

/*
 * Writes one logged range of the closed transaction home from its copy in
 * the slot, beneath the cache (ws073-p051).  For a range whose line the
 * running transaction pinned again: the cache will not write that line
 * until the running transaction commits, and that commit's payload carries
 * only its own ranges of the line, so the closed transaction's range has
 * to reach its home by itself before its slot is reused.  The cache line,
 * which holds the newer content, is left as it is and is written whole
 * later.
 */
static int
j3_home_direct(
	struct mount *mountp,
	struct ufs_j3 *j3,
	const struct ufs_j3_range *range,
	uint64_t cursor)
{
	uint32_t done;
	uint32_t amount;
	int error;

	/* Copies the range through the finisher's buffer in chunks. */
	for (done = 0; done < range->count; done += amount) {
		/* Takes no more than the buffer holds. */
		amount = range->count - done;
		if (amount > J3_STAGING_SECTORS)
			amount = J3_STAGING_SECTORS;

		/* Reads the chunk from the slot. */
		error = j3_io(mountp, j3, cursor + done, amount, j3->closed_staging, 0);
		if (error != 0)
			return error;

		/* Writes it home beneath the cache, the way a delayed write-back does. */
		error = ufs_write_beneath(mountp->m_disk, range->lba + done, amount, j3->closed_staging);
		if (error != 0)
			return error;
	}

	/* Succeeded: the range is at its home on the device. */
	return 0;
}

/*
 * Closes the running transaction (ws073-p051): copies its logged ranges
 * into their slot, lists them in a descriptor, and moves the transaction
 * aside as the closed one for j3_finish_commit() to seal, while a new
 * empty transaction starts running.  Only memory and the cache are
 * touched, so the caller holds the mount lock and the journal lock only
 * briefly.  No commit may be being written (closing is zero).  *closed
 * reports whether there is something for j3_finish_commit() to write: the
 * transaction closed now, or an earlier one whose sealing failed and is to
 * be tried again.
 */
static int
j3_close_transaction(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	int *closed)
{
	struct ufs_j3 *j3;
	struct ufs_j3_range *ranges;
	struct ufs_ordered *ordered;
	unsigned ordered_max;
	uint64_t *freed;
	uint32_t *pending;
	uint8_t *descriptor;
	struct buf_reserve_use use;
	size_t bytes;
	uint32_t logged;
	uint32_t desc_sectors;
	int error;

	/* A commit whose sealing failed is sealed again before anything new is closed. */
	j3 = &ms->j3;
	*closed = 0;
	if (j3->closed_descriptor != NULL) {
		j3->closing = 1;
		*closed = 1;

		/* Succeeded: the earlier commit is to be sealed again. */
		return 0;
	}

	/* A transaction with nothing in it has nothing to commit. */
	if (j3->range_count == 0)
		return 0;

	/* Counts a close with operations in flight: only a commit in place makes one. */
	if (j3->ops_active != 0)
		j3->stats.close_ops_inflight++;

	/*
	 * Sizes the descriptor, in whole blocks of the disk, for the ranges the
	 * commit logs, so that the payload after it starts on a block.  The
	 * writer's limit of ranges keeps this within the sectors replay takes
	 * (j3_writer_limits()).
	 */
	logged = j3_logged_ranges(j3);
	desc_sectors = (J3_DESC_HEADER + logged * J3_DESC_ENTRY + SECTOR_SIZE - 1U) / SECTOR_SIZE;
	if (j3->disk_sectors > 1U)
		desc_sectors = (desc_sectors + j3->disk_sectors - 1U) / j3->disk_sectors * j3->disk_sectors;
	bytes = (size_t)desc_sectors * SECTOR_SIZE;
	descriptor = j3->descriptor_stage;

	/* Starts it empty, so that the sectors past its last range are zero. */
	kern_memset(descriptor, 0, bytes);

	/*
	 * Copies the logged ranges into the slot and lists them.  A copy that
	 * did not complete leaves the transaction running and pinned, and the
	 * slot without a record that seals it, so replay never reads what was
	 * copied; j3_commit_failed() decides whether a later close may copy it
	 * again or the volume stops taking writes.
	 */
	buf_reserve_enter(&use, j3->reserve, BUF_RESERVE_COMMIT);
	error = j3_commit_payload(mountp, j3, descriptor, desc_sectors);

	/* A slot the disk refused is marked before the volume stops or goes on. */
	if (error == EIO)
		j3_header_mark(mountp, j3);

	/* Gives the commit's share of the reserve back. */
	buf_reserve_leave(&use);
	if (error != 0) {
		j3_commit_failed(mountp, j3, "a j3 transaction could not be committed", error);
		return error;
	}

	/*
	 * Moves the transaction aside as the closed one: its ranges, which
	 * stay pinned under its sequence, its freed blocks, which keep content
	 * out of their old owners' blocks until the commit is durable, and its
	 * descriptor.  The arrays change places with the closed side's, which
	 * the last finish left empty.
	 */
	ranges = j3->closed_ranges;
	j3->closed_ranges = j3->ranges;
	j3->ranges = ranges;
	j3->closed_count = j3->range_count;
	freed = j3->closed_freed;
	j3->closed_freed = j3->freed;
	j3->freed = freed;
	j3->closed_freed_count = j3->freed_count;
	pending = j3->closed_pending;
	j3->closed_pending = j3->pending;
	j3->pending = pending;
	j3->closed_sequence = j3->sequence;
	j3->closed_descriptor = descriptor;
	j3->closed_desc_sectors = desc_sectors;

	/* The ordered runs move with the transaction, for the seal to bring to the disk first. */
	ordered = j3->closed_ordered;
	j3->closed_ordered = j3->ordered;
	j3->ordered = ordered;
	ordered_max = j3->closed_ordered_max;
	j3->closed_ordered_max = j3->ordered_max;
	j3->ordered_max = ordered_max;
	j3->closed_ordered_count = j3->ordered_count;
	j3->ordered_count = 0;
	j3->closed_ordered_overflow = j3->ordered_overflow;
	j3->ordered_overflow = 0;

	/* Starts the next transaction empty, under the next sequence and so in the other slot. */
	j3->range_count = 0;
	j3->logged_sectors = 0;
	kern_memset(j3->index, 0, sizeof(unsigned) * 2U * j3->ranges_max);
	j3->freed_count = 0;
	j3->sequence++;

	/* Counts the close by its closer, which the seal's zeroes are counted by too. */
	j3->closed_kind = j3->close_kind;
	switch (j3->closed_kind) {
	case J3_CLOSE_INTERVAL:
		j3->stats.closes_interval++;
		break;
	case J3_CLOSE_ROOM:
		j3->stats.closes_room++;
		break;
	case J3_CLOSE_SEALED:
		j3->stats.closes_sealed++;
		break;
	default:
		j3->stats.closes_other++;
		break;
	}

	/*
	 * closing marks a commit between its close and the end of its writes:
	 * the closed side is the finisher's, and the next close waits for it.
	 */
	j3->closing = 1;
	*closed = 1;

	/* Succeeded: the transaction is closed and awaits its seal. */
	return 0;
}

/*
 * Marks the header of a journal whose slot the disk refused a write of, and
 * makes the mark durable, so that the next mount makes the journal again
 * instead of committing into the same sectors.  A mark that cannot be
 * written changes nothing but a line in the log.
 */
static void
j3_header_mark(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	int error;

	/* Writes the mark once: a second failure has nothing new to say. */
	if (j3->refused)
		return;
	j3->refused = 1;

	/* Rewrites the header with the mark, and brings it to the disk. */
	error = j3_write_header(mountp, j3);

	/* Writes the header's cached sectors. */
	if (error == 0)
		error = j3_writeback(mountp, j3, 0, j3->header_sectors);

	/* Makes them durable on the device. */
	if (error == 0)
		error = bio_flush(mountp->m_disk);

	/* Says that the next mount will not know. */
	if (error != 0) {
		kern_logf("ufs: %s: the batched journal could not be marked as refused (error %d)\n",
			  mountp->m_disk->d_name,
			  error);
	}
}

/*
 * Seals the closed transaction and lets its sectors go home (ws073-p051).
 * Runs with neither the mount lock nor the journal lock, so that the
 * device's flushes hold up no lookup or change of the volume; the closed
 * side is this caller's alone while closing is set.
 */
static int
j3_finish_commit(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	struct ufs_j3 *j3;
	const struct ufs_j3_range *range;
	struct buf_reserve_use use;
	uint64_t cursor;
	unsigned kept;
	unsigned n;
	int held_kept;
	int any_kept;
	int home_error;
	int redo;
	uint64_t start;
	uint64_t prepared;
	uint64_t recorded;
	uint64_t homed;
	uint64_t waited;
	int error;

	/*
	 * Writes the descriptor and the commit record into the closed
	 * transaction's slot, each made durable, in that order.  The lines
	 * this and the homes need come from the commit's share of the reserve
	 * when memory is refused.
	 */
	j3 = &ms->j3;
	buf_reserve_enter(&use, j3->reserve, BUF_RESERVE_COMMIT);
	kern_memset(j3->seal_part, 0, sizeof(j3->seal_part));
	kern_memset(j3->seal_io_part, 0, sizeof(j3->seal_io_part));
	kern_memset(j3->seal_flush_part, 0, sizeof(j3->seal_flush_part));
	start = clock_ticks();
	error = j3_ordered_seal_prepare(ms, mountp);
	prepared = clock_ticks();
	if (error == 0) {
		error = j3_commit_seal(mountp, j3, j3->closed_descriptor, j3->closed_desc_sectors, j3->closed_sequence);

		/* Marks a slot the disk refused; a file's data refused above is none of the journal's. */
		if (error == EIO)
			j3_header_mark(mountp, j3);
	}

	/* Notes when the record was done with, for the parts' counts. */
	recorded = clock_ticks();

	/*
	 * Sends every range home now that replay would write it too, and
	 * before the next transaction closes: the next commit's durable flush
	 * then covers these writes, before the slot after that reuses this
	 * one.  A range whose lines are unpinned is written by the cache; a
	 * range whose line the running transaction pinned again is written
	 * from the slot's copy beneath the cache, since the cache holds the
	 * line until that transaction commits and its payload carries only
	 * its own ranges of the line.  The copies lie in the slot after the
	 * descriptor, in the order of the logged ranges.
	 */
	home_error = 0;
	held_kept = 0;
	any_kept = 0;
	if (error == 0) {
		cursor = j3->header_sectors + (j3->closed_sequence & 1U) * j3->slot_sectors + j3->closed_desc_sectors;
		for (n = 0; n < j3->closed_count; n++) {
			/* Unpins the range's lines, counting the ones a later tag holds. */
			range = &j3->closed_ranges[n];
			kept = 0;
			(void)ufs_buf_unpin(mountp->m_disk, range->lba, range->count, j3->closed_sequence, &kept);

			/* Notes a line a later transaction holds, which this finish cannot write whole. */
			if (kept != 0U)
				any_kept = 1;

			/* Writes home through the cache the lines nothing holds. */
			if (kept == 0 && home_error == 0) {
				home_error = ufs_buf_writeback_range(mountp->m_disk, range->lba, range->count);

				/* The write-back skips a line pinned since the unpin; a second unpin counts it. */
				if (ufs_buf_unpin(mountp->m_disk, range->lba, range->count, j3->closed_sequence, &kept) != 0)
					kept++;
				if (kept != 0U)
					any_kept = 1;
			}

			/*
			 * A held range is pinned content with no copy in the slot; the
			 * cache writes it when it can, and a sync waits for the line's
			 * next owner to write it when that is later.
			 */
			if (range->hold) {
				if (kept != 0U)
					held_kept = 1;
				continue;
			}

			/* Writes a logged range home from the slot when the cache holds its line. */
			if (home_error == 0 && kept != 0U)
				home_error = j3_home_direct(mountp, j3, range, cursor);

			/* Steps past the range's copy in the slot. */
			cursor += range->count;
		}
	}

	/*
	 * A home that could not be written for a reason that passes, such as
	 * a want of memory or a busy disk, keeps the transaction closed, as a
	 * seal that failed does: the next commit seals it again, which writes
	 * the same descriptor and record once more, and sends its homes again
	 * before anything new closes.  Its slot, which the transaction after
	 * the next one reuses, is then not written over before those homes are
	 * on the device.
	 */
	redo = 0;
	if (error == 0)
		redo = j3_error_passes(home_error);
	homed = clock_ticks();
	buf_reserve_leave(&use);

	/* Ends the commit under the journal lock, counting the time of each part. */
	mutex_lock(&j3->lock);
	j3->stats.seal_prepare_time_total += kern_ticks_to_us(prepared - start);
	j3->stats.seal_record_time_total += kern_ticks_to_us(recorded - prepared);
	j3->stats.seal_home_time_total += kern_ticks_to_us(homed - recorded);
	j3->stats.seal_desc_time_total += kern_ticks_to_us(j3->seal_part[0]);
	j3->stats.seal_slot_time_total += kern_ticks_to_us(j3->seal_part[1]);
	j3->stats.seal_durable_time_total += kern_ticks_to_us(j3->seal_part[2]);
	j3->stats.seal_mark_time_total += kern_ticks_to_us(j3->seal_part[3]);
	j3->stats.seal_bufsync_time_total += kern_ticks_to_us(j3->seal_part[4]);
	j3->stats.seal_flush_time_total += kern_ticks_to_us(j3->seal_part[5]);
	j3->stats.seal_bufsync_run_writes += j3->seal_io_part[0];
	j3->stats.seal_bufsync_run_bytes += j3->seal_io_part[1];
	j3->stats.seal_bufsync_unjournaled_bytes += j3->seal_io_part[2];
	j3->stats.seal_flush_wait_time_total += kern_ticks_to_us(j3->seal_flush_part[0]);
	j3->stats.seal_flush_request_time_total += kern_ticks_to_us(j3->seal_flush_part[1]);
	j3->stats.seal_flush_busy_waits += j3->seal_flush_part[2];

	/*
	 * A commit that did not complete leaves the closed transaction
	 * pinned, to be sealed again by the next commit or let go when the
	 * journal goes out of service; j3_commit_failed() decides whether the
	 * volume goes on taking writes meanwhile.
	 */
	if (error != 0) {
		j3_commit_failed(mountp, j3, "a j3 commit did not complete", error);
	} else if (redo) {
		j3_commit_failed(mountp, j3, "a j3 home block could not be written", home_error);
	} else {
		/* Empties the closed side for the next close. */
		j3->closed_count = 0;
		j3->closed_ordered_count = 0;
		j3->closed_ordered_overflow = 0;
		__atomic_store_n(&j3->ordered_pages, j3->ordered_count != 0, __ATOMIC_RELEASE);
		if (j3->closed_freed_count != 0) {
			kern_memset(j3->closed_freed, 0, sizeof(uint64_t) * j3->freed_max);
			kern_memset(j3->closed_pending, 0, sizeof(uint32_t) * j3->pending_groups);
			j3->closed_freed_count = 0;
		}

		/* Counts the commit and what it logged. */
		j3->stats.commits++;
		j3->stats.logged_total += get32(j3->closed_descriptor + 32);

		/* Gives the descriptor's buffer back to the next close. */
		j3->closed_descriptor = NULL;
		j3->closed_desc_sectors = 0;

		/*
		 * Owes a home for a held range this finish left to the line's next
		 * owner; a finish that left no line to a later transaction has
		 * written every owed line whole, since the transaction that pinned
		 * an owed line again has a range in it.
		 */
		if (held_kept)
			j3->home_owed = 1;
		else if (!any_kept)
			j3->home_owed = 0;

		/* Ends a shortage of memory, or a busy disk, the commits were waiting out. */
		j3_commit_went_through(mountp, j3);
	}

	/*
	 * A home that could not be written for any other reason leaves the
	 * volume unwritable too: the commit is durable and the next mount's
	 * replay writes the home, but no later transaction may be built on
	 * the line meanwhile.
	 */
	if (home_error != 0 && !redo)
		stop_writing(mountp, "a j3 home block could not be written", home_error);

	/* Notes the longest finish and the time of all, in microseconds. */
	waited = kern_ticks_to_us(clock_ticks() - start);
	if (waited > j3->stats.seal_wait_max)
		j3->stats.seal_wait_max = waited;
	j3->stats.seal_time_total += waited;

	/* Notes when this commit ended and how long it took, for the interval's pace. */
	j3->pace_last_us = waited;
	j3->pace_end_ticks = clock_ticks();
	j3->pace_valid = 1;

	/* The commit is over, sealed or not; a close waiting for it may go on. */
	j3->closing = 0;
	waitq_wake_all(&j3->commit_idle);
	mutex_unlock(&j3->lock);

	/* Reports why the seal failed. */
	if (error != 0)
		return error;

	/* Reports why a home could not be written. */
	if (home_error != 0)
		return home_error;

	/* Succeeded: the transaction is committed and its homes are on their way. */
	return 0;
}

/*
 * Tells whether a commit step's failure passes by itself, so that the same
 * step may be made once more: a want of memory, a busy disk, an interrupted
 * request, or one the disk did not answer in time, which its driver has ended.
 * Returns 1 when it does, 0 for success and every other failure.
 */
static int
j3_error_passes(
	int error)
{
	int passes;

	/* A request that ended for want of time says nothing of the bytes either. */
	if (error == ETIMEDOUT)
		return 1;

	/* The errors that pass for every caller. */
	passes = io_error_passes(error);

	/* Reports whether the step is worth another try. */
	return passes;
}

/*
 * Decides what a commit step that failed means for the volume's writes;
 * the journal lock is held.
 *
 * A step that failed for a reason that passes (j3_error_passes()) left the
 * device with nothing replay would take wrongly, and every write it did
 * make is one the next try makes again with the same bytes: a close leaves
 * the transaction running and its slot without a record that seals it, and
 * a seal or a home leaves the transaction closed, to be sealed again and
 * its homes sent again before anything new closes.  The next commit then
 * simply tries again, and the volume goes on taking writes.  A flush that
 * may have lost what the disk had taken is not such a step: bio_flush()
 * answers EROFS from then on, and the next try ends here.
 *
 * Memory is waited for as long as it stays short; the begins that wait for
 * the commits give up after a while (j3_begin_shortage).  A busy disk, or
 * one that does not answer in time, is given the tries disk_failure_next()
 * counts, and begins wait them out as they do a slow disk.  The last of
 * them, and any other failure, a device's error above all, stops the
 * volume's writes at once: no later write may build on what the disk holds.
 */
static void
j3_commit_failed(
	struct mount *mountp,
	struct ufs_j3 *j3,
	const char *reason,
	int error)
{
	uint64_t now;
	uint64_t waited;
	const char *volume;
	unsigned before;
	int passes;
	int last;

	/* A failure that does not pass stops the volume's writes. */
	passes = j3_error_passes(error);
	if (!passes) {
		stop_writing(mountp, reason, error);
		return;
	}

	/* Names the disk the volume lives on. */
	volume = "(no disk)";
	if (mountp->m_disk != NULL)
		volume = mountp->m_disk->d_name;

	/* Counts a try of a busy disk, whose last one stops the volume's writes, and says the first. */
	now = clock_ticks();
	if (error != ENOMEM) {
		before = j3->busy_failures;
		last = disk_failure_next(&j3->busy_failures, &j3->busy_failed_at, now);
		if (last) {
			stop_writing(mountp, reason, error);
		} else if (before == 0) {
			kern_logf("ufs: %s: %s for now (error %d); the commit is tried again\n",
				  volume,
				  reason,
				  error);
		}

		return;
	}

	/* Notes when memory first ran short, once, for the begins' bounds, and says why commits lag. */
	if (j3->short_since == 0) {
		j3->short_since = now + 1U;
		j3->short_logged = now;
		kern_logf("ufs: %s: %s for want of memory (error %d); the commit is tried again\n",
			  volume,
			  reason,
			  error);
		return;
	}

	/* Says now and then that the commits still wait. */
	if (now - j3->short_logged >= kern_ms_to_ticks(J3_SHORT_LOG_MS)) {
		j3->short_logged = now;
		waited = kern_ticks_to_us(now + 1U - j3->short_since) / 1000000U;
		kern_logf("ufs: %s: commits have waited %llu s for memory; the changes are kept in memory and tried again\n",
			  volume,
			  (unsigned long long)waited);
	}
}

/* Ends what the commits were waiting out, now that one went through; the journal lock is held. */
static void
j3_commit_went_through(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	const char *volume;
	uint64_t waited;

	/* Names the disk the volume lives on. */
	volume = "(no disk)";
	if (mountp->m_disk != NULL)
		volume = mountp->m_disk->d_name;

	/* Starts the count of a busy disk's tries over. */
	if (j3->busy_failures != 0) {
		j3->busy_failures = 0;
		kern_logf("ufs: %s: a j3 commit went through again after the disk could not take one\n", volume);
	}

	/* No want of memory was being waited out. */
	if (j3->short_since == 0)
		return;

	/* Says that the commits caught up, and ends the wait the begins' bounds are counted from. */
	waited = kern_ticks_to_us(clock_ticks() + 1U - j3->short_since) / 1000000U;
	j3->short_since = 0;
	kern_logf("ufs: %s: a j3 commit went through again after memory ran short for %llu s\n",
		  volume,
		  (unsigned long long)waited);
}

/* Waits, with the journal lock yielded meanwhile, until no commit is being written. */
static void
j3_commit_wait(
	struct ufs_j3 *j3)
{
	uint64_t sequence;

	/* Sleeps until the finish of the commit under way wakes the waiters. */
	while (j3->closing) {
		sequence = waitq_sequence(&j3->commit_idle);
		(void)mutex_wait(&j3->lock, &j3->commit_idle, sequence, 0, 0);
	}
}

/*
 * Commits in place (ws073-p051): waits out a commit being written, closes
 * the running transaction and seals it before returning, with the journal
 * lock let go for the writes.  For the callers that cannot go on before the
 * commit is durable: a change whose transaction has no room left, and the
 * journal going out of service.  The caller holds the journal lock, and the
 * mount lock when the volume may be changing.
 */
static int
j3_commit_now(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	struct ufs_j3 *j3;
	int closed;
	int error;

	/* Waits for a commit another thread is writing. */
	j3 = &ms->j3;
	j3_commit_wait(j3);

	/* Closes the running transaction, or takes up a seal that failed. */
	error = j3_close_transaction(ms, mountp, &closed);
	if (error != 0)
		return error;

	/* Nothing closed means nothing to seal. */
	if (!closed)
		return 0;

	/* Seals it with the journal lock let go, as every finish runs. */
	mutex_unlock(&j3->lock);
	error = j3_finish_commit(ms, mountp);
	mutex_lock(&j3->lock);

	/* Reports why the commit failed. */
	if (error != 0)
		return error;

	/* Succeeded: the transaction is committed. */
	return 0;
}

/* Tells whether a volume mounted to be written has stopped taking writes. */
static int
ufs_stopped(
	struct mount *mountp)
{
	struct ufs_mount_state *ms;

	/* Takes the mount state this call runs against. */
	ms = state(mountp);
	if (ms == NULL)
		return 0;

	/* A read-only mount never took writes. */
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0)
		return 0;

	/* A volume that still takes writes has not stopped. */
	if (j3_writable(ms))
		return 0;

	/* It has stopped. */
	return 1;
}

/* Reads whether the volume still takes writes, ordered after the stop that clears it. */
static int
j3_writable(
	struct ufs_mount_state *ms)
{
	int writable;

	/* Pairs with the release store of stop_writing(). */
	writable = __atomic_load_n(&ms->writable, __ATOMIC_ACQUIRE);

	/* Reports what was read. */
	return writable;
}

/* Wakes everything that waits on the operation gate and the reclaim worker; the journal lock is held. */
static void
j3_gate_wake_all(
	struct ufs_mount_state *ms)
{
	/* The closers, the draining closer, the worker and its waiters, and the first begin that waits. */
	waitq_wake_all(&ms->j3.drain_done);
	waitq_wake_all(&ms->j3.op_idle);
	waitq_wake_all(&ms->j3.reclaim_wake);
	waitq_wake_all(&ms->j3.reclaim_idle);
	j3_wake_head(&ms->j3);
}

/* Wakes the first begin that waits, the only one that decides; the journal lock is held. */
static void
j3_wake_head(
	struct ufs_j3 *j3)
{
	/* Nobody waits. */
	if (j3->admit_head == NULL)
		return;

	/* Wakes it on its own queue, or on the reserve's while it sleeps there. */
	waitq_wake_all(&j3->admit_head->wake);
	if (j3->admit_head->returning)
		buf_reserve_wake(j3->reserve);
}

/*
 * Sleeps on a queue of the gate or the worker with the journal lock let go,
 * until it is woken (always under the journal lock) or a deadline passes:
 * the given one, or J3_GATE_POLL_MS from now, so that the sleeper looks
 * again at the stop, which wakes nothing.  The journal lock is held, and the
 * caller has looked at its condition under it.
 */
static void
j3_gate_sleep(
	struct ufs_j3 *j3,
	struct wait_queue *queue,
	uint64_t deadline)
{
	uint64_t sequence;
	uint64_t poll;

	/* Wakes by the deadline, or by the poll at the latest. */
	poll = clock_ticks() + kern_ms_to_ticks(J3_GATE_POLL_MS);
	if (deadline == 0 || deadline > poll)
		deadline = poll;

	/* Sleeps from the sequence read under the lock the condition was looked at under. */
	sequence = waitq_sequence(queue);
	(void)mutex_wait(&j3->lock, queue, sequence, deadline, 0);
}

/*
 * Reports why a begin about to sleep gives up while the commits wait for
 * memory: ENOMEM, or zero to go on.  A page write-back's begin never
 * waits then, since the memory may be waiting for it, and a thread sure to
 * leave waits no longer.  Others wait J3_BEGIN_ENOMEM_MS, or
 * J3_BEGIN_PERSIST_MS for J3_BEGIN_PERSIST, from the later of the begin's
 * start and the shortage's, and a J3_BEGIN_PERSIST begin no longer than
 * its truncate has left, which slept counts.  The shortage lasts until a
 * commit goes through, so a begin that waits out a drain or reservations
 * after memory came back may be refused too.  The journal lock is held.
 */
static int
j3_begin_shortage(
	struct ufs_j3 *j3,
	unsigned flags,
	const struct ufs_j3_op *op,
	uint64_t start,
	uint64_t slept)
{
	uint64_t origin;
	uint64_t bound;

	/* Commits that get memory hold nothing back here. */
	if (j3->short_since == 0)
		return 0;

	/* The memory may be waiting for a write-back's begin, and a thread on its way out waits for none. */
	if ((flags & J3_BEGIN_NOSHORT) != 0)
		return ENOMEM;
	if (signal_fatal_pending(curthread) != SIGNAL_FATAL_NONE)
		return ENOMEM;

	/* A truncate's steps share its wait. */
	bound = J3_BEGIN_ENOMEM_MS;
	if ((flags & J3_BEGIN_PERSIST) != 0) {
		bound = J3_BEGIN_PERSIST_MS;
		if (slept >= op->shortage_left)
			return ENOMEM;
	}

	/* Counts the wait from the later of the two starts. */
	origin = j3->short_since - 1U;
	if (origin < start)
		origin = start;
	if (clock_ticks() - origin >= kern_ms_to_ticks(bound))
		return ENOMEM;

	/* Succeeded: the begin waits on. */
	return 0;
}

/*
 * Sleeps a begin on a queue (j3_gate_sleep), unless the want of memory
 * ends it (j3_begin_shortage): then reports ENOMEM without sleeping.  The
 * ticks slept while the commits wait for memory are added to *slept.  The
 * journal lock is held.
 */
static int
j3_begin_sleep(
	struct ufs_j3 *j3,
	struct wait_queue *queue,
	uint64_t deadline,
	unsigned flags,
	const struct ufs_j3_op *op,
	uint64_t start,
	uint64_t *slept)
{
	uint64_t before;
	int short_before;
	int error;

	error = j3_begin_shortage(j3, flags, op, start, *slept);
	if (error != 0)
		return error;

	before = clock_ticks();
	short_before = 0;
	if (j3->short_since != 0)
		short_before = 1;
	j3_gate_sleep(j3, queue, deadline);
	if (short_before)
		*slept += clock_ticks() - before;

	/* Succeeded: the begin looks again. */
	return 0;
}

/* Finds the operation the current thread has in flight; the journal lock is held. */
static struct ufs_j3_op *
j3_op_find(
	struct ufs_j3 *j3)
{
	struct ufs_j3_op *op;
	struct thread *thread;

	/* Walks the operations in flight for the current thread's. */
	thread = curthread;
	for (op = j3->ops; op != NULL; op = op->next) {
		/* The thread's own operation. */
		if (op->thread == thread)
			return op;
	}

	/* The thread has no operation in flight. */
	return NULL;
}

/* Reads the room the running transaction takes; the journal lock is held. */
static void
j3_used(
	const struct ufs_j3 *j3,
	struct ufs_j3_budget *used)
{
	/* The payload's sectors, the descriptor's ranges, the freed set's blocks, and the lines away. */
	used->sectors = j3->logged_sectors;
	used->ranges = j3->range_count;
	used->freed = j3->freed_count;
	used->lines = buf_reserve_busy(j3->reserve, BUF_RESERVE_OPERATION);
}

/* Puts a waiter at the end of the begins that wait; the journal lock is held. */
static void
j3_waiter_join(
	struct ufs_j3 *j3,
	struct ufs_j3_waiter *waiter)
{
	/* Links it after the last waiter, or as the first. */
	waiter->next = NULL;
	if (j3->admit_tail != NULL)
		j3->admit_tail->next = waiter;
	else
		j3->admit_head = waiter;
	j3->admit_tail = waiter;
}

/*
 * Takes a waiter out of the begins that wait, and wakes the one that comes
 * first after it when it was first; the journal lock is held.
 */
static void
j3_waiter_leave(
	struct ufs_j3 *j3,
	struct ufs_j3_waiter *waiter)
{
	struct ufs_j3_waiter **link;
	struct ufs_j3_waiter *previous;
	int first;

	/* Notes whether it was first, whose budget later begins leave room for. */
	first = 0;
	if (j3->admit_head == waiter)
		first = 1;

	/* Unlinks it, keeping the one before it for the end of the list. */
	previous = NULL;
	for (link = &j3->admit_head; *link != NULL; link = &(*link)->next) {
		if (*link == waiter) {
			*link = waiter->next;
			break;
		}
		previous = *link;
	}
	if (j3->admit_tail == waiter)
		j3->admit_tail = previous;
	waiter->next = NULL;

	/* The next waiter comes first, holding nothing back until it waits for room. */
	if (first) {
		kern_memset(&j3->head_budget, 0, sizeof(j3->head_budget));
		if (j3->admit_head != NULL)
			waitq_wake_all(&j3->admit_head->wake);
	}

	/* A closing gate waits for the last waiter to leave. */
	if (j3->admit_head == NULL && !j3->gate)
		waitq_wake_all(&j3->drain_done);
}

/* Admits an operation, reserving its kind's budget; the journal lock is held. */
static void
j3_op_admit(
	struct ufs_j3 *j3,
	enum ufs_j3_op_kind kind,
	struct ufs_j3_op *op,
	struct thread *thread)
{
	/* Fills the handle with the whole budget of its kind. */
	op->thread = thread;
	op->outer = NULL;
	op->kind = kind;
	op->depth = 1;
	op->left = j3->budget[kind];
	op->active = 1;

	/* Holds the budget back from later begins. */
	j3->reserved.sectors += op->left.sectors;
	j3->reserved.ranges += op->left.ranges;
	j3->reserved.freed += op->left.freed;
	j3->reserved.lines += op->left.lines;

	/* Links the handle among the operations in flight. */
	op->next = j3->ops;
	j3->ops = op;
	j3->ops_active++;
	j3->stats.ops_begun++;
}

/*
 * Admits, on their behalf, as many waiting begins as the room takes, from
 * the first on, and wakes each: a woken waiter has begun and never sleeps
 * again for it.  The first waiter that does not fit stays first, holding
 * its budget back; it is woken to close the transaction itself when even
 * the reservations' return would not make room.  The journal lock is held.
 */
static void
j3_admit_waiters(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct ufs_j3_waiter *waiter;
	struct ufs_j3_budget used;
	struct ufs_j3_budget ahead;
	enum ufs_j3_admit decision;

	/* Nobody is admitted during a drain, after a stop, or once the gate closed. */
	j3 = &ms->j3;
	kern_memset(&ahead, 0, sizeof(ahead));
	while (j3->admit_head != NULL && !j3->drain && j3->gate && j3_writable(ms)) {
		/* Decides on the first waiter's room. */
		waiter = j3->admit_head;
		j3_used(j3, &used);
		decision = j3_gate_decide(&j3->geometry, &used, &j3->reserved, &ahead, &waiter->budget, j3->ops_active);

		/*
		 * A waiter that does not fit decides for itself: it waits, or
		 * closes.  Either way its budget is held back from later begins
		 * until it looks again.
		 */
		if (decision != J3_ADMIT && decision != J3_ADMIT_EMPTY) {
			j3->head_budget = waiter->budget;
			if (decision != J3_ADMIT_WAIT)
				j3_wake_head(j3);
			break;
		}

		/* Begins its operation, takes it off the list, and wakes it. */
		if (decision == J3_ADMIT_EMPTY)
			j3->stats.empty_admit++;
		j3_op_admit(j3, waiter->kind, waiter->op, waiter->thread);
		waiter->admitted = 1;
		j3_waiter_leave(j3, waiter);
		waitq_wake_all(&waiter->wake);
		if (waiter->returning)
			buf_reserve_wake(j3->reserve);
	}

	/* Wakes the first that is left to look at the stop or the closed gate. */
	if (j3->admit_head != NULL && (j3->drain == 0 || !j3->gate || !j3_writable(ms)))
		j3_wake_head(j3);
}

/*
 * Begins a metadata operation of a kind on the batched journal.
 *
 * Without the gate open (no batched journal, or one opening or closing)
 * nothing is reserved and the handle stays inactive.  A thread that has an
 * operation in flight nests in it, so that its writes charge the outer
 * operation.  A stopped volume refuses the begin (EROFS).  Otherwise the
 * begin waits for its turn among the begins that wait, for a closer's
 * drain, and for room: it waits for the operations in flight to give
 * their reservations back when that would make room, and closes the
 * running transaction itself when even that would not.  With the
 * transaction empty and nothing in flight but the lines of the reserve
 * still away, the first waiter sleeps on the reserve for them to return;
 * the sequence it sleeps from is read before the lines are counted, and a
 * change that returns no line (a commit or a stop, another thread's
 * operation) is met by a wake or by the J3_GATE_POLL_MS deadline.  An
 * operation that began holds a mark on the reserve until it ends, so that
 * it takes lines when memory is refused.  J3_BEGIN_TRY reports EAGAIN
 * where the begin would wait.  While the commits wait for memory the begin
 * reports ENOMEM rather than wait on for too long: sooner for an ordinary
 * one, later for J3_BEGIN_PERSIST, and at its first sleep for
 * J3_BEGIN_NOSHORT (j3_begin_shortage).  The caller holds no lock of the
 * volume, but for J3_BEGIN_TRY.
 */
static int
j3_op_begin_flags(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	enum ufs_j3_op_kind kind,
	unsigned flags,
	struct ufs_j3_op *op)
{
	struct ufs_j3 *j3;
	struct ufs_j3_op *outer;
	struct ufs_j3_waiter waiter;
	struct ufs_j3_budget used;
	struct ufs_j3_budget ahead;
	enum ufs_j3_admit decision;
	uint64_t start;
	uint64_t now;
	uint64_t before;
	uint64_t slept;
	uint64_t retry_at;
	uint64_t retry_ms;
	uint64_t observed;
	int short_before;
	int queued;
	int passes;
	int error;

#ifdef KERN_TEST_CHECKPOINTS
	/* A staging held across a begin could wait on an operation that waits for it. */
	if (mutex_owned(&ms->trunc_stage_lock) || mutex_owned(&ms->content_stage_lock) || mutex_owned(&ms->pointer_stage_lock))
		HAL_FATAL("ufs: a journal operation begins with a staging block held");
#endif

	/* Starts with nothing begun. */
	j3 = &ms->j3;
	op->active = 0;
	op->outer = NULL;
	op->next = NULL;

	/* A journal without its gate open charges nothing. */
	if (!j3->gate)
		return 0;

	mutex_lock(&j3->lock);

	/* Looks again under the lock: the gate may have closed meanwhile. */
	if (!j3->gate) {
		mutex_unlock(&j3->lock);
		return 0;
	}

	/*
	 * A thread with an operation in flight nests in it, before the stop is
	 * looked at, so that the operation under way can finish.
	 */
	outer = j3_op_find(j3);
	if (outer != NULL) {
		outer->depth++;
		op->outer = outer;
		op->active = 1;
		j3->stats.nested++;
		mutex_unlock(&j3->lock);
		return 0;
	}

	/* Prepares the waiter this begin may become. */
	start = clock_ticks();
	slept = 0;
	retry_at = 0;
	retry_ms = J3_ROOM_RETRY_MS;
	queued = 0;
	error = 0;
	waiter.next = NULL;
	waiter.thread = curthread;
	waiter.kind = kind;
	waiter.op = op;
	waiter.budget = j3->budget[kind];
	waiter.admitted = 0;
	waiter.returning = 0;
	waitq_init(&waiter.wake, "ufs j3 begin");

	/* Waits for its turn, the drain and room, then begins. */
	for (;;) {
		/* The reserve's sequence before anything is looked at, so that no wake is missed. */
		observed = buf_reserve_sequence(j3->reserve);

		/* A waiter admitted on its behalf has begun, and left the list. */
		if (waiter.admitted) {
			queued = 0;
			break;
		}

		/* A stopped volume begins nothing. */
		if (!j3_writable(ms)) {
			error = EROFS;
			break;
		}

		/* A gate that closed meanwhile charges nothing: the begin leaves uncharged. */
		if (!j3->gate) {
			if (queued)
				j3_waiter_leave(j3, &waiter);
			queued = 0;
			break;
		}

		/* A waiter that is not first sleeps until it comes first. */
		if (queued && j3->admit_head != &waiter) {
			error = j3_begin_sleep(j3, &waiter.wake, 0, flags, op, start, &slept);
			if (error != 0)
				break;
			continue;
		}

		/* A closer draining the operations holds every begin back. */
		if (j3->drain) {
			if ((flags & J3_BEGIN_TRY) != 0) {
				error = EAGAIN;
				break;
			}
			if (!queued) {
				j3_waiter_join(j3, &waiter);
				queued = 1;
				continue;
			}
			error = j3_begin_sleep(j3, &waiter.wake, 0, flags, op, start, &slept);
			if (error != 0)
				break;
			continue;
		}

		/*
		 * Decides on the room; a begin that is not in the list leaves
		 * room for the first waiter's budget.
		 */
		j3_used(j3, &used);
		kern_memset(&ahead, 0, sizeof(ahead));
		if (!queued && j3->admit_head != NULL)
			ahead = j3->head_budget;
		decision = j3_gate_decide(&j3->geometry, &used, &j3->reserved, &ahead, &waiter.budget, j3->ops_active);

		/* Only the first waiter, or a begin with none ahead, takes an empty transaction whole. */
		if ((decision == J3_ADMIT_EMPTY || decision == J3_ADMIT_RETURN) && !queued && j3->admit_head != NULL)
			decision = J3_ADMIT_WAIT;

		/* Begins. */
		if (decision == J3_ADMIT || decision == J3_ADMIT_EMPTY) {
			/* A budget no journal that opens should need is said once. */
			if (decision == J3_ADMIT_EMPTY) {
				j3->stats.empty_admit++;
				if (j3->stats.empty_admit == 1U) {
					kern_logf("ufs: %s: an operation's budget does not fit beside the journal's spare room; it was admitted into an empty transaction\n",
						  mountp->m_disk->d_name);
				}
			}
			if (queued)
				j3_waiter_leave(j3, &waiter);
			j3_op_admit(j3, kind, op, curthread);
			break;
		}

		/* A begin that may not wait gives up here. */
		if ((flags & J3_BEGIN_TRY) != 0) {
			error = EAGAIN;
			break;
		}

		/* A begin with waiters ahead waits behind them. */
		if (!queued) {
			j3_waiter_join(j3, &waiter);
			queued = 1;
			continue;
		}

		/* The first waiter waits for reservations to come back, holding its budget back from later begins. */
		if (decision == J3_ADMIT_WAIT) {
			j3->head_budget = waiter.budget;
			j3->stats.begin_wait_reserve++;
			error = j3_begin_sleep(j3, &waiter.wake, 0, flags, op, start, &slept);
			if (error != 0)
				break;
			continue;
		}

		/*
		 * Lines that are away return without the journal lock: the first
		 * waiter sleeps on the reserve for them, holding its budget back,
		 * and then looks at everything again.  A closed transaction, or one
		 * closing, is committed instead.
		 */
		if (decision == J3_ADMIT_RETURN && !j3->closing && j3->closed_descriptor == NULL) {
			j3->head_budget = waiter.budget;
			j3->stats.begin_wait_return++;
			error = j3_begin_shortage(j3, flags, op, start, slept);
			if (error != 0)
				break;
			before = clock_ticks();
			short_before = 0;
			if (j3->short_since != 0)
				short_before = 1;
			waiter.returning = 1;
			mutex_unlock(&j3->lock);
			buf_reserve_sleep(j3->reserve, observed, clock_ticks() + kern_ms_to_ticks(J3_GATE_POLL_MS));
			mutex_lock(&j3->lock);
			waiter.returning = 0;
			if (short_before)
				slept += clock_ticks() - before;
			continue;
		}

		/*
		 * Nothing short of a commit makes room: closes the transaction,
		 * staying first with its budget held back, so that the begins
		 * that come meanwhile leave it the room the commit makes.
		 */
		j3->head_budget = waiter.budget;

		/* After a commit whose failure passes the next try waits its turn, woken or not. */
		if (retry_at != 0 && clock_ticks() < retry_at) {
			error = j3_begin_sleep(j3, &waiter.wake, retry_at, flags, op, start, &slept);
			if (error != 0)
				break;
			continue;
		}

		j3->stats.begin_wait_room++;
		mutex_unlock(&j3->lock);
		before = clock_ticks();
		error = j3_commit(ms, mountp, J3_COMMIT_ROOM);
		mutex_lock(&j3->lock);

		/*
		 * A commit that could not get memory waited for it, and the begin
		 * may give up.  One the disk was too busy for is waited out as a
		 * slow one is, until the commits go through or their last try
		 * stops the volume.  The next try waits longer than this one did.
		 */
		passes = j3_error_passes(error);
		if (passes) {
			if (error == ENOMEM)
				slept += clock_ticks() - before;
			error = j3_begin_shortage(j3, flags, op, start, slept);
			if (error != 0)
				break;
			retry_at = clock_ticks() + kern_ms_to_ticks(retry_ms);
			retry_ms *= 2U;
			if (retry_ms > J3_ROOM_RETRY_MAX_MS)
				retry_ms = J3_ROOM_RETRY_MAX_MS;
			continue;
		}

		/* Any other failure ends the begin. */
		if (error != 0)
			break;

		/* The commit went through: the begin decides again. */
		retry_at = 0;
		retry_ms = J3_ROOM_RETRY_MS;
	}

	/*
	 * A waiter admitted on its behalf while its own commit failed has
	 * begun all the same: its handle is in flight and is ended by the
	 * caller, and the failure is the next commit's or the stop's to
	 * report.
	 */
	if (error != 0 && waiter.admitted) {
		j3->stats.room_fail_admitted++;
		error = 0;
		queued = 0;
	}

	/* A begin that failed leaves the list. */
	if (error != 0 && queued)
		j3_waiter_leave(j3, &waiter);

	/* A truncate's next step waits only for what this one left. */
	if ((flags & J3_BEGIN_PERSIST) != 0) {
		if (slept > op->shortage_left)
			slept = op->shortage_left;
		op->shortage_left -= slept;
	}

	/* Notes the longest wait. */
	now = kern_ticks_to_us(clock_ticks() - start);
	if (now > j3->stats.begin_wait_max) {
		j3->stats.begin_wait_max = now;
		j3->stats.begin_wait_max_kind = kind;
		j3->stats.begin_wait_max_flags = flags;
	}

	mutex_unlock(&j3->lock);

	/* Reports why the operation could not begin. */
	if (error != 0)
		return error;

	/* An operation in flight may take the reserve's lines from here until it ends. */
	if (op->active)
		buf_reserve_enter(&op->use, j3->reserve, BUF_RESERVE_OPERATION);

	/* Succeeded: the operation is in flight, or nothing is charged. */
	return 0;
}

/* Begins a metadata operation, waiting as long as it has to. */
static int
j3_op_begin(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	enum ufs_j3_op_kind kind,
	struct ufs_j3_op *op)
{
	int error;

	/* An operation that may fail for want of memory before it changed anything. */
	op->soft_fail = 0;
	error = j3_op_begin_flags(ms, mountp, kind, 0, op);

	/* Reports why the operation could not begin. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Begins a metadata operation for a caller that holds the inode's lock:
 * begins at once when it can; otherwise lets the lock go
 * while it waits and takes it again, and reports *relocked so that the
 * caller reads again what the lock protected.  flags are the begin's
 * (J3_BEGIN_NOSHORT for a page write-back's).
 */
static int
j3_op_begin_relock(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	enum ufs_j3_op_kind kind,
	unsigned flags,
	struct ufs_j3_op *op,
	struct inode *inode,
	int *relocked)
{
	int error;

	/* Tries to begin without waiting. */
	*relocked = 0;
	op->soft_fail = 0;
	error = j3_op_begin_flags(ms, mountp, kind, flags | J3_BEGIN_TRY, op);
	if (error != EAGAIN) {
		/* Reports why the operation could not begin. */
		if (error != 0)
			return error;

		/* Succeeded without letting the lock go. */
		return 0;
	}

	/*
	 * Waits with the lock let go, then takes it again; the file is marked
	 * meanwhile, since its I/O lock may be held across the wait.
	 */
	mutex_unlock(&inode->i_lock);
	__atomic_add_fetch(&info(inode)->gate_waiting, 1, __ATOMIC_ACQ_REL);
	error = j3_op_begin_flags(ms, mountp, kind, flags, op);
	__atomic_sub_fetch(&info(inode)->gate_waiting, 1, __ATOMIC_ACQ_REL);
	mutex_lock(&inode->i_lock);
	*relocked = 1;

	/* Reports why the operation could not begin. */
	if (error != 0)
		return error;

	/* Succeeded: the caller reads again what the lock protected. */
	return 0;
}

/*
 * Ends a metadata operation: gives what is left of its reservation back
 * and wakes the first waiter, and the closer once no operation is left.
 * Never waits, so the caller may hold any lock of the volume.
 */
static void
j3_op_end(
	struct ufs_mount_state *ms,
	struct ufs_j3_op *op)
{
	struct ufs_j3 *j3;
	struct ufs_j3_op **link;

	/* A handle that began nothing has nothing to end. */
	if (!op->active)
		return;

	/* The thread's mark on the reserve ends with the operation that set it. */
	if (op->outer == NULL)
		buf_reserve_leave(&op->use);

	j3 = &ms->j3;
	mutex_lock(&j3->lock);

	/* A nested operation only leaves its outer one. */
	if (op->outer != NULL) {
		op->outer->depth--;
		op->active = 0;
		mutex_unlock(&j3->lock);
		return;
	}

	/* Unlinks the handle from the operations in flight. */
	for (link = &j3->ops; *link != NULL; link = &(*link)->next) {
		if (*link == op) {
			*link = op->next;
			break;
		}
	}

	/* Gives back what is left of the reservation. */
	j3->reserved.sectors -= op->left.sectors;
	j3->reserved.ranges -= op->left.ranges;
	j3->reserved.freed -= op->left.freed;
	j3->reserved.lines -= op->left.lines;
	j3->ops_active--;
	op->active = 0;

	/* Wakes the closer once nothing is in flight, and admits the waiters the room now takes. */
	if (j3->ops_active == 0 && j3->drain)
		waitq_wake_all(&j3->op_idle);
	j3_admit_waiters(ms);

	mutex_unlock(&j3->lock);
}

/*
 * Charges a write's new room in the running transaction to the operation
 * the current thread has in flight, and what the operation lacks, or all
 * of a write outside an operation, to the spare room, counting it.  Reports
 * EAGAIN, charging nothing, when the write would take the transaction past
 * its physical room, unless force is set.  The journal lock is held.
 */
static int
j3_charge(
	struct ufs_j3 *j3,
	uint32_t sectors,
	uint32_t ranges,
	uint32_t freed,
	int content,
	int force)
{
	struct ufs_j3_budget physical;
	struct ufs_j3_budget left;
	struct ufs_j3_op *op;
	uint32_t taken_sectors;
	uint32_t taken_ranges;
	uint32_t taken_freed;
	uint32_t extra_sectors;
	uint32_t extra_ranges;
	uint32_t extra_freed;
	int fits_sectors;
	int fits_ranges;
	int fits_freed;

	/* The operation in flight, and what it has left. */
	op = j3_op_find(j3);
	kern_memset(&left, 0, sizeof(left));
	if (op != NULL)
		left = op->left;

	/* Splits each dimension between the operation and the spare room. */
	j3_gate_physical_limit(&j3->geometry, &physical);
	fits_sectors = j3_gate_charge(left.sectors, sectors, j3->logged_sectors, j3->reserved.sectors,
				      physical.sectors, &taken_sectors, &extra_sectors);
	fits_ranges = j3_gate_charge(left.ranges, ranges, j3->range_count, j3->reserved.ranges,
				     physical.ranges, &taken_ranges, &extra_ranges);
	fits_freed = j3_gate_charge(left.freed, freed, j3->freed_count, j3->reserved.freed,
				    physical.freed, &taken_freed, &extra_freed);

	/* A write past the physical room is refused unless forced. */
	if (!force && (!fits_sectors || !fits_ranges || !fits_freed))
		return EAGAIN;

	/* Takes the operation's part from its reservation. */
	if (op != NULL) {
		op->left.sectors -= taken_sectors;
		op->left.ranges -= taken_ranges;
		op->left.freed -= taken_freed;
		j3->reserved.sectors -= taken_sectors;
		j3->reserved.ranges -= taken_ranges;
		j3->reserved.freed -= taken_freed;
	}

	/* Counts a write past a budget or outside an operation, and says so the first time. */
	if (extra_sectors != 0 || extra_ranges != 0 || extra_freed != 0) {
		if (op != NULL) {
			j3->stats.overrun[op->kind]++;
			if (j3->stats.overrun[op->kind] == 1U && j3->mountp != NULL) {
				kern_logf("ufs: %s: an operation of kind %u wrote past its journal budget\n",
					  j3->mountp->m_disk->d_name,
					  (unsigned)op->kind);
			}
		} else if (content) {
			j3->stats.outside_content++;
		} else {
#ifdef KERN_TEST_CHECKPOINTS
			/* The reserved lines are counted for operations alone while the gate is open. */
			if (j3->gate)
				HAL_FATAL("ufs: metadata written to the journal outside an operation");
#endif
			j3->stats.outside_meta++;
			if (j3->stats.outside_meta == 1U && j3->mountp != NULL) {
				kern_logf("ufs: %s: metadata was written to the journal outside an operation\n",
					  j3->mountp->m_disk->d_name);
			}
		}
	}

	/* Succeeded: the write's room is charged. */
	return 0;
}

/*
 * Seals again, after a stop, a commit closed before the stop whose seal
 * failed: it holds whole operations only.  The running transaction is left
 * alone.  Neither lock is held.
 */
static int
j3_reseal_stopped(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	struct ufs_j3 *j3;
	int closed;
	int error;

	/* A volume whose transactions are being discarded seals nothing again. */
	j3 = &ms->j3;
	closed = 0;
	if (j3->read_poisoned)
		return 0;

	/* Takes up the closed transaction under both locks, as a close does. */
	mutex_lock(&ms->lock);
	mutex_lock(&j3->lock);
	if (j3->active && j3->closed_descriptor != NULL && !j3->closing)
		(void)j3_close_transaction(ms, mountp, &closed);
	mutex_unlock(&j3->lock);
	mutex_unlock(&ms->lock);

	/* Seals it with the locks let go; a failure is the stop's to report. */
	error = 0;
	if (closed)
		error = j3_finish_commit(ms, mountp);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: nothing closed is left. */
	return 0;
}

/*
 * Closes the running transaction between operations and seals it.
 *
 * how names the closer: J3_COMMIT_INTERVAL, the flusher's hook, gives way
 * to any other closer or seal; J3_COMMIT_ROOM, a begin without room, goes
 * back to its begin when another closer is at it; J3_COMMIT_SEALED, a sync
 * or an unmount, returns only once what ran before it is sealed;
 * J3_COMMIT_NOSPACE, an allocation short of blocks, does as a sync does.
 * The interval and the sync first write back the new blocks' data, with
 * no lock of the volume.  The closer then stops new begins (drain), waits for
 * the operations in flight to end with no lock of the volume, takes the
 * mount lock and the journal lock, and closes.  A stopped volume closes
 * nothing: a sync only seals again a commit closed before the stop, and
 * reports success; the others report EROFS.  Neither lock is held.
 */
static int
j3_commit(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	enum ufs_j3_commit_how how)
{
	struct ufs_j3 *j3;
	uint64_t start;
	uint64_t waited;
	uint64_t deadline;
	uint64_t sequence;
	unsigned kind;
	int sealed;
	int stopped;
	int closed;
	int resealed;
	int error;

	/*
	 * The closer the transaction it closes is counted by.  An allocation
	 * short of blocks (NOSPACE) commits as a sync does, but writes no
	 * data back first: it may come from the page cache's own write-back.
	 */
	kind = J3_CLOSE_SEALED;
	if (how == J3_COMMIT_INTERVAL)
		kind = J3_CLOSE_INTERVAL;
	else if (how == J3_COMMIT_ROOM)
		kind = J3_CLOSE_ROOM;
	else if (how == J3_COMMIT_NOSPACE)
		kind = J3_CLOSE_OTHER;
	sealed = 0;
	if (how == J3_COMMIT_SEALED || how == J3_COMMIT_NOSPACE)
		sealed = 1;
	deadline = 0;

	/* Writes the new blocks' data back first, so that the seal finds it there. */
	j3 = &ms->j3;
	if (how == J3_COMMIT_INTERVAL)
		j3_ordered_write(ms, mountp, 0);
	else if (how == J3_COMMIT_SEALED)
		j3_ordered_write(ms, mountp, 1);

	/* Closes and seals until the transaction that ran before the call is sealed. */
	for (;;) {
		mutex_lock(&j3->lock);

		/* Waits its turn: a seal or another closer under way. */
		for (;;) {
			/* A journal out of service has nothing to close. */
			if (!j3->active) {
				mutex_unlock(&j3->lock);
				return 0;
			}

			/* A stopped volume closes nothing. */
			if (!j3_writable(ms)) {
				mutex_unlock(&j3->lock);
				if (!sealed)
					return EROFS;
				j3_reseal_stopped(ms, mountp);

				/* Succeeded: the stop was reported when it came. */
				return 0;
			}

			/*
			 * A closer inside an operation would wait for itself: it
			 * closes nothing.  A begin admitted on its behalf while it
			 * closed comes here; a sync inside an operation would report
			 * durable what is not, and says so once.
			 */
			if (j3_op_find(j3) != NULL) {
				j3->stats.closer_in_op++;
				if (how == J3_COMMIT_SEALED && j3->stats.closer_in_op_sealed++ == 0) {
					kern_logf("ufs: %s: a sync inside a metadata operation could not commit it\n",
						  mountp->m_disk->d_name);
				}
				mutex_unlock(&j3->lock);
				return 0;
			}

			/*
			 * A seal under way: the interval waits a little for it to
			 * end, so that the running transaction does not grow until a
			 * begin runs short of room, and otherwise leaves the commit
			 * to the next interval.
			 */
			if (j3->closing) {
				if (how == J3_COMMIT_INTERVAL) {
					if (deadline == 0)
						deadline = clock_ticks() + kern_ms_to_ticks(J3_INTERVAL_SEAL_WAIT_MS);
					if (clock_ticks() >= deadline) {
						j3->stats.interval_skip_closing++;
						mutex_unlock(&j3->lock);
						return 0;
					}
					sequence = waitq_sequence(&j3->commit_idle);
					(void)mutex_wait(&j3->lock, &j3->commit_idle, sequence, deadline, 0);
					if (!j3->closing)
						j3->stats.interval_seal_waits++;
					continue;
				}
				j3_commit_wait(j3);
				continue;
			}

			/* Another closer: the interval and a begin give way, a sync waits. */
			if (j3->drain) {
				if (!sealed) {
					if (how == J3_COMMIT_INTERVAL)
						j3->stats.interval_skip_drain++;
					mutex_unlock(&j3->lock);
					return 0;
				}
				j3_gate_sleep(j3, &j3->drain_done, 0);
				continue;
			}
			break;
		}

		/* Holds new begins back and waits for the operations in flight to end. */
		j3->drain = 1;
		j3->closer = curthread;
		j3->stats.drains++;
		start = clock_ticks();
		while (j3->ops_active != 0 && j3_writable(ms))
			j3_gate_sleep(j3, &j3->op_idle, 0);
		waited = kern_ticks_to_us(clock_ticks() - start);
		if (waited > j3->stats.drain_wait_max)
			j3->stats.drain_wait_max = waited;
		mutex_unlock(&j3->lock);

		/*
		 * Takes the mount lock and the journal lock, lowest first, and
		 * looks again at the stop and at a seal a commit in place
		 * started meanwhile, which is waited out with both let go.
		 */
		stopped = 0;
		for (;;) {
			mutex_lock(&ms->lock);
			mutex_lock(&j3->lock);
			if (!j3_writable(ms)) {
				stopped = 1;
				break;
			}
			if (!j3->closing)
				break;
			mutex_unlock(&j3->lock);
			mutex_unlock(&ms->lock);
			mutex_lock(&j3->lock);
			j3_commit_wait(j3);
			mutex_unlock(&j3->lock);
		}

		/* Closes the running transaction, or takes up a seal that failed. */
		closed = 0;
		resealed = 0;
		error = 0;
		if (!stopped) {
			if (j3->closed_descriptor != NULL)
				resealed = 1;
			j3->close_kind = kind;
			error = j3_close_transaction(ms, mountp, &closed);
			j3->close_kind = J3_CLOSE_OTHER;
		}

		/* Lets the closers that wait go on, and admits the waiters into the next transaction. */
		j3->drain = 0;
		j3->closer = NULL;
		waitq_wake_all(&j3->drain_done);
		j3_admit_waiters(ms);
		mutex_unlock(&j3->lock);
		mutex_unlock(&ms->lock);

		/* A stop that came during the drain: a sync seals again what was closed before it. */
		if (stopped) {
			if (!sealed)
				return EROFS;
			j3_reseal_stopped(ms, mountp);

			/* Succeeded: the stop was reported when it came. */
			return 0;
		}

		/* Reports why the transaction could not be closed. */
		if (error != 0)
			return error;

		/* Seals the closed transaction with the locks let go. */
		if (closed) {
			error = j3_finish_commit(ms, mountp);
			if (error != 0)
				return error;
		}

		/* A seal taken up again leaves the running transaction still to close. */
		if (!resealed || how == J3_COMMIT_INTERVAL)
			break;
	}

	/* Succeeded: the transaction that ran before the call is sealed. */
	return 0;
}

/*
 * Makes room for an allocation that found no free block while the journal
 * holds blocks back as freed by commits not yet durable: waits a while
 * for the reclaim worker to end the entries queued or under way when it was
 * called (not the ones queued after) and to free blocks past the ends of
 * files it holds, then, when any block is held back or it waited, commits
 * once (J3_COMMIT_NOSPACE), whose seal gives the held blocks back.  Reports
 * 1 when the caller should try once more, else 0.  The caller holds no
 * operation and no lock of the volume.
 */
static int
j3_retry_nospace(
	struct ufs_mount_state *ms,
	struct mount *mountp)
{
	struct ufs_j3 *j3;
	uint64_t target;
	uint64_t tail_blocks;
	uint64_t deadline;
	unsigned pending;
	unsigned entries;
	int waited;
	int error;

	/* Only a journal in service with its gate open holds blocks back. */
	j3 = &ms->j3;
	if (!j3->gate || !j3_writable(ms))
		return 0;
	mutex_lock(&j3->lock);

	/* A caller inside an operation would wait for itself: no retry. */
	if (!j3->active || j3_op_find(j3) != NULL) {
		mutex_unlock(&j3->lock);
		return 0;
	}

	/* The entry the worker took off the queue may have freed nothing yet, and counts with the queued ones. */
	entries = j3->reclaim_count;
	if (j3->reclaim_running)
		entries++;

	/* Waits for the worker to end those entries and to free past files' ends, for a while. */
	waited = 0;
	if (j3->worker != NULL && (entries != 0 || (j3->tail_count != 0 && !j3->tail_hold))) {
		target = j3->reclaim_generation + entries;
		tail_blocks = j3->stats.tail_blocks;

		/* An earlier round that freed nothing must not end this wait at once. */
		j3->tail_stalled = 0;
		j3->tail_retry_at = 0;
		waitq_wake_all(&j3->reclaim_wake);

		deadline = clock_ticks() + kern_ms_to_ticks(J3_NOSPACE_WAIT_MS);
		while ((j3->reclaim_generation < target ||
			(j3->tail_count != 0 && !j3->tail_stalled && !j3->tail_hold &&
			 j3->stats.tail_blocks - tail_blocks < J3_NOSPACE_TAIL_BLOCKS)) &&
		       j3->worker != NULL &&
		       !j3->reclaim_stop &&
		       j3_writable(ms) &&
		       clock_ticks() < deadline)
			j3_gate_sleep(j3, &j3->reclaim_idle, deadline);
		j3->stats.enospc_wait++;
		if (entries != 0 || j3->stats.tail_blocks != tail_blocks)
			waited = 1;
	}

	/* Nothing held back and nothing reclaimed: the volume is full. */
	pending = j3->freed_count + j3->closed_freed_count;
	if (pending == 0 && !waited) {
		mutex_unlock(&j3->lock);
		return 0;
	}
	j3->stats.enospc_retry++;
	mutex_unlock(&j3->lock);

	/* Commits once, so that the blocks held back are free again. */
	error = j3_commit(ms, mountp, J3_COMMIT_NOSPACE);
	if (error != 0)
		return 0;

	/* Succeeded: the caller tries once more. */
	return 1;
}

/*
 * The entries of the namespace and of the attributes that may allocate:
 * each runs once more when it found no free block and the journal could
 * give blocks back (j3_retry_nospace).  A failed entry leaves nothing
 * behind, so it can run again.
 */
static int
ufs_create_retry(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	error = ufs_create(directory, name, request, result);
	if (error == ENOSPC && j3_retry_nospace(state(directory->i_mount), directory->i_mount))
		error = ufs_create(directory, name, request, result);

	/* Reports how the creation went. */
	return error;
}

static int
ufs_mkdir_retry(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	error = ufs_mkdir(directory, name, request, result);
	if (error == ENOSPC && j3_retry_nospace(state(directory->i_mount), directory->i_mount))
		error = ufs_mkdir(directory, name, request, result);

	/* Reports how the creation went. */
	return error;
}

static int
ufs_mknod_retry(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	error = ufs_mknod(directory, name, request, result);
	if (error == ENOSPC && j3_retry_nospace(state(directory->i_mount), directory->i_mount))
		error = ufs_mknod(directory, name, request, result);

	/* Reports how the creation went. */
	return error;
}

static int
ufs_symlink_retry(
	struct inode *directory,
	const struct componentname *name,
	const char *target,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	error = ufs_symlink(directory, name, target, request, result);
	if (error == ENOSPC && j3_retry_nospace(state(directory->i_mount), directory->i_mount))
		error = ufs_symlink(directory, name, target, request, result);

	/* Reports how the creation went. */
	return error;
}

static int
ufs_link_retry(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target)
{
	int error;

	error = ufs_link(directory, name, target);
	if (error == ENOSPC && j3_retry_nospace(state(directory->i_mount), directory->i_mount))
		error = ufs_link(directory, name, target);

	/* Reports how the link went. */
	return error;
}

static int
ufs_rename_retry(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	unsigned flags)
{
	int error;

	error = ufs_rename(old_directory, old_name, new_directory, new_name, flags);
	if (error == ENOSPC && j3_retry_nospace(state(new_directory->i_mount), new_directory->i_mount))
		error = ufs_rename(old_directory, old_name, new_directory, new_name, flags);

	/* Reports how the rename went. */
	return error;
}

static int
ufs_setxattr_retry(
	struct inode *inode,
	const char *name,
	const void *value,
	size_t size,
	unsigned flags)
{
	int error;

	error = ufs_setxattr(inode, name, value, size, flags);
	if (error == ENOSPC && j3_retry_nospace(state(inode->i_mount), inode->i_mount))
		error = ufs_setxattr(inode, name, value, size, flags);

	/* Reports how the attribute's write went. */
	return error;
}

/* Commits on the flusher's interval, between operations. */
static void
j3_hook(
	void *argument)
{
	struct ufs_mount_state *ms;
	struct mount *mountp;
	struct ufs_j3 *j3;
	int due;

	/* The mount the hook was registered for; none once the journal is going out of service. */
	ms = argument;
	j3 = &ms->j3;
	mountp = j3->mountp;
	if (mountp == NULL)
		return;

	/*
	 * Gives a slow device the time it needs between commits: a commit
	 * that took long is followed by an interval several times as long, so
	 * that the device is not kept busy by the journal alone.
	 */
	due = 1;
	mutex_lock(&j3->lock);
	if (j3->pace_valid)
		due = j3_pace_due(kern_ticks_to_us(clock_ticks() - j3->pace_end_ticks), j3->pace_last_us);
	if (!due)
		j3->stats.interval_skip_pace++;
	mutex_unlock(&j3->lock);
	if (!due)
		return;

	/* Closes and seals the running transaction unless another closer or seal is at it. */
	(void)j3_commit(ms, mountp, J3_COMMIT_INTERVAL);
}

/* Reads the superblock sector that holds the locator and the request. */
static int
j3_super_read(
	struct mount *mountp,
	uint8_t sector[SECTOR_SIZE])
{
	uint64_t lba;
	int error;

	/* Both live in the superblock's spare words, in one sector. */
	lba = (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) / SECTOR_SIZE;
	error = observed_disk_read(mountp->m_disk, lba, 1, sector);
	if (error != 0)
		return error;

	/* Succeeded: the sector is read. */
	return 0;
}

/* Parses the locator; reports whether the volume names a journal header. */
static int
j3_locator_parse(
	const uint8_t sector[SECTOR_SIZE],
	uint64_t *fragment,
	uint64_t *nonce)
{
	const uint8_t *locator;
	uint32_t word;
	uint32_t sum;

	/* Finds the locator in the sector. */
	locator = sector + (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) % SECTOR_SIZE;

	/* A locator names its kind first; a volume that never had one has zeroes. */
	word = get32(locator);
	if (word != J3_LOCATOR_MAGIC)
		return 0;

	/* Only this version's locator is understood. */
	word = get32(locator + 4);
	if (word != J3_VERSION)
		return 0;

	/* A locator whose checksum fails was not completely written. */
	word = get32(locator + 24);
	sum = checksum(locator, 24);
	if (word != sum)
		return 0;

	/* Takes the header's fragment and the journal's identity. */
	*fragment = get64(locator + 8);
	*nonce = get64(locator + 16);

	/* Succeeded: the volume names a journal. */
	return 1;
}

/* Parses the size mkfs recorded; reports whether there is a record. */
static int
j3_request_parse(
	const uint8_t sector[SECTOR_SIZE],
	uint32_t *mib)
{
	const uint8_t *request;
	uint32_t word;
	uint32_t sum;

	/* Finds the record in the sector. */
	request = sector + (UFS_SBLOCK_OFFSET + J3_REQUEST_OFFSET) % SECTOR_SIZE;

	/* A record names its kind first; an older volume has none. */
	word = get32(request);
	if (word != J3_REQUEST_MAGIC)
		return 0;

	/* Only this version's record is understood. */
	word = get32(request + 4);
	if (word != J3_REQUEST_VERSION)
		return 0;

	/* A record whose checksum fails is not trusted. */
	word = get32(request + 12);
	sum = checksum(request, 12);
	if (word != sum)
		return 0;

	/* Takes the size, no more than the largest journal. */
	*mib = get32(request + 8);
	if (*mib > J3_MAX_MIB)
		*mib = J3_MAX_MIB;

	/* Succeeded: the volume carries a record. */
	return 1;
}

/*
 * Checks a header block against the journal the locator names and the
 * block size of the mount, and reports how many extents it lists.
 */
static int
j3_header_check(
	const uint8_t *header,
	uint64_t nonce,
	uint32_t block_sectors,
	uint32_t block_bytes,
	uint32_t *count)
{
	uint64_t identity;
	uint32_t word;
	uint32_t sum;
	uint32_t extents;

	/* A header names its kind and version first. */
	word = get32(header);
	if (word != J3_HEADER_MAGIC)
		return EINVAL;
	word = get32(header + 4);
	if (word != J3_VERSION)
		return EINVAL;

	/* It belongs to the journal the locator names. */
	identity = get64(header + 8);
	if (identity != nonce)
		return EINVAL;

	/* Its fixed words are as they were written. */
	word = get32(header + 52);
	sum = checksum(header, 52);
	if (word != sum)
		return EINVAL;

	/* Its blocks, and the header itself, are one block of this volume. */
	word = get32(header + 40);
	if (word != block_sectors)
		return EINVAL;
	word = get32(header + 44);
	if (word != block_sectors)
		return EINVAL;

	/* It lists at least one extent, and no more than its block holds. */
	extents = get32(header + 36);
	if (extents == 0)
		return EINVAL;
	if (J3_HEADER_FIXED + (uint64_t)extents * J3_EXTENT_ENTRY > block_bytes)
		return EINVAL;

	/* Its extent list is as it was written. */
	word = get32(header + 48);
	sum = checksum(header + J3_HEADER_FIXED, (size_t)J3_EXTENT_ENTRY * extents);
	if (word != sum)
		return EINVAL;

	/* Succeeded: reports the number of extents. */
	*count = extents;
	return 0;
}

/*
 * Takes the extents a checked header lists, numbering the file's sectors
 * as it goes, and reports how many sectors they cover.
 */
static int
j3_extents_read(
	struct mount *mountp,
	struct ufs_j3 *j3,
	const uint8_t *header,
	uint32_t count,
	uint64_t *total)
{
	struct ufs_j3_extent *extent;
	const uint8_t *entry;
	uint64_t file_sector;
	uint64_t disk_sectors;
	uint32_t n;

	/* Takes the table of extents. */
	j3->extents = kern_malloc(sizeof(struct ufs_j3_extent) * count);
	if (j3->extents == NULL)
		return ENOMEM;

	/* Reads each extent: its first disk sector and its length. */
	disk_sectors = ufs_disk_sectors(mountp->m_disk);
	file_sector = 0;
	for (n = 0; n < count; n++) {
		extent = &j3->extents[n];
		entry = header + J3_HEADER_FIXED + J3_EXTENT_ENTRY * n;
		extent->file_sector = file_sector;
		extent->lba = get64(entry);
		extent->count = get32(entry + 8);

		/* An empty extent, or one past the end of the disk, is not the journal's. */
		if (extent->count == 0)
			return EINVAL;
		if (extent->lba + extent->count > disk_sectors)
			return EINVAL;

		/* The next extent continues the file. */
		file_sector += extent->count;
	}

	/* Succeeded: reports the sectors the extents cover. */
	*total = file_sector;
	return 0;
}

/*
 * Loads the journal's header: its identity, what was applied, and the
 * extents of its file.
 */
static int
j3_load(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t fragment,
	uint64_t nonce)
{
	struct ufs_j3 *j3;
	uint8_t *header;
	uint64_t covered;
	uint32_t block_sectors;
	uint32_t count;
	uint32_t slot_sectors;
	uint32_t mark;
	int error;

	/* Takes a buffer for the first block of the file, which is the header. */
	j3 = &ms->j3;
	block_sectors = ms->super.bsize / SECTOR_SIZE;
	header = kern_malloc(ms->super.bsize);
	if (header == NULL)
		return ENOMEM;

	/* Reads the header where the locator says it is. */
	error = observed_disk_read(mountp->m_disk, fragment << ms->super.fsbtodb, block_sectors, header);

	/* Checks that it is the named journal's header, laid out for this volume. */
	count = 0;
	if (error == 0)
		error = j3_header_check(header, nonce, block_sectors, ms->super.bsize, &count);

	/* Takes the extents it lists. */
	covered = 0;
	if (error == 0)
		error = j3_extents_read(mountp, j3, header, count, &covered);

	/* Takes the journal's identity, its progress and its size. */
	if (error == 0) {
		j3->extent_count = count;
		j3->header_fragment = fragment;
		j3->nonce = nonce;
		j3->applied = get64(header + 16);
		j3->total_sectors = get64(header + 24);
		j3->block_sectors = block_sectors;
		j3->header_sectors = block_sectors;
		j3->sequence = j3->applied + 1U;

		/* Takes the mark of a slot the disk refused a write of. */
		mark = get32(header + J3_HEADER_MARK);
		j3->refused = 0;
		if (mark == J3_HEADER_REFUSED)
			j3->refused = 1;
	}

	/* The extents cover exactly the sectors the journal has. */
	if (error == 0 && covered != j3->total_sectors)
		error = EINVAL;

	/* Lays the slots out. */
	if (error == 0)
		error = j3_geometry(j3);

	/* The slots are as the header recorded them. */
	slot_sectors = get32(header + 32);
	if (error == 0 && j3->slot_sectors != slot_sectors)
		error = EINVAL;

	/* Gives the header block back. */
	kern_free(header);

	/* A header that does not hold together keeps no extents. */
	if (error != 0) {
		kern_free(j3->extents);
		j3->extents = NULL;
		j3->extent_count = 0;
		return error;
	}

	/* Succeeded: the journal is loaded. */
	return 0;
}

/*
 * Reads one slot's commit record; reports its sequence when it seals a
 * commit of this journal, else zero.
 */
static uint64_t
j3_slot_sequence(
	struct mount *mountp,
	struct ufs_j3 *j3,
	unsigned slot,
	uint32_t *desc_sectors,
	uint32_t *desc_sum)
{
	uint8_t commit[SECTOR_SIZE];
	uint64_t base;
	uint64_t value;
	uint32_t word;
	uint32_t sum;
	int error;

	/* Reads the record at the end of the slot; an unreadable one seals nothing. */
	base = j3->header_sectors + (uint64_t)slot * j3->slot_sectors;
	error = j3_io(mountp, j3, base + j3->slot_sectors - 1U, 1, commit, 0);
	if (error != 0)
		return 0;

	/* A record names its kind and version first; a cleared one has zeroes. */
	word = get32(commit);
	if (word != J3_COMMIT_MAGIC)
		return 0;
	word = get32(commit + 4);
	if (word != J3_VERSION)
		return 0;

	/* It belongs to this journal, not to a former one in the same blocks. */
	value = get64(commit + 16);
	if (value != j3->nonce)
		return 0;

	/* It was completely written. */
	word = get32(commit + 32);
	sum = checksum(commit, 32);
	if (word != sum)
		return 0;

	/* Its sequence picks this slot. */
	value = get64(commit + 8);
	if ((value & 1U) != slot)
		return 0;

	/* Takes the size and the checksum of the descriptor the record seals. */
	*desc_sectors = get32(commit + 28);
	*desc_sum = get32(commit + 24);

	/* Succeeded: reports the sequence the record seals. */
	return value;
}

/*
 * Checks that a descriptor is the one a commit record sealed, and reports
 * how many ranges it lists.
 */
static int
j3_descriptor_check(
	const struct ufs_j3 *j3,
	const uint8_t *descriptor,
	uint32_t desc_sectors,
	uint64_t sequence,
	uint32_t desc_sum,
	uint32_t *entries)
{
	uint64_t value;
	uint32_t word;
	uint32_t sum;
	uint32_t count;

	/* A descriptor names its kind first. */
	word = get32(descriptor);
	if (word != J3_DESC_MAGIC)
		return EINVAL;

	/* It belongs to the sealed transaction of this journal. */
	value = get64(descriptor + 8);
	if (value != sequence)
		return EINVAL;
	value = get64(descriptor + 16);
	if (value != j3->nonce)
		return EINVAL;

	/* Its fixed words are as written, and the record sealed that checksum. */
	word = get32(descriptor + 40);
	sum = checksum(descriptor, 40);
	if (word != sum)
		return EINVAL;
	if (word != desc_sum)
		return EINVAL;

	/* Its list of ranges fits in its sectors and is as it was written. */
	count = get32(descriptor + 24);
	if (J3_DESC_HEADER + (uint64_t)count * J3_DESC_ENTRY > (uint64_t)desc_sectors * SECTOR_SIZE)
		return EINVAL;
	word = get32(descriptor + 36);
	sum = checksum(descriptor + J3_DESC_HEADER, (size_t)count * J3_DESC_ENTRY);
	if (word != sum)
		return EINVAL;

	/* Succeeded: reports the number of ranges. */
	*entries = count;
	return 0;
}

/* Sums a range's payload in the journal the way the commit summed it. */
static int
j3_payload_sum(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint64_t cursor,
	uint32_t count,
	uint8_t *payload,
	uint32_t *sum)
{
	uint32_t done;
	uint32_t amount;
	uint32_t chunk_sum;
	int error;

	/* Reads the payload through the buffer in chunks. */
	*sum = 0;
	for (done = 0; done < count; done += amount) {
		/* Takes no more than the buffer holds. */
		amount = count - done;
		if (amount > J3_STAGING_SECTORS)
			amount = J3_STAGING_SECTORS;

		/* Reads the chunk from the slot. */
		error = j3_io(mountp, j3, cursor + done, amount, payload, 0);
		if (error != 0)
			return error;

		/* Folds the chunk into the range's sum. */
		chunk_sum = checksum(payload, (size_t)amount * SECTOR_SIZE);
		*sum = (*sum * 16777619U) ^ chunk_sum;
	}

	/* Succeeded: reports the sum. */
	return 0;
}

/* Copies a range's payload from the journal to its home. */
static int
j3_payload_home(
	struct mount *mountp,
	struct ufs_j3 *j3,
	uint64_t cursor,
	uint64_t lba,
	uint32_t count,
	uint8_t *payload)
{
	uint32_t done;
	uint32_t amount;
	int error;

	/* Copies the payload through the buffer in chunks. */
	for (done = 0; done < count; done += amount) {
		/* Takes no more than the buffer holds. */
		amount = count - done;
		if (amount > J3_STAGING_SECTORS)
			amount = J3_STAGING_SECTORS;

		/* Reads the chunk from the slot. */
		error = j3_io(mountp, j3, cursor + done, amount, payload, 0);
		if (error != 0)
			return error;

		/* Writes it home. */
		error = disk_sector_transfer(mountp->m_disk, lba + done, amount, payload, 1, 0, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the range is home. */
	return 0;
}

/*
 * Applies the ranges a checked descriptor lists: checks every payload
 * against its sum before writing any, then writes each range home and
 * makes the homes durable.
 */
static int
j3_payload_apply(
	struct mount *mountp,
	struct ufs_j3 *j3,
	const uint8_t *descriptor,
	uint32_t entries,
	uint64_t first,
	uint8_t *payload)
{
	const uint8_t *entry;
	uint64_t cursor;
	uint64_t lba;
	uint32_t count;
	uint32_t sum;
	uint32_t stored;
	uint32_t n;
	int error;

	/* Checks each payload, in the order the commit wrote them. */
	cursor = first;
	for (n = 0; n < entries; n++) {
		/* Sums the range's payload. */
		entry = descriptor + J3_DESC_HEADER + J3_DESC_ENTRY * n;
		count = get32(entry + 8);
		error = j3_payload_sum(mountp, j3, cursor, count, payload, &sum);
		if (error != 0)
			return error;

		/* A payload that does not match its sum was not completely written. */
		stored = get32(entry + 12);
		if (sum != stored)
			return EINVAL;

		/* The next payload follows this one. */
		cursor += count;
	}

	/* Writes each range home. */
	cursor = first;
	for (n = 0; n < entries; n++) {
		/* Copies the range's payload to the home it lists. */
		entry = descriptor + J3_DESC_HEADER + J3_DESC_ENTRY * n;
		lba = get64(entry);
		count = get32(entry + 8);
		error = j3_payload_home(mountp, j3, cursor, lba, count, payload);
		if (error != 0)
			return error;

		/* The next payload follows this one. */
		cursor += count;
	}

	/* Makes the homes durable; what an earlier flush lost does not keep a mount from reading. */
	error = disk_sync_device(mountp->m_disk);
	if (error != 0)
		return error;

	/* Succeeded: the transaction is home. */
	return 0;
}

/*
 * Applies the transaction a slot's commit record seals: reads and checks
 * its descriptor, then applies its ranges.
 */
static int
j3_replay_slot(
	struct mount *mountp,
	struct ufs_j3 *j3,
	unsigned slot,
	uint64_t sequence,
	uint32_t desc_sectors,
	uint32_t desc_sum)
{
	uint8_t *descriptor;
	uint8_t *payload;
	uint64_t base;
	uint32_t entries;
	int error;

	/* Takes a buffer for the descriptor. */
	descriptor = kern_malloc((size_t)desc_sectors * SECTOR_SIZE);
	if (descriptor == NULL)
		return ENOMEM;

	/* Takes the buffer the payload passes through. */
	payload = kern_malloc((size_t)J3_STAGING_SECTORS * SECTOR_SIZE);
	if (payload == NULL) {
		kern_free(descriptor);
		return ENOMEM;
	}

	/* Reads the descriptor at the head of the slot. */
	base = j3->header_sectors + (uint64_t)slot * j3->slot_sectors;
	error = j3_io(mountp, j3, base, desc_sectors, descriptor, 0);

	/* Checks that it is the descriptor the record sealed. */
	entries = 0;
	if (error == 0)
		error = j3_descriptor_check(j3, descriptor, desc_sectors, sequence, desc_sum, &entries);

	/* Applies the ranges it lists, whose payloads follow it. */
	if (error == 0)
		error = j3_payload_apply(mountp, j3, descriptor, entries, base + desc_sectors, payload);

	/* Gives the buffers back, applied or not. */
	kern_free(descriptor);
	kern_free(payload);

	/* Reports why the transaction could not be applied. */
	if (error != 0)
		return error;

	/* Succeeded: the transaction is home. */
	return 0;
}

/*
 * Applies the transaction a slot's commit record seals, after checking
 * that the record names a descriptor a commit could have written.
 * Returns 0, EINVAL when the record, its descriptor or its payload do not
 * agree (the commit did not finish), or the I/O's error.
 */
static int
j3_replay_sealed(
	struct mount *mountp,
	struct ufs_j3 *j3,
	unsigned slot,
	uint64_t sequence,
	uint32_t desc_sectors,
	uint32_t desc_sum)
{
	int error;

	/* Refuses a record naming a descriptor no commit could have written. */
	if (desc_sectors == 0)
		return EINVAL;
	if (desc_sectors > j3->desc_sectors_max)
		return EINVAL;

	/* Applies the transaction. */
	error = j3_replay_slot(mountp, j3, slot, sequence, desc_sectors, desc_sum);
	if (error != 0)
		return error;

	/* Succeeded: the transaction is home. */
	return 0;
}

/*
 * Finds the journal the superblock names and applies its newest commit that
 * is not yet applied.  A volume whose journal cannot be found or read goes
 * on as one without a journal; the mount makes a new one.
 */
static int
j3_replay(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	uint8_t sector[SECTOR_SIZE];
	uint64_t fragment;
	uint64_t nonce;
	uint64_t sequence[2];
	uint32_t desc_sectors[2];
	uint32_t desc_sum[2];
	unsigned slot;
	unsigned other;
	int named;
	int error;

	/* Reads the locator. */
	j3 = &ms->j3;
	error = j3_super_read(mountp, sector);
	if (error != 0)
		return error;

	/* A volume whose superblock names no journal has nothing to apply. */
	named = j3_locator_parse(sector, &fragment, &nonce);
	if (!named)
		return 0;

	/* Loads the journal; one that does not hold together is made again. */
	error = j3_load(mountp, ms, fragment, nonce);
	if (error == EINVAL) {
		kern_logf("ufs: %s: the batched journal's header does not hold together; it is not replayed and a new journal is made\n", mountp->m_disk->d_name);
		return 0;
	}
	if (error != 0)
		return error;

	/* The volume has a journal. */
	j3->present = 1;

	/* Reads both slots' commit records; a slot that seals nothing reports zero. */
	sequence[0] = j3_slot_sequence(mountp, j3, 0, &desc_sectors[0], &desc_sum[0]);
	sequence[1] = j3_slot_sequence(mountp, j3, 1, &desc_sectors[1], &desc_sum[1]);

	/* Picks the newer of the two. */
	slot = 0;
	if (sequence[1] > sequence[0])
		slot = 1;

	/* Numbers the next transaction after anything either slot holds. */
	if (sequence[slot] >= j3->sequence)
		j3->sequence = sequence[slot] + 1U;

	/* A commit the header records as applied is already home. */
	if (sequence[slot] <= j3->applied)
		return 0;

	/* A read-only disk cannot take the transaction home. */
	if ((mountp->m_disk->d_flags & DISK_READ_ONLY) != 0)
		return EROFS;

	/* Applies the transaction. */
	error = j3_replay_sealed(mountp, j3, slot, sequence[slot], desc_sectors[slot], desc_sum[slot]);

	/*
	 * A record whose descriptor or payload does not match it seals a
	 * commit that did not finish: its record reached the device and the
	 * rest did not.  Such a commit never completed, so nothing waited on
	 * it, and its homes were never written (they are written after the
	 * seal).  It is dropped, and the volume is as the commit before it
	 * left it: that one is applied when the other slot still holds it
	 * unapplied (BUG-312: the mount failed instead).
	 */
	if (error == EINVAL) {
		other = slot ^ 1U;
		kern_logf("ufs: %s: the batched journal's newest commit %llu (slot %u) did not finish (its descriptor or payload does not match its record); it is dropped\n",
			  mountp->m_disk->d_name,
			  (unsigned long long)sequence[slot],
			  slot);
		error = 0;
		slot = other;
		if (sequence[other] <= j3->applied)
			return 0;

		/* The commit before it, which its home writes never followed. */
		kern_logf("ufs: %s: the batched journal's commit %llu (slot %u) before it is applied instead\n",
			  mountp->m_disk->d_name,
			  (unsigned long long)sequence[other],
			  other);
		error = j3_replay_sealed(mountp, j3, other, sequence[other], desc_sectors[other], desc_sum[other]);
	}

	/* A commit that could not be applied fails the mount. */
	if (error != 0) {
		kern_logf("ufs: %s: the batched journal's commit %llu (slot %u) could not be applied (error %d)\n",
			  mountp->m_disk->d_name,
			  (unsigned long long)sequence[slot],
			  slot,
			  error);
		return error;
	}

	/* Records the transaction as applied, durably. */
	j3->applied = sequence[slot];
	error = j3_write_header(mountp, j3);
	if (error != 0)
		return error;
	error = disk_sync_device(mountp->m_disk);
	if (error != 0)
		return error;

	/* Succeeded: the volume holds the newest committed transaction. */
	return 0;
}

/*
 * Picks the journal's size in sectors: what mkfs recorded, or else the
 * ext4 default for the volume's size, capped at J3_DEFAULT_MAX_MIB.
 * Either is kept to an eighth of the room the journal may take: the free
 * space, with extra_blocks more, plus what the journal already holds.
 * *target is the size before the room limits it, *sectors after; zero
 * means no journal.  Returns ENOMEM when the size mkfs recorded could not
 * be read for want of memory: the answer must not fall to none because of
 * it.
 */
static int
j3_wanted_sectors(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t extra_blocks,
	uint64_t *target,
	uint64_t *sectors)
{
	uint8_t sector[SECTOR_SIZE];
	uint64_t volume;
	uint64_t room;
	uint64_t bytes;
	uint32_t mib;
	int recorded;
	int error;

	/* Takes the size mkfs recorded, when there is one. */
	mib = 0;
	recorded = 0;
	error = j3_super_read(mountp, sector);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0)
		recorded = j3_request_parse(sector, &mib);

	/* Otherwise follows the ext4 table for the volume's size in MiB. */
	if (!recorded) {
		volume = (ms->super.size * ms->super.fsize) >> 20;
		if (volume < 8U)
			mib = 0;
		else if (volume < 128U)
			mib = 4;
		else if (volume < 1024U)
			mib = 16;
		else if (volume < 2048U)
			mib = 32;
		else if (volume < 16384U)
			mib = 64;
		else
			mib = J3_DEFAULT_MAX_MIB;
	}

	/* Reports the size wanted whatever the room is, in whole blocks. */
	bytes = (uint64_t)mib << 20;
	*target = (bytes - bytes % ms->super.bsize) / SECTOR_SIZE;

	/* Measures the room: the free blocks and the journal's own. */
	room = (ms->super.cstotal_nbfree + extra_blocks) * ms->super.bsize;
	if (ms->j3.present)
		room += ms->j3.total_sectors * SECTOR_SIZE;

	/* Keeps the journal to an eighth of the room, in whole MiB. */
	if (bytes > room / 8U)
		bytes = (room / 8U) & ~((UINT64_C(1) << 20) - 1U);

	/* Rounds the size down to whole blocks. */
	bytes -= bytes % ms->super.bsize;

	/* Reports the size in sectors. */
	*sectors = bytes / SECTOR_SIZE;
	return 0;
}

/* Names the journal file in the superblock's locator. */
static int
j3_locator_write(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	uint8_t sector[SECTOR_SIZE];
	uint8_t *locator;
	uint64_t lba;
	uint32_t sum;
	int error;

	/* Reads the sector, so that the rest of it is kept. */
	error = j3_super_read(mountp, sector);
	if (error != 0)
		return error;

	/*
	 * Stores the locator: the magic and the version, the header's
	 * fragment and the journal's identity, under a checksum.
	 */
	locator = sector + (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) % SECTOR_SIZE;
	kern_memset(locator, 0, 28);
	put32(locator, J3_LOCATOR_MAGIC);
	put32(locator + 4, J3_VERSION);
	put64(locator + 8, j3->header_fragment);
	put64(locator + 16, j3->nonce);
	sum = checksum(locator, 24);
	put32(locator + 24, sum);

	/* Writes it, before the journal carries any metadata. */
	lba = (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) / SECTOR_SIZE;
	error = write_sectors(mountp, lba, 1, sector);
	if (error != 0)
		return error;

	/* Succeeded: the locator is written, though not yet durable. */
	return 0;
}

/*
 * Erases the locator, so that the volume names no journal, and makes the
 * erasure durable.  A volume that names none is left as it is.
 */
static int
j3_locator_erase(
	struct mount *mountp)
{
	uint8_t sector[SECTOR_SIZE];
	uint8_t *locator;
	uint64_t fragment;
	uint64_t nonce;
	uint64_t lba;
	int named;
	int error;

	/* Reads the sector, so that the rest of it is kept. */
	error = j3_super_read(mountp, sector);
	if (error != 0)
		return error;

	/* A volume that names no journal has nothing to erase. */
	named = j3_locator_parse(sector, &fragment, &nonce);
	if (!named)
		return 0;

	/* Clears the locator's words, its magic first among them. */
	locator = sector + (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) % SECTOR_SIZE;
	kern_memset(locator, 0, 28);

	/* Writes the sector back. */
	lba = (UFS_SBLOCK_OFFSET + J3_LOCATOR_OFFSET) / SECTOR_SIZE;
	error = write_sectors(mountp, lba, 1, sector);
	if (error != 0)
		return error;

	/* Makes the erasure durable before the journal's file is touched. */
	error = j3_durable(mountp);
	if (error != 0)
		return error;

	/* Succeeded: the volume names no journal. */
	return 0;
}

/*
 * Asks whether the journal's file still holds the loaded journal: the file
 * is there, its first block is the header the locator names, and its size
 * is the journal's.
 */
static int
j3_file_matches(
	struct ufs_mount_state *ms,
	struct inode *root,
	int *matches)
{
	struct componentname component;
	struct inode *inode;
	struct ufs_inode_info *ui;
	uint64_t bytes;
	int error;

	/* Answers no until the file is found to hold the journal. */
	*matches = 0;

	/* Names the file, and lets the journal's own lookup see the name. */
	component.cn_nameptr = J3_NAME;
	component.cn_namelen = kern_strlen(J3_NAME);
	component.cn_flags = 0;
	ms->j3.creating = 1;

	/* Finds the file the volume has. */
	inode = NULL;
	error = ufs_lookup(root, &component, &inode);

	/* The name is refused again from here on. */
	ms->j3.creating = 0;

	/* A volume without the file has no journal to keep. */
	if (error == ENOENT)
		return 0;

	/* Reports why the file could not be looked up. */
	if (error != 0)
		return error;

	/* Compares the file's first block and size with the journal's. */
	ui = info(inode);
	bytes = ms->j3.total_sectors * SECTOR_SIZE;
	if (ui->direct[0] == ms->j3.header_fragment &&
	    (uint64_t)inode->i_size == bytes)
		*matches = 1;

	/* Lets the file go. */
	inode_release(inode);

	/* Succeeded: *matches says whether the journal can be kept. */
	return 0;
}

/*
 * Delays a mount's writes in the cache; reports whether they already were.
 */
static unsigned
mountp_disk_cached(
	struct mount *mountp)
{
	unsigned cached;

	/* Remembers whether the writes were delayed already. */
	cached = 0;
	if ((mountp->m_disk->d_flags & DISK_WRITE_CACHED) != 0)
		cached = 1;

	/* Delays them from here on. */
	mountp->m_disk->d_flags |= DISK_WRITE_CACHED;

	/* Reports what the flag was. */
	return cached;
}

/*
 * Finds the journal file in the root directory, or creates it.  The name
 * is refused to everyone else, so the lookup and the creation are done as
 * the journal's own.
 */
static int
j3_file_open(
	struct ufs_mount_state *ms,
	struct inode *root,
	struct inode **inode)
{
	struct componentname component;
	struct inode_creation_request request;
	int error;

	/* Names the file, and lets the journal's own lookups see the name. */
	component.cn_nameptr = J3_NAME;
	component.cn_namelen = kern_strlen(J3_NAME);
	component.cn_flags = 0;
	ms->j3.creating = 1;

	/* Finds the file the volume already has. */
	error = ufs_lookup(root, &component, inode);

	/* Creates it, closed to everyone but the system, when there is none. */
	if (error == ENOENT) {
		error = inode_creation_request_system(INODE_REG, 0600, 0, 0, 0, &request);
		if (error == 0)
			error = ufs_create(root, &component, &request, inode);
	}

	/* The name is refused again from here on. */
	ms->j3.creating = 0;

	/* Reports why the file could not be found or created. */
	if (error != 0)
		return error;

	/* Succeeded: the caller holds the file. */
	return 0;
}

/*
 * Gives the journal file its blocks, one after another, and merges blocks
 * that follow each other on the disk into extents.
 */
static int
j3_file_fill(
	struct ufs_mount_state *ms,
	struct inode *inode,
	uint64_t blocks,
	struct ufs_j3_extent *extents,
	unsigned capacity,
	unsigned *count)
{
	struct ufs_j3_extent *last;
	uint64_t fragment;
	uint64_t lba;
	uint64_t n;
	unsigned used;
	int error;

	/*
	 * Allocates the blocks as the journal's own, which the allocator does
	 * not zero: nothing reads the journal through the file.
	 */
	ms->j3.creating = 1;
	error = 0;
	used = 0;
	for (n = 0; n < blocks; n++) {
		/* Allocates the file's next block. */
		mutex_lock(&inode->i_lock);

		error = bmap_ensure(inode, n, &fragment);

		mutex_unlock(&inode->i_lock);

		/* Stops at a block that could not be allocated. */
		if (error != 0)
			break;

		/* The first block is the header, which the locator will name. */
		lba = fragment << ms->super.fsbtodb;
		if (n == 0)
			ms->j3.header_fragment = fragment;

		/* Extends the last extent when the block follows it, or starts one. */
		last = NULL;
		if (used != 0)
			last = &extents[used - 1U];
		if (last != NULL && last->lba + last->count == lba) {
			last->count += ms->j3.block_sectors;
		} else if (used < capacity) {
			extents[used].file_sector = n * ms->j3.block_sectors;
			extents[used].lba = lba;
			extents[used].count = ms->j3.block_sectors;
			used++;
		} else {
			/* The header block lists no more extents. */
			error = ENOSPC;
			break;
		}
	}

	/* The journal's own allocations are over. */
	ms->j3.creating = 0;

	/* Reports how many extents the blocks took. */
	*count = used;

	/* Reports why the file could not be given all its blocks. */
	if (error != 0)
		return error;

	/* Succeeded: the file has its blocks. */
	return 0;
}

/*
 * Gives the journal file the wanted size and records its extents: finds or
 * creates `.ufs-journal`, cuts it to nothing, allocates its blocks again,
 * and merges adjacent blocks into extents.  *held reports that the file it
 * found already held blocks.
 */
static int
j3_allocate(
	struct ufs_mount_state *ms,
	struct inode *root,
	uint64_t sectors,
	int *held)
{
	struct ufs_j3 *j3;
	struct inode *inode;
	struct ufs_j3_extent *extents;
	struct ufs_truncate_run run;
	uint64_t blocks;
	unsigned capacity;
	unsigned count;
	unsigned cached;
	int error;

	/* Bounds the extents to what one header block can list. */
	j3 = &ms->j3;
	j3->block_sectors = ms->super.bsize / SECTOR_SIZE;
	j3->header_sectors = j3->block_sectors;
	capacity = (ms->super.bsize - J3_HEADER_FIXED) / J3_EXTENT_ENTRY;

	/* Takes the table the new extents are gathered in. */
	extents = kern_malloc(sizeof(struct ufs_j3_extent) * capacity);
	if (extents == NULL)
		return ENOMEM;

	/* Finds the file, or creates it. */
	*held = 0;
	inode = NULL;
	error = j3_file_open(ms, root, &inode);

	/* Notes, before the cut, that the file held blocks. */
	if (error == 0 && inode->i_size != 0)
		*held = 1;

	/*
	 * Delays the allocation's metadata writes and makes them durable once
	 * at the end: a journal file is allocated block by block, and each
	 * block written through would take a round trip to the device.  A
	 * crash before the locator names the file leaves it to be cut and
	 * allocated again at the next mount.
	 */
	cached = mountp_disk_cached(root->i_mount);

	/* Gives the old blocks back, every one of them. */
	if (error == 0) {
		kern_memset(&run, 0, sizeof(run));
		error = ufs_truncate_driver(inode, 0, &run);
	}

	/* Takes the wanted number of blocks again. */
	blocks = sectors / j3->block_sectors;
	count = 0;
	if (error == 0)
		error = j3_file_fill(ms, inode, blocks, extents, capacity, &count);

	/* Records the file's new size in its inode. */
	if (error == 0) {
		inode->i_size = (off_t)(blocks * ms->super.bsize);
		error = persist_inode(inode);
	}

	/* Lets the file go; the journal reaches its blocks through the extents. */
	if (inode != NULL)
		inode_release(inode);

	/* Stops delaying the writes when they were not delayed before. */
	if (!cached)
		root->i_mount->m_disk->d_flags &= ~DISK_WRITE_CACHED;

	/* Makes the allocation durable in one pass. */
	if (error == 0)
		error = j3_durable(root->i_mount);

	/* Gives up the new extents when the file could not be given its size. */
	if (error != 0) {
		kern_free(extents);
		return error;
	}

	/* Publishes the extents in place of the old ones. */
	kern_free(j3->extents);
	j3->extents = extents;
	j3->extent_count = count;
	j3->total_sectors = blocks * j3->block_sectors;

	/* Succeeded: the file has the wanted size. */
	return 0;
}

/*
 * Writes zeroes over every block of the journal beneath the cache, so that a
 * sector the disk refuses is found before anything names the journal.  The
 * write goes beneath the cache, so that a refused one leaves no dirty line to
 * fail the syncs of a volume that goes on without a journal.
 */
static int
j3_probe(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	const struct ufs_j3_extent *extent;
	uint8_t *zeroes;
	uint32_t done;
	uint32_t amount;
	unsigned n;
	int error;

	/* Says why the mount takes as long as writing the whole journal. */
	kern_logf("ufs: %s: writing every block of the batched journal (%llu KiB) to check it: an earlier one was not finished, or the disk refused a write of it\n",
		  mountp->m_disk->d_name,
		  (unsigned long long)(j3->total_sectors * SECTOR_SIZE / 1024U));

	/* Takes a buffer of zeroes for one run. */
	zeroes = kern_calloc(J3_STAGING_SECTORS, SECTOR_SIZE);
	if (zeroes == NULL)
		return ENOMEM;

	/* Writes each extent a run at a time, and stops at the first refusal. */
	error = 0;
	for (n = 0; n < j3->extent_count && error == 0; n++) {
		extent = &j3->extents[n];
		for (done = 0; done < extent->count && error == 0; done += amount) {
			/* Takes no more of the extent than the buffer holds. */
			amount = extent->count - done;
			if (amount > J3_STAGING_SECTORS)
				amount = J3_STAGING_SECTORS;

			/* Writes the run as the file system's own. */
			error = ufs_write_beneath(mountp->m_disk, extent->lba + done, amount, zeroes);
		}
	}

	/* Gives the buffer back. */
	kern_free(zeroes);

	/* Reports why a block could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: every block of the journal took its write. */
	return 0;
}

/*
 * Makes a fresh journal of the wanted size: a new file layout, a new
 * identity, empty slots, and a locator naming it.
 *
 * When the disk refuses the header or a commit record, the bytes are given
 * up: no locator names the journal, and left in the cache they would fail
 * every sync and unmount of a volume that goes on without one.  The file
 * keeps its blocks, so that no other file is given the bad one.
 */
static int
j3_make(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	struct inode *root,
	uint64_t sectors)
{
	struct ufs_j3 *j3;
	uint8_t sector[SECTOR_SIZE];
	uint64_t ticks;
	uint64_t record;
	uint32_t run;
	unsigned slot;
	int named;
	int probe;
	int held;
	int error;

	/*
	 * A journal the disk refused a write of, and one whose making never
	 * finished (blocks in the file, no locator), is checked block by block.
	 */
	j3 = &ms->j3;
	named = j3->present;
	probe = j3->refused;

	/*
	 * Unnames the old journal, durably, before its file is cut: a make
	 * that fails after the cut must not leave a locator naming blocks
	 * that are free again (BUG-294).
	 */
	j3->present = 0;
	error = j3_locator_erase(mountp);
	if (error != 0)
		return error;

	/* The new header carries no mark; only now, so that a crash before keeps it. */
	j3->refused = 0;

	/* Allocates the file; the volume has no journal until the locator names it. */
	error = j3_allocate(ms, root, sectors, &held);
	if (error != 0)
		return error;

	/* A file with blocks and no locator is what a make that failed left. */
	if (held && !named)
		probe = 1;

	/* Lays the slots out. */
	error = j3_geometry(j3);
	if (error != 0)
		return error;

	/* Writes every block of the journal when the disk has to be asked. */
	if (probe) {
		error = j3_probe(mountp, j3);
		if (error != 0)
			return error;
	}

	/*
	 * Gives the journal a new identity, so that records a former journal
	 * left in the same blocks are not taken for this one's.
	 */
	ticks = clock_ticks();
	j3->nonce = ((ticks + 1U) * UINT64_C(0x9e3779b97f4a7c15)) ^
	    ms->super.size ^
	    ((uint64_t)j3->header_fragment << 20) ^
	    j3->nonce;

	/* Writes a header that has applied nothing. */
	j3->applied = 0;
	j3->sequence = 1;
	error = j3_write_header(mountp, j3);
	if (error != 0) {
		sectors_give_up(mountp, j3_sector(j3, 0, &run), j3->header_sectors);
		return error;
	}

	/* Clears both slots' commit records, so that neither seals anything. */
	kern_memset(sector, 0, sizeof(sector));
	for (slot = 0; slot < 2U; slot++) {
		record = j3->header_sectors + (uint64_t)(slot + 1U) * j3->slot_sectors - 1U;
		error = j3_io(mountp, j3, record, 1, sector, 1);
		if (error != 0) {
			sectors_give_up(mountp, j3_sector(j3, record, &run), 1);
			return error;
		}
	}

	/* Makes the empty journal durable before anything names it. */
	error = j3_durable(mountp);
	if (error != 0)
		return error;

	/* Names the journal in the superblock, last, and makes the name durable. */
	error = j3_locator_write(mountp, j3);
	if (error != 0)
		return error;
	error = j3_durable(mountp);
	if (error != 0)
		return error;

	/* Succeeded: the volume has the new journal. */
	j3->present = 1;
	return 0;
}

/*
 * Works out the gate's shape of a journal of the given size, laid out as
 * j3_geometry() lays it out, without changing the journal: the fields that
 * function sets are put back after.  freed_slots is the size of a set of
 * freed blocks.
 */
static int
j3_gate_shape(
	struct ufs_mount_state *ms,
	uint64_t sectors,
	unsigned freed_slots,
	struct ufs_j3_geometry *geometry,
	uint32_t *ranges_max,
	uint32_t *desc_sectors_max)
{
	struct ufs_j3 *j3;
	uint64_t total;
	uint32_t header;
	uint32_t slot;
	uint32_t payload;
	uint32_t ranges;
	uint32_t desc;
	int error;

	/* Keeps what the layout changes. */
	j3 = &ms->j3;
	total = j3->total_sectors;
	header = j3->header_sectors;
	slot = j3->slot_sectors;
	payload = j3->payload_max;
	ranges = j3->ranges_max;
	desc = j3->desc_sectors_max;

	/* Lays the size out: a header block, then two slots. */
	j3->total_sectors = sectors;
	j3->header_sectors = ms->super.bsize / SECTOR_SIZE;
	error = j3_geometry(j3);
	geometry->block_sectors = ms->super.bsize / SECTOR_SIZE;
	j3_writer_limits(j3, geometry);
	geometry->freed_capacity = freed_slots / 2U;
	j3_gate_lines_shape(geometry, ms->super.bsize, KERN_PAGE_SIZE, j3->lines_aligned);
	*ranges_max = j3->ranges_max;
	*desc_sectors_max = j3->desc_sectors_max;

	/* Puts the journal's own layout back. */
	j3->total_sectors = total;
	j3->header_sectors = header;
	j3->slot_sectors = slot;
	j3->payload_max = payload;
	j3->ranges_max = ranges;
	j3->desc_sectors_max = desc;

	/* Reports a size that has no layout. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Works out how the volume lies on its disk: whether on a line, and the sectors of one of its blocks. */
static void
j3_disk_shape(
	struct mount *mountp,
	struct ufs_j3 *j3)
{
	j3->lines_aligned = j3_lines_aligned(mountp);
	j3->disk_sectors = 1U;
	if (mountp->m_disk->d_block_size > SECTOR_SIZE)
		j3->disk_sectors = mountp->m_disk->d_block_size / SECTOR_SIZE;
}

/*
 * Takes, before a writable mount writes anything, the memory its batched
 * journal needs: the lines it reserves and the tables j3_open() keeps, sized
 * for the largest journal the volume may get.  A volume that is to have no
 * journal takes nothing.  A remount from read-only to writable has to pass
 * here too, should one be added.
 */
static int
j3_reserve_memory(
	struct mount *mountp,
	struct ufs_mount_state *ms)
{
	struct ufs_j3_geometry geometry;
	struct ufs_j3 *j3;
	uint64_t target;
	uint64_t sectors;
	uint32_t ranges;
	uint32_t desc;
	int fits;
	int error;

	/*
	 * The largest size j3_open() may choose: as though every block of the
	 * volume were free, or the size of the journal it has when larger.
	 */
	j3 = &ms->j3;
	error = j3_wanted_sectors(mountp, ms, ms->super.size / ms->super.frag, &target, &sectors);
	if (error != 0)
		return error;
	if (j3->present && j3->total_sectors > sectors)
		sectors = j3->total_sectors;

	/* A journal the mount would not open takes nothing (j3_open()). */
	if (sectors <= (uint64_t)ms->super.bsize / SECTOR_SIZE * 8U)
		return 0;
	j3_disk_shape(mountp, j3);
	error = j3_gate_shape(ms, sectors, J3_FREED_SMALL, &geometry, &ranges, &desc);
	fits = 0;
	if (error == 0)
		fits = j3_gate_fits(&geometry);
	if (!fits)
		return 0;

	/* The flusher, without which delayed writes would never go out, the lines and the tables. */
	error = buf_flusher_start();
	if (error == 0)
		error = buf_reserve_open(mountp->m_disk, geometry.lines_max, J3_GATE_COMMIT_LINES, &j3->reserve);
	if (error == 0)
		error = j3_tables_alloc(ms, ranges, desc);
	if (error == ENOMEM) {
		kern_logf("ufs: %s: no memory for the journal's reserved buffers (%u KiB); not mounted for writing\n",
			  mountp->m_disk->d_name,
			  (geometry.lines_max + J3_GATE_COMMIT_LINES) * (unsigned)(KERN_PAGE_SIZE / 1024U));
	}
	if (error != 0)
		return error;

	/* Succeeded: the journal's memory is the mount's. */
	return 0;
}

/*
 * Gives back what j3_reserve_memory() took, the mount thread's use of the
 * lines first: for a volume that goes on without a journal, and with the
 * mount state.
 */
static void
j3_release_memory(
	struct ufs_mount_state *ms)
{
	if (ms->mount_marked) {
		buf_reserve_leave(&ms->mount_use);
		ms->mount_marked = 0;
	}
	buf_reserve_close(ms->j3.reserve);
	ms->j3.reserve = NULL;
	j3_tables_free(&ms->j3);
}

/*
 * Takes the journal's tables and buffers for a layout of up to ranges ranges
 * and a descriptor of desc_sectors sectors, keeping the ones already taken
 * when they are large enough.
 */
static int
j3_tables_alloc(
	struct ufs_mount_state *ms,
	uint32_t ranges,
	uint32_t desc_sectors)
{
	struct ufs_j3 *j3;
	uint32_t desc_room;
	int error;

	/* The descriptor is written in whole blocks of the disk. */
	j3 = &ms->j3;
	desc_room = (desc_sectors + j3->disk_sectors - 1U) / j3->disk_sectors * j3->disk_sectors;
	if (j3->ranges != NULL && ranges <= j3->ranges_room && desc_room <= j3->desc_room)
		return 0;
	j3_tables_free(j3);

	/*
	 * The running and the closed transaction's ranges, the hash index, the
	 * buffers a commit and its finisher copy through, the descriptor every
	 * close builds, the block the commit record is written with on a disk
	 * of larger blocks, and the sets of freed blocks.
	 */
	j3->ranges = kern_malloc(sizeof(struct ufs_j3_range) * ranges);
	j3->closed_ranges = kern_malloc(sizeof(struct ufs_j3_range) * ranges);
	j3->index = kern_malloc(sizeof(unsigned) * 2U * ranges);
	j3->staging = kern_malloc((size_t)J3_STAGING_SECTORS * SECTOR_SIZE);
	j3->closed_staging = kern_malloc((size_t)J3_STAGING_SECTORS * SECTOR_SIZE);
	j3->descriptor_stage = kern_malloc((size_t)desc_room * SECTOR_SIZE);
	if (j3->disk_sectors > 1U)
		j3->record_block = kern_malloc((size_t)j3->disk_sectors * SECTOR_SIZE);
	error = j3_freed_alloc(j3, ms->super.ncg);

	/* Without all of them the journal cannot open. */
	if (error != 0 || j3->ranges == NULL || j3->closed_ranges == NULL || j3->index == NULL ||
	    j3->staging == NULL || j3->closed_staging == NULL || j3->descriptor_stage == NULL ||
	    (j3->disk_sectors > 1U && j3->record_block == NULL)) {
		j3_tables_free(j3);
		return ENOMEM;
	}
	j3->ranges_room = ranges;
	j3->desc_room = desc_room;

	/* Succeeded: the tables are taken. */
	return 0;
}

/* Gives the journal's tables and buffers back. */
static void
j3_tables_free(
	struct ufs_j3 *j3)
{
	kern_free(j3->ranges);
	kern_free(j3->index);
	kern_free(j3->freed);
	kern_free(j3->staging);
	kern_free(j3->closed_ranges);
	kern_free(j3->closed_freed);
	kern_free(j3->pending);
	kern_free(j3->closed_pending);
	kern_free(j3->descriptor_stage);
	kern_free(j3->record_block);
	kern_free(j3->closed_staging);
	j3->ranges = NULL;
	j3->index = NULL;
	j3->freed = NULL;
	j3->pending = NULL;
	j3->closed_pending = NULL;
	j3->pending_groups = 0;
	j3->staging = NULL;
	j3->closed_ranges = NULL;
	j3->closed_freed = NULL;
	j3->closed_descriptor = NULL;
	j3->descriptor_stage = NULL;
	j3->record_block = NULL;
	j3->closed_staging = NULL;
	j3->ranges_room = 0;
	j3->desc_room = 0;
}

/*
 * Takes the two sets of freed blocks, of the larger size or else the
 * smaller, and the two counts of them per cylinder group (groups).
 */
static int
j3_freed_alloc(
	struct ufs_j3 *j3,
	uint32_t groups)
{
	unsigned slots;

	/* Tries the larger sets first. */
	slots = J3_FREED_LARGE;
	j3->freed = kern_malloc(sizeof(uint64_t) * slots);
	j3->closed_freed = kern_malloc(sizeof(uint64_t) * slots);

	/* Falls back on the smaller ones when memory is short. */
	if (j3->freed == NULL || j3->closed_freed == NULL) {
		kern_free(j3->freed);
		kern_free(j3->closed_freed);
		slots = J3_FREED_SMALL;
		j3->freed = kern_malloc(sizeof(uint64_t) * slots);
		j3->closed_freed = kern_malloc(sizeof(uint64_t) * slots);
		j3->stats.freed_small = 1;
	}

	/* Without either the journal cannot open. */
	if (j3->freed == NULL || j3->closed_freed == NULL)
		return ENOMEM;

	/* The counts per group, zeroed. */
	j3->pending = kern_calloc(groups, sizeof(uint32_t));
	j3->closed_pending = kern_calloc(groups, sizeof(uint32_t));
	if (j3->pending == NULL || j3->closed_pending == NULL)
		return ENOMEM;
	j3->pending_groups = groups;

	/* Succeeded: both sets have the same size. */
	j3->freed_max = slots;
	return 0;
}

/* Works out the gate's budgets from the journal's layout, with nothing reserved. */
static void
j3_gate_setup(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	unsigned kind;

	/* The shape the budgets are worked out from. */
	j3 = &ms->j3;
	j3->geometry.block_sectors = ms->super.bsize / SECTOR_SIZE;
	j3_writer_limits(j3, &j3->geometry);
	j3->geometry.freed_capacity = j3->freed_max / 2U;
	j3_gate_lines_shape(&j3->geometry, ms->super.bsize, KERN_PAGE_SIZE, j3->lines_aligned);

	/* Each kind's budget. */
	for (kind = 0; kind < J3_OP_KINDS; kind++)
		j3_gate_budget(&j3->geometry, (enum ufs_j3_op_kind)kind, &j3->budget[kind]);

	/* Nothing in flight, nothing waits, nothing counted. */
	kern_memset(&j3->reserved, 0, sizeof(j3->reserved));
	kern_memset(&j3->head_budget, 0, sizeof(j3->head_budget));
	kern_memset(&j3->stats, 0, sizeof(j3->stats));
	j3->ops = NULL;
	j3->ops_active = 0;
	j3->drain = 0;
	j3->closer = NULL;
	j3->admit_head = NULL;
	j3->admit_tail = NULL;
	j3->reclaim_head = NULL;
	j3->reclaim_tail = NULL;
	j3->reclaim_count = 0;
	j3->reclaim_user = 0;
	j3->reclaim_running = 0;
	j3->reclaim_stop = 0;
	j3->reclaim_short_since = 0;
	j3->read_poisoned = 0;
	j3->clean_written = 0;
	j3->ordered_pages = 0;
	j3->seal_zero_busy = 0;
}

/* Asks whether the gate's budgets fit a journal of the given size; the disk's shape is worked out first. */
static int
j3_size_fits(
	struct ufs_mount_state *ms,
	uint64_t sectors)
{
	struct ufs_j3_geometry geometry;
	uint32_t ranges;
	uint32_t desc;
	int fits;
	int error;

	/* A size with no layout does not fit. */
	error = j3_gate_shape(ms, sectors, J3_FREED_SMALL, &geometry, &ranges, &desc);
	if (error != 0)
		return 0;

	/* The operations of the largest kind have to run two at a time. */
	fits = j3_gate_fits(&geometry);
	if (!fits)
		return 0;

	/* Succeeded: a journal of this size can be opened. */
	return 1;
}

/*
 * Decides what a mount does about the batched journal, with extra_blocks
 * counted as free: keeps the journal the volume has, makes one, or goes on
 * without one.  A journal in use is not made smaller when the free space
 * falls, and is made larger only once the whole wanted size fits, or one at
 * least twice as large.  Nothing is changed; an error says the volume could
 * not be looked at, and decides nothing.
 */
static int
j3_plan(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	struct inode *root,
	uint64_t extra_blocks,
	struct ufs_j3_plan *plan)
{
	struct ufs_j3 *j3;
	uint64_t target;
	uint64_t fitting;
	uint64_t smallest;
	uint64_t have;
	int matches;
	int fits;
	int grows;
	int error;

	/* Answers that there is no journal until one is found to be possible. */
	plan->kind = J3_PLAN_NONE;
	plan->sectors = 0;
	plan->reason = NULL;

	/* Works out the wanted size, and what of it the free space allows. */
	error = j3_wanted_sectors(mountp, ms, extra_blocks, &target, &fitting);
	if (error != 0)
		return error;
	smallest = (uint64_t)ms->super.bsize / SECTOR_SIZE * 8U;

	/* A volume whose size or mkfs allows no journal uses none, even one it has. */
	if (target <= smallest) {
		plan->reason = "the volume is too small for one, or was made without one";
		return 0;
	}

	/* The sizes are judged as they would lie on this disk. */
	j3 = &ms->j3;
	j3_disk_shape(mountp, j3);

	/*
	 * Keeps the journal the volume names only while its file still holds
	 * it: a make that failed after cutting the file, or an fsck that
	 * cleared the file, leaves a locator naming blocks that are free, and
	 * a journal reused there would write over other files.
	 */
	have = 0;
	if (j3->present && j3->total_sectors > smallest && !j3->refused) {
		fits = j3_size_fits(ms, j3->total_sectors);
		if (fits) {
			error = j3_file_matches(ms, root, &matches);
			if (error != 0)
				return error;
			if (matches)
				have = j3->total_sectors;
		}
	}

	/* Asks whether a journal of the size the free space allows could be opened. */
	fits = 0;
	if (fitting > smallest)
		fits = j3_size_fits(ms, fitting);

	/*
	 * Keeps a usable journal unless a clearly larger one can be made:
	 * making one allocates every block of it, which takes long.
	 */
	if (have != 0) {
		grows = 0;
		if (fits && fitting > have) {
			if (fitting == target || fitting / 2U >= have)
				grows = 1;
		}
		if (!grows) {
			plan->kind = J3_PLAN_KEEP;
			plan->sectors = have;
			return 0;
		}
	}

	/* With no journal to keep, too full a volume gets none. */
	if (fitting <= smallest) {
		plan->reason = "too little of the volume is free";
		return 0;
	}

	/* Nor does one whose budgets do not fit the size that could be made. */
	if (!fits) {
		plan->reason = "one that would fit does not suit the volume's block size";
		return 0;
	}

	/* Succeeded: a journal of this size is to be made. */
	plan->kind = J3_PLAN_MAKE;
	plan->sectors = fitting;
	return 0;
}

/*
 * Puts the journal in service for a writable mount, as j3_plan decides:
 * keeps the journal the volume has, makes one, or goes on without one and
 * says why.  *permanent reports that the volume is to keep no journal while
 * it stays as it is (too small, too full, budgets that do not fit), as
 * against a failure the next mount may not meet (memory, the worker).
 */
static int
j3_open(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	struct inode *root,
	int *permanent)
{
	struct ufs_j3_plan plan;
	struct ufs_j3 *j3;
	int error;

	/* Decides whether the volume's journal is kept, one is made, or there is none. */
	j3 = &ms->j3;
	*permanent = 0;
	error = j3_plan(mountp, ms, root, 0, &plan);
	if (error != 0)
		return error;

	/* Says why there is none; the volume keeps none while it stays so. */
	if (plan.kind == J3_PLAN_NONE) {
		kern_logf("ufs: %s: the volume goes on without a batched journal: %s\n",
			  mountp->m_disk->d_name,
			  plan.reason);
		*permanent = 1;
		return ENOENT;
	}

	/* Makes the journal when the volume has none to keep, or a larger one is due. */
	if (plan.kind == J3_PLAN_MAKE) {
		/*
		 * Says beforehand what the mount is doing: the file's blocks are
		 * allocated and written one by one, which on a slow disk and
		 * processor takes long enough to look like a hang.
		 */
		kern_logf("ufs: %s: making the batched journal (%llu KiB); the mount waits until every block of it is allocated\n",
			  mountp->m_disk->d_name,
			  (unsigned long long)(plan.sectors * SECTOR_SIZE / 1024U));
		error = j3_make(mountp, ms, root, plan.sectors);
		if (error != 0)
			return error;
	}

	/* Takes the tables and buffers, or keeps the ones the mount took beforehand. */
	error = j3_tables_alloc(ms, j3->ranges_max, j3->desc_sectors_max);
	if (error != 0) {
		(void)j3_close(mountp, ms, 0);
		return error;
	}

	/* Starts an empty transaction, with no commit closed or being written. */
	kern_memset(j3->index, 0, sizeof(unsigned) * 2U * j3->ranges_max);
	kern_memset(j3->freed, 0, sizeof(uint64_t) * j3->freed_max);
	kern_memset(j3->closed_freed, 0, sizeof(uint64_t) * j3->freed_max);
	kern_memset(j3->pending, 0, sizeof(uint32_t) * j3->pending_groups);
	kern_memset(j3->closed_pending, 0, sizeof(uint32_t) * j3->pending_groups);
	j3->range_count = 0;
	j3->logged_sectors = 0;
	j3->freed_count = 0;
	j3->closed_count = 0;
	j3->closed_freed_count = 0;
	j3->closed_descriptor = NULL;
	j3->closed_desc_sectors = 0;
	j3->closing = 0;
	j3->home_owed = 0;
	j3->short_since = 0;
	j3->busy_failures = 0;

	/* Works out the budgets, with nothing in flight. */
	j3_gate_setup(ms);

	/* Sets the journal's lines aside, unless the mount has; the gate opens only with them. */
	if (j3->reserve == NULL) {
		error = buf_reserve_open(mountp->m_disk, j3->geometry.lines_max, J3_GATE_COMMIT_LINES, &j3->reserve);
		if (error != 0) {
			(void)j3_close(mountp, ms, 0);
			return error;
		}
	}

	/*
	 * Carries the metadata writes from here on, reclaims the inodes that
	 * lose their last reference on a worker of its own, admits the
	 * operations through the gate, and commits on the flusher's interval
	 * for this mount.
	 */
	j3->active = 1;
	j3->mountp = mountp;
	error = j3_worker_start(ms);
	if (error != 0) {
		kern_logf("ufs: %s: the batched journal's reclaim worker could not be started (error %d)\n",
			  mountp->m_disk->d_name,
			  error);
		(void)j3_close(mountp, ms, 0);
		return error;
	}
	j3->gate = 1;
	error = buf_flusher_hook(j3_hook, ms, 1);
	if (error != 0) {
		(void)j3_close(mountp, ms, 0);
		return error;
	}
	j3->hooked = 1;

	/* Succeeded: the journal is in service. */
	return 0;
}

/* Lets one reference to the reclaim worker's control block go, giving it back with the last. */
static void
j3_worker_put(
	struct ufs_j3_worker *worker)
{
	unsigned left;

	/* Counts the reference down. */
	left = __atomic_sub_fetch(&worker->refs, 1U, __ATOMIC_ACQ_REL);
	if (left != 0)
		return;

	/* The last reference gives the block and the private inode back. */
	kern_free(worker->owner);
	kern_free(worker);
}

/* Copies the fields an inode's reclaim needs from the in-core inode into its entry. */
static void
j3_reclaim_fill(
	struct ufs_j3_reclaim *entry,
	struct inode *inode)
{
	struct ufs_inode_info *ui;

	/* The identity, the type and the owners. */
	ui = info(inode);
	entry->next = NULL;
	entry->ino = (uint64_t)inode->i_ino;
	entry->generation = ui->generation;
	entry->mode = inode->i_mode;
	entry->type = inode->i_type;
	entry->uid = inode->i_uid;
	entry->gid = inode->i_gid;
	entry->size = inode->i_size;
	entry->rdev = inode->i_rdev;
	entry->atime = inode->i_atime;
	entry->mtime = inode->i_mtime;
	entry->ctime = inode->i_ctime;

	/* The blocks the reclaim frees, and the attribute area. */
	entry->blocks = ui->blocks;
	entry->disk_flags = ui->disk_flags;
	kern_memcpy(entry->direct, ui->direct, sizeof(entry->direct));
	kern_memcpy(entry->indirect, ui->indirect, sizeof(entry->indirect));
	kern_memcpy(entry->extattr, ui->extattr, sizeof(entry->extattr));
	entry->extattr_size = ui->extattr_size;
	kern_memcpy(entry->shortlink, ui->shortlink, sizeof(entry->shortlink));
}

/* Makes a private inode of an entry, for the worker to reclaim through. */
static void
j3_reclaim_owner(
	struct mount *mountp,
	struct ufs_inode_info *owner,
	const struct ufs_j3_reclaim *entry)
{
	struct inode *inode;

	/* Starts from nothing, with a lock of its own. */
	kern_memset(owner, 0, sizeof(*owner));
	inode = &owner->inode;
	inode->i_mount = mountp;
	(void)mutex_init(&inode->i_lock, LOCK_RANK_INODE, "ufs reclaim");

	/* The fields the entry kept. */
	inode->i_ino = (ino_t)entry->ino;
	inode->i_mode = entry->mode;
	inode->i_type = entry->type;
	inode->i_uid = entry->uid;
	inode->i_gid = entry->gid;
	inode->i_size = entry->size;
	inode->i_rdev = entry->rdev;
	inode->i_atime = entry->atime;
	inode->i_mtime = entry->mtime;
	inode->i_ctime = entry->ctime;
	inode->i_linkcount = 0;
	owner->generation = entry->generation;
	owner->blocks = entry->blocks;
	owner->disk_flags = entry->disk_flags;
	kern_memcpy(owner->direct, entry->direct, sizeof(owner->direct));
	kern_memcpy(owner->indirect, entry->indirect, sizeof(owner->indirect));
	kern_memcpy(owner->extattr, entry->extattr, sizeof(owner->extattr));
	owner->extattr_size = entry->extattr_size;
	kern_memcpy(owner->shortlink, entry->shortlink, sizeof(owner->shortlink));
}

/* Keeps in an entry what a reclaim already did to its private inode, for a reclaim tried again. */
static void
j3_reclaim_store(
	struct ufs_j3_reclaim *entry,
	const struct ufs_inode_info *owner)
{
	/* The size, the blocks and the attribute area the reclaim left. */
	entry->size = owner->inode.i_size;
	entry->blocks = owner->blocks;
	kern_memcpy(entry->direct, owner->direct, sizeof(entry->direct));
	kern_memcpy(entry->indirect, owner->indirect, sizeof(entry->indirect));
	kern_memcpy(entry->extattr, owner->extattr, sizeof(entry->extattr));
	entry->extattr_size = owner->extattr_size;
	entry->mode = owner->inode.i_mode;
	entry->type = owner->inode.i_type;
}

/*
 * Reclaims one entry: frees the file's blocks step by step, then, in one
 * operation, its attribute blocks, its directory count, its type and its
 * number.  Reports ENOMEM when nothing more could be done for want of
 * memory, the entry kept as the reclaim left it to be tried again.
 */
static int
j3_reclaim_one(
	struct ufs_mount_state *ms,
	struct mount *mountp,
	struct ufs_j3_worker *worker,
	struct ufs_j3_reclaim *entry)
{
	struct ufs_truncate_run run;
	struct ufs_j3_op op;
	struct inode *inode;
	int error;

	/* Makes the private inode the reclaim goes through. */
	j3_reclaim_owner(mountp, worker->owner, entry);
	inode = &worker->owner->inode;

	/* Frees the file's blocks, a step at a time; an orphan the scan queued only reports a logical failure. */
	kern_memset(&run, 0, sizeof(run));
	run.flags = J3_TRUNC_WORKER;
	if (entry->from_scan)
		run.flags |= J3_TRUNC_SOFT;
	error = ufs_truncate_driver(inode, 0, &run);
	j3_reclaim_store(entry, worker->owner);
	if (error != 0)
		return error;

	/* Retires the inode in one operation. */
	error = j3_op_begin(ms, mountp, J3_OP_RECLAIM, &op);
	if (error != 0)
		return error;
	error = reclaim_retire(inode);
	j3_op_end(ms, &op);
	j3_reclaim_store(entry, worker->owner);

	/* Reports why the inode could not be retired. */
	if (error != 0)
		return error;

	/* Succeeded: the inode and its blocks are free. */
	return 0;
}

/*
 * The reclaim worker of a mount: takes the queued entries one at a time
 * and reclaims each, and while none is queued frees the blocks past the
 * ends of the files it holds, a step at a time, with no lock of the volume
 * held, until it is asked to end.  An entry that could not be reclaimed for want of memory goes back
 * to the end of the queue; any other failure drops it, and the orphan it
 * leaves is the next mount's.  Once it says it ended it no longer touches
 * the mount's state.
 */
static void
j3_reclaim_main(
	void *argument)
{
	struct ufs_mount_state *ms;
	struct ufs_j3 *j3;
	struct ufs_j3_worker *worker;
	struct ufs_j3_reclaim *entry;
	struct mount *mountp;
	uint64_t deadline;
	unsigned next;
	unsigned stuck;
	int ready;
	int error;

	/* The mount the worker serves, whose state lives until the worker says it ended. */
	worker = argument;
	ms = worker->ms;
	j3 = &ms->j3;
	mutex_lock(&j3->lock);
	mountp = j3->mountp;

	/* Reclaims until asked to end; next and stuck go round the files held. */
	next = 0;
	stuck = 0;
	for (;;) {
		/* Waits for an entry, a file's end to work on or the end. */
		while (j3->reclaim_head == NULL && !j3->reclaim_stop) {
			ready = j3->tail_count != 0 && !j3->tail_hold;
			if (ready && clock_ticks() >= j3->tail_retry_at)
				break;
			deadline = ready ? j3->tail_retry_at : 0;
			j3_gate_sleep(j3, &j3->reclaim_wake, deadline);
		}
		if (j3->reclaim_stop)
			break;

		/* With nothing queued, one step over the end of one file. */
		if (j3->reclaim_head == NULL) {
			j3_tail_work(ms, &next, &stuck);
			continue;
		}

		/* Takes the first entry. */
		entry = j3->reclaim_head;
		j3->reclaim_head = entry->next;
		if (j3->reclaim_head == NULL)
			j3->reclaim_tail = NULL;
		entry->next = NULL;
		j3->reclaim_count--;
		if (!entry->from_scan)
			j3->reclaim_user--;
		j3->reclaim_running = 1;
		mutex_unlock(&j3->lock);

		/* Reclaims it with no lock held. */
		error = j3_reclaim_one(ms, mountp, worker, entry);

		mutex_lock(&j3->lock);
		j3->reclaim_running = 0;

		/*
		 * A want of memory puts the entry back at the end, to be tried
		 * again a little later; an unlink or an unmount that waits for
		 * the queue gives up after a while (j3_reclaim_shortage).
		 */
		if (error == ENOMEM) {
			if (j3->reclaim_short_since == 0)
				j3->reclaim_short_since = clock_ticks() + 1U;
			j3->stats.reclaim_retry++;
			if (j3->reclaim_tail != NULL)
				j3->reclaim_tail->next = entry;
			else
				j3->reclaim_head = entry;
			j3->reclaim_tail = entry;
			j3->reclaim_count++;
			if (!entry->from_scan)
				j3->reclaim_user++;
			waitq_wake_all(&j3->reclaim_idle);
			if (!j3->reclaim_stop)
				j3_gate_sleep(j3, &j3->reclaim_wake, clock_ticks() + kern_ms_to_ticks(J3_ROOM_RETRY_MS));
			continue;
		}

		/* A stopped volume drops every entry: their orphans are the next mount's. */
		if (error == EROFS) {
			j3->reclaim_lost = 1;
			j3->stats.reclaim_lost++;
			kern_free(entry);
			while (j3->reclaim_head != NULL) {
				entry = j3->reclaim_head;
				j3->reclaim_head = entry->next;
				kern_free(entry);
				j3->stats.reclaim_lost++;
			}
			j3->reclaim_tail = NULL;
			j3->reclaim_count = 0;
			j3->reclaim_user = 0;
		} else if (error != 0) {
			/* Any other failure drops the entry, says so, and leaves the volume unclean. */
			j3->reclaim_lost = 1;
			j3->stats.reclaim_lost++;
			kern_logf("ufs: %s: inode %llu could not be reclaimed (error %d); it is left for the next mount\n",
				  mountp->m_disk->d_name,
				  (unsigned long long)entry->ino,
				  error);
			kern_free(entry);
		} else {
			j3->stats.reclaim_done++;
			kern_free(entry);
		}

		/* Counts the entry ended, and wakes those that wait for the queue, whose shortage it ends. */
		j3->reclaim_short_since = 0;
		j3->reclaim_generation++;
		waitq_wake_all(&j3->reclaim_idle);
	}
	mutex_unlock(&j3->lock);

	/* Lets go of the files whose ends were still to be freed. */
	j3_tail_drop_all(ms);

	/* Says it ended; the mount's state is not touched from here on. */
	mutex_lock(&worker->lock);
	worker->exited = 1;
	waitq_wake_all(&worker->done);
	mutex_unlock(&worker->lock);
	j3_worker_put(worker);
}

/*
 * One step over the end of the next file the worker holds, with the journal
 * lock held on entry and on return: a file whose blocks are all freed, or
 * cannot be, is let go.  next is the place in the table of the file to take,
 * and stuck counts the files in a row that got no further; once it reaches
 * the number held, the worker pauses a little before the next round.
 */
static void
j3_tail_work(
	struct ufs_mount_state *ms,
	unsigned *next,
	unsigned *stuck)
{
	struct ufs_j3 *j3;
	struct inode *inode;
	struct inode *released;
	enum ufs_tail_result result;
	uint64_t freed;
	ino_t number;
	int error;

	j3 = &ms->j3;
	if (*next >= j3->tail_count)
		*next = 0;
	inode = j3->tails[*next];
	j3->tail_running = 1;
	mutex_unlock(&j3->lock);

	/* The step, with no lock held; the inode is not touched once let go. */
	result = j3_tail_step(inode, &freed, &error);
	number = inode->i_ino;
	if (result == UFS_TAIL_FAILED)
		kern_logf("ufs: %s: inode %llu: the blocks past its end could not be freed (error %d); they are left for the next mount\n",
			  j3->mountp->m_disk->d_name,
			  (unsigned long long)number,
			  error);

	/* A stopped volume lets every file go: their blocks are the next mount's. */
	if (result == UFS_TAIL_STOPPED) {
		j3_tail_drop_all(ms);
		mutex_lock(&j3->lock);
		j3->tail_running = 0;
		waitq_wake_all(&j3->reclaim_idle);
		return;
	}

	mutex_lock(&j3->lock);
	released = NULL;
	if (result == UFS_TAIL_PROGRESS || result == UFS_TAIL_BUSY) {
		(*next)++;
	} else {
		/* The last file takes the place of the one let go. */
		j3->tail_count--;
		j3->tails[*next] = j3->tails[j3->tail_count];
		j3->tails[j3->tail_count] = NULL;
		released = inode;
		if (result == UFS_TAIL_FAILED) {
			j3->reclaim_lost = 1;
			j3->stats.tail_lost++;
		} else {
			j3->stats.tail_done++;
		}
	}

	/* A step that freed blocks or ended a file is progress; else it counts towards a stalled round. */
	if (result == UFS_TAIL_BUSY) {
		(*stuck)++;
	} else {
		*stuck = 0;
		j3->tail_stalled = 0;
		j3->stats.tail_blocks += freed;
	}
	if (*stuck != 0 && *stuck >= j3->tail_count) {
		*stuck = 0;
		j3->tail_stalled = 1;
		j3->tail_retry_at = clock_ticks() + kern_ms_to_ticks(J3_ROOM_RETRY_MS);
		waitq_wake_all(&j3->reclaim_idle);
	}
	mutex_unlock(&j3->lock);

	/*
	 * Lets the file go before the step is said to be over, so that a file
	 * with no name is queued before an unmount looks at the queue.
	 */
	if (released != NULL)
		inode_namespace_release(released);

	mutex_lock(&j3->lock);
	j3->tail_running = 0;
	waitq_wake_all(&j3->reclaim_idle);
}

/*
 * Frees one step's worth of the blocks past a held file's end, truncating it
 * to the length it has.  The file's I/O lock is only tried, and a write or
 * a resize that dropped it with work under way leaves the file for later.
 */
static enum ufs_tail_result
j3_tail_step(
	struct inode *inode,
	uint64_t *freed,
	int *error)
{
	struct ufs_truncate_run run;
	unsigned long irq;
	off_t size;
	nlink_t links;
	int left;
	int busy;

	*freed = 0;
	*error = 0;
	if (!mutex_trylock(&inode->i_io_lock))
		return UFS_TAIL_BUSY;

	/* A file with no name is freed whole once let go, and one already cleared needs nothing. */
	mutex_lock(&inode->i_lock);
	links = inode->i_linkcount;
	size = inode->i_size;
	mutex_unlock(&inode->i_lock);
	left = __atomic_load_n(&info(inode)->past_end_blocks, __ATOMIC_ACQUIRE);
	if (links == 0 || !left) {
		mutex_unlock(&inode->i_io_lock);
		return UFS_TAIL_DONE;
	}

	/* Blocks past the end may still be written while a change of the contents is under way. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);
	busy = inode->i_vm_resize_active != 0 || inode->i_vm_content_active != 0;
	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
	if (busy) {
		mutex_unlock(&inode->i_io_lock);
		return UFS_TAIL_BUSY;
	}

	/* One step of the truncate; the worker, not the driver, says what failed. */
	kern_memset(&run, 0, sizeof(run));
	run.flags = J3_TRUNC_SOFT | J3_TRUNC_WORKER;
	run.allowance = 1;
	*error = ufs_truncate_driver(inode, size, &run);
	*freed = run.freed;
	mutex_unlock(&inode->i_io_lock);

	/* What the step came to. */
	if (*error == ENOMEM)
		return UFS_TAIL_BUSY;
	if (*error == EROFS)
		return UFS_TAIL_STOPPED;
	if (*error != 0)
		return UFS_TAIL_FAILED;
	if (run.unfinished)
		return UFS_TAIL_PROGRESS;

	/* Succeeded: nothing is left past the end. */
	return UFS_TAIL_DONE;
}

/*
 * Starts the reclaim worker of a mount whose journal is opening: its
 * control block, the private inode it reclaims through, and its thread.
 */
static int
j3_worker_start(
	struct ufs_mount_state *ms)
{
	struct ufs_j3_worker *worker;
	struct thread *thread;
	int error;

	/* Takes the control block and the private inode. */
	worker = kern_calloc(1, sizeof(*worker));
	if (worker == NULL)
		return ENOMEM;
	worker->owner = kern_calloc(1, sizeof(*worker->owner));
	if (worker->owner == NULL) {
		kern_free(worker);
		return ENOMEM;
	}
	(void)mutex_init(&worker->lock, LOCK_RANK_DEVICE, "ufs reclaim worker");
	waitq_init(&worker->done, "ufs reclaim worker end");

	/* Two references: the worker's and the teardown's. */
	worker->ms = ms;
	worker->refs = 2U;
	worker->exited = 0;

	/* Creates the thread, which is handed the control block. */
	error = kthread_create(j3_reclaim_main, worker, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_free(worker->owner);
		kern_free(worker);
		return error;
	}

	/* Publishes the control block, then lets the thread run and end by itself. */
	mutex_lock(&ms->j3.lock);
	ms->j3.worker = worker;
	ms->j3.reclaim_stop = 0;
	mutex_unlock(&ms->j3.lock);
	thread->detached = 1;
	thread_start(thread);

	/* Succeeded: the worker waits for entries. */
	return 0;
}

/*
 * Queues an inode whose last reference went for the reclaim worker, with
 * the entry its last unlink took, or one taken now.  Reports 0 when the
 * journal does not take it (no worker, or the journal going out of
 * service): the caller then reclaims it itself.  Reports 1 when it was
 * queued, or when no memory was left for an entry: then its orphan is the
 * next mount's.
 */
static int
j3_reclaim_queue(
	struct ufs_mount_state *ms,
	struct inode *inode,
	struct ufs_j3_reclaim *entry)
{
	struct ufs_j3 *j3;
	struct ufs_ordered *run;
	unsigned n;
	unsigned from;
	unsigned first;
	unsigned pages;
	int taken;

	/* Takes an entry when the unlink took none. */
	j3 = &ms->j3;
	if (entry == NULL && j3->gate && j3->worker != NULL)
		entry = kern_calloc(1, sizeof(*entry));

	mutex_lock(&j3->lock);

	/* A journal without its worker takes nothing. */
	if (!j3->gate || j3->worker == NULL || j3->reclaim_stop) {
		mutex_unlock(&j3->lock);
		kern_free(entry);
		return 0;
	}

	/* Without memory for an entry the orphan is left for the next mount. */
	if (entry == NULL) {
		j3->reclaim_lost = 1;
		j3->stats.reclaim_lost++;
		mutex_unlock(&j3->lock);
		return 1;
	}

	/*
	 * Settles the inode's runs of new blocks in the running transaction:
	 * nothing reaches the blocks of a file without a name, and the seal
	 * need not write zeroes over them before the worker frees them.
	 */
	for (n = 0; n < j3->ordered_count; n++) {
		run = &j3->ordered[n];
		if (run->ino == (uint64_t)inode->i_ino && run->generation == info(inode)->generation)
			ufs_ordered_settle(run, 1, run->sector, run->sectors);
	}

	/*
	 * Counts the inode's pages of the closed transaction's runs that still
	 * need their bytes: that transaction may be sealed with the file still
	 * named, so the seal writes zeroes over them.
	 */
	for (n = 0; n < j3->closed_ordered_count; n++) {
		run = &j3->closed_ordered[n];
		if (run->ino != (uint64_t)inode->i_ino || run->generation != info(inode)->generation)
			continue;
		from = 0;
		while (ufs_ordered_unsettled(run, from, &first, &pages)) {
			j3->stats.reclaim_closed_pages += pages;
			from = first + pages;
		}
	}

	/* Fills the entry from the in-core inode and queues it. */
	j3_reclaim_fill(entry, inode);
	entry->from_scan = 0;
	if (j3->reclaim_tail != NULL)
		j3->reclaim_tail->next = entry;
	else
		j3->reclaim_head = entry;
	j3->reclaim_tail = entry;
	j3->reclaim_count++;
	j3->reclaim_user++;
	j3->stats.reclaim_queued++;
	waitq_wake_all(&j3->reclaim_wake);
	taken = 1;

	mutex_unlock(&j3->lock);

	/* Succeeded: the worker reclaims the inode. */
	return taken;
}

/*
 * Takes, for an operation about to drop an inode's last link, the entry
 * the reclaim worker will take the inode up with, before anything is
 * changed: the operation fails with ENOMEM instead of leaving an orphan.
 */
static int
j3_reclaim_reserve(
	struct ufs_mount_state *ms,
	struct inode *inode)
{
	struct ufs_j3_reclaim *entry;
	struct ufs_inode_info *ui;

	/* Only a journal with its worker takes entries, and an inode keeps one. */
	ui = info(inode);
	if (!ms->j3.gate || ms->j3.worker == NULL || ui->reclaim_entry != NULL)
		return 0;

	/* Takes the entry. */
	entry = kern_calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;

	mutex_lock(&inode->i_lock);

	/* Keeps it on the inode, unless another operation kept one meanwhile. */
	if (ui->reclaim_entry == NULL) {
		ui->reclaim_entry = entry;
		entry = NULL;
	}

	mutex_unlock(&inode->i_lock);

	/* Gives back an entry that was not kept. */
	kern_free(entry);

	/* Succeeded: the inode holds its entry. */
	return 0;
}

/* Gives back the entry of an inode that kept a link after all. */
static void
j3_reclaim_unreserve(
	struct inode *inode)
{
	struct ufs_j3_reclaim *entry;
	struct ufs_inode_info *ui;

	/* An inode without an entry, or without links, keeps what it has. */
	if (inode == NULL)
		return;
	ui = info(inode);
	entry = NULL;

	mutex_lock(&inode->i_lock);

	/* Takes the entry off an inode that still has a name. */
	if (inode->i_linkcount != 0) {
		entry = ui->reclaim_entry;
		ui->reclaim_entry = NULL;
	}

	mutex_unlock(&inode->i_lock);

	/* Gives it back. */
	kern_free(entry);
}

/*
 * Reports why a thread that waits for the reclaim queue since start gives
 * up while the worker cannot get memory: ENOMEM once the thread is sure to
 * leave, or once it has waited J3_RECLAIM_SHORT_MS from the later of its
 * start and the shortage's; else zero.  The journal lock is held.
 */
static int
j3_reclaim_shortage(
	struct ufs_j3 *j3,
	uint64_t start)
{
	uint64_t origin;

	/* A worker that gets memory is waited for. */
	if (j3->reclaim_short_since == 0)
		return 0;

	/* A thread on its way out does not wait for memory. */
	if (signal_fatal_pending(curthread) != SIGNAL_FATAL_NONE)
		return ENOMEM;

	/* Counts the wait from the later of the two starts. */
	origin = j3->reclaim_short_since - 1U;
	if (origin < start)
		origin = start;
	if (clock_ticks() - origin >= kern_ms_to_ticks(J3_RECLAIM_SHORT_MS))
		return ENOMEM;

	/* Succeeded: the thread waits on. */
	return 0;
}

/*
 * Waits, before an unlink begins and with no lock of the volume held,
 * while users' unlinks have left too many inodes for the worker; reports
 * ENOMEM, before anything changed, when the worker cannot get memory for
 * too long (j3_reclaim_shortage).
 */
static int
j3_reclaim_backpressure(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	uint64_t start;
	int error;

	/* A journal without its gate holds nothing back. */
	j3 = &ms->j3;
	if (!j3->gate)
		return 0;

	mutex_lock(&j3->lock);

	/* Waits for the worker to shrink the queue, or for the volume to stop. */
	start = clock_ticks();
	error = 0;
	while (j3->gate &&
	       j3->worker != NULL &&
	       !j3->reclaim_stop &&
	       j3->reclaim_user >= J3_RECLAIM_QUEUE_MAX &&
	       j3_writable(ms)) {
		error = j3_reclaim_shortage(j3, start);
		if (error != 0)
			break;
		j3_gate_sleep(j3, &j3->reclaim_idle, 0);
	}

	mutex_unlock(&j3->lock);

	/* Reports why the unlink cannot go on. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Waits, with no lock of the volume held, until the worker has reclaimed
 * every queued inode.  ENOMEM when the worker has been short of memory for
 * J3_RECLAIM_SHORT_MS of the wait, or for a thread on its way out.
 */
static int
j3_reclaim_wait_empty(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	uint64_t start;
	int error;

	j3 = &ms->j3;
	mutex_lock(&j3->lock);
	start = clock_ticks();
	error = 0;

	/* Waits for the queue to empty and the worker to rest, or for the volume to stop. */
	while (j3->worker != NULL &&
	       !j3->reclaim_stop &&
	       (j3->reclaim_count != 0 || j3->reclaim_running) &&
	       j3_writable(ms)) {
		error = j3_reclaim_shortage(j3, start);
		if (error != 0)
			break;
		j3_gate_sleep(j3, &j3->reclaim_idle, 0);
	}

	mutex_unlock(&j3->lock);

	/* Reports why the queue did not empty. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes the flusher's hook and the reclaim worker off the journal: the hook
 * is unregistered (a hook under way is waited out), the worker is asked to
 * end and waited out, and the entries it left are given back, their
 * orphans the next mount's.  Does nothing a second time.  No lock of the
 * volume is held.
 */
static void
j3_teardown(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;
	struct ufs_j3_worker *worker;
	struct ufs_j3_reclaim *entry;
	uint64_t sequence;

	/* Unregisters the hook, waiting out one that runs. */
	j3 = &ms->j3;
	if (j3->hooked) {
		(void)buf_flusher_hook(j3_hook, ms, 0);
		j3->hooked = 0;
	}

	/* Asks the worker to end. */
	mutex_lock(&j3->lock);
	j3->reclaim_stop = 1;
	worker = j3->worker;
	j3->worker = NULL;
	j3_gate_wake_all(ms);
	mutex_unlock(&j3->lock);

	/* Waits until the worker says it ended, then lets the teardown's reference go. */
	if (worker != NULL) {
		mutex_lock(&worker->lock);
		while (!worker->exited) {
			sequence = waitq_sequence(&worker->done);
			if (!worker->exited)
				(void)mutex_wait(&worker->lock, &worker->done, sequence, 0, 0);
		}
		mutex_unlock(&worker->lock);
		j3_worker_put(worker);
	}

	mutex_lock(&j3->lock);

	/* Gives back the entries left in the queue: their orphans are the next mount's. */
	while (j3->reclaim_head != NULL) {
		entry = j3->reclaim_head;
		j3->reclaim_head = entry->next;
		kern_free(entry);
		j3->reclaim_lost = 1;
		j3->stats.reclaim_lost++;
	}
	j3->reclaim_tail = NULL;
	j3->reclaim_count = 0;
	j3->reclaim_user = 0;

	mutex_unlock(&j3->lock);
}

/*
 * Closes the operation gate once no operation is in flight: later begins
 * charge nothing.  No lock of the volume is held.
 */
static void
j3_gate_close(
	struct ufs_mount_state *ms)
{
	struct ufs_j3 *j3;

	j3 = &ms->j3;
	mutex_lock(&j3->lock);

	/* Holds new begins back and waits out the operations in flight. */
	j3->drain = 1;
	while (j3->ops_active != 0)
		j3_gate_sleep(j3, &j3->op_idle, 0);

	/* Closes the gate and lets the waiters go, uncharged. */
	j3->gate = 0;
	j3->drain = 0;
	waitq_wake_all(&j3->drain_done);
	j3_wake_head(j3);

	/* None may still sleep on the reserve, which the volume gives up after. */
	while (j3->admit_head != NULL)
		j3_gate_sleep(j3, &j3->drain_done, 0);

	mutex_unlock(&j3->lock);
}

/*
 * Discards, after a stop, the running transaction and a closed one: drops
 * their cache lines unwritten, pinned or not, so that no later mount in
 * this boot reads what was never sealed.  The volume's long references to
 * cache lines are let go first.  A line in use is tried again for a while;
 * one that stays in use reports EBUSY, the tables kept for a later try.  A
 * mount that is going whatever this answers (last) waits longer, for a disk
 * that is slow to end a transfer.
 * From the first try on, the volume's metadata reads and data maps are
 * refused (read_poisoned): the cache may hold some of the discarded lines
 * and not others.  A line that still waits to write a block of the
 * neighbouring partition, or of an earlier commit, stays unpinned, and only
 * the transactions' blocks in it are given up (buf_discard_range).  No lock
 * of the volume is held, and no operation is in flight.
 */
static int
j3_discard(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	int last)
{
	struct ufs_j3 *j3;
	const struct ufs_j3_range *range;
	struct buf_left left;
	uint64_t block;
	uint32_t blocks;
	unsigned attempts;
	unsigned attempt;
	unsigned busy;
	unsigned n;
	int error;

	/* Refuses the volume's reads from here on. */
	j3 = &ms->j3;
	j3->read_poisoned = 1;
	j3->stats.stopped_discard++;

	/* A closed transaction is never sealed again: its descriptor goes, its ranges stay to be dropped. */
	mutex_lock(&j3->lock);
	j3->closed_descriptor = NULL;
	j3->closed_desc_sectors = 0;
	mutex_unlock(&j3->lock);

	/* Lets the mount's view of a cylinder group's lines go. */
	mutex_lock(&ms->lock);
	buf_view_release(&ms->cg_view);
	ms->cg_valid = 0;
	mutex_unlock(&ms->lock);

	/*
	 * Drops the lines of both transactions, trying again a while while some
	 * are in use.  One record serves every call, so that a disk that stopped
	 * answering is read once.
	 */
	kern_memset(&left, 0, sizeof(left));
	busy = 0;
	attempts = J3_DISCARD_RETRY;
	if (last)
		attempts = J3_DISCARD_LAST_RETRY;
	for (attempt = 0; attempt < attempts; attempt++) {
		busy = 0;

		/* The running transaction's ranges. */
		for (n = 0; j3->ranges != NULL && n < j3->range_count; n++) {
			range = &j3->ranges[n];
			ufs_sector_blocks(mountp->m_disk, range->lba, range->count, &block, &blocks);
			error = buf_discard_range(mountp->m_disk, block, blocks, &left);
			if (error == EBUSY)
				busy++;
		}

		/* The closed transaction's, sealed or not: replay applies a sealed one again. */
		for (n = 0; j3->closed_ranges != NULL && n < j3->closed_count; n++) {
			range = &j3->closed_ranges[n];
			ufs_sector_blocks(mountp->m_disk, range->lba, range->count, &block, &blocks);
			error = buf_discard_range(mountp->m_disk, block, blocks, &left);
			if (error == EBUSY)
				busy++;
		}

		/* Every line dropped. */
		if (busy == 0)
			break;

		/* Gives the lines' users a moment. */
		sched_sleep(clock_ticks() + kern_ms_to_ticks(J3_DISCARD_WAIT_MS));
	}

	/* A mount that goes whatever this answers leaves such lines pinned: nothing uncommitted reaches the disk. */
	if (busy != 0 && last) {
		kern_logf("ufs: %s: %u journaled ranges could not be discarded; the disk's cache holds them until it is made again\n",
			  mountp->m_disk->d_name,
			  busy);
		return EBUSY;
	}

	/* Lines that stayed in use keep the volume mounted, stopped. */
	if (busy != 0) {
		j3->stats.discard_busy += busy;
		kern_logf("ufs: %s: %u journaled ranges could not be discarded after the volume stopped; it stays mounted\n",
			  mountp->m_disk->d_name,
			  busy);
		return EBUSY;
	}

	/*
	 * Lets go of the lines that stay for other blocks, as a commit would.  A
	 * pin left behind holds back what an earlier commit left in the line,
	 * and the next mount's replay of it: no sync writes a pinned line, and
	 * the replay would be recorded as applied without being on the disk.
	 */
	j3_unpin_ranges(mountp, j3->ranges, j3->range_count, j3->sequence);
	j3_unpin_ranges(mountp, j3->closed_ranges, j3->closed_count, j3->closed_sequence);

	/* Empties both transactions. */
	mutex_lock(&j3->lock);
	j3->range_count = 0;
	j3->logged_sectors = 0;
	if (j3->index != NULL)
		kern_memset(j3->index, 0, sizeof(unsigned) * 2U * j3->ranges_max);
	if (j3->freed != NULL)
		kern_memset(j3->freed, 0, sizeof(uint64_t) * j3->freed_max);
	j3->freed_count = 0;
	j3->closed_count = 0;
	if (j3->closed_freed != NULL)
		kern_memset(j3->closed_freed, 0, sizeof(uint64_t) * j3->freed_max);
	j3->closed_freed_count = 0;
	if (j3->pending != NULL)
		kern_memset(j3->pending, 0, sizeof(uint32_t) * j3->pending_groups);
	if (j3->closed_pending != NULL)
		kern_memset(j3->closed_pending, 0, sizeof(uint32_t) * j3->pending_groups);
	j3->closed_descriptor = NULL;
	j3->closed_desc_sectors = 0;
	mutex_unlock(&j3->lock);

	/* Succeeded: nothing of either transaction is left in the cache. */
	return 0;
}

/*
 * Writes every committed home and records every commit as applied, with the
 * journal still in service, for an unmount; *sequence is the running
 * transaction's, which holds nothing yet.  EBUSY when something is pending.
 * A header that could not be written or made durable is a failed commit
 * step (j3_commit_failed): one that passes leaves the mount as it was, and
 * any other stops the volume, as the one on disk may be behind the commits.
 */
static int
j3_record_applied(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	uint64_t *sequence)
{
	struct ufs_j3 *j3;
	int pending;
	int error;

	/* Waits out a commit under way, and notes where the journal stands. */
	j3 = &ms->j3;
	mutex_lock(&j3->lock);
	j3_commit_wait(j3);
	pending = j3_commit_pending(j3);
	*sequence = j3->sequence;
	mutex_unlock(&j3->lock);
	if (pending)
		return EBUSY;

	/* Writes the committed homes. */
	error = j3_durable(mountp);
	if (error != 0)
		return error;
	if (j3->extents == NULL)
		return 0;

	/* Records every commit as applied, durably. */
	j3->applied = *sequence - 1U;
	error = j3_write_header(mountp, j3);
	if (error == 0)
		error = j3_durable(mountp);
	if (error != 0) {
		/* Memory is the next unmount's to wait for: no commit is waiting. */
		if (error != ENOMEM) {
			mutex_lock(&j3->lock);
			j3_commit_failed(mountp, j3, "the journal could not be recorded as applied", error);
			mutex_unlock(&j3->lock);
		}

		return error;
	}

	/* Succeeded: nothing of the journal is left to replay. */
	return 0;
}

/*
 * Takes the journal out of service.
 *
 * With commit (an unmount): the reclaim worker first ends its queue, what
 * runs is committed, and everything is written home and recorded as applied
 * (j3_record_applied), all while everything still works, so that a failure
 * of any of it leaves the mount as it was.  Then the hook and the worker are
 * taken off (j3_teardown) and the gate closes.  What came meanwhile is
 * committed, written home and recorded once more; a failure there stops the
 * volume, so that no write goes past a header left behind.  A last commit
 * that fails makes it a stopped volume, reported to the unmount.  Without
 * commit (a mount that failed, a final unmount): the running transaction's
 * pinned sectors are let go unlogged.  A stopped volume commits and unpins
 * nothing: both transactions are discarded (j3_discard), and an unmount
 * whose discard left lines in use fails with EBUSY, the journal kept in
 * service for the next try.
 */
static int
j3_close(
	struct mount *mountp,
	struct ufs_mount_state *ms,
	int commit)
{
	struct buf_reserve_use use;
	struct ufs_j3 *j3;
	uint64_t sequence;
	unsigned round;
	int recorded;
	int record;
	int stopped;
	int pending;
	int error;

	/* Ends the worker's queue and commits while everything still runs. */
	j3 = &ms->j3;
	error = 0;
	recorded = 0;
	sequence = 0;
	stopped = !j3_writable(ms);
	if (commit && j3->active && j3->gate && !stopped) {
		/* No further step past a file's end starts; the one under way ends. */
		mutex_lock(&j3->lock);
		j3->tail_hold = 1;
		while (j3->worker != NULL && !j3->reclaim_stop && j3->tail_running != 0)
			j3_gate_sleep(j3, &j3->reclaim_idle, 0);
		mutex_unlock(&j3->lock);

		/* The worker reclaims what is queued first. */
		error = j3_reclaim_wait_empty(ms);

		/* The files it still holds get their sizes written. */
		if (error == 0)
			error = j3_tail_persist(ms);

		/* Commits until nothing is pending; a failure leaves the mount running. */
		pending = 0;
		for (round = 0; error == 0 && round < 4U; round++) {
			error = j3_commit(ms, mountp, J3_COMMIT_SEALED);
			if (error != 0)
				break;
			mutex_lock(&j3->lock);
			pending = j3_commit_pending(j3);
			mutex_unlock(&j3->lock);
			if (!pending)
				break;
		}
		if (error == 0 && pending)
			error = EBUSY;
		if (error == 0) {
			stopped = !j3_writable(ms);

			/* Writes the homes and the header before anything is taken down. */
			if (!stopped) {
				error = j3_record_applied(mountp, ms, &sequence);
				if (error == 0)
					recorded = 1;
			}
		}
		if (error != 0) {
			/* The mount stays, and so do the worker's steps. */
			mutex_lock(&j3->lock);
			j3->tail_hold = 0;
			waitq_wake_all(&j3->reclaim_wake);
			mutex_unlock(&j3->lock);
			return error;
		}
	}

	/*
	 * Takes the hook and the worker off, and closes the gate; for an
	 * unmount, a stop that came meanwhile (a hook's commit under way) is
	 * a stop too.
	 */
	j3_teardown(ms);
	j3_gate_close(ms);
	if (commit && !j3_writable(ms))
		stopped = 1;

	/* With no operation admitted, this thread alone takes the operations' lines. */
	buf_reserve_enter(&use, j3->reserve, BUF_RESERVE_OPERATION);

	/*
	 * A journal that goes without a commit takes its changes with it: a
	 * line let go here would be written by whoever writes the disk next,
	 * though nothing committed it.
	 */
	if (!commit && j3->active && j3->ranges != NULL) {
		mutex_lock(&j3->lock);
		if (j3->range_count != 0 || j3->closed_count != 0)
			stopped = 1;
		mutex_unlock(&j3->lock);
	}

	/* A stopped volume discards both transactions, the commit's unmount failing while lines stay in use. */
	if (stopped && j3->active && j3->ranges != NULL) {
		mutex_lock(&j3->lock);
		j3_commit_wait(j3);
		mutex_unlock(&j3->lock);
		error = j3_discard(mountp, ms, !commit);

		/* Without a commit nothing tries again, and the discard has waited longer. */
		if (error != 0 && commit) {
			buf_reserve_leave(&use);
			return error;
		}
		error = 0;
	}

	/*
	 * Ends the running transaction -- committed when asked, else its
	 * pinned sectors let go unlogged -- and carries no more writes.  A
	 * commit a sync is still writing is waited out first.
	 */
	mutex_lock(&j3->lock);

	/* Waits out a commit a sync is still writing. */
	j3_commit_wait(j3);

	/* Nothing that came since the header was written leaves nothing to record. */
	record = commit && !stopped;
	if (record &&
	    recorded &&
	    j3->sequence == sequence &&
	    !j3_commit_pending(j3))
		record = 0;

	/* Commits what is pending when asked, else lets the pinned sectors go unlogged. */
	if (stopped) {
		/* The discard left nothing to commit or let go. */
	} else if (record &&
	    j3->active &&
	    j3->ranges != NULL) {
		/* Seals a commit whose sealing failed, then commits what runs. */
		pending = j3_commit_pending(j3);
		while (pending && error == 0) {
			error = j3_commit_now(ms, mountp);
			pending = j3_commit_pending(j3);
		}

		/*
		 * A last commit that fails leaves new blocks that neither data nor
		 * zeroes reached, and the tables that say which go with the journal.
		 * The volume takes no more writes, which would go past what the
		 * journal holds, and is then as any stopped one: what no commit
		 * sealed is discarded (j3_discard), and the volume reads nothing
		 * more.  Where lines stay in use the journal is kept in service, for
		 * the next unmount to try again.
		 */
		if (error != 0) {
			kern_logf("ufs: %s: the last commit failed; the volume is not read any more\n",
				  mountp->m_disk->d_name);
			stop_writing(mountp, "the journal's last commit failed", error);
			mutex_unlock(&j3->lock);
			if (j3_discard(mountp, ms, 0) != 0) {
				buf_reserve_leave(&use);
				return error;
			}
			mutex_lock(&j3->lock);
		}
	} else if (!commit && j3->ranges != NULL) {
		j3_unpin_ranges(mountp, j3->ranges, j3->range_count, j3->sequence);
		j3_unpin_ranges(mountp, j3->closed_ranges, j3->closed_count, j3->closed_sequence);
	}

	/* Carries no more writes. */
	j3->active = 0;

	mutex_unlock(&j3->lock);

	/* Writes the homes of what came meanwhile. */
	if (record && error == 0)
		error = j3_durable(mountp);

	/* Records every commit as applied, so that the next mount replays none. */
	if (record &&
	    error == 0 &&
	    j3->extents != NULL) {
		j3->applied = j3->sequence - 1U;
		error = j3_write_header(mountp, j3);
		if (error == 0)
			error = j3_durable(mountp);
	}

	/* With the header behind the commits, the volume takes no later write. */
	if (record && error != 0)
		stop_writing(mountp, "the journal could not be recorded as applied", error);

	/* Gives back the ordered runs once no write over them is in flight. */
	mutex_lock(&j3->lock);
	j3_ordered_release(j3);
	mutex_unlock(&j3->lock);
	j3->mountp = NULL;

	/* Gives back the memory of the running and the closed transaction. */
	j3_tables_free(j3);
	j3->range_count = 0;
	j3->closed_count = 0;
	j3->closed_freed_count = 0;
	j3->closed_desc_sectors = 0;
	buf_reserve_leave(&use);

	/* Reports why the last commit failed. */
	if (error != 0)
		return error;

	/* Succeeded: the journal is out of service with everything home. */
	return 0;
}

/*
 * Asks whether a name is the journal file in the root directory.  The name
 * is the volume's own: nothing through the VFS may create, open, remove or
 * rename onto it, and a directory listing skips it.
 */
static int
j3_hidden(
	const struct inode *directory,
	const struct componentname *component)
{
	struct ufs_mount_state *ms;
	size_t length;
	int differs;

	/* Only the root directory holds the journal. */
	if (directory->i_ino != UFS_ROOT_INO)
		return 0;

	/* A mount without state has no journal. */
	ms = state(directory->i_mount);
	if (ms == NULL)
		return 0;

	/* The journal's own lookups see the name. */
	if (ms->j3.creating)
		return 0;

	/* Compares the name with the journal's, length first. */
	length = kern_strlen(J3_NAME);
	if (component->cn_namelen != length)
		return 0;
	differs = kern_memcmp(component->cn_nameptr, J3_NAME, length);
	if (differs != 0)
		return 0;

	/* Succeeded: the name is the journal's. */
	return 1;
}

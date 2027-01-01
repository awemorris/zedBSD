/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One operation of the file system at a time, with each of its allocations
 * and reads failing in turn.  After each, what the volume holds, read again
 * after a remount, has to be what the answer said.
 *
 * The ways of failing: (all) the k-th allocation and every one after it;
 * (one) the k-th allocation alone; (read) the k-th read and every one after
 * it; (readone) the k-th read alone; (evict) at the k-th allocation the
 * cache lines nothing pins are taken away, and every read after it fails;
 * (evictone) the same, one read failing; (transient) the k-th allocation and
 * the three after it; (twopoint) the k-th and the third after it.  On a volume
 * with the batched journal also: (squeeze) at the k-th allocation the lines
 * nothing pins or keeps are taken away, and every allocation after it fails,
 * each taking them away again; (lock) at the k-th mutex taken the cache is
 * written back and those lines are taken away, every allocation after it
 * fails, and every later mutex takes them away again, which tries the places
 * where the operation allocates nothing.  Two ways of the batched journal
 * have no k: (lines-gone) the cache is written back and dropped before the
 * operation, and no line can be made until the volume has been synced: the
 * operation has to answer as it does with memory, the volume stays in
 * service and fsck finds nothing; (heap-after) every allocation but the
 * cache's lines fails from the first line the operation pins, to the same
 * end, the operation answering success or ENOMEM.  Pages of memory count as
 * allocations.  Each way runs with the cache warm, emptied before the
 * operation (drop), after a remount (cold), and with the slab of the buffer
 * headers full, for each k from 0 until one the operation never reaches.
 *
 * While the volume does not stop:
 *  - a call that answered success left the state the same call leaves with
 *    nothing failing;
 *  - one that answered failure left the state before it or after it;
 *  - a write left the size max(size before, offset + bytes answered), with
 *    the bytes answered written, those of the rest of its range either old
 *    or new, and every other byte as it was;
 *  - a truncate that answered success left the size asked; one that
 *    answered failure left the size before and every byte as it was (a
 *    setattr that changes the size and the mode may leave the size asked
 *    with the mode as it was); the bytes below the size left as they were.
 *    On the tail journal and without a journal, a shrink that answered
 *    failure may also have left a size between the one asked and the one
 *    before (a few of these are asked again with nothing failing, and reach
 *    the size);
 *  - growing a file after a truncate shrank it, by a truncate, a write at
 *    its end or an allocation, shows nothing but zeroes and the new bytes,
 *    both at once and after a remount;
 *  - the size fstat tells after a truncate is the one the volume holds, and
 *    a truncate that answered success left the size asked, stopped or not;
 *  - writing after a shrink cut short, at the end or past a hole, also
 *    once another file has taken blocks it freed, shows nothing but zeroes
 *    and the new bytes;
 *  - on the tail journal, filling the volume with another file after a
 *    shrink cut short, so that every block it freed is taken, leaves the
 *    file as it was and the other one with its own bytes;
 *  - growing the file afterwards shows zeroes past that size;
 *  - what a remount reads is what was in memory after the call.
 * Where the volume stopped, a sync or the unmount answered an error.
 * Everywhere, what was there before the operation is as it was, but what
 * it writes may hold the new byte.  Where the volume stopped on a truncate
 * that answered failure, the bytes past the size asked may also read as
 * zero (a truncate cut short leaves the size and has freed blocks); those
 * places are counted apart.
 * A run may not stop the volume, or leave fsck something allowed, at more
 * places than the table of operations says.
 * fsck reads the volume left after each place.  It may find nothing, but for
 * two kinds of places: where the volume stopped, fragments, inodes and
 * counts that show something used which is free; where the call answered
 * failure, an inode that records fewer sectors than it has.
 *
 * One thing past the end is let through, and counted apart: on the tail
 * journal, a write that answered failure after the cache lines were taken
 * away may leave its own bytes past the end, to show when the file grows.
 *
 * Build and run it with tests/ufs-short-memory-sweep-host-test.sh.  A
 * scenario is named by its operation; it ends with "NAME: PASS".
 */

#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"

extern char *getenv(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int system(const char *);

/* More places than any operation reaches. */
#define PLACES		12000

/* The bytes a write or a read moves at once. */
#define CHUNK		4096U

/* The byte of the superblock, on the volume, that marks it clean. */
#define SUPERBLOCK_CLEAN	(65536U + 209U)

/* The room of a description of the tree. */
#define SNAPSHOT	1400

/* How long a name of the long kind is. */
#define LONG_NAME	230U

/* The bytes of the file no operation touches. */
#define KEEP_BYTES	20000U

/* How the check of a volume's image answers when it finds what a place may leave. */
#define CHECK_ALLOWED	3
#define CHECK_REPAIRED	4

/* How many truncates cut short partway are asked again. */
#define RETRIES		4U

/* The bytes a write after a shrink cut short puts down, and the hole before one past it. */
#define PAST_BYTES	20000U
#define PAST_HOLE	60000

/* The bytes past the size a shrink left, grown right after it in the same mount. */
#define GROWN		250000

/* A file of this many bytes and more makes the cache keep pages of its own for good. */
#define LARGE_BYTES	(1024U * 1024U)

/* The bytes of the file that takes blocks a truncate freed. */
#define OTHER_BYTES	200000U

/* How many times a tail volume is filled after a shrink cut short. */
#define FILLS		3U

/* The places on the volume of the superblock's count of free blocks. */
#define FREE_BLOCKS	(65536U + 1016U)

/* The most extents of a file kept. */
#define EXTENTS		64U

/* The extents of a file, in sectors. */
struct sectors {
	uint64_t start[EXTENTS];
	uint64_t end[EXTENTS];
	unsigned count;
};

/* The fault a write's own bytes past the end are reported with. */
static const char past_end[] = "bytes past the end show when it grows";

/* The ways of failing. */
enum way {
	WAY_ALL,
	WAY_ONE,
	WAY_READ,
	WAY_READONE,
	WAY_EVICT,
	WAY_EVICTONE,
	WAY_TRANSIENT,
	WAY_TWOPOINT,
	WAY_SQUEEZE,
	WAY_LOCK,
	WAY_LINES_GONE,
	WAY_HEAP_AFTER,
	WAYS
};

/* The states of the cache before the operation. */
enum warmth {
	WARM,
	DROP,
	COLD,
	SLAB_FULL,
	WARMTHS
};

/* Maximum buffer views held while filling the active header slab to zero free slots. */
#define SLAB_FILL_MAX	64U

/* What an operation changes, which decides what is checked. */
enum class {
	CHANGES_NAMES,
	CHANGES_CONTENT,
	CHANGES_SIZE,
	CHANGES_MAP
};

/* What else is set up before the operation. */
#define SET_HOLE_NEXT	0x01U	/* a written block at 2 MiB */
#define SET_SUB_FILE	0x02U	/* a file a of the subdirectory */
#define SET_SUB_DIR	0x04U	/* a directory a of the subdirectory */
#define SET_DEEP	0x08U	/* a block far past the second indirect */
#define SET_FULL_DIR	0x10U	/* a directory with no room left */
#define SET_FULL_SUB	0x20U	/* a subdirectory of two blocks */
#define SET_OTHER	0x40U	/* a second name b */
#define SET_XATTR_PAIR	0x80U	/* small and two-block extended attributes on a */
#define SET_XATTR_BIG	0x100U	/* only a two-block extended attribute on a */
#define SET_NOSPACE	0x200U	/* volume filled and freed into the running transaction */
#define SET_DIRTY_TX	0x400U	/* uncommitted name creation in the running transaction */
#define SET_GROW_AFTER	0x800U	/* grown by a truncate right after the operation */
#define SET_APPEND_AFTER 0x1000U	/* grown by a write at its end right after the operation */
#define SET_MAP_AFTER	0x2000U	/* grown by an allocation right after the operation */
#define SET_UNPUBLISHED	0x4000U	/* the operation's size change is published to nobody */

/* One operation: what it starts from and what it does. */
struct operation {
	const char *name;
	long (*run)(void);
	int type;		/* of the file a */
	uint64_t bytes;		/* of the file a */
	enum class class;
	unsigned setup;

	/*
	 * The most places of a run that may stop the volume, and the most that
	 * may leave fsck something allowed: without the tail journal and with
	 * it.  The runs are the same each time, so a change that stops more
	 * often, or leaves more behind, goes past them.
	 */
	struct {
		unsigned stopped;
		unsigned allowed;
	} limit[2];
};

static long op_append(size_t length);
static long op_append1(void);
static long op_append12k(void);
static long op_append300k(void);
static long op_overlap(void);
static long op_hole(void);
static long op_holenext(void);
static long op_holebig(void);
static long op_datamap(void);
static long op_datamap_block(void);
static long op_datamap_deep(void);
static long op_create(void);
static long op_mkdir(void);
static long op_mknod(void);
static long op_symlink(void);
static long op_symlink_long(void);
static long op_link(void);
static long op_unlink(void);
static long op_rmdir(void);
static long op_rename(void);
static long op_renameinto(void);
static long op_replace(void);
static long op_replaceinto(void);
static long op_chmod(void);
static long op_chown(void);
static long op_setattr_size(void);
static long op_setxattr(void);
static long op_setxattr_big(void);
static long op_removexattr_part(void);
static long op_removexattr_all(void);
static long op_truncate_all(void);
static long op_truncate_part(void);
static long op_truncate_deep(void);
static long op_truncate_same(void);
static long op_truncate_blocks(void);
static long op_grow(void);
static long op_pwrite_nospace(void);
static long op_commit_short(void);
static long truncate_a(off_t size);
static long write_at(off_t offset, size_t length);
static long create_one(int type);
static long map_at(off_t offset, uint64_t length);
static void prepare_operation(void);
static void make_files_first(void);
static void note_spread(void);
static void pre_fill_volume(void);
static void slab_fill_acquire(void);
static void slab_fill_release(void);
static void write_pages_back(struct inode *file);
static off_t truncate_target(void);
static const char *grow_after(void);
static void start_read_ahead(void);

static const struct operation operations[] = {
	{ "append1", op_append1, INODE_REG, 4096, CHANGES_CONTENT, 0, { { 0, 0 }, { 3, 0 } } },
	{ "append12k", op_append12k, INODE_REG, 4096, CHANGES_CONTENT, 0, { { 0, 0 }, { 32, 0 } } },
	{ "append12ku", op_append12k, INODE_REG, 5000, CHANGES_CONTENT, 0, { { 0, 0 }, { 68, 36 } } },
	{ "append300k", op_append300k, INODE_REG, 90000, CHANGES_CONTENT, 0, { { 0, 0 }, { 735, 36 } } },
	{ "overlap", op_overlap, INODE_REG, 9000, CHANGES_CONTENT, 0, { { 0, 0 }, { 46, 36 } } },
	{ "hole", op_hole, INODE_REG, 9000, CHANGES_CONTENT, 0, { { 0, 0 }, { 94, 73 } } },
	{ "holenext", op_holenext, INODE_REG, 9000, CHANGES_CONTENT, SET_HOLE_NEXT, { { 0, 0 }, { 56, 40 } } },
	{ "holebig", op_holebig, INODE_REG, 9000, CHANGES_CONTENT, 0, { { 0, 0 }, { 366, 110 } } },
	{ "datamap", op_datamap, INODE_REG, 8192, CHANGES_MAP, 0, { { 0, 0 }, { 0, 0 } } },
	{ "datamap-block", op_datamap_block, INODE_REG, 100000, CHANGES_MAP, 0, { { 0, 0 }, { 0, 0 } } },
	{ "datamap-deep", op_datamap_deep, INODE_REG, 0, CHANGES_MAP, SET_DEEP, { { 0, 0 }, { 0, 0 } } },
	{ "create", op_create, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 7, 0 } } },
	{ "create-grow", op_create, INODE_REG, 100, CHANGES_NAMES, SET_FULL_DIR, { { 0, 0 }, { 7, 0 } } },
	{ "mkdir", op_mkdir, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 42, 0 } } },
	{ "mknod", op_mknod, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 7, 0 } } },
	{ "symlink", op_symlink, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 7, 0 } } },
	{ "symlink-long", op_symlink_long, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 7, 0 } } },
	{ "link", op_link, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 5, 0 } } },
	{ "unlink", op_unlink, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 5, 0 } } },
	{ "rmdir", op_rmdir, INODE_DIR, 0, CHANGES_NAMES, 0, { { 0, 0 }, { 5, 0 } } },
	{ "rename", op_rename, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 5, 0 } } },
	{ "rename-into", op_renameinto, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 8, 0 } } },
	{ "rename-grow", op_renameinto, INODE_REG, 100, CHANGES_NAMES, SET_FULL_SUB, { { 0, 0 }, { 8, 0 } } },
	{ "rename-dir", op_renameinto, INODE_DIR, 0, CHANGES_NAMES, 0, { { 0, 0 }, { 10, 0 } } },
	{ "replace", op_replace, INODE_REG, 100, CHANGES_NAMES, SET_OTHER, { { 0, 0 }, { 27, 0 } } },
	{ "replace-into", op_replaceinto, INODE_REG, 100, CHANGES_NAMES, SET_SUB_FILE, { { 0, 0 }, { 28, 0 } } },
	{ "replace-dir", op_replaceinto, INODE_DIR, 0, CHANGES_NAMES, SET_SUB_DIR, { { 0, 0 }, { 30, 0 } } },
	{ "chmod", op_chmod, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 3, 0 } } },
	{ "chown", op_chown, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 3, 0 } } },
	{ "setattr-size", op_setattr_size, INODE_REG, 65536, CHANGES_SIZE, 0, { { 0, 0 }, { 104, 0 } } },
	{ "setxattr", op_setxattr, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 34, 0 } } },
	{ "setxattr-big", op_setxattr_big, INODE_REG, 100, CHANGES_NAMES, 0, { { 0, 0 }, { 34, 0 } } },
	{ "removexattr-part", op_removexattr_part, INODE_REG, 100, CHANGES_NAMES, SET_XATTR_PAIR, { { 0, 0 }, { 5, 0 } } },
	{ "removexattr-all", op_removexattr_all, INODE_REG, 100, CHANGES_NAMES, SET_XATTR_BIG, { { 0, 0 }, { 7, 0 } } },
	{ "truncate-all", op_truncate_all, INODE_REG, 65536, CHANGES_SIZE, 0, { { 0, 0 }, { 110, 0 } } },
	{ "truncate-part", op_truncate_part, INODE_REG, 200000, CHANGES_SIZE, 0, { { 0, 0 }, { 261, 0 } } },
	{ "truncate-deep", op_truncate_deep, INODE_REG, 1100U * 8192U, CHANGES_SIZE, 0, { { 0, 0 }, { 9999, 9999 } } },
	{ "truncate-same", op_truncate_same, INODE_REG, 200000, CHANGES_SIZE, 0, { { 0, 0 }, { 5, 0 } } },
	{ "truncate-same-unpublished", op_truncate_same, INODE_REG, 200000, CHANGES_SIZE, SET_UNPUBLISHED, { { 0, 0 }, { 5, 0 } } },
	{ "grow-after", op_truncate_part, INODE_REG, 200000, CHANGES_SIZE, SET_GROW_AFTER, { { 0, 0 }, { 214, 0 } } },
	{ "append-after", op_truncate_part, INODE_REG, 200000, CHANGES_SIZE, SET_APPEND_AFTER, { { 0, 0 }, { 214, 0 } } },
	{ "datamap-after", op_truncate_blocks, INODE_REG, 200000, CHANGES_SIZE, SET_MAP_AFTER, { { 0, 0 }, { 204, 0 } } },
	{ "grow", op_grow, INODE_REG, 5000, CHANGES_SIZE, 0, { { 0, 0 }, { 60, 0 } } },
	{ "pwrite-nospace", op_pwrite_nospace, INODE_REG, 4096, CHANGES_CONTENT, SET_NOSPACE, { { 0, 0 }, { 0, 0 } } },
	{ "commit-short", op_commit_short, INODE_REG, 100, CHANGES_NAMES, SET_DIRTY_TX, { { 0, 0 }, { 0, 0 } } }
};

/* The operation the scenario runs, by its name. */
static const char *operation_name;
static const struct operation *operation;

/*
 * The places whose file a name is written for lies in another inode block
 * than both directories, those whose two directories lie in different ones,
 * and the highest inode number a place made.
 */
static unsigned spread_target;
static unsigned spread_directories;
static uint64_t highest_inode;

/* The directory the operation works in and its subdirectory, and the file a. */
static struct inode *work;
static struct inode *sub;
static struct inode *file_a;

/* The inode numbers of a and of the second file, to tell who a name is. */
static uint64_t number_a;
static uint64_t number_b;

/* Where the operation wrote, and the size before it. */
static off_t write_offset;
static size_t write_length;
static off_t size_before;

/* Where the pages written back after a map allocation end, or 0 with none. */
static off_t paged_to;

/*
 * The size a truncate asked, past which it removes the bytes, or -1.  Where
 * the volume stopped on the truncate, those bytes may read as zero in a file
 * left at its old size (cut_allowed), as the zero fill can reach the disk
 * before the new size does; cut_seen tells that one did.
 */
static off_t cut_from;
static int cut_allowed;
static int cut_seen;

/* The size a truncate asked, and the one fstat told after it. */
static off_t asked_size;
static off_t told_size;

/* What growing the file right after the operation showed, or NULL. */
static const char *grown_verdict;

/* The sectors the file a held before a truncate. */
static struct sectors before_sectors;

/* The directory of the place before, to be removed; 0 length before any. */
static char previous[16];

/*
 * The reclaim worker of the mount, the thread made by it: a read-ahead a
 * large file starts makes another one after it.
 */
static void (*reclaim_entry)(void *);
static void *reclaim_argument;

/* The volume as it was before the place that runs. */
static uint8_t *before_place;

/*
 * The places of a run without the tail journal where the media answered no
 * read from the failing one on and the volume stopped: it cannot read the
 * metadata it must write or undo, so it has to stop.  An operation that is
 * not named here never stops on them.
 */
struct unread_limit {
	const char *operation;
	unsigned stopped;
};

static const struct unread_limit unread_limits[] = {
	{ "append12k", 1 },
	{ "append12ku", 1 },
	{ "append300k", 1 },
	{ "overlap", 1 },
	{ "hole", 1 },
	{ "holenext", 1 },
	{ "holebig", 1 },
	{ "datamap", 6 },
	{ "datamap-deep", 1 },
	{ "create", 8 },
	{ "create-grow", 8 },
	{ "mkdir", 8 },
	{ "mknod", 8 },
	{ "symlink", 8 },
	{ "symlink-long", 8 },
	{ "link", 1 },
	{ "unlink", 1 },
	{ "rmdir", 1 },
	{ "rename", 1 },
	{ "rename-into", 1 },
	{ "rename-grow", 2 },
	{ "rename-dir", 1 },
	{ "replace", 1 },
	{ "replace-into", 1 },
	{ "replace-dir", 2 },
	{ "setxattr", 2 },
	{ "setxattr-big", 2 }
};

/* Measured limits for the volume without a journal. */
struct extra_limit {
	const char *volume;
	const char *operation;
	unsigned stopped;
	unsigned allowed;
	unsigned repaired;
};

static const struct extra_limit extra_limits[] = {
	{ "noj3", "append1", 0, 0, 0 },
	{ "noj3", "append12k", 6, 6, 0 },
	{ "noj3", "append12ku", 6, 6, 0 },
	{ "noj3", "append300k", 6, 6, 0 },
	{ "noj3", "overlap", 4, 4, 0 },
	{ "noj3", "hole", 17, 17, 0 },
	{ "noj3", "holenext", 4, 20, 0 },
	{ "noj3", "holebig", 17, 17, 0 },
	{ "noj3", "datamap", 10, 10, 0 },
	{ "noj3", "datamap-block", 0, 0, 0 },
	{ "noj3", "datamap-deep", 8, 8, 0 },
	{ "noj3", "create", 11, 4, 7 },
	{ "noj3", "create-grow", 11, 4, 7 },
	{ "noj3", "mkdir", 11, 4, 7 },
	{ "noj3", "mknod", 11, 4, 7 },
	{ "noj3", "symlink", 11, 4, 7 },
	{ "noj3", "symlink-long", 11, 4, 7 },
	{ "noj3", "link", 4, 4, 0 },
	{ "noj3", "rename", 4, 4, 0 },
	{ "noj3", "rename-into", 4, 4, 0 },
	{ "noj3", "rename-dir", 4, 4, 0 },
	{ "noj3", "chmod", 0, 0, 0 },
	{ "noj3", "chown", 0, 0, 0 },
	{ "noj3", "setattr-size", 23, 23, 0 },
	{ "noj3", "setxattr", 17, 17, 0 },
	{ "noj3", "setxattr-big", 17, 17, 0 },
	{ "noj3", "removexattr-part", 7, 7, 0 },
	{ "noj3", "removexattr-all", 13, 13, 0 },
	{ "noj3", "truncate-all", 23, 23, 0 },
	{ "noj3", "truncate-part", 93, 48, 45 },
	{ "noj3", "grow", 14, 14, 0 },
	{ "noj3", "pwrite-nospace", 0, 0, 0 },
	{ "noj3", "commit-short", 0, 0, 0 },
	{ "noj3", "unlink", 4, 0, 0 },
	{ "noj3", "rmdir", 4, 0, 0 },
	{ "noj3", "rename-grow", 14, 0, 0 },
	{ "noj3", "replace", 10, 0, 0 },
	{ "noj3", "replace-into", 4, 0, 0 },
	{ "noj3", "replace-dir", 11, 0, 0 }
};

/* Whether the volume has the tail journal, or no journal at all. */
static int tail_volume;
static int no_journal_volume;

/* What the call answers with nothing failing, the first place of each way. */
static long baseline_answer;

/* Whether the heap is to be refused from the next line that is pinned. */
static int heap_after_armed;

/* The part of the run SWEEP_WARMTH and SWEEP_PART ask of this process. */
static unsigned only_warmth;
static unsigned part;
static unsigned parts;

/* The script that checks an image with fsck, and the file the image goes to. */
static const char *check_script;
static const char *place_image;

/* The hash of the file no operation touches. */
static unsigned keep_hash;

/* The name of the long kind: LONG_NAME times 'z'. */
static char long_name[LONG_NAME + 1U];

/* Live pmem count after a clean unmount and full reclaim, and slab-fill views. */
static unsigned baseline_pmem_live;
static unsigned slab_slot_capacity;
static struct buf_view slab_views[SLAB_FILL_MAX];
static unsigned slab_view_count;

/* What the whole run counted. */
static unsigned places;
static unsigned stopped_places;

/* Of those, the places where the media answered no read from the failing one on. */
static unsigned unread_stopped;

/* The places without a cache line where a call on names was refused and changed nothing. */
static unsigned refused_unchanged;
static unsigned done_on_failure;
static unsigned violations;
static unsigned allowed_past_end;
static unsigned allowed_cut;
static unsigned partly_truncated;
static unsigned retried;
static unsigned rewritten;
static unsigned reused;
static unsigned filled;
static unsigned checked_images;
static unsigned allowed_images;
static unsigned fsck_repaired;

int __real_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
int __wrap_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
static void run_operation(void);
static void read_part(void);
static void run_way(enum way way, enum warmth warmth);
static int run_place(enum way way, enum warmth warmth, int k, char *after, char *before);
static void set_up(const char *name);
static void inject(enum way way, int k);
static int never_reached(enum way way);
static void stop_injecting(void);
static const char *judge(long answer, int stopped, int unnoticed, const char *before, const char *after,
    const char *memory, const char *disk);
static const char *judge_content(long answer);
static const char *judge_size(long answer);
static const char *judge_before(void);
static const char *judge_file(struct inode *directory, const char *name);
static const char *judge_image(const char *kind);
static const char *judge_rewrite(struct inode *file, unsigned form);
static const char *judge_filled(struct inode *file);
static const char *judge_pattern(struct inode *file, const char *short_read, const char *changed);
static const char *write_past(struct inode *file, off_t from, off_t offset);
static void map_sectors(struct inode *file, struct sectors *sectors);
static uint64_t le64_at(const uint8_t *place);
static int quiet_mount(void);
static int quiet_unmount(void);
static void reclaim_pass(void);
static void componentname_of(struct componentname *component, const char *name);
static struct inode *lookup(struct inode *directory, const char *name);
static struct inode *make_in(struct inode *directory, const char *name, int type, uint64_t bytes);
static void fill_directory(struct inode *directory, unsigned count);
static void remove_name(struct inode *directory, const char *name);
static void remove_previous(void);
static void snapshot(char *out);
static int describe(struct inode *directory, const char *name, char *out, int room);
static unsigned hash_file(struct inode *file);
static unsigned zero_past(off_t size, off_t to, unsigned *foreign);
static uint8_t write_byte(off_t at);
static uint8_t expected_old(off_t at);
static uint8_t pattern_at(off_t at);
static void number_name(char *name, unsigned number);
static void dump(const char *path);

/* The scenarios are the operations, by name. */
static struct scenario scenarios[sizeof(operations) / sizeof(operations[0])];

/*
 * The truncates here carry no credential and are not a change of content the
 * set-id bits answer to, so neither of these is ever asked.
 */
int
vfs_clear_setid_on_content_change(
	struct inode *inode)
{
	(void)inode;
	CHECK(0);
	return 0;
}

int
vfs_clear_setid_on_write(
	struct inode *inode,
	const struct ucred *cred)
{
	(void)inode;
	(void)cred;
	CHECK(0);
	return 0;
}

/* Refuses the heap from the first line pinned after it was armed. */
int
__wrap_buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	int error;

	error = __real_buf_write_pinned(disk, block, count, data, pin);
	if (heap_after_armed) {
		heap_after_armed = 0;
		heap_refuse = 1;
	}

	return error;
}

/*
 * Runs the operation its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	const char *kind;
	const char *shift;
	unsigned n;
	int status;

	/* Configures the disk sector size and partition shift before setup(). */
	kind = getenv("SWEEP_VOLUME");
	if (kind != NULL) {
		if (kern_strcmp(kind, "4kn") == 0)
			disk_sector_size = 4096U;
		else if (kern_strcmp(kind, "shift7") == 0 || kern_strcmp(kind, "big7") == 0)
			partition_shift = 7U;
	}

	/* A partition that begins SWEEP_SHIFT sectors into its disk. */
	shift = getenv("SWEEP_SHIFT");
	if (shift != NULL)
		partition_shift = (uint32_t)(shift[0] - '0');

	/* Every operation is a scenario of its own name. */
	for (n = 0; n < sizeof(operations) / sizeof(operations[0]); n++) {
		scenarios[n].name = operations[n].name;
		scenarios[n].run = run_operation;
	}
	if (argc >= 2)
		operation_name = argv[1];

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* Runs one operation through every way of failing and state of the cache. */
static void
run_operation(void)
{
	const char *path;
	const char *kind;
	struct inode *keep;
	unsigned way;
	unsigned ways;
	unsigned warmth;
	unsigned n;
	unsigned max_stopped;
	unsigned max_unread;
	unsigned max_allowed;
	unsigned max_repaired;
	const char *only;
	static const char *const way_names[WAYS] = {
		"all", "one", "read", "readone", "evict", "evictone", "transient", "twopoint",
		"squeeze", "lock", "lines-gone", "heap-after"
	};

	/* Finds the operation asked for. */
	for (n = 0; n < sizeof(operations) / sizeof(operations[0]); n++)
		if (kern_strcmp(operations[n].name, operation_name) == 0)
			operation = &operations[n];
	CHECK(operation != NULL);
	kern_memset(long_name, 'z', LONG_NAME);
	pmem_too = 1;
	before_place = calloc(1, image_bytes);
	CHECK(before_place != NULL);

	/* The script says what kind of volume it is and how to check its image. */
	kind = getenv("SWEEP_VOLUME");
	check_script = getenv("SWEEP_CHECK");
	place_image = getenv("SWEEP_PLACE");
	CHECK(kind != NULL && check_script != NULL && place_image != NULL);
	vm_resize_published = 1;
	tail_volume = kern_strcmp(kind, "tail") == 0;
	no_journal_volume = kern_strcmp(kind, "noj3") == 0;

	/* The first mount makes the batched journal; waits move the clock after it. */
	CHECK(quiet_mount() == 0);
	CHECK(quiet_unmount() == 0);
	sleeps_move_clock = 1;

	/* A file beside the trees, to be found as it is after every place. */
	journal_sleeps = 0;
	CHECK(quiet_mount() == 0);
	keep = make_in(volume->m_root, "keep", INODE_REG, KEEP_BYTES);
	keep_hash = hash_file(keep);
	inode_release(keep);
	if (operation->bytes >= LARGE_BYTES)
		start_read_ahead();
	make_files_first();
	if ((operation->setup & SET_NOSPACE) != 0)
		pre_fill_volume();
	CHECK(mount_sync_all() == 0);
	CHECK(quiet_unmount() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	baseline_pmem_live = pmem_live_count;

	/* The ways that take lines from the cache under an operation want the batched journal. */
	ways = tail_volume || no_journal_volume ? WAY_SQUEEZE : WAYS;

	/* Every way with every state of the cache, or the one SWEEP_WAY names. */
	only = getenv("SWEEP_WAY");
	read_part();
	for (way = 0; way < ways; way++) {
		if (only != NULL && only[0] != '\0' && kern_strcmp(only, way_names[way]) != 0)
			continue;
		for (warmth = 0; warmth < WARMTHS; warmth++) {
			if (only_warmth < WARMTHS && warmth != only_warmth)
				continue;
			run_way((enum way)way, (enum warmth)warmth);
		}
	}

	/* What the volume holds after all of it, for fsck. */
	path = getenv("SWEEP_DUMP");
	if (path != NULL)
		dump(path);
	printf("SPREAD %u %u %llu\n", spread_target, spread_directories, (unsigned long long)highest_inode);
	printf("SWEEP %s: %u places, %u stopped, %u done on failure, %u allowed past end, "
	    "%u allowed truncated range, %u partly truncated, %u asked again, %u written past, "
	    "%u of them took freed blocks, %u filled, %u images checked, "
	    "%u with allowed findings, %u fsck-repaired, %u refused with nothing changed, %u unread stops, %u violations\n",
	    operation->name, places, stopped_places, done_on_failure, allowed_past_end, allowed_cut,
	    partly_truncated, retried, rewritten, reused, filled,
	    checked_images, allowed_images, fsck_repaired, refused_unchanged, unread_stopped, violations);
	CHECK(violations == 0U);
	if (!no_journal_volume) {
		CHECK(fsck_repaired == 0U);
		max_stopped = operation->limit[tail_volume].stopped;
		if (!tail_volume) {
			max_unread = 0U;
			for (n = 0; n < sizeof(unread_limits) / sizeof(unread_limits[0]); n++) {
				if (kern_strcmp(unread_limits[n].operation, operation->name) == 0)
					max_unread = unread_limits[n].stopped;
			}
			CHECK(unread_stopped <= max_unread);
			max_stopped += unread_stopped;
		}
		CHECK(stopped_places <= max_stopped);
		CHECK(allowed_images <= operation->limit[tail_volume].allowed);
	} else {
		max_stopped = operation->limit[0].stopped;
		max_allowed = operation->limit[0].allowed;
		max_repaired = 0U;
		for (n = 0; n < sizeof(extra_limits) / sizeof(extra_limits[0]); n++) {
			if (kern_strcmp(extra_limits[n].volume, kind) == 0 &&
			    kern_strcmp(extra_limits[n].operation, operation->name) == 0) {
				max_stopped = extra_limits[n].stopped;
				max_allowed = extra_limits[n].allowed;
				max_repaired = extra_limits[n].repaired;
				break;
			}
		}
		CHECK(fsck_repaired <= max_repaired);
		CHECK(stopped_places <= max_stopped);
		CHECK(allowed_images <= max_allowed);
	}
}

/*
 * Reads which part of the run this process makes.  SWEEP_WARMTH (default:
 * every one) names one state of the cache by its number.  SWEEP_PART
 * (default: all of it) is "i/n": of the places of each way only every n-th
 * one, from the i-th on, so that n processes make the whole run.
 */
static void
read_part(void)
{
	const char *text;
	unsigned value;

	only_warmth = WARMTHS;
	text = getenv("SWEEP_WARMTH");
	if (text != NULL && text[0] != '\0') {
		CHECK(text[0] >= '0' && text[0] < '0' + WARMTHS && text[1] == '\0');
		only_warmth = (unsigned)(text[0] - '0');
	}

	part = 0U;
	parts = 1U;
	text = getenv("SWEEP_PART");
	if (text == NULL || text[0] == '\0')
		return;

	/* The two numbers, each in decimal. */
	for (value = 0U; *text >= '0' && *text <= '9'; text++)
		value = value * 10U + (unsigned)(*text - '0');
	CHECK(*text == '/');
	part = value;
	for (value = 0U, text++; *text >= '0' && *text <= '9'; text++)
		value = value * 10U + (unsigned)(*text - '0');
	CHECK(*text == '\0');
	parts = value;
	CHECK(parts > 0U && part < parts);
}

/* Fails each place of the operation in turn, one way. */
static void
run_way(
	enum way way,
	enum warmth warmth)
{
	static char before[SNAPSHOT];
	static char after[SNAPSHOT];
	int k;

	/*
	 * The first place, -1, fails nothing and tells what the call leaves, so
	 * every part of a run makes it.
	 */
	for (k = -1; k < PLACES; k++) {
		if (k >= 0 && (unsigned)k % parts != part)
			continue;
		if (run_place(way, warmth, k, after, before))
			return;
	}
	printf("VIOLATION %s way %d cache %d: still reached after %d places\n",
	    operation->name, way, warmth, PLACES);
	violations++;
}

/*
 * Runs the operation once with one place failing and checks what is left.
 * Returns 1 when the operation never reached the place.
 */
static int
run_place(
	enum way way,
	enum warmth warmth,
	int k,
	char *after,
	char *before)
{
	static char memory[SNAPSHOT];
	static char disk[SNAPSHOT];
	const char *verdict;
	const char *found;
	const char *changed;
	const char *kind;
	char name[16];
	char kept[16];
	unsigned allowed_before;
	unsigned repaired_before;
	long answer;
	unsigned stops;
	int ends;
	int failed_sync;
	int stopped;
	int noticed;
	int first;

	/* The journal's lock made by the mounts of this place tells it is in service. */
	journal_lock_made = NULL;

	/* A tree of its own, the one before removed. */
	kern_memset(memory, 0, SNAPSHOT);
	kern_memset(disk, 0, SNAPSHOT);
	journal_sleeps = 0;
	kern_memcpy(before_place, image, image_bytes);
	kern_strcpy(kept, previous);
	CHECK(quiet_mount() == 0);
	remove_previous();
	places++;
	number_name(name, places);
	set_up(name);
	CHECK(mount_sync_all() == 0);

	/* The inodes the tree before left are reclaimed, so an unmount need not wait. */
	if (!no_journal_volume && !tail_volume && reclaim_entry != NULL)
		reclaim_pass();
	CHECK(mount_sync_all() == 0);
	if (operation->class == CHANGES_SIZE)
		map_sectors(file_a, &before_sectors);
	if (k == -1) {
		kern_memset(before, 0, SNAPSHOT);
		snapshot(before);
	}

	/* The cache as this run wants it. */
	if (warmth == COLD) {
		inode_release(file_a);
		inode_release(sub);
		inode_release(work);
		CHECK(quiet_unmount() == 0);
		CHECK(quiet_mount() == 0);
		work = lookup(volume->m_root, name);
		sub = lookup(work, "sub");
		file_a = lookup(work, "a");
	}
	if (warmth == DROP)
		CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	if (warmth == SLAB_FULL)
		slab_fill_acquire();

	/* Prepares uncommitted state needed right before the faulted call. */
	prepare_operation();

	/* The batched journal must be in service where the volume has one. */
	CHECK(no_journal_volume || tail_volume || journal_lock_made != NULL);

	/* The operation, with the place failing. */
	size_before = file_a->i_size;
	write_length = 0;
	paged_to = 0;
	cut_from = -1;
	stops = stops_said;
	grown_verdict = NULL;
	vm_resize_published = (operation->setup & SET_UNPUBLISHED) == 0;
	inject(way, k);
	answer = operation->run();
	ends = k >= 0 && never_reached(way);
	vm_resize_published = 1;

	/* A way without a k writes the volume out before memory is back. */
	failed_sync = 0;
	if (k >= 0 && (way == WAY_LINES_GONE || way == WAY_HEAP_AFTER)) {
		if (reclaim_entry != NULL)
			reclaim_pass();
		failed_sync = mount_sync_all() != 0;
	}
	stop_injecting();
	slab_fill_release();
	if ((operation->setup & (SET_GROW_AFTER | SET_APPEND_AFTER | SET_MAP_AFTER)) != 0 && stops_said == stops)
		grown_verdict = grow_after();
	if (operation->class == CHANGES_MAP && stops_said == stops)
		write_pages_back(file_a);
	if (operation->class == CHANGES_SIZE) {
		struct stat status;

		CHECK(inode_getattr(file_a, &status) == 0);
		told_size = status.st_size;
	}
	inode_release(file_a);
	stopped = stops_said != stops;
	if (!stopped)
		snapshot(memory);

	/* Everything written out, and the volume read again. */
	if (!no_journal_volume && !tail_volume && reclaim_entry != NULL)
		reclaim_pass();
	noticed = (operation->run == op_commit_short && answer < 0) || mount_sync_all() != 0;
	noticed |= mount_sync_all() != 0;
	inode_release(sub);
	inode_release(work);
	first = quiet_unmount();
	if (first != 0) {
		noticed = 1;
		CHECK(quiet_unmount() == 0);
	}
	CHECK(quiet_mount() == 0);
	work = lookup(volume->m_root, name);
	sub = lookup(work, "sub");
	snapshot(disk);
	if (k == -1) {
		kern_memcpy(after, disk, SNAPSHOT);
		baseline_answer = answer;
	}

	/* The files from before, looked at before judging grows the file a. */
	cut_allowed = stopped;
	cut_seen = 0;
	changed = judge_before();
	if (changed == NULL && cut_seen)
		allowed_cut++;

	/* What the answer promised. */
	verdict = judge(answer, stopped, !noticed, before, after, memory, disk);
	if (stopped)
		stopped_places++;
	if (stopped && (way == WAY_READ || way == WAY_EVICT))
		unread_stopped++;

	/* The one thing past the end that is let through. */
	if (verdict == past_end && tail_volume && way == WAY_EVICT && !stopped && write_length != 0 &&
	    answer < (long)write_length) {
		allowed_past_end++;
		verdict = NULL;
	}
	if (verdict == NULL)
		verdict = changed;
	if (verdict == NULL)
		verdict = grown_verdict;
	if (verdict == NULL && k >= 0 && (way == WAY_LINES_GONE || way == WAY_HEAP_AFTER)) {
		if (stopped)
			verdict = "a want of memory stopped the volume";
		else if (failed_sync)
			verdict = "the volume could not be synced with memory refused";
		else if (way == WAY_LINES_GONE && operation->class == CHANGES_NAMES && answer == -ENOMEM &&
		    kern_strcmp(memory, before) == 0 && kern_strcmp(disk, before) == 0)
			refused_unchanged++;
		else if (way == WAY_LINES_GONE && answer != baseline_answer)
			verdict = "with no line to be made, the call did not answer as with memory";
		else if (way == WAY_HEAP_AFTER && answer < 0 && answer != -ENOMEM && answer != baseline_answer)
			verdict = "with the heap refused, the call answered an error other than ENOMEM";
	}
	if (verdict == NULL && operation->class == CHANGES_SIZE && answer == 0 && told_size != asked_size)
		verdict = "a truncate answered success short of the size asked";
	if (verdict != NULL) {
		violations++;
		printf("VIOLATION %s way %d cache %d k %d: %s, answer %ld, stopped %d\n   before %s\n   after  %s\n   memory %s\n   disk   %s\n",
		    operation->name, way, warmth, k, verdict, answer, stopped, before, after, memory, disk);
	}
	inode_release(sub);
	inode_release(work);
	CHECK(quiet_unmount() == 0);

	/* Checks that unmount and full reclaim leave zero dirty lines or leaked pages. */
	(void)buf_reclaim((size_t)1U << 30, 0);
	if (buf_dirty_lines(volume_disk) != 0U || pmem_live_count > baseline_pmem_live) {
		violations++;
		printf("VIOLATION %s way %d cache %d k %d: leaked cache state after unmount (dirty %llu, pmem %u > %u)\n",
		    operation->name, way, warmth, k, (unsigned long long)buf_dirty_lines(volume_disk),
		    pmem_live_count, baseline_pmem_live);
	}

	/* What fsck finds on the volume this place leaves. */
	kind = "done";
	if (stopped)
		kind = no_journal_volume ? "noj3-stopped" : "stopped";
	else if (answer < 0 || (write_length != 0 && answer < (long)write_length))
		kind = "failed";
	allowed_before = allowed_images;
	repaired_before = fsck_repaired;
	found = judge_image(kind);
	if (found != NULL) {
		violations++;
		printf("VIOLATION %s way %d cache %d k %d: %s, answer %ld, %s\n",
		    operation->name, way, warmth, k, found, answer, kind);
	}

	/*
	 * A volume that stopped, or one with anything for fsck, is not used
	 * again: the next place goes on from the volume as it was.
	 */
	if (stopped || found != NULL || allowed_images != allowed_before ||
	    fsck_repaired != repaired_before) {
		CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
		kern_memcpy(image, before_place, image_bytes);
		kern_strcpy(previous, kept);
	} else {
		kern_strcpy(previous, name);
	}
	return ends;
}

/* Makes the directory of one place, what the operation starts from. */
static void
set_up(
	const char *name)
{
	struct inode *other;
	struct file open_file;
	static uint8_t block[8192];

	work = make_in(volume->m_root, name, INODE_DIR, 0);
	sub = make_in(work, "sub", INODE_DIR, 0);
	file_a = make_in(work, "a", operation->type, operation->bytes);
	number_a = file_a->i_ino;
	number_b = 0;
	other = NULL;
	if ((operation->setup & SET_OTHER) != 0)
		other = make_in(work, "b", INODE_REG, 50);
	if ((operation->setup & SET_SUB_FILE) != 0)
		other = make_in(sub, "a", INODE_REG, 50);
	if ((operation->setup & SET_SUB_DIR) != 0)
		other = make_in(sub, "a", INODE_DIR, 0);
	if (other != NULL) {
		number_b = other->i_ino;
		inode_release(other);
	}
	note_spread();

	/* A written block where the operation writes next to it. */
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file_a;
	open_file.f_ops = file_a->i_fop;
	kern_memset(block, 0, sizeof(block));
	if ((operation->setup & SET_HOLE_NEXT) != 0)
		CHECK(open_file.f_ops->pwrite(&open_file, block, sizeof(block), 2 * 1024 * 1024) == (ssize_t)sizeof(block));
	if ((operation->setup & SET_DEEP) != 0)
		CHECK(open_file.f_ops->pwrite(&open_file, block, sizeof(block), (off_t)(12 + 1024 + 5) * 8192) ==
		    (ssize_t)sizeof(block));

	/* Long names that leave a directory no room, or make it two blocks. */
	if ((operation->setup & SET_FULL_DIR) != 0)
		fill_directory(work, 32U);
	if ((operation->setup & SET_FULL_SUB) != 0)
		fill_directory(sub, 40U);

	/* Extended attributes installed before a removal operation. */
	if ((operation->setup & SET_XATTR_PAIR) != 0) {
		CHECK(file_a->i_op->setxattr(file_a, "user.x", "12345678", 8, 0) == 0);
		CHECK(file_a->i_op->setxattr(file_a, "user.big", block, 8000, 0) == 0);
	}
	if ((operation->setup & SET_XATTR_BIG) != 0)
		CHECK(file_a->i_op->setxattr(file_a, "user.big", block, 8000, 0) == 0);
}

/* Pre-fills most of the volume once so nospace places only write a small tail. */
static void
pre_fill_volume(void)
{
	static uint8_t filler[CHUNK];
	void (*saved_entry)(void *);
	void *saved_argument;
	struct file fill_file;
	struct inode *fill;
	off_t at;
	ssize_t got;

	saved_entry = thread_entry;
	saved_argument = thread_argument;
	fill = make_in(volume->m_root, "fill", INODE_REG, 0);
	kern_memset(&fill_file, 0, sizeof(fill_file));
	fill_file.f_inode = fill;
	fill_file.f_ops = fill->i_fop;
	kern_memset(filler, 0x33, sizeof(filler));
	for (at = 0;; at += (off_t)CHUNK) {
		got = fill_file.f_ops->pwrite(&fill_file, filler, CHUNK, at);
		if (got != (ssize_t)CHUNK)
			break;
		if ((at & ((4 * 1024 * 1024) - 1)) == 0)
			CHECK(mount_sync_all() == 0);
	}
	CHECK(mount_sync_all() == 0);

	/* Emptied again: a mount that finds the volume full keeps no journal, so each place fills it itself. */
	CHECK(vm_resize_truncate(fill, 0) == 0);
	CHECK(mount_sync_all() == 0);
	inode_release(fill);
	thread_entry = saved_entry;
	thread_argument = saved_argument;
}

/*
 * Reads a file as large as the operation's once, so that the cache has taken
 * the pages it keeps for one (the read-ahead it starts, a spare slab of its
 * lines' headers) before the pages in use are counted.
 */
static void
start_read_ahead(
	void)
{
	struct inode *large;
	void (*saved_entry)(void *);
	void *saved_argument;

	saved_entry = thread_entry;
	saved_argument = thread_argument;
	large = make_in(volume->m_root, "large", INODE_REG, operation->bytes);
	(void)hash_file(large);
	inode_release(large);
	remove_name(volume->m_root, "large");
	thread_entry = saved_entry;
	thread_argument = saved_argument;
}

/* Sets up uncommitted transaction state right before the faulted call runs. */
static void
prepare_operation(void)
{
	static uint8_t data[CHUNK];
	void (*saved_entry)(void *);
	void *saved_argument;
	struct file open_file;
	struct inode *other;
	off_t at;
	ssize_t got;

	/* Fills the volume and frees the blocks inside the running transaction. */
	if ((operation->setup & SET_NOSPACE) != 0) {
		/* The read-ahead the filling starts takes a worker of its own; the reclaim worker's stays the one run. */
		saved_entry = thread_entry;
		saved_argument = thread_argument;
		other = make_in(work, "o", INODE_REG, 0);
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = other;
		open_file.f_ops = other->i_fop;
		kern_memset(data, 0x55, sizeof(data));
		for (at = 0;; at += (off_t)CHUNK) {
			got = open_file.f_ops->pwrite(&open_file, data, CHUNK, at);
			if (got != (ssize_t)CHUNK)
				break;
		}
		CHECK(mount_sync_all() == 0);
		CHECK(vm_resize_truncate(other, 0) == 0);
		inode_release(other);
		thread_entry = saved_entry;
		thread_argument = saved_argument;
	}

	/* Leaves an uncommitted name creation in the running transaction for commit. */
	if ((operation->setup & SET_DIRTY_TX) != 0) {
		other = make_in(work, "c", INODE_REG, 64);
		inode_release(other);
	}
}

/* Holds fresh buffer views until the active header slab has zero free slots. */
static void
slab_fill_acquire(void)
{
	static uint8_t page_buf[KERN_PAGE_SIZE];
	uint32_t blocks_per_page;
	uint64_t block;
	unsigned before;
	unsigned first_grow;
	unsigned n;
	int error;

	/* Clears clean lines so new reads populate a predictable slab boundary. */
	(void)buf_reclaim((size_t)1U << 30, 0);
	blocks_per_page = KERN_PAGE_SIZE / disk_sector_size;
	if (blocks_per_page == 0U)
		blocks_per_page = 1U;
	slab_view_count = 0U;
	block = 0U;
	first_grow = 0U;

	/* Reads distinct lines until a slab growth is observed, then fills that slab. */
	for (n = 0U; n < SLAB_FILL_MAX; n++) {
		before = pmem_alloc_calls;
		error = buf_read_view(volume_disk, block, blocks_per_page, page_buf, &slab_views[slab_view_count]);
		CHECK(error == 0);
		slab_view_count++;
		block += blocks_per_page;
		if (pmem_alloc_calls - before >= 2U) {
			if (slab_slot_capacity != 0U) {
				first_grow = slab_view_count;
				break;
			}
			if (first_grow == 0U) {
				first_grow = slab_view_count;
			} else {
				slab_slot_capacity = slab_view_count - first_grow;
				first_grow = slab_view_count;
				break;
			}
		}
	}

	/* Fills the remaining slots of the newly allocated slab so the next miss calls slab_grow. */
	if (slab_slot_capacity > 1U) {
		for (n = 1U; n < slab_slot_capacity && slab_view_count < SLAB_FILL_MAX; n++) {
			error = buf_read_view(volume_disk, block, blocks_per_page, page_buf, &slab_views[slab_view_count]);
			CHECK(error == 0);
			slab_view_count++;
			block += blocks_per_page;
		}
	}
}

/* Releases every buffer view held to pin the header slab full. */
static void
slab_fill_release(void)
{
	unsigned n;

	for (n = 0U; n < slab_view_count; n++)
		buf_view_release(&slab_views[n]);
	slab_view_count = 0U;
}

/* Arranges for the place to fail, and every one the way says after it. */
static void
inject(
	enum way way,
	int k)
{
	read_once = way == WAY_READONE || way == WAY_EVICTONE;
	evictions = 0;
	malloc_burst = 0;
	malloc_second = -1;
	malloc_refusals = 0U;
	evict_mem = way == WAY_SQUEEZE;
	if (k < 0)
		return;
	if (way == WAY_LINES_GONE) {
		lock_squeeze();
		line_refuse = 1;
	} else if (way == WAY_HEAP_AFTER) {
		heap_after_armed = 1;
	} else if (way == WAY_ALL) {
		malloc_after = k;
	} else if (way == WAY_ONE) {
		malloc_only = k + 1;
	} else if (way == WAY_TRANSIENT) {
		malloc_only = k + 1;
		malloc_burst = 4;
	} else if (way == WAY_TWOPOINT) {
		malloc_only = k + 1;
		malloc_second = 3;
	} else if (way == WAY_READ || way == WAY_READONE) {
		read_nomem_after = k;
	} else if (way == WAY_LOCK) {
		lock_at = k;
	} else {
		evict_at = k;
	}
}

/* Tells whether the operation ended before it came to the place. */
static int
never_reached(
	enum way way)
{
	if (way == WAY_LINES_GONE || way == WAY_HEAP_AFTER)
		return 1;
	if (way == WAY_ALL)
		return malloc_after > 0;
	if (way == WAY_ONE || way == WAY_TRANSIENT || way == WAY_TWOPOINT)
		return malloc_refusals == 0U;
	if (way == WAY_READ || way == WAY_READONE)
		return read_nomem_after > 0;
	return evictions == 0;
}

/*
 * Writes back the pages of the file a from the old end to the new one, what
 * the page cache does with the pages a map allocation was for: a mapped run
 * on lines of its own goes straight to the disk and reports its end, as
 * vm_object_io_write_pages() does, and any other run goes through the
 * file's write.  The pages hold the old bytes up to the old end and new
 * ones past it.
 */
static void
write_pages_back(
	struct inode *file)
{
	static uint8_t pages[CHUNK];
	struct inode_data_extent extent;
	struct file open_file;
	struct disk *disk;
	uint64_t bytes;
	off_t at;
	off_t position;
	size_t amount;
	size_t n;
	int direct;
	int error;

	/* An allocation that left the size alone leaves no page to write. */
	if (file->i_size <= size_before)
		return;
	disk = volume_disk;
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = size_before & ~(off_t)(KERN_PAGE_SIZE - 1U); at < file->i_size; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > file->i_size - at)
			amount = (size_t)(file->i_size - at);
		direct = 0;
		error = file->i_op->data_map(file, at, amount, INODE_DATA_WRITEBACK, NULL, &extent);
		if (error == 0) {
			CHECK(extent.offset == at && extent.length != 0 && extent.length <= amount);
			amount = (size_t)extent.length;
			direct = extent.kind != INODE_DATA_HOLE &&
			    (extent.flags & (INODE_DATA_SHARED_LINE | INODE_DATA_THROUGH_FILE)) == 0;
		} else {
			CHECK(error == EOPNOTSUPP);
		}

		/* What the pages of the run hold. */
		bytes = ((uint64_t)amount + KERN_PAGE_SIZE - 1U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);
		for (n = 0; n < bytes; n++) {
			position = at + (off_t)n;
			pages[n] = 0;
			if (position < size_before)
				pages[n] = expected_old(position);
			else if (position < file->i_size)
				pages[n] = write_byte(position);
		}

		if (direct) {
			error = buf_direct_prepare(disk, extent.sector * 512U / disk->d_block_size,
			    (uint32_t)(bytes / disk->d_block_size), 1);
			CHECK(error == 0 || error == EBUSY);
			direct = error == 0;
		}
		if (direct) {
			kern_memcpy(image + extent.sector * 512U, pages, (size_t)bytes);
			if ((extent.flags & INODE_DATA_ORDERED) != 0)
				file->i_op->data_written(file, &extent, 0);
			continue;
		}
		if (error == 0 && (extent.flags & INODE_DATA_ORDERED) != 0)
			file->i_op->data_written(file, &extent, EBUSY);
		CHECK(open_file.f_ops->pwrite(&open_file, pages, amount, at) == (ssize_t)amount);
	}
	paged_to = file->i_size;
}

/* Lets every allocation and read work again. */
static void
stop_injecting(void)
{
	malloc_after = -1;
	malloc_only = -1;
	malloc_burst = 0;
	malloc_second = -1;
	read_nomem_after = -1;
	evict_at = -1;
	evict_mem = 0;
	lock_at = -1;
	lock_gone = 0;
	line_refuse = 0;
	heap_refuse = 0;
	heap_after_armed = 0;
}

/* Says what of the promise does not hold, or NULL. */
static const char *
judge(
	long answer,
	int stopped,
	int unnoticed,
	const char *before,
	const char *after,
	const char *memory,
	const char *disk)
{
	/* A volume that stopped has to have told it. */
	if (stopped) {
		if (unnoticed)
			return "stopped and no sync or unmount said so";
		return NULL;
	}

	/* What a remount reads is what memory held. */
	if (kern_strcmp(disk, memory) != 0)
		return "the disk differs from memory";

	if (operation->class == CHANGES_CONTENT || operation->class == CHANGES_MAP)
		return judge_content(answer);
	if (operation->class == CHANGES_SIZE)
		return judge_size(answer);

	/* Names and attributes are those before or those after. */
	if (answer >= 0 && kern_strcmp(disk, after) != 0)
		return "answered success and it is not done";
	if (answer < 0 && kern_strcmp(disk, before) != 0 && kern_strcmp(disk, after) != 0)
		return "answered failure and it is half done";
	if (answer < 0 && kern_strcmp(disk, after) == 0 && kern_strcmp(before, after) != 0)
		done_on_failure++;
	return NULL;
}

/* Checks the size and every byte of a file a write or an allocation left. */
static const char *
judge_content(
	long answer)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	struct inode *file;
	off_t wanted;
	off_t at;
	ssize_t got;
	size_t n;
	size_t amount;
	uint8_t byte;
	const char *verdict;
	off_t to;
	unsigned past;
	unsigned foreign;

	file = lookup(work, "a");
	if (file == NULL)
		return "the file is gone";

	/* The size the answer promised. */
	verdict = NULL;
	if (operation->class == CHANGES_CONTENT) {
		wanted = size_before;
		if (answer > 0 && write_offset + answer > wanted)
			wanted = write_offset + answer;
		if (file->i_size != wanted)
			verdict = "wrong size";
	} else if ((answer >= 0 && file->i_size <= size_before) || (answer < 0 && file->i_size != size_before)) {
		verdict = "wrong size";
	}

	/* The bytes: written, either old or new, or as before. */
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < file->i_size && verdict == NULL; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > file->i_size - at)
			amount = (size_t)(file->i_size - at);
		got = open_file.f_ops->pread(&open_file, data, amount, at);
		if (got != (ssize_t)amount) {
			verdict = "a read failed";
			break;
		}
		for (n = 0; n < amount; n++) {
			byte = expected_old(at + (off_t)n);
			if (at + (off_t)n >= size_before && at + (off_t)n < paged_to)
				byte = write_byte(at + (off_t)n);
			if (answer > 0 && write_length != 0 && at + (off_t)n >= write_offset &&
			    at + (off_t)n < write_offset + answer)
				byte = write_byte(at + (off_t)n);
			else if (write_length != 0 && at + (off_t)n >= write_offset &&
			    at + (off_t)n < write_offset + (off_t)write_length &&
			    data[n] == write_byte(at + (off_t)n))
				byte = data[n];
			if (data[n] != byte) {
				verdict = "wrong bytes";
				break;
			}
		}
	}

	/* Nothing shows past the end once the file grows, as far as the write reached. */
	wanted = file->i_size;
	inode_release(file);
	if (verdict != NULL)
		return verdict;
	to = wanted + 20000;
	if (write_length != 0 && write_offset + (off_t)write_length + 8192 > to)
		to = write_offset + (off_t)write_length + 8192;
	past = zero_past(wanted, to, &foreign);
	if (foreign != 0U)
		return "bytes the call did not write show when it grows";
	if (past != 0U)
		return past_end;
	return NULL;
}

/*
 * Checks a file a truncate left: the size asked or, where it answered
 * failure, the size before, its bytes, and nothing past them.
 */
static const char *
judge_size(
	long answer)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	struct inode *file;
	off_t target;
	off_t low;
	off_t high;
	off_t size;
	off_t at;
	size_t amount;
	size_t n;
	const char *verdict;
	unsigned foreign;
	int stepped;

	file = lookup(work, "a");
	if (file == NULL)
		return "the file is gone";
	size = file->i_size;

	/*
	 * Only on the tail journal or without a journal may a shrink that
	 * answered failure have left a size between.
	 */
	target = truncate_target();
	low = target < size_before ? target : size_before;
	high = target < size_before ? size_before : target;
	stepped = tail_volume || no_journal_volume;
	verdict = NULL;
	if (size < low || size > high || (answer == 0 && size != target))
		verdict = "wrong size";
	if (size != told_size)
		verdict = "the size fstat told differs from the one left";
	if (verdict == NULL && operation->run == op_setattr_size && answer == 0 &&
	    (file->i_mode & 07777U) != 0600U)
		verdict = "setattr-size answered success without updating the mode";
	if (verdict == NULL && !stepped && answer != 0 && size != size_before &&
	    !(operation->run == op_setattr_size && size == target))
		verdict = "a truncate that answered failure changed the size";
	if (stepped && answer != 0 && size != size_before && size != target) {
		if (target > size_before) {
			verdict = "a growth failed partway";
		} else if (verdict == NULL) {
			/* A shrink goes in steps: what is left goes when asked again. */
			partly_truncated++;
			if (retried < RETRIES) {
				retried++;
				if (vm_resize_truncate(file, target) != 0 || file->i_size != target)
					verdict = "asked again, the truncate did not reach the size";
				size = file->i_size;
			}
		}
	}

	/* The bytes up to the old end as they were, zeroes past it. */
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < size && verdict == NULL; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > size - at)
			amount = (size_t)(size - at);
		if (open_file.f_ops->pread(&open_file, data, amount, at) != (ssize_t)amount) {
			verdict = "a read failed";
			break;
		}
		for (n = 0; n < amount; n++) {
			if (data[n] != (at + (off_t)n < size_before ? expected_old(at + (off_t)n) : 0)) {
				verdict = "wrong bytes";
				break;
			}
		}
	}
	inode_release(file);
	/* What writing after a shrink cut short shows, one of the ways each time. */
	if (verdict == NULL && stepped && answer != 0 && size > target && size < size_before && partly_truncated > RETRIES) {
		if (tail_volume && filled < FILLS) {
			verdict = judge_filled(file);
			filled++;
		} else {
			verdict = judge_rewrite(file, rewritten % 3U);
			rewritten++;
		}
		size = file->i_size;
	}
	if (verdict == NULL && zero_past(size, size + 250000, &foreign) != 0U)
		verdict = past_end;
	return verdict;
}

/* The size the truncating operation asks for. */
static off_t
truncate_target(
	void)
{
	if (operation->run == op_truncate_all)
		return 0;
	if (operation->run == op_truncate_part || operation->run == op_setattr_size)
		return 5000;
	if (operation->run == op_truncate_deep)
		return (off_t)16 * 8192 + 1000;
	/* Whole blocks, so that the page cache may allocate right after them. */
	if (operation->run == op_truncate_blocks)
		return 2 * 8192;
	if (operation->run == op_truncate_same)
		return size_before;
	return size_before + 100000;
}

/*
 * Grows the file a right after a truncate, in the same mount, the way the
 * operation names, checks that nothing but zeroes and the bytes written
 * shows past the size it left, and cuts it back to that size.
 */
static const char *
grow_after(
	void)
{
	static uint8_t data[CHUNK];
	struct inode_data_extent extent;
	struct file open_file;
	off_t from;
	off_t to;
	off_t at;
	off_t written_end;
	size_t amount;
	size_t n;
	static const uint8_t zeroes[65536];
	uint8_t byte;
	const char *verdict;
	int error;

	from = file_a->i_size;
	to = from + GROWN;
	written_end = from;
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file_a;
	open_file.f_ops = file_a->i_fop;

	/* A write at the end, an allocation past it, or a truncate. */
	if ((operation->setup & SET_APPEND_AFTER) != 0) {
		for (n = 0; n < 1000U; n++)
			data[n] = write_byte(from + (off_t)n);
		if (vm_resize_pwrite(&open_file, data, 1000U, from) != 1000)
			return "a write at the end after a truncate failed";
		written_end = from + 1000;
		to = written_end + GROWN;
		if (vm_resize_truncate(file_a, to) != 0)
			return "a truncate that grows after a truncate failed";
	} else if ((operation->setup & SET_MAP_AFTER) != 0) {
		at = (from + CHUNK - 1) & ~(off_t)(CHUNK - 1);
		error = vm_resize_data_map(file_a, at, 65536, INODE_DATA_ALLOCATE, NULL, &extent);
		if (error == EOPNOTSUPP) {
			/* A volume without page I/O gives the blocks by a write, of zeroes. */
			if (vm_resize_pwrite(&open_file, zeroes, sizeof(zeroes), at) != (ssize_t)sizeof(zeroes))
				return "a write of zeroes after a truncate failed";
		} else if (error != 0) {
			return "an allocation after a truncate failed";
		}
		/* The commit puts zeroes over the new blocks no page reached. */
		CHECK(mount_sync_all() == 0);
		to = file_a->i_size;
	} else {
		if (vm_resize_truncate(file_a, to) != 0)
			return "a truncate that grows after a truncate failed";
	}

	/* Nothing but zeroes and the bytes written past the size the truncate left. */
	verdict = NULL;
	for (at = from; at < to && verdict == NULL; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > to - at)
			amount = (size_t)(to - at);
		if (open_file.f_ops->pread(&open_file, data, amount, at) != (ssize_t)amount)
			return "a read after growing the file failed";
		for (n = 0; n < amount; n++) {
			byte = 0;
			if (at + (off_t)n < written_end)
				byte = write_byte(at + (off_t)n);
			if (data[n] != byte) {
				verdict = "bytes past the length did not read zero where the file grew at once";
				break;
			}
		}
	}

	/* Back to the size the truncate left, for the checks that follow. */
	if (vm_resize_truncate(file_a, from) != 0)
		return "cutting the grown file back failed";
	return verdict;
}

/* Checks the files that were there before the operation, where it did not write. */
static const char *
judge_before(void)
{
	struct inode *keep;
	const char *verdict;
	int changed;

	/* The file beside the trees. */
	keep = lookup(volume->m_root, "keep");
	if (keep == NULL)
		return "the file beside the trees is gone";
	changed = keep->i_size != KEEP_BYTES || hash_file(keep) != keep_hash;
	inode_release(keep);
	if (changed)
		return "the file beside the trees changed";

	/* The files of the tree, wherever the operation left them. */
	verdict = judge_file(work, "a");
	if (verdict == NULL)
		verdict = judge_file(work, "b");
	if (verdict == NULL)
		verdict = judge_file(work, "c");
	if (verdict == NULL)
		verdict = judge_file(sub, "a");
	if (verdict == NULL)
		verdict = judge_file(sub, "c");
	if (verdict == NULL && (operation->setup & SET_FULL_SUB) != 0)
		verdict = judge_file(sub, long_name);
	return verdict;
}

/*
 * Checks a name's file if it is a regular one the tree had before the
 * operation: its bytes outside what was written, and for an operation that
 * writes nothing its size.
 */
static const char *
judge_file(
	struct inode *directory,
	const char *name)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	struct inode *file;
	const char *verdict;
	off_t limit;
	off_t at;
	off_t position;
	size_t amount;
	size_t n;
	uint8_t byte;
	int first;

	file = lookup(directory, name);
	if (file == NULL)
		return NULL;
	first = file->i_ino == number_a;
	if (file->i_type != INODE_REG || (!first && (number_b == 0 || file->i_ino != number_b))) {
		inode_release(file);
		return NULL;
	}

	/* How far the bytes from before go. */
	limit = first ? size_before : 50;
	verdict = NULL;
	if ((!first || operation->class == CHANGES_NAMES) && file->i_size != limit)
		verdict = "a file from before changed its size";
	if (file->i_size < limit)
		limit = file->i_size;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < limit && verdict == NULL; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > limit - at)
			amount = (size_t)(limit - at);
		if (open_file.f_ops->pread(&open_file, data, amount, at) != (ssize_t)amount) {
			verdict = "a file from before cannot be read";
			break;
		}
		for (n = 0; n < amount; n++) {
			position = at + (off_t)n;
			byte = first ? expected_old(position) : pattern_at(position);

			if (data[n] == byte)
				continue;

			/* In the range written a byte may be the new one. */
			if (first && write_length != 0 && position >= write_offset &&
			    position < write_offset + (off_t)write_length && data[n] == write_byte(position))
				continue;
			if (first && cut_allowed && cut_from >= 0 && position >= cut_from && data[n] == 0) {
				cut_seen = 1;
				continue;
			}
			verdict = "a file from before changed";
			break;
		}
	}
	inode_release(file);
	return verdict;
}

/*
 * Writes past the size a shrink stopped at and checks that nothing but
 * zeroes and the new bytes can be read from there on: at the end (form 0),
 * past a hole (form 1), or both after another file has taken blocks the
 * truncate gave back (form 2).
 */
static const char *
judge_rewrite(
	struct inode *file,
	unsigned form)
{
	struct sectors other_sectors;
	struct inode *other;
	const char *verdict;
	unsigned n;
	unsigned m;

	/* The blocks the truncate gave back are free once what it did is committed. */
	other = NULL;
	if (form == 2U) {
		CHECK(mount_sync_all() == 0);
		other = make_in(work, "o", INODE_REG, OTHER_BYTES);
		CHECK(mount_sync_all() == 0);
		map_sectors(other, &other_sectors);
		for (n = 0; n < other_sectors.count; n++) {
			for (m = 0; m < before_sectors.count; m++)
				if (other_sectors.start[n] < before_sectors.end[m] &&
				    before_sectors.start[m] < other_sectors.end[n])
					break;
			if (m < before_sectors.count) {
				reused++;
				break;
			}
		}
	}

	verdict = NULL;
	if (form != 1U)
		verdict = write_past(file, file->i_size, file->i_size);
	if (verdict == NULL && form != 0U)
		verdict = write_past(file, file->i_size, file->i_size + PAST_HOLE);
	if (other == NULL)
		return verdict;

	/* The other file holds its own bytes still. */
	if (verdict == NULL)
		verdict = judge_pattern(other, "the other file cannot be read", "the other file changed");
	inode_release(other);
	return verdict;
}

/*
 * Writes at offset, at or past the size from, and reads back from from:
 * zeroes up to offset, then the bytes written.
 */
static const char *
write_past(
	struct inode *file,
	off_t from,
	off_t offset)
{
	static uint8_t data[PAST_BYTES + PAST_HOLE];
	struct file open_file;
	off_t at;
	size_t length;
	size_t n;

	for (n = 0; n < PAST_BYTES; n++)
		data[n] = write_byte(offset + (off_t)n);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	if (open_file.f_ops->pwrite(&open_file, data, PAST_BYTES, offset) != (ssize_t)PAST_BYTES)
		return "a write after the truncate failed";
	if (file->i_size != offset + (off_t)PAST_BYTES)
		return "a write after the truncate left a wrong size";

	length = (size_t)(offset - from) + PAST_BYTES;
	CHECK(length <= sizeof(data));
	if (open_file.f_ops->pread(&open_file, data, length, from) != (ssize_t)length)
		return "a read after the truncate failed";
	for (n = 0; n < length; n++) {
		at = from + (off_t)n;
		if (data[n] != (at < offset ? 0 : write_byte(at)))
			return "old bytes show where a write after the truncate reaches";
	}
	return NULL;
}

/*
 * Takes every free block with another file, so that the blocks a shrink
 * gave back are used whatever the allocator picks, and checks that the file
 * cut short and the other one still read as they were written.
 */
static const char *
judge_filled(
	struct inode *file)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	struct inode *other;
	const char *verdict;
	off_t size;
	off_t at;
	ssize_t got;
	size_t n;

	size = file->i_size;
	CHECK(mount_sync_all() == 0);
	other = make_in(work, "o", INODE_REG, 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = other;
	open_file.f_ops = other->i_fop;
	for (at = 0;; at += (off_t)CHUNK) {
		for (n = 0; n < CHUNK; n++)
			data[n] = pattern_at(at + (off_t)n);
		got = open_file.f_ops->pwrite(&open_file, data, CHUNK, at);
		if (got != (ssize_t)CHUNK)
			break;
	}
	CHECK(mount_sync_all() == 0);

	verdict = NULL;
	if (got != -ENOSPC && (got < 0 || got >= (ssize_t)CHUNK))
		verdict = "filling the volume did not end at its end";
	else if (le64_at(image + FREE_BLOCKS) != 0U)
		verdict = "filling the volume left free blocks";
	else if (file->i_size != size)
		verdict = "filling the volume changed the size of the file cut short";
	if (verdict == NULL)
		verdict = judge_pattern(file, "the file cut short cannot be read", "the file cut short changed");
	if (verdict == NULL)
		verdict = judge_pattern(other, "the file filling the volume cannot be read",
		    "the file filling the volume changed");
	inode_release(other);
	return verdict;
}

/* Checks that a file holds the pattern from its start to its end. */
static const char *
judge_pattern(
	struct inode *file,
	const char *short_read,
	const char *changed)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	off_t at;
	size_t amount;
	size_t n;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < file->i_size; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > file->i_size - at)
			amount = (size_t)(file->i_size - at);
		if (open_file.f_ops->pread(&open_file, data, amount, at) != (ssize_t)amount)
			return short_read;
		for (n = 0; n < amount; n++)
			if (data[n] != pattern_at(at + (off_t)n))
				return changed;
	}
	return NULL;
}

/* The 64-bit little-endian value at a place. */
static uint64_t
le64_at(
	const uint8_t *place)
{
	uint64_t value;
	unsigned n;

	value = 0;
	for (n = 0; n < 8U; n++)
		value |= (uint64_t)place[n] << (8U * n);
	return value;
}

/* Notes the sectors a file's blocks take. */
static void
map_sectors(
	struct inode *file,
	struct sectors *sectors)
{
	struct inode_data_extent extent;
	off_t at;

	sectors->count = 0;
	for (at = 0; at < file->i_size && sectors->count < EXTENTS; at = extent.offset + (off_t)extent.length) {
		if (file->i_op->data_map(file, at, (uint64_t)(file->i_size - at), INODE_DATA_READ, NULL, &extent) != 0 ||
		    extent.offset + (off_t)extent.length <= at)
			return;
		if (extent.kind != INODE_DATA_MAPPED)
			continue;
		sectors->start[sectors->count] = extent.sector;
		sectors->end[sectors->count] = extent.sector + extent.length / 512U;
		sectors->count++;
	}
}

/* Has fsck read the volume as it is and judges what it finds for a kind of place. */
static const char *
judge_image(
	const char *kind)
{
	static char command[1024];
	int status;

	dump(place_image);
	(void)snprintf(command, sizeof(command), "sh '%s' %s '%s'", check_script, kind, place_image);
	fflush(NULL);
	status = system(command);
	checked_images++;
	if (status == 0)
		return NULL;
	if (status == CHECK_ALLOWED * 256) {
		allowed_images++;
		return NULL;
	}
	if (status == CHECK_REPAIRED * 256) {
		fsck_repaired++;
		return NULL;
	}
	return "fsck found what this place may not leave";
}

/*
 * Grows the file a to a size and counts the bytes past size that are not
 * zero, and among them those the call did not write there itself.
 */
static unsigned
zero_past(
	off_t size,
	off_t to,
	unsigned *foreign)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	struct inode *file;
	unsigned bad;
	off_t at;
	off_t position;
	size_t amount;
	size_t n;

	/* A truncate that does not grow leaves nothing to look at. */
	*foreign = 0;
	if (to <= size)
		return 0;
	file = lookup(work, "a");
	CHECK(file != NULL);
	if (vm_resize_truncate(file, to) != 0) {
		inode_release(file);
		*foreign = 1;
		return 1;
	}
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	bad = 0;
	for (at = size; at < to; at += (off_t)amount) {
		amount = CHUNK;
		if ((off_t)amount > to - at)
			amount = (size_t)(to - at);
		CHECK(open_file.f_ops->pread(&open_file, data, amount, at) == (ssize_t)amount);
		for (n = 0; n < amount; n++) {
			if (data[n] == 0)
				continue;
			bad++;
			position = at + (off_t)n;
			if (write_length == 0 || position < write_offset ||
			    position >= write_offset + (off_t)write_length || data[n] != write_byte(position))
				(*foreign)++;
		}
	}
	inode_release(file);
	return bad;
}

/* The byte of the file a before the operation. */
static uint8_t
expected_old(
	off_t at)
{
	if (at < (off_t)operation->bytes)
		return pattern_at(at);
	return 0;
}

/* The bytes of a pattern at an offset. */
static uint8_t
pattern_at(
	off_t at)
{
	return (uint8_t)((uint64_t)at / 4096U * 7U + (uint64_t)at % 251U + 1U);
}

/* Appends to the file a. */
static long
op_append(
	size_t length)
{
	return write_at(file_a->i_size, length);
}

static long
op_append1(void)
{
	return op_append(1000);
}

static long
op_append12k(void)
{
	return op_append(12288);
}

static long
op_append300k(void)
{
	return op_append(300000);
}

static long
op_overlap(void)
{
	return write_at(100, 20000);
}

static long
op_hole(void)
{
	return write_at(2 * 1024 * 1024 + 100, 1000);
}

static long
op_holenext(void)
{
	return write_at(2 * 1024 * 1024 + 8192 + 100, 1000);
}

static long
op_holebig(void)
{
	return write_at(2 * 1024 * 1024 + 100, 100000);
}

/* Allocates a run past the end, as the page cache does. */
static long
op_datamap(void)
{
	return map_at((file_a->i_size + 4095) & ~(off_t)4095, 65536);
}

/* Allocates within the last block of the file. */
static long
op_datamap_block(void)
{
	return map_at(file_a->i_size, 1000);
}

/* Allocates a run past the second indirect block's first entry. */
static long
op_datamap_deep(void)
{
	return map_at(file_a->i_size, 65536);
}

static long
op_create(void)
{
	return create_one(INODE_REG);
}

static long
op_mkdir(void)
{
	return create_one(INODE_DIR);
}

static long
op_mknod(void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	CHECK(inode_creation_request_system(INODE_FIFO, 0644, 0, 0, 0, &request) == 0);
	componentname_of(&component, "c");
	made = NULL;
	error = inode_mknod(work, &component, &request, &made);
	if (error == 0 && made != NULL)
		inode_release(made);
	return -error;
}

static long
op_symlink(void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	CHECK(inode_creation_request_system(INODE_SYMLINK, 0777, 0, 0, 0, &request) == 0);
	componentname_of(&component, "c");
	made = NULL;
	error = inode_symlink(work, &component, "target", &request, &made);
	if (error == 0 && made != NULL)
		inode_release(made);
	return -error;
}

/* Creates a symlink whose target exceeds inline storage and takes a data block. */
static long
op_symlink_long(void)
{
	static char target[121];
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	kern_memset(target, 't', 120U);
	target[120] = '\0';
	CHECK(inode_creation_request_system(INODE_SYMLINK, 0777, 0, 0, 0, &request) == 0);
	componentname_of(&component, "c");
	made = NULL;
	error = inode_symlink(work, &component, target, &request, &made);
	if (error == 0 && made != NULL)
		inode_release(made);
	return -error;
}

static long
op_link(void)
{
	struct componentname component;

	componentname_of(&component, "c");
	return -inode_link(sub, &component, file_a);
}

static long
op_unlink(void)
{
	struct componentname component;

	componentname_of(&component, "a");
	return -inode_unlink(work, &component);
}

static long
op_rmdir(void)
{
	struct componentname component;

	componentname_of(&component, "a");
	return -inode_rmdir(work, &component);
}

static long
op_rename(void)
{
	struct componentname from;
	struct componentname to;

	componentname_of(&from, "a");
	componentname_of(&to, "c");
	return -inode_rename(work, &from, work, &to, 0);
}

/* Moves a into the subdirectory, under a long name when the subdirectory is full. */
static long
op_renameinto(void)
{
	struct componentname from;
	struct componentname to;

	componentname_of(&from, "a");
	componentname_of(&to, (operation->setup & SET_FULL_SUB) != 0 ? long_name : "c");
	return -inode_rename(work, &from, sub, &to, 0);
}

static long
op_replace(void)
{
	struct componentname from;
	struct componentname to;

	componentname_of(&from, "a");
	componentname_of(&to, "b");
	return -inode_rename(work, &from, work, &to, 0);
}

static long
op_replaceinto(void)
{
	struct componentname from;
	struct componentname to;

	componentname_of(&from, "a");
	componentname_of(&to, "a");
	return -inode_rename(work, &from, sub, &to, 0);
}

static long
op_chmod(void)
{
	struct stat status;

	kern_memset(&status, 0, sizeof(status));
	status.st_mode = (file_a->i_mode & 0170000) | 0600;
	return -file_a->i_op->setattr(file_a, &status, INODE_ATTR_MODE);
}

static long
op_chown(void)
{
	struct stat status;

	kern_memset(&status, 0, sizeof(status));
	status.st_uid = 1000;
	status.st_gid = 1000;
	return -file_a->i_op->setattr(file_a, &status, INODE_ATTR_UID | INODE_ATTR_GID);
}

static long
op_setattr_size(void)
{
	struct vm_object_resize resize;
	struct stat status;
	int error;

	cut_from = 5000;
	asked_size = 5000;
	kern_memset(&status, 0, sizeof(status));
	status.st_size = 5000;
	status.st_mode = (file_a->i_mode & 0170000) | 0600;

	/* The size changes inside a resize transaction, as the VFS makes every change of a file's size. */
	CHECK(vm_object_resize_begin(file_a, 5000, &resize) == 0);
	if (resize.active)
		CHECK(vm_object_resize_prepare(&resize) == 0);
	error = file_a->i_op->setattr(file_a, &status, INODE_ATTR_SIZE | INODE_ATTR_MODE);
	if (error == 0)
		vm_object_resize_commit(&resize, 5000);
	else
		vm_object_resize_abort(&resize);
	return -error;
}

static long
op_setxattr(void)
{
	return -file_a->i_op->setxattr(file_a, "user.x", "12345678", 8, 0);
}

static long
op_setxattr_big(void)
{
	static uint8_t value[8000];

	return -file_a->i_op->setxattr(file_a, "user.big", value, sizeof(value), 0);
}

static long
op_removexattr_part(void)
{
	return -file_a->i_op->removexattr(file_a, "user.big");
}

static long
op_removexattr_all(void)
{
	return -file_a->i_op->removexattr(file_a, "user.big");
}

static long
op_truncate_all(void)
{
	cut_from = 0;
	return truncate_a(0);
}

static long
op_truncate_part(void)
{
	cut_from = 5000;
	return truncate_a(5000);
}

static long
op_truncate_deep(void)
{
	cut_from = (off_t)16 * 8192 + 1000;
	return truncate_a(cut_from);
}

static long
op_truncate_blocks(void)
{
	cut_from = 2 * 8192;
	return truncate_a(cut_from);
}

static long
op_truncate_same(void)
{
	cut_from = file_a->i_size;
	return truncate_a(cut_from);
}

static long
op_grow(void)
{
	return truncate_a(file_a->i_size + 100000);
}

static long
op_pwrite_nospace(void)
{
	return op_append(12288);
}

static long
op_commit_short(void)
{
	return -mount_sync_all();
}

/*
 * Truncates the file a the way ftruncate(2) and open(2) with O_TRUNC do,
 * and notes the size asked.
 */
static long
truncate_a(
	off_t size)
{
	asked_size = size;
	return -inode_truncate_limited_cred(file_a, size, UINT64_MAX, NULL, NULL);
}

/*
 * The byte a write of this place puts at an offset: never zero, and another
 * one for another place, so that bytes another write left show.
 */
static uint8_t
write_byte(
	off_t at)
{
	return (uint8_t)(1U + ((uint64_t)at * 31U + (uint64_t)at / 251U + (uint64_t)places * 97U) % 255U);
}

/* Writes this place's bytes into the file a, and notes where. */
static long
write_at(
	off_t offset,
	size_t length)
{
	static uint8_t data[1048576];
	struct file open_file;
	size_t n;

	CHECK(length <= sizeof(data));
	for (n = 0; n < length; n++)
		data[n] = write_byte(offset + (off_t)n);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file_a;
	open_file.f_ops = file_a->i_fop;
	write_offset = offset;
	write_length = length;
	return open_file.f_ops->pwrite(&open_file, data, length, offset);
}

/* Creates c, under a long name when the directory is full. */
static long
create_one(
	int type)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	CHECK(inode_creation_request_system(type, 0644, 0, 0, 0, &request) == 0);
	componentname_of(&component, (operation->setup & SET_FULL_DIR) != 0 ? long_name : "c");
	made = NULL;
	if (type == INODE_DIR)
		error = inode_mkdir(work, &component, &request, &made);
	else
		error = inode_create(work, &component, &request, &made);
	if (error == 0 && made != NULL)
		inode_release(made);
	return -error;
}

/* Allocates a run of the file a, as the page cache does. */
static long
map_at(
	off_t offset,
	uint64_t length)
{
	struct inode_data_extent extent;

	return -file_a->i_op->data_map(file_a, offset, length, INODE_DATA_ALLOCATE, NULL, &extent);
}

/* Mounts the volume on /vol. */
static int
quiet_mount(void)
{
	struct fat_mount_args args;
	struct path directory;
	int error;

	/* A mount that makes no reclaim worker leaves none to run. */
	thread_entry = NULL;
	kern_memset(&args, 0, sizeof(args));
	args.fspec = partition_shift != 0U ? "sda1" : "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	error = mount_at("ufs", &directory, "vol",
	    no_journal_volume ? MOUNT_NO_JOURNAL : 0U, &args, &volume);
	path_release(&directory);
	reclaim_entry = thread_entry;
	reclaim_argument = thread_argument;
	return error;
}

/* Runs the reclaim worker of the mount until it waits for more to do. */
static void
reclaim_pass(void)
{
	thread_entry = reclaim_entry;
	thread_argument = reclaim_argument;
	worker_pass();
}

/*
 * Unmounts the volume.  This program runs no thread beside itself, so the
 * reclaim worker runs first, for the entries the unmount would wait on.
 */
static int
quiet_unmount(void)
{
	if (!no_journal_volume && !tail_volume && reclaim_entry != NULL)
		reclaim_pass();
	return unmount("/vol", 0);
}

/* Names a component. */
static void
componentname_of(
	struct componentname *component,
	const char *name)
{
	component->cn_nameptr = name;
	component->cn_namelen = kern_strlen(name);
	component->cn_flags = 0;
}

/* Finds a name of a directory, or NULL. */
static struct inode *
lookup(
	struct inode *directory,
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int error;

	componentname_of(&component, name);
	found = NULL;
	error = inode_lookup(directory, &component, &found);
	CHECK(error == 0 || error == ENOENT);
	return error == 0 ? found : NULL;
}

/* Makes a directory, or a file of a length holding the pattern. */
static struct inode *
make_in(
	struct inode *directory,
	const char *name,
	int type,
	uint64_t bytes)
{
	static uint8_t data[CHUNK];
	struct inode_creation_request request;
	struct componentname component;
	struct file open_file;
	struct inode *made;
	uint64_t at;
	size_t amount;
	size_t n;

	componentname_of(&component, name);
	CHECK(inode_creation_request_system(type, 0644, 0, 0, 0, &request) == 0);
	if (type == INODE_DIR)
		CHECK(inode_mkdir(directory, &component, &request, &made) == 0);
	else
		CHECK(inode_create(directory, &component, &request, &made) == 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = made;
	open_file.f_ops = made->i_fop;
	for (at = 0; at < bytes; at += CHUNK) {
		amount = bytes - at > CHUNK ? CHUNK : (size_t)(bytes - at);
		for (n = 0; n < amount; n++)
			data[n] = pattern_at((off_t)(at + n));
		CHECK(open_file.f_ops->pwrite(&open_file, data, amount, (off_t)at) == (ssize_t)amount);
	}
	return made;
}

/* Gives a directory long names, each a link of the file a. */
static void
fill_directory(
	struct inode *directory,
	unsigned count)
{
	static char name[LONG_NAME + 1U];
	struct componentname component;
	unsigned n;

	for (n = 0; n < count; n++) {
		kern_memset(name, 'q', LONG_NAME);
		name[0] = (char)('0' + n / 10U);
		name[1] = (char)('0' + n % 10U);
		componentname_of(&component, name);
		CHECK(inode_link(directory, &component, file_a) == 0);
	}
}

/* Removes a name of a directory, if it is there. */
static void
remove_name(
	struct inode *directory,
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int directory_one;

	found = lookup(directory, name);
	if (found == NULL)
		return;
	directory_one = found->i_type == INODE_DIR;
	inode_release(found);
	componentname_of(&component, name);
	if (directory_one)
		CHECK(inode_rmdir(directory, &component) == 0);
	else
		CHECK(inode_unlink(directory, &component) == 0);
}

/* Removes the tree of the place before, so that the volume does not fill. */
static void
remove_previous(void)
{
	static const char *const names[] = { "a", "b", "c", "o" };
	static char name[LONG_NAME + 1U];
	struct inode *directory;
	struct inode *below;
	unsigned n;

	if (previous[0] == '\0')
		return;
	directory = lookup(volume->m_root, previous);
	CHECK(directory != NULL);
	below = lookup(directory, "sub");
	CHECK(below != NULL);
	remove_name(below, long_name);
	remove_name(directory, long_name);
	for (n = 0; n < sizeof(names) / sizeof(names[0]); n++) {
		remove_name(below, names[n]);
		remove_name(directory, names[n]);
	}
	for (n = 0; n < 40U; n++) {
		kern_memset(name, 'q', LONG_NAME);
		name[0] = (char)('0' + n / 10U);
		name[1] = (char)('0' + n % 10U);
		remove_name(below, name);
		remove_name(directory, name);
	}
	inode_release(below);
	remove_name(directory, "sub");
	inode_release(directory);
	remove_name(volume->m_root, previous);
	previous[0] = '\0';
}

/* Describes the tree of one place: every name the operations use. */
static void
snapshot(
	char *out)
{
	int n;

	n = 0;
	n += describe(work, "a", out + n, SNAPSHOT - n);
	n += describe(work, "b", out + n, SNAPSHOT - n);
	n += describe(work, "c", out + n, SNAPSHOT - n);
	n += describe(sub, "a", out + n, SNAPSHOT - n);
	n += describe(sub, "c", out + n, SNAPSHOT - n);
	if ((operation->setup & (SET_FULL_DIR | SET_FULL_SUB)) != 0) {
		n += describe(work, long_name, out + n, SNAPSHOT - n);
		n += describe(sub, long_name, out + n, SNAPSHOT - n);
	}
	(void)snprintf(out + n, (size_t)(SNAPSHOT - n), "links %u %u", (unsigned)work->i_linkcount,
	    (unsigned)sub->i_linkcount);
}

/* Describes one name: whose it is, its attributes and its bytes. */
static int
describe(
	struct inode *directory,
	const char *name,
	char *out,
	int room)
{
	static uint8_t value[8192];
	static char link_target[256];
	struct inode *found;
	struct inode *up;
	unsigned hash;
	ssize_t small;
	ssize_t big;
	ssize_t target_len;
	int length;
	char who;

	found = lookup(directory, name);
	if (found == NULL)
		return snprintf(out, (size_t)room, "%.4s:- ", name);
	who = found->i_ino == number_a ? 'A' : found->i_ino == number_b ? 'B' : 'N';
	small = found->i_op->getxattr != NULL ? found->i_op->getxattr(found, "user.x", value, sizeof(value)) : -1;
	big = found->i_op->getxattr != NULL ? found->i_op->getxattr(found, "user.big", value, sizeof(value)) : -1;
	hash = hash_file(found);
	target_len = -1;
	if (found->i_type == INODE_SYMLINK && found->i_op->readlink != NULL)
		target_len = found->i_op->readlink(found, link_target, sizeof(link_target));
	length = snprintf(out, (size_t)room, "%.4s:%c,m%o,u%u,g%u,s%lld,l%u,x%d,X%d,L%d,h%x ", name, who,
	    (unsigned)found->i_mode & 07777U, (unsigned)found->i_uid, (unsigned)found->i_gid,
	    found->i_type == INODE_DIR ? 0LL : (long long)found->i_size,
	    (unsigned)found->i_linkcount, small > 0 ? (int)small : -1, big > 0 ? (int)big : -1,
	    target_len >= 0 ? (int)target_len : -1, hash);

	/* A directory's parent is the directory that holds it. */
	if (found->i_type == INODE_DIR) {
		up = lookup(found, "..");
		length += snprintf(out + length, (size_t)(room - length), "[%s] ",
		    up == NULL ? "none" : up->i_ino == directory->i_ino ? "ok" : "WRONG");
		if (up != NULL)
			inode_release(up);
	}
	inode_release(found);
	return length;
}

/* A number that tells a regular file's bytes apart. */
static unsigned
hash_file(
	struct inode *file)
{
	static uint8_t data[CHUNK];
	struct file open_file;
	unsigned hash;
	unsigned n;
	size_t amount;
	ssize_t got;
	off_t at;

	if (file->i_type != INODE_REG)
		return 0;
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	hash = 5381;
	for (at = 0; at < file->i_size; at += got) {
		amount = file->i_size - at > CHUNK ? CHUNK : (size_t)(file->i_size - at);
		got = open_file.f_ops->pread(&open_file, data, amount, at);
		if (got <= 0)
			return 0xdead0000U + (unsigned)-got;
		for (n = 0; n < (unsigned)got; n++)
			hash = hash * 33U + data[n];
	}
	return hash;
}

/* Writes the name of a place's directory. */
static void
number_name(
	char *name,
	unsigned number)
{
	(void)snprintf(name, 16, "t%u", number);
}

/*
 * Writes the image to a file, sparse where it holds zeroes, with the clean
 * mark taken off so that fsck reads all of it.
 */
static void
dump(
	const char *path)
{
	static const uint8_t zero[CHUNK];
	size_t done;
	size_t amount;
	uint8_t mark;
	int fd;

	mark = image[SUPERBLOCK_CLEAN];
	image[SUPERBLOCK_CLEAN] = 0;
	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > CHUNK ? CHUNK : image_bytes - done;
		if (kern_memcmp(image + done, zero, amount) == 0 && done + amount < image_bytes) {
			CHECK(lseek(fd, (long)amount, 1) >= 0);
			continue;
		}
		CHECK(write(fd, image + done, amount) == (long)amount);
	}
	(void)close(fd);
	image[SUPERBLOCK_CLEAN] = mark;
}

/* The bytes of one inode on the volume, and the place of the superblock's block size. */
#define INODE_BYTES	256U
#define SUPERBLOCK_BSIZE	(65536U + 48U)

/*
 * Makes the number of empty files SWEEP_FILES names (none when it is not set)
 * in the root, before the places make theirs.
 */
static void
make_files_first(void)
{
	const char *count;
	char name[8];
	struct inode *made;
	unsigned files;
	unsigned n;

	count = getenv("SWEEP_FILES");
	files = 0;

	/* Reads the number the variable names. */
	if (count != NULL) {
		for (; *count >= '0' && *count <= '9'; count++)
			files = files * 10U + (unsigned)(*count - '0');
	}

	/* The names are p000, p001 and on. */
	for (n = 0; n < files; n++) {
		name[0] = 'p';
		name[1] = (char)('0' + n / 100U % 10U);
		name[2] = (char)('0' + n / 10U % 10U);
		name[3] = (char)('0' + n % 10U);
		name[4] = '\0';
		made = make_in(volume->m_root, name, INODE_REG, 0);
		inode_release(made);
	}
}

/* Counts how the inodes a place has made lie across the inode blocks. */
static void
note_spread(void)
{
	const uint8_t *bsize;
	uint64_t inodes;
	uint64_t target;
	uint64_t directory;
	uint64_t below;

	/* The inodes a block of this volume holds, from the superblock's block size. */
	bsize = image + SUPERBLOCK_BSIZE;
	inodes = ((uint64_t)bsize[0] | (uint64_t)bsize[1] << 8 | (uint64_t)bsize[2] << 16 |
	    (uint64_t)bsize[3] << 24) / INODE_BYTES;

	target = (number_b != 0 ? number_b : number_a) / inodes;
	directory = work->i_ino / inodes;
	below = sub->i_ino / inodes;

	/* A name's file apart from both directories. */
	if (target != directory && target != below)
		spread_target++;

	/* The two directories apart. */
	if (directory != below)
		spread_directories++;

	/* The highest number a place reached. */
	if (number_a > highest_inode)
		highest_inode = number_a;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The disk, the clock and the kernel's services that the host tests of the
 * buffer cache and the volumes share.  A test includes this file once, links
 * it with the kernel sources as they are, and names its scenarios in a table
 * of its own that its main() hands to run_scenarios().
 *
 * The disk is an image in memory that mkfs made; a write to it lands at
 * once.  A scenario chooses what its writes and flushes answer, which
 * sectors are bad, how long a failed request takes, and which block a
 * claim holds.
 */

#include <hal/hal.h>
#include <kern/cache-memory.h>
#include <kern/clock.h>
#include <kern/buf.h>
#include <kern/disk.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/mount.h>
#include <kern/namecache.h>
#include <kern/namei.h>
#include <kern/page.h>
#include <kern/path-buffer.h>
#include <kern/pipe.h>
#include <kern/pmem.h>
#include <kern/posix-acl.h>
#include <kern/record-lock.h>
#include <kern/sched.h>
#include <kern/signal.h>
#include <kern/system-device.h>
#ifdef HARNESS_THREADS
#include <libc/time.h>
#endif
#include <kern/test-checkpoint.h>
#include <kern/thread.h>
#include <kern/ufs.h>
#include <kern/vfs.h>
#include <kern/vm-lock.h>
#include <kern/vm-object.h>
#include <kern/vm-phys.h>
#include <kern/vm-reclaim.h>
#include <kern/writeback.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);
void *malloc(size_t);
void *calloc(size_t, size_t);
void *aligned_alloc(size_t, size_t);
void free(void *);
int open(const char *, int, ...);
int close(int);
ssize_t read(int, void *, size_t);
long lseek(int, long, int);

/* Checks one condition, and names it where it fails. */
#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* Checks what a call answered, and prints the answer where it is another one. */
#define ANSWER(call, wanted)						\
	do {								\
		int answered;						\
									\
		answered = (call);					\
		printf("%s = %d\n", #call, answered);			\
		if (answered != (wanted)) {				\
			printf("FAIL %s:%d: %s answered %d, not %d\n",	\
			    __FILE__, __LINE__, #call, answered,	\
			    (wanted));					\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The file system of the volume; a test of another one names it before it includes this file. */
#ifndef VOLUME_FILESYSTEM
#define VOLUME_FILESYSTEM	ufs_filesystem_type
#endif

/* The unit an image is counted in. */
#define TEST_SECTOR	512U

/* The sectors the table of bad ones covers, and the writes the log keeps. */
#define TEST_BAD_SECTORS	262144U
#define TEST_WRITE_LOG		64U

/* The room before the image, for the sectors of "sda" before its partition. */
#define TEST_LEAD		4096U

/* The most guards the file system holds at a time. */
#define TEST_CLAIM_MARKS	256U

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The image in memory, its size, and the disk over it. */
static uint8_t *image;
static size_t image_bytes;
static struct disk *volume_disk;

/*
 * The blocks of the request the disk has now, and the first blocks it read
 * while learn_reads was set: a test finds the blocks of a file's pointers.
 */
static __attribute__((unused)) uint64_t request_block;
static __attribute__((unused)) uint32_t request_blocks;
static __attribute__((unused)) uint64_t learned_table[8];
static __attribute__((unused)) unsigned learned_tables;
static __attribute__((unused)) unsigned learn_reads;

/*
 * What the disk answers: the errno of a flush and of a write (0: they
 * work), and whether the first failure of a flush turns into EROFS for every
 * write and flush after it, as a driver that gave the medium up answers.
 */
static int flush_error;
static int write_error;
static int refuse_after_flush;
static int refused;

/* How many more writes land before every write and flush fails (negative: no limit). */
static int writes_left = -1;

/* How many flushes there were, and what happens while one of them, by its number, is under way. */
static unsigned flushes;
static unsigned during_flush_number;
static void (*during_flush)(void);

/* The one flush, by its number, that fails with EIO (0: none). */
static unsigned flush_fails_number;

/* What happens while the next write is under way (NULL: nothing). */
static void (*during_write)(void);

/* Watches every request the disk has answered, with its answer (NULL: nothing). */
static void (*each_request)(const struct bio *bio, int error);

/* What a write of a file's pages ahead of a commit answers (NULL: 0, nothing done). */
static int (*write_range_hook)(struct inode *inode, int try_lock);

/* What happens while the next wait is under way (NULL: nothing), which is to end that wait. */
static void (*during_wait)(void);

/*
 * Whether a journal wait moves the clock to its deadline and returns, what
 * happens in such a wait, and how many there were; whether the current
 * thread is taken as killed.
 */
static int sleeps_move_clock;
static void (*in_journal_sleep)(void);
static unsigned journal_sleeps;
static int fatal_pending;

/* What happens while a sync writes the volume's pages the next time (NULL: nothing). */
static void (*in_pages)(void);
static int pages_stay;		/* runs it in every page phase, not once */
static int pages_error;		/* what the page phase answers */

/* The bytes a failed write says it moved, and the last line that asks for the power to stay on. */
static size_t fail_bytes;
static char shutdown_said[512];

/* The last line that says a disk could not be flushed, and whether the screen was shown for it. */
static char flush_said[256];
static unsigned flush_said_shown;

/* The last line about blocks a removed medium took, how many such lines, and the screen then. */
static char lost_said[256];
static unsigned lost_lines_said;
static unsigned lost_said_shown;

/* What runs once when the cache next frees the data of a line. */
static void (*during_release)(void);

/* How many times the screen was taken back from a quiet start. */
static unsigned screen_reveals;

/* What happens while the journal waits for its worker to end the next time (NULL: nothing). */
static void (*during_join)(void);

/* Runs at each sleep of a thread for a time. */
static void (*during_sleep)(void);

/* Where a pass of the journal's worker is left from, and whether one is under way. */
static void *worker_leave[5];
static int worker_passing;

/*
 * A lock a scenario watches, and what runs once the journal's lock is let go
 * after it (NULL: nothing).
 */
static const struct mutex *watched_lock;
/* A lock whose holds a scenario counts, and how many times it is held now. */
static const struct mutex *tracked_lock;
static int tracked_depth;
static int watched_armed;
static void (*after_operation)(void);

/* The journal's lock, and how many times it was taken. */
static const struct mutex *journal_lock_made;
static unsigned journal_lock_takes;

/* Whether a sync is to run while the next line about a stop is logged. */
static int sync_in_log;

/*
 * How many lines said that the volume stopped, that a sync could not write
 * everything after a stop, and that a sync of a read-only volume failed; and
 * the error the last of these named.
 */
static unsigned stops_said;
static const char *stop_reason_said;
static unsigned stopped_syncs_said;
/* How many lines said that commits have waited for memory, and that one went through again. */
static unsigned short_said;
static unsigned short_over_said;
static unsigned payload_short_said;
static unsigned seal_short_said;
static unsigned home_short_said;
/* How many lines said that the reclaim worker left an inode for the next mount. */
static unsigned given_up_said;
static unsigned readonly_syncs_said;
static int readonly_error_said;

/* The flusher's hook, which the journal's interval commit registers. */
static void (*hook)(void *);
static void *hook_argument;

/* The last thread that was made, run when its end is waited for. */
static void (*thread_entry)(void *);
static void *thread_argument;

/* Set while a shutdown's measurement starts, whose thread is refused. */
static int limit_beginning;

/* Called with each line of the log, by a scenario that reads it. */
static void (*during_log)(const char *line);

/* The flusher's thread, and where one pass of it is left from. */
static void (*flusher_entry)(void *);
static void *flusher_leave[5];
static unsigned flusher_sleeps;
static const struct wait_queue *worker_end;

/* The queue the journal's worker waits on for work, or to try an entry again. */
static const struct wait_queue *worker_idle;

/* The mount of the volume. */
static struct mount *volume;

/* The root of the namespace. */
static struct inode root_inode;

/* The thread that runs the test, and the clock. */
static struct thread test_thread;

/* The thread the kernel sees running: a scenario may put another in its place. */
static struct thread *running = &test_thread;
static uint64_t ticks;

/* The path buffer the mount code borrows. */
static char path_buffer[KERN_PATH_BUFFER_BYTES];

/*
 * The bad sectors, by their block on volume_disk, 1 for one bad for ever and
 * more for one that fails that number of requests less one; the errno a request
 * for one gets; whether a read of one fails as well; and how many ticks a failed
 * write takes.
 */
static uint8_t bad_sectors[TEST_BAD_SECTORS];
static int bad_errno = EIO;

/*
 * How often the clock was read under the spinlock held now, which the buffer
 * cache does once for each dirty line it moves, and the most so far; and what
 * to run once after a hold of at least hold_hook_ticks.
 */
static __attribute__((unused)) unsigned hold_ticks;
static __attribute__((unused)) unsigned hold_ticks_most;
static __attribute__((unused)) unsigned hold_hook_ticks;
static __attribute__((unused)) void (*hold_hook)(void);
static int bad_reads;
static uint64_t fail_cost;

/*
 * How many more writes that reach the range of blocks from nomem_from up to
 * nomem_end fail for want of memory.
 */
static uint64_t nomem_from;
static uint64_t nomem_end;
static unsigned nomem_left;

/*
 * How many more writes work before one fails for want of memory (-1: none
 * fails), and whether the kernel's allocations fail.
 */
static int nomem_after = -1;
static int malloc_fail;

/*
 * How many more reads, and allocations, work before every one fails for
 * want of memory (-1: none does).
 */
static int read_nomem_after = -1;
static int malloc_after = -1;

/*
 * How many reads fail once read_nomem_after is spent before reads work
 * again (0: every one after it fails), and the
 * allocation, counted from 1, that alone fails (-1: none does).  When
 * malloc_burst > 1, that many consecutive allocations fail; when
 * malloc_second > 0, a second allocation fails that many calls later.
 */
static int read_once;
static int malloc_only = -1;
static int malloc_burst;
static int malloc_second = -1;
static unsigned malloc_refusals;

/* Counts live physical-memory allocations and total successful hal_pmem_alloc calls. */
static unsigned pmem_live_count;
static unsigned pmem_alloc_calls;

/* Whether pages of memory count as allocations too. */
static int pmem_too;

/*
 * Whether every page the buffer cache asks for is refused (the cache cannot
 * make a line), and whether every other allocation is (the heap, the pages the
 * file system takes, and a thread to be made).  The two are apart.
 */
static volatile int line_refuse;
static volatile int heap_refuse;

/* How many lines said that a mount goes on writing through. */
static unsigned writing_through_said;

/*
 * How many allocations work before the cache lines nothing pins are taken
 * away and reads begin to fail (-1: never), and how many times that happened.
 */
static int evict_at = -1;

/*
 * With evict_mem, the loss at evict_at refuses every allocation after it
 * instead of every read, and each refusal drops the cache again.
 */
static int evict_mem;

/*
 * At the lock_at-th mutex taken, everything not pinned nor held is written
 * back and dropped, and every allocation after it is refused; the cache is
 * dropped again at every later mutex.
 */
static int lock_at = -1;
static int lock_gone;
static int lock_inside;
static unsigned evictions;

/* The error the next hooking of an interval commit answers, and whether writes fail from then. */
static int hook_fail;
static int hook_fail_breaks_writes;

/*
 * How many more writes and flushes work before one fails with fail_once,
 * once (-1: none does).
 */
static int fail_after = -1;
static int fail_once;

/*
 * A disk that keeps its writes in a cache until a flush: what a power cut
 * leaves (NULL: the disk has no cache), the writes since the last flush that
 * worked, and how many more flushes work before one fails and loses them
 * (-1: every one works).
 */
#define TEST_CACHE_WRITES	4096U
static uint8_t *medium;
static size_t cache_at[TEST_CACHE_WRITES];
static size_t cache_bytes[TEST_CACHE_WRITES];
static unsigned cache_count;
static int flush_after = -1;

/* What runs after each flush that reached the medium (NULL: nothing). */
static void (*after_flush)(void);

/* What happens when a commit is logged to have gone through after a want of memory (NULL: nothing). */
static void (*when_through)(void);

/*
 * The errno a read gets (0: it works), how many ticks a read that gets it
 * takes, how many reads there were and how many got it.
 */
static int read_error;
static uint64_t read_fail_cost;
static unsigned read_requests;
static unsigned reads_failed;

/* How many ticks a write that works takes. */
static uint64_t write_cost;

/* How many writes there were, and the first block of each of the last ones. */
static unsigned write_requests;
static uint64_t write_log[TEST_WRITE_LOG];

/* How many writes came as a list of pages. */
static unsigned page_list_writes;

/* The first block of the disk "sda" a claim holds (UINT64_MAX: none), how many it holds, and whether a write reached them. */
static uint64_t claimed_block = UINT64_MAX;
static uint64_t claimed_blocks = 1;
static int claimed_written;

/* How many more questions find that claim before it goes (0: it stays). */
static unsigned claim_answers;

/* Run once when the claims of a block are next asked about. */
static void (*during_claim)(void);

/*
 * Whether a file of the volume is claimed, as a swap file is: a write that
 * overlaps no range the file system holds a guard on is then refused.
 */
static int volume_claimed;

/* The ranges of the file system's guards, and how many there are. */
struct claim_mark {
	const struct backing_mutation_guard *guard;
	uint64_t start;
	uint64_t end;
};
static struct claim_mark claim_marks[TEST_CLAIM_MARKS];
static unsigned claim_mark_count;

/* The threads of the threaded harness take their turns at the marks. */
#ifdef HARNESS_THREADS
static unsigned claim_marks_held;
#define CLAIM_MARKS_LOCK()	harness_lock(&claim_marks_held)
#define CLAIM_MARKS_UNLOCK()	harness_unlock(&claim_marks_held)
#else
#define CLAIM_MARKS_LOCK()	((void)0)
#define CLAIM_MARKS_UNLOCK()	((void)0)
#endif

/* Where volume_disk begins on the disk "sda", and how many sectors of "sda"
 * follow it, when it is a partition "sda1" (both 0: volume_disk is "sda"
 * itself); set before setup().  The sectors after it stand for the next
 * partition and are in the room after the image.
 */
static uint32_t partition_shift;
static uint32_t partition_tail;

/* Logical sector size of volume_disk in bytes (defaults to TEST_SECTOR). */
static uint32_t disk_sector_size = TEST_SECTOR;

#ifdef HARNESS_THREADS
/*
 * The threaded harness: locks that spin, waits that poll, a clock in real
 * milliseconds and a thread of the host for each thread the kernel makes.
 */
extern int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
extern int pthread_join(unsigned long, void **);
extern int usleep(unsigned);
static __thread struct thread harness_thread;
static uint64_t harness_milliseconds(void);
static void harness_lock(volatile unsigned *word);
static void harness_unlock(volatile unsigned *word);
static int harness_wait(struct wait_queue *queue, uint64_t observed, uint64_t deadline);
static void harness_spawn(void (*entry)(void *), void *argument);
void spin_lock(struct spinlock *lock);
void spin_unlock(struct spinlock *lock);
#endif
static int run_scenarios(const struct scenario *table, unsigned count, int argc, char **argv);
static int allocation_refused(void);
static void lock_squeeze(void);
static __attribute__((unused)) void lock_event(void);
static void setup(const char *path);
int __wrap_buf_flusher_hook(void (*function)(void *), void *argument, int add);
void __real_shutdown_limit_begin(uint64_t limit);
void __wrap_shutdown_limit_begin(uint64_t limit);
static int image_submit(struct disk *disk, struct bio *bio);
static int touches_bad(const struct bio *bio);
static void transfer_data(struct bio *bio);
static int root_mount(struct mount *mountp);
static int root_lookup(struct inode *directory, const struct componentname *name, struct inode **result);

/* The disk's driver. */
static const struct disk_ops image_ops = {
	.submit = image_submit
};

/* The root directory of the namespace, which holds no entry of its own. */
static const struct inode_ops root_ops = {
	.lookup = root_lookup
};

/* The file system of the namespace's root. */
static const struct filesystem_type root_type = {
	.fs_name = "stub",
	.fs_flags = FILESYSTEM_NODEV,
	.mount = root_mount
};

/*
 * Runs the scenario of the table its first argument names on the image its
 * second names; lists the names without an image.
 */
static int
run_scenarios(
	const struct scenario *table,
	unsigned count,
	int argc,
	char **argv)
{
	unsigned index;

	/* Runs the one that was asked for, and lists them all without a name. */
	for (index = 0; index < count; index++) {
		if (argc < 3) {
			printf("%s\n", table[index].name);
			continue;
		}
		if (kern_strcmp(argv[1], table[index].name) != 0)
			continue;
		setup(argv[2]);
		table[index].run();
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 3)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* Reads the image, makes the disk and the namespace. */
static void
setup(
	const char *path)
{
	struct mount *root;
	struct disk *whole;
	uint8_t *room_start;
	ssize_t count;
	size_t room;
	int fd;

	/* Reads the whole image, with room before it for a partition's lead. */
	fd = open(path, 0);
	CHECK(fd >= 0);
	room = (size_t)lseek(fd, 0, 2) + 1024U * 1024U;
	CHECK(lseek(fd, 0, 0) == 0);
	room_start = calloc(1, TEST_LEAD + room);
	CHECK(room_start != NULL);
	image = room_start + TEST_LEAD;
	for (;;) {
		count = read(fd, image + image_bytes, room - image_bytes);
		CHECK(count >= 0);
		if (count == 0)
			break;
		image_bytes += (size_t)count;
	}
	(void)close(fd);
	CHECK(image_bytes != 0 && image_bytes < room);

	/* The kernel's own tables. */
	CHECK(buf_init() == 0);
	inode_cache_reset();
	namecache_reset();
	mount_reset();
	CHECK(filesystem_register(&root_type) == 0);
	CHECK(filesystem_register(&VOLUME_FILESYSTEM) == 0);
	refcount_init(&root_inode.i_refs, 1);
	root_inode.i_type = INODE_DIR;
	root_inode.i_ino = 2;
	root_inode.i_op = &root_ops;
	CHECK(mount_root_create("stub", 0, NULL, &root) == 0);

	/* The disk. */
	volume_disk = disk_alloc();
	CHECK(volume_disk != NULL);
	kern_strcpy(volume_disk->d_name, "sda");
	volume_disk->d_block_size = disk_sector_size;
	volume_disk->d_block_count = image_bytes / disk_sector_size;
	volume_disk->d_block_count += partition_shift + partition_tail;
	volume_disk->d_max_transfer_blocks = 128;
	volume_disk->d_ops = &image_ops;
	CHECK(disk_create(volume_disk) == 0);
	if (partition_shift == 0 && partition_tail == 0)
		return;

	/* The partition of it that holds the image. */
	whole = volume_disk;
	volume_disk = disk_alloc();
	CHECK(volume_disk != NULL);
	kern_strcpy(volume_disk->d_name, "sda1");
	volume_disk->d_block_size = disk_sector_size;
	volume_disk->d_block_count = image_bytes / disk_sector_size;
	volume_disk->d_max_transfer_blocks = 128;
	volume_disk->d_ops = &image_ops;
	volume_disk->d_parent = whole;
	volume_disk->d_parent_offset = partition_shift;
	CHECK(disk_create(volume_disk) == 0);
}

/* Whether a range of a disk has a block of the claim's. */
static int
claim_covers(
	const struct disk *disk,
	uint64_t block,
	uint64_t count)
{
	/* Nothing is claimed. */
	if (claimed_block == UINT64_MAX)
		return 0;

	/* A partition's blocks are counted from its own start. */
	if (disk->d_parent != NULL)
		block += disk->d_parent_offset;

	/* The range lies before the claim's blocks, or after them. */
	if (block + count <= claimed_block)
		return 0;
	if (block >= claimed_block + claimed_blocks)
		return 0;

	/* They share a block. */
	return 1;
}

/* Whether a request moves a sector the table calls bad. */
static int
touches_bad(
	const struct bio *bio)
{
	uint64_t sector;
	uint32_t index;

	/* Looks at each of the request's sectors the table covers. */
	for (index = 0; index < bio->b_block_count; index++) {
		sector = bio->b_mapped_block - partition_shift + index;
		if (sector >= TEST_BAD_SECTORS || bad_sectors[sector] == 0)
			continue;

		/* The first one met counts the request, if it is bad only so often. */
		if (bad_sectors[sector] > 1) {
			bad_sectors[sector]--;
			if (bad_sectors[sector] == 1)
				bad_sectors[sector] = 0;
		}
		return 1;
	}

	/* None of them. */
	return 0;
}

/* Moves a request's data between the image and its buffer or its pages. */
static void
transfer_data(
	struct bio *bio)
{
	uint8_t *place;
	uint8_t *memory;
	size_t bytes;
	size_t done;
	size_t part;
	uint32_t index;

	/*
	 * Where in the image it is: a line may reach the sectors before a
	 * partition, which are in the room before the image.
	 */
	bytes = (size_t)bio->b_block_count * disk_sector_size;
	place = image - (size_t)partition_shift * disk_sector_size;
	place += bio->b_mapped_block * disk_sector_size;
	CHECK(bio->b_mapped_block * disk_sector_size + bytes <= image_bytes + (size_t)(partition_shift + partition_tail) * disk_sector_size);

	/* One buffer. */
	if (bio->b_pages == NULL) {
		CHECK(bio->b_data != NULL);
		if (bio->b_op == BIO_WRITE)
			kern_memcpy(place, bio->b_data, bytes);
		else
			kern_memcpy(bio->b_data, place, bytes);
		return;
	}

	/* A list of pages, the last of which the request may not fill. */
	done = 0;
	for (index = 0; index < bio->b_page_count; index++) {
		memory = hal_pmem_to_kernel(bio->b_pages[index]);
		part = bytes - done;
		if (part > KERN_PAGE_SIZE)
			part = KERN_PAGE_SIZE;
		if (bio->b_op == BIO_WRITE)
			kern_memcpy(place + done, memory, part);
		else
			kern_memcpy(memory, place + done, part);
		done += part;
	}
	CHECK(done == bytes);
}

/*
 * Writes the cache out to the medium on a flush that works, and takes its
 * writes back from the image on one that fails.
 */
static void
cache_request(
	struct bio *bio,
	int error)
{
	uint8_t *start;
	size_t at;
	unsigned n;

	/* The disk starts before the image when the volume is a partition of it. */
	start = image - (size_t)partition_shift * disk_sector_size;

	/* Notes a write that reached the cache. */
	if (bio->b_op == BIO_WRITE && error == 0) {
		CHECK(cache_count < TEST_CACHE_WRITES);
		cache_at[cache_count] = (size_t)bio->b_mapped_block * disk_sector_size;
		cache_bytes[cache_count] = (size_t)bio->b_block_count * disk_sector_size;
		cache_count++;
	}
	if (bio->b_op != BIO_FLUSH)
		return;

	/* Writes the cache out, or loses it. */
	for (n = 0; n < cache_count; n++) {
		at = cache_at[n];
		if (error == 0)
			kern_memcpy(medium + at, start + at, cache_bytes[n]);
		else
			kern_memcpy(start + at, medium + at, cache_bytes[n]);
	}
	cache_count = 0;
	if (error == 0 && after_flush != NULL)
		after_flush();
}

/* The disk: an image in memory whose writes and flushes fail as asked. */
static int
image_submit(
	struct disk *disk,
	struct bio *bio)
{
	void (*run)(void);
	uint64_t sector;
	size_t bytes;
	int error;

	/* Runs what a scenario wants to happen while a flush is under way, once. */
	if (bio->b_op == BIO_FLUSH)
		flushes++;
	run = during_flush;
	if (bio->b_op == BIO_FLUSH && run != NULL && flushes == during_flush_number) {
		during_flush = NULL;
		run();
	}

	/* Notes the request, and the blocks of a read a test learns. */
	request_block = bio->b_mapped_block;
	request_blocks = bio->b_op == BIO_FLUSH ? 0 : bio->b_block_count;
	if (bio->b_op == BIO_READ && learn_reads != 0 && learned_tables < 8U)
		learned_table[learned_tables++] = bio->b_mapped_block;

	/* The same for a write. */
	run = during_write;
	if (bio->b_op == BIO_WRITE && run != NULL) {
		during_write = NULL;
		run();
	}

	/* Notes where each write begins, and whether it reached the claimed block. */
	if (bio->b_op == BIO_WRITE) {
		sector = bio->b_mapped_block - partition_shift;
		write_log[write_requests % TEST_WRITE_LOG] = sector;
		write_requests++;
		if (bio->b_pages != NULL)
			page_list_writes++;
		if (claim_covers(volume_disk, sector, bio->b_block_count))
			claimed_written = 1;
	}

	/* Counts the reads. */
	if (bio->b_op == BIO_READ)
		read_requests++;

	/* Works out what the request answers. */
	(void)disk;
	bytes = 0;
	error = 0;
	if (bio->b_op != BIO_READ && refused) {
		error = EROFS;
	} else if (bio->b_op == BIO_FLUSH) {
		error = flush_error;
		if (flush_fails_number != 0 && flushes == flush_fails_number)
			error = EIO;
		if (error != 0 && refuse_after_flush)
			refused = 1;
	} else if (bio->b_op == BIO_WRITE) {
		if (writes_left == 0) {
			write_error = EIO;
			flush_error = EIO;
		} else if (writes_left > 0) {
			writes_left--;
		}
		error = write_error;
		if (error == 0 && touches_bad(bio))
			error = bad_errno;
		if (nomem_left != 0 && bio->b_mapped_block - partition_shift >= nomem_from &&
		    bio->b_mapped_block - partition_shift < nomem_end) {
			nomem_left--;
			error = ENOMEM;
		}
		if (nomem_after == 0) {
			nomem_after = -1;
			error = ENOMEM;
		} else if (nomem_after > 0) {
			nomem_after--;
		}
		if (error != 0)
			ticks += fail_cost;
		else
			ticks += write_cost;
	} else if (bio->b_op == BIO_READ && read_nomem_after == 0) {
		error = ENOMEM;
		if (read_once != 0 && --read_once == 0)
			read_nomem_after = -1;
	} else if (read_error != 0) {
		error = read_error;
		ticks += read_fail_cost;
		reads_failed++;
	} else if (bad_reads && touches_bad(bio)) {
		error = bad_errno;
	}

	if (bio->b_op != BIO_READ && fail_after >= 0) {
		if (fail_after == 0 && error == 0)
			error = fail_once;
		fail_after--;
	}
	if (bio->b_op == BIO_FLUSH && flush_after >= 0) {
		if (flush_after == 0 && error == 0)
			error = EIO;
		flush_after--;
	}
	if (bio->b_op == BIO_READ && read_nomem_after > 0)
		read_nomem_after--;

	/* Moves the data of a request that works. */
	if (error == 0 && bio->b_op != BIO_FLUSH) {
		bytes = (size_t)bio->b_block_count * disk_sector_size;
		transfer_data(bio);
	}
	if (medium != NULL)
		cache_request(bio, error);
	if (each_request != NULL)
		each_request(bio, error);

	/* A failed write may have moved a part. */
	if (error != 0 && bio->b_op == BIO_WRITE)
		bytes = fail_bytes;

	/* Ends the request. */
	bio_complete(bio, error, bytes);
	return 0;
}

/* Gives the namespace its root. */
static int
root_mount(
	struct mount *mountp)
{
	mountp->m_root = &root_inode;
	inode_ref(&root_inode);
	root_inode.i_mount = mountp;
	return 0;
}

/* Finds nothing in the namespace's root. */
static int
root_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	(void)directory;
	(void)name;
	*result = NULL;
	return ENOENT;
}

/*
 * The VM's pages of the mount, where a scenario runs what is to happen while
 * a sync of the volume writes them.
 */
int
vm_object_sync_mount_buffer(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	void (*run)(void);

	(void)scratch;
	(void)capacity;

	/* Runs it once, and only in the volume's page phase. */
	run = in_pages;
	if (mountp != volume || run == NULL)
		return 0;
	if (!pages_stay)
		in_pages = NULL;
	run();
	return pages_error;
}

/*
 * Makes a thread, which this program never runs beside itself: the journal's
 * worker runs when its end is waited for, and the flusher never does.  A
 * shutdown gets no thread to say on the screen that it lasts.
 */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	static struct thread made;

	(void)priority;
	if (limit_beginning || heap_refuse)
		return ENOMEM;
#ifdef HARNESS_THREADS
	/* A scenario of the threaded harness may refuse a thread like an allocation. */
	if (allocation_refused())
		return ENOMEM;
#endif
	thread_entry = entry;
	thread_argument = argument;
	*result = &made;
#ifdef HARNESS_THREADS
	harness_spawn(entry, argument);
#endif
	return 0;
}

/* Starts a shutdown's measurement, without the thread it asks for. */
void
__wrap_shutdown_limit_begin(
	uint64_t limit)
{
	limit_beginning = 1;
	__real_shutdown_limit_begin(limit);
	limit_beginning = 0;
}

/* Takes the journal's interval commit down, for a scenario to call. */
int
__wrap_buf_flusher_hook(
	void (*function)(void *),
	void *argument,
	int add)
{
	if (add && hook_fail != 0) {
		int error = hook_fail;

		hook_fail = 0;
		if (hook_fail_breaks_writes)
			write_error = EIO;
		return error;
	}
	hook = add ? function : NULL;
	hook_argument = argument;
	return 0;
}

/* Notes the queue on which the end of the journal's worker is waited for. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	if (kern_strcmp(name, "ufs reclaim worker end") == 0)
		worker_end = queue;
	if (kern_strcmp(name, "ufs batched journal reclaim") == 0)
		worker_idle = queue;
}

/*
 * Runs the journal's worker when its end is waited for.  Any other wait
 * passes only for a scenario that asks for waits to move the clock.
 */
int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *queue,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	void (*asleep)(void);

#ifdef HARNESS_THREADS
	{
		int error;

		(void)flags;
		(void)asleep;
		mutex_unlock(mutex);
		error = harness_wait(queue, observed, deadline);
		mutex_lock(mutex);
		return error;
	}
#endif
	(void)mutex;
	(void)observed;
	(void)flags;

	/*
	 * A worker that runs out of entries ends its pass; where waits move the
	 * clock, one that waits inside an entry sleeps on.
	 */
	if (worker_passing && queue != worker_end && (queue == worker_idle || !sleeps_move_clock)) {
		worker_passing = 0;
		__builtin_longjmp(worker_leave, 1);
	}

	/* A wait that moves the clock ends by itself. */
	if (sleeps_move_clock && queue != worker_end) {
		journal_sleeps++;
		CHECK(journal_sleeps < 1000000U);
		if (deadline > ticks)
			ticks = deadline;
		asleep = in_journal_sleep;
		if (asleep != NULL)
			asleep();
		return 0;
	}
	CHECK(queue == worker_end);
	worker_end = NULL;
	if (during_join != NULL) {
		void (*run)(void);

		run = during_join;
		during_join = NULL;
		run();
	}
	thread_entry(thread_argument);
	return 0;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	void (*run)(void);

#ifdef HARNESS_THREADS
	{
		int error;

		(void)flags;
		(void)run;
		spin_unlock(lock);
		error = harness_wait(queue, observed, deadline);
		spin_lock(lock);
		return error;
	}
#endif
	(void)queue;
	(void)lock;
	(void)observed;
	(void)deadline;
	(void)flags;

	/* The scenario's own holder ends this wait, once. */
	run = during_wait;
	if (run != NULL) {
		during_wait = NULL;
		run();
		return 0;
	}
	CHECK(!"a wait with nobody to end it");
	return EIO;
}

#ifdef HARNESS_THREADS
/* A clock of the host's, in milliseconds. */
static uint64_t
harness_milliseconds(void)
{
	struct timespec now;

	/* The host's monotonic clock is its clock 1. */
	(void)clock_gettime((clockid_t)1, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Takes a word as a lock, giving the processor away while it is held. */
static void
harness_lock(
	volatile unsigned *word)
{
	while (__atomic_exchange_n(word, 1U, __ATOMIC_ACQUIRE) != 0U)
		sched_yield();
}

/* Lets a word go. */
static void
harness_unlock(
	volatile unsigned *word)
{
	__atomic_store_n(word, 0U, __ATOMIC_RELEASE);
}

/* Sleeps until a wake moves the queue's sequence, or the deadline passes. */
static int
harness_wait(
	struct wait_queue *queue,
	uint64_t observed,
	uint64_t deadline)
{
	while (__atomic_load_n(&queue->sequence, __ATOMIC_SEQ_CST) == observed) {
		if (deadline != 0 && harness_milliseconds() >= deadline)
			return ETIMEDOUT;
		(void)usleep(200U);
	}
	return 0;
}

/* What a spawned thread runs. */
struct harness_start {
	void (*entry)(void *);
	void *argument;
};

static void *
harness_begin(
	void *argument)
{
	struct harness_start start;

	start = *(struct harness_start *)argument;
	free(argument);
	start.entry(start.argument);
	return NULL;
}

/* Runs a kernel thread as one of the host's. */
static void
harness_spawn(
	void (*entry)(void *),
	void *argument)
{
	struct harness_start *start;
	unsigned long id;

	start = malloc(sizeof(*start));
	CHECK(start != NULL);
	start->entry = entry;
	start->argument = argument;
	CHECK(pthread_create(&id, NULL, harness_begin, start) == 0);
}
#endif

/* Writes back and drops everything the cache holds that nothing pins. */
static void
lock_squeeze(void)
{
	/* The writing back takes mutexes and memory of its own. */
	lock_inside = 1;
	(void)buf_sync(volume_disk);
	(void)buf_reclaim((size_t)1 << 30, 0);
	lock_inside = 0;
}

/* Counts a mutex taken against lock_at, and squeezes the cache once it was reached. */
static void
lock_event(void)
{
	/* The mutexes of the writing back of a squeeze are not counted. */
	if (lock_inside)
		return;

	/* The lock_at-th mutex begins the shortage. */
	if (lock_at == 0) {
		lock_at = -1;
		lock_gone = 1;
		evictions++;
	} else if (lock_at > 0) {
		lock_at--;
	}

	/* Takes the lines away again at each mutex of the shortage. */
	if (lock_gone)
		lock_squeeze();
}

/* Counts an allocation against the ones that work, and says whether it fails. */
static int
allocation_refused(void)
{
	/* The writing back of a squeeze gets what it needs; after it, nothing does. */
	if (lock_inside)
		return 0;
	if (lock_gone)
		return 1;

	/* The cache loses what nothing pins, and the disk cannot be read into it, or memory is gone. */
	if (evict_at == 0) {
		evict_at = -1;
		evictions++;
		(void)buf_reclaim((size_t)1 << 30, 0);
		if (evict_mem)
			malloc_after = 0;
		else
			read_nomem_after = 0;
	} else if (evict_at > 0) {
		evict_at--;
	}

	/* One allocation alone, a burst of them, two points, or every one after a count. */
	if (malloc_only > 0 && --malloc_only == 0) {
		if (malloc_burst > 1) {
			malloc_burst--;
			malloc_only = 1;
		} else if (malloc_second > 0) {
			malloc_only = malloc_second;
			malloc_second = -1;
		}
		malloc_refusals++;
		return 1;
	}
	if (malloc_after == 0) {
		if (evict_mem)
			(void)buf_reclaim((size_t)1 << 30, 0);
		malloc_refusals++;
		return 1;
	}
	if (malloc_after > 0)
		malloc_after--;
	return 0;
}

/* Memory, from the host. */
void *
kern_malloc(
	size_t size)
{
	if (heap_refuse || malloc_fail || allocation_refused())
		return NULL;
	return malloc(size);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	if (heap_refuse || malloc_fail || allocation_refused())
		return NULL;
	return calloc(count, size);
}

void
kern_free(
	void *memory)
{
	free(memory);
}

int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *paddr)
{
	(void)align;
	if (line_refuse || (pmem_too && allocation_refused()))
		return HAL_ERR_NOMEM;
	*paddr = (hal_physaddr_t)(uintptr_t)aligned_alloc(KERN_PAGE_SIZE, size);
	if (*paddr != 0) {
		(void)__atomic_add_fetch(&pmem_live_count, 1U, __ATOMIC_RELAXED);
		(void)__atomic_add_fetch(&pmem_alloc_calls, 1U, __ATOMIC_RELAXED);
		return HAL_OK;
	}
	return -1;
}

int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	(void)size;
	CHECK(pmem_live_count > 0U);
	(void)__atomic_sub_fetch(&pmem_live_count, 1U, __ATOMIC_RELAXED);
	free((void *)(uintptr_t)*paddr);
	return HAL_OK;
}

int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	(void)alignment;
	if (heap_refuse || (pmem_too && allocation_refused()))
		return ENOMEM;
	size = (size + KERN_PAGE_SIZE - 1U) & ~(size_t)(KERN_PAGE_SIZE - 1U);
	run->paddr = (kern_physaddr_t)(uintptr_t)aligned_alloc(KERN_PAGE_SIZE, size);
	run->size = size;
	if (run->paddr != 0) {
		(void)__atomic_add_fetch(&pmem_live_count, 1U, __ATOMIC_RELAXED);
		return 0;
	}
	return ENOMEM;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	CHECK(pmem_live_count > 0U);
	(void)__atomic_sub_fetch(&pmem_live_count, 1U, __ATOMIC_RELAXED);
	free((void *)(uintptr_t)run->paddr);
	run->paddr = 0;
	return 0;
}

/* The points a build with the debug checks passes; nothing watches them here. */
void
kern_test_checkpoint(
	enum kern_test_checkpoint_id id,
	void *object)
{
	(void)id;
	(void)object;
}

/* The kernel's stops, which no scenario expects. */
void
hal_fatal(
	const char *file,
	int line,
	const char *text)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, text);
	fflush(NULL);
	abort();
}

void
kern_fatal(
	const char *file,
	int line,
	const char *text)
{
	printf("FAIL: kern_fatal %s:%d: %s\n", file, line, text);
	fflush(NULL);
	abort();
	for (;;)
		;
}

void
kern_logf(
	const char *format,
	...)
{
	__builtin_va_list arguments;
	char said[512];

	__builtin_va_start(arguments, format);
	(void)vprintf(format, arguments);
	__builtin_va_end(arguments);

	/* Hands the line to a scenario that reads the log. */
	if (during_log != NULL) {
		__builtin_va_start(arguments, format);
		(void)vsnprintf(said, sizeof(said), format, arguments);
		__builtin_va_end(arguments);
		during_log(said);
	}

	/* Counts the lines about a volume left writing through. */
	if (strstr(format, "writing through") != NULL)
		writing_through_said++;

	/* Counts the lines about a want of memory. */
	if (strstr(format, "for want of memory") != NULL) {
		char line[256];

		__builtin_va_start(arguments, format);
		(void)vsnprintf(line, sizeof(line), format, arguments);
		__builtin_va_end(arguments);
		if (strstr(line, "a j3 transaction could not be committed") != NULL)
			payload_short_said++;
		if (strstr(line, "a j3 commit did not complete") != NULL)
			seal_short_said++;
		if (strstr(line, "a j3 home block could not be written") != NULL)
			home_short_said++;
	}
	if (strstr(format, "commits have waited") != NULL)
		short_said++;
	if (strstr(format, "went through again after memory ran short") != NULL) {
		short_over_said++;
		if (when_through != NULL)
			when_through();
	}

	if (strstr(format, "it is left for the next mount") != NULL)
		given_up_said++;

	/* Keeps the last line of a shutdown that asks for the power to stay on. */
	if (strstr(format, "do not turn") != NULL) {
		__builtin_va_start(arguments, format);
		(void)vsnprintf(shutdown_said, sizeof(shutdown_said), format, arguments);
		__builtin_va_end(arguments);
	}

	/* Keeps the last line of a disk that could not be flushed. */
	if (strstr(format, "could not be flushed") != NULL) {
		flush_said_shown = screen_reveals;
		__builtin_va_start(arguments, format);
		(void)vsnprintf(flush_said, sizeof(flush_said), format, arguments);
		__builtin_va_end(arguments);
	}

	/* Keeps the last line of a removed medium, and counts them. */
	if (strstr(format, "blocks of its cache lost") != NULL) {
		lost_lines_said++;
		lost_said_shown = screen_reveals;
		__builtin_va_start(arguments, format);
		(void)vsnprintf(lost_said, sizeof(lost_said), format, arguments);
		__builtin_va_end(arguments);
	}

	/* Counts the lines about a stop, and reads the error of the read-only one. */
	if (strstr(format, "after the volume stopped") != NULL)
		stopped_syncs_said++;
	if (strstr(format, "a sync of the read-only volume") != NULL) {
		readonly_syncs_said++;
		__builtin_va_start(arguments, format);
		(void)__builtin_va_arg(arguments, const char *);
		readonly_error_said = __builtin_va_arg(arguments, int);
		__builtin_va_end(arguments);
	}
	if (strstr(format, "the volume refuses writes until") == NULL)
		return;
	stops_said++;
	__builtin_va_start(arguments, format);
	(void)__builtin_va_arg(arguments, const char *);
	stop_reason_said = __builtin_va_arg(arguments, const char *);
	__builtin_va_end(arguments);

	/* Runs the sync a scenario wants while the stop is being said, once. */
	if (!sync_in_log)
		return;
	sync_in_log = 0;
	ANSWER(mount_sync_all(), EIO);
}

int
fs_getcwd(
	const struct cwdinfo *context,
	char *buffer,
	size_t size)
{
	(void)context;
	(void)size;
	kern_strcpy(buffer, "/");
	return 0;
}

/* The time of day a scenario has reached, in seconds. */
static __attribute__((unused)) time_t harness_seconds = 1700000000;

void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	*seconds = harness_seconds;
	*nanoseconds = 0;
}

/* Admits a write that is not marked as the file system's, unless the volume is claimed and no guard of the file system overlaps it. */
int
backing_mutation_begin_disk(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	unsigned index;

	/* The owner of the claim, and a volume with no claim, are not refused. */
	(void)disk;
	(void)guard;
	if (!volume_claimed || claim != NULL)
		return 0;

	/* A write inside the file system's own takes its guard over. */
	for (index = 0; index < claim_mark_count; index++) {
		if (claim_marks[index].start < block + count && block < claim_marks[index].end)
			return 0;
	}

	/* Anything else is refused all over the volume. */
	return EBUSY;
}

/* Admits a write of the file system's, away from the claimed blocks. */
int
backing_mutation_begin_disk_filesystem(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	struct backing_mutation_guard *guard)
{
	/* The claimed blocks are their owner's to write. */
	if (claim_covers(disk, block, count))
		return EBUSY;

	/* Notes the range until the guard ends. */
	CLAIM_MARKS_LOCK();
	CHECK(claim_mark_count < TEST_CLAIM_MARKS);
	claim_marks[claim_mark_count].guard = guard;
	claim_marks[claim_mark_count].start = block;
	claim_marks[claim_mark_count].end = block + count;
	claim_mark_count++;
	CLAIM_MARKS_UNLOCK();

	/* Succeeded: the write is admitted. */
	return 0;
}

/* Ends a guard; only the file system's are noted. */
void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	unsigned index;

	/* Takes the guard's range out, the last one filling its place. */
	CLAIM_MARKS_LOCK();
	for (index = 0; index < claim_mark_count; index++) {
		if (claim_marks[index].guard != guard)
			continue;
		claim_mark_count--;
		claim_marks[index] = claim_marks[claim_mark_count];
		break;
	}
	CLAIM_MARKS_UNLOCK();
}

/* The small services of the kernel, which do nothing here. */
const struct file_ops fifo_file_ops;
int backing_mutation_begin_inode(struct inode *inode, struct backing_mutation_guard *guard) { (void)inode; (void)guard; return 0; }
int backing_claim_check_mount(struct disk *disk, unsigned flags) { (void)disk; (void)flags; return 0; }
int backing_claim_find_extent_owner(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *self, const struct backing_claim **owner) { void (*run)(void); (void)self; run = during_claim; during_claim = NULL; if (run != NULL) run(); *owner = claim_covers(disk, block, count) ? (const struct backing_claim *)&claimed_block : NULL; if (*owner != NULL && claim_answers != 0 && --claim_answers == 0) claimed_block = UINT64_MAX; return 0; }
int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional) { (void)kind; (void)bytes; (void)optional; return 0; }
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_cancel(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void
cache_memory_release(
	enum cache_memory_kind kind,
	size_t bytes)
{
	void (*run)(void);

	/* Runs what a scenario wants to happen while a line is being freed, once. */
	(void)bytes;
	run = during_release;
	if (run != NULL && kind == CACHE_MEMORY_BUF_DATA) {
		during_release = NULL;
		run();
	}
}
void *kern_boot_handoff(const char *name) { (void)name; return NULL; }
int kern_boot_parameters_token_present(const char *text, const char *token) { (void)text; (void)token; return 0; }
bool kern_rtc_read_counter(uint64_t *counter, uint64_t *frequency) { (void)counter; (void)frequency; return false; }
char *kern_path_buffer_get(void) { return path_buffer; }
void kern_path_buffer_put(char *buffer) { (void)buffer; }
void *kern_pmem_to_kernel(kern_physaddr_t paddr) { return (void *)(uintptr_t)paddr; }
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { return (void *)(uintptr_t)paddr; }
size_t hal_pmem_get_total_size(void) { return (size_t)256U * 1024U * 1024U; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) { }
#ifdef HARNESS_THREADS
uint64_t clock_ticks(void) { return harness_milliseconds(); }
uint64_t sched_ticks(void) { return harness_milliseconds(); }
#else
uint64_t clock_ticks(void) { return ++ticks; }
uint64_t sched_ticks(void) { hold_ticks++; return ++ticks; }
#endif
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t count) { return count; }
uint64_t kern_ticks_to_us(uint64_t count) { return count * 1000U; }
uint64_t kern_ticks_to_ns(uint64_t count) { return count * 1000000U; }
/* Whether the current thread is taken as killed. */
enum signal_fatal signal_fatal_pending(const struct thread *thread) { (void)thread; return fatal_pending ? SIGNAL_FATAL_KILL : SIGNAL_FATAL_NONE; }

/* Sleeps by moving the clock; the sleep that ends a pass of the flusher leaves it. */
void
sched_sleep(
	uint64_t deadline)
{
#ifdef HARNESS_THREADS
	while (harness_milliseconds() < deadline)
		(void)usleep(1000U);
	return;
#endif
	ticks = deadline;
	if (during_sleep != NULL)
		during_sleep();
	if (flusher_sleeps != 0 && --flusher_sleeps == 0)
		__builtin_longjmp(flusher_leave, 1);
}

/*
 * Runs one pass of the flusher, which the harness never runs beside itself.
 * The first call makes it: nothing that starts it may have run before.
 */
static __attribute__((unused)) void
flusher_pass(void)
{
	if (flusher_entry == NULL) {
		CHECK(buf_flusher_start() == 0);
		flusher_entry = thread_entry;
	}

	/* The pass runs between its first sleep and its second. */
	flusher_sleeps = 2;
	if (__builtin_setjmp(flusher_leave) == 0)
		flusher_entry(NULL);
}
/* Runs the journal's worker, the last thread made, until it waits for more to do. */
static __attribute__((unused)) void
worker_pass(void)
{
	CHECK(thread_entry != NULL);
	worker_passing = 1;
	if (__builtin_setjmp(worker_leave) == 0)
		thread_entry(thread_argument);
	CHECK(!worker_passing);
}

#ifdef HARNESS_THREADS
struct thread *thread_current(void) { return &harness_thread; }
#else
struct thread *thread_current(void) { return running; }
#endif
void thread_start(struct thread *thread) { (void)thread; }
#ifndef HARNESS_OWN_TRYLOCK
/* Takes a mutex that no one holds. */
int
mutex_trylock(
	struct mutex *mutex)
{
#ifdef HARNESS_THREADS
	if (__atomic_exchange_n(&mutex->locked, 1U, __ATOMIC_ACQUIRE) != 0U)
		return 0;
	mutex->owner = &harness_thread;
#else
	if (mutex->owner != NULL)
		return 0;
	mutex_lock(mutex);
#endif
	return 1;
}
#endif
void kern_thread_start_detached(struct thread *thread) { (void)thread; CHECK(!"a thread was started"); }
#ifdef HARNESS_THREADS
void kern_thread_sleep_until(uint64_t deadline) { sched_sleep(deadline); }
#else
void kern_thread_sleep_until(uint64_t deadline) { (void)deadline; CHECK(!"a thread slept"); }
#endif
void kern_text_reveal(void) { screen_reveals++; }
#ifdef HARNESS_THREADS
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)rank; (void)name; __atomic_store_n(&lock->held.value, 0U, __ATOMIC_RELEASE); }
void spin_lock(struct spinlock *lock) { harness_lock(&lock->held.value); }
void spin_unlock(struct spinlock *lock) { harness_unlock(&lock->held.value); }
unsigned long spin_lock_irqsave(struct spinlock *lock) { spin_lock(lock); return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)enabled; spin_unlock(lock); }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)rank; (void)name; mutex->locked = 0; mutex->owner = NULL; if (kern_strcmp(name, "ufs batched journal") == 0) journal_lock_made = mutex; return 0; }
int mutex_owned(struct mutex *mutex) { return mutex->owner == &harness_thread; }
void mutex_set_fair(struct mutex *mutex) { (void)mutex; }
void mutex_lock(struct mutex *mutex) { harness_lock(&mutex->locked); mutex->owner = &harness_thread; }
void mutex_unlock(struct mutex *mutex) { mutex->owner = NULL; harness_unlock(&mutex->locked); }
uint64_t waitq_sequence(const struct wait_queue *queue) { return __atomic_load_n(&queue->sequence, __ATOMIC_SEQ_CST); }
void waitq_wake_all(struct wait_queue *queue) { (void)__atomic_add_fetch(&queue->sequence, 1U, __ATOMIC_SEQ_CST); }
#else
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; hold_ticks = 0; return 0; }
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;

	/* Keeps the longest hold, and lets a scenario act once after one that long. */
	if (hold_ticks > hold_ticks_most)
		hold_ticks_most = hold_ticks;
	if (hold_hook != NULL && hold_ticks >= hold_hook_ticks) {
		void (*hook)(void);

		hook = hold_hook;
		hold_hook = NULL;
		hook();
	}
	hold_ticks = 0;
}
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)rank; if (kern_strcmp(name, "ufs batched journal") == 0) journal_lock_made = mutex; return 0; }
int mutex_owned(struct mutex *mutex) { return mutex->owner != NULL && mutex->owner == thread_current(); }
void mutex_set_fair(struct mutex *mutex) { (void)mutex; }
void mutex_lock(struct mutex *mutex) { lock_event(); mutex->owner = thread_current(); if (mutex == journal_lock_made) journal_lock_takes++; if (mutex == tracked_lock) tracked_depth++; }
void
mutex_unlock(
	struct mutex *mutex)
{
	/* The lock is no thread's from here on. */
	mutex->owner = NULL;

	/* One hold of the tracked lock has ended. */
	if (mutex == tracked_lock)
		tracked_depth--;

	/*
	 * The journal's lock let go after the watched lock was is where the
	 * operation that held it has ended.
	 */
	if (mutex == watched_lock) {
		watched_armed = 1;
		return;
	}
	if (mutex != journal_lock_made || !watched_armed || after_operation == NULL)
		return;
	watched_armed = 0;
	after_operation();
}
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
#endif
int posix_acl_load(struct inode *inode, const char *name, struct posix_acl *acl) { (void)inode; (void)name; (void)acl; return ENODATA; }
int posix_acl_store(struct inode *inode, const char *name, const struct posix_acl *acl) { (void)inode; (void)name; (void)acl; return 0; }
void record_lock_inode_destroy(struct inode *inode) { (void)inode; }
int vm_metadata_owned(void) { return 0; }
int
vm_object_write_inode_range(
	struct inode *inode,
	off_t offset,
	size_t size,
	int try_lock)
{
	(void)offset;
	(void)size;

	/* A scenario answers for the pages; else they are written already. */
	if (write_range_hook != NULL)
		return write_range_hook(inode, try_lock);
	return 0;
}
int vm_phys_take(size_t pages, enum vm_phys_floor floor) { (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }
void vm_phys_cancel(size_t pages) { (void)pages; }
void vm_phys_freed(size_t pages) { (void)pages; }
int vm_reclaim_current_is_pageout(void) { return 0; }
/* A wait for the page-out worker; a scenario may watch each one. */
static void (*in_reclaim_wait)(void);

void
vm_reclaim_wait_free(void)
{
	if (in_reclaim_wait != NULL)
		in_reclaim_wait();
}
/* Whether the journal at a volume's end writes its groups home later. */
static int deferred_groups;
int writeback_mount_active(struct mount *mountp) { (void)mountp; return deferred_groups; }

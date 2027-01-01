/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's shutdown preparation on the host over volumes whose
 * writes fail, and checks how long the shutdown spends on them.
 *
 * The kernel sources src/kern/shutdown.c, src/kern/vfs/mount.c,
 * src/kern/vfs/shutdown-limit.c, src/kern/block/writeback.c and
 * src/kern/block/io.c are built as they are and linked with this file, and
 * disk_media_status() is cut out of src/kern/block/disk.c.  The disks, the
 * file system, the clock and the threads are stubs.  A failing write takes
 * the time a scenario gives it, and reports it to the limit as the disk
 * layer does.  init is played by one try after another, 5 seconds apart for
 * the first 12 and a minute apart after that.
 *
 * The page write-back is one of two.  Without GIVE_UP_REAL_OBJECTS it is a
 * pass of this file, which asks between two pages what the kernel's pass
 * asks.  With it, src/kern/vm/object-sync.c is linked as it is: each page is
 * the one page of its own file, over the stubs of the rest of the VM.
 *
 * The limit a preparation is given is changed by wrapping
 * shutdown_limit_begin() at the link.
 *
 * Each scenario is one run of the program, since a finished preparation
 * cannot be started again.  Without an argument the names are listed.
 *
 *   healthy             every volume is written by the first preparation
 *   slow-failure        40 files that fail after 30 s, behind the writer
 *   slow-failure-plain  the same without the writer
 *   others-written      a failing volume keeps no other one from the disk
 *   quick-failure       writes that fail at once
 *   quick-flush         a flush that fails at once
 *   progress            one page more is written at every try
 *   other-slow          another volume's ordinary writes take 6 minutes
 *   parallel            8 requests that fail together count once
 *   parallel-success    7 requests that succeed beside a failing one are not failure
 *   no-stop             a file system that cannot be stopped
 *   no-stop-slow        the same with 40 files that fail after 30 s
 *   late-reads          reads that fail while a stopped volume's pages go
 *   other-thread        another thread's failing request
 *   long-gaps           10 minutes between the tries
 *   pass-cut            the writer is in a pass when the shutdown comes
 *   revoked-late        a request takes 163 s, then the disk is gone
 *   slow-recovery       every request takes 163 s, longer than the limit: given
 *                       up although the disk comes back, after a rest and
 *                       two more requests where files are left to try
 *   slow-recovery-flush the same with the flush
 *   unmount-stuck       an unmount that never ends
 *   unmount-stopped     the unmount of a stopped volume does not sync it under the policy
 *   unmount-in-sync     an unmount that writes its volume when the shutdown comes
 *   readers-stuck       the speculative readers cannot be stopped
 *   sync-only           sync(2) gives nothing up
 *   short-revoked-late  revoked-late with a limit of 60 s
 *   short-slow-recovery slow-recovery with a limit of 60 s: given up the same,
 *                       although the disk comes back
 *   short-recovered     a long request that ends in success, limit 60 s
 *   short-recovered-clean  the same with nothing to write
 *   lines-in-turn       a count of lines that goes down and up again is no progress
 *   lines-after-pages   the lines are counted anew once fewer pages are left
 *   dead-times-one-6    one file that times out for ever is given up: 6 s a failure
 *                       (also -30 and -90, and dead-times-40-* with 40 files)
 *   short-after-long    a long limit leaves nothing to a short one
 *   short-after-long-stuck  and nothing to one that writes nothing at all
 *   recovered-kept      recovered flushes do not give up a volume where nothing failed since
 *   writing-again-kept  a volume that writes again is not given up for old waiting
 *   finish-again        ending the writeback once more does no harm
 *   unflushed-lines     a disk whose lines are not all written is flushed
 *   nomem-keeps-eio     an error that passes does not hide a failure nobody was
 *                       told of
 *   nomem-keeps-eio-backend  the same where the file system's barrier alone ran
 *   healthy-first       a healthy volume waits for one file of each failing one
 *   known-last          volumes with a failure on record are written after the others
 *   rest-next-time      the files behind the first failed one wait for the next try
 *   retried-kept        requests that pass when written again in the same sync
 *                       are not charged
 *   retried-beside-broken  the same beside one file that fails
 *   passing-then-broken a passing error on the first file hides no broken one
 *   passing-kept        a passing error gives nothing up
 *   private-writer      a private volume that no bind shows is written
 *   private-sync        a sync writes it as well, and tells its failures once
 *   given-up-skipped    a volume given up is left alone by later tries
 *   stopped-barrier-slow  no barrier of a stopped volume's file is waited for
 *   failing-in-turn     two volumes that fail in turn still end the shutdown
 *   late-single-failure a long gap before one more failure gives nothing up
 *   told-once           one volume given up, one healthy: one line in the log
 *   stop-waits          what the stop of one volume waits for is not the next one's
 *   notice-quick        a preparation of 4 s says nothing
 *   notice-long         one of 40 s says so at 5, 15, 25 and 35 s, the screen taken back once
 *   notice-early-wake   a sleep that ends early says nothing before its time
 *   notice-names        the line names the volume being written, and none between them
 *   notice-late-end     one that ends while the screen is taken back says nothing
 *   notice-flush        a disk flush of 40 s is said, with no volume named
 *   notice-retry        the thread of an earlier try ends without a word
 *   notice-no-thread    without a thread the preparation goes on as before
 *   notice-written      what was written is said, and how long nothing was
 *   notice-next-try     the next try goes on with the seconds and the bytes
 *   notice-two-tries    after each try, what it wrote and what is left now
 *   each-once-slow      40 files each fail once after 6 s: all are written
 *   each-once           the same after 2 s
 *   each-once-few       10 such files of 6 s
 *   long-single         one request of 120 s: the volume rests for the files left, or is
 *                       given up where the walk cannot tell that any is left
 *   fail-twice          40 files each fail twice after 1 s: all are written
 *   fail-twice-slow     the same after 2 s: nothing is written within the limit
 *   dead-many           400 files that never take their data are given up at 65 s
 *   advanced-then-broken  the first file fails once, the 399 behind it for ever
 *   flush-after-progress  a flush longer than the limit, in a try that wrote on
 *
 * The scenarios below run over the kernel's write-back alone.  Their files are
 * named by a pattern from the oldest: '.' healthy, '1' and '2' fail that many
 * writes, 'x' fails for ever.  After each, what the medium holds of each file
 * is checked against what was stored.
 *
 *   one-broken            a broken file first: it alone is lost (also -timeout and -slow)
 *   one-broken-last       a broken file last, the others failing once (also -last-few)
 *   twice-then-once       a file that fails twice before 39 that fail once
 *   two-broken-late       two broken files the first retries meet
 *   mapped-files          two files left mapped take no retry
 *   mapped-behind-broken  a file dirty only through its mapping, behind a broken one
 *   notice-recount        the lines say the files counted again when a volume is judged
 *   notice-rest-ends      a next try that does not come is said for 2 minutes at most
 *   many-pages            files of 32 pages apart, all broken
 *   broken-run            a run of 20 broken files before 20 healthy ones
 *   first-try-long        a long failure after the first try wrote on (also -once)
 *   first-try-long-last   the last file fails late after the first try wrote on
 *   first-request-dead    the first request takes longer than the limit
 *   first-late-once       the first request times out once after 90 s: nothing is lost
 *   first-late-broken     the first file times out after 90 s every time: it alone is lost
 *   dies-midway           the disk stops taking writes after 20
 *   two-walks             two walks in one preparation each take every file
 *   new-while-writing     a file appears, one is dirtied again and one goes while the walk writes
 *   one-broken-anywhere N the broken file at each place, the others failing once
 *   random-orders N       orders made from a number: every one ends, and what is lost is summed
 *   lines-adversary N     pages and lines that change at random at every try, over the test's own pass
 *
 * The lines on the screen, over either write-back; some with the threads that
 * say them run live, each at the times it sleeps to:
 *
 *   notice-first          the files left and the bytes written of 40 healthy files
 *   notice-clock          a clock set back before the first try
 *   notice-tries          the files left after each try are that try's
 *   quiet-request         one request of 5 minutes (live, as the next ones)
 *   quiet-gaps            many tries with minutes between some
 *   quiet-lines           only the buffer cache's lines left
 *   quiet-disks           the last write of the disks takes 5 minutes
 *   quiet-one-thread      no thread can be made from the second try on
 *   quiet-no-thread       only the thread kept from boot
 *   quiet-spare-then-made the thread kept from boot, then one made, then none
 *   spare-unused          the thread kept from boot is left alone
 *
 * Build and run it with tests/shutdown-give-up-host-test.sh.
 */

#include <hal/hal.h>
#include <kern/atomic.h>
#include <kern/buf.h>
#include <kern/cache-memory.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/io-error.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/loop.h>
#include <kern/mount.h>
#include <kern/namecache.h>
#include <kern/namei.h>
#include <kern/page.h>
#include <kern/path-buffer.h>
#include <kern/readahead.h>
#include <kern/sched.h>
#include <kern/shutdown-limit.h>
#include <kern/system-device.h>
#include <kern/thread.h>
#include <kern/vfs.h>
#include <kern/vm-object.h>
#include <kern/vm-phys.h>
#include <kern/writeback.h>
#include <uapi/errno.h>
#include <uapi/unmount.h>
#ifdef GIVE_UP_REAL_OBJECTS
#include "object-internal.h"
#endif
#include <stdio.h>

void abort(void);
void _Exit(int);
char *strstr(const char *, const char *);
void *malloc(size_t);
void *calloc(size_t, size_t);
void free(void *);
unsigned long strtoul(const char *, char **, int);
int snprintf(char *, size_t, const char *, ...);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_mutex_lock(void *);
int pthread_mutex_unlock(void *);
int pthread_cond_wait(void *, void *);
int pthread_cond_broadcast(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* What the limit and the VM keep of a mount. */
#define GAVE_UP(disk)	(shutdown_limit_gave_up(roots[disk].i_mount))
#define FAILING(disk)	(roots[disk].i_mount->m_shutdown.failing)
#define DROPPED(disk)	(atomic_u64_load_acquire(&roots[disk].i_mount->m_pages_dropped))

/* The most pages a file of a scenario holds. */
#define FILE_PAGES	32U

/* More tries than any scenario needs. */
#define TRIES		3000U

/* The most dirty pages a volume holds, one to a file. */
#define PAGES		400U

/* The most writer threads the writeback makes. */
#define WRITERS		8U

/*
 * What a scenario gives over the test's own pass, which takes the files from
 * the oldest, and over the kernel's walk, which has an order of its own.
 */
#ifdef GIVE_UP_REAL_OBJECTS
#define BY_WALK(own, kernel)	(kernel)
#else
#define BY_WALK(own, kernel)	(own)
#endif

enum test_disk { TEST_ROOT, TEST_ONE, TEST_TWO, TEST_PART1, TEST_PART2, TEST_DISKS };

/* One dirty page of a volume, which the file of its own holds. */
struct page_state {
	int dirty;
	int bad;
	int once;		/* how many writes the bad page fails before it takes one, 0 for ever */
	int retried;		/* a write fails and passes when written again */
	unsigned passing;	/* how many writes still fail for want of memory */
	unsigned failures;
	struct writeback_budget *budget;
};

/* What a volume does, and what was done to it. */
struct volume {
	struct page_state page[PAGES];
	int page_error;		/* what a bad page's write answers */
	uint64_t page_ms;	/* and how long it takes */
	uint64_t good_ms;	/* how long a good page's write takes */
	unsigned good_limit;	/* how many good pages one pass writes, 0 for all */
	uint64_t stopped_ms;	/* how long a read fails for each page dropped after the stop */
	uint64_t foreign_ms;	/* how long another thread's failing request takes after it */
	unsigned parallel;	/* how many bad pages are written at the same time */
	unsigned alongside;	/* requests that succeed, a second apart, before a bad page's ends */
	unsigned lines;		/* the dirty lines the buffer cache says the disk has */
	int flush_error;
	uint64_t flush_ms;
	int flush_recovers;	/* the failed flush is made good within the same sync */
	int revoke;		/* the medium goes with the first failure */
	int lines_error;	/* what writing the disk's dirty lines back answers */
	int sync_error;		/* what the file system's sync answers before its flush */
	void (*meanwhile)(void);	/* what happens while the volume is flushed, once */
	int stopped;
	unsigned stops;
	unsigned tried;
	unsigned syncs;
	uint64_t barrier_ms;	/* how long a file's barrier takes on a stopped volume */
	unsigned barriers;	/* and how many of those there were */
	uint64_t written_at;	/* when the first page reached the medium */
	uint64_t stop_ms;	/* how long a request fails while the volume is stopped */
};

#ifdef GIVE_UP_REAL_OBJECTS
/* What a page of a file holds: which page it is and how often it was changed. */
struct content {
	unsigned disk;
	unsigned file;
	unsigned page;
	unsigned version;
};

/* A file as the VM object holds it: one page, or pages every other one apart. */
struct file_page {
	struct vm_object object;
	struct vm_object_page page[FILE_PAGES];
	unsigned char resident[FILE_PAGES];
	unsigned pages;
	struct inode inode;
	struct file file;
};

/* The first inode number of the files. */
#define FIRST_INO	100U

/* The globals of the VM that are not linked. */
struct vm_object *shared_objects;
struct vm_object *object_hash[VM_OBJECT_HASH_BUCKETS];
uint64_t object_registry_generation;
atomic_uint_t object_pages;

static struct file_page files[TEST_DISKS][PAGES];
static struct file_ops file_operations;

/* What the medium took of each page; a page never written holds nothing. */
static struct content medium[TEST_DISKS][PAGES][FILE_PAGES];

/* The files written, in the order they were, and what a write of one does first. */
static unsigned written_order[4096];
static unsigned written_count;
static void (*page_meanwhile)(unsigned index);

/* Whether the oldest file stored is published with nothing to write. */
static int clean_first;

/* One past the file published dirty only through a writable mapping (0: none). */
static unsigned mapped_only;

/* The page whose store the first revoke of its mapping finds. */
static struct vm_object_page *unseen_store;

/* How many pages each file stored holds, and how many of the oldest are left mapped. */
static unsigned pages_each = 1;
static unsigned mapped_files;

/* A file whose object is on the heap, so that its last reference frees it. */
static struct file_page *doomed_file;
#endif

/* The number a numbered scenario was given. */
static unsigned long argument_number;
static unsigned long random_state;

static struct disk disks[TEST_DISKS];
static struct inode roots[TEST_DISKS];
static struct volume volumes[TEST_DISKS];
static unsigned flushed[TEST_DISKS];
static unsigned open_files;
static int with_writer;
static int without_stop;
static int watch_control;
static struct mutex *control_held;
static unsigned gone_logged;
static unsigned told;
static unsigned unflushed_logged;
static int boundary_error;
static uint64_t now_ms = 1000;
static uint64_t first_prepare_ms;

/* The time the preparations of shut_down() took, without the waits between them. */
static uint64_t preparing_ms;
static char path_buffer[KERN_PATH_BUFFER_BYTES];

/* The threads: the test's own prepares, a writer's runs only while the other waits. */
static struct thread preparer;
static struct thread writers[WRITERS];
static unsigned writer_count;
static __thread struct thread *self = &preparer;
static void (*writer_entry)(void *);
static void *writer_argument;
static long gate[16], turned[16];
static int turn;
static int writer_runs;
static int hand_over_at;
static unsigned pass_tried;

/* The limit the preparations of a scenario are given instead of the usual one, 0 for that one. */
static uint64_t limit_ms;

/*
 * The threads that say a preparation lasts, which the test runs itself: how
 * they were made, and why the next is refused.
 */
static struct thread notice_thread;
static void (*notice_entry)(void *);
static void *notice_argument;
static unsigned notice_made;
static unsigned notice_detached;
static int notice_error;
static int limit_beginning;

/*
 * The preparations begun, and those that get no thread for their lines, a bit
 * each from the first; the last bit stands for the later ones too.
 */
static unsigned preparations;
static unsigned refused;

/* The thread made at boot, and how often it was started. */
static struct thread spare_thread;
static void (*spare_entry)(void *);
static void *spare_argument;
static int spare_making;
static unsigned spare_started;

/*
 * Where a scenario asks, the threads for the lines run live: each runs only
 * while the preparing thread waits for it, when the clock reaches the time it
 * sleeps to.  Turn 2 and up belong to them.
 */
#define LIVE_NOTICES	64U
struct live_notice {
	void (*entry)(void *);
	void *argument;
	struct thread thread;
	uint64_t wake;
	int ended;
};
static struct live_notice live[LIVE_NOTICES];
static unsigned live_count;
static int live_notices;
static __thread int self_turn;

/* Moves the clock back as the screen is taken back. */
static int clock_back;

/* What the screen was told and when, and how often it was taken back. */
#define NOTICE_LINES	4096U
static char notice_line[NOTICE_LINES][400];
static uint64_t notice_at[NOTICE_LINES];
static unsigned notice_lines;
static unsigned reveals;
static unsigned lines_before_reveal;

/*
 * How a sleeping notice goes on: how often a sleep ends at once, the most one
 * lasts (0 for all of it), the times at which the preparing thread ends a
 * volume, begins the next and ends the preparation, and whether it ends it
 * while the screen is taken back or tries again in the first sleep.
 */
static unsigned sleeps;
static unsigned spurious;
static uint64_t sleep_step;
static uint64_t settle_at;
static uint64_t volume_at;
static uint64_t prepare_ends_at;
static int end_in_reveal;
static int retry_in_sleep;
/* Whether the disk takes a page a second into each sleep. */
static int writes_in_sleep;

/* How long the first disk flush lasts, with its notice running; 0 for no time. */
static uint64_t flush_ms;

void __real_shutdown_limit_begin(uint64_t limit);
void __wrap_shutdown_limit_begin(uint64_t limit);
int disk_media_status(const struct disk *disk);

static void setup(void);
static void add(enum test_disk disk, const char *name, int writer_wanted);
static void store(enum test_disk disk, unsigned count, unsigned bad);
#ifdef GIVE_UP_REAL_OBJECTS
static void publish(enum test_disk disk, unsigned index, struct writeback_budget *budget);
#endif
static void heal(enum test_disk disk);
static void redirty(enum test_disk disk, unsigned index);
static unsigned dirty(enum test_disk disk);
static unsigned shut_down(uint64_t slept);
static void two_broken_before_healthy(void);
static unsigned number_of(const struct mount *mountp);
static int page_write(struct mount *mountp, unsigned index);
static void shut_down_meanwhile(void);
static int volume_mount(struct mount *mountp);
static int volume_sync(struct mount *mountp);
static void volume_stop(struct mount *mountp, const char *reason, int error);
static int volume_stopped(struct mount *mountp);
static int volume_writeback(struct file *file, off_t offset, size_t length);
static int volume_wants_writer(struct mount *mountp);
static void hand_to(int who);
static void pass_ms(uint64_t ms);
#ifdef GIVE_UP_REAL_OBJECTS
static int test_file_fsync(struct file *file);
static struct file_page *file_of_page(const struct vm_object *object);
#else
static void clean(struct mount *mountp, struct page_state *page, int lost);
static int pass(struct mount *mountp, int barrier);
#endif

static const struct filesystem_type volume_type = {
	.fs_name = "volume", .mount = volume_mount, .sync = volume_sync, .stop = volume_stop,
	.stopped = volume_stopped, .writeback_range = volume_writeback, .writeback_default = volume_wants_writer
};

static const struct filesystem_type plain_type = {
	.fs_name = "plain", .mount = volume_mount, .sync = volume_sync,
	.writeback_range = volume_writeback, .writeback_default = volume_wants_writer
};

/* Healthy volumes, with and without the writer, are written by the first preparation alone. */
static void
healthy(void)
{
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_ROOT, 5, 0);
	store(TEST_ONE, 5, 0);
	store(TEST_TWO, 5, 0);

	CHECK(shut_down(0) == 1);

	CHECK(dirty(TEST_ROOT) + dirty(TEST_ONE) + dirty(TEST_TWO) == 0);
	CHECK(volumes[TEST_ROOT].syncs && volumes[TEST_ONE].syncs && volumes[TEST_TWO].syncs);
	CHECK(flushed[TEST_ROOT] == 1 && flushed[TEST_ONE] == 1 && flushed[TEST_TWO] == 1);
}

/* 40 files that each fail after 30 seconds, behind the writer. */
static void
slow_failure(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;

	/* The first preparation ends at the first file, the second tries them all, or rests once. */
	CHECK(shut_down(0) == BY_WALK(2, 3));

	/* Given up within the limit, with every page dropped and counted. */
	CHECK(now_ms - first_prepare_ms <= BY_WALK(90000, 130000));
	CHECK(volumes[TEST_ONE].stops == 1 && told == 1 && dirty(TEST_ONE) == 0);
	CHECK(DROPPED(TEST_ONE) == 40);
}

/* The same without the writer. */
static void
slow_failure_plain(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;

	CHECK(shut_down(0) == BY_WALK(2, 3));

	CHECK(now_ms - first_prepare_ms <= BY_WALK(90000, 130000));
	CHECK(volumes[TEST_ONE].stops == 1 && told == 1);
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 40);
}

/* A volume that fails behind the writer keeps no other one from being written. */
static void
others_written(void)
{
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	add(TEST_PART1, "part", 1);
	store(TEST_ONE, 1, 1);
	store(TEST_TWO, 5, 0);
	store(TEST_ROOT, 5, 0);
	store(TEST_PART1, 5, 0);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);

	CHECK(dirty(TEST_ROOT) == 0);
	CHECK(dirty(TEST_TWO) == 0);
	CHECK(dirty(TEST_PART1) == 0);
	CHECK(volumes[TEST_TWO].syncs != 0);
}

/* Failures that come back at once: only the time between the tries counts. */
static void
quick_failure(void)
{
	unsigned tries;

	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 3, 3);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	/* 12 gaps of 5 s make the 60 s. */
	tries = shut_down(0);

	CHECK(tries == 13);
	CHECK(volumes[TEST_ONE].stops == 1 && told == 1);
}

/* The pages are written, and the flush alone fails at once. */
static void
quick_flush(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 3, 0);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;

	CHECK(shut_down(0) == 13);

	CHECK(dirty(TEST_ONE) == 0);
}

/* One page more is written at every try. */
static void
progress(void)
{
	unsigned tries;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 41, 1);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].good_limit = 1;

	tries = shut_down(0);

	/* The first try ends at the bad page, 40 more write the 40 others, and 6 gaps of 10 s end it. */
	CHECK(tries == 47);
	CHECK(volumes[TEST_ONE].stops == 1);
}

/* Another volume's ordinary writes take 6 minutes while this one fails twice. */
static void
other_slow(void)
{
	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 1, 1);
	store(TEST_TWO, 200, 0);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_TWO].good_ms = 1800;
	volumes[TEST_TWO].good_limit = 100;

	CHECK(system_shutdown_prepare() == EIO);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == EIO);

	/* The other volume's time is not the failing one's. */
	CHECK(now_ms - first_prepare_ms >= 360000);
	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0);

	heal(TEST_ONE);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(told == 0 && dirty(TEST_ONE) == 0);
}

/* 8 requests that fail together after 30 seconds count 30 seconds. */
static void
parallel(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 8, 8);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;
	volumes[TEST_ONE].parallel = 8;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);

	CHECK(FAILING(TEST_ONE) == 30000);
}

/* Requests submitted with a failing one succeed first: only the time after them is the failure's. */
static void
parallel_success(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 1, 1);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 100;
	volumes[TEST_ONE].alongside = 7;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);

	CHECK(FAILING(TEST_ONE) == 100);
}

/* A file system that cannot be stopped keeps its pages; the shutdown passes all the same. */
static void
no_stop(void)
{
	uint64_t files_left;

	without_stop = 1;
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 3, 3);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	CHECK(shut_down(0) == 13);

	/* The pages stay, and the VM counts them as what is left. */
	CHECK(dirty(TEST_ONE) == 3 && told == 1);
	CHECK(vm_object_mount_dirty_pages(roots[TEST_ONE].i_mount, &files_left) == 3 && files_left == 3);
}

/* The same with 40 files that each fail after 30 seconds: nobody else is charged for them. */
static void
no_stop_slow(void)
{
	without_stop = 1;
	add(TEST_TWO, "two", 0);
	add(TEST_ONE, "one", 1);
	add(TEST_PART1, "part", 0);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;

	CHECK(shut_down(0) == BY_WALK(2, 3));

	CHECK(now_ms - first_prepare_ms <= BY_WALK(90000, 130000));
	CHECK(FAILING(TEST_ROOT) + FAILING(TEST_TWO) + FAILING(TEST_PART1) == 0);
	CHECK(dirty(TEST_ONE) == 40 && told == 1);
}

/* Reads that fail while the pages of a stopped volume go are not charged to the next volume. */
static void
late_reads(void)
{
	add(TEST_TWO, "two", 0);
	add(TEST_ONE, "one", 0);
	add(TEST_PART1, "part", 0);
	store(TEST_ONE, 3, 3);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].stopped_ms = 10000;

	CHECK(shut_down(0) == 13);

	CHECK(FAILING(TEST_ROOT) + FAILING(TEST_TWO) + FAILING(TEST_PART1) == 0);
	/* What the volume was given up with stays. */
	CHECK(FAILING(TEST_ONE) == 0);
}

/* What another thread waits for is not charged. */
static void
other_thread(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 2, 2);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 1000;
	volumes[TEST_ONE].foreign_ms = 7000;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);

	/* The one file the first preparation tried. */
	CHECK(FAILING(TEST_ONE) == 1000);
}

/* The machine slept 10 minutes between the tries: a gap counts 10 seconds at most. */
static void
long_gaps(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 1, 1);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	CHECK(shut_down(600000) == 7);
}

/* The writer is in a pass over files that each fail after 30 seconds when the shutdown comes. */
static void
pass_cut(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;

	/* Lets the writer start its pass, and takes the turn back at its first file. */
	writer_runs = 1;
	hand_over_at = 1;
	hand_to(1);
	pass_ms(60000);
	hand_to(1);
	CHECK(volumes[TEST_ONE].tried == 1);

	first_prepare_ms = now_ms;
	(void)system_shutdown_prepare();

	/* The pass ended after the file it was writing. */
	printf("files the pass tried %u\n", pass_tried);
	CHECK(pass_tried == 1);
}

/* A request takes 163 seconds, and then the disk is gone, for both of its partitions. */
static void
revoked_late(void)
{
	disks[TEST_PART1].d_parent = &disks[TEST_ONE];
	disks[TEST_PART2].d_parent = &disks[TEST_ONE];
	disks[TEST_PART2].d_parent_offset = 4096;
	add(TEST_PART1, "part1", 1);
	add(TEST_PART2, "part2", 0);
	add(TEST_TWO, "two", 0);
	store(TEST_PART1, 5, 5);
	store(TEST_PART2, 5, 5);
	store(TEST_TWO, 5, 0);
	volumes[TEST_PART1].page_error = volumes[TEST_PART2].page_error = ENXIO;
	volumes[TEST_PART1].page_ms = volumes[TEST_PART2].page_ms = 163000;
	volumes[TEST_PART1].revoke = volumes[TEST_PART2].revoke = 1;

	CHECK(shut_down(0) == 1);

	/* The one long request, and no give-up besides the lost medium's. */
	CHECK(now_ms - first_prepare_ms == 163000);
	CHECK(dirty(TEST_TWO) == 0 && gone_logged == 2 && told == 0);
}

/*
 * Every request fails after 163 seconds and the disk comes back each time: one
 * request longer than the limit gives the volume up, although it comes back.
 * The kernel's walk has files left to try then, so the volume rests once first,
 * and is given up after the retried file and one more never tried have failed.
 */
static void
slow_recovery(void)
{
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 5, 5);
	store(TEST_TWO, 5, 0);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 163000;

	CHECK(shut_down(0) == BY_WALK(1, 2));

	/* Requests longer than the limit give the volume up. */
	CHECK(now_ms - first_prepare_ms == BY_WALK(163000, 494000));
	CHECK(dirty(TEST_TWO) == 0 && told == 1);
}

/* The same with one failure a try, the flush: given up although the disk comes back. */
static void
slow_recovery_flush(void)
{
	add(TEST_ONE, "one", 0);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 163000;

	CHECK(shut_down(0) == 1);

	CHECK(now_ms - first_prepare_ms == 163000);
	CHECK(told == 1);
}

/* An unmount that never ends keeps the writer: the volumes are written, the shutdown does not pass. */
static void
unmount_stuck(void)
{
	struct writeback_unmount token;

	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_TWO, 5, 0);
	kern_memset(&token, 0, sizeof(token));
	CHECK(writeback_unmount_begin(roots[TEST_ONE].i_mount, &token) == 0);

	CHECK(system_shutdown_prepare() == EBUSY);
	CHECK(dirty(TEST_TWO) == 0);

	writeback_unmount_finish(&token, 0);
	CHECK(system_shutdown_prepare() == 0);
}

/* The unmount of a stopped volume does not sync it while it holds the policy. */
static void
unmount_stopped(void)
{
	struct writeback_unmount token;

	add(TEST_ONE, "one", 1);
	volumes[TEST_ONE].stopped = 1;
	kern_memset(&token, 0, sizeof(token));
	CHECK(writeback_unmount_begin(roots[TEST_ONE].i_mount, &token) == 0);
	CHECK(token.mount == roots[TEST_ONE].i_mount);
	writeback_unmount_finish(&token, 0);
}

/*
 * An unmount that writes its volume holds the policy: the shutdown does not wait for it and writes the others.
 * Only the mutex of the policy is watched, not the locks of the file system that the unmount holds.
 */
static void
unmount_in_sync(void)
{
	struct writeback_unmount token;

	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	add(TEST_PART1, "part", 1);
	store(TEST_ROOT, 5, 0);
	store(TEST_TWO, 5, 0);
	store(TEST_PART1, 5, 0);

	/* The shutdown comes while the unmount flushes; a wait for the policy fails the scenario. */
	volumes[TEST_ONE].meanwhile = shut_down_meanwhile;
	kern_memset(&token, 0, sizeof(token));
	watch_control = 1;
	CHECK(writeback_unmount_begin(roots[TEST_ONE].i_mount, &token) == 0);
	CHECK(volumes[TEST_ONE].meanwhile == NULL);

	/* The unmount has let go of the policy, and once it ends the shutdown passes. */
	CHECK(control_held == NULL);

	/* A shutdown refused because of the token leaves the policy free too. */
	CHECK(system_shutdown_prepare() == EBUSY);
	CHECK(control_held == NULL);

	writeback_unmount_finish(&token, 0);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(control_held == NULL);
}

/* A preparation that another thread makes while the first one is in a flush. */
static void
shut_down_meanwhile(void)
{
	CHECK(control_held != NULL);
	CHECK(system_shutdown_prepare() == EBUSY);

	/* Every volume is written although the unmount goes on. */
	CHECK(dirty(TEST_ROOT) == 0);
	CHECK(dirty(TEST_TWO) == 0);
	CHECK(dirty(TEST_PART1) == 0);
}

/* The speculative readers cannot be stopped at first. */
static void
readers_stuck(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 5, 0);
	boundary_error = EINTR;

	CHECK(system_shutdown_prepare() == EINTR);
	CHECK(dirty(TEST_ONE) == 0);

	boundary_error = 0;
	CHECK(system_shutdown_prepare() == 0);
}

/* sync(2) gives nothing up, however long it fails. */
static void
sync_only(void)
{
	unsigned index;

	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 1, 1);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;

	for (index = 0; index < 100; index++)
		CHECK(mount_sync_all() == ETIMEDOUT);

	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0 && dirty(TEST_ONE) == 1);
	CHECK(notice_made == 0);
}

/* A shorter limit: the disk that is gone after its last request is not given up a second time. */
static void
short_revoked_late(void)
{
	limit_ms = 60000;
	disks[TEST_PART1].d_parent = &disks[TEST_ONE];
	add(TEST_PART1, "part1", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_PART1, 5, 5);
	store(TEST_TWO, 5, 0);
	volumes[TEST_PART1].page_error = ENXIO;
	volumes[TEST_PART1].page_ms = 163000;
	volumes[TEST_PART1].revoke = 1;

	CHECK(shut_down(0) == 1);

	CHECK(now_ms - first_prepare_ms == 163000);
	printf("gone %u told %u\n", gone_logged, told);
	CHECK(dirty(TEST_TWO) == 0 && gone_logged == 1 && told == 0);
}

/*
 * A shorter limit: the first request that fails takes more than it, and the
 * volume is given up, although the disk comes back.  As in slow-recovery, the
 * kernel's walk first rests once, for the files it has left to try.
 */
static void
short_slow_recovery(void)
{
	limit_ms = 60000;
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 5, 5);
	store(TEST_TWO, 5, 0);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 163000;

	CHECK(shut_down(0) == BY_WALK(1, 2));

	CHECK(now_ms - first_prepare_ms == BY_WALK(163000, 494000));
	CHECK(dirty(TEST_TWO) == 0 && told == 1);
}

/* A shorter limit: a request took longer than it, and then the sync succeeded: nothing is given up. */
static void
short_recovered(void)
{
	limit_ms = 60000;
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 3, 0);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 70000;
	volumes[TEST_ONE].flush_recovers = 1;

	CHECK(shut_down(0) == 1);

	CHECK(dirty(TEST_ONE) == 0 && volumes[TEST_ONE].stops == 0 && told == 0);
}

/*
 * The same with nothing to write, so that the volume shows no progress either:
 * the sync that succeeded is taken as written all the same.
 */
static void
short_recovered_clean(void)
{
	limit_ms = 60000;
	add(TEST_ONE, "one", 1);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 70000;
	volumes[TEST_ONE].flush_recovers = 1;

	CHECK(shut_down(0) == 1);

	CHECK(volumes[TEST_ONE].stops == 0 && told == 0);
}

/* A preparation that failed for a time with the long limit takes nothing from the short one. */
static void
short_after_long(void)
{
	limit_ms = 300000;
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 5, 5);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 70000;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(FAILING(TEST_ONE) >= 60000 && !GAVE_UP(TEST_ONE));

	/* The disk is well but for one page, and the next preparation has the short limit. */
	limit_ms = 60000;
	volumes[TEST_ONE].page_ms = 1000;
	heal(TEST_ONE);
	volumes[TEST_ONE].page[4].bad = 1;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0 && told == 0);

	heal(TEST_ONE);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(dirty(TEST_ONE) == 0 && volumes[TEST_ONE].stops == 0 && told == 0);
}

/*
 * The same when the preparation with the short limit writes nothing: its time
 * is counted from the start all the same, and the volume is kept.
 */
static void
short_after_long_stuck(void)
{
	limit_ms = 300000;
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 5, 5);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 70000;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(FAILING(TEST_ONE) >= 60000 && !GAVE_UP(TEST_ONE));

	limit_ms = 60000;
	volumes[TEST_ONE].page_ms = 1000;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0 && told == 0);
}

/*
 * Flushes that fail and are made good within their sync take longer than the
 * whole limit, and are not charged.  The next preparation, in which nothing of
 * that volume fails, keeps it.
 */
static void
recovered_kept(void)
{
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 1, 0);
	store(TEST_TWO, 1, 1);
	volumes[TEST_TWO].page_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 160000;
	volumes[TEST_ONE].flush_recovers = 1;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(FAILING(TEST_ONE) == 0 && !GAVE_UP(TEST_ONE));

	/* The volume is well again, with a page to write; the other still fails. */
	volumes[TEST_ONE].flush_error = 0;
	volumes[TEST_ONE].flush_ms = 0;
	pass_ms(5000);
	redirty(TEST_ONE, 0);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);

	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0);
	CHECK(dirty(TEST_ONE) == 0);
}

/*
 * 10 tries that write nothing leave 45 s of waiting.  Then the disk writes
 * all but the last 3 files, which fail after 15 s each: the waiting is over,
 * and the volume is not given up for it, nor charged the gap before this try.
 */
static void
writing_again_kept(void)
{
	unsigned index;
#ifdef GIVE_UP_REAL_OBJECTS
	unsigned tries;
#endif

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 100, 100);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	for (index = 1; index <= 10; index++) {
		CHECK(system_shutdown_prepare() == ETIMEDOUT);
		pass_ms(5000);
	}
	CHECK(!GAVE_UP(TEST_ONE));

	heal(TEST_ONE);
	for (index = 97; index < 100; index++)
		volumes[TEST_ONE].page[index].bad = 1;
	volumes[TEST_ONE].page_ms = 15000;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
#ifdef GIVE_UP_REAL_OBJECTS
	/* The first retried file is a broken one, and the volume rests for the files still to try. */
	CHECK(!GAVE_UP(TEST_ONE) && dirty(TEST_ONE) == 100);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
#endif

	CHECK(!GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 0);
	CHECK(dirty(TEST_ONE) == 3);
	CHECK(roots[TEST_ONE].i_mount->m_shutdown.waiting == 0);

#ifdef GIVE_UP_REAL_OBJECTS
	/* It goes on to the end, and loses the 3 broken files alone. */
	for (tries = 13; tries <= TRIES; tries++) {
		pass_ms(tries - 1U <= 12U ? 5000 : 60000);
		if (system_shutdown_prepare() == 0)
			break;
	}
	CHECK(tries == 15 && DROPPED(TEST_ONE) == 3);
#endif
}

/* Ending the writeback before a shutdown, after a volume was given up and after success does no harm. */
static void
finish_again(void)
{
	add(TEST_ONE, "one", 1);
	add(TEST_TWO, "two", 1);
	store(TEST_ONE, 40, 40);
	store(TEST_TWO, 3, 0);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;
	volumes[TEST_TWO].flush_error = ETIMEDOUT;

	/* Before anything began. */
	writeback_shutdown_finish(0);

	/*
	 * The first volume is given up at the second preparation, or the third
	 * after a rest, and the second still fails.
	 */
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
#ifdef GIVE_UP_REAL_OBJECTS
	CHECK(!GAVE_UP(TEST_ONE));
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
#endif
	CHECK(GAVE_UP(TEST_ONE) && !GAVE_UP(TEST_TWO));
	writeback_shutdown_finish(0);

	volumes[TEST_TWO].flush_error = 0;
	CHECK(system_shutdown_prepare() == 0);
	writeback_shutdown_finish(0);

	CHECK(system_shutdown_prepare() == 0);
}

/* A disk whose dirty lines cannot all be written is flushed all the same. */
static void
unflushed_lines(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 3, 0);
	volumes[TEST_ONE].lines_error = EIO;

	CHECK(shut_down(0) == 1);

	CHECK(flushed[TEST_ONE] == 1 && flushed[TEST_TWO] == 1);
	CHECK(unflushed_logged == 1);
}

/*
 * A sync that fails for a reason that passes by itself leaves the failure
 * that nobody was told of to the next sync.
 */
static void
keeps_eio(
	int backend)
{
	static const int passing[] = { ENOMEM, EINTR, EBUSY, EAGAIN };
	struct mount *mountp;
	unsigned index;
	int error;

	add(TEST_ONE, "one", 0);
	mountp = roots[TEST_ONE].i_mount;

	for (index = 0; index < sizeof(passing) / sizeof(passing[0]); index++) {
		io_error_record(&mountp->m_write_error, EIO);
		volumes[TEST_ONE].sync_error = passing[index];
		if (backend)
			error = mount_sync_backend(mountp);
		else
			error = mount_sync(mountp);
		CHECK(error == passing[index]);

		volumes[TEST_ONE].sync_error = 0;
		CHECK(mount_sync(mountp) == EIO);
		CHECK(mount_sync(mountp) == 0);
	}
}

/* The passing error comes from a whole sync of the mount. */
static void
nomem_keeps_eio(void)
{
	keeps_eio(0);
}

/* The passing error comes from the file system's barrier alone. */
static void
nomem_keeps_eio_backend(void)
{
	keeps_eio(1);
}

/* Two failing volumes of 40 files, mounted before a healthy one. */
static void
two_broken_before_healthy(void)
{
	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);
	add(TEST_PART1, "part", 0);
	store(TEST_ONE, 40, 40);
	store(TEST_TWO, 40, 40);
	store(TEST_PART1, 5, 0);
	volumes[TEST_ONE].page_error = volumes[TEST_TWO].page_error = EIO;
	volumes[TEST_ONE].page_ms = volumes[TEST_TWO].page_ms = 6000;
}

/* The healthy volume, last in the order of the mounts, waits for one file of each failing one. */
static void
healthy_first(void)
{
	two_broken_before_healthy();
	first_prepare_ms = now_ms;

	CHECK(system_shutdown_prepare() == EIO);

	CHECK(volumes[TEST_PART1].written_at - first_prepare_ms == 12000);
	CHECK(dirty(TEST_PART1) == 0 && told == 0);
}

/* The same with a failure already on the record of the two: nothing is waited for. */
static void
known_last(void)
{
	two_broken_before_healthy();
	io_error_record(&roots[TEST_ONE].i_mount->m_write_error, EIO);
	io_error_record(&roots[TEST_TWO].i_mount->m_write_error, EIO);
	first_prepare_ms = now_ms;

	CHECK(system_shutdown_prepare() == EIO);

	CHECK(volumes[TEST_PART1].written_at == first_prepare_ms);
	CHECK(dirty(TEST_PART1) == 0);
}

/* The first file fails once: the 5 behind it wait, and the next try writes them all. */
static void
rest_next_time(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 6, 1);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page[0].once = 1;

	CHECK(system_shutdown_prepare() == EIO);
	CHECK(volumes[TEST_ONE].tried == 1 && dirty(TEST_ONE) == 6);

	pass_ms(5000);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/* 80 files and the flush fail 6 s each and pass when written again in the same sync: nothing is charged. */
static void
retried_kept(void)
{
	unsigned index;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 80, 0);
	for (index = 0; index < 80; index++)
		volumes[TEST_ONE].page[index].retried = 1;
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_ONE].flush_error = EIO;
	volumes[TEST_ONE].flush_ms = 6000;
	volumes[TEST_ONE].flush_recovers = 1;

	CHECK(shut_down(0) == 1);

	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0);
	CHECK(volumes[TEST_ONE].stops == 0 && told == 0);
	CHECK(FAILING(TEST_ONE) == 0);
}

/* 20 files that pass when written again in the same sync, then one that fails: only that one is charged. */
static void
retried_beside_broken(void)
{
	unsigned index;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 21, 0);
	for (index = 0; index < 20; index++)
		volumes[TEST_ONE].page[index].retried = 1;
	volumes[TEST_ONE].page[20].bad = 1;
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;

	CHECK(system_shutdown_prepare() == EIO);

	CHECK(FAILING(TEST_ONE) == 6000);
	CHECK(dirty(TEST_ONE) == 1 && DROPPED(TEST_ONE) == 0);
}

/* The first file is always short of memory; the 40 behind it fail after 6 s each. */
static void
passing_then_broken(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 41, 41);
	volumes[TEST_ONE].page[0].bad = 0;
	volumes[TEST_ONE].page[0].passing = 1000;
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_ONE].stop_ms = 10000;

	CHECK(shut_down(0) == BY_WALK(2, 3));

	/* What the stop waited for is not charged to a volume given up. */
	CHECK(GAVE_UP(TEST_ONE) && volumes[TEST_ONE].stops == 1 && told == 1);
	CHECK(FAILING(TEST_ONE) >= 60000 && FAILING(TEST_ONE) <= 66000);
	CHECK(dirty(TEST_ONE) == 0);
}

/* Two tries are short of memory for the first file, and the third writes it. */
static void
passing_kept(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 3, 0);
	volumes[TEST_ONE].page[0].passing = 2;

	CHECK(system_shutdown_prepare() == ENOMEM);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ENOMEM);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == 0);

	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/* A volume mounted private, which no bind shows, has a writer and dirty pages. */
static void
private_writer(void)
{
	struct mount *private;

	with_writer = 1;
	CHECK(mount_private("volume", &disks[TEST_PART2], 0, NULL, &private) == 0);
	store(TEST_PART2, 5, 0);

	CHECK(system_shutdown_prepare() == 0);

	CHECK(dirty(TEST_PART2) == 0 && volumes[TEST_PART2].syncs != 0);
}

/* A sync on a running machine writes a private volume, as an overlay's upper one, and tells of its failures. */
static void
private_sync(void)
{
	struct mount *private;

	with_writer = 1;
	CHECK(mount_private("volume", &disks[TEST_PART2], 0, NULL, &private) == 0);
	store(TEST_PART2, 5, 0);

	CHECK(mount_sync_all() == 0);
	CHECK(dirty(TEST_PART2) == 0 && volumes[TEST_PART2].syncs != 0);

	/* A write that failed when nobody waited for it is told of once. */
	io_error_record(&private->m_write_error, EIO);
	CHECK(mount_sync_all() == EIO);
	CHECK(mount_sync_all() == 0);
	CHECK(system_shutdown_prepare() == 0);
}

/* A volume given up, whose pages stay, is not written again while another refuses the tries. */
static void
given_up_skipped(void)
{
	without_stop = 1;
	add(TEST_ONE, "one", 0);
	without_stop = 0;
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 40, 40);
	store(TEST_TWO, 1, 0);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_TWO].flush_error = EIO;

	CHECK(shut_down(0) == 13);

	/* One file in the first try, 9 in the second, which gave the volume up. */
	CHECK(volumes[TEST_ONE].tried == 10);
	CHECK(GAVE_UP(TEST_ONE) && told == 2);
}

/* 40 files fail after 6 s each, and a barrier of the stopped volume would take 16 s. */
static void
stopped_barrier_slow(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_ONE].barrier_ms = 16000;

	CHECK(shut_down(0) == BY_WALK(2, 3));

	CHECK(GAVE_UP(TEST_ONE) && volumes[TEST_ONE].barriers == 0);
	CHECK(preparing_ms <= 72000);
}

/* Two volumes fail at once, each at every other try. */
static void
failing_in_turn(void)
{
	unsigned tries;

	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);

	for (tries = 1; tries <= TRIES; tries++) {
		volumes[TEST_ONE].flush_error = tries % 2 == 1 ? EIO : 0;
		volumes[TEST_TWO].flush_error = tries % 2 == 0 ? EIO : 0;
		if (system_shutdown_prepare() == 0)
			break;
		pass_ms(tries <= 12 ? 5000 : 60000);
	}
	printf("the shutdown took %u tries\n", tries);

	CHECK(tries <= 26);
}

/* One try fails, and an hour later one more: the gap counts 10 seconds at most. */
static void
late_single_failure(void)
{
	add(TEST_ONE, "one", 0);
	volumes[TEST_ONE].flush_error = EIO;

	CHECK(system_shutdown_prepare() == EIO);
	pass_ms(3600000);
	CHECK(system_shutdown_prepare() == EIO);
	CHECK(!GAVE_UP(TEST_ONE) && told == 0);

	pass_ms(5000);
	volumes[TEST_ONE].flush_error = 0;
	CHECK(system_shutdown_prepare() == 0);
}

/* One volume is given up and the other healthy: the shutdown passes and says so once. */
static void
told_once(void)
{
	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);
	store(TEST_ONE, 1, 1);
	store(TEST_TWO, 5, 0);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 90000;

	CHECK(shut_down(0) == 1);

	CHECK(GAVE_UP(TEST_ONE) && !GAVE_UP(TEST_TWO) && told == 1);
	CHECK(dirty(TEST_TWO) == 0);
}

/* The stop of the volume given up waits for a request that fails, before the next volume. */
static void
stop_waits(void)
{
	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].stop_ms = 10000;
	volumes[TEST_TWO].flush_error = ETIMEDOUT;

	CHECK(shut_down(0) == 13);

	CHECK(GAVE_UP(TEST_ONE) && FAILING(TEST_TWO) == 0);
}

/* Nothing is said of a preparation that ends within 5 s. */
static void
notice_quick(void)
{
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	prepare_ends_at = now_ms + 4000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 0 && reveals == 0 && sleeps == 1);
	CHECK(notice_made == 1 && notice_detached == 1);
}

/* One that lasts is said at 5 s and every 10 s after, however early the sleeps end. */
static void
notice_long(void)
{
	uint64_t started;
	unsigned index;

	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	started = now_ms;
	sleep_step = 3000;
	prepare_ends_at = now_ms + 40000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 4 && reveals == 1 && lines_before_reveal == 0);
	for (index = 0; index < 4; index++)
		CHECK(notice_at[index] == started + 5000 + 10000 * index);
	CHECK(strstr(notice_line[0], "still trying to write the disks out after 5 s: 0 KiB written, nothing in the last 5 s;") != NULL);
	CHECK(strstr(notice_line[3], "still trying to write the disks out after 35 s: 0 KiB written, nothing in the last 35 s;") != NULL);
}

/* A sleep that ends for no reason says nothing before 5 s. */
static void
notice_early_wake(void)
{
	uint64_t started;

	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	started = now_ms;
	spurious = 1;
	prepare_ends_at = now_ms + 20000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 2);
	CHECK(notice_at[0] == started + 5000 && notice_at[1] == started + 15000);
}

/* The line names the volume being written and its disk, and no volume between two. */
static void
notice_names(void)
{
	add(TEST_ONE, "one", 0);
	add(TEST_TWO, "two", 0);
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	shutdown_limit_volume(roots[TEST_ONE].i_mount);
	settle_at = now_ms + 10000;
	volume_at = now_ms + 20000;
	prepare_ends_at = now_ms + 30000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 3);
	CHECK(strstr(notice_line[0], "still trying to write /one (sda) after 5 s: no files left, only the volume's own records, 0 KiB written, nothing in the last 5 s;") != NULL);
	CHECK(strstr(notice_line[1], "still trying to write the disks out after 15 s: 0 KiB written, nothing in the last 15 s;") != NULL);
	CHECK(strstr(notice_line[2], "still trying to write /two (sdb) after 25 s: no files left, only the volume's own records, 0 KiB written, nothing in the last 25 s;") != NULL);
}

/* A preparation that ends while the screen is taken back is not said to go on. */
static void
notice_late_end(void)
{
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	end_in_reveal = 1;
	notice_entry(notice_argument);

	CHECK(reveals == 1 && notice_lines == 0);
}

/* A disk flush that lasts is said too, with no volume named. */
static void
notice_flush(void)
{
	unsigned index;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 5, 0);
	flush_ms = 40000;

	CHECK(system_shutdown_prepare() == 0);

	CHECK(notice_lines == 4 && reveals == 1);
	for (index = 0; index < 4; index++)
		CHECK(strstr(notice_line[index], "the disks out") != NULL);
}

/* The thread of one try that wakes in the next says nothing: that one has its own. */
static void
notice_retry(void)
{
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	retry_in_sleep = 1;
	notice_entry(notice_argument);

	CHECK(notice_lines == 0 && sleeps == 1);
	CHECK(notice_made == 2 && notice_detached == 2);
}

/* Without a thread nothing is said, and the volumes are written as before. */
static void
notice_no_thread(void)
{
	add(TEST_ONE, "one", 1);
	store(TEST_ONE, 5, 0);
	notice_error = ENOMEM;

	CHECK(shut_down(0) == 1);

	CHECK(dirty(TEST_ONE) == 0 && notice_detached == 0 && reveals == 0);
}

/* A volume of files that each fail the given number of writes, after ms each. */
static void
each_fails(
	unsigned count,
	int failures,
	uint64_t ms)
{
	unsigned index;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, count, count);
	for (index = 0; index < count; index++)
		volumes[TEST_ONE].page[index].once = failures;
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = ms;
}

/* Every file fails once: each try writes on, and nothing is given up or dropped. */
static void
each_once_slow(void)
{
	each_fails(40, 1, 6000);

	CHECK(shut_down(0) == BY_WALK(6, 7));

	CHECK(now_ms - first_prepare_ms == BY_WALK(265000, 270000));
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/* The same with shorter failures. */
static void
each_once(void)
{
	each_fails(40, 1, 2000);

	CHECK(shut_down(0) == BY_WALK(4, 5));

	CHECK(now_ms - first_prepare_ms == BY_WALK(95000, 100000));
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/* The same with a few files. */
static void
each_once_few(void)
{
	each_fails(10, 1, 6000);

	CHECK(shut_down(0) == BY_WALK(3, 4));

	CHECK(now_ms - first_prepare_ms == BY_WALK(70000, 75000));
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/*
 * The first request of a disk takes 120 s to fail, and the disk comes back.
 * The kernel's walk has files left to try, so the volume rests and the next
 * try writes them all; the test's own pass cannot tell that files are left,
 * and gives the volume up there.
 */
static void
long_single(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 40, 1);
	volumes[TEST_ONE].page[0].once = 1;
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 120000;

	CHECK(shut_down(0) == BY_WALK(1, 2));

	CHECK(now_ms - first_prepare_ms == BY_WALK(120000, 125000));
	CHECK(GAVE_UP(TEST_ONE) == BY_WALK(1, 0) && told == BY_WALK(1, 0));
	CHECK(DROPPED(TEST_ONE) == BY_WALK(40, 0));
}

/* Files that fail twice each: the second try fails them again, but the third writes them. */
static void
fail_twice(void)
{
	each_fails(40, 2, 1000);

	CHECK(shut_down(0) == 5);

	CHECK(now_ms - first_prepare_ms == 100000);
	CHECK(dirty(TEST_ONE) == 0 && DROPPED(TEST_ONE) == 0 && told == 0);
}

/* The same with 2 s: a try that writes nothing reaches the limit, as a stopped disk does. */
static void
fail_twice_slow(void)
{
	each_fails(40, 2, 2000);

	CHECK(shut_down(0) == BY_WALK(2, 3));

	CHECK(now_ms - first_prepare_ms == BY_WALK(65000, 66000));
	CHECK(GAVE_UP(TEST_ONE) && told == 1 && DROPPED(TEST_ONE) == 40);
}

/* 400 files that never take their data: the second try gives the volume up. */
static void
dead_many(void)
{
	each_fails(400, 0, 6000);
	volumes[TEST_ONE].page_error = ETIMEDOUT;

	CHECK(shut_down(0) == BY_WALK(2, 3));

	CHECK(now_ms - first_prepare_ms == BY_WALK(65000, 70000));
	CHECK(GAVE_UP(TEST_ONE) && told == 1);
}

/* The first file fails once, the 399 behind it for ever: one more try, then given up. */
static void
advanced_then_broken(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 400, 400);
	volumes[TEST_ONE].page[0].once = 1;
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 6000;

	CHECK(shut_down(0) == BY_WALK(3, 5));

	/*
	 * 6 s, 54 s with one file written, 60 s with none, and two gaps; the
	 * kernel's walk rests once more on the way.
	 */
	CHECK(now_ms - first_prepare_ms == BY_WALK(130000, 140000));
	CHECK(GAVE_UP(TEST_ONE) && told == 1);
}

/* A flush longer than the limit, in a try that wrote on, holds the shutdown. */
static void
flush_after_progress(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 5, 1);
	volumes[TEST_ONE].page[0].once = 1;
	volumes[TEST_ONE].page_error = EIO;
	CHECK(system_shutdown_prepare() == EIO);

	pass_ms(5000);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 70000;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(!GAVE_UP(TEST_ONE) && dirty(TEST_ONE) == 0);

	pass_ms(5000);
	volumes[TEST_ONE].flush_error = 0;
	CHECK(system_shutdown_prepare() == 0);
	CHECK(volumes[TEST_ONE].stops == 0 && told == 0);
}

/*
 * A flush that fails at once for ever, with lines that go from 4 to 5 and back:
 * none of it is progress, so the 13th preparation gives the volume up.
 */
static void
lines_in_turn(void)
{
	unsigned tries;

	add(TEST_ONE, "one", 0);
	volumes[TEST_ONE].flush_error = EIO;
	for (tries = 1; tries <= 20; tries++) {
		volumes[TEST_ONE].lines = tries % 2U != 0 ? 4U : 5U;
		if (system_shutdown_prepare() == 0)
			break;
		pass_ms(5000);
	}

	CHECK(tries == 13);
	CHECK(GAVE_UP(TEST_ONE) && told == 1);
}

/*
 * The second preparation writes the pages while the lines grow, so the lines
 * are counted from there: the third, with fewer of them, is still progress,
 * and the fourth, with as many, is not.
 */
static void
lines_after_pages(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 5, 1);
	volumes[TEST_ONE].page[0].once = 1;
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].lines = 1;
	CHECK(system_shutdown_prepare() == EIO);

	pass_ms(5000);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	volumes[TEST_ONE].flush_ms = 70000;
	volumes[TEST_ONE].lines = 10;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(!GAVE_UP(TEST_ONE) && dirty(TEST_ONE) == 0);

	pass_ms(5000);
	volumes[TEST_ONE].lines = 5;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	CHECK(!GAVE_UP(TEST_ONE));

	pass_ms(5000);
	CHECK(system_shutdown_prepare() == 0);
	CHECK(GAVE_UP(TEST_ONE) && told == 1);
}

/* So many files that all time out for ever: given up after so many seconds. */
static void
dead_files(
	unsigned count,
	uint64_t ms,
	unsigned seconds)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, count, count);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = ms;

	(void)shut_down(0);

	CHECK((now_ms - first_prepare_ms) / 1000U == seconds);
	CHECK(GAVE_UP(TEST_ONE) && told == 1);
}

static void
dead_times_one_6(void)
{
	dead_files(1, 6000, 61);
}

static void
dead_times_one_30(void)
{
	dead_files(1, 30000, 65);
}

static void
dead_times_one_90(void)
{
	dead_files(1, 90000, 90);
}

static void
dead_times_40_6(void)
{
	dead_files(40, 6000, BY_WALK(65, 70));
}

static void
dead_times_40_30(void)
{
	dead_files(40, 30000, BY_WALK(65, 130));
}

static void
dead_times_40_90(void)
{
	/* A request longer than the limit: the kernel's walk rests once for the files left. */
	dead_files(40, 90000, BY_WALK(90, 275));
}

/*
 * What was written is said, not what another thread wrote, and a disk that
 * takes nothing is not said to be written.
 */
static void
notice_written(void)
{
	add(TEST_ONE, "one", 0);
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	shutdown_limit_volume(roots[TEST_ONE].i_mount);
	pass_ms(3000);
	shutdown_limit_written(20U * 1024U * 1024U);
	self = &writers[0];
	shutdown_limit_written(20U * 1024U * 1024U);
	self = &preparer;
	prepare_ends_at = now_ms + 20000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 2);
	CHECK(strstr(notice_line[0], "still trying to write /one (sda) after 8 s: no files left, only the volume's own records, 20 MiB written, nothing in the last 5 s;") != NULL);
	CHECK(strstr(notice_line[1], "still trying to write /one (sda) after 18 s: no files left, only the volume's own records, 20 MiB written, nothing in the last 15 s;") != NULL);
}

/* The next try goes on with the seconds, the bytes written and what the last one left. */
static void
notice_next_try(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = EIO;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_ONE].page[0].once = 1;
	CHECK(system_shutdown_prepare() == EIO);
	shutdown_limit_retry();
	CHECK(notice_lines == 1);
	CHECK(strstr(notice_line[0], "after 6 s, this try wrote 0 KiB; files left 40, about 160 KiB;") != NULL);

	pass_ms(5000);
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	shutdown_limit_volume(roots[TEST_ONE].i_mount);
	writes_in_sleep = 1;
	prepare_ends_at = now_ms + 6000;
	notice_entry(notice_argument);
	writes_in_sleep = 0;
	CHECK(notice_lines == 2);
	CHECK(strstr(notice_line[1], "still writing /one (sda) after 16 s: files left 40 of 40 (160 KiB when this try began), 4 KiB written;") != NULL);
	shutdown_limit_end(0);

	/* One long after the last starts anew. */
	pass_ms(600000);
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	prepare_ends_at = now_ms + 6000;
	notice_entry(notice_argument);
	CHECK(notice_lines == 3);
	CHECK(strstr(notice_line[2], "still trying to write the disks out after 5 s: 0 KiB written, nothing in the last 5 s;") != NULL);
}

/* After each try the line says what that try wrote and what is left now. */
static void
notice_two_tries(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 40, 40);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 6000;
	volumes[TEST_ONE].page[0].once = 1;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	shutdown_limit_retry();
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	notice_lines = 0;
	shutdown_limit_retry();
	CHECK(notice_lines == 1);
	CHECK(strstr(notice_line[0], BY_WALK("after 65 s, this try wrote 4 KiB; files left 39, about 156 KiB;",
					     "after 53 s, this try wrote 0 KiB; files left 40, about 160 KiB;")) != NULL);
}

/*
 * The lines on the screen while a volume of 40 healthy files of 4 s each is
 * written, the oldest file having nothing to write.
 */
static void
notice_first(void)
{
	char expected[160];
	unsigned written;
	unsigned index;
	unsigned seconds;

	live_notices = 1;
#ifdef GIVE_UP_REAL_OBJECTS
	clean_first = 1;
#endif
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 41, 0);
	if (volumes[TEST_ONE].page[0].budget != NULL)
		writeback_budget_clean(volumes[TEST_ONE].page[0].budget, KERN_PAGE_SIZE);
	volumes[TEST_ONE].page[0].budget = NULL;
	volumes[TEST_ONE].page[0].dirty = 0;
	volumes[TEST_ONE].good_ms = 4000;

	CHECK(shut_down(0) == 1);

	CHECK(notice_lines == 16);
	for (index = 0; index < 16; index++) {
		seconds = 5 + 10 * index;
		written = seconds / 4;
		(void)snprintf(expected, sizeof(expected),
			       "after %u s: files left %u of 40 (160 KiB when this try began), %u KiB written;",
			       seconds, 40 - written, written * 4);
		CHECK(strstr(notice_line[index], expected) != NULL);
	}
	CHECK(strstr(notice_line[0], "files left 39 of 40") != NULL);
	CHECK(strstr(notice_line[15], "files left 2 of 40") != NULL);
}

/* A clock set back to before the first try counts no second. */
static void
notice_clock(void)
{
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	clock_back = 1;
	prepare_ends_at = now_ms + 8000;
	notice_entry(notice_argument);

	CHECK(notice_lines == 1);
	CHECK(strstr(notice_line[0], "after 0 s: 0 KiB written;") != NULL);

	/* The line after a failed try counts none either. */
	now_ms = 500;
	shutdown_limit_retry();
	CHECK(notice_lines == 2 && strstr(notice_line[1], "after 0 s, this try wrote 0 KiB;") != NULL);
}

/* After each try the files left are those of that try alone. */
static void
notice_tries(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 2, 2);
	volumes[TEST_ONE].page[0].once = 1;
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 6000;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	shutdown_limit_retry();
	CHECK(strstr(notice_line[notice_lines - 1U], "files left 2, about 8 KiB;") != NULL);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	shutdown_limit_retry();
	CHECK(strstr(notice_line[notice_lines - 1U], "files left 1, about 4 KiB;") != NULL);
}

/*
 * Runs init's tries with the threads for the lines live, and holds that no two
 * lines are more than 15 s apart from the start to the end, that each says not
 * to turn the power off, and that none is said and no thread goes on once the
 * shutdown ended.  Returns the tries.
 */
static unsigned
shut_down_quietly(void)
{
	uint64_t last;
	unsigned tries;
	unsigned lines;
	unsigned index;

	live_notices = 1;
	tries = shut_down(0);
	CHECK(tries < TRIES);

	last = first_prepare_ms;
	for (index = 0; index < notice_lines; index++) {
		CHECK(notice_at[index] <= last + 15000);
		CHECK(strstr(notice_line[index], "do not turn the power off, or what is left is lost") != NULL);
		last = notice_at[index];
	}
	CHECK(now_ms <= last + 15000);

	lines = notice_lines;
	pass_ms(200000);
	CHECK(notice_lines == lines);
	for (index = 0; index < live_count; index++)
		CHECK(live[index].ended);
	return tries;
}

/*
 * One try fails and no other comes: the thread for the lines waits 2 minutes
 * for it, saying so, and ends.
 */
static void
notice_rest_ends(void)
{
	uint64_t failed_at;

	live_notices = 1;
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 2, 1);
	volumes[TEST_ONE].page_error = EIO;

	CHECK(system_shutdown_prepare() == EIO);
	failed_at = now_ms;
	pass_ms(300000);

	printf("lines %u\n", notice_lines);
	CHECK(live_count == 1 && live[0].ended);
	CHECK(notice_lines != 0 && notice_at[notice_lines - 1U] <= failed_at + 130000);
}

/* One request takes 5 minutes. */
static void
quiet_request(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 2, 2);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 300000;
	(void)shut_down_quietly();
}

/* 40 files that each fail once after 30 s: many tries, with minutes between some. */
static void
quiet_gaps(void)
{
	unsigned tries;

	each_fails(40, 1, 30000);
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	tries = shut_down_quietly();
	CHECK(tries == BY_WALK(tries, 23));
}

/* Only the lines of the buffer cache are left, behind a flush that keeps failing. */
static void
quiet_lines(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 2, 0);
	volumes[TEST_ONE].lines = 20;
	volumes[TEST_ONE].flush_error = EIO;
	volumes[TEST_ONE].flush_ms = 20000;
	(void)shut_down_quietly();
	CHECK(strstr(notice_line[1], "no files left, only the volume's own records") != NULL);
}

/* The last write of the disks takes 5 minutes. */
static void
quiet_disks(void)
{
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 5, 0);
	flush_ms = 300000;
	(void)shut_down_quietly();
	CHECK(strstr(notice_line[2], "still trying to write the disks out after 25 s") != NULL);
}

/* Four files that fail once and two that always fail, 30 s a failure. */
static void
four_once_two_broken(void)
{
	unsigned index;

	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 6, 6);
	for (index = 0; index < 4; index++)
		volumes[TEST_ONE].page[index].once = 1;
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 30000;
}

/* Makes the thread the limit keeps from boot. */
static void
make_spare(void)
{
	spare_making = 1;
	shutdown_limit_init();
	spare_making = 0;
}

/* No thread can be made from the second try on: the first one says them all. */
static void
quiet_one_thread(void)
{
	four_once_two_broken();
	refused = ~1U;
	(void)shut_down_quietly();
	CHECK(notice_made == 1 && notice_detached == 1);
}

/* No thread can be made at all: the one kept from boot says every line. */
static void
quiet_no_thread(void)
{
	make_spare();
	four_once_two_broken();
	refused = ~0U;
	(void)shut_down_quietly();
	CHECK(spare_started == 1 && notice_detached == 0);
}

/* The first try gets the thread kept from boot, the second makes one, and no later one does. */
static void
quiet_spare_then_made(void)
{
	make_spare();
	four_once_two_broken();
	refused = ~2U;
	(void)shut_down_quietly();
	CHECK(spare_started == 1 && notice_detached == 1);
}

/* While threads can be made, the one kept from boot is left alone. */
static void
spare_unused(void)
{
	make_spare();
	four_once_two_broken();
	(void)shut_down_quietly();
	CHECK(spare_started == 0 && notice_detached > 1);
}

/* A number from 0 to below, from the state the order's number started. */
static unsigned
draw(
	unsigned below)
{
	random_state = random_state * 1103515245UL + 12345UL;
	return (unsigned)((random_state >> 16) & 0x7fffU) % below;
}

#ifdef GIVE_UP_REAL_OBJECTS

/* A file for each mark of a pattern, on the first volume; returns how many. */
static unsigned
files_as(
	const char *pattern,
	int error,
	uint64_t ms)
{
	struct page_state *page;
	unsigned count;
	unsigned index;

	count = (unsigned)kern_strlen(pattern);
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, count, 0);
	for (index = 0; index < count; index++) {
		page = &volumes[TEST_ONE].page[index];
		page->bad = pattern[index] != '.';
		page->once = 0;
		if (pattern[index] == '1')
			page->once = 1;
		if (pattern[index] == '2')
			page->once = 2;
	}
	for (index = 0; index < mapped_files; index++)
		files[TEST_ONE][index].object.store_mapped = 1;
	volumes[TEST_ONE].page_error = error;
	volumes[TEST_ONE].page_ms = ms;
	return count;
}

/* What the medium holds of each file is what was stored, but for the pages dropped. */
static void
check_medium(
	unsigned count)
{
	const struct content *content;
	unsigned long differ;
	unsigned index;
	unsigned k;

	differ = 0;
	for (index = 0; index < count; index++) {
		for (k = 0; k < files[TEST_ONE][index].pages; k++) {
			content = (const struct content *)(uintptr_t)files[TEST_ONE][index].page[k].pmem.paddr;
			if (kern_memcmp(content, &medium[TEST_ONE][index][k], sizeof(*content)) != 0)
				differ++;
		}
	}
	CHECK(differ == DROPPED(TEST_ONE));
}

/* Runs the shutdown of a pattern's files: so many tries, seconds and pages lost. */
static void
expect_run(
	const char *pattern,
	int error,
	uint64_t ms,
	unsigned tries,
	unsigned seconds,
	unsigned lost)
{
	unsigned count;
	unsigned took;

	count = files_as(pattern, error, ms);
	took = shut_down(0);
	printf("tries %u seconds %llu lost %llu\n", took,
	       (unsigned long long)((now_ms - first_prepare_ms) / 1000U),
	       (unsigned long long)DROPPED(TEST_ONE));
	CHECK(took == tries);
	CHECK((now_ms - first_prepare_ms) / 1000U == seconds);
	CHECK(DROPPED(TEST_ONE) == lost);
	check_medium(count);
}

/* Adds so many of one mark to a pattern. */
static char *
repeat(
	char *end,
	char mark,
	unsigned count)
{
	while (count-- != 0)
		*end++ = mark;
	*end = '\0';
	return end;
}

/* A pattern of up to four runs of marks. */
static const char *
runs(
	char mark1,
	unsigned count1,
	char mark2,
	unsigned count2,
	char mark3,
	unsigned count3)
{
	static char pattern[PAGES + 1];
	char *end;

	end = repeat(pattern, mark1, count1);
	end = repeat(end, mark2, count2);
	(void)repeat(end, mark3, count3);
	return pattern;
}

static void
one_broken(void)
{
	expect_run(runs('x', 1, '1', 8, '.', 31), EIO, 6000, 4, 81, 1);
}

static void
one_broken_timeout(void)
{
	expect_run(runs('x', 1, '1', 7, '.', 32), ETIMEDOUT, 6000, 9, 136, 1);
}

static void
one_broken_slow(void)
{
	expect_run(runs('x', 1, '.', 39, '.', 0), ETIMEDOUT, 30000, 4, 135, 1);
}

static void
one_broken_last(void)
{
	expect_run(runs('1', 39, 'x', 1, '.', 0), EIO, 10000, 10, 465, 1);
}

static void
one_broken_last_few(void)
{
	expect_run("111...................................1x", EIO, 10000, 5, 90, 1);
}

static void
twice_then_once(void)
{
	expect_run(runs('2', 1, '1', 39, '.', 0), ETIMEDOUT, 6000, 8, 281, 0);
}

static void
two_broken_late(void)
{
	expect_run("11111x11111............................x", ETIMEDOUT, 30000, 24, 1740, 2);
}

/* Two healthy files left mapped, whose mappings stay after they are written. */
static void
mapped_kept(void)
{
	mapped_files = 2;
	expect_run(runs('.', 2, '1', 37, 'x', 1), ETIMEDOUT, 6000, 12, 331, 1);
}

/*
 * The file behind a broken one has nothing dirty yet: what was stored through
 * its mapping shows when the walk revokes it.  It is still left to try, so the
 * volume rests for it and it is written.
 */
static void
mapped_behind_broken(void)
{
	mapped_only = 2;
	expect_run("x.", ETIMEDOUT, 90000, 2, 185, 1);
	CHECK(unseen_store == NULL);
}

/* While the second file is written, the oldest is changed and dirty again. */
static void
dirty_the_oldest(
	unsigned index)
{
	if (index != 1)
		return;
	page_meanwhile = NULL;
	redirty(TEST_ONE, 0);
}

/*
 * A file dirtied while the retry of a broken one lasts: judged past its time,
 * the volume counts its files again and goes on, and the lines say the new
 * count.
 */
static void
notice_recount(void)
{
	unsigned index;
	unsigned said;

	live_notices = 1;
	clean_first = 1;
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, 3, 0);
	if (volumes[TEST_ONE].page[0].budget != NULL)
		writeback_budget_clean(volumes[TEST_ONE].page[0].budget, KERN_PAGE_SIZE);
	volumes[TEST_ONE].page[0].budget = NULL;
	volumes[TEST_ONE].page[0].dirty = 0;
	volumes[TEST_ONE].page[1].bad = 1;
	volumes[TEST_ONE].page_error = ETIMEDOUT;
	volumes[TEST_ONE].page_ms = 90000;
	volumes[TEST_ONE].good_ms = 20000;

	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	pass_ms(5000);
	page_meanwhile = dirty_the_oldest;
	(void)system_shutdown_prepare();

	said = 0;
	for (index = 0; index < notice_lines; index++) {
		if (strstr(notice_line[index], "files left 3 of 3") != NULL)
			said = 1;
	}
	CHECK(page_meanwhile == NULL && said == 1);
}

static void
many_pages(void)
{
	pages_each = FILE_PAGES;
	expect_run(runs('x', 40, '.', 0, '.', 0), EIO, 9000, 3, 100, 40U * FILE_PAGES);
}

static void
broken_run(void)
{
	expect_run(runs('x', 20, '.', 20, '.', 0), ETIMEDOUT, 6000, 4, 135, 20);
}

static void
first_try_long(void)
{
	expect_run(runs('.', 20, 'x', 1, '.', 19), ETIMEDOUT, 90000, 3, 280, 1);
}

static void
first_try_long_once(void)
{
	expect_run(runs('.', 20, '1', 1, '.', 19), ETIMEDOUT, 90000, 2, 95, 0);
}

static void
first_try_long_last(void)
{
	expect_run(runs('.', 20, 'x', 1, '.', 0), ETIMEDOUT, 90000, 2, 185, 1);
}

static void
first_request_dead(void)
{
	/* Rests once for the 39 files left, then fails the retried one and one more. */
	expect_run(runs('x', 40, '.', 0, '.', 0), ETIMEDOUT, 90000, 2, 275, 40);
}

/*
 * One request that a driver retried within itself took longer than the limit:
 * the volume rests for its files still to try, and the next try writes all.
 */
static void
first_late_once(void)
{
	expect_run(runs('1', 1, '.', 39, '.', 0), ETIMEDOUT, 90000, 2, 95, 0);
}

/* The same from a file that stays broken: the files behind it are written, and it alone is lost. */
static void
first_late_broken(void)
{
	expect_run(runs('x', 1, '.', 39, '.', 0), ETIMEDOUT, 90000, 3, 280, 1);
}

static void
dies_midway(void)
{
	expect_run(runs('.', 20, 'x', 20, '.', 0), ETIMEDOUT, 30000, 3, 130, 20);
}

/* Two walks of one volume in one preparation each take its broken file. */
static void
two_walks(void)
{
	struct mount *mountp;
	int first;
	int second;

	(void)files_as("x", ETIMEDOUT, 1000);
	mountp = roots[TEST_ONE].i_mount;
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	shutdown_limit_volume(mountp);
	first = vm_object_sync_mount_buffer(mountp, NULL, 0);
	second = vm_object_sync_mount_buffer(mountp, NULL, 0);
	CHECK(first == ETIMEDOUT && second == ETIMEDOUT);
	CHECK(volumes[TEST_ONE].tried == 2);
}

/* Moves the third file's object to the heap, in its place in the registry. */
static void
move_to_heap(void)
{
	struct file_page *old;
	struct vm_object **link;
	unsigned k;

	old = &files[TEST_ONE][2];
	doomed_file = malloc(sizeof(*doomed_file));
	CHECK(doomed_file != NULL);
	kern_memcpy(doomed_file, old, sizeof(*doomed_file));
	for (link = &shared_objects; *link != &old->object; link = &(*link)->next)
		CHECK(*link != NULL);
	*link = &doomed_file->object;
	for (link = &object_hash[0]; *link != &old->object; link = &(*link)->hash_next)
		CHECK(*link != NULL);
	*link = &doomed_file->object;
	doomed_file->object.dirty_pages = NULL;
	for (k = 0; k < doomed_file->pages; k++) {
		doomed_file->page[k].owner = &doomed_file->object;
		doomed_file->page[k].flags = 0;
		doomed_file->page[k].dirty_linked = 0;
		doomed_file->page[k].dirty_generation = 0;
		vm_object_page_dirty_mark(&doomed_file->page[k]);
	}
	for (k = 0; k < old->pages; k++)
		old->resident[k] = 0;
}

/*
 * While the third file is written, a fifth appears, the second is changed and
 * dirty again, and the third's last other reference goes.
 */
static void
other_work(
	unsigned index)
{
	if (index != 2)
		return;
	page_meanwhile = NULL;
	volumes[TEST_ONE].page[4].dirty = 1;
	publish(TEST_ONE, 4, NULL);
	redirty(TEST_ONE, 1);
	CHECK(!refcount_put(&doomed_file->object.refs));
}

static void
new_while_writing(void)
{
	unsigned index;
	unsigned count;

	count = files_as("...1", ETIMEDOUT, 1000);
	move_to_heap();
	page_meanwhile = other_work;
	CHECK(system_shutdown_prepare() == ETIMEDOUT);
	for (index = 0; index < written_count; index++)
		printf("written %u\n", written_order[index]);

	/* The walk wrote the three there when it began, and not the one that came. */
	CHECK(written_count == 3 && written_order[0] == 0 && written_order[1] == 1 && written_order[2] == 2);
	CHECK(doomed_file == NULL);
	CHECK(files[TEST_ONE][4].object.shutdown_tries == 0 && files[TEST_ONE][1].object.shutdown_tries == 1);

	/* The next walk takes the new one first, then the ones tried. */
	pass_ms(5000);
	CHECK(system_shutdown_prepare() == 0);
	for (index = 3; index < written_count; index++)
		printf("then %u\n", written_order[index]);
	CHECK(written_count == 6 && written_order[3] == 4 && written_order[4] == 3 && written_order[5] == 1);
	CHECK(medium[TEST_ONE][1][0].version == 2);
	CHECK(DROPPED(TEST_ONE) == 0);
	check_medium(count + 1U);
}

/* The broken file at one place, the others failing once: the number gives place, time and error. */
static void
one_broken_anywhere(void)
{
	unsigned place;
	unsigned count;
	uint64_t ms;
	int error;

	place = (unsigned)(argument_number % 40U);
	ms = (argument_number / 40U) % 2U != 0 ? 10000 : 6000;
	error = argument_number / 80U != 0 ? EIO : ETIMEDOUT;
	count = files_as(runs('1', place, 'x', 1, '1', 39U - place), error, ms);
	CHECK(shut_down(0) <= TRIES);
	CHECK(DROPPED(TEST_ONE) == 1);
	check_medium(count);
}

/*
 * An order made from the number: 5 to 40 files, some broken for ever, others
 * failing once.  Prints the time of a request, the healthy files lost, the
 * healthy and the broken ones, and the seconds.
 */
static void
random_orders(void)
{
	static const uint64_t times[] = { 6000, 10000, 20000, 30000 };
	static const unsigned counts[] = { 5, 10, 20, 40 };
	static char pattern[PAGES + 1];
	unsigned count;
	unsigned broken;
	unsigned once;
	unsigned bad;
	unsigned index;
	uint64_t ms;
	int error;

	random_state = argument_number;
	ms = times[argument_number % 4U];
	(void)draw(2);
	count = counts[draw(4)];
	broken = draw(100);
	broken = broken * broken / 100U;
	once = draw(100);
	error = draw(2) != 0 ? EIO : ETIMEDOUT;
	bad = 0;
	for (index = 0; index < count; index++) {
		if (draw(100) < broken) {
			pattern[index] = 'x';
			bad++;
		} else {
			pattern[index] = draw(100) < once ? '1' : '.';
		}
	}
	pattern[count] = '\0';
	(void)files_as(pattern, error, ms);
	CHECK(shut_down(0) <= TRIES);
	CHECK(DROPPED(TEST_ONE) >= bad);
	check_medium(count);
	printf("ORDER %llu lost %llu good %u bad %u s %llu %s\n",
	       (unsigned long long)ms,
	       (unsigned long long)(DROPPED(TEST_ONE) - bad),
	       count - bad,
	       bad,
	       (unsigned long long)((now_ms - first_prepare_ms) / 1000U),
	       pattern);
}

#endif /* GIVE_UP_REAL_OBJECTS */

/*
 * The flush fails for ever, at once or after 70 s, while the pages that are
 * dirty and the dirty lines of the disk change at random at every try: it
 * ends all the same.  One that fails at once gives up after 8 to 60 tries, as
 * the waits add up.  One that fails after 70 s is past the limit at every try,
 * and goes on only after a try that left fewer pages or lines.  The number
 * gives the pages, the time and the order.
 */
static void
lines_adversary(void)
{
	struct shutdown_limit *limit;
	uint64_t least;
	uint64_t least_lines;
	unsigned pages;
	unsigned index;
	unsigned tries;
	int slow;

	pages = (argument_number / 60U) % 2U != 0 ? 12U : 5U;
	random_state = argument_number;
	add(TEST_ONE, "one", 0);
	store(TEST_ONE, pages, 0);
	volumes[TEST_ONE].flush_error = ETIMEDOUT;
	slow = argument_number / 120U != 0;
	volumes[TEST_ONE].flush_ms = slow ? 70000 : 0;
	limit = &roots[TEST_ONE].i_mount->m_shutdown;

	for (tries = 1; tries <= TRIES; tries++) {
		for (index = 0; index < pages; index++) {
			if (draw(2) != 0)
				redirty(TEST_ONE, index);
			else
				volumes[TEST_ONE].page[index].dirty = 0;
		}
		volumes[TEST_ONE].lines = draw(21);

		/* What the try has to get under: at the first, what is dirty now. */
		least = limit->least;
		least_lines = limit->least_lines;
		if (tries == 1) {
			least = dirty(TEST_ONE);
			least_lines = 0;
		}
		if (system_shutdown_prepare() == 0)
			break;
		if (slow)
			CHECK(limit->least < least || limit->least_lines < least_lines);
		pass_ms(5000);
	}

	printf("adversary tries %u\n", tries);
	CHECK(tries <= 60);
	if (!slow)
		CHECK(tries >= 8);
	CHECK(GAVE_UP(TEST_ONE));
}

/*
 * A scenario by name, which page write-back it runs over (ONLY_OWN, BOTH or
 * ONLY_KERNEL), and whether it takes a number.
 */
struct scenario {
	const char *name;
	void (*run)(void);
	int real;
	int numbered;
};

#define ONLY_OWN	0
#define BOTH		1
#define ONLY_KERNEL	2

static const struct scenario scenarios[] = {
	{ "healthy", healthy, 1, 0 },
	{ "slow-failure", slow_failure, 1, 0 },
	{ "slow-failure-plain", slow_failure_plain, 1, 0 },
	{ "others-written", others_written, 1, 0 },
	{ "quick-failure", quick_failure, 1, 0 },
	{ "quick-flush", quick_flush, 1, 0 },
	/* The kernel's pass cannot be held to one good page a try. */
	{ "progress", progress, 0, 0 },
	{ "other-slow", other_slow, 1, 0 },
	/* The kernel's pass writes one file at a time, so no requests end together. */
	{ "parallel", parallel, 0, 0 },
	{ "parallel-success", parallel_success, 1, 0 },
	{ "no-stop", no_stop, 1, 0 },
	{ "no-stop-slow", no_stop_slow, 1, 0 },
	{ "late-reads", late_reads, 1, 0 },
	{ "other-thread", other_thread, 1, 0 },
	{ "long-gaps", long_gaps, 1, 0 },
	{ "pass-cut", pass_cut, 1, 0 },
	{ "revoked-late", revoked_late, 1, 0 },
	{ "slow-recovery", slow_recovery, 1, 0 },
	{ "slow-recovery-flush", slow_recovery_flush, 1, 0 },
	{ "unmount-stuck", unmount_stuck, 1, 0 },
	{ "unmount-stopped", unmount_stopped, 1, 0 },
	{ "unmount-in-sync", unmount_in_sync, 1, 0 },
	{ "readers-stuck", readers_stuck, 1, 0 },
	{ "sync-only", sync_only, 1, 0 },
	{ "short-revoked-late", short_revoked_late, 1, 0 },
	{ "short-slow-recovery", short_slow_recovery, 1, 0 },
	{ "short-recovered", short_recovered, 1, 0 },
	{ "short-recovered-clean", short_recovered_clean, 1, 0 },
	{ "lines-in-turn", lines_in_turn, 1, 0 },
	{ "lines-after-pages", lines_after_pages, 1, 0 },
	{ "dead-times-one-6", dead_times_one_6, 1, 0 },
	{ "dead-times-one-30", dead_times_one_30, 1, 0 },
	{ "dead-times-one-90", dead_times_one_90, 1, 0 },
	{ "dead-times-40-6", dead_times_40_6, 1, 0 },
	{ "dead-times-40-30", dead_times_40_30, 1, 0 },
	{ "dead-times-40-90", dead_times_40_90, 1, 0 },
	{ "short-after-long", short_after_long, 1, 0 },
	{ "short-after-long-stuck", short_after_long_stuck, 1, 0 },
	{ "recovered-kept", recovered_kept, 1, 0 },
	{ "writing-again-kept", writing_again_kept, 1, 0 },
	{ "finish-again", finish_again, 1, 0 },
	{ "unflushed-lines", unflushed_lines, 1, 0 },
	{ "nomem-keeps-eio", nomem_keeps_eio, 1, 0 },
	{ "nomem-keeps-eio-backend", nomem_keeps_eio_backend, 1, 0 },
	{ "healthy-first", healthy_first, 1, 0 },
	{ "known-last", known_last, 1, 0 },
	{ "rest-next-time", rest_next_time, 1, 0 },
	{ "retried-kept", retried_kept, 1, 0 },
	{ "retried-beside-broken", retried_beside_broken, 1, 0 },
	{ "passing-then-broken", passing_then_broken, 1, 0 },
	{ "passing-kept", passing_kept, 1, 0 },
	{ "private-writer", private_writer, 1, 0 },
	{ "private-sync", private_sync, 1, 0 },
	{ "given-up-skipped", given_up_skipped, 1, 0 },
	{ "stopped-barrier-slow", stopped_barrier_slow, 1, 0 },
	{ "failing-in-turn", failing_in_turn, 1, 0 },
	{ "late-single-failure", late_single_failure, 1, 0 },
	{ "told-once", told_once, 1, 0 },
	{ "stop-waits", stop_waits, 1, 0 },
	{ "notice-quick", notice_quick, 1, 0 },
	{ "notice-long", notice_long, 1, 0 },
	{ "notice-early-wake", notice_early_wake, 1, 0 },
	{ "notice-names", notice_names, 1, 0 },
	{ "notice-late-end", notice_late_end, 1, 0 },
	{ "notice-flush", notice_flush, 1, 0 },
	{ "notice-retry", notice_retry, 1, 0 },
	{ "notice-written", notice_written, 1, 0 },
	{ "notice-next-try", notice_next_try, 1, 0 },
	{ "notice-two-tries", notice_two_tries, 1, 0 },
	{ "notice-no-thread", notice_no_thread, 1, 0 },
	{ "each-once-slow", each_once_slow, 1, 0 },
	{ "each-once", each_once, 1, 0 },
	{ "each-once-few", each_once_few, 1, 0 },
	{ "long-single", long_single, 1, 0 },
	{ "fail-twice", fail_twice, 1, 0 },
	{ "fail-twice-slow", fail_twice_slow, 1, 0 },
	{ "dead-many", dead_many, 1, 0 },
	{ "advanced-then-broken", advanced_then_broken, 1, 0 },
	{ "flush-after-progress", flush_after_progress, 1, 0 },
#ifdef GIVE_UP_REAL_OBJECTS
	{ "one-broken", one_broken, ONLY_KERNEL, 0 },
	{ "one-broken-timeout", one_broken_timeout, ONLY_KERNEL, 0 },
	{ "one-broken-slow", one_broken_slow, ONLY_KERNEL, 0 },
	{ "one-broken-last", one_broken_last, ONLY_KERNEL, 0 },
	{ "one-broken-last-few", one_broken_last_few, ONLY_KERNEL, 0 },
	{ "twice-then-once", twice_then_once, ONLY_KERNEL, 0 },
	{ "two-broken-late", two_broken_late, ONLY_KERNEL, 0 },
	{ "mapped-files", mapped_kept, ONLY_KERNEL, 0 },
	{ "mapped-behind-broken", mapped_behind_broken, ONLY_KERNEL, 0 },
	{ "notice-recount", notice_recount, ONLY_KERNEL, 0 },
	{ "many-pages", many_pages, ONLY_KERNEL, 0 },
	{ "broken-run", broken_run, ONLY_KERNEL, 0 },
	{ "first-try-long", first_try_long, ONLY_KERNEL, 0 },
	{ "first-try-long-once", first_try_long_once, ONLY_KERNEL, 0 },
	{ "first-try-long-last", first_try_long_last, ONLY_KERNEL, 0 },
	{ "first-request-dead", first_request_dead, ONLY_KERNEL, 0 },
	{ "first-late-once", first_late_once, ONLY_KERNEL, 0 },
	{ "first-late-broken", first_late_broken, ONLY_KERNEL, 0 },
	{ "dies-midway", dies_midway, ONLY_KERNEL, 0 },
	{ "two-walks", two_walks, ONLY_KERNEL, 0 },
	{ "new-while-writing", new_while_writing, ONLY_KERNEL, 0 },
	{ "one-broken-anywhere", one_broken_anywhere, ONLY_KERNEL, 1 },
	{ "random-orders", random_orders, ONLY_KERNEL, 1 },
#endif
	{ "lines-adversary", lines_adversary, ONLY_OWN, 1 },
	{ "notice-first", notice_first, BOTH, 0 },
	{ "notice-rest-ends", notice_rest_ends, BOTH, 0 },
	{ "notice-clock", notice_clock, BOTH, 0 },
	{ "notice-tries", notice_tries, BOTH, 0 },
	{ "quiet-request", quiet_request, BOTH, 0 },
	{ "quiet-gaps", quiet_gaps, BOTH, 0 },
	{ "quiet-lines", quiet_lines, BOTH, 0 },
	{ "quiet-disks", quiet_disks, BOTH, 0 },
	{ "quiet-one-thread", quiet_one_thread, BOTH, 0 },
	{ "quiet-no-thread", quiet_no_thread, BOTH, 0 },
	{ "quiet-spare-then-made", quiet_spare_then_made, BOTH, 0 },
	{ "spare-unused", spare_unused, BOTH, 0 }
};

#include "disk-media-status.inc"

/* Runs the scenario named, or lists the names. */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	if (argc >= 3)
		argument_number = strtoul(argv[2], NULL, 10);

	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
#ifdef GIVE_UP_REAL_OBJECTS
		if (scenarios[index].real == ONLY_OWN)
			continue;
#endif
		/* The names listed are those that run without a number. */
		if (argc < 2) {
			if (!scenarios[index].numbered)
				printf("%s\n", scenarios[index].name);
			continue;
		}
		if (kern_strcmp(argv[1], scenarios[index].name) != 0)
			continue;

		setup();
		scenarios[index].run();
		printf("%s: PASS\n", argv[1]);
		fflush(NULL);
		_Exit(0);
	}

	/* A name that no scenario has fails. */
	if (argc >= 2)
		return 2;
	return 0;
}

/* Gives the preparation the limit the scenario chose. */
void
__wrap_shutdown_limit_begin(
	uint64_t limit)
{
	if (limit_ms != 0)
		limit = limit_ms;
	preparations++;
	limit_beginning = 1;
	__real_shutdown_limit_begin(limit);
	limit_beginning = 0;
}

/* Makes the disks and mounts the root. */
static void
setup(void)
{
	static const char *const names[TEST_DISKS] = { "root0", "sda", "sdb", "nvme0p1", "nvme0p2" };
	struct fat_mount_args args;
	unsigned index;

	for (index = 0; index < TEST_DISKS; index++) {
		kern_strcpy(disks[index].d_name, names[index]);
		disks[index].d_block_size = 512;
		disks[index].d_block_count = 2048;
		refcount_init(&disks[index].d_refs, 1);
		roots[index].i_type = INODE_DIR;
		roots[index].i_ino = 2;
		refcount_init(&roots[index].i_refs, 1);
	}
#ifdef GIVE_UP_REAL_OBJECTS
	file_operations.fsync = test_file_fsync;
#endif

	mount_reset();
	CHECK(filesystem_register(&volume_type) == 0);
	CHECK(filesystem_register(&plain_type) == 0);
	kern_memset(&args, 0, sizeof(args));
	args.fspec = names[TEST_ROOT];
	CHECK(mount_root_create("volume", 0, &args, NULL) == 0);
}

/* Mounts a disk at a name under the root, behind the writer where asked. */
static void
add(
	enum test_disk disk,
	const char *name,
	int writer_wanted)
{
	struct fat_mount_args args;
	struct path directory;
	const char *type;
	int error;

	with_writer = writer_wanted;
	type = "volume";
	if (without_stop)
		type = "plain";

	kern_memset(&args, 0, sizeof(args));
	args.fspec = disks[disk].d_name;
	path_set(&directory, mount_root_get_ref(), &roots[TEST_ROOT]);
	mount_release(directory.p_mount);
	error = mount_at(type, &directory, name, 0, &args, NULL);
	printf("mount %s: %d\n", name, error);
	CHECK(error == 0);
	path_release(&directory);
}

/* Leaves dirty pages, the first ones bad, each in a file of its own. */
static void
store(
	enum test_disk disk,
	unsigned count,
	unsigned bad)
{
	struct writeback_ticket ticket;
	struct page_state *page;
	unsigned index;
	int error;

	for (index = 0; index < count; index++) {
		page = &volumes[disk].page[index];
		page->dirty = 1;
		page->bad = index < bad;

		/* Charges the page to the volume's writer, where it has one. */
		kern_memset(&ticket, 0, sizeof(ticket));
		error = writeback_mount_admit(roots[disk].i_mount, &ticket);
		if (error == 0) {
			page->budget = ticket.budget;
			writeback_ticket_commit(&ticket, KERN_PAGE_SIZE);
			writeback_ticket_release(&ticket);
		}

#ifdef GIVE_UP_REAL_OBJECTS
		publish(disk, index, page->budget);
#endif
	}
}

#ifdef GIVE_UP_REAL_OBJECTS
/* Publishes a file of pages_each dirty pages, each with a content of its own. */
static void
publish(
	enum test_disk disk,
	unsigned index,
	struct writeback_budget *budget)
{
	struct file_page *file;
	struct vm_object_page *page;
	struct content *content;
	unsigned k;

	file = &files[disk][index];
	file->pages = pages_each;
	file->inode.i_mount = roots[disk].i_mount;
	file->inode.i_ino = FIRST_INO + index;
	refcount_init(&file->inode.i_refs, 1);
	file->file.f_ops = &file_operations;
	file->object.inode = &file->inode;
	file->object.file = &file->file;
	file->object.write_file = &file->file;
	file->object.logical_size = (off_t)(file->pages * 2U - 1U) * (off_t)KERN_PAGE_SIZE;
	file->object.registry_generation = ++object_registry_generation;
	refcount_init(&file->object.refs, 1);
	file->object.next = shared_objects;
	shared_objects = &file->object;
	file->object.hash_next = object_hash[0];
	object_hash[0] = &file->object;

	for (k = 0; k < file->pages; k++) {
		content = calloc(1, KERN_PAGE_SIZE);
		CHECK(content != NULL);
		content->disk = (unsigned)disk;
		content->file = index;
		content->page = k;
		content->version = 1;
		page = &file->page[k];
		page->owner = &file->object;
		page->offset = (off_t)(k * 2U) * (off_t)KERN_PAGE_SIZE;
		page->pmem.paddr = (hal_physaddr_t)(uintptr_t)content;
		page->pmem.size = KERN_PAGE_SIZE;
		page->writeback_budget = k == 0 ? budget : NULL;
		file->resident[k] = 1;
		if (clean_first && index == 0) {
			page->writeback_budget = NULL;
			continue;
		}

		/* One stored to through a mapping alone is dirty only once that is revoked. */
		if (mapped_only == index + 1U) {
			if (page->writeback_budget != NULL)
				writeback_budget_clean(page->writeback_budget, KERN_PAGE_SIZE);
			page->writeback_budget = NULL;
			volumes[disk].page[index].budget = NULL;
			page->mapping_count = 1;
			file->object.store_mapped = 1;
			unseen_store = page;
			continue;
		}
		vm_object_page_dirty_mark(page);
	}
}
#endif

/* Leaves a page of a volume dirty again, after it was written. */
static void
redirty(
	enum test_disk disk,
	unsigned index)
{
	volumes[disk].page[index].dirty = 1;
#ifdef GIVE_UP_REAL_OBJECTS
	((struct content *)(uintptr_t)files[disk][index].page[0].pmem.paddr)->version++;
	files[disk][index].page[0].dirty_generation = 0;
	vm_object_page_dirty_mark(&files[disk][index].page[0]);
#endif
}

/* The medium takes every page of a volume again. */
static void
heal(
	enum test_disk disk)
{
	unsigned index;

	for (index = 0; index < PAGES; index++)
		volumes[disk].page[index].bad = 0;
}

/* Counts the pages of a volume that are still to be written. */
static unsigned
dirty(
	enum test_disk disk)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < PAGES; index++) {
#ifdef GIVE_UP_REAL_OBJECTS
		unsigned k;

		for (k = 0; k < files[disk][index].pages; k++) {
			if (files[disk][index].resident[k] &&
			    (files[disk][index].page[k].flags & VM_OBJECT_PAGE_DIRTY) != 0)
				count++;
		}
#else
		if (volumes[disk].page[index].dirty)
			count++;
#endif
	}
	return count;
}

/* Plays init: one try after another, 5 seconds apart for 12, then a minute apart. */
static unsigned
shut_down(
	uint64_t slept)
{
	uint64_t before;
	unsigned tries;
	int error;

	first_prepare_ms = now_ms;
	preparing_ms = 0;
	for (tries = 1; tries <= TRIES; tries++) {
		before = now_ms;
		error = system_shutdown_prepare();
		preparing_ms += now_ms - before;
		if (error == 0)
			break;
		if (live_notices)
			shutdown_limit_retry();
		if (slept != 0)
			pass_ms(slept);
		else if (tries <= 12)
			pass_ms(5000);
		else
			pass_ms(60000);
	}

	printf("the shutdown took %u tries and %llu ms\n", tries,
	       (unsigned long long)(now_ms - first_prepare_ms));
	return tries;
}

/* A disk's dirty lines of the buffer cache, as many as the scenario says. */
uint64_t
buf_dirty_lines(
	struct disk *disk)
{
	CHECK(disk >= disks && disk < disks + TEST_DISKS);
	return volumes[disk - disks].lines;
}

/* The disk a mount is on. */
static unsigned
number_of(
	const struct mount *mountp)
{
	CHECK(mountp->m_disk >= disks && mountp->m_disk < disks + TEST_DISKS);
	return (unsigned)(mountp->m_disk - disks);
}

/* One write of a page of a volume: what it answers, and the time it takes. */
static int
page_write(
	struct mount *mountp,
	unsigned index)
{
	struct volume *volume;
	struct page_state *page;
	uint64_t started;
	unsigned together;
	int error;

	volume = &volumes[number_of(mountp)];
	page = &volume->page[index];

	/* A lost medium refuses at once, and so does a volume that was stopped. */
	error = disk_media_status(mountp->m_disk);
	if (error != 0)
		return error;
	if (volume->stopped) {
		started = now_ms;
		pass_ms(volume->stopped_ms);
		if (volume->stopped_ms != 0)
			shutdown_limit_request(started, EROFS);
		return EROFS;
	}

	/* A want of memory asks the disk nothing. */
	if (page->passing != 0) {
		page->passing--;
		return ENOMEM;
	}

	/* A good page is written, and the disk layer reports that too. */
	if (!page->bad) {
		/* One that passes when written again fails a request first. */
		if (page->retried) {
			started = now_ms;
			pass_ms(volume->page_ms);
			shutdown_limit_request(started, volume->page_error);
		}
		started = now_ms;
		pass_ms(volume->good_ms);
		shutdown_limit_request(started, 0);
		shutdown_limit_written(KERN_PAGE_SIZE);
		if (volume->written_at == 0)
			volume->written_at = now_ms;
		return 0;
	}

	/* A bad page fails after its time, which the disk layer reports to the limit. */
	volume->tried++;
	started = now_ms;
	for (together = 0; together < volume->alongside; together++) {
		pass_ms(1000);
		shutdown_limit_request(started, 0);
	}
	pass_ms(volume->page_ms);
	if (hand_over_at != 0 && volume->tried == (unsigned)hand_over_at)
		hand_to(0);
	for (together = volume->parallel; together > 1; together--)
		shutdown_limit_request(started, volume->page_error);
	shutdown_limit_request(started, volume->page_error);

	/* Another thread's request fails meanwhile. */
	if (volume->foreign_ms != 0) {
		pass_ms(volume->foreign_ms);
		self = &writers[0];
		shutdown_limit_request(now_ms - volume->foreign_ms, volume->page_error);
		self = &preparer;
	}

	/* The medium goes with the failure. */
	if (volume->revoke)
		disks[number_of(mountp)].d_parent->d_media_revoked = 1;

	/* A page that heals takes the write after the failures it has left. */
	if (page->once != 0) {
		page->once--;
		if (page->once == 0)
			page->bad = 0;
	}
	return volume->page_error;
}

#ifndef GIVE_UP_REAL_OBJECTS

/* Takes a page out of what is to be written. */
static void
clean(
	struct mount *mountp,
	struct page_state *page,
	int lost)
{
	page->dirty = 0;
	if (page->budget != NULL)
		writeback_budget_clean(page->budget, KERN_PAGE_SIZE);
	page->budget = NULL;
	if (lost)
		(void)atomic_u64_fetch_add_relaxed(&mountp->m_pages_dropped, 1);
}

/* A pass over the files, asking after each what the kernel's pass asks; with barriers or without. */
static int
pass(
	struct mount *mountp,
	int barrier)
{
	struct volume *volume;
	struct page_state *page;
	unsigned index;
	unsigned good;
	int stopped;
	int error;
	int first_error;
	int over;

	volume = &volumes[number_of(mountp)];
	first_error = 0;
	good = 0;
	for (index = 0; index < PAGES; index++) {
		page = &volume->page[index];
		if (!page->dirty)
			continue;
		if (writeback_pass_ends())
			return EAGAIN;

		/* A pass writes only so many good pages where the scenario says so. */
		if (!page->bad && !volume->stopped &&
		    volume->good_limit != 0 && good >= volume->good_limit)
			continue;

		stopped = volume->stopped;
		error = page_write(mountp, index);
		if (error == 0) {
			good++;
			clean(mountp, page, 0);
		} else {
			/* A stopped volume's page goes, and so does one that failed three times. */
			if (stopped && error == EROFS)
				clean(mountp, page, 1);
			if (error == EIO && ++page->failures == 3)
				clean(mountp, page, 1);
			if (first_error == 0)
				first_error = error;
		}

		/* The barrier of a file on a stopped volume takes its time. */
		if (barrier && stopped && volume->barrier_ms != 0) {
			volume->barriers++;
			pass_ms(volume->barrier_ms);
		}

		/* The shutdown may end the pass here. */
		over = shutdown_limit_file(mountp, error, SHUTDOWN_FILE_DIRTY);
		if (over)
			return first_error;

		/* The requests of a parallel write end together. */
		if (error != 0 && volume->parallel != 0)
			return error;
	}
	return first_error;
}

int
vm_object_sync_mount_buffer(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	(void)scratch;
	(void)capacity;
	return pass(mountp, 1);
}

int
vm_object_writeback_mount(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	(void)scratch;
	(void)capacity;
	return pass(mountp, 0);
}

uint64_t
vm_object_mount_dirty_pages(
	struct mount *mountp,
	uint64_t *files_left)
{
	*files_left = dirty((enum test_disk)number_of(mountp));
	return *files_left;
}

#else /* GIVE_UP_REAL_OBJECTS */

/* The file whose object this is. */
static struct file_page *
file_of_page(
	const struct vm_object *object)
{
	return (struct file_page *)((char *)(uintptr_t)object -
	    __builtin_offsetof(struct file_page, object));
}

/* The barrier of a file: a stopped volume refuses it. */
static int
test_file_fsync(
	struct file *file)
{
	struct file_page *state;
	unsigned disk;

	state = (struct file_page *)((char *)file - __builtin_offsetof(struct file_page, file));
	disk = number_of(state->inode.i_mount);
	if (volumes[disk].stopped) {
		if (volumes[disk].barrier_ms != 0) {
			volumes[disk].barriers++;
			pass_ms(volumes[disk].barrier_ms);
		}
		return EROFS;
	}
	return 0;
}

int
vm_object_io_write_pages(
	struct inode *target,
	off_t base,
	struct vm_object_page *const *run,
	unsigned count,
	size_t length,
	const struct io_context *context,
	vm_object_write_fallback fallback,
	void *argument)
{
	struct content *content;
	unsigned disk;
	unsigned index;
	int error;

	(void)length;
	(void)context;
	(void)fallback;
	(void)argument;
	CHECK(count == 1 && base == run[0]->offset);
	disk = number_of(target->i_mount);
	index = (unsigned)(target->i_ino - FIRST_INO);
	if (page_meanwhile != NULL)
		page_meanwhile(index);

	/* The medium takes the content of a write that succeeds. */
	error = page_write(target->i_mount, index);
	if (error == 0) {
		content = (struct content *)(uintptr_t)run[0]->pmem.paddr;
		medium[disk][index][content->page] = *content;
		CHECK(written_count < sizeof(written_order) / sizeof(written_order[0]));
		written_order[written_count++] = index;
	}
	return error;
}

int
vm_object_page_io_candidate(
	const struct vm_object *object)
{
	(void)object;
	return 1;
}

int
file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	(void)file;
	(void)kind;
	(void)internal_flags;
	kern_memset(io, 0, sizeof(*io));
	io->offset = offset;
	return 0;
}

void file_io_end(struct file_io *io) { (void)io; }
ssize_t file_io_transfer(struct file_io *io, void *buffer, size_t length) { (void)io; (void)buffer; (void)length; CHECK(0); return 0; }

struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *object,
	uint64_t offset)
{
	struct file_page *file;
	unsigned k;

	file = file_of_page(object);
	for (k = 0; k < file->pages; k++) {
		if (file->resident[k] && (uint64_t)file->page[k].offset >= offset)
			return &file->page[k];
	}
	return NULL;
}

struct vm_object_page *
vm_object_page_after(
	const struct vm_object *object,
	const struct vm_object_page *page)
{
	return vm_object_page_at_or_after(object, (uint64_t)page->offset + 1U);
}

void
vm_object_page_index_remove(
	struct vm_object *object,
	struct vm_object_page *page)
{
	struct file_page *file;

	file = file_of_page(object);
	file->resident[page - file->page] = 0;
}

int
vm_object_page_overlaps(
	const struct vm_object_page *page,
	uint64_t start,
	uint64_t end)
{
	return (uint64_t)page->offset < end && (uint64_t)page->offset + KERN_PAGE_SIZE > start;
}

void
vm_object_clear_page_dirty_locked(
	struct vm_object_page *page)
{
	vm_object_page_dirty_unlink(page);
	if (page->writeback_budget != NULL)
		writeback_budget_clean(page->writeback_budget, KERN_PAGE_SIZE);
	page->writeback_budget = NULL;
	page->flags &= ~(VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED);
	page->dirty_generation = 0;
}

int vm_object_has_dirty_pages_locked(struct vm_object *object) { return object->dirty_pages != NULL; }
void vm_object_sync_inode_end(struct vm_object *object, int error) { (void)error; vm_object_operation_end(object); if (refcount_put(&object->refs)) vm_object_destroy(object); }
void vm_object_sync_inode_end_unrecorded(struct vm_object *object, int error) { vm_object_sync_inode_end(object, error); }
int vm_object_operation_begin(struct vm_object *object) { object->active_operations++; return 0; }
void vm_object_operation_end(struct vm_object *object) { CHECK(object->active_operations != 0); object->active_operations--; }
unsigned vm_object_operation_end_locked(struct vm_object *object) { vm_object_operation_end(object); return 0; }
void vm_object_operation_end_finish(struct vm_object *object, unsigned ended) { (void)object; (void)ended; }
uint64_t vm_object_next_generation(struct vm_object *object) { return ++object->generation; }
uint64_t vm_object_next_inode_content_generation_locked(struct inode *target) { return ++target->i_vm_content_generation; }
uint64_t vm_object_next_inode_resize_generation_locked(struct inode *target) { return ++target->i_vm_resize_generation; }
unsigned vm_object_hash_index(const struct inode *target) { (void)target; return 0; }
bool vm_object_registry_lock(void) { return false; }
void vm_object_registry_unlock(bool enabled) { (void)enabled; }
int vm_object_inode_unnamed(const struct inode *target) { (void)target; return 0; }
int vm_object_mount_reserved(const struct vm_object *object) { (void)object; return 0; }
void vm_object_prefetch_retire(struct vm_object_page *page) { (void)page; }
void vm_object_page_isync_drop(struct vm_object_page *page) { (void)page; }
int vfs_clear_setid_on_writeback(struct inode *target) { (void)target; return 0; }
void vfs_note_mapped_store(struct inode *target) { (void)target; }
void vm_metadata_enter(void) { }
void vm_metadata_leave(void) { }
void vm_object_free_page(struct vm_object_page *page) { CHECK((page->flags & VM_OBJECT_PAGE_DIRTY) == 0); }
int vm_object_wait_resize(struct vm_object *object) { (void)object; CHECK(0); return 0; }
int vm_object_wait_registry_transition(struct vm_object *object, uint64_t sequence) { (void)object; (void)sequence; CHECK(0); return 0; }

/* Only the doomed object goes: it is unlinked from the registry and freed. */
void
vm_object_destroy(
	struct vm_object *object)
{
	struct vm_object **link;

	CHECK(doomed_file != NULL && object == &doomed_file->object);
	for (link = &shared_objects; *link != object; link = &(*link)->next)
		CHECK(*link != NULL);
	*link = object->next;
	for (link = &object_hash[0]; *link != object; link = &(*link)->hash_next)
		CHECK(*link != NULL);
	*link = object->hash_next;
	free(doomed_file);
	doomed_file = NULL;
}

int vm_object_cache_discard_inode(struct inode *target) { (void)target; CHECK(0); return 0; }
int
vmspace_object_page_revoke(
	struct vm_object_page *page,
	uint32_t *observed)
{
	page->mapping_count = 0;
	*observed = 0;
	if (page == unseen_store) {
		*observed = HAL_SPACE_PAGE_DIRTY;
		unseen_store = NULL;
	}
	return 0;
}
int
vmspace_object_page_write_protect(
	struct vm_object_page *page,
	uint32_t *observed)
{
	*observed = 0;
	if (page == unseen_store) {
		*observed = HAL_SPACE_PAGE_DIRTY;
		unseen_store = NULL;
	}
	return 0;
}
void *kern_malloc(size_t size) { return malloc(size); }
void kern_free(void *pointer) { free(pointer); }

struct vm_object *
vm_object_find_by_inode_locked(
	struct inode *target)
{
	struct vm_object *object;

	for (object = shared_objects; object != NULL; object = object->next) {
		if (object->inode == target)
			return object;
	}
	return NULL;
}

#endif /* GIVE_UP_REAL_OBJECTS */

/* The file system's sync: its flush, which fails as the scenario says. */
static int
volume_sync(
	struct mount *mountp)
{
	struct volume *volume;
	void (*meanwhile)(void);
	uint64_t started;
	int error;

	volume = &volumes[number_of(mountp)];
	error = disk_media_status(mountp->m_disk);
	if (error != 0)
		return error;
	if (volume->stopped)
		return EROFS;
	if (volume->sync_error != 0)
		return volume->sync_error;

	/* Another thread's work comes while the flush is under way. */
	meanwhile = volume->meanwhile;
	volume->meanwhile = NULL;
	if (meanwhile != NULL)
		meanwhile();

	if (volume->flush_error != 0) {
		started = now_ms;
		pass_ms(volume->flush_ms);
		shutdown_limit_request(started, volume->flush_error);
		if (volume->flush_recovers)
			return 0;
		return volume->flush_error;
	}

	volume->syncs++;
	return 0;
}

static void
volume_stop(
	struct mount *mountp,
	const char *reason,
	int error)
{
	struct volume *volume;
	uint64_t started;

	(void)reason;
	(void)error;
	volume = &volumes[number_of(mountp)];
	volume->stops++;
	volume->stopped = 1;

	/* The stop waits for a request that fails, as a journal that is written out does. */
	if (volume->stop_ms != 0) {
		started = now_ms;
		pass_ms(volume->stop_ms);
		shutdown_limit_request(started, EIO);
	}
}

static int
volume_stopped(
	struct mount *mountp)
{
	return volumes[number_of(mountp)].stopped;
}

static int
volume_mount(
	struct mount *mountp)
{
	mountp->m_root = &roots[number_of(mountp)];
	inode_ref(mountp->m_root);
	mountp->m_root->i_mount = mountp;
	return 0;
}

static int
volume_writeback(
	struct file *file,
	off_t offset,
	size_t length)
{
	(void)file;
	(void)offset;
	(void)length;
	return 0;
}

static int
volume_wants_writer(
	struct mount *mountp)
{
	(void)mountp;
	return with_writer;
}

/* Writing a disk's dirty lines back fails where the scenario says so. */
int
buf_sync(
	struct disk *disk)
{
	return volumes[disk - disks].lines_error;
}

/* The flush of a disk's cache, which is counted. */
int
bio_flush(
	struct disk *disk)
{
	flushed[disk - disks]++;

	/* A flush that lasts runs the notice of this preparation, which ends with it. */
	if (flush_ms != 0 && live_notices) {
		pass_ms(flush_ms);
		flush_ms = 0;
	} else if (flush_ms != 0) {
		prepare_ends_at = now_ms + flush_ms;
		flush_ms = 0;
		notice_entry(notice_argument);
	}

	return disk_media_status(disk);
}

int
readahead_boundary_begin(
	struct readahead_boundary *boundary,
	struct mount *mountp)
{
	(void)boundary;
	if (mountp != NULL)
		return 0;
	return boundary_error;
}

uint64_t clock_ticks(void) { return now_ms; }
struct thread *thread_current(void) { return self; }

/* Runs the writer until it waits, or gives the test's thread its turn back. */
static void
hand_to(
	int who)
{
	int me;

	me = self_turn;
	pthread_mutex_lock(gate);
	turn = who;
	pthread_cond_broadcast(turned);
	while (turn != me)
		pthread_cond_wait(turned, gate);
	pthread_mutex_unlock(gate);
}

/* The first writer's thread, which starts when it is given its turn. */
static void *
writer_main(
	void *argument)
{
	(void)argument;
	self = &writers[0];
	self_turn = 1;
	pthread_mutex_lock(gate);
	while (turn != 1)
		pthread_cond_wait(turned, gate);
	pthread_mutex_unlock(gate);
	writer_entry(writer_argument);
	return NULL;
}

/* Makes a thread for each writer; only the first one ever runs. */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	unsigned long id;

	(void)priority;

	/* The thread the limit keeps from boot. */
	if (spare_making) {
		spare_entry = entry;
		spare_argument = argument;
		*result = &spare_thread;
		return 0;
	}

	/* The thread a preparation asks for is run by the scenario, if at all. */
	if (limit_beginning) {
		if (notice_error != 0)
			return notice_error;
		if (refused >> (preparations > 32U ? 31U : preparations - 1U) & 1U)
			return ENOMEM;
		notice_entry = entry;
		notice_argument = argument;
		notice_made++;
		*result = &notice_thread;
		return 0;
	}

	CHECK(writer_count < WRITERS);
	*result = &writers[writer_count];
	writer_count++;
	if (writer_entry != NULL)
		return 0;

	writer_entry = entry;
	writer_argument = argument;
	CHECK(pthread_create(&id, NULL, writer_main, NULL) == 0);
	return 0;
}

/* A live thread for the lines: it waits for its turn, and gives it back when it ends. */
static void *
live_main(
	void *argument)
{
	struct live_notice *notice;

	notice = argument;
	self = &notice->thread;
	self_turn = 2 + (int)(notice - live);
	pthread_mutex_lock(gate);
	while (turn != self_turn)
		pthread_cond_wait(turned, gate);
	pthread_mutex_unlock(gate);

	notice->entry(notice->argument);

	notice->ended = 1;
	pthread_mutex_lock(gate);
	turn = 0;
	pthread_cond_broadcast(turned);
	pthread_mutex_unlock(gate);
	return NULL;
}

/* Starts a live thread, which runs at once up to its first sleep. */
static void
live_start(
	void (*entry)(void *),
	void *argument)
{
	struct live_notice *notice;
	unsigned long id;

	CHECK(live_count < LIVE_NOTICES && self_turn == 0);
	notice = &live[live_count];
	live_count++;
	notice->entry = entry;
	notice->argument = argument;
	CHECK(pthread_create(&id, NULL, live_main, notice) == 0);
	hand_to(2 + (int)(notice - live));
}

/*
 * Moves the clock on.  The live threads whose sleeps end on the way run at
 * their times, the earliest first.
 */
static void
pass_ms(
	uint64_t ms)
{
	struct live_notice *next;
	uint64_t until;
	unsigned index;

	until = now_ms + ms;
	while (self_turn == 0) {
		next = NULL;
		for (index = 0; index < live_count; index++) {
			if (live[index].ended || live[index].wake > until)
				continue;
			if (next == NULL || live[index].wake < next->wake)
				next = &live[index];
		}
		if (next == NULL)
			break;
		if (next->wake > now_ms)
			now_ms = next->wake;
		hand_to(2 + (int)(next - live));
	}
	now_ms = until;
}

/* Only the threads for the lines are started on their own, and not waited for. */
void
kern_thread_start_detached(
	struct thread *thread)
{
	if (thread == &spare_thread) {
		spare_started++;
		if (live_notices)
			live_start(spare_entry, spare_argument);
		return;
	}
	CHECK(thread == &notice_thread);
	notice_detached++;
	if (live_notices)
		live_start(notice_entry, notice_argument);
}

/* A sleep of the notice advances the clock, and lets the preparing thread go on at the times chosen. */
void
kern_thread_sleep_until(
	uint64_t deadline)
{
	/* A live thread sleeps until the preparing thread's clock reaches its time. */
	if (self_turn >= 2) {
		live[self_turn - 2].wake = deadline;
		hand_to(0);
		return;
	}

	/* A notice that never ends is a failure. */
	CHECK(sleeps < 64U);
	sleeps++;

	/* A sleep may end early. */
	if (spurious != 0) {
		spurious--;
		return;
	}
	if (sleep_step != 0 && deadline > now_ms + sleep_step)
		deadline = now_ms + sleep_step;

	/* One try ends and the next begins while this thread sleeps. */
	if (retry_in_sleep) {
		retry_in_sleep = 0;
		shutdown_limit_end(1);
		shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	}

	/* The disk takes a page a second into the sleep. */
	if (writes_in_sleep) {
		pass_ms(1000);
		shutdown_limit_written(KERN_PAGE_SIZE);
	}

	/* A volume is written, and the next one is begun. */
	if (settle_at != 0 && deadline >= settle_at) {
		settle_at = 0;
		(void)shutdown_limit_settle(roots[TEST_ONE].i_mount, 0);
	}
	if (volume_at != 0 && deadline >= volume_at) {
		volume_at = 0;
		shutdown_limit_volume(roots[TEST_TWO].i_mount);
	}

	/* The preparation ends at its time. */
	if (prepare_ends_at != 0 && deadline >= prepare_ends_at) {
		now_ms = prepare_ends_at;
		prepare_ends_at = 0;
		shutdown_limit_end(0);
		return;
	}

	if (deadline > now_ms)
		now_ms = deadline;
}

/* Counts the screen being taken back, during which the preparation may end. */
void
kern_text_reveal(
	void)
{
	lines_before_reveal = notice_lines;
	reveals++;
	if (clock_back)
		now_ms = 500;
	if (end_in_reveal)
		shutdown_limit_end(0);
}

/* A wait gives the other thread its turn. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	int me;

	(void)queue;
	(void)lock;
	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(writer_runs);

	me = self != &preparer;
	if (me != 0) {
		pass_tried = volumes[TEST_ONE].tried;
		hand_to(0);
		return 0;
	}
	hand_to(1);
	return 0;
}

/* The volumes hold only what a test gives them: a lost medium's writes go. */
int
vm_object_discard_mount(
	struct mount *mountp,
	uint64_t *bytes)
{
	enum test_disk disk;
	unsigned index;

	disk = (enum test_disk)number_of(mountp);
	*bytes = 0;
	for (index = 0; index < PAGES; index++) {
		if (!volumes[disk].page[index].dirty)
			continue;
#ifdef GIVE_UP_REAL_OBJECTS
		unsigned k;

		for (k = 0; k < files[disk][index].pages; k++) {
			if (files[disk][index].resident[k]) {
				vm_object_clear_page_dirty_locked(&files[disk][index].page[k]);
				*bytes += KERN_PAGE_SIZE;
			}
		}
#else
		clean(mountp, &volumes[disk].page[index], 0);
		*bytes += KERN_PAGE_SIZE;
#endif
		volumes[disk].page[index].dirty = 0;
	}
	return 0;
}

/* The inode cache: a file open on the volume keeps it. */
int
inode_cache_mount_revoked_check(
	struct mount *mountp)
{
	(void)mountp;
	if (open_files != 0)
		return EBUSY;
	return 0;
}

/* The disks' references and lookups. */
struct disk *
disk_find(
	const char *name)
{
	unsigned index;

	for (index = 0; index < TEST_DISKS; index++) {
		if (kern_strcmp(disks[index].d_name, name) == 0) {
			disk_ref(&disks[index]);
			return &disks[index];
		}
	}
	return NULL;
}

int
disk_cache_acquire(
	struct disk *disk,
	struct disk **token)
{
	int error;

	error = disk_media_status(disk);
	if (error != 0)
		return error;
	disk_ref(disk);
	*token = disk;
	return 0;
}

struct disk *
disk_cache_leaf(
	struct disk *token)
{
	while (token->d_parent != NULL)
		token = token->d_parent;
	return token;
}

int
disk_resolve_range(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct disk **leaf,
	uint64_t *mapped)
{
	(void)count;
	*leaf = disk_cache_leaf(disk);
	*mapped = block + disk->d_parent_offset;
	return 0;
}

struct disk *
disk_at(
	unsigned index)
{
	if (index >= TEST_DISKS)
		return NULL;
	disk_ref(&disks[index]);
	return &disks[index];
}

unsigned
disk_snapshot(
	struct disk **out,
	unsigned capacity)
{
	unsigned index;
	unsigned count;

	if (out == NULL || capacity == 0U)
		return 0U;
	count = 0U;
	for (index = 0; index < TEST_DISKS && count < capacity; index++) {
		disk_ref(&disks[index]);
		out[count++] = &disks[index];
	}
	return count;
}

/* Memory for the writer's scratch. */
int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *paddr)
{
	(void)align;
	*paddr = (hal_physaddr_t)(uintptr_t)calloc(1, size);
	if (*paddr == 0)
		return -1;
	return HAL_OK;
}

int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	(void)size;
	free((void *)(uintptr_t)*paddr);
	return HAL_OK;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *text)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, text);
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

	/* The notice's lines are kept, to be read as the screen shows them. */
	if (strstr(format, "shutdown: still") == format ||
	    strstr(format, "shutdown: waiting") == format ||
	    strstr(format, "shutdown: after") == format) {
		CHECK(notice_lines < NOTICE_LINES);
		__builtin_va_start(arguments, format);
		(void)vsnprintf(notice_line[notice_lines], sizeof(notice_line[0]), format, arguments);
		__builtin_va_end(arguments);
		notice_at[notice_lines] = now_ms;
		notice_lines++;
	}

	/* Some scenarios wait to read these in the log. */
	if (strstr(format, "is gone") != NULL)
		gone_logged++;
	if (strstr(format, "gives up on") != NULL)
		told++;
	if (strstr(format, "could not be flushed") != NULL)
		unflushed_logged++;

	__builtin_va_start(arguments, format);
	(void)vprintf(format, arguments);
	__builtin_va_end(arguments);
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

int
inode_lookup(
	struct inode *directory,
	const struct componentname *component,
	struct inode **result)
{
	(void)directory;
	(void)component;
	*result = NULL;
	return ENOENT;
}

void
cache_memory_get_stats(
	struct cache_memory_stats *stats)
{
	kern_memset(stats, 0, sizeof(*stats));
	stats->target_bytes = 256U * 1024U * 1024U;
}

/*
 * No lock is waited for here.  Once a scenario watches the writeback's policy,
 * the first mutex taken is that one, and a second owner would wait for ever.
 */
void
mutex_lock(
	struct mutex *mutex)
{
	if (!watch_control)
		return;
	CHECK(mutex != control_held);
	if (control_held == NULL)
		control_held = mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	if (mutex == control_held)
		control_held = NULL;
}

int
mutex_trylock(
	struct mutex *mutex)
{
	if (!watch_control)
		return 1;
	if (mutex == control_held)
		return 0;
	if (control_held == NULL)
		control_held = mutex;
	return 1;
}

/* What a mount of a private volume pulls in with it, which no scenario calls. */
int cwdinfo_init(struct cwdinfo *context, const struct path *root) { (void)context; (void)root; CHECK(0); return 0; }
void cwdinfo_destroy(struct cwdinfo *context) { (void)context; CHECK(0); }
int namei_path_at(struct cwdinfo *context, const char *path, struct path *result) { (void)context; (void)path; (void)result; CHECK(0); return 0; }

/* The small services of the kernel, which do nothing here. */
void disk_ref(struct disk *disk) { if (disk != NULL) refcount_get(&disk->d_refs); }
void disk_release(struct disk *disk) { if (disk != NULL) (void)refcount_put_not_last(&disk->d_refs); }
void disk_cache_release(struct disk *token) { disk_release(token); }
int disk_open(struct disk *disk) { disk->d_open_count++; return 0; }
unsigned disk_flush_lost(struct disk *disk) { (void)disk; return 0; }
void disk_close(struct disk *disk) { CHECK(disk->d_open_count != 0); disk->d_open_count--; }
int loop_backing_disk_ref(struct disk *disk, struct disk **backing) { (void)disk; (void)backing; return EOPNOTSUPP; }
int backing_claim_check_mount(struct disk *disk, unsigned flags) { (void)disk; (void)flags; return 0; }
int backing_mutation_begin_disk(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *claim, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)claim; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; }
void readahead_boundary_end(struct readahead_boundary *boundary) { (void)boundary; }
int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional) { (void)kind; (void)bytes; (void)optional; return 0; }
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_release(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void inode_ref(struct inode *inode) { refcount_get(&inode->i_refs); }
void inode_release(struct inode *inode) { (void)refcount_put_not_last(&inode->i_refs); }
void inode_dir_changed(struct inode *inode) { (void)inode; }
void inode_cache_reset(void) { }
void inode_cache_purge_mount(struct mount *mountp) { (void)mountp; }
void inode_cache_retire_namespace(struct mount *mountp) { (void)mountp; }
unsigned inode_cache_discard_mount_dirty(struct mount *mountp) { (void)mountp; return 0; }
void namecache_reset(void) { }
void namecache_purge_mount(struct mount *mountp) { (void)mountp; }
char *kern_path_buffer_get(void) { return path_buffer; }
void kern_path_buffer_put(char *buffer) { (void)buffer; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t ticks) { return ticks; }
void thread_start(struct thread *thread) { (void)thread; }
void sched_yield(void) { }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)lock; (void)enabled; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
int mutex_owned(struct mutex *mutex) { (void)mutex; return 0; }
void waitq_init(struct wait_queue *queue, const char *name) { (void)queue; (void)name; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) { }
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { return (void *)(uintptr_t)paddr; }
size_t hal_space_get_page_size(int level) { (void)level; return KERN_PAGE_SIZE; }
int vm_phys_kernel_take(size_t pages) { (void)pages; return 0; }
void vm_phys_kernel_settle(size_t pages) { (void)pages; }
void vm_phys_kernel_cancel(size_t pages) { (void)pages; }
void vm_phys_kernel_freed(size_t pages) { (void)pages; }
int inode_cache_mount_busy(struct mount *mountp) { (void)mountp; return 0; }

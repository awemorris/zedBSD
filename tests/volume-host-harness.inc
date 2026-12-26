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
#include <kern/system-device.h>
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
#define TEST_CLAIM_MARKS	16U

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

/* What happens while the next wait is under way (NULL: nothing), which is to end that wait. */
static void (*during_wait)(void);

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

/* The flusher's thread, and where one pass of it is left from. */
static void (*flusher_entry)(void *);
static void *flusher_leave[5];
static unsigned flusher_sleeps;
static const struct wait_queue *worker_end;

/* The mount of the volume. */
static struct mount *volume;

/* The root of the namespace. */
static struct inode root_inode;

/* The thread that runs the test, and the clock. */
static struct thread test_thread;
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
static int bad_reads;
static uint64_t fail_cost;

/*
 * How many more writes that reach the range of blocks from nomem_from up to
 * nomem_end fail for want of memory.
 */
static uint64_t nomem_from;
static uint64_t nomem_end;
static unsigned nomem_left;

/* The errno a read gets (0: it works), and how many reads there were. */
static int read_error;
static unsigned read_requests;

/* How many ticks a write that works takes. */
static uint64_t write_cost;

/* How many writes there were, and the first block of each of the last ones. */
static unsigned write_requests;
static uint64_t write_log[TEST_WRITE_LOG];

/* How many writes came as a list of pages. */
static unsigned page_list_writes;

/* The block a claim holds (UINT64_MAX: none), and whether a write reached it. */
static uint64_t claimed_block = UINT64_MAX;
static int claimed_written;

/* How many more questions find that claim before it goes (0: it stays). */
static unsigned claim_answers;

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

/*
 * Where volume_disk begins on the disk "sda", when it is a partition
 * "sda1" (0: volume_disk is "sda" itself); set before setup().
 */
static uint32_t partition_shift;

static int run_scenarios(const struct scenario *table, unsigned count, int argc, char **argv);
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
	room = 64U * 1024U * 1024U;
	room_start = calloc(1, TEST_LEAD + room);
	CHECK(room_start != NULL);
	image = room_start + TEST_LEAD;
	fd = open(path, 0);
	CHECK(fd >= 0);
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
	volume_disk->d_block_size = TEST_SECTOR;
	volume_disk->d_block_count = image_bytes / TEST_SECTOR;
	if (partition_shift != 0)
		volume_disk->d_block_count += partition_shift;
	volume_disk->d_max_transfer_blocks = 128;
	volume_disk->d_ops = &image_ops;
	CHECK(disk_create(volume_disk) == 0);
	if (partition_shift == 0)
		return;

	/* The partition of it that holds the image. */
	whole = volume_disk;
	volume_disk = disk_alloc();
	CHECK(volume_disk != NULL);
	kern_strcpy(volume_disk->d_name, "sda1");
	volume_disk->d_block_size = TEST_SECTOR;
	volume_disk->d_block_count = image_bytes / TEST_SECTOR;
	volume_disk->d_max_transfer_blocks = 128;
	volume_disk->d_ops = &image_ops;
	volume_disk->d_parent = whole;
	volume_disk->d_parent_offset = partition_shift;
	CHECK(disk_create(volume_disk) == 0);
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
	bytes = (size_t)bio->b_block_count * TEST_SECTOR;
	place = image - (size_t)partition_shift * TEST_SECTOR;
	place += bio->b_mapped_block * TEST_SECTOR;
	CHECK(bio->b_mapped_block * TEST_SECTOR + bytes <= image_bytes + (size_t)partition_shift * TEST_SECTOR);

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
		if (claimed_block >= sector && claimed_block < sector + bio->b_block_count)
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
		if (error != 0)
			ticks += fail_cost;
		else
			ticks += write_cost;
	} else if (read_error != 0) {
		error = read_error;
	} else if (bad_reads && touches_bad(bio)) {
		error = bad_errno;
	}

	/* Moves the data of a request that works. */
	if (error == 0 && bio->b_op != BIO_FLUSH) {
		bytes = (size_t)bio->b_block_count * TEST_SECTOR;
		transfer_data(bio);
	}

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
	if (limit_beginning)
		return ENOMEM;
	thread_entry = entry;
	thread_argument = argument;
	*result = &made;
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
}

/* Runs the journal's worker when its end is waited for; nothing else waits here. */
int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *queue,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)mutex;
	(void)observed;
	(void)deadline;
	(void)flags;
	CHECK(queue == worker_end);
	worker_end = NULL;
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

/* Memory, from the host. */
void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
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
	*paddr = (hal_physaddr_t)(uintptr_t)aligned_alloc(KERN_PAGE_SIZE, size);
	return *paddr != 0 ? HAL_OK : -1;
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

int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	(void)alignment;
	size = (size + KERN_PAGE_SIZE - 1U) & ~(size_t)(KERN_PAGE_SIZE - 1U);
	run->paddr = (kern_physaddr_t)(uintptr_t)aligned_alloc(KERN_PAGE_SIZE, size);
	run->size = size;
	return run->paddr != 0 ? 0 : ENOMEM;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	free((void *)(uintptr_t)run->paddr);
	run->paddr = 0;
	return 0;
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

	__builtin_va_start(arguments, format);
	(void)vprintf(format, arguments);
	__builtin_va_end(arguments);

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

void
clock_realtime(
	time_t *seconds,
	long *nanoseconds)
{
	*seconds = 1700000000;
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

/* Admits a write of the file system's, away from the claimed block. */
int
backing_mutation_begin_disk_filesystem(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	struct backing_mutation_guard *guard)
{
	/* The claimed block is its owner's to write. */
	(void)disk;
	if (claimed_block >= block && claimed_block - block < count)
		return EBUSY;

	/* Notes the range until the guard ends. */
	CHECK(claim_mark_count < TEST_CLAIM_MARKS);
	claim_marks[claim_mark_count].guard = guard;
	claim_marks[claim_mark_count].start = block;
	claim_marks[claim_mark_count].end = block + count;
	claim_mark_count++;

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
	for (index = 0; index < claim_mark_count; index++) {
		if (claim_marks[index].guard != guard)
			continue;
		claim_mark_count--;
		claim_marks[index] = claim_marks[claim_mark_count];
		return;
	}
}

/* The small services of the kernel, which do nothing here. */
const struct file_ops fifo_file_ops;
int backing_claim_check_mount(struct disk *disk, unsigned flags) { (void)disk; (void)flags; return 0; }
int backing_claim_find_extent_owner(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *self, const struct backing_claim **owner) { (void)disk; (void)self; *owner = claimed_block >= block && claimed_block - block < count ? (const struct backing_claim *)&claimed_block : NULL; if (*owner != NULL && claim_answers != 0 && --claim_answers == 0) claimed_block = UINT64_MAX; return 0; }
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
uint64_t clock_ticks(void) { return ++ticks; }
uint64_t sched_ticks(void) { return ++ticks; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ms(uint64_t count) { return count; }
uint64_t kern_ticks_to_us(uint64_t count) { return count * 1000U; }
uint64_t kern_ticks_to_ns(uint64_t count) { return count * 1000000U; }

/* Sleeps by moving the clock; the sleep that ends a pass of the flusher leaves it. */
void
sched_sleep(
	uint64_t deadline)
{
	ticks = deadline;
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
struct thread *thread_current(void) { return &test_thread; }
void thread_start(struct thread *thread) { (void)thread; }
void kern_thread_start_detached(struct thread *thread) { (void)thread; CHECK(!"a thread was started"); }
void kern_thread_sleep_until(uint64_t deadline) { (void)deadline; CHECK(!"a thread slept"); }
void kern_text_reveal(void) { screen_reveals++; }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)lock; (void)enabled; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
int mutex_owned(struct mutex *mutex) { (void)mutex; return 0; }
void mutex_lock(struct mutex *mutex) { (void)mutex; }
void mutex_unlock(struct mutex *mutex) { (void)mutex; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
int posix_acl_load(struct inode *inode, const char *name, struct posix_acl *acl) { (void)inode; (void)name; (void)acl; return ENODATA; }
int posix_acl_store(struct inode *inode, const char *name, const struct posix_acl *acl) { (void)inode; (void)name; (void)acl; return 0; }
void record_lock_inode_destroy(struct inode *inode) { (void)inode; }
int vm_metadata_owned(void) { return 0; }
int vm_object_write_inode_range(struct inode *inode, off_t offset, size_t size, int try_lock) { (void)inode; (void)offset; (void)size; (void)try_lock; return 0; }
int vm_phys_take(size_t pages, enum vm_phys_floor floor) { (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }
void vm_phys_cancel(size_t pages) { (void)pages; }
void vm_phys_freed(size_t pages) { (void)pages; }
int vm_reclaim_current_is_pageout(void) { return 0; }
void vm_reclaim_wait_free(void) { }
int writeback_mount_active(struct mount *mountp) { (void)mountp; return 0; }

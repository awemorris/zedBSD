/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Detaches a loop disk on the host while the buffer cache still holds data
 * the backing file has not been given.
 *
 * The kernel sources src/kern/block/loop.c, disk.c, buf.c and io.c are built
 * as they are and linked with this file.  The backing file is an image in
 * memory whose writes and flushes fail as a scenario asks; memory comes from
 * the host, and the other services of the kernel are stubs.
 *
 *   dirty      what the buffers hold is in the file, and flushed, when the
 *              disk is gone, and the slot can be used again
 *   write      the file refuses the data: its error is told, the disk stays
 *              with the data, and the detach passes once the file takes it
 *   flush      the same for a flush of the file that fails, after which the
 *              disk answers no flush until it is attached again
 *   open       an open disk is busy, and its reads and writes work while the
 *              detach is tried
 *   meanwhile  while a detach is under way nobody opens the disk or detaches
 *              it a second time, and data of an opener that closes then is
 *              in the file
 *   readonly   a read-only attachment writes and flushes nothing
 *   gone       a disk whose file lies on a medium that is gone is busy while it
 *              is open, and then goes with what the cache held for it, which
 *              the log tells; the file gets no request
 *   gone-readonly  the same for a read-only attachment, which loses nothing
 *   mode       a file that was not opened for reading is not attached, nor
 *              is one that was not opened for writing to a writable disk
 *
 * Without an argument the names are listed.  Build and run it with
 * tests/loop-detach-host-test.sh.  The last line of a scenario that passes
 * is "NAME: PASS".
 */

#include <hal/hal.h>
#include <kern/backing-claim.h>
#include <kern/block-identity.h>
#include <kern/buf.h>
#include <kern/cache-memory.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/fat.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/loop.h>
#include <kern/page.h>
#include <kern/pmem.h>
#include <kern/sched.h>
#include <kern/thread.h>
#include <kern/vm-lock.h>
#include <kern/vm-phys.h>
#include <kern/vm-reclaim.h>
#include <kern/waitq.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <stdio.h>

void abort(void);
void *malloc(size_t);
void *calloc(size_t, size_t);
void *aligned_alloc(size_t, size_t);
void free(void *);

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
		if (answered != (wanted)) {				\
			printf("FAIL %s:%d: %s answered %d, not %d\n",	\
			    __FILE__, __LINE__, #call, answered,	\
			    (wanted));					\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The unit a loop disk is counted in, and the size of the backing file. */
#define TEST_SECTOR	512U
#define TEST_SECTORS	256U

/* The sector the scenarios write, and one far enough away to lie in another buffer. */
#define NEAR_SECTOR	8U
#define FAR_SECTOR	128U

/* One name a scenario is asked for by, and the function that runs it. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* The backing file, its inode and its bytes. */
static struct file backing;
static struct inode backing_inode;
static uint8_t image[TEST_SECTORS * TEST_SECTOR];

/* The references the loop driver holds on the file and on the inode. */
static int file_references;
static int inode_references;

/* What a write and a flush of the file answer: 0, or an errno. */
static int write_error;
static int flush_error;

/* What writing the cached pages of the file home answers: 0, or an errno. */
static int sync_error;

/* How many writes and flushes the file got, and how many of the writes no flush has followed. */
static unsigned writes;
static unsigned flushes;
static unsigned unflushed;

/* What a scenario wants to happen during the next flush of the file, or NULL. */
static void (*during_flush)(void);

/* The disk the backing file lies on in some scenarios, the volume on it, and its driver, which gets nothing. */
static int medium_submit(struct disk *disk, struct bio *bio);
static struct disk *medium;
static struct mount volume;
static const struct disk_ops medium_ops = {
	.submit = medium_submit
};

/* How many lines of the log say that a medium that is gone lost the two lines the scenario left. */
static unsigned losses_said;

/* The disk under test, one sector of data to write, and one to read into. */
static struct disk *loop_disk;
static uint8_t pattern[TEST_SECTOR];
static uint8_t readback[TEST_SECTOR];

/* The clock, which goes on by one tick each time it is read, and the only thread. */
static uint64_t ticks;
static struct thread test_thread;

static void scenario_dirty(void);
static void scenario_write(void);
static void scenario_flush(void);
static void scenario_open(void);
static void scenario_meanwhile(void);
static void scenario_readonly(void);
static void scenario_gone(void);
static void scenario_gone_readonly(void);
static void scenario_mode(void);
static void scenario_unwritten(void);
static void lay_on_medium(void);
static void opened(int mode);
static void attach(unsigned flags);
static void leave_dirty(uint64_t sector, uint8_t value);
static void check_sector(uint64_t sector, uint8_t value);
static void check_attached(uint64_t sector, uint8_t value);
static void check_gone(void);
static int is_listed(void);
static void use_the_disk(void);
static void come_and_go(void);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "dirty", scenario_dirty },
	{ "write", scenario_write },
	{ "flush", scenario_flush },
	{ "open", scenario_open },
	{ "meanwhile", scenario_meanwhile },
	{ "readonly", scenario_readonly },
	{ "gone", scenario_gone },
	{ "gone-readonly", scenario_gone_readonly },
	{ "mode", scenario_mode },
	{ "unwritten", scenario_unwritten }
};

/*
 * Runs the scenario its argument names.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	/* Lays out the backing file. */
	backing.f_inode = &backing_inode;
	backing_inode.i_type = INODE_REG;
	backing_inode.i_size = sizeof(image);
	(void)loop_init();
	buf_init();

	/* Runs the one that was asked for, and lists them all without a name. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
			continue;
		}
		if (kern_strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		scenarios[index].run();
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* What the buffers hold is in the file, and flushed, when the disk is gone. */
static void
scenario_dirty(void)
{
	attach(LOOP_READ_WRITE);
	leave_dirty(NEAR_SECTOR, 0x5a);
	leave_dirty(FAR_SECTOR, 0xa5);
	CHECK(writes == 0);

	/* The first try takes everything home. */
	ANSWER(loop_detach(loop_disk), 0);
	check_sector(NEAR_SECTOR, 0x5a);
	check_sector(FAR_SECTOR, 0xa5);
	check_gone();

	/* The slot and the file can be used again. */
	attach(LOOP_READ_WRITE);
	ANSWER(loop_detach(loop_disk), 0);
	check_gone();
}

/* A file that refuses the data keeps its disk, with the data, until it takes it. */
static void
scenario_write(void)
{
	attach(LOOP_READ_WRITE);
	leave_dirty(NEAR_SECTOR, 0x11);
	write_error = ENOSPC;
	ANSWER(loop_detach(loop_disk), ENOSPC);
	check_attached(NEAR_SECTOR, 0x11);
	ANSWER(loop_detach(loop_disk), ENOSPC);
	check_attached(NEAR_SECTOR, 0x11);

	/* The same detach passes once there is room. */
	write_error = 0;
	ANSWER(loop_detach(loop_disk), 0);
	check_sector(NEAR_SECTOR, 0x11);
	check_gone();
}

/* A file whose flush fails keeps its disk as well. */
static void
scenario_flush(void)
{
	attach(LOOP_READ_WRITE);
	leave_dirty(NEAR_SECTOR, 0x22);
	flush_error = EIO;
	ANSWER(loop_detach(loop_disk), EIO);
	check_attached(NEAR_SECTOR, 0x22);

	/* Whoever still has the disk hears that the file may have lost writes. */
	flush_error = 0;
	ANSWER(bio_flush(loop_disk), EROFS);
	ANSWER(bio_flush(loop_disk), EROFS);

	/* The same detach passes once the flush works. */
	ANSWER(loop_detach(loop_disk), 0);
	check_sector(NEAR_SECTOR, 0x22);
	check_gone();

	/* The disk attached anew has lost nothing. */
	attach(LOOP_READ_WRITE);
	leave_dirty(NEAR_SECTOR, 0x23);
	ANSWER(disk_sync(loop_disk), 0);
	ANSWER(loop_detach(loop_disk), 0);
	check_sector(NEAR_SECTOR, 0x23);
	check_gone();
}

/* An open disk is busy, and works on while the detach is tried. */
static void
scenario_open(void)
{
	attach(LOOP_READ_WRITE);
	ANSWER(disk_open(loop_disk), 0);
	during_flush = use_the_disk;
	ANSWER(loop_detach(loop_disk), EBUSY);
	CHECK(during_flush == NULL);
	check_attached(NEAR_SECTOR, 0x33);

	/* The last close makes it idle. */
	disk_close(loop_disk);
	ANSWER(loop_detach(loop_disk), 0);
	check_sector(NEAR_SECTOR, 0x33);
	check_gone();
}

/* Nobody comes while the disk goes, and what the last opener leaves is not lost. */
static void
scenario_meanwhile(void)
{
	attach(LOOP_READ_WRITE);
	ANSWER(disk_open(loop_disk), 0);
	during_flush = come_and_go;
	ANSWER(loop_detach(loop_disk), 0);
	CHECK(during_flush == NULL);
	check_sector(NEAR_SECTOR, 0x44);
	CHECK(file_references == 0);
	CHECK(!is_listed());
}

/* A read-only attachment has nothing to write out. */
static void
scenario_readonly(void)
{
	attach(LOOP_READ_ONLY);
	ANSWER(disk_read(loop_disk, NEAR_SECTOR, 1, readback), 0);
	flush_error = EIO;
	ANSWER(loop_detach(loop_disk), 0);
	CHECK(writes == 0);
	CHECK(flushes == 0);
	check_gone();
}

/* A disk whose file lies on a medium that is gone can be taken away, though nothing can be written. */
static void
scenario_gone(void)
{
	lay_on_medium();
	attach(LOOP_READ_WRITE);
	leave_dirty(NEAR_SECTOR, 0x55);
	leave_dirty(FAR_SECTOR, 0x56);
	ANSWER(disk_open(loop_disk), 0);
	disk_media_gone(medium);

	/* An opener keeps it, with what the cache holds. */
	ANSWER(loop_detach(loop_disk), EBUSY);
	CHECK(file_references == 1);
	CHECK(is_listed());
	CHECK(losses_said == 0);

	/* The last close makes it idle, and the log tells of the loss. */
	disk_close(loop_disk);
	ANSWER(loop_detach(loop_disk), 0);
	CHECK(writes == 0);
	CHECK(flushes == 0);
	CHECK(losses_said == 1);
	check_gone();

	/* The disk of the file is let go as well. */
	ANSWER(disk_media_retire(medium), 0);
}

/* A read-only attachment of such a file goes too, and loses nothing. */
static void
scenario_gone_readonly(void)
{
	lay_on_medium();
	attach(LOOP_READ_ONLY);
	ANSWER(disk_read(loop_disk, NEAR_SECTOR, 1, readback), 0);
	disk_media_gone(medium);
	ANSWER(loop_detach(loop_disk), 0);
	CHECK(losses_said == 0);
	check_gone();
}

/* The driver reads the file for either attachment, and writes it for a writable one. */
static void
scenario_mode(void)
{
	/* Neither attachment takes a file that cannot be read. */
	opened(O_WRONLY);
	ANSWER(loop_attach_file(&backing, LOOP_READ_WRITE, &loop_disk), EBADF);
	ANSWER(loop_attach_file(&backing, LOOP_READ_ONLY, &loop_disk), EBADF);
	opened(O_EXEC);
	ANSWER(loop_attach_file(&backing, LOOP_READ_WRITE, &loop_disk), EBADF);
	ANSWER(loop_attach_file(&backing, LOOP_READ_ONLY, &loop_disk), EBADF);

	/* A file that can only be read serves a read-only disk. */
	opened(O_RDONLY);
	ANSWER(loop_attach_file(&backing, LOOP_READ_WRITE, &loop_disk), EBADF);
	ANSWER(loop_attach_file(&backing, LOOP_READ_ONLY, &loop_disk), 0);
	ANSWER(loop_detach(loop_disk), 0);

	/* A file open for both serves either, whatever its other flags say. */
	opened(O_RDWR | O_APPEND);
	ANSWER(loop_attach_file(&backing, LOOP_READ_WRITE, &loop_disk), 0);
	ANSWER(loop_detach(loop_disk), 0);
	ANSWER(loop_attach_file(&backing, LOOP_READ_ONLY, &loop_disk), 0);
	ANSWER(loop_detach(loop_disk), 0);
	check_gone();
}

/* A file whose cached pages do not reach its disk is not made into a disk. */
static void
scenario_unwritten(void)
{
	/* The attachment is refused with the reason, and holds nothing. */
	opened(O_RDWR);
	sync_error = ENOSPC;
	ANSWER(loop_attach_file(&backing, LOOP_READ_WRITE, &loop_disk), ENOSPC);
	CHECK(file_references == 0);
	CHECK(inode_references == 0);
	CHECK((backing_inode.i_flags & INODE_LOOPFILE) == 0);
	CHECK(!is_listed());

	/* It is taken once the pages can be written. */
	sync_error = 0;
	attach(LOOP_READ_WRITE);
	ANSWER(loop_detach(loop_disk), 0);
	check_gone();
}

/* Puts the backing file on a volume of a disk of its own. */
static void
lay_on_medium(void)
{
	medium = disk_alloc();
	CHECK(medium != NULL);
	kern_strcpy(medium->d_name, "sda");
	medium->d_block_size = TEST_SECTOR;
	medium->d_block_count = TEST_SECTORS;
	medium->d_max_transfer_blocks = 8U;
	medium->d_ops = &medium_ops;
	ANSWER(disk_create(medium), 0);
	volume.m_disk = medium;
	backing_inode.i_mount = &volume;
}

/* Takes a request of that disk, which no scenario makes. */
static int
medium_submit(
	struct disk *disk,
	struct bio *bio)
{
	(void)disk;
	(void)bio;
	CHECK(!"a request for the disk of the file");
	return EIO;
}

/* Sets the mode the backing file was opened with. */
static void
opened(
	int mode)
{
	atomic_store_release(&backing.f_flags, (unsigned)mode);
}

/* Attaches the backing file, opened for both reading and writing, as loop0. */
static void
attach(
	unsigned flags)
{
	opened(O_RDWR);
	ANSWER(loop_attach_file(&backing, flags, &loop_disk), 0);
	CHECK(file_references == 1);
	CHECK(is_listed());
}

/* Leaves one sector dirty in the buffer cache, with nobody left who has the disk open. */
static void
leave_dirty(
	uint64_t sector,
	uint8_t value)
{
	kern_memset(pattern, value, sizeof(pattern));
	ANSWER(disk_open(loop_disk), 0);
	ANSWER(disk_write_delayed(loop_disk, sector, 1, pattern), 0);
	disk_close(loop_disk);
}

/* Checks the first and the last byte of a sector of the backing file. */
static void
check_sector(
	uint64_t sector,
	uint8_t value)
{
	CHECK(image[sector * TEST_SECTOR] == value);
	CHECK(image[(sector + 1U) * TEST_SECTOR - 1U] == value);
}

/* Checks that the disk is still there, takes openers, and has the data. */
static void
check_attached(
	uint64_t sector,
	uint8_t value)
{
	unsigned index;

	CHECK(file_references == 1);
	CHECK(is_listed());
	ANSWER(loop_get_index(loop_disk, &index), 0);
	ANSWER(disk_open(loop_disk), 0);
	ANSWER(disk_read(loop_disk, sector, 1, readback), 0);
	CHECK(readback[0] == value);
	disk_close(loop_disk);
}

/* Checks that the disk is gone, takes no request, and left nothing held or unflushed. */
static void
check_gone(void)
{
	unsigned index;

	CHECK(unflushed == 0);
	CHECK(file_references == 0);
	CHECK(inode_references == 0);
	CHECK((backing_inode.i_flags & INODE_LOOPFILE) == 0);
	CHECK(!is_listed());
	CHECK(disk_read(loop_disk, 0, 1, readback) != 0);
	ANSWER(loop_get_index(loop_disk, &index), ENODEV);
	ANSWER(loop_detach(loop_disk), ENODEV);
}

/* Asks whether the kernel finds the disk by its name. */
static int
is_listed(void)
{
	struct disk *found;

	/* Finds nothing once the disk is gone. */
	found = disk_find("loop0");
	if (found == NULL)
		return 0;

	/* Succeeded: only the disk under test has the name. */
	CHECK(found == loop_disk);
	disk_release(found);
	return 1;
}

/* Reads and writes the disk as the volume mounted on it does. */
static void
use_the_disk(void)
{
	kern_memset(pattern, 0x33, sizeof(pattern));
	ANSWER(disk_write_filesystem(loop_disk, NEAR_SECTOR, 1, pattern), 0);
	ANSWER(disk_read_direct(loop_disk, FAR_SECTOR, 1, readback), 0);
}

/* Leaves data as the last opener closes the disk that is going, and fails to detach and to open it. */
static void
come_and_go(void)
{
	kern_memset(pattern, 0x44, sizeof(pattern));
	ANSWER(disk_write_delayed(loop_disk, NEAR_SECTOR, 1, pattern), 0);
	disk_close(loop_disk);

	/* The first detach still has the disk, though nobody has it open. */
	ANSWER(loop_detach(loop_disk), EBUSY);
	ANSWER(disk_open(loop_disk), ENXIO);
}

/* Writes the cached pages of the backing file home, or refuses to. */
int
vm_object_sync_inode_buffer(
	struct inode *inode,
	void *scratch,
	size_t capacity)
{
	(void)scratch;
	(void)capacity;

	CHECK(inode == &backing_inode);

	/* Reports what the scenario asks for. */
	return sync_error;
}

/* Writes the backing file, or refuses to. */
ssize_t
file_pwrite_context(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	const struct io_context *context)
{
	(void)internal_flags;
	(void)credential;
	(void)context;
	CHECK(file == &backing);
	CHECK((size_t)offset + length <= sizeof(image));
	if (write_error != 0)
		return -write_error;
	kern_memcpy(image + offset, buffer, length);
	writes++;
	unflushed++;
	return (ssize_t)length;
}

/* Reads the backing file. */
ssize_t
file_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	CHECK(file == &backing);
	CHECK((size_t)offset + length <= sizeof(image));
	kern_memcpy(buffer, image + offset, length);
	return (ssize_t)length;
}

/* Flushes the backing file, or fails to, after what a scenario wants to happen meanwhile. */
int
file_fsync_backend(
	struct file *file)
{
	void (*run)(void);

	CHECK(file == &backing);
	flushes++;
	if (flush_error != 0)
		return flush_error;
	unflushed = 0;
	run = during_flush;
	during_flush = NULL;
	if (run != NULL)
		run();
	return 0;
}

/* Finds no claim to take on the backing file, as for a file system without extents. */
int
backing_claim_prepare_inode(
	struct inode *inode,
	enum backing_claim_owner owner,
	struct backing_claim **claim)
{
	(void)inode;
	(void)owner;
	*claim = NULL;
	return EOPNOTSUPP;
}

/* Waits for nothing, since nothing runs beside this program. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)lock;
	(void)observed;
	(void)deadline;
	(void)flags;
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
	return 0;
}

/* The kernel's stop, which no scenario expects. */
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

/* The kernel's log, which goes to the scenario's own. */
void
kern_logf(
	const char *format,
	...)
{
	__builtin_va_list arguments;
	char line[256];
	const char *place;

	__builtin_va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	__builtin_va_end(arguments);
	(void)fputs(line, stdout);

	/* Counts the lines that tell of the loss. */
	place = kern_strstr(line, "loop0: the medium is gone; blocks of its cache lost: 2\n");
	if (place != NULL)
		losses_said++;
}

/* The small services of the kernel, which do nothing here. */
const struct filesystem_type fat_filesystem_type;
int fat_file_set_loop_map(struct file *file, const struct fat_loop_extent *map, unsigned count) { (void)file; (void)map; (void)count; return 0; }
int file_close(struct file *file) { CHECK(file == &backing); file_references--; return 0; }
void file_ref(struct file *file) { CHECK(file == &backing); file_references++; }
struct inode *file_vm_inode(struct file *file) { return file->f_inode; }
void inode_ref(struct inode *inode) { CHECK(inode == &backing_inode); inode_references++; }
void inode_release(struct inode *inode) { CHECK(inode == &backing_inode); inode_references--; }
int block_identity_get(struct disk *disk, struct block_identity *identity) { (void)disk; (void)identity; return ENODATA; }
int backing_claim_finalize_file(struct backing_claim *claim, struct file *file, const struct backing_claim_extent *extents, unsigned count) { (void)claim; (void)file; (void)extents; (void)count; return 0; }
void backing_claim_release(struct backing_claim *claim) { CHECK(claim == NULL); }
int backing_claim_find_extent_owner(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *self, const struct backing_claim **owner) { (void)disk; (void)block; (void)count; (void)self; *owner = NULL; return 0; }
int backing_mutation_begin_disk(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *claim, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)claim; (void)guard; return 0; }
int backing_mutation_begin_disk_filesystem(struct disk *disk, uint64_t block, uint64_t count, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)guard; return 0; }
int backing_mutation_begin_retired_disk(struct disk *disk, struct backing_mutation_guard *guard) { (void)disk; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; }
int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional) { (void)kind; (void)bytes; (void)optional; return 0; }
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_release(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
bool kern_rtc_read_counter(uint64_t *counter, uint64_t *frequency) { (void)counter; (void)frequency; return false; }
void *hal_pmem_to_kernel(hal_physaddr_t paddr) { return (void *)(uintptr_t)paddr; }
size_t hal_pmem_get_total_size(void) { return (size_t)256U * 1024U * 1024U; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) { }
uint64_t sched_ticks(void) { return ++ticks; }
uint64_t clock_ticks(void) { return ++ticks; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t kern_ticks_to_ns(uint64_t count) { return count * 1000000U; }
struct thread *thread_current(void) { return &test_thread; }
void thread_start(struct thread *thread) { (void)thread; }
int kthread_create(void (*entry)(void *), void *argument, int priority, struct thread **result) { (void)entry; (void)argument; (void)priority; (void)result; return ENOMEM; }
void spin_init(struct spinlock *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)lock; (void)enabled; }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
void mutex_lock(struct mutex *mutex) { (void)mutex; }
void mutex_unlock(struct mutex *mutex) { (void)mutex; }
void waitq_init(struct wait_queue *queue, const char *name) { (void)queue; (void)name; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
void waitq_wake_all(struct wait_queue *queue) { (void)queue; }
int vm_metadata_owned(void) { return 0; }
int vm_phys_take(size_t pages, enum vm_phys_floor floor) { (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }
void vm_phys_cancel(size_t pages) { (void)pages; }
void vm_phys_freed(size_t pages) { (void)pages; }
int vm_reclaim_current_is_pageout(void) { return 0; }
void vm_reclaim_wait_free(void) { }

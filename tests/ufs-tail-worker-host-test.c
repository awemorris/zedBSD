/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reclaim worker freeing, after a mount, the blocks truncates left past
 * the ends of files, while the volume is in use.
 *
 * The harness runs the worker as a thread of the host.  A scenario holds it
 * back by refusing the tries of the files' I/O locks it makes, lets it take a
 * given number of steps, or stops it inside a step at its next request to the
 * disk.  Meanwhile other files are used, the volume is unmounted, the held
 * file is changed, the disk is taken away, or the volume is filled, and fsck
 * reads what is left.
 *
 * Build and run it with tests/ufs-tail-worker-host-test.sh.  A scenario is
 * named on its own; it ends with "NAME: PASS".
 */

#define HARNESS_THREADS
/* The worker's tries of a file's I/O lock are answered below. */
#define HARNESS_OWN_TRYLOCK
#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"
#include "ufs-truncate-crash-shim.h"

#include <kern/readahead.h>

extern char *getenv(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int system(const char *);
extern unsigned alarm(unsigned);
extern int usleep(unsigned);

/* The bytes of a page, and of a block of the plain volume. */
#define PAGE	4096U
#define BLOCK	8192U

/* The byte of the superblock, on the volume, that marks it clean. */
#define SUPERBLOCK_CLEAN	(65536U + 209U)

/* The files held in the scenarios that hold many. */
#define TAILS	30U

/* How long a scenario may run, in seconds, and the most a wait for the worker takes, in milliseconds. */
#define LIMIT		300U
#define PATIENCE	20000U

/* The steps the worker may still take (-1 is any number), and how long each takes to start. */
static volatile int step_budget = -1;
static volatile int step_delay;

/* The main thread, and the stop of the worker inside a step. */
static struct thread *main_thread;
static volatile int stall_armed;
static volatile int stalled;
static volatile int stall_released;

/* What a revoked unmount found when it threw the pages away. */
static unsigned discarded;
static unsigned discard_tails;

/* The image of the files held, for a scenario to start from again. */
static uint8_t *saved;

/* The fsck script's inputs. */
static const char *fsck_program;
static const char *dump_path;

static void scenario_c12(void);
static void scenario_c15_unmount(void);
static void scenario_c15_unlink(void);
static void scenario_c15_truncate(void);
static void scenario_c15_read(void);
static void scenario_c15_revoke(void);
static void scenario_c15_commit(void);
static void scenario_c17_other(void);
static void scenario_c17_own(void);
static void scenario_c17_busy(void);
static void scenario_undo_failed(void);
static void scenario_undo_unmount(void);
static void leave_undo(void);
static void check_undone(void);
static void stall_request(const struct bio *bio, int error);
static void arm_stall(void);
static void wait_stalled(void);
static void *release_later(void *argument);
static void start_release(unsigned long *thread);
static void mount_volume(void);
static void unmount_volume(void);
static void fsck_image(void);
static void dump(const char *path);
static struct inode *make_file(const char *name, off_t bytes);
static struct inode *make_sparse(const char *name, const unsigned *blocks, unsigned count);
static struct inode *find_file(const char *name);
static void truncate_to(struct inode *file, off_t size);
static void cut_leaving_blocks(struct inode *file, off_t size, unsigned level);
static void prepare_tails(unsigned count);
static void prepare_big(void);
static unsigned tails_held(void);
static uint64_t finished_count(void);
static uint64_t reclaimed_count(void);
static uint64_t room_wait_count(void);
static void wait_held(unsigned held);
static void wait_finished(uint64_t finished);
static void check_zeroes(struct inode *file, off_t from, off_t to);
static uint8_t pattern_at(off_t at);
static uint64_t blocks_of(struct inode *file);
static void create_empty(const char *name);
static void unlink_name(const char *name);
static ssize_t write_locked(struct inode *file, const void *data, size_t length, off_t offset);
static void fill_volume(void);
static void write_after_unlink(void);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "c12", scenario_c12 },
	{ "c15-unmount", scenario_c15_unmount },
	{ "c15-unlink", scenario_c15_unlink },
	{ "c15-truncate", scenario_c15_truncate },
	{ "c15-read", scenario_c15_read },
	{ "c15-revoke", scenario_c15_revoke },
	{ "c15-commit", scenario_c15_commit },
	{ "c17-other", scenario_c17_other },
	{ "c17-own", scenario_c17_own },
	{ "c17-busy", scenario_c17_busy },
	{ "undo-failed", scenario_undo_failed },
	{ "undo-unmount", scenario_undo_unmount }
};

/*
 * The truncates and writes here carry no credential and are not a change of
 * content the set-id bits answer to, so neither of these is ever asked.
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

/* The worker's try of a file's I/O lock, refused once its steps are spent. */
int
mutex_trylock(
	struct mutex *mutex)
{
	int budget;

	budget = __atomic_load_n(&step_budget, __ATOMIC_ACQUIRE);
	if (thread_current() != main_thread && budget == 0)
		return 0;
	if (__atomic_exchange_n(&mutex->locked, 1U, __ATOMIC_ACQUIRE) != 0U)
		return 0;
	mutex->owner = thread_current();
	if (thread_current() != main_thread) {
		if (budget > 0)
			(void)__atomic_sub_fetch(&step_budget, 1, __ATOMIC_RELEASE);
		if (__atomic_load_n(&step_delay, __ATOMIC_ACQUIRE))
			(void)usleep(20000U);
	}
	return 1;
}

/*
 * The calls a revoked unmount makes on the page cache, the write-back and the
 * read-ahead, none of which this harness has.
 */
int
vm_object_discard_mount_refs(
	struct mount *mountp,
	struct inode *inode,
	unsigned *references)
{
	(void)mountp;
	(void)inode;
	*references = 0;
	return 0;
}

int
vm_object_discard_mount(
	struct mount *mountp,
	uint64_t *dirty_bytes)
{
	unsigned count;
	unsigned running;
	uint64_t lost;

	test_tails(mountp, &count, &running, &lost);
	discarded++;
	discard_tails = count + running;
	*dirty_bytes = 0;
	return 0;
}

int
writeback_unmount_begin(
	struct mount *mountp,
	struct writeback_unmount *token)
{
	(void)mountp;
	(void)token;
	return 0;
}

int
writeback_unmount_begin_revoked(
	struct mount *mountp,
	struct writeback_unmount *token)
{
	(void)mountp;
	(void)token;
	return 0;
}

void
writeback_unmount_finish(
	struct writeback_unmount *token,
	int committed)
{
	(void)token;
	(void)committed;
}

int
readahead_boundary_begin(
	struct readahead_boundary *boundary,
	struct mount *mountp)
{
	(void)boundary;
	(void)mountp;
	return 0;
}

void
readahead_boundary_end(
	struct readahead_boundary *boundary)
{
	(void)boundary;
}

/*
 * Runs the scenario its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	fsck_program = getenv("CRASH_FSCK");
	dump_path = getenv("CRASH_DUMP");
	main_thread = thread_current();
	(void)alarm(LIMIT);
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/*
 * Scenario C12: many files are held; other files are written, read, synced
 * and unlinked while the worker is at them, the unlinked one going first.
 */
static void
scenario_c12(
	void)
{
	static uint8_t data[BLOCK];
	struct file open_file;
	struct inode *file;
	uint64_t reclaimed;
	unsigned n;

	mount_volume();
	file = make_file("u", 200 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	prepare_tails(TAILS);

	/* Ten steps, then the worker is held back while other files are used. */
	step_budget = 10;
	mount_volume();
	wait_finished(10U);
	CHECK(tails_held() == TAILS - 10U);
	file = make_file("new", 4 * (off_t)BLOCK);
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	CHECK(open_file.f_ops->pread(&open_file, data, BLOCK, 0) == (ssize_t)BLOCK);
	CHECK(data[1] == pattern_at(1));
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	reclaimed = reclaimed_count();
	unlink_name("u");
	for (n = 0; reclaimed_count() == reclaimed; n++) {
		CHECK(n < PATIENCE);
		(void)usleep(1000U);
	}
	CHECK(tails_held() == TAILS - 10U);

	/* The rest, with the volume in use beside it. */
	step_budget = -1;
	for (n = 0; tails_held() != 0U; n++) {
		CHECK(n < PATIENCE);
		file = find_file("new");
		CHECK(write_locked(file, data, BLOCK, 0) == (ssize_t)BLOCK);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
	}
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * Scenario C15 (a): an unmount with files still held answers at once, or
 * after the step under way, and the next mount goes on.
 */
static void
scenario_c15_unmount(
	void)
{
	unsigned long releaser;

	prepare_tails(TAILS);
	saved = malloc(image_bytes);
	CHECK(saved != NULL);
	kern_memcpy(saved, image, image_bytes);

	/* Five steps, then the worker is held back. */
	step_budget = 5;
	mount_volume();
	wait_finished(5U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	step_budget = 0;
	mount_volume();
	CHECK(tails_held() == TAILS - 5U);
	step_budget = -1;
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();

	/* An unmount with a step under way waits for that step, not for the files left. */
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	kern_memcpy(image, saved, image_bytes);
	step_budget = 0;
	mount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	arm_stall();
	step_budget = -1;
	wait_stalled();
	step_delay = 1;
	start_release(&releaser);
	unmount_volume();
	CHECK(pthread_join(releaser, NULL) == 0);
	step_delay = 0;
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	step_budget = 0;
	mount_volume();
	printf("c15-unmount: %u held again\n", tails_held());
	CHECK(tails_held() >= TAILS - 5U);
	step_budget = -1;
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * Scenario C15 (b): a held file is unlinked, before a step and during one;
 * it is reclaimed once, and the unmount right after finds nothing queued.
 */
static void
scenario_c15_unlink(
	void)
{
	unsigned long releaser;

	prepare_tails(2U);
	saved = malloc(image_bytes);
	CHECK(saved != NULL);
	kern_memcpy(saved, image, image_bytes);

	step_budget = 0;
	mount_volume();
	unlink_name("t00");
	CHECK(mount_sync_all() == 0);
	step_budget = -1;
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();

	/* The unlink comes while the worker is inside a step. */
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	kern_memcpy(image, saved, image_bytes);
	step_budget = 0;
	mount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	arm_stall();
	step_budget = -1;
	wait_stalled();
	start_release(&releaser);
	unlink_name("t00");
	CHECK(pthread_join(releaser, NULL) == 0);
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * Scenario C15 (c): a held file is grown, cut shorter and cut to the same
 * length while the worker is inside a step over its end.
 */
static void
scenario_c15_truncate(
	void)
{
	static const off_t sizes[] = { 20 * (off_t)BLOCK, 100, 5000 };
	unsigned long releaser;
	struct inode *file;
	unsigned n;

	prepare_big();
	saved = malloc(image_bytes);
	CHECK(saved != NULL);
	kern_memcpy(saved, image, image_bytes);

	for (n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++) {
		CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
		kern_memcpy(image, saved, image_bytes);
		step_budget = 0;
		mount_volume();
		(void)buf_reclaim((size_t)1U << 30, 0);
		file = find_file("big");
		arm_stall();
		step_budget = -1;
		wait_stalled();
		start_release(&releaser);
		truncate_to(file, sizes[n]);
		CHECK(pthread_join(releaser, NULL) == 0);
		CHECK(file->i_size == sizes[n]);
		if (sizes[n] > 5000)
			check_zeroes(file, 5000, sizes[n]);
		inode_release(file);
		wait_held(0U);
		unmount_volume();
		CHECK(image[SUPERBLOCK_CLEAN] != 0);
		fsck_image();
	}
}

/* Scenario C15 (d): a held file is read over and over while the worker frees past its end. */
static void
scenario_c15_read(
	void)
{
	static uint8_t data[PAGE];
	struct file open_file;
	struct inode *file;
	unsigned n;
	size_t at;

	prepare_big();
	step_budget = 0;
	mount_volume();
	file = find_file("big");
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	step_budget = -1;
	for (n = 0; tails_held() != 0U; n++) {
		CHECK(n < PATIENCE * 4U);
		mutex_lock(&file->i_io_lock);
		CHECK(open_file.f_ops->pread(&open_file, data, PAGE, 0) == (ssize_t)PAGE);
		mutex_unlock(&file->i_io_lock);
		for (at = 0; at < PAGE; at++)
			CHECK(data[at] == pattern_at((off_t)at));
		(void)usleep(100U);
	}
	CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
	inode_release(file);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/* Scenario C15 (e): the disk goes away while the worker is inside a step. */
static void
scenario_c15_revoke(
	void)
{
	unsigned long releaser;
	struct mount *mounted;

	prepare_tails(2U);
	step_budget = 0;
	mount_volume();
	(void)buf_reclaim((size_t)1U << 30, 0);
	CHECK(tails_held() == 2U);
	mounted = volume;
	arm_stall();
	step_budget = -1;
	wait_stalled();
	start_release(&releaser);
	disk_media_revoke(volume_disk);
	CHECK(unmount("/vol", MNT_FORCE) == 0);
	CHECK(pthread_join(releaser, NULL) == 0);
	CHECK(discarded == 1U && discard_tails == 0U);
	CHECK(inode_cache_mount_count(mounted) == 0U);
}

/*
 * Scenario C15 (f): an unmount's commit fails for want of memory: the mount
 * stays, and the worker goes on.
 */
static void
scenario_c15_commit(
	void)
{
	prepare_tails(2U);
	step_budget = 0;
	mount_volume();
	create_empty("x");
	nomem_after = 0;
	CHECK(unmount("/vol", 0) != 0);
	nomem_after = -1;
	CHECK(tails_held() == 2U);
	create_empty("y");
	step_budget = -1;
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * Scenario C17 (a): on a full volume, a write gets the room the worker makes,
 * by freeing an unlinked file and by freeing past another file's end.
 */
static void
scenario_c17_other(
	void)
{
	static uint8_t data[BLOCK];
	struct inode *file;
	uint64_t waits;

	write_after_unlink();

	/* The worker is kept from the file's end from the first mount that holds it. */
	prepare_big();
	step_budget = 0;
	mount_volume();
	create_empty("w");
	unmount_volume();
	mount_volume();
	fill_volume();
	CHECK(tails_held() == 1U);
	file = find_file("w");
	kern_memset(data, 0x55, sizeof(data));
	waits = room_wait_count();
	step_budget = -1;
	CHECK(write_locked(file, data, BLOCK, 0) == (ssize_t)BLOCK);
	printf("c17-other: %llu waits for room\n", (unsigned long long)(room_wait_count() - waits));
	CHECK(room_wait_count() > waits);
	inode_release(file);
	wait_held(0U);
	unmount_volume();
	fsck_image();
}

/*
 * Scenario C17 (b): the only blocks past an end are the writing file's own,
 * which the worker leaves while the write holds its lock: the write into a
 * hole inside the length answers at once that there is no room.
 */
static void
scenario_c17_own(
	void)
{
	static const unsigned blocks[] = { 12U, 12U + 1024U };
	static uint8_t data[BLOCK];
	struct inode *file;
	uint64_t waits;
	uint64_t began;
	ssize_t written;

	mount_volume();
	file = make_sparse("own", blocks, 2U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume();
	file = find_file("own");
	cut_leaving_blocks(file, 6 * (off_t)BLOCK, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	step_budget = 0;
	mount_volume();
	fill_volume();
	CHECK(tails_held() == 1U);
	file = find_file("own");
	waits = room_wait_count();
	step_budget = -1;
	began = harness_milliseconds();
	written = write_locked(file, data, BLOCK, 0);
	printf("c17-own: answered %lld after %llu ms\n", (long long)written,
	    (unsigned long long)(harness_milliseconds() - began));
	CHECK(written == -ENOSPC);
	CHECK(harness_milliseconds() - began < 4000U);
	CHECK(room_wait_count() == waits + 1U);
	inode_release(file);
	wait_held(0U);
	unmount_volume();
	fsck_image();
}

/*
 * Scenario C17 (c): every held file's lock is taken: the write answers at once
 * that there is no room.
 */
static void
scenario_c17_busy(
	void)
{
	static uint8_t data[BLOCK];
	struct inode *file;
	uint64_t waits;
	uint64_t began;
	ssize_t written;

	/* The worker is kept from the file's end from the first mount that holds it. */
	prepare_big();
	step_budget = 0;
	mount_volume();
	create_empty("w");
	unmount_volume();
	mount_volume();
	fill_volume();
	CHECK(tails_held() == 1U);
	file = find_file("w");
	waits = room_wait_count();
	began = harness_milliseconds();
	written = write_locked(file, data, BLOCK, 0);
	printf("c17-busy: answered %lld after %llu ms\n", (long long)written,
	    (unsigned long long)(harness_milliseconds() - began));
	CHECK(written == -ENOSPC);
	CHECK(harness_milliseconds() - began < 4000U);
	CHECK(room_wait_count() == waits + 1U);
	inode_release(file);
	step_budget = -1;
	wait_held(0U);
	unmount_volume();
	fsck_image();
}

/*
 * A write past a file's end allocates, its grown size reaches the disk, and
 * then the write and the cut back to the old end both fail for memory: the
 * file system gets the old size to the disk once there is memory.
 */
static void
scenario_undo_failed(
	void)
{
	leave_undo();
	wait_held(0U);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	check_undone();
}

/* The same when the volume is unmounted before the worker came to the file. */
static void
scenario_undo_unmount(
	void)
{
	step_budget = 0;
	leave_undo();
	unmount_volume();
	step_budget = -1;
	check_undone();
}

/* Leaves the file "a" of a mounted volume cut back in memory alone, as the write path does. */
static void
leave_undo(
	void)
{
	struct inode_data_extent extent;
	struct inode *file;
	off_t size;
	int error;

	/* The allocation, which a commit takes to the disk. */
	mount_volume();
	size = 3 * (off_t)BLOCK;
	file = make_file("a", size);
	CHECK(mount_sync_all() == 0);
	mutex_lock(&file->i_io_lock);
	CHECK(file->i_op->data_map(file, size, 8U * BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
	CHECK(file->i_size > size);
	mutex_unlock(&file->i_io_lock);
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);

	/* The cut, for which there is no memory. */
	mutex_lock(&file->i_io_lock);
	read_error = ENOMEM;
	error = file->i_op->truncate(file, size);
	read_error = 0;
	printf("the cut answered %d\n", error);
	CHECK(error == ENOMEM);
	file->i_size = size;
	mutex_unlock(&file->i_io_lock);
	inode_release(file);
}

/* The disk has the old size, and nothing for fsck. */
static void
check_undone(
	void)
{
	struct inode *file;

	mount_volume();
	file = find_file("a");
	printf("the size is %lld\n", (long long)file->i_size);
	CHECK(file->i_size == 3 * (off_t)BLOCK);
	inode_release(file);
	wait_held(0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/* Holds the worker's next request to the disk until it is released. */
static void
stall_request(
	const struct bio *bio,
	int error)
{
	(void)bio;
	(void)error;
	if (thread_current() == main_thread || !__atomic_load_n(&stall_armed, __ATOMIC_ACQUIRE))
		return;
	__atomic_store_n(&stall_armed, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&stalled, 1, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&stall_released, __ATOMIC_ACQUIRE))
		(void)usleep(1000U);
}

/* Stops the worker at its next request to the disk. */
static void
arm_stall(
	void)
{
	each_request = stall_request;
	__atomic_store_n(&stalled, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&stall_released, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&stall_armed, 1, __ATOMIC_RELEASE);
}

/* Waits until the worker stands at a request. */
static void
wait_stalled(
	void)
{
	unsigned n;

	for (n = 0; !__atomic_load_n(&stalled, __ATOMIC_ACQUIRE); n++) {
		CHECK(n < PATIENCE);
		(void)usleep(1000U);
	}
}

/* Lets the stopped worker go a little later. */
static void *
release_later(
	void *argument)
{
	(void)argument;
	(void)usleep(100000U);
	__atomic_store_n(&stall_released, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* Starts the thread that lets the stopped worker go. */
static void
start_release(
	unsigned long *thread)
{
	CHECK(pthread_create(thread, NULL, release_later, NULL) == 0);
}

/* Mounts the volume on /vol. */
static void
mount_volume(
	void)
{
	struct fat_mount_args args;
	struct path directory;

	vm_resize_published = 1;
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", 0, &args, &volume) == 0);
	path_release(&directory);
}

/* Unmounts the volume. */
static void
unmount_volume(
	void)
{
	each_request = NULL;
	CHECK(unmount("/vol", 0) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
}

/* fsck finds nothing on the image as it is. */
static void
fsck_image(
	void)
{
	static char command[1024];
	int status;

	dump(dump_path);
	(void)snprintf(command, sizeof(command), "'%s' -n '%s' >/dev/null 2>&1", fsck_program, dump_path);
	fflush(NULL);
	status = system(command);
	if (status != 0) {
		(void)snprintf(command, sizeof(command), "'%s' -n '%s'", fsck_program, dump_path);
		(void)system(command);
		CHECK(!"fsck found something");
	}
}

/* Writes the image to a file, sparse, with the clean mark taken off so that fsck reads all of it. */
static void
dump(
	const char *path)
{
	static const uint8_t zero[PAGE];
	size_t done;
	size_t amount;
	uint8_t mark;
	int fd;

	mark = image[SUPERBLOCK_CLEAN];
	image[SUPERBLOCK_CLEAN] = 0;
	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > PAGE ? PAGE : image_bytes - done;
		if (kern_memcmp(image + done, zero, amount) == 0 && done + amount < image_bytes) {
			CHECK(lseek(fd, (long)amount, 1) >= 0);
			continue;
		}
		CHECK(write(fd, image + done, amount) == (long)amount);
	}
	(void)close(fd);
	image[SUPERBLOCK_CLEAN] = mark;
}

/* Makes a file of so many bytes of the pattern in the root. */
static struct inode *
make_file(
	const char *name,
	off_t bytes)
{
	static uint8_t data[BLOCK];
	struct inode_creation_request request;
	struct componentname component;
	struct file open_file;
	struct inode *made;
	off_t at;
	size_t amount;
	size_t n;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &made) == 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = made;
	open_file.f_ops = made->i_fop;
	for (at = 0; at < bytes; at += (off_t)amount) {
		amount = BLOCK;
		if ((off_t)amount > bytes - at)
			amount = (size_t)(bytes - at);
		for (n = 0; n < amount; n++)
			data[n] = pattern_at(at + (off_t)n);
		CHECK(open_file.f_ops->pwrite(&open_file, data, amount, at) == (ssize_t)amount);
		if ((at % (4 * 1024 * 1024)) == 0)
			CHECK(mount_sync_all() == 0);
	}
	return made;
}

/* Makes a file with data in the blocks named, holes elsewhere. */
static struct inode *
make_sparse(
	const char *name,
	const unsigned *blocks,
	unsigned count)
{
	static uint8_t data[BLOCK];
	struct file open_file;
	struct inode *file;
	off_t at;
	unsigned index;
	size_t n;

	file = make_file(name, 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (index = 0; index < count; index++) {
		at = (off_t)blocks[index] * BLOCK;
		for (n = 0; n < BLOCK; n++)
			data[n] = pattern_at(at + (off_t)n);
		CHECK(open_file.f_ops->pwrite(&open_file, data, BLOCK, at) == (ssize_t)BLOCK);
	}
	return file;
}

/* Finds a file of the root. */
static struct inode *
find_file(
	const char *name)
{
	struct componentname component;
	struct inode *found;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_lookup(volume->m_root, &component, &found) == 0);
	return found;
}

/* Changes a file's size as truncate(2) does. */
static void
truncate_to(
	struct inode *file,
	off_t size)
{
	int error;

	error = inode_truncate_limited_cred(file, size, UINT64_MAX, NULL, NULL);
	CHECK(error == 0);
}

/*
 * Truncates a file while the reads of one of its indirect blocks fail, which
 * leaves the blocks it names, past the new end, in the file.
 */
static void
cut_leaving_blocks(
	struct inode *file,
	off_t size,
	unsigned level)
{
	uint64_t sector;
	unsigned n;

	sector = test_indirect_sector(file, level);
	CHECK(sector != 0U);
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	for (n = 0; n < BLOCK / TEST_SECTOR; n++)
		bad_sectors[sector + n] = 1;
	bad_reads = 1;
	truncate_to(file, size);
	bad_reads = 0;
	kern_memset(bad_sectors, 0, sizeof(bad_sectors));
	CHECK(file->i_size == size);
}

/*
 * Leaves the volume with so many files, "t00" onwards, whose blocks past
 * their ends the next mount holds.
 */
static void
prepare_tails(
	unsigned count)
{
	static const unsigned blocks[] = { 0U, 12U, 12U + 1024U };
	static char name[8];
	struct inode *file;
	unsigned n;

	mount_volume();
	for (n = 0; n < count; n++) {
		(void)snprintf(name, sizeof(name), "t%02u", n);
		file = make_sparse(name, blocks, 3U);
		inode_release(file);
	}
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume();
	for (n = 0; n < count; n++) {
		(void)snprintf(name, sizeof(name), "t%02u", n);
		file = find_file(name);
		cut_leaving_blocks(file, 5000, 0U);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
	}
	unmount_volume();
}

/* Leaves the volume with a large file, "big", nearly all of whose blocks are past its end. */
static void
prepare_big(
	void)
{
	struct inode *file;

	mount_volume();
	file = make_file("big", (off_t)2560 * BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume();
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 1U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
}

/* The files the worker holds. */
static unsigned
tails_held(
	void)
{
	unsigned count;
	unsigned running;
	uint64_t lost;

	test_tails(volume, &count, &running, &lost);
	return count;
}

/* The held files the worker finished. */
static uint64_t
finished_count(
	void)
{
	uint64_t waits;
	uint64_t reclaimed;
	uint64_t finished;

	test_journal_counts(volume, &waits, &reclaimed, &finished);
	return finished;
}

/* The unlinked files the worker reclaimed. */
static uint64_t
reclaimed_count(
	void)
{
	uint64_t waits;
	uint64_t reclaimed;
	uint64_t finished;

	test_journal_counts(volume, &waits, &reclaimed, &finished);
	return reclaimed;
}

/* The allocations that waited for room. */
static uint64_t
room_wait_count(
	void)
{
	uint64_t waits;
	uint64_t reclaimed;
	uint64_t finished;

	test_journal_counts(volume, &waits, &reclaimed, &finished);
	return waits;
}

/* Waits until the worker holds so many files and works on none. */
static void
wait_held(
	unsigned held)
{
	unsigned count;
	unsigned running;
	uint64_t lost;
	unsigned n;

	for (n = 0;; n++) {
		test_tails(volume, &count, &running, &lost);
		if (count == held && running == 0U)
			break;
		CHECK(n < PATIENCE);
		(void)usleep(1000U);
	}
	CHECK(lost == 0U);
}

/* Waits until the worker finished so many held files. */
static void
wait_finished(
	uint64_t finished)
{
	unsigned n;

	for (n = 0; finished_count() < finished; n++) {
		CHECK(n < PATIENCE);
		(void)usleep(1000U);
	}
}

/* Reads zeroes over a range. */
static void
check_zeroes(
	struct inode *file,
	off_t from,
	off_t to)
{
	static uint8_t data[PAGE];
	struct file open_file;
	off_t at;
	size_t amount;
	size_t n;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = from; at < to; at += (off_t)amount) {
		amount = PAGE;
		if ((off_t)amount > to - at)
			amount = (size_t)(to - at);
		CHECK(open_file.f_ops->pread(&open_file, data, amount, at) == (ssize_t)amount);
		for (n = 0; n < amount; n++)
			CHECK(data[n] == 0);
	}
}

/* The byte the files hold at a place. */
static uint8_t
pattern_at(
	off_t at)
{
	return (uint8_t)(((uint64_t)at * 7U + (uint64_t)at / BLOCK) % 251U + 1U);
}

/* The sectors a file's inode records. */
static uint64_t
blocks_of(
	struct inode *file)
{
	struct stat status;

	kern_memset(&status, 0, sizeof(status));
	CHECK(inode_getattr(file, &status) == 0);
	return (uint64_t)status.st_blocks;
}

/* Makes an empty file in the root. */
static void
create_empty(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &made) == 0);
	inode_release(made);
}

/* Unlinks a file of the root. */
static void
unlink_name(
	const char *name)
{
	struct componentname component;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_unlink(volume->m_root, &component) == 0);
}

/* Writes into a file under its I/O lock, as write(2) does. */
static ssize_t
write_locked(
	struct inode *file,
	const void *data,
	size_t length,
	off_t offset)
{
	struct file open_file;
	ssize_t written;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	mutex_lock(&file->i_io_lock);
	written = vm_resize_pwrite(&open_file, data, length, offset);
	mutex_unlock(&file->i_io_lock);
	return written;
}

/* Writes a file until the volume has no room left. */
static void
fill_volume(
	void)
{
	static uint8_t data[BLOCK];
	struct inode *file;
	off_t at;
	ssize_t written;

	create_empty("filler");
	file = find_file("filler");
	for (at = 0;; at += BLOCK) {
		written = write_locked(file, data, BLOCK, at);
		if (written != (ssize_t)BLOCK)
			break;
	}
	CHECK(written == -ENOSPC || (written >= 0 && written < (ssize_t)BLOCK));
	inode_release(file);
	CHECK(mount_sync_all() == 0);
}

/*
 * Writes on a full volume while the worker is at an unlinked file it has
 * taken off its queue but has freed nothing of: the write gets its room.
 */
static void
write_after_unlink(
	void)
{
	static uint8_t data[BLOCK];
	struct inode *file;
	unsigned long releaser;
	ssize_t written;

	/* A full volume, with an empty file to write into. */
	mount_volume();
	create_empty("w");
	fill_volume();
	file = find_file("w");

	/* The worker stops where it reads what the unlinked file holds. */
	(void)buf_reclaim((size_t)1U << 30, 0);
	arm_stall();
	unlink_name("filler");
	wait_stalled();

	/* The write waits for the worker, which goes on a little later. */
	start_release(&releaser);
	written = write_locked(file, data, BLOCK, 0);
	CHECK(pthread_join(releaser, NULL) == 0);
	CHECK(written == (ssize_t)BLOCK);

	/* Leaves the volume empty again. */
	inode_release(file);
	unlink_name("w");
	unmount_volume();
	fsck_image();
}

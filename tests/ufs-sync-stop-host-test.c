/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's UFS on the host while its disk fails, and looks at what
 * the syncs, the unmount and the shutdown answer.
 *
 * The sources src/kern/fs/ufs.c, src/kern/block/{buf,disk,io}.c,
 * src/kern/vfs/{mount,inode,file,namecache,quota}.c and src/kern/shutdown.c
 * are built as they are and linked with this file.  The disk is an image in
 * memory that mkfs made; a write to it lands at once, and a scenario chooses
 * what its writes and its flushes answer.  The root of the namespace is a
 * stub, and the UFS volume is mounted on /vol.
 *
 * The rule every scenario checks: what a volume could not keep is told to a
 * sync(2), an unmount or a shutdown once, and after that they end.
 *
 *   healthy          a volume that works: a directory survives an unmount
 *   commit-sync      sync(2) meets the failure of the journal's commit
 *   commit-umount    the unmount meets it
 *   commit-shutdown  the shutdown meets it
 *   commit-hook      the flusher's commit meets it, and nobody waits for that
 *   commit-worker    the background writer's sync meets it
 *   commit-race      the flusher's commit meets it in the middle of a sync
 *   commit-fsync     an fsync meets it; the next sync(2) still says so
 *   refused          the flush fails, then the disk refuses writes for good
 *   refused-umount   an unmount and a shutdown meet that
 *   refused-plain    the same on a volume without a journal
 *   refused-through  the same on a volume that writes through
 *   fsync-race       that volume stops in the middle of an fsync
 *   refused-hook     the first failure of the flush reaches only the flusher
 *   tail             the tail journal is poisoned
 *   truncate         the disk refuses writes in the middle of a truncate
 *   readonly         a read-only mount whose disk fails a flush
 *   failing          a disk that goes on failing without refusing: told each time
 *   two-syncs        another sync hears of the stop while this one writes the pages
 *   readonly-later   the disk is marked read-only after a sync, then unmounted
 *   readonly-later-plain
 *                    the same on a volume without a journal
 *   writes-refused   the writes are refused while the flushes work
 *   writes-refused-plain
 *                    the same on a volume without a journal
 *   writes-refused-through
 *                    the same on a volume that writes through
 *   in-log           a sync runs while the stop is being logged
 *   readonly-log     the log of a read-only mount whose disk refuses a flush
 *   stop-said        a volume that stops says so in the log, once
 *   stop-gone        a volume whose medium is gone stops without that line
 *
 * Build and run it with tests/ufs-sync-stop-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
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

/* The most tries a call is given before it is said never to end. */
#define TEST_TRIES	12U

/* The unit an image is counted in. */
#define TEST_SECTOR	512U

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

/* What happens while the next write is under way (NULL: nothing). */
static void (*during_write)(void);

/* What happens while a sync writes the volume's pages the next time (NULL: nothing). */
static void (*in_pages)(void);

/* Whether a sync is to run while the next line about a stop is logged. */
static int sync_in_log;

/*
 * How many lines said that the volume stopped, that a sync could not write
 * everything after a stop, and that a sync of a read-only volume failed; and
 * the error the last of these named.
 */
static unsigned stops_said;
static unsigned stopped_syncs_said;
static unsigned readonly_syncs_said;
static int readonly_error_said;

/* The flusher's hook, which the journal's interval commit registers. */
static void (*hook)(void *);
static void *hook_argument;

/* The last thread that was made, run when its end is waited for. */
static void (*thread_entry)(void *);
static void *thread_argument;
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

static void scenario_healthy(void);
static void scenario_commit_sync(void);
static void scenario_commit_umount(void);
static void scenario_commit_shutdown(void);
static void scenario_commit_hook(void);
static void scenario_commit_worker(void);
static void scenario_commit_race(void);
static void scenario_commit_fsync(void);
static void scenario_refused(void);
static void scenario_refused_umount(void);
static void scenario_refused_plain(void);
static void scenario_refused_through(void);
static void scenario_fsync_race(void);
static void scenario_refused_hook(void);
static void scenario_tail(void);
static void scenario_truncate(void);
static void scenario_readonly(void);
static void scenario_failing(void);
static void scenario_two_syncs(void);
static void scenario_readonly_later(void);
static void scenario_readonly_later_plain(void);
static void scenario_writes_refused(void);
static void scenario_writes_refused_plain(void);
static void scenario_writes_refused_through(void);
static void scenario_in_log(void);
static void scenario_readonly_log(void);
static void scenario_stop_said(void);
static void scenario_stop_gone(void);
static void other_sync(void);
static void readonly_later(int flags);
static void writes_refused(int flags);
static void unmount_within(unsigned tries);
static void setup(const char *path);
static void volume_mount(int flags);
static void unmount_ends(void);
int __wrap_buf_flusher_hook(void (*function)(void *), void *argument, int add);
static void make_directory(const char *name);
static int have_directory(const char *name);
static int make_file(const char *name, struct inode **result);
static int fsync_inode(struct inode *inode);
static void lose_directory(void);
static void fail_directory(int landing);
static void stop_volume(void);
static void disk_works(void);
static int image_submit(struct disk *disk, struct bio *bio);
static int root_mount(struct mount *mountp);
static int root_lookup(struct inode *directory, const struct componentname *name, struct inode **result);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "healthy", scenario_healthy },
	{ "commit-sync", scenario_commit_sync },
	{ "commit-umount", scenario_commit_umount },
	{ "commit-shutdown", scenario_commit_shutdown },
	{ "commit-hook", scenario_commit_hook },
	{ "commit-worker", scenario_commit_worker },
	{ "commit-race", scenario_commit_race },
	{ "commit-fsync", scenario_commit_fsync },
	{ "refused", scenario_refused },
	{ "refused-umount", scenario_refused_umount },
	{ "refused-plain", scenario_refused_plain },
	{ "refused-through", scenario_refused_through },
	{ "fsync-race", scenario_fsync_race },
	{ "refused-hook", scenario_refused_hook },
	{ "tail", scenario_tail },
	{ "truncate", scenario_truncate },
	{ "readonly", scenario_readonly },
	{ "failing", scenario_failing },
	{ "two-syncs", scenario_two_syncs },
	{ "readonly-later", scenario_readonly_later },
	{ "readonly-later-plain", scenario_readonly_later_plain },
	{ "writes-refused", scenario_writes_refused },
	{ "writes-refused-plain", scenario_writes_refused_plain },
	{ "writes-refused-through", scenario_writes_refused_through },
	{ "in-log", scenario_in_log },
	{ "readonly-log", scenario_readonly_log },
	{ "stop-said", scenario_stop_said },
	{ "stop-gone", scenario_stop_gone }
};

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
 * Runs the scenario its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned index;

	/* Runs the one that was asked for, and lists them all without a name. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 3) {
			printf("%s\n", scenarios[index].name);
			continue;
		}
		if (kern_strcmp(argv[1], scenarios[index].name) != 0)
			continue;
		setup(argv[2]);
		scenarios[index].run();
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	/* A name there is no scenario for is a mistake. */
	if (argc >= 3)
		return 2;

	/* Succeeded: the names are listed. */
	return 0;
}

/* A directory made before an unmount is there after the next mount. */
static void
scenario_healthy(void)
{
	volume_mount(0);
	make_directory("kept");
	ANSWER(mount_sync_all(), 0);
	make_directory("later");
	hook(hook_argument);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("kept"));
	CHECK(have_directory("later"));
	ANSWER(unmount("/vol", 0), 0);
}

/* A sync(2) whose commit fails says so, once; the directory is lost. */
static void
scenario_commit_sync(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);

	/* The disk works again, and the directory is not on it. */
	disk_works();
	volume_mount(0);
	CHECK(!have_directory("lost"));
}

/* An unmount whose commit fails says so once, and the next one passes. */
static void
scenario_commit_umount(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
}

/* A shutdown whose commit fails says so once, and the next try goes on. */
static void
scenario_commit_shutdown(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(system_shutdown_prepare(), EIO);
	ANSWER(system_shutdown_prepare(), 0);
}

/* The flusher's commit has no caller to tell; the next sync(2) says it. */
static void
scenario_commit_hook(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	hook(hook_argument);

	/* The disk works again, and the failure is told all the same. */
	disk_works();
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* The background writer meets the failure first, and does not use it up. */
static void
scenario_commit_worker(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	CHECK(mount_sync_backend(volume) != 0);
	ANSWER(mount_sync_backend(volume), 0);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* The flusher's commit fails while a sync waits for the disk's flush: that sync fails too. */
static void
scenario_commit_race(void)
{
	unsigned before;

	/* Counts the flushes of a sync with nothing to commit; the last is the disk's own. */
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	before = flushes;
	ANSWER(mount_sync_backend(volume), 0);
	CHECK(flushes != before);

	/* The next sync has as many. */
	during_flush_number = flushes + (flushes - before);
	during_flush = lose_directory;
	ANSWER(mount_sync_backend(volume), EIO);
	CHECK(during_flush == NULL);
	ANSWER(mount_sync_backend(volume), 0);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
}

/* An fsync meets the failure first: every fsync fails, and the next sync(2) says it too. */
static void
scenario_commit_fsync(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(mount_sync_all() != 0);
	ANSWER(mount_sync_all(), 0);

	/* A volume that stopped calls no directory durable, after the sync too. */
	ANSWER(fsync_inode(volume->m_root), EROFS);
	unmount_ends();
}

/* A disk that gives up after a failed flush stops the volume, and the syncs end. */
static void
scenario_refused(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/* An unmount and then a shutdown that meet the refusal themselves end as well. */
static void
scenario_refused_umount(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(system_shutdown_prepare(), EIO);
	ANSWER(system_shutdown_prepare(), 0);
}

/* The same on a volume whose writes are delayed without a journal. */
static void
scenario_refused_plain(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	make_directory("lost");
	flush_error = EIO;
	refuse_after_flush = 1;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/* The same on a volume that writes through; an fsync of a directory meets the refusal first. */
static void
scenario_refused_through(void)
{
	volume_mount(MOUNT_WRITE_THROUGH);
	make_directory("made");
	flush_error = EIO;
	refuse_after_flush = 1;
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	CHECK(mount_sync_all() != 0);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* The volume stops while an fsync writes its inode: the fsync does not take the flush as good. */
static void
scenario_fsync_race(void)
{
	struct inode *file;

	volume_mount(MOUNT_WRITE_THROUGH);
	CHECK(make_file("file", &file) == 0);
	during_write = stop_volume;
	CHECK(fsync_inode(file) != 0);
	CHECK(during_write == NULL);
	inode_release(file);
}

/* The flusher's own flush meets the first failure and keeps quiet; the refusal after it is told. */
static void
scenario_refused_hook(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	refuse_after_flush = 1;
	(void)bio_flush(volume_disk);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* A poisoned tail journal is told once, and does not hold the unmount. */
static void
scenario_tail(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);

	/* The change fails after its first write, and what the journal holds is uncertain. */
	fail_directory(1);
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(fsync_inode(volume->m_root) != 0);
	unmount_ends();
}

/* A truncate the disk refuses while the volume goes on leaves the file its size. */
static void
scenario_truncate(void)
{
	struct inode *file;
	off_t before;
	int error;

	volume_mount(0);
	CHECK(make_file("file", &file) == 0);
	ANSWER(mount_sync_all(), 0);
	before = file->i_size;
	CHECK(before != 0);

	/* The new end lies inside a block, whose tail the truncate clears on the disk itself. */
	refused = 1;
	error = file->i_op->truncate(file, 100);
	printf("the truncate answered %d, the size is %lld\n",
	    error, (long long)file->i_size);
	CHECK(error == EROFS);
	CHECK(file->i_size == before);
	inode_release(file);
}

/* A volume mounted read-only has nothing to lose, whatever its disk's flush says. */
static void
scenario_readonly(void)
{
	volume_mount(MOUNT_READ_ONLY);
	flush_error = EIO;
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(volume->m_root), 0);
	flush_error = EOPNOTSUPP;
	ANSWER(mount_sync_all(), 0);
	flush_error = EROFS;
	ANSWER(mount_sync_all(), 0);
	ANSWER(fsync_inode(volume->m_root), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* A disk that fails and does not refuse is asked again, and says so each time. */
static void
scenario_failing(void)
{
	unsigned try;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	flush_error = EIO;
	for (try = 0; try < TEST_TRIES; try++)
		ANSWER(mount_sync_all(), EIO);
	ANSWER(unmount("/vol", 0), EIO);

	/* It works again within the retries, and nothing was given up. */
	disk_works();
	make_directory("kept");
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("kept"));
}

/*
 * A sync under way while another sync hears of a stop fails as well: what
 * was lost may have been a change made before it.
 */
static void
scenario_two_syncs(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("mine");
	in_pages = other_sync;
	ANSWER(mount_sync_all(), EIO);
	CHECK(in_pages == NULL);
	ANSWER(mount_sync_all(), 0);
}

/* A disk marked read-only while the volume is mounted does not keep it mounted. */
static void
scenario_readonly_later(void)
{
	readonly_later(0);
}

/* The same without a journal. */
static void
scenario_readonly_later_plain(void)
{
	readonly_later(MOUNT_NO_JOURNAL);
}

/* A disk whose writes are refused while its flushes work does not keep the volume mounted. */
static void
scenario_writes_refused(void)
{
	writes_refused(0);
}

/* The same without a journal. */
static void
scenario_writes_refused_plain(void)
{
	writes_refused(MOUNT_NO_JOURNAL);
}

/* The same on a volume that writes through. */
static void
scenario_writes_refused_through(void)
{
	writes_refused(MOUNT_WRITE_THROUGH);
}

/* A sync that runs while the stop is being logged does not report success for what was lost. */
static void
scenario_in_log(void)
{
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	write_error = EROFS;
	sync_in_log = 1;
	ANSWER(mount_sync_all(), EIO);
	CHECK(sync_in_log == 0);
	ANSWER(mount_sync_all(), 0);
}

/* The log of a read-only mount does not say that the volume stopped, and names the disk's error. */
static void
scenario_readonly_log(void)
{
	volume_mount(MOUNT_READ_ONLY);
	flush_error = EROFS;
	ANSWER(mount_sync_all(), 0);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 0U);
	CHECK(stopped_syncs_said == 0U);
	CHECK(readonly_syncs_said == 1U);
	CHECK(readonly_error_said == EROFS);
}

/* A volume that stops says so once. */
static void
scenario_stop_said(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	flush_error = EIO;
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(stops_said == 1U);
}

/* A volume whose medium went stops and is told of by the sync, without the line about its writes. */
static void
scenario_stop_gone(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	disk_media_revoke(volume_disk);
	hook(hook_argument);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 0U);
}

/* Loses a directory to the flusher's commit, then syncs while the other sync is under way. */
static void
other_sync(void)
{
	lose_directory();
	ANSWER(mount_sync_all(), EIO);
}

/* Marks the disk read-only after a sync, and unmounts. */
static void
readonly_later(
	int flags)
{
	volume_mount(flags);
	ANSWER(mount_sync_all(), 0);
	volume_disk->d_flags |= DISK_READ_ONLY;
	unmount_within(3U);
}

/* Refuses every write after a sync, and unmounts. */
static void
writes_refused(
	int flags)
{
	volume_mount(flags);
	ANSWER(mount_sync_all(), 0);
	write_error = EROFS;
	unmount_within(3U);
}

/* Unmounts, which ends within the tries; each try that fails answers EIO. */
static void
unmount_within(
	unsigned tries)
{
	unsigned try;
	int error;

	error = EIO;
	for (try = 0; try < tries && error != 0; try++) {
		error = unmount("/vol", 0);
		printf("unmount %u answered %d\n", try + 1U, error);
		CHECK(error == 0 || error == EIO);
	}
	CHECK(error == 0);
}

/* Reads the image, makes the disk and the namespace. */
static void
setup(
	const char *path)
{
	struct mount *root;
	ssize_t count;
	size_t room;
	int fd;

	/* Reads the whole image. */
	room = 64U * 1024U * 1024U;
	image = malloc(room);
	CHECK(image != NULL);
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
	CHECK(filesystem_register(&ufs_filesystem_type) == 0);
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
	volume_disk->d_max_transfer_blocks = 128;
	volume_disk->d_ops = &image_ops;
	CHECK(disk_create(volume_disk) == 0);
}

/* Mounts the volume on /vol. */
static void
volume_mount(
	int flags)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "vol", flags, &args, &volume), 0);
	path_release(&directory);
}

/*
 * Unmounts a volume whose stop a sync already told.  An fsync that failed
 * after it is told once more, and nothing holds the unmount after that.
 */
static void
unmount_ends(void)
{
	int error;

	error = unmount("/vol", 0);
	printf("the unmount answered %d\n", error);
	if (error != 0)
		ANSWER(unmount("/vol", 0), 0);
}

/* Makes a directory in the volume's root. */
static void
make_directory(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	CHECK(inode_mkdir(volume->m_root, &component, &request, &made) == 0);
	inode_release(made);
}

/* Tells whether the volume's root has a directory. */
static int
have_directory(
	const char *name)
{
	struct componentname component;
	struct inode *found;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	error = inode_lookup(volume->m_root, &component, &found);
	CHECK(error == 0 || error == ENOENT);
	if (error == 0)
		inode_release(found);
	return error == 0;
}

/* Makes a file long enough to need an indirect block. */
static int
make_file(
	const char *name,
	struct inode **result)
{
	static uint8_t data[4096];
	struct inode_creation_request request;
	struct componentname component;
	struct file file;
	off_t offset;
	ssize_t count;
	int error;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	error = inode_create(volume->m_root, &component, &request, result);
	if (error != 0)
		return error;

	/* Writes past what the inode's own pointers reach. */
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = *result;
	file.f_ops = (*result)->i_fop;
	for (offset = 0; offset < 1024 * 1024; offset += (off_t)sizeof(data)) {
		count = file.f_ops->pwrite(&file, data, sizeof(data), offset);
		if (count != (ssize_t)sizeof(data))
			return EIO;
	}
	return 0;
}

/* Calls the kernel's fsync on an inode, through a description of its own. */
static int
fsync_inode(
	struct inode *inode)
{
	static struct file file;
	int error;

	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_vm_inode = inode;
	file.f_ops = inode->i_fop;
	error = file_fsync(&file);
	printf("the fsync answered %d\n", error);
	return error;
}

/* Makes a directory whose commit, by the flusher, fails; the disk works after that. */
static void
lose_directory(void)
{
	make_directory("lost");
	write_error = EIO;
	hook(hook_argument);
	disk_works();
}

/* Makes a directory whose writes fail after some that land. */
static void
fail_directory(
	int landing)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;
	int error;

	writes_left = landing;
	component.cn_nameptr = "lost";
	component.cn_namelen = 4;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	made = NULL;
	error = inode_mkdir(volume->m_root, &component, &request, &made);
	printf("the mkdir answered %d\n", error);
	if (made != NULL)
		inode_release(made);
	CHECK(error != 0);
}

/* Stops the volume by a change that fails half way; the disk writes again after that, but does not flush. */
static void
stop_volume(void)
{
	fail_directory(1);
	disk_works();
	flush_error = EIO;
}

/* Lets the disk work again. */
static void
disk_works(void)
{
	flush_error = 0;
	write_error = 0;
	refuse_after_flush = 0;
	refused = 0;
	writes_left = -1;
}

/* The disk: an image in memory whose writes and flushes fail as asked. */
static int
image_submit(
	struct disk *disk,
	struct bio *bio)
{
	void (*run)(void);
	uint8_t *place;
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

	/* Works out what the request answers. */
	(void)disk;
	bytes = 0;
	place = NULL;
	error = 0;
	if (bio->b_op != BIO_READ && refused) {
		error = EROFS;
	} else if (bio->b_op == BIO_FLUSH) {
		error = flush_error;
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
	}

	/* Moves the data of a request that works. */
	if (error == 0 && bio->b_op != BIO_FLUSH) {
		bytes = (size_t)bio->b_block_count * TEST_SECTOR;
		place = image + bio->b_mapped_block * TEST_SECTOR;
		CHECK(bio->b_data != NULL);
		CHECK(bio->b_mapped_block * TEST_SECTOR + bytes <= image_bytes);
		if (bio->b_op == BIO_WRITE)
			kern_memcpy(place, bio->b_data, bytes);
		else
			kern_memcpy(bio->b_data, place, bytes);
	}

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
	in_pages = NULL;
	run();
	return 0;
}

/*
 * Makes a thread, which this program never runs beside itself: the journal's
 * worker runs when its end is waited for, and the flusher never does.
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
	thread_entry = entry;
	thread_argument = argument;
	*result = &made;
	return 0;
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

/* The small services of the kernel, which do nothing here. */
const struct file_ops fifo_file_ops;
int backing_claim_check_mount(struct disk *disk, unsigned flags) { (void)disk; (void)flags; return 0; }
int backing_claim_find_extent_owner(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *self, const struct backing_claim **owner) { (void)disk; (void)block; (void)count; (void)self; *owner = NULL; return 0; }
int backing_mutation_begin_disk(struct disk *disk, uint64_t block, uint64_t count, const struct backing_claim *claim, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)claim; (void)guard; return 0; }
int backing_mutation_begin_disk_filesystem(struct disk *disk, uint64_t block, uint64_t count, struct backing_mutation_guard *guard) { (void)disk; (void)block; (void)count; (void)guard; return 0; }
void backing_mutation_end(struct backing_mutation_guard *guard) { (void)guard; }
int cache_memory_reserve(enum cache_memory_kind kind, size_t bytes, int optional) { (void)kind; (void)bytes; (void)optional; return 0; }
void cache_memory_commit(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_cancel(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
void cache_memory_release(enum cache_memory_kind kind, size_t bytes) { (void)kind; (void)bytes; }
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
void sched_sleep(uint64_t deadline) { ticks = deadline; }
struct thread *thread_current(void) { return &test_thread; }
void thread_start(struct thread *thread) { (void)thread; }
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

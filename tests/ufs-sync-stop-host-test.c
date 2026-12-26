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
 * stub, and the UFS volume is mounted on /vol.  The disk, the clock and the
 * kernel services around them are in volume-host-harness.inc.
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
 *   stop-gone        a volume whose medium is gone says so as well, once
 *   discarded        the page cache's maps of a stopped volume whose journal
 *                    was discarded
 *
 * Build and run it with tests/ufs-sync-stop-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include "volume-host-harness.inc"


/* The most tries a call is given before it is said never to end. */
#define TEST_TRIES	12U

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
static void scenario_discarded(void);
static void other_sync(void);
static void readonly_later(int flags);
static void writes_refused(int flags);
static void unmount_within(unsigned tries);
static void volume_mount(int flags);
static void unmount_ends(void);
static void make_directory(const char *name);
static int have_directory(const char *name);
static int make_file(const char *name, struct inode **result);
static int fsync_inode(struct inode *inode);
static void lose_directory(void);
static void fail_directory(int landing);
static void stop_volume(void);
static void disk_works(void);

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
	{ "stop-gone", scenario_stop_gone },
	{ "discarded", scenario_discarded }
};

/*
 * Runs the scenario its first argument names on the image its second names.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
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

/* A volume whose medium went stops, says so in the log all the same, and is told of by the sync. */
static void
scenario_stop_gone(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	disk_media_revoke(volume_disk);
	hook(hook_argument);
	ANSWER(mount_sync_all(), EIO);
	CHECK(stops_said == 1U);
}

/*
 * A volume that stopped and whose journal was discarded: the page cache may
 * not read the maps of its files any more (EIO), and may neither write to it
 * nor allocate on it, which a volume that takes no write says first (EROFS).
 */
static void
scenario_discarded(void)
{
	struct inode_data_extent extent;
	struct inode *file;

	volume_mount(0);
	CHECK(make_file("file", &file) == 0);
	ANSWER(mount_sync_all(), 0);

	/* The disk refuses the writes of a new directory, and the volume stops. */
	make_directory("lost");
	write_error = EROFS;
	ANSWER(mount_sync_all(), EIO);
	disk_works();
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), 0);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_WRITEBACK, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE, NULL, &extent), EROFS);

	/* A kind of mapping nothing knows is refused as ever. */
	ANSWER(file->i_op->data_map(file, 0, 8192, 3U, NULL, &extent), EOPNOTSUPP);

	/* The stop's transactions are discarded, as the first step of an unmount does. */
	ANSWER(volume->m_type->prepare_unmount(volume), 0);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_READ, NULL, &extent), EIO);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_WRITEBACK, NULL, &extent), EROFS);
	ANSWER(file->i_op->data_map(file, 0, 8192, INODE_DATA_ALLOCATE, NULL, &extent), EROFS);
	inode_release(file);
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

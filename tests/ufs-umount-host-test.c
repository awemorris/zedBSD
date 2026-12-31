/*
 * The unmount of a UFS volume that stopped taking writes, tested on the host.
 *
 * The scenarios run the kernel's own file system, buffer cache, disk layer,
 * and mount code on an image in memory:
 *
 *   healthy          an unmount of a volume that takes writes says nothing
 *   told-sync        after a sync that told of the stop, one unmount fails
 *   told-unmount     an unmount whose own sync meets the stop is the one that fails
 *   told-busy        an unmount refused as busy has not told of the stop
 *   told-pages       a want of memory for the pages passes; their refusal tells
 *   told-private     a private mount, with nobody to tell, goes at once
 *   told-read-only   a read-only mount has not stopped
 *
 * Build and run it with tests/ufs-umount-host-test.sh.  The last line of a
 * scenario that passes is "NAME: PASS".
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "volume-host-harness.inc"

/* The first block of the lines the scenarios write beside the file system, in its free space. */
#define TEST_LINE		40000U

/* The blocks of a line. */
#define TEST_LINE_BLOCKS	8U

/* The lines of the log that say that an unmount fails for the stop. */
static unsigned told_said;

/* What the page phase of a stopped volume answers, once, and how often it ran. */
static int pages_answer;
static unsigned pages_taken;

static void scenario_healthy(void);
static void scenario_told_sync(void);
static void scenario_told_unmount(void);
static void scenario_told_busy(void);
static void scenario_told_pages(void);
static void scenario_told_private(void);
static void scenario_told_read_only(void);
static void read_log(const char *line);
static int volume_mount_error(int flags);
static uint64_t dirty_bytes(void);
static void volume_mount(int flags);
static void stop_volume(void);
static void make_directory(const char *name);
static int have_directory(const char *name);
static void dirty_lines(unsigned count, uint8_t value);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "healthy", scenario_healthy },
	{ "told-sync", scenario_told_sync },
	{ "told-unmount", scenario_told_unmount },
	{ "told-busy", scenario_told_busy },
	{ "told-pages", scenario_told_pages },
	{ "told-private", scenario_told_private },
	{ "told-read-only", scenario_told_read_only }
};

/* Runs the scenario its first argument names on the image its second names. */
int
main(
	int argc,
	char **argv)
{
	int status;

	during_log = read_log;
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* A volume that takes writes is unmounted at once, and what it was given is on the disk. */
static void
scenario_healthy(void)
{
	volume_mount(0);
	make_directory("kept");
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 0);
	CHECK(pages_taken == 0);

	volume_mount(MOUNT_NO_JOURNAL);
	CHECK(have_directory("kept"));
	make_directory("later");
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 0);
}

/* A sync told of the stop, perhaps to somebody else: one unmount says it again, and the next one ends. */
static void
scenario_told_sync(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	ANSWER(mount_sync_all(), EIO);
	ANSWER(mount_sync_all(), 0);
	CHECK(told_said == 0);
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(told_said == 1);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 1);

	/* The same without a journal. */
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	(void)mount_sync_all();
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 2);
}

/* The commit of the unmount itself fails and stops the volume: that is said once. */
static void
scenario_told_unmount(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	write_error = EIO;
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(stops_said == 1);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 0);
}

/* An unmount refused as busy says nothing of the stop, so the next one does. */
static void
scenario_told_busy(void)
{
	struct path root;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	ANSWER(mount_sync_all(), EIO);
	path_init(&root);
	path_set(&root, volume, volume->m_root);
	ANSWER(unmount("/vol", 0), EBUSY);
	CHECK(told_said == 0);
	path_release(&root);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 1);
}

/* The page phase of a stopped volume: ENOMEM passes and tells nothing, a refusal of the volume tells. */
static void
scenario_told_pages(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	ANSWER(mount_sync_all(), EIO);
	pages_answer = ENOMEM;
	ANSWER(unmount("/vol", 0), ENOMEM);
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(told_said == 1);
	ANSWER(unmount("/vol", 0), 0);

	/* The volume was not mounted read-only, and does not say so. */
	volume_mount(0);
	stop_volume();
	(void)mount_sync_all();
	pages_answer = EROFS;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 1);
}

/* A private mount whose sync told of the stop goes at once, and the log says nothing of its unmount. */
static void
scenario_told_private(void)
{
	struct fat_mount_args args;
	struct mount *private;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	ANSWER(mount_private("ufs", volume_disk, 0, &args, &private), 0);
	private->m_type->stop(private, "a test", EIO);
	ANSWER(mount_sync(private), EIO);
	ANSWER(unmount_private(private), 0);
	CHECK(told_said == 0);
}

/* A read-only mount of a disk that owes others' writes does not fail its unmount. */
static void
scenario_told_read_only(void)
{
	volume_mount(0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(MOUNT_READ_ONLY);
	dirty_lines(2, 0x51);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 0);
}

/* Counts the lines of the log about an unmount. */
static void
read_log(
	const char *line)
{
	if (strstr(line, "the unmount fails once to say so") != NULL)
		told_said++;
}

/* The page cache of a stopped volume, which answers what a scenario asked for, once. */
int
vm_object_writeback_mount(
	struct mount *mountp,
	void *buffer,
	size_t bytes)
{
	int error;

	(void)mountp;
	(void)buffer;
	(void)bytes;
	pages_taken++;
	error = pages_answer;
	pages_answer = 0;
	return error;
}

/* The lookups below a private mount, which nothing here makes. */
int
cwdinfo_init(
	struct cwdinfo *context,
	const struct path *root)
{
	(void)context;
	(void)root;
	return ENOSYS;
}

int
namei_path_at(
	struct cwdinfo *context,
	const char *path,
	struct path *result)
{
	(void)context;
	(void)path;
	(void)result;
	return ENOSYS;
}

void
cwdinfo_destroy(
	struct cwdinfo *context)
{
	(void)context;
}

/* Mounts the volume on /vol. */
static void
volume_mount(
	int flags)
{
	CHECK(volume_mount_error(flags) == 0);
}

/* Tries to mount the volume on /vol, and answers what the mount did. */
static int
volume_mount_error(
	int flags)
{
	struct fat_mount_args args;
	struct path directory;
	struct mount *mounted;
	int error;

	/* The flusher is made before the journal's worker, or the harness runs the wrong one. */
	if (flusher_entry == NULL)
		flusher_pass();

	/* Mounts it. */
	kern_memset(&args, 0, sizeof(args));
	args.fspec = volume_disk->d_name;
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	mounted = NULL;
	error = mount_at("ufs", &directory, "vol", flags, &args, &mounted);
	printf("the mount answered %d\n", error);
	path_release(&directory);
	if (error == 0)
		volume = mounted;
	return error;
}

/* Stops the volume as the file system does when its own writes fail for good. */
static void
stop_volume(void)
{
	volume->m_type->stop(volume, "a test", EIO);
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

/* Fills the first block of each of count lines with a value, which waits in the cache. */
static void
dirty_lines(
	unsigned count,
	uint8_t value)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	uint64_t before;
	uint32_t flags;
	unsigned n;

	/* Without a mount the disk writes through, unless it says that it has a cache. */
	flags = volume_disk->d_flags;
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	before = dirty_bytes();
	kern_memset(data, value, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	for (n = 0; n < count; n++)
		CHECK(disk_write_context(volume_disk, TEST_LINE + (uint64_t)n * TEST_LINE_BLOCKS, 1, data, &context) == 0);
	CHECK(dirty_bytes() > before);
	volume_disk->d_flags = flags;
}

/* The bytes the cache holds dirty. */
static uint64_t
dirty_bytes(void)
{
	struct bufcache_stats stats;

	buf_get_stats(&stats);
	return stats.dirty_bytes;
}

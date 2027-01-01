/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a UFS volume keeps beside the bytes of its files, tested on the host.
 *
 * The scenarios run the kernel's own file system, buffer cache, disk layer,
 * and the generic inode and mount code on an image in memory:
 *
 *   directory-times  one change of a directory's names leaves its time on the disk
 *   write-times      so does one write over a file's own bytes
 *   write-once       more writes in the same second write the inode no more
 *   chmod-refused    a mode whose ACL cannot be stored leaves the old mode
 *   barrier-owed     an inode that leaves memory leaves the mount the barrier it owes
 *   snapshot-full    a snapshot without room is lost, and not the volume's writes
 *
 * Build and run it with tests/ufs-attributes-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include "volume-host-harness.inc"
#include <uapi/snapshot.h>

/* The bytes of the file the scenarios write. */
#define TEST_FILE_BYTES	8192U

/* The mounted volume. */
static struct mount *volume;

/* What posix_acl_chmod() answers. */
static int acl_answer;

/* The lines of the log that say that the snapshot was lost. */
static unsigned snapshot_lost_said;

static void scenario_directory_times(void);
static void scenario_write_times(void);
static void scenario_write_once(void);
static void scenario_chmod_refused(void);
static void scenario_barrier_owed(void);
static void scenario_snapshot_full(void);
static void scenario_sync_past_file(void);
static int image_has(const char *name);
static void no_pages(void);
static void read_log(const char *line);
static void volume_mount(void);
static void volume_again(void);
static void evict_inodes(void);
static struct inode *find(const char *name);
static struct inode *make_file(const char *name);
static void name_of(const char *name, struct componentname *component);
static void write_over(struct inode *inode, off_t offset, uint8_t value);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "directory-times", scenario_directory_times },
	{ "write-times", scenario_write_times },
	{ "write-once", scenario_write_once },
	{ "chmod-refused", scenario_chmod_refused },
	{ "barrier-owed", scenario_barrier_owed },
	{ "snapshot-full", scenario_snapshot_full },
	{ "sync-past-file", scenario_sync_past_file }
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

/* Stands in for the update of the access ACL after a change of mode. */
int
posix_acl_chmod(
	struct inode *inode,
	mode_t mode)
{
	(void)inode;
	(void)mode;
	return acl_answer;
}

/* No file of these scenarios has a set-id bit or a mapping: nothing is accepted. */
unsigned
vfs_setid_accept_begin(
	struct inode *inode,
	mode_t mode)
{
	(void)inode;
	(void)mode;
	return 0;
}

/* Nor is anything taken back. */
void
vfs_setid_accept_abort(
	struct inode *inode,
	unsigned accepted)
{
	(void)inode;
	(void)accepted;
}

/* Nor does a change of size clear one. */
int
vfs_clear_setid_on_content_change(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

/* Nor does a write. */
int
vfs_clear_setid_on_write(
	struct inode *inode,
	const struct ucred *credential)
{
	(void)inode;
	(void)credential;
	return 0;
}

/* A name made, and later changed, in a directory that nothing else changes. */
static void
scenario_directory_times(void)
{
	struct componentname component;
	struct componentname other;
	struct inode *made;
	time_t start;

	start = harness_seconds;
	volume_mount();
	volume_again();

	/* One name made. */
	harness_seconds = start + 100;
	made = make_file("one");
	inode_release(made);
	CHECK(volume->m_root->i_mtime.tv_sec == start + 100);
	volume_again();
	CHECK(volume->m_root->i_mtime.tv_sec == start + 100);
	CHECK(volume->m_root->i_ctime.tv_sec == start + 100);

	/* One name changed. */
	harness_seconds = start + 200;
	name_of("one", &component);
	name_of("two", &other);
	ANSWER(inode_rename(volume->m_root, &component, volume->m_root, &other, 0), 0);
	volume_again();
	CHECK(volume->m_root->i_mtime.tv_sec == start + 200);
	ANSWER(unmount("/vol", 0), 0);
}

/* One write over bytes the file has, which changes nothing else of it. */
static void
scenario_write_times(void)
{
	struct inode *file;
	time_t start;

	start = harness_seconds;
	volume_mount();
	file = make_file("file");
	inode_release(file);
	volume_again();

	/* The write, a day later. */
	harness_seconds = start + 86400;
	file = find("file");
	CHECK(file->i_mtime.tv_sec == start);
	write_over(file, 0, 0x42U);
	inode_release(file);
	volume_again();
	file = find("file");
	CHECK(file->i_mtime.tv_sec == start + 86400);
	CHECK(file->i_ctime.tv_sec == start + 86400);

	/* A change of mode sets the time of the change alone. */
	harness_seconds = start + 90000;
	CHECK(file->i_op->sync(file) == 0);
	inode_touch(file, INODE_ATTR_CTIME);
	inode_release(file);
	volume_again();
	file = find("file");
	CHECK(file->i_mtime.tv_sec == start + 86400);
	CHECK(file->i_ctime.tv_sec == start + 90000);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* The inode is written once for all the writes of a second, and again in the next one. */
static void
scenario_write_once(void)
{
	struct inode *file;
	unsigned writes;
	unsigned n;

	volume_mount();
	file = make_file("file");
	harness_seconds += 10;
	inode_touch(file, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	ANSWER(mount_sync_all(), 0);

	/* The same second again. */
	writes = write_requests;
	for (n = 0; n < 5U; n++)
		inode_touch(file, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	ANSWER(mount_sync_all(), 0);
	CHECK(write_requests == writes);

	/* A time of reading alone is not worth a write. */
	harness_seconds++;
	inode_touch(file, INODE_ATTR_ATIME);
	ANSWER(mount_sync_all(), 0);
	CHECK(write_requests == writes);

	/* The next second. */
	inode_touch(file, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	ANSWER(mount_sync_all(), 0);
	CHECK(write_requests > writes);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* The access ACL of the file cannot be stored: the call fails, and the mode stays. */
static void
scenario_chmod_refused(void)
{
	struct stat status;
	struct inode *file;

	volume_mount();
	file = make_file("file");
	kern_memset(&status, 0, sizeof(status));
	status.st_mode = 0600;
	status.st_uid = 5;
	acl_answer = ENOSPC;
	ANSWER(inode_setattr(file, &status, INODE_ATTR_MODE | INODE_ATTR_UID), ENOSPC);
	CHECK((file->i_mode & 07777) == 0644);
	CHECK(file->i_uid == 0);
	inode_release(file);
	volume_again();
	file = find("file");
	CHECK((file->i_mode & 07777) == 0644);
	CHECK(file->i_uid == 0);

	/* With room for the ACL the same call changes them. */
	acl_answer = 0;
	ANSWER(inode_setattr(file, &status, INODE_ATTR_MODE | INODE_ATTR_UID), 0);
	inode_release(file);
	volume_again();
	file = find("file");
	CHECK((file->i_mode & 07777) == 0600);
	CHECK(file->i_uid == 5);
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/* A file that owes a barrier for its mapped pages is evicted from the inode cache. */
static void
scenario_barrier_owed(void)
{
	struct inode *file;

	/* A file that owes nothing leaves nothing behind. */
	volume_mount();
	file = make_file("file");
	inode_release(file);
	evict_inodes();
	CHECK(volume->m_vm_unsettled == 0);

	/* One that owes a barrier does. */
	file = find("file");
	file->i_vm_unsettled = 1;
	inode_release(file);
	evict_inodes();
	CHECK(volume->m_vm_unsettled != 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* More is written over than the snapshot can keep: the writes go on without it. */
static void
scenario_snapshot_full(void)
{
	static uint8_t data[TEST_FILE_BYTES];
	struct snapshot_control request;
	struct inode *file;
	struct file reader;
	uint32_t capacity;
	unsigned block;
	unsigned blocks;

	/* A file with more blocks than the snapshot has room for. */
	kern_memset(&request, 0, sizeof(request));
	volume_mount();
	request.command = KERN_SNAPSHOT_STATUS;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	capacity = request.capacity_sectors;
	CHECK(capacity != 0);
	blocks = capacity / (TEST_FILE_BYTES / TEST_SECTOR) + 8U;
	file = make_file("file");
	for (block = 0; block < blocks; block++)
		write_over(file, (off_t)block * TEST_FILE_BYTES, 0x11U);
	ANSWER(mount_sync_all(), 0);

	/* The snapshot, and every block written over. */
	request.command = KERN_SNAPSHOT_CREATE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) != 0);
	ANSWER(unmount("/vol", 0), EBUSY);
	for (block = 0; block < blocks; block++)
		write_over(file, (off_t)block * TEST_FILE_BYTES, 0x22U);
	ANSWER(mount_sync_all(), 0);
	CHECK(snapshot_lost_said == 1);
	request.command = KERN_SNAPSHOT_STATUS;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) == 0 && request.device[0] != '\0');

	/* The disk of the lost snapshot goes, and there is nothing more to delete. */
	request.command = KERN_SNAPSHOT_DELETE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	ANSWER(mount_snapshotctl(volume, &request), ENOENT);

	/* Another snapshot is lost too, and is no reason to stay mounted. */
	request.command = KERN_SNAPSHOT_CREATE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	for (block = 0; block < blocks; block++)
		write_over(file, (off_t)block * TEST_FILE_BYTES, 0x33U);
	inode_release(file);
	CHECK(snapshot_lost_said == 2);
	volume_again();

	/* The bytes are there, and no snapshot is. */
	request.command = KERN_SNAPSHOT_STATUS;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) == 0 && request.device[0] == '\0');
	file = find("file");
	kern_memset(&reader, 0, sizeof(reader));
	reader.f_inode = file;
	reader.f_ops = file->i_fop;
	for (block = 0; block < blocks; block++) {
		CHECK(reader.f_ops->pread(&reader, data, sizeof(data), (off_t)block * TEST_FILE_BYTES) == (ssize_t)sizeof(data));
		CHECK(data[0] == 0x33U && data[sizeof(data) - 1U] == 0x33U);
	}
	inode_release(file);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A sync while the pages of one file cannot be written: it fails, and the
 * name another file was given is on the disk, in the journal, all the same.
 */
static void
scenario_sync_past_file(void)
{
	struct inode *made;
	int on_disk;

	volume_mount();
	ANSWER(mount_sync(volume), 0);
	made = make_file("kept-name");
	inode_release(made);

	/* The journal gathers the name in memory until something asks for it. */
	on_disk = image_has("kept-name");
	CHECK(!on_disk);

	/* The sync says that the pages failed, and has written the name. */
	in_pages = no_pages;
	pages_stay = 1;
	pages_error = EIO;
	ANSWER(mount_sync(volume), EIO);
	in_pages = NULL;
	pages_error = 0;
	on_disk = image_has("kept-name");
	CHECK(on_disk);
	(void)unmount("/vol", 0);
}

/* Tells whether the disk holds a name's bytes anywhere. */
static int
image_has(
	const char *name)
{
	size_t bytes;
	size_t at;
	int differs;

	/* Looks at every place the name may start. */
	bytes = kern_strlen(name);
	for (at = 0; at + bytes <= image_bytes; at++) {
		differs = memcmp(image + at, name, bytes);
		if (differs == 0)
			return 1;
	}

	/* No such bytes. */
	return 0;
}

/* The page phase of a sync that has only its answer. */
static void
no_pages(void)
{
}

/* Counts the lines of the log a scenario asks about. */
static void
read_log(
	const char *line)
{
	if (kern_strstr(line, "the snapshot is lost") != NULL)
		snapshot_lost_said++;
}

/* Mounts the volume on /vol. */
static void
volume_mount(void)
{
	struct fat_mount_args args;
	struct path directory;

	/* The flusher is made before the journal's worker, or the harness runs the wrong one. */
	if (flusher_entry == NULL)
		flusher_pass();

	/* Mounts it. */
	kern_memset(&args, 0, sizeof(args));
	args.fspec = volume_disk->d_name;
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", 0, &args, &volume) == 0);
	path_release(&directory);
}

/* Unmounts the volume as an ordinary shutdown does, and mounts it again. */
static void
volume_again(void)
{
	ANSWER(unmount("/vol", 0), 0);
	volume_mount();
}

/* Lets every inode of the volume that nothing uses leave memory. */
static void
evict_inodes(void)
{
	namecache_purge_mount(volume);
	inode_cache_purge_mount(volume);
}

/* Finds a file in the volume's root. */
static struct inode *
find(
	const char *name)
{
	struct componentname component;
	struct inode *found;

	name_of(name, &component);
	CHECK(inode_lookup(volume->m_root, &component, &found) == 0);
	return found;
}

/* Makes a file of one block in the volume's root. */
static struct inode *
make_file(
	const char *name)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	name_of(name, &component);
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &made) == 0);
	write_over(made, 0, 0x41U);
	return made;
}

/* Describes a name for a lookup. */
static void
name_of(
	const char *name,
	struct componentname *component)
{
	component->cn_nameptr = name;
	component->cn_namelen = kern_strlen(name);
	component->cn_flags = 0;
}

/* Writes one block of a file as write() does: the file system's write, and then the times. */
static void
write_over(
	struct inode *inode,
	off_t offset,
	uint8_t value)
{
	static uint8_t data[TEST_FILE_BYTES];
	struct file file;

	kern_memset(data, value, sizeof(data));
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	CHECK(file.f_ops->pwrite(&file, data, sizeof(data), offset) == (ssize_t)sizeof(data));
	inode_touch(inode, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
}

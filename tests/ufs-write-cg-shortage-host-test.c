/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * A cylinder group written when memory runs out, at each place where the
 * file system pins a line during a one-byte write into an empty file: the
 * lines nothing holds are dropped and every allocation refused, before the
 * pin or after it.  Wherever it happens, the write needs no memory it cannot
 * have, and writes its byte.  Each time the volume then writes everything
 * out, unmounts, passes fsck, mounts again and takes the write.
 * A superblock write the device refuses after its group's, on a volume
 * without a journal, stops the volume.
 *
 * Build and run it with tests/ufs-write-cg-shortage-host-test.sh.
 */

#include "volume-host-harness.inc"

extern char *getenv(const char *);
extern int system(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int close(int);

/* The sector the superblock begins at. */
#define SUPERBLOCK_SECTOR	128U

/* When the memory goes at the pin a case names. */
enum moment {
	NEVER,
	BEFORE,
	AFTER
};

/* The pins made since a write began, and the one the memory goes at. */
static unsigned pins;
static unsigned cut_at;
static enum moment cut_when;
static int armed;

/* How the volume is mounted: MOUNT_NO_JOURNAL for the case that wants no journal. */
static unsigned mount_flags;

int __real_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
int __wrap_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);

static void cut_memory(void);
static void allow_memory(void);
static void mount_volume(void);
static struct inode *make_file(void);
static struct inode *find_file(void);
static ssize_t write_byte_into(struct inode *file);
static void check_image(void);
static void one_case(unsigned k, enum moment when, unsigned total);
static void scenario_each_pin(void);
static void scenario_superblock_error(void);

/*
 * Runs the scenario its first argument names on the image its second names;
 * without one, lists them.
 */
int
main(
	int argc,
	char **argv)
{
	static const struct scenario scenarios[] = {
		{ "each-pin", scenario_each_pin },
		{ "superblock-error", scenario_superblock_error },
	};
	int status;

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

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

/* Counts the file system's pins, and takes the memory away at the one a case names. */
int
__wrap_buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	int error;

	if (armed) {
		pins++;
		if (pins == cut_at && cut_when == BEFORE)
			cut_memory();
	}

	error = __real_buf_write_pinned(disk, block, count, data, pin);

	if (armed && pins == cut_at && cut_when == AFTER)
		cut_memory();

	return error;
}

/* Drops what nothing holds or pins, and refuses every allocation from now on. */
static void
cut_memory(void)
{
	(void)buf_reclaim((size_t)1U << 30, 0);
	pmem_too = 1;
	malloc_after = 0;
}

/* Lets every allocation work again. */
static void
allow_memory(void)
{
	malloc_after = -1;
}

/* Mounts the volume as it is. */
static void
mount_volume(void)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", mount_flags, &args, &volume) == 0);
	path_release(&directory);
}

/* Makes the file the cases write, empty. */
static struct inode *
make_file(void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *made;

	component.cn_nameptr = "f";
	component.cn_namelen = 1;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &made) == 0);
	return made;
}

/* Finds it again. */
static struct inode *
find_file(void)
{
	struct componentname component;
	struct inode *found;

	component.cn_nameptr = "f";
	component.cn_namelen = 1;
	component.cn_flags = 0;
	found = NULL;
	CHECK(inode_lookup(volume->m_root, &component, &found) == 0);
	return found;
}

/* Writes one byte at the start of the file, and answers what the write did. */
static ssize_t
write_byte_into(
	struct inode *file)
{
	struct file open_file;
	static const uint8_t byte = 0x5a;

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	return open_file.f_ops->pwrite(&open_file, &byte, 1, 0);
}

/* Has fsck read the volume as it was left; it must find nothing. */
static void
check_image(void)
{
	char command[512];
	const char *fsck;
	const char *path;
	size_t done;
	size_t amount;
	int fd;

	fsck = getenv("CG_FSCK");
	path = getenv("CG_DUMP");
	CHECK(fsck != NULL && path != NULL);
	fd = open(path, 0x241, 0644);
	CHECK(fd >= 0);
	for (done = 0; done < image_bytes; done += amount) {
		amount = image_bytes - done > 65536U ? 65536U : image_bytes - done;
		CHECK(write(fd, image + done, amount) == (long)amount);
	}
	CHECK(close(fd) == 0);
	CHECK(snprintf(command, sizeof(command), "%s -n %s", fsck, path) < (int)sizeof(command));
	CHECK(system(command) == 0);
}

/* One write into the empty file with the memory gone at pin k, then everything after it. */
static void
one_case(
	unsigned k,
	enum moment when,
	unsigned total)
{
	struct inode *file;
	ssize_t answer;
	unsigned stops;

	/* An empty file, written out, with nothing but what is held in the cache. */
	mount_volume();
	file = find_file();
	CHECK(file->i_op->truncate(file, 0) == 0);
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);

	stops = stops_said;
	pins = 0;
	cut_at = k;
	cut_when = when;
	armed = 1;
	answer = write_byte_into(file);
	armed = 0;
	allow_memory();
	printf("pin %u of %u, %s: the write answered %lld, the size is %lld\n", k, total,
	    when == BEFORE ? "before" : "after", (long long)answer, (long long)file->i_size);
	CHECK(stops_said == stops);
	CHECK(answer == 1);
	CHECK(file->i_size == 1);

	/* Everything goes out, the volume comes back clean, and takes the write. */
	CHECK(mount_sync_all() == 0);
	inode_release(file);
	CHECK(unmount("/vol", 0) == 0);
	CHECK(buf_dirty_lines(volume_disk) == 0);
	check_image();
	mount_volume();
	file = find_file();
	CHECK(write_byte_into(file) == 1);
	CHECK(mount_sync_all() == 0);
	inode_release(file);
	CHECK(unmount("/vol", 0) == 0);
	CHECK(stops_said == stops);
}

/* Takes the memory away at each pin of the write in turn, before it and after it. */
static void
scenario_each_pin(void)
{
	struct inode *file;
	unsigned total;
	unsigned k;

	/* The first mount makes the batched journal. */
	mount_volume();
	file = make_file();
	CHECK(mount_sync_all() == 0);
	inode_release(file);
	CHECK(unmount("/vol", 0) == 0);

	/* Counts the pins of a write with all its memory. */
	mount_volume();
	file = find_file();
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	pins = 0;
	cut_when = NEVER;
	armed = 1;
	CHECK(write_byte_into(file) == 1);
	armed = 0;
	total = pins;
	CHECK(total != 0U);
	printf("the write pins lines %u times\n", total);
	CHECK(mount_sync_all() == 0);
	inode_release(file);
	CHECK(unmount("/vol", 0) == 0);

	/* Each pin, and one past the last. */
	for (k = 1; k <= total + 1U; k++) {
		one_case(k, BEFORE, total);
		one_case(k, AFTER, total);
	}
}

/* The superblock's write after its group's fails, and the rollback's too: the volume stops. */
static void
scenario_superblock_error(void)
{
	struct inode *file;
	ssize_t answer;

	/*
	 * Without a journal, on a disk that keeps no write of its own cache, the
	 * group and the superblock go to the disk inside write_cg().
	 */
	mount_flags = MOUNT_NO_JOURNAL;
	mount_volume();
	file = make_file();
	CHECK(mount_sync_all() == 0);
	volume_disk->d_flags &= ~DISK_WRITE_CACHED;
	bad_sectors[SUPERBLOCK_SECTOR] = 1;
	answer = write_byte_into(file);
	printf("the write answered %lld, %u stops said\n", (long long)answer, stops_said);
	CHECK(answer == -EIO);
	CHECK(stops_said == 1U);
	CHECK(kern_strcmp(stop_reason_said, "a cylinder group could not be rolled back") == 0);
	bad_sectors[SUPERBLOCK_SECTOR] = 0;
	inode_release(file);
}

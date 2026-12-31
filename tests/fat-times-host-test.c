/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the times of a file on a FAT volume (src/kern/fs/fat.c).
 *
 * The driver is compiled as it is and works on a volume in memory.  The disk,
 * the inode cache, the locks and the clock are stubs; the parts of the file
 * layer that stamp an inode's times (file_io_end(), inode_truncate() and
 * inode_setattr()) are modelled by the wrappers below.
 *
 * Each case looks at the modification time three times: with fstat while the
 * file is open, with fstat after the close, and through a second mount of the
 * same bytes, which is what the next mount of the volume shows.
 *
 * The record of a file whose close could not write it is written later.  The
 * cases of that also look at the size: another open file's newer record is not
 * replaced by the older one.  A volume that stopped taking writes still reads,
 * and gives up what it can no longer write so that it can be unmounted.  The
 * sync and every file that was open then report that loss once.  Each thing
 * such a volume can have to give up -- a record a failed close left, the record
 * of an open file, the cached sector and a chain not yet freed -- is also lost
 * on its own, and reported.  Whether an fsync or a close comes first, it is
 * told, and another mount of the volume keeps what it owes.
 *
 * A record owed by a failed close is the record of its own file only, and an
 * inode read again takes the chain of the file from it.
 *
 * tests/fat-times-host-test.sh builds and runs it on FAT16 and FAT32.
 * The last line is "fat-times-host-test: ok".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/clock.h"
#include "kern/disk.h"
#include "kern/fat.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/io-stats.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/panic.h"
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/stat.h>

/* The most inodes the cases have in memory at once. */
#define INODES_MAX 32U

/* An even second in 2025, when every case starts. */
#define START 1750000000L

/* One inode the driver made, and how many hold it. */
struct held_inode {
	struct inode *inode;
	unsigned references;
};

/* The layout of a volume the test formats. */
struct layout {
	const char *name;
	uint32_t sectors;
	uint32_t reserved;
	uint32_t fat_sectors;
	uint32_t root_entries;
	uint32_t sectors_per_cluster;
	int fat32;
};

/* The two widths tested; each has the cluster count its width needs. */
static const struct layout layouts[] = {
	{ "FAT16", 32768U, 1U, 32U, 512U, 4U, 0 },
	{ "FAT32", 70000U, 32U, 547U, 0U, 1U, 1 },
};

/* The volume's bytes and the disk that holds them. */
static uint8_t *image;
static struct disk volume;

/* The mount the cases work on. */
static struct mount *mounted;

/* The sector writes the volume has taken. */
static unsigned writes;

/*
 * One write to a chosen sector can be made to fail: the sector, which write
 * to it fails (0 when none), how many writes it has taken since, and how many
 * were failed.
 */
static uint64_t fail_sector;
static unsigned fail_at;
static unsigned sector_writes;
static unsigned injected;

/* Whether every write fails, and with which error. */
static int fail_all;
static int fail_error = EIO;

/* What the disk answers to a flush. */
static int flush_error;

/* The lines the driver has logged. */
static unsigned log_lines;

/* The writes to a sector below this one fail; 0 lets them all through. */
static uint64_t fail_below;

/* The clock. */
static time_t now;

/* The inodes in memory. */
static struct held_inode inodes[INODES_MAX];

/* What is tested now, and how many checks did not hold. */
static const char *width;
static unsigned failures;

/* Compares a time with the one it should be. */
static void
check_time(const char *what, time_t got, time_t wanted)
{
	if (got == wanted)
		return;
	printf("FAIL %s: %s is START%+lld, not START%+lld\n", width, what,
	    (long long)(got - START), (long long)(wanted - START));
	failures++;
}

/* Compares a number with the one it should be. */
static void
check_number(const char *what, uint64_t got, uint64_t wanted)
{
	if (got == wanted)
		return;
	printf("FAIL %s: %s is %llu, not %llu\n", width, what,
	    (unsigned long long)got, (unsigned long long)wanted);
	failures++;
}

/* Ends the test when a step the cases stand on fails. */
static void
must(const char *what, int error)
{
	if (error == 0)
		return;
	printf("FAIL %s: %s failed with %d\n", width, what, error);
	exit(1);
}

/* The kernel functions the driver calls. */
void clock_realtime(time_t *seconds, long *nanoseconds) { *seconds = now; *nanoseconds = 0; }
int disk_media_status(const struct disk *disk) { (void)disk; return 0; }
int disk_failure_counts(const struct disk *disk, int error) { (void)disk; return error != 0; }
int disk_failure_next(unsigned *failures, uint64_t *failed_at, uint64_t started) { (void)failed_at; (void)started; return ++*failures >= 3; }
int disk_sector_supported(const struct disk *disk) { (void)disk; return 0; }
int disk_sync_counted(struct disk *disk, struct disk_tries *tries) { (void)disk; (void)tries; return flush_error; }
uint64_t clock_ticks(void) { static uint64_t ticks; return ++ticks; }
void kern_logf(const char *format, ...) { (void)format; log_lines++; }
void io_stats_record(unsigned kind, uint64_t bytes) { (void)kind; (void)bytes; }
void *kern_malloc(size_t size) { return malloc(size); }
void kern_free(void *memory) { free(memory); }
int mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name) { (void)mutex; (void)rank; (void)name; return 0; }
void mutex_lock(struct mutex *mutex) { (void)mutex; }
void mutex_unlock(struct mutex *mutex) { (void)mutex; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq) { (void)lock; (void)irq; }
void namecache_purge_inode(struct inode *inode) { (void)inode; }
void namecache_purge_mount(struct mount *mountp) { (void)mountp; }
void namecache_remove(struct inode *directory, const struct componentname *name) { (void)directory; (void)name; }
int file_access_writable(int flags) { return (flags & O_ACCMODE) != O_RDONLY; }
void inode_set_number(struct inode *inode, ino_t number) { inode->i_ino = number; }

/* Moves sectors between the driver and the volume in memory. */
int
disk_sector_transfer(struct disk *disk, uint64_t sector, uint32_t count,
    void *data, int write, int direct, const struct io_context *context)
{
	(void)direct;
	(void)context;
	if (sector >= disk->d_block_count || count > disk->d_block_count - sector)
		return EIO;
	if (write) {
		writes++;
		if (fail_all)
			return fail_error;
		if (sector < fail_below)
			return EIO;
		if (fail_at != 0 && sector <= fail_sector && fail_sector < sector + count) {
			sector_writes++;
			if (sector_writes == fail_at) {
				injected++;
				return EIO;
			}
		}
		memcpy(image + sector * 512U, data, (size_t)count * 512U);
	} else {
		memcpy(data, image + sector * 512U, (size_t)count * 512U);
	}
	return 0;
}

int
disk_read(struct disk *disk, uint64_t block, uint32_t count, void *data)
{
	return disk_sector_transfer(disk, block, count, data, 0, 0, NULL);
}

int
disk_write_filesystem_context(struct disk *disk, uint64_t block, uint32_t count,
    const void *data, const struct io_context *context)
{
	return disk_sector_transfer(disk, block, count, (void *)data, 1, 0, context);
}

int
disk_resolve_range(struct disk *disk, uint64_t block, uint32_t count,
    struct disk **leaf_out, uint64_t *mapped_out)
{
	(void)count;
	*leaf_out = disk;
	*mapped_out = block;
	return 0;
}

/* Finds the entry of an inode in memory, or a free one for NULL. */
static struct held_inode *
held(struct inode *inode)
{
	unsigned i;

	for (i = 0; i < INODES_MAX; i++) {
		if (inodes[i].inode == inode)
			return &inodes[i];
	}
	printf("FAIL %s: no room for an inode\n", width);
	exit(1);
}

int
inode_alloc(struct mount *mount, struct inode **result)
{
	struct held_inode *entry;
	int error;

	entry = held(NULL);
	error = fat_filesystem_type.alloc_inode(mount, result);
	if (error != 0)
		return error;
	(*result)->i_mount = mount;
	entry->inode = *result;
	entry->references = 1;
	return 0;
}

int
inode_get(struct mount *mount, ino_t number, struct inode **result)
{
	unsigned i;

	for (i = 0; i < INODES_MAX; i++) {
		if (inodes[i].inode == NULL || inodes[i].inode->i_mount != mount ||
		    inodes[i].inode->i_ino != number ||
		    (inodes[i].inode->i_flags & INODE_DEAD) != 0)
			continue;
		inodes[i].references++;
		*result = inodes[i].inode;
		return 0;
	}
	return ENOENT;
}

/* An inode nobody holds stays in memory, as in the kernel's cache. */
void inode_ref(struct inode *inode) { held(inode)->references++; }
void inode_release(struct inode *inode) { held(inode)->references--; }

/* Stamps an inode's times, as the kernel's function does. */
void
inode_touch(struct inode *inode, unsigned mask)
{
	if ((mask & INODE_ATTR_ATIME) != 0)
		inode->i_atime.tv_sec = now;
	if ((mask & INODE_ATTR_MTIME) != 0)
		inode->i_mtime.tv_sec = now;
	if ((mask & INODE_ATTR_CTIME) != 0)
		inode->i_ctime.tv_sec = now;
}

int
inode_creation_prepare(struct inode *parent, struct inode *child,
    const struct inode_creation_request *request)
{
	(void)parent;
	child->i_mode = S_IFREG | (request->mode & 07777U);
	if (request->type == INODE_DIR)
		child->i_mode = S_IFDIR | (request->mode & 07777U);
	inode_touch(child, INODE_ATTR_ATIME | INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	return 0;
}

void
kern_fatal(const char *file, int line, const char *message)
{
	printf("FAIL %s: fatal %s:%d: %s\n", width, file, line, message);
	exit(1);
}

/* Writes a little-endian number of the given width. */
static void
put(uint8_t *bytes, uint32_t value, unsigned length)
{
	while (length-- != 0) {
		*bytes++ = (uint8_t)value;
		value >>= 8;
	}
}

/* Makes an empty volume of a width. */
static void
format(const struct layout *layout)
{
	uint8_t *fat;
	unsigned copy;

	free(image);
	image = calloc(layout->sectors, 512U);
	if (image == NULL)
		must("the volume's memory", ENOMEM);
	memset(&volume, 0, sizeof(volume));
	volume.d_block_size = 512U;
	volume.d_block_count = layout->sectors;

	/* The boot sector says how the volume is laid out. */
	put(image, 0x9058ebU, 3);
	memcpy(image + 3, "ZEDBSD  ", 8);
	put(image + 11, 512U, 2);
	image[13] = (uint8_t)layout->sectors_per_cluster;
	put(image + 14, layout->reserved, 2);
	image[16] = 2;
	put(image + 17, layout->root_entries, 2);
	image[21] = 0xf8;
	if (layout->fat32) {
		put(image + 32, layout->sectors, 4);
		put(image + 36, layout->fat_sectors, 4);
		put(image + 44, 2U, 4);
		put(image + 48, 1U, 2);
		put(image + 50, 6U, 2);
		memcpy(image + 82, "FAT32   ", 8);

		/* The free count is not known. */
		put(image + 512, 0x41615252U, 4);
		put(image + 512 + 484, 0x61417272U, 4);
		put(image + 512 + 488, 0xffffffffU, 4);
		put(image + 512 + 492, 0xffffffffU, 4);
		put(image + 512 + 508, 0xaa550000U, 4);
	} else {
		put(image + 19, layout->sectors, 2);
		put(image + 22, layout->fat_sectors, 2);
		memcpy(image + 54, "FAT16   ", 8);
	}
	put(image + 510, 0xaa55U, 2);

	/* The table's first entries are reserved; FAT32's root is cluster 2. */
	for (copy = 0; copy < 2; copy++) {
		fat = image + (layout->reserved + copy * layout->fat_sectors) * 512U;
		if (layout->fat32) {
			put(fat, 0x0ffffff8U, 4);
			put(fat + 4, 0x0fffffffU, 4);
			put(fat + 8, 0x0fffffffU, 4);
		} else {
			put(fat, 0xfffffff8U, 4);
		}
	}
}

/* Mounts the volume once more with the given mount flags. */
static struct mount *
mount_volume_flags(uint32_t flags)
{
	struct mount *mount;

	mount = calloc(1, sizeof(*mount));
	if (mount == NULL)
		must("a mount's memory", ENOMEM);
	mount->m_disk = &volume;
	mount->m_type = &fat_filesystem_type;
	mount->m_flags = flags;
	must("mount", fat_filesystem_type.mount(mount));
	return mount;
}

/* Mounts the volume once more, for writing. */
static struct mount *
mount_volume(void)
{
	return mount_volume_flags(0);
}

/* The first sector of the root directory, on both widths. */
static uint64_t
root_sector(const struct layout *layout)
{
	return layout->reserved + 2U * layout->fat_sectors;
}

/* Makes one write to a sector fail: the given one from now on. */
static void
fail_write(uint64_t sector, unsigned which)
{
	fail_sector = sector;
	fail_at = which;
	sector_writes = 0;
	injected = 0;
}

/* Takes a mount down with every inode of it. */
static void
unmount_volume(struct mount *mount)
{
	unsigned i;

	for (i = 0; i < INODES_MAX; i++) {
		if (inodes[i].inode == NULL || inodes[i].inode->i_mount != mount)
			continue;
		fat_filesystem_type.free_inode(inodes[i].inode);
		inodes[i].inode = NULL;
	}
	fat_filesystem_type.unmount(mount);
	free(mount);
}

/* Makes a name the driver's operations take. */
static struct componentname
component(const char *name)
{
	struct componentname result;

	memset(&result, 0, sizeof(result));
	result.cn_nameptr = name;
	result.cn_namelen = strlen(name);
	result.cn_flags = COMPONENT_LAST;
	return result;
}

/* Finds a file in the root of a mount. */
static struct inode *
find(struct mount *mount, const char *name)
{
	struct componentname wanted;
	struct inode *inode;

	wanted = component(name);
	inode = NULL;
	must("lookup", mount->m_root->i_op->lookup(mount->m_root, &wanted, &inode));
	return inode;
}

/* Opens an inode, taking over the caller's hold on it. */
static struct file *
open_inode(struct inode *inode, int flags)
{
	struct file *file;

	file = calloc(1, sizeof(*file));
	if (file == NULL)
		must("a file's memory", ENOMEM);
	file->f_inode = inode;
	file->f_ops = inode->i_fop;
	file->f_flags.value = flags;
	must("open", file->f_ops->open(file));
	return file;
}

/* Opens a file of the root, making it first when asked. */
static struct file *
open_file(const char *name, int make)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *inode;

	if (make) {
		memset(&request, 0, sizeof(request));
		request.origin = INODE_CREATION_USER;
		request.type = INODE_REG;
		request.mode = 0755;
		wanted = component(name);
		must("create", mounted->m_root->i_op->create(mounted->m_root, &wanted, &request, &inode));
	} else {
		inode = find(mounted, name);
	}

	return open_inode(inode, O_RDWR);
}

/* Closes a file. */
static void
close_file(struct file *file)
{
	must("close", file->f_ops->close(file));
	inode_release(file->f_inode);
	free(file);
}

/* Writes bytes; a write stamps the file, a write-back of the cache does not. */
static void
write_file(struct file *file, size_t length, off_t offset, int stamp)
{
	static uint8_t bytes[4096];
	struct io_context context;
	ssize_t count;

	memset(&context, 0, sizeof(context));
	count = file->f_ops->pwrite_internal(file, bytes, length, offset, 0, NULL, &context);
	if (count != (ssize_t)length)
		must("write", EIO);
	if (stamp)
		inode_touch(file->f_inode, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
}

/* Sets the length of a file, as ftruncate does. */
static void
truncate_file(struct file *file, off_t size)
{
	must("truncate", file->f_inode->i_op->truncate(file->f_inode, size));
	file->f_inode->i_size = size;
	inode_touch(file->f_inode, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
}

/* Sets the access and modification times of a file, as futimens does. */
static void
set_times(struct file *file, time_t when)
{
	struct stat status;

	memset(&status, 0, sizeof(status));
	status.st_atim.tv_sec = when;
	status.st_mtim.tv_sec = when;
	must("setattr", file->f_inode->i_op->setattr(file->f_inode, &status, INODE_ATTR_ATIME | INODE_ATTR_MTIME));
	file->f_inode->i_atime.tv_sec = when;
	file->f_inode->i_mtime.tv_sec = when;
	inode_touch(file->f_inode, INODE_ATTR_CTIME);
}

/* Renames a file inside the root. */
static void
rename_file(const char *old_name, const char *new_name)
{
	struct componentname from;
	struct componentname to;
	struct inode *source;
	struct inode *root;

	from = component(old_name);
	to = component(new_name);
	root = mounted->m_root;
	source = find(mounted, old_name);
	must("rename", root->i_op->rename(root, &from, root, &to, 0));
	inode_touch(source, INODE_ATTR_CTIME);
	inode_release(source);
}

/* Reports what fstat says of an inode. */
static struct stat
status_of(struct inode *inode)
{
	struct stat status;

	must("getattr", inode->i_op->getattr(inode, &status));
	return status;
}

/* Reports what the next mount of the volume will say of a file. */
static struct stat
stored(const char *name)
{
	struct mount *second;
	struct stat status;

	second = mount_volume();
	status = status_of(find(second, name));
	unmount_volume(second);
	return status;
}

/* Reports what a stat of a file says on the mount in use. */
static struct stat
shown(const char *name)
{
	struct inode *inode;
	struct stat status;

	inode = find(mounted, name);
	status = status_of(inode);
	inode_release(inode);
	return status;
}

/* Makes a file of 1000 bytes at START and mounts the volume afresh. */
static void
prepare(const struct layout *layout, const char *name)
{
	struct file *file;

	if (mounted == NULL) {
		format(layout);
		mounted = mount_volume();
	}
	now = START;
	file = open_file(name, 1);
	write_file(file, 1000, 0, 1);
	close_file(file);
	must("sync", fat_filesystem_type.sync(mounted));
	unmount_volume(mounted);
	mounted = mount_volume();
}

/* A write that makes the file longer. */
static void
test_append(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "append.txt");
	file = open_file("append.txt", 0);
	check_time("append: before", status_of(file->f_inode).st_mtime, START);
	now = START + 100;
	write_file(file, 1000, 1000, 1);
	check_time("append: fstat", status_of(file->f_inode).st_mtime, START + 100);
	close_file(file);
	check_time("append: closed", shown("append.txt").st_mtime, START + 100);
	check_time("append: stored", stored("append.txt").st_mtime, START + 100);
	check_time("append: stored ctime", stored("append.txt").st_ctime, START + 100);
}

/* A write inside the file, which changes neither its length nor its chain. */
static void
test_overwrite(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "over.txt");
	file = open_file("over.txt", 0);
	now = START + 100;
	write_file(file, 500, 0, 1);
	check_time("overwrite: fstat", status_of(file->f_inode).st_mtime, START + 100);

	/* A sync stores the time of a file that is still open. */
	must("sync", fat_filesystem_type.sync(mounted));
	check_time("overwrite: synced", stored("over.txt").st_mtime, START + 100);

	/* So does an fsync of the file, and so does its close. */
	now = START + 200;
	write_file(file, 500, 0, 1);
	must("fsync", file->f_ops->fsync(file));
	check_time("overwrite: fsynced", stored("over.txt").st_mtime, START + 200);
	now = START + 300;
	write_file(file, 500, 0, 1);
	close_file(file);
	check_time("overwrite: closed", shown("over.txt").st_mtime, START + 300);
	check_time("overwrite: stored", stored("over.txt").st_mtime, START + 300);
}

/* The time stored is the write's, not that of the close that stores it. */
static void
test_late_close(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "late.txt");
	file = open_file("late.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 1);
	now = START + 900;
	close_file(file);
	check_time("late close: closed", shown("late.txt").st_mtime, START + 100);
	check_time("late close: stored", stored("late.txt").st_mtime, START + 100);
}

/* Times set after a write stay, as a copy that keeps the times needs. */
static void
test_times_set_before_close(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "other.txt");
	now = START + 100;
	file = open_file("kept.txt", 1);
	write_file(file, 1000, 0, 1);
	set_times(file, START - 86400);
	check_time("set times: fstat", status_of(file->f_inode).st_mtime, START - 86400);
	close_file(file);
	check_time("set times: closed", shown("kept.txt").st_mtime, START - 86400);
	check_time("set times: stored", stored("kept.txt").st_mtime, START - 86400);
}

/* A write-back of the cache after the times were set does not change them. */
static void
test_write_back_keeps_times(const struct layout *layout)
{
	struct file *file;
	struct file *cache;

	prepare(layout, "cache.txt");
	file = open_file("cache.txt", 0);
	cache = open_file("cache.txt", 0);
	now = START + 100;
	set_times(file, START - 86400);
	close_file(file);
	now = START + 200;
	write_file(cache, 500, 0, 0);
	must("sync", fat_filesystem_type.sync(mounted));
	close_file(cache);
	check_time("write-back: shown", shown("cache.txt").st_mtime, START - 86400);
	check_time("write-back: stored", stored("cache.txt").st_mtime, START - 86400);
}

/* A sync that runs before a write has stamped its file does not lose the time. */
static void
test_sync_before_stamp(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "race.txt");
	file = open_file("race.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 0);
	must("sync", fat_filesystem_type.sync(mounted));
	inode_touch(file->f_inode, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	now = START + 200;
	close_file(file);
	check_time("sync before stamp: stored", stored("race.txt").st_mtime, START + 100);
}

/* A file that is opened for writing and not written keeps its time. */
static void
test_open_only(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "idle.txt");
	file = open_file("idle.txt", 0);
	now = START + 100;
	close_file(file);
	check_time("open only: stored", stored("idle.txt").st_mtime, START);
}

/* A truncate marks the time, to another length or to the same one. */
static void
test_truncate(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "cut.txt");
	file = open_file("cut.txt", 0);
	now = START + 100;
	truncate_file(file, 600);
	check_time("truncate: stored", stored("cut.txt").st_mtime, START + 100);
	now = START + 200;
	truncate_file(file, 600);
	check_time("truncate, same length: fstat", status_of(file->f_inode).st_mtime, START + 200);

	/* The truncate itself stores it, not only the later close. */
	check_time("truncate, same length: stored before close", stored("cut.txt").st_mtime, START + 200);
	close_file(file);
	check_time("truncate, same length: stored", stored("cut.txt").st_mtime, START + 200);
}

/* A rename moves the file's times with it. */
static void
test_rename(const struct layout *layout)
{
	prepare(layout, "old.txt");
	now = START + 100;
	rename_file("old.txt", "new.txt");
	check_time("rename: shown", shown("new.txt").st_mtime, START);
	check_time("rename: stored", stored("new.txt").st_mtime, START);
}

/* A rename over a file leaves the times of the file that was moved. */
static void
test_rename_over(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "doc.txt");
	now = START + 100;
	file = open_file("doc.tmp", 1);
	write_file(file, 1000, 0, 1);
	close_file(file);
	now = START + 200;
	rename_file("doc.tmp", "doc.txt");
	check_time("rename over: shown", shown("doc.txt").st_mtime, START + 100);
	check_time("rename over: stored", stored("doc.txt").st_mtime, START + 100);
}

/* A file renamed while it is open and written keeps the time of the write. */
static void
test_rename_open(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "open.txt");
	file = open_file("open.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 1);
	now = START + 200;
	rename_file("open.txt", "moved.txt");
	close_file(file);
	check_time("rename open: shown", shown("moved.txt").st_mtime, START + 100);
	check_time("rename open: stored", stored("moved.txt").st_mtime, START + 100);
}

/* What fstat says is what the volume can store: two seconds and a day. */
static void
test_resolution(const struct layout *layout)
{
	struct file *file;
	time_t day;

	prepare(layout, "odd.txt");
	day = (START + 101) - (START + 101) % 86400;
	file = open_file("odd.txt", 0);
	now = START + 101;
	write_file(file, 500, 0, 1);
	set_times(file, START + 101);
	check_time("resolution: fstat", status_of(file->f_inode).st_mtime, START + 100);
	check_time("resolution: fstat atime", status_of(file->f_inode).st_atime, day);
	check_time("resolution: fstat ctime", status_of(file->f_inode).st_ctime, START + 100);
	close_file(file);
	check_time("resolution: stored", stored("odd.txt").st_mtime, START + 100);
	check_time("resolution: stored atime", stored("odd.txt").st_atime, day);
}

/* A file that is opened and only read is not written to the volume. */
static void
test_untouched(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "still.txt");
	file = open_file("still.txt", 0);
	now = START + 100;
	inode_touch(file->f_inode, INODE_ATTR_ATIME);
	writes = 0;
	must("sync", fat_filesystem_type.sync(mounted));
	must("fsync", file->f_ops->fsync(file));
	close_file(file);
	check_number("untouched: writes", writes, 0);
}

/* A time already written is not written again. */
static void
test_second_flush(const struct layout *layout)
{
	struct file *file;
	unsigned before;

	prepare(layout, "once.txt");
	file = open_file("once.txt", 0);
	now = START + 100;
	write_file(file, 500, 0, 1);
	must("fsync", file->f_ops->fsync(file));
	before = writes;
	must("fsync", file->f_ops->fsync(file));
	must("sync", fat_filesystem_type.sync(mounted));
	check_number("second flush: writes", writes, before);
	close_file(file);
}

/*
 * A close that cannot write the record is retried later, with the times the
 * file had and not those of the retry.
 */
static void
test_failed_close(const struct layout *layout)
{
	struct file *file;
	struct stat status;
	int error;

	prepare(layout, "retry.txt");
	file = open_file("retry.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 1);
	set_times(file, START - 86400);
	fail_write(root_sector(layout), 1);
	error = file->f_ops->close(file);
	inode_release(file->f_inode);
	free(file);
	check_number("failed close: close", (uint64_t)error, EIO);
	check_number("failed close: injected", injected, 1);
	fail_write(0, 0);

	now = START + 500;
	must("sync", fat_filesystem_type.sync(mounted));
	status = stored("retry.txt");
	check_time("failed close: stored", status.st_mtime, START - 86400);
	check_number("failed close: stored size", (uint64_t)status.st_size, 2000);
}

/*
 * A rename over a file that fails after the target has taken the moved file's
 * payload gives the target its own times back.
 */
static void
test_failed_rename(const struct layout *layout)
{
	struct componentname from;
	struct componentname to;
	struct inode *source;
	struct inode *root;
	struct file *file;
	struct stat status;
	int error;

	prepare(layout, "doc.txt");
	now = START + 100;
	file = open_file("doc.tmp", 1);
	write_file(file, 500, 0, 1);
	close_file(file);
	now = START + 200;
	must("sync", fat_filesystem_type.sync(mounted));

	from = component("doc.tmp");
	to = component("doc.txt");
	root = mounted->m_root;
	source = find(mounted, "doc.tmp");

	/* The replacement is the first write of the sector, the removal the second. */
	fail_write(root_sector(layout), 2);
	error = root->i_op->rename(root, &from, root, &to, 0);
	inode_release(source);
	check_number("failed rename: rename", (uint64_t)error, EIO);
	check_number("failed rename: injected", injected, 1);

	/*
	 * The removal that failed puts its own sector back (the third write),
	 * and the rename then gives the old name its file back (the fourth) and
	 * the target its payload (the fifth).
	 */
	check_number("failed rename: sector writes", sector_writes, 5);
	fail_write(0, 0);

	status = stored("doc.txt");
	check_time("failed rename: stored", status.st_mtime, START);
	check_number("failed rename: stored size", (uint64_t)status.st_size, 1000);
	check_time("failed rename: source kept", stored("doc.tmp").st_mtime, START + 100);
}

/*
 * A write-back that runs between the driver's setting of the times and the
 * generic layer's does not put the old times back.
 */
static void
test_setattr_then_sync(const struct layout *layout)
{
	struct file *file;
	struct stat status;

	prepare(layout, "set.txt");
	file = open_file("set.txt", 0);
	now = START + 100;
	memset(&status, 0, sizeof(status));
	status.st_atim.tv_sec = START - 86400;
	status.st_mtim.tv_sec = START - 86400;
	must("setattr", file->f_inode->i_op->setattr(file->f_inode, &status, INODE_ATTR_ATIME | INODE_ATTR_MTIME));
	must("sync", fat_filesystem_type.sync(mounted));
	check_time("setattr then sync: stored", stored("set.txt").st_mtime, START - 86400);
	close_file(file);
}

/* A read-only mount writes nothing, whatever an inode's time says. */
static void
test_read_only_mount(const struct layout *layout)
{
	struct inode *inode;
	struct file *file;

	prepare(layout, "ro.txt");
	unmount_volume(mounted);
	mounted = mount_volume_flags(MOUNT_READ_ONLY);
	inode = find(mounted, "ro.txt");
	file = open_inode(inode, O_RDONLY);
	inode->i_mtime.tv_sec = START + 100;
	writes = 0;
	check_number("read-only: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("read-only: fsync", (uint64_t)file->f_ops->fsync(file), 0);
	check_number("read-only: writes", writes, 0);
	close_file(file);
}

/* A clock FAT cannot express leaves the record's times alone. */
static void
test_clock_out_of_range(const struct layout *layout)
{
	/* 1970, and the first second of 2108. */
	static const time_t times[] = { 100, 4354819200LL };
	struct file *file;
	size_t i;

	prepare(layout, "far.txt");
	for (i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
		file = open_file("far.txt", 0);
		now = times[i];
		write_file(file, 500, 0, 1);
		must("sync", fat_filesystem_type.sync(mounted));
		close_file(file);
		check_time("clock out of range: stored", stored("far.txt").st_mtime, START);
	}
}

/*
 * A directory's times are reported as they are and are not written to the
 * volume; a rename keeps the ones it has.
 */
static void
test_directory(const struct layout *layout)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *directory;
	struct inode *root;

	prepare(layout, "plain.txt");
	root = mounted->m_root;
	root->i_mtime.tv_sec = START + 101;
	check_time("directory: fstat root", status_of(root).st_mtime, START + 101);

	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_DIR;
	request.mode = 0755;
	wanted = component("dir");
	now = START;
	must("mkdir", root->i_op->mkdir(root, &wanted, &request, &directory));
	inode_release(directory);
	must("sync", fat_filesystem_type.sync(mounted));
	now = START + 100;
	rename_file("dir", "dir2");
	check_time("directory: stored after rename", stored("dir2").st_mtime, START);
}

/* Closes a file whose record cannot be written, and reports the error. */
static int
close_failing(const struct layout *layout, struct file *file)
{
	int error;

	fail_write(root_sector(layout), 1);
	error = file->f_ops->close(file);
	check_number("failing close: injected", injected, 1);
	fail_write(0, 0);
	inode_release(file->f_inode);
	free(file);
	return error;
}

/* A record written after a failed close is not replaced by the older one. */
static void
test_failed_close_then_write(const struct layout *layout)
{
	struct file *first;
	struct file *second;

	prepare(layout, "newer.txt");
	first = open_file("newer.txt", 0);
	second = open_file("newer.txt", 0);
	now = START + 100;
	write_file(first, 1000, 1000, 1);
	check_number("failed close, write: close", (uint64_t)close_failing(layout, first), EIO);
	now = START + 200;
	write_file(second, 1000, 2000, 1);
	close_file(second);
	check_number("failed close, write: closed size", (uint64_t)stored("newer.txt").st_size, 3000);
	must("sync", fat_filesystem_type.sync(mounted));
	check_number("failed close, write: stored size", (uint64_t)stored("newer.txt").st_size, 3000);
	check_time("failed close, write: stored", stored("newer.txt").st_mtime, START + 200);
}

/* Of two closes that failed, the later one's record is the one written. */
static void
test_two_failed_closes(const struct layout *layout)
{
	struct file *files[2];
	unsigned first;

	/* The older record is in the earlier slot, then in the later one. */
	for (first = 0; first < 2; first++) {
		prepare(layout, first == 0 ? "two0.txt" : "two1.txt");
		files[0] = open_file(first == 0 ? "two0.txt" : "two1.txt", 0);
		files[1] = open_file(first == 0 ? "two0.txt" : "two1.txt", 0);
		now = START + 100;
		write_file(files[first], 1000, 1000, 1);
		check_number("two failed closes: first", (uint64_t)close_failing(layout, files[first]), EIO);
		now = START + 200;
		write_file(files[1 - first], 1000, 2000, 1);
		check_number("two failed closes: second", (uint64_t)close_failing(layout, files[1 - first]), EIO);
		must("sync", fat_filesystem_type.sync(mounted));
		check_number("two failed closes: stored size", (uint64_t)stored(first == 0 ? "two0.txt" : "two1.txt").st_size, 3000);
		check_time("two failed closes: stored", stored(first == 0 ? "two0.txt" : "two1.txt").st_mtime, START + 200);
	}
}

/*
 * Makes a close of far.txt fail before its record has reached the sector
 * cache: the record of near.txt, in another sector, waits there and cannot be
 * written.  The files between the two fill the first sector of the root.  A
 * write of far.txt that does not stamp it is one of the page cache's.
 */
static struct inode *
fail_far_close(const struct layout *layout, struct file **second, int stamp)
{
	struct inode *inode;
	struct file *near;
	struct file *far;
	char name[16];
	unsigned i;

	prepare(layout, "near.txt");
	for (i = 0; i < 16; i++) {
		(void)snprintf(name, sizeof(name), "fill%u.txt", i);
		close_file(open_file(name, 1));
	}
	close_file(open_file("far.txt", 1));
	far = open_file("far.txt", 0);
	write_file(far, 1000, 0, 1);
	must("fsync", far->f_ops->fsync(far));
	*second = open_file("far.txt", 0);
	near = open_file("near.txt", 0);
	now = START + 100;
	write_file(near, 1000, 1000, 1);
	write_file(far, 1000, 1000, stamp);
	inode = far->f_inode;
	check_number("far close: near", (uint64_t)close_failing(layout, near), EIO);
	check_number("far close: far", (uint64_t)close_failing(layout, far), EIO);
	check_number("far close: not stored", (uint64_t)stored("far.txt").st_size, 1000);
	return inode;
}

/* An fsync through another open file stores what a failed close still owes. */
static void
test_failed_close_then_fsync(const struct layout *layout)
{
	struct file *second;

	(void)fail_far_close(layout, &second, 0);
	must("fsync", second->f_ops->fsync(second));
	check_number("failed close, fsync: stored size", (uint64_t)stored("far.txt").st_size, 2000);
	check_time("failed close, fsync: stored", stored("far.txt").st_mtime, START);
	close_file(second);
}

/* A file read into memory again shows what its failed close still owes. */
static void
test_failed_close_then_evict(const struct layout *layout)
{
	struct file *second;
	struct file *file;
	struct inode *inode;

	inode = fail_far_close(layout, &second, 1);
	second->f_flags.value = O_RDONLY;
	close_file(second);

	/* Nobody holds the inode, so the cache may give its memory to another. */
	check_number("failed close, evict: holders", held(inode)->references, 0);
	held(inode)->inode = NULL;
	fat_filesystem_type.free_inode(inode);
	check_number("failed close, evict: shown size", (uint64_t)shown("far.txt").st_size, 2000);
	check_time("failed close, evict: shown", shown("far.txt").st_mtime, START + 100);

	/* A write through the new inode adds to the file, and is what is stored. */
	file = open_file("far.txt", 0);
	now = START + 200;
	write_file(file, 1000, 2000, 1);
	close_file(file);
	must("sync", fat_filesystem_type.sync(mounted));
	check_number("failed close, evict: stored size", (uint64_t)stored("far.txt").st_size, 3000);
	check_time("failed close, evict: stored", stored("far.txt").st_mtime, START + 200);
}

/*
 * Stops all writing of a volume, by a truncate of stop.txt that can neither be
 * written nor be put back, while loss.txt is open and has a record that is not
 * written.  The two files that are handed back have loss.txt open for writing.
 */
static void
stop_volume(const struct layout *layout, struct file *files[2])
{
	struct inode *inode;
	int error;

	prepare(layout, "stop.txt");
	close_file(open_file("loss.txt", 1));
	files[0] = open_file("loss.txt", 0);
	files[1] = open_file("loss.txt", 0);
	now = START + 100;
	write_file(files[0], 1000, 0, 1);
	inode = find(mounted, "stop.txt");
	fail_all = 1;
	error = inode->i_op->truncate(inode, 0);
	fail_all = 0;
	inode_release(inode);
	check_number("stopping: truncate", (uint64_t)error, EIO);
}

/* Closes a file and reports the error of the close. */
static uint64_t
close_reporting(struct file *file)
{
	int error;

	error = file->f_ops->close(file);
	inode_release(file->f_inode);
	free(file);
	return (uint64_t)error;
}

/*
 * A stopped volume can still be read.  The fsync of every file that was open
 * reports what was lost, once, and every fsync after that answers EROFS, as
 * nothing more can be made durable; then the sync reports the loss, once.
 */
static void
test_stopped_volume(const struct layout *layout)
{
	static uint8_t bytes[1000];
	struct io_context context;
	struct file *files[2];
	struct file *later;

	stop_volume(layout, files);
	later = open_file("stop.txt", 0);
	check_number("stopped volume: read", (uint64_t)later->f_ops->pread(later, bytes, sizeof(bytes), 0), sizeof(bytes));

	/* The file that owed the record, and the one that did not. */
	check_number("stopped volume: fsync", (uint64_t)files[0]->f_ops->fsync(files[0]), EIO);
	check_number("stopped volume: second fsync", (uint64_t)files[0]->f_ops->fsync(files[0]), EROFS);
	check_number("stopped volume: other fsync", (uint64_t)files[1]->f_ops->fsync(files[1]), EIO);
	check_number("stopped volume: other second fsync", (uint64_t)files[1]->f_ops->fsync(files[1]), EROFS);

	/* A file opened after the volume stopped has lost nothing, and has nothing made durable. */
	check_number("stopped volume: later fsync", (uint64_t)later->f_ops->fsync(later), EROFS);

	/* What was reported is not reported again by the closes. */
	check_number("stopped volume: close", close_reporting(files[0]), 0);
	check_number("stopped volume: other close", close_reporting(files[1]), 0);

	/* Nothing is written any more. */
	memset(&context, 0, sizeof(context));
	writes = 0;
	check_number("stopped volume: write", (uint64_t)-later->f_ops->pwrite_internal(later, bytes, sizeof(bytes), 0, 0, NULL, &context), EROFS);
	check_number("stopped volume: later close", close_reporting(later), 0);
	check_number("stopped volume: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number("stopped volume: second sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("stopped volume: writes", writes, 0);
	check_number("stopped volume: stored size", (uint64_t)stored("stop.txt").st_size, 1000);
	check_number("stopped volume: lost size", (uint64_t)stored("loss.txt").st_size, 0);
}

/* The sync that reports the loss leaves it to be reported by the open files. */
static void
test_stopped_volume_sync(const struct layout *layout)
{
	struct file *files[2];
	struct file *later;

	stop_volume(layout, files);
	check_number("stopped, sync: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number("stopped, sync: second sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);

	/* A file opened after the loss, for writing, does not hear of it. */
	later = open_file("loss.txt", 0);
	check_number("stopped, sync: later close", close_reporting(later), 0);

	/* A close is told as an fsync is; a file open only for reading is not. */
	check_number("stopped, sync: close", close_reporting(files[0]), EIO);
	files[1]->f_flags.value = O_RDONLY;
	check_number("stopped, sync: reader's close", close_reporting(files[1]), 0);
	check_number("stopped, sync: third sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
}

/* The record a failed close still owes is lost with the volume too. */
static void
test_stopped_volume_pending(const struct layout *layout)
{
	static uint8_t bytes[3000];
	struct io_context context;
	struct file *second;
	struct file *grower;
	ssize_t count;

	(void)fail_far_close(layout, &second, 1);
	grower = open_file("near.txt", 0);

	/* A look at another sector lets go of the one that waited in the cache. */
	(void)shown("far.txt");

	/*
	 * A write that needs a cluster can neither get it nor be put back: the
	 * writes of the table fail, the file's own sectors do not.
	 */
	memset(&context, 0, sizeof(context));
	fail_below = root_sector(layout);
	count = grower->f_ops->pwrite_internal(grower, bytes, sizeof(bytes), 2000, 0, NULL, &context);
	fail_below = 0;
	check_number("stopped, pending: write", (uint64_t)-count, EIO);
	count = grower->f_ops->pwrite_internal(grower, bytes, sizeof(bytes), 2000, 0, NULL, &context);
	check_number("stopped, pending: write after it", (uint64_t)-count, EROFS);

	check_number("stopped, pending: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number("stopped, pending: second sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("stopped, pending: fsync", (uint64_t)second->f_ops->fsync(second), EIO);
	check_number("stopped, pending: close", close_reporting(second), 0);
	check_number("stopped, pending: grower's close", close_reporting(grower), EIO);
	check_number("stopped, pending: stored size", (uint64_t)stored("far.txt").st_size, 1000);
}

/*
 * Stops all writing of a volume with nothing left to give up: the writes of the
 * table fail, both the change a new directory needs and its undoing.
 */
static void
stop_clean(const struct layout *layout)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *inode;
	int error;

	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_DIR;
	request.mode = 0755;
	wanted = component("stopdir");
	inode = NULL;

	/* The tables lie below the root directory, which stays writable. */
	fail_below = root_sector(layout);
	error = mounted->m_root->i_op->mkdir(mounted->m_root, &wanted, &request, &inode);
	fail_below = 0;
	check_number("stopping: mkdir", (uint64_t)error, EIO);
}

/* The first sync of a volume that lost something says so; the next does not. */
static void
check_reported_once(const char *what)
{
	check_number(what, (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number(what, (uint64_t)fat_filesystem_type.sync(mounted), 0);
}

/* A stopped volume that owes only the record a failed close left loses it. */
static void
test_only_pending(const struct layout *layout)
{
	struct file *second;
	struct inode *filler;

	(void)fail_far_close(layout, &second, 1);

	/* A look at other sectors lets go of the one that waited in the cache. */
	(void)shown("near.txt");
	(void)shown("far.txt");
	filler = find(mounted, "fill15.txt");
	inode_release(filler);

	stop_clean(layout);
	check_reported_once("only pending: sync");
	check_number("only pending: close", close_reporting(second), EIO);
}

/* So does one that owes only the record of an open file. */
static void
test_only_record(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "rec.txt");
	file = open_file("rec.txt", 0);
	write_file(file, 1000, 1000, 1);

	stop_clean(layout);
	check_reported_once("only record: sync");
	check_number("only record: close", close_reporting(file), EIO);
}

/* So does one that owes only the cached sector. */
static void
test_only_sector(const struct layout *layout)
{
	struct inode *inode;
	int error;

	prepare(layout, "sec.txt");
	inode = find(mounted, "sec.txt");

	/* The truncate can neither be written nor be put back. */
	fail_all = 1;
	error = inode->i_op->truncate(inode, 0);
	fail_all = 0;
	check_number("only sector: truncate", (uint64_t)error, EIO);
	inode_release(inode);

	check_reported_once("only sector: sync");
}

/* So does one that owes only the chain of an unlinked file. */
static void
test_only_orphan(const struct layout *layout)
{
	struct componentname wanted;
	struct inode *inode;

	prepare(layout, "orp.txt");
	inode = find(mounted, "orp.txt");
	wanted = component("orp.txt");
	must("unlink", mounted->m_root->i_op->unlink(mounted->m_root, &wanted));
	must("sync", fat_filesystem_type.sync(mounted));

	/* Freeing the chain fails, and so does taking the change back. */
	fail_all = 1;
	inode->i_op->reclaim(inode);
	fail_all = 0;

	check_reported_once("only orphan: sync");
}

/* Syncs the root directory by its descriptor and reports the error. */
static uint64_t
sync_directory(void)
{
	struct file directory;
	int error;

	memset(&directory, 0, sizeof(directory));
	directory.f_inode = mounted->m_root;
	error = mounted->m_root->i_fop->fsync(&directory);
	return (uint64_t)error;
}

/* A loss another sync was told of still fails the fsync of a directory. */
static void
test_directory_after_loss(const struct layout *layout)
{
	prepare(layout, "dir.txt");
	stop_clean(layout);

	flush_error = EIO;
	check_number("directory after loss: other sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number("directory after loss: fsync", sync_directory(), EIO);
	check_number("directory after loss: second fsync", sync_directory(), EIO);
	check_number("directory after loss: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	flush_error = 0;
	check_number("directory after loss: fsync after", sync_directory(), EIO);
}

/* The fsync of a directory passes while nothing is lost, stopped or not. */
static void
test_directory_nothing_lost(const struct layout *layout)
{
	prepare(layout, "dir.txt");
	check_number("directory, nothing lost: fsync", sync_directory(), 0);
	stop_clean(layout);
	check_number("directory, nothing lost: stopped fsync", sync_directory(), 0);
}

/* A stopped volume on a disk that fails every flush says so once. */
static void
test_stopped_flush_fails(const struct layout *layout)
{
	struct file *file;

	prepare(layout, "flu.txt");
	file = open_file("flu.txt", 0);
	stop_clean(layout);

	flush_error = EIO;
	check_reported_once("stopped, flush fails: sync");
	check_number("stopped, flush fails: third sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	flush_error = 0;
	check_number("stopped, flush fails: sync after", (uint64_t)fat_filesystem_type.sync(mounted), 0);

	/* The file that was open is told once as well. */
	check_number("stopped, flush fails: fsync", (uint64_t)file->f_ops->fsync(file), EIO);
	check_number("stopped, flush fails: close", close_reporting(file), 0);
}

/* A flush that fails after an earlier loss was told is a loss of its own. */
static void
test_flush_fails_after_loss(const struct layout *layout)
{
	struct file *files[2];

	stop_volume(layout, files);
	check_reported_once("flush fails after loss: first loss");
	flush_error = EIO;
	check_reported_once("flush fails after loss: sync");
	flush_error = 0;
	check_number("flush fails after loss: close", close_reporting(files[0]), EIO);
	check_number("flush fails after loss: other close", close_reporting(files[1]), EIO);
}

/* A volume that still takes writes reports every flush that fails. */
static void
test_writable_flush_fails(const struct layout *layout)
{
	struct file *file;
	unsigned i;

	prepare(layout, "wri.txt");
	flush_error = EIO;
	for (i = 0; i < 4; i++)
		check_number("writable, flush fails: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	flush_error = 0;
	check_number("writable, flush fails: sync after", (uint64_t)fat_filesystem_type.sync(mounted), 0);

	/* It has not been stopped. */
	file = open_file("wri.txt", 0);
	write_file(file, 1000, 1000, 1);
	check_number("writable, flush fails: close", close_reporting(file), 0);
	check_number("writable, flush fails: stored size", (uint64_t)stored("wri.txt").st_size, 2000);
}

/* A disk that begins to refuse writes stops the volume at the next sync. */
static void
test_writes_refused(const struct layout *layout)
{
	static uint8_t bytes[100];
	struct io_context context;
	struct file *file;

	prepare(layout, "ref.txt");
	file = open_file("ref.txt", 0);
	write_file(file, 1000, 1000, 1);

	log_lines = 0;
	fail_all = 1;
	fail_error = EROFS;
	check_reported_once("writes refused: sync");
	check_number("writes refused: log lines", log_lines, 1);
	fail_all = 0;
	fail_error = EIO;

	/* It stays stopped when the disk takes writes again. */
	memset(&context, 0, sizeof(context));
	check_number("writes refused: write", (uint64_t)-file->f_ops->pwrite_internal(file, bytes, sizeof(bytes), 0, 0, NULL, &context), EROFS);
	check_number("writes refused: close", close_reporting(file), EIO);
	check_number("writes refused: stored size", (uint64_t)stored("ref.txt").st_size, 1000);
}

/* So does one that refuses only the flush. */
static void
test_flush_refused(const struct layout *layout)
{
	prepare(layout, "fre.txt");
	flush_error = EIO;
	check_number("flush refused: failed sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	flush_error = EROFS;
	check_reported_once("flush refused: sync");
	flush_error = 0;
}

/* A volume that stops within a sync gives up what it owes in that sync. */
static void
test_stopped_by_sync(const struct layout *layout)
{
	struct componentname wanted;
	struct inode *inode;
	struct file *file;

	prepare(layout, "syn.txt");
	close_file(open_file("owe.txt", 1));
	inode = find(mounted, "syn.txt");
	wanted = component("syn.txt");
	must("unlink", mounted->m_root->i_op->unlink(mounted->m_root, &wanted));
	must("sync", fat_filesystem_type.sync(mounted));
	file = open_file("owe.txt", 0);
	write_file(file, 1000, 0, 1);

	/* Freeing the chain fails once and is put back, so the chain waits. */
	fail_write(layout->reserved, 1);
	inode->i_op->reclaim(inode);
	check_number("stopped by sync: injected", injected, 1);
	fail_write(0, 0);

	/* The sync that tries again can neither free it nor put it back. */
	fail_all = 1;
	check_reported_once("stopped by sync: sync");
	fail_all = 0;
	check_number("stopped by sync: close", close_reporting(file), EIO);
}

/* A volume mounted read-only has nothing to lose in a flush that fails. */
static void
test_read_only_flush_fails(const struct layout *layout)
{
	prepare(layout, "rof.txt");
	unmount_volume(mounted);
	mounted = mount_volume_flags(MOUNT_READ_ONLY);

	flush_error = EIO;
	check_number("read-only, flush fails: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("read-only, flush fails: directory", sync_directory(), 0);
	flush_error = EROFS;
	log_lines = 0;
	check_number("read-only, flush refused: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("read-only, flush refused: log lines", log_lines, 0);
	flush_error = 0;
}

/* A volume that stopped with nothing to give up reports no loss. */
static void
test_nothing_lost(const struct layout *layout)
{
	prepare(layout, "non.txt");

	stop_clean(layout);
	check_number("nothing lost: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
}

/* A volume that stops leaves what another mount of it still owes. */
static void
test_other_mount_kept(const struct layout *layout)
{
	struct mount *stopped;
	struct mount *kept;
	struct file *file;

	/* A file is written through a second mount and left open there. */
	prepare(layout, "kept.txt");
	stopped = mounted;
	kept = mount_volume();
	mounted = kept;
	file = open_file("kept.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 1);

	/* The first mount stops with nothing of its own to lose. */
	mounted = stopped;
	stop_clean(layout);
	check_number("other mount: sync of the stopped one", (uint64_t)fat_filesystem_type.sync(stopped), 0);

	/* The second mount still stores what it owes. */
	mounted = kept;
	check_number("other mount: close", close_reporting(file), 0);
	check_number("other mount: stored size", (uint64_t)stored("kept.txt").st_size, 2000);
	mounted = stopped;
	unmount_volume(kept);
}

/* What a failed close owes is not shown for a neighbour in the same sector. */
static void
test_failed_close_neighbour(const struct layout *layout)
{
	struct file *file;
	struct inode *inode;

	/* Two records share the first sector of the root. */
	prepare(layout, "one.txt");
	close_file(open_file("two.txt", 1));
	must("sync", fat_filesystem_type.sync(mounted));
	unmount_volume(mounted);
	mounted = mount_volume();

	/* The close of the written one fails. */
	file = open_file("one.txt", 0);
	now = START + 100;
	write_file(file, 1000, 1000, 1);
	inode = file->f_inode;
	check_number("neighbour: close", (uint64_t)close_failing(layout, file), EIO);
	check_number("neighbour: shown size", (uint64_t)shown("two.txt").st_size, 0);
	check_number("neighbour: holders", held(inode)->references, 0);

	/* What is owed is stored later. */
	must("sync", fat_filesystem_type.sync(mounted));
	check_number("neighbour: stored size", (uint64_t)stored("one.txt").st_size, 2000);
}

/* A file that was empty when its close failed is read again with its chain. */
static void
test_failed_close_evict_first_cluster(const struct layout *layout)
{
	static uint8_t bytes[1000];
	struct file *near;
	struct file *file;
	struct inode *inode;
	char name[16];
	unsigned i;

	/* The files between near.txt and empty.txt fill the first sector of the root. */
	prepare(layout, "near.txt");
	for (i = 0; i < 16; i++) {
		(void)snprintf(name, sizeof(name), "fill%u.txt", i);
		close_file(open_file(name, 1));
	}
	close_file(open_file("empty.txt", 1));
	must("sync", fat_filesystem_type.sync(mounted));

	/* The record of near.txt waits in the cache and cannot be written. */
	file = open_file("empty.txt", 0);
	near = open_file("near.txt", 0);
	write_file(near, 1000, 1000, 1);
	write_file(file, 1000, 0, 1);
	inode = file->f_inode;
	check_number("evict, chain: near", (uint64_t)close_failing(layout, near), EIO);
	check_number("evict, chain: close", (uint64_t)close_failing(layout, file), EIO);

	/* The cache gives the memory of the inode away. */
	check_number("evict, chain: holders", held(inode)->references, 0);
	held(inode)->inode = NULL;
	fat_filesystem_type.free_inode(inode);

	/* The inode read again has the chain and the size of the failed close. */
	file = open_file("empty.txt", 0);
	check_number("evict, chain: size", (uint64_t)file->f_inode->i_size, 1000);
	check_number("evict, chain: read", (uint64_t)file->f_ops->pread(file, bytes, sizeof(bytes), 0), sizeof(bytes));
	close_file(file);
}

/*
 * Stops a volume that owes the record of an open file, then closes the file.
 * The fsync before the close, when asked for, or else the close is told of
 * the loss.
 */
static void
stop_and_close(const struct layout *layout, int fsync_first)
{
	struct file *file;

	prepare(layout, "rec.txt");
	file = open_file("rec.txt", 0);
	write_file(file, 1000, 1000, 1);
	stop_clean(layout);

	/* Whichever comes first is told, and what follows it is not. */
	if (fsync_first) {
		check_number("told first: fsync", (uint64_t)file->f_ops->fsync(file), EIO);
		check_number("told first: close after it", close_reporting(file), 0);
	} else {
		check_number("told first: close", close_reporting(file), EIO);
	}

	check_number("told first: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
}

/* The fsync or the close that comes first after the stop is told of the loss. */
static void
test_told_first(const struct layout *layout)
{
	stop_and_close(layout, 1);
	unmount_volume(mounted);
	mounted = NULL;
	stop_and_close(layout, 0);
}

int
main(void)
{
	static void (*const cases[])(const struct layout *) = {
		test_append,
		test_overwrite,
		test_late_close,
		test_times_set_before_close,
		test_write_back_keeps_times,
		test_sync_before_stamp,
		test_open_only,
		test_truncate,
		test_rename,
		test_rename_over,
		test_rename_open,
		test_resolution,
		test_untouched,
		test_second_flush,
		test_failed_close,
		test_failed_rename,
		test_setattr_then_sync,
		test_read_only_mount,
		test_clock_out_of_range,
		test_directory,
		test_failed_close_then_write,
		test_two_failed_closes,
		test_failed_close_then_fsync,
		test_failed_close_then_evict,
		test_stopped_volume,
		test_stopped_volume_sync,
		test_stopped_volume_pending,
		test_only_pending,
		test_only_record,
		test_only_sector,
		test_only_orphan,
		test_stopped_flush_fails,
		test_flush_fails_after_loss,
		test_writable_flush_fails,
		test_writes_refused,
		test_flush_refused,
		test_stopped_by_sync,
		test_read_only_flush_fails,
		test_directory_after_loss,
		test_directory_nothing_lost,
		test_nothing_lost,
		test_other_mount_kept,
		test_failed_close_neighbour,
		test_failed_close_evict_first_cluster,
		test_told_first,
	};
	size_t i;
	size_t n;

	/* Runs every case on a new volume of each width. */
	for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
		width = layouts[i].name;
		for (n = 0; n < sizeof(cases) / sizeof(cases[0]); n++) {
			cases[n](&layouts[i]);
			unmount_volume(mounted);
			mounted = NULL;
		}
	}
	free(image);

	if (failures != 0) {
		printf("fat-times-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("fat-times-host-test: ok\n");
	return 0;
}

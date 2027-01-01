/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for shortening a file on a FAT volume (src/kern/fs/fat.c).
 *
 * The driver is compiled as it is and works on a volume in memory.  The disk,
 * the inode cache, the locks and the clock are stubs; the part of the file
 * layer that sets an inode's size after a truncate is modelled here.
 *
 * Each case shortens a file so that the clusters past its new end are given
 * back, and looks at the size, the bytes, the free clusters in both copies of
 * the table and the bytes a later growth fills in, also through a second
 * mount of the same bytes, which is what the next mount of the volume shows.
 * A chain with a link that names no cluster has to stop the truncate.
 *
 * Truncates are also run with writes and flushes of the disk that fail, at
 * every place where a run of them can start.  Whatever fails, the next mount
 * has to show one of the two lengths, with a chain that holds all of it, and
 * the clusters of the file must not have been given to another one.  A volume
 * that still takes writes stores the length the open file has, which is the old
 * one after a truncate that failed, and has lost no cluster.
 *
 * Renames are run with any two accesses of the disk that fail, both when a
 * failed write has reached the volume and when it has not.  After a rename
 * that fails, a volume that still takes writes has the old name with all of its
 * file, and the new name as it was.  A volume that stopped taking writes shows
 * the file under one of the names, or under both, and refuses to remove one;
 * the old name may be left as an empty file when the new one has the file.
 *
 * A target put back only in the cached sector is written out later, also when
 * a create and an unlink fail in between.  So is the dot-dot record of a moved
 * directory, and the move is taken back.  When that record still cannot be
 * written while a replaced name has to be put back, the volume stops and
 * reports the loss once.  Each volume that stops taking writes is logged once.
 *
 * The power is also cut in the middle of renames, truncates and removals, and
 * of a growth whose record the disk says it could not write: after every flush
 * of the disk, with every choice of the writes that came since, as a cache may
 * write them in any order.  A file that is replaced is then whole, as the old
 * one or as the new one, and no cluster belongs to two names.  That holds too
 * when the new one is written just before the rename, with no sync in between.
 * What a rename moves is never lost where nothing is replaced; there two names
 * can still be left on one chain.  With -v the counts of each case are printed.
 *
 * A file that writes make longer is looked at too: how many requests and how
 * many looks at the table one write costs, also in a long file, that no sector
 * of the file is written twice, and what a cut in the middle leaves, where a
 * cluster is never linked before it holds the bytes of the write.  Writes at a
 * failing disk leave the file as it was, and the next one goes on from there.
 * A run of mixed writes, truncates and reads on two files is compared with a
 * copy in memory, on a volume whose free clusters hold old bytes.
 *
 * A name is also looked up, removed and renamed in other spellings than the
 * one it was made with, on a volume with two names that differ in case alone
 * too, where a third spelling must not reach either file.  A rename that only
 * changes the case gives a FAT32 name its new spelling, which is run on the
 * failing disk and in the power cuts as well.
 *
 * tests/fat-truncate-host-test.sh builds and runs it on FAT16 and FAT32.
 * The last line is "fat-truncate-host-test: ok".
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

/* The time the clock shows throughout. */
#define NOW 1750000000L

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

/* The inodes in memory. */
static struct held_inode inodes[INODES_MAX];

/*
 * A run of writes and flushes of the disk can be made to fail: how many there
 * were, the first one that fails (0 when none), how many fail from there on,
 * whether a write that fails has reached the volume all the same, and how many
 * were failed.  One more, later step can be made to fail, and reads can be
 * counted as steps too.
 */
static unsigned steps;
static unsigned fail_from;
static unsigned fail_count;
static int fail_lands;
static unsigned injected;
static unsigned fail_later;
static int count_reads;

/*
 * The writes of one chosen sector can be made to fail too: the sector, and how
 * many of its writes fail from the next one on.
 */
static uint64_t failing_sector;
static unsigned failing_sector_writes;

/* One sector the disk was given, or a flush of the disk. */
struct disk_event {
	uint64_t sector;
	int flush;
	uint8_t bytes[512];
};

/* What the disk was asked to do while it is recorded. */
#define EVENTS_MAX 4096U
static struct disk_event events[EVENTS_MAX];
static unsigned event_count;
static int recording;

/* Whether the counts of the power cuts are printed. */
static int verbose;

/* How many times the driver has logged that a volume takes no more writes. */
static unsigned stop_reports;

/* How many entries of the table the driver has looked up. */
static uint64_t chain_steps;

/* What is tested now, and how many checks did not hold. */
static const char *width;
static unsigned failures;

/* The listing of the root, which the renames on a failing disk look at too. */
static unsigned listed(const char *name);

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
void clock_realtime(time_t *seconds, long *nanoseconds) { *seconds = NOW; *nanoseconds = 0; }
int disk_media_status(const struct disk *disk) { (void)disk; return 0; }
int disk_sector_supported(const struct disk *disk) { (void)disk; return 0; }
void io_stats_record(unsigned kind, uint64_t bytes) { (void)bytes; chain_steps += kind == IO_FAT_CHAIN_STEP; }
void *kern_malloc(size_t size) { return malloc(size); }
void kern_free(void *memory) { free(memory); }
void kern_logf(const char *format, ...) { stop_reports += strstr(format, "the volume refuses writes until") != NULL; }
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

/* Counts a step of the disk, and tells whether it fails. */
static int
step_fails(void)
{
	steps++;
	if (steps != fail_later &&
	    (fail_from == 0 || steps < fail_from || steps - fail_from >= fail_count))
		return 0;
	injected++;
	return 1;
}

/* Keeps what the disk is asked to do: one sector, or a flush for NULL. */
static void
record_event(uint64_t sector, const uint8_t *bytes)
{
	struct disk_event *event;

	if (!recording)
		return;
	if (event_count == EVENTS_MAX) {
		printf("FAIL %s: no room for an event\n", width);
		exit(1);
	}
	event = &events[event_count++];
	event->sector = sector;
	event->flush = bytes == NULL;
	if (bytes != NULL)
		memcpy(event->bytes, bytes, 512U);
}

uint64_t
clock_ticks(void)
{
	static uint64_t ticks;

	return ++ticks;
}

int
disk_failure_counts(const struct disk *disk, int error)
{
	(void)disk;
	return error != 0;
}

int
disk_failure_next(unsigned *failures, uint64_t *failed_at, uint64_t started)
{
	(void)failed_at;
	(void)started;
	return ++*failures >= 3;
}

int
disk_sync_counted(struct disk *disk, struct disk_tries *tries)
{
	(void)disk;
	(void)tries;
	if (step_fails())
		return EIO;
	record_event(0, NULL);
	return 0;
}

/* Moves sectors between the driver and the volume in memory. */
int
disk_sector_transfer(struct disk *disk, uint64_t sector, uint32_t count,
    void *data, int write, int direct, const struct io_context *context)
{
	uint32_t i;
	int fails;

	(void)direct;
	(void)context;
	if (sector >= disk->d_block_count || count > disk->d_block_count - sector)
		return EIO;
	if (!write) {
		if (count_reads && step_fails())
			return EIO;
		memcpy(data, image + sector * 512U, (size_t)count * 512U);
		return 0;
	}
	fails = step_fails();
	for (i = 0; i < count; i++)
		record_event(sector + i, (const uint8_t *)data + i * 512U);

	/* A write over the chosen sector fails as many times as asked. */
	if (failing_sector_writes != 0 && sector <= failing_sector && failing_sector - sector < count) {
		failing_sector_writes--;
		injected++;
		fails = 1;
	}
	if (!fails || fail_lands)
		memcpy(image + sector * 512U, data, (size_t)count * 512U);
	if (fails)
		return EIO;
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

/* The cases do not look at times. */
void
inode_touch(struct inode *inode, unsigned mask)
{
	(void)inode;
	(void)mask;
}

int
inode_creation_prepare(struct inode *parent, struct inode *child,
    const struct inode_creation_request *request)
{
	(void)parent;
	child->i_mode = S_IFREG | (request->mode & 07777U);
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

/* Mounts the volume once more. */
static struct mount *
mount_volume(void)
{
	struct mount *mount;

	mount = calloc(1, sizeof(*mount));
	if (mount == NULL)
		must("a mount's memory", ENOMEM);
	mount->m_disk = &volume;
	mount->m_type = &fat_filesystem_type;
	must("mount", fat_filesystem_type.mount(mount));
	return mount;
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

/* Takes the mount in use down and mounts the volume again. */
static void
remount_volume(void)
{
	unmount_volume(mounted);
	mounted = mount_volume();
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

/* Opens a file by its inode. */
static struct file *
open_inode(struct inode *inode)
{
	struct file *file;

	file = calloc(1, sizeof(*file));
	if (file == NULL)
		must("a file's memory", ENOMEM);
	file->f_inode = inode;
	file->f_ops = inode->i_fop;
	file->f_flags.value = O_RDWR;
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
	return open_inode(inode);
}

/* Closes a file. */
static void
close_file(struct file *file)
{
	must("close", file->f_ops->close(file));
	inode_release(file->f_inode);
	free(file);
}

/* Reports what fstat says of a file's size. */
static uint64_t
size_of(struct inode *inode)
{
	struct stat status;

	must("getattr", inode->i_op->getattr(inode, &status));
	return (uint64_t)status.st_size;
}

/* Reports the size the next mount of the volume will say of a file. */
static uint64_t
stored_size(const char *name)
{
	struct mount *second;
	uint64_t size;

	second = mount_volume();
	size = size_of(find(second, name));
	unmount_volume(second);
	return size;
}

/* Sets the length of a file, as ftruncate does. */
static int
truncate_file(struct file *file, off_t size)
{
	int error;

	error = file->f_inode->i_op->truncate(file->f_inode, size);
	if (error == 0)
		file->f_inode->i_size = size;
	return error;
}

/* The bytes of one cluster of a volume. */
static size_t
cluster_size(const struct layout *layout)
{
	return (size_t)layout->sectors_per_cluster * 512U;
}

/* The byte the cases write at an offset. */
static uint8_t
pattern(size_t offset)
{
	return (uint8_t)(offset * 7U + 3U);
}

/* Reports the first marker a volume's table uses for the end of a chain. */
static uint32_t
end_marker(const struct layout *layout)
{
	if (layout->fat32)
		return 0x0ffffff8U;
	return 0xfff8U;
}

/* Locates the entry of a cluster in one copy of the table. */
static uint8_t *
table_bytes(const struct layout *layout, unsigned copy, uint32_t cluster)
{
	uint8_t *table;

	table = image + (layout->reserved + copy * layout->fat_sectors) * 512U;
	if (layout->fat32)
		return table + cluster * 4U;
	return table + cluster * 2U;
}

/* Reads the entry of a cluster in one copy of the table. */
static uint32_t
table_entry(const struct layout *layout, unsigned copy, uint32_t cluster)
{
	const uint8_t *bytes;
	uint32_t value;

	bytes = table_bytes(layout, copy, cluster);
	value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
	if (layout->fat32) {
		value |= ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
		value &= 0x0fffffffU;
	}
	return value;
}

/* The clusters a volume has. */
static uint32_t
cluster_total(const struct layout *layout)
{
	uint32_t data;

	data = layout->sectors - layout->reserved - 2U * layout->fat_sectors;
	data -= layout->root_entries * 32U / 512U;
	return data / layout->sectors_per_cluster;
}

/* Counts the clusters a copy of the table calls free. */
static uint32_t
free_clusters(const struct layout *layout, unsigned copy)
{
	uint32_t cluster;
	uint32_t count;

	count = 0;
	for (cluster = 2; cluster < cluster_total(layout) + 2U; cluster++) {
		if (table_entry(layout, copy, cluster) == 0)
			count++;
	}
	return count;
}

/* Writes the pattern from the start of a file up to a length. */
static void
write_pattern(struct file *file, size_t length)
{
	static uint8_t bytes[4096];
	struct io_context context;
	size_t offset;
	size_t piece;
	size_t i;
	ssize_t count;

	memset(&context, 0, sizeof(context));
	for (offset = 0; offset < length; offset += piece) {
		piece = length - offset;
		if (piece > sizeof(bytes))
			piece = sizeof(bytes);
		for (i = 0; i < piece; i++)
			bytes[i] = pattern(offset + i);
		count = file->f_ops->pwrite_internal(file, bytes, piece, (off_t)offset, 0, NULL, &context);
		if (count != (ssize_t)piece)
			must("write the pattern", EIO);
	}
}

/* Reads a file: the pattern up to the data's end, zeroes from there on. */
static void
check_content(const char *what, struct file *file, size_t data, size_t length)
{
	static uint8_t bytes[4096];
	size_t offset;
	size_t piece;
	size_t i;
	ssize_t count;
	uint8_t wanted;

	for (offset = 0; offset < length; offset += piece) {
		piece = length - offset;
		if (piece > sizeof(bytes))
			piece = sizeof(bytes);
		memset(bytes, 0xee, sizeof(bytes));
		count = file->f_ops->pread(file, bytes, piece, (off_t)offset);
		if (count != (ssize_t)piece) {
			check_number(what, (uint64_t)count, piece);
			return;
		}
		for (i = 0; i < piece; i++) {
			wanted = 0;
			if (offset + i < data)
				wanted = pattern(offset + i);
			if (bytes[i] != wanted) {
				printf("FAIL %s: %s: byte %zu is %u, not %u\n", width, what,
				    offset + i, bytes[i], wanted);
				failures++;
				return;
			}
		}
	}
}

/* Makes a file holding the pattern and mounts the volume afresh. */
static void
prepare(const struct layout *layout, const char *name, size_t length)
{
	struct file *file;

	if (mounted == NULL) {
		format(layout);
		mounted = mount_volume();
	}
	file = open_file(name, 1);
	write_pattern(file, length);
	close_file(file);
	must("sync", fat_filesystem_type.sync(mounted));
	remount_volume();
}

/*
 * Shortens a file of old_size bytes to new_size, which gives back the
 * clusters past new_size, and grows it back again.
 */
static void
shrink_case(const struct layout *layout, const char *name, size_t old_size, size_t new_size)
{
	struct file *file;
	uint32_t free_before[2];
	uint32_t released;
	size_t unit;
	unsigned copy;
	int error;

	/* The clusters the old length held and the new one does not. */
	unit = cluster_size(layout);
	released = (uint32_t)((old_size + unit - 1U) / unit - (new_size + unit - 1U) / unit);

	prepare(layout, name, old_size);
	for (copy = 0; copy < 2; copy++)
		free_before[copy] = free_clusters(layout, copy);

	file = open_file(name, 0);
	error = truncate_file(file, (off_t)new_size);
	if (error != 0) {
		printf("FAIL %s: shrink %zu to %zu failed with %d\n", width, old_size, new_size, error);
		failures++;
		close_file(file);
		return;
	}

	check_number("shrink: size", size_of(file->f_inode), new_size);
	check_content("shrink: content", file, new_size, new_size);
	for (copy = 0; copy < 2; copy++)
		check_number("shrink: free clusters", free_clusters(layout, copy), free_before[copy] + released);
	check_number("shrink: stored size", stored_size(name), new_size);

	/* The clusters taken back again read as zeroes past the kept bytes. */
	must("grow", truncate_file(file, (off_t)old_size));
	check_content("shrink: grown again", file, new_size, old_size);
	for (copy = 0; copy < 2; copy++)
		check_number("shrink: free after growth", free_clusters(layout, copy), free_before[copy]);
	close_file(file);

	/* The next mount of the volume reads the same bytes. */
	must("sync", fat_filesystem_type.sync(mounted));
	remount_volume();
	file = open_file(name, 0);
	check_number("shrink: grown size, next mount", size_of(file->f_inode), old_size);
	check_content("shrink: content, next mount", file, new_size, old_size);
	close_file(file);
}

/* Shortens files within a cluster, to its boundary and by several. */
static void
test_shrink(const struct layout *layout)
{
	size_t unit;

	unit = cluster_size(layout);
	shrink_case(layout, "s1.bin", 1000, 10);
	shrink_case(layout, "s2.bin", 3U * unit, unit);
	shrink_case(layout, "s3.bin", 2U * unit + 1U, 2U * unit);
	shrink_case(layout, "s4.bin", 4U * unit, unit + 1U);
	shrink_case(layout, "s5.bin", 5U * unit, 10);
}

/* A chain with a link that names no cluster stops a truncate. */
static void
broken_chain(const struct layout *layout, uint32_t link)
{
	struct file *file;
	uint32_t cluster;
	uint32_t value;
	unsigned copy;
	size_t unit;

	unit = cluster_size(layout);
	prepare(layout, "bad.bin", 3U * unit);

	/* The first link of the chain is made to name no cluster. */
	for (cluster = 2; cluster < cluster_total(layout) + 2U; cluster++) {
		value = table_entry(layout, 0, cluster);
		if (value >= 2 && value < end_marker(layout))
			break;
	}
	if (cluster == cluster_total(layout) + 2U)
		must("find a link of the chain", ENOENT);
	for (copy = 0; copy < 2; copy++)
		put(table_bytes(layout, copy, cluster), link, layout->fat32 ? 4U : 2U);
	remount_volume();

	file = open_file("bad.bin", 0);
	check_number("broken chain: truncate", (uint64_t)truncate_file(file, 10), EIO);
	check_number("broken chain: size", size_of(file->f_inode), 3U * unit);
	close_file(file);
	check_number("broken chain: stored size", stored_size("bad.bin"), 3U * unit);
}

/* A link to a free cluster is corrupt. */
static void
test_broken_chain_free(const struct layout *layout)
{
	broken_chain(layout, 0);
}

/* So is a link to a reserved one. */
static void
test_broken_chain_reserved(const struct layout *layout)
{
	broken_chain(layout, 1);
}

/* Makes the disk fail from its given write or flush on; 0 makes it whole. */
static void
fail_steps(unsigned from, unsigned count, int lands)
{
	steps = 0;
	fail_from = from;
	fail_count = count;
	fail_lands = lands;
	injected = 0;
	fail_later = 0;
	count_reads = 0;
	failing_sector_writes = 0;
}

/*
 * Reads a file through a second mount of the volume.  It has one of two
 * lengths, holds the pattern as far as the old one and zeroes past it.
 */
static void
check_stored(const char *what, const char *name, size_t old_size, size_t new_size)
{
	struct mount *kept;
	struct file *file;
	size_t size;

	kept = mounted;
	mounted = mount_volume();
	file = open_file(name, 0);
	size = (size_t)size_of(file->f_inode);
	if (size != old_size && size != new_size)
		check_number(what, size, new_size);
	check_content(what, file, old_size, size);
	close_file(file);
	unmount_volume(mounted);
	mounted = kept;
}

/*
 * Truncates a file while the disk fails, looks at what the volume holds then
 * and after the disk works again, and lets another file take clusters.
 */
static void
failing_truncate(const struct layout *layout, size_t old_size, size_t new_size)
{
	static const unsigned counts[] = { 1, 2, 3, 4, 6, 9, 100000 };
	struct io_context context;
	struct file *file;
	struct file *other;
	uint8_t *kept;
	size_t kept_length;
	size_t unit;
	size_t held_size;
	uint32_t free_before;
	uint32_t wanted_free;
	unsigned before;
	unsigned from;
	unsigned count;
	unsigned done;
	ssize_t written;
	int error;
	int lands;

	unit = cluster_size(layout);
	memset(&context, 0, sizeof(context));

	/* Keeps the volume's tables and first clusters, which each run starts from. */
	prepare(layout, "cut.bin", old_size);
	other = open_file("other.bin", 1);
	close_file(other);
	unmount_volume(mounted);
	kept_length = (size_t)(layout->reserved + 2U * layout->fat_sectors + layout->root_entries * 32U / 512U) * 512U + 64U * unit;
	kept = malloc(kept_length);
	if (kept == NULL)
		must("the volume's copy", ENOMEM);
	memcpy(kept, image, kept_length);
	free_before = free_clusters(layout, 0);

	/* Every length of a run of failures starts at every step, until none is hit. */
	for (count = 0; count < sizeof(counts) / sizeof(counts[0]); count++) {
		for (lands = 0; lands < 2; lands++) {
			done = 0;
			for (from = 1; !done; from++) {
				before = failures;
				memcpy(image, kept, kept_length);
				mounted = mount_volume();
				file = open_file("cut.bin", 0);
				other = open_file("other.bin", 0);
				stop_reports = 0;
				fail_steps(from, counts[count], lands);
				error = truncate_file(file, (off_t)new_size);
				if (injected == 0)
					done = 1;
				else
					check_number("failing disk: truncate fails", error != 0, 1);

				/* What a mount after a power failure would find. */
				fail_steps(0, 0, 0);
				check_stored("failing disk: stored", "cut.bin", old_size, new_size);

				/* A file that one failure kept from being made shorter is as it was. */
				if (error != 0 && counts[count] == 1 && new_size < old_size)
					check_number("failing disk: put back", stored_size("cut.bin"), old_size);

				/* Another file takes clusters, if the volume still takes writes. */
				written = other->f_ops->pwrite_internal(other, kept, 4U * unit, 0, 0, NULL, &context);
				(void)other->f_ops->close(other);
				inode_release(other->f_inode);
				free(other);

				/* One failure alone never stops the volume, and a stop is logged once. */
				if (counts[count] == 1)
					check_number("failing disk: volume stopped", written == -EROFS, 0);
				check_number("failing disk: stops logged", stop_reports, written == -EROFS);

				/* A volume that does has equal tables, and the open file is whole. */
				if (written != -EROFS) {
					check_number("failing disk: other file", (uint64_t)written, 4U * unit);
					check_number("failing disk: tables differ", memcmp(table_bytes(layout, 0, 0), table_bytes(layout, 1, 0), layout->fat_sectors * 512U) != 0, 0);
					check_content("failing disk: open file", file, old_size, (size_t)size_of(file->f_inode));
				}
				held_size = (size_t)size_of(file->f_inode);
				(void)file->f_ops->close(file);
				inode_release(file->f_inode);
				free(file);
				(void)fat_filesystem_type.sync(mounted);
				check_stored("failing disk: stored later", "cut.bin", old_size, new_size);

				/* A volume that takes writes stores the size the file had in memory, and no cluster is lost. */
				if (written != -EROFS) {
					if (error != 0)
						check_number("failing disk: size in memory", held_size, old_size);
					check_number("failing disk: stored as in memory", stored_size("cut.bin"), held_size);
					wanted_free = free_before + (uint32_t)((old_size + unit - 1U) / unit);
					wanted_free -= 4U + (uint32_t)((held_size + unit - 1U) / unit);
					check_number("failing disk: free clusters", free_clusters(layout, 0), wanted_free);
				}
				unmount_volume(mounted);
				if (failures != before)
					printf("  %zu to %zu, step %u, %u failing, landing %d\n", old_size, new_size, from, counts[count], lands);
			}
		}
	}
	free(kept);
	mounted = NULL;
}

/* Truncates on a disk that fails: shorter, to nothing and longer. */
static void
test_failing_disk(const struct layout *layout)
{
	size_t unit;

	unit = cluster_size(layout);
	failing_truncate(layout, 5U * unit, unit + 1U);
	failing_truncate(layout, 5U * unit, 0);
	failing_truncate(layout, unit + 1U, 4U * unit);
	failing_truncate(layout, 0, 3U * unit);
	failing_truncate(layout, 0, 704U);

	/* More clusters are given back than one change of the table takes. */
	failing_truncate(layout, 40U * unit, unit + 1U);

	/* The caller takes a mount down. */
	format(layout);
	mounted = mount_volume();
}

/* The renames that are run on a failing disk. */
enum rename_kind {
	RENAME_NEW,
	RENAME_OVER,
	RENAME_OVER_FAR,
	RENAME_DIRECTORY,
	RENAME_CASE,
};

/* Makes a directory in the root. */
static void
make_directory(const char *name)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *inode;

	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_DIR;
	request.mode = 0755;
	wanted = component(name);
	must("mkdir", mounted->m_root->i_op->mkdir(mounted->m_root, &wanted, &request, &inode));
	inode_release(inode);
}

/* Counts the directories whose dot-dot record does not name the root. */
static unsigned
moved_directories(const uint8_t *bytes, size_t length)
{
	size_t offset;
	unsigned count;

	count = 0;
	for (offset = 0; offset < length; offset += 512U) {
		if (memcmp(bytes + offset, ".          ", 11) != 0 ||
		    memcmp(bytes + offset + 32, "..         ", 11) != 0)
			continue;
		if (bytes[offset + 32 + 26] != 0 || bytes[offset + 32 + 27] != 0)
			count++;
	}
	return count;
}

/* Tells whether the next mount of the volume shows a name in its root. */
static int
stored_name(const char *name)
{
	struct componentname wanted;
	struct mount *second;
	struct inode *inode;
	int error;

	second = mount_volume();
	wanted = component(name);
	error = second->m_root->i_op->lookup(second->m_root, &wanted, &inode);
	unmount_volume(second);
	return error == 0;
}

/*
 * Renames something while two accesses of the disk fail, and looks at what is
 * left of the old name and of the new one.
 */
static void
failing_rename(const struct layout *layout, enum rename_kind kind, int lands)
{
	struct inode_creation_request request;
	struct componentname from;
	struct componentname to;
	struct componentname probe;
	struct inode *source;
	struct inode *target;
	struct inode *made;
	struct file *file;
	uint8_t *kept;
	const char *held_name;
	char filler[16];
	size_t kept_length;
	size_t unit;
	unsigned before;
	unsigned first;
	unsigned second;
	unsigned refused;
	unsigned i;
	int over;
	int done;
	int error;
	int stopped;

	unit = cluster_size(layout);

	/* Keeps the volume's tables and first clusters, which each run starts from. */
	prepare(layout, "old.bin", unit + 1U);
	over = kind == RENAME_OVER || kind == RENAME_OVER_FAR;

	/* A sector full of other names keeps the two apart. */
	for (i = 0; kind == RENAME_OVER_FAR && i < 16U; i++) {
		(void)snprintf(filler, sizeof(filler), "f%u.bin", i);
		close_file(open_file(filler, 1));
	}
	if (over) {
		file = open_file("new.bin", 1);
		write_pattern(file, 2U * unit + 1U);
		close_file(file);
	}
	make_directory("olddir");
	make_directory("sub");
	must("sync", fat_filesystem_type.sync(mounted));
	unmount_volume(mounted);
	kept_length = (size_t)(layout->reserved + 2U * layout->fat_sectors + layout->root_entries * 32U / 512U) * 512U + 32U * unit;
	kept = malloc(kept_length);
	if (kept == NULL)
		must("the volume's copy", ENOMEM);
	memcpy(kept, image, kept_length);

	from = component(kind == RENAME_DIRECTORY ? "olddir" : "old.bin");
	to = component(kind == RENAME_DIRECTORY ? "newdir" : "new.bin");
	if (kind == RENAME_CASE)
		to = component("OLD.bin");
	probe = component("probe.bin");
	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_REG;
	request.mode = 0755;
	refused = 0;

	/* The first failure is at every access in turn, and the second at every later one. */
	done = 0;
	for (first = 1; !done; first++) {
		injected = 2;
		for (second = first + 1U; injected == 2; second++) {
			before = failures;
			memcpy(image, kept, kept_length);
			mounted = mount_volume();
			target = mounted->m_root;
			if (kind == RENAME_DIRECTORY)
				target = find(mounted, "sub");
			source = find(mounted, from.cn_nameptr);
			stop_reports = 0;
			fail_steps(first, 1, lands);
			fail_later = second;
			count_reads = 1;
			error = mounted->m_root->i_op->rename(mounted->m_root, &from, target, &to, 0);
			count_reads = 0;
			fail_from = 0;
			fail_later = 0;
			if (injected == 0)
				done = 1;
			else
				check_number("failing rename: rename fails", error != 0, 1);
			inode_release(source);

			/* The old name has kept its file, and so it stays. */
			if (error != 0) {
				error = fat_filesystem_type.sync(mounted);
				made = NULL;
				stopped = mounted->m_root->i_op->create(mounted->m_root, &probe, &request, &made) == EROFS;
				if (made != NULL)
					inode_release(made);
				check_number("failing rename: stops logged", stop_reports, (uint64_t)stopped);
				if (!stopped)
					check_number("failing rename: sync", (uint64_t)error, 0);
				if (injected == 1)
					check_number("failing rename: stopped by one failure", (uint64_t)stopped, 0);

				/* The new name is gone, or is the file it was. */
				if (over && !stopped)
					check_number("failing rename: target", stored_size("new.bin"), 2U * unit + 1U);

				/* A new spelling that failed leaves the one name as it was spelled. */
				if (kind == RENAME_CASE && !stopped) {
					check_number("failing rename: old spelling", listed("old.bin"), 1);
					check_number("failing rename: no new spelling", listed("OLD.bin"), 0);
				}
				error = 0;
				if (kind != RENAME_DIRECTORY && (kind != RENAME_CASE || stopped))
					error = mounted->m_root->i_op->unlink(mounted->m_root, &to);
				if (stopped) {
					refused++;
					if (kind != RENAME_DIRECTORY)
						check_number("failing rename: unlink is refused", error != 0, 1);
				} else if (kind == RENAME_NEW) {
					check_number("failing rename: no new name", (uint64_t)error, ENOENT);
				} else if (over) {
					check_number("failing rename: unlink of the target", (uint64_t)error, 0);
				} else if (kind == RENAME_DIRECTORY) {
					check_number("failing rename: dot-dot", moved_directories(image, kept_length), 0);
				}
				error = fat_filesystem_type.sync(mounted);
				if (!stopped)
					check_number("failing rename: second sync", (uint64_t)error, 0);
				held_name = from.cn_nameptr;
				if (stopped && (!stored_name(held_name) || (over && stored_size(held_name) == 0)))
					held_name = kind == RENAME_DIRECTORY ? "sub" : to.cn_nameptr;
				check_stored("failing rename: file", kind == RENAME_DIRECTORY ? "old.bin" : held_name, unit + 1U, unit + 1U);
				(void)stored_size(held_name);
			}
			if (target != mounted->m_root)
				inode_release(target);
			unmount_volume(mounted);
			if (failures != before)
				printf("  kind %u, accesses %u and %u failing, landing %d\n", (unsigned)kind, first, second, lands);
		}
	}

	/* Some of the failures leave a rename that cannot be taken back. */
	check_number("failing rename: some stop the volume", refused != 0, 1);
	free(kept);
	mounted = NULL;
}

/* Renames on a disk that fails: to a new name, over a file, to another directory. */
static void
test_failing_rename(const struct layout *layout)
{
	int lands;

	/* A failed write is first lost, then on the volume all the same. */
	for (lands = 0; lands < 2; lands++) {
		failing_rename(layout, RENAME_NEW, lands);
		failing_rename(layout, RENAME_OVER, lands);
		failing_rename(layout, RENAME_OVER_FAR, lands);
		failing_rename(layout, RENAME_DIRECTORY, lands);
		if (layout->fat32)
			failing_rename(layout, RENAME_CASE, lands);
	}

	/* The caller takes a mount down. */
	format(layout);
	mounted = mount_volume();
}

/*
 * Renames old.bin over new.bin on a disk that fails twice, so that the target
 * is put back in the cached sector and cannot be written yet.
 */
static void
put_target_back_later(const struct layout *layout)
{
	struct componentname from;
	struct componentname to;
	struct inode *root;
	struct file *file;
	size_t unit;
	int error;

	unit = cluster_size(layout);
	prepare(layout, "old.bin", unit + 1U);
	file = open_file("new.bin", 1);
	write_pattern(file, 2U * unit + 1U);
	close_file(file);
	must("sync", fat_filesystem_type.sync(mounted));

	/*
	 * The steps are a flush, the target's write, which also empties the old
	 * name, a flush, the old name's removal, its undoing and a flush, and the
	 * writes that put the old name's file and the target back.
	 */
	from = component("old.bin");
	to = component("new.bin");
	root = mounted->m_root;
	fail_steps(4, 1, 0);
	fail_later = 8;
	error = root->i_op->rename(root, &from, root, &to, 0);
	check_number("put back later: rename", (uint64_t)error, EIO);
	check_number("put back later: steps", steps, 8);
	check_number("put back later: injected", injected, 2);
	fail_steps(0, 0, 0);
}

/*
 * A rename over a file whose target was put back in memory, but could not be
 * written, does not stop the volume: the next sync writes the target.
 */
static void
test_rename_put_back_later(const struct layout *layout)
{
	size_t unit;

	unit = cluster_size(layout);
	put_target_back_later(layout);

	check_number("put back later: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("put back later: old name", stored_size("old.bin"), unit + 1U);
	check_number("put back later: target", stored_size("new.bin"), 2U * unit + 1U);
}

/*
 * A create and an unlink that fail while the target waits in the cached sector
 * do not lose it, and the volume takes both once the disk works.
 */
static void
test_rename_put_back_then_changes(const struct layout *layout)
{
	struct inode_creation_request request;
	struct componentname from;
	struct componentname probe;
	struct inode *root;
	struct inode *made;
	size_t unit;
	int error;

	unit = cluster_size(layout);
	put_target_back_later(layout);
	from = component("old.bin");
	probe = component("probe.bin");
	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_REG;
	request.mode = 0755;
	root = mounted->m_root;

	/* Neither change reaches a disk that takes no write. */
	fail_steps(1, 100000, 0);
	made = NULL;
	error = root->i_op->create(root, &probe, &request, &made);
	check_number("then changes: create", (uint64_t)error, EIO);
	error = root->i_op->unlink(root, &from);
	check_number("then changes: unlink", (uint64_t)error, EIO);
	fail_steps(0, 0, 0);

	/* The disk works again, and nothing has been lost. */
	check_number("then changes: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("then changes: old name", stored_size("old.bin"), unit + 1U);
	check_number("then changes: target", stored_size("new.bin"), 2U * unit + 1U);
	check_number("then changes: no new file", (uint64_t)stored_name("probe.bin"), 0);

	/* The volume still takes the same changes. */
	made = NULL;
	error = root->i_op->create(root, &probe, &request, &made);
	check_number("then changes: create later", (uint64_t)error, 0);
	if (made != NULL)
		inode_release(made);
	error = root->i_op->unlink(root, &from);
	check_number("then changes: unlink later", (uint64_t)error, 0);
	check_number("then changes: sync later", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("then changes: removed", (uint64_t)stored_name("old.bin"), 0);
	check_number("then changes: made", (uint64_t)stored_name("probe.bin"), 1);
	check_number("then changes: target later", stored_size("new.bin"), 2U * unit + 1U);
}

/* Finds the sector with the dot records of the only directory there is. */
static uint64_t
dot_sector(const struct layout *layout)
{
	uint64_t sector;

	/* Looks at every sector of the volume for the two records. */
	for (sector = 0; sector < layout->sectors; sector++) {
		if (memcmp(image + sector * 512U, ".          ", 11) == 0 &&
		    memcmp(image + sector * 512U + 32U, "..         ", 11) == 0)
			return sector;
	}
	must("find the dot records", ENOENT);
	return 0;
}

/* Tells whether the next mount of the volume shows a name in a directory of the root. */
static int
stored_below(const char *directory, const char *name)
{
	struct componentname wanted;
	struct mount *second;
	struct inode *parent;
	struct inode *inode;
	int error;

	second = mount_volume();
	parent = find(second, directory);
	wanted = component(name);
	error = parent->i_op->lookup(parent, &wanted, &inode);
	unmount_volume(second);
	return error == 0;
}

/*
 * Moves a directory to another one, over an empty directory there when asked,
 * while the write of its dot-dot record and the write that undoes it fail.
 * The record put back in the cached sector is written later, so the volume
 * goes on, with the directory where it was and naming its parent.
 */
static void
dotdot_put_back_later(const struct layout *layout, int over)
{
	struct inode_creation_request request;
	struct componentname from;
	struct componentname to;
	struct componentname probe;
	struct inode *root;
	struct inode *sub;
	struct inode *made;
	uint64_t dots;
	size_t length;
	int error;

	format(layout);
	mounted = mount_volume();
	make_directory("olddir");
	dots = dot_sector(layout);
	make_directory("sub");
	root = mounted->m_root;
	sub = find(mounted, "sub");
	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_DIR;
	request.mode = 0755;
	from = component("olddir");
	to = component("newdir");
	probe = component("probe");
	if (over) {
		made = NULL;
		must("mkdir below", sub->i_op->mkdir(sub, &to, &request, &made));
		inode_release(made);
	}
	must("sync", fat_filesystem_type.sync(mounted));

	/* The dot-dot record can neither be written nor be put back. */
	fail_steps(0, 0, 0);
	failing_sector = dots;
	failing_sector_writes = 2;
	error = root->i_op->rename(root, &from, sub, &to, 0);
	check_number("dot-dot later: rename", (uint64_t)error, EIO);
	check_number("dot-dot later: injected", injected, 2);
	fail_steps(0, 0, 0);

	/* The volume still takes writes, and the move is taken back. */
	check_number("dot-dot later: sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	made = NULL;
	error = root->i_op->mkdir(root, &probe, &request, &made);
	check_number("dot-dot later: mkdir", (uint64_t)error, 0);
	if (made != NULL)
		inode_release(made);
	check_number("dot-dot later: sync later", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	check_number("dot-dot later: old name", (uint64_t)stored_name("olddir"), 1);
	check_number("dot-dot later: new name", (uint64_t)stored_below("sub", "newdir"), (uint64_t)over);

	/* Only the directory that was replaced names a parent below the root. */
	length = (size_t)layout->sectors * 512U;
	check_number("dot-dot later: parents", moved_directories(image, length), (uint64_t)over);
	inode_release(sub);
}

/* A move of a directory whose dot-dot record is put back only in memory. */
static void
test_rename_dotdot_later(const struct layout *layout)
{
	dotdot_put_back_later(layout, 0);
	unmount_volume(mounted);
	mounted = NULL;
	dotdot_put_back_later(layout, 1);
}

/*
 * Moves a directory to another one, over an empty directory there, while a
 * third write of the dot-dot record fails as well.  The replaced name cannot
 * be put back, so the volume stops and reports the loss once.
 */
static void
test_rename_dotdot_stops(const struct layout *layout)
{
	struct inode_creation_request request;
	struct componentname from;
	struct componentname to;
	struct componentname probe;
	struct inode *root;
	struct inode *sub;
	struct inode *made;
	uint64_t dots;
	int error;

	format(layout);
	mounted = mount_volume();
	make_directory("olddir");
	dots = dot_sector(layout);
	make_directory("sub");
	root = mounted->m_root;
	sub = find(mounted, "sub");
	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = INODE_DIR;
	request.mode = 0755;
	from = component("olddir");
	to = component("newdir");
	probe = component("probe");
	made = NULL;
	must("mkdir below", sub->i_op->mkdir(sub, &to, &request, &made));
	inode_release(made);
	must("sync", fat_filesystem_type.sync(mounted));

	/*
	 * The dot-dot record can neither be written nor put back, nor be
	 * written out when the cache is wanted for the replaced name.
	 */
	fail_steps(0, 0, 0);
	failing_sector = dots;
	failing_sector_writes = 3;
	stop_reports = 0;
	error = root->i_op->rename(root, &from, sub, &to, 0);
	check_number("dot-dot stops: stops logged", stop_reports, 1);
	check_number("dot-dot stops: rename", (uint64_t)error, EIO);
	check_number("dot-dot stops: injected", injected, 3);
	fail_steps(0, 0, 0);

	/* The volume takes no more writes, and says once that it lost some. */
	made = NULL;
	error = root->i_op->mkdir(root, &probe, &request, &made);
	check_number("dot-dot stops: mkdir", (uint64_t)error, EROFS);
	if (made != NULL)
		inode_release(made);
	check_number("dot-dot stops: sync", (uint64_t)fat_filesystem_type.sync(mounted), EIO);
	check_number("dot-dot stops: second sync", (uint64_t)fat_filesystem_type.sync(mounted), 0);
	inode_release(sub);
}

/* A change the power is cut in. */
enum cut_change {
	CUT_RENAME,
	CUT_UNLINK,
	CUT_TRUNCATE,

	/* An empty file is made longer, and the first write of its record fails. */
	CUT_GROW_FAILS,
};

/*
 * One case of a power cut.  The layout of the root is given by a letter for
 * each name in the order they are made: o the name that is changed, n the one
 * it replaces, f a file that only takes room.
 */
struct cut_case {
	const char *label;
	enum cut_change change;
	const char *order;
	const char *from;
	const char *to;

	/* The name to change or the name to give is in the directory sub. */
	int from_below;
	int to_below;

	/* The name that is changed is a directory with a file in it. */
	int directory;

	/* Only a volume with long names can hold the name. */
	int long_names;

	/* The moved file may be lost, or left under two names. */
	int may_lose;
	int may_share;

	/* The moved file is written just before the rename and not synced. */
	int unsynced;
};

/* What the volume held after each cut of one case. */
struct cut_counts {
	unsigned cuts;
	unsigned shared;
	unsigned freed;
	unsigned target_old;
	unsigned target_new;
	unsigned target_bad;
	unsigned lost;
	unsigned damaged;
};

/* The name of the file in a directory that is moved. */
#define INNER "kept.bin"

/* The cases, with 16 records in each sector of a directory. */
static const struct cut_case cut_cases[] = {
	{ "over a file, one sector", CUT_RENAME, "on", "old.bin", "new.bin", 0, 0, 0, 0, 0, 0, 0 },
	{ "over a file, two sectors", CUT_RENAME, "offfffffffffffffffn", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 0 },
	{ "over a file, long name in two sectors, short with target", CUT_RENAME, "fffffffon", "a longer name for old.bin", "new.bin", 0, 0, 0, 1, 0, 0, 0 },
	{ "over a file, long name in two sectors, long with target", CUT_RENAME, "nffffffo", "a longer name for old.bin", "new.bin", 0, 0, 0, 1, 1, 0, 0 },
	{ "over a file from another directory", CUT_RENAME, "on", "old.bin", "new.bin", 1, 0, 0, 0, 1, 0, 0 },
	{ "over a file, one sector, not synced", CUT_RENAME, "on", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 1 },
	{ "over a file, two sectors, not synced", CUT_RENAME, "offfffffffffffffffn", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 1 },
	{ "over a file, long name in two sectors, short with target, not synced", CUT_RENAME, "fffffffon", "a longer name for old.bin", "new.bin", 0, 0, 0, 1, 1, 0, 1 },
	{ "over a file from another directory, not synced", CUT_RENAME, "on", "old.bin", "new.bin", 1, 0, 0, 0, 1, 0, 1 },
	{ "over an empty directory, one sector", CUT_RENAME, "on", "old", "new", 0, 0, 1, 0, 0, 0, 0 },
	{ "over an empty directory in another one", CUT_RENAME, "on", "old", "new", 0, 1, 1, 0, 0, 1, 0 },
	{ "to a new name", CUT_RENAME, "o", "old.bin", "new.bin", 0, 0, 0, 0, 0, 1, 0 },
	{ "to a new name in another directory", CUT_RENAME, "o", "old.bin", "new.bin", 0, 1, 0, 0, 0, 1, 0 },
	{ "a directory to another one", CUT_RENAME, "o", "old", "new", 0, 1, 1, 0, 0, 1, 0 },
	{ "only the case", CUT_RENAME, "o", "old.bin", "OLD.bin", 0, 0, 0, 1, 0, 1, 0 },
	{ "only the case, long name in two sectors", CUT_RENAME, "fffffffo", "a longer name for old.bin", "A Longer Name for OLD.bin", 0, 0, 0, 1, 0, 1, 0 },
	{ "only the case of a directory", CUT_RENAME, "o", "old", "OLD", 0, 0, 1, 1, 0, 1, 0 },
	{ "unlink", CUT_UNLINK, "on", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 0 },
	{ "truncate to nothing", CUT_TRUNCATE, "on", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 0 },
	{ "a growth that fails", CUT_GROW_FAILS, "on", "old.bin", "new.bin", 0, 0, 0, 0, 1, 0, 0 },
};

/* Finds a name in a directory of the mount in use; NULL when it is not there. */
static struct inode *
find_in(struct inode *directory, const char *name)
{
	struct componentname wanted;
	struct inode *inode;

	wanted = component(name);
	inode = NULL;
	if (directory->i_op->lookup(directory, &wanted, &inode) != 0)
		return NULL;
	return inode;
}

/* Makes a directory, or a file of a length that holds the pattern. */
static struct inode *
make_in(struct inode *parent, const char *name, int directory, size_t length)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *inode;
	struct file *file;

	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = directory ? INODE_DIR : INODE_REG;
	request.mode = 0755;
	wanted = component(name);
	inode = NULL;
	if (directory) {
		must("mkdir", parent->i_op->mkdir(parent, &wanted, &request, &inode));
		return inode;
	}
	must("create", parent->i_op->create(parent, &wanted, &request, &inode));
	if (length != 0) {
		file = open_inode(inode);
		write_pattern(file, length);
		must("close", file->f_ops->close(file));
		free(file);
	}
	return inode;
}

/* Tells whether an inode is a file of a length that holds the pattern. */
static int
whole(struct inode *inode, size_t length)
{
	static uint8_t bytes[8192];
	struct file *file;
	size_t i;
	ssize_t count;

	if (inode == NULL || inode->i_type != INODE_REG || size_of(inode) != length || length > sizeof(bytes))
		return 0;
	file = open_inode(inode);
	count = 0;
	if (length != 0)
		count = file->f_ops->pread(file, bytes, length, 0);
	must("close", file->f_ops->close(file));
	free(file);
	if (count != (ssize_t)length)
		return 0;
	for (i = 0; i < length; i++) {
		if (bytes[i] != pattern(i))
			return 0;
	}
	return 1;
}

/*
 * Walks a directory of the volume's bytes and marks the clusters of all it
 * holds, by one copy of the table.  Counts the chains that meet another one
 * and those that go through a free cluster.  Cluster 0 is FAT16's root.
 */
static void
walk_directory(const struct layout *layout, unsigned copy, uint32_t directory, uint8_t *owned, unsigned *shared, unsigned *freed)
{
	const uint8_t *records;
	uint32_t cluster;
	uint32_t data;
	uint32_t first;
	uint32_t link;
	size_t length;
	size_t at;

	data = layout->reserved + 2U * layout->fat_sectors + layout->root_entries * 32U / 512U;
	while (directory < end_marker(layout)) {
		records = image + ((size_t)data + (directory - 2U) * layout->sectors_per_cluster) * 512U;
		length = cluster_size(layout);
		if (directory == 0) {
			records = image + ((size_t)data * 512U - layout->root_entries * 32U);
			length = layout->root_entries * 32U;
		}
		for (at = 0; at < length && records[at] != 0; at += 32U) {
			if (records[at] == 0xe5 || records[at] == '.' || (records[at + 11] & 0x08U) != 0)
				continue;
			first = (uint32_t)records[at + 26] | ((uint32_t)records[at + 27] << 8);
			if (layout->fat32)
				first |= ((uint32_t)records[at + 20] << 16) | ((uint32_t)records[at + 21] << 24);
			if (first == 0)
				continue;
			for (cluster = first; cluster < end_marker(layout); cluster = link) {
				link = table_entry(layout, copy, cluster);
				if (link == 0)
					(*freed)++;
				if (owned[cluster])
					(*shared)++;
				if (link == 0 || owned[cluster])
					break;
				owned[cluster] = 1;
			}
			if (cluster >= end_marker(layout) && (records[at + 11] & 0x10U) != 0)
				walk_directory(layout, copy, first, owned, shared, freed);
		}
		if (directory == 0)
			break;
		directory = table_entry(layout, copy, directory);
		if (directory == 0) {
			(*freed)++;
			break;
		}
	}
}

/* Finds the directory one end of a case is in. */
static struct inode *
cut_directory(int below)
{
	if (below)
		return find(mounted, "sub");
	return mounted->m_root;
}

/* Tells whether a name holds what the case moves. */
static int
holds_moved(const struct cut_case *cut, struct inode *inode, size_t length)
{
	if (!cut->directory)
		return whole(inode, length);
	return inode != NULL && inode->i_type == INODE_DIR && whole(find_in(inode, INNER), length);
}

/* Looks at the volume a cut left, and at what the next use makes of it. */
static void
check_cut(const struct layout *layout, const struct cut_case *cut, struct cut_counts *counts)
{
	static uint8_t other[8192];
	struct io_context context;
	struct inode *old;
	struct inode *new;
	struct file *file;
	uint8_t *owned;
	size_t moved;
	size_t replaced;
	unsigned shared;
	unsigned freed;
	unsigned copy;
	int moved_there;
	int target_old;

	moved = cluster_size(layout) + 1U;
	replaced = 2U * cluster_size(layout) + 1U;
	counts->cuts++;
	shared = 0;
	freed = 0;
	for (copy = 0; copy < 2; copy++) {
		owned = calloc(cluster_total(layout) + 2U, 1U);
		if (owned == NULL)
			must("the owners' memory", ENOMEM);
		walk_directory(layout, copy, layout->fat32 ? 2U : 0U, owned, &shared, &freed);
		free(owned);
	}
	counts->shared += shared != 0;
	counts->freed += freed != 0;

	mounted = mount_volume();
	old = find_in(cut_directory(cut->from_below), cut->from);
	new = find_in(cut_directory(cut->to_below), cut->to);
	moved_there = holds_moved(cut, new, moved);
	if (cut->directory)
		target_old = !moved_there && new != NULL && new->i_type == INODE_DIR && find_in(new, INNER) == NULL;
	else
		target_old = whole(new, replaced);
	counts->target_new += moved_there;
	counts->target_old += target_old;
	if (strchr(cut->order, 'n') != NULL || new != NULL)
		counts->target_bad += !moved_there && !target_old;
	counts->lost += !moved_there && !holds_moved(cut, old, moved);

	/* The old name is written anew, as the next replacement does, unless both names are one record. */
	if (cut->change == CUT_RENAME && !cut->directory && old != NULL && old != new && (moved_there || target_old)) {
		memset(other, 0x5a, sizeof(other));
		memset(&context, 0, sizeof(context));
		file = open_inode(old);
		must("truncate the old name", truncate_file(file, 0));
		if (file->f_ops->pwrite_internal(file, other, 3U * cluster_size(layout), 0, 0, NULL, &context) != (ssize_t)(3U * cluster_size(layout)))
			must("write the old name", EIO);
		must("close", file->f_ops->close(file));
		free(file);
		must("sync", fat_filesystem_type.sync(mounted));
		remount_volume();
		new = find_in(cut_directory(cut->to_below), cut->to);
		counts->damaged += !whole(new, moved_there ? moved : replaced);
	}
	unmount_volume(mounted);
	mounted = NULL;
}

/* Makes the volume of a case, records the change, and cuts it everywhere. */
static void
cut_power(const struct layout *layout, const struct cut_case *cut)
{
	struct componentname from;
	struct componentname to;
	struct cut_counts counts;
	struct inode *below;
	struct inode *source;
	struct inode *target;
	struct file *file;
	const char *at;
	uint8_t *durable;
	char name[16];
	size_t kept_length;
	size_t unit;
	unsigned before;
	unsigned start;
	unsigned end;
	unsigned choice;
	unsigned i;

	/* Makes the names in the order of the case. */
	unit = cluster_size(layout);
	format(layout);
	mounted = mount_volume();
	for (at = cut->order; *at != '\0'; at++) {
		if (*at == 'f') {
			(void)snprintf(name, sizeof(name), "f%u.bin", (unsigned)(at - cut->order));
			(void)make_in(mounted->m_root, name, 0, 0);
		} else if (*at == 'o' && !cut->from_below) {
			source = make_in(mounted->m_root, cut->from, cut->directory, cut->unsynced || cut->change == CUT_GROW_FAILS ? 0U : unit + 1U);
			if (cut->directory)
				(void)make_in(source, INNER, 0, unit + 1U);
		} else if (*at == 'n' && !cut->to_below) {
			(void)make_in(mounted->m_root, cut->to, cut->directory, 2U * unit + 1U);
		}
	}
	below = make_in(mounted->m_root, "sub", 1, 0);
	if (cut->from_below)
		(void)make_in(below, cut->from, cut->directory, cut->unsynced ? 0U : unit + 1U);
	if (cut->to_below && strchr(cut->order, 'n') != NULL)
		(void)make_in(below, cut->to, cut->directory, 2U * unit + 1U);
	must("sync", fat_filesystem_type.sync(mounted));
	remount_volume();

	/* Keeps the volume's tables and first clusters. */
	kept_length = (size_t)(layout->reserved + 2U * layout->fat_sectors + layout->root_entries * 32U / 512U) * 512U + 64U * unit;
	durable = malloc(kept_length);
	if (durable == NULL)
		must("the volume's copy", ENOMEM);
	memcpy(durable, image, kept_length);

	/* Makes the change, and gives back the chain that lost its name. */
	from = component(cut->from);
	to = component(cut->to);
	source = find_in(cut_directory(cut->from_below), cut->from);
	target = find_in(cut_directory(cut->to_below), cut->to);
	event_count = 0;
	recording = 1;
	if (cut->unsynced) {
		file = open_inode(source);
		write_pattern(file, unit + 1U);
		must("close", file->f_ops->close(file));
		free(file);
	}
	if (cut->change == CUT_RENAME) {
		must("rename", mounted->m_root->i_op->rename(cut_directory(cut->from_below), &from, cut_directory(cut->to_below), &to, 0));
		if (target != NULL && target != source)
			target->i_op->reclaim(target);
	} else if (cut->change == CUT_UNLINK) {
		must("unlink", mounted->m_root->i_op->unlink(mounted->m_root, &from));
		source->i_op->reclaim(source);
	} else if (cut->change == CUT_GROW_FAILS) {
		/* The root's first sector, which holds the record: it is written, but the disk says it failed. */
		fail_steps(0, 0, 1);
		failing_sector = layout->reserved + 2U * layout->fat_sectors;
		failing_sector_writes = 1;
		file = open_inode(source);
		check_number("power cut: growth fails", (uint64_t)truncate_file(file, 704), EIO);
		fail_steps(0, 0, 0);
		must("close", file->f_ops->close(file));
		free(file);
	} else {
		file = open_inode(source);
		must("truncate", truncate_file(file, 0));
		must("close", file->f_ops->close(file));
		free(file);
	}
	must("sync", fat_filesystem_type.sync(mounted));
	recording = 0;
	unmount_volume(mounted);
	mounted = NULL;

	/* Any of the writes since the last flush may be on the volume. */
	memset(&counts, 0, sizeof(counts));
	for (start = 0; start < event_count; start = end + 1U) {
		for (end = start; end < event_count && !events[end].flush; end++) {
			if ((events[end].sector + 1U) * 512U > kept_length)
				must("keep the written sector", ENOSPC);
		}
		if (end - start > 10U)
			must("choose among the writes", E2BIG);
		for (choice = start == 0 ? 0U : 1U; choice < 1U << (end - start); choice++) {
			memcpy(image, durable, kept_length);
			for (i = start; i < end; i++) {
				if ((choice & (1U << (i - start))) != 0)
					memcpy(image + events[i].sector * 512U, events[i].bytes, 512U);
			}
			check_cut(layout, cut, &counts);
		}
		for (i = start; i < end; i++)
			memcpy(durable + events[i].sector * 512U, events[i].bytes, 512U);
	}
	free(durable);

	if (verbose) {
		printf("%s %s: %u cuts, shared %u, freed in use %u, target old %u new %u bad %u, moved file lost %u, damaged by the next use %u\n",
		    width, cut->label, counts.cuts, counts.shared, counts.freed, counts.target_old, counts.target_new, counts.target_bad, counts.lost, counts.damaged);
	}
	before = failures;
	check_number("power cut: freed in use", counts.freed, 0);
	check_number("power cut: target", counts.target_bad, 0);
	if (!cut->may_share) {
		check_number("power cut: shared chains", counts.shared, 0);
		check_number("power cut: damaged later", counts.damaged, 0);
	}
	if (!cut->may_lose)
		check_number("power cut: moved file lost", counts.lost, 0);
	if (failures != before)
		printf("  %s\n", cut->label);
}

/* Cuts the power in every case the width can hold. */
static void
test_power_cuts(const struct layout *layout)
{
	size_t n;

	unmount_volume(mounted);
	mounted = NULL;
	for (n = 0; n < sizeof(cut_cases) / sizeof(cut_cases[0]); n++) {
		if (!cut_cases[n].long_names || layout->fat32)
			cut_power(layout, &cut_cases[n]);
	}

	/* The caller takes a mount down. */
	format(layout);
	mounted = mount_volume();
}

/* Runs an operation of the root on a name, and drops the inode it finds. */
static int
root_lookup(const char *name)
{
	struct componentname wanted;
	struct inode *inode;
	int error;

	wanted = component(name);
	inode = NULL;
	error = mounted->m_root->i_op->lookup(mounted->m_root, &wanted, &inode);
	if (error == 0)
		inode_release(inode);
	return error;
}

/* Makes a file or a directory in the root, which is expected to be refused. */
static int
root_make(const char *name, int directory)
{
	struct inode_creation_request request;
	struct componentname wanted;
	struct inode *root;
	struct inode *made;
	int error;

	memset(&request, 0, sizeof(request));
	request.origin = INODE_CREATION_USER;
	request.type = directory ? INODE_DIR : INODE_REG;
	request.mode = 0755;
	wanted = component(name);
	root = mounted->m_root;
	made = NULL;
	if (directory)
		error = root->i_op->mkdir(root, &wanted, &request, &made);
	else
		error = root->i_op->create(root, &wanted, &request, &made);
	if (made != NULL)
		inode_release(made);
	return error;
}

/* Removes a file of the root. */
static int
root_unlink(const char *name)
{
	struct componentname wanted;

	wanted = component(name);
	return mounted->m_root->i_op->unlink(mounted->m_root, &wanted);
}

/* Renames something in the root. */
static int
root_rename(const char *old_name, const char *new_name)
{
	struct componentname from;
	struct componentname to;
	struct inode *root;

	from = component(old_name);
	to = component(new_name);
	root = mounted->m_root;
	return root->i_op->rename(root, &from, root, &to, 0);
}

/* Counts the names a directory lists that are spelled exactly like one. */
static unsigned
listed_in(struct inode *directory, const char *name)
{
	struct dirent entry;
	struct file file;
	unsigned count;
	int end;

	memset(&file, 0, sizeof(file));
	file.f_inode = directory;
	count = 0;
	end = 0;
	for (;;) {
		must("readdir", directory->i_fop->readdir(&file, &entry, &end));
		if (end)
			break;
		if (strcmp(entry.d_name, name) == 0)
			count++;
	}
	return count;
}

/* Counts the names the root lists that are spelled exactly like one. */
static unsigned
listed(const char *name)
{
	return listed_in(mounted->m_root, name);
}

/* Makes a file of the root with the pattern in it. */
static void
make_file(const char *name, size_t length)
{
	struct file *file;

	file = open_file(name, 1);
	write_pattern(file, length);
	close_file(file);
}

/*
 * A name is found in every spelling of its letters, and keeps the one it was
 * made with: by a lookup, a removal and a rename, and as a directory on the way
 * to another name.
 */
static void
test_name_case(const struct layout *layout)
{
	struct componentname from;
	struct componentname wanted;
	struct inode *directory;
	struct inode *inode;
	struct inode *same;
	const char *spelled;

	/* A volume without long names shows every name in lower case. */
	spelled = layout->fat32 ? "Boot.bin" : "boot.bin";
	format(layout);
	mounted = mount_volume();
	make_file("Boot.bin", 100U);

	/* Every spelling is the one file. */
	inode = find(mounted, "Boot.bin");
	check_number("case: lookup, upper", (uint64_t)root_lookup("BOOT.BIN"), 0);
	check_number("case: lookup, lower", (uint64_t)root_lookup("boot.bin"), 0);
	check_number("case: another name", (uint64_t)root_lookup("boo.bin"), ENOENT);
	if (root_lookup("BOOT.BIN") == 0) {
		same = find(mounted, "BOOT.BIN");
		check_number("case: the same file", same == inode, 1);
		inode_release(same);
	}
	inode_release(inode);

	/* Its name is taken in every spelling. */
	check_number("case: create", (uint64_t)root_make("BOOT.BIN", 0), EEXIST);
	check_number("case: mkdir", (uint64_t)root_make("boot.bin", 1), EEXIST);
	check_number("case: listed", listed(spelled), 1);

	/* A rename to another spelling leaves the file under one name, spelled anew. */
	check_number("case: rename to itself", (uint64_t)root_rename("Boot.bin", "BOOT.BIN"), 0);
	check_number("case: after it", stored_size("Boot.bin"), 100U);
	remount_volume();
	if (layout->fat32) {
		check_number("case: old spelling is gone", listed("Boot.bin"), 0);
		spelled = "BOOT.BIN";
	}
	check_number("case: new spelling", listed(spelled), 1);

	/* A rename onto another spelling replaces the file, whose spelling stays. */
	make_file("other.bin", 200U);
	check_number("case: rename over", (uint64_t)root_rename("OTHER.BIN", "bOOT.bin"), 0);
	check_number("case: replaced", stored_size("Boot.bin"), 200U);
	check_number("case: moved away", (uint64_t)stored_name("other.bin"), 0);
	check_number("case: listed after the rename", listed(spelled), 1);

	/* A directory is walked through in another spelling. */
	make_directory("Dir");
	check_number("case: lookup of a directory", (uint64_t)root_lookup("DIR"), 0);
	if (root_lookup("DIR") == 0) {
		directory = find(mounted, "DIR");
		from = component("BOOT.BIN");
		wanted = component("Moved.bin");
		check_number("case: move below", (uint64_t)mounted->m_root->i_op->rename(mounted->m_root, &from, directory, &wanted, 0), 0);
		check_number("case: below", (uint64_t)stored_below("dIR", "MOVED.BIN"), 1);

		/* Its inode names the file by the spelling on the volume. */
		wanted = component("moved.bin");
		must("lookup below", directory->i_op->lookup(directory, &wanted, &inode));
		check_number("case: truncate below", (uint64_t)inode->i_op->truncate(inode, 10), 0);
		inode_release(inode);
		check_number("case: unlink below", (uint64_t)directory->i_op->unlink(directory, &wanted), 0);
		check_number("case: gone below", (uint64_t)stored_below("Dir", "Moved.bin"), 0);
		inode_release(directory);
	}

	/* Letters past ASCII have two cases as well, which only long names keep. */
	if (layout->fat32) {
		make_file("\xc3\x84rger \xce\xa9.bin", 300U);
		check_number("case: not ASCII", (uint64_t)root_lookup("\xc3\xa4RGER \xcf\x89.BIN"), 0);
		check_number("case: another letter", (uint64_t)root_lookup("\xc3\xa5rger \xce\xa9.bin"), ENOENT);
		check_number("case: unlink, not ASCII", (uint64_t)root_unlink("\xc3\xa4rger \xcf\x89.bin"), 0);
	}

	/* A removal takes any spelling. */
	make_file("Last.bin", 100U);
	check_number("case: unlink", (uint64_t)root_unlink("LAST.bin"), 0);
	check_number("case: unlinked", (uint64_t)stored_name("Last.bin"), 0);
}

/*
 * Takes the long name away from a file made "readme.txt", which leaves a
 * record as another system writes a name that fits the short one.
 */
static void
make_short_only(const struct layout *layout)
{
	uint8_t *record;
	size_t offset;
	unsigned found;

	must("sync", fat_filesystem_type.sync(mounted));
	unmount_volume(mounted);
	found = 0;
	for (offset = 32U; offset < (size_t)layout->sectors * 512U; offset += 32U) {
		record = image + offset;
		if (memcmp(record, "README~1TXT", 11) != 0)
			continue;
		memcpy(record, "README  TXT", 11);
		record[-32] = 0xe5;
		found++;
	}
	check_number("short only: made", found, 1);
	mounted = mount_volume();
}

/*
 * A rename that changes only the case of a name gives it the new spelling: of
 * a file that is open, of a directory with an open file in it, of a name that
 * had a short record only, and of one whose new records need a new cluster of
 * the directory.  A FAT12 or FAT16 volume keeps no spelling and changes
 * nothing.
 */
static void
test_name_respelling(const struct layout *layout)
{
	struct componentname from;
	struct componentname to;
	struct inode *folder;
	struct inode *inner;
	struct inode *kept;
	struct file *file;
	char filler[16];
	uint32_t free_before;
	unsigned i;

	/* An open file goes on with its record at the new spelling. */
	format(layout);
	mounted = mount_volume();
	file = open_file("notes.txt", 1);
	write_pattern(file, 100U);
	must("sync", fat_filesystem_type.sync(mounted));
	free_before = free_clusters(layout, 0);
	check_number("respell: open file", (uint64_t)root_rename("notes.txt", "Notes.TXT"), 0);
	check_number("respell: free clusters", free_clusters(layout, 0), free_before);
	write_pattern(file, 300U);
	close_file(file);
	remount_volume();
	check_number("respell: size", stored_size("notes.txt"), 300U);
	check_number("respell: listed", listed(layout->fat32 ? "Notes.TXT" : "notes.txt"), 1);

	/* The old name may be given in any spelling. */
	check_number("respell: from a third spelling", (uint64_t)root_rename("NOTES.txt", "NOTES.TXT"), 0);
	check_number("respell: listed from it", listed(layout->fat32 ? "NOTES.TXT" : "notes.txt"), 1);
	check_number("respell: to the stored spelling", (uint64_t)root_rename("notes.TXT", "NOTES.TXT"), 0);
	check_number("respell: listed still", listed(layout->fat32 ? "NOTES.TXT" : "notes.txt"), 1);

	/* A directory takes the names below it along, open ones too. */
	make_directory("Folder");
	folder = find(mounted, "Folder");
	inner = make_in(folder, "inner.bin", 0, 100U);
	file = open_inode(inner);
	check_number("respell: directory", (uint64_t)root_rename("Folder", "FOLDER"), 0);
	write_pattern(file, 200U);
	close_file(file);
	kept = find_in(folder, "inner.bin");
	check_number("respell: below the directory", kept != NULL, 1);
	if (kept != NULL)
		inode_release(kept);

	/* "Folder" to "FOLDER/." is the same directory under another path. */
	from = component("FOLDER");
	to = component(".");
	check_number("respell: onto its own dot", (uint64_t)mounted->m_root->i_op->rename(mounted->m_root, &from, folder, &to, 0), 0);
	inode_release(folder);
	remount_volume();
	check_number("respell: directory listed", listed(layout->fat32 ? "FOLDER" : "folder"), 1);
	check_number("respell: inner kept", (uint64_t)stored_below("FOLDER", "inner.bin"), 1);
	folder = find(mounted, "FOLDER");
	inner = find_in(folder, "inner.bin");
	check_number("respell: inner size", inner == NULL ? 0U : size_of(inner), 200U);
	if (inner != NULL)
		inode_release(inner);
	inode_release(folder);

	/* The rest is about the records of long names. */
	if (!layout->fat32)
		return;

	/* A name with a short record alone gets long ones. */
	make_file("readme.txt", 100U);
	make_short_only(layout);
	check_number("short only: listed", listed("README.TXT"), 1);
	check_number("short only: respell", (uint64_t)root_rename("README.TXT", "ReadMe.txt"), 0);
	remount_volume();
	check_number("short only: old", listed("README.TXT"), 0);
	check_number("short only: new", listed("ReadMe.txt"), 1);
	check_number("short only: size", stored_size("readme.txt"), 100U);

	/* A directory with no record left takes another cluster for the new name. */
	make_directory("full");
	folder = find(mounted, "full");
	inode_release(make_in(folder, "a rather long name of a file.bin", 0, 100U));
	for (i = 0; i < 5U; i++) {
		(void)snprintf(filler, sizeof(filler), "f%u.bin", i);
		inode_release(make_in(folder, filler, 0, 0));
	}
	free_before = free_clusters(layout, 0);
	from = component("a rather long name of a file.bin");
	to = component("A Rather Long Name Of A File.bin");
	check_number("respell: full directory", (uint64_t)folder->i_op->rename(folder, &from, folder, &to, 0), 0);
	check_number("respell: a cluster more", free_clusters(layout, 0), free_before - 1U);
	inode_release(folder);
	remount_volume();
	folder = find(mounted, "full");
	check_number("respell: long old", listed_in(folder, from.cn_nameptr), 0);
	check_number("respell: long new", listed_in(folder, to.cn_nameptr), 1);
	inner = find_in(folder, to.cn_nameptr);
	check_number("respell: long content", whole(inner, 100U), 1);
	if (inner != NULL)
		inode_release(inner);
	inode_release(folder);
}

/* Checks that both files whose names differ in case alone are as they were made. */
static void
check_twins(const char *what)
{
	check_number(what, stored_size("Twin.bin"), 100U);
	check_number(what, stored_size("twin.bin"), 200U);
	check_number(what, stored_size("free.bin"), 300U);
}

/*
 * A volume another system made can hold two names that differ in case alone.
 * Each is reached by its own spelling, and a third spelling, which could mean
 * either, reaches none: nothing is removed or replaced by it.
 */
static void
test_name_case_twins(const struct layout *layout)
{
	uint8_t *record;
	size_t offset;
	unsigned found;

	/* Only long names keep a spelling. */
	format(layout);
	mounted = mount_volume();
	if (!layout->fat32)
		return;
	make_file("Twin.bin", 100U);
	make_file("swin.bin", 200U);
	make_file("free.bin", 300U);
	must("sync", fat_filesystem_type.sync(mounted));
	unmount_volume(mounted);

	/* The long name swin.bin becomes twin.bin on the volume itself. */
	found = 0;
	for (offset = 0; offset < (size_t)layout->sectors * 512U; offset += 32U) {
		record = image + offset;
		if (record[0] != 0x41 || record[11] != 0x0f || memcmp(record + 1, "s\0w\0i\0n\0", 8) != 0)
			continue;
		record[1] = 't';
		found++;
	}
	check_number("twins: made", found, 1);
	mounted = mount_volume();

	/* Each spelling reaches its own file, wherever it is in the directory. */
	check_twins("twins: sizes");
	check_number("twins: third spelling", (uint64_t)root_lookup("TWIN.BIN"), ENOENT);
	check_number("twins: create", (uint64_t)root_make("TWIN.BIN", 0), EEXIST);
	check_number("twins: mkdir", (uint64_t)root_make("TWIN.BIN", 1), EEXIST);
	check_number("twins: unlink", (uint64_t)root_unlink("TWIN.BIN"), ENOENT);
	check_number("twins: rename of it", (uint64_t)root_rename("TWIN.BIN", "new.bin"), ENOENT);
	check_number("twins: rename to it", (uint64_t)root_rename("free.bin", "TWIN.BIN"), EEXIST);
	check_number("twins: rename of one to it", (uint64_t)root_rename("twin.bin", "TWIN.BIN"), EEXIST);
	check_number("twins: respelling of one as neither", (uint64_t)root_rename("Twin.bin", "TWIN.BIN"), EEXIST);
	check_number("twins: first listed", listed("Twin.bin"), 1);
	check_number("twins: second listed", listed("twin.bin"), 1);
	check_twins("twins: untouched");

	/* A rename onto one replaces that one. */
	check_number("twins: rename over the second", (uint64_t)root_rename("free.bin", "twin.bin"), 0);
	check_number("twins: replaced", stored_size("twin.bin"), 300U);
	check_number("twins: the first stays", stored_size("Twin.bin"), 100U);

	/* So does a removal, and the one that is left is found in every spelling. */
	check_number("twins: unlink the second", (uint64_t)root_unlink("twin.bin"), 0);
	check_number("twins: the first is left", stored_size("Twin.bin"), 100U);
	check_number("twins: found again", stored_size("TWIN.BIN"), 100U);
}

/* The byte the free clusters of a volume hold before the cases that grow files. */
#define STALE 0xeeU

/* The first sector of a volume's clusters. */
static uint32_t
data_start(const struct layout *layout)
{
	return layout->reserved + 2U * layout->fat_sectors + layout->root_entries * 32U / 512U;
}

/* Makes an empty volume whose free clusters hold old bytes, and mounts it. */
static void
format_stale(const struct layout *layout)
{
	uint32_t first;

	if (mounted != NULL)
		unmount_volume(mounted);
	format(layout);
	first = data_start(layout) + (layout->fat32 ? layout->sectors_per_cluster : 0U);
	memset(image + first * 512U, STALE, (size_t)(layout->sectors - first) * 512U);
	mounted = mount_volume();
}

/* Writes bytes at an offset of a file, and answers what the driver did. */
static ssize_t
write_at(struct file *file, const uint8_t *bytes, size_t length, size_t offset)
{
	struct io_context context;

	memset(&context, 0, sizeof(context));
	return file->f_ops->pwrite_internal(file, bytes, length, (off_t)offset, 0, NULL, &context);
}

/* Fills a buffer with the pattern of a file from an offset on. */
static void
fill_pattern(uint8_t *bytes, size_t length, size_t offset)
{
	size_t i;

	for (i = 0; i < length; i++)
		bytes[i] = pattern(offset + i);
}

/* Counts the sectors of files that the recorded writes wrote more than once. */
static unsigned
written_twice(const struct layout *layout)
{
	uint8_t *seen;
	unsigned twice;
	unsigned i;

	seen = calloc(layout->sectors, 1U);
	if (seen == NULL)
		must("the sectors' memory", ENOMEM);
	twice = 0;
	for (i = 0; i < event_count; i++) {
		if (!events[i].flush && events[i].sector >= data_start(layout))
			twice += seen[events[i].sector]++ != 0;
	}
	free(seen);
	return twice;
}

/*
 * Counts what appends of one length cost at two lengths of a file: the
 * requests of the disk, and the entries of the table that are looked up.
 */
static void
growth_cost(const struct layout *layout, const char *name, size_t piece, unsigned requests_most)
{
	static const size_t lengths[] = { 256U * 1024U, 6U * 1024U * 1024U };
	static uint8_t bytes[65536];
	struct file *file;
	uint64_t steps_before;
	uint64_t looks[2];
	size_t offset;
	unsigned requests;
	unsigned twice;
	unsigned n;
	unsigned i;

	file = open_file(name, 1);
	offset = 0;
	for (n = 0; n < 2; n++) {
		for (; offset < lengths[n]; offset += sizeof(bytes)) {
			fill_pattern(bytes, sizeof(bytes), offset);
			check_number("growth: written", (uint64_t)write_at(file, bytes, sizeof(bytes), offset), sizeof(bytes));
		}
		requests = 0;
		twice = 0;
		looks[n] = 0;
		for (i = 0; i < 8; i++) {
			fill_pattern(bytes, piece, offset);
			fail_steps(0, 0, 0);
			event_count = 0;
			recording = 1;
			steps_before = chain_steps;
			check_number("growth: appended", (uint64_t)write_at(file, bytes, piece, offset), piece);
			recording = 0;
			looks[n] += chain_steps - steps_before;
			requests += steps;
			twice += written_twice(layout);
			offset += piece;
		}
		if (verbose) {
			printf("%s: 8 appends of %zu bytes at %zu: %u requests, %u sectors of the file written twice, %llu looks at the table\n",
			    width, piece, lengths[n], requests, twice, (unsigned long long)looks[n]);
		}
		if (requests > requests_most)
			check_number("growth: requests of 8 appends", requests, requests_most);
		check_number("growth: sectors of the file written twice", twice, 0);
		offset = (offset + sizeof(bytes) - 1U) / sizeof(bytes) * sizeof(bytes);
		if (size_of(file->f_inode) != offset)
			must("fill the gap", truncate_file(file, (off_t)offset));
	}

	/* A long file's append looks at no more of the table than a short one's. */
	if (looks[1] > looks[0] + 8U * 16U)
		check_number("growth: looks at the table in a long file", looks[1], looks[0]);
	close_file(file);
}

/* Counts the cost of short and of long appends. */
static void
test_growth_cost(const struct layout *layout)
{
	format_stale(layout);
	growth_cost(layout, "short.bin", 4096, layout->fat32 ? 56U : 48U);
	growth_cost(layout, "long.bin", 65536, layout->fat32 ? 280U : 90U);
}

/* One file of the mixed run, its two opens and what it is to hold. */
struct model {
	const char *name;
	struct file *files[2];
	uint8_t *bytes;
	size_t size;
};

/* The longest file of the mixed run, and its number of steps. */
#define MODEL_MOST	(600U * 1024U)
#define MODEL_STEPS	1500U

/* The next number of a fixed sequence. */
static uint32_t
next_number(uint32_t *state)
{
	*state = *state * 1664525U + 1013904223U;
	return *state >> 8;
}

/* Compares a file with what it is to hold. */
static void
check_model(const char *what, const struct model *model, struct file *file)
{
	static uint8_t bytes[MODEL_MOST];

	check_number(what, size_of(file->f_inode), model->size);
	if (model->size == 0)
		return;
	check_number(what, (uint64_t)file->f_ops->pread(file, bytes, model->size, 0), model->size);
	check_number(what, memcmp(bytes, model->bytes, model->size) != 0, 0);
}

/*
 * Writes, truncates and reads two files in turn, each through two opens, and
 * compares them with copies in memory.  Their clusters lie among each other's,
 * and bad ones lie between the free ones, so that no growth is one run.
 */
static void
test_growth_model(const struct layout *layout)
{
	static uint8_t bytes[40000];
	struct model models[2] = { { .name = "one.bin" }, { .name = "two.bin" } };
	struct model *model;
	struct file *file;
	uint32_t random;
	uint32_t free_before;
	uint32_t held_clusters;
	uint32_t cluster;
	uint8_t *entry;
	size_t length;
	size_t offset;
	size_t unit;
	size_t i;
	unsigned step;
	unsigned before;
	unsigned n;

	format_stale(layout);
	unmount_volume(mounted);
	for (cluster = 8; cluster < cluster_total(layout) + 2U; cluster += 5U) {
		for (n = 0; n < 2; n++) {
			entry = table_bytes(layout, n, cluster);
			entry[0] = 0xf7;
			entry[1] = 0xff;
			if (layout->fat32) {
				entry[2] = 0xff;
				entry[3] = 0x0f;
			}
		}
	}
	mounted = mount_volume();

	unit = cluster_size(layout);
	free_before = free_clusters(layout, 0);
	for (n = 0; n < 2; n++) {
		models[n].files[0] = open_file(models[n].name, 1);
		models[n].files[1] = open_file(models[n].name, 0);
		models[n].bytes = calloc(1, MODEL_MOST);
		if (models[n].bytes == NULL)
			must("the copy's memory", ENOMEM);
	}

	before = failures;
	random = 1;
	for (step = 0; step < MODEL_STEPS && failures == before; step++) {
		model = &models[next_number(&random) % 2U];
		file = model->files[next_number(&random) % 4U == 0];
		length = next_number(&random) % (next_number(&random) % 3U == 0 ? sizeof(bytes) : 3U * unit) + 1U;
		if (next_number(&random) % 2U == 0)
			length = (length + 511U) / 512U * 512U;
		offset = model->size;
		switch (next_number(&random) % 16U) {
		case 0:
			/* Changes the length. */
			offset = next_number(&random) % (model->size + 5U * unit);
			if (next_number(&random) % 2U == 0)
				offset = offset / unit * unit;
			must("model: truncate", truncate_file(file, (off_t)offset));
			if (offset > model->size)
				memset(model->bytes + model->size, 0, offset - model->size);
			model->size = offset;
			continue;
		case 1:
			/* Reads, which takes the place the writes go on from. */
			check_model("model: read", model, file);
			continue;
		case 2:
			/* Leaves a gap. */
			offset += next_number(&random) % (4U * unit);
			break;
		case 3:
		case 4:
			/* Writes over what is there, and past it. */
			offset = next_number(&random) % (model->size + 1U);
			break;
		default:
			break;
		}
		if (offset + length > MODEL_MOST) {
			must("model: empty", truncate_file(file, 0));
			model->size = 0;
			continue;
		}
		for (i = 0; i < length; i++)
			bytes[i] = (uint8_t)next_number(&random);
		check_number("model: written", (uint64_t)write_at(file, bytes, length, offset), length);
		if (offset > model->size)
			memset(model->bytes + model->size, 0, offset - model->size);
		memcpy(model->bytes + offset, bytes, length);
		if (offset + length > model->size)
			model->size = offset + length;
	}
	if (failures != before)
		printf("  model, step %u\n", step);

	/* The next mount reads the same, and no cluster is lost. */
	for (n = 0; n < 2; n++) {
		close_file(models[n].files[0]);
		close_file(models[n].files[1]);
	}
	must("sync", fat_filesystem_type.sync(mounted));
	remount_volume();
	held_clusters = 0;
	for (n = 0; n < 2; n++) {
		file = open_file(models[n].name, 0);
		check_model("model: next mount", &models[n], file);
		close_file(file);
		free(models[n].bytes);
		held_clusters += (uint32_t)((models[n].size + unit - 1U) / unit);
	}
	check_number("model: free clusters", free_clusters(layout, 0), free_before - held_clusters);
	check_number("model: tables differ", memcmp(table_bytes(layout, 0, 0), table_bytes(layout, 1, 0), layout->fat_sectors * 512U) != 0, 0);
}

/*
 * Appends to a file while the disk fails at every step in turn.  The file is
 * then as it was, and the same append works once the disk does.  An append of
 * its own length may come before on a disk that works, which leaves the place
 * the failing one goes on from.
 */
static void
failing_growth(const struct layout *layout, size_t stored_before, size_t appended, size_t length)
{
	static const unsigned counts[] = { 1, 2, 3, 100000 };
	static uint8_t bytes[65536];
	struct file *file;
	uint8_t *kept;
	size_t kept_length;
	size_t unit;
	size_t old_size;
	size_t stored;
	uint32_t wanted_free;
	unsigned before;
	unsigned count;
	unsigned from;
	unsigned done;
	ssize_t written;
	int lands;

	unit = cluster_size(layout);
	format_stale(layout);
	old_size = stored_before + appended;
	prepare(layout, "grow.bin", stored_before);
	unmount_volume(mounted);
	kept_length = data_start(layout) * 512U + 160U * unit;
	kept = malloc(kept_length);
	if (kept == NULL)
		must("the volume's copy", ENOMEM);
	memcpy(kept, image, kept_length);
	wanted_free = free_clusters(layout, 0) + (uint32_t)((stored_before + unit - 1U) / unit);
	wanted_free -= (uint32_t)((old_size + length + unit - 1U) / unit);

	for (count = 0; count < sizeof(counts) / sizeof(counts[0]); count++) {
		for (lands = 0; lands < 2; lands++) {
			done = 0;
			for (from = 1; !done; from++) {
				before = failures;
				memcpy(image, kept, kept_length);
				mounted = mount_volume();
				file = open_file("grow.bin", 0);
				stop_reports = 0;

				if (appended != 0) {
					fill_pattern(bytes, appended, stored_before);
					check_number("failing growth: written before", (uint64_t)write_at(file, bytes, appended, stored_before), appended);
					must("sync", fat_filesystem_type.sync(mounted));
				}
				fill_pattern(bytes, length, old_size);
				fail_steps(from, counts[count], lands);
				written = write_at(file, bytes, length, old_size);
				if (injected == 0)
					done = 1;
				else
					check_number("failing growth: fails", written < 0, 1);
				fail_steps(0, 0, 0);
				if (written < 0) {
					check_number("failing growth: size", size_of(file->f_inode), old_size);
					written = write_at(file, bytes, length, old_size);
				}
				if (counts[count] == 1)
					check_number("failing growth: volume stopped", written == -EROFS, 0);
				check_number("failing growth: stops logged", stop_reports, written == -EROFS);

				/* A volume that takes writes has the whole file, and has lost no cluster. */
				if (written != -EROFS) {
					check_number("failing growth: written again", (uint64_t)written, length);
					(void)file->f_ops->close(file);
					must("sync", fat_filesystem_type.sync(mounted));
					check_number("failing growth: free clusters", free_clusters(layout, 0), wanted_free);
					check_number("failing growth: free clusters, second table", free_clusters(layout, 1), wanted_free);
				} else {
					(void)file->f_ops->close(file);
					(void)fat_filesystem_type.sync(mounted);
				}
				inode_release(file->f_inode);
				free(file);
				unmount_volume(mounted);
				mounted = mount_volume();
				file = open_file("grow.bin", 0);
				stored = old_size;
				if (written > 0)
					stored += length;
				check_number("failing growth: stored size", size_of(file->f_inode), stored);
				check_content("failing growth: stored", file, stored, stored);
				close_file(file);
				unmount_volume(mounted);
				if (failures != before)
					printf("  %zu and %zu, step %u, %u failing, landing %d\n", old_size, length, from, counts[count], lands);
			}
		}
	}
	free(kept);
	mounted = NULL;
}

/* Appends on a failing disk: in a cluster, at the end of one, to nothing, and by several runs. */
static void
test_failing_growth(const struct layout *layout)
{
	size_t unit;

	unit = cluster_size(layout);
	failing_growth(layout, unit + 1U, 0, 2U * unit);
	failing_growth(layout, 2U * unit, 2U * unit, 3U * unit + 700U);
	failing_growth(layout, 0, 0, 2U * unit + 700U);
	if (layout->fat32)
		failing_growth(layout, 1, unit, 40U * unit);

	/* The caller takes a mount down. */
	format(layout);
	mounted = mount_volume();
}

/*
 * Looks at the chain of the only file of a volume that a cut left: it ends,
 * and each cluster past the old ones holds the bytes that were written there,
 * with zeroes after them, and nothing of what it held before.
 */
static void
check_grown_chain(const struct layout *layout, size_t old_size, size_t new_size)
{
	const uint8_t *record;
	const uint8_t *bytes;
	uint32_t cluster;
	size_t offset;
	size_t unit;
	size_t i;
	unsigned copy;
	uint8_t wanted;

	unit = cluster_size(layout);
	record = image + (size_t)(layout->fat32 ? data_start(layout) : data_start(layout) - layout->root_entries * 32U / 512U) * 512U;
	while (record[11] == 0x0f)
		record += 32;
	for (copy = 0; copy < 2; copy++) {
		cluster = (uint32_t)record[26] | ((uint32_t)record[27] << 8);
		for (offset = 0; cluster >= 2U && cluster < end_marker(layout) && offset < new_size + unit; offset += unit) {
			bytes = image + ((size_t)data_start(layout) + (cluster - 2U) * layout->sectors_per_cluster) * 512U;
			for (i = 0; i < unit && offset >= old_size; i++) {
				/* A part of a sector at the end is written after the cluster is linked. */
				if (offset + i >= new_size / 512U * 512U && offset + i < new_size && bytes[i] == 0)
					continue;
				wanted = 0;
				if (offset + i < new_size)
					wanted = pattern(offset + i);
				if (bytes[i] != wanted) {
					check_number("growth cut: byte of a linked cluster", bytes[i], wanted);
					return;
				}
			}
			cluster = table_entry(layout, copy, cluster);
		}
		check_number("growth cut: the chain ends", cluster >= end_marker(layout), 1);
	}
}

/*
 * Cuts the power in an append after every flush, with none, one, all but one
 * and all of the writes that came since.
 */
static void
cut_growth(const struct layout *layout, size_t old_size, size_t length)
{
	static uint8_t bytes[65536];
	struct file *file;
	uint8_t *durable;
	size_t kept_length;
	unsigned before;
	unsigned start;
	unsigned end;
	unsigned count;
	unsigned choice;
	unsigned i;
	int lands;

	format_stale(layout);
	prepare(layout, "GROW.BIN", old_size);
	kept_length = data_start(layout) * 512U + 160U * cluster_size(layout);
	durable = malloc(kept_length);
	if (durable == NULL)
		must("the volume's copy", ENOMEM);
	memcpy(durable, image, kept_length);
	file = open_file("GROW.BIN", 0);
	fill_pattern(bytes, length, old_size);
	event_count = 0;
	recording = 1;
	check_number("growth cut: written", (uint64_t)write_at(file, bytes, length, old_size), length);
	recording = 0;
	close_file(file);

	before = failures;
	for (start = 0; start < event_count; start = end + 1U) {
		end = start;
		while (end < event_count && !events[end].flush)
			end++;
		count = end - start;

		/* The choices are none, all, each write alone and each one left out. */
		for (choice = 0; choice < 2U * count + 2U && failures == before; choice++) {
			memcpy(image, durable, kept_length);
			for (i = 0; i < count; i++) {
				if (choice < 2U)
					lands = choice == 1U;
				else
					lands = ((choice - 2U) / 2U == i) == ((choice & 1U) == 0);
				if (lands)
					memcpy(image + events[start + i].sector * 512U, events[start + i].bytes, 512U);
			}
			check_grown_chain(layout, (old_size + cluster_size(layout) - 1U) / cluster_size(layout) * cluster_size(layout), old_size + length);
		}
		for (i = start; i < end; i++)
			memcpy(durable + events[i].sector * 512U, events[i].bytes, 512U);
	}
	if (failures != before)
		printf("  cut of %zu and %zu\n", old_size, length);
	free(durable);
}

/* Cuts the power in appends of less than a cluster, of a few and of many. */
static void
test_growth_cuts(const struct layout *layout)
{
	size_t unit;

	unit = cluster_size(layout);
	cut_growth(layout, unit, 512U);
	cut_growth(layout, unit + 1U, 4U * unit);
	cut_growth(layout, 2U * unit, 3U * unit + 700U);
	cut_growth(layout, 2U * unit, 40U * unit < 65536U ? 40U * unit : 65536U);
	remount_volume();
}

int
main(int argc, char **argv)
{
	static void (*const cases[])(const struct layout *) = {
		test_shrink,
		test_broken_chain_free,
		test_broken_chain_reserved,
		test_failing_disk,
		test_failing_rename,
		test_rename_put_back_later,
		test_rename_put_back_then_changes,
		test_rename_dotdot_later,
		test_rename_dotdot_stops,
		test_power_cuts,
		test_name_case,
		test_name_respelling,
		test_name_case_twins,
		test_growth_cost,
		test_growth_model,
		test_failing_growth,
		test_growth_cuts,
	};
	size_t i;
	size_t n;

	verbose = argc > 1 && strcmp(argv[1], "-v") == 0;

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
		printf("fat-truncate-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("fat-truncate-host-test: ok\n");
	return 0;
}

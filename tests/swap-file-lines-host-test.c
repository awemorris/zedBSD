/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turns a file into a swap source on the host, over the kernel's own buffer
 * cache and file system, and looks at what becomes of the blocks of others
 * that share a line of the cache with the file's.
 *
 * The harness is volume-host-harness.inc.  The volume holds the files
 * "before", "swap" and "after" next to each other, and neither end of the
 * swap file lies at the beginning of a line, because the partition of the
 * volume begins inside one.  The claim the swap source takes on its blocks is
 * a stub that keeps them from every other writer, as the kernel's does.
 *
 * The rules checked: a swapon that answers success has lost nothing of the
 * files beside the swap file; one that cannot write them fails, and they are
 * still written once the disk works; no line of the swap file stays in the
 * cache; and nothing the cache held of the swap file reaches the disk after
 * the claim, so that a page swapped out is never written over.
 *
 *   neighbors          both files beside have bytes that wait to be written
 *   redirtied          one is written again while the lines are being dropped
 *   write-fails        the disk cannot write one of them
 *   held               a line is in use: at every try, only at the first ones, or
 *                      until the volume is synced
 *   short-memory       the first try is refused memory
 *   next-partition     the next partition's blocks share the last line
 *
 * Build and run it with tests/swap-file-lines-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"

#include <kern/backing-claim.h>
#include <kern/file-backing.h>
#include <kern/swap.h>
#include <kern/swap-source.h>

/* The sectors of a line of the cache. */
#define LINE_SECTORS		(4096U / TEST_SECTOR)

/* The swap file: a header page and fifteen slots. */
#define SWAP_BYTES		(64U * 1024U)
#define SWAP_SECTORS		(SWAP_BYTES / TEST_SECTOR)
#define SWAP_SLOTS		(SWAP_BYTES / 4096U - 1U)

/* The size of each file beside it. */
#define BESIDE_BYTES		8192U

/* The sectors of the disk before the volume, half a line, and those of the next partition that share a line with the volume's last ones. */
#define VOLUME_SHIFT		4U
#define NEXT_SECTORS		4U

/* The bytes written: before the swapon, as it runs, by the swap's owner, and into the swap file's lines. */
#define OLD_BYTE		0x5aU
#define NEW_BYTE		0xc3U
#define LATER_BYTE		0x96U
#define SWAP_BYTE		0x77U
#define STALE_BYTE		0x33U

/* The most tries a swapon may make in these scenarios before it is said never to end. */
#define TEST_DROP_TRIES		16U

static void scenario_neighbors(void);
static void scenario_redirtied(void);
static void scenario_write_fails(void);
static void scenario_held(void);
static void scenario_short_memory(void);
static void scenario_next_partition(void);
static int edge_extents(struct file *file, file_extent_cb callback, void *argument);
static void write_next_partition(void);
static void volume_mount(void);
static void make_files(void);
static struct inode *make_file(const char *name, uint64_t bytes);
static struct inode *find_file(const char *name);
static void fill_file(struct inode *inode, off_t offset, size_t bytes, uint8_t value);
static void file_place(struct inode *inode, uint64_t *first, uint64_t *count);
static int note_extent(uint64_t file_block, uint64_t disk_block, uint32_t count, void *argument);
static void write_header(struct inode *inode);
static int prepare_swap(struct kern_swap_source *source);
static void write_beside(void);
static void write_after_again(void);
static void hold_line(void);
static void hold_line_until_sync(void);
static void release_line(void);
static void expect_byte(uint64_t sector, uint8_t value);
static void expect_dropped(uint64_t first, uint64_t count);
static void check_beside(uint8_t before, uint8_t after);
int __real_buf_invalidate(struct disk *disk, uint64_t block, uint64_t count, unsigned flags);
int __wrap_buf_invalidate(struct disk *disk, uint64_t block, uint64_t count, unsigned flags);
int __wrap_file_open_resolved(const struct path *path, int flags, struct file **result);
ssize_t __wrap_file_pread(struct file *file, void *data, size_t size, off_t offset);
int __wrap_file_close(struct file *file);

/* The three files, and the volume's sector the swap file begins at. */
static struct inode *before_file;
static struct inode *swap_file;
static struct inode *after_file;
static uint64_t swap_first;

/* What runs where the claim has been made, once. */
static void (*during_swap_claim)(void);

/* How many hold the claim. */
static unsigned claim_references;

/* The tries to drop the swap file's lines, the one a held line is let go before (0: none), and whether the first is refused memory. */
static unsigned drop_tries;
static unsigned drop_release_at;
static int drop_nomem;

/* The line of the swap file that is in use. */
static struct buf *held_line;

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "neighbors", scenario_neighbors },
	{ "redirtied", scenario_redirtied },
	{ "write-fails", scenario_write_fails },
	{ "held", scenario_held },
	{ "short-memory", scenario_short_memory },
	{ "next-partition", scenario_next_partition },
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

	/* The volume begins inside a line. */
	partition_shift = VOLUME_SHIFT;
	partition_tail = NEXT_SECTORS;

	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/*
 * What waits to be written beside the swap file reaches the disk, and the
 * swap file's own blocks do not, then or later.
 */
static void
scenario_neighbors(void)
{
	static uint8_t page[4096];
	struct kern_swap_source source;
	uint64_t last_slot;
	unsigned n;

	volume_mount();
	make_files();
	during_swap_claim = write_beside;
	ANSWER(prepare_swap(&source), 0);

	/* No line holds a block of the swap file, and the files beside are on the disk. */
	expect_dropped(swap_first, SWAP_SECTORS);
	check_beside(NEW_BYTE, NEW_BYTE);

	/* What the cache held of the swap file's last page did not go to the disk. */
	last_slot = swap_first + SWAP_SECTORS - LINE_SECTORS;
	for (n = 0; n < LINE_SECTORS; n++)
		CHECK(image[(last_slot + n) * TEST_SECTOR] != STALE_BYTE);

	/*
	 * A page is swapped out while the line it shares with "after" is read
	 * for a write of that file; the file's bytes go to the disk beside the
	 * page, and not over it.
	 */
	fill_file(after_file, 0, TEST_SECTOR, LATER_BYTE);
	kern_memset(page, SWAP_BYTE, sizeof(page));
	CHECK(source.ops->write_page(source.data, SWAP_SLOTS - 1U, page) == 0);
	ANSWER(mount_sync_all(), 0);
	for (n = 0; n < LINE_SECTORS; n++)
		CHECK(image[(last_slot + n) * TEST_SECTOR] == SWAP_BYTE);
	expect_byte(swap_first + SWAP_SECTORS, LATER_BYTE);

	/* The files are whole after the swap file is let go and the volume is mounted again. */
	source.ops->destroy(source.data);
	CHECK(claimed_block == UINT64_MAX);
	inode_release(before_file);
	inode_release(swap_file);
	inode_release(after_file);
	ANSWER(mount_sync_all(), 0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount();
	before_file = find_file("before");
	after_file = find_file("after");
	check_beside(NEW_BYTE, LATER_BYTE);
}

/* A file beside is written once more after the write-back, while the first lines are being dropped. */
static void
scenario_redirtied(void)
{
	struct kern_swap_source source;

	volume_mount();
	make_files();
	during_swap_claim = write_beside;
	during_release = write_after_again;
	ANSWER(prepare_swap(&source), 0);
	CHECK(during_release == NULL);
	CHECK(drop_tries > 1U);
	expect_dropped(swap_first, SWAP_SECTORS);
	check_beside(NEW_BYTE, LATER_BYTE);
	source.ops->destroy(source.data);
}

/* A file beside that cannot be written fails the swapon, and its bytes go on waiting. */
static void
scenario_write_fails(void)
{
	struct kern_swap_source source;

	volume_mount();
	make_files();
	during_swap_claim = write_beside;
	bad_sectors[swap_first - 1U] = 1;
	ANSWER(prepare_swap(&source), EIO);

	/* The file is no swap file, and nobody holds a claim on it. */
	CHECK((swap_file->i_flags & INODE_SWAPFILE) == 0);
	CHECK(claimed_block == UINT64_MAX);
	CHECK(claim_references == 0);

	/* The disk works again: a sync writes what waited, and the swapon succeeds. */
	bad_sectors[swap_first - 1U] = 0;
	ANSWER(mount_sync_all(), 0);
	check_beside(NEW_BYTE, NEW_BYTE);
	ANSWER(prepare_swap(&source), 0);
	CHECK((swap_file->i_flags & INODE_SWAPFILE) != 0);
	source.ops->destroy(source.data);
}

/* A line in use fails the swapon after a few tries, unless it is let go meanwhile. */
static void
scenario_held(void)
{
	struct kern_swap_source source;

	/* In use at every try. */
	volume_mount();
	make_files();
	during_swap_claim = hold_line;
	ANSWER(prepare_swap(&source), EBUSY);
	CHECK(drop_tries > 1U && drop_tries < TEST_DROP_TRIES);
	CHECK((swap_file->i_flags & INODE_SWAPFILE) == 0);
	CHECK(claimed_block == UINT64_MAX);
	CHECK(claim_references == 0);
	release_line();

	/* Let go before the third. */
	during_swap_claim = hold_line;
	drop_tries = 0;
	drop_release_at = 3;
	ANSWER(prepare_swap(&source), 0);
	CHECK(held_line == NULL);
	CHECK((swap_file->i_flags & INODE_SWAPFILE) != 0);
	expect_dropped(swap_first, SWAP_SECTORS);
	source.ops->destroy(source.data);

	/* Let go by the next sync of the volume, as a line its journal pins is. */
	during_swap_claim = hold_line_until_sync;
	drop_release_at = 0;
	ANSWER(prepare_swap(&source), 0);
	CHECK(held_line == NULL);
	source.ops->destroy(source.data);
}

/* A want of memory at the first try does not fail the swapon. */
static void
scenario_short_memory(void)
{
	struct kern_swap_source source;

	volume_mount();
	make_files();
	during_swap_claim = write_beside;
	drop_nomem = 1;
	ANSWER(prepare_swap(&source), 0);
	CHECK(drop_tries > 1U);
	check_beside(NEW_BYTE, NEW_BYTE);
	source.ops->destroy(source.data);
}

/* The next partition's first sectors share a line with the volume's last ones, and are written. */
static void
scenario_next_partition(void)
{
	static struct filesystem_type edged;
	const struct filesystem_type *type;
	struct kern_swap_source source;

	/* The swap file is said to end with the volume. */
	volume_mount();
	make_files();
	type = volume->m_type;
	edged = *type;
	edged.file_extents = edge_extents;
	volume->m_type = &edged;
	during_swap_claim = write_next_partition;
	ANSWER(prepare_swap(&source), 0);
	expect_byte(image_bytes / TEST_SECTOR, NEW_BYTE);
	expect_dropped(image_bytes / TEST_SECTOR - SWAP_SECTORS, SWAP_SECTORS);
	source.ops->destroy(source.data);
	volume->m_type = type;
}

/* Says the blocks of a file are the volume's last. */
static int
edge_extents(
	struct file *file,
	file_extent_cb callback,
	void *argument)
{
	(void)file;
	return callback(0, image_bytes / TEST_SECTOR - SWAP_SECTORS, SWAP_SECTORS, argument);
}

/* Changes the next partition's first sectors in the cache. */
static void
write_next_partition(void)
{
	struct buf *line;
	uint64_t block;

	block = partition_shift + image_bytes / TEST_SECTOR;
	CHECK(block % LINE_SECTORS != 0);
	CHECK(buf_get(volume_disk->d_parent, block, &line) == 0);
	kern_memset((uint8_t *)line->b_data + (size_t)(block - line->b_block) * TEST_SECTOR, NEW_BYTE, (size_t)NEXT_SECTORS * TEST_SECTOR);
	buf_mark_dirty(line);
	buf_release(line);
	CHECK(image[image_bytes] != NEW_BYTE);
}

/* Mounts the volume on /vol. */
static void
volume_mount(void)
{
	struct fat_mount_args args;
	struct path directory;

	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda1";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	ANSWER(mount_at("ufs", &directory, "vol", 0, &args, &volume), 0);
	path_release(&directory);
}

/* Makes the three files next to each other, and looks that the swap file shares a line at each end. */
static void
make_files(void)
{
	uint64_t first;
	uint64_t count;

	/* The swap file's header goes into its first page. */
	before_file = make_file("before", BESIDE_BYTES);
	swap_file = make_file("swap", SWAP_BYTES);
	after_file = make_file("after", BESIDE_BYTES);
	write_header(swap_file);
	ANSWER(mount_sync_all(), 0);

	/* The files follow one another, and lines are split between them. */
	file_place(swap_file, &swap_first, &count);
	CHECK(count == SWAP_SECTORS);
	CHECK((partition_shift + swap_first) % LINE_SECTORS != 0);
	file_place(before_file, &first, &count);
	CHECK(first + count == swap_first);
	file_place(after_file, &first, &count);
	CHECK(first == swap_first + SWAP_SECTORS);
	check_beside(OLD_BYTE, OLD_BYTE);
}

/* Makes a file of the volume, filled with the old byte. */
static struct inode *
make_file(
	const char *name,
	uint64_t bytes)
{
	struct inode_creation_request request;
	struct componentname component;
	struct inode *inode;
	uint64_t offset;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &inode) == 0);
	for (offset = 0; offset < bytes; offset += 4096U)
		fill_file(inode, (off_t)offset, 4096, OLD_BYTE);
	return inode;
}

/* Looks a file of the volume up. */
static struct inode *
find_file(
	const char *name)
{
	struct componentname component;
	struct inode *inode;

	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	CHECK(inode_lookup(volume->m_root, &component, &inode) == 0);
	return inode;
}

/* Writes a file's bytes, a page at most, as one value. */
static void
fill_file(
	struct inode *inode,
	off_t offset,
	size_t bytes,
	uint8_t value)
{
	static uint8_t data[4096];
	struct file file;
	ssize_t count;

	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	kern_memset(data, value, sizeof(data));
	count = file.f_ops->pwrite(&file, data, bytes, offset);
	if (count != (ssize_t)bytes)
		printf("a write answered %d\n", (int)count);
	CHECK(count == (ssize_t)bytes);
}

/* Finds the sectors of a file, which are in one run. */
static void
file_place(
	struct inode *inode,
	uint64_t *first,
	uint64_t *count)
{
	uint64_t run[2];
	struct file file;

	run[0] = 0;
	run[1] = 0;
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	CHECK(file_backing_extents(&file, note_extent, run) == 0);
	*first = run[0];
	*count = run[1];
}

/* Adds a run to the ones before it. */
static int
note_extent(
	uint64_t file_block,
	uint64_t disk_block,
	uint32_t count,
	void *argument)
{
	uint64_t *run;

	run = argument;
	CHECK(file_block == run[1]);
	if (run[1] == 0)
		run[0] = disk_block;
	CHECK(run[0] + run[1] == disk_block);
	run[1] += count;
	return 0;
}

/* Writes the header of a swap file, whose numbers are little-endian. */
static void
write_header(
	struct inode *inode)
{
	static uint8_t data[4096];
	struct file file;
	uint32_t checksum;
	unsigned n;

	kern_memset(data, 0, sizeof(data));
	kern_memcpy(data, "ZEDSWAP2", 8);
	data[8] = 2;
	data[10] = (uint8_t)(KERN_SWAP_HEADER_SIZE & 0xffU);
	data[11] = (uint8_t)(KERN_SWAP_HEADER_SIZE >> 8);
	data[13] = 0x10;
	data[18] = SWAP_BYTES >> 16;
	data[24] = SWAP_SLOTS;
	checksum = swap_header_checksum(data);
	for (n = 0; n < 4; n++)
		data[60 + n] = (uint8_t)(checksum >> (8 * n));
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = inode;
	file.f_ops = inode->i_fop;
	CHECK(file.f_ops->pwrite(&file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
}

/* Turns the swap file into a source, and answers what that answered. */
static int
prepare_swap(
	struct kern_swap_source *source)
{
	struct path path;

	kern_memset(&path, 0, sizeof(path));
	path.p_mount = volume;
	path.p_inode = swap_file;
	return kern_swap_source_prepare_file(&path, 0, source);
}

/* Writes both files beside the swap file, and the swap file's last page, into the cache alone. */
static void
write_beside(void)
{
	static uint8_t data[4096];
	uint64_t last;

	fill_file(before_file, BESIDE_BYTES - TEST_SECTOR, TEST_SECTOR, NEW_BYTE);
	fill_file(after_file, 0, TEST_SECTOR, NEW_BYTE);

	/* The claim keeps a write of the file system's from the swap file, so the lines are changed. */
	kern_memset(data, STALE_BYTE, sizeof(data));
	last = swap_first + SWAP_SECTORS - LINE_SECTORS;
	CHECK(buf_write_delayed(volume_disk, last, LINE_SECTORS, data) == 0);

	/* Nothing of it is on the disk. */
	CHECK(image[(swap_first - 1U) * TEST_SECTOR] == OLD_BYTE);
	CHECK(image[(swap_first + SWAP_SECTORS) * TEST_SECTOR] == OLD_BYTE);
	CHECK(image[last * TEST_SECTOR] == OLD_BYTE);
}

/* Writes the file after the swap file into the cache alone, once more. */
static void
write_after_again(void)
{
	/* The file's bytes from before the drop are on the disk by now. */
	CHECK(image[(swap_first + SWAP_SECTORS) * TEST_SECTOR] == NEW_BYTE);
	fill_file(after_file, 0, TEST_SECTOR, LATER_BYTE);
	CHECK(image[(swap_first + SWAP_SECTORS) * TEST_SECTOR] == NEW_BYTE);
}

/* Holds a line of the swap file. */
static void
hold_line(void)
{
	CHECK(buf_get(volume_disk, swap_first + 2U * LINE_SECTORS, &held_line) == 0);
}

/* Holds a line of the swap file until the volume's pages are next synced. */
static void
hold_line_until_sync(void)
{
	hold_line();
	in_pages = release_line;
}

/* Lets the held line go. */
static void
release_line(void)
{
	buf_release(held_line);
	held_line = NULL;
}

/* Looks that every byte of a sector is on the disk with a value. */
static void
expect_byte(
	uint64_t sector,
	uint8_t value)
{
	size_t n;

	for (n = 0; n < TEST_SECTOR; n++)
		CHECK(image[sector * TEST_SECTOR + n] == value);
}

/*
 * Looks that no line holds a sector of a range, as a change behind the cache
 * is read.  The lines that brings in are dropped again.
 */
static void
expect_dropped(
	uint64_t first,
	uint64_t count)
{
	static uint8_t data[TEST_SECTOR];
	uint64_t sector;
	uint64_t next;

	/* Looks at one sector of each line of the range. */
	sector = first;
	while (sector < first + count) {
		image[sector * TEST_SECTOR + 100U] ^= 0xffU;
		CHECK(buf_read(volume_disk, sector, 1, data) == 0);
		CHECK(data[100] == image[sector * TEST_SECTOR + 100U]);
		image[sector * TEST_SECTOR + 100U] ^= 0xffU;
		next = partition_shift + sector;
		next += LINE_SECTORS - next % LINE_SECTORS;
		sector = next - partition_shift;
	}

	/* Drops the lines the look brought in. */
	CHECK(__real_buf_invalidate(volume_disk, first, count, 0) == 0);
}

/* Looks that the files beside hold a value next to the swap file, on the disk and when they are read. */
static void
check_beside(
	uint8_t before,
	uint8_t after)
{
	static uint8_t data[TEST_SECTOR];
	struct file file;
	size_t n;

	expect_byte(swap_first - 1U, before);
	expect_byte(swap_first + SWAP_SECTORS, after);

	/* The last sector of the one before. */
	kern_memset(&file, 0, sizeof(file));
	file.f_inode = before_file;
	file.f_ops = before_file->i_fop;
	CHECK(file.f_ops->pread(&file, data, sizeof(data), BESIDE_BYTES - TEST_SECTOR) == (ssize_t)sizeof(data));
	for (n = 0; n < sizeof(data); n++)
		CHECK(data[n] == before);

	/* The first sector of the one after. */
	file.f_inode = after_file;
	file.f_ops = after_file->i_fop;
	CHECK(file.f_ops->pread(&file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
	for (n = 0; n < sizeof(data); n++)
		CHECK(data[n] == after);
}

/* Counts the tries to drop the swap file's lines, and does what the scenario wants at one. */
int
__wrap_buf_invalidate(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	unsigned flags)
{
	drop_tries++;
	CHECK(drop_tries < TEST_DROP_TRIES);
	if (drop_tries == drop_release_at)
		release_line();
	if (drop_nomem && drop_tries == 1U)
		return ENOMEM;
	return __real_buf_invalidate(disk, block, count, flags);
}

/* The swapon's open of the file, its read of the header and its close go to the file system's own operations. */
int
__wrap_file_open_resolved(
	const struct path *path,
	int flags,
	struct file **result)
{
	static struct file handle;

	(void)flags;
	kern_memset(&handle, 0, sizeof(handle));
	handle.f_inode = path->p_inode;
	handle.f_ops = path->p_inode->i_fop;
	*result = &handle;
	return 0;
}

ssize_t
__wrap_file_pread(
	struct file *file,
	void *data,
	size_t size,
	off_t offset)
{
	return file->f_ops->pread(file, data, size, offset);
}

int
__wrap_file_close(
	struct file *file)
{
	(void)file;
	return 0;
}

/* Takes a claim, which keeps nothing before it is finalized. */
int
backing_claim_prepare_inode(
	struct inode *inode,
	enum backing_claim_owner owner,
	struct backing_claim **claim)
{
	(void)inode;
	(void)owner;
	CHECK(claim_references == 0);
	claim_references = 1;
	*claim = (struct backing_claim *)&claim_references;
	return 0;
}

/* Keeps the blocks of the swap file for its owner alone, and runs the scenario's part. */
int
backing_claim_finalize_file(
	struct backing_claim *claim,
	struct file *file,
	const struct backing_claim_extent *extents,
	unsigned count)
{
	void (*run)(void);

	(void)claim;
	(void)file;
	CHECK(count == 1);
	claimed_block = partition_shift + extents[0].block;
	claimed_blocks = extents[0].block_count;
	run = during_swap_claim;
	during_swap_claim = NULL;
	if (run != NULL)
		run();
	return 0;
}

/* Adds a holder of the claim. */
void
backing_claim_ref(
	const struct backing_claim *claim)
{
	if (claim == NULL)
		return;
	claim_references++;
}

/* Takes one away, and lets the blocks go with the last. */
void
backing_claim_release(
	struct backing_claim *claim)
{
	if (claim == NULL)
		return;
	CHECK(claim_references != 0);
	claim_references--;
	if (claim_references == 0)
		claimed_block = UINT64_MAX;
}

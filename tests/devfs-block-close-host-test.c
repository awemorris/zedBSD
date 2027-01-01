/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the last close and the reservation of a raw disk (block_close() and
 * block_reserve() of src/kern/dev/devfs.c, cut out by the script) over the
 * kernel's buffer cache and disk layer, on a disk in memory with bad sectors.
 *
 * The claim is this test's: it covers the whole disk from
 * backing_claim_prepare_disk() on, as the kernel's does, and the cache leaves
 * the blocks it covers to their owner.
 *
 *   close-healthy     a close writes the cached bytes and answers 0
 *   close-bad         a close answers EIO for a sector the disk does not take
 *   close-passing     a want of memory fails no close, and the line stays
 *   close-gone        a close on a disk whose medium is gone leaves no line, and
 *                     the log says what was lost
 *   close-gone-mounted  the same with a writable volume leaves the lines to it
 *   close-reader      the close of a reader writes and answers nothing
 *   reserve-writes    a reservation first writes what the same file wrote
 *   reserve-bad       a disk with a bad sector is reserved: the healthy lines are
 *                     written, and the log says what was discarded
 *   reserve-passing   a want of memory refuses the reservation and loses nothing
 *   reserve-mounted   a disk with a writable volume is refused and not written
 *
 * Build and run it with tests/devfs-block-close-host-test.sh.  The last line
 * of a scenario that passes is "NAME: PASS".
 */

#include <kern/vfs.h>
#include <kern/mount.h>
#include <uapi/block.h>
#include <uapi/fcntl.h>

/* The disk holds no volume: the harness gets a file system nothing mounts. */
static int raw_mount(struct mount *mountp);
static const struct filesystem_type raw_type = {
	.fs_name = "raw",
	.mount = raw_mount
};
#define VOLUME_FILESYSTEM	raw_type

#include "volume-host-harness.inc"
#include <kern/backing-claim.h>
#include <kern/buf-direct.h>
#include <kern/io-error.h>

/* The devfs code under test, and the services it calls that the harness has not. */
#define DEVFS_HIGH
static int copied_in(uintptr_t argument, void *result, size_t size);
static int mounted_busy(struct disk *disk);
static int mounted_on(struct disk *disk);
static void count_log(const char *line);
#define copyin			copied_in
#define mount_disk_writable_busy	mounted_busy
#define mount_on_device		mounted_on
#include "block-close.inc"
#undef copyin
#undef mount_disk_writable_busy
#undef mount_on_device

/* The sectors the scenarios write: one to a line, in three lines. */
#define FIRST_SECTOR	8U
#define BAD_SECTOR	64U
#define LAST_SECTOR	128U

/* The claim that is handed out, and whether the disk has a writable volume. */
static uint8_t the_claim;
static int volume_mounted;

/* How many lines of the log say that cached blocks were discarded. */
static unsigned discards_said;

/* How many lines of the log say that a medium that is gone lost cached bytes. */
static unsigned losses_said;

/* The open file of the raw disk, and its information. */
static struct file raw_file;
static struct kern_block_info raw_info;

/* No scenario mounts the disk. */
static int
raw_mount(
	struct mount *mountp)
{
	(void)mountp;
	return EINVAL;
}

/* Copies an ioctl's argument, which is in this program's memory. */
static int
copied_in(
	uintptr_t argument,
	void *result,
	size_t size)
{
	kern_memcpy(result, (const void *)argument, size);

	/* Succeeded. */
	return 0;
}

/* Answers for the writable volumes of a disk. */
static __attribute__((unused)) int
mounted_busy(
	struct disk *disk)
{
	CHECK(disk == volume_disk);

	/* The scenario says whether there is one. */
	if (volume_mounted)
		return EBUSY;

	/* Succeeded: no volume writes it. */
	return 0;
}

/* Answers whether a volume of the disk is mounted, as the kernel does where no scenario says so. */
static __attribute__((unused)) int
mounted_on(
	struct disk *disk)
{
	CHECK(disk == volume_disk);

	/* The scenario says whether there is one. */
	if (volume_mounted)
		return 1;
	return mount_on_device(disk);
}

/* Claims a whole disk. */
int
backing_claim_prepare_disk(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	enum backing_claim_owner owner,
	struct backing_claim **result)
{
	CHECK(disk == volume_disk && owner == BACKING_CLAIM_ADMIN);

	/* A writable volume is refused here too. */
	if (volume_mounted)
		return EBUSY;

	/* The cache writes none of these blocks from here on. */
	claimed_block = block;
	claimed_blocks = count;
	*result = (struct backing_claim *)&the_claim;

	/* Succeeded: the disk is claimed. */
	return 0;
}

/* Ends the claim. */
void
backing_claim_release(
	struct backing_claim *claim)
{
	CHECK(claim == (struct backing_claim *)&the_claim);
	claimed_block = UINT64_MAX;
}

/* Counts the lines of the log that tell of a loss. */
static void
count_log(
	const char *line)
{
	const char *place;

	/* Looks for the words of the discard. */
	place = kern_strstr(line, "are discarded, as it is reserved");
	if (place != NULL)
		discards_said++;

	/* Looks for the words of a lost medium. */
	place = kern_strstr(line, "the medium is gone; bytes of its cache lost: 1024");
	if (place != NULL)
		losses_said++;
}

/* Opens the raw disk with some flags. */
static void
open_raw(
	int flags)
{
	struct disk *disk;

	/* Opens it as devfs does. */
	CHECK(disk_open_by_dev(volume_disk->d_dev, &disk) == 0);
	kern_memset(&raw_file, 0, sizeof(raw_file));
	raw_file.f_data = disk;
	atomic_store_release(&raw_file.f_flags, (unsigned)flags);

	/* Asks for what a reservation has to repeat. */
	kern_memset(&raw_info, 0, sizeof(raw_info));
	raw_info.version = KERN_BLOCK_VERSION;
	raw_info.struct_size = sizeof(raw_info);
	CHECK(disk_block_info(disk, &raw_info) == 0);
	during_log = count_log;
}

/* Fills one sector through the cache, as a write to the node does. */
static void
put_sector(
	uint64_t sector,
	uint8_t value)
{
	uint8_t bytes[TEST_SECTOR];

	kern_memset(bytes, value, sizeof(bytes));
	CHECK(disk_write_delayed(volume_disk, sector, 1, bytes) == 0);
}

/* Reads the first byte of a sector as the disk has it. */
static uint8_t
on_disk(
	uint64_t sector)
{
	return image[sector * TEST_SECTOR];
}

/* A close writes the cached bytes and answers 0. */
static void
close_healthy(
	void)
{
	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x11);
	CHECK(on_disk(FIRST_SECTOR) == 0);

	ANSWER(block_close(&raw_file), 0);
	CHECK(on_disk(FIRST_SECTOR) == 0x11);
	CHECK(raw_file.f_data == NULL);
}

/* A close answers the error of a sector the disk does not take. */
static void
close_bad(
	void)
{
	unsigned opens;

	opens = volume_disk->d_open_count;
	open_raw(O_WRONLY);
	bad_sectors[BAD_SECTOR] = 1;
	put_sector(BAD_SECTOR, 0x22);
	put_sector(LAST_SECTOR, 0x23);

	/* The file is closed all the same, and the other line is on the disk. */
	ANSWER(block_close(&raw_file), EIO);
	CHECK(raw_file.f_data == NULL);
	CHECK(volume_disk->d_open_count == opens);
	CHECK(on_disk(LAST_SECTOR) == 0x23);

	/* The flusher still has the line, for a disk that takes it later. */
	CHECK(buf_dirty_lines(volume_disk) == 1);
	bad_sectors[BAD_SECTOR] = 0;
	CHECK(buf_sync(volume_disk) == 0);
	CHECK(on_disk(BAD_SECTOR) == 0x22);
}

/* A want of memory fails no close, and the line stays. */
static void
close_passing(
	void)
{
	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x33);
	write_error = ENOMEM;

	ANSWER(block_close(&raw_file), 0);
	CHECK(buf_dirty_lines(volume_disk) == 1);
}

/* A close on a disk whose medium is gone leaves no line, and the log says what was lost. */
static void
close_gone(
	void)
{
	struct bufcache_stats stats;

	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x35);
	put_sector(LAST_SECTOR, 0x36);
	disk_media_revoke(volume_disk);

	/* The writer learns that its bytes are not on the disk. */
	ANSWER(block_close(&raw_file), ENXIO);
	CHECK(raw_file.f_data == NULL);
	CHECK(write_requests == 0);

	/* Nothing waits for the disk any more. */
	buf_get_stats(&stats);
	CHECK(stats.dirty_bytes == 0);
	CHECK(losses_said == 1);
}

/* A writable volume of a disk whose medium is gone keeps its lines until its unmount. */
static void
close_gone_mounted(
	void)
{
	struct bufcache_stats stats;

	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x37);
	volume_mounted = 1;
	disk_media_revoke(volume_disk);

	ANSWER(block_close(&raw_file), ENXIO);
	buf_get_stats(&stats);
	CHECK(stats.dirty_bytes != 0);
	CHECK(losses_said == 0);
}

/* The close of a reader writes and answers nothing. */
static void
close_reader(
	void)
{
	open_raw(O_RDONLY);
	put_sector(FIRST_SECTOR, 0x44);
	write_error = EIO;

	ANSWER(block_close(&raw_file), 0);
	CHECK(write_requests == 0);
}

/* A reservation first writes what the same file wrote. */
static void
reserve_writes(
	void)
{
	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x55);

	ANSWER(block_reserve(&raw_file, (uintptr_t)&raw_info), 0);
	CHECK(on_disk(FIRST_SECTOR) == 0x55);
	CHECK(buf_dirty_lines(volume_disk) == 0);
	CHECK(discards_said == 0);
	CHECK(raw_file.f_block_claim != NULL);

	/* The close ends the reservation. */
	ANSWER(block_close(&raw_file), 0);
	CHECK(claimed_block == UINT64_MAX);
}

/* A disk with a bad sector is reserved, and the log says what was discarded. */
static void
reserve_bad(
	void)
{
	open_raw(O_RDWR);
	bad_sectors[BAD_SECTOR] = 1;
	put_sector(FIRST_SECTOR, 0x61);
	put_sector(BAD_SECTOR, 0x62);
	put_sector(LAST_SECTOR, 0x63);

	ANSWER(block_reserve(&raw_file, (uintptr_t)&raw_info), 0);
	CHECK(on_disk(FIRST_SECTOR) == 0x61);
	CHECK(on_disk(LAST_SECTOR) == 0x63);
	CHECK(buf_dirty_lines(volume_disk) == 0);
	CHECK(discards_said == 1);

	/* The bytes given up do not come back once the disk takes them. */
	ANSWER(block_close(&raw_file), 0);
	bad_sectors[BAD_SECTOR] = 0;
	CHECK(buf_sync(volume_disk) == 0);
	CHECK(on_disk(BAD_SECTOR) == 0);
}

/* A want of memory refuses the reservation and loses nothing. */
static void
reserve_passing(
	void)
{
	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x71);
	write_error = ENOMEM;

	ANSWER(block_reserve(&raw_file, (uintptr_t)&raw_info), ENOMEM);
	CHECK(raw_file.f_block_claim == NULL);
	CHECK(claimed_block == UINT64_MAX);
	CHECK(buf_dirty_lines(volume_disk) == 1);

	/* The next try finds the memory. */
	write_error = 0;
	ANSWER(block_reserve(&raw_file, (uintptr_t)&raw_info), 0);
	CHECK(on_disk(FIRST_SECTOR) == 0x71);
	CHECK(discards_said == 0);
}

/* A disk with a writable volume is refused and not written. */
static void
reserve_mounted(
	void)
{
	open_raw(O_RDWR);
	put_sector(FIRST_SECTOR, 0x81);
	volume_mounted = 1;

	ANSWER(block_reserve(&raw_file, (uintptr_t)&raw_info), EBUSY);
	CHECK(write_requests == 0);
	CHECK(buf_dirty_lines(volume_disk) == 1);
}

/* The scenarios, in the order they run. */
static const struct scenario scenarios[] = {
	{ "close-healthy", close_healthy },
	{ "close-bad", close_bad },
	{ "close-passing", close_passing },
	{ "close-gone", close_gone },
	{ "close-gone-mounted", close_gone_mounted },
	{ "close-reader", close_reader },
	{ "reserve-writes", reserve_writes },
	{ "reserve-bad", reserve_bad },
	{ "reserve-passing", reserve_passing },
	{ "reserve-mounted", reserve_mounted }
};

int
main(
	int argc,
	char **argv)
{
	return run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
}

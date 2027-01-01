/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A truncate cut short by a power cut or a failure, on a volume with the
 * batched journal.
 *
 * The writes and flushes of a truncate are recorded, and images of the disk
 * are made from them: at every flush, after every write, and with a random
 * part of the writes after a flush.  Each image is mounted again.  The file
 * has to have the size before or the size asked; the bytes up to it have to
 * be those before (past the size asked, a file that kept the old size may
 * read zeroes, which its blocks were given before the size was recorded);
 * fsck has to find nothing; and a file that has the size asked, grown back to
 * the old size, has to read zeroes past the size asked.
 *
 * The other scenarios inject one failure into a truncate, or cut it where the
 * new size is recorded and the block the new end falls in is not yet cleared,
 * and then grow the file in each of the ways it can be grown.  Some leave
 * blocks past the ends of files, and check that the next mount finds them and
 * that it lets the files go again at its end, however the mount ends.
 *
 * Build and run it with tests/ufs-truncate-crash-host-test.sh.  A scenario is
 * named on its own; it ends with "NAME: PASS".
 */

#include "volume-host-harness.inc"
#include "volume-host-vm-resize.inc"
#include "ufs-ordered.h"
#include "ufs-truncate-crash-shim.h"

#include <kern/readahead.h>
#include <libc/time.h>
#include <uapi/snapshot.h>

extern char *getenv(const char *);
extern int snprintf(char *, size_t, const char *, ...);
extern long write(int, const void *, unsigned long);
extern int system(const char *);

/* The bytes of a page, and of a block of the plain volume. */
#define PAGE	4096U
#define BLOCK	8192U

/* The byte of the superblock, on the volume, that marks it clean. */
#define SUPERBLOCK_CLEAN	(65536U + 209U)

/* The most writes and flushes one recording holds. */
#define RECORD_WRITES	16384U
#define RECORD_FLUSHES	2048U

/* The most write prefixes checked, and the random subsets after each flush. */
#define PREFIX_POINTS	200U
#define SUBSETS		20U

/* Asks one table for the first pages of a range, from the whole range skipped. */
#define STRETCH(runs, count, sector, sectors)	do { \
		skip = (sectors); \
		length = 0; \
		ufs_ordered_unwritten_stretch((runs), (count), (sector), (sectors), &skip, &length); \
	} while (0)

/* The most requests to read ahead one scenario keeps. */
#define PREFETCH_REQUESTS	64U

/* The sectors added past the volume for the area a snapshot keeps its records in. */
#define SNAPSHOT_ROOM	2046U

/* One write the disk took while the recording ran: where, how much and what. */
struct record {
	size_t at;
	size_t bytes;
	uint8_t *data;
};

/* The writes recorded, in the order the disk took them. */
static struct record records[RECORD_WRITES];
static unsigned record_count;

/* The number of writes recorded before each flush. */
static unsigned flush_at[RECORD_FLUSHES];
static unsigned flush_count;

/* Set while the writes are recorded. */
static int recording;

/*
 * The empty volume the first mount found, the image a scenario starts from,
 * the one the recording started from, and the one a check crafts.
 */
static uint8_t *empty_image;
static uint8_t *base_image;
static uint8_t *start_image;
static uint8_t *crafted;

/* The operations of the truncate that ended, counted while it is recorded. */
static unsigned operation_ends;

/* Set to make every read fail once the first operation of a truncate has ended. */
static int fail_reads_after_first;

/* The reclaim worker of the mount in service. */
static void (*reclaim_entry)(void *);
static void *reclaim_argument;

/* How many images were checked. */
static unsigned images_checked;

/* The bytes from the start of the checked file that are a hole (0 for a file written from its start). */
static off_t hole_bytes;

/* What the failure of a scenario's reads and writes of one block is aimed at. */
static uint64_t tail_sector;

/* Whether buf_direct_begin() is to answer EBUSY once. */
static int direct_busy_once;

/* Set to refuse the next write of a line the journal pins. */
static int pinned_refuse_once;

/* The sectors the file system asked to have read ahead, while they are kept. */
static int prefetch_kept;
static unsigned prefetch_requests;
static uint64_t prefetch_sector[PREFETCH_REQUESTS];
static uint64_t prefetch_sectors[PREFETCH_REQUESTS];

/* Set once a revoked unmount has thrown the pages away, and what it found then. */
static unsigned discarded;
static int discard_worker_exited;
static unsigned discard_tails;

/* The fsck script's inputs. */
static const char *fsck_program;
static const char *dump_path;

int __real_buf_direct_begin(struct disk *disk, uint64_t block, uint32_t count, struct buf_direct *direct);
int __wrap_buf_direct_begin(struct disk *disk, uint64_t block, uint32_t count, struct buf_direct *direct);
int __real_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
int __wrap_buf_write_pinned(struct disk *disk, uint64_t block, uint32_t count, const void *data, uint64_t pin);
uint32_t __real_buf_prefetch(struct disk *disk, uint64_t block, uint32_t count);
uint32_t __wrap_buf_prefetch(struct disk *disk, uint64_t block, uint32_t count);

static void scenario_c1(void);
static void scenario_c2(void);
static void scenario_c3(void);
static void scenario_c5(void);
static void scenario_c7(void);
static void scenario_c9(void);
static void scenario_c10(void);
static void scenario_c14(void);
static void scenario_rollback(void);
static void scenario_unwritten_read(void);
static void unwritten_before_commit(void);
static void unwritten_after_failures(void);
static void unwritten_partly_written(void);
static void unwritten_beside_written(void);
static void allocate_blocks(struct inode *file, unsigned blocks, uint64_t *sector);
static void read_zeroes(struct inode *file, off_t at, size_t bytes);
static void check_hole(struct inode *file, off_t at, uint64_t length);
static void scenario_c11(void);
static void scenario_c13(void);
static void scenario_map(void);
static void map_stretches(void);
static void scenario_tail_find(void);
static void scenario_tail_many(void);
static void scenario_tail_unmount(void);
static void scenario_tail_revoked(void);
static void scenario_tail_unlinked(void);
static void scenario_tail_failed(void);
static void scenario_c4(void);
static void scenario_c6(void);
static void scenario_c16_memory(void);
static void scenario_c16_broken(void);
static void scenario_c16_stopped(void);
static void scenario_orphans(void);
static void scenario_tail_time(void);
static void record_request(const struct bio *bio, int error);
static void commit_after_operation(void);
static void start_recording(struct inode *file);
static void stop_recording(void);
static void check_crashes(const char *name, off_t old_size, off_t new_size);
static void apply_records(unsigned count);
static void apply_one(unsigned index);
static void check_image(off_t old_size, off_t new_size);
static void load_image(const uint8_t *from);
static void mount_volume(unsigned flags);
static void unmount_volume(void);
static void fsck_image(void);
static void dump(const char *path);
static struct inode *make_file(const char *name, off_t bytes);
static struct inode *find_file(const char *name);
static void truncate_to(struct inode *file, off_t size, int wanted);
static void check_zeroes(struct inode *file, off_t from, off_t to);
static void check_pattern(struct inode *file, off_t from, off_t to);
static uint8_t pattern_at(off_t at);
static void cut_leaving_blocks(struct inode *file, off_t size, unsigned level);
static struct inode *make_sparse(const char *name, const unsigned *blocks, unsigned count);
static void make_tail_file(const char *name);
static unsigned tails_held(uint64_t *lost);
static void revoked_unmount(unsigned held);
static void mount_second(const char *name, off_t bytes);
static void run_worker(void);
static void unmount_held(void);
static uint64_t blocks_of(struct inode *file);
static void commit_after_step(void);
static void grow_and_check(const char *name, off_t new_size, off_t old_size);
static void one_crash_run(const char *name, off_t old_size, off_t new_size);
static void sector_of(struct inode *file, off_t offset, uint64_t *sector);
static void snapshot_area(uint32_t end, uint32_t records);
static void cut_uncleared(off_t new_size, uint64_t sector);
static void check_append_image(off_t old_size, off_t new_size);
static int written_over(uint64_t sector);
static void snapshot_command(uint32_t command);
static uint32_t area_digest(const uint8_t *bytes);
static void area_put(uint8_t *bytes, uint64_t value, unsigned length);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "c1", scenario_c1 },
	{ "c2", scenario_c2 },
	{ "c3", scenario_c3 },
	{ "c5", scenario_c5 },
	{ "c7", scenario_c7 },
	{ "c9", scenario_c9 },
	{ "c10", scenario_c10 },
	{ "c14", scenario_c14 },
	{ "rollback", scenario_rollback },
	{ "unwritten-read", scenario_unwritten_read },
	{ "c11", scenario_c11 },
	{ "c13", scenario_c13 },
	{ "map", scenario_map },
	{ "tail-find", scenario_tail_find },
	{ "tail-many", scenario_tail_many },
	{ "tail-unmount", scenario_tail_unmount },
	{ "tail-revoked", scenario_tail_revoked },
	{ "tail-unlinked", scenario_tail_unlinked },
	{ "tail-failed", scenario_tail_failed },
	{ "c4", scenario_c4 },
	{ "c6", scenario_c6 },
	{ "c16-memory", scenario_c16_memory },
	{ "c16-broken", scenario_c16_broken },
	{ "c16-stopped", scenario_c16_stopped },
	{ "orphans", scenario_orphans },
	{ "tail-time", scenario_tail_time }
};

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

/* Refuses one write of a pinned line when a scenario asks for it. */
int
__wrap_buf_write_pinned(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	const void *data,
	uint64_t pin)
{
	int error;

	if (pinned_refuse_once) {
		pinned_refuse_once = 0;
		return EIO;
	}

	error = __real_buf_write_pinned(disk, block, count, data, pin);
	return error;
}

/* Keeps what is asked to be read ahead, and answers that all of it was taken. */
uint32_t
__wrap_buf_prefetch(
	struct disk *disk,
	uint64_t block,
	uint32_t count)
{
	uint64_t per_block;
	uint32_t queued;

	if (prefetch_kept) {
		CHECK(prefetch_requests < PREFETCH_REQUESTS);
		per_block = disk->d_block_size / TEST_SECTOR;
		prefetch_sector[prefetch_requests] = block * per_block;
		prefetch_sectors[prefetch_requests] = count * per_block;
		prefetch_requests++;
		return count;
	}

	queued = __real_buf_prefetch(disk, block, count);
	return queued;
}

/* Answers EBUSY for one direct write when a scenario asks for it. */
int
__wrap_buf_direct_begin(
	struct disk *disk,
	uint64_t block,
	uint32_t count,
	struct buf_direct *direct)
{
	int error;

	/* The one refused write. */
	if (direct_busy_once) {
		direct_busy_once = 0;
		return EBUSY;
	}

	error = __real_buf_direct_begin(disk, block, count, direct);
	return error;
}

/*
 * The calls a revoked unmount makes on the page cache, the write-back and the
 * read-ahead, none of which this harness has.  Where the pages are thrown
 * away, the file system has given up its mount and is not torn down yet.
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

	/* The worker has ended, and holds no file. */
	test_tails(mountp, &count, &running, &lost);
	discarded++;
	discard_worker_exited = worker_end == NULL;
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
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* Scenario C1: a large file cut short to a few bytes, step by step. */
static void
scenario_c1(
	void)
{
	one_crash_run("c1", (off_t)2560 * BLOCK, 5000);
}

/* Scenario C2: a large file cut to nothing and to the edges of an indirect block. */
static void
scenario_c2(
	void)
{
	static const off_t targets[] = {
		0,
		(off_t)(12 + 1024) * BLOCK,
		(off_t)(12 + 1024 - 1) * BLOCK,
		(off_t)(12 + 1024 + 1) * BLOCK,
		(off_t)(12 + 500) * BLOCK + 1234
	};
	unsigned n;

	/* Each target starts from a volume of its own. */
	for (n = 0; n < sizeof(targets) / sizeof(targets[0]); n++) {
		if (empty_image != NULL)
			load_image(empty_image);
		one_crash_run("c2", (off_t)2560 * BLOCK, targets[n]);
	}
}

/* Scenario C3: a sparse file, a hole at its start and data far in. */
static void
scenario_c3(
	void)
{
	static uint8_t data[BLOCK];
	struct file open_file;
	struct inode *file;
	off_t deep;
	off_t at;
	size_t n;

	/* The start of the file is left a hole; data sits far past the double indirect. */
	deep = (off_t)(12 + 1024 + 7) * BLOCK;
	hole_bytes = deep;
	mount_volume(0);
	file = make_file("big", 0);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = deep; at < deep + 20 * (off_t)BLOCK; at += BLOCK) {
		for (n = 0; n < BLOCK; n++)
			data[n] = pattern_at(at + (off_t)n);
		CHECK(open_file.f_ops->pwrite(&open_file, data, BLOCK, at) == (ssize_t)BLOCK);
	}
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	/* The cut into the hole. */
	mount_volume(0);
	file = find_file("big");
	start_recording(file);
	truncate_to(file, 5000, 0);
	CHECK(mount_sync_all() == 0);
	stop_recording();
	inode_release(file);
	unmount_volume();
	check_crashes("big", deep + 20 * (off_t)BLOCK, 5000);
}

/*
 * Scenario C5: the indirect blocks cannot be read once the new size is
 * recorded.  The truncate answers success, and growing the file again reads
 * zeroes.
 */
static void
scenario_c5(
	void)
{
	struct inode *file;
	off_t old_size;
	uint64_t lost;

	old_size = (off_t)2560 * BLOCK;
	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* Every read after the first step fails. */
	mount_volume(0);
	file = find_file("big");
	watched_lock = &file->i_lock;
	operation_ends = 0;
	after_operation = commit_after_operation;
	fail_reads_after_first = 1;
	truncate_to(file, 5000, 0);
	after_operation = NULL;
	watched_lock = NULL;
	fail_reads_after_first = 0;
	read_error = 0;
	CHECK(file->i_size == 5000);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	fsck_image();

	/* The next mount's worker frees them; read back and grown, the rest reads zeroes. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	run_worker();
	CHECK(tails_held(&lost) == 0U);
	file = find_file("big");
	CHECK(file->i_size == 5000);
	CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
	truncate_to(file, old_size, 0);
	check_zeroes(file, 5000, 5000 + 8 * (off_t)BLOCK);
	check_zeroes(file, old_size - 8 * (off_t)BLOCK, old_size);
	inode_release(file);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * Scenario C7: a volume with a snapshot whose records run out at every point of
 * a truncate.  Whether the truncate answers success or an error, the volume is
 * never stopped: once the snapshot is gone it takes writes and commits them.
 */
static void
scenario_c7(
	void)
{
	static uint8_t data[100];
	struct file open_file;
	struct inode *file;
	struct inode *other;
	off_t old_size;
	off_t new_size;
	off_t size;
	uint32_t records;
	uint32_t used;
	uint32_t end;
	unsigned refused;
	int error;

	/* Room past the volume, which the locator of the area is written into. */
	end = (uint32_t)(image_bytes / TEST_SECTOR);
	image_bytes += (size_t)SNAPSHOT_ROOM * TEST_SECTOR;
	volume_disk->d_block_count = image_bytes / disk_sector_size;

	old_size = (off_t)(12 + 1024 + 20) * BLOCK;
	new_size = 5000;
	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	other = make_file("other", 100);
	inode_release(other);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	/* The records a truncate with room for all of them takes. */
	snapshot_area(end, (SNAPSHOT_ROOM - 2U) / 2U);
	mount_volume(0);
	file = find_file("big");
	snapshot_command(KERN_SNAPSHOT_CREATE);
	truncate_to(file, new_size, 0);
	used = 0;
	kern_memcpy(&used, image + (size_t)(end + 1U) * TEST_SECTOR + 12U, sizeof(used));
	CHECK(used > 0 && used < (SNAPSHOT_ROOM - 2U) / 2U);
	snapshot_command(KERN_SNAPSHOT_DELETE);
	inode_release(file);
	unmount_volume();

	/* The same truncate, with room for each number of records up to that. */
	refused = 0;
	for (records = 1; records <= used + 1U; records++) {
		load_image(base_image);
		snapshot_area(end, records);
		mount_volume(0);
		file = find_file("big");
		snapshot_command(KERN_SNAPSHOT_CREATE);
		error = inode_truncate_limited_cred(file, new_size, UINT64_MAX, NULL, NULL);
		size = error == 0 ? new_size : old_size;
		CHECK(file->i_size == size);
		if (error != 0)
			refused++;
		snapshot_command(KERN_SNAPSHOT_DELETE);

		/* The volume was not stopped. */
		other = find_file("other");
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = other;
		open_file.f_ops = other->i_fop;
		kern_memset(data, 0x2d, sizeof(data));
		CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), 8000) == (ssize_t)sizeof(data));
		CHECK(mount_sync_all() == 0);
		inode_release(other);
		inode_release(file);
		unmount_volume();
		fsck_image();

		/* The file is the one before or the one asked, and grows back with zeroes. */
		mount_volume(0);
		file = find_file("big");
		CHECK(file->i_size == size);
		if (error != 0) {
			check_pattern(file, 0, 8 * (off_t)BLOCK);
			check_pattern(file, old_size - 8 * (off_t)BLOCK, old_size);
		} else {
			check_pattern(file, 0, new_size);
			truncate_to(file, old_size, 0);
			check_zeroes(file, new_size, new_size + 3 * (off_t)BLOCK);
		}
		inode_release(file);
		unmount_volume();
	}
	printf("c7: %u records, %u truncates refused\n", used, refused);
}

/*
 * Scenario C9: the commit that records the new size reaches the disk and the
 * zeroes over the end of the last block do not (or only part of them do).
 */
static void
scenario_c9(
	void)
{
	static const off_t tails[] = { 1000, 5000, 4096 };
	struct inode *file;
	off_t old_size;
	off_t new_size;
	off_t block_start;
	uint64_t sector;
	unsigned n;
	unsigned part;
	unsigned way;
	unsigned index;
	size_t first;
	size_t end;

	old_size = 12 * (off_t)BLOCK;
	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	for (n = 0; n < sizeof(tails) / sizeof(tails[0]); n++) {
		new_size = 10 * (off_t)BLOCK + tails[n];
		load_image(base_image);
		mount_volume(0);
		file = find_file("big");
		block_start = 10 * (off_t)BLOCK;
		sector_of(file, block_start, &sector);
		start_recording(file);
		truncate_to(file, new_size, 0);
		CHECK(mount_sync_all() == 0);
		stop_recording();
		inode_release(file);
		unmount_volume();

		/* The block's bytes past the size: none of its writes (part 0), or its first half. */
		for (part = 0; part < 2U; part++) {
			for (way = 0; way < 6U; way++) {
				kern_memcpy(image, start_image, image_bytes);
				first = (size_t)sector * TEST_SECTOR;
				end = first + BLOCK;
				for (index = 0; index < record_count; index++) {
					if (records[index].at < end && records[index].at + records[index].bytes > first) {
						if (part != 0U && records[index].bytes > TEST_SECTOR) {
							kern_memcpy(image + records[index].at, records[index].data,
							    records[index].bytes / 2U);
						}
						continue;
					}
					apply_one(index);
				}
				kern_memcpy(crafted, image, image_bytes);

				mount_volume(way == 4U ? MOUNT_READ_ONLY : 0U);
				file = find_file("big");
				CHECK(file->i_size == new_size);

				/* Reading shows the new size, and nothing after it. */
				if (way == 3U || way == 4U)
					check_pattern(file, 0, new_size);
				if (way == 3U || way == 4U || way == 5U) {
					inode_release(file);
					unmount_volume();
					mount_volume(0);
					file = find_file("big");
				}

				/* Grows the file in one of the ways and reads what shows. */
				if (way == 1U) {
					struct file open_file;
					static uint8_t data[100];
					off_t hole = new_size + 3 * (off_t)BLOCK + 100;

					kern_memset(&open_file, 0, sizeof(open_file));
					open_file.f_inode = file;
					open_file.f_ops = file->i_fop;
					kern_memset(data, 0x5a, sizeof(data));
					CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), hole) == (ssize_t)sizeof(data));
					check_zeroes(file, new_size, hole);
				} else if (way == 2U) {
					struct file open_file;
					static uint8_t data[100];
					static uint8_t back[100];

					kern_memset(&open_file, 0, sizeof(open_file));
					open_file.f_inode = file;
					open_file.f_ops = file->i_fop;
					kern_memset(data, 0x6b, sizeof(data));
					CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), new_size) == (ssize_t)sizeof(data));
					CHECK(open_file.f_ops->pread(&open_file, back, sizeof(back), new_size) == (ssize_t)sizeof(back));
					CHECK(kern_memcmp(back, data, sizeof(data)) == 0);
					truncate_to(file, old_size, 0);
					check_zeroes(file, new_size + 100, old_size);
				} else {
					truncate_to(file, old_size, 0);
					check_zeroes(file, new_size, old_size);
				}
				inode_release(file);
				unmount_volume();
				images_checked++;
			}
		}
	}
	printf("c9: %u images\n", images_checked);
}

/*
 * Scenario C10: a file cut short without its last block cleared gets 100 bytes
 * appended, and power is cut at every point of the append.  What shows past the
 * new size is the bytes appended or zeroes.
 */
static void
scenario_c10(
	void)
{
	static const off_t tails[] = { 1000, 5000, 4096 };
	static uint8_t data[100];
	struct file open_file;
	struct inode *file;
	off_t old_size;
	off_t new_size;
	uint64_t sector;
	unsigned n;
	unsigned k;
	unsigned step;

	old_size = 12 * (off_t)BLOCK;
	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	for (n = 0; n < sizeof(tails) / sizeof(tails[0]); n++) {
		new_size = 10 * (off_t)BLOCK + tails[n];
		load_image(base_image);
		mount_volume(0);
		file = find_file("big");
		sector_of(file, 10 * (off_t)BLOCK, &sector);
		start_recording(file);
		truncate_to(file, new_size, 0);
		CHECK(mount_sync_all() == 0);
		stop_recording();
		inode_release(file);
		unmount_volume();

		/* The image with the new size and the end not cleared, and the append on it. */
		cut_uncleared(new_size, sector);
		load_image(crafted);
		mount_volume(0);
		file = find_file("big");
		start_recording(file);
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = file;
		open_file.f_ops = file->i_fop;
		kern_memset(data, 0x6b, sizeof(data));
		CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), new_size) == (ssize_t)sizeof(data));
		CHECK(mount_sync_all() == 0);
		stop_recording();
		inode_release(file);
		unmount_volume();

		/* Power cut after every write, or a spread of them, and at every flush. */
		step = record_count / PREFIX_POINTS + 1U;
		for (k = 0; k <= record_count; k += step) {
			apply_records(k);
			check_append_image(old_size, new_size);
		}
		for (k = 0; k < flush_count; k++) {
			apply_records(flush_at[k]);
			check_append_image(old_size, new_size);
		}
	}
	printf("c10: %u images\n", images_checked);
}

/*
 * Scenario unwritten-read: the blocks a file has been given and that no write
 * reached read as zeroes, before and after a commit, and after the next mount.
 */
static void
scenario_unwritten_read(
	void)
{
	struct inode *file;

	mount_volume(0);
	file = make_file("big", 2 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	unwritten_before_commit();
	unwritten_after_failures();
	unwritten_partly_written();
	unwritten_beside_written();
}

/* Four blocks given and not written: every way of reading them shows zeroes. */
static void
unwritten_before_commit(
	void)
{
	struct inode *file;
	uint64_t sector;
	off_t size;
	unsigned round;

	size = 2 * (off_t)BLOCK;
	load_image(base_image);
	mount_volume(0);
	file = find_file("big");
	allocate_blocks(file, 4, &sector);
	kern_memset(image + (size_t)sector * TEST_SECTOR, 0x7e, 4 * (size_t)BLOCK);
	(void)buf_reclaim((size_t)1U << 30, 0);
	check_hole(file, size, 4 * (uint64_t)BLOCK);

	/* Before the commit, after it, and after the next mount. */
	for (round = 0; round < 3U; round++) {
		if (round == 1U)
			CHECK(mount_sync_all() == 0);
		if (round == 2U) {
			inode_release(file);
			unmount_volume();
			mount_volume(0);
			file = find_file("big");
		}
		CHECK(file->i_size == size + 4 * (off_t)BLOCK);
		check_pattern(file, 0, size);
		read_zeroes(file, size, BLOCK);
		read_zeroes(file, size + 4 * (off_t)BLOCK - 5, 5);
		read_zeroes(file, size + BLOCK - 10, 20);
		read_zeroes(file, size, 4 * (size_t)BLOCK);
	}
	inode_release(file);
	unmount_volume();
	fsck_image();
}

/* After failures too, the blocks read as zeroes. */
static void
unwritten_after_failures(
	void)
{
	struct inode_data_extent extent;
	struct vm_object_resize resize;
	struct inode *file;
	off_t size;
	int error;

	size = 2 * (off_t)BLOCK;
	load_image(base_image);
	mount_volume(0);
	file = find_file("big");
	vm_resize_published = 1;
	CHECK(vm_object_resize_begin(file, size + 2 * (off_t)BLOCK, &resize) == 0);
	CHECK(vm_object_resize_prepare(&resize) == 0);
	CHECK(file->i_op->data_map(file, size, 2 * (uint64_t)BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
	CHECK(extent.length == 2 * (uint64_t)BLOCK);
	kern_memset(image + (size_t)extent.sector * TEST_SECTOR, 0x7e, 2 * (size_t)BLOCK);
	file->i_size = size;
	vm_object_resize_abort(&resize);

	/* The file ends where the disk says, before the reclaim worker can write the other end. */
	mutex_lock(&file->i_io_lock);
	pinned_refuse_once = 1;
	error = file->i_op->truncate(file, size);
	pinned_refuse_once = 0;
	CHECK(error != 0);
	file->i_size = size + 2 * (off_t)BLOCK;
	mutex_unlock(&file->i_io_lock);

	/* Reads the file again. */
	inode_release(file);
	namecache_purge_mount(volume);
	inode_cache_purge_mount(volume);
	file = find_file("big");
	CHECK(file->i_size == size + 2 * (off_t)BLOCK);
	check_pattern(file, 0, size);
	read_zeroes(file, size, 2 * (size_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	fsck_image();
}

/*
 * A few bytes written at the start of a block no write reached: they stay, the
 * rest reads zeroes, and the pages after theirs are still waited for.
 */
static void
unwritten_partly_written(
	void)
{
	static uint8_t data[100];
	static uint8_t back[100];
	struct file open_file;
	struct inode *file;
	uint64_t sector;
	off_t size;
	unsigned round;

	size = 2 * (off_t)BLOCK;
	load_image(base_image);
	mount_volume(0);
	file = find_file("big");
	allocate_blocks(file, 4, &sector);
	kern_memset(image + (size_t)sector * TEST_SECTOR, 0x7e, 4 * (size_t)BLOCK);
	(void)buf_reclaim((size_t)1U << 30, 0);

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	kern_memset(data, 0x5a, sizeof(data));
	CHECK(open_file.f_ops->pwrite(&open_file, data, sizeof(data), size) == (ssize_t)sizeof(data));
	check_hole(file, size + PAGE, 4 * (uint64_t)BLOCK - PAGE);

	/* Before the commit, after it, and after the next mount. */
	for (round = 0; round < 3U; round++) {
		if (round == 1U)
			CHECK(mount_sync_all() == 0);
		if (round == 2U) {
			inode_release(file);
			unmount_volume();
			mount_volume(0);
			file = find_file("big");
		}
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = file;
		open_file.f_ops = file->i_fop;
		CHECK(open_file.f_ops->pread(&open_file, back, sizeof(back), size) == (ssize_t)sizeof(back));
		CHECK(kern_memcmp(back, data, sizeof(data)) == 0);
		read_zeroes(file, size + (off_t)sizeof(data), PAGE - sizeof(data));
		read_zeroes(file, size + PAGE, 4 * (size_t)BLOCK - PAGE);
	}
	inode_release(file);
	unmount_volume();
	fsck_image();
}

/*
 * Written blocks and, right after them on the volume, blocks no write reached:
 * one read of both, the maps of them, and what a sequential reader asks to
 * have read ahead.
 */
static void
unwritten_beside_written(
	void)
{
	static uint8_t data[12 * BLOCK];
	struct inode_data_extent extent;
	struct file open_file;
	struct inode *file;
	uint64_t written;
	uint64_t sector;
	uint64_t end;
	off_t size;
	off_t at;
	unsigned n;
	unsigned asked;
	size_t byte;

	size = 4 * (off_t)BLOCK;
	load_image(base_image);
	mount_volume(0);
	file = make_file("mixed", size);
	CHECK(mount_sync_all() == 0);
	sector_of(file, 0, &written);
	allocate_blocks(file, 8, &sector);
	CHECK(sector == written + (uint64_t)size / TEST_SECTOR);
	kern_memset(image + (size_t)sector * TEST_SECTOR, 0x7e, 8 * (size_t)BLOCK);
	(void)buf_reclaim((size_t)1U << 30, 0);

	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;

	/* A sequential reader, with a cache small enough for a short window. */
	CHECK(buf_set_max_bytes(2U * 1024U * 1024U) == 0);
	prefetch_kept = 1;
	for (at = 0; at < size + 2 * (off_t)BLOCK; at += PAGE)
		CHECK(open_file.f_ops->pread(&open_file, data, PAGE, at) == (ssize_t)PAGE);
	prefetch_kept = 0;

	/* The map of the written blocks stops where the others begin. */
	CHECK(file->i_op->data_map(file, 0, 12 * (uint64_t)BLOCK, INODE_DATA_READ, NULL, &extent) == 0);
	CHECK(extent.kind == INODE_DATA_MAPPED);
	CHECK(extent.length == (uint64_t)size);
	check_hole(file, size, 8 * (uint64_t)BLOCK);

	/* One read of all of it. */
	CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), 0) == (ssize_t)sizeof(data));
	for (byte = 0; byte < sizeof(data); byte++) {
		if (byte < (size_t)size)
			CHECK(data[byte] == pattern_at((off_t)byte));
		else
			CHECK(data[byte] == 0);
	}

	/* It asked for written blocks, and for none of the others. */
	asked = 0;
	end = sector + 8 * (uint64_t)BLOCK / TEST_SECTOR;
	for (n = 0; n < prefetch_requests; n++) {
		if (prefetch_sector[n] < sector && prefetch_sector[n] + prefetch_sectors[n] > written)
			asked++;
		CHECK(prefetch_sector[n] + prefetch_sectors[n] <= sector || prefetch_sector[n] >= end);
	}
	CHECK(asked != 0);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	fsck_image();
}

/* Gives a file whole blocks past its end that nothing writes, and reports their first sector. */
static void
allocate_blocks(
	struct inode *file,
	unsigned blocks,
	uint64_t *sector)
{
	struct inode_data_extent extent;
	off_t size;

	size = file->i_size;
	CHECK(vm_resize_data_map(file, size, blocks * (uint64_t)BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
	CHECK(extent.length == blocks * (uint64_t)BLOCK);
	*sector = extent.sector;
}

/* Checks that one read of bytes at an offset returns all of them, and zeroes. */
static void
read_zeroes(
	struct inode *file,
	off_t at,
	size_t bytes)
{
	static uint8_t data[4 * BLOCK];
	struct file open_file;
	size_t n;

	CHECK(bytes <= sizeof(data));
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	kern_memset(data, 0xff, sizeof(data));
	CHECK(open_file.f_ops->pread(&open_file, data, bytes, at) == (ssize_t)bytes);
	for (n = 0; n < bytes; n++)
		CHECK(data[n] == 0);
}

/* Checks that the map of a range for a read is a hole of the whole range. */
static void
check_hole(
	struct inode *file,
	off_t at,
	uint64_t length)
{
	struct inode_data_extent extent;

	CHECK(file->i_op->data_map(file, at, length, INODE_DATA_READ, NULL, &extent) == 0);
	CHECK(extent.kind == INODE_DATA_HOLE);
	CHECK(extent.length == length);
}

/*
 * Scenario C11: the zeroes over the end of the last block cannot be read or
 * written.  The truncate answers success, growing fails while the block
 * cannot be cleared, and works, with zeroes, once it can.
 */
static void
scenario_c11(
	void)
{
	struct inode *file;
	off_t old_size;
	off_t new_size;
	uint64_t sector;
	unsigned reading;
	unsigned n;

	old_size = 12 * (off_t)BLOCK;
	new_size = 10 * (off_t)BLOCK + 1000;
	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	for (reading = 0; reading < 2U; reading++) {
		load_image(base_image);
		mount_volume(0);
		file = find_file("big");
		sector_of(file, 10 * (off_t)BLOCK, &sector);
		tail_sector = sector;
		CHECK(mount_sync_all() == 0);
		(void)buf_reclaim((size_t)1U << 30, 0);

		/* The block's sectors refuse the reads (or only the writes). */
		for (n = 0; n < BLOCK / TEST_SECTOR; n++)
			bad_sectors[tail_sector + n] = 1;
		bad_reads = reading;
		truncate_to(file, new_size, 0);
		CHECK(file->i_size == new_size);

		/* The file cannot be grown while its end is not cleared. */
		CHECK(vm_resize_truncate(file, old_size) != 0);
		CHECK(file->i_size == new_size);

		/* Once the block can be cleared, it grows and reads zeroes. */
		kern_memset(bad_sectors, 0, sizeof(bad_sectors));
		bad_reads = 0;
		truncate_to(file, old_size, 0);
		check_zeroes(file, new_size, old_size);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
		unmount_volume();
		fsck_image();
	}
}

/*
 * Scenario C13: a failure while clearing the end of a block whose pages the
 * page cache has not written yet leaves no mark that would hold a commit.
 */
static void
scenario_c13(
	void)
{
	struct inode_data_extent extent;
	struct inode *file;
	off_t size;
	off_t new_size;
	uint64_t sector;
	unsigned kind;
	unsigned n;

	mount_volume(0);
	file = make_file("big", 10 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	for (kind = 0; kind < 3U; kind++) {
		load_image(base_image);
		mount_volume(0);
		file = find_file("big");
		size = 10 * (off_t)BLOCK;

		/* New blocks past the end, which no page is written to. */
		CHECK(vm_resize_data_map(file, size, 4 * (uint64_t)BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
		new_size = size + 1000;
		sector = extent.sector;

		if (kind == 0U) {
			for (n = 0; n < BLOCK / TEST_SECTOR; n++)
				bad_sectors[sector + n] = 1;
			bad_reads = 1;
		} else if (kind == 1U) {
			for (n = 0; n < BLOCK / TEST_SECTOR; n++)
				bad_sectors[sector + n] = 1;
			bad_reads = 0;
		} else {
			direct_busy_once = 1;
		}
		(void)vm_resize_truncate(file, new_size);
		kern_memset(bad_sectors, 0, sizeof(bad_sectors));
		bad_reads = 0;
		direct_busy_once = 0;

		/* The commit that follows ends. */
		CHECK(mount_sync_all() == 0);
		inode_release(file);
		unmount_volume();
		fsck_image();
	}
}

/*
 * Scenario C14: the page the end of a file falls in is not written yet (the
 * page cache allocated it), and the file is grown again.  The page is written
 * with zeroes past the end, beneath the cache or through it when the direct
 * write is refused, whether or not a commit ran first, and also when the disk
 * happens to read zeroes there already.
 */
static void
scenario_c14(
	void)
{
	static uint8_t data[100];
	struct inode_data_extent extent;
	struct file open_file;
	struct inode *file;
	off_t size;
	off_t new_size;
	uint64_t sector;
	unsigned way;
	unsigned commit;
	unsigned pattern;
	unsigned n;

	mount_volume(0);
	file = make_file("big", 10 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	for (pattern = 0; pattern < 2U; pattern++) {
		for (way = 0; way < 2U; way++) {
			for (commit = 0; commit < 2U; commit++) {
				load_image(base_image);
				mount_volume(0);
				file = find_file("big");
				size = 10 * (off_t)BLOCK;
				new_size = size + 1000;

				/*
				 * A block past the end that no page is written to, cut to
				 * end inside its first page while the block cannot be read,
				 * so that the end is not cleared.
				 */
				CHECK(vm_resize_data_map(file, size, BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
				CHECK(file->i_size == size + (off_t)BLOCK);
				sector = extent.sector;

				/* Fills the block on the disk with a pattern, or with zeroes. */
				kern_memset(image + (size_t)sector * TEST_SECTOR, pattern == 0U ? 0xa7 : 0, BLOCK);
				(void)buf_reclaim((size_t)1U << 30, 0);
				for (n = 0; n < BLOCK / TEST_SECTOR; n++)
					bad_sectors[sector + n] = 1;
				bad_reads = 1;
				truncate_to(file, new_size, 0);
				kern_memset(bad_sectors, 0, sizeof(bad_sectors));
				bad_reads = 0;
				if (commit)
					CHECK(mount_sync_all() == 0);

				/* Grows the file: the page's bytes are written first. */
				direct_busy_once = way == 1U;
				record_count = 0;
				recording = 1;
				each_request = record_request;
				truncate_to(file, new_size + 3 * (off_t)BLOCK, 0);
				recording = 0;
				each_request = NULL;
				direct_busy_once = 0;
				if (way == 0U && !commit)
					CHECK(written_over(sector));
				CHECK(mount_sync_all() == 0);
				check_zeroes(file, size, new_size + 3 * (off_t)BLOCK);
				kern_memset(&open_file, 0, sizeof(open_file));
				open_file.f_inode = file;
				open_file.f_ops = file->i_fop;
				kern_memset(data, 0x3c, sizeof(data));
				CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), new_size + 3 * (off_t)BLOCK) == (ssize_t)sizeof(data));
				inode_release(file);
				CHECK(mount_sync_all() == 0);
				unmount_volume();
				fsck_image();
				images_checked++;
			}
		}
	}
	printf("c14: %u images\n", images_checked);
}

/*
 * Scenario rollback: an allocation past the end whose write fails is cut back
 * to the old size, and the cut fails before it records anything.  The blocks
 * stay past the end; a write that leaves a hole over them reads zeroes there.
 * In one way the allocation is committed and its write partly done before the
 * cut, whose read of the inode fails; in the other nothing is committed, the
 * blocks hold a pattern, and the cut's write is refused.
 */
static void
scenario_rollback(
	void)
{
	static uint8_t data[100];
	struct inode_data_extent extent;
	struct vm_object_resize resize;
	struct file open_file;
	struct inode *file;
	off_t size;
	off_t hole;
	unsigned way;
	int error;

	mount_volume(0);
	file = make_file("big", 10 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);
	size = 10 * (off_t)BLOCK;
	hole = size + 4 * (off_t)BLOCK;

	for (way = 0; way < 2U; way++) {
		load_image(base_image);
		mount_volume(0);
		file = find_file("big");
		kern_memset(&open_file, 0, sizeof(open_file));
		open_file.f_inode = file;
		open_file.f_ops = file->i_fop;

		/* The allocation, then the failed write of the pages: the size goes back. */
		vm_resize_published = 1;
		CHECK(vm_object_resize_begin(file, size + 2 * (off_t)BLOCK, &resize) == 0);
		CHECK(vm_object_resize_prepare(&resize) == 0);
		CHECK(file->i_op->data_map(file, size, 2 * (uint64_t)BLOCK, INODE_DATA_ALLOCATE, NULL, &extent) == 0);
		if (way == 0U) {
			kern_memset(data, 0x7e, sizeof(data));
			CHECK(open_file.f_ops->pwrite(&open_file, data, sizeof(data), size + 10) == (ssize_t)sizeof(data));
		} else {
			kern_memset(image + (size_t)extent.sector * TEST_SECTOR, 0x7e, (size_t)extent.length);
		}
		file->i_size = size;
		vm_object_resize_abort(&resize);

		/* The cut back to the old size fails. */
		if (way == 0U) {
			CHECK(mount_sync_all() == 0);
			(void)buf_reclaim((size_t)1U << 30, 0);
			read_error = EIO;
		} else {
			pinned_refuse_once = 1;
		}
		error = file->i_op->truncate(file, size);
		read_error = 0;
		pinned_refuse_once = 0;
		CHECK(error != 0);

		/* A write far past the end leaves a hole over the blocks left there. */
		kern_memset(data, 0x3c, sizeof(data));
		CHECK(vm_resize_pwrite(&open_file, data, sizeof(data), hole) == (ssize_t)sizeof(data));
		check_zeroes(file, size, hole);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
		unmount_volume();
		fsck_image();
	}
}

/*
 * Scenario map: the pages of a range that page runs have no bytes for yet,
 * in the two tables a journal keeps.
 */
static void
scenario_map(
	void)
{
	static struct ufs_ordered running[2];
	static struct ufs_ordered closed[2];
	unsigned running_count;
	unsigned closed_count;
	unsigned added;
	uint32_t map;
	uint64_t page_sectors;

	/* Two page runs of four pages apiece, and a cache run that has no pages. */
	page_sectors = UFS_ORDERED_PAGE_SECTORS;
	running_count = 0;
	closed_count = 0;
	CHECK(ufs_ordered_add_pages(running, &running_count, 2, 7, 1, 0, 100 * page_sectors, 4) == 0);
	CHECK(ufs_ordered_add_cached(running, &running_count, 2, 200 * page_sectors, 4 * page_sectors) == 0);
	CHECK(ufs_ordered_add_pages(closed, &closed_count, 2, 7, 1, 0, 104 * page_sectors, 4) == 0);

	/* A range outside every run, and a cache run's range, have no page. */
	map = 0;
	added = ufs_ordered_unwritten_map(running, running_count, 90 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 0 && map == 0);
	added = ufs_ordered_unwritten_map(running, running_count, 200 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 0 && map == 0);

	/* A range over the head of a run, and one over its end: bit n is the range's page n. */
	map = 0;
	added = ufs_ordered_unwritten_map(running, running_count, 98 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 2 && map == 0xcU);
	map = 0;
	added = ufs_ordered_unwritten_map(running, running_count, 102 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 2 && map == 0x3U);

	/* A settled page is left out; a page being written still has no bytes. */
	ufs_ordered_settle(running, running_count, 101 * page_sectors, page_sectors);
	CHECK(ufs_ordered_write_begin(running, running_count, 102 * page_sectors, page_sectors) == 1);
	map = 0;
	added = ufs_ordered_unwritten_map(running, running_count, 100 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 3 && map == 0xdU);

	/* A range across both tables' runs, each page counted once. */
	map = 0;
	added = ufs_ordered_unwritten_map(running, running_count, 102 * page_sectors, 4 * page_sectors, &map);
	added += ufs_ordered_unwritten_map(closed, closed_count, 102 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 4 && map == 0xfU);
	added = ufs_ordered_unwritten_map(closed, closed_count, 102 * page_sectors, 4 * page_sectors, &map);
	CHECK(added == 0 && map == 0xfU);

	map_stretches();
}

/* The first pages of a range that still need their bytes, over one table and over two. */
static void
map_stretches(
	void)
{
	static struct ufs_ordered running[2];
	static struct ufs_ordered closed[2];
	unsigned running_count;
	unsigned closed_count;
	uint64_t page_sectors;
	uint64_t skip;
	uint64_t length;

	/* A page run of eight pages and a cache run; an older page run over the first four of the eight. */
	page_sectors = UFS_ORDERED_PAGE_SECTORS;
	running_count = 0;
	closed_count = 0;
	CHECK(ufs_ordered_add_pages(running, &running_count, 2, 7, 1, 0, 100 * page_sectors, 8) == 0);
	CHECK(ufs_ordered_add_cached(running, &running_count, 2, 200 * page_sectors, 4 * page_sectors) == 0);
	CHECK(ufs_ordered_add_pages(closed, &closed_count, 2, 7, 1, 0, 100 * page_sectors, 4) == 0);

	/* A range outside every run, and a cache run's range: all of it is skipped. */
	STRETCH(running, running_count, 90 * page_sectors, 4 * page_sectors);
	CHECK(skip == 4 * page_sectors && length == 0);
	STRETCH(running, running_count, 200 * page_sectors, 4 * page_sectors);
	CHECK(skip == 4 * page_sectors && length == 0);

	/* A range over the head of a run, one that begins inside a page, and one over the run's end. */
	STRETCH(running, running_count, 98 * page_sectors, 4 * page_sectors);
	CHECK(skip == 2 * page_sectors && length == 2 * page_sectors);
	STRETCH(running, running_count, 101 * page_sectors + 1, 2 * page_sectors);
	CHECK(skip == 0 && length == 2 * page_sectors);
	STRETCH(running, running_count, 106 * page_sectors, 4 * page_sectors);
	CHECK(skip == 0 && length == 2 * page_sectors);

	/* Settled pages are passed over, and end what follows. */
	ufs_ordered_settle(running, running_count, 100 * page_sectors, 2 * page_sectors);
	ufs_ordered_settle(running, running_count, 104 * page_sectors, page_sectors);
	STRETCH(running, running_count, 100 * page_sectors, 8 * page_sectors);
	CHECK(skip == 2 * page_sectors && length == 2 * page_sectors);

	/* Of two tables, the nearer pages win, whichever table is asked first. */
	STRETCH(running, running_count, 100 * page_sectors, 8 * page_sectors);
	ufs_ordered_unwritten_stretch(closed, closed_count, 100 * page_sectors, 8 * page_sectors, &skip, &length);
	CHECK(skip == 0 && length == 4 * page_sectors);
	STRETCH(closed, closed_count, 100 * page_sectors, 8 * page_sectors);
	ufs_ordered_unwritten_stretch(running, running_count, 100 * page_sectors, 8 * page_sectors, &skip, &length);
	CHECK(skip == 0 && length == 4 * page_sectors);
}

/*
 * A mount finds the files whose truncate left blocks past their ends, also
 * where only an indirect block on the way to the end says so, and no others.
 */
static void
scenario_tail_find(
	void)
{
	static const unsigned far_blocks[] = { 12U + 1024U + 7U, 12U + 2048U + 7U };
	static const unsigned mid_blocks[] = { 12U + 5U, 12U + 9U, 12U + 15U, 12U + 1024U + 5U };
	static const unsigned clean_blocks[] = { 12U + 1024U + 7U, 12U + 1024U + 9U };
	struct inode *file;
	uint64_t lost;
	unsigned held;

	mount_volume(0);
	file = make_sparse("far", far_blocks, 2U);
	inode_release(file);
	file = make_sparse("clean", clean_blocks, 2U);
	inode_release(file);
	file = make_sparse("mid", mid_blocks, 4U);
	inode_release(file);
	file = make_file("flat", 30 * (off_t)BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* "far" and "mid" keep blocks past their ends; "clean" and "flat" do not. */
	mount_volume(0);
	file = find_file("clean");
	truncate_to(file, (off_t)(12 + 1024 + 8) * BLOCK, 0);
	inode_release(file);
	file = find_file("flat");
	truncate_to(file, 14 * (off_t)BLOCK, 0);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	file = find_file("far");
	cut_leaving_blocks(file, (off_t)(12 + 1024 + 3) * BLOCK, 1U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	file = find_file("mid");
	cut_leaving_blocks(file, (off_t)(12 + 8) * BLOCK, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	fsck_image();

	/* The next mount holds the two, and only them. */
	mount_volume(0);
	held = tails_held(&lost);
	printf("tail-find: %u held, %llu lost\n", held, (unsigned long long)lost);
	CHECK(held == 2U && lost == 0U);
	unmount_held();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	CHECK(inode_cache_mount_count(volume) == 0U);
	fsck_image();
}

/*
 * A mount holds no more files than it has places for, and marks the volume so
 * that the next one looks for the rest.
 */
static void
scenario_tail_many(
	void)
{
	static char name[8];
	struct inode *file;
	uint64_t lost;
	unsigned held;
	unsigned n;

	/* Sixty-five files, each with blocks past its end. */
	mount_volume(0);
	for (n = 0; n < 65U; n++) {
		(void)snprintf(name, sizeof(name), "t%02u", n);
		make_tail_file(name);
	}
	CHECK(mount_sync_all() == 0);
	for (n = 0; n < 65U; n++) {
		(void)snprintf(name, sizeof(name), "t%02u", n);
		file = find_file(name);
		cut_leaving_blocks(file, 0, 0U);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
	}
	unmount_volume();
	fsck_image();

	/*
	 * Sixty-four are held and freed; the one the table had no place for
	 * leaves the volume to be looked at.
	 */
	mount_volume(0);
	held = tails_held(&lost);
	printf("tail-many: %u held, %llu lost\n", held, (unsigned long long)lost);
	CHECK(held == 64U && lost == 1U);
	run_worker();
	CHECK(tails_held(&lost) == 0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	CHECK(inode_cache_mount_count(volume) == 0U);
	fsck_image();

	/* The next mount finds it and finishes. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	run_worker();
	CHECK(tails_held(&lost) == 0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/*
 * A volume is unmounted while its worker holds files: nothing answers busy,
 * no inode of it stays cached, and the next mount finds the files again.
 */
static void
scenario_tail_unmount(
	void)
{
	struct inode *file;
	uint64_t lost;
	unsigned held;

	mount_volume(0);
	make_tail_file("big");
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* Held after the mount, let go by the unmount. */
	mount_volume(0);
	held = tails_held(&lost);
	CHECK(held == 1U && inode_cache_mount_count(volume) != 0U);
	unmount_held();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	CHECK(inode_cache_mount_count(volume) == 0U);
	fsck_image();

	/* And held again by the next one. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	unmount_held();
	CHECK(inode_cache_mount_count(volume) == 0U);
	fsck_image();
}

/* A disk goes away while the worker holds files: the revoked unmount lets them go. */
static void
scenario_tail_revoked(
	void)
{
	static const char *const names[2] = { "a", "b" };
	static uint8_t *other;
	struct inode *file;
	unsigned n;

	/* The image the second disk holds: the same names, so the same numbers, shorter. */
	mount_volume(0);
	for (n = 0; n < 2U; n++) {
		file = make_file(names[n], (off_t)(n + 1U) * 100);
		inode_release(file);
	}
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	other = malloc(image_bytes);
	CHECK(other != NULL);
	kern_memcpy(other, image, image_bytes);

	/* The image with blocks past the ends of both files. */
	load_image(empty_image);
	mount_volume(0);
	for (n = 0; n < 2U; n++)
		make_tail_file(names[n]);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	for (n = 0; n < 2U; n++) {
		file = find_file(names[n]);
		cut_leaving_blocks(file, 5000, 0U);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
	}
	unmount_volume();

	mount_volume(0);
	revoked_unmount(2U);

	/* The disk put in its place: its own files, and nothing of the old ones. */
	kern_memcpy(image, other, image_bytes);
	mount_second("a", 100);
	free(other);
}

/* As tail-revoked, with one of the files unlinked before the disk goes. */
static void
scenario_tail_unlinked(
	void)
{
	static const char *const names[2] = { "a", "b" };
	struct componentname component;
	struct inode *file;
	unsigned n;

	mount_volume(0);
	for (n = 0; n < 2U; n++)
		make_tail_file(names[n]);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	for (n = 0; n < 2U; n++) {
		file = find_file(names[n]);
		cut_leaving_blocks(file, 5000, 0U);
		inode_release(file);
		CHECK(mount_sync_all() == 0);
	}
	unmount_volume();

	/* One name goes; the worker is all that holds its file. */
	mount_volume(0);
	component.cn_nameptr = "a";
	component.cn_namelen = 1;
	component.cn_flags = 0;
	CHECK(inode_unlink(volume->m_root, &component) == 0);
	CHECK(mount_sync_all() == 0);
	revoked_unmount(2U);
}

/*
 * An unmount fails at its commit while the worker holds a file: the mount
 * stays, and a forced unmount once the disk is gone leaves no inode of it
 * cached.
 */
static void
scenario_tail_failed(
	void)
{
	struct mount *mounted;
	struct inode *file;
	uint64_t lost;

	mount_volume(0);
	make_tail_file("big");
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* A change to commit, and writes that fail. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	file = make_file("other", 100);
	inode_release(file);
	write_error = EIO;
	CHECK(unmount("/vol", 0) != 0);
	write_error = 0;

	mounted = volume;
	disk_media_revoke(volume_disk);
	CHECK(unmount("/vol", MNT_FORCE) == 0);
	CHECK(inode_cache_mount_count(mounted) == 0U);
}

/*
 * Scenario C4: a mount frees nothing of a file cut short; its worker does, a
 * step at a time, and a power cut between the steps leaves the next mount to
 * finish.
 */
static void
scenario_c4(
	void)
{
	struct inode *file;
	uint64_t blocks;
	uint64_t lost;
	unsigned flushes_seen;
	unsigned n;

	mount_volume(0);
	file = make_file("big", (off_t)2560 * BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* Every block past the new end stays: the double indirect block is not read. */
	mount_volume(0);
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 1U);
	blocks = blocks_of(file);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* The mount returns before anything is freed; the worker then frees it all. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	file = find_file("big");
	CHECK(blocks_of(file) == blocks);
	start_recording(file);
	run_worker();
	CHECK(mount_sync_all() == 0);
	stop_recording();
	printf("c4: %llu sectors held, %u operations, %u writes, %u flushes\n",
	    (unsigned long long)blocks, operation_ends, record_count, flush_count);
	CHECK(operation_ends >= 2U);
	CHECK(tails_held(&lost) == 0U);
	CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
	inode_release(file);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();

	/* A power cut at any commit of the steps. */
	flushes_seen = flush_count;
	for (n = 0; n < flushes_seen; n++) {
		apply_records(flush_at[n]);
		mount_volume(0);
		run_worker();
		file = find_file("big");
		CHECK(file->i_size == 5000);
		CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
		inode_release(file);
		unmount_volume();
		fsck_image();
		images_checked++;
	}
	printf("c4: %u images\n", images_checked);
}

/*
 * Scenario C6: a file a truncate left blocks past the end of can be cut again
 * and unlinked, but not grown until the blocks are gone.
 */
static void
scenario_c6(
	void)
{
	struct componentname component;
	struct inode *file;
	uint64_t sector;
	unsigned n;

	mount_volume(0);
	make_tail_file("big");
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* The single indirect block is not read for the whole of the scenario. */
	mount_volume(0);
	file = find_file("big");
	sector = test_indirect_sector(file, 0U);
	CHECK(mount_sync_all() == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
	for (n = 0; n < BLOCK / TEST_SECTOR; n++)
		bad_sectors[sector + n] = 1;
	bad_reads = 1;
	truncate_to(file, 5000, 0);
	truncate_to(file, 100, 0);
	CHECK(file->i_size == 100);
	CHECK(vm_resize_truncate(file, (off_t)20 * BLOCK) != 0);
	CHECK(file->i_size == 100);
	component.cn_nameptr = "big";
	component.cn_namelen = 3;
	component.cn_flags = 0;
	CHECK(inode_unlink(volume->m_root, &component) == 0);
	inode_release(file);
	bad_reads = 0;
	kern_memset(bad_sectors, 0, sizeof(bad_sectors));
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	run_worker();
	unmount_volume();
	fsck_image();
}

/* Scenario C16: the worker waits out a want of memory. */
static void
scenario_c16_memory(
	void)
{
	struct inode *file;
	uint64_t lost;

	mount_volume(0);
	file = make_file("big", (off_t)2560 * BLOCK);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 1U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* No read finds memory: the file stays held, and nothing is given up. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	(void)buf_reclaim((size_t)1U << 30, 0);
	read_nomem_after = 0;
	run_worker();
	CHECK(tails_held(&lost) == 1U && lost == 0U);

	/* With memory again, the same file is finished. */
	read_nomem_after = -1;
	ticks += 1000U;
	run_worker();
	CHECK(tails_held(&lost) == 0U && lost == 0U);
	file = find_file("big");
	CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
	inode_release(file);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/* Scenario C16: a file whose blocks cannot be freed is let go; the others are finished. */
static void
scenario_c16_broken(
	void)
{
	struct inode *file;
	uint64_t lost;
	uint64_t sector;
	unsigned n;

	mount_volume(0);
	make_tail_file("a");
	make_tail_file("b");
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("a");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	file = find_file("b");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* The indirect block of "a" is not read while the worker runs. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 2U);
	file = find_file("a");
	sector = test_indirect_sector(file, 0U);
	inode_release(file);
	(void)buf_reclaim((size_t)1U << 30, 0);
	for (n = 0; n < BLOCK / TEST_SECTOR; n++)
		bad_sectors[sector + n] = 1;
	bad_reads = 1;
	run_worker();
	bad_reads = 0;
	kern_memset(bad_sectors, 0, sizeof(bad_sectors));
	CHECK(tails_held(&lost) == 0U && lost == 1U);
	file = find_file("b");
	CHECK(blocks_of(file) == BLOCK / TEST_SECTOR);
	inode_release(file);
	file = make_file("after", 100);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] == 0);
	fsck_image();

	/* The next mount finishes "a". */
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	run_worker();
	CHECK(tails_held(&lost) == 0U);
	unmount_volume();
	CHECK(image[SUPERBLOCK_CLEAN] != 0);
	fsck_image();
}

/* Scenario C16: a volume that stops taking writes lets every held file go. */
static void
scenario_c16_stopped(
	void)
{
	struct inode_creation_request request;
	struct componentname component;
	struct mount *mounted;
	struct inode *file;
	uint64_t lost;

	mount_volume(0);
	make_tail_file("a");
	make_tail_file("b");
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("a");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	file = find_file("b");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();

	/* A commit that fails stops the volume before the worker runs. */
	mount_volume(0);
	CHECK(tails_held(&lost) == 2U);
	component.cn_nameptr = "other";
	component.cn_namelen = 5;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
	CHECK(inode_create(volume->m_root, &component, &request, &file) == 0);
	inode_release(file);
	write_error = EIO;
	CHECK(mount_sync_all() != 0);
	write_error = 0;
	run_worker();
	CHECK(tails_held(&lost) == 0U && lost == 2U);
	mounted = volume;
	disk_media_revoke(volume_disk);
	CHECK(unmount("/vol", MNT_FORCE) == 0);
	CHECK(inode_cache_mount_count(mounted) == 0U);
}

/*
 * A long symbolic link and a directory, unlinked and not yet reclaimed: a
 * power cut at any commit of their reclaim leaves the next mount to finish.
 */
static void
scenario_orphans(
	void)
{
	static char target[3000];
	static uint8_t *orphaned;
	static char name[256];
	struct inode_creation_request request;
	struct componentname component;
	struct inode *directory;
	struct inode *link;
	struct inode *file;
	unsigned flushes_seen;
	unsigned n;

	mount_volume(0);
	kern_memset(target, 'x', sizeof(target) - 1U);
	component.cn_nameptr = "link";
	component.cn_namelen = 4;
	component.cn_flags = 0;
	CHECK(inode_creation_request_system(INODE_SYMLINK, 0777, 0, 0, 0, &request) == 0);
	CHECK(inode_symlink(volume->m_root, &component, target, &request, &link) == 0);
	inode_release(link);
	component.cn_nameptr = "dir";
	component.cn_namelen = 3;
	CHECK(inode_creation_request_system(INODE_DIR, 0755, 0, 0, 0, &request) == 0);
	CHECK(inode_mkdir(volume->m_root, &component, &request, &directory) == 0);
	for (n = 0; n < 120U; n++) {
		(void)snprintf(name, sizeof(name), "f%0200u", n);
		component.cn_nameptr = name;
		component.cn_namelen = 201;
		CHECK(inode_creation_request_system(INODE_REG, 0644, 0, 0, 0, &request) == 0);
		CHECK(inode_create(directory, &component, &request, &file) == 0);
		inode_release(file);
	}
	for (n = 0; n < 120U; n++) {
		(void)snprintf(name, sizeof(name), "f%0200u", n);
		component.cn_nameptr = name;
		component.cn_namelen = 201;
		CHECK(inode_unlink(directory, &component) == 0);
	}
	inode_release(directory);
	run_worker();
	CHECK(mount_sync_all() == 0);

	/* Both names go, and the image keeps their inodes and blocks. */
	component.cn_nameptr = "link";
	component.cn_namelen = 4;
	CHECK(inode_unlink(volume->m_root, &component) == 0);
	component.cn_nameptr = "dir";
	component.cn_namelen = 3;
	CHECK(inode_rmdir(volume->m_root, &component) == 0);
	CHECK(mount_sync_all() == 0);
	orphaned = malloc(image_bytes);
	CHECK(orphaned != NULL);
	kern_memcpy(orphaned, image, image_bytes);
	unmount_volume();

	/* The next mount's worker reclaims them, each step committed. */
	load_image(orphaned);
	mount_volume(0);
	start_recording(volume->m_root);
	watched_lock = test_reclaim_lock(volume);
	after_operation = commit_after_step;
	run_worker();
	CHECK(mount_sync_all() == 0);
	stop_recording();
	printf("orphans: %u operations, %u writes, %u flushes\n", operation_ends, record_count, flush_count);
	CHECK(operation_ends >= 2U);
	unmount_volume();
	fsck_image();

	flushes_seen = flush_count;
	for (n = 0; n < flushes_seen; n++) {
		apply_records(flush_at[n]);
		mount_volume(0);
		run_worker();
		CHECK(mount_sync_all() == 0);
		unmount_volume();
		CHECK(image[SUPERBLOCK_CLEAN] != 0);
		fsck_image();
		images_checked++;
	}
	printf("orphans: %u images\n", images_checked);
	free(orphaned);
}

/* The time the worker takes over one data block past an end, printed. */
static void
scenario_tail_time(
	void)
{
	static const unsigned blocks[] = { 0U, 12U };
	struct timespec begun;
	struct timespec ended;
	struct inode *file;
	uint64_t lost;
	uint64_t microseconds;

	mount_volume(0);
	file = make_sparse("big", blocks, 2U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	file = find_file("big");
	cut_leaving_blocks(file, 5000, 0U);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	mount_volume(0);
	CHECK(tails_held(&lost) == 1U);
	(void)buf_reclaim((size_t)1U << 30, 0);

	/* The host's monotonic clock is its clock 1. */
	(void)clock_gettime((clockid_t)1, &begun);
	run_worker();
	(void)clock_gettime((clockid_t)1, &ended);
	microseconds = (uint64_t)(ended.tv_sec - begun.tv_sec) * 1000000U +
	    (uint64_t)(ended.tv_nsec - begun.tv_nsec + 1000000000L) / 1000U - 1000000U;
	printf("tail-time: %llu us\n", (unsigned long long)microseconds);
	CHECK(tails_held(&lost) == 0U);
	unmount_volume();
	fsck_image();
}

/* Notes each write and flush the disk answers while recording. */
static void
record_request(
	const struct bio *bio,
	int error)
{
	struct record *record;

	if (!recording || error != 0)
		return;
	if (bio->b_op == BIO_FLUSH) {
		CHECK(flush_count < RECORD_FLUSHES);
		flush_at[flush_count] = record_count;
		flush_count++;
		return;
	}
	if (bio->b_op != BIO_WRITE)
		return;

	/* The bytes as they reached the image. */
	CHECK(record_count < RECORD_WRITES);
	record = &records[record_count];
	record->at = (size_t)(bio->b_mapped_block - partition_shift) * disk_sector_size;
	record->bytes = (size_t)bio->b_block_count * disk_sector_size;
	record->data = malloc(record->bytes);
	CHECK(record->data != NULL);
	kern_memcpy(record->data, image + record->at, record->bytes);
	record_count++;
}

/* Commits what an operation of the truncate left, as a commit thread could. */
static void
commit_after_operation(
	void)
{
	/* Nothing is committed while the reads are made to fail. */
	operation_ends++;
	if (fail_reads_after_first && operation_ends > 1U)
		return;
	CHECK(mount_sync_all() == 0);

	/* The reads of the steps after the first fail where a scenario asks. */
	if (operation_ends == 1U && fail_reads_after_first) {
		(void)buf_reclaim((size_t)1U << 30, 0);
		read_error = EIO;
	}
}

/* Starts recording the writes of a truncate of a file, with a commit after each of its operations. */
static void
start_recording(
	struct inode *file)
{
	/* The writes before the recording are on the disk, and in the images. */
	CHECK(mount_sync_all() == 0);
	kern_memcpy(start_image, image, image_bytes);

	record_count = 0;
	flush_count = 0;
	operation_ends = 0;
	recording = 1;
	each_request = record_request;
	watched_lock = &file->i_lock;
	after_operation = commit_after_operation;
}

/* Ends the recording. */
static void
stop_recording(
	void)
{
	after_operation = NULL;
	watched_lock = NULL;
	recording = 0;
	each_request = NULL;
}

/*
 * Runs one truncate of a file of a size to another, records it and checks
 * the images it could leave.
 */
static void
one_crash_run(
	const char *name,
	off_t old_size,
	off_t new_size)
{
	struct inode *file;

	mount_volume(0);
	file = make_file("big", old_size);
	inode_release(file);
	CHECK(mount_sync_all() == 0);
	unmount_volume();
	kern_memcpy(base_image, image, image_bytes);

	mount_volume(0);
	file = find_file("big");
	start_recording(file);
	truncate_to(file, new_size, 0);
	CHECK(mount_sync_all() == 0);
	stop_recording();
	printf("%s: %llu -> %llu, %u operations, %u writes, %u flushes\n", name,
	    (unsigned long long)old_size, (unsigned long long)new_size, operation_ends, record_count,
	    flush_count);
	CHECK(operation_ends >= 1U);
	if (kern_strcmp(name, "c1") == 0)
		CHECK(operation_ends >= 2U);
	inode_release(file);
	unmount_volume();
	check_crashes("big", old_size, new_size);
}

/* Puts the recorded writes before count on the image the recording started from. */
static void
apply_records(
	unsigned count)
{
	unsigned n;

	kern_memcpy(image, start_image, image_bytes);
	for (n = 0; n < count; n++)
		apply_one(n);
}

/* Puts one recorded write on the image. */
static void
apply_one(
	unsigned index)
{
	kern_memcpy(image + records[index].at, records[index].data, records[index].bytes);
}

/* Checks the images a cut of power could leave after the recording. */
static void
check_crashes(
	const char *name,
	off_t old_size,
	off_t new_size)
{
	unsigned n;
	unsigned k;
	unsigned step;
	unsigned from;
	unsigned to;
	unsigned index;
	unsigned sample;
	uint32_t seed;

	(void)name;

	/* At every flush. */
	for (n = 0; n < flush_count; n++) {
		apply_records(flush_at[n]);
		check_image(old_size, new_size);
	}

	/* After every write, or a spread of them. */
	step = record_count / PREFIX_POINTS + 1U;
	for (n = 0; n <= record_count; n += step) {
		apply_records(n);
		check_image(old_size, new_size);
	}

	/* A random part of the writes after each flush, a fixed seed. */
	seed = 12345U;
	for (n = 0; n <= flush_count; n++) {
		from = n == 0U ? 0U : flush_at[n - 1U];
		to = n == flush_count ? record_count : flush_at[n];
		if (to - from < 2U)
			continue;
		for (sample = 0; sample < SUBSETS; sample++) {
			apply_records(from);
			for (k = from; k < to; k++) {
				seed = seed * 1103515245U + 12345U;
				if (((seed >> 16) & 1U) != 0U) {
					index = k;
					apply_one(index);
				}
			}
			check_image(old_size, new_size);
		}
	}
	printf("%u images checked\n", images_checked);
}

/* Mounts the image as it is and checks the file and the volume. */
static void
check_image(
	off_t old_size,
	off_t new_size)
{
	static uint8_t data[PAGE];
	struct file open_file;
	struct inode *file;
	off_t at;
	off_t size;
	off_t end_of_block;
	size_t amount;
	size_t n;
	uint8_t byte;

	kern_memcpy(crafted, image, image_bytes);
	mount_volume(0);
	file = find_file("big");
	size = file->i_size;
	CHECK(size == old_size || size == new_size);

	/* The bytes, which the zeroes before the size is recorded may have cleared. */
	end_of_block = (new_size + BLOCK - 1) / BLOCK * BLOCK;
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	for (at = 0; at < size && at < new_size + 3 * (off_t)BLOCK; at += (off_t)amount) {
		amount = PAGE;
		if ((off_t)amount > size - at)
			amount = (size_t)(size - at);
		CHECK(open_file.f_ops->pread(&open_file, data, amount, at) == (ssize_t)amount);
		for (n = 0; n < amount; n++) {
			byte = pattern_at(at + (off_t)n);
			if (at + (off_t)n < hole_bytes)
				byte = 0;
			if (data[n] == byte)
				continue;
			CHECK(size == old_size && old_size > new_size && at + (off_t)n >= new_size &&
			    at + (off_t)n < end_of_block && data[n] == 0);
		}
	}
	inode_release(file);
	unmount_volume();
	fsck_image();

	/* The size asked for, grown back, reads zeroes past it. */
	if (size == new_size && new_size < old_size) {
		kern_memcpy(image, crafted, image_bytes);
		grow_and_check("big", new_size, old_size);
	}
	images_checked++;
}

/* Grows a file back to its old size and checks that the bytes past the new size read zeroes. */
static void
grow_and_check(
	const char *name,
	off_t new_size,
	off_t old_size)
{
	struct inode *file;
	off_t to;

	mount_volume(0);
	file = find_file(name);
	truncate_to(file, old_size, 0);
	to = new_size + 3 * (off_t)BLOCK;
	if (to > old_size)
		to = old_size;
	check_zeroes(file, new_size, to);
	if (old_size > 3 * (off_t)BLOCK)
		check_zeroes(file, old_size - 3 * (off_t)BLOCK > new_size ? old_size - 3 * (off_t)BLOCK : new_size,
		    old_size);
	inode_release(file);
	unmount_volume();
}

/* Takes an image for the disk, dropping what the cache holds of the old one. */
static void
load_image(
	const uint8_t *from)
{
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	kern_memcpy(image, from, image_bytes);
}

/* Mounts the volume on /vol. */
static void
mount_volume(
	unsigned flags)
{
	struct fat_mount_args args;
	struct path directory;

	/* The first mount keeps the image for the scenarios to start from. */
	if (empty_image == NULL) {
		empty_image = malloc(image_bytes);
		base_image = malloc(image_bytes);
		start_image = malloc(image_bytes);
		crafted = malloc(image_bytes);
		CHECK(empty_image != NULL && base_image != NULL && start_image != NULL && crafted != NULL);
		kern_memcpy(empty_image, image, image_bytes);
		vm_resize_published = 1;
		sleeps_move_clock = 1;
	}
	CHECK(buf_direct_prepare(volume_disk, 0, (uint32_t)volume_disk->d_block_count, 1) == 0);
	thread_entry = NULL;
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sda";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", flags, &args, &volume) == 0);
	path_release(&directory);
	reclaim_entry = thread_entry;
	reclaim_argument = thread_argument;
}

/* Unmounts the volume, the reclaim worker running first. */
static void
unmount_volume(
	void)
{
	if (reclaim_entry != NULL) {
		thread_entry = reclaim_entry;
		thread_argument = reclaim_argument;
		worker_pass();
	}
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

/* Makes a regular file of a size in the root, filled with the pattern. */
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
	found = NULL;
	CHECK(inode_lookup(volume->m_root, &component, &found) == 0);
	return found;
}

/* Truncates the way ftruncate(2) does. */
static void
truncate_to(
	struct inode *file,
	off_t size,
	int wanted)
{
	int error;

	error = inode_truncate_limited_cred(file, size, UINT64_MAX, NULL, NULL);
	if (error != wanted)
		printf("truncate to %llu answered %d\n", (unsigned long long)size, error);
	CHECK(error == wanted);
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
		for (n = 0; n < amount; n++) {
			if (data[n] != 0) {
				printf("byte %02x at %llu is not zero\n", data[n], (unsigned long long)(at + (off_t)n));
				CHECK(!"bytes past the length did not read zero");
			}
		}
	}
}

/* Reads the pattern over a range. */
static void
check_pattern(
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
			CHECK(data[n] == pattern_at(at + (off_t)n));
	}
}

/* The bytes of the file at an offset, never zero. */
static uint8_t
pattern_at(
	off_t at)
{
	return (uint8_t)(1U + ((uint64_t)at / 4096U * 7U + (uint64_t)at % 251U) % 255U);
}

/* The first sector of the block of a file at an offset. */
static void
sector_of(
	struct inode *file,
	off_t offset,
	uint64_t *sector)
{
	struct inode_data_extent extent;

	CHECK(file->i_op->data_map(file, offset, PAGE, INODE_DATA_READ, NULL, &extent) == 0);
	CHECK(extent.kind == INODE_DATA_MAPPED);
	*sector = extent.sector;
}

/*
 * Writes, past the volume, the locator of a snapshot area with room for a
 * number of records, and its control sector with no snapshot in progress.
 */
static void
snapshot_area(
	uint32_t end,
	uint32_t records)
{
	uint8_t *locator;
	uint8_t *control;

	locator = image + (size_t)end * TEST_SECTOR;
	control = locator + TEST_SECTOR;
	kern_memset(locator, 0, 2U * TEST_SECTOR);
	kern_memcpy(locator, "ZSL1", 4);
	area_put(locator + 4, 1, 4);
	area_put(locator + 8, records * 2U + 1U, 4);
	area_put(locator + 16, end, 8);
	area_put(locator + 24, end, 8);
	area_put(locator + 32, area_digest(locator), 4);

	kern_memcpy(control, "ZSN1", 4);
	area_put(control + 4, 1, 4);
	area_put(control + 16, records, 4);
	area_put(control + 24, end, 8);
	area_put(control + 32, area_digest(control), 4);
}

/* Creates or deletes the snapshot of the volume. */
static void
snapshot_command(
	uint32_t command)
{
	struct snapshot_control request;
	int error;

	kern_memset(&request, 0, sizeof(request));
	request.size = sizeof(request);
	request.version = KERN_SNAPSHOT_VERSION;
	request.command = command;
	error = volume->m_type->snapshotctl(volume, &request);
	if (error != 0)
		printf("snapshot command %u answered %d\n", command, error);
	CHECK(error == 0);
}

/* The checksum over the first 32 bytes of a sector of a snapshot area (FNV-1a). */
static uint32_t
area_digest(
	const uint8_t *bytes)
{
	uint32_t value;
	unsigned n;

	value = 2166136261U;
	for (n = 0; n < 32U; n++) {
		value ^= bytes[n];
		value *= 16777619U;
	}
	return value;
}

/* Stores a number, least significant byte first. */
static void
area_put(
	uint8_t *bytes,
	uint64_t value,
	unsigned length)
{
	unsigned n;

	for (n = 0; n < length; n++)
		bytes[n] = (uint8_t)(value >> (8U * n));
}

/*
 * Takes the recording of a cut to new_size and makes, in crafted, the image
 * that has everything but the writes of the block the new end falls in.
 */
static void
cut_uncleared(
	off_t new_size,
	uint64_t sector)
{
	size_t first;
	size_t end;
	unsigned index;

	(void)new_size;
	kern_memcpy(image, start_image, image_bytes);
	first = (size_t)sector * TEST_SECTOR;
	end = first + BLOCK;
	for (index = 0; index < record_count; index++) {
		if (records[index].at < end && records[index].at + records[index].bytes > first)
			continue;
		apply_one(index);
	}
	kern_memcpy(crafted, image, image_bytes);
}

/* Mounts the image of an append cut short and checks what it shows past new_size. */
static void
check_append_image(
	off_t old_size,
	off_t new_size)
{
	static uint8_t data[100];
	struct file open_file;
	struct inode *file;
	off_t size;
	size_t n;

	mount_volume(0);
	file = find_file("big");
	size = file->i_size;
	CHECK(size == new_size || size == new_size + 100);
	kern_memset(&open_file, 0, sizeof(open_file));
	open_file.f_inode = file;
	open_file.f_ops = file->i_fop;
	if (size == new_size + 100) {
		CHECK(open_file.f_ops->pread(&open_file, data, sizeof(data), new_size) == (ssize_t)sizeof(data));
		for (n = 0; n < sizeof(data); n++)
			CHECK(data[n] == 0x6b || data[n] == 0);
	}
	truncate_to(file, old_size, 0);
	check_zeroes(file, size, old_size);
	inode_release(file);
	unmount_volume();
	images_checked++;
}

/* Whether a recorded write covers a sector. */
static int
written_over(
	uint64_t sector)
{
	size_t at;
	unsigned index;

	at = (size_t)sector * TEST_SECTOR;
	for (index = 0; index < record_count; index++) {
		if (records[index].at <= at && records[index].at + records[index].bytes > at)
			return 1;
	}
	return 0;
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
	truncate_to(file, size, 0);
	bad_reads = 0;
	kern_memset(bad_sectors, 0, sizeof(bad_sectors));
	CHECK(file->i_size == size);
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

/*
 * Makes a file whose truncate to a few bytes can be cut short: data at its
 * start, behind the single indirect and behind the double indirect.  The
 * blocks behind the double indirect are freed before the single indirect
 * block is read.
 */
static void
make_tail_file(
	const char *name)
{
	static const unsigned blocks[] = { 0U, 12U, 12U + 1024U };
	struct inode *file;

	file = make_sparse(name, blocks, 3U);
	inode_release(file);
}

/* The files the mounted volume's worker holds, with none under way. */
static unsigned
tails_held(
	uint64_t *lost)
{
	unsigned count;
	unsigned running;

	test_tails(volume, &count, &running, lost);
	CHECK(running == 0U);
	return count;
}

/* Takes the disk away from a volume with held files and unmounts it by force. */
static void
revoked_unmount(
	unsigned held)
{
	struct mount *mounted;
	uint64_t lost;

	/* The files are held and cached before the disk goes. */
	mounted = volume;
	CHECK(tails_held(&lost) == held);
	CHECK(inode_cache_mount_count(mounted) >= held);
	disk_media_revoke(volume_disk);
	CHECK(unmount("/vol", MNT_FORCE) == 0);

	/* The worker ended and let them go before the pages were thrown away. */
	CHECK(discarded == 1U && discard_worker_exited && discard_tails == 0U);
	CHECK(inode_cache_mount_count(mounted) == 0U);
}

/* Mounts a second disk, over the same image, and reads a file of it. */
static void
mount_second(
	const char *name,
	off_t bytes)
{
	struct fat_mount_args args;
	struct path directory;
	struct disk *second;
	struct inode *file;
	struct mount *first;

	second = disk_alloc();
	CHECK(second != NULL);
	kern_strcpy(second->d_name, "sdb");
	second->d_block_size = volume_disk->d_block_size;
	second->d_block_count = volume_disk->d_block_count;
	second->d_max_transfer_blocks = volume_disk->d_max_transfer_blocks;
	second->d_ops = volume_disk->d_ops;
	CHECK(disk_create(second) == 0);
	first = volume;
	kern_memset(&args, 0, sizeof(args));
	args.fspec = "sdb";
	path_set(&directory, mount_root_get_ref(), &root_inode);
	mount_release(directory.p_mount);
	CHECK(mount_at("ufs", &directory, "vol", 0, &args, &volume) == 0);
	path_release(&directory);
	CHECK(volume == first);

	/* The file the new disk has under the name, and its number, not the old one. */
	file = find_file(name);
	CHECK(file->i_size == bytes);
	check_pattern(file, 0, bytes);
	inode_release(file);
	CHECK(unmount("/vol", 0) == 0);
}

/* Runs the mount's worker until it waits for more to do. */
static void
run_worker(
	void)
{
	thread_entry = reclaim_entry;
	thread_argument = reclaim_argument;
	worker_pass();
}

/* Unmounts the volume, the worker running only to its end. */
static void
unmount_held(
	void)
{
	thread_entry = reclaim_entry;
	thread_argument = reclaim_argument;
	CHECK(unmount("/vol", 0) == 0);
	(void)buf_reclaim((size_t)1U << 30, 0);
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

/*
 * Commits what a step of the reclaim left.  The lock it watches is also let
 * go inside an operation, where nothing may be committed yet.
 */
static void
commit_after_step(
	void)
{
	if (test_in_operation(volume)) {
		watched_armed = 1;
		return;
	}
	commit_after_operation();
}

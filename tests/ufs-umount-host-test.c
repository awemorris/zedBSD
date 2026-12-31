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
 *   told-lost        content given up after the stop was told fails no second unmount
 *   told-private     a private mount, with nobody to tell, goes at once
 *   told-read-only   a read-only mount has not stopped
 *   left-written     what is left is written, but for the bad blocks, which are given up
 *   left-first       the unmount that fails for the stop has written what it could
 *   left-late        a volume that stops as its inodes go still writes its lines
 *   left-limit       failing writes end after a minute, and the unmount with them
 *   left-long        one command of a minute and a half ends the writes of an unmount
 *   left-reseal      the closed transaction goes to a disk that works again
 *   left-uncommitted what was never committed does not reach the disk
 *   left-gone        a removed medium takes nothing, and nothing waits for it
 *   left-neighbour   the lines before and after a partition stay
 *   left-healthy     a healthy unmount gives up nothing
 *   short-keeps      a want of memory keeps the volume mounted and its lines
 *   short-mixed      the same beside blocks that are bad
 *   short-slow       the same when each write takes seconds to find no memory
 *   short-once       one write short of memory, at each place, loses nothing
 *   short-reseal     memory short for the closed transaction alone
 *   snapshot-stopped  an active snapshot keeps no volume mounted that takes no writes
 *   snapshot-refused  a volume whose unmount fails after its snapshot's disk went is used on
 *   mount-fails      a mount that fails leaves no line behind
 *   mount-fails-short  but for a want of memory
 *   mount-fails-raw  and leaves what was there before it
 *
 * Build and run it with tests/ufs-umount-host-test.sh.  The last line of a
 * scenario that passes is "NAME: PASS".
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "volume-host-harness.inc"
#include <uapi/snapshot.h>

/* The first block of the lines the scenarios write beside the file system, in its free space. */
#define TEST_LINE		40000U

/* The blocks of a line. */
#define TEST_LINE_BLOCKS	8U

/* The lines written beside the volume in one scenario, and what the first of them hold. */
#define TEST_LINES		12U
#define TEST_VALUE		0x61U

/* The lines of the log that say that an unmount fails for the stop, that lines are given up, and that memory was short. */
static unsigned told_said;
static unsigned discarded_said;
static unsigned memory_said;

/* The file the lines written beside the volume are of, or 0 for the volume's own. */
static uint64_t line_owner;

/* The lines of the log that say that content was given up. */
static unsigned given_up_said;

/* Whether the volume stops as its inodes are let go, with new lines in the cache. */
static int stop_late;

/* The disk with a commit in its journal and not in its file system. */
static uint8_t *sealed;

/* The volume's own type, and one like it whose unmount fails after the volume prepared it. */
static const struct filesystem_type *volume_type;
static struct filesystem_type refusing_type;
static int refusing_error;

/* What the page phase of a stopped volume answers, once, and how often it ran. */
static int pages_answer;
static unsigned pages_taken;

static void scenario_healthy(void);
static void scenario_told_sync(void);
static void scenario_told_unmount(void);
static void scenario_told_busy(void);
static void scenario_told_pages(void);
static void scenario_told_lost(void);
static void scenario_told_private(void);
static void scenario_told_read_only(void);
static void scenario_left_written(void);
static void scenario_left_first(void);
static void scenario_left_late(void);
static void scenario_left_limit(void);
static void scenario_left_long(void);
static void scenario_left_reseal(void);
static void scenario_left_uncommitted(void);
static void scenario_left_gone(void);
static void scenario_left_neighbour(void);
static void scenario_left_healthy(void);
static void scenario_short_keeps(void);
static void scenario_short_mixed(void);
static void scenario_short_slow(void);
static void scenario_short_once(void);
static void scenario_short_reseal(void);
static void scenario_snapshot_stopped(void);
static void scenario_snapshot_refused(void);
static void refuse_unmount(int error);
static int refused_unmount(struct mount *mountp);
static void scenario_mount_fails(void);
static void scenario_mount_fails_short(void);
static void scenario_mount_fails_raw(void);
static void late_flush(void);
static void read_log(const char *line);
static int volume_mount_error(int flags);
static uint64_t dirty_bytes(void);
static unsigned lines_there(unsigned count, uint8_t value);
static void memory_short(int is);
static void nothing_left(uint64_t clean);
static void fail_commit(void);
static void change_file_system(void);
static void keep_sealed(const struct bio *bio, int error);
void __real_inode_cache_purge_mount(struct mount *mountp);
void __wrap_inode_cache_purge_mount(struct mount *mountp);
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
	{ "told-lost", scenario_told_lost },
	{ "told-private", scenario_told_private },
	{ "told-read-only", scenario_told_read_only },
	{ "left-written", scenario_left_written },
	{ "left-first", scenario_left_first },
	{ "left-late", scenario_left_late },
	{ "left-limit", scenario_left_limit },
	{ "left-long", scenario_left_long },
	{ "left-reseal", scenario_left_reseal },
	{ "left-uncommitted", scenario_left_uncommitted },
	{ "left-gone", scenario_left_gone },
	{ "left-neighbour", scenario_left_neighbour },
	{ "left-healthy", scenario_left_healthy },
	{ "short-keeps", scenario_short_keeps },
	{ "short-mixed", scenario_short_mixed },
	{ "short-slow", scenario_short_slow },
	{ "short-once", scenario_short_once },
	{ "short-reseal", scenario_short_reseal },
	{ "snapshot-stopped", scenario_snapshot_stopped },
	{ "snapshot-refused", scenario_snapshot_refused },
	{ "mount-fails", scenario_mount_fails },
	{ "mount-fails-short", scenario_mount_fails_short },
	{ "mount-fails-raw", scenario_mount_fails_raw }
};

/* Runs the scenario its first argument names on the image its second names. */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* One scenario has a volume that shares its first and last line with a neighbour. */
	if (argc > 1 && kern_strcmp(argv[1], "left-neighbour") == 0) {
		partition_shift = 4;
		partition_tail = 4;
	}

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

/*
 * Between the unmount that told of the stop and the next one the background
 * writer goes on, and gives up content of a bad block: the log names it, and
 * the next unmount still ends.
 */
static void
scenario_told_lost(void)
{
	uint64_t clean;
	unsigned n;

	clean = dirty_bytes();
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	ANSWER(mount_sync_all(), EIO);
	line_owner = IO_CONTENT_UNKNOWN;
	dirty_lines(TEST_LINES, TEST_VALUE);
	bad_sectors[TEST_LINE] = 1;
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(told_said == 1);
	for (n = 0; n < 4U; n++) {
		ticks += kern_ms_to_ticks(10000);
		ANSWER(mount_sync_backend(volume), 0);
	}
	CHECK(given_up_said == 1);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(told_said == 1);
	bad_sectors[TEST_LINE] = 0;
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES - 1U);
	nothing_left(clean);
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

/*
 * The second unmount of a stopped volume writes the lines the disk takes and
 * gives up those of the bad blocks: nothing of the volume waits any more.
 */
static void
scenario_left_written(void)
{
	uint64_t clean;
	unsigned flags;

	/* With a journal and without one. */
	for (flags = 0; flags < 2; flags++) {
		clean = dirty_bytes();
		volume_mount(flags == 0 ? 0 : MOUNT_NO_JOURNAL);
		ANSWER(mount_sync_all(), 0);
		stop_volume();
		dirty_lines(TEST_LINES, (uint8_t)(TEST_VALUE + flags));
		bad_sectors[TEST_LINE] = 1;
		bad_sectors[TEST_LINE + 5U * TEST_LINE_BLOCKS] = 1;
		ANSWER(unmount("/vol", 0), EIO);
		CHECK(discarded_said == flags);
		ANSWER(unmount("/vol", 0), 0);
		CHECK(discarded_said == flags + 1U);
		CHECK(lines_there(TEST_LINES, (uint8_t)(TEST_VALUE + flags)) == TEST_LINES - 2U);
		bad_sectors[TEST_LINE] = 0;
		bad_sectors[TEST_LINE + 5U * TEST_LINE_BLOCKS] = 0;
		nothing_left(clean);
	}
}

/* The unmount that fails to tell of the stop has written the lines: a user who takes the medium away loses none. */
static void
scenario_left_first(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	dirty_lines(TEST_LINES, TEST_VALUE);
	ANSWER(unmount("/vol", 0), EIO);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 0);
}

/* The volume stops when nothing can refuse the unmount any more, with lines that were never tried. */
static void
scenario_left_late(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	stop_late = 1;
	ANSWER(unmount("/vol", 0), 0);
	CHECK(stop_late == 0);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES);
	CHECK(discarded_said == 0);
	nothing_left(clean);
}

/* Writes that fail after a long wait end after a minute of it: the unmount gives up the rest. */
static void
scenario_left_limit(void)
{
	uint64_t clean;
	uint64_t start;

	clean = dirty_bytes();
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	dirty_lines(100, TEST_VALUE);
	write_error = EIO;
	fail_cost = kern_ms_to_ticks(6000);
	ANSWER(unmount("/vol", 0), EIO);
	start = ticks;
	ANSWER(unmount("/vol", 0), 0);
	CHECK(ticks - start >= kern_ms_to_ticks(60000));
	CHECK(ticks - start < kern_ms_to_ticks(70000));
	CHECK(discarded_said == 1);
	write_error = 0;
	nothing_left(clean);
}

/* A disk that fails each command after 90 seconds, with changes in the journal too: one command an unmount. */
static void
scenario_left_long(void)
{
	uint64_t clean;
	uint64_t start;
	unsigned n;

	clean = dirty_bytes();
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	fail_commit();
	dirty_lines(TEST_LINES, TEST_VALUE);
	write_error = EIO;
	fail_cost = kern_ms_to_ticks(90000);
	for (n = 0; n < 2; n++) {
		start = ticks;
		ANSWER(unmount("/vol", 0), n == 0 ? EIO : 0);
		CHECK(ticks - start < kern_ms_to_ticks(91000));
	}
	CHECK(discarded_said == 1);
	write_error = 0;
	nothing_left(clean);
}

/* The transaction whose seal failed reaches the disk when that works again before the unmount. */
static void
scenario_left_reseal(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("saved");
	fail_commit();
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("saved"));
	ANSWER(unmount("/vol", 0), 0);
}

/* The homes of a transaction the journal never held stay as they were: the next mount shows the state before it. */
static void
scenario_left_uncommitted(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	volume_mount(0);
	make_directory("before");
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	write_error = EIO;
	(void)mount_sync_backend(volume);
	CHECK(stops_said == 1);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 1);
	write_error = 0;
	nothing_left(clean);
	volume_mount(0);
	CHECK(have_directory("before"));
	CHECK(!have_directory("lost"));
	ANSWER(unmount("/vol", 0), 0);
}

/* A medium taken away from a stopped volume gets no request, and the cache keeps nothing for it. */
static void
scenario_left_gone(void)
{
	uint64_t clean;
	unsigned writes;

	clean = dirty_bytes();
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("lost");
	dirty_lines(TEST_LINES, TEST_VALUE);
	stop_volume();
	disk_media_revoke(volume_disk);
	writes = write_requests;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(write_requests == writes);
	CHECK(discarded_said == 1);
	CHECK(dirty_bytes() == clean);
}

/* The blocks the volume's first and last line share with a neighbour are not the volume's to give up. */
static void
scenario_left_neighbour(void)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;
	struct disk *whole;
	uint64_t last;
	unsigned n;

	whole = volume_disk->d_parent;
	last = partition_shift + volume_disk->d_block_count;
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	kern_memset(data, TEST_VALUE, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	ANSWER(disk_write_context(whole, 0, 1, data, &context), 0);
	ANSWER(disk_write_context(whole, last, 1, data, &context), 0);
	write_error = EIO;
	dirty_lines(TEST_LINES, TEST_VALUE);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 1);

	/* The disk works again: the neighbour's blocks are written, the volume's are not. */
	write_error = 0;
	ticks += kern_ms_to_ticks(60000);
	for (n = 0; n < 3; n++)
		(void)buf_sync(whole);
	CHECK(image[-(long)(partition_shift * TEST_SECTOR)] == TEST_VALUE);
	CHECK(image[volume_disk->d_block_count * TEST_SECTOR] == TEST_VALUE);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == 0);
}

/* What waits in the cache when a healthy volume goes is written later, as ever. */
static void
scenario_left_healthy(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	during_flush_number = flushes + 1U;
	during_flush = late_flush;
	ANSWER(unmount("/vol", 0), 0);
	CHECK(during_flush == NULL);
	CHECK(discarded_said == 0);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES);
}

/* Memory runs out for the last writes: nothing is given up, and the unmount after it is back writes them all. */
static void
scenario_short_keeps(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	dirty_lines(TEST_LINES, TEST_VALUE);
	memory_short(1);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), ENOMEM);
	ANSWER(unmount("/vol", 0), ENOMEM);
	CHECK(memory_said == 3);
	memory_short(0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 0);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES);
	nothing_left(clean);
}

/* The same with two bad blocks among them, which alone are given up. */
static void
scenario_short_mixed(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	dirty_lines(TEST_LINES, TEST_VALUE);
	bad_sectors[TEST_LINE] = 1;
	bad_sectors[TEST_LINE + TEST_LINE_BLOCKS] = 1;
	memory_short(1);
	nomem_from = TEST_LINE + 2U * TEST_LINE_BLOCKS;
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), ENOMEM);
	memory_short(0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 1);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES - 2U);
	bad_sectors[TEST_LINE] = 0;
	bad_sectors[TEST_LINE + TEST_LINE_BLOCKS] = 0;
	nothing_left(clean);
}

/* Each write waits seven seconds for memory: the unmount ends after a minute and still gives up nothing. */
static void
scenario_short_slow(void)
{
	uint64_t start;

	volume_mount(MOUNT_NO_JOURNAL);
	ANSWER(mount_sync_all(), 0);
	stop_volume();
	dirty_lines(TEST_LINES * 4U, TEST_VALUE);
	memory_short(1);
	fail_cost = kern_ms_to_ticks(7000);
	ANSWER(unmount("/vol", 0), EIO);
	start = ticks;
	ANSWER(unmount("/vol", 0), ENOMEM);
	CHECK(ticks - start < kern_ms_to_ticks(75000));
	memory_short(0);
	ANSWER(unmount("/vol", 0), 0);
	CHECK(discarded_said == 0);
	CHECK(lines_there(TEST_LINES * 4U, TEST_VALUE) == TEST_LINES * 4U);
}

/* One write of the last ones finds no memory, whichever it is: the directory is there afterwards. */
static void
scenario_short_once(void)
{
	char name[4];
	unsigned place;
	unsigned tries;
	int error;

	for (place = 0; place < 26U; place++) {
		name[0] = 's';
		name[1] = (char)('a' + place);
		name[2] = '\0';
		volume_mount(0);
		ANSWER(mount_sync_all(), 0);
		make_directory(name);
		fail_commit();
		nomem_after = (int)place;
		error = EIO;
		for (tries = 0; tries < 4U && error != 0; tries++) {
			error = unmount("/vol", 0);
			CHECK(error == 0 || error == EIO || error == ENOMEM);
		}
		CHECK(error == 0);
		nomem_after = -1;
		volume_mount(0);
		CHECK(have_directory(name));
		ANSWER(unmount("/vol", 0), 0);
	}
}

/* Memory is short only for the closed transaction: that alone keeps the volume mounted. */
static void
scenario_short_reseal(void)
{
	struct buf_left left;
	uint64_t journal;

	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	for (journal = 0; journal < image_bytes / TEST_SECTOR; journal++) {
		if (kern_memcmp(image + journal * TEST_SECTOR, "ZUJ3", 4) == 0)
			break;
	}
	CHECK(journal < image_bytes / TEST_SECTOR);
	make_directory("saved");
	fail_commit();

	/* The lines that can go have gone before memory runs out. */
	ticks += kern_ms_to_ticks(60000);
	flusher_pass();
	memory_short(1);
	nomem_from = journal;
	nomem_end = journal + 8192U;
	kern_memset(&left, 0, sizeof(left));
	buf_write_left(volume_disk, BUF_LAST_WRITE_MS, &left);
	CHECK(left.no_memory == 0 && left.failed == 0 && left.ended == 0);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), ENOMEM);
	memory_short(0);
	ANSWER(unmount("/vol", 0), 0);
	volume_mount(0);
	CHECK(have_directory("saved"));
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * A snapshot keeps a volume that takes writes mounted until it is deleted.
 * One that takes none cannot delete it: the unmount takes its disk away, and
 * the snapshot is there again at the next mount.
 */
static void
scenario_snapshot_stopped(void)
{
	struct snapshot_control request;

	kern_memset(&request, 0, sizeof(request));
	volume_mount(0);
	request.command = KERN_SNAPSHOT_CREATE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	ANSWER(unmount("/vol", 0), EBUSY);
	stop_volume();
	request.command = KERN_SNAPSHOT_DELETE;
	ANSWER(mount_snapshotctl(volume, &request), EROFS);
	ANSWER(unmount("/vol", 0), EIO);
	ANSWER(unmount("/vol", 0), 0);

	/* The same for a volume mounted read-only. */
	volume_mount(MOUNT_READ_ONLY);
	request.command = KERN_SNAPSHOT_STATUS;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) != 0 && request.device[0] != '\0');
	ANSWER(unmount("/vol", 0), 0);

	/* A writable mount deletes it. */
	volume_mount(0);
	request.command = KERN_SNAPSHOT_DELETE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/*
 * An unmount that fails after the snapshot's disk went leaves a volume that
 * answers without that disk, stopped or mounted read-only, and that the next
 * unmount ends.  No step of the file system fails there by itself.
 */
static void
scenario_snapshot_refused(void)
{
	struct snapshot_control request;
	unsigned turn;

	kern_memset(&request, 0, sizeof(request));
	volume_mount(0);
	make_directory("kept");
	request.command = KERN_SNAPSHOT_CREATE;
	ANSWER(mount_snapshotctl(volume, &request), 0);

	/* The volume that stopped first, and then the one mounted read-only. */
	stop_volume();
	ANSWER(unmount("/vol", 0), EIO);
	for (turn = 0; turn < 2U; turn++) {
		if (turn == 1U)
			volume_mount(MOUNT_READ_ONLY);
		request.command = KERN_SNAPSHOT_STATUS;
		ANSWER(mount_snapshotctl(volume, &request), 0);
		CHECK(request.device[0] != '\0');

		/* The unmount fails with the disk gone. */
		refuse_unmount(turn == 0 ? EIO : EBUSY);
		ANSWER(unmount("/vol", 0), turn == 0 ? EIO : EBUSY);
		volume->m_type = volume_type;

		/* The volume answers: its names, its snapshot's state, a sync. */
		CHECK(have_directory("kept"));
		CHECK(!have_directory("never"));
		ANSWER(mount_snapshotctl(volume, &request), 0);
		CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) != 0 && request.device[0] == '\0');
		request.command = KERN_SNAPSHOT_DELETE;
		ANSWER(mount_snapshotctl(volume, &request), EROFS);
		ANSWER(mount_sync_all(), 0);
		ANSWER(unmount("/vol", 0), 0);
	}

	/* The snapshot is there again, and a writable mount deletes it. */
	volume_mount(0);
	CHECK(have_directory("kept"));
	request.command = KERN_SNAPSHOT_STATUS;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	CHECK((request.flags & KERN_SNAPSHOT_F_ACTIVE) != 0 && request.device[0] != '\0');
	request.command = KERN_SNAPSHOT_DELETE;
	ANSWER(mount_snapshotctl(volume, &request), 0);
	ANSWER(unmount("/vol", 0), 0);
}

/* Makes the volume's next unmounts fail with an error after the volume prepared them. */
static void
refuse_unmount(
	int error)
{
	volume_type = volume->m_type;
	refusing_type = *volume_type;
	refusing_type.prepare_unmount = refused_unmount;
	refusing_error = error;
	volume->m_type = &refusing_type;
}

/* Prepares an unmount as the volume does, and then fails it. */
static int
refused_unmount(
	struct mount *mountp)
{
	int error;

	error = volume_type->prepare_unmount(mountp);
	CHECK(error == 0);
	return refusing_error;
}

/* A mount whose replay cannot be written leaves nothing of it; the disk that works again is mounted whole. */
static void
scenario_mount_fails(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	change_file_system();
	write_error = EIO;
	CHECK(volume_mount_error(0) != 0);
	CHECK(discarded_said == 1);
	write_error = 0;
	nothing_left(clean);
	volume_mount(0);
	CHECK(have_directory("kept"));
	ANSWER(unmount("/vol", 0), 0);
}

/* The same for want of memory gives up nothing, and the lines are written later. */
static void
scenario_mount_fails_short(void)
{
	uint64_t clean;

	clean = dirty_bytes();
	change_file_system();
	memory_short(1);
	CHECK(volume_mount_error(0) != 0);
	CHECK(discarded_said == 0);
	memory_short(0);
	ANSWER(buf_sync(volume_disk), 0);
	nothing_left(clean);
	volume_mount(0);
	CHECK(have_directory("kept"));
	ANSWER(unmount("/vol", 0), 0);
}

/* What somebody wrote to the disk itself, and it could not take, is not the failed mount's to give up. */
static void
scenario_mount_fails_raw(void)
{
	change_file_system();
	dirty_lines(TEST_LINES, TEST_VALUE);
	write_error = EIO;
	CHECK(volume_mount_error(0) != 0);
	CHECK(discarded_said == 0);
	write_error = 0;
	ticks += kern_ms_to_ticks(60000);
	ANSWER(buf_sync(volume_disk), 0);
	CHECK(lines_there(TEST_LINES, TEST_VALUE) == TEST_LINES);
}

/* Dirties lines beside the volume while its last flush runs. */
static void
late_flush(void)
{
	dirty_lines(TEST_LINES, TEST_VALUE);
}

/* Lets the inodes go, and then stops the volume with new lines in the cache when a scenario asks for it. */
void
__wrap_inode_cache_purge_mount(
	struct mount *mountp)
{
	__real_inode_cache_purge_mount(mountp);
	if (!stop_late || mountp != volume)
		return;
	stop_late = 0;
	dirty_lines(TEST_LINES, TEST_VALUE);
	stop_volume();
}

/* Counts the lines of the log about an unmount. */
static void
read_log(
	const char *line)
{
	if (strstr(line, "the unmount fails once to say so") != NULL)
		told_said++;
	if (strstr(line, "had not taken are discarded") != NULL)
		discarded_said++;
	if (strstr(line, "memory was short for the last writes") != NULL)
		memory_said++;
	if (strstr(line, "given up, as they could not be written") != NULL)
		given_up_said++;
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
	context.content_owner = line_owner;
	for (n = 0; n < count; n++)
		CHECK(disk_write_context(volume_disk, TEST_LINE + (uint64_t)n * TEST_LINE_BLOCKS, 1, data, &context) == 0);
	CHECK(dirty_bytes() > before);
	volume_disk->d_flags = flags;
}

/* How many of the lines are on the disk with a value. */
static unsigned
lines_there(
	unsigned count,
	uint8_t value)
{
	uint64_t at;
	unsigned there;
	unsigned n;

	there = 0;
	for (n = 0; n < count; n++) {
		at = (TEST_LINE + (uint64_t)n * TEST_LINE_BLOCKS) * TEST_SECTOR;
		if (image[at] == value)
			there++;
	}
	return there;
}

/* The bytes the cache holds dirty. */
static uint64_t
dirty_bytes(void)
{
	struct bufcache_stats stats;

	buf_get_stats(&stats);
	return stats.dirty_bytes;
}

/* Takes the memory of every write away, or gives it back. */
static void
memory_short(
	int is)
{
	nomem_from = 0;
	nomem_end = UINT64_MAX;
	nomem_left = 0;
	if (is)
		nomem_left = 1000000U;
}

/* The volume that went left no line behind: the disk that works now gets nothing, and can be emptied. */
static void
nothing_left(
	uint64_t clean)
{
	unsigned writes;

	CHECK(dirty_bytes() == clean);
	writes = write_requests;
	ticks += kern_ms_to_ticks(60000);
	flusher_pass();
	CHECK(write_requests == writes);
	ANSWER(buf_invalidate_disk(volume_disk, 0), 0);
}

/* Fails the seal of what was changed, which stops the volume; the disk writes again after that. */
static void
fail_commit(void)
{
	unsigned said;

	said = stops_said;
	write_error = EIO;
	(void)mount_sync_backend(volume);
	write_error = 0;
	CHECK(stops_said == said + 1U);
}

/* Leaves a volume whose journal holds a directory its file system does not have yet. */
static void
change_file_system(void)
{
	volume_mount(0);
	ANSWER(mount_sync_all(), 0);
	make_directory("kept");
	each_request = keep_sealed;
	ANSWER(mount_sync_all(), 0);
	each_request = NULL;
	CHECK(sealed != NULL);
	ANSWER(unmount("/vol", 0), 0);
	ANSWER(buf_invalidate_disk(volume_disk, BUF_INVALIDATE_DISCARD), 0);
	kern_memcpy(image, sealed, image_bytes);
}

/* Keeps the disk as it is after a commit's second flush, which makes its record durable. */
static void
keep_sealed(
	const struct bio *bio,
	int error)
{
	static unsigned done;

	if (bio->b_op != BIO_FLUSH || error != 0)
		return;
	done++;
	if (done != 2)
		return;
	sealed = malloc(image_bytes);
	CHECK(sealed != NULL);
	kern_memcpy(sealed, image, image_bytes);
}

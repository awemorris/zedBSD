/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's buffer cache and disk layer on the host over a disk with
 * bad sectors, and looks at which blocks reach the disk, which are given up
 * and what the syncs answer.
 *
 * The sources and the harness are those of ufs-sync-stop-host-test.c; see
 * volume-host-harness.inc.  The image is a freshly formatted volume of
 * 63 MiB that nothing mounts: the scenarios write its blocks through the
 * cache themselves, each with the owner a file system would name (0 for
 * metadata).
 *
 * The rules checked: a block whose bytes a write can still put on the disk
 * reaches it; content that fails three syncs apart is given up and told, and
 * only blocks tested by themselves are; metadata that fails three syncs apart
 * is told as used up; the failed lines of one sync take about ten seconds in
 * all its steps.
 *
 *   line-mixed        content of two files and metadata share a line
 *   line-skip         two bad lines among forty
 *   line-skip-vector  the same on a disk that takes page lists
 *   line-budget       slow bad metadata lines and a good one behind them
 *   edge-adjacent     the good blocks next to a bad one are written
 *   edge-untested     only the block a slow disk had time to test is given up
 *   edge-start        a partition that begins inside a line
 *   edge-three-steps  slow bad content in the three steps of a volume's sync
 *   edge-suspect      a slow bad metadata line judged in three syncs
 *   edge-barrier      a barrier over slow bad content admits it was cut
 *   edge-stuck        a line whose only bad block nobody wrote
 *   edge-range        a range's write answers for its own blocks alone
 *   edge-read-bad     the rest of a line stays readable after a block is lost
 *   suspect-once      the last failed line is tried first once in a sync
 *   claim-skip        a claimed block is not written, nor believed afterwards
 *   lose-room         no block is given up without being told
 *   one-sync          the three steps of one sync count a failure once
 *   line-through      a write through answers for its own blocks
 *   timeout-after     a sector that times out does not starve the lines past it
 *   timeout-suspect   a pass ended by the line tried first goes on where it was
 *
 * Build and run it with tests/ufs-bad-sector-host-test.sh.  The last line of
 * a scenario that passes is "NAME: PASS".
 */

#include "volume-host-harness.inc"

/* The first block of the lines most scenarios write. */
#define TEST_LINE	800U

/* The blocks of a line of a 512-byte disk. */
#define TEST_LINE_BLOCKS	8U

static void scenario_line_mixed(void);
static void scenario_line_skip(void);
static void scenario_line_skip_vector(void);
static void scenario_line_budget(void);
static void scenario_edge_adjacent(void);
static void scenario_edge_untested(void);
static void scenario_edge_start(void);
static void scenario_edge_three_steps(void);
static void scenario_edge_suspect(void);
static void scenario_edge_barrier(void);
static void scenario_edge_stuck(void);
static void scenario_edge_range(void);
static void scenario_edge_read_bad(void);
static void scenario_suspect_once(void);
static void scenario_claim_skip(void);
static void scenario_lose_room(void);
static void scenario_one_sync(void);
static void scenario_line_through(void);
static void scenario_timeout_after(void);
static void scenario_timeout_suspect(void);
static void bad(uint64_t sector, int is);
static void pass_time(uint64_t ms);
static int put_answer(uint64_t block, uint64_t owner, uint8_t value);
static void put_block(uint64_t block, uint64_t owner, uint8_t value);
static uint8_t image_byte(uint64_t block);
static int one_sync(void);
static void three_steps(void);
static void line_skip(int vector);
static unsigned note_lost(const struct disk_tries *tries, unsigned from, unsigned seen);

/* What the last sync of one_sync() or three_steps() learnt. */
static struct disk_tries learnt;

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "line-mixed", scenario_line_mixed },
	{ "line-skip", scenario_line_skip },
	{ "line-skip-vector", scenario_line_skip_vector },
	{ "line-budget", scenario_line_budget },
	{ "edge-adjacent", scenario_edge_adjacent },
	{ "edge-untested", scenario_edge_untested },
	{ "edge-start", scenario_edge_start },
	{ "edge-three-steps", scenario_edge_three_steps },
	{ "edge-suspect", scenario_edge_suspect },
	{ "edge-barrier", scenario_edge_barrier },
	{ "edge-stuck", scenario_edge_stuck },
	{ "edge-range", scenario_edge_range },
	{ "edge-read-bad", scenario_edge_read_bad },
	{ "suspect-once", scenario_suspect_once },
	{ "claim-skip", scenario_claim_skip },
	{ "lose-room", scenario_lose_room },
	{ "one-sync", scenario_one_sync },
	{ "line-through", scenario_line_through },
	{ "timeout-after", scenario_timeout_after },
	{ "timeout-suspect", scenario_timeout_suspect }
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

	/* One scenario's volume is a partition that begins inside a line. */
	if (argc >= 2 && kern_strcmp(argv[1], "edge-start") == 0)
		partition_shift = 4;

	/* The harness runs it. */
	status = run_scenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]), argc, argv);
	return status;
}

/* Marks a sector of the volume bad or good. */
static void
bad(
	uint64_t sector,
	int is)
{
	CHECK(sector < TEST_BAD_SECTORS);
	bad_sectors[sector] = (uint8_t)is;
}

/* Lets time pass, as between two syncs a user asks for. */
static void
pass_time(
	uint64_t ms)
{
	ticks += ms;
}

/* Writes one block of the volume through the cache for an owner, and answers what the write did. */
static int
put_answer(
	uint64_t block,
	uint64_t owner,
	uint8_t value)
{
	static uint8_t data[TEST_SECTOR];
	struct io_context context;

	kern_memset(data, value, sizeof(data));
	kern_memset(&context, 0, sizeof(context));
	context.content_owner = owner;
	return disk_write_context(volume_disk, block, 1, data, &context);
}

/* The same, for a write that is to succeed. */
static void
put_block(
	uint64_t block,
	uint64_t owner,
	uint8_t value)
{
	CHECK(put_answer(block, owner, value) == 0);
}

/* The first byte of a block of the volume as it is on the disk. */
static uint8_t
image_byte(
	uint64_t block)
{
	return image[block * TEST_SECTOR];
}

/* One sync of the disk, some seconds after the last; what it learnt is left in learnt. */
static int
one_sync(void)
{
	int error;

	pass_time(5000);
	kern_memset(&learnt, 0, sizeof(learnt));
	learnt.started = clock_ticks();
	error = disk_sync_counted(volume_disk, &learnt);
	printf("sync %d content %d used up %d lost %u\n", error, learnt.content_error, learnt.used_up, learnt.lost_count);
	return error;
}

/* The three steps a volume's sync takes with one record of the sync. */
static void
three_steps(void)
{
	int error;

	pass_time(5000);
	kern_memset(&learnt, 0, sizeof(learnt));
	learnt.started = clock_ticks();
	error = buf_sync_counted(volume_disk, &learnt);
	printf("first step %d\n", error);
	error = buf_write_unjournaled_counted(volume_disk, &learnt);
	printf("second step %d\n", error);
	error = disk_sync_counted(volume_disk, &learnt);
	printf("third step %d\n", error);
}

/*
 * Content and metadata that share a line are judged apart, each block of
 * content by the file that wrote it.
 */
static void
scenario_line_mixed(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	put_block(801, 0, 12);
	put_block(802, 6, 13);
	bad(800, 1);

	/* The metadata and the other file's block reach the disk at once. */
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(image_byte(801) == 12);
	CHECK(image_byte(802) == 13);

	/* The third failure gives up the bad block alone. */
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 1 && learnt.used_up == 0);
	CHECK(learnt.lost[0].block == 800 && learnt.lost[0].owner == 5 && learnt.lost[0].count == 1);
	CHECK(one_sync() == 0 && learnt.content_error == 0);
	bad(800, 0);

	/* The metadata itself is bad: the third failure uses up its tries. */
	put_block(800, 5, 21);
	put_block(801, 0, 22);
	bad(801, 1);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == EIO && learnt.lost_count == 0);

	/* Two failures of content do not count for the metadata written after them. */
	bad(801, 0);
	CHECK(one_sync() == 0);
	put_block(800, 5, 31);
	bad(800, 1);
	CHECK(one_sync() == 0 && learnt.content_error == EIO);
	CHECK(one_sync() == 0 && learnt.content_error == EIO);
	put_block(800, 0, 32);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == EIO);
}

/* Forty lines of metadata, two of them bad: the others are written at the first sync. */
static void
line_skip(
	int vector)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	if (vector)
		volume_disk->d_flags |= DISK_PAGE_VECTOR;
	for (n = 0; n < 40; n++)
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
	bad(TEST_LINE + 20 * TEST_LINE_BLOCKS, 1);
	bad(TEST_LINE + 35 * TEST_LINE_BLOCKS, 1);

	CHECK(one_sync() == EIO && learnt.used_up == 0);
	for (n = 0; n < 40; n++) {
		if (n == 20 || n == 35)
			continue;
		CHECK(image_byte(TEST_LINE + n * TEST_LINE_BLOCKS) == n + 1);
	}
	if (vector)
		CHECK(page_list_writes != 0);
	CHECK(one_sync() == EIO && learnt.used_up == 0);
	CHECK(one_sync() == EIO && learnt.used_up == EIO);
}

/* The forty lines on a disk that takes one buffer a request. */
static void
scenario_line_skip(void)
{
	line_skip(0);
}

/* The forty lines on a disk that takes page lists, which writes neighbours together. */
static void
scenario_line_skip_vector(void)
{
	line_skip(1);
}

/* Failing lines take about ten seconds of a sync, and the one behind them is still written. */
static void
scenario_line_budget(void)
{
	uint64_t before;
	unsigned n;
	int error;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 8; n++)
		put_block(TEST_LINE + n * TEST_LINE_BLOCKS, 0, (uint8_t)(n + 1));
	for (n = 0; n < 7; n++)
		bad(TEST_LINE + n * TEST_LINE_BLOCKS, 1);
	fail_cost = 3000;

	/* A line takes two failing requests, so two lines end a sync's time. */
	for (n = 0; n < 4; n++) {
		before = ticks;
		error = one_sync();
		printf("took %llu\n", (unsigned long long)(ticks - before));
		CHECK(ticks - before <= 5000 + 24000);
		if (n < 3)
			CHECK(error == EIO);
		if (n == 2)
			CHECK(learnt.used_up == EIO);
		else if (n < 2)
			CHECK(learnt.used_up == 0);
	}
	CHECK(image_byte(TEST_LINE + 7 * TEST_LINE_BLOCKS) == 8);
}

/* A good block next to a bad one is written, whoever's it is, and only the bad one is given up. */
static void
scenario_edge_adjacent(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	put_block(801, 6, 13);
	put_block(803, 0, 14);
	put_block(804, 0, 15);
	bad(800, 1);

	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(image_byte(801) == 13 && image_byte(803) == 14 && image_byte(804) == 15);
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(one_sync() == 0 && learnt.lost_count == 1);
	CHECK(learnt.lost[0].block == 800 && learnt.lost[0].count == 1 && learnt.lost[0].owner == 5);

	/* The metadata behind a bad block of metadata is written at the first sync too. */
	bad(800, 0);
	bad(811, 1);
	put_block(811, 0, 21);
	put_block(812, 0, 22);
	put_block(814, 0, 23);
	CHECK(one_sync() == EIO);
	CHECK(image_byte(812) == 22 && image_byte(814) == 23);
}

/*
 * A slow disk gives a failed run no time to be tested whole: only the block
 * tested by itself is given up, and a later sync writes the others.
 */
static void
scenario_edge_untested(void)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 4; n++)
		put_block(800 + n, 5, (uint8_t)(11 + n));
	bad(800, 1);
	fail_cost = 12000;

	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 0);
	CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.lost_count == 1);
	CHECK(learnt.lost[0].block == 800 && learnt.lost[0].count == 1);
	CHECK(one_sync() == 0 && learnt.content_error == 0 && learnt.lost_count == 0);
	for (n = 1; n < 4; n++)
		CHECK(image_byte(800 + n) == 11 + n);
	CHECK(!buf_range_dirty(volume_disk, 800, TEST_LINE_BLOCKS));
}

/* The first block of a partition that begins inside a line is written. */
static void
scenario_edge_start(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(0, 0, 77);
	put_block(20, 0, 78);
	CHECK(buf_sync(volume_disk) == 0);
	CHECK(image_byte(0) == 77 && image_byte(20) == 78);
	CHECK(!buf_range_dirty(volume_disk, 0, 24));
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);
}

/* The three steps of a volume's sync share the time failures may take. */
static void
scenario_edge_three_steps(void)
{
	uint64_t before;
	uint64_t good;
	unsigned n;
	unsigned round;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	good = 1600 + 39 * TEST_LINE_BLOCKS;
	for (n = 0; n < 40; n++)
		put_block(1600 + n * TEST_LINE_BLOCKS, 5, (uint8_t)(n + 1));
	for (n = 0; n < 39; n++)
		bad(1600 + n * TEST_LINE_BLOCKS, 1);
	fail_cost = 3000;

	for (round = 0; round < 60; round++) {
		before = ticks;
		three_steps();
		CHECK(ticks - before <= 5000 + 24000);
		CHECK(learnt.content_error == EIO);
		if (image_byte(good) == 40)
			break;
		CHECK(learnt.unfinished == 1);
	}
	printf("the good line was written at sync %u\n", round + 1);
	CHECK(image_byte(good) == 40);
}

/* A slow bad line of metadata is judged in three syncs, each of them bounded. */
static void
scenario_edge_suspect(void)
{
	uint64_t before;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(1600, 0, 1);
	put_block(1640, 5, 2);
	bad(1600, 1);
	bad(1640, 1);
	fail_cost = 30000;

	for (n = 0; n < 3; n++) {
		before = ticks;
		three_steps();
		printf("took %llu\n", (unsigned long long)(ticks - before));
		CHECK(ticks - before <= 5000 + 130000);
		CHECK(learnt.used_up == (n == 2 ? EIO : 0));
	}
}

/* A barrier over slow bad content says that not everything before it was written. */
static void
scenario_edge_barrier(void)
{
	struct disk_tries tries;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (n = 0; n < 8; n++) {
		put_block(1600 + n * TEST_LINE_BLOCKS, 5, (uint8_t)(n + 1));
		bad(1600 + n * TEST_LINE_BLOCKS, 1);
	}
	put_block(2000, 0, 99);
	fail_cost = 3000;

	pass_time(5000);
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	tries.keep_content = 1;
	CHECK(disk_sync_counted(volume_disk, &tries) == 0);
	CHECK(image_byte(2000) != 99);
	CHECK(tries.unfinished == 1);

	/* Without the record the answer is an error. */
	CHECK(buf_sync(volume_disk) == EIO);
}

/* A line whose blocks were all written beneath the cache becomes clean, though a block nobody wrote in it is bad. */
static void
scenario_edge_stuck(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	CHECK(buf_write_unjournaled(volume_disk) == 0);
	CHECK(image_byte(800) == 11);
	bad(801, 1);
	CHECK(one_sync() == 0 && learnt.content_error == 0);
	CHECK(!buf_range_dirty(volume_disk, 800, TEST_LINE_BLOCKS));
	CHECK(buf_invalidate_disk(volume_disk, 0) == 0);
}

/* A write of a range answers for its own blocks. */
static void
scenario_edge_range(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	put_block(802, 6, 13);
	bad(800, 1);
	CHECK(buf_writeback_range(volume_disk, 802, 2) == 0 && image_byte(802) == 13);
	put_block(802, 6, 14);
	CHECK(buf_writeback_cached(volume_disk, 802, 2) == 0 && image_byte(802) == 14);
	CHECK(buf_range_dirty(volume_disk, 800, 1));
	CHECK(buf_writeback_range(volume_disk, 800, 1) == EIO);
	CHECK(buf_writeback_cached(volume_disk, 796, 8) == EIO);
	bad(800, 0);
	CHECK(one_sync() == 0 && image_byte(800) == 11);
}

/* The rest of a line stays readable after a block is given up on a disk that cannot read it either. */
static void
scenario_edge_read_bad(void)
{
	static uint8_t data[TEST_SECTOR];
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(801, 0, 12);
	CHECK(one_sync() == 0);
	put_block(800, 5, 11);
	bad(800, 1);
	bad_reads = 1;
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0 && learnt.content_error == EIO);
	CHECK(learnt.lost_count == 1);
	CHECK(disk_read(volume_disk, 801, 1, data) == 0 && data[0] == 12);
	put_block(801, 0, 13);
	CHECK(one_sync() == 0 && image_byte(801) == 13);
}

/*
 * The line of metadata a sync failed at is written first by the next one,
 * once for all its steps, and is remembered while a cut pass has not met it.
 */
static void
scenario_suspect_once(void)
{
	struct disk_tries tries;
	unsigned count;

	volume_disk->d_flags |= DISK_WRITE_CACHED;

	/* A line of content that failed is not what the next sync tries first. */
	put_block(800, 5, 9);
	bad(800, 1);
	CHECK(buf_sync(volume_disk) == EIO);
	CHECK(volume_disk->d_sync_suspect == 0);
	bad(800, 0);
	CHECK(buf_sync(volume_disk) == 0);

	put_block(2400, 0, 1);
	bad(2400, 1);
	pass_time(5000);
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	CHECK(buf_sync_counted(volume_disk, &tries) == EIO);
	CHECK(volume_disk->d_sync_suspect == 2401);

	/* The first step of the next sync writes it first. */
	put_block(1600, 0, 2);
	pass_time(5000);
	kern_memset(&tries, 0, sizeof(tries));
	tries.started = clock_ticks();
	count = write_requests;
	CHECK(buf_sync_counted(volume_disk, &tries) == EIO);
	CHECK(write_log[count % TEST_WRITE_LOG] == 2400);

	/* A later step of the same sync takes the lines in order. */
	put_block(1600, 0, 3);
	count = write_requests;
	CHECK(disk_sync_counted(volume_disk, &tries) == EIO);
	CHECK(write_log[count % TEST_WRITE_LOG] == 1600);
	CHECK(image_byte(1600) == 3);

	/* A step cut before it reaches the line keeps it for the next sync. */
	put_block(800, 5, 4);
	bad(800, 1);
	fail_cost = 6000;
	count = write_requests;
	CHECK(disk_sync_counted(volume_disk, &tries) == 0);
	CHECK(write_log[count % TEST_WRITE_LOG] == 800);
	CHECK(tries.unfinished == 1);
	CHECK(volume_disk->d_sync_suspect == 2401);
}

/*
 * A block another claim holds is left to its owner: the line is clean
 * without it, and what the cache holds of it is not read again.
 */
static void
scenario_claim_skip(void)
{
	static uint8_t data[TEST_SECTOR];
	uint8_t old;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	old = image_byte(802);
	CHECK(old != 0x5a);
	put_block(802, 0, 0x5a);
	put_block(800, 5, 11);
	claimed_block = 802;
	bad(800, 1);
	for (n = 0; n < 3; n++)
		CHECK(one_sync() == 0 && learnt.content_error == EIO && learnt.used_up == 0);
	CHECK(learnt.lost_count == 1 && learnt.lost[0].block == 800);
	CHECK(!claimed_written);
	CHECK(image_byte(802) == old);
	CHECK(!buf_range_dirty(volume_disk, 800, TEST_LINE_BLOCKS));

	/* The claim is gone, and the cache answers what the disk has. */
	claimed_block = UINT64_MAX;
	bad(800, 0);
	CHECK(disk_read(volume_disk, 802, 1, data) == 0 && data[0] == old);
}

/*
 * Adds to seen the blocks of the line the record's entries from one on name,
 * and checks the owner of each.
 */
static unsigned
note_lost(
	const struct disk_tries *tries,
	unsigned from,
	unsigned seen)
{
	const struct disk_lost *entry;
	unsigned index;
	unsigned block;
	unsigned n;

	for (index = from; index < tries->lost_count; index++) {
		entry = &tries->lost[index];
		for (n = 0; n < entry->count; n++) {
			block = (unsigned)(entry->block - TEST_LINE) + n;
			CHECK(block < TEST_LINE_BLOCKS);
			CHECK(entry->owner == 5 + block % 2);
			CHECK((seen & (1U << block)) == 0);
			seen |= 1U << block;
		}
	}
	return seen;
}

/*
 * Two files' blocks alternate over a bad line: with room for only some of
 * the runs, the others stay and are told at the next sync.
 */
static void
scenario_lose_room(void)
{
	static const unsigned rooms[] = { 0, 3, 7, 16 };
	struct disk_tries tries;
	unsigned seen;
	unsigned room;
	unsigned from;
	unsigned which;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	for (which = 0; which < sizeof(rooms) / sizeof(rooms[0]); which++) {
		room = rooms[which];
		for (n = 0; n < TEST_LINE_BLOCKS; n++) {
			put_block(TEST_LINE + n, 5 + n % 2, (uint8_t)(11 + n));
			bad(TEST_LINE + n, 1);
		}
		CHECK(one_sync() == 0 && learnt.lost_count == 0);
		CHECK(one_sync() == 0 && learnt.lost_count == 0);

		/* The third failure with only so much room in the record. */
		pass_time(5000);
		kern_memset(&tries, 0, sizeof(tries));
		tries.started = clock_ticks();
		tries.lost_count = DISK_LOST_MAX - room;
		from = tries.lost_count;
		CHECK(disk_sync_counted(volume_disk, &tries) == 0);
		CHECK(tries.content_error == EIO);
		seen = note_lost(&tries, from, 0);
		printf("room %u: lost 0x%02x\n", room, seen);
		CHECK(tries.lost_count - from == (room < 8 ? room : 8));

		/* The rest is told at the next sync, and the line is clean. */
		if (seen != 0xffU) {
			CHECK(one_sync() == 0);
			seen = note_lost(&learnt, 0, seen);
		}
		CHECK(seen == 0xffU);
		CHECK(!buf_range_dirty(volume_disk, TEST_LINE, TEST_LINE_BLOCKS));
		for (n = 0; n < TEST_LINE_BLOCKS; n++)
			bad(TEST_LINE + n, 0);
	}
}

/* The three steps of one sync count a failure once: it takes three syncs to give up. */
static void
scenario_one_sync(void)
{
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 5, 11);
	put_block(1600, 0, 12);
	bad(800, 1);
	bad(1600, 1);
	for (n = 0; n < 3; n++) {
		three_steps();
		CHECK(learnt.lost_count == (n == 2));
		CHECK(learnt.used_up == (n == 2 ? EIO : 0));
	}
	CHECK(learnt.lost[0].block == 800);
}

/* A write through of one block of a line that holds a bad one reaches the disk. */
static void
scenario_line_through(void)
{
	CHECK(put_answer(800, 5, 11) == 0);
	bad(800, 1);
	CHECK(put_answer(800, 5, 21) == EIO);
	CHECK(put_answer(802, 6, 13) == 0);
	CHECK(image_byte(802) == 13);
	CHECK(buf_range_dirty(volume_disk, 800, 1));
	bad(800, 0);
	CHECK(one_sync() == 0 && image_byte(800) == 21);
}

/*
 * A sector whose write times out each time does not keep the newer lines
 * past it from the disk: a pass it ended goes on behind it at the next sync.
 */
static void
scenario_timeout_after(void)
{
	unsigned landed;
	unsigned round;
	unsigned n;

	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 0, 1);
	bad(800, 1);
	bad_errno = ETIMEDOUT;
	for (round = 0; round < 4; round++) {
		pass_time(5000);
		for (n = 0; n < 5; n++)
			put_block(1600 + round * 80 + n * TEST_LINE_BLOCKS, 0, 0x9b);
		CHECK(disk_sync(volume_disk) == ETIMEDOUT);
		landed = 0;
		for (n = 0; n < (round + 1) * 80; n += TEST_LINE_BLOCKS) {
			if (image_byte(1600 + n) == 0x9b)
				landed++;
		}
		printf("sync %u: %u good lines on the disk\n", round + 1, landed);
		CHECK(landed == (round == 0 ? 0 : (round + 1) * 5));
	}
}

/* A pass that the line it tried first ended goes on where the last one stopped. */
static void
scenario_timeout_suspect(void)
{
	volume_disk->d_flags |= DISK_WRITE_CACHED;
	put_block(800, 0, 1);
	put_block(808, 0, 5);
	bad(800, 1);
	fail_cost = 12000;

	/* A slow bad line ends the pass: it goes on at the line behind it. */
	CHECK(one_sync() == EIO);
	CHECK(volume_disk->d_sync_resume == 808 && volume_disk->d_sync_suspect == 801);
	CHECK(image_byte(808) != 5);

	/* The line tried first times out, which ends that pass at once. */
	fail_cost = 0;
	bad_errno = ETIMEDOUT;
	CHECK(one_sync() == ETIMEDOUT);
	CHECK(image_byte(808) != 5);
	CHECK(volume_disk->d_sync_resume == 808);

	/* The next one begins where the first stopped. */
	CHECK(one_sync() == ETIMEDOUT);
	CHECK(image_byte(808) == 5);
}
